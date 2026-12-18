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
#include "precompiled.h"
#pragma hdrstop

#include "SsrRtPass.h"
#include "VolumetricFogPass.h"
#include "../RenderWorld_local.h"
#include "../Model_local.h"
#include "../RenderBackend.h"
#include "sys/DeviceManager.h"

#include <nvrhi/utils.h>
#include <algorithm>
#include <atomic>
#include <limits.h>
#include <new>

extern DeviceManager* deviceManager;
extern idRenderBackend backEnd;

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

// CVars defined for WP-RTSSR (declared extern in RenderCommon.h)
idCVar r_ssrRtFallback( "r_ssrRtFallback", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "WP-RTSSR: fall back to VK_KHR_ray_query tracing when screen-space reflections miss or have low confidence" );
idCVar r_ssrRtMaxRoughness( "r_ssrRtMaxRoughness", "0.60", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-RTSSR: maximum surface roughness eligible for RT reflection fallback (0..1)", 0.0f, 1.0f );
idCVar r_ssrRtConfThreshold( "r_ssrRtConfThreshold", "0.85", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-RTSSR: SSR confidence below this value triggers RT fallback blending (0.05..1)", 0.05f, 1.0f );
idCVar r_ssrRtDebug( "r_ssrRtDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-RTSSR debug overlay: 0=off, 1=source mask (green=SSR, magenta=RT hit, blue=RT miss), 2=force RT on all smooth pixels, 3=RT hit normals", 0, 3 );
// no extern in RenderCommon.h: r_ssrRays and r_pprRays are read by RenderBackend.cpp ( local externs ), the rest here
idCVar r_ssrRays( "r_ssrRays", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "a test ( 2026-12-13 ): 1 = surfaces with the keyword ssr take their whole reflection from the ray-traced fill and the screen-space trace is not run; with r_pprRays 1 every opaque reflection is then ray-traced. Needs r_ssrRtFallback 1 and ray tracing; in a frame the fill cannot run the tagged pixels keep the probe. Read by RenderBackend.cpp" );
idCVar r_pprRays( "r_pprRays", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "planar floors ( keyword ppr ) where the ray-traced fill can run: 1 = their whole reflection comes from the fill and the planar projection passes are not run, so no gap between two sources can show under an object ( the default since 2026-12-13 ); 2 = the same with half as many rays ( a checkerboard of the half-size texels ) and the resolve's blur between them; 0 = the planar projection, with the fill in its gaps. Without the fill ( no ray tracing, r_ssrRtFallback 0, a frame in which it cannot run ) the planar projection runs as with 0. Read by RenderBackend.cpp", 0, 2 );
idCVar r_ssrRtScreenBounce( "r_ssrRtScreenBounce", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-RTSSR: 1 gives a ray-traced reflection hit on a material with the keyword ssr the reflection the screen shows on it ( one more ray finds the reflected point; last frame's picture where that point is on the screen ); 0 gives it the baked probe ( the default: measured 2026-12-13 at 0.03 to 0.09 ms of a 5 ms frame, for 3 points of 12 nearer the screen-space reflection with r_ssrRtDebug 2 and little in the gaps alone )" );
idCVar r_ssrRtEyeShade( "r_ssrRtEyeShade", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-RTSSR: 1 shades a ray-traced reflection hit as the eye sees it ( its highlights and its own reflections ) where the hit faces the eye, so the fill matches the screen-space reflection beside it; 0 shades it from the reflected ray, the mirror's own view" );
idCVar r_ssrRtProfile( "r_ssrRtProfile", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Stage 0 RT reflection profiling: 1 = run per-subpass GPU timer queries (gpuSsrHiZTrace, gpuSsrRtBlas, gpuSsrRtTlas, gpuSsrRtClassify, gpuSsrRtMiss, gpuSsrRtSkin)" );
idCVar r_ssrRtTlasMode( "r_ssrRtTlasMode", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Stage 0 TLAS build benchmark mode: 0 = cached PreferFastTrace, 1 = forced every-frame PreferFastTrace rebuild, 2 = forced every-frame PreferFastBuild rebuild", 0, 2 );
idCVar r_ssrRtAnim( "r_ssrRtAnim", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "Milestone 2: include animated skeletal models (MD5 + rigged glTF) in RT reflection TLAS via GPU compute skinning" );
idCVar r_ssrRtAnimBuildMode( "r_ssrRtAnimBuildMode", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Animated RT BLAS build mode: 0 = PreferFastBuild full rebuild, 1 = PreferFastTrace|AllowUpdate refit + staggered rebuild, 2 = PreferFastTrace full rebuild", 0, 2 );
idCVar r_ssrRtAnimOffscreen( "r_ssrRtAnimOffscreen", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Milestone 2: pose off-screen skeletal entities in connected areas within r_ssrRtAnimOffscreenDist for RT reflections" );
idCVar r_ssrRtAnimOffscreenDist( "r_ssrRtAnimOffscreenDist", "1024.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "Milestone 2: maximum distance from eye to pose off-screen skeletal entities for RT reflections", 64.0f, 8192.0f );
idCVar r_ssrRtAnimLodBias( "r_ssrRtAnimLodBias", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Milestone 2: fixed LOD sibling level bias for animated RT models (0..3)", 0, 3 );
idCVar r_ssrRtAnimHalfRateDist( "r_ssrRtAnimHalfRateDist", "0.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "Milestone 2: distance beyond which animated RT entities update at staggered half rate (0 = off)", 0.0f, 8192.0f );
idCVar r_ssrRtAnimMaxNewPerFrame( "r_ssrRtAnimMaxNewPerFrame", "4", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Milestone 2: maximum newly admitted animated RT entities per frame (nearest first)", 1, 32 );
idCVar r_ssrRtPlayerBody( "r_ssrRtPlayerBody", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Milestone 2: include suppressSurfaceInViewID third-person player body in RT reflections" );
idCVar r_ssrRtAnimProtoCount( "r_ssrRtAnimProtoCount", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Milestone 2 scaling benchmark: duplicate first animated RT entity up to N instances (0 = disabled)", 0, 32 );
idCVar r_ssrRtShadowAtlas( "r_ssrRtShadowAtlas", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE, "Reuse raster shadow atlases in SSR/PPR RT miss shading before tracing RtShadowRay" );

// External render helpers verified in tr_frontend_lightlists.cpp / RenderBackend.cpp
extern void R_LightListBakeRecord( const viewLight_t* vLight, float lightScale, recordLight_t& rec );
extern void RB_GetShaderTextureMatrix( const float* shaderRegisters, const textureStage_t* texture, float matrix[16] );
extern void RB_BakeTextureMatrixIntoTexgen( idPlane lightProject[3], const float* textureMatrix );

// Measured in RenderWorld_lightgrid_rays.cpp: Doom's front faces are CCW against Vulkan default CW.
static const bool SSR_RT_FRONT_COUNTERCLOCKWISE = true;

// Local blend codes matching ssr_rt_common.inc.hlsl
static const int SSR_RT_BLEND_ZERO					= 0;
static const int SSR_RT_BLEND_ONE					= 1;
static const int SSR_RT_BLEND_OTHER_COLOR			= 2;
static const int SSR_RT_BLEND_ONE_MINUS_OTHER_COLOR	= 3;
static const int SSR_RT_BLEND_SRC_ALPHA				= 4;
static const int SSR_RT_BLEND_ONE_MINUS_SRC_ALPHA	= 5;

// Per-frame frontend model upload budget (after at least 1 model is built)
static const int	SSR_RT_MAX_FRAME_BUILD_MODELS		= 16;
static const int	SSR_RT_MAX_FRAME_BUILD_TRIS			= 150000;
static const int	SSR_RT_MAX_OFFSCREEN_POSES_PER_FRAME = 8;
static const int	SSR_RT_ANIM_BLAS_POOL_MAX			= 64;
static const uint32	SSR_RT_ANIM_REFIT_INTERVAL			= 30u;
static const uint64	SSR_RT_ORPHAN_FLUSH_BYTES			= 32ull * 1024ull * 1024ull;

// =========================================================================
// Cross-thread invalidation & published state (outlives SsrRtPass instance)
// =========================================================================

struct ssrRtPendingModel_t
{
	uint64	modelId;
	uint32	geomGen;
};

static const int			SSR_RT_MAX_PENDING_MODELS = 4096;
static idSysMutex			s_PendingMutex;
static bool					s_PendingWorldFlush = false;
static bool					s_PendingImagesFlush = false;
static uint64				s_PendingCachedWorld = 0;
static int					s_PendingModelCount = 0;
static ssrRtPendingModel_t	s_PendingModels[SSR_RT_MAX_PENDING_MODELS];

static std::atomic<bool>	s_DeviceSupported( false );
static std::atomic<bool>	s_PubPassInvalid( false );
static std::atomic<bool>	s_PubSsrSleeping( false );
static std::atomic<uint64>	s_PubEpoch( 0 );
static std::atomic<uint64>	s_PubWorldKey( 0 );
static std::atomic<uint64>	s_PubExecutedSeq( 0 );
static std::atomic<uint64>	s_NextModelId( 1 );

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

// =========================================================================
// Frontend Cache & Payload Reclamation State
// =========================================================================

struct ssrRtFeSurfMeta_t
{
	int					origSurfIdx;
	uint32				localSurfIdx;
	const idMaterial*	shader;
	bool				hasSky;
	bool				isDynamic;
	bool				guiSensitive;
};

struct ssrRtFeModel_t
{
	uint64								modelId;
	uint32								geomGen;
	const idMaterial*					customShader;
	const idDeclSkin*					customSkin;
	uint32								numRtSurfaces;
	bool								hasAnyGeometry;
	bool								hasAnyDynamic;
	bool								hasAnyGuiSensitive;
	bool								confirmed;
	uint64								sentSeq;
	idList<ssrRtFeSurfMeta_t, TAG_RENDER>	surfMeta;
};

static ssrRtPayloadBox_t*			s_FramePayloadHeads[NUM_FRAME_DATA];
static int							s_CurrentSmpSlot = 0;

static idList<ssrRtFeModel_t*, TAG_RENDER>	s_FeModels;
static idHashIndex							s_FeModelHash;
static idList<ssrRtBuiltKey_t, TAG_RENDER>	s_PublishedConfirmations;
static uint64								s_FeWorldKey = 0;
static int									s_FeWorldSerial = -1;
static uint64								s_FeEpoch = 0;
static bool									s_FeDecalBrushBlend = false;
static uint64								s_FeGatherSeq = 1;

struct ssrRtLightCand_t
{
	ssrRtLightSnapshot_t	snap;
	uint32					areaBitsOffset;
	float					distSq;
};

struct ssrRtLightOrder_t
{
	float	distSq;
	int		idx;
};

struct ssrRtAnimCand_t
{
	idRenderEntityLocal*	edef;
	int						homeArea;
	float					distSq;
	bool					isPlayerSuppressed;
};

// Persistent frontend gather scratch (reused with SetNum(0) while active, Clear()'d when disabled/reclaimed -> 0 B idle)
struct ssrRtFeScratch_t
{
	idList<ssrRtPayloadBox_t*, TAG_RENDER>	newPayloads;
	idList<ssrRtInstSnapshot_t, TAG_RENDER>	instances;
	idList<uint32, TAG_RENDER>				instAreas;
	idList<uint32, TAG_RENDER>				dynSurfMap;
	idList<ssrRtSurfaceEval_t, TAG_RENDER>	dynSurfaces;
	idList<ssrRtInterEval_t, TAG_RENDER>	dynInters;
	idList<ssrRtStageEval_t, TAG_RENDER>	dynStages;
	idList<float, TAG_RENDER>				scratchRegs;
	idList<uint32, TAG_RENDER>				lightAreaPool;
	idList<ssrRtLightCand_t, TAG_RENDER>	regLightCands;
	idList<ssrRtLightCand_t, TAG_RENDER>	blendLightCands;
	idList<ssrRtLightOrder_t, TAG_RENDER>	lightOrder;
	idList<int, TAG_RENDER>					entitySeenStamp;
	idList<int, TAG_RENDER>					lightSeenStamp;
	idList<uint32, TAG_RENDER>				tempInstAreas;
	idList<uint32, TAG_RENDER>				lightAreaMask;
	idList<ssrRtAnimCand_t, TAG_RENDER>		animReadyCands;
	idList<ssrRtAnimCand_t, TAG_RENDER>		animOffscreenCands;
	idList<idJointMat, TAG_RENDER>			animJoints;
	idList<idJointMat, TAG_RENDER>			sibJointsStorage;
	int										seenStamp = 0;

	void Clear()
	{
		newPayloads.Clear();
		instances.Clear();
		instAreas.Clear();
		dynSurfMap.Clear();
		dynSurfaces.Clear();
		dynInters.Clear();
		dynStages.Clear();
		scratchRegs.Clear();
		lightAreaPool.Clear();
		regLightCands.Clear();
		blendLightCands.Clear();
		lightOrder.Clear();
		entitySeenStamp.Clear();
		lightSeenStamp.Clear();
		tempInstAreas.Clear();
		lightAreaMask.Clear();
		animReadyCands.Clear();
		animOffscreenCands.Clear();
		animJoints.Clear();
		sibJointsStorage.Clear();
		seenStamp = 0;
	}
};

static ssrRtFeScratch_t	s_FeScratch;
static bool				s_FeScratchAllocated = false;

static void R_SsrRtClearFeScratch()
{
	if( s_FeScratchAllocated )
	{
		s_FeScratch.Clear();
		s_FeScratchAllocated = false;
	}
}

// =========================================================================
// Helper Functions
// =========================================================================

template< typename T, memTag_t TAG >
static void SsrRtReserve( idList<T, TAG>& list, int needed )
{
	if( needed > list.NumAllocated() )
	{
		const int grown = Max( needed, Max( list.NumAllocated() * 2, 64 ) );
		list.Resize( grown );
	}
	list.SetNum( needed );
}

static int SsrRtHashModelKey( uint64 modelId, uint32 geomGen, const idMaterial* customShader, const idDeclSkin* customSkin )
{
	const uint64 a = modelId * 0x9E3779B97F4A7C15ull;
	const uint64 b = ( uint64 )geomGen * 0xBF58476D1CE4E5B9ull;
	const uint64 c = ( uint64 )( uintptr_t )customShader ^ ( ( uint64 )( uintptr_t )customSkin << 17 );
	const uint64 h = a ^ b ^ c ^ ( c >> 29 );
	return ( int )( ( h ^ ( h >> 32 ) ) & 0x7FFFFFFFull );
}

static int SsrRtHashImagePtr( const idImage* img )
{
	const uintptr_t p = ( uintptr_t )img;
	return ( int )( ( ( p >> 4 ) ^ ( p >> 20 ) ) & 0x7FFFFFFFull );
}

static int SsrRtHashIntKey( int key )
{
	return ( int )( ( ( uint32 )key * 2654435761u ) & 0x7FFFFFFFu );
}

static uint64 SsrRtHashBytes64( uint64 h, const void* data, size_t len )
{
	const uint8* p = static_cast<const uint8*>( data );
	size_t i = 0;
	for( ; i + sizeof( uint64 ) <= len; i += sizeof( uint64 ) )
	{
		uint64 w = 0ull;
		memcpy( &w, p + i, sizeof( w ) );
		h ^= w;
		h *= 1099511628211ull;
	}
	for( ; i < len; ++i )
	{
		h ^= p[i];
		h *= 1099511628211ull;
	}
	h ^= h >> 33;
	h *= 0xff51afd7ed558ccdull;
	h ^= h >> 33;
	return h;
}

static uint32 SsrRtNextPow2( uint32 v )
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

static int RtBlendCode( uint64 factor, bool source )
{
	if( source )
	{
		switch( factor )
		{
			case GLS_SRCBLEND_ZERO:					return SSR_RT_BLEND_ZERO;
			case GLS_SRCBLEND_ONE:					return SSR_RT_BLEND_ONE;
			case GLS_SRCBLEND_DST_COLOR:			return SSR_RT_BLEND_OTHER_COLOR;
			case GLS_SRCBLEND_ONE_MINUS_DST_COLOR:	return SSR_RT_BLEND_ONE_MINUS_OTHER_COLOR;
			case GLS_SRCBLEND_SRC_ALPHA:			return SSR_RT_BLEND_SRC_ALPHA;
			case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA:	return SSR_RT_BLEND_ONE_MINUS_SRC_ALPHA;
			default:								return -1;
		}
	}
	switch( factor )
	{
		case GLS_DSTBLEND_ZERO:					return SSR_RT_BLEND_ZERO;
		case GLS_DSTBLEND_ONE:					return SSR_RT_BLEND_ONE;
		case GLS_DSTBLEND_SRC_COLOR:			return SSR_RT_BLEND_OTHER_COLOR;
		case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR:	return SSR_RT_BLEND_ONE_MINUS_OTHER_COLOR;
		case GLS_DSTBLEND_SRC_ALPHA:			return SSR_RT_BLEND_SRC_ALPHA;
		case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA:	return SSR_RT_BLEND_ONE_MINUS_SRC_ALPHA;
		default:								return -1;
	}
}

static int RtBlendWord( uint64 bits )
{
	if( ( bits & GLS_BLENDOP_BITS ) != GLS_BLENDOP_ADD )
	{
		return -1;
	}
	const int src = RtBlendCode( bits & GLS_SRCBLEND_BITS, true );
	const int dst = RtBlendCode( bits & GLS_DSTBLEND_BITS, false );
	if( src < 0 || dst < 0 )
	{
		return -1;
	}
	const int mask = ( ( bits & GLS_REDMASK ) ? 1 : 0 ) | ( ( bits & GLS_GREENMASK ) ? 2 : 0 ) | ( ( bits & GLS_BLUEMASK ) ? 4 : 0 );
	return src | ( dst << 4 ) | ( mask << 8 );
}

static uint32 RtSamplerCode( idImage* image )
{
	if( image == NULL )
	{
		return 0u;
	}
	const nvrhi::SamplerDesc* desc = image->GetSamplerDesc();
	if( desc == NULL || desc->addressU == nvrhi::SamplerAddressMode::Repeat || desc->addressU == nvrhi::SamplerAddressMode::Wrap )
	{
		return 0u;
	}
	if( desc->addressU == nvrhi::SamplerAddressMode::ClampToBorder || desc->addressU == nvrhi::SamplerAddressMode::Border )
	{
		return ( desc->borderColor.a < 0.5f ) ? 3u : 1u;
	}
	return 2u;
}

static void RtEvalStageMatrix( const shaderStage_t* stage, const float* regs, idVec4& S, idVec4& T )
{
	if( stage->texture.hasMatrix )
	{
		S.Set( regs[stage->texture.matrix[0][0]], regs[stage->texture.matrix[0][1]], 0.0f, regs[stage->texture.matrix[0][2]] );
		T.Set( regs[stage->texture.matrix[1][0]], regs[stage->texture.matrix[1][1]], 0.0f, regs[stage->texture.matrix[1][2]] );
		if( S.w < -40.0f || S.w > 40.0f )
		{
			S.w -= idMath::Ftoi( S.w );
		}
		if( T.w < -40.0f || T.w > 40.0f )
		{
			T.w -= idMath::Ftoi( T.w );
		}
	}
	else
	{
		S.Set( 1.0f, 0.0f, 0.0f, 0.0f );
		T.Set( 0.0f, 1.0f, 0.0f, 0.0f );
	}
}

static void RtEvalStageColor( const shaderStage_t* stage, const float* regs, idVec4& color )
{
	for( int i = 0; i < 4; i++ )
	{
		color[i] = idMath::ClampFloat( 0.0f, 1.0f, regs[stage->color.registers[i]] );
	}
}

static nvrhi::BufferHandle RtCreateStructBuffer( nvrhi::IDevice* device, const char* name, uint64 elementCount, uint32 stride )
{
	nvrhi::BufferDesc desc;
	desc.byteSize = Max( elementCount * ( uint64 )stride, ( uint64 )Max( stride, 64u ) );
	desc.structStride = stride;
	desc.debugName = name;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	return device->createBuffer( desc );
}

static bool SsrRtShaderHasAlphaStage( const idMaterial* shader )
{
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		if( shader->GetStage( st )->hasAlphaTest )
		{
			return true;
		}
	}
	return false;
}

static bool SsrRtShaderHasSkyStage( const idMaterial* shader )
{
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		const shaderStage_t* stage = shader->GetStage( st );
		if( stage->lighting == SL_AMBIENT && ( stage->texture.texgen == TG_SKYBOX_CUBE || stage->texture.texgen == TG_WOBBLESKY_CUBE ) )
		{
			return true;
		}
	}
	return false;
}

static const float* SsrRtEvaluateShaderRegs( const idMaterial* shader, const renderEntity_t& parms, const renderView_t& view, const emissivePanel_t* emissivePanel, idList<float, TAG_RENDER>& scratchRegs )
{
	if( shader->ConstantRegisters() != NULL && parms.referenceShader == NULL && emissivePanel == NULL )
	{
		return shader->ConstantRegisters();
	}
	const int numRegs = Max( 1, shader->GetNumRegisters() );
	if( scratchRegs.Num() < numRegs )
	{
		scratchRegs.SetNum( numRegs );
	}
	const float* surfaceParms = parms.shaderParms;
	float generatedParms[MAX_ENTITY_SHADER_PARMS];
	if( parms.referenceShader != NULL )
	{
		float refRegs[MAX_EXPRESSION_REGISTERS];
		parms.referenceShader->EvaluateRegisters( refRegs, parms.shaderParms, view.shaderParms, view.time[parms.timeGroup] * 0.001f, parms.referenceSound );
		const shaderStage_t* refStage = parms.referenceShader->GetStage( 0 );
		memcpy( generatedParms, parms.shaderParms, sizeof( generatedParms ) );
		if( refStage != NULL )
		{
			generatedParms[0] = refRegs[refStage->color.registers[0]];
			generatedParms[1] = refRegs[refStage->color.registers[1]];
			generatedParms[2] = refRegs[refStage->color.registers[2]];
		}
		surfaceParms = generatedParms;
	}
	if( emissivePanel != NULL )
	{
		if( surfaceParms != generatedParms )
		{
			memcpy( generatedParms, parms.shaderParms, sizeof( generatedParms ) );
		}
		generatedParms[0] = emissivePanel->color.x;
		generatedParms[1] = emissivePanel->color.y;
		generatedParms[2] = emissivePanel->color.z;
		generatedParms[SHADERPARM_EMISSIVE_SCALE] = emissivePanel->scale - 1.0f;
		generatedParms[SHADERPARM_EMISSIVE_BAKE] = emissivePanel->bake - 1.0f;
		surfaceParms = generatedParms;
	}
	shader->EvaluateRegisters( scratchRegs.Ptr(), surfaceParms, view.shaderParms, view.time[parms.timeGroup] * 0.001f, parms.referenceSound );
	return scratchRegs.Ptr();
}

static void SsrRtEvaluateSurfaceFrontend(
	const idMaterial* shader,
	const renderEntity_t& parms,
	const renderView_t& view,
	const float* regs,
	bool drawn,
	bool isDynamic,
	idList<ssrRtInterEval_t, TAG_RENDER>& outInters,
	idList<ssrRtStageEval_t, TAG_RENDER>& outStages,
	ssrRtSurfaceEval_t& outSurf )
{
	outSurf.flags = 0u;
	outSurf.spectrum = ( uint32 )shader->Spectrum();
	outSurf.isDynamic = isDynamic;
	outSurf.hasAlpha = false;
	outSurf.alpha.image = NULL;
	outSurf.alpha.samplerCode = 0u;
	outSurf.alpha.s.Zero();
	outSurf.alpha.t.Zero();
	outSurf.alpha.parms.Zero();
	outSurf.hasDualLayer = false;
	memset( &outSurf.dualLayer, 0, sizeof( outSurf.dualLayer ) );
	outSurf.firstInter = ( uint32 )outInters.Num();
	outSurf.numInter = 0u;
	outSurf.firstStage = ( uint32 )outStages.Num();
	outSurf.numStages = 0u;
	outSurf.decalRoughness = ( shader->TestMaterialFlag( MF_DECAL_NORMALS ) && shader->GetDecalRoughness() >= 0.0f ) ? shader->GetDecalRoughness() : -1.0f;

	const materialCoverage_t cov = shader->Coverage();
	bool anyStageOn = false;
	for( int st = 0; st < shader->GetNumStages(); st++ )
	{
		if( regs[shader->GetStage( st )->conditionRegister] != 0.0f )
		{
			anyStageOn = true;
			break;
		}
	}

	if( cov == MC_PERFORATED )
	{
		bool tested = false;
		for( int st = 0; st < shader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = shader->GetStage( st );
			if( !stage->hasAlphaTest || regs[stage->conditionRegister] == 0.0f )
			{
				continue;
			}
			tested = true;
			if( regs[stage->color.registers[3]] <= 0.0f )
			{
				continue;
			}
			outSurf.hasAlpha = true;
			outSurf.alpha.image = ( stage->texture.image != NULL ) ? stage->texture.image : globalImages->whiteImage;
			outSurf.alpha.samplerCode = RtSamplerCode( stage->texture.image );
			float matrix[16];
			RB_GetShaderTextureMatrix( regs, &stage->texture, matrix );
			if( stage->texture.hasMatrix )
			{
				outSurf.alpha.s.Set( matrix[0], matrix[4], 0.0f, matrix[12] );
				outSurf.alpha.t.Set( matrix[1], matrix[5], 0.0f, matrix[13] );
			}
			else
			{
				outSurf.alpha.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
				outSurf.alpha.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
			}
			outSurf.alpha.parms.Set( regs[stage->alphaTestRegister], regs[stage->color.registers[3]], 0.0f, 0.0f );
			break;
		}
		if( !outSurf.hasAlpha && tested )
		{
			outSurf.hasAlpha = true;
			outSurf.alpha.image = globalImages->whiteImage;
			outSurf.alpha.samplerCode = 0u;
			outSurf.alpha.s.Set( 1.0f, 0.0f, 0.0f, 0.0f );
			outSurf.alpha.t.Set( 0.0f, 1.0f, 0.0f, 0.0f );
			outSurf.alpha.parms.Set( 2.0f, 1.0f, 1.0f, 0.0f );
		}
	}

	if( drawn && anyStageOn && cov != MC_TRANSLUCENT )
	{
		ssrRtInterEval_t cur;
		cur.bump = NULL;
		cur.diffuse = NULL;
		cur.specular = NULL;
		cur.isSsr = false;
		cur.interFlags = 0u;
		cur.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
		cur.bumpS.Zero();
		cur.bumpT.Zero();
		cur.diffuseS.Zero();
		cur.diffuseT.Zero();
		cur.specularS.Zero();
		cur.specularT.Zero();
		cur.diffuseColor.Zero();
		cur.specularColor.Zero();
		stageVertexColor_t vcMode = SVC_IGNORE;

		auto emitInter = [&]()
		{
			if( cur.bump == NULL )
			{
				return;
			}
			idImage* d = ( cur.diffuse != NULL ) ? cur.diffuse : globalImages->blackDiffuseImage;
			idImage* sp = ( cur.specular != NULL ) ? cur.specular : globalImages->defaultRmaoImage;
			const bool diffuseBlack = ( d == globalImages->blackImage ) || ( cur.diffuseColor.x <= 0.0f && cur.diffuseColor.y <= 0.0f && cur.diffuseColor.z <= 0.0f );
			const bool spFallback = ( sp == globalImages->blackImage || sp == globalImages->defaultRmaoImage || sp->IsDefaulted() );
			const bool specularBlack = spFallback || ( cur.specularColor.x <= 0.0f && cur.specularColor.y <= 0.0f && cur.specularColor.z <= 0.0f );
			if( diffuseBlack && specularBlack )
			{
				return;
			}
			ssrRtInterEval_t out = cur;
			if( spFallback )
			{
				sp = globalImages->defaultRmaoImage;
			}
			if( specularBlack )
			{
				out.specularColor.Zero();
			}
			out.diffuse = d;
			out.specular = sp;
			out.isSsr = shader->TestMaterialFlag( MF_SSR ) || shader->TestMaterialFlag( MF_PPR );
			// WP-BC7-SLOTS ( Stage 2 ): the raster's metallic precedence ( rpShading.z bit 14 ): a repurposed RMAO.g takes the
			// blanket scalar, on the material's own specular map only ( the fallback RMAO keeps its .g, 0 )
			out.interFlags = 0u;
			if( !spFallback && shader->HasRepurposedSpecG() )
			{
				const uint32 metal8 = ( uint32 )idMath::Ftoi( idMath::ClampFloat( 0.0f, 1.0f, shader->GetResolvedScalarMetallic() ) * 255.0f + 0.5f ) & 255u;
				out.interFlags = SSR_RT_INTER_SCALAR_METALLIC | ( metal8 << 8u );
			}
			switch( vcMode )
			{
				case SVC_MODULATE:			out.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f ); break;
				case SVC_INVERSE_MODULATE:	out.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f ); break;
				default:					out.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f ); break;
			}
			outInters.Append( out );
		};

		for( int st = 0; st < shader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = shader->GetStage( st );
			if( stage->lighting != SL_BUMP && stage->lighting != SL_DIFFUSE && stage->lighting != SL_SPECULAR )
			{
				continue;
			}
			if( regs[stage->conditionRegister] == 0.0f )
			{
				continue;
			}
			if( stage->lighting == SL_BUMP )
			{
				if( cur.bump != NULL )
				{
					emitInter();
				}
				cur.bump = stage->texture.image;
				cur.diffuse = NULL;
				cur.specular = NULL;
				cur.diffuseColor.Zero();
				cur.specularColor.Zero();
				RtEvalStageMatrix( stage, regs, cur.bumpS, cur.bumpT );
			}
			else if( stage->lighting == SL_DIFFUSE )
			{
				if( cur.diffuse != NULL )
				{
					emitInter();
				}
				cur.diffuse = stage->texture.image;
				vcMode = stage->vertexColor;
				RtEvalStageMatrix( stage, regs, cur.diffuseS, cur.diffuseT );
				RtEvalStageColor( stage, regs, cur.diffuseColor );
			}
			else
			{
				if( cur.specular != NULL )
				{
					emitInter();
				}
				cur.specular = stage->texture.image;
				vcMode = stage->vertexColor;
				RtEvalStageMatrix( stage, regs, cur.specularS, cur.specularT );
				RtEvalStageColor( stage, regs, cur.specularColor );
			}
		}
		emitInter();
	}
	outSurf.numInter = ( uint32 )outInters.Num() - outSurf.firstInter;

	if( drawn && anyStageOn && cov != MC_TRANSLUCENT && shader->TestMaterialFlag( MF_DUAL_LAYER ) && shader->GetDualLayer() != NULL )
	{
		const idMaterial::dualLayer_t* dl = shader->GetDualLayer();
		outSurf.hasDualLayer = true;
		outSurf.dualLayer.bump = dl->bumpImage;
		outSurf.dualLayer.diffuse = dl->diffuseImage;
		const bool dlSpecFallback = ( dl->specularImage == NULL || dl->specularImage == globalImages->blackImage || dl->specularImage == globalImages->defaultRmaoImage || dl->specularImage->IsDefaulted() );
		outSurf.dualLayer.specular = dlSpecFallback ? globalImages->defaultRmaoImage : dl->specularImage;
		outSurf.dualLayer.blendFromRed = dl->blendFromRed;
		outSurf.dualLayer.heightSharpness = dl->heightSharpness;
		outSurf.dualLayer.heightBias = dl->heightBias;
		outSurf.dualLayer.bumpS = dl->bumpMatrix[0];
		outSurf.dualLayer.bumpT = dl->bumpMatrix[1];
		outSurf.dualLayer.diffuseS = dl->diffuseMatrix[0];
		outSurf.dualLayer.diffuseT = dl->diffuseMatrix[1];
		outSurf.dualLayer.diffuseColor = dl->diffuseColor;
		outSurf.dualLayer.specularColor = dlSpecFallback ? vec3_zero : dl->specularColor;
	}

	outSurf.firstStage = ( uint32 )outStages.Num();
	if( drawn && anyStageOn )
	{
		for( int st = 0; st < shader->GetNumStages(); st++ )
		{
			const shaderStage_t* stage = shader->GetStage( st );
			if( stage->lighting != SL_AMBIENT || regs[stage->conditionRegister] == 0.0f || stage->newStage != NULL || stage->texture.cinematic != NULL )
			{
				continue;
			}
			const uint64 bits = stage->drawStateBits;
			if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ZERO | GLS_DSTBLEND_ONE ) )
			{
				continue;
			}
			const bool sky = ( stage->texture.texgen == TG_SKYBOX_CUBE || stage->texture.texgen == TG_WOBBLESKY_CUBE );
			if( stage->texture.texgen != TG_EXPLICIT && !sky )
			{
				continue;
			}
			const int blend = RtBlendWord( bits );
			if( blend < 0 )
			{
				continue;
			}
			idVec4 color( regs[stage->color.registers[0]], regs[stage->color.registers[1]], regs[stage->color.registers[2]], regs[stage->color.registers[3]] );
			if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE ) && color.x <= 0.0f && color.y <= 0.0f && color.z <= 0.0f )
			{
				continue;
			}
			if( ( bits & ( GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS ) ) == ( GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) && color.w <= 0.0f )
			{
				continue;
			}
			for( int c = 0; c < 4; c++ )
			{
				color[c] = idMath::ClampFloat( 0.0f, 1.0f, color[c] );
			}

			ssrRtStageEval_t rstage;
			rstage.image = stage->texture.image;
			rstage.specImage = NULL;
			rstage.blendWord = ( uint32 )blend;
			rstage.samplerCode = 0u;
			rstage.flags = 0u;
			rstage.maskMode = EMISSIVE_MASK_NONE;
			rstage.emissiveScale = 1.0f;
			rstage.maskStrength = 0.0f;
			rstage.s.Zero();
			rstage.t.Zero();
			rstage.cube.Zero();

			if( sky )
			{
				if( stage->texture.image == NULL )
				{
					continue;
				}
				outSurf.flags |= SSR_RT_SURF_SKY;
				const nvrhi::SamplerDesc* sd = stage->texture.image->GetSamplerDesc();
				rstage.flags = SSR_RT_STAGE_CUBE;
				rstage.samplerCode = ( sd != NULL && sd->maxAnisotropy > 1.0f ) ? 0u : 2u;

				idMat3 rows = parms.axis;
				if( stage->texture.texgen == TG_WOBBLESKY_CUBE )
				{
					// Match RenderWorld_lightgrid_rays.cpp wobblesky evaluation at view.time[0]
					const int* texGen = shader->GetTexGenRegisters();
					const float wobbleDegrees = regs[texGen[0]] * ( idMath::PI / 180.0f );
					const float wobbleSpeed = regs[texGen[1]] * ( 2.0f * idMath::PI / 60.0f );
					const float rotateSpeed = regs[texGen[2]] * ( 2.0f * idMath::PI / 60.0f );
					idVec3 axis[3];
					float sVal, cVal;
					idMath::SinCos( wobbleSpeed * view.time[0] * 0.001f, sVal, cVal );
					float ws, wc;
					idMath::SinCos( wobbleDegrees, ws, wc );
					axis[2][0] = ws * cVal;
					axis[2][1] = ws * sVal;
					axis[2][2] = wc;
					axis[1][0] = -sVal * sVal * ws;
					axis[1][2] = -sVal * ws * ws;
					axis[1][1] = idMath::Sqrt( idMath::Fabs( 1.0f - ( axis[1][0] * axis[1][0] + axis[1][2] * axis[1][2] ) ) );
					axis[1] -= ( axis[2] * axis[1] ) * axis[2];
					axis[1].Normalize();
					axis[0].Cross( axis[1], axis[2] );
					float rsin, rc;
					idMath::SinCos( rotateSpeed * view.time[0] * 0.001f, rsin, rc );
					idMat3 wobble;
					wobble[0] = axis[0] * rc + axis[1] * rsin;
					wobble[1] = axis[1] * rc - axis[0] * rsin;
					wobble[2] = axis[2];
					idMat3 m;
					for( int r = 0; r < 3; r++ )
					{
						m[r] = parms.axis[0] * wobble[r][0] + parms.axis[1] * wobble[r][1] + parms.axis[2] * wobble[r][2];
					}
					rows = m;
					color.Set( 1.0f, 1.0f, 1.0f, 1.0f );
				}
				rstage.s.Set( rows[0].x, rows[0].y, rows[0].z, 0.0f );
				rstage.t.Set( rows[1].x, rows[1].y, rows[1].z, 0.0f );
				rstage.cube.Set( rows[2].x, rows[2].y, rows[2].z, 0.0f );
				rstage.color = color;
				if( stage->texture.texgen == TG_SKYBOX_CUBE )
				{
					rstage.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f );
				}
				else
				{
					switch( stage->vertexColor )
					{
						case SVC_MODULATE:			rstage.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f ); break;
						case SVC_INVERSE_MODULATE:	rstage.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f ); break;
						default:					rstage.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f ); break;
					}
				}
			}
			else
			{
				const bool isEmissiveStage = ( stage->isEmissive != 0 && shader->IsEmissive() && !shader->HasGui() && parms.gui[0] == NULL && parms.gui[1] == NULL && parms.gui[2] == NULL );
				float totalScale = 1.0f;
				if( isEmissiveStage )
				{
					totalScale = Max( 0.0f, regs[shader->GetEmissiveScaleReg()] );
					if( totalScale <= 0.0f )
					{
						continue;
					}
					rstage.flags = SSR_RT_STAGE_EMISSIVE;
					rstage.emissiveScale = totalScale;
					idImage* resolvedSpec = NULL;
					float maskStrength = 0.0f;
					const int resolvedMode = shader->ResolveEmissiveMask( &resolvedSpec, maskStrength );
					if( resolvedMode != EMISSIVE_MASK_NONE && resolvedSpec != NULL && !resolvedSpec->IsDefaulted() && maskStrength > 0.0f )
					{
						rstage.specImage = resolvedSpec;
						rstage.maskMode = ( uint32 )resolvedMode;
						rstage.maskStrength = maskStrength;
					}
				}
				rstage.samplerCode = RtSamplerCode( stage->texture.image );
				RtEvalStageMatrix( stage, regs, rstage.s, rstage.t );
				rstage.color = color;
				switch( stage->vertexColor )
				{
					case SVC_MODULATE:			rstage.vertexColor.Set( 1.0f, 0.0f, 0.0f, 0.0f ); break;
					case SVC_INVERSE_MODULATE:	rstage.vertexColor.Set( -1.0f, 1.0f, 0.0f, 0.0f ); break;
					default:					rstage.vertexColor.Set( 0.0f, 1.0f, 0.0f, 0.0f ); break;
				}
			}
			outStages.Append( rstage );
		}
	}
	outSurf.numStages = ( uint32 )outStages.Num() - outSurf.firstStage;

	if( shader->GetCullType() == CT_TWO_SIDED )
	{
		outSurf.flags |= SSR_RT_SURF_TWO_SIDED;
	}
	if( cov != MC_TRANSLUCENT && shader->ReceivesLighting() )
	{
		outSurf.flags |= SSR_RT_SURF_RECEIVES_LIGHT;
	}
}

static bool SsrRtRayBakeLightAreaCutOff( const idRenderWorldLocal* world, const idRenderLightLocal* light, int areaNum )
{
	if( light->areaNum == -1 || r_useAreasConnectedForShadowCulling.GetInteger() != 2 )
	{
		return false;
	}
	return !world->AreasAreConnected( light->areaNum, areaNum, PS_BLOCK_VIEW );
}

// =========================================================================
// Global Queue / Reclamation / Publication Entrypoints
// =========================================================================

void SsrRtPass::SetDeviceSupported( bool supported )
{
	s_DeviceSupported.store( supported, std::memory_order_release );
	if( !supported )
	{
		s_PubPassInvalid.store( false, std::memory_order_release );
		s_PubWorldKey.store( 0, std::memory_order_release );
	}
}

bool SsrRtPass::IsDeviceSupported()
{
	return s_DeviceSupported.load( std::memory_order_acquire );
}

bool SsrRtPass::ScreenBounceEnabled()
{
	return r_ssrRtScreenBounce.GetBool() && r_ssrRtFallback.GetBool()
		   && !r_ssrTestHitPosition.GetBool()
		   && backEnd.ssrRtPass != nullptr && backEnd.ssrRtPass->IsValid();
}

void SsrRtPass::QueueInvalidateWorld( const idRenderWorldLocal* world )
{
	idScopedCriticalSection lock( s_PendingMutex );
	if( world != NULL && ( uint64 )( uintptr_t )world != s_PendingCachedWorld )
	{
		return;
	}
	s_PendingWorldFlush = true;
	s_PendingImagesFlush = false;
	s_PendingModelCount = 0;
}

void SsrRtPass::QueueInvalidateImages()
{
	idScopedCriticalSection lock( s_PendingMutex );
	s_PendingImagesFlush = true;
}

void SsrRtPass::QueueInvalidateModel( uint64 modelId, uint32 geomGen )
{
	if( modelId == 0 )
	{
		return;
	}
	idScopedCriticalSection lock( s_PendingMutex );
	if( s_PendingWorldFlush )
	{
		return;
	}
	for( int i = 0; i < s_PendingModelCount; i++ )
	{
		if( s_PendingModels[i].modelId == modelId && s_PendingModels[i].geomGen == geomGen )
		{
			return;
		}
	}
	if( s_PendingModelCount >= SSR_RT_MAX_PENDING_MODELS )
	{
		s_PendingWorldFlush = true;
		s_PendingModelCount = 0;
		return;
	}
	s_PendingModels[s_PendingModelCount].modelId = modelId;
	s_PendingModels[s_PendingModelCount].geomGen = geomGen;
	s_PendingModelCount++;
}

void SsrRtPass::BeginBackendFrame( SsrRtPass* pass, int frameIndex, bool featureEnabled )
{
	memset( backEnd.pc.gpuSsrRtZoneMicroSec, 0, sizeof( backEnd.pc.gpuSsrRtZoneMicroSec ) );
	const int baseSlot = ( ( frameIndex >= 0 ) ? frameIndex : 0 ) % NUM_FRAME_DATA;
	const int retireSlotA = baseSlot * 2;
	const int retireSlotB = baseSlot * 2 + 1;

	bool worldFlush = false;
	bool imagesFlush = false;
	int pendingCount = 0;
	ssrRtPendingModel_t localModels[SSR_RT_MAX_PENDING_MODELS];

	{
		idScopedCriticalSection lock( s_PendingMutex );
		worldFlush = s_PendingWorldFlush;
		imagesFlush = s_PendingImagesFlush;
		pendingCount = s_PendingModelCount;
		if( !worldFlush && !imagesFlush && pendingCount > 0 )
		{
			memcpy( localModels, s_PendingModels, ( size_t )pendingCount * sizeof( ssrRtPendingModel_t ) );
		}
		s_PendingWorldFlush = false;
		s_PendingImagesFlush = false;
		s_PendingModelCount = 0;
	}

	if( pass == nullptr )
	{
		return;
	}

	pass->m_FrameExecIndex = 0;
	pass->m_FrameExecSeq = frameIndex;
	pass->ReadProfileQueries( frameIndex );

	// Frame N - NUM_FRAME_DATA has completed GPU execution; drop its retired resources cleanly
	pass->RetireRetiredSlot( retireSlotA );
	pass->RetireRetiredSlot( retireSlotB );

	if( !featureEnabled )
	{
		if( pass->m_CachedWorldKey != 0 || pass->m_ModelCache.Num() > 0 || pass->m_VertBuf ||
				pass->m_AnimVertBuf || pass->m_SkinSrcBuf || pass->m_AnimEntities.Num() > 0 )
		{
			pass->InvalidateWorld( true );
		}
		return;
	}

	if( worldFlush )
	{
		pass->InvalidateWorld( true );
		return;
	}

	if( imagesFlush )
	{
		pass->InvalidateImages( true );
		return;
	}

	for( int i = 0; i < pendingCount; i++ )
	{
		pass->InvalidateModel( localModels[i].modelId, localModels[i].geomGen, retireSlotA );
	}

	if( pass->m_OrphanedBytes > SSR_RT_ORPHAN_FLUSH_BYTES ||
			( pass->m_TotalPoolBytes > SSR_RT_ORPHAN_FLUSH_BYTES * 2ull && pass->m_OrphanedBytes * 2ull > pass->m_TotalPoolBytes ) )
	{
		pass->InvalidateWorld( true );
	}
}

void R_SsrRtRequestWorldFlush()
{
	SsrRtPass::QueueInvalidateWorld( NULL );
}

void R_SsrRtReclaimFramePayloads( int smpSlot )
{
	const int slot = ( ( smpSlot >= 0 ) ? smpSlot : 0 ) % NUM_FRAME_DATA;
	ssrRtPayloadBox_t* node = s_FramePayloadHeads[slot];
	s_FramePayloadHeads[slot] = NULL;
	while( node != NULL )
	{
		ssrRtModelPayload_t* payload = node->ptr.exchange( nullptr, std::memory_order_acq_rel );
		delete payload;
		node = node->frameNext;
	}
	s_CurrentSmpSlot = slot;
}

static void R_SsrRtClearFeModels()
{
	for( int i = 0; i < s_FeModels.Num(); i++ )
	{
		delete s_FeModels[i];
	}
	s_FeModels.Clear();
	s_FeModelHash.Clear();
	s_PublishedConfirmations.Clear();
}

void R_SsrRtReclaimAllPayloads()
{
	for( int i = 0; i < NUM_FRAME_DATA; i++ )
	{
		R_SsrRtReclaimFramePayloads( i );
	}
	R_SsrRtClearFeModels();
	R_SsrRtClearFeScratch();
}

void R_SsrRtPublish()
{
	SsrRtPass* rtPass = backEnd.ssrRtPass;
	SsrPass* ssrPass = backEnd.ssrPass;

	s_PubPassInvalid.store( ( rtPass != nullptr && !rtPass->IsValid() ), std::memory_order_release );
	const bool sleeping = ( ssrPass != nullptr && ssrPass->Sleeping() );
	s_PubSsrSleeping.store( sleeping, std::memory_order_release );

	if( rtPass != nullptr )
	{
		s_PubEpoch.store( rtPass->GetCacheEpoch(), std::memory_order_release );
		s_PubWorldKey.store( rtPass->GetCachedWorldKey(), std::memory_order_release );
		s_PubExecutedSeq.store( rtPass->GetLastExecutedSeq(), std::memory_order_release );
		rtPass->DrainBuiltKeys( s_PublishedConfirmations );
	}
	else
	{
		s_PubEpoch.store( 0, std::memory_order_release );
		s_PubWorldKey.store( 0, std::memory_order_release );
		s_PubExecutedSeq.store( 0, std::memory_order_release );
		s_PublishedConfirmations.SetNum( 0 );
	}
}

// =========================================================================
// Frontend Gather (runs strictly on frontend thread in R_RenderView)
// =========================================================================

static ssrRtFeModel_t* R_SsrRtFindFeModel( uint64 modelId, uint32 geomGen, const idMaterial* customShader, const idDeclSkin* customSkin )
{
	const int hash = SsrRtHashModelKey( modelId, geomGen, customShader, customSkin );
	for( int idx = s_FeModelHash.First( hash ); idx >= 0; idx = s_FeModelHash.Next( idx ) )
	{
		ssrRtFeModel_t* e = s_FeModels[idx];
		if( e->modelId == modelId && e->geomGen == geomGen && e->customShader == customShader && e->customSkin == customSkin )
		{
			return e;
		}
	}
	return NULL;
}

static ssrRtModelPayload_t* R_SsrRtBuildModelPayloadInternal(
	const idRenderModel* model,
	const idRenderModelStatic* staticModel,
	bool isAnimated,
	int numJoints,
	uint64 modelId,
	uint32 geomGen,
	const idMaterial* customShader,
	const idDeclSkin* customSkin,
	int areaNum,
	idRenderWorldLocal* world,
	bool decalBrushBlendActive,
	const renderView_t& view,
	const renderEntity_t& parms,
	ssrRtFeModel_t* feEntry )
{
	ssrRtModelPayload_t* payload = new ssrRtModelPayload_t();
	payload->modelId = modelId;
	payload->geomGen = geomGen;
	payload->customShader = customShader;
	payload->customSkin = customSkin;
	payload->isAnimated = isAnimated;
	payload->hasAnyGeometry = false;
	for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
	{
		payload->buckets[b].localBounds.Clear();
		payload->buckets[b].twoSided = ( ( b & 1 ) != 0 );
		payload->buckets[b].isAlpha = ( ( b & 2 ) != 0 );
		payload->buckets[b].drawn = ( ( b & 4 ) != 0 );
		payload->buckets[b].caster = ( ( b & 8 ) != 0 );
		payload->buckets[b].isDecal = ( b >= 16 );
		if( b >= 16 )
		{
			payload->buckets[b].twoSided = ( b == 17 );
			payload->buckets[b].isAlpha = false;
			payload->buckets[b].drawn = true;
			payload->buckets[b].caster = false;
		}
	}

	int worldAreaNum = -1;
	if( !isAnimated && staticModel->IsStaticWorldModel() )
	{
		worldAreaNum = ( world != NULL ) ? world->AreaNumForWorldModel( staticModel ) : -1;
		if( worldAreaNum < 0 && idStr::Icmpn( staticModel->Name(), "_area", 5 ) == 0 )
		{
			worldAreaNum = atoi( staticModel->Name() + 5 );
		}
		if( areaNum >= 0 && worldAreaNum >= 0 && worldAreaNum != areaNum )
		{
			worldAreaNum = areaNum;
		}
	}

	idList<float, TAG_RENDER> scratchRegs;
	feEntry->surfMeta.SetNum( 0 );
	feEntry->hasAnyDynamic = false;
	feEntry->hasAnyGuiSensitive = false;

	const int numSrcSurfs = isAnimated ? model->NumRtSkinSurfaces() : staticModel->NumSurfaces();
	const uint32 maxJointIdx = ( numJoints > 0 ) ? ( uint32 )( numJoints - 1 ) : 0u;
	for( int s = 0; s < numSrcSurfs; s++ )
	{
		const idMaterial* shader = NULL;
		const idDrawVert* srcVerts = NULL;
		const triIndex_t* srcIndexes = NULL;
		int numVerts = 0;
		int numIndexes = 0;
		if( isAnimated )
		{
			rtSkinSurface_t rs;
			if( !model->GetRtSkinSurface( s, rs ) )
			{
				continue;
			}
			shader = rs.shader;
			srcVerts = rs.verts;
			srcIndexes = rs.indexes;
			numVerts = rs.numVerts;
			numIndexes = rs.numIndexes;
		}
		else
		{
			const modelSurface_t* surf = staticModel->Surface( s );
			const srfTriangles_t* tri = ( surf != NULL ) ? surf->geometry : NULL;
			shader = ( surf != NULL ) ? surf->shader : NULL;
			if( tri == NULL || shader == NULL || tri->verts == NULL || tri->indexes == NULL || tri->numVerts == 0 || tri->numIndexes < 3 )
			{
				continue;
			}
			srcVerts = tri->verts;
			srcIndexes = tri->indexes;
			numVerts = tri->numVerts;
			numIndexes = tri->numIndexes;
		}

		if( !isAnimated && decalBrushBlendActive && worldAreaNum >= 0 && world != NULL )
		{
			bool isDecalFallback = false;
			world->FindDecalProjForAreaSurface( worldAreaNum, s, isDecalFallback );
			if( isDecalFallback )
			{
				continue;
			}
		}

		if( customShader != NULL )
		{
			if( shader->Deform() != DFRM_NONE )
			{
				continue;
			}
			shader = customShader;
		}
		else if( customSkin != NULL )
		{
			shader = customSkin->RemapShaderBySkin( shader );
			if( shader == NULL )
			{
				continue;
			}
		}

		if( shader->Deform() != DFRM_NONE || shader->GetSort() >= SS_POST_PROCESS || shader->IsPortalSky() || shader->IsLOD() )
		{
			continue;
		}

		const materialCoverage_t cov = shader->Coverage();
		const bool caster = ( cov != MC_TRANSLUCENT ) &&
							( shader->SurfaceCastsShadow() || ( r_forceShadowMapsOnAlphaTestedSurfaces.GetBool() && cov == MC_PERFORATED ) );
		const bool drawn = shader->IsDrawn() && ( cov == MC_OPAQUE || cov == MC_PERFORATED );
		const bool isTranslucentDecal = !isAnimated && !drawn && ( cov == MC_TRANSLUCENT ) && shader->IsDrawn()
			&& ( shader->GetSort() <= SS_DECAL )
			&& shader->TestMaterialFlag( MF_POLYGONOFFSET )
			&& !shader->TestMaterialFlag( MF_PPR )
			&& !shader->TestMaterialFlag( MF_REFRACT );
		if( !drawn && !caster && !isTranslucentDecal )
		{
			continue;
		}

		const bool hasSky = SsrRtShaderHasSkyStage( shader );
		const bool guiSensitive = shader->IsEmissive() && !shader->HasGui();
		const bool isDynamic = ( shader->ConstantRegisters() == NULL ) || hasSky;
		if( isDynamic )
		{
			feEntry->hasAnyDynamic = true;
		}
		if( guiSensitive )
		{
			feEntry->hasAnyGuiSensitive = true;
		}

		const uint32 localSurfIdx = ( uint32 )payload->surfaces.Num();
		ssrRtFeSurfMeta_t meta;
		meta.origSurfIdx = s;
		meta.localSurfIdx = localSurfIdx;
		meta.shader = shader;
		meta.hasSky = hasSky;
		meta.isDynamic = isDynamic;
		meta.guiSensitive = guiSensitive;
		feEntry->surfMeta.Append( meta );

		const emissivePanel_t* emissivePanel = ( worldAreaNum >= 0 && world != NULL ) ? world->FindEmissivePanelForAreaSurface( worldAreaNum, s ) : NULL;
		const float* regs = SsrRtEvaluateShaderRegs( shader, parms, view, emissivePanel, scratchRegs );

		ssrRtSurfaceEval_t evalSurf;
		SsrRtEvaluateSurfaceFrontend( shader, parms, view, regs, drawn || isTranslucentDecal, isDynamic, payload->inters, payload->stages, evalSurf );
		payload->surfaces.Append( evalSurf );

		const bool isAlpha = ( cov == MC_PERFORATED ) && SsrRtShaderHasAlphaStage( shader );
		const cullType_t cull = shader->GetCullType();
		const bool twoSided = ( cull == CT_TWO_SIDED );
		const bool flip = ( cull == CT_BACK_SIDED );
		const bool applyPolygonOffset = !isAnimated && shader->TestMaterialFlag( MF_POLYGONOFFSET );
		const int bucketIdx = isTranslucentDecal ? ( twoSided ? 17 : 16 ) : ( ( twoSided ? 1 : 0 ) | ( isAlpha ? 2 : 0 ) | ( drawn ? 4 : 0 ) | ( caster ? 8 : 0 ) );
		ssrRtBucketBuild_t& bb = payload->buckets[bucketIdx];

		int localBaseVert = 0;
		if( isAnimated )
		{
			localBaseVert = bb.skinVerts.Num();
			SsrRtReserve( bb.skinVerts, localBaseVert + numVerts );
			for( int v = 0; v < numVerts; v++ )
			{
				const idDrawVert& dv = srcVerts[v];
				const idVec3 n( VERTEX_BYTE_TO_FLOAT( dv.normal[0] ), VERTEX_BYTE_TO_FLOAT( dv.normal[1] ), VERTEX_BYTE_TO_FLOAT( dv.normal[2] ) );
				const idVec3 t( VERTEX_BYTE_TO_FLOAT( dv.tangent[0] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[1] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[2] ) );
				const idVec2 st = dv.GetTexCoord();
				const uint32 j0 = Min( ( uint32 )dv.color[0], maxJointIdx );
				const uint32 j1 = Min( ( uint32 )dv.color[1], maxJointIdx );
				const uint32 j2 = Min( ( uint32 )dv.color[2], maxJointIdx );
				const uint32 j3 = Min( ( uint32 )dv.color[3], maxJointIdx );
				const uint32 jp = j0 | ( j1 << 8 ) | ( j2 << 16 ) | ( j3 << 24 );
				const uint32 wp = ( uint32 )dv.color2[0] | ( ( uint32 )dv.color2[1] << 8 ) | ( ( uint32 )dv.color2[2] << 16 ) | ( ( uint32 )dv.color2[3] << 24 );

				rtSkinVert_t& sv = bb.skinVerts[localBaseVert + v];
				sv.pos = dv.xyz;
				sv.jointsPacked = jp;
				sv.normalS.Set( n.x, n.y, n.z, st.x );
				sv.tangentT.Set( t.x, t.y, t.z, st.y );
				sv.weightsPacked = wp;
				sv.bitangentSign = VERTEX_BYTE_TO_FLOAT( dv.tangent[3] );
				sv.pad0 = 0u;
				sv.pad1 = 0u;
			}
		}
		else
		{
			localBaseVert = bb.posVerts.Num();
			SsrRtReserve( bb.posVerts, localBaseVert + numVerts );
			SsrRtReserve( bb.verts, localBaseVert + numVerts );
			for( int v = 0; v < numVerts; v++ )
			{
				const idDrawVert& dv = srcVerts[v];
				bb.posVerts[localBaseVert + v] = dv.xyz;

				const idVec3 n( VERTEX_BYTE_TO_FLOAT( dv.normal[0] ), VERTEX_BYTE_TO_FLOAT( dv.normal[1] ), VERTEX_BYTE_TO_FLOAT( dv.normal[2] ) );
				const idVec3 t( VERTEX_BYTE_TO_FLOAT( dv.tangent[0] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[1] ), VERTEX_BYTE_TO_FLOAT( dv.tangent[2] ) );
				const idVec3 bt = n.Cross( t ) * VERTEX_BYTE_TO_FLOAT( dv.tangent[3] );
				const idVec2 st = dv.GetTexCoord();
				const uint32 color = ( uint32 )dv.color[0] | ( ( uint32 )dv.color[1] << 8 ) | ( ( uint32 )dv.color[2] << 16 ) | ( ( uint32 )dv.color[3] << 24 );

				rtVertex_t& rv = bb.verts[localBaseVert + v];
				rv.pos = dv.xyz;
				rv.color = color;
				rv.normalS.Set( n.x, n.y, n.z, st.x );
				rv.tangentT.Set( t.x, t.y, t.z, st.y );
				rv.bitangent.Set( bt.x, bt.y, bt.z, 0.0f );
			}

			// Bias non-fallback coplanar decals slightly forward along area-weighted face normal (< 0.05 rayBiasMin) to eliminate BVH tie-breaking Z-fighting
			if( applyPolygonOffset )
			{
				idList<idVec3, TAG_RENDER> polyOffsetNormals;
				polyOffsetNormals.SetNum( numVerts );
				for( int v = 0; v < numVerts; v++ )
				{
					polyOffsetNormals[v].Zero();
				}
				const int numPolyTris = numIndexes / 3;
				for( int t = 0; t < numPolyTris; t++ )
				{
					const uint32 i0 = srcIndexes[t * 3 + 0];
					uint32 i1 = srcIndexes[t * 3 + 1];
					uint32 i2 = srcIndexes[t * 3 + 2];
					if( flip )
					{
						SwapValues( i1, i2 );
					}
					const idVec3& a = srcVerts[i0].xyz;
					const idVec3& bPos = srcVerts[i1].xyz;
					const idVec3& c = srcVerts[i2].xyz;
					const idVec3 gn = ( c - a ).Cross( bPos - a );
					polyOffsetNormals[i0] += gn;
					polyOffsetNormals[i1] += gn;
					polyOffsetNormals[i2] += gn;
				}
				static const float SSR_RT_POLYGON_OFFSET_NUDGE = 0.03f;
				for( int v = 0; v < numVerts; v++ )
				{
					idVec3 nudgeN = polyOffsetNormals[v];
					if( nudgeN.LengthSqr() > 1e-20f )
					{
						nudgeN.Normalize();
					}
					else
					{
						const idVec3 fallbackN = bb.verts[localBaseVert + v].normalS.ToVec3();
						if( fallbackN.LengthSqr() > 1e-20f )
						{
							nudgeN = fallbackN;
							nudgeN.Normalize();
						}
						else
						{
							nudgeN.Set( 0.0f, 0.0f, 1.0f );
						}
					}
					const idVec3 nudgedPos = bb.posVerts[localBaseVert + v] + nudgeN * SSR_RT_POLYGON_OFFSET_NUDGE;
					bb.posVerts[localBaseVert + v] = nudgedPos;
					bb.verts[localBaseVert + v].pos = nudgedPos;
				}
			}
		}

		const int numTris = numIndexes / 3;
		const int baseIdx = bb.indexes.Num();
		const int baseTri = bb.tris.Num();
		SsrRtReserve( bb.indexes, baseIdx + numTris * 3 );
		SsrRtReserve( bb.triVerts, ( baseTri + numTris ) * 4 );
		SsrRtReserve( bb.tris, baseTri + numTris );
		for( int t = 0; t < numTris; t++ )
		{
			uint32 i0 = srcIndexes[t * 3 + 0];
			uint32 i1 = srcIndexes[t * 3 + 1];
			uint32 i2 = srcIndexes[t * 3 + 2];
			if( flip )
			{
				SwapValues( i1, i2 );
			}
			const uint32 li0 = ( uint32 )localBaseVert + i0;
			const uint32 li1 = ( uint32 )localBaseVert + i1;
			const uint32 li2 = ( uint32 )localBaseVert + i2;
			bb.indexes[baseIdx + t * 3 + 0] = li0;
			bb.indexes[baseIdx + t * 3 + 1] = li1;
			bb.indexes[baseIdx + t * 3 + 2] = li2;

			uint32* tv = &bb.triVerts[( baseTri + t ) * 4];
			tv[0] = li0;
			tv[1] = li1;
			tv[2] = li2;
			tv[3] = 0u;

			idVec4 rec( 0.0f, 0.0f, 1.0f, 0.0f );
			if( !isAnimated )
			{
				const idVec3& a = bb.posVerts[li0];
				const idVec3& bPos = bb.posVerts[li1];
				const idVec3& c = bb.posVerts[li2];
				idVec3 gn = ( c - a ).Cross( bPos - a );
				if( gn.LengthSqr() > 1e-20f )
				{
					gn.Normalize();
				}
				else
				{
					gn.Set( 0.0f, 0.0f, 1.0f );
				}
				rec.Set( gn.x, gn.y, gn.z, 0.0f );
			}
			memcpy( &rec.w, &localSurfIdx, sizeof( localSurfIdx ) );
			bb.tris[baseTri + t] = rec;
		}
		if( isTranslucentDecal )
		{
			for( int v = 0; v < numVerts; v++ )
			{
				bb.localBounds.AddPoint( bb.posVerts[localBaseVert + v] );
			}
		}
		if( bb.isAlpha )
		{
			bb.localSurfaces.AddUnique( localSurfIdx );
		}
		payload->hasAnyGeometry = true;
	}

	feEntry->numRtSurfaces = ( uint32 )payload->surfaces.Num();
	feEntry->hasAnyGeometry = payload->hasAnyGeometry;
	return payload;
}

void R_GatherSsrRtView( viewDef_t* viewDef )
{
	if( viewDef == NULL )
	{
		return;
	}
	viewDef->ssrRtView = NULL;

	if( !SsrRtPass::IsDeviceSupported() || s_PubPassInvalid.load( std::memory_order_acquire ) )
	{
		R_SsrRtClearFeScratch();
		return;
	}
	if( !r_ssrRtFallback.GetBool() || ( !r_ssr.GetBool() && !r_ppr.GetBool() ) )
	{
		R_SsrRtClearFeScratch();
		return;
	}
	const bool wantSsr = r_ssr.GetBool() && viewDef->ssrSurfaces;
	const bool wantPprOpaque = r_ppr.GetBool() && viewDef->pprView != NULL && viewDef->pprView->numOpaquePlanes > 0;
	if( ( !wantSsr && !wantPprOpaque ) || r_ssrTestHitPosition.GetBool() )
	{
		return;
	}
	if( !viewDef->isMainView || viewDef->isSubview )
	{
		return;
	}
	if( viewDef->targetRender != NULL || ( viewDef->renderView.rdflags & ( RDF_IRRADIANCE | RDF_NOAMBIENT ) ) )
	{
		return;
	}
	if( !R_UseHiZ() || r_renderMode.GetInteger() != RENDERMODE_DOOM )
	{
		return;
	}
	if( !viewDef->invalidateHistory && s_PubSsrSleeping.load( std::memory_order_acquire ) && !( viewDef->ssrBlood && r_useSSR.GetBool() ) && !( viewDef->ssrGlass && r_useSSR.GetBool() ) && !wantPprOpaque )
	{
		return;
	}

	idRenderWorldLocal* world = viewDef->renderWorld;
	if( world == NULL || world->NumAreas() <= 0 )
	{
		return;
	}

	const uint64 curWorldKey = ( uint64 )( uintptr_t )world;
	const int curWorldSerial = world->shadowCacheWorldSerial;
	const uint64 curEpoch = s_PubEpoch.load( std::memory_order_acquire );
	const uint64 pubExecuted = s_PubExecutedSeq.load( std::memory_order_acquire );
	const lightListView_t* llv = viewDef->lightListView;
	const bool decalBrushBlendActive = ( world->HasDecalProjs()
										 && r_decalBrushBlend.GetBool() && r_dualLayerPbr.GetBool()
										 && llv != NULL && llv->lists && llv->allMaterials && llv->expandMaterials );

	if( curWorldKey != s_FeWorldKey || curWorldSerial != s_FeWorldSerial || curEpoch != s_FeEpoch || decalBrushBlendActive != s_FeDecalBrushBlend )
	{
		R_SsrRtClearFeModels();
		s_FeWorldKey = curWorldKey;
		s_FeWorldSerial = curWorldSerial;
		s_FeEpoch = curEpoch;
		s_FeDecalBrushBlend = decalBrushBlendActive;
	}
	else if( s_PublishedConfirmations.Num() > 0 )
	{
		for( int i = 0; i < s_PublishedConfirmations.Num(); i++ )
		{
			const ssrRtBuiltKey_t& k = s_PublishedConfirmations[i];
			ssrRtFeModel_t* e = R_SsrRtFindFeModel( k.modelId, k.geomGen, k.customShader, k.customSkin );
			if( e != NULL )
			{
				e->confirmed = true;
			}
		}
		s_PublishedConfirmations.SetNum( 0 );
	}

	const uint64 gatherSeq = ++s_FeGatherSeq;
	const int numAreas = world->NumAreas();
	const uint32 lightAreaWords = ( uint32 )( ( numAreas + 31 ) / 32 );

	// Persistent frontend scratch lists (SetNum(0) avoids per-frame heap churn; freed on feature-off / reclaim)
	s_FeScratchAllocated = true;
	idList<ssrRtPayloadBox_t*, TAG_RENDER>& newPayloads = s_FeScratch.newPayloads;
	idList<ssrRtInstSnapshot_t, TAG_RENDER>& instances = s_FeScratch.instances;
	idList<uint32, TAG_RENDER>& instAreas = s_FeScratch.instAreas;
	idList<uint32, TAG_RENDER>& dynSurfMap = s_FeScratch.dynSurfMap;
	idList<ssrRtSurfaceEval_t, TAG_RENDER>& dynSurfaces = s_FeScratch.dynSurfaces;
	idList<ssrRtInterEval_t, TAG_RENDER>& dynInters = s_FeScratch.dynInters;
	idList<ssrRtStageEval_t, TAG_RENDER>& dynStages = s_FeScratch.dynStages;
	idList<float, TAG_RENDER>& scratchRegs = s_FeScratch.scratchRegs;
	idList<uint32, TAG_RENDER>& lightAreaPool = s_FeScratch.lightAreaPool;
	idList<ssrRtLightCand_t, TAG_RENDER>& regLightCands = s_FeScratch.regLightCands;
	idList<ssrRtLightCand_t, TAG_RENDER>& blendLightCands = s_FeScratch.blendLightCands;
	idList<ssrRtLightOrder_t, TAG_RENDER>& lightOrder = s_FeScratch.lightOrder;
	idList<int, TAG_RENDER>& entitySeenStamp = s_FeScratch.entitySeenStamp;
	idList<int, TAG_RENDER>& lightSeenStamp = s_FeScratch.lightSeenStamp;
	idList<uint32, TAG_RENDER>& tempInstAreas = s_FeScratch.tempInstAreas;
	idList<uint32, TAG_RENDER>& lightAreaMask = s_FeScratch.lightAreaMask;
	idList<ssrRtAnimCand_t, TAG_RENDER>& animReadyCands = s_FeScratch.animReadyCands;
	idList<ssrRtAnimCand_t, TAG_RENDER>& animOffscreenCands = s_FeScratch.animOffscreenCands;
	idList<idJointMat, TAG_RENDER>& animJoints = s_FeScratch.animJoints;
	idList<idJointMat, TAG_RENDER>& sibJointsStorage = s_FeScratch.sibJointsStorage;

	newPayloads.SetNum( 0 );
	instances.SetNum( 0 );
	instAreas.SetNum( 0 );
	dynSurfMap.SetNum( 0 );
	dynSurfaces.SetNum( 0 );
	dynInters.SetNum( 0 );
	dynStages.SetNum( 0 );
	lightAreaPool.SetNum( 0 );
	regLightCands.SetNum( 0 );
	blendLightCands.SetNum( 0 );
	lightOrder.SetNum( 0 );
	tempInstAreas.SetNum( 0 );
	animReadyCands.SetNum( 0 );
	animOffscreenCands.SetNum( 0 );
	animJoints.SetNum( 0 );

	bool stampWrapped = false;
	if( s_FeScratch.seenStamp >= INT_MAX - 1 || s_FeScratch.seenStamp <= 0 )
	{
		s_FeScratch.seenStamp = 1;
		stampWrapped = true;
	}
	else
	{
		s_FeScratch.seenStamp++;
	}
	const int seenStamp = s_FeScratch.seenStamp;

	const int numEntityDefs = world->entityDefs.Num();
	if( stampWrapped )
	{
		if( numEntityDefs > entitySeenStamp.Num() )
		{
			entitySeenStamp.SetNum( numEntityDefs );
		}
		if( entitySeenStamp.Num() > 0 )
		{
			memset( entitySeenStamp.Ptr(), 0, ( size_t )entitySeenStamp.Num() * sizeof( int ) );
		}
	}
	else if( numEntityDefs > entitySeenStamp.Num() )
	{
		const int prevNum = entitySeenStamp.Num();
		entitySeenStamp.SetNum( numEntityDefs );
		memset( entitySeenStamp.Ptr() + prevNum, 0, ( size_t )( numEntityDefs - prevNum ) * sizeof( int ) );
	}

	const int numLightDefs = world->lightDefs.Num();
	if( stampWrapped )
	{
		if( numLightDefs > lightSeenStamp.Num() )
		{
			lightSeenStamp.SetNum( numLightDefs );
		}
		if( lightSeenStamp.Num() > 0 )
		{
			memset( lightSeenStamp.Ptr(), 0, ( size_t )lightSeenStamp.Num() * sizeof( int ) );
		}
	}
	else if( numLightDefs > lightSeenStamp.Num() )
	{
		const int prevNum = lightSeenStamp.Num();
		lightSeenStamp.SetNum( numLightDefs );
		memset( lightSeenStamp.Ptr() + prevNum, 0, ( size_t )( numLightDefs - prevNum ) * sizeof( int ) );
	}

	int frameBuiltModels = 0;
	int frameBuiltTris = 0;
	const idVec3 eyeAbs = viewDef->renderView.vieworg;
	const idVec3d renderOriginD = viewDef->renderOrigin;
	const double ox = renderOriginD.x;
	const double oy = renderOriginD.y;
	const double oz = renderOriginD.z;

	// Grid areas (baked image & geometry only; backend decides live vs baked lightsets)
	ssrRtGridAreaSnapshot_t* gridAreas = ( ssrRtGridAreaSnapshot_t* )R_FrameAlloc( numAreas * ( int )sizeof( ssrRtGridAreaSnapshot_t ), FRAME_ALLOC_UNKNOWN );
	for( int a = 0; a < numAreas; a++ )
	{
		ssrRtGridAreaSnapshot_t& G = gridAreas[a];
		G.valid = false;
		G.bakedImage = NULL;
		const LightGrid& grid = world->portalAreas[a].lightGrid;
		if( grid.lightGridBounds[0] <= 0 || grid.lightGridBounds[1] <= 0 || grid.lightGridBounds[2] <= 0 ||
				grid.lightGridSize.x <= 0.0f || grid.lightGridSize.y <= 0.0f || grid.lightGridSize.z <= 0.0f )
		{
			continue;
		}
		if( grid.irradianceImage == NULL )
		{
			continue;
		}
		const idVec3 gridOrigRel = ( idVec3d( grid.lightGridOrigin ) - renderOriginD ).ToVec3();
		G.origin.Set( gridOrigRel.x, gridOrigRel.y, gridOrigRel.z, 1.0f );
		G.size.Set( grid.lightGridSize.x, grid.lightGridSize.y, grid.lightGridSize.z, 1.0f );
		G.bounds.Set( ( float )grid.lightGridBounds[0], ( float )grid.lightGridBounds[1], ( float )grid.lightGridBounds[2], 1.0f );
		R_LightGridTileParms( grid, G.tile );
		G.bakedImage = grid.irradianceImage;
		G.valid = true;
	}

	lightAreaMask.SetNum( ( int )lightAreaWords );

	auto appendEntityInstance = [&]( idRenderEntityLocal* edef, int homeArea, const idRenderModel* modelPtr, const idRenderModelStatic* staticModel,
									 bool isAnimated, int numJoints, uint32 firstJoint, uint64 poseHash, float distSq )
	{
		const renderEntity_t& parms = edef->parms;
		if( staticModel->ssrRtModelId == 0 )
		{
			staticModel->ssrRtModelId = s_NextModelId.fetch_add( 1, std::memory_order_relaxed );
		}
		const uint64 modelId = staticModel->ssrRtModelId;
		const uint32 geomGen = staticModel->ssrRtGeomGen;

		ssrRtFeModel_t* feEntry = R_SsrRtFindFeModel( modelId, geomGen, parms.customShader, parms.customSkin );
		if( feEntry == NULL )
		{
			const bool overBudget = ( frameBuiltModels > 0 ) && ( frameBuiltModels >= SSR_RT_MAX_FRAME_BUILD_MODELS || frameBuiltTris >= SSR_RT_MAX_FRAME_BUILD_TRIS );
			if( overBudget )
			{
				return;
			}
			feEntry = new ssrRtFeModel_t();
			feEntry->modelId = modelId;
			feEntry->geomGen = geomGen;
			feEntry->customShader = parms.customShader;
			feEntry->customSkin = parms.customSkin;
			feEntry->numRtSurfaces = 0u;
			feEntry->hasAnyGeometry = false;
			feEntry->hasAnyDynamic = false;
			feEntry->hasAnyGuiSensitive = false;
			feEntry->confirmed = false;
			feEntry->sentSeq = gatherSeq;

			ssrRtModelPayload_t* payload = R_SsrRtBuildModelPayloadInternal( modelPtr, staticModel, isAnimated, numJoints, modelId, geomGen, parms.customShader, parms.customSkin, homeArea, world, decalBrushBlendActive, viewDef->renderView, parms, feEntry );
			staticModel->ssrRtCached = true;

			const int feIdx = s_FeModels.Append( feEntry );
			s_FeModelHash.Add( SsrRtHashModelKey( modelId, geomGen, parms.customShader, parms.customSkin ), feIdx );

			ssrRtPayloadBox_t* box = ( ssrRtPayloadBox_t* )R_FrameAlloc( ( int )sizeof( ssrRtPayloadBox_t ), FRAME_ALLOC_UNKNOWN );
			new( box ) ssrRtPayloadBox_t();
			box->ptr.store( payload, std::memory_order_release );
			box->frameNext = s_FramePayloadHeads[s_CurrentSmpSlot];
			s_FramePayloadHeads[s_CurrentSmpSlot] = box;
			newPayloads.Append( box );

			int totalPayloadTris = 0;
			for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
			{
				totalPayloadTris += payload->buckets[b].tris.Num();
			}
			frameBuiltModels++;
			frameBuiltTris += totalPayloadTris;
		}
		else if( !feEntry->confirmed && feEntry->sentSeq <= pubExecuted && ( gatherSeq - feEntry->sentSeq ) > ( uint64 )NUM_FRAME_DATA )
		{
			// Previous frame carrying this payload was dropped before backend Execute; rebuild under budget
			const bool overBudget = ( frameBuiltModels > 0 ) && ( frameBuiltModels >= SSR_RT_MAX_FRAME_BUILD_MODELS || frameBuiltTris >= SSR_RT_MAX_FRAME_BUILD_TRIS );
			if( !overBudget )
			{
				ssrRtModelPayload_t* payload = R_SsrRtBuildModelPayloadInternal( modelPtr, staticModel, isAnimated, numJoints, modelId, geomGen, parms.customShader, parms.customSkin, homeArea, world, decalBrushBlendActive, viewDef->renderView, parms, feEntry );
				feEntry->sentSeq = gatherSeq;
				staticModel->ssrRtCached = true;

				ssrRtPayloadBox_t* box = ( ssrRtPayloadBox_t* )R_FrameAlloc( ( int )sizeof( ssrRtPayloadBox_t ), FRAME_ALLOC_UNKNOWN );
				new( box ) ssrRtPayloadBox_t();
				box->ptr.store( payload, std::memory_order_release );
				box->frameNext = s_FramePayloadHeads[s_CurrentSmpSlot];
				s_FramePayloadHeads[s_CurrentSmpSlot] = box;
				newPayloads.Append( box );

				int totalPayloadTris = 0;
				for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
				{
					totalPayloadTris += payload->buckets[b].tris.Num();
				}
				frameBuiltModels++;
				frameBuiltTris += totalPayloadTris;
			}
		}

		if( !feEntry->hasAnyGeometry )
		{
			return;
		}

		uint32 gridAreaIdx = ( homeArea >= 0 && gridAreas[homeArea].valid ) ? ( uint32 )homeArea : SSR_RT_AREA_NONE;
		tempInstAreas.SetNum( 0 );
		for( areaReference_t* r = edef->entityRefs; r != NULL; r = r->ownerNext )
		{
			if( r->area != NULL && r->area->areaNum >= 0 && r->area->areaNum < numAreas )
			{
				const int rArea = r->area->areaNum;
				if( gridAreaIdx == SSR_RT_AREA_NONE && gridAreas[rArea].valid )
				{
					gridAreaIdx = ( uint32 )rArea;
				}
				tempInstAreas.AddUnique( ( uint32 )rArea );
			}
		}
		if( tempInstAreas.Num() == 0 && homeArea >= 0 )
		{
			tempInstAreas.Append( ( uint32 )homeArea );
		}
		const uint32 firstInstArea = ( uint32 )instAreas.Num();
		const uint32 numInstAreas = ( uint32 )tempInstAreas.Num();
		for( int ai = 0; ai < tempInstAreas.Num(); ai++ )
		{
			instAreas.Append( tempInstAreas[ai] );
		}

		const bool hasGui = ( parms.gui[0] != NULL || parms.gui[1] != NULL || parms.gui[2] != NULL );
		const bool needDynMap = feEntry->hasAnyDynamic || ( parms.referenceShader != NULL ) || ( hasGui && feEntry->hasAnyGuiSensitive );
		uint32 firstDynMap = 0u;
		uint32 numDynMap = 0u;
		if( needDynMap && feEntry->numRtSurfaces > 0u )
		{
			firstDynMap = ( uint32 )dynSurfMap.Num();
			numDynMap = feEntry->numRtSurfaces;
			SsrRtReserve( dynSurfMap, ( int )( firstDynMap + numDynMap ) );
			memset( dynSurfMap.Ptr() + firstDynMap, 0, ( size_t )numDynMap * sizeof( uint32 ) );

			int worldAreaNum = -1;
			if( !isAnimated && idStr::Icmpn( staticModel->Name(), "_area", 5 ) == 0 )
			{
				worldAreaNum = atoi( staticModel->Name() + 5 );
				if( homeArea >= 0 && worldAreaNum != homeArea )
				{
					worldAreaNum = homeArea;
				}
			}

			for( int ms = 0; ms < feEntry->surfMeta.Num(); ms++ )
			{
				const ssrRtFeSurfMeta_t& sm = feEntry->surfMeta[ms];
				const bool surfDyn = sm.isDynamic || ( parms.referenceShader != NULL ) || ( hasGui && sm.guiSensitive );
				if( !surfDyn )
				{
					continue;
				}
				const emissivePanel_t* emissivePanel = ( worldAreaNum >= 0 ) ? world->FindEmissivePanelForAreaSurface( worldAreaNum, sm.origSurfIdx ) : NULL;
				const float* regs = SsrRtEvaluateShaderRegs( sm.shader, parms, viewDef->renderView, emissivePanel, scratchRegs );
				const materialCoverage_t dynCov = sm.shader->Coverage();
				const bool drawn = sm.shader->IsDrawn() && ( dynCov == MC_OPAQUE || dynCov == MC_PERFORATED ||
					( !isAnimated && dynCov == MC_TRANSLUCENT && ( sm.shader->GetSort() <= SS_DECAL ) && sm.shader->TestMaterialFlag( MF_POLYGONOFFSET ) && !sm.shader->TestMaterialFlag( MF_PPR ) && !sm.shader->TestMaterialFlag( MF_REFRACT ) ) );

				ssrRtSurfaceEval_t evalSurf;
				SsrRtEvaluateSurfaceFrontend( sm.shader, parms, viewDef->renderView, regs, drawn, true, dynInters, dynStages, evalSurf );
				const uint32 dynSurfIdx = ( uint32 )dynSurfaces.Append( evalSurf );
				dynSurfMap[firstDynMap + sm.localSurfIdx] = dynSurfIdx | SSR_RT_DYN_BIT;
			}
		}

		const idVec3 relOrigin = ( idVec3d( parms.origin ) - renderOriginD ).ToVec3();
		ssrRtInstSnapshot_t inst;
		inst.modelId = modelId;
		inst.geomGen = geomGen;
		inst.customShader = parms.customShader;
		inst.customSkin = parms.customSkin;
		inst.areaIndex = gridAreaIdx;
		inst.suppressShadowInLightID = ( uint32 )parms.suppressShadowInLightID;
		inst.firstInstArea = firstInstArea;
		inst.numInstAreas = numInstAreas;
		inst.firstDynSurfMap = firstDynMap;
		inst.numDynSurfMap = numDynMap;
		inst.modelToWorld[0].Set( parms.axis[0][0], parms.axis[1][0], parms.axis[2][0], relOrigin.x );
		inst.modelToWorld[1].Set( parms.axis[0][1], parms.axis[1][1], parms.axis[2][1], relOrigin.y );
		inst.modelToWorld[2].Set( parms.axis[0][2], parms.axis[1][2], parms.axis[2][2], relOrigin.z );
		inst.noShadow = parms.noShadow || ( parms.suppressShadowInViewID != 0 && parms.suppressShadowInViewID == viewDef->renderView.viewID );
		inst.isAnimated = isAnimated;
		inst.entityUniqueId = isAnimated ? ( ( edef->uniqueId != 0 ) ? edef->uniqueId : ( edef->index + 1 ) ) : 0;
		inst.firstJoint = firstJoint;
		inst.numJoints = ( uint32 )numJoints;
		inst.poseHash = poseHash;
		inst.distToEyeSq = distSq;
		instances.Append( inst );
	};

	const bool animEnabled = r_ssrRtAnim.GetBool();
	const bool allowPlayerBody = animEnabled && r_ssrRtPlayerBody.GetBool();
	const bool allowOffscreen = animEnabled && r_ssrRtAnimOffscreen.GetBool();
	const float offscreenMaxDist = Max( 64.0f, r_ssrRtAnimOffscreenDist.GetFloat() );
	const float offscreenMaxDistSq = offscreenMaxDist * offscreenMaxDist;

	for( int a = 0; a < numAreas; a++ )
	{
		if( viewDef->connectedAreas != NULL && !viewDef->connectedAreas[a] )
		{
			continue;
		}
		portalArea_t* area = &world->portalAreas[a];

		for( areaReference_t* eref = area->entityRefs.areaNext; eref != &area->entityRefs; eref = eref->areaNext )
		{
			idRenderEntityLocal* edef = eref->entity;
			if( edef == NULL || edef->index < 0 || edef->index >= numEntityDefs )
			{
				continue;
			}
			if( entitySeenStamp[edef->index] == seenStamp )
			{
				continue;
			}
			entitySeenStamp[edef->index] = seenStamp;

			const renderEntity_t& parms = edef->parms;
			if( parms.hModel == NULL || parms.weaponDepthHack || parms.modelDepthHack != 0.0f )
			{
				continue;
			}
			const bool isPlayerSuppressed = ( parms.suppressSurfaceInViewID != 0 && parms.suppressSurfaceInViewID == viewDef->renderView.viewID );
			if( isPlayerSuppressed && !allowPlayerBody )
			{
				continue;
			}
			if( parms.allowSurfaceInViewID && parms.allowSurfaceInViewID != viewDef->renderView.viewID )
			{
				continue;
			}
			if( parms.xrayIndex == 2 )
			{
				continue;
			}
			if( ( parms.entityFlags & ( RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) != 0 )
			{
				continue;
			}

			const dynamicModel_t dynType = parms.hModel->IsDynamicModel();
			if( animEnabled && dynType == DM_CACHED && parms.hModel->NumJoints() > 0 && parms.hModel->NumRtSkinSurfaces() > 0 )
			{
				float distSq = 0.0f;
				const idBounds& gb = edef->globalReferenceBounds;
				if( !gb.IsCleared() )
				{
					const idVec3 clamped(
						idMath::ClampFloat( gb[0].x, gb[1].x, eyeAbs.x ),
						idMath::ClampFloat( gb[0].y, gb[1].y, eyeAbs.y ),
						idMath::ClampFloat( gb[0].z, gb[1].z, eyeAbs.z ) );
					distSq = ( clamped - eyeAbs ).LengthSqr();
				}
				else
				{
					distSq = ( parms.origin - eyeAbs ).LengthSqr();
				}

				const bool poseCurrent = ( edef->dynamicModel != NULL ) && ( edef->dynamicModelFrameCount == tr.frameCount || parms.callback == NULL );
				if( poseCurrent && !isPlayerSuppressed )
				{
					ssrRtAnimCand_t c;
					c.edef = edef;
					c.homeArea = a;
					c.distSq = distSq;
					c.isPlayerSuppressed = false;
					animReadyCands.Append( c );
				}
				else if( isPlayerSuppressed || ( allowOffscreen && distSq <= offscreenMaxDistSq ) )
				{
					ssrRtAnimCand_t c;
					c.edef = edef;
					c.homeArea = a;
					c.distSq = distSq;
					c.isPlayerSuppressed = isPlayerSuppressed;
					animOffscreenCands.Append( c );
				}
				continue;
			}

			if( isPlayerSuppressed || parms.callback != NULL || ( parms.entityFlags & RE_FLAG_NO_STATIC_SHADOW_CACHE ) != 0 || dynType != DM_STATIC )
			{
				continue;
			}

			const idRenderModelStatic* staticModel = dynamic_cast<const idRenderModelStatic*>( parms.hModel );
			if( staticModel == NULL )
			{
				continue;
			}
			appendEntityInstance( edef, a, parms.hModel, staticModel, false, 0, 0u, 0ull, 0.0f );
		}

		// Lights reachable in connected areas (regular + blend)
		for( areaReference_t* lref = area->lightRefs.areaNext; lref != &area->lightRefs; lref = lref->areaNext )
		{
			idRenderLightLocal* ldef = lref->light;
			if( ldef == NULL || ldef->index < 0 || ldef->index >= numLightDefs )
			{
				continue;
			}
			if( lightSeenStamp[ldef->index] == seenStamp )
			{
				continue;
			}
			lightSeenStamp[ldef->index] = seenStamp;

			if( ldef->parms.allowLightInViewID && ldef->parms.allowLightInViewID != viewDef->renderView.viewID )
			{
				continue;
			}
			if( ldef->parms.suppressLightInViewID && ldef->parms.suppressLightInViewID == viewDef->renderView.viewID )
			{
				continue;
			}
			const idMaterial* lightShader = ldef->lightShader;
			if( lightShader == NULL || lightShader->IsFogLight() )
			{
				continue;
			}
			const bool blendLight = lightShader->IsBlendLight();
			if( blendLight && r_skipBlendLights.GetBool() )
			{
				continue;
			}

			// Compute light-to-area mask with closed-portal cutoff parity
			memset( lightAreaMask.Ptr(), 0, ( size_t )lightAreaWords * sizeof( uint32 ) );
			bool anyArea = false;
			for( const areaReference_t* ref = ldef->references; ref != NULL; ref = ref->ownerNext )
			{
				if( ref->area != NULL && ref->area->areaNum >= 0 && ref->area->areaNum < numAreas )
				{
					const int la = ref->area->areaNum;
					if( viewDef->connectedAreas != NULL && !viewDef->connectedAreas[la] )
					{
						continue;
					}
					if( SsrRtRayBakeLightAreaCutOff( world, ldef, la ) )
					{
						continue;
					}
					lightAreaMask[la >> 5] |= ( 1u << ( la & 31 ) );
					anyArea = true;
				}
			}
			if( !anyArea )
			{
				continue;
			}

			scratchRegs.SetNum( Max( 1, lightShader->GetNumRegisters() ) );
			viewLight_t vLight;
			viewEmitter_t vEmitter;
			if( !R_BakeViewLight( ldef, viewDef->renderView, scratchRegs.Ptr(), &vEmitter, &vLight, false ) )
			{
				continue;
			}
			recordLight_t base;
			R_LightListBakeRecord( &vLight, r_lightScale.GetFloat(), base );

			const bool emitter = !blendLight && R_LightUsesEmitterPath( &vLight );
			const bool shadows = !blendLight && ldef->LightCastsShadows();
			const bool ambient = !blendLight && lightShader->IsAmbientLight();
			uint32 baseFlags = 0u;
			if( shadows )				baseFlags |= SSR_RT_LIGHT_SHADOWS;
			if( ldef->parms.parallel )	baseFlags |= SSR_RT_LIGHT_PARALLEL;
			if( ambient )				baseFlags |= SSR_RT_LIGHT_AMBIENT;
			if( ldef->parms.pointLight )baseFlags |= SSR_RT_LIGHT_POINT;
			if( ldef->parms.noSpecular )			baseFlags |= SSR_RT_LIGHT_NOSPECULAR;
			if( ldef->parms.noSpecularDiffuseOnly )	baseFlags |= SSR_RT_LIGHT_BOUNCE_NOSPEC;
			if( emitter )				baseFlags |= SSR_RT_LIGHT_EMITTER;
			if( blendLight )			baseFlags |= SSR_RT_LIGHT_BLEND;
			const uint32 spectrumBits = ( ( uint32 )lightShader->Spectrum() & 0xFFFFu ) << 16u;

			const idVec3 origRel( ( float )( ( double )base.originInvRadiusSq.x - ox ),
								  ( float )( ( double )base.originInvRadiusSq.y - oy ),
								  ( float )( ( double )base.originInvRadiusSq.z - oz ) );
			const idBounds& gb = ldef->globalLightBounds;
			const idVec4 boundsMinRel( ( float )( ( double )gb[0].x - ox ), ( float )( ( double )gb[0].y - oy ), ( float )( ( double )gb[0].z - oz ), 0.0f );
			const idVec4 boundsMaxRel( ( float )( ( double )gb[1].x - ox ), ( float )( ( double )gb[1].y - oy ), ( float )( ( double )gb[1].z - oz ), 0.0f );

			auto shiftPlane = [&]( const idVec4& p ) -> idVec4
			{
				const double nw = ( double )p.w + ( double )p.x * ox + ( double )p.y * oy + ( double )p.z * oz;
				return idVec4( p.x, p.y, p.z, ( float )nw );
			};

			const float distSq = ldef->parms.parallel ? 0.0f : ( ldef->globalLightOrigin - eyeAbs ).LengthSqr();
			uint32 lightAreaOff = SSR_RT_NO_INDEX;
			auto ensureLightAreaStored = [&]() -> uint32
			{
				if( lightAreaOff == SSR_RT_NO_INDEX )
				{
					lightAreaOff = ( uint32 )lightAreaPool.Num();
					if( lightAreaWords > 0u )
					{
						SsrRtReserve( lightAreaPool, ( int )( lightAreaOff + lightAreaWords ) );
						memcpy( lightAreaPool.Ptr() + lightAreaOff, lightAreaMask.Ptr(), ( size_t )lightAreaWords * sizeof( uint32 ) );
					}
				}
				return lightAreaOff;
			};
			for( int st = 0; st < lightShader->GetNumStages(); st++ )
			{
				const shaderStage_t* stage = lightShader->GetStage( st );
				if( !scratchRegs[stage->conditionRegister] )
				{
					continue;
				}
				const int* reg = stage->color.registers;
				if( emitter && ldef->parms.emitter.textureMode == EMT_COLOR &&
						scratchRegs[reg[0]] <= 0.0f && scratchRegs[reg[1]] <= 0.0f && scratchRegs[reg[2]] <= 0.0f )
				{
					continue;
				}
				int blendWord = 0;
				if( blendLight )
				{
					blendWord = RtBlendWord( stage->drawStateBits );
					if( blendWord < 0 )
					{
						continue;
					}
				}

				ssrRtLightCand_t cand;
				cand.distSq = distSq;
				cand.areaBitsOffset = 0u;
				rtLight_t& L = cand.snap.data;
				memset( &L, 0, sizeof( L ) );
				L.originInvRadiusSq.Set( origRel.x, origRel.y, origRel.z, base.originInvRadiusSq.w );
				if( blendLight )
				{
					L.color.Set( idMath::ClampFloat( 0.0f, 1.0f, scratchRegs[reg[0]] ),
								 idMath::ClampFloat( 0.0f, 1.0f, scratchRegs[reg[1]] ),
								 idMath::ClampFloat( 0.0f, 1.0f, scratchRegs[reg[2]] ),
								 idMath::ClampFloat( 0.0f, 1.0f, scratchRegs[reg[3]] ) );
				}
				else
				{
					L.color.Set( r_lightScale.GetFloat() * scratchRegs[reg[0]],
								 r_lightScale.GetFloat() * scratchRegs[reg[1]],
								 r_lightScale.GetFloat() * scratchRegs[reg[2]],
								 base.color.w );
					if( L.color.x <= 0.0f && L.color.y <= 0.0f && L.color.z <= 0.0f )
					{
						continue;
					}
				}
				cand.areaBitsOffset = ensureLightAreaStored();
				L.spotDir = base.spotDir;
				L.boundsMin = boundsMinRel;
				L.boundsMax = boundsMaxRel;

				idPlane projPlanes[4];
				for( int p = 0; p < 4; p++ )
				{
					projPlanes[p] = vLight.lightProject[p];
				}
				L.volumeS = shiftPlane( projPlanes[0].ToVec4() );
				L.volumeT = shiftPlane( projPlanes[1].ToVec4() );

				uint32 stFlags = baseFlags;
				if( stage->texture.hasMatrix && !emitter && !blendLight )
				{
					float matrix[16];
					RB_GetShaderTextureMatrix( scratchRegs.Ptr(), &stage->texture, matrix );
					idPlane matPlanes[3] = { projPlanes[0], projPlanes[1], projPlanes[2] };
					RB_BakeTextureMatrixIntoTexgen( matPlanes, matrix );
					projPlanes[0] = matPlanes[0];
					projPlanes[1] = matPlanes[1];
					stFlags |= SSR_RT_LIGHT_MATRIX;
				}
				for( int p = 0; p < 4; p++ )
				{
					L.lightProject[p] = shiftPlane( projPlanes[p].ToVec4() );
				}

				L.meta[0] = ( stFlags & 0xFFFFu ) | spectrumBits;
				L.meta[1] = blendLight ? ( uint32 )blendWord : ( uint32 )ldef->parms.lightId;
				cand.snap.isEmitter = emitter;
				cand.snap.recordUniqueId = blendLight ? 0 : ldef->uniqueId;
				if( emitter )
				{
					cand.snap.projImage = NULL;
					cand.snap.falloffImage = NULL;
					L.emitter[0] = vEmitter.parms[0];
					L.emitter[1] = vEmitter.parms[1];
					L.emitter[2] = vEmitter.parms[2];
					regLightCands.Append( cand );
					break;
				}
				cand.snap.projImage = stage->texture.image;
				cand.snap.falloffImage = vLight.falloffImage;
				if( blendLight )
				{
					blendLightCands.Append( cand );
				}
				else
				{
					regLightCands.Append( cand );
				}
			}
		}
	}

	if( animOffscreenCands.Num() > 0 )
	{
		for( int i = 0; i < animOffscreenCands.Num(); i++ )
		{
			int best = i;
			for( int j = i + 1; j < animOffscreenCands.Num(); j++ )
			{
				const bool betterPlayer = animOffscreenCands[j].isPlayerSuppressed && !animOffscreenCands[best].isPlayerSuppressed;
				const bool samePlayer = ( animOffscreenCands[j].isPlayerSuppressed == animOffscreenCands[best].isPlayerSuppressed );
				if( betterPlayer || ( samePlayer && animOffscreenCands[j].distSq < animOffscreenCands[best].distSq ) )
				{
					best = j;
				}
			}
			if( best != i )
			{
				SwapValues( animOffscreenCands[i], animOffscreenCands[best] );
			}
		}
		const int poseCap = Min( animOffscreenCands.Num(), SSR_RT_MAX_OFFSCREEN_POSES_PER_FRAME );
		for( int i = 0; i < poseCap; i++ )
		{
			ssrRtAnimCand_t c = animOffscreenCands[i];
			R_EntityDefDynamicModel( c.edef );
			const renderEntity_t& p2 = c.edef->parms;
			if( c.edef->dynamicModel == NULL || p2.hModel == NULL || p2.weaponDepthHack || p2.modelDepthHack != 0.0f ||
				p2.hModel->IsDynamicModel() != DM_CACHED || p2.hModel->NumJoints() <= 0 || p2.hModel->NumRtSkinSurfaces() <= 0 )
			{
				continue;
			}
			animReadyCands.Append( c );
		}
	}

	if( animReadyCands.Num() > 0 )
	{
		for( int i = 0; i < animReadyCands.Num(); i++ )
		{
			int best = i;
			for( int j = i + 1; j < animReadyCands.Num(); j++ )
			{
				if( animReadyCands[j].distSq < animReadyCands[best].distSq )
				{
					best = j;
				}
			}
			if( best != i )
			{
				SwapValues( animReadyCands[i], animReadyCands[best] );
			}
		}

		const int lodBias = idMath::ClampInt( 0, 3, r_ssrRtAnimLodBias.GetInteger() );
		const int protoCount = r_ssrRtAnimProtoCount.GetInteger();
		const int firstAnimInstStart = instances.Num();

		for( int ci = 0; ci < animReadyCands.Num(); ci++ )
		{
			const ssrRtAnimCand_t& c = animReadyCands[ci];
			idRenderEntityLocal* edef = c.edef;
			const renderEntity_t& parms = edef->parms;
			const idRenderModelStatic* snap = dynamic_cast<const idRenderModelStatic*>( edef->dynamicModel );
			idRenderModel* baseModel = parms.hModel;
			const int numJoints = baseModel->NumJoints();
			if( snap == NULL || snap->jointsInverted == NULL || snap->numInvertedJoints < numJoints || numJoints <= 0 )
			{
				continue;
			}

			const idRenderModel* rtSource = baseModel;
			const idJointMat* useJointsInv = snap->jointsInverted;

			if( lodBias > 0 && baseModel->NumLods() > 0 )
			{
				const int pickLod = Min( baseModel->NumLods(), lodBias );
				idRenderModel* sib = baseModel->Lod( pickLod );
				if( sib != NULL && sib != baseModel && sib->IsDynamicModel() == DM_CACHED && sib->NumJoints() == numJoints && sib->NumRtSkinSurfaces() > 0 )
				{
					const int slot = pickLod - 1;
					const idRenderModelStatic* lodSnap = ( slot >= 0 && slot < 3 && edef->lodDynamicModelFrameCount[slot] == tr.frameCount )
						? dynamic_cast<const idRenderModelStatic*>( edef->lodDynamicModel[slot] )
						: NULL;
					if( lodSnap != NULL && lodSnap->jointsInverted != NULL && lodSnap->numInvertedJoints >= numJoints )
					{
						rtSource = sib;
						useJointsInv = lodSnap->jointsInverted;
					}
					else if( parms.joints != NULL && parms.numJoints == numJoints && sib->GetInvertedDefaultPose() != NULL )
					{
						sibJointsStorage.SetNum( numJoints );
						const idJointMat* sibInv = sib->GetInvertedDefaultPose();
						for( int j = 0; j < numJoints; j++ )
						{
							idJointMat::Multiply( sibJointsStorage[j], parms.joints[j], sibInv[j] );
						}
						rtSource = sib;
						useJointsInv = sibJointsStorage.Ptr();
					}
				}
			}

			const idRenderModelStatic* rtStatic = dynamic_cast<const idRenderModelStatic*>( rtSource );
			if( rtStatic == NULL )
			{
				continue;
			}

			const size_t jByteLen = ( size_t )numJoints * sizeof( idJointMat );
			uint64 poseHash = SsrRtHashBytes64( 14695981039346656037ull, useJointsInv, jByteLen );
			if( protoCount > 0 && instances.Num() == firstAnimInstStart )
			{
				poseHash ^= ( ( uint64 )tr.frameCount * 0x9E3779B97F4A7C15ull );
			}

			const uint32 firstJoint = ( uint32 )animJoints.Num();
			animJoints.SetNum( ( int )firstJoint + numJoints );
			memcpy( animJoints.Ptr() + firstJoint, useJointsInv, jByteLen );

			appendEntityInstance( edef, c.homeArea, rtSource, rtStatic, true, numJoints, firstJoint, poseHash, c.distSq );
		}

		if( protoCount > 0 && instances.Num() > firstAnimInstStart )
		{
			const ssrRtInstSnapshot_t protoSrc = instances[firstAnimInstStart];
			int curAnim = 0;
			for( int ii = firstAnimInstStart; ii < instances.Num(); ii++ )
			{
				if( instances[ii].isAnimated )
				{
					curAnim++;
				}
			}
			int cloneIdx = 0;
			while( curAnim < protoCount )
			{
				ssrRtInstSnapshot_t clone = protoSrc;
				clone.entityUniqueId = -( cloneIdx + 1 );
				const int gridIdx = cloneIdx + 1;
				clone.modelToWorld[0].w += ( float )( ( gridIdx % 5 ) - 2 ) * 48.0f;
				clone.modelToWorld[1].w += ( float )( gridIdx / 5 ) * 48.0f;
				clone.poseHash = protoSrc.poseHash ^ ( ( uint64 )( cloneIdx + 1 ) * 0xBF58476D1CE4E5B9ull );
				instances.Append( clone );
				curAnim++;
				cloneIdx++;
			}
		}
	}

	if( instances.Num() == 0 && newPayloads.Num() == 0 )
	{
		return;
	}

	const int keepRegLights = Min( regLightCands.Num(), SSR_RT_MAX_LIGHTS );
	const int keepBlendLights = Min( blendLightCands.Num(), SSR_RT_MAX_BLEND_LIGHTS );
	const int totalLights = keepRegLights + keepBlendLights;

	ssrRtView_t* outView = ( ssrRtView_t* )R_ClearedFrameAlloc( ( int )sizeof( ssrRtView_t ), FRAME_ALLOC_UNKNOWN );
	outView->worldKey = curWorldKey;
	outView->worldSerial = curWorldSerial;
	outView->decalBrushBlendActive = decalBrushBlendActive;
	outView->gatherSeq = gatherSeq;
	outView->ambientScale = R_LightScaleForView( viewDef ) * r_forceAmbient.GetFloat();
	outView->lightAreaWords = lightAreaWords;
	outView->gridAreas = gridAreas;
	outView->numGridAreas = numAreas;

	if( newPayloads.Num() > 0 )
	{
		outView->newPayloads = ( ssrRtPayloadBox_t** )R_FrameAlloc( newPayloads.Num() * ( int )sizeof( ssrRtPayloadBox_t* ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->newPayloads, newPayloads.Ptr(), ( size_t )newPayloads.Num() * sizeof( ssrRtPayloadBox_t* ) );
		outView->numNewPayloads = newPayloads.Num();
	}
	if( instances.Num() > 0 )
	{
		outView->instances = ( ssrRtInstSnapshot_t* )R_FrameAlloc( instances.Num() * ( int )sizeof( ssrRtInstSnapshot_t ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->instances, instances.Ptr(), ( size_t )instances.Num() * sizeof( ssrRtInstSnapshot_t ) );
		outView->numInstances = instances.Num();
	}
	if( instAreas.Num() > 0 )
	{
		outView->instAreas = ( uint32* )R_FrameAlloc( instAreas.Num() * ( int )sizeof( uint32 ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->instAreas, instAreas.Ptr(), ( size_t )instAreas.Num() * sizeof( uint32 ) );
		outView->numInstAreas = instAreas.Num();
	}
	if( dynSurfMap.Num() > 0 )
	{
		outView->dynSurfMap = ( uint32* )R_FrameAlloc( dynSurfMap.Num() * ( int )sizeof( uint32 ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->dynSurfMap, dynSurfMap.Ptr(), ( size_t )dynSurfMap.Num() * sizeof( uint32 ) );
		outView->numDynSurfMap = dynSurfMap.Num();
	}
	if( dynSurfaces.Num() > 0 )
	{
		outView->dynSurfaces = ( ssrRtSurfaceEval_t* )R_FrameAlloc( dynSurfaces.Num() * ( int )sizeof( ssrRtSurfaceEval_t ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->dynSurfaces, dynSurfaces.Ptr(), ( size_t )dynSurfaces.Num() * sizeof( ssrRtSurfaceEval_t ) );
		outView->numDynSurfaces = dynSurfaces.Num();
	}
	if( dynInters.Num() > 0 )
	{
		outView->dynInters = ( ssrRtInterEval_t* )R_FrameAlloc( dynInters.Num() * ( int )sizeof( ssrRtInterEval_t ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->dynInters, dynInters.Ptr(), ( size_t )dynInters.Num() * sizeof( ssrRtInterEval_t ) );
		outView->numDynInters = dynInters.Num();
	}
	if( dynStages.Num() > 0 )
	{
		outView->dynStages = ( ssrRtStageEval_t* )R_FrameAlloc( dynStages.Num() * ( int )sizeof( ssrRtStageEval_t ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->dynStages, dynStages.Ptr(), ( size_t )dynStages.Num() * sizeof( ssrRtStageEval_t ) );
		outView->numDynStages = dynStages.Num();
	}
	if( animJoints.Num() > 0 )
	{
		outView->animJoints = ( idJointMat* )R_FrameAlloc( animJoints.Num() * ( int )sizeof( idJointMat ), FRAME_ALLOC_UNKNOWN );
		memcpy( outView->animJoints, animJoints.Ptr(), ( size_t )animJoints.Num() * sizeof( idJointMat ) );
		outView->numAnimJoints = animJoints.Num();
	}
	if( totalLights > 0 )
	{
		outView->lights = ( ssrRtLightSnapshot_t* )R_FrameAlloc( totalLights * ( int )sizeof( ssrRtLightSnapshot_t ), FRAME_ALLOC_UNKNOWN );
		outView->lightAreas = ( uint32* )R_FrameAlloc( totalLights * ( int )lightAreaWords * ( int )sizeof( uint32 ), FRAME_ALLOC_UNKNOWN );
		outView->numLights = keepRegLights;
		outView->numBlendLights = keepBlendLights;
		int writeIdx = 0;
		auto emitSelectedLights = [&]( const idList<ssrRtLightCand_t, TAG_RENDER>& cands, int keepCount )
		{
			if( keepCount <= 0 )
			{
				return;
			}
			if( cands.Num() <= keepCount )
			{
				for( int i = 0; i < keepCount; i++, writeIdx++ )
				{
					outView->lights[writeIdx] = cands[i].snap;
					if( lightAreaWords > 0u )
					{
						memcpy( outView->lightAreas + writeIdx * ( int )lightAreaWords, lightAreaPool.Ptr() + cands[i].areaBitsOffset, ( size_t )lightAreaWords * sizeof( uint32 ) );
					}
				}
				return;
			}
			lightOrder.SetNum( cands.Num() );
			for( int i = 0; i < cands.Num(); i++ )
			{
				lightOrder[i].distSq = cands[i].distSq;
				lightOrder[i].idx = i;
			}
			std::partial_sort( lightOrder.Ptr(), lightOrder.Ptr() + keepCount, lightOrder.Ptr() + cands.Num(),
				[]( const ssrRtLightOrder_t& a, const ssrRtLightOrder_t& b )
				{
					return ( a.distSq < b.distSq ) || ( a.distSq == b.distSq && a.idx < b.idx );
				} );
			for( int i = 0; i < keepCount; i++, writeIdx++ )
			{
				const ssrRtLightCand_t& src = cands[ lightOrder[i].idx ];
				outView->lights[writeIdx] = src.snap;
				if( lightAreaWords > 0u )
				{
					memcpy( outView->lightAreas + writeIdx * ( int )lightAreaWords, lightAreaPool.Ptr() + src.areaBitsOffset, ( size_t )lightAreaWords * sizeof( uint32 ) );
				}
			}
		};
		emitSelectedLights( regLightCands, keepRegLights );
		emitSelectedLights( blendLightCands, keepBlendLights );
	}

	viewDef->ssrRtView = outView;
}

// =========================================================================
// SsrRtPass Implementation (Backend Thread Only)
// =========================================================================

SsrRtPass::SsrRtPass( nvrhi::IDevice* device )
	: m_Device( device )
	, m_Valid( false )
	, m_MaxBindless( SSR_RT_MAX_BINDLESS )
	, m_CacheEpoch( 1 )
	, m_LastExecutedSeq( 0 )
	, m_FrameExecIndex( 0 )
	, m_FrameExecSeq( -1 )
	, m_DummyCubeInitialized( false )
	, m_DummyShadowInitialized( false )
	, m_MissListCapacity( 0 )
	, m_VertUploaded( 0 )
	, m_TriVertUploaded( 0 )
	, m_TriUploaded( 0 )
	, m_SurfaceUploaded( 0 )
	, m_InterUploaded( 0 )
	, m_AlphaUploaded( 0 )
	, m_StageUploaded( 0 )
	, m_DualLayerUploaded( 0 )
	, m_SkinSrcUploaded( 0 )
	, m_OrphanedBytes( 0 )
	, m_TotalPoolBytes( 0 )
	, m_SkinSrcCap( 0 )
	, m_VertCap( 0 )
	, m_TriVertCap( 0 )
	, m_TriCap( 0 )
	, m_SurfaceCap( 0 )
	, m_InterCap( 0 )
	, m_AlphaCap( 0 )
	, m_StageCap( 0 )
	, m_DualLayerCap( 0 )
	, m_AnimVertCap( 0 )
	, m_AnimVertHighWater( 0 )
	, m_AnimVertBufGen( 1 )
	, m_AnimUpdateEpoch( 0 )
	, m_LastAnimBuildMode( -1 )
	, m_CachedWorldKey( 0 )
	, m_CachedWorldSerial( -1 )
	, m_CachedDecalBrushBlend( false )
	, m_ImageGen( 1 )
	, m_MissSetStampSeq( 1 )
	, m_BlasEpoch( 1 )
	, m_ProfileFrameSlot( 0 )
{
	compile_time_assert( SSR_RT_ZONE_COUNT == sizeof( backEnd.pc.gpuSsrRtZoneMicroSec ) / sizeof( backEnd.pc.gpuSsrRtZoneMicroSec[0] ) );
	compile_time_assert( sizeof( idJointMat ) == 3 * sizeof( idVec4 ) );
	compile_time_assert( sizeof( nvrhi::rt::InstanceDesc ) == 64 );
	for( int s = 0; s < NUM_FRAME_DATA; s++ )
	{
		m_AnimJointCap[s] = 0;
		m_SkinJobCap[s] = 0;
		memset( m_SkinSetKeys[s], 0, sizeof( m_SkinSetKeys[s] ) );
		for( int z = 0; z < SSR_RT_ZONE_COUNT; z++ )
		{
			m_ProfileUsed[s][z] = false;
		}
		m_ProfileFrame[s] = -1000;
	}
	memset( m_ProfileOpen, 0, sizeof( m_ProfileOpen ) );
	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		memset( m_ClassifyInputs[i], 0, sizeof( m_ClassifyInputs[i] ) );
		m_TlasBuildFlags[i] = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
		m_TlasCapacity[i] = 0;
		m_TlasBlasEpoch[i] = 0;
		m_TlasAnimEpoch[i] = 0;
		m_TlasBuilt[i] = false;
		m_InstanceCap[i] = 0;
		m_LightCap[i] = 0;
		m_LightCullCap[i] = 0;
		m_GridAreaCap[i] = 0;
		m_DynSurfMapCap[i] = 0;
		m_DynSurfaceCap[i] = 0;
		m_DynInterCap[i] = 0;
		m_DynAlphaCap[i] = 0;
		m_DynStageCap[i] = 0;
		m_DynDualLayerCap[i] = 0;
		m_LightAreaCap[i] = 0;
		m_InstAreaCap[i] = 0;
		m_TableGen[i] = 0;
		m_TableMaxWritten[i] = 0;
		for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
		{
			memset( m_MissSetKeys[i][f], 0, sizeof( m_MissSetKeys[i][f] ) );
			m_MissSetStamp[i][f] = 0;
		}
	}

	if( m_Device == NULL || m_Device->getGraphicsAPI() != nvrhi::GraphicsAPI::VULKAN )
	{
		return;
	}
	if( !m_Device->queryFeatureSupport( nvrhi::Feature::RayQuery ) || !m_Device->queryFeatureSupport( nvrhi::Feature::RayTracingAccelStruct ) )
	{
		return;
	}

	if( deviceManager != NULL )
	{
		const uint32 devLimit = deviceManager->GetDeviceParams().maxNonUabSampledImages;
		if( devLimit > 0u )
		{
			const uint32 set0Reserve = 64u;
			if( devLimit <= set0Reserve + 64u )
			{
				common->Warning( "SsrRtPass: device maxNonUabSampledImages (%u) too small for bindless RT table; RT fallback disabled", devLimit );
				return;
			}
			m_MaxBindless = Min( SSR_RT_MAX_BINDLESS, devLimit - set0Reserve );
		}
	}

	const idList<shaderMacro_t> noMacros;
	m_ClassifyShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_classify", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_FinalizeShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_finalize", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_MissShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_miss", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_SkinShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_skin", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( !m_ClassifyShader || !m_FinalizeShader || !m_MissShader || !m_SkinShader )
	{
		common->Warning( "SsrRtPass: SPIR-V RT fallback shaders missing (renderprogs2/spirv*/builtin/rt/); RT fallback disabled" );
		return;
	}

	// Samplers matching raybake.inc.hlsl
	{
		nvrhi::SamplerDesc sd;
		sd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::Repeat ).setMaxAnisotropy( 4.0f );
		m_MaterialSampler = m_Device->createSampler( sd );
		sd = nvrhi::SamplerDesc();
		sd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::ClampToBorder ).setBorderColor( nvrhi::Color( 0.0f, 0.0f, 0.0f, 1.0f ) );
		m_LightBorderSampler = m_Device->createSampler( sd );
		sd = nvrhi::SamplerDesc();
		sd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::ClampToEdge );
		m_LinearClampSampler = m_Device->createSampler( sd );
		sd = nvrhi::SamplerDesc();
		sd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::ClampToBorder ).setBorderColor( nvrhi::Color( 0.0f, 0.0f, 0.0f, 0.0f ) );
		m_ZeroAlphaSampler = m_Device->createSampler( sd );
		sd = nvrhi::SamplerDesc();
		sd.setAllFilters( true ).setAllAddressModes( nvrhi::SamplerAddressMode::ClampToBorder ).setBorderColor( nvrhi::Color( 0.0f, 0.0f, 0.0f, 1.0f ) ).setReductionType( nvrhi::SamplerReductionType::Comparison );
		m_ShadowCompareSampler = m_Device->createSampler( sd );
	}

	// Stand-in 1x1 cube texture for unused t_SkyCube0..3 slots + 1x1 UAV dummy debug texture + 1x1 shadow fallbacks
	{
		nvrhi::TextureDesc cd;
		cd.width = 1;
		cd.height = 1;
		cd.arraySize = 6;
		cd.dimension = nvrhi::TextureDimension::TextureCube;
		cd.format = nvrhi::Format::RGBA8_UNORM;
		cd.debugName = "SsrRt/StandInCube";
		cd.initialState = nvrhi::ResourceStates::ShaderResource;
		cd.keepInitialState = true;
		m_DummyCube = m_Device->createTexture( cd );

		nvrhi::TextureDesc dd;
		dd.width = 1;
		dd.height = 1;
		dd.dimension = nvrhi::TextureDimension::Texture2D;
		dd.format = nvrhi::Format::RGBA8_UNORM;
		dd.isUAV = true;
		dd.debugName = "SsrRt/DummyDebug";
		dd.initialState = nvrhi::ResourceStates::ShaderResource;
		dd.keepInitialState = true;
		m_DummyDebug = m_Device->createTexture( dd );

		nvrhi::TextureDesc sdTex;
		sdTex.width = 1;
		sdTex.height = 1;
		sdTex.dimension = nvrhi::TextureDimension::Texture2D;
		sdTex.format = nvrhi::Format::D32;
		sdTex.isRenderTarget = true;
		sdTex.debugName = "SsrRt/DummyShadow";
		sdTex.initialState = nvrhi::ResourceStates::DepthWrite;
		sdTex.keepInitialState = true;
		m_DummyShadowTex = m_Device->createTexture( sdTex );

		m_DummyShadowRowsBuf = RtCreateStructBuffer( m_Device, "SsrRt/DummyShadowRows", 1, sizeof( shadowRow_t ) );
	}

	// Bindless layout created & checked before descriptor tables
	{
		nvrhi::BindlessLayoutDesc tableDesc;
		tableDesc.visibility = nvrhi::ShaderType::Compute;
		tableDesc.firstSlot = 0;
		tableDesc.maxCapacity = m_MaxBindless;
		tableDesc.registerSpaces = { nvrhi::BindingLayoutItem::Texture_SRV( 0 ) };
		m_TableLayout = m_Device->createBindlessLayout( tableDesc );
		if( !m_TableLayout )
		{
			return;
		}
	}

	// Layouts & pipelines
	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::Compute;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 2 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 2 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 3 )
		};
		m_ClassifyLayout = m_Device->createBindingLayout( desc );
		if( !m_ClassifyLayout )
		{
			return;
		}

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_ClassifyLayout };
		pd.CS = m_ClassifyShader;
		m_ClassifyPipeline = m_Device->createComputePipeline( pd );
	}
	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::Compute;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 )
		};
		m_FinalizeLayout = m_Device->createBindingLayout( desc );
		if( !m_FinalizeLayout )
		{
			return;
		}

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_FinalizeLayout };
		pd.CS = m_FinalizeShader;
		m_FinalizePipeline = m_Device->createComputePipeline( pd );
	}
	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::Compute;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 2 ),
			nvrhi::BindingLayoutItem::RayTracingAccelStruct( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 4 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 5 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 6 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 7 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 8 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 9 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 10 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 11 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 12 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 13 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 14 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 15 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 16 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 17 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 18 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 19 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 20 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 21 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 22 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 23 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 24 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 25 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 26 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 27 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 28 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 29 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 30 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 31 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 32 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 33 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 34 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 35 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 36 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 37 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 38 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 39 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 40 ),
			nvrhi::BindingLayoutItem::Sampler( 0 ),
			nvrhi::BindingLayoutItem::Sampler( 1 ),
			nvrhi::BindingLayoutItem::Sampler( 2 ),
			nvrhi::BindingLayoutItem::Sampler( 3 ),
			nvrhi::BindingLayoutItem::Sampler( 4 ),
			nvrhi::BindingLayoutItem::Sampler( 5 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 1 )
		};
		m_MissLayout = m_Device->createBindingLayout( desc );
		if( !m_MissLayout )
		{
			return;
		}

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_MissLayout, m_TableLayout };
		pd.CS = m_MissShader;
		m_MissPipeline = m_Device->createComputePipeline( pd );
	}
	{
		nvrhi::BindingLayoutDesc desc;
		desc.visibility = nvrhi::ShaderType::Compute;
		desc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 )
		};
		m_SkinLayout = m_Device->createBindingLayout( desc );
		if( !m_SkinLayout )
		{
			return;
		}

		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_SkinLayout };
		pd.CS = m_SkinShader;
		m_SkinPipeline = m_Device->createComputePipeline( pd );
	}

	// Shared buffers
	{
		nvrhi::BufferDesc cb;
		cb.byteSize = sizeof( ssrRtConstants_t );
		cb.debugName = "SsrRt/Constants";
		cb.isConstantBuffer = true;
		cb.isVolatile = true;
		cb.maxVersions = 16;
		m_RtConstants = m_Device->createBuffer( cb );

		nvrhi::BufferDesc indDesc;
		indDesc.byteSize = 16;
		indDesc.structStride = 4;
		indDesc.debugName = "SsrRt/IndirectArgs";
		indDesc.canHaveUAVs = true;
		indDesc.isDrawIndirectArgs = true;
		indDesc.initialState = nvrhi::ResourceStates::IndirectArgument;
		indDesc.keepInitialState = true;
		m_IndirectArgs = m_Device->createBuffer( indDesc );

		nvrhi::BufferDesc cntDesc;
		cntDesc.byteSize = 16;
		cntDesc.structStride = 4;
		cntDesc.debugName = "SsrRt/MissCounter";
		cntDesc.canHaveUAVs = true;
		cntDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		cntDesc.keepInitialState = true;
		m_MissCounter = m_Device->createBuffer( cntDesc );

		nvrhi::BindingSetDesc finSet;
		finSet.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 2, m_RtConstants ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, m_IndirectArgs ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, m_MissCounter )
		};
		m_FinalizeSet = m_Device->createBindingSet( finSet, m_FinalizeLayout );

		nvrhi::BufferDesc scb;
		scb.byteSize = 16;
		scb.debugName = "SsrRt/SkinConstants";
		scb.isConstantBuffer = true;
		scb.isVolatile = true;
		scb.maxVersions = 16;
		m_SkinConstBuf = m_Device->createBuffer( scb );
	}

	bool tablesOk = true;
	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		m_BindlessTable[i] = m_Device->createDescriptorTable( m_TableLayout );
		if( !m_BindlessTable[i] )
		{
			tablesOk = false;
			break;
		}
		m_Device->resizeDescriptorTable( m_BindlessTable[i], m_MaxBindless, false );
	}

	m_Valid = tablesOk &&
			  m_ClassifyPipeline && m_FinalizePipeline && m_MissPipeline && m_SkinPipeline &&
			  m_DummyCube && m_DummyDebug && m_DummyShadowTex && m_DummyShadowRowsBuf &&
			  m_RtConstants && m_IndirectArgs && m_MissCounter && m_FinalizeSet && m_SkinConstBuf &&
			  m_MaterialSampler && m_LightBorderSampler && m_LinearClampSampler && m_ZeroAlphaSampler && m_ShadowCompareSampler;
}

