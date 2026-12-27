/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2023 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __RENDERER_H__
#define __RENDERER_H__

/*
===============================================================================

	idRenderSystem is responsible for managing the screen, which can have
	multiple idRenderWorld and 2D drawing done on it.

===============================================================================
*/


// In a head mounted display with separate displays for each eye,
// screen separation will be zero and world separation will be the eye distance.
struct stereoDistances_t
{
	// Offset to projection matrix, positive one eye, negative the other.
	// Total distance is twice this, so 0.05 would give a 10% of screen width
	// separation for objects at infinity.
	float	screenSeparation;

	// Game world units from one eye to the centerline.
	// Total distance is twice this.
	float	worldSeparation;

	// RB: offset behind both eyes considering the FOV
	// see https://github.com/RobertBeckebans/RBDOOM-3-BFG/issues/878
	float	combinedSeperation;
};

typedef enum
{
	AUTORENDER_DEFAULTICON = 0,
	AUTORENDER_HELLICON,
	AUTORENDER_DIALOGICON,
	AUTORENDER_MAX
} autoRenderIconType_t ;

enum stereoDepthType_t
{
	STEREO_DEPTH_TYPE_NONE,
	STEREO_DEPTH_TYPE_NEAR,
	STEREO_DEPTH_TYPE_MID,
	STEREO_DEPTH_TYPE_FAR
};

enum graphicsVendor_t
{
	VENDOR_NVIDIA,
	VENDOR_AMD,
	VENDOR_INTEL,
	VENDOR_APPLE,					// SRS - Added support for Apple GPUs
	VENDOR_OTHER
};

enum graphicsGpuType_t
{
	GPU_TYPE_DISCRETE,
	GPU_TYPE_OTHER
};

// ---- TRACK J ( WP-J32 ): SMAA removed at the owner's word ( plan row 367 ); the values are the owner's list's. 1 was SMAA 1x
// and is SSAA; TAA keeps 2. Supersampling draws the scene at r_supersample times the window's size an axis and shrinks it
// ( R_UseSupersampling ) ----
// ---- TRACK J ( WP-J17 ): the owner's ruling of 2026-11-28: MSAA is a method of its own and "Yes" is MSAA + TAA in place of
// SSAA + TAA; SSAA alone and TAA stay. 3 keeps its name "Yes" and is the default; 4 is MSAA alone. The sample count is
// r_msaa ( 2, 4, 8 ), read at 3 and 4 only; supersampling acts at 1 only, so the two never run together. ID_MSAA and its
// dead modes are gone ----
enum antiAliasingMode_t
{
	ANTI_ALIASING_NONE,
	ANTI_ALIASING_SSAA,			// supersampling alone: no jitter, no motion vectors, no TAA
	ANTI_ALIASING_TAA,
	ANTI_ALIASING_MSAA_TAA,		// "Yes": MSAA and TAA ( WP-J17; until then SSAA and TAA )
	ANTI_ALIASING_MSAA,			// MSAA alone: no jitter, no motion vectors, no TAA
};
// ---- END TRACK J ----

// Map diagnostics are sampled after the frontend job list has completed.
struct renderMapStats_t
{
	uint64	staticVertexBytes;
	uint64	staticIndexBytes;
	uint64	staticVertexCapacity;
	uint64	staticIndexCapacity;
	uint64	staticVertexCap;	//puncho - static index (2R R3.3): the sets' caps in bytes (r_staticVertexMB, r_staticIndexMB as latched); Capacity is what is allocated now
	uint64	staticIndexCap;
	uint64	frameBytes;
	uint64	frameHighWater;
	uint64	imageBytes;
	uint64	lightGridBytes;
	uint64	interactionBytes;
	int		entityDefs;
	int		lightDefs;
	int		envprobeDefs;
	int		interactionWidth;
	int		interactionHeight;
	int		entityCapacity, lightCapacity, probeCapacity;
	int		interactionMode, interactionEntries, interactionCapacity, interactionMaxProbe, interactionMismatches, interactionLateInserts, interactionGenerateMS;
	int		areas;
	int		portals;
};

//puncho - P2b.0.2: every loaded image by kind, summed when listMap asks (no frame work). StorageSize counts one face,
// so a cube counts six. The kind is read off the name the light grid and probe loaders write, else the generator
// function (render targets, the shadow atlas: per world, never per cell), else material. Standalone (cinematic)
// images are neither listed by listImages nor counted here.
struct renderMapBytes_t
{
	uint64	gridImageBytes;
	uint64	probeImageBytes;
	uint64	generatedImageBytes;
	uint64	materialImageBytes;
	int		gridImages;
	int		probeImages;
	int		generatedImages;
	int		materialImages;
};

