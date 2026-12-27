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
#ifndef RENDERER_PASSES_SSR_RT_PASS_H_
#define RENDERER_PASSES_SSR_RT_PASS_H_

#include "SsrPass.h"

struct viewDef_t;
class idRenderWorldLocal;
class idRenderModel;
class idMaterial;
class idDeclSkin;
class idImage;

// Mirrors of shaders/builtin/rt/ssr_rt_common.inc.hlsl
static const uint32 SSR_RT_MASK_OPAQUE			= 0x01u;
static const uint32 SSR_RT_MASK_ALPHA			= 0x02u;
static const uint32 SSR_RT_MASK_CASTER			= 0x04u;
static const uint32 SSR_RT_MASK_DECAL			= 0x08u;

static const uint32 SSR_RT_SURF_TWO_SIDED		= ( 1u << 17 );
static const uint32 SSR_RT_SURF_SKY				= ( 1u << 18 );
static const uint32 SSR_RT_SURF_RECEIVES_LIGHT	= ( 1u << 19 );

// Bit 31 set in rtInstanceData_t::extra.y and t_DynSurfMap entries to select dynamic tables
static const uint32 SSR_RT_DYN_BIT				= 0x80000000u;
// Bit 31 set in rtInstanceData_t::extra[3] when the instance's bucket actually contains a live alpha-tested surface
static const uint32 SSR_RT_INST_IS_ALPHA		= 0x80000000u;
// Bit 31 set in rtInstanceData_t::meta[1] when the instance reads skinned vertices from t_AnimVertexes (t37) and computes worldGeomN on the fly
static const uint32 SSR_RT_ANIM_VERT_BIT		= 0x80000000u;
// WP-SK2: bit 30 set in rtInstanceData_t::meta[1] when the instance reads pre-skinned 32 B vertices from t_PreSkinVertexes (t41)
static const uint32 RT_PRESKIN_VERT_BIT			= 0x40000000u;
static const uint32 RT_VERT_INDEX_MASK			= 0x3FFFFFFFu;

static const uint32 SSR_RT_INTER_SSR			= 2u;
static const uint32 SSR_RT_INTER_DIFFUSE_BC7	= 4u;	// the diffuse is BC7_SRGB: hardware-linearized RGB, no YCoCg decode / sRGB conversion
// WP-BC7-SLOTS ( Stage 2 ): the material's RMAO.g is not metalness ( `metallic` keyword or specSlot sheen / sss / clearcoat ):
// metal is the 8-bit scalar in bits 8..15 of the same word ( ( images.w >> 8 ) & 255 ) / 255. Bits 0, 3 and 8..15 were free
static const uint32 SSR_RT_INTER_SCALAR_METALLIC	= 8u;
static const uint32 SSR_RT_STAGE_CUBE			= ( 1u << 12 );
static const uint32 SSR_RT_STAGE_EMISSIVE		= ( 1u << 13 );

static const uint32 SSR_RT_LIGHT_SHADOWS		= ( 1u << 0 );
static const uint32 SSR_RT_LIGHT_PARALLEL		= ( 1u << 1 );
static const uint32 SSR_RT_LIGHT_AMBIENT		= ( 1u << 2 );
static const uint32 SSR_RT_LIGHT_MATRIX			= ( 1u << 3 );
static const uint32 SSR_RT_LIGHT_POINT			= ( 1u << 4 );
static const uint32 SSR_RT_LIGHT_NOSPECULAR		= ( 1u << 5 );
static const uint32 SSR_RT_LIGHT_EMITTER		= ( 1u << 6 );
static const uint32 SSR_RT_LIGHT_BLEND			= ( 1u << 7 );
static const uint32 SSR_RT_LIGHT_BOUNCE_NOSPEC	= ( 1u << 8 );

static const uint32 SSR_RT_NO_INDEX				= 0xFFFFFFFFu;
static const uint32 SSR_RT_AREA_NONE			= 0xFFFFu;