SsrRtPass::~SsrRtPass()
{
	InvalidateWorld( true );
	ReleaseFrameResources( true );
	{
		idScopedCriticalSection lock( s_PendingMutex );
		s_PendingCachedWorld = 0;
	}
}

void SsrRtPass::ResetPipelines()
{
	m_ClassifyPipeline = nullptr;
	m_FinalizePipeline = nullptr;
	m_MissPipeline = nullptr;
	m_SkinPipeline = nullptr;
	m_ClassifyShader = nullptr;
	m_FinalizeShader = nullptr;
	m_MissShader = nullptr;
	m_SkinShader = nullptr;
}

bool SsrRtPass::EnsurePipelines()
{
	if( m_ClassifyPipeline && m_FinalizePipeline && m_MissPipeline && m_SkinPipeline )
	{
		return true;
	}
	if( !m_Device || !m_ClassifyLayout || !m_FinalizeLayout || !m_MissLayout || !m_TableLayout || !m_SkinLayout )
	{
		return false;
	}

	const idList<shaderMacro_t> noMacros;
	m_ClassifyShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_classify", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_FinalizeShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_finalize", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_MissShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_miss", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_SkinShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/rt/ssr_rt_skin", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( !m_ClassifyShader || !m_FinalizeShader || !m_MissShader || !m_SkinShader )
	{
		return false;
	}

	{
		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_ClassifyLayout };
		pd.CS = m_ClassifyShader;
		m_ClassifyPipeline = m_Device->createComputePipeline( pd );
	}
	{
		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_FinalizeLayout };
		pd.CS = m_FinalizeShader;
		m_FinalizePipeline = m_Device->createComputePipeline( pd );
	}
	{
		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_MissLayout, m_TableLayout };
		pd.CS = m_MissShader;
		m_MissPipeline = m_Device->createComputePipeline( pd );
	}
	{
		nvrhi::ComputePipelineDesc pd;
		pd.bindingLayouts = { m_SkinLayout };
		pd.CS = m_SkinShader;
		m_SkinPipeline = m_Device->createComputePipeline( pd );
	}

	return m_ClassifyPipeline && m_FinalizePipeline && m_MissPipeline && m_SkinPipeline;
}