// CPU counters and timers
struct performanceCounters_t
{
	int		c_box_cull_in;
	int		c_box_cull_out;
	int		c_createInteractions;	// number of calls to idInteraction::CreateInteraction
	int		c_createShadowVolumes;
	int		c_generateMd5;
	int		c_entityDefCallbacks;
	int		c_alloc;			// counts for R_StaticAllc/R_StaticFree
	int		c_free;
	int		c_visibleViewEntities;
	int		c_shadowViewEntities;
	int		c_viewLights;
	//puncho start - c_viewLights is the lights the backend will draw (with interactions, or fog / blend), set in
	// R_OptimizeViewLightsList once the interactions exist; c_emitterViewLights is the emitters among them. Both
	// reset per view, so the last view of the frame wins
	int		c_emitterViewLights;
	//puncho end
	int		c_numViews;			// number of total views rendered
	int		c_deformedSurfaces;	// idMD5Mesh::GenerateSurface
	int		c_deformedVerts;	// idMD5Mesh::GenerateSurface
	int		c_deformedIndexes;	// idMD5Mesh::GenerateSurface
	int		c_tangentIndexes;	// R_DeriveTangents()
	int		c_entityUpdates;
	int		c_lightUpdates;
	int		c_envprobeUpdates;
	int		c_entityReferences;
	int		c_lightReferences;
	int		c_guiSurfs;
	int		c_probesConsidered;
	int		c_drawSurfs;
	int		c_drawSurfsClamped;
	int		c_lightRefsWalked;
	int		c_contactedCapHits;

	int		c_mocVerts;
	int		c_mocIndexes;
	int		c_mocTests;
	int		c_mocCulledSurfaces;
	int		c_mocCulledLights;

	int		c_cullDistEntities;
	int		c_cullPixelEntities;
	int		c_cullLights;
	int		c_fadedLights;
	int		c_cullShadowSkips;
	int		c_lightRefsWalkedMax;
	int		c_gatherAreas;
	int		c_gatherMismatch;
	int		c_lodEntities1;
	int		c_lodEntities2;
	int		c_lodEntities3;
	int		c_lodTrisSaved;
	int		c_lodSwitches;
	int		c_lodThrash;
	int		c_lodCacheBuilds;
	int		c_mocOccluderTris;
	int		c_mocSkippedSize;
	int		c_mocSkippedBudget;
	int		c_mocSpotTests;
	int		c_mocSpotCulls;
	int		c_viewEntsUnder4px;
	int		c_viewEntsUnder16px;
	int		c_viewEntsBeyond8k;
	// ---- TRACK S: shadow cache counters ----
	// S3b, N15: all six are written by the main view's decide pass ( R_ShadowCacheDecide ) at r_shadowCache 2;
	// with two main views in a frame the last one's stand; nothing is written while shadows or the atlas are off
	int		c_shadowCacheUnits;			// cached units emitted for the view ( the sun's cascades included )
	int		c_shadowCacheLightsBuilt;	// lights whose static maps are drawn this frame ( builds and repairs )
	int		c_shadowCacheLightsWaiting;	// lights drawn without the cache: no place, or their maps wait for a turn
	int		c_shadowCacheEvicted;		// records that gave their place in the cache atlas up this frame
	int		c_shadowCacheCellsUsed;		// cells ( 128 x 128 texels ) of the cache atlas in use
	int		c_shadowCacheCells;			// cells of the cache atlas; 0 = the cache did not run this frame
	// S5: the main view's cached units by what the cache did with them: reused + patched + rebuilt = c_shadowCacheUnits
	int		c_shadowCacheUnitsReused;	// copied as they were
	int		c_shadowCacheUnitsPatched;	// the sun's cascades that drew only strips, repairs or additions on top of their map
	int		c_shadowCacheUnitsRebuilt;	// drawn in full: first builds, rebuilds, the repairs of local lights
	int		c_shadowCacheUnitsUncached;	// the units of the view's shadowed lights drawn without the cache
	int		c_shadowCacheCastersDrawn;	// static casters drawn into static maps: once per side built in full and per rectangle or addition of a patch ( not per toroidal piece; heals not counted )
	int		c_shadowCacheChanges;		// changes to static entities recorded since the last main view's decide pass
	int		c_shadowCacheLost;			// lights whose history of changes had run out: their maps are drawn in full
	int		c_shadowCacheBudgetUsed;	// what this view's budgeted builds cost, in r_shadowCacheBudget's units
	int		c_shadowCacheBudget;		// r_shadowCacheBudget at the decide pass
	// ---- END TRACK S ----
	// ---- TRACK F: light lists ----
	// N15: each track says per counter whether it counts the main view only or sums over the frame's views
	int		c_listedLights;
	int		c_surfLightNoRecord;
	// ---- END TRACK F ----
	// ---- TRACK V: volumetric fog counters ----
	int		c_fogPortalsMedium;			// V5f ( F1-3 ): fog portals the medium's rule decided ( a fog light the froxel fog may take )
	int		c_fogPortalsNeverCulled;	// V5f: and of those, the portals it does not cull at any distance
	uint64	usFogFE;					// V6 ( row 158 ): wall time of the fog's view work ( R_VolumetricFogMarkLights, R_VolumetricFogShadowFlags past its early returns, V6h's FogViewTakesFogLight; not the records' building, which is track F's: reviews QR2-1, O2-4 ), r_volumetricFogZones 1
	uint64	usFogCasters;				// V6: wall time inside R_VolumetricFogCasterChanged over the frame ( the game thread ), r_volumetricFogZones 1
	int		c_fogChangedCasters;		// V6: the changed casters' list when the views read it, at most 512; 513 = it overflowed
	int		c_fogRecords;				// V6: light records built only because the fog's reach was above 0 ( RLF_CLUSTERED clear, or every record with the lists off ), over the frame's views
	int		c_fogIdleViews;				// V6 ( V6h ): fog views that built nothing for the fog: no fog light taken, no other medium set
	// ---- END TRACK V ----
	// ---- TRACK T ( WP-T2 ) ----
	int		c_softParticleQuadsCulled;	// summed over the frame's views
	// ---- END TRACK T ----
	uint64	usFindView;
	uint64	usAddLights;
	uint64	usAddModels;		// track F ( F7a ): R_AddModels, its jobs and the merge, summed over the frame's views
	int		c_surfLightPairs;	// track F ( F7a ): surface-and-light pairs the model jobs' light loops visited
	uint64	mocMicroSec;
	uint64	frontEndMicroSec;	// sum of time in all RE_RenderScene's in a frame

