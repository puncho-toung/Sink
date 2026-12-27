// GPU RayQuery acoustic tracer (NVRHI / Vulkan) for Stage B (bakeAcoustics).
#include "precompiled.h"
#pragma hdrstop

#include "acoustic_bake_gpu.h"

#if !defined( DMAP ) && defined( USE_STEAMAUDIO_BAKE )

#include <math.h>
#include <string.h>

#if defined( USE_VK ) && USE_VK && defined( USE_NVRHI )
#include "renderer/RenderCommon.h"
#include <sys/DeviceManager.h>
#include <nvrhi/utils.h>
#include <nvrhi/vulkan.h>
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#include <vulkan/vulkan.hpp>

extern DeviceManager* deviceManager;
extern idCVar r_rayTracing;
extern idCVar r_bakeRayTracing;

namespace
{

// Shared GPU ABI structs (must match shaders/builtin/bake/acoustic_trace.cs.hlsl byte-for-byte)
struct AcousticGpuConstants
{
	uint32	probeOffset;
	uint32	probeCount;
	uint32	numRays;
	uint32	numDiffuseSamples;
	uint32	numBounces;
	uint32	numBins;
	float	duration;
	float	irradianceMinDistance;
	float	scalar;					// (4.0f * idMath::PI) / (float)numRays
	uint32	histProbeStride;		// 2u * 12u * numBins (lo limbs, then hi limbs)
	uint32	numTris;
	uint32	numMaterials;
	uint32	seedLo;					// 0x85A308D3u
	uint32	seedHi;					// 0x243F6A88u
	uint32	flags;					// bit 0: ACOUSTIC_GPU_FLAG_ACCUMULATE
	uint32	pad0;					// 0u
	uint32	rayOffset;
	uint32	rayCount;
	uint32	pad1;
	uint32	pad2;
};
static_assert( sizeof( AcousticGpuConstants ) == 80, "AcousticGpuConstants must be 80 bytes" );

struct AcousticGpuTri
{
	float	nx;
	float	ny;
	float	nz;
	uint32	matIdx;
};
static_assert( sizeof( AcousticGpuTri ) == 16, "AcousticGpuTri must be 16 bytes" );

struct AcousticGpuMaterial
{
	float	abs0;
	float	abs1;
	float	abs2;
	float	scattering;
};
static_assert( sizeof( AcousticGpuMaterial ) == 16, "AcousticGpuMaterial must be 16 bytes" );

struct AcousticGpuProbeStats
{
	uint32	escapedRays;
	uint32	segments;
	uint32	segmentMmLo;
	uint32	segmentMmHi;
	uint32	firstEscapeKeyLo;
	uint32	firstEscapeKeyHi;
	float	escapeOriginX;
	float	escapeOriginY;
	float	escapeOriginZ;
	float	escapeDirX;
	float	escapeDirY;
	float	escapeDirZ;
	uint32	ceilingPathMmLo;
	uint32	ceilingPathMmHi;
	uint32	ceilingRays;
	uint32	reserved0;
};
static_assert( sizeof( AcousticGpuProbeStats ) == 64, "AcousticGpuProbeStats must be 64 bytes" );
static_assert( sizeof( IPLBakeProbeStats ) == 64, "IPLBakeProbeStats must be 64 bytes" );
static_assert( sizeof( idVec3 ) == 12, "idVec3 must be 12 bytes" );
static_assert( sizeof( idVec4 ) == 16, "idVec4 must be 16 bytes" );

static const uint32 ACOUSTIC_GPU_SEED_LO = 0x85A308D3u;
static const uint32 ACOUSTIC_GPU_SEED_HI = 0x243F6A88u;
static const uint32 ACOUSTIC_GPU_FLAG_ACCUMULATE = 1u;
static const int    ACOUSTIC_GPU_BASE_BINS = 208;
static const uint32 ACOUSTIC_GPU_BASE_SHARED_MEMORY = 20480u;	// 20 KiB (USE_EXTENDED_BINS=0: 19,968 B LDS)
static const uint32 ACOUSTIC_GPU_EXT_SHARED_MEMORY  = 40960u;	// 40 KiB (USE_EXTENDED_BINS=1: 39,936 B LDS)

static bool AcousticBakeGpu_CheckSharedMemory( nvrhi::IDevice* device, uint32 requiredBytes, bool printWhy )
{
	VkPhysicalDevice physDev = ( VkPhysicalDevice )device->getNativeObject( nvrhi::ObjectTypes::VK_PhysicalDevice );
	if( physDev == VK_NULL_HANDLE || VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceProperties == nullptr )
	{
		if( printWhy )
		{
			common->Printf( "bakeAcoustics: GPU unavailable (could not query Vulkan physical device shared memory limit); falling back to CPU phonon.dll\n" );
		}
		return false;
	}
	VkPhysicalDeviceProperties props = {};
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceProperties( physDev, &props );
	if( props.limits.maxComputeSharedMemorySize < requiredBytes )
	{
		if( printWhy )
		{
			common->Printf( "bakeAcoustics: GPU unavailable (maxComputeSharedMemorySize %u B < %u B required); falling back to CPU phonon.dll\n",
							( unsigned int )props.limits.maxComputeSharedMemorySize,
							( unsigned int )requiredBytes );
		}
		return false;
	}
	return true;
}

// Bit reversal matching Steam Audio Sampling::hammersley(i)
static float AcousticGpu_Hammersley( int i )
{
	float val = 0.0f;
	float p = 0.5f;
	for( int k = i; k > 0; p *= 0.5f, k >>= 1 )
	{
		if( k & 1 )
		{
			val += p;
		}
	}
	return val;
}

static nvrhi::BufferHandle AcousticGpu_CreateBuffer(
	nvrhi::IDevice* device,
	const char* name,
	uint64 bytes,
	uint32 stride,
	bool uav,
	bool buildInput,
	nvrhi::ResourceStates state )
{
	nvrhi::BufferDesc desc;
	desc.byteSize = Max( bytes, ( uint64 )Max( stride, 64u ) );
	desc.structStride = stride;
	desc.debugName = name;
	desc.canHaveUAVs = uav;
	desc.isAccelStructBuildInput = buildInput;
	desc.initialState = state;
	desc.keepInitialState = true;
	return device->createBuffer( desc );
}

static nvrhi::BufferHandle AcousticGpu_CreateReadbackBuffer(
	nvrhi::IDevice* device,
	const char* name,
	uint64 bytes )
{
	nvrhi::BufferDesc desc;
	desc.byteSize = Max( bytes, 64ull );
	desc.debugName = name;
	desc.cpuAccess = nvrhi::CpuAccessMode::Read;
	desc.initialState = nvrhi::ResourceStates::CopyDest;
	desc.keepInitialState = true;
	return device->createBuffer( desc );
}

// Owns all NVRHI handles for one GPU acoustic bake run; releases in strict dependency order
// on every return, cancel, error, or exception path.
struct AcousticGpuState
{
	nvrhi::IDevice*					device = nullptr;
	bool							cmdOpen = false;
	bool							gpuSubmitted = false;
	bool							deviceLost = false;