void SsrRtPass::ReadProfileQueries( int frameIndex )
{
	const int slot = ( ( frameIndex >= 0 ) ? frameIndex : 0 ) % ( int )NUM_FRAME_DATA;
	m_ProfileFrameSlot = slot;
	const bool older = ( m_ProfileFrame[slot] < frameIndex );
	const bool current = ( m_ProfileFrame[slot] == frameIndex - ( int )NUM_FRAME_DATA );
	for( int z = 0; z < SSR_RT_ZONE_COUNT; z++ )
	{
		uint64 microSec = 0;
		if( m_ProfileUsed[slot][z] && older && m_ProfileQueries[slot][z] && m_Device != NULL )
		{
			const double seconds = m_Device->getTimerQueryTime( m_ProfileQueries[slot][z] );
			m_Device->resetTimerQuery( m_ProfileQueries[slot][z] );
			m_ProfileUsed[slot][z] = false;
			if( current )
			{
				microSec = ( uint64 )( seconds * 1000000.0 );
			}
		}
		backEnd.pc.gpuSsrRtZoneMicroSec[z] = microSec;
	}
	if( older )
	{
		m_ProfileFrame[slot] = frameIndex;
	}
}

void SsrRtPass::ProfileZoneBegin( nvrhi::ICommandList* commandList, ssrRtProfileZone_t zone )
{
	if( !m_Valid || commandList == NULL || m_Device == NULL || !r_ssrRtProfile.GetBool() || !glConfig.timerQueryAvailable )
	{
		return;
	}
	const int slot = m_ProfileFrameSlot;
	if( slot < 0 || slot >= ( int )NUM_FRAME_DATA || m_ProfileUsed[slot][zone] || m_ProfileOpen[zone] )
	{
		return;
	}
	if( !m_ProfileQueries[slot][zone] )
	{
		m_ProfileQueries[slot][zone] = m_Device->createTimerQuery();
	}
	if( !m_ProfileQueries[slot][zone] )
	{
		return;
	}
	commandList->beginTimerQuery( m_ProfileQueries[slot][zone] );
	backEnd.ResetGraphicsStateCache();
	m_ProfileOpen[zone] = true;
}