	//puncho - point-light caster/side occupancy, summed over the frame.
	int		c_shadowSidePairs;
	int		c_shadowSideTotal;
	int		c_shadowSideHist[6];
};

//puncho - CPU intervals in backend order. COMMANDS also covers work between views;
// SHADOW includes the atlas and non-atlas maps nested in the interaction passes.
enum backendPass_t
{
	BP_START,
	BP_COMMANDS,
	BP_VIEW_SETUP,
	BP_DEPTH,
	BP_FOG_SKY,			//puncho - reconcile: fog sky-mask slot
	BP_HIZ,
	BP_GBUFFER,
	BP_SSAO,
	BP_SHADOW_CACHE,		//puncho - reconcile: static cache builds and copies
	BP_SHADOW,
	BP_LIGHT_LISTS,		//puncho - reconcile: shadow rows and light-table uploads
	BP_VOLUMETRICS,		//puncho - reconcile: fog inject/resolve/integrate slot
	BP_AMBIENT,
	BP_FORWARD,			//puncho - reconcile: forward opaque pass
	BP_INTER_TEXTURE,
	BP_INTER_EMITTER,
	BP_LIGHT_DIFF,		//puncho - reconcile: difference view setup, comparison and readback
	BP_SSR,
	BP_STAGES,
	BP_VOLUMETRICS_APPLY,	//puncho - reconcile: fog composite slot
	BP_INTER_TRANSLUCENT,	//puncho - reconcile: lit surfaces at or above SS_FAR
	BP_FORWARD_TRANSLUCENT,	//puncho - reconcile: forward translucent slot
	BP_REFRACT,
	BP_FOG,
	BP_POST,
	BP_DEBUG,
	BP_MOTION,
	BP_TAA,
	BP_TONEMAP,
	BP_BLIT,
	BP_END,
	BP_COUNT
};
extern const char* const backendPassNames[BP_COUNT];

// CPU & GPU counters and timers
struct backEndCounters_t
{
	int		c_surfaces;
	int		c_shaders;

	int		c_drawElements;
	int		c_drawIndexes;
	//puncho start - lights that entered the interaction path this frame (a non-empty interaction list),
	// split by shading path. Fog and blend lights and lights with no interactions are skipped before
	// classification and appear in neither. Accumulates over every 3D view in the frame, like c_drawElements.
	int		c_emitterLights;
	int		c_textureLights;
	//puncho end

	int		c_shadowAtlasFailed;
	int		c_shadowAtlasUsage; // allocated pixels in the atlas
	int		c_shadowViews;
	int		c_shadowElements;
	int		c_shadowIndexes;

	int		c_copyFrameBuffer;

	float	c_overDraw;