static const int SSR_RT_NUM_BUCKETS				= 18;
static const int SSR_RT_CUBE_SLOTS				= 4;
static const int SSR_RT_MAX_LIGHTS				= 256;
static const int SSR_RT_MAX_BLEND_LIGHTS		= 64;
static const uint32 SSR_RT_MAX_BINDLESS			= 8192u;
static const int SSR_RT_RING_SLOTS				= NUM_FRAME_DATA * 2;
static const int SSR_RT_FOG_SLOTS				= 2;

struct ssrRtConstants_t
{
	idVec4	rtParms0;		// x = maxRoughness, y = confThreshold, z = maxRayDist, w = debugMode
	idVec4	rtParms1;		// x = rayBiasMin, y = shadowBias, z = ambientFallback, w = ambientScale (R_LightScaleForView * r_forceAmbient)
	idVec4	renderOrigin;	// xyz = viewDef->renderOrigin, w = emissiveScale
	uint32	counts[4];		// x = numLights, y = numGridAreas, z = maxMissPixels, w = numSkyCubes
	uint32	counts2[4];		// x = numBlendLights, y = lightAreaWords, z = numOpaquePlanes, w = hasDecals (1/0)
	idVec4	fogFallback0;	// x = heightSigmaT, y = heightTopWorldZ, z = invHeightFalloff, w = globalSigmaT
	idVec4	fogFallback1;	// xyz = ambientL0 * effectiveAlbedo, w = 1 when analytic fallback active
	idVec4	probeParms0;	// x = lightScale, y = probeBlend0, z = probeBlend1, w = probeBlend2
	idVec4	probeParms1;	// x = probeFarDist, y = useLightGrid (1/0), z = probeNormalize (1/0), w = multiBounceAO (1/0)
	idVec4	probePos[3];	// viewDef->probePositionsRel[0..2]
	idVec4	probeSh[9];		// viewDef->shIrradiance[0..8]
	idVec4	pprPlanes[8];	// opaquePlanes[0..min(n,8)-1] normal.xyz + dist in .w
	idVec4	shadeParms;		// x = aoMicroShadowStrength, y = depthCubeActive (1/0), z = decalNormalsStrength (0 when off), w = flags: 1 shades a hit as the eye sees it ( r_ssrRtEyeShade ), 2 the colour chain is bound ( r_ssrRtScreenBounce ), 4 shadow atlases are bound ( r_ssrRtShadowAtlas )
	idVec4	decalBoundsMin;	// xyz = world-rel min of active decal instances, w = reserved
	idVec4	decalBoundsMax;	// xyz = world-rel max of active decal instances, w = reserved
	idVec4	shadowBias;		// x = sunBiasScale, y = regBiasScale, z = numCascades (0 when atlas disabled), w = sunFade
	idVec4	shadowFilter;	// x = desiredSamples, y = invAtlasSize, z = invCacheSize, w = jitterScale
	idVec4	pbrScaleParms;	// x = r_specularScale, y = r_roughnessScale, zw = reserved
};
static_assert( sizeof( ssrRtConstants_t ) == 560, "ssrRtConstants_t size mismatch" );

struct rtLightCull_t
{
	idVec4	boundsMin;
	idVec4	boundsMax;
	uint32	meta[4];		// x = RT_LIGHT_* | (spectrum << 16), y = lightAreaWord0 (areas 0..31; ~0u when empty), zw = reserved
};
static_assert( sizeof( rtLightCull_t ) == 48, "rtLightCull_t size mismatch" );

struct rtInstanceData_t
{
	uint32	meta[4];			// x = firstTriangle, y = firstVertex, z = areaIndex (low 16) | (singleArea << 16), w = suppressLightId (full 32-bit)
	uint32	extra[4];			// x = staticSurfaceBase, y = dynSurfMapOffset | SSR_RT_DYN_BIT (if dynamic), z = firstInstArea, w = numInstAreas | SSR_RT_INST_IS_ALPHA
	idVec4	modelToWorld[3];	// 3x4 affine transform relative to viewDef->renderOrigin
};
static_assert( sizeof( rtInstanceData_t ) == 80, "rtInstanceData_t size mismatch" );

struct rtVertex_t
{
	idVec3	pos;
	uint32	color;
	idVec4	normalS;
	idVec4	tangentT;
	idVec4	bitangent;
};
static_assert( sizeof( rtVertex_t ) == 64, "rtVertex_t size mismatch" );