void SsrRtPass::ProfileZoneEnd( nvrhi::ICommandList* commandList, ssrRtProfileZone_t zone )
{
	if( !m_ProfileOpen[zone] || commandList == NULL )
	{
		return;
	}
	const int slot = m_ProfileFrameSlot;
	commandList->endTimerQuery( m_ProfileQueries[slot][zone] );
	backEnd.ResetGraphicsStateCache();
	m_ProfileOpen[zone] = false;
	m_ProfileUsed[slot][zone] = true;
}

void SsrRtPass::RetireBuffer( int slot, nvrhi::BufferHandle& buf )
{
	if( buf )
	{
		m_RetiredBuffers[slot].Append( buf );
		buf = nullptr;
	}
}

void SsrRtPass::RetireAccelStruct( int slot, nvrhi::rt::AccelStructHandle& as )
{
	if( as )
	{
		m_RetiredAccelStructs[slot].Append( as );
		as = nullptr;
	}
}

void SsrRtPass::RetireBindingSet( int slot, nvrhi::BindingSetHandle& bs )
{
	if( bs )
	{
		m_RetiredBindingSets[slot].Append( bs );
		bs = nullptr;
	}
}

void SsrRtPass::RetireRetiredSlot( int slot )
{
	for( int i = 0; i < m_RetiredAnimSpans[slot].Num(); i++ )
	{
		const rtAnimSpan_t& sp = m_RetiredAnimSpans[slot][i];
		if( sp.bufGen == m_AnimVertBufGen )
		{
			FreeAnimVertSpan( sp.start, sp.count );
		}
	}
	m_RetiredAnimSpans[slot].Clear();
	m_RetiredBuffers[slot].Clear();
	m_RetiredAccelStructs[slot].Clear();
	m_RetiredBindingSets[slot].Clear();
}

uint32 SsrRtPass::AllocAnimVertSpan( uint32 count )
{
	if( count == 0u )
	{
		return 0u;
	}
	for( int i = 0; i < m_AnimVertFree.Num(); i++ )
	{
		rtAnimSpan_t& sp = m_AnimVertFree[i];
		if( sp.bufGen == m_AnimVertBufGen && sp.count >= count )
		{
			const uint32 start = sp.start;
			if( sp.count == count )
			{
				m_AnimVertFree.RemoveIndex( i );
			}
			else
			{
				sp.start += count;
				sp.count -= count;
			}
			return start;
		}
	}
	const uint32 start = m_AnimVertHighWater;
	m_AnimVertHighWater += count;
	return start;
}

void SsrRtPass::FreeAnimVertSpan( uint32 start, uint32 count )
{
	if( count == 0u )
	{
		return;
	}
	rtAnimSpan_t incoming = { start, count, m_AnimVertBufGen };
	int insIdx = 0;
	while( insIdx < m_AnimVertFree.Num() && m_AnimVertFree[insIdx].start < start )
	{
		insIdx++;
	}
	m_AnimVertFree.Insert( incoming, insIdx );

	if( insIdx > 0 )
	{
		rtAnimSpan_t& prev = m_AnimVertFree[insIdx - 1];
		if( prev.start + prev.count == m_AnimVertFree[insIdx].start )
		{
			prev.count += m_AnimVertFree[insIdx].count;
			m_AnimVertFree.RemoveIndex( insIdx );
			insIdx--;
		}
	}
	if( insIdx + 1 < m_AnimVertFree.Num() )
	{
		rtAnimSpan_t& cur = m_AnimVertFree[insIdx];
		const rtAnimSpan_t& nxt = m_AnimVertFree[insIdx + 1];
		if( cur.start + cur.count == nxt.start )
		{
			cur.count += nxt.count;
			m_AnimVertFree.RemoveIndex( insIdx + 1 );
		}
	}
	if( m_AnimVertFree.Num() > 0 )
	{
		const rtAnimSpan_t& tail = m_AnimVertFree[m_AnimVertFree.Num() - 1];
		if( tail.start + tail.count == m_AnimVertHighWater )
		{
			m_AnimVertHighWater = tail.start;
			m_AnimVertFree.SetNum( m_AnimVertFree.Num() - 1 );
		}
	}
}

static nvrhi::rt::AccelStructBuildFlags SsrRtAnimBuildFlags( int buildMode )
{
	if( buildMode == 1 )
	{
		return nvrhi::rt::AccelStructBuildFlags::PreferFastTrace | nvrhi::rt::AccelStructBuildFlags::AllowUpdate;
	}
	if( buildMode == 2 )
	{
		return nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
	}
	return nvrhi::rt::AccelStructBuildFlags::PreferFastBuild;
}

nvrhi::rt::AccelStructHandle SsrRtPass::AcquireAnimBlas( uint32 triCount, uint32 vertCount, int buildMode, bool isAlpha, uint32& outCapTris, uint32& outCapVerts )
{
	const uint32 wantCapTris = SsrRtNextPow2( Max( 64u, triCount ) );
	const uint32 wantCapVerts = Max( wantCapTris * 3u, SsrRtNextPow2( Max( 64u, vertCount ) ) );
	for( int i = 0; i < m_AnimBlasPool.Num(); i++ )
	{
		const rtAnimBlasPoolEntry_t& pe = m_AnimBlasPool[i];
		if( pe.capTris == wantCapTris && pe.capVerts >= vertCount && pe.buildMode == buildMode && pe.isAlpha == isAlpha && pe.blas )
		{
			nvrhi::rt::AccelStructHandle handle = pe.blas;
			outCapTris = pe.capTris;
			outCapVerts = pe.capVerts;
			const int last = m_AnimBlasPool.Num() - 1;
			if( i != last )
			{
				m_AnimBlasPool[i] = m_AnimBlasPool[last];
			}
			m_AnimBlasPool.SetNum( last );
			return handle;
		}
	}

	nvrhi::rt::GeometryTriangles triangles;
	triangles.setVertexBuffer( nullptr ).setVertexOffset( 0 ).setVertexFormat( nvrhi::Format::RGB32_FLOAT )
	.setVertexStride( sizeof( rtVertex_t ) ).setVertexCount( wantCapVerts )
	.setIndexBuffer( nullptr ).setIndexOffset( 0 ).setIndexFormat( nvrhi::Format::R32_UINT ).setIndexCount( wantCapTris * 3u );

	nvrhi::rt::GeometryDesc geom;
	geom.setTriangles( triangles );
	geom.setFlags( isAlpha ? nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation : nvrhi::rt::GeometryFlags::Opaque );

	nvrhi::rt::AccelStructDesc blasDesc;
	blasDesc.setDebugName( "SsrRt/AnimBLAS" );
	blasDesc.addBottomLevelGeometry( geom );
	blasDesc.setBuildFlags( SsrRtAnimBuildFlags( buildMode ) );
	outCapTris = wantCapTris;
	outCapVerts = wantCapVerts;
	return m_Device->createAccelStruct( blasDesc );
}