	uint64	cpuTotalMicroSec;		// total microseconds for backend run
	uint64	cpuShadowMicroSec;
	uint64	gpuBeginDrawingMicroSec;
	uint64	gpuDepthMicroSec;
	uint64	gpuHiZMicroSec;
	uint64	gpuGeometryMicroSec;
	uint64	gpuScreenSpaceAmbientOcclusionMicroSec;
	uint64	gpuScreenSpaceReflectionsMicroSec;
	uint64	gpuAmbientPassMicroSec;
	uint64	gpuShadowAtlasPassMicroSec;
	uint64	gpuInteractionsMicroSec;
	//puncho start - the two halves of gpuInteractionsMicroSec above
	uint64	gpuInteractionsTexMicroSec;
	uint64	gpuInteractionsEmitterMicroSec;
	//puncho end
	uint64	gpuShaderPassMicroSec;
	uint64	gpuFogAllLightsMicroSec;
	uint64	gpuBloomMicroSec;
	uint64	gpuShaderPassPostMicroSec;
	uint64	gpuMotionVectorsMicroSec;
	uint64	gpuTemporalAntiAliasingMicroSec;
	uint64	gpuToneMapPassMicroSec;
	uint64	gpuPostProcessingMicroSec;
	uint64	gpuDrawGuiMicroSec;
	uint64	gpuCrtPostProcessingMicroSec;
	// ---- X0: gpu timing counters (renderer upgrade seams) ----
	uint64	gpuShadowCacheMicroSec;
	uint64	gpuForwardPassMicroSec;
	uint64	gpuForwardTranslucentMicroSec;
	uint64	gpuVolumetricsMicroSec;
	uint64	gpuVolumetricsApplyMicroSec;
	uint64	gpuInteractionsTranslucentMicroSec;
	// ---- END X0 ----
	// ---- TRACK J ( WP-J32 ): a scaled main view's shrink ( MRB_SUPERSAMPLE ); 0 in a frame without one ----
	uint64	gpuSupersampleMicroSec;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J17 ): a multisampled main view's prepass ( MRB_MSAA_DEPTH ), its reflection copy ( MRB_MSAA_COPY ),
	// its colour resolve ( MRB_MSAA_RESOLVE ) and its seed from an in-place subview's picture ( MRB_MSAA_SEED ), 0 in a frame
	// without one; the count the frame's main view drew with ( 1: single-sampled ) ----
	uint64	gpuMsaaDepthMicroSec;
	uint64	gpuMsaaCopyMicroSec;
	uint64	gpuMsaaResolveMicroSec;
	uint64	gpuMsaaSeedMicroSec;
	int		c_msaaSamples;
	int		c_msaaSeeded;			// 1 where its multisampled colour was seeded from an in-place subview's picture
	// ---- END TRACK J ----
	// ---- TRACK S: shadow cache counters ----
	// ---- END TRACK S ----
	// ---- TRACK F: light list counters ----
	int		c_lightListRecords;			// F1: records of the last view that had some
	int		c_lightListRows;			// F1: its shadow rows
	int		c_lightListUploadBytes;		// F1: bytes of tables it wrote to the six buffers
	int		c_lightDiffValid;			// F2: 1 while the difference view runs and has a read-out
	float	c_lightDiffMean;			// F2: mean over the view's pixels of | forward - legacy |, the three channels averaged ( linear HDR units ), two frames old
	float	c_lightDiffMax;				// F2: the largest channel difference of any pixel
	float	c_lightDiffLegacyMean;		// F2: the legacy picture's mean, for scale
	// ---- END TRACK F ----
	// ---- TRACK V: volumetric fog counters ----
	int		c_fogLightsFroxel;			// V5: fog lights the froxel fog drew in place of the fog pass, over the frame's views
	int		c_fogLightsFogPass;			// V5: fog lights the fog pass drew ( FogAllLights ), over the frame's views
	int		c_shadowAtlasFogOnlyLights;	// V5 ( row 66 ): lights that light only the fog and have their places in the atlas
	int		c_shadowAtlasFogOnlyTexels;	// V5: and the texels of those places
	int		c_shadowAtlasSurfaceRefused;	// V5: lights with surfaces that the atlas refused a place ( one side or more )
	int		c_fogStagesUnfogged;		// V5f ( F1-1 ): stages drawn after the apply without a fog twin where the fog lights were the froxel fog's
	int		c_shadowAtlasFogOnlyRefused;	// V6 ( row 181 ): lights that light only the fog and that the atlas refused a place ( one side or more )
	uint64	gpuFogZoneMicroSec[ 6 ];	// V6 ( row 182 ): the fog pass's zones by FOG_ZONE_* ( renderer/Passes/VolumetricFogPass.h ): sky mask, columns, media, inject, resolve, integrate; r_volumetricFogZones 1
	// ---- END TRACK V ----
	// ---- TRACK T ( WP-T1 ) ----
	uint64	gpuSoftParticleDepthMicroSec;
	int		c_softParticleStages;
	int		c_softParticleStagesHard;
	// ---- END TRACK T ----
	// ---- TRACK K ( WP-K4 ) ----
	uint64	gpuSsrDepthMicroSec;
	uint64	gpuSsrColorMicroSec;
	// ---- TRACK K end ----
	// ---- TRACK K ( WP-K5 ) ----
	uint64	gpuSsrTraceMicroSec;
	uint64	gpuSsrResolveMicroSec;
	uint64	gpuSsrRtZoneMicroSec[6];
	uint64	gpuSsrRtBlasStaticMicroSec;	// WP-U0: static BLAS GPU time split out of gpuSsrRtZoneMicroSec[1]
	uint64	gpuSsrRtBlasAnimMicroSec;	// WP-U0: animated BLAS build/refit GPU time split out of gpuSsrRtZoneMicroSec[1]
	// ---- WP-SK2 (O2-3): compute pre-skinning CPU & GPU timing ----
	uint64	cpuPreSkinMicroSec;
	uint64	gpuPreSkinMicroSec;
	// ---- TRACK L ( WP-L1 ) ----
	uint64	gpuLightFroxelsMicroSec;
	// ---- TRACK L end ----
	// WP-K6: the HUD's SSR row
	int		c_ssrView;					// the main view: 0 none, 1 the chain only ( blood in view ), 2 the trace
	int		c_ssrChainValid;			// 1 where the main view's chain from last frame was valid
	int		c_ssrBloodStages;			// blood stages drawn with the chain ( the SSR form )
	int		c_ssrBloodProbe;			// blood stages drawn with the probe alone
	int		c_ssrImageKiB;				// the pass's images and buffers
	int		c_ssrSceneCopies;			// first copies of the screen into _currentRender, the frame's 3D views
	int		c_ssrSceneCopiesSkipped;	// views that made none ( no portal sky reads it )
	int		c_ssrColorPreTrans;			// 1 when CaptureReflectionHistory ran MRB_SSR_COLOR inside DrawShaderPasses
	// ---- TRACK K end ----
	// WP-SFX5 (REF-2 / R2 P1-8): SMP-safe backend _msaaGlow / _hdrGlow FBO bind/unbind counters
	int		c_glowFboBinds;
	int		c_maxViewGlowFboBinds;
	uint64	gpuMicroSec;

	//puncho - cleared and copied with pc; each interval contributes exactly once.
	uint32	passMicroSec[BP_COUNT];
	uint32	passDraws[BP_COUNT];
	//puncho - absolute CPU-span end, zero when not collected; never accumulated.
	uint64	timedEndMicroSec;
};
// RB end