struct rtSkinVert_t
{
	idVec3	pos;
	uint32	jointsPacked;
	idVec4	normalS;
	idVec4	tangentT;
	uint32	weightsPacked;
	float	bitangentSign;
	uint32	pad0;
	uint32	pad1;
};
static_assert( sizeof( rtSkinVert_t ) == 64, "rtSkinVert_t size mismatch" );

struct rtSkinJob_t
{
	uint32	dispatchStart;
	uint32	srcFirstVert;
	uint32	dstFirstVert;
	uint32	vertCount;
	uint32	jointFloat4Off;
	uint32	pad0;
	uint32	pad1;
	uint32	pad2;
};
static_assert( sizeof( rtSkinJob_t ) == 32, "rtSkinJob_t size mismatch" );

struct rtSurface_t
{
	uint32	info[4];		// x = firstInter, y = numInter | RT_SURF_*, z = alphaIndex, w = firstStage
	uint32	extra[4];		// x = numStages, y = spectrum, z = dualLayerIndex (SSR_RT_NO_INDEX = none), w = decalRoughness float bits (< 0 = none)
};
static_assert( sizeof( rtSurface_t ) == 32, "rtSurface_t size mismatch" );

struct rtDualLayer_t
{
	uint32	images[4];		// x = bumpB, y = diffB, z = specB, w = dlFlags | packed maxDim log2 & maxMip for diffB/bumpB
	idVec4	bumpS;
	idVec4	bumpT;
	idVec4	diffuseS;
	idVec4	diffuseT;
	idVec4	diffuseColor;	// xyz = Layer-B diffuseColor, w = heightSharpness
	idVec4	specularColor;	// xyz = Layer-B specularColor, w = heightBias
};
static_assert( sizeof( rtDualLayer_t ) == 112, "rtDualLayer_t size mismatch" );

struct rtInter_t
{
	uint32	images[4];
	idVec4	vertexColor;	// x = modulate, y = add, z = diffMaxDim, w = bumpMaxDim
	idVec4	bumpS;
	idVec4	bumpT;
	idVec4	diffuseS;
	idVec4	diffuseT;
	idVec4	specularS;
	idVec4	specularT;
	idVec4	diffuseColor;	// rgb = diffuseColor, w = diffMaxMip
	idVec4	specularColor;	// rgb = specularColor, w = bumpMaxMip
};
static_assert( sizeof( rtInter_t ) == 160, "rtInter_t size mismatch" );

struct rtAlpha_t
{
	uint32	image[4];
	idVec4	s;
	idVec4	t;
	idVec4	parms;
};
static_assert( sizeof( rtAlpha_t ) == 64, "rtAlpha_t size mismatch" );

struct rtStage_t
{
	uint32	image[4];
	idVec4	s;
	idVec4	t;
	idVec4	color;
	idVec4	vertexColor;
	idVec4	cube;
};
static_assert( sizeof( rtStage_t ) == 96, "rtStage_t size mismatch" );

struct rtGridArea_t
{
	idVec4	origin;
	idVec4	size;
	idVec4	bounds;
	idVec4	tile;
	idVec4	texSize;
	uint32	image[4];
};
static_assert( sizeof( rtGridArea_t ) == 96, "rtGridArea_t size mismatch" );

struct rtLight_t
{
	idVec4	originInvRadiusSq;
	idVec4	color;
	idVec4	spotDir;
	uint32	meta[4];
	idVec4	boundsMin;
	idVec4	boundsMax;
	idVec4	lightProject[4];
	idVec4	volumeS;
	idVec4	volumeT;
	idVec4	emitter[3];
};
static_assert( sizeof( rtLight_t ) == 240, "rtLight_t size mismatch" );

struct ssrRtBuiltKey_t
{
	uint64				modelId;
	uint32				geomGen;
	const idMaterial*	customShader;
	const idDeclSkin*	customSkin;
};

struct ssrRtModelPayload_t;