	nvrhi::CommandListHandle		cmd;

	nvrhi::BufferHandle				vertexBuffer;
	nvrhi::BufferHandle				indexBuffer;
	nvrhi::BufferHandle				triBuffer;
	nvrhi::BufferHandle				materialBuffer;
	nvrhi::BufferHandle				probeBuffer;
	nvrhi::BufferHandle				listenerDirBuffer;
	nvrhi::BufferHandle				listenerCoeffBuffer;
	nvrhi::BufferHandle				diffuseSampleBuffer;

	nvrhi::BufferHandle				constantBuffer;
	nvrhi::BufferHandle				outHistBuffer;
	nvrhi::BufferHandle				outStatsBuffer;
	nvrhi::BufferHandle				stagingHistBuffer;
	nvrhi::BufferHandle				stagingStatsBuffer;

	nvrhi::rt::AccelStructHandle	blas;
	nvrhi::rt::AccelStructHandle	tlas;

	nvrhi::BindingLayoutHandle		layout;
	nvrhi::ComputePipelineHandle	pipeline;
	nvrhi::BindingSetHandle			bindingSet;

	~AcousticGpuState()
	{
		Release();
	}

	void Release()
	{
		if( cmdOpen && cmd != nullptr )
		{
			try
			{
				cmd->close();
				cmdOpen = false;
				if( device != nullptr && !deviceLost )
				{
					device->executeCommandList( cmd );
					gpuSubmitted = true;
				}
			}
			catch( ... )
			{
				cmdOpen = false;
				deviceLost = true;
			}
		}
		if( device != nullptr && gpuSubmitted && !deviceLost )
		{
			try
			{
				if( !device->waitForIdle() )
				{
					deviceLost = true;
				}
				else
				{
					device->runGarbageCollection();
				}
			}
			catch( ... )
			{
				deviceLost = true;
			}
		}

		// Reverse dependency order:
		// bindingSet -> pipeline -> layout -> tlas -> blas -> staging/UAV/CB/SRV/vert/idx -> cmd
		bindingSet = nullptr;
		pipeline = nullptr;
		layout = nullptr;
		tlas = nullptr;
		blas = nullptr;

		stagingStatsBuffer = nullptr;
		stagingHistBuffer = nullptr;
		outStatsBuffer = nullptr;
		outHistBuffer = nullptr;
		constantBuffer = nullptr;

		diffuseSampleBuffer = nullptr;
		listenerCoeffBuffer = nullptr;
		listenerDirBuffer = nullptr;
		probeBuffer = nullptr;
		materialBuffer = nullptr;
		triBuffer = nullptr;
		indexBuffer = nullptr;
		vertexBuffer = nullptr;

		cmd = nullptr;

		if( device != nullptr )
		{
			if( !deviceLost )
			{
				try
				{
					if( device->waitForIdle() )
					{
						device->runGarbageCollection();
					}
				}
				catch( ... )
				{
					deviceLost = true;
				}
			}
			device = nullptr;
		}
		gpuSubmitted = false;
	}
};

} // anonymous namespace

