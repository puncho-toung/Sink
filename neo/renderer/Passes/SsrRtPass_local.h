/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

===========================================================================
*/

#ifndef __SSRRTPASS_LOCAL_H__
#define __SSRRTPASS_LOCAL_H__

// Pass-private shared declarations for SsrRtPass*.cpp.
// Never include this header from SsrRtPass.h or outside neo/renderer/Passes/SsrRtPass*.cpp.
// INVARIANT: ZERO mutable static variables and ZERO non-inline static functions.

#include <atomic>

class DeviceManager;
class idRenderBackend;

extern DeviceManager* deviceManager;
extern idRenderBackend backEnd;

// ---- External CVars & helpers ----
extern idCVar r_lightScale;
extern idCVar r_emissiveScale;
extern idCVar r_forceShadowMapsOnAlphaTestedSurfaces;
extern idCVar r_ssr;
extern idCVar r_ppr;
extern idCVar r_ssrIdleSkip;
extern idCVar r_ssrTestHitPosition;
extern idCVar r_useAreasConnectedForShadowCulling;
extern idCVar r_aoMicroShadows;
extern idCVar r_probeReflectionDim;

extern void R_LightListBakeRecord( const viewLight_t* vLight, float lightScale, recordLight_t& rec );
extern void RB_GetShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture, float matrix[16] );
extern void RB_BakeTextureMatrixIntoTexgen( idPlane lightProject[3], const float* textureMatrix );

// ---- CVars canonically defined in SsrRtPass.cpp and read across sibling TUs ----
extern idCVar r_ssrRtFallback;
extern idCVar r_ssrRtTlasMode;
extern idCVar r_ssrRtAnim;
extern idCVar r_ssrRtAnimBuildMode;
extern idCVar r_ssrRtAnimOffscreen;
extern idCVar r_ssrRtAnimOffscreenDist;
extern idCVar r_ssrRtAnimLodBias;
extern idCVar r_ssrRtAnimHalfRateDist;
extern idCVar r_ssrRtAnimMaxNewPerFrame;
extern idCVar r_ssrRtPlayerBody;
extern idCVar r_ssrRtAnimProtoCount;

// ---- Cross-thread published atomics (single canonical definition in SsrRtPass.cpp) ----
extern std::atomic<bool>	g_ssrRtPubPassInvalid;
extern std::atomic<bool>	g_ssrRtPubSsrSleeping;
extern std::atomic<uint64>	g_ssrRtPubEpoch;
extern std::atomic<uint64>	g_ssrRtPubWorldKey;
extern std::atomic<uint64>	g_ssrRtPubExecutedSeq;

// Measured in RenderWorld_lightgrid_rays.cpp: Doom's front faces are CCW against Vulkan default CW.
constexpr bool SSR_RT_FRONT_COUNTERCLOCKWISE = true;

// Local blend codes matching ssr_rt_common.inc.hlsl
constexpr int SSR_RT_BLEND_ZERO					= 0;
constexpr int SSR_RT_BLEND_ONE					= 1;
constexpr int SSR_RT_BLEND_OTHER_COLOR			= 2;
constexpr int SSR_RT_BLEND_ONE_MINUS_OTHER_COLOR	= 3;
constexpr int SSR_RT_BLEND_SRC_ALPHA				= 4;
constexpr int SSR_RT_BLEND_ONE_MINUS_SRC_ALPHA	= 5;

// Per-frame frontend model upload budget (after at least 1 model is built)
constexpr int	SSR_RT_MAX_FRAME_BUILD_MODELS		= 16;
constexpr int	SSR_RT_MAX_FRAME_BUILD_TRIS			= 150000;
constexpr int	SSR_RT_MAX_OFFSCREEN_POSES_PER_FRAME = 8;
constexpr int	SSR_RT_ANIM_BLAS_POOL_MAX			= 64;
constexpr uint32	SSR_RT_ANIM_REFIT_INTERVAL			= 30u;
constexpr uint64	SSR_RT_ORPHAN_FLUSH_BYTES			= 32ull * 1024ull * 1024ull;


// =========================================================================
// Frontend/Backend Snapshot Structures
// =========================================================================