enum ssrRtProfileZone_t
{
	SSR_RT_ZONE_HIZ_TRACE = 0,
	SSR_RT_ZONE_BLAS_STATIC,
	SSR_RT_ZONE_TLAS,
	SSR_RT_ZONE_CLASSIFY,
	SSR_RT_ZONE_MISS,
	SSR_RT_ZONE_SKIN,
	SSR_RT_ZONE_BLAS_ANIM,
	SSR_RT_ZONE_COUNT
};

class SsrRtPass
{
public:
	SsrRtPass( nvrhi::IDevice* device );
	~SsrRtPass();

	static void	SetDeviceSupported( bool supported );
	static bool	IsDeviceSupported();
	static bool	ScreenBounceEnabled();
	static void	BeginBackendFrame( SsrRtPass* pass, int frameIndex, bool featureEnabled );
	static void	QueueInvalidateWorld( const idRenderWorldLocal* world );
	static void	QueueInvalidateImages();
	static void	QueueInvalidateModel( uint64 modelId, uint32 geomGen );

	bool	IsValid() const { return m_Valid; }
	bool	PrebuildNewModels( nvrhi::ICommandList* commandList, const viewDef_t* viewDef );
	bool	Execute( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, SsrPass* ssrPass, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* fogVolume, nvrhi::ITexture* fogResolved, int frameIndex, bool chainWhole, int planarRayLevel );
	void	ProfileZoneBegin( nvrhi::ICommandList* commandList, ssrRtProfileZone_t zone );
	void	ProfileZoneEnd( nvrhi::ICommandList* commandList, ssrRtProfileZone_t zone );

	void	InvalidateWorld( bool waitIdle = false );
	void	InvalidateWorldDeferred( int retireSlot );
	bool	HasLiveRingState() const;
	void	InvalidateImages( bool waitIdle = false );
	void	InvalidateModel( uint64 modelId, uint32 geomGen, int retireSlot = 0 );
	void	ClearSsrSetCache( bool waitIdle = true );
	void	ReleaseFrameResources( bool waitIdle = false );
	void	ResetPipelines();

	uint64	GetCacheEpoch() const { return m_CacheEpoch; }
	uint64	GetCachedWorldKey() const { return m_CachedWorldKey; }
	int		GetCachedWorldSerial() const { return m_CachedWorldSerial; }
	uint64	GetLastExecutedSeq() const { return m_LastExecutedSeq; }
	void	DrainBuiltKeys( idList<ssrRtBuiltKey_t, TAG_RENDER>& out );

private:
	struct rtModelBucket_t
	{
		nvrhi::rt::AccelStructHandle	blas;
		nvrhi::BufferHandle				blasIndexBuf;	// kept for animated buckets only; static build inputs are retired post-build
		idBounds						localBounds;
		idList<uint32, TAG_RENDER>		localSurfaces;
		uint32							firstTriangle;
		uint32							firstVertex;
		uint32							animLocalVertOffset;
		uint32							vertCount;
		uint32							triCount;
		bool							valid;
		bool							twoSided;
		bool							isAlpha;
		bool							drawn;
		bool							caster;
		bool							isDecal;
	};

	struct rtModelEntry_t
	{
		uint64					modelId;
		uint32					geomGen;
		const idMaterial*		customShader;
		const idDeclSkin*		customSkin;
		uint32					firstSurface;
		uint32					numSurfaces;
		uint32					poolInters;
		uint32					poolAlphas;
		uint32					poolStages;
		uint32					poolDualLayers;
		rtModelBucket_t			buckets[SSR_RT_NUM_BUCKETS];
		uint32					totalAnimVerts;
		uint64					singleSurfAmbientCache = 0;
		bool					isAnimated;
		bool					hasAnyGeometry;
	};

	struct rtAnimSpan_t
	{
		uint32	start;
		uint32	count;
		uint64	bufGen;
	};

	struct rtAnimBlasPoolEntry_t
	{
		nvrhi::rt::AccelStructHandle	blas;
		uint32							capTris;
		uint32							capVerts;
		int								buildMode;
		bool							isAlpha;
	};