// Contains variables specific to the OpenGL configuration being run right now.
// These are constant once the OpenGL subsystem is initialized.
struct glconfig_t
{
	graphicsVendor_t	vendor;
	graphicsGpuType_t	gpuType;

	// ---- TRACK J ( WP-J32 ): the device's largest 2D texture side, which caps supersampling's render size ( 0: not known ) ----
	int					maxTextureSize2D;
	// ---- END TRACK J ----
//	int					maxTextureCoords;		// TODO
//	int					maxTextureImageUnits;	// TODO
	int					uniformBufferOffsetAlignment;

	bool				timerQueryAvailable;

	int					nativeScreenWidth; // this is the native screen width resolution of the renderer
	int					nativeScreenHeight; // this is the native screen height resolution of the renderer

	int					displayFrequency;
	uint32				displayRefreshNumerator;	// WP-RR8 (T1.4): exact rational refresh numerator (e.g. 60000, 144000)
	uint32				displayRefreshDenominator;	// WP-RR8 (T1.4): exact rational refresh denominator (e.g. 1001, 1000)
	bool				displayIsVRR;				// WP-RR8 (T1.4): true when display is classified/forced as VRR

	int					isFullscreen;					// monitor number
	int					multisamples;

	// Screen separation for stereoscopic rendering is set based on this.
	// PC vid code sets this, converting from diagonals / inches / whatever as needed.
	// If the value can't be determined, set something reasonable, like 50cm.
	float				physicalScreenWidthInCentimeters;

	float				pixelAspect;
};



struct emptyCommand_t;

const int SMALLCHAR_WIDTH		= 8;
const int SMALLCHAR_HEIGHT		= 16;
const int BIGCHAR_WIDTH			= 16;
const int BIGCHAR_HEIGHT		= 16;

// all drawing is done to a 640 x 480 virtual screen size
// and will be automatically scaled to the real resolution
const int SCREEN_WIDTH			= 640;
const int SCREEN_HEIGHT			= 480;

extern idCVar r_useVirtualScreenResolution;
extern idCVar r_skinProfile;