void SsrRtPass::ReleaseAnimBlas( int retireSlot, nvrhi::rt::AccelStructHandle& blas, uint32 capTris, uint32 capVerts, int buildMode, bool isAlpha )
{
	if( !blas )
	{
		return;
	}
	if( m_AnimBlasPool.Num() < SSR_RT_ANIM_BLAS_POOL_MAX )
	{
		rtAnimBlasPoolEntry_t pe;
		pe.blas = blas;
		pe.capTris = capTris;
		pe.capVerts = capVerts;
		pe.buildMode = buildMode;
		pe.isAlpha = isAlpha;
		m_AnimBlasPool.Append( pe );
		blas = nullptr;
	}
	else
	{
		RetireAccelStruct( retireSlot, blas );
	}
}

void SsrRtPass::RetireAnimEntity( int retireSlot, rtAnimEntity_t* ent, bool poolBlas )
{
	if( ent == NULL )
	{
		return;
	}
	for( int bi = 0; bi < ent->buckets.Num(); bi++ )
	{
		rtAnimEntityBucket_t& ab = ent->buckets[bi];
		for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
		{
			if( poolBlas )
			{
				ReleaseAnimBlas( retireSlot, ab.blas[k], ab.capTris, ab.capVerts, ent->buildMode, ab.isAlpha );
			}
			else
			{
				RetireAccelStruct( retireSlot, ab.blas[k] );
			}
		}
	}
	for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
	{
		if( !ent->hasVertBase[k] )
		{
			continue;
		}
		if( poolBlas )
		{
			FreeAnimVertSpan( ent->vertBase[k], ent->totalAnimVerts );
		}
		else
		{
			rtAnimSpan_t sp = { ent->vertBase[k], ent->totalAnimVerts, m_AnimVertBufGen };
			m_RetiredAnimSpans[retireSlot].Append( sp );
		}
		ent->hasVertBase[k] = false;
	}
}

SsrRtPass::rtAnimEntity_t* SsrRtPass::FindAnimEntity( int entityUniqueId ) const
{
	const int hash = SsrRtHashIntKey( entityUniqueId );
	for( int idx = m_AnimEntityHash.First( hash ); idx >= 0; idx = m_AnimEntityHash.Next( idx ) )
	{
		if( m_AnimEntities[idx]->entityUniqueId == entityUniqueId )
		{
			return m_AnimEntities[idx];
		}
	}
	return NULL;
}

void SsrRtPass::RebuildAnimEntityHash()
{
	m_AnimEntityHash.Clear();
	for( int i = 0; i < m_AnimEntities.Num(); i++ )
	{
		m_AnimEntityHash.Add( SsrRtHashIntKey( m_AnimEntities[i]->entityUniqueId ), i );
	}
}

void SsrRtPass::InvalidateWorld( bool waitIdle )
{
	bool anyLive = ( m_ModelCache.Num() > 0 || m_VertBuf || m_AnimVertBuf || m_SkinSrcBuf ||
					 m_AnimEntities.Num() > 0 || m_AnimBlasPool.Num() > 0 );
	for( uint32 s = 0; s < NUM_FRAME_DATA && !anyLive; s++ )
	{
		anyLive = ( m_SkinSet[s] || m_AnimJointBuf[s] || m_SkinJobBuf[s] );
	}
	for( int i = 0; i < SSR_RT_RING_SLOTS && !anyLive; i++ )
	{
		anyLive = ( m_Tlas[i] || m_ClassifySet[i] || m_RetiredBuffers[i].Num() > 0 ||
					m_RetiredAccelStructs[i].Num() > 0 || m_RetiredBindingSets[i].Num() > 0 ||
					m_RetiredAnimSpans[i].Num() > 0 );
		for( int f = 0; f < SSR_RT_FOG_SLOTS && !anyLive; f++ )
		{
			anyLive = ( bool )m_MissBindingSet[i][f];
		}
	}
	if( waitIdle && m_Device && anyLive )
	{
		m_Device->waitForIdle();
	}

	for( int i = 0; i < m_AnimEntities.Num(); i++ )
	{
		delete m_AnimEntities[i];
	}
	m_AnimEntities.Clear();
	m_AnimEntityHash.Clear();
	m_AnimBlasPool.Clear();

	for( int i = 0; i < m_ModelCache.Num(); i++ )
	{
		delete m_ModelCache[i];
	}
	m_ModelCache.Clear();
	m_ModelHash.Clear();
	m_BuiltKeys.Clear();

	m_Verts.Clear();
	m_TriVerts.Clear();
	m_Tris.Clear();
	m_Surfaces.Clear();
	m_Inters.Clear();
	m_Alphas.Clear();
	m_Stages.Clear();
	m_DualLayers.Clear();
	m_SkinSrcVerts.Clear();
	m_VertUploaded = 0;
	m_TriVertUploaded = 0;
	m_TriUploaded = 0;
	m_SurfaceUploaded = 0;
	m_InterUploaded = 0;
	m_AlphaUploaded = 0;
	m_StageUploaded = 0;
	m_DualLayerUploaded = 0;
	m_SkinSrcUploaded = 0;
	m_OrphanedBytes = 0;
	m_TotalPoolBytes = 0;

	m_VertBuf = nullptr;		m_VertCap = 0;
	m_TriVertBuf = nullptr;		m_TriVertCap = 0;
	m_TriBuf = nullptr;			m_TriCap = 0;
	m_SurfaceBuf = nullptr;		m_SurfaceCap = 0;
	m_InterBuf = nullptr;		m_InterCap = 0;
	m_AlphaBuf = nullptr;		m_AlphaCap = 0;
	m_StageBuf = nullptr;		m_StageCap = 0;
	m_DualLayerBuf = nullptr;	m_DualLayerCap = 0;
	m_SkinSrcBuf = nullptr;		m_SkinSrcCap = 0;

	m_AnimVertBuf = nullptr;
	m_AnimVertCap = 0;
	m_AnimVertHighWater = 0;
	m_AnimVertBufGen++;
	m_AnimVertFree.Clear();
	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		m_SkinSet[s] = nullptr;
		memset( m_SkinSetKeys[s], 0, sizeof( m_SkinSetKeys[s] ) );
		m_AnimJointBuf[s] = nullptr;	m_AnimJointCap[s] = 0;
		m_SkinJobBuf[s] = nullptr;		m_SkinJobCap[s] = 0;
	}
	m_AnimUpdateEpoch++;
	m_LastAnimBuildMode = -1;

	m_Images.Clear();
	m_ImageHash.Clear();
	m_SkyCubes.Clear();
	m_ImageGen++;

	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		m_Tlas[i] = nullptr;
		m_TlasBuildFlags[i] = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
		m_TlasCapacity[i] = 0;
		m_TlasBlasEpoch[i] = 0;
		m_TlasAnimEpoch[i] = 0;
		m_TlasInstCache[i].Clear();
		m_TlasBuilt[i] = false;
		for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
		{
			m_MissBindingSet[i][f] = nullptr;
			memset( m_MissSetKeys[i][f], 0, sizeof( m_MissSetKeys[i][f] ) );
			m_MissSetStamp[i][f] = 0;
		}
		m_TableTex[i].Clear();
		m_RetiredAnimSpans[i].Clear();
		RetireRetiredSlot( i );
	}
	m_BlasEpoch++;
	m_CachedWorldKey = 0;
	m_CachedWorldSerial = -1;
	m_CachedDecalBrushBlend = false;
	{
		idScopedCriticalSection lock( s_PendingMutex );
		s_PendingCachedWorld = 0;
	}
	m_CacheEpoch++;
}

void SsrRtPass::InvalidateImages( bool waitIdle )
{
	if( m_Device && ( m_Images.Num() > 0 || m_SkyCubes.Num() > 0 || m_ModelCache.Num() > 0 ) )
	{
		InvalidateWorld( waitIdle );
	}
}

void SsrRtPass::InvalidateModel( uint64 modelId, uint32 geomGen, int retireSlot )
{
	if( modelId == 0 )
	{
		return;
	}
	bool anyRemoved = false;
	for( int i = m_ModelCache.Num() - 1; i >= 0; i-- )
	{
		rtModelEntry_t* e = m_ModelCache[i];
		if( e->modelId == modelId && ( geomGen == UINT32_MAX || e->geomGen == geomGen ) )
		{
			uint64 orphaned = 0;
			for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
			{
				rtModelBucket_t& bk = e->buckets[b];
				if( bk.blas )
				{
					RetireAccelStruct( retireSlot, bk.blas );
				}
				if( bk.blasIndexBuf )
				{
					RetireBuffer( retireSlot, bk.blasIndexBuf );
				}
				if( bk.valid )
				{
					const uint64 vSize = e->isAnimated ? sizeof( rtSkinVert_t ) : sizeof( rtVertex_t );
					orphaned += ( uint64 )bk.vertCount * vSize +
								( uint64 )bk.triCount * ( 4u * sizeof( uint32 ) + sizeof( idVec4 ) );
				}
			}
			orphaned += ( uint64 )e->numSurfaces * sizeof( rtSurface_t ) +
						( uint64 )e->poolInters * sizeof( rtInter_t ) +
						( uint64 )e->poolAlphas * sizeof( rtAlpha_t ) +
						( uint64 )e->poolStages * sizeof( rtStage_t ) +
						( uint64 )e->poolDualLayers * sizeof( rtDualLayer_t );
			m_OrphanedBytes += orphaned;

			const int lastIdx = m_ModelCache.Num() - 1;
			if( i != lastIdx )
			{
				m_ModelCache[i] = m_ModelCache[lastIdx];
			}
			m_ModelCache.SetNum( lastIdx );
			delete e;
			anyRemoved = true;
		}
	}

	bool anyAnimRemoved = false;
	for( int i = m_AnimEntities.Num() - 1; i >= 0; i-- )
	{
		rtAnimEntity_t* ae = m_AnimEntities[i];
		if( ae->modelId == modelId && ( geomGen == UINT32_MAX || ae->geomGen == geomGen ) )
		{
			RetireAnimEntity( retireSlot, ae, false );
			const int lastIdx = m_AnimEntities.Num() - 1;
			if( i != lastIdx )
			{
				m_AnimEntities[i] = m_AnimEntities[lastIdx];
			}
			m_AnimEntities.SetNum( lastIdx );
			delete ae;
			anyAnimRemoved = true;
		}
	}
	if( anyAnimRemoved )
	{
		RebuildAnimEntityHash();
		m_AnimUpdateEpoch++;
	}

	if( anyRemoved )
	{
		m_ModelHash.Clear();
		for( int i = 0; i < m_ModelCache.Num(); i++ )
		{
			const rtModelEntry_t* e = m_ModelCache[i];
			m_ModelHash.Add( SsrRtHashModelKey( e->modelId, e->geomGen, e->customShader, e->customSkin ), i );
		}
		m_BlasEpoch++;
	}
}

void SsrRtPass::ClearSsrSetCache( bool waitIdle )
{
	bool hadSets = false;
	for( int i = 0; i < SSR_RT_RING_SLOTS && !hadSets; i++ )
	{
		hadSets = ( ( bool )m_ClassifySet[i] || m_RetiredBindingSets[i].Num() > 0 );
		for( int f = 0; f < SSR_RT_FOG_SLOTS && !hadSets; f++ )
		{
			hadSets = ( bool )m_MissBindingSet[i][f];
		}
	}
	if( waitIdle && m_Device && hadSets )
	{
		m_Device->waitForIdle();
	}
	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		m_ClassifySet[i] = nullptr;
		memset( m_ClassifyInputs[i], 0, sizeof( m_ClassifyInputs[i] ) );
		for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
		{
			m_MissBindingSet[i][f] = nullptr;
			memset( m_MissSetKeys[i][f], 0, sizeof( m_MissSetKeys[i][f] ) );
			m_MissSetStamp[i][f] = 0;
		}
		m_RetiredBindingSets[i].Clear();
	}
}

void SsrRtPass::ReleaseFrameResources( bool waitIdle )
{
	bool anyLive = ( m_MissList || m_AnimVertBuf || m_AnimEntities.Num() > 0 || m_AnimBlasPool.Num() > 0 );
	for( int i = 0; i < SSR_RT_RING_SLOTS && !anyLive; i++ )
	{
		anyLive = ( m_ClassifySet[i] || m_Tlas[i] || m_InstanceBuf[i] || m_LightBuf[i] || m_GridAreaBuf[i] ||
					m_DynSurfMapBuf[i] || m_DynSurfaceBuf[i] || m_DynInterBuf[i] || m_DynAlphaBuf[i] || m_DynStageBuf[i] ||
					m_DynDualLayerBuf[i] || m_LightAreaBuf[i] || m_InstAreaBuf[i] ||
					m_RetiredBuffers[i].Num() > 0 || m_RetiredAccelStructs[i].Num() > 0 || m_RetiredBindingSets[i].Num() > 0 ||
					m_RetiredAnimSpans[i].Num() > 0 );
		for( int f = 0; f < SSR_RT_FOG_SLOTS && !anyLive; f++ )
		{
			anyLive = ( bool )m_MissBindingSet[i][f];
		}
	}
	for( uint32 s = 0; s < NUM_FRAME_DATA && !anyLive; s++ )
	{
		anyLive = ( m_SkinSet[s] || m_AnimJointBuf[s] || m_SkinJobBuf[s] );
		for( int z = 0; z < SSR_RT_ZONE_COUNT && !anyLive; z++ )
		{
			anyLive = ( bool )m_ProfileQueries[s][z];
		}
	}
	if( waitIdle && m_Device && anyLive )
	{
		m_Device->waitForIdle();
	}
	for( int i = 0; i < m_AnimEntities.Num(); i++ )
	{
		delete m_AnimEntities[i];
	}
	m_AnimEntities.Clear();
	m_AnimEntityHash.Clear();
	m_AnimBlasPool.Clear();
	m_AnimVertBuf = nullptr;
	m_AnimVertCap = 0;
	m_AnimVertHighWater = 0;
	m_AnimVertBufGen++;
	m_AnimVertFree.Clear();
	m_LastAnimBuildMode = -1;
	for( uint32 s = 0; s < NUM_FRAME_DATA; s++ )
	{
		m_SkinSet[s] = nullptr;
		memset( m_SkinSetKeys[s], 0, sizeof( m_SkinSetKeys[s] ) );
		m_AnimJointBuf[s] = nullptr;	m_AnimJointCap[s] = 0;
		m_SkinJobBuf[s] = nullptr;		m_SkinJobCap[s] = 0;
		for( int z = 0; z < SSR_RT_ZONE_COUNT; z++ )
		{
			m_ProfileQueries[s][z] = nullptr;
			m_ProfileUsed[s][z] = false;
		}
		m_ProfileFrame[s] = -1000;
	}
	memset( m_ProfileOpen, 0, sizeof( m_ProfileOpen ) );
	m_MissList = nullptr;
	m_MissListCapacity = 0;
	for( int i = 0; i < SSR_RT_RING_SLOTS; i++ )
	{
		m_ClassifySet[i] = nullptr;
		memset( m_ClassifyInputs[i], 0, sizeof( m_ClassifyInputs[i] ) );
		m_Tlas[i] = nullptr;
		m_TlasBuildFlags[i] = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
		m_TlasCapacity[i] = 0;
		m_TlasBlasEpoch[i] = 0;
		m_TlasAnimEpoch[i] = 0;
		m_TlasInstCache[i].Clear();
		m_TlasBuilt[i] = false;
		m_InstanceBuf[i] = nullptr;		m_InstanceCap[i] = 0;
		m_LightBuf[i] = nullptr;		m_LightCap[i] = 0;
		m_LightCullBuf[i] = nullptr;	m_LightCullCap[i] = 0;
		m_GridAreaBuf[i] = nullptr;		m_GridAreaCap[i] = 0;
		m_DynSurfMapBuf[i] = nullptr;	m_DynSurfMapCap[i] = 0;
		m_DynSurfaceBuf[i] = nullptr;	m_DynSurfaceCap[i] = 0;
		m_DynInterBuf[i] = nullptr;		m_DynInterCap[i] = 0;
		m_DynAlphaBuf[i] = nullptr;		m_DynAlphaCap[i] = 0;
		m_DynStageBuf[i] = nullptr;		m_DynStageCap[i] = 0;
		m_DynDualLayerBuf[i] = nullptr;	m_DynDualLayerCap[i] = 0;
		m_LightAreaBuf[i] = nullptr;	m_LightAreaCap[i] = 0;
		m_InstAreaBuf[i] = nullptr;		m_InstAreaCap[i] = 0;
		for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
		{
			m_MissBindingSet[i][f] = nullptr;
			memset( m_MissSetKeys[i][f], 0, sizeof( m_MissSetKeys[i][f] ) );
			m_MissSetStamp[i][f] = 0;
		}
		m_TableTex[i].Clear();
		m_RetiredAnimSpans[i].Clear();
		RetireRetiredSlot( i );
	}
	m_FrameInstances.Clear();
	m_FrameInstanceData.Clear();
}

void SsrRtPass::DrainBuiltKeys( idList<ssrRtBuiltKey_t, TAG_RENDER>& out )
{
	if( m_BuiltKeys.Num() == 0 )
	{
		return;
	}
	for( int i = 0; i < m_BuiltKeys.Num(); i++ )
	{
		out.Append( m_BuiltKeys[i] );
	}
	m_BuiltKeys.SetNum( 0 );
}

int SsrRtPass::FindCachedModel( uint64 modelId, uint32 geomGen, const idMaterial* customShader, const idDeclSkin* customSkin ) const
{
	const int hash = SsrRtHashModelKey( modelId, geomGen, customShader, customSkin );
	for( int idx = m_ModelHash.First( hash ); idx >= 0; idx = m_ModelHash.Next( idx ) )
	{
		const rtModelEntry_t* e = m_ModelCache[idx];
		if( e->modelId == modelId && e->geomGen == geomGen && e->customShader == customShader && e->customSkin == customSkin )
		{
			return idx;
		}
	}
	return -1;
}

uint32 SsrRtPass::RegisterImage( idImage* image, idImage* fallback, nvrhi::ICommandList* commandList, bool strictFallback )
{
	if( image == NULL )
	{
		image = fallback;
	}
	if( image == NULL )
	{
		return strictFallback ? SSR_RT_NO_INDEX : 0u;
	}

	auto findExisting = [&]( idImage* img ) -> int
	{
		const int hash = SsrRtHashImagePtr( img );
		for( int i = m_ImageHash.First( hash ); i >= 0; i = m_ImageHash.Next( i ) )
		{
			if( m_Images[i] == img )
			{
				return i;
			}
		}
		return -1;
	};

	auto ensureValid = [&]( idImage* img ) -> bool
	{
		if( img == NULL )
		{
			return false;
		}
		if( !img->IsLoaded() )
		{
			img->ActuallyLoadImage( true, commandList );
		}
		const idImageOpts& opts = img->GetOpts();
		if( !img->IsLoaded() || img->GetTextureHandle() == NULL || opts.textureType != DTT_2D || opts.isRenderTarget || opts.samples > 1 )
		{
			return false;
		}
		if( opts.isUAV )
		{
			m_FrameUavTexes.AddUnique( img->GetTextureHandle().Get() );
		}
		return true;
	};

	auto capFallbackSlot = [&]() -> uint32
	{
		if( fallback == globalImages->defaultRmaoImage && m_Images.Num() > 4 && m_Images[4] == globalImages->defaultRmaoImage )
		{
			return 4u;
		}
		return 0u;
	};

	if( !ensureValid( image ) )
	{
		if( image == fallback || fallback == NULL || !ensureValid( fallback ) )
		{
			if( strictFallback )
			{
				return SSR_RT_NO_INDEX;
			}
			image = globalImages->whiteImage;
			if( !ensureValid( image ) )
			{
				return capFallbackSlot();
			}
		}
		else
		{
			image = fallback;
		}
	}

	const int existing = findExisting( image );
	if( existing >= 0 )
	{
		return ( uint32 )existing;
	}
	if( ( uint32 )m_Images.Num() >= m_MaxBindless )
	{
		static bool warnedBindlessCap = false;
		if( !warnedBindlessCap )
		{
			warnedBindlessCap = true;
			common->Warning( "SsrRtPass: bindless image table reached capacity (%u); excess images skipped", m_MaxBindless );
		}
		return strictFallback ? SSR_RT_NO_INDEX : capFallbackSlot();
	}
	const int slotIdx = m_Images.Append( image );
	m_ImageHash.Add( SsrRtHashImagePtr( image ), slotIdx );
	return ( uint32 )slotIdx;
}

int SsrRtPass::RegisterCube( idImage* image, nvrhi::ICommandList* commandList )
{
	if( image == NULL )
	{
		return -1;
	}
	const int idx = m_SkyCubes.FindIndex( image );
	if( idx >= 0 )
	{
		return idx;
	}
	if( m_SkyCubes.Num() >= SSR_RT_CUBE_SLOTS )
	{
		return -1;
	}
	if( !image->IsLoaded() )
	{
		image->ActuallyLoadImage( true, commandList );
	}
	const idImageOpts& opts = image->GetOpts();
	if( !image->IsLoaded() || image->GetTextureHandle() == NULL || opts.textureType != DTT_CUBIC || opts.isRenderTarget || image->GetTextureHandle()->getDesc().dimension != nvrhi::TextureDimension::TextureCube )
	{
		return -1;
	}
	return m_SkyCubes.Append( image );
}

static void SsrRtImageDimMip( idImage* img, float& outMaxDim, float& outMaxMip )
{
	if( img != NULL && img->GetTextureHandle() != NULL )
	{
		const nvrhi::TextureDesc& td = img->GetTextureHandle()->getDesc();
		outMaxDim = ( float )Max( 1u, Max( td.width, td.height ) );
		outMaxMip = ( float )Max( 0, ( int )td.mipLevels - 1 );
		return;
	}
	const idVec2i res = ( img != NULL ) ? img->GetUploadResolution() : idVec2i( 1, 1 );
	outMaxDim = ( float )Max( 1, Max( res.x, res.y ) );
	outMaxMip = 0.0f;
}

static void SsrRtFillInter(
	const ssrRtInterEval_t& isrc,
	uint32 bumpIdx,
	uint32 diffIdx,
	uint32 specIdx,
	idImage* liveBumpImage,
	idImage* liveDiffImage,
	rtInter_t& idst )
{
	memset( &idst, 0, sizeof( idst ) );
	idst.images[0] = bumpIdx;
	idst.images[1] = diffIdx;
	idst.images[2] = specIdx;
	idst.images[3] = isrc.isSsr ? SSR_RT_INTER_SSR : 0u;
	idst.images[3] |= isrc.interFlags;	// WP-BC7-SLOTS: SSR_RT_INTER_SCALAR_METALLIC + 8-bit metal in bits 8..15
	// liveDiffImage is the table's entry ( RegisterImage loaded it or took the fallback ), so GetOpts().format / colorFormat is valid
	if( liveDiffImage != NULL && ( liveDiffImage->GetOpts().format == FMT_BC7_SRGB || liveDiffImage->GetOpts().colorFormat != CFM_YCOCG_DXT5 ) )
	{
		idst.images[3] |= SSR_RT_INTER_DIFFUSE_BC7;
	}
	float diffMaxDim = 512.0f, diffMaxMip = 0.0f;
	float bumpMaxDim = 512.0f, bumpMaxMip = 0.0f;
	SsrRtImageDimMip( liveDiffImage, diffMaxDim, diffMaxMip );
	SsrRtImageDimMip( liveBumpImage, bumpMaxDim, bumpMaxMip );
	idst.vertexColor.Set( isrc.vertexColor.x, isrc.vertexColor.y, diffMaxDim, bumpMaxDim );
	idst.bumpS = isrc.bumpS;
	idst.bumpT = isrc.bumpT;
	idst.diffuseS = isrc.diffuseS;
	idst.diffuseT = isrc.diffuseT;
	idst.specularS = isrc.specularS;
	idst.specularT = isrc.specularT;
	idst.diffuseColor.Set( isrc.diffuseColor.x, isrc.diffuseColor.y, isrc.diffuseColor.z, diffMaxMip );
	idst.specularColor.Set( isrc.specularColor.x, isrc.specularColor.y, isrc.specularColor.z, bumpMaxMip );
}

static void SsrRtFillDualLayer(
	const ssrRtDualLayerEval_t& dl,
	uint32 bumpBIdx,
	uint32 diffBIdx,
	uint32 specBIdx,
	idImage* bumpBImg,
	idImage* diffBImg,
	const idImage* specBImg,
	const idImage* specAImg,
	rtDualLayer_t& ddst )
{
	memset( &ddst, 0, sizeof( ddst ) );
	ddst.images[0] = bumpBIdx;
	ddst.images[1] = diffBIdx;
	ddst.images[2] = specBIdx;
	uint32 dlFlags = 0u;
	if( dl.blendFromRed )
	{
		dlFlags |= 4u;
	}
	if( specBImg != NULL && specBImg->GetUsage() == TD_SPECULAR_PBR_RMAOD )
	{
		dlFlags |= 1u;
	}
	// diffBImg is the table's entry ( RegisterImage loaded it or took the fallback ): BC7_SRGB vs YCoCg-DXT5 vs plain RGBA sRGB
	if( diffBImg != NULL && diffBImg->GetOpts().format == FMT_BC7_SRGB )
	{
		dlFlags |= 64u;
	}
	else if( diffBImg != NULL && diffBImg->GetOpts().colorFormat == CFM_YCOCG_DXT5 )
	{
		dlFlags |= 32u;
	}
	if( specAImg != NULL && specAImg->GetUsage() == TD_SPECULAR_PBR_RMAOD )
	{
		dlFlags |= 16u;
	}
	float diffMaxDim = 512.0f, diffMaxMip = 0.0f;
	float bumpMaxDim = 512.0f, bumpMaxMip = 0.0f;
	SsrRtImageDimMip( diffBImg, diffMaxDim, diffMaxMip );
	SsrRtImageDimMip( bumpBImg, bumpMaxDim, bumpMaxMip );
	const uint32 diffLog2 = ( uint32 )idMath::ClampInt( 0, 15, idMath::Ftoi( idMath::Log( Max( diffMaxDim, 1.0f ) ) * 1.44269504f + 0.5f ) );
	const uint32 diffMip = ( uint32 )idMath::ClampInt( 0, 15, idMath::Ftoi( diffMaxMip + 0.5f ) );
	const uint32 bumpLog2 = ( uint32 )idMath::ClampInt( 0, 15, idMath::Ftoi( idMath::Log( Max( bumpMaxDim, 1.0f ) ) * 1.44269504f + 0.5f ) );
	const uint32 bumpMip = ( uint32 )idMath::ClampInt( 0, 15, idMath::Ftoi( bumpMaxMip + 0.5f ) );
	ddst.images[3] = dlFlags | ( diffLog2 << 8u ) | ( diffMip << 12u ) | ( bumpLog2 << 16u ) | ( bumpMip << 20u );
	ddst.bumpS = dl.bumpS;
	ddst.bumpT = dl.bumpT;
	ddst.diffuseS = dl.diffuseS;
	ddst.diffuseT = dl.diffuseT;
	ddst.diffuseColor.Set( dl.diffuseColor.x, dl.diffuseColor.y, dl.diffuseColor.z, dl.heightSharpness );
	ddst.specularColor.Set( dl.specularColor.x, dl.specularColor.y, dl.specularColor.z, dl.heightBias );
}