/*
==================
AcousticBakeGpu_Available
==================
*/
bool AcousticBakeGpu_Available( bool printWhy )
{
	if( deviceManager == NULL || deviceManager->GetDevice() == NULL )
	{
		if( printWhy )
		{
			common->Printf( "bakeAcoustics: GPU unavailable (no graphics device); falling back to CPU phonon.dll\n" );
		}
		return false;
	}
	if( deviceManager->GetGraphicsAPI() != nvrhi::GraphicsAPI::VULKAN )
	{
		if( printWhy )
		{
			common->Printf( "bakeAcoustics: GPU unavailable (requires Vulkan, +set r_graphicsAPI vulkan); falling back to CPU phonon.dll\n" );
		}
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	const bool rayQuery = device->queryFeatureSupport( nvrhi::Feature::RayQuery );
	const bool accel = device->queryFeatureSupport( nvrhi::Feature::RayTracingAccelStruct );
	if( !rayQuery || !accel )
	{
		if( printWhy )
		{
			const bool rtRequested = r_rayTracing.GetBool() || r_bakeRayTracing.GetBool();
			common->Printf( "bakeAcoustics: GPU unavailable (rayQuery %s, accelStruct %s)%s; falling back to CPU phonon.dll\n",
							rayQuery ? "yes" : "no", accel ? "yes" : "no",
							rtRequested ? " (r_rayTracing/r_bakeRayTracing enabled, but device lacks required Vulkan RT extensions/features)"
										: " (start with +set r_rayTracing 1 or +set r_bakeRayTracing 1)" );
		}
		return false;
	}

	// acoustic_trace.cs.hlsl allocates 19,968 B LDS for USE_EXTENDED_BINS=0 (<= 208 bins)
	// and 39,936 B LDS for USE_EXTENDED_BINS=1 (209..416 bins). Require >= 20 KiB for base
	// availability; AcousticBakeGpu_Run enforces >= 40 KiB when numBins > 208.
	if( !AcousticBakeGpu_CheckSharedMemory( device, ACOUSTIC_GPU_BASE_SHARED_MEMORY, printWhy ) )
	{
		return false;
	}
	return true;
}

/*
==================
AcousticBakeGpu_Run
==================
*/
acousticGpuResult_t AcousticBakeGpu_Run( const acousticGpuInput_t& input, acousticGpuOutput_t& output )
{
	output.probesDone = 0;
	output.batchUsed = 0;
	output.elapsedSec = 0.0;

	if( !( input.duration > 0.0f && input.duration <= ( float )ACOUSTIC_GPU_MAX_BINS * 0.01f ) )
	{
		output.numBins = 0;
		common->Printf( "bakeAcoustics: GPU fallback: duration %.2f s outside (0, %.2f] s; falling back to CPU phonon.dll\n",
						input.duration, ( float )ACOUSTIC_GPU_MAX_BINS * 0.01f );
		return ACOUSTIC_GPU_FALLBACK;
	}

	const int numBins = ( int )ceilf( input.duration / 0.01f );
	output.numBins = numBins;
	if( numBins < 1 || numBins > ACOUSTIC_GPU_MAX_BINS )
	{
		common->Printf( "bakeAcoustics: GPU fallback: numBins %i (duration %.2f s) outside [1, %i]; falling back to CPU phonon.dll\n",
						numBins, input.duration, ACOUSTIC_GPU_MAX_BINS );
		return ACOUSTIC_GPU_FALLBACK;
	}

	if( input.numVerts <= 0 || input.numTris <= 0 || input.numTris > ( INT_MAX / 3 ) || input.numMaterials <= 0 ||
		input.numProbes <= 0 || input.numRays <= 0 || input.numDiffuseSamples <= 0 ||
		input.numBounces <= 0 || input.numBounces > 256 )
	{
		common->Printf( "bakeAcoustics: GPU fallback: empty scene or invalid counts (verts %i, tris %i, mats %i, probes %i, bounces %i); falling back to CPU phonon.dll\n",
						input.numVerts, input.numTris, input.numMaterials, input.numProbes, input.numBounces );
		return ACOUSTIC_GPU_FALLBACK;
	}

	if( !AcousticBakeGpu_Available( true ) )
	{
		return ACOUSTIC_GPU_FALLBACK;
	}

	if( input.verts == NULL || input.tris == NULL || input.triMats == NULL || input.materials == NULL ||
		input.probes == NULL || output.outHistograms == NULL || output.outStats == NULL )
	{
		common->Printf( "bakeAcoustics: GPU fallback: missing input or output buffer; falling back to CPU phonon.dll\n" );
		return ACOUSTIC_GPU_FALLBACK;
	}

	const uint64 totalStartUs = Sys_Microseconds();
	nvrhi::IDevice* device = deviceManager->GetDevice();

	const bool useExtendedBins = ( numBins > ACOUSTIC_GPU_BASE_BINS );
	const uint32 requiredSharedMem = useExtendedBins ? ACOUSTIC_GPU_EXT_SHARED_MEMORY : ACOUSTIC_GPU_BASE_SHARED_MEMORY;
	if( useExtendedBins && !AcousticBakeGpu_CheckSharedMemory( device, requiredSharedMem, true ) )
	{
		return ACOUSTIC_GPU_FALLBACK;
	}

	AcousticGpuState state;
	state.device = device;

	// 1. Load compute shader (optional so missing SPIR-V blob falls back cleanly instead of FatalError)
	idList<shaderMacro_t> shaderMacros;
	shaderMacros.Append( shaderMacro_t( "USE_EXTENDED_BINS", useExtendedBins ? "1" : "0" ) );
	const char* nameOutSuffix = useExtendedBins ? "_extbins" : "";
	int shaderIdx = -1;
	{
		DefaultMessageCallback::ScopedSoftErrors softErrors;
		shaderIdx = renderProgManager.FindOptionalShader( "builtin/bake/acoustic_trace", SHADER_STAGE_COMPUTE, nameOutSuffix, shaderMacros, true, LAYOUT_DRAW_VERT );
	}
	nvrhi::ShaderHandle traceCS = ( shaderIdx >= 0 ) ? renderProgManager.GetShader( shaderIdx ) : nullptr;
	if( traceCS == nullptr )
	{
		common->Printf( "bakeAcoustics: GPU fallback: shader builtin/bake/acoustic_trace (USE_EXTENDED_BINS=%i) did not load; falling back to CPU phonon.dll\n",
						useExtendedBins ? 1 : 0 );
		return ACOUSTIC_GPU_FALLBACK;
	}

	// 2. Create Descriptor Set 0 layout and compute pipeline
	{
		DefaultMessageCallback::ScopedSoftErrors softErrors;

		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::RayTracingAccelStruct( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 4 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 5 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 6 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 )
		};
		state.layout = device->createBindingLayout( layoutDesc );

		if( state.layout != nullptr )
		{
			nvrhi::ComputePipelineDesc pipeDesc;
			pipeDesc.bindingLayouts = { state.layout };
			pipeDesc.CS = traceCS;
			state.pipeline = device->createComputePipeline( pipeDesc );
		}
	}
	if( state.layout == nullptr || state.pipeline == nullptr )
	{
		common->Printf( "bakeAcoustics: GPU fallback: failed to create compute binding layout or pipeline; falling back to CPU phonon.dll\n" );
		return ACOUSTIC_GPU_FALLBACK;
	}

	// 3. Build CPU staging arrays in Steam Audio coordinates, upload static buffers, build 1 BLAS + 1 TLAS
	{
		const int numVerts = input.numVerts;
		const int numTris = input.numTris;
		const int numMaterials = input.numMaterials;
		const int numProbes = input.numProbes;
		const int numRays = input.numRays;
		const int numDiffuse = input.numDiffuseSamples;

		idList<idVec3, TAG_TOOLS> vertsSA;
		vertsSA.SetNum( numVerts );
		for( int i = 0; i < numVerts; i++ )
		{
			const float* p = input.verts[i].xyz;
			vertsSA[i].Set( ( -p[1] ) * DOOM_TO_METERS, p[2] * DOOM_TO_METERS, ( -p[0] ) * DOOM_TO_METERS );
		}

		idList<uint32, TAG_TOOLS> indices;
		indices.SetNum( numTris * 3 );
		idList<AcousticGpuTri, TAG_TOOLS> gpuTris;
		gpuTris.SetNum( numTris );
		for( int t = 0; t < numTris; t++ )
		{
			const uint32 i0 = input.tris[t].v[0];
			const uint32 i1 = input.tris[t].v[1];
			const uint32 i2 = input.tris[t].v[2];
			const uint32 matIdx = ( uint32 )input.triMats[t].material;
			if( i0 >= ( uint32 )numVerts || i1 >= ( uint32 )numVerts || i2 >= ( uint32 )numVerts || matIdx >= ( uint32 )numMaterials )
			{
				common->Printf( "bakeAcoustics: GPU fallback: triangle %i has out-of-range index or material; falling back to CPU phonon.dll\n", t );
				return ACOUSTIC_GPU_FALLBACK;
			}
			indices[t * 3 + 0] = i0;
			indices[t * 3 + 1] = i1;
			indices[t * 3 + 2] = i2;

			const idVec3& v0 = vertsSA[i0];
			const idVec3& v1 = vertsSA[i1];
			const idVec3& v2 = vertsSA[i2];
			const double e1x = ( double )v1.x - ( double )v0.x;
			const double e1y = ( double )v1.y - ( double )v0.y;
			const double e1z = ( double )v1.z - ( double )v0.z;
			const double e2x = ( double )v2.x - ( double )v0.x;
			const double e2y = ( double )v2.y - ( double )v0.y;
			const double e2z = ( double )v2.z - ( double )v0.z;
			const double nx = e1y * e2z - e1z * e2y;
			const double ny = e1z * e2x - e1x * e2z;
			const double nz = e1x * e2y - e1y * e2x;
			const double lenSq = nx * nx + ny * ny + nz * nz;
			AcousticGpuTri& triOut = gpuTris[t];
			if( lenSq > 1e-36 )
			{
				const double invLen = 1.0 / sqrt( lenSq );
				triOut.nx = ( float )( nx * invLen );
				triOut.ny = ( float )( ny * invLen );
				triOut.nz = ( float )( nz * invLen );
			}
			else
			{
				// Matches Steam Audio Mesh::calcNormals() (Vector3f::unitVector -> zero vector on degenerate triangles).
				triOut.nx = 0.0f;
				triOut.ny = 0.0f;
				triOut.nz = 0.0f;
			}
			triOut.matIdx = matIdx;
		}

		idList<AcousticGpuMaterial, TAG_TOOLS> gpuMats;
		gpuMats.SetNum( numMaterials );
		for( int m = 0; m < numMaterials; m++ )
		{
			gpuMats[m].abs0       = input.materials[m].absorption[0];
			gpuMats[m].abs1       = input.materials[m].absorption[1];
			gpuMats[m].abs2       = input.materials[m].absorption[2];
			gpuMats[m].scattering = input.materials[m].scattering;
		}

		idList<idVec4, TAG_TOOLS> probesSA;
		probesSA.SetNum( numProbes );
		for( int p = 0; p < numProbes; p++ )
		{
			const float* pos = input.probes[p].position;
			probesSA[p].Set( ( -pos[1] ) * DOOM_TO_METERS, pos[2] * DOOM_TO_METERS, ( -pos[0] ) * DOOM_TO_METERS,
							 input.probes[p].radius * DOOM_TO_METERS );
		}

		// Steam Audio Sampling::generateSphereSamples(numRays) + order-1 SH coefficients.
		// Decorrelate upload order with a golden-ratio coprime stride so every 256-ray TDR calibration
		// chunk samples all 360 deg of azimuth uniformly while preserving bit-exact RNG seeds and firstEscapeKey
		// via the original ray index stored as an exact normal IEEE-754 float in listenerDirs[j].w.
		auto gcdU32 = []( uint32 a, uint32 b ) -> uint32
		{
			while( b != 0u )
			{
				const uint32 t = a % b;
				a = b;
				b = t;
			}
			return a;
		};
		uint32 rayStride = ( numRays > 1 ) ? Max( 1u, ( uint32 )( ( ( uint64 )numRays * 2654435769ull ) >> 32 ) ) : 1u;
		while( numRays > 1 && gcdU32( rayStride, ( uint32 )numRays ) != 1u )
		{
			if( ++rayStride >= ( uint32 )numRays )
			{
				rayStride = 1u;
				break;
			}
		}
		idList<idVec4, TAG_TOOLS> listenerDirs;
		idList<idVec4, TAG_TOOLS> listenerCoeffs;
		listenerDirs.SetNum( numRays );
		listenerCoeffs.SetNum( numRays );
		for( int j = 0; j < numRays; j++ )
		{
			const int i = ( int )( ( ( uint64 )( uint32 )j * ( uint64 )rayStride ) % ( uint64 )( uint32 )numRays );
			const float u = ( ( float )i + 0.5f ) / ( float )numRays;
			const float v = AcousticGpu_Hammersley( i );
			const float az = 2.0f * idMath::PI * u;
			const float h = 2.0f * v - 1.0f;
			const float horiz = sqrtf( Max( 0.0f, 1.0f - h * h ) );
			const float dx = horiz * cosf( az );
			const float dy = h;
			const float dz = horiz * -sinf( az );
			listenerDirs[j].Set( dx, dy, dz, ( float )i );
			listenerCoeffs[j].Set( 0.282095f,
								   0.488603f * ( -dx ),
								   0.488603f * dy,
								   0.488603f * ( -dz ) );
		}

		// Steam Audio Sampling::generateHemisphereSamples(numDiffuseSamples)
		idList<idVec4, TAG_TOOLS> diffuseSamples;
		diffuseSamples.SetNum( numDiffuse );
		for( int i = 0; i < numDiffuse; i++ )
		{
			const float u = ( ( float )i + 0.5f ) / ( float )numDiffuse;
			const float v = AcousticGpu_Hammersley( i );
			const float r = sqrtf( u );
			const float th = 2.0f * idMath::PI * v;
			const float x = r * cosf( th );
			const float y = r * sinf( th );
			const float z = -sqrtf( Max( 0.0f, 1.0f - x * x - y * y ) );
			diffuseSamples[i].Set( x, y, z, 0.0f );
		}

		const uint64 vertBytes      = ( uint64 )numVerts * sizeof( idVec3 );
		const uint64 idxBytes       = ( uint64 )numTris * 3ull * sizeof( uint32 );
		const uint64 triBytes       = ( uint64 )numTris * sizeof( AcousticGpuTri );
		const uint64 matBytes       = ( uint64 )numMaterials * sizeof( AcousticGpuMaterial );
		const uint64 probeBytes     = ( uint64 )numProbes * sizeof( idVec4 );
		const uint64 rayBytes       = ( uint64 )numRays * sizeof( idVec4 );
		const uint64 diffuseBytes   = ( uint64 )numDiffuse * sizeof( idVec4 );

		nvrhi::rt::GeometryDesc geometry;
		{
			DefaultMessageCallback::ScopedSoftErrors softErrors;

			nvrhi::CommandListParameters buildClp;
			buildClp.setScratchChunkSize( 32 * 1024 * 1024 );
			buildClp.setUploadChunkSize( 4 * 1024 * 1024 );
			state.cmd = device->createCommandList( buildClp );

			state.vertexBuffer        = AcousticGpu_CreateBuffer( device, "AcousticGpu/Verts", vertBytes, 0, false, true, nvrhi::ResourceStates::AccelStructBuildInput );
			state.indexBuffer         = AcousticGpu_CreateBuffer( device, "AcousticGpu/Indices", idxBytes, 0, false, true, nvrhi::ResourceStates::AccelStructBuildInput );
			state.triBuffer           = AcousticGpu_CreateBuffer( device, "AcousticGpu/Tris", triBytes, sizeof( AcousticGpuTri ), false, false, nvrhi::ResourceStates::ShaderResource );
			state.materialBuffer      = AcousticGpu_CreateBuffer( device, "AcousticGpu/Materials", matBytes, sizeof( AcousticGpuMaterial ), false, false, nvrhi::ResourceStates::ShaderResource );
			state.probeBuffer         = AcousticGpu_CreateBuffer( device, "AcousticGpu/Probes", probeBytes, sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );
			state.listenerDirBuffer   = AcousticGpu_CreateBuffer( device, "AcousticGpu/ListenerDirs", rayBytes, sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );
			state.listenerCoeffBuffer = AcousticGpu_CreateBuffer( device, "AcousticGpu/ListenerCoeffs", rayBytes, sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );
			state.diffuseSampleBuffer = AcousticGpu_CreateBuffer( device, "AcousticGpu/DiffuseSamples", diffuseBytes, sizeof( idVec4 ), false, false, nvrhi::ResourceStates::ShaderResource );

			if( state.vertexBuffer != nullptr && state.indexBuffer != nullptr )
			{
				nvrhi::rt::GeometryTriangles triangles;
				triangles.setVertexBuffer( state.vertexBuffer )
					.setVertexOffset( 0 )
					.setVertexFormat( nvrhi::Format::RGB32_FLOAT )
					.setVertexStride( sizeof( idVec3 ) )
					.setVertexCount( ( uint32 )numVerts )
					.setIndexBuffer( state.indexBuffer )
					.setIndexOffset( 0 )
					.setIndexFormat( nvrhi::Format::R32_UINT )
					.setIndexCount( ( uint32 )numTris * 3u );
				geometry.setTriangles( triangles );
				geometry.setFlags( nvrhi::rt::GeometryFlags::Opaque );

				nvrhi::rt::AccelStructDesc blasDesc;
				blasDesc.setDebugName( "AcousticGpu/BLAS" );
				blasDesc.addBottomLevelGeometry( geometry );
				blasDesc.setBuildFlags( nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );
				state.blas = device->createAccelStruct( blasDesc );

				nvrhi::rt::AccelStructDesc tlasDesc;
				tlasDesc.setDebugName( "AcousticGpu/TLAS" );
				tlasDesc.setIsTopLevel( true );
				tlasDesc.setTopLevelMaxInstances( 1 );
				state.tlas = device->createAccelStruct( tlasDesc );
			}
		}

		const bool sceneAllocOk = state.cmd != nullptr &&
			state.vertexBuffer != nullptr && state.indexBuffer != nullptr &&
			state.triBuffer != nullptr && state.materialBuffer != nullptr &&
			state.probeBuffer != nullptr && state.listenerDirBuffer != nullptr &&
			state.listenerCoeffBuffer != nullptr && state.diffuseSampleBuffer != nullptr &&
			state.blas != nullptr && state.tlas != nullptr;
		if( !sceneAllocOk )
		{
			common->Printf( "bakeAcoustics: GPU fallback: failed to allocate scene buffers or acceleration structures; falling back to CPU phonon.dll\n" );
			return ACOUSTIC_GPU_FALLBACK;
		}

		// Single-instance TLAS: double-sided (TriangleCullDisable) and ForceOpaque to match Steam Audio
		nvrhi::rt::InstanceDesc inst;
		inst.setBLAS( state.blas );
		inst.setInstanceID( 0 );
		inst.setInstanceMask( 0xFF );
		inst.setFlags( nvrhi::rt::InstanceFlags::ForceOpaque | nvrhi::rt::InstanceFlags::TriangleCullDisable );
		inst.setTransform( nvrhi::rt::c_IdentityTransform );

		state.cmd->open();
		state.cmdOpen = true;
		state.cmd->writeBuffer( state.vertexBuffer, vertsSA.Ptr(), vertBytes );
		state.cmd->writeBuffer( state.indexBuffer, indices.Ptr(), idxBytes );
		state.cmd->writeBuffer( state.triBuffer, gpuTris.Ptr(), triBytes );
		state.cmd->writeBuffer( state.materialBuffer, gpuMats.Ptr(), matBytes );
		state.cmd->writeBuffer( state.probeBuffer, probesSA.Ptr(), probeBytes );
		state.cmd->writeBuffer( state.listenerDirBuffer, listenerDirs.Ptr(), rayBytes );
		state.cmd->writeBuffer( state.listenerCoeffBuffer, listenerCoeffs.Ptr(), rayBytes );
		state.cmd->writeBuffer( state.diffuseSampleBuffer, diffuseSamples.Ptr(), diffuseBytes );
		state.cmd->buildBottomLevelAccelStruct( state.blas, &geometry, 1, nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );
		state.cmd->buildTopLevelAccelStruct( state.tlas, &inst, 1 );
		state.cmd->close();
		state.cmdOpen = false;

		device->executeCommandList( state.cmd );
		state.gpuSubmitted = true;
		if( !device->waitForIdle() )
		{
			state.deviceLost = true;
			common->SetRefreshOnPrint( false );
			common->Warning( "bakeAcoustics: Vulkan device lost during BLAS/TLAS build; falling back to CPU phonon.dll" );
			return ACOUSTIC_GPU_FALLBACK;
		}
		device->runGarbageCollection();

		// Carbon Flaw 7: recreate cmd with scratchChunkSize = 0 immediately after BLAS/TLAS build
		// so dead BVH build scratch and initial upload chunks are freed before batch allocation.
		{
			DefaultMessageCallback::ScopedSoftErrors softErrors;
			nvrhi::CommandListParameters traceClp;
			traceClp.setScratchChunkSize( 0 );
			traceClp.setUploadChunkSize( 4 * 1024 * 1024 );
			state.cmd = device->createCommandList( traceClp );
		}
		device->runGarbageCollection();
		if( state.cmd == nullptr )
		{
			common->Printf( "bakeAcoustics: GPU fallback: failed to recreate trace command list; falling back to CPU phonon.dll\n" );
			return ACOUSTIC_GPU_FALLBACK;
		}
	}

	// 4. Choose VRAM-bounded batch capacity and allocate CB / UAV / staging readback buffers with step-down.
	//    When auto-batching (override <= 0), cap batchCapacity at 256 probes and decouple probe parallelism
	//    from per-submit ray chunk size so GPUs stay saturated while staying strictly under WDDM/Linux TDR.
	int batchCapacity = 1;
	if( input.batchProbesOverride > 0 )
	{
		const int maxOverride = Min( 1024, input.numProbes );
		batchCapacity = idMath::ClampInt( 1, maxOverride, input.batchProbesOverride );
	}
	else
	{
		batchCapacity = Max( 1, Min( 256, input.numProbes ) );
	}
	{
		const uint64 bytesPerProbe = 2ull * ( 2ull * 12ull * ( uint64 )numBins * sizeof( uint32 ) + sizeof( AcousticGpuProbeStats ) );
		uint64 budgetBytes = 128ull * 1024ull * 1024ull;
		const int64_t availMB = deviceManager->QueryAvailableDeviceMemoryMB();
		if( availMB > 0 )
		{
			const uint64 quarterAvail = ( ( uint64 )availMB << 20 ) / 4ull;
			budgetBytes = Min( budgetBytes, Max( quarterAvail, bytesPerProbe ) );
		}
		const int maxByVram = ( int )Min( ( uint64 )batchCapacity, Max( 1ull, budgetBytes / Max( 1ull, bytesPerProbe ) ) );
		batchCapacity = Max( 1, maxByVram );
	}

	{
		DefaultMessageCallback::ScopedSoftErrors softErrors;
		nvrhi::BufferDesc cbDesc;
		cbDesc.byteSize = sizeof( AcousticGpuConstants );
		cbDesc.debugName = "AcousticGpu/Constants";
		cbDesc.isConstantBuffer = true;
		cbDesc.isVolatile = true;
		cbDesc.maxVersions = 64;
		state.constantBuffer = device->createBuffer( cbDesc );
	}
	if( state.constantBuffer == nullptr )
	{
		common->Printf( "bakeAcoustics: GPU fallback: failed to allocate constant buffer; falling back to CPU phonon.dll\n" );
		return ACOUSTIC_GPU_FALLBACK;
	}

	bool batchAllocOk = false;
	while( batchCapacity >= 1 )
	{
		const uint64 histBytes = ( uint64 )batchCapacity * 2ull * 12ull * ( uint64 )numBins * sizeof( uint32 );
		const uint64 statsBytes = ( uint64 )batchCapacity * sizeof( AcousticGpuProbeStats );
		{
			DefaultMessageCallback::ScopedSoftErrors softErrors;
			state.outHistBuffer      = AcousticGpu_CreateBuffer( device, "AcousticGpu/OutHist", histBytes, sizeof( uint32 ), true, false, nvrhi::ResourceStates::UnorderedAccess );
			state.outStatsBuffer     = AcousticGpu_CreateBuffer( device, "AcousticGpu/OutStats", statsBytes, sizeof( AcousticGpuProbeStats ), true, false, nvrhi::ResourceStates::UnorderedAccess );
			state.stagingHistBuffer  = AcousticGpu_CreateReadbackBuffer( device, "AcousticGpu/StagingHist", histBytes );
			state.stagingStatsBuffer = AcousticGpu_CreateReadbackBuffer( device, "AcousticGpu/StagingStats", statsBytes );
		}
		if( state.outHistBuffer != nullptr && state.outStatsBuffer != nullptr &&
			state.stagingHistBuffer != nullptr && state.stagingStatsBuffer != nullptr )
		{
			batchAllocOk = true;
			break;
		}
		state.outHistBuffer = nullptr;
		state.outStatsBuffer = nullptr;
		state.stagingHistBuffer = nullptr;
		state.stagingStatsBuffer = nullptr;
		device->runGarbageCollection();
		if( batchCapacity <= 1 )
		{
			break;
		}
		batchCapacity = Max( 1, batchCapacity / 2 );
	}
	if( !batchAllocOk )
	{
		common->Printf( "bakeAcoustics: GPU fallback: failed to allocate batch output/staging buffers; falling back to CPU phonon.dll\n" );
		return ACOUSTIC_GPU_FALLBACK;
	}

	{
		DefaultMessageCallback::ScopedSoftErrors softErrors;
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, state.constantBuffer ),
			nvrhi::BindingSetItem::RayTracingAccelStruct( 0, state.tlas ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, state.triBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, state.materialBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, state.probeBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 4, state.listenerDirBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 5, state.listenerCoeffBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 6, state.diffuseSampleBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, state.outHistBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, state.outStatsBuffer )
		};
		state.bindingSet = device->createBindingSet( setDesc, state.layout );
	}
	if( state.bindingSet == nullptr )
	{
		common->Printf( "bakeAcoustics: GPU fallback: failed to create compute binding set; falling back to CPU phonon.dll\n" );
		return ACOUSTIC_GPU_FALLBACK;
	}

	int currentBatch = ( input.batchProbesOverride > 0 ) ? batchCapacity : Min( batchCapacity, 128 );
	const int minRayChunk = Min( 256, input.numRays );
	const int firstChunkCap = minRayChunk;
	int currentRayChunk = minRayChunk;
	output.batchUsed = currentBatch;

	// 5. Dispatch probe batches in TDR-safe ray chunks, read back Q11.52 histograms & stats once per
	//    probe batch, poll ESC cancel between chunks, and log progress.
	const int bakeStartMs = Sys_Milliseconds();
	int lineMs = bakeStartMs;
	int lineStep = 0;

	const size_t wStride       = ( size_t )3 * ( size_t )numBins;
	const size_t foaStride     = ( size_t )9 * ( size_t )numBins;
	const size_t histLen       = ( size_t )12 * ( size_t )numBins;
	const size_t gpuHistStride = ( size_t )2 * histLen;

	for( int firstProbe = 0; firstProbe < input.numProbes; )
	{
		const int batchCount = Min( currentBatch, input.numProbes - firstProbe );
		output.batchUsed = Max( output.batchUsed, batchCount );

		const int batchFirstCap = idMath::ClampInt( 64, firstChunkCap, Max( 64, 65536 / Max( 1, batchCount ) ) );
		const int fullBatchMinRays = Max( minRayChunk, input.numRays - batchFirstCap );

		const uint64 histCopyBytes  = ( uint64 )batchCount * 2ull * 12ull * ( uint64 )numBins * sizeof( uint32 );
		const uint64 statsCopyBytes = ( uint64 )batchCount * sizeof( AcousticGpuProbeStats );

		for( int rayOffset = 0; rayOffset < input.numRays; )
		{
#if defined( _WIN32 )
			// Keep the engine window responsive to avoid Windows ghost-window masking ESC polling (DR-162)
			MSG message;
			PeekMessage( &message, NULL, 0, 0, PM_NOREMOVE );
#endif
			if( input.escapeHeldFn != NULL && input.escapeHeldFn() )
			{
				output.probesDone = firstProbe;
				output.elapsedSec = ( Sys_Microseconds() - totalStartUs ) * 1e-6;
				return ACOUSTIC_GPU_CANCELLED;
			}

			const int remainingRays = input.numRays - rayOffset;
			// Transition guard: cap chunk 0 of every new probe batch so outdoor->indoor transitions
			// calibrate currentRayChunk safely before submitting larger chunks.
			const int cappedChunk = ( rayOffset == 0 ) ? Min( currentRayChunk, batchFirstCap ) : currentRayChunk;
			const int chunkRays = Min( cappedChunk, remainingRays );
			const bool isFirstChunkCapped = ( rayOffset == 0 && chunkRays < currentRayChunk && chunkRays < remainingRays );
			const bool isFinalChunk = ( rayOffset + chunkRays >= input.numRays );

			AcousticGpuConstants c;
			memset( &c, 0, sizeof( c ) );
			c.probeOffset           = ( uint32 )firstProbe;
			c.probeCount            = ( uint32 )batchCount;
			c.numRays               = ( uint32 )input.numRays;
			c.numDiffuseSamples     = ( uint32 )input.numDiffuseSamples;
			c.numBounces            = ( uint32 )input.numBounces;
			c.numBins               = ( uint32 )numBins;
			c.duration              = input.duration;
			c.irradianceMinDistance = input.irradianceMinDistance;
			c.scalar                = ( 4.0f * idMath::PI ) / ( float )input.numRays;
			c.histProbeStride       = 2u * 12u * ( uint32 )numBins;
			c.numTris               = ( uint32 )input.numTris;
			c.numMaterials          = ( uint32 )input.numMaterials;
			c.seedLo                = ACOUSTIC_GPU_SEED_LO;
			c.seedHi                = ACOUSTIC_GPU_SEED_HI;
			c.flags                 = ( rayOffset > 0 ) ? ACOUSTIC_GPU_FLAG_ACCUMULATE : 0u;
			c.pad0                  = 0u;
			c.rayOffset             = ( uint32 )rayOffset;
			c.rayCount              = ( uint32 )chunkRays;
			c.pad1                  = 0u;
			c.pad2                  = 0u;

			state.cmd->open();
			state.cmdOpen = true;
			state.cmd->writeBuffer( state.constantBuffer, &c, sizeof( c ) );

			nvrhi::ComputeState computeState;
			computeState.pipeline = state.pipeline;
			computeState.bindings = { state.bindingSet };
			state.cmd->setComputeState( computeState );
			state.cmd->dispatch( ( uint32 )batchCount, 1, 1 );

			if( isFinalChunk )
			{
				state.cmd->copyBuffer( state.stagingHistBuffer, 0, state.outHistBuffer, 0, histCopyBytes );
				state.cmd->copyBuffer( state.stagingStatsBuffer, 0, state.outStatsBuffer, 0, statsCopyBytes );
			}
			state.cmd->close();
			state.cmdOpen = false;

			const uint64 submitStartUs = Sys_Microseconds();
			device->executeCommandList( state.cmd );
			state.gpuSubmitted = true;
			if( !device->waitForIdle() )
			{
				state.deviceLost = true;
				common->SetRefreshOnPrint( false );
				common->Warning( "bakeAcoustics: Vulkan device lost at probe %i/%i (rayOffset %i/%i); falling back to CPU phonon.dll",
								 firstProbe, input.numProbes, rayOffset, input.numRays );
				return ACOUSTIC_GPU_FALLBACK;
			}
			const double submitMs = ( Sys_Microseconds() - submitStartUs ) * 1e-3;
			device->runGarbageCollection();

			rayOffset += chunkRays;

			// Closed-loop TDR-safe ray-chunk & batch adaptation targeting ~150 ms per submit
			// (13x below Windows 2 s WDDM TDR, 66x below Linux 10 s amdgpu TDR).
			// Never shrink currentBatch until currentRayChunk has reached minRayChunk (256 rays).
			if( isFirstChunkCapped )
			{
				const double estFullChunkMs = submitMs * ( ( double )currentRayChunk / ( double )chunkRays );
				if( estFullChunkMs > 250.0 )
				{
					const int rawTarget = ( submitMs > 0.01 ) ? ( int )( ( double )chunkRays * ( 150.0 / submitMs ) ) : minRayChunk;
					const int maxTarget = Max( minRayChunk, currentRayChunk - 256 );
					const int rounded = ( rawTarget / 256 ) * 256;
					currentRayChunk = idMath::ClampInt( minRayChunk, maxTarget, rounded );
				}
				if( submitMs > 250.0 && chunkRays <= minRayChunk && currentBatch > 1 && ( input.batchProbesOverride <= 0 || submitMs > 800.0 ) )
				{
					const int shrunk = ( int )( ( double )currentBatch * ( 150.0 / submitMs ) );
					currentBatch = idMath::ClampInt( 1, currentBatch - 1, Max( 1, shrunk ) );
				}
			}
			else if( submitMs < 90.0 )
			{
				if( chunkRays == currentRayChunk && currentRayChunk < input.numRays )
				{
					const int maxGrow = Min( input.numRays, currentRayChunk * 2 );
					const int rawGrown = ( submitMs > 1.0 ) ? ( int )( ( double )currentRayChunk * ( 150.0 / submitMs ) ) : maxGrow;
					int grown = ( ( rawGrown + 128 ) / 256 ) * 256;
					const int minNext = Min( input.numRays, currentRayChunk + 256 );
					if( grown < minNext )
					{
						grown = minNext;
					}
					if( grown > maxGrow )
					{
						grown = maxGrow;
					}
					if( grown < input.numRays )
					{
						grown = Max( minRayChunk, ( grown / 256 ) * 256 );
						if( grown <= currentRayChunk )
						{
							grown = Min( input.numRays, currentRayChunk + 256 );
						}
					}
					currentRayChunk = grown;
				}
				else if( currentRayChunk >= input.numRays && chunkRays >= fullBatchMinRays &&
						 batchCount == currentBatch && currentBatch < batchCapacity && input.batchProbesOverride <= 0 )
				{
					const int maxGrow = Min( batchCapacity, currentBatch * 2 );
					const int grown = ( submitMs > 1.0 ) ? ( int )( ( double )currentBatch * ( 150.0 / submitMs ) ) : maxGrow;
					currentBatch = idMath::ClampInt( currentBatch + 1, maxGrow, grown );
				}
			}
			else if( submitMs > 250.0 )
			{
				if( currentRayChunk > minRayChunk )
				{
					const int rawShrunk = ( int )( ( double )chunkRays * ( 150.0 / submitMs ) );
					const int rounded = ( rawShrunk / 256 ) * 256;
					currentRayChunk = idMath::ClampInt( minRayChunk, Max( minRayChunk, currentRayChunk - 256 ), rounded );
				}
				else if( currentBatch > 1 && ( input.batchProbesOverride <= 0 || submitMs > 800.0 ) )
				{
					const int shrunk = ( int )( ( double )currentBatch * ( 150.0 / submitMs ) );
					currentBatch = idMath::ClampInt( 1, currentBatch - 1, Max( 1, shrunk ) );
				}
			}
		}

		const uint32* histMapped = ( const uint32* )device->mapBuffer( state.stagingHistBuffer, nvrhi::CpuAccessMode::Read );
		const AcousticGpuProbeStats* statsMapped = ( const AcousticGpuProbeStats* )device->mapBuffer( state.stagingStatsBuffer, nvrhi::CpuAccessMode::Read );
		if( histMapped == NULL || statsMapped == NULL )
		{
			if( histMapped != NULL )
			{
				device->unmapBuffer( state.stagingHistBuffer );
			}
			if( statsMapped != NULL )
			{
				device->unmapBuffer( state.stagingStatsBuffer );
			}
			device->runGarbageCollection();
			common->Printf( "bakeAcoustics: GPU fallback: failed to map readback staging buffers at probe %i/%i; falling back to CPU phonon.dll\n",
							firstProbe, input.numProbes );
			return ACOUSTIC_GPU_FALLBACK;
		}

		for( int lp = 0; lp < batchCount; lp++ )
		{
			const int globalProbe = firstProbe + lp;
			const uint32* probeSrc = histMapped + ( size_t )lp * gpuHistStride;
			float* wDst = output.outHistograms + ( size_t )globalProbe * wStride;
			float* foaDst = ( output.outFoa != NULL ) ? ( output.outFoa + ( size_t )globalProbe * foaStride ) : NULL;

			const size_t decodeCount = ( foaDst != NULL ) ? histLen : wStride;
			for( size_t idx = 0; idx < decodeCount; idx++ )
			{
				uint32 rawLo = probeSrc[idx];
				uint32 rawHi = probeSrc[histLen + idx];
				const bool neg = ( ( rawHi & 0x80000000u ) != 0u );
				if( neg )
				{
					rawLo = ~rawLo + 1u;
					rawHi = ~rawHi + ( ( rawLo == 0u ) ? 1u : 0u );
				}
				const float mag = ( float )rawHi * ( 1.0f / 1048576.0f ) + ( float )rawLo * ( 1.0f / 4503599627370496.0f );
				const float val = neg ? -mag : mag;
				if( idx < wStride )
				{
					wDst[idx] = val;
				}
				else
				{
					foaDst[idx - wStride] = val;
				}
			}

			const AcousticGpuProbeStats& src = statsMapped[lp];
			IPLBakeProbeStats& dst = output.outStats[globalProbe];
			dst.escapedRays       = src.escapedRays;
			dst.segments          = src.segments;
			dst.segmentMm         = ( ( uint64 )src.segmentMmHi << 32 ) | ( uint64 )src.segmentMmLo;
			dst.firstEscapeKey    = ( ( uint64 )src.firstEscapeKeyHi << 32 ) | ( uint64 )src.firstEscapeKeyLo;
			dst.escapeOrigin.x    = src.escapeOriginX;
			dst.escapeOrigin.y    = src.escapeOriginY;
			dst.escapeOrigin.z    = src.escapeOriginZ;
			dst.escapeDirection.x = src.escapeDirX;
			dst.escapeDirection.y = src.escapeDirY;
			dst.escapeDirection.z = src.escapeDirZ;
			dst.ceilingPathMm     = ( ( uint64 )src.ceilingPathMmHi << 32 ) | ( uint64 )src.ceilingPathMmLo;
			dst.ceilingRays       = src.ceilingRays;
			dst.reserved0         = 0;
		}

		device->unmapBuffer( state.stagingStatsBuffer );
		device->unmapBuffer( state.stagingHistBuffer );
		device->runGarbageCollection();

		firstProbe += batchCount;
		const int done = firstProbe;
		output.probesDone = done;

		const int total = input.numProbes;
		const int now = Sys_Milliseconds();
		const int step = ( int )( ( int64 )done * 20 / total );
		if( done < total && step > lineStep && now - lineMs >= 1000 )
		{
			const int64 elapsed = now - bakeStartMs;
			const int64 left = ( done > 0 ) ? elapsed * ( total - done ) / done : 0;
			common->Printf( "bakeAcoustics: %i%% %i/%i probes, %i s, about %i s left\n",
							( int )( ( int64 )done * 100 / total ), done, total,
							( int )( elapsed / 1000 ), ( int )( left / 1000 ) );
			lineMs = now;
			lineStep = step;
		}
	}

	output.elapsedSec = ( Sys_Microseconds() - totalStartUs ) * 1e-6;
	return ACOUSTIC_GPU_OK;
}

#else // !( USE_VK && USE_NVRHI )

bool AcousticBakeGpu_Available( bool printWhy )
{
	if( printWhy )
	{
		common->Printf( "bakeAcoustics: GPU unavailable (built without Vulkan/NVRHI); falling back to CPU phonon.dll\n" );
	}
	return false;
}

acousticGpuResult_t AcousticBakeGpu_Run( const acousticGpuInput_t& input, acousticGpuOutput_t& output )
{
	( void )input;
	output.numBins = 0;
	output.probesDone = 0;
	output.batchUsed = 0;
	output.elapsedSec = 0.0;
	AcousticBakeGpu_Available( true );
	return ACOUSTIC_GPU_FALLBACK;
}

#endif // USE_VK && USE_NVRHI

#endif // !DMAP && USE_STEAMAUDIO_BAKE