class idRenderWorld;


class idRenderSystem
{
public:

	virtual					~idRenderSystem() {}

	// set up cvars and basic data structures, but don't
	// init OpenGL, so it can also be used for dedicated servers
	virtual void			Init() = 0;

	// only called before quitting
	virtual void			Shutdown() = 0;

	virtual bool			IsInitialized() const = 0;

	virtual void			ResetGuiModels() = 0;

	virtual void			InitBackend() = 0;

	virtual void			ShutdownOpenGL() = 0;

	virtual bool			IsOpenGLRunning() const = 0;

	virtual bool			IsFullScreen() const = 0;
	virtual int				GetWidth() const = 0;
	virtual int				GetHeight() const = 0;
	virtual int				GetNativeWidth() const = 0;
	virtual int				GetNativeHeight() const = 0;
	virtual int				GetVirtualWidth() const = 0;
	virtual int				GetVirtualHeight() const = 0;

	// return w/h of a single pixel. This will be 1.0 for normal cases.
	// A side-by-side stereo 3D frame will have a pixel aspect of 0.5.
	// A top-and-bottom stereo 3D frame will have a pixel aspect of 2.0
	virtual float			GetPixelAspect() const = 0;

	// This is used to calculate stereoscopic screen offset for a given interocular distance.
	virtual float			GetPhysicalScreenWidthInCentimeters() const = 0;

	// allocate a renderWorld to be used for drawing
	virtual idRenderWorld* 	AllocRenderWorld() = 0;
	virtual	void			FreeRenderWorld( idRenderWorld* rw ) = 0;

	// All data that will be used in a level should be
	// registered before rendering any frames to prevent disk hits,
	// but they can still be registered at a later time
	// if necessary.
	virtual void			GetMapStats( renderMapStats_t& stats ) const = 0;
	virtual void			GetMapBytes( renderMapBytes_t& bytes ) const = 0;
	virtual void			ListMapLightGrids() const = 0;
	virtual void			BeginLevelLoad() = 0;
	virtual void			EndLevelLoad() = 0;
	virtual void			Preload( const idPreloadManifest& manifest, const char* mapName ) = 0;
	virtual void			LoadLevelImages() = 0;

	virtual void			BeginAutomaticBackgroundSwaps( autoRenderIconType_t icon = AUTORENDER_DEFAULTICON ) = 0;
	virtual void			EndAutomaticBackgroundSwaps() = 0;
	virtual bool			AreAutomaticBackgroundSwapsRunning( autoRenderIconType_t* icon = NULL ) const = 0;

	// font support
	virtual class idFont* 	RegisterFont( const char* fontName ) = 0;
	virtual void			ResetFonts() = 0;

	virtual void			SetColor( const idVec4& rgba ) = 0;
	virtual void			SetColor4( float r, float g, float b, float a )
	{
		SetColor( idVec4( r, g, b, a ) );
	}

	virtual uint32			GetColor() = 0;

	virtual void			SetGLState( const uint64 glState ) = 0;

	virtual void			DrawFilled( const idVec4& color, float x, float y, float w, float h ) = 0;
	virtual void			DrawStretchPic( float x, float y, float w, float h, float s1, float t1, float s2, float t2, const idMaterial* material, float z = 0.0f ) = 0;
	void			DrawStretchPic( const idVec4& rect, const idVec4& st, const idMaterial* material, float z = 0.0f )
	{
		DrawStretchPic( rect.x, rect.y, rect.z, rect.w, st.x, st.y, st.z, st.w, material, z );
	}
	virtual void			DrawStretchPic( const idVec4& topLeft, const idVec4& topRight, const idVec4& bottomRight, const idVec4& bottomLeft, const idMaterial* material, float z = 0.0f ) = 0;
	virtual void			DrawStretchTri( const idVec2& p1, const idVec2& p2, const idVec2& p3, const idVec2& t1, const idVec2& t2, const idVec2& t3, const idMaterial* material ) = 0;
	virtual idDrawVert* 	AllocTris( int numVerts, const triIndex_t* indexes, int numIndexes, const idMaterial* material, const stereoDepthType_t stereoType = STEREO_DEPTH_TYPE_NONE ) = 0;

	virtual void			PrintMemInfo( MemInfo_t* mi ) = 0;

	virtual void			DrawSmallChar( int x, int y, int ch ) = 0;
	virtual void			DrawSmallStringExt( int x, int y, const char* string, const idVec4& setColor, bool forceColor ) = 0;
	virtual void			DrawBigChar( int x, int y, int ch ) = 0;
	virtual void			DrawBigStringExt( int x, int y, const char* string, const idVec4& setColor, bool forceColor ) = 0;

	virtual void			DrawCRTPostFX() = 0; // RB