SsrRtPass::rtModelEntry_t* SsrRtPass::BuildModelFromPayload( const ssrRtModelPayload_t& payload, nvrhi::ICommandList* commandList, int retireSlot )
{
	rtModelEntry_t* entry = new rtModelEntry_t();
	entry->modelId = payload.modelId;
	entry->geomGen = payload.geomGen;
	entry->customShader = payload.customShader;
	entry->customSkin = payload.customSkin;
	entry->firstSurface = ( uint32 )m_Surfaces.Num();
	entry->numSurfaces = ( uint32 )payload.surfaces.Num();
	entry->poolInters = 0u;
	entry->poolAlphas = 0u;
	entry->poolStages = 0u;
	entry->poolDualLayers = 0u;
	entry->totalAnimVerts = 0u;
	entry->isAnimated = payload.isAnimated;
	entry->hasAnyGeometry = false;
	for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
	{
		entry->buckets[b].firstTriangle = 0u;
		entry->buckets[b].firstVertex = 0u;
		entry->buckets[b].animLocalVertOffset = 0u;
		entry->buckets[b].vertCount = 0u;
		entry->buckets[b].triCount = 0u;
		entry->buckets[b].valid = false;
		entry->buckets[b].localBounds = payload.buckets[b].localBounds;
		entry->buckets[b].localSurfaces = payload.buckets[b].localSurfaces;
		entry->buckets[b].twoSided = payload.buckets[b].twoSided;
		entry->buckets[b].isAlpha = payload.buckets[b].isAlpha;
		entry->buckets[b].drawn = payload.buckets[b].drawn;
		entry->buckets[b].caster = payload.buckets[b].caster;
		entry->buckets[b].isDecal = payload.buckets[b].isDecal;
	}

	const uint32 interStart = ( uint32 )m_Inters.Num();
	const uint32 alphaStart = ( uint32 )m_Alphas.Num();
	const uint32 stageStart = ( uint32 )m_Stages.Num();
	const uint32 dualStart = ( uint32 )m_DualLayers.Num();

	// Convert static surface definitions into GPU pool records (dynamic surfaces keep empty zeroed placeholders)
	const float noDecalRough = -1.0f;
	uint32 noDecalRoughBits = 0u;
	memcpy( &noDecalRoughBits, &noDecalRough, sizeof( float ) );
	const int baseSurf = m_Surfaces.Num();
	SsrRtReserve( m_Surfaces, baseSurf + payload.surfaces.Num() );
	for( int s = 0; s < payload.surfaces.Num(); s++ )
	{
		const ssrRtSurfaceEval_t& src = payload.surfaces[s];
		rtSurface_t& dst = m_Surfaces[baseSurf + s];
		memset( &dst, 0, sizeof( dst ) );
		dst.info[2] = SSR_RT_NO_INDEX;
		dst.extra[2] = SSR_RT_NO_INDEX;
		dst.extra[3] = noDecalRoughBits;
		if( src.isDynamic )
		{
			continue;
		}

		uint32 alphaIdx = SSR_RT_NO_INDEX;
		if( src.hasAlpha )
		{
			rtAlpha_t a;
			memset( &a, 0, sizeof( a ) );
			a.image[0] = RegisterImage( src.alpha.image, globalImages->whiteImage, commandList, false );
			a.image[1] = src.alpha.samplerCode;
			a.s = src.alpha.s;
			a.t = src.alpha.t;
			const idVec2i res = m_Images[a.image[0]]->GetUploadResolution();
			const float maxDim = ( src.alpha.parms.z > 0.0f ) ? src.alpha.parms.z : ( float )Max( 1, Max( res.x, res.y ) );
			a.parms.Set( src.alpha.parms.x, src.alpha.parms.y, maxDim, 0.0f );
			const int oldA = m_Alphas.Num();
			SsrRtReserve( m_Alphas, oldA + 1 );
			m_Alphas[oldA] = a;
			alphaIdx = ( uint32 )oldA;
		}

		const uint32 firstInter = ( uint32 )m_Inters.Num();
		for( uint32 ii = 0; ii < src.numInter; ii++ )
		{
			const ssrRtInterEval_t& isrc = payload.inters[( int )( src.firstInter + ii )];
			const uint32 bumpIdx = RegisterImage( isrc.bump, globalImages->flatNormalMap, commandList, false );
			const uint32 diffIdx = RegisterImage( isrc.diffuse, globalImages->blackDiffuseImage, commandList, false );
			const uint32 specIdx = RegisterImage( isrc.specular, globalImages->defaultRmaoImage, commandList, false );
			rtInter_t idst;
			SsrRtFillInter( isrc, bumpIdx, diffIdx, specIdx, m_Images[bumpIdx], m_Images[diffIdx], idst );
			const int oldI = m_Inters.Num();
			SsrRtReserve( m_Inters, oldI + 1 );
			m_Inters[oldI] = idst;
		}
		const uint32 numInter = ( uint32 )m_Inters.Num() - firstInter;

		uint32 dualLayerIdx = SSR_RT_NO_INDEX;
		if( src.hasDualLayer )
		{
			const uint32 bumpBIdx = RegisterImage( src.dualLayer.bump, globalImages->flatNormalMap, commandList, false );
			const uint32 diffBIdx = RegisterImage( src.dualLayer.diffuse, globalImages->whiteImage, commandList, false );
			const uint32 specBIdx = RegisterImage( src.dualLayer.specular, globalImages->defaultRmaoImage, commandList, false );
			const idImage* specAImg = ( numInter > 0u ) ? m_Images[m_Inters[( int )firstInter].images[2]] : NULL;
			rtDualLayer_t ddst;
			SsrRtFillDualLayer( src.dualLayer, bumpBIdx, diffBIdx, specBIdx, m_Images[bumpBIdx], m_Images[diffBIdx], m_Images[specBIdx], specAImg, ddst );
			const int oldD = m_DualLayers.Num();
			SsrRtReserve( m_DualLayers, oldD + 1 );
			m_DualLayers[oldD] = ddst;
			dualLayerIdx = ( uint32 )oldD;
		}

		const uint32 firstStage = ( uint32 )m_Stages.Num();
		uint32 extraSurfFlags = 0u;
		for( uint32 si = 0; si < src.numStages; si++ )
		{
			const ssrRtStageEval_t& ssrc = payload.stages[( int )( src.firstStage + si )];
			rtStage_t sdst;
			memset( &sdst, 0, sizeof( sdst ) );
			if( ( ssrc.flags & SSR_RT_STAGE_CUBE ) != 0u )
			{
				const int cubeSlot = RegisterCube( ssrc.image, commandList );
				if( cubeSlot < 0 )
				{
					continue;
				}
				extraSurfFlags |= SSR_RT_SURF_SKY;
				sdst.image[0] = ( uint32 )cubeSlot;
				sdst.image[1] = ssrc.blendWord | SSR_RT_STAGE_CUBE;
				sdst.image[2] = ssrc.samplerCode;
				sdst.image[3] = ( uint32 )Max( 1, ssrc.image->GetUploadResolution().x );
				sdst.s = ssrc.s;
				sdst.t = ssrc.t;
				sdst.color = ssrc.color;
				sdst.vertexColor = ssrc.vertexColor;
				sdst.cube = ssrc.cube;
			}
			else
			{
				const uint32 texIdx = RegisterImage( ssrc.image, globalImages->whiteImage, commandList, true );
				if( texIdx == SSR_RT_NO_INDEX )
				{
					continue;
				}
				sdst.image[0] = texIdx;
				sdst.image[2] = ssrc.samplerCode;
				const idVec2i res = m_Images[texIdx]->GetUploadResolution();
				sdst.image[3] = ( uint32 )Max( 1, Max( res.x, res.y ) );
				if( ( ssrc.flags & SSR_RT_STAGE_EMISSIVE ) != 0u )
				{
					uint32 specIdx = 0u;
					uint32 maskMode = EMISSIVE_MASK_NONE;
					float maskStrength = 0.0f;
					if( ssrc.specImage != NULL && ssrc.maskMode != EMISSIVE_MASK_NONE && ssrc.maskStrength > 0.0f )
					{
						const uint32 regSpec = RegisterImage( ssrc.specImage, globalImages->whiteImage, commandList, true );
						if( regSpec != SSR_RT_NO_INDEX && m_Images[regSpec] == ssrc.specImage )
						{
							specIdx = regSpec;
							maskMode = ssrc.maskMode;
							maskStrength = ssrc.maskStrength;
						}
					}
					const uint32 specMeta = ( maskMode & 0xFu ) | ( sdst.image[2] << 4 );
					sdst.image[1] = ssrc.blendWord | SSR_RT_STAGE_EMISSIVE;
					sdst.cube.x = ssrc.emissiveScale;
					sdst.cube.y = maskStrength;
					memcpy( &sdst.cube.z, &specIdx, sizeof( specIdx ) );
					memcpy( &sdst.cube.w, &specMeta, sizeof( specMeta ) );
				}
				else
				{
					sdst.image[1] = ssrc.blendWord;
				}
				sdst.s = ssrc.s;
				sdst.t = ssrc.t;
				sdst.color = ssrc.color;
				sdst.vertexColor = ssrc.vertexColor;
			}
			const int oldS = m_Stages.Num();
			SsrRtReserve( m_Stages, oldS + 1 );
			m_Stages[oldS] = sdst;
		}
		const uint32 numStages = ( uint32 )m_Stages.Num() - firstStage;

		dst.info[0] = firstInter;
		dst.info[1] = ( numInter & 0xFFFFu ) | src.flags | extraSurfFlags;
		dst.info[2] = alphaIdx;
		dst.info[3] = firstStage;
		dst.extra[0] = numStages;
		dst.extra[1] = src.spectrum;
		dst.extra[2] = dualLayerIdx;
		memcpy( &dst.extra[3], &src.decalRoughness, sizeof( float ) );
	}

	entry->poolInters = ( uint32 )m_Inters.Num() - interStart;
	entry->poolAlphas = ( uint32 )m_Alphas.Num() - alphaStart;
	entry->poolStages = ( uint32 )m_Stages.Num() - stageStart;
	entry->poolDualLayers = ( uint32 )m_DualLayers.Num() - dualStart;

	for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
	{
		const ssrRtBucketBuild_t& bb = payload.buckets[b];
		if( bb.tris.Num() == 0 )
		{
			continue;
		}
		rtModelBucket_t& dst = entry->buckets[b];
		if( payload.isAnimated )
		{
			if( bb.skinVerts.Num() == 0 )
			{
				continue;
			}
			dst.firstVertex = ( uint32 )m_SkinSrcVerts.Num();
			dst.firstTriangle = ( uint32 )m_Tris.Num();
			dst.vertCount = ( uint32 )bb.skinVerts.Num();
			dst.triCount = ( uint32 )bb.tris.Num();
			dst.animLocalVertOffset = entry->totalAnimVerts;
			entry->totalAnimVerts += dst.vertCount;

			const int oldSV = m_SkinSrcVerts.Num();
			SsrRtReserve( m_SkinSrcVerts, oldSV + bb.skinVerts.Num() );
			memcpy( m_SkinSrcVerts.Ptr() + oldSV, bb.skinVerts.Ptr(), ( size_t )bb.skinVerts.Num() * sizeof( rtSkinVert_t ) );

			const int oldTV = m_TriVerts.Num();
			SsrRtReserve( m_TriVerts, oldTV + bb.triVerts.Num() );
			memcpy( m_TriVerts.Ptr() + oldTV, bb.triVerts.Ptr(), ( size_t )bb.triVerts.Num() * sizeof( uint32 ) );

			const int oldT = m_Tris.Num();
			SsrRtReserve( m_Tris, oldT + bb.tris.Num() );
			memcpy( m_Tris.Ptr() + oldT, bb.tris.Ptr(), ( size_t )bb.tris.Num() * sizeof( idVec4 ) );

			nvrhi::BufferDesc ibd;
			ibd.byteSize = Max( ( uint64 )bb.indexes.Num() * sizeof( uint32 ), ( uint64 )64 );
			ibd.debugName = "SsrRt/AnimBlasIndexes";
			ibd.isAccelStructBuildInput = true;
			ibd.initialState = nvrhi::ResourceStates::AccelStructBuildInput;
			ibd.keepInitialState = true;
			dst.blasIndexBuf = m_Device->createBuffer( ibd );
			if( !dst.blasIndexBuf )
			{
				continue;
			}
			commandList->writeBuffer( dst.blasIndexBuf, bb.indexes.Ptr(), ( size_t )bb.indexes.Num() * sizeof( uint32 ) );

			dst.valid = true;
			entry->hasAnyGeometry = true;
			continue;
		}

		dst.firstVertex = ( uint32 )m_Verts.Num();
		dst.firstTriangle = ( uint32 )m_Tris.Num();
		dst.vertCount = ( uint32 )bb.verts.Num();
		dst.triCount = ( uint32 )bb.tris.Num();

		const int oldV = m_Verts.Num();
		SsrRtReserve( m_Verts, oldV + bb.verts.Num() );
		memcpy( m_Verts.Ptr() + oldV, bb.verts.Ptr(), ( size_t )bb.verts.Num() * sizeof( rtVertex_t ) );

		const int oldTV = m_TriVerts.Num();
		SsrRtReserve( m_TriVerts, oldTV + bb.triVerts.Num() );
		memcpy( m_TriVerts.Ptr() + oldTV, bb.triVerts.Ptr(), ( size_t )bb.triVerts.Num() * sizeof( uint32 ) );

		const int oldT = m_Tris.Num();
		SsrRtReserve( m_Tris, oldT + bb.tris.Num() );
		memcpy( m_Tris.Ptr() + oldT, bb.tris.Ptr(), ( size_t )bb.tris.Num() * sizeof( idVec4 ) );

		nvrhi::BufferDesc vbd;
		vbd.byteSize = Max( ( uint64 )bb.posVerts.Num() * sizeof( idVec3 ), ( uint64 )64 );
		vbd.debugName = "SsrRt/BlasVerts";
		vbd.isAccelStructBuildInput = true;
		vbd.initialState = nvrhi::ResourceStates::AccelStructBuildInput;
		vbd.keepInitialState = true;
		nvrhi::BufferHandle tempVertBuf = m_Device->createBuffer( vbd );

		nvrhi::BufferDesc ibd;
		ibd.byteSize = Max( ( uint64 )bb.indexes.Num() * sizeof( uint32 ), ( uint64 )64 );
		ibd.debugName = "SsrRt/BlasIndexes";
		ibd.isAccelStructBuildInput = true;
		ibd.initialState = nvrhi::ResourceStates::AccelStructBuildInput;
		ibd.keepInitialState = true;
		nvrhi::BufferHandle tempIndexBuf = m_Device->createBuffer( ibd );

		if( !tempVertBuf || !tempIndexBuf )
		{
			continue;
		}

		commandList->writeBuffer( tempVertBuf, bb.posVerts.Ptr(), ( size_t )bb.posVerts.Num() * sizeof( idVec3 ) );
		commandList->writeBuffer( tempIndexBuf, bb.indexes.Ptr(), ( size_t )bb.indexes.Num() * sizeof( uint32 ) );

		nvrhi::rt::GeometryTriangles triangles;
		triangles.setVertexBuffer( tempVertBuf ).setVertexOffset( 0 ).setVertexFormat( nvrhi::Format::RGB32_FLOAT )
		.setVertexStride( sizeof( idVec3 ) ).setVertexCount( bb.posVerts.Num() )
		.setIndexBuffer( tempIndexBuf ).setIndexOffset( 0 ).setIndexFormat( nvrhi::Format::R32_UINT ).setIndexCount( bb.indexes.Num() );

		nvrhi::rt::GeometryDesc geom;
		geom.setTriangles( triangles );
		geom.setFlags( ( dst.isAlpha || dst.isDecal ) ? nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation : nvrhi::rt::GeometryFlags::Opaque );

		nvrhi::rt::AccelStructDesc blasDesc;
		blasDesc.setDebugName( "SsrRt/BLAS" );
		blasDesc.addBottomLevelGeometry( geom );
		blasDesc.setBuildFlags( nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );
		dst.blas = m_Device->createAccelStruct( blasDesc );
		if( !dst.blas )
		{
			RetireBuffer( retireSlot, tempVertBuf );
			RetireBuffer( retireSlot, tempIndexBuf );
			continue;
		}
		commandList->buildBottomLevelAccelStruct( dst.blas, &geom, 1, nvrhi::rt::AccelStructBuildFlags::PreferFastTrace );
		// Static BLAS is self-contained after GPU build completes; retire build inputs into the frame ring to release VRAM and VkDeviceMemory allocations
		RetireBuffer( retireSlot, tempVertBuf );
		RetireBuffer( retireSlot, tempIndexBuf );

		dst.valid = true;
		entry->hasAnyGeometry = true;
		m_BlasEpoch++;
	}

	m_TotalPoolBytes = ( uint64 )m_Verts.Num() * sizeof( rtVertex_t ) +
					   ( uint64 )m_SkinSrcVerts.Num() * sizeof( rtSkinVert_t ) +
					   ( uint64 )m_TriVerts.Num() * sizeof( uint32 ) +
					   ( uint64 )m_Tris.Num() * sizeof( idVec4 ) +
					   ( uint64 )m_Surfaces.Num() * sizeof( rtSurface_t ) +
					   ( uint64 )m_Inters.Num() * sizeof( rtInter_t ) +
					   ( uint64 )m_Alphas.Num() * sizeof( rtAlpha_t ) +
					   ( uint64 )m_Stages.Num() * sizeof( rtStage_t ) +
					   ( uint64 )m_DualLayers.Num() * sizeof( rtDualLayer_t );

	const int idx = m_ModelCache.Append( entry );
	m_ModelHash.Add( SsrRtHashModelKey( entry->modelId, entry->geomGen, entry->customShader, entry->customSkin ), idx );

	ssrRtBuiltKey_t built;
	built.modelId = entry->modelId;
	built.geomGen = entry->geomGen;
	built.customShader = entry->customShader;
	built.customSkin = entry->customSkin;
	m_BuiltKeys.Append( built );

	return entry;
}

bool SsrRtPass::UploadScenePools( nvrhi::ICommandList* commandList )
{
	auto syncPool = [&]( auto& list, nvrhi::BufferHandle& buf, uint32& cap, uint32& uploaded, uint32 stride, const char* name ) -> bool
	{
		const uint32 count = ( uint32 )list.Num();
		const uint32 allocCount = Max( 1u, count );
		if( !buf || allocCount > cap )
		{
			cap = Max( allocCount, Max( cap * 2u, 64u ) );
			buf = RtCreateStructBuffer( m_Device, name, cap, stride );
			if( !buf )
			{
				return false;
			}
			uploaded = 0u;
		}
		if( count > uploaded )
		{
			const uint32 delta = count - uploaded;
			commandList->writeBuffer( buf, list.Ptr() + uploaded, ( size_t )delta * stride, ( uint64 )uploaded * stride );
			uploaded = count;
		}
		return true;
	};

	if( !syncPool( m_Verts, m_VertBuf, m_VertCap, m_VertUploaded, sizeof( rtVertex_t ), "SsrRt/Verts" ) ) return false;
	if( !syncPool( m_SkinSrcVerts, m_SkinSrcBuf, m_SkinSrcCap, m_SkinSrcUploaded, sizeof( rtSkinVert_t ), "SsrRt/SkinSrcVerts" ) ) return false;
	if( !syncPool( m_TriVerts, m_TriVertBuf, m_TriVertCap, m_TriVertUploaded, sizeof( uint32 ), "SsrRt/TriVerts" ) ) return false;
	if( !syncPool( m_Tris, m_TriBuf, m_TriCap, m_TriUploaded, sizeof( idVec4 ), "SsrRt/Tris" ) ) return false;
	if( !syncPool( m_Surfaces, m_SurfaceBuf, m_SurfaceCap, m_SurfaceUploaded, sizeof( rtSurface_t ), "SsrRt/Surfaces" ) ) return false;
	if( !syncPool( m_Inters, m_InterBuf, m_InterCap, m_InterUploaded, sizeof( rtInter_t ), "SsrRt/Inters" ) ) return false;
	if( !syncPool( m_Alphas, m_AlphaBuf, m_AlphaCap, m_AlphaUploaded, sizeof( rtAlpha_t ), "SsrRt/Alphas" ) ) return false;
	if( !syncPool( m_Stages, m_StageBuf, m_StageCap, m_StageUploaded, sizeof( rtStage_t ), "SsrRt/Stages" ) ) return false;
	if( !syncPool( m_DualLayers, m_DualLayerBuf, m_DualLayerCap, m_DualLayerUploaded, sizeof( rtDualLayer_t ), "SsrRt/DualLayers" ) ) return false;
	return true;
}

void SsrRtPass::ProcessAnimatedEntities( nvrhi::ICommandList* commandList, const ssrRtView_t* rtView, int frameIndex, int baseSlot, int slot, bool firstExecInFrame )
{
	if( !firstExecInFrame )
	{
		return;
	}

	const int curBuildMode = idMath::ClampInt( 0, 2, r_ssrRtAnimBuildMode.GetInteger() );
	if( m_LastAnimBuildMode >= 0 && curBuildMode != m_LastAnimBuildMode )
	{
		for( int i = 0; i < m_AnimBlasPool.Num(); i++ )
		{
			RetireAccelStruct( slot, m_AnimBlasPool[i].blas );
		}
		m_AnimBlasPool.Clear();
		for( int i = 0; i < m_AnimEntities.Num(); i++ )
		{
			rtAnimEntity_t* e = m_AnimEntities[i];
			for( int bi = 0; bi < e->buckets.Num(); bi++ )
			{
				rtAnimEntityBucket_t& ab = e->buckets[bi];
				for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
				{
					RetireAccelStruct( slot, ab.blas[k] );
					ab.blas[k] = AcquireAnimBlas( ab.triCount, ab.vertCount, curBuildMode, ab.isAlpha, ab.capTris, ab.capVerts );
					ab.blasBuilt[k] = false;
					ab.refitCount[k] = 0u;
				}
			}
			e->buildMode = curBuildMode;
			e->forceRebuild = true;
		}
	}
	m_LastAnimBuildMode = curBuildMode;

	// Reclaim animated entities idle beyond NUM_FRAME_DATA frames back into free-list & BLAS pool
	bool anyEvicted = false;
	for( int i = m_AnimEntities.Num() - 1; i >= 0; i-- )
	{
		rtAnimEntity_t* e = m_AnimEntities[i];
		if( frameIndex - e->lastUsedFrame > ( int )NUM_FRAME_DATA )
		{
			RetireAnimEntity( slot, e, true );
			const int lastIdx = m_AnimEntities.Num() - 1;
			if( i != lastIdx )
			{
				m_AnimEntities[i] = m_AnimEntities[lastIdx];
			}
			m_AnimEntities.SetNum( lastIdx );
			delete e;
			anyEvicted = true;
		}
	}
	if( anyEvicted )
	{
		RebuildAnimEntityHash();
	}

	// Pass 1: admit/validate animated entities and allocate vertex spans + per-slot BLAS handles
	int newAdmissions = 0;
	const int maxNew = Max( 1, r_ssrRtAnimMaxNewPerFrame.GetInteger() );
	bool anyAnimInView = false;
	for( int i = 0; i < rtView->numInstances; i++ )
	{
		const ssrRtInstSnapshot_t& src = rtView->instances[i];
		if( !src.isAnimated )
		{
			continue;
		}
		anyAnimInView = true;
		const int cacheIdx = FindCachedModel( src.modelId, src.geomGen, src.customShader, src.customSkin );
		if( cacheIdx < 0 )
		{
			continue;
		}
		const rtModelEntry_t* entry = m_ModelCache[cacheIdx];
		if( !entry->isAnimated || !entry->hasAnyGeometry || entry->totalAnimVerts == 0u )
		{
			continue;
		}

		rtAnimEntity_t* animEnt = FindAnimEntity( src.entityUniqueId );
		if( animEnt != NULL &&
			( animEnt->modelId != src.modelId || animEnt->geomGen != src.geomGen ||
			  animEnt->customShader != src.customShader || animEnt->customSkin != src.customSkin ) )
		{
			const int remIdx = m_AnimEntities.FindIndex( animEnt );
			if( remIdx >= 0 )
			{
				const int lastIdx = m_AnimEntities.Num() - 1;
				if( remIdx != lastIdx )
				{
					m_AnimEntities[remIdx] = m_AnimEntities[lastIdx];
				}
				m_AnimEntities.SetNum( lastIdx );
				RebuildAnimEntityHash();
			}
			RetireAnimEntity( slot, animEnt, false );
			delete animEnt;
			animEnt = NULL;
		}

		if( animEnt == NULL )
		{
			if( newAdmissions >= maxNew )
			{
				continue;
			}
			animEnt = new rtAnimEntity_t();
			animEnt->entityUniqueId = src.entityUniqueId;
			animEnt->modelId = src.modelId;
			animEnt->geomGen = src.geomGen;
			animEnt->customShader = src.customShader;
			animEnt->customSkin = src.customSkin;
			animEnt->buildMode = curBuildMode;
			animEnt->totalAnimVerts = entry->totalAnimVerts;
			animEnt->activeSubSlot = -1;
			animEnt->poseHash = 0ull;
			animEnt->lastUsedFrame = frameIndex;
			animEnt->lastUpdatedFrame = -1;
			animEnt->forceRebuild = true;
			for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
			{
				animEnt->vertBase[k] = AllocAnimVertSpan( entry->totalAnimVerts );
				animEnt->hasVertBase[k] = true;
			}
			for( int b = 0; b < SSR_RT_NUM_BUCKETS; b++ )
			{
				const rtModelBucket_t& mb = entry->buckets[b];
				if( !mb.valid )
				{
					continue;
				}
				rtAnimEntityBucket_t ab;
				ab.bucketIdx = b;
				ab.triCount = mb.triCount;
				ab.vertCount = mb.vertCount;
				ab.isAlpha = mb.isAlpha;
				ab.capTris = 0u;
				ab.capVerts = 0u;
				bool allOk = true;
				for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
				{
					ab.blasBuilt[k] = false;
					ab.refitCount[k] = 0u;
					ab.blas[k] = AcquireAnimBlas( mb.triCount, mb.vertCount, curBuildMode, mb.isAlpha, ab.capTris, ab.capVerts );
					if( !ab.blas[k] )
					{
						allOk = false;
					}
				}
				if( allOk )
				{
					animEnt->buckets.Append( ab );
				}
			}
			const int insIdx = m_AnimEntities.Append( animEnt );
			m_AnimEntityHash.Add( SsrRtHashIntKey( animEnt->entityUniqueId ), insIdx );
			newAdmissions++;
		}
		else
		{
			animEnt->lastUsedFrame = frameIndex;
		}
	}

	if( !anyAnimInView && m_AnimEntities.Num() == 0 )
	{
		return;
	}

	if( m_AnimEntities.Num() > 0 && ( !m_AnimVertBuf || m_AnimVertHighWater > m_AnimVertCap ) )
	{
		RetireBuffer( slot, m_AnimVertBuf );
		m_AnimVertCap = Max( 65536u, Max( m_AnimVertHighWater, m_AnimVertCap * 2u ) );
		nvrhi::BufferDesc avd;
		avd.byteSize = ( uint64 )m_AnimVertCap * sizeof( rtVertex_t );
		avd.structStride = sizeof( rtVertex_t );
		avd.debugName = "SsrRt/AnimVerts";
		avd.canHaveUAVs = true;
		avd.isAccelStructBuildInput = true;
		avd.initialState = nvrhi::ResourceStates::ShaderResource;
		avd.keepInitialState = true;
		m_AnimVertBuf = m_Device->createBuffer( avd );

		// Keep activeSubSlot so Pass 2 advances cleanly to an idle nextSub (no WAR race with Frame N-1)
		for( int i = 0; i < m_AnimEntities.Num(); i++ )
		{
			rtAnimEntity_t* e = m_AnimEntities[i];
			e->forceRebuild = true;
			for( int bi = 0; bi < e->buckets.Num(); bi++ )
			{
				for( uint32 k = 0; k < NUM_FRAME_DATA; k++ )
				{
					e->buckets[bi].blasBuilt[k] = false;
					e->buckets[bi].refitCount[k] = 0u;
				}
			}
		}
	}

	if( !m_AnimVertBuf )
	{
		return;
	}

	// Pass 2: collect compute skinning jobs & BLAS builds for changed/dirty poses
	struct rtAnimBlasReq_t
	{
		rtAnimEntity_t*		ent;
		int					entBucketIdx;
		int					subSlot;
		uint32				dstFirstVert;
		uint32				vertCount;
		uint32				triCount;
		nvrhi::IBuffer*		indexBuf;
		bool				isAlpha;
	};
	struct rtAnimPendingUpdate_t
	{
		rtAnimEntity_t*	ent;
		int				nextSub;
		uint64			poseHash;
	};
	idList<rtAnimBlasReq_t, TAG_RENDER> blasReqs;
	idList<rtAnimPendingUpdate_t, TAG_RENDER> pendingUpdates;
	m_FrameAnimJoints.SetNum( 0 );
	m_FrameSkinJobs.SetNum( 0 );
	uint32 totalSkinVerts = 0u;

	const float halfRateDist = r_ssrRtAnimHalfRateDist.GetFloat();
	const float halfRateDistSq = halfRateDist * halfRateDist;

	for( int i = 0; i < rtView->numInstances; i++ )
	{
		const ssrRtInstSnapshot_t& src = rtView->instances[i];
		if( !src.isAnimated )
		{
			continue;
		}
		rtAnimEntity_t* animEnt = FindAnimEntity( src.entityUniqueId );
		if( animEnt == NULL || animEnt->buckets.Num() == 0 )
		{
			continue;
		}
		const int cacheIdx = FindCachedModel( src.modelId, src.geomGen, src.customShader, src.customSkin );
		if( cacheIdx < 0 )
		{
			continue;
		}
		const rtModelEntry_t* entry = m_ModelCache[cacheIdx];
		if( !entry->isAnimated || !entry->hasAnyGeometry )
		{
			continue;
		}

		const bool neverBuilt = ( animEnt->activeSubSlot < 0 );
		const bool poseChanged = ( animEnt->poseHash != src.poseHash );
		const bool halfRateSkip = !neverBuilt && !animEnt->forceRebuild && ( halfRateDist > 0.0f ) &&
			( src.distToEyeSq > halfRateDistSq ) && ( ( ( frameIndex + animEnt->entityUniqueId ) & 1 ) != 0 );
		const bool needsUpdate = neverBuilt || animEnt->forceRebuild || ( poseChanged && !halfRateSkip );
		if( !needsUpdate || src.numJoints == 0u || rtView->animJoints == NULL || ( int )( src.firstJoint + src.numJoints ) > rtView->numAnimJoints )
		{
			continue;
		}

		const int nextSub = ( animEnt->activeSubSlot < 0 ) ? 0 : ( ( animEnt->activeSubSlot + 1 ) % ( int )NUM_FRAME_DATA );
		const uint32 jointFloat4Off = ( uint32 )m_FrameAnimJoints.Num();
		const uint32 jointFloat4Count = src.numJoints * 3u;
		SsrRtReserve( m_FrameAnimJoints, ( int )( jointFloat4Off + jointFloat4Count ) );
		memcpy( m_FrameAnimJoints.Ptr() + jointFloat4Off, rtView->animJoints + src.firstJoint, ( size_t )src.numJoints * sizeof( idJointMat ) );

		for( int bi = 0; bi < animEnt->buckets.Num(); bi++ )
		{
			const rtModelBucket_t& mb = entry->buckets[animEnt->buckets[bi].bucketIdx];
			const uint32 dstFirstVert = animEnt->vertBase[nextSub] + mb.animLocalVertOffset;

			rtSkinJob_t job;
			job.dispatchStart = totalSkinVerts;
			job.srcFirstVert = mb.firstVertex;
			job.dstFirstVert = dstFirstVert;
			job.vertCount = mb.vertCount;
			job.jointFloat4Off = jointFloat4Off;
			job.pad0 = 0u;
			job.pad1 = 0u;
			job.pad2 = 0u;
			m_FrameSkinJobs.Append( job );
			totalSkinVerts += mb.vertCount;

			rtAnimBlasReq_t req;
			req.ent = animEnt;
			req.entBucketIdx = bi;
			req.subSlot = nextSub;
			req.dstFirstVert = dstFirstVert;
			req.vertCount = mb.vertCount;
			req.triCount = mb.triCount;
			req.indexBuf = mb.blasIndexBuf.Get();
			req.isAlpha = mb.isAlpha;
			blasReqs.Append( req );
		}

		rtAnimPendingUpdate_t upd;
		upd.ent = animEnt;
		upd.nextSub = nextSub;
		upd.poseHash = src.poseHash;
		pendingUpdates.Append( upd );
	}

	// Pass 3: dispatch batched GPU compute skinning, then build/refit animated BLASes
	bool skinDispatched = false;
	if( m_FrameSkinJobs.Num() > 0 && totalSkinVerts > 0u && m_SkinSrcBuf )
	{
		auto ensureSkinUpload = [&]( nvrhi::BufferHandle& buf, uint32& cap, uint32 needed, uint32 stride, const char* name ) -> bool
		{
			const uint32 req = Max( 1u, needed );
			if( !buf || req > cap )
			{
				RetireBuffer( slot, buf );
				cap = Max( req, Max( cap * 2u, 64u ) );
				buf = RtCreateStructBuffer( m_Device, name, cap, stride );
				if( !buf )
				{
					cap = 0u;
					return false;
				}
			}
			return true;
		};

		if( ensureSkinUpload( m_AnimJointBuf[baseSlot], m_AnimJointCap[baseSlot], ( uint32 )m_FrameAnimJoints.Num(), sizeof( idVec4 ), va( "SsrRt/AnimJoints_%i", baseSlot ) ) &&
			ensureSkinUpload( m_SkinJobBuf[baseSlot], m_SkinJobCap[baseSlot], ( uint32 )m_FrameSkinJobs.Num(), sizeof( rtSkinJob_t ), va( "SsrRt/SkinJobs_%i", baseSlot ) ) )
		{
			commandList->writeBuffer( m_AnimJointBuf[baseSlot], m_FrameAnimJoints.Ptr(), ( size_t )m_FrameAnimJoints.Num() * sizeof( idVec4 ) );
			commandList->writeBuffer( m_SkinJobBuf[baseSlot], m_FrameSkinJobs.Ptr(), ( size_t )m_FrameSkinJobs.Num() * sizeof( rtSkinJob_t ) );
			const uint32 skinParms[4] = { ( uint32 )m_FrameSkinJobs.Num(), totalSkinVerts, 0u, 0u };
			commandList->writeBuffer( m_SkinConstBuf, skinParms, sizeof( skinParms ) );

			void* skinKeys[4] = { m_SkinSrcBuf.Get(), m_AnimJointBuf[baseSlot].Get(), m_SkinJobBuf[baseSlot].Get(), m_AnimVertBuf.Get() };
			if( !m_SkinSet[baseSlot] || memcmp( m_SkinSetKeys[baseSlot], skinKeys, sizeof( skinKeys ) ) != 0 )
			{
				RetireBindingSet( slot, m_SkinSet[baseSlot] );
				nvrhi::BindingSetDesc skDesc;
				skDesc.bindings =
				{
					nvrhi::BindingSetItem::ConstantBuffer( 0, m_SkinConstBuf ),
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, m_SkinSrcBuf ),
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, m_AnimJointBuf[baseSlot] ),
					nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, m_SkinJobBuf[baseSlot] ),
					nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, m_AnimVertBuf )
				};
				m_SkinSet[baseSlot] = m_Device->createBindingSet( skDesc, m_SkinLayout );
				memcpy( m_SkinSetKeys[baseSlot], skinKeys, sizeof( skinKeys ) );
			}

			if( m_SkinSet[baseSlot] )
			{
				ProfileZoneBegin( commandList, SSR_RT_ZONE_SKIN );
				nvrhi::ComputeState state;
				state.pipeline = m_SkinPipeline;
				state.bindings = { m_SkinSet[baseSlot] };
				commandList->setComputeState( state );
				commandList->dispatch( ( totalSkinVerts + 63u ) / 64u, 1u, 1u );
				nvrhi::utils::BufferUavBarrier( commandList, m_AnimVertBuf );
				ProfileZoneEnd( commandList, SSR_RT_ZONE_SKIN );
				skinDispatched = true;
			}
		}
	}

	if( skinDispatched && blasReqs.Num() > 0 )
	{
		ProfileZoneBegin( commandList, SSR_RT_ZONE_BLAS );
		int staggeredRebuilds = 0;
		for( int i = 0; i < blasReqs.Num(); i++ )
		{
			const rtAnimBlasReq_t& req = blasReqs[i];
			rtAnimEntityBucket_t& ab = req.ent->buckets[req.entBucketIdx];
			if( !ab.blas[req.subSlot] || req.indexBuf == nullptr )
			{
				continue;
			}

			nvrhi::rt::GeometryTriangles triangles;
			triangles.setVertexBuffer( m_AnimVertBuf ).setVertexOffset( ( uint64 )req.dstFirstVert * sizeof( rtVertex_t ) )
			.setVertexFormat( nvrhi::Format::RGB32_FLOAT ).setVertexStride( sizeof( rtVertex_t ) ).setVertexCount( req.vertCount )
			.setIndexBuffer( req.indexBuf ).setIndexOffset( 0 ).setIndexFormat( nvrhi::Format::R32_UINT ).setIndexCount( req.triCount * 3u );

			nvrhi::rt::GeometryDesc geom;
			geom.setTriangles( triangles );
			geom.setFlags( req.isAlpha ? nvrhi::rt::GeometryFlags::NoDuplicateAnyHitInvocation : nvrhi::rt::GeometryFlags::Opaque );

			nvrhi::rt::AccelStructBuildFlags buildFlags = SsrRtAnimBuildFlags( curBuildMode );
			if( curBuildMode == 1 )
			{
				if( !ab.blasBuilt[req.subSlot] )
				{
					ab.refitCount[req.subSlot] = 0u;
				}
				else if( ab.refitCount[req.subSlot] >= SSR_RT_ANIM_REFIT_INTERVAL && staggeredRebuilds < 2 )
				{
					ab.refitCount[req.subSlot] = 0u;
					staggeredRebuilds++;
				}
				else
				{
					buildFlags = buildFlags | nvrhi::rt::AccelStructBuildFlags::PerformUpdate;
					ab.refitCount[req.subSlot]++;
				}
			}

			commandList->buildBottomLevelAccelStruct( ab.blas[req.subSlot], &geom, 1, buildFlags );
			ab.blasBuilt[req.subSlot] = true;
		}
		ProfileZoneEnd( commandList, SSR_RT_ZONE_BLAS );

		for( int i = 0; i < pendingUpdates.Num(); i++ )
		{
			const rtAnimPendingUpdate_t& u = pendingUpdates[i];
			u.ent->activeSubSlot = u.nextSub;
			u.ent->poseHash = u.poseHash;
			u.ent->forceRebuild = false;
			u.ent->lastUpdatedFrame = frameIndex;
			m_AnimUpdateEpoch++;
		}
	}
}