struct ssrRtInterEval_t
{
	idImage*	bump;
	idImage*	diffuse;
	idImage*	specular;
	bool		isSsr;
	uint32		interFlags;		// WP-BC7-SLOTS: extra rtInter_t images[3] bits ( SSR_RT_INTER_SCALAR_METALLIC | metal8 << 8 ), or 0
	idVec4		vertexColor;
	idVec4		bumpS;
	idVec4		bumpT;
	idVec4		diffuseS;
	idVec4		diffuseT;
	idVec4		specularS;
	idVec4		specularT;
	idVec4		diffuseColor;
	idVec4		specularColor;
};

struct ssrRtAlphaEval_t
{
	idImage*	image;
	uint32		samplerCode;
	idVec4		s;
	idVec4		t;
	idVec4		parms;		// x = alphaTestRef, y = stage alpha, z = override max dim (0 = use uploaded texture dim)
};

struct ssrRtStageEval_t
{
	idImage*	image;
	idImage*	specImage;
	uint32		blendWord;
	uint32		samplerCode;
	uint32		flags;		// SSR_RT_STAGE_CUBE / SSR_RT_STAGE_EMISSIVE
	uint32		maskMode;
	float		emissiveScale;
	float		maskStrength;
	idVec4		s;
	idVec4		t;
	idVec4		color;
	idVec4		vertexColor;
	idVec4		cube;
};

struct ssrRtDualLayerEval_t
{
	idImage*	bump;
	idImage*	diffuse;
	idImage*	specular;
	bool		blendFromRed;
	float		heightSharpness;
	float		heightBias;
	idVec4		bumpS;
	idVec4		bumpT;
	idVec4		diffuseS;
	idVec4		diffuseT;
	idVec3		diffuseColor;
	idVec3		specularColor;
};

struct ssrRtSurfaceEval_t
{
	uint32					flags;		// SSR_RT_SURF_*
	uint32					spectrum;
	bool					isDynamic;
	bool					hasAlpha;
	ssrRtAlphaEval_t		alpha;
	bool					hasDualLayer;
	ssrRtDualLayerEval_t	dualLayer;
	uint32					firstInter;
	uint32					numInter;
	uint32					firstStage;
	uint32					numStages;
	float					decalRoughness;
};

struct ssrRtBucketBuild_t
{
	idList<idVec3, TAG_RENDER>		posVerts;
	idList<rtVertex_t, TAG_RENDER>	verts;
	idList<rtSkinVert_t, TAG_RENDER> skinVerts;
	idList<uint32, TAG_RENDER>		indexes;
	idList<uint32, TAG_RENDER>		triVerts;
	idList<idVec4, TAG_RENDER>		tris;
	idBounds						localBounds;
	idList<uint32, TAG_RENDER>		localSurfaces;
	bool							twoSided;
	bool							isAlpha;
	bool							drawn;
	bool							caster;
	bool							isDecal;
};

struct ssrRtModelPayload_t
{
	uint64									modelId;
	uint32									geomGen;
	const idMaterial*						customShader;
	const idDeclSkin*						customSkin;
	bool									isAnimated;
	bool									hasAnyGeometry;
	uint64									singleSurfAmbientCache = 0;
	ssrRtBucketBuild_t						buckets[SSR_RT_NUM_BUCKETS];
	idList<ssrRtSurfaceEval_t, TAG_RENDER>	surfaces;
	idList<ssrRtInterEval_t, TAG_RENDER>	inters;
	idList<ssrRtStageEval_t, TAG_RENDER>	stages;
};

struct ssrRtPayloadBox_t
{
	std::atomic<ssrRtModelPayload_t*>	ptr;
	ssrRtPayloadBox_t*					frameNext;
};

struct ssrRtGridAreaSnapshot_t
{
	idVec4		origin;
	idVec4		size;
	idVec4		bounds;
	idVec4		tile;
	idImage*	bakedImage;
	bool		valid;
};

struct ssrRtInstSnapshot_t
{
	uint64				modelId;
	uint32				geomGen;
	const idMaterial*	customShader;
	const idDeclSkin*	customSkin;
	uint32				areaIndex;
	uint32				suppressShadowInLightID;
	uint32				firstInstArea;
	uint32				numInstAreas;
	uint32				firstDynSurfMap;
	uint32				numDynSurfMap;
	idVec4				modelToWorld[3];
	bool				noShadow;
	bool				isAnimated;
	int					entityUniqueId;
	uint32				firstJoint;
	uint32				numJoints;
	uint64				poseHash;
	float				distToEyeSq;
};