	struct rtAnimEntityBucket_t
	{
		int								bucketIdx;
		nvrhi::rt::AccelStructHandle	blas[NUM_FRAME_DATA];
		uint32							capTris;
		uint32							capVerts;
		uint32							triCount;
		uint32							vertCount;
		bool							isAlpha;
		bool							blasBuilt[NUM_FRAME_DATA];
		bool							blasPreSkinned[NUM_FRAME_DATA];
		uint32							refitCount[NUM_FRAME_DATA];
	};

	struct rtAnimEntity_t
	{
		int										entityUniqueId;
		uint64									modelId;
		uint32									geomGen;
		const idMaterial*						customShader;
		const idDeclSkin*						customSkin;
		int										buildMode;
		uint32									totalAnimVerts;
		uint32									vertBase[NUM_FRAME_DATA];
		bool									hasVertBase[NUM_FRAME_DATA];
		int										activeSubSlot;
		bool									activeUsesPreSkin;
		uint32									preSkinVertBase[NUM_FRAME_DATA];
		int										preSkinPoolSlot[NUM_FRAME_DATA];
		uint64									preSkinPoolGen;
		uint64									poseHash;
		int										lastUsedFrame;
		int										lastUpdatedFrame;
		bool									forceRebuild;
		idList<rtAnimEntityBucket_t, TAG_RENDER> buckets;
	};

	void			ReadProfileQueries( int frameIndex );
	bool			EnsurePipelines();
	uint32			RegisterImage( idImage* image, idImage* fallback, nvrhi::ICommandList* commandList, bool strictFallback );
	int				RegisterCube( idImage* image, nvrhi::ICommandList* commandList );
	int				FindCachedModel( uint64 modelId, uint32 geomGen, const idMaterial* customShader, const idDeclSkin* customSkin ) const;
	rtModelEntry_t*	BuildModelFromPayload( const ssrRtModelPayload_t& payload, nvrhi::ICommandList* commandList, int retireSlot );
	void			RetireRetiredSlot( int slot );
	bool			UploadScenePools( nvrhi::ICommandList* commandList );
	bool			EnsureSkinSrcUploaded( nvrhi::ICommandList* commandList, int slot );
	bool			EnsurePerFrameBuffers( uint32 maxMissPixels, uint32 instCount, uint32 lightCount, uint32 gridAreaCount,
										   uint32 dynMapCount, uint32 dynSurfCount, uint32 dynInterCount, uint32 dynAlphaCount, uint32 dynStageCount,
										   uint32 dynDualLayerCount, uint32 lightAreaCount, uint32 instAreaCount, int slot );
	void			UpdateBindlessSlot( int slot );
	void			RetireBuffer( int slot, nvrhi::BufferHandle& buf );
	void			RetireAccelStruct( int slot, nvrhi::rt::AccelStructHandle& as );
	void			RetireBindingSet( int slot, nvrhi::BindingSetHandle& bs );
	uint32			AllocAnimVertSpan( uint32 count );
	void			FreeAnimVertSpan( uint32 start, uint32 count );
	nvrhi::rt::AccelStructHandle	AcquireAnimBlas( uint32 triCount, uint32 vertCount, int buildMode, bool isAlpha, uint32& outCapTris, uint32& outCapVerts );
	void			ReleaseAnimBlas( int retireSlot, nvrhi::rt::AccelStructHandle& blas, uint32 capTris, uint32 capVerts, int buildMode, bool isAlpha );
	void			RetireAnimEntity( int retireSlot, rtAnimEntity_t* ent, bool poolBlas );
	rtAnimEntity_t*	FindAnimEntity( int entityUniqueId ) const;
	void			RebuildAnimEntityHash();
	void			ProcessAnimatedEntities( nvrhi::ICommandList* commandList, const ssrRtView_t* rtView, int frameIndex, int baseSlot, int slot, bool firstExecInFrame );

	nvrhi::IDevice*					m_Device;
	bool							m_Valid;
	bool							m_InExecute;
	uint32							m_MaxBindless;
	uint64							m_CacheEpoch;
	uint64							m_LastExecutedSeq;
	int								m_FrameExecIndex;
	int								m_FrameExecSeq;