bool SsrRtPass::EnsurePerFrameBuffers(
	uint32 maxMissPixels, uint32 instCount, uint32 lightCount, uint32 gridAreaCount,
	uint32 dynMapCount, uint32 dynSurfCount, uint32 dynInterCount, uint32 dynAlphaCount, uint32 dynStageCount,
	uint32 dynDualLayerCount, uint32 lightAreaCount, uint32 instAreaCount, int slot )
{
	if( !m_MissList || maxMissPixels > m_MissListCapacity )
	{
		m_MissListCapacity = Max( maxMissPixels, Max( m_MissListCapacity * 2u, 4096u ) );
		nvrhi::BufferDesc md;
		md.byteSize = ( uint64 )m_MissListCapacity * sizeof( uint32 );
		md.structStride = sizeof( uint32 );
		md.debugName = "SsrRt/MissList";
		md.canHaveUAVs = true;
		md.initialState = nvrhi::ResourceStates::UnorderedAccess;
		md.keepInitialState = true;
		m_MissList = m_Device->createBuffer( md );
		if( !m_MissList ) return false;
	}

	const nvrhi::rt::AccelStructBuildFlags wantFlags = ( r_ssrRtTlasMode.GetInteger() == 2 )
		? nvrhi::rt::AccelStructBuildFlags::PreferFastBuild
		: nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
	if( !m_Tlas[slot] || instCount > m_TlasCapacity[slot] || m_TlasBuildFlags[slot] != wantFlags )
	{
		RetireAccelStruct( slot, m_Tlas[slot] );
		m_TlasCapacity[slot] = Max( instCount, Max( m_TlasCapacity[slot] * 2u, 64u ) );
		m_TlasBuildFlags[slot] = wantFlags;
		nvrhi::rt::AccelStructDesc tlasDesc;
		tlasDesc.setDebugName( va( "SsrRt/TLAS_%i", slot ) );
		tlasDesc.setIsTopLevel( true );
		tlasDesc.setTopLevelMaxInstances( m_TlasCapacity[slot] );
		tlasDesc.setBuildFlags( wantFlags );
		m_Tlas[slot] = m_Device->createAccelStruct( tlasDesc );
		if( !m_Tlas[slot] ) return false;
		m_TlasBuilt[slot] = false;
		m_TlasBlasEpoch[slot] = 0;
		m_TlasAnimEpoch[slot] = 0;
		m_TlasInstCache[slot].SetNum( 0 );
	}

	auto ensureFrameStruct = [&]( nvrhi::BufferHandle& buf, uint32& cap, uint32 needed, uint32 stride, const char* nameFmt ) -> bool
	{
		const uint32 req = Max( 1u, needed );
		if( !buf || req > cap )
		{
			cap = Max( req, Max( cap * 2u, 32u ) );
			buf = RtCreateStructBuffer( m_Device, va( nameFmt, slot ), cap, stride );
			if( !buf ) return false;
		}
		return true;
	};

	if( !ensureFrameStruct( m_InstanceBuf[slot], m_InstanceCap[slot], instCount, sizeof( rtInstanceData_t ), "SsrRt/Instances_%i" ) ) return false;
	if( !ensureFrameStruct( m_LightBuf[slot], m_LightCap[slot], lightCount, sizeof( rtLight_t ), "SsrRt/Lights_%i" ) ) return false;
	if( !ensureFrameStruct( m_LightCullBuf[slot], m_LightCullCap[slot], lightCount, sizeof( rtLightCull_t ), "SsrRt/LightCull_%i" ) ) return false;
	if( !ensureFrameStruct( m_GridAreaBuf[slot], m_GridAreaCap[slot], gridAreaCount, sizeof( rtGridArea_t ), "SsrRt/GridAreas_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynSurfMapBuf[slot], m_DynSurfMapCap[slot], dynMapCount, sizeof( uint32 ), "SsrRt/DynSurfMap_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynSurfaceBuf[slot], m_DynSurfaceCap[slot], dynSurfCount, sizeof( rtSurface_t ), "SsrRt/DynSurfaces_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynInterBuf[slot], m_DynInterCap[slot], dynInterCount, sizeof( rtInter_t ), "SsrRt/DynInters_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynAlphaBuf[slot], m_DynAlphaCap[slot], dynAlphaCount, sizeof( rtAlpha_t ), "SsrRt/DynAlphas_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynStageBuf[slot], m_DynStageCap[slot], dynStageCount, sizeof( rtStage_t ), "SsrRt/DynStages_%i" ) ) return false;
	if( !ensureFrameStruct( m_DynDualLayerBuf[slot], m_DynDualLayerCap[slot], dynDualLayerCount, sizeof( rtDualLayer_t ), "SsrRt/DynDualLayers_%i" ) ) return false;
	if( !ensureFrameStruct( m_LightAreaBuf[slot], m_LightAreaCap[slot], lightAreaCount, sizeof( uint32 ), "SsrRt/LightAreas_%i" ) ) return false;
	if( !ensureFrameStruct( m_InstAreaBuf[slot], m_InstAreaCap[slot], instAreaCount, sizeof( uint32 ), "SsrRt/InstAreas_%i" ) ) return false;

	return true;
}

void SsrRtPass::UpdateBindlessSlot( int slot )
{
	const bool reset = ( m_TableGen[slot] != m_ImageGen );
	if( reset )
	{
		m_TableGen[slot] = m_ImageGen;
		m_TableTex[slot].Clear();
	}

	const int count = m_Images.Num();
	if( m_TableTex[slot].Num() < count )
	{
		m_TableTex[slot].SetNum( count );
	}

	nvrhi::ITexture* fallbackTex = ( globalImages->whiteImage != NULL ) ? globalImages->whiteImage->GetTextureHandle().Get() : NULL;
	for( int i = 0; i < count; i++ )
	{
		nvrhi::TextureHandle curHandle = ( m_Images[i] != NULL && m_Images[i]->GetTextureHandle() != NULL ) ? m_Images[i]->GetTextureHandle() : nvrhi::TextureHandle( fallbackTex );
		if( curHandle.Get() != NULL && ( reset || m_TableTex[slot][i].Get() != curHandle.Get() ) )
		{
			m_Device->writeDescriptorTable( m_BindlessTable[slot], nvrhi::BindingSetItem::Texture_SRV( i, curHandle.Get() ) );
			m_TableTex[slot][i] = curHandle;
		}
	}

	if( reset && fallbackTex != NULL )
	{
		for( int i = count; i < m_TableMaxWritten[slot]; i++ )
		{
			m_Device->writeDescriptorTable( m_BindlessTable[slot], nvrhi::BindingSetItem::Texture_SRV( i, fallbackTex ) );
		}
		m_TableMaxWritten[slot] = count;
	}
	else if( count > m_TableMaxWritten[slot] )
	{
		m_TableMaxWritten[slot] = count;
	}
}

bool SsrRtPass::PrebuildNewModels( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( !m_Valid || commandList == NULL || viewDef == NULL || viewDef->ssrRtView == NULL )
	{
		return false;
	}
	const ssrRtView_t* rtView = viewDef->ssrRtView;
	if( rtView->worldKey != m_CachedWorldKey || rtView->worldSerial != m_CachedWorldSerial || rtView->decalBrushBlendActive != m_CachedDecalBrushBlend )
	{
		InvalidateWorld( true );
		m_CachedWorldKey = rtView->worldKey;
		m_CachedWorldSerial = rtView->worldSerial;
		m_CachedDecalBrushBlend = rtView->decalBrushBlendActive;
		{
			idScopedCriticalSection lock( s_PendingMutex );
			s_PendingCachedWorld = rtView->worldKey;
		}
	}

	// Reserve permanent bindless slots 0..4 before adding scene textures
	if( m_Images.Num() == 0 )
	{
		RegisterImage( globalImages->whiteImage, globalImages->whiteImage, commandList, false );
		RegisterImage( globalImages->blackImage, globalImages->whiteImage, commandList, false );
		RegisterImage( globalImages->flatNormalMap, globalImages->whiteImage, commandList, false );
		RegisterImage( globalImages->blackDiffuseImage, globalImages->blackImage, commandList, false );
		RegisterImage( globalImages->defaultRmaoImage, globalImages->whiteImage, commandList, false );
	}

	// Consume frontend-built model payloads & transfer ownership
	const int curFrame = ( m_FrameExecSeq >= 0 ) ? m_FrameExecSeq : tr.frameCount;
	const int retireSlot = ( ( ( curFrame >= 0 ) ? curFrame : 0 ) % NUM_FRAME_DATA ) * 2;
	bool builtStatic = false;
	for( int pIdx = 0; pIdx < rtView->numNewPayloads; pIdx++ )
	{
		ssrRtPayloadBox_t* box = rtView->newPayloads[pIdx];
		if( box == NULL )
		{
			continue;
		}
		ssrRtModelPayload_t* payload = box->ptr.exchange( nullptr, std::memory_order_acq_rel );
		if( payload == nullptr )
		{
			continue;
		}
		if( FindCachedModel( payload->modelId, payload->geomGen, payload->customShader, payload->customSkin ) < 0 )
		{
			if( !payload->isAnimated && !builtStatic )
			{
				ProfileZoneBegin( commandList, SSR_RT_ZONE_BLAS );
				builtStatic = true;
			}
			BuildModelFromPayload( *payload, commandList, retireSlot );
		}
		else
		{
			// Confirm already-cached models so the frontend clears confirmed=false after an epoch bump and stops re-sending them
			ssrRtBuiltKey_t built;
			built.modelId = payload->modelId;
			built.geomGen = payload->geomGen;
			built.customShader = payload->customShader;
			built.customSkin = payload->customSkin;
			m_BuiltKeys.Append( built );
		}
		delete payload;
	}
	if( builtStatic )
	{
		ProfileZoneEnd( commandList, SSR_RT_ZONE_BLAS );
	}
	return builtStatic;
}

bool SsrRtPass::Execute( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, SsrPass* ssrPass, nvrhi::ITexture* hiZ, nvrhi::ITexture* normals, nvrhi::ITexture* fogVolume, nvrhi::ITexture* fogResolved, int frameIndex, bool chainWhole, int planarRayLevel )
{
	if( !m_Valid || commandList == NULL || viewDef == NULL || viewDef->ssrRtView == NULL || ssrPass == NULL )
	{
		return false;
	}
	if( !EnsurePipelines() )
	{
		return false;
	}
	nvrhi::ITexture* traceTex = ssrPass->TraceTexture();
	nvrhi::ITexture* resolvedTex = ssrPass->GetResolved();
	nvrhi::IBuffer* ssrConstBuf = ssrPass->TraceConstantsBuffer();
	nvrhi::IBuffer* fogParmsBuf = ssrPass->FogParmsBuffer();
	if( traceTex == NULL || resolvedTex == NULL || ssrConstBuf == NULL || fogParmsBuf == NULL || hiZ == NULL || normals == NULL || fogVolume == NULL || fogResolved == NULL )
	{
		return false;
	}

	if( m_FrameExecSeq != frameIndex )
	{
		m_FrameExecIndex = 0;
		m_FrameExecSeq = frameIndex;
	}
	if( m_FrameExecIndex >= 2 )
	{
		return false;
	}
	const int baseSlot = ( ( frameIndex >= 0 ) ? frameIndex : 0 ) % NUM_FRAME_DATA;
	const int slot = baseSlot * 2 + m_FrameExecIndex;
	m_FrameExecIndex++;
	const bool firstExecInFrame = ( m_FrameExecIndex == 1 );

	const ssrTraceConstants_t& ssrConst = ssrPass->LastConstants();
	if( !m_DummyCubeInitialized )
	{
		const uint32 blackPixel = 0u;
		for( uint32 face = 0; face < 6u; face++ )
		{
			commandList->writeTexture( m_DummyCube, face, 0, &blackPixel, sizeof( uint32 ) );
		}
		m_DummyCubeInitialized = true;
	}
	if( !m_DummyShadowInitialized )
	{
		commandList->clearDepthStencilTexture( m_DummyShadowTex, nvrhi::AllSubresources, true, 1.0f, false, 0 );
		shadowRow_t zeroRow;
		memset( &zeroRow, 0, sizeof( zeroRow ) );
		zeroRow.atlasRect.z = -1.0f;
		commandList->writeBuffer( m_DummyShadowRowsBuf, &zeroRow, sizeof( zeroRow ) );
		m_DummyShadowInitialized = true;
	}

	const int traceW = ssrConst.viewOrigin[2];
	const int traceH = ssrConst.viewOrigin[3];
	if( traceW <= 0 || traceH <= 0 )
	{
		return false;
	}

	const ssrRtView_t* rtView = viewDef->ssrRtView;
	m_FrameUavTexes.SetNum( 0 );
	PrebuildNewModels( commandList, viewDef );

	m_LastExecutedSeq = rtView->gatherSeq;

	const int numAreas = rtView->numGridAreas;
	if( numAreas <= 0 )
	{
		return false;
	}
	if( !UploadScenePools( commandList ) )
	{
		return false;
	}
	ProcessAnimatedEntities( commandList, rtView, frameIndex, baseSlot, slot, firstExecInFrame );

	// Build per-area lightgrid table (backend resolves liveIrradianceImage vs bakedImage)
	m_FrameGridAreas.SetNum( numAreas );
	memset( m_FrameGridAreas.Ptr(), 0, ( size_t )numAreas * sizeof( rtGridArea_t ) );

	idRenderWorldLocal* liveWorld = ( R_LightSetsLive() && viewDef->renderWorld != NULL && ( uint64 )( uintptr_t )viewDef->renderWorld == rtView->worldKey ) ? viewDef->renderWorld : NULL;
	for( int a = 0; a < numAreas; a++ )
	{
		const ssrRtGridAreaSnapshot_t& srcG = rtView->gridAreas[a];
		if( !srcG.valid )
		{
			continue;
		}
		idImage* lgImg = NULL;
		if( liveWorld != NULL && a < liveWorld->NumAreas() )
		{
			idImage* live = liveWorld->portalAreas[a].lightGrid.liveIrradianceImage;
			if( live != NULL && live->GetOpts().textureType == DTT_2D && !live->GetOpts().isRenderTarget && live->GetOpts().samples <= 1 )
			{
				lgImg = live;
			}
		}
		if( lgImg == NULL )
		{
			lgImg = srcG.bakedImage;
		}
		if( lgImg == NULL )
		{
			continue;
		}
		const uint32 imgIdx = RegisterImage( lgImg, srcG.bakedImage, commandList, true );
		if( imgIdx == SSR_RT_NO_INDEX )
		{
			continue;
		}
		const idVec2i res = m_Images[imgIdx]->GetUploadResolution();
		if( res.x <= 0 || res.y <= 0 )
		{
			continue;
		}
		rtGridArea_t& G = m_FrameGridAreas[a];
		G.origin = srcG.origin;
		G.size = srcG.size;
		G.bounds = srcG.bounds;
		G.tile = srcG.tile;
		G.texSize.Set( ( float )res.x, ( float )res.y, 1.0f / ( float )res.x, 1.0f / ( float )res.y );
		G.image[0] = imgIdx;
		G.image[1] = 1u;
	}

	// Translate dynamic per-instance material tables from snapshot into GPU structs
	m_FrameDynSurfMap.SetNum( rtView->numDynSurfMap );
	if( rtView->numDynSurfMap > 0 )
	{
		memcpy( m_FrameDynSurfMap.Ptr(), rtView->dynSurfMap, ( size_t )rtView->numDynSurfMap * sizeof( uint32 ) );
	}
	m_FrameDynInters.SetNum( rtView->numDynInters );
	for( int i = 0; i < rtView->numDynInters; i++ )
	{
		const ssrRtInterEval_t& isrc = rtView->dynInters[i];
		const uint32 bumpIdx = RegisterImage( isrc.bump, globalImages->flatNormalMap, commandList, false );
		const uint32 diffIdx = RegisterImage( isrc.diffuse, globalImages->blackDiffuseImage, commandList, false );
		const uint32 specIdx = RegisterImage( isrc.specular, globalImages->defaultRmaoImage, commandList, false );
		SsrRtFillInter( isrc, bumpIdx, diffIdx, specIdx, m_Images[bumpIdx], m_Images[diffIdx], m_FrameDynInters[i] );
	}
	m_FrameDynAlphas.SetNum( 0 );
	m_FrameDynStages.SetNum( 0 );
	m_FrameDynDualLayers.SetNum( 0 );
	const float noDecalRough = -1.0f;
	uint32 noDecalRoughBits = 0u;
	memcpy( &noDecalRoughBits, &noDecalRough, sizeof( float ) );
	m_FrameDynSurfaces.SetNum( rtView->numDynSurfaces );
	for( int s = 0; s < rtView->numDynSurfaces; s++ )
	{
		const ssrRtSurfaceEval_t& src = rtView->dynSurfaces[s];
		rtSurface_t& dst = m_FrameDynSurfaces[s];
		memset( &dst, 0, sizeof( dst ) );
		dst.info[2] = SSR_RT_NO_INDEX;
		dst.extra[2] = SSR_RT_NO_INDEX;
		dst.extra[3] = noDecalRoughBits;

		uint32 dualLayerIdx = SSR_RT_NO_INDEX;
		if( src.hasDualLayer )
		{
			const uint32 bumpBIdx = RegisterImage( src.dualLayer.bump, globalImages->flatNormalMap, commandList, false );
			const uint32 diffBIdx = RegisterImage( src.dualLayer.diffuse, globalImages->whiteImage, commandList, false );
			const uint32 specBIdx = RegisterImage( src.dualLayer.specular, globalImages->defaultRmaoImage, commandList, false );
			const idImage* specAImg = ( src.numInter > 0u ) ? m_Images[m_FrameDynInters[( int )src.firstInter].images[2]] : NULL;
			rtDualLayer_t ddst;
			SsrRtFillDualLayer( src.dualLayer, bumpBIdx, diffBIdx, specBIdx, m_Images[bumpBIdx], m_Images[diffBIdx], m_Images[specBIdx], specAImg, ddst );
			dualLayerIdx = ( uint32 )m_FrameDynDualLayers.Append( ddst );
		}

		uint32 alphaIdx = SSR_RT_NO_INDEX;
		if( src.hasAlpha )
		{
			rtAlpha_t a;
			memset( &a, 0, sizeof( a ) );
			a.image[0] = RegisterImage( src.alpha.image, globalImages->whiteImage, commandList, false );
			a.image[1] = src.alpha.samplerCode;
			a.s = src.alpha.s;
			a.t = src.alpha.t;
			const idVec2i res = m_Images[a.image[0]]->GetUploadResolution();
			const float maxDim = ( src.alpha.parms.z > 0.0f ) ? src.alpha.parms.z : ( float )Max( 1, Max( res.x, res.y ) );
			a.parms.Set( src.alpha.parms.x, src.alpha.parms.y, maxDim, 0.0f );
			alphaIdx = ( uint32 )m_FrameDynAlphas.Append( a );
		}

		const uint32 firstStage = ( uint32 )m_FrameDynStages.Num();
		uint32 extraSurfFlags = 0u;
		for( uint32 si = 0; si < src.numStages; si++ )
		{
			const ssrRtStageEval_t& ssrc = rtView->dynStages[( int )( src.firstStage + si )];
			rtStage_t sdst;
			memset( &sdst, 0, sizeof( sdst ) );
			if( ( ssrc.flags & SSR_RT_STAGE_CUBE ) != 0u )
			{
				const int cubeSlot = RegisterCube( ssrc.image, commandList );
				if( cubeSlot < 0 )
				{
					continue;
				}
				extraSurfFlags |= SSR_RT_SURF_SKY;
				sdst.image[0] = ( uint32 )cubeSlot;
				sdst.image[1] = ssrc.blendWord | SSR_RT_STAGE_CUBE;
				sdst.image[2] = ssrc.samplerCode;
				sdst.image[3] = ( uint32 )Max( 1, ssrc.image->GetUploadResolution().x );
				sdst.s = ssrc.s;
				sdst.t = ssrc.t;
				sdst.color = ssrc.color;
				sdst.vertexColor = ssrc.vertexColor;
				sdst.cube = ssrc.cube;
			}
			else
			{
				const uint32 texIdx = RegisterImage( ssrc.image, globalImages->whiteImage, commandList, true );
				if( texIdx == SSR_RT_NO_INDEX )
				{
					continue;
				}
				sdst.image[0] = texIdx;
				sdst.image[2] = ssrc.samplerCode;
				const idVec2i res = m_Images[texIdx]->GetUploadResolution();
				sdst.image[3] = ( uint32 )Max( 1, Max( res.x, res.y ) );
				if( ( ssrc.flags & SSR_RT_STAGE_EMISSIVE ) != 0u )
				{
					uint32 specIdx = 0u;
					uint32 maskMode = EMISSIVE_MASK_NONE;
					float maskStrength = 0.0f;
					if( ssrc.specImage != NULL && ssrc.maskMode != EMISSIVE_MASK_NONE && ssrc.maskStrength > 0.0f )
					{
						const uint32 regSpec = RegisterImage( ssrc.specImage, globalImages->whiteImage, commandList, true );
						if( regSpec != SSR_RT_NO_INDEX && m_Images[regSpec] == ssrc.specImage )
						{
							specIdx = regSpec;
							maskMode = ssrc.maskMode;
							maskStrength = ssrc.maskStrength;
						}
					}
					const uint32 specMeta = ( maskMode & 0xFu ) | ( sdst.image[2] << 4 );
					sdst.image[1] = ssrc.blendWord | SSR_RT_STAGE_EMISSIVE;
					sdst.cube.x = ssrc.emissiveScale;
					sdst.cube.y = maskStrength;
					memcpy( &sdst.cube.z, &specIdx, sizeof( specIdx ) );
					memcpy( &sdst.cube.w, &specMeta, sizeof( specMeta ) );
				}
				else
				{
					sdst.image[1] = ssrc.blendWord;
				}
				sdst.s = ssrc.s;
				sdst.t = ssrc.t;
				sdst.color = ssrc.color;
				sdst.vertexColor = ssrc.vertexColor;
			}
			m_FrameDynStages.Append( sdst );
		}
		const uint32 numStages = ( uint32 )m_FrameDynStages.Num() - firstStage;

		dst.info[0] = src.firstInter;
		dst.info[1] = ( src.numInter & 0xFFFFu ) | src.flags | extraSurfFlags;
		dst.info[2] = alphaIdx;
		dst.info[3] = firstStage;
		dst.extra[0] = numStages;
		dst.extra[1] = src.spectrum;
		dst.extra[2] = dualLayerIdx;
		memcpy( &dst.extra[3], &src.decalRoughness, sizeof( float ) );
	}

	// Build TLAS instances from snapshot
	m_FrameInstances.SetNum( 0 );
	m_FrameInstanceData.SetNum( 0 );
	bool anyDecalInst = false;
	idBounds decalWorldBounds;
	decalWorldBounds.Clear();
	for( int i = 0; i < rtView->numInstances; i++ )
	{
		const ssrRtInstSnapshot_t& src = rtView->instances[i];
		const int cacheIdx = FindCachedModel( src.modelId, src.geomGen, src.customShader, src.customSkin );
		if( cacheIdx < 0 )
		{
			continue;
		}
		const rtModelEntry_t* entry = m_ModelCache[cacheIdx];
		if( !entry->hasAnyGeometry )
		{
			continue;
		}

		const rtAnimEntity_t* animEnt = NULL;
		int animSubSlot = -1;
		if( src.isAnimated )
		{
			if( !entry->isAnimated )
			{
				continue;
			}
			animEnt = FindAnimEntity( src.entityUniqueId );
			if( animEnt == NULL || animEnt->activeSubSlot < 0 )
			{
				continue;
			}
			animSubSlot = animEnt->activeSubSlot;
		}
		else if( entry->isAnimated )
		{
			continue;
		}

		nvrhi::rt::AffineTransform xf =
		{
			src.modelToWorld[0].x, src.modelToWorld[0].y, src.modelToWorld[0].z, src.modelToWorld[0].w,
			src.modelToWorld[1].x, src.modelToWorld[1].y, src.modelToWorld[1].z, src.modelToWorld[1].w,
			src.modelToWorld[2].x, src.modelToWorld[2].y, src.modelToWorld[2].z, src.modelToWorld[2].w
		};
		const uint32 suppressId = src.suppressShadowInLightID;
		const uint32 rawSingleArea = ( src.numInstAreas == 1u && rtView->instAreas != NULL ) ? rtView->instAreas[src.firstInstArea] : SSR_RT_AREA_NONE;
		const uint32 singleArea = ( rawSingleArea < SSR_RT_AREA_NONE ) ? rawSingleArea : SSR_RT_AREA_NONE;
		const uint32 packedAreaMeta = ( src.areaIndex & 0xFFFFu ) | ( ( singleArea & 0xFFFFu ) << 16u );
		const uint32 clampedNumAreas = ( src.numInstAreas & 0x7FFFFFFFu );

		const int loopCount = src.isAnimated ? animEnt->buckets.Num() : SSR_RT_NUM_BUCKETS;
		for( int idx = 0; idx < loopCount; idx++ )
		{
			const int b = src.isAnimated ? animEnt->buckets[idx].bucketIdx : idx;
			const rtModelBucket_t& bucket = entry->buckets[b];
			if( !bucket.valid )
			{
				continue;
			}
			nvrhi::rt::IAccelStruct* blasPtr = nullptr;
			uint32 vertMeta = bucket.firstVertex;
			if( src.isAnimated )
			{
				const rtAnimEntityBucket_t& ab = animEnt->buckets[idx];
				if( !ab.blasBuilt[animSubSlot] || !ab.blas[animSubSlot] )
				{
					continue;
				}
				blasPtr = ab.blas[animSubSlot].Get();
				vertMeta = ( animEnt->vertBase[animSubSlot] + bucket.animLocalVertOffset ) | SSR_RT_ANIM_VERT_BIT;
			}
			else
			{
				if( !bucket.blas )
				{
					continue;
				}
				blasPtr = bucket.blas.Get();
			}

			bool liveAlpha = false;
			if( bucket.isAlpha )
			{
				for( int sIdx = 0; sIdx < bucket.localSurfaces.Num(); sIdx++ )
				{
					const uint32 localSurf = bucket.localSurfaces[sIdx];
					const uint32 dynWord = ( src.numDynSurfMap > 0u && localSurf < src.numDynSurfMap ) ? m_FrameDynSurfMap[( int )( src.firstDynSurfMap + localSurf )] : 0u;
					if( ( dynWord & SSR_RT_DYN_BIT ) != 0u )
					{
						const uint32 dynIdx = dynWord & ~SSR_RT_DYN_BIT;
						if( dynIdx < ( uint32 )m_FrameDynSurfaces.Num() && m_FrameDynSurfaces[( int )dynIdx].info[2] != SSR_RT_NO_INDEX )
						{
							liveAlpha = true;
							break;
						}
					}
					else
					{
						const uint32 staticIdx = entry->firstSurface + localSurf;
						if( staticIdx < ( uint32 )m_Surfaces.Num() && m_Surfaces[( int )staticIdx].info[2] != SSR_RT_NO_INDEX )
						{
							liveAlpha = true;
							break;
						}
					}
				}
			}
			const uint32 visMask = bucket.isDecal ? SSR_RT_MASK_DECAL : ( bucket.drawn ? ( liveAlpha ? SSR_RT_MASK_ALPHA : SSR_RT_MASK_OPAQUE ) : 0u );
			const uint32 castMask = ( !bucket.isDecal && bucket.caster && !src.noShadow ) ? SSR_RT_MASK_CASTER : 0u;
			if( ( visMask | castMask ) == 0u )
			{
				continue;
			}
			if( bucket.isDecal )
			{
				anyDecalInst = true;
				if( !bucket.localBounds.IsCleared() )
				{
					const idVec3& bMin = bucket.localBounds[0];
					const idVec3& bMax = bucket.localBounds[1];
					for( int corner = 0; corner < 8; corner++ )
					{
						const idVec3 lp( ( corner & 1 ) ? bMax.x : bMin.x, ( corner & 2 ) ? bMax.y : bMin.y, ( corner & 4 ) ? bMax.z : bMin.z );
						const idVec3 wp(
							src.modelToWorld[0].x * lp.x + src.modelToWorld[0].y * lp.y + src.modelToWorld[0].z * lp.z + src.modelToWorld[0].w,
							src.modelToWorld[1].x * lp.x + src.modelToWorld[1].y * lp.y + src.modelToWorld[1].z * lp.z + src.modelToWorld[1].w,
							src.modelToWorld[2].x * lp.x + src.modelToWorld[2].y * lp.y + src.modelToWorld[2].z * lp.z + src.modelToWorld[2].w );
						decalWorldBounds.AddPoint( wp );
					}
				}
			}
			nvrhi::rt::InstanceFlags baseFlags = nvrhi::rt::InstanceFlags::None;
			if( bucket.twoSided )
			{
				baseFlags = baseFlags | nvrhi::rt::InstanceFlags::TriangleCullDisable;
			}
			// Vulkan tests facing in object space; keep CCW front flag unconditionally for negative-det transforms
			if( SSR_RT_FRONT_COUNTERCLOCKWISE )
			{
				baseFlags = baseFlags | nvrhi::rt::InstanceFlags::TriangleFrontCounterclockwise;
			}

			auto emitInstance = [&]( uint32 instMask, nvrhi::rt::InstanceFlags instFlags, uint32 instSuppressId )
			{
				const uint32 instIdx = ( uint32 )m_FrameInstances.Num();
				nvrhi::rt::InstanceDesc instDesc;
				instDesc.setBLAS( blasPtr );
				instDesc.setInstanceID( instIdx );
				instDesc.setInstanceMask( instMask );
				instDesc.setFlags( instFlags );
				instDesc.setTransform( xf );
				m_FrameInstances.Append( instDesc );

				rtInstanceData_t instData;
				instData.meta[0] = bucket.firstTriangle;
				instData.meta[1] = vertMeta;
				instData.meta[2] = packedAreaMeta;
				instData.meta[3] = instSuppressId;
				instData.extra[0] = entry->firstSurface;
				instData.extra[1] = ( src.numDynSurfMap > 0u ) ? ( src.firstDynSurfMap | SSR_RT_DYN_BIT ) : 0u;
				instData.extra[2] = src.firstInstArea;
				instData.extra[3] = clampedNumAreas | ( liveAlpha ? SSR_RT_INST_IS_ALPHA : 0u );
				instData.modelToWorld[0] = src.modelToWorld[0];
				instData.modelToWorld[1] = src.modelToWorld[1];
				instData.modelToWorld[2] = src.modelToWorld[2];
				m_FrameInstanceData.Append( instData );
			};

			if( suppressId != 0u && !liveAlpha && !bucket.isDecal && visMask != 0u && castMask != 0u )
			{
				emitInstance( visMask, baseFlags | nvrhi::rt::InstanceFlags::ForceOpaque, 0u );
				emitInstance( castMask, baseFlags | nvrhi::rt::InstanceFlags::ForceNonOpaque, suppressId );
			}
			else
			{
				const nvrhi::rt::InstanceFlags alphaFlag = ( liveAlpha || bucket.isDecal || ( suppressId != 0u && castMask != 0u ) )
					? nvrhi::rt::InstanceFlags::ForceNonOpaque
					: nvrhi::rt::InstanceFlags::ForceOpaque;
				emitInstance( visMask | castMask, baseFlags | alphaFlag, suppressId );
			}
		}
	}

	if( m_FrameInstances.Num() == 0 )
	{
		return false;
	}

	// Resolve raster shadow atlases and match viewDef->recordLights before packing frame lights
	nvrhi::ITexture* const rawShadowAtlasTex = ( globalImages != NULL && globalImages->shadowAtlasImage != NULL && globalImages->shadowAtlasImage->IsLoaded() )
		? globalImages->shadowAtlasImage->GetTextureHandle().Get() : NULL;
	nvrhi::ITexture* const rawShadowCacheTex = ( backEnd.GetShadowCacheAtlasViewTexture() != NULL )
		? backEnd.GetShadowCacheAtlasViewTexture() : rawShadowAtlasTex;
	const bool shadowAtlasEnabled = r_ssrRtShadowAtlas.GetBool()
		&& !r_skipShadows.GetBool()
		&& ( r_useShadowAtlas.GetInteger() != 0 )
		&& ( backEnd.shadowRowsBuffer != NULL )
		&& viewDef->listsBuilt
		&& ( viewDef->recordLights != NULL )
		&& ( viewDef->numRecordLights > 0 )
		&& ( viewDef->numShadowRows > 0 )
		&& ( rawShadowAtlasTex != NULL )
		&& ( rawShadowAtlasTex->getDesc().width > 0 );
	nvrhi::ITexture* const shadowAtlasTex = shadowAtlasEnabled ? rawShadowAtlasTex : m_DummyShadowTex.Get();
	nvrhi::ITexture* const shadowCacheAtlasTex = ( shadowAtlasEnabled && rawShadowCacheTex != NULL && rawShadowCacheTex->getDesc().width > 0 ) ? rawShadowCacheTex : shadowAtlasTex;
	nvrhi::IBuffer* const shadowRowsSrv = shadowAtlasEnabled ? backEnd.shadowRowsBuffer.Get() : m_DummyShadowRowsBuf.Get();
	nvrhi::ISampler* const shadowCompareSampler = backEnd.GetCommonPasses().m_LinearClampCompareSampler
		? backEnd.GetCommonPasses().m_LinearClampCompareSampler.Get() : m_ShadowCompareSampler.Get();

	static const int REC_HASH_SIZE = 2048;
	uint16 recHash[REC_HASH_SIZE];
	int maxShadowRows = 0;
	int sunRec = -1;
	float sunFade = 0.0f;
	int sunHalvings = 0;
	int numCascades = 0;
	if( shadowAtlasEnabled )
	{
		memset( recHash, 0, sizeof( recHash ) );
		const int recCount = Min( viewDef->numRecordLights, REC_HASH_SIZE - 1 );
		maxShadowRows = Min( viewDef->numShadowRows, MAX_RECORD_LIGHTS * 6 );
		for( int r = 0; r < recCount; r++ )
		{
			const recordLight_t& rec = viewDef->recordLights[r];
			if( sunRec < 0 && ( rec.flags & RLF_PARALLEL ) != 0u )
			{
				sunRec = r;
			}
			const int uid = rec.uniqueId;
			if( uid <= 0 )
			{
				continue;
			}
			uint32 slotIdx = ( ( uint32 )uid * 2654435761u ) & ( REC_HASH_SIZE - 1 );
			for( int probe = 0; probe < REC_HASH_SIZE; probe++ )
			{
				if( recHash[slotIdx] == 0u )
				{
					recHash[slotIdx] = ( uint16 )( r + 1 );
					break;
				}
				slotIdx = ( slotIdx + 1u ) & ( REC_HASH_SIZE - 1 );
			}
		}
		if( sunRec >= 0 && viewDef->lightListView != NULL )
		{
			const int sunFirst = viewDef->recordLights[sunRec].shadowRow;
			if( sunFirst >= 0 && sunFirst < maxShadowRows )
			{
				numCascades = Min( ( int )viewDef->lightListView->rowsOfRecord[sunRec], maxShadowRows - sunFirst );
			}
			for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
			{
				if( vLight->recordNumber == sunRec )
				{
					sunFade = vLight->shadowFadeOut;
					sunHalvings = vLight->parallel ? vLight->shadowSoftHalvings : 0;
					break;
				}
			}
		}
	}

	// Build lights + compact matching light-area masks when images are skipped on overflow
	const int totalSnapLights = rtView->numLights + rtView->numBlendLights;
	const uint32 lightAreaWords = rtView->lightAreaWords;
	m_FrameLights.SetNum( 0 );
	m_FrameLightCull.SetNum( 0 );
	m_FrameLightAreas.SetNum( 0 );
	int finalRegLights = 0;
	int finalBlendLights = 0;

	for( int i = 0; i < totalSnapLights; i++ )
	{
		const ssrRtLightSnapshot_t& srcL = rtView->lights[i];
		rtLight_t L = srcL.data;
		if( srcL.isEmitter )
		{
			L.meta[2] = 0u;
			L.meta[3] = 0u;
		}
		else
		{
			const uint32 projIdx = RegisterImage( srcL.projImage, globalImages->whiteImage, commandList, true );
			const uint32 fallIdx = RegisterImage( srcL.falloffImage, globalImages->whiteImage, commandList, true );
			if( projIdx == SSR_RT_NO_INDEX || fallIdx == SSR_RT_NO_INDEX )
			{
				continue;
			}
			L.meta[2] = projIdx;
			L.meta[3] = fallIdx;
		}
		int shadowRow = -1;
		uint32 recFlags = 0u;
		if( shadowAtlasEnabled && i < rtView->numLights && ( L.meta[0] & SSR_RT_LIGHT_SHADOWS ) != 0u && srcL.recordUniqueId > 0 )
		{
			const int uid = srcL.recordUniqueId;
			uint32 slotIdx = ( ( uint32 )uid * 2654435761u ) & ( REC_HASH_SIZE - 1 );
			for( int probe = 0; probe < REC_HASH_SIZE; probe++ )
			{
				const uint16 entry = recHash[slotIdx];
				if( entry == 0u )
				{
					break;
				}
				const int r = ( int )entry - 1;
				const recordLight_t& rec = viewDef->recordLights[r];
				if( rec.uniqueId == uid )
				{
					const bool parallelRec = ( rec.flags & RLF_PARALLEL ) != 0u;
					const bool pointRec = !parallelRec && ( rec.flags & RLF_POINT ) != 0u;
					const int neededRows = parallelRec ? numCascades : ( pointRec ? 6 : 1 );
					if( ( rec.flags & RLF_SHADOW_BODY ) != 0u && neededRows > 0 && rec.shadowRow >= 0 && rec.shadowRow + neededRows <= maxShadowRows )
					{
						shadowRow = rec.shadowRow;
						recFlags = rec.flags;
						L.spotDir = rec.spotDir;
					}
					break;
				}
				slotIdx = ( slotIdx + 1u ) & ( REC_HASH_SIZE - 1 );
			}
		}
		const int dstLightIdx = m_FrameLights.Append( L );
		uint32 atlasFlags = 0u;
		if( ( recFlags & RLF_SHADOW_BODY ) != 0u )
		{
			atlasFlags |= 1u;
		}
		if( ( recFlags & RLF_PARALLEL ) != 0u )
		{
			atlasFlags |= 2u;
		}
		if( ( recFlags & RLF_POINT ) != 0u )
		{
			atlasFlags |= 4u;
		}
		m_FrameLights[dstLightIdx].boundsMin.w = ( shadowRow >= 0 ) ? float( shadowRow ) : -1.0f;
		m_FrameLights[dstLightIdx].boundsMax.w = float( atlasFlags );
		rtLightCull_t lc;
		lc.boundsMin = L.boundsMin;
		lc.boundsMax = L.boundsMax;
		lc.boundsMin.w = 0.0f;
		lc.boundsMax.w = 0.0f;
		lc.meta[0] = L.meta[0];
		lc.meta[1] = ( lightAreaWords > 0u ) ? rtView->lightAreas[( size_t )i * ( size_t )lightAreaWords] : 0xFFFFFFFFu;
		lc.meta[2] = 0u;
		lc.meta[3] = 0u;
		m_FrameLightCull.Append( lc );
		if( lightAreaWords > 0u )
		{
			const int oldA = m_FrameLightAreas.Num();
			m_FrameLightAreas.SetNum( oldA + ( int )lightAreaWords );
			memcpy( m_FrameLightAreas.Ptr() + oldA, rtView->lightAreas + i * ( int )lightAreaWords, ( size_t )lightAreaWords * sizeof( uint32 ) );
		}
		if( i < rtView->numLights )
		{
			finalRegLights++;
		}
		else
		{
			finalBlendLights++;
		}
	}

	const uint32 maxMissPixels = ( uint32 )traceW * ( uint32 )traceH;
	if( !EnsurePerFrameBuffers(
			maxMissPixels,
			( uint32 )m_FrameInstances.Num(),
			( uint32 )m_FrameLights.Num(),
			( uint32 )m_FrameGridAreas.Num(),
			( uint32 )m_FrameDynSurfMap.Num(),
			( uint32 )m_FrameDynSurfaces.Num(),
			( uint32 )m_FrameDynInters.Num(),
			( uint32 )m_FrameDynAlphas.Num(),
			( uint32 )m_FrameDynStages.Num(),
			( uint32 )m_FrameDynDualLayers.Num(),
			( uint32 )m_FrameLightAreas.Num(),
			( uint32 )rtView->numInstAreas,
			slot ) )
	{
		return false;
	}

	// Upload per-frame TLAS (fast trace; early-out on forced mode, epoch change, or count change before exact memcmp), SSBOs, constants & bindless descriptors
	const bool forceTlasRebuild = ( r_ssrRtTlasMode.GetInteger() > 0 );
	bool needTlasRebuild = forceTlasRebuild ||
						   !m_TlasBuilt[slot] ||
						   m_TlasBlasEpoch[slot] != m_BlasEpoch ||
						   m_TlasAnimEpoch[slot] != m_AnimUpdateEpoch ||
						   m_TlasInstCache[slot].Num() != m_FrameInstances.Num();
	if( !needTlasRebuild && m_FrameInstances.Num() > 0 )
	{
		needTlasRebuild = ( memcmp( m_TlasInstCache[slot].Ptr(), m_FrameInstances.Ptr(), ( size_t )m_FrameInstances.Num() * sizeof( nvrhi::rt::InstanceDesc ) ) != 0 );
	}
	if( needTlasRebuild )
	{
		ProfileZoneBegin( commandList, SSR_RT_ZONE_TLAS );
		commandList->buildTopLevelAccelStruct( m_Tlas[slot], m_FrameInstances.Ptr(), m_FrameInstances.Num(), m_TlasBuildFlags[slot] );
		ProfileZoneEnd( commandList, SSR_RT_ZONE_TLAS );
		m_TlasBlasEpoch[slot] = m_BlasEpoch;
		m_TlasAnimEpoch[slot] = m_AnimUpdateEpoch;
		m_TlasBuilt[slot] = true;
		if( !forceTlasRebuild )
		{
			m_TlasInstCache[slot].SetNum( m_FrameInstances.Num() );
			if( m_FrameInstances.Num() > 0 )
			{
				memcpy( m_TlasInstCache[slot].Ptr(), m_FrameInstances.Ptr(), ( size_t )m_FrameInstances.Num() * sizeof( nvrhi::rt::InstanceDesc ) );
			}
		}
		else
		{
			m_TlasInstCache[slot].SetNum( 0 );
		}
	}
	commandList->writeBuffer( m_InstanceBuf[slot], m_FrameInstanceData.Ptr(), ( size_t )m_FrameInstanceData.Num() * sizeof( rtInstanceData_t ) );
	if( m_FrameLights.Num() > 0 )
	{
		commandList->writeBuffer( m_LightBuf[slot], m_FrameLights.Ptr(), ( size_t )m_FrameLights.Num() * sizeof( rtLight_t ) );
		commandList->writeBuffer( m_LightCullBuf[slot], m_FrameLightCull.Ptr(), ( size_t )m_FrameLightCull.Num() * sizeof( rtLightCull_t ) );
	}
	commandList->writeBuffer( m_GridAreaBuf[slot], m_FrameGridAreas.Ptr(), ( size_t )m_FrameGridAreas.Num() * sizeof( rtGridArea_t ) );
	if( m_FrameDynSurfMap.Num() > 0 )
	{
		commandList->writeBuffer( m_DynSurfMapBuf[slot], m_FrameDynSurfMap.Ptr(), ( size_t )m_FrameDynSurfMap.Num() * sizeof( uint32 ) );
	}
	if( m_FrameDynSurfaces.Num() > 0 )
	{
		commandList->writeBuffer( m_DynSurfaceBuf[slot], m_FrameDynSurfaces.Ptr(), ( size_t )m_FrameDynSurfaces.Num() * sizeof( rtSurface_t ) );
	}
	if( m_FrameDynInters.Num() > 0 )
	{
		commandList->writeBuffer( m_DynInterBuf[slot], m_FrameDynInters.Ptr(), ( size_t )m_FrameDynInters.Num() * sizeof( rtInter_t ) );
	}
	if( m_FrameDynAlphas.Num() > 0 )
	{
		commandList->writeBuffer( m_DynAlphaBuf[slot], m_FrameDynAlphas.Ptr(), ( size_t )m_FrameDynAlphas.Num() * sizeof( rtAlpha_t ) );
	}
	if( m_FrameDynStages.Num() > 0 )
	{
		commandList->writeBuffer( m_DynStageBuf[slot], m_FrameDynStages.Ptr(), ( size_t )m_FrameDynStages.Num() * sizeof( rtStage_t ) );
	}
	if( m_FrameDynDualLayers.Num() > 0 )
	{
		commandList->writeBuffer( m_DynDualLayerBuf[slot], m_FrameDynDualLayers.Ptr(), ( size_t )m_FrameDynDualLayers.Num() * sizeof( rtDualLayer_t ) );
	}
	if( m_FrameLightAreas.Num() > 0 )
	{
		commandList->writeBuffer( m_LightAreaBuf[slot], m_FrameLightAreas.Ptr(), ( size_t )m_FrameLightAreas.Num() * sizeof( uint32 ) );
	}
	if( rtView->numInstAreas > 0 )
	{
		commandList->writeBuffer( m_InstAreaBuf[slot], rtView->instAreas, ( size_t )rtView->numInstAreas * sizeof( uint32 ) );
	}

	UpdateBindlessSlot( slot );

	// Ensure non-permanent UAV textures bound via bindless descriptor table are in ShaderResource state
	if( m_FrameUavTexes.Num() > 0 )
	{
		for( int u = 0; u < m_FrameUavTexes.Num(); u++ )
		{
			commandList->setTextureState( m_FrameUavTexes[u], nvrhi::AllSubresources, nvrhi::ResourceStates::ShaderResource );
		}
		commandList->commitBarriers();
	}

	const int debugMode = r_ssrRtDebug.GetInteger();
	nvrhi::ITexture* debugTex = m_DummyDebug.Get();
	if( debugMode == 1 || debugMode == 3 )
	{
		nvrhi::ITexture* ssrDbg = ssrPass->EnsureDebugTexture();
		if( ssrDbg != NULL )
		{
			debugTex = ssrDbg;
		}
	}

	ssrRtConstants_t rtConst;
	// the shaders' mode: r_ssrRtDebug's, or 4 / 5 where the caller skipped the planar passes and every planar pixel ( 4 ) or
	// every second half-size texel of them ( 5 ) takes a ray ( r_pprRays 1 / 2; ssr_rt_classify.cs.hlsl )
	const int shaderMode = ( debugMode == 0 && planarRayLevel > 0 ) ? ( 3 + Min( planarRayLevel, 2 ) ) : debugMode;
	rtConst.rtParms0.Set( r_ssrRtMaxRoughness.GetFloat(), r_ssrRtConfThreshold.GetFloat(), Max( ssrConst.parms0[0], 100.0f ), ( float )shaderMode );
	rtConst.rtParms1.Set( 0.05f, 0.25f, 0.05f, rtView->ambientScale );
	rtConst.renderOrigin.Set( ( float )viewDef->renderOrigin.x, ( float )viewDef->renderOrigin.y, ( float )viewDef->renderOrigin.z, r_emissiveScale.GetFloat() );
	rtConst.counts[0] = ( uint32 )finalRegLights;
	rtConst.counts[1] = ( uint32 )m_FrameGridAreas.Num();
	rtConst.counts[2] = maxMissPixels;
	rtConst.counts[3] = ( uint32 )m_SkyCubes.Num();
	rtConst.counts2[0] = ( uint32 )finalBlendLights;
	rtConst.counts2[1] = lightAreaWords;
	uint32 numOpaquePlanes = 0u;
	if( viewDef->pprView != NULL && viewDef->pprView->numOpaquePlanes > 0 )
	{
		numOpaquePlanes = ( uint32 )Min( viewDef->pprView->numOpaquePlanes, Min( PPR_MAX_PLANES, 8 ) );
		for( uint32 pi = 0u; pi < numOpaquePlanes; pi++ )
		{
			rtConst.pprPlanes[pi] = viewDef->pprView->opaquePlanes[pi].plane;
		}
	}
	for( uint32 pi = numOpaquePlanes; pi < 8u; pi++ )
	{
		rtConst.pprPlanes[pi].Zero();
	}
	nvrhi::ITexture* depthCubeTex = m_DummyCube.Get();
	{
		idImage* img = viewDef->depthImage;
		if( img != NULL )
		{
			if( !img->IsLoaded() )
			{
				img->ActuallyLoadImage( true, commandList );
			}
			nvrhi::ITexture* tex = img->GetTextureHandle().Get();
			if( tex != NULL && img->GetOpts().textureType == DTT_CUBIC && !img->GetOpts().isRenderTarget && tex->getDesc().dimension == nvrhi::TextureDimension::TextureCube )
			{
				depthCubeTex = tex;
			}
		}
	}
	const bool depthCubeValid = ( depthCubeTex != m_DummyCube.Get() );

	rtConst.counts2[2] = numOpaquePlanes;
	if( anyDecalInst && !decalWorldBounds.IsCleared() )
	{
		decalWorldBounds.ExpandSelf( 0.5f );
		rtConst.counts2[3] = 1u;
		rtConst.decalBoundsMin.Set( decalWorldBounds[0].x, decalWorldBounds[0].y, decalWorldBounds[0].z, 0.0f );
		rtConst.decalBoundsMax.Set( decalWorldBounds[1].x, decalWorldBounds[1].y, decalWorldBounds[1].z, 0.0f );
	}
	else
	{
		rtConst.counts2[3] = 0u;
		rtConst.decalBoundsMin.Zero();
		rtConst.decalBoundsMax.Zero();
	}
	VolumetricFogPass::FillRtFogFallback( viewDef, rtConst.fogFallback0, rtConst.fogFallback1 );

	const float lightScale = R_LightScaleForView( viewDef );
	const bool probesActive = !viewDef->probeBoundsRel.IsCleared() && viewDef->radianceImages[0] != NULL;
	const float probeFarDist = probesActive ? ( viewDef->probeBoundsRel[1] - viewDef->probeBoundsRel.GetCenter() ).Length() : 0.0f;
	float blend0 = 0.0f;
	float blend1 = 0.0f;
	float blend2 = 0.0f;
	if( probesActive )
	{
		blend0 = ( viewDef->radianceImages[0] != NULL ) ? Max( 0.0f, viewDef->radianceImageBlends.x ) : 0.0f;
		blend1 = ( viewDef->radianceImages[1] != NULL ) ? Max( 0.0f, viewDef->radianceImageBlends.y ) : 0.0f;
		blend2 = ( viewDef->radianceImages[2] != NULL ) ? Max( 0.0f, viewDef->radianceImageBlends.z ) : 0.0f;
		const float blendSum = blend0 + blend1 + blend2;
		if( blendSum > 1e-4f )
		{
			const float invSum = 1.0f / blendSum;
			blend0 *= invSum;
			blend1 *= invSum;
			blend2 *= invSum;
		}
		else
		{
			blend0 = 1.0f;
			blend1 = 0.0f;
			blend2 = 0.0f;
		}
	}
	rtConst.probeParms0.Set( lightScale, blend0, blend1, blend2 );
	rtConst.probeParms1.Set(
		probeFarDist,
		r_useLightGrid.GetBool() ? 1.0f : 0.0f,
		( r_probeNormalize.GetBool() || r_probeReflectionDim.GetInteger() > 0 ) ? 1.0f : 0.0f,
		( r_ambientMultiBounce.GetInteger() > 0 ) ? 1.0f : 0.0f );
	for( int i = 0; i < 3; i++ )
	{
		rtConst.probePos[i] = probesActive ? viewDef->probePositionsRel[i] : vec4_zero;
	}
	for( int i = 0; i < 9; i++ )
	{
		rtConst.probeSh[i] = probesActive ? viewDef->shIrradiance[i] : vec4_zero;
	}
	const float decalNormStrength = r_decalNormals.GetBool() ? Max( 0.0f, r_decalNormalsStrength.GetFloat() ) : 0.0f;
	// TRACK K ( 2026-12-13 ): last frame's picture ( the reflections' colour chain ) gives a reflecting hit the reflection the
	// screen shows on it ( ssr_rt_miss.cs.hlsl, RtScreenBounce ). It is whole, and described in the trace's constants, only
	// in a view whose screen-space trace ran ( the caller's chainWhole ); elsewhere the shader keeps the probe
	nvrhi::ITexture* const chainColor = ssrPass->GetColor();
	const bool useChain = chainWhole && chainColor != NULL && ScreenBounceEnabled();
	const float shadeFlags = ( r_ssrRtEyeShade.GetBool() ? 1.0f : 0.0f ) + ( useChain ? 2.0f : 0.0f ) + ( shadowAtlasEnabled ? 4.0f : 0.0f );
	rtConst.shadeParms.Set( idMath::ClampFloat( 0.0f, 1.0f, r_aoMicroShadows.GetFloat() ), depthCubeValid ? 1.0f : 0.0f, decalNormStrength, shadeFlags );
	const float invShadowAtlas = 1.0f / ( float )Max( 1u, shadowAtlasTex->getDesc().width );
	const float invShadowCache = 1.0f / ( float )Max( 1u, shadowCacheAtlasTex->getDesc().width );
	rtConst.shadowBias.Set(
		R_SoftShadowBiasScale( r_shadowMapSunDepthBiasScale.GetFloat(), sunHalvings ),
		r_shadowMapRegularDepthBiasScale.GetFloat(),
		( shadowAtlasEnabled && numCascades > 0 ) ? ( float )numCascades : 0.0f,
		sunFade );
	rtConst.shadowFilter.Set(
		shadowAtlasEnabled ? ( float )r_shadowMapSamples.GetInteger() : 0.0f,
		invShadowAtlas,
		invShadowCache,
		r_shadowMapJitterScale.GetFloat() );

	commandList->writeBuffer( m_RtConstants, &rtConst, sizeof( rtConst ) );

	void* classifyKeys[7] = { hiZ, normals, resolvedTex, traceTex, debugTex, ssrConstBuf, m_MissList.Get() };
	if( !m_ClassifySet[slot] || memcmp( m_ClassifyInputs[slot], classifyKeys, sizeof( classifyKeys ) ) != 0 )
	{
		nvrhi::BindingSetDesc csDesc;
		csDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, ssrConstBuf ),
			nvrhi::BindingSetItem::ConstantBuffer( 2, m_RtConstants ),
			nvrhi::BindingSetItem::Texture_SRV( 0, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 1, resolvedTex ),
			nvrhi::BindingSetItem::Texture_SRV( 2, normals ),
			nvrhi::BindingSetItem::Texture_UAV( 0, traceTex ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, m_MissList ),
			nvrhi::BindingSetItem::StructuredBuffer_UAV( 2, m_MissCounter ),
			nvrhi::BindingSetItem::Texture_UAV( 3, debugTex )
		};
		m_ClassifySet[slot] = m_Device->createBindingSet( csDesc, m_ClassifyLayout );
		memcpy( m_ClassifyInputs[slot], classifyKeys, sizeof( classifyKeys ) );
	}

	auto skyTex = [&]( int c ) -> nvrhi::ITexture*
	{
		if( c < m_SkyCubes.Num() && m_SkyCubes[c] != NULL && m_SkyCubes[c]->GetTextureHandle() != NULL )
		{
			return m_SkyCubes[c]->GetTextureHandle();
		}
		if( m_SkyCubes.Num() > 0 && m_SkyCubes[0] != NULL && m_SkyCubes[0]->GetTextureHandle() != NULL )
		{
			return m_SkyCubes[0]->GetTextureHandle();
		}
		return m_DummyCube.Get();
	};
	auto radTex = [&]( int c ) -> nvrhi::ITexture*
	{
		idImage* img = ( c >= 0 && c < 3 ) ? viewDef->radianceImages[c] : NULL;
		if( img != NULL )
		{
			if( !img->IsLoaded() )
			{
				img->ActuallyLoadImage( true, commandList );
			}
			nvrhi::ITexture* tex = img->GetTextureHandle().Get();
			if( tex != NULL && img->GetOpts().textureType == DTT_CUBIC && !img->GetOpts().isRenderTarget && tex->getDesc().dimension == nvrhi::TextureDimension::TextureCube )
			{
				return tex;
			}
		}
		return m_DummyCube.Get();
	};
	nvrhi::ITexture* brdfTex = NULL;
	{
		idImage* img = globalImages->brdfLutImage;
		if( img != NULL )
		{
			if( !img->IsLoaded() )
			{
				img->ActuallyLoadImage( true, commandList );
			}
			nvrhi::ITexture* tex = img->GetTextureHandle().Get();
			if( tex != NULL && img->GetOpts().textureType == DTT_2D && !img->GetOpts().isRenderTarget && img->GetOpts().samples <= 1 )
			{
				brdfTex = tex;
			}
		}
		if( brdfTex == NULL && globalImages->whiteImage != NULL )
		{
			if( !globalImages->whiteImage->IsLoaded() )
			{
				globalImages->whiteImage->ActuallyLoadImage( true, commandList );
			}
			brdfTex = globalImages->whiteImage->GetTextureHandle().Get();
		}
	}
	nvrhi::ITexture* blackTex = NULL;
	if( globalImages != NULL && globalImages->blackImage != NULL )
	{
		if( !globalImages->blackImage->IsLoaded() )
		{
			globalImages->blackImage->ActuallyLoadImage( true, commandList );
		}
		nvrhi::ITexture* tex = globalImages->blackImage->GetTextureHandle().Get();
		if( tex != NULL && globalImages->blackImage->GetOpts().textureType == DTT_2D && !globalImages->blackImage->GetOpts().isRenderTarget && globalImages->blackImage->GetOpts().samples <= 1 )
		{
			blackTex = tex;
		}
	}
	// the chain's slot is never left empty: blackImage (or the BRDF LUT) stands in where !useChain or _ssrColor is unallocated
	nvrhi::ITexture* const dummyChainTex = ( blackTex != NULL ) ? blackTex : brdfTex;
	nvrhi::ITexture* const chainTex = ( useChain && chainColor != NULL ) ? chainColor : dummyChainTex;
	if( brdfTex == NULL || chainTex == NULL )
	{
		return false;
	}
	nvrhi::IBuffer* const animVertSrv = m_AnimVertBuf ? m_AnimVertBuf.Get() : m_VertBuf.Get();
	void* keys[46] =
	{
		m_Tlas[slot].Get(), ssrConstBuf, fogParmsBuf, hiZ, normals,
		fogVolume, fogResolved, traceTex, debugTex,
		m_InstanceBuf[slot].Get(), m_LightBuf[slot].Get(), m_LightCullBuf[slot].Get(), m_GridAreaBuf[slot].Get(),
		m_DynSurfMapBuf[slot].Get(), m_DynSurfaceBuf[slot].Get(), m_DynInterBuf[slot].Get(),
		m_DynAlphaBuf[slot].Get(), m_DynStageBuf[slot].Get(), m_DynDualLayerBuf[slot].Get(),
		m_LightAreaBuf[slot].Get(), m_InstAreaBuf[slot].Get(),
		m_VertBuf.Get(), m_TriVertBuf.Get(), m_TriBuf.Get(), m_SurfaceBuf.Get(), m_InterBuf.Get(),
		m_AlphaBuf.Get(), m_StageBuf.Get(), m_DualLayerBuf.Get(), m_MissList.Get(), m_MissCounter.Get(),
		skyTex( 0 ), skyTex( 1 ), skyTex( 2 ), skyTex( 3 ),
		radTex( 0 ), radTex( 1 ), radTex( 2 ), brdfTex, depthCubeTex, chainTex, animVertSrv,
		shadowRowsSrv, shadowAtlasTex, shadowCacheAtlasTex, shadowCompareSampler
	};
	static_assert( sizeof( m_MissSetKeys[0][0] ) == sizeof( keys ), "m_MissSetKeys size mismatch" );

	// 2-slot cache per execution slot for ping-ponging fogResolved without set churn (R2-10)
	int fogIdx = -1;
	for( int f = 0; f < SSR_RT_FOG_SLOTS; f++ )
	{
		if( m_MissBindingSet[slot][f] && memcmp( m_MissSetKeys[slot][f], keys, sizeof( keys ) ) == 0 )
		{
			fogIdx = f;
			break;
		}
	}
	if( fogIdx < 0 )
	{
		fogIdx = ( m_MissSetStamp[slot][0] <= m_MissSetStamp[slot][1] ) ? 0 : 1;
		nvrhi::BindingSetDesc msDesc;
		msDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 0, ssrConstBuf ),
			nvrhi::BindingSetItem::ConstantBuffer( 1, fogParmsBuf ),
			nvrhi::BindingSetItem::ConstantBuffer( 2, m_RtConstants ),
			nvrhi::BindingSetItem::RayTracingAccelStruct( 0, m_Tlas[slot] ),
			nvrhi::BindingSetItem::Texture_SRV( 1, hiZ, nvrhi::Format::UNKNOWN, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 2, normals ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, m_MissList ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 4, m_InstanceBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 5, m_TriBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 6, m_TriVertBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 7, m_VertBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 8, m_SurfaceBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 9, m_InterBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 10, m_AlphaBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 11, m_StageBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 12, m_LightBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 13, m_GridAreaBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 14, m_MissCounter ),
			nvrhi::BindingSetItem::Texture_SRV( 15, fogVolume ),
			nvrhi::BindingSetItem::Texture_SRV( 16, fogResolved ),
			nvrhi::BindingSetItem::Texture_SRV( 17, skyTex( 0 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 18, skyTex( 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 19, skyTex( 2 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 20, skyTex( 3 ) ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 21, m_DynSurfMapBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 22, m_DynSurfaceBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 23, m_DynInterBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 24, m_DynAlphaBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 25, m_DynStageBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 26, m_LightAreaBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 27, m_InstAreaBuf[slot] ),
			nvrhi::BindingSetItem::Texture_SRV( 28, radTex( 0 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 29, radTex( 1 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 30, radTex( 2 ) ),
			nvrhi::BindingSetItem::Texture_SRV( 31, brdfTex ),
			nvrhi::BindingSetItem::Texture_SRV( 32, depthCubeTex ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 33, m_DualLayerBuf ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 34, m_DynDualLayerBuf[slot] ),
			nvrhi::BindingSetItem::Texture_SRV( 35, chainTex ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 36, m_LightCullBuf[slot] ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 37, animVertSrv ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 38, shadowRowsSrv ),
			nvrhi::BindingSetItem::Texture_SRV( 39, shadowAtlasTex ),
			nvrhi::BindingSetItem::Texture_SRV( 40, shadowCacheAtlasTex ),
			nvrhi::BindingSetItem::Sampler( 0, m_MaterialSampler ),
			nvrhi::BindingSetItem::Sampler( 1, m_LightBorderSampler ),
			nvrhi::BindingSetItem::Sampler( 2, m_LinearClampSampler ),
			nvrhi::BindingSetItem::Sampler( 3, m_ZeroAlphaSampler ),
			nvrhi::BindingSetItem::Sampler( 4, shadowCompareSampler ),
			nvrhi::BindingSetItem::Sampler( 5, m_LinearClampSampler ),
			nvrhi::BindingSetItem::Texture_UAV( 0, traceTex ),
			nvrhi::BindingSetItem::Texture_UAV( 1, debugTex )
		};
		RetireBindingSet( slot, m_MissBindingSet[slot][fogIdx] );
		m_MissBindingSet[slot][fogIdx] = m_Device->createBindingSet( msDesc, m_MissLayout );
		memcpy( m_MissSetKeys[slot][fogIdx], keys, sizeof( keys ) );
	}
	m_MissSetStamp[slot][fogIdx] = m_MissSetStampSeq++;

	if( !m_ClassifySet[slot] || !m_MissBindingSet[slot][fogIdx] )
	{
		return false;
	}

	nvrhi::utils::TextureUavBarrier( commandList, traceTex );
	if( debugMode == 1 || debugMode == 3 )
	{
		nvrhi::utils::TextureUavBarrier( commandList, debugTex );
	}
	commandList->clearBufferUInt( m_MissCounter, 0u );

	// 1. Classify SSR misses & low-confidence pixels
	ProfileZoneBegin( commandList, SSR_RT_ZONE_CLASSIFY );
	{
		nvrhi::ComputeState state;
		state.pipeline = m_ClassifyPipeline;
		state.bindings = { m_ClassifySet[slot] };
		commandList->setComputeState( state );
		commandList->dispatch( ( uint32 )( traceW + 7 ) / 8u, ( uint32 )( traceH + 7 ) / 8u, 1u );
	}
	nvrhi::utils::BufferUavBarrier( commandList, m_MissCounter );
	nvrhi::utils::BufferUavBarrier( commandList, m_MissList );
	if( debugMode == 1 || debugMode == 3 )
	{
		nvrhi::utils::TextureUavBarrier( commandList, debugTex );
	}

	// 2. Finalize DispatchIndirect arguments
	{
		nvrhi::ComputeState state;
		state.pipeline = m_FinalizePipeline;
		state.bindings = { m_FinalizeSet };
		commandList->setComputeState( state );
		commandList->dispatch( 1u, 1u, 1u );
	}
	nvrhi::utils::BufferUavBarrier( commandList, m_IndirectArgs );
	ProfileZoneEnd( commandList, SSR_RT_ZONE_CLASSIFY );

	commandList->setTextureState( shadowAtlasTex, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), nvrhi::ResourceStates::ShaderResource );
	if( shadowCacheAtlasTex != shadowAtlasTex )
	{
		commandList->setTextureState( shadowCacheAtlasTex, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), nvrhi::ResourceStates::ShaderResource );
	}
	commandList->commitBarriers();

	// 3. Inline RayQuery trace + shading + froxel fog for classified pixels
	ProfileZoneBegin( commandList, SSR_RT_ZONE_MISS );
	{
		nvrhi::ComputeState state;
		state.pipeline = m_MissPipeline;
		state.bindings = { m_MissBindingSet[slot][fogIdx], m_BindlessTable[slot] };
		state.indirectParams = m_IndirectArgs;
		commandList->setComputeState( state );
		commandList->dispatchIndirect( 0u );
	}
	nvrhi::utils::TextureUavBarrier( commandList, traceTex );
	ProfileZoneEnd( commandList, SSR_RT_ZONE_MISS );

	return true;
}