struct ssrRtLightSnapshot_t
{
	rtLight_t	data;
	idImage*	projImage;
	idImage*	falloffImage;
	bool		isEmitter;
	int			recordUniqueId;
};

struct ssrRtView_t
{
	uint64							worldKey;
	int								worldSerial;
	bool							decalBrushBlendActive;
	uint64							gatherSeq;
	float							ambientScale;
	uint32							lightAreaWords;
	ssrRtPayloadBox_t**				newPayloads;
	int								numNewPayloads;
	ssrRtGridAreaSnapshot_t*		gridAreas;
	int								numGridAreas;
	ssrRtInstSnapshot_t*			instances;
	int								numInstances;
	ssrRtLightSnapshot_t*			lights;
	int								numLights;
	int								numBlendLights;
	uint32*							lightAreas;
	uint32*							instAreas;
	int								numInstAreas;
	uint32*							dynSurfMap;
	int								numDynSurfMap;
	ssrRtSurfaceEval_t*				dynSurfaces;
	int								numDynSurfaces;
	ssrRtInterEval_t*				dynInters;
	int								numDynInters;
	ssrRtStageEval_t*				dynStages;
	int								numDynStages;
	idJointMat*						animJoints;
	int								numAnimJoints;
};

// ---- Pure stateless inline helpers ----
template< typename T, memTag_t TAG >
static ID_INLINE void SsrRtReserve( idList<T, TAG>& list, int needed )
{
	if( needed > list.NumAllocated() )
	{
		const int grown = Max( needed, Max( list.NumAllocated() * 2, 64 ) );
		list.Resize( grown );
	}
	list.SetNum( needed );
}

static ID_INLINE int SsrRtHashModelKey( uint64 modelId, uint32 geomGen, const idMaterial* customShader, const idDeclSkin* customSkin )
{
	const uint64 a = modelId * 0x9E3779B97F4A7C15ull;
	const uint64 b = ( uint64 )geomGen * 0xBF58476D1CE4E5B9ull;
	const uint64 c = ( uint64 )( uintptr_t )customShader ^ ( ( uint64 )( uintptr_t )customSkin << 17 );
	const uint64 h = a ^ b ^ c ^ ( c >> 29 );
	return ( int )( ( h ^ ( h >> 32 ) ) & 0x7FFFFFFFull );
}

static ID_INLINE int SsrRtHashImagePtr( const idImage* img )
{
	const uintptr_t p = ( uintptr_t )img;
	return ( int )( ( ( p >> 4 ) ^ ( p >> 20 ) ) & 0x7FFFFFFFull );
}

static ID_INLINE int SsrRtHashIntKey( int key )
{
	return ( int )( ( ( uint32 )key * 2654435761u ) & 0x7FFFFFFFu );
}

static ID_INLINE uint32 SsrRtNextPow2( uint32 v )
{
	if( v <= 1u )
	{
		return 1u;
	}
	v--;
	v |= v >> 1u;
	v |= v >> 2u;
	v |= v >> 4u;
	v |= v >> 8u;
	v |= v >> 16u;
	return v + 1u;
}

static ID_INLINE nvrhi::BufferHandle RtCreateStructBuffer( nvrhi::IDevice* device, const char* name, uint64 elementCount, uint32 stride )
{
	nvrhi::BufferDesc desc;
	desc.byteSize = Max( elementCount * ( uint64 )stride, ( uint64 )Max( stride, 64u ) );
	desc.structStride = stride;
	desc.debugName = name;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	return device->createBuffer( desc );
}

// ---- Cross-TU internal helper prototypes ----
void SsrRtPass_SetPendingCachedWorld( uint64 worldKey );
void SsrRtFillInter( const ssrRtInterEval_t& isrc, uint32 bumpIdx, uint32 diffIdx, uint32 specIdx, idImage* liveBumpImage, idImage* liveDiffImage, rtInter_t& idst );
void SsrRtFillDualLayer( const ssrRtDualLayerEval_t& dl, uint32 bumpBIdx, uint32 diffBIdx, uint32 specBIdx, idImage* bumpBImg, idImage* diffBImg, const idImage* specBImg, const idImage* specAImg, rtDualLayer_t& ddst );

#endif // __SSRRTPASS_LOCAL_H__