	// Pipelines & layouts
	nvrhi::ShaderHandle				m_ClassifyShader;
	nvrhi::ShaderHandle				m_FinalizeShader;
	nvrhi::ShaderHandle				m_MissShader;
	nvrhi::ShaderHandle				m_SkinShader;
	nvrhi::BindingLayoutHandle		m_ClassifyLayout;
	nvrhi::BindingLayoutHandle		m_FinalizeLayout;
	nvrhi::BindingLayoutHandle		m_MissLayout;
	nvrhi::BindingLayoutHandle		m_TableLayout;
	nvrhi::BindingLayoutHandle		m_SkinLayout;
	nvrhi::ComputePipelineHandle	m_ClassifyPipeline;
	nvrhi::ComputePipelineHandle	m_FinalizePipeline;
	nvrhi::ComputePipelineHandle	m_MissPipeline;
	nvrhi::ComputePipelineHandle	m_SkinPipeline;

	// Samplers & fallback textures
	nvrhi::SamplerHandle			m_MaterialSampler;
	nvrhi::SamplerHandle			m_LightBorderSampler;
	nvrhi::SamplerHandle			m_LinearClampSampler;
	nvrhi::SamplerHandle			m_ZeroAlphaSampler;
	nvrhi::SamplerHandle			m_ShadowCompareSampler;
	nvrhi::BufferHandle				m_DummyShadowRowsBuf;
	nvrhi::TextureHandle			m_DummyCube;
	nvrhi::TextureHandle			m_DummyDebug;
	nvrhi::TextureHandle			m_DummyShadowTex;
	bool							m_DummyCubeInitialized;
	bool							m_DummyShadowInitialized;

	// Shared buffers
	nvrhi::BufferHandle				m_RtConstants;
	nvrhi::BufferHandle				m_IndirectArgs;
	nvrhi::BufferHandle				m_MissCounter;
	nvrhi::BufferHandle				m_MissList;
	uint32							m_MissListCapacity;
	nvrhi::BufferHandle				m_SkinConstBuf;
	nvrhi::BindingSetHandle			m_SkinSet[NUM_FRAME_DATA];
	void*							m_SkinSetKeys[NUM_FRAME_DATA][5];

	// Classify & finalize binding sets (per stereo/ring slot for classify)
	nvrhi::BindingSetHandle			m_ClassifySet[SSR_RT_RING_SLOTS];
	void*							m_ClassifyInputs[SSR_RT_RING_SLOTS][7]; // hiZ, normals, resolved, trace, debug, ssrConstBuf, missList
	nvrhi::BindingSetHandle			m_FinalizeSet;

	// Pooled static attribute buffers + incremental upload watermarks
	idList<rtVertex_t, TAG_RENDER>	m_Verts;
	idList<uint32, TAG_RENDER>		m_TriVerts;
	idList<idVec4, TAG_RENDER>		m_Tris;
	idList<rtSurface_t, TAG_RENDER>	m_Surfaces;
	idList<rtInter_t, TAG_RENDER>	m_Inters;
	idList<rtAlpha_t, TAG_RENDER>		m_Alphas;
	idList<rtStage_t, TAG_RENDER>		m_Stages;
	idList<rtDualLayer_t, TAG_RENDER>	m_DualLayers;
	uint32							m_VertUploaded;
	uint32							m_TriVertUploaded;
	uint32							m_TriUploaded;
	uint32							m_SurfaceUploaded;
	uint32							m_InterUploaded;
	uint32							m_AlphaUploaded;
	uint32							m_StageUploaded;
	uint32							m_DualLayerUploaded;
	uint64							m_OrphanedBytes;
	uint64							m_TotalPoolBytes;

	nvrhi::BufferHandle				m_VertBuf;
	nvrhi::BufferHandle				m_TriVertBuf;
	nvrhi::BufferHandle				m_TriBuf;
	nvrhi::BufferHandle				m_SurfaceBuf;
	nvrhi::BufferHandle				m_InterBuf;
	nvrhi::BufferHandle				m_AlphaBuf;
	nvrhi::BufferHandle				m_StageBuf;
	nvrhi::BufferHandle				m_DualLayerBuf;
	idList<rtSkinVert_t, TAG_RENDER> m_SkinSrcVerts;
	uint32							m_SkinSrcUploaded;
	bool							m_SkinSrcDirty;
	nvrhi::BufferHandle				m_SkinSrcBuf;
	uint32							m_SkinSrcCap;
	uint32							m_VertCap;
	uint32							m_TriVertCap;
	uint32							m_TriCap;
	uint32							m_SurfaceCap;
	uint32							m_InterCap;
	uint32							m_AlphaCap;
	uint32							m_StageCap;
	uint32							m_DualLayerCap;