	// Performs final closeout of any gui models being defined.
	//
	// Waits for the previous GPU rendering to complete and vsync.
	//
	// Returns the head of the linked command list that was just closed off.
	//
	// Returns timing information from the previous frame.
	//
	// After this is called, new command buffers can be built up in parallel
	// with the rendering of the closed off command buffers by RenderCommandBuffers()
	virtual const emptyCommand_t* 	SwapCommandBuffers( uint64* frontEndMicroSec, uint64* backEndMicroSec, uint64* shadowMicroSec, uint64* gpuMicroSec, backEndCounters_t* bc, performanceCounters_t* pc ) = 0;

	// SwapCommandBuffers operation can be split in two parts for non-smp rendering
	// where the GPU is idled intentionally for minimal latency.
	virtual void			SwapCommandBuffers_FinishRendering( uint64* frontEndMicroSec, uint64* backEndMicroSec, uint64* shadowMicroSec, uint64* gpuMicroSec, backEndCounters_t* bc, performanceCounters_t* pc ) = 0;
	virtual const emptyCommand_t* 	SwapCommandBuffers_FinishCommandBuffers() = 0;

	// issues GPU commands to render a built up list of command buffers returned
	// by SwapCommandBuffers().  No references should be made to the current frameData,
	// so new scenes and GUIs can be built up in parallel with the rendering.
	virtual void			RenderCommandBuffers( const emptyCommand_t* commandBuffers ) = 0;

	//puncho - E-R43-18 (2R R4.3 follow-up): true when the frame being built holds a 3D view that no back end has drawn yet
	// (the game thread's frame, before the main loop's swap); a draw out of the frame's order draws it first
	virtual bool			HasPendingView() const = 0;

	// aviDemo uses this.
	// Will automatically tile render large screen shots if necessary
	// If ref == NULL, common->UpdateScreen will be used
	// This will perform swapbuffers, so it is NOT an approppriate way to
	// generate image files that happen during gameplay, as for savegame
	// markers.  Use WriteRender() instead.
	virtual void			TakeScreenshot( int width, int height, const char* fileName, struct renderView_s* ref ) = 0;

	// RB
	virtual bool			IsTakingScreenshot() = 0;
	virtual byte*			CaptureRenderToBuffer( int width, int height, renderView_t* ref ) = 0;

	// the render output can be cropped down to a subset of the real screen, as
	// for save-game reviews and split-screen multiplayer.  Users of the renderer
	// will not know the actual pixel size of the area they are rendering to

	// the x,y,width,height values are in virtual SCREEN_WIDTH / SCREEN_HEIGHT coordinates

	// to render to a texture, first set the crop size with makePowerOfTwo = true,
	// then perform all desired rendering, then capture to an image
	// if the specified physical dimensions are larger than the current cropped region, they will be cut down to fit
	virtual void			CropRenderSize( int width, int height ) = 0;
	virtual void            CropRenderSize( int x, int y, int width, int height, bool topLeftAncor ) = 0;
	virtual void			CaptureRenderToImage( const char* imageName, bool clearColorAfterCopy = false ) = 0;
	virtual void			UnCrop() = 0;

	// the image has to be already loaded ( most straightforward way would be through a FindMaterial )
	// texture filter / mipmapping / repeat won't be modified by the upload
	// returns false if the image wasn't found
	virtual bool			UploadImage( const char* imageName, const byte* data, int width, int height ) = 0;

	// consoles switch stereo 3D eye views each 60 hz frame
	virtual int				GetFrameCount() const = 0;

	virtual void			OnFrame() = 0;
};

extern idRenderSystem* 			renderSystem;

//
// functions mainly intended for editor and dmap integration
//

// for use by dmap to do the carving-on-light-boundaries and for the editor for display
void R_LightProjectionMatrix( const idVec3& origin, const idPlane& rearPlane, idVec4 mat[4] );

// used by the view shot taker
void R_ScreenshotFilename( int& lastNumber, const char* base, idStr& fileName );