	// Animated RT skinning output pool, per-frame uploads, entity table, and BLAS pool
	nvrhi::BufferHandle				m_AnimVertBuf;
	uint32							m_AnimVertCap;
	uint32							m_AnimVertHighWater;
	uint64							m_AnimVertBufGen;
	idList<rtAnimSpan_t, TAG_RENDER> m_AnimVertFree;
	idList<rtAnimSpan_t, TAG_RENDER> m_RetiredAnimSpans[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_AnimJointBuf[NUM_FRAME_DATA];
	uint32							m_AnimJointCap[NUM_FRAME_DATA];
	nvrhi::BufferHandle				m_SkinJobBuf[NUM_FRAME_DATA];
	uint32							m_SkinJobCap[NUM_FRAME_DATA];
	nvrhi::BufferHandle				m_SkinGroupBuf[NUM_FRAME_DATA];
	uint32							m_SkinGroupCap[NUM_FRAME_DATA];
	idList<rtAnimEntity_t*, TAG_RENDER>	m_AnimEntities;
	idHashIndex						m_AnimEntityHash;
	idList<rtAnimBlasPoolEntry_t, TAG_RENDER> m_AnimBlasPool;
	idList<rtAnimBlasPoolEntry_t, TAG_RENDER> m_PendingPoolBlas[SSR_RT_RING_SLOTS];
	uint64							m_AnimUpdateEpoch;
	int								m_LastAnimBuildMode;

	// Model cache & world tracking
	uint64							m_CachedWorldKey;
	int								m_CachedWorldSerial;
	bool							m_CachedDecalBrushBlend;
	idList<rtModelEntry_t*, TAG_RENDER> m_ModelCache;
	idHashIndex						m_ModelHash;
	idList<ssrRtBuiltKey_t, TAG_RENDER> m_BuiltKeys;

	// Image & sky cube registry
	idList<idImage*, TAG_RENDER>	m_Images;
	idHashIndex						m_ImageHash;
	idList<idImage*, TAG_RENDER>	m_SkyCubes;
	uint64							m_ImageGen;
	idList<nvrhi::ITexture*, TAG_RENDER> m_FrameUavTexes;

	// Ring buffers (NUM_FRAME_DATA * 2 for stereo/double-eye isolation within a frame)
	uint64							m_BlasEpoch;
	nvrhi::rt::AccelStructHandle	m_Tlas[SSR_RT_RING_SLOTS];
	nvrhi::rt::AccelStructBuildFlags m_TlasBuildFlags[SSR_RT_RING_SLOTS];
	uint32							m_TlasCapacity[SSR_RT_RING_SLOTS];
	uint64							m_TlasBlasEpoch[SSR_RT_RING_SLOTS];
	uint64							m_TlasAnimEpoch[SSR_RT_RING_SLOTS];
	idList<nvrhi::rt::InstanceDesc, TAG_RENDER> m_TlasInstCache[SSR_RT_RING_SLOTS];
	bool							m_TlasBuilt[SSR_RT_RING_SLOTS];

	// Stage 0 per-subpass GPU timer queries (lazy-allocated when r_ssrRtProfile 1)
	nvrhi::TimerQueryHandle			m_ProfileQueries[NUM_FRAME_DATA][SSR_RT_ZONE_COUNT];
	bool							m_ProfileUsed[NUM_FRAME_DATA][SSR_RT_ZONE_COUNT];
	bool							m_ProfileOpen[SSR_RT_ZONE_COUNT];
	int								m_ProfileFrame[NUM_FRAME_DATA];
	int								m_ProfileFrameSlot;
	nvrhi::BufferHandle				m_InstanceBuf[SSR_RT_RING_SLOTS];
	uint32							m_InstanceCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_LightBuf[SSR_RT_RING_SLOTS];
	uint32							m_LightCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_LightCullBuf[SSR_RT_RING_SLOTS];
	uint32							m_LightCullCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_GridAreaBuf[SSR_RT_RING_SLOTS];
	uint32							m_GridAreaCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_DynSurfMapBuf[SSR_RT_RING_SLOTS];
	uint32							m_DynSurfMapCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_DynSurfaceBuf[SSR_RT_RING_SLOTS];
	uint32							m_DynSurfaceCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_DynInterBuf[SSR_RT_RING_SLOTS];
	uint32							m_DynInterCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_DynAlphaBuf[SSR_RT_RING_SLOTS];
	uint32							m_DynAlphaCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_DynStageBuf[SSR_RT_RING_SLOTS];
	uint32							m_DynStageCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_DynDualLayerBuf[SSR_RT_RING_SLOTS];
	uint32							m_DynDualLayerCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_LightAreaBuf[SSR_RT_RING_SLOTS];
	uint32							m_LightAreaCap[SSR_RT_RING_SLOTS];
	nvrhi::BufferHandle				m_InstAreaBuf[SSR_RT_RING_SLOTS];
	uint32							m_InstAreaCap[SSR_RT_RING_SLOTS];

	nvrhi::DescriptorTableHandle	m_BindlessTable[SSR_RT_RING_SLOTS];
	idList<nvrhi::TextureHandle, TAG_RENDER> m_TableTex[SSR_RT_RING_SLOTS];
	uint64							m_TableGen[SSR_RT_RING_SLOTS];
	int								m_TableMaxWritten[SSR_RT_RING_SLOTS];

	nvrhi::BindingSetHandle			m_MissBindingSet[SSR_RT_RING_SLOTS][SSR_RT_FOG_SLOTS];
	void*							m_MissSetKeys[SSR_RT_RING_SLOTS][SSR_RT_FOG_SLOTS][47];
	uint64							m_MissSetPreSkinGen[SSR_RT_RING_SLOTS][SSR_RT_FOG_SLOTS];
	uint32							m_MissSetStamp[SSR_RT_RING_SLOTS][SSR_RT_FOG_SLOTS];
	uint32							m_MissSetStampSeq;

	idList<nvrhi::BufferHandle, TAG_RENDER>				m_RetiredBuffers[SSR_RT_RING_SLOTS];
	idList<nvrhi::rt::AccelStructHandle, TAG_RENDER>	m_RetiredAccelStructs[SSR_RT_RING_SLOTS];
	idList<nvrhi::BindingSetHandle, TAG_RENDER>			m_RetiredBindingSets[SSR_RT_RING_SLOTS];

	// Per-frame backend scratch lists (reused to avoid allocations)
	idList<nvrhi::rt::InstanceDesc, TAG_RENDER>	m_FrameInstances;
	idList<rtInstanceData_t, TAG_RENDER>		m_FrameInstanceData;
	idList<rtLight_t, TAG_RENDER>				m_FrameLights;
	idList<rtLightCull_t, TAG_RENDER>			m_FrameLightCull;
	idList<rtGridArea_t, TAG_RENDER>			m_FrameGridAreas;
	idList<uint32, TAG_RENDER>					m_FrameDynSurfMap;
	idList<rtSurface_t, TAG_RENDER>				m_FrameDynSurfaces;
	idList<rtInter_t, TAG_RENDER>				m_FrameDynInters;
	idList<rtAlpha_t, TAG_RENDER>				m_FrameDynAlphas;
	idList<rtStage_t, TAG_RENDER>				m_FrameDynStages;
	idList<rtDualLayer_t, TAG_RENDER>			m_FrameDynDualLayers;
	idList<uint32, TAG_RENDER>					m_FrameLightAreas;
	idList<idVec4, TAG_RENDER>					m_FrameAnimJoints;
	idList<rtSkinJob_t, TAG_RENDER>				m_FrameSkinJobs;
	idList<uint32, TAG_RENDER>					m_FrameSkinGroups;
};

#endif // RENDERER_PASSES_SSR_RT_PASS_H_