// ---- TRACK V ( V4 ): the froxel fog's media of a map from its worldspawn's keys; the game calls it at every spawn and
// restore of the worldspawn ( renderer/tr_frontend_volumetricfog.cpp ) ----
void R_VolumetricFogMapKeys( const idDict& worldspawnArgs );
// V7: which fog draws a fog light, and why, for the light editor's Fog tab ( R_VolumetricFogLightStatus, the light def of
// the last fog view's world by its handle; the editor words the answer )
enum fogLightStatus_t
{
	FOGLIGHT_STATUS_FROXEL,			// the froxel fog draws it
	FOGLIGHT_STATUS_UNKNOWN,		// no such light def in the last fog view's world
	FOGLIGHT_STATUS_NOT_FOGLIGHT,	// its material is not a fog light
	FOGLIGHT_STATUS_FOG_OFF,		// r_volumetricFog 0: the fog pass draws every fog light
	FOGLIGHT_STATUS_LIGHTS_OFF,		// the froxel fog takes no fog lights ( r_volumetricFogLights, its media or its translucent fog off, the furnace )
	FOGLIGHT_STATUS_NO_STAGE,		// its material has no stage
	FOGLIGHT_STATUS_SPECTRUM,		// its material is of another spectrum
	FOGLIGHT_STATUS_MATRIX,			// its material moves its texture
	FOGLIGHT_STATUS_PARALLEL,		// a parallel light
	FOGLIGHT_STATUS_NEVER,			// "volumetric" 2: the classic fog pass only
	FOGLIGHT_STATUS_STRENGTH,		// its stage's alpha is 0
	FOGLIGHT_STATUS_REACH,			// its volume reached past the fog's reach from the last fog view's eye
	FOGLIGHT_STATUS_NOT_IN_VIEW		// not asked in the last fog view
};
fogLightStatus_t R_VolumetricFogLightStatus( qhandle_t lightDefHandle );
// ---- END TRACK V ----

bool R_GetMaterialBounceAlbedo( const idMaterial* material, float timeSec, const float* globalParms, idVec3& outAlbedo, float& outMetallic, const float* entityParms = NULL );

// ---- WP-U0: zero-allocation skinning & instantiation telemetry hooks ----
enum skinInstKind_t
{
	SKIN_INST_MD5 = 0,
	SKIN_INST_GLTF = 1,
	SKIN_INST_CALLBACK = 2
};

int		R_SkinProfileFrontendMode();
void	R_SkinProfileBeginInstScope( uint64& outSavedChildTicks, uint64& outStartTicks );
uint64	R_SkinProfileEndInstScope( uint64 savedChildTicks, uint64 startTicks );
void	R_SkinProfileRecordInst( skinInstKind_t kind, uint64 verts, uint64 selfTicks );
void	R_SkinProfileRecordPoseViewEntities( uint64 count );
void	R_SkinProfileAuditEntityPose( const void* world, int uniqueId, const idRenderModel* hModel, const void* jointBytes, size_t jointByteLen, int frameCount );
void	R_SkinCensus_f( const idCmdArgs& args );

// Restores thread-local nested tick accounting on every exit path so nested instantiation never double-counts.
struct skinInstScope_t
{
	uint64	savedChildTicks;
	uint64	startTicks;
	bool	active;

	ID_INLINE explicit skinInstScope_t( bool enable ) : savedChildTicks( 0 ), startTicks( 0 ), active( enable )
	{
		if( unlikely( enable ) )
		{
			R_SkinProfileBeginInstScope( savedChildTicks, startTicks );
		}
	}

	ID_INLINE uint64 Finish()
	{
		if( !active )
		{
			return 0;
		}
		active = false;
		return R_SkinProfileEndInstScope( savedChildTicks, startTicks );
	}

	ID_INLINE ~skinInstScope_t()
	{
		if( unlikely( active ) )
		{
			R_SkinProfileEndInstScope( savedChildTicks, startTicks );
		}
	}
};
// ---- END WP-U0 ----

// ---- WP-RR8 (T1.12): always-armed hitch counter-delta autopsy counters ----
struct renderHitchCounters_t
{
	uint64	pipelineCompiles;
	uint64	pipelineCompileUs;
	uint64	imageLoadBytes;
	uint64	vmaAllocs;
	uint64	gpuTexAllocs;
};

struct renderHitchPhaseCounters_t
{
	uint64	swapAcquireUs;
	uint64	ssrRtUs;
	uint64	rbCmdsUs;
	uint64	presentUs;
	uint64	cinematicUs;
};

void	R_GetHitchCounters( renderHitchCounters_t& out );
void	R_GetHitchPhaseCounters( renderHitchPhaseCounters_t& out );
void	R_NoteSwapAcquireUs( uint64 us );
void	R_NoteSsrRtUs( uint64 us );
void	R_NoteRbCmdsUs( uint64 us );
void	R_NotePresentUs( uint64 us );
void	R_NoteCinematicUs( uint64 us );
void	R_NotePipelineCompile( uint64 compileUs );
void	R_SetPipelineWarmUpActive( bool active );
bool	R_IsPipelineWarmUpActive();
bool	R_PipelineWarmUpEnabled();
void	R_NoteVmaAlloc();
void	R_NoteGpuTexAlloc();
bool	R_IsTakingEnvprobe();
bool	R_IsBaking();
uint64	R_GetBakeCount();
// ---- END WP-RR8 ----

#endif /* !__RENDERER_H__ */
