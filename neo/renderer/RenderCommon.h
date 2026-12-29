/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012-2023 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel
Copyright (C) 2022 Stephen Pridham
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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __TR_LOCAL_H__
#define __TR_LOCAL_H__

#include "precompiled.h"

#include "GLState.h"
#include "ScreenRect.h"
#include "Image.h"
#include "Font.h"
#include "Framebuffer.h"

extern idCVar r_motionBlur;

// maximum texture units
const int MAX_PROG_TEXTURE_PARMS	= 20;

const int FALLOFF_TEXTURE_SIZE		= 64;

const float	DEFAULT_FOG_DISTANCE	= 500.0f;

// picky to get the bilerp correct at terminator
const int FOG_ENTER_SIZE			= 64;
const float FOG_ENTER				= ( FOG_ENTER_SIZE + 1.0f ) / ( FOG_ENTER_SIZE * 2 );


/*
==============================================================================

SURFACES

==============================================================================
*/

#include "ModelDecal.h"
#include "ModelOverlay.h"
#include "Interaction.h"

// RB begin
#define MOC_MULTITHREADED 0

#if MOC_MULTITHREADED
	class CullingThreadpool;
#endif
class MaskedOcclusionCulling;
// RB end

class idRenderWorldLocal;
struct viewEntity_t;
struct viewLight_t;
struct viewEnvprobe_t;

#include "LightLists.h"		// track F: lightListSurface_t, for drawSurf_t below ( the include near the end of this file stays; its guard makes it a no-op )

// drawSurf_t structures command the back end to render surfaces
// a given srfTriangles_t may be used with multiple viewEntity_t,
// as when viewed in a subview or multiple viewport render, or
// with multiple shaders when skinned, or, possibly with multiple
// lights, although currently each lighting interaction creates
// unique srfTriangles_t
// drawSurf_t are always allocated and freed every frame, they are never cached

enum
{
	SURF_FLAG_DECAL_PROJ		= BIT( 0 ),	// WP-DL1: static surface carries compile-time func_decal dual-layer projection
	SURF_FLAG_REFRACT_MIRROR	= BIT( 1 ),	// WP-J25 ( Wave 4C ): planar refract surface shares active hero mirror plane
	SURF_FLAG_PARTICLE_QUAD		= BIT( 2 ),	// Wave 4D ( AVBOIT ): particle quads ( Model_prt / SmokeParticles / R_ParticleDeform )
	SURF_FLAG_HAS_SPLATS		= BIT( 3 ),	// WP-RR11 (OA-06): surface world AABB intersects active world-splat tiles
	SURF_FLAG_SKIP_EMISSIVE_BAKE = BIT( 4 ),	// WP-EMISSIVE (P0-2): skip direct emissive stage in bakeLightGrids capture when covered by emissive proxy light
	SURF_FLAG_PROJECTILE		= BIT( 5 ),	// propagated from RE_FLAG_PROJECTILE for projectile visual emissive scaling
	SURF_FLAG_PRESKINNED		= BIT( 6 ),	// WP-SK2: surface vertex data comes from PreSkinManager unified 32-B pool
	SURF_FLAG_NO_PRESKIN		= BIT( 7 )	// WP-SK2 (G-3): exclude biased shadow-LOD drawSurfs from base lodSource preSkinEntityEntry_t
};

struct drawSurf_t
{
	const srfTriangles_t* 	frontEndGeo;		// don't use on the back end, it may be updated by the front end!
	int						numIndexes;
	// ---- WP-DL1 / WP-PPR0..2: packed into 4-byte alignment gap ( sizeof( drawSurf_t ) <= 128 preserved ) ----
	uint16					decalProjId;		// 0 = none, 1-based world decal projector surface ID
	byte					surfFlags;			// SURF_FLAG_*
	byte					pprPanelId;			// 0 = none, 1..8 = translucent PPR panel ID, 0xFF = curved opaque fallback to SSR
	// ---- END WP-DL1 / WP-PPR0..2 ----
	vertCacheHandle_t		indexCache;			// triIndex_t
	vertCacheHandle_t		ambientCache;		// idDrawVert
	vertCacheHandle_t		jointCache;			// idJointMat
	const viewEntity_t* 	space;
	const idMaterial* 		material;			// may be NULL for shadow volumes
	uint64					extraGLState;		// Extra GL state |'d with material->stage[].drawStateBits
	float					sort;				// material->sort, modified by gui / entity sort offsets
	// ---- TRACK T ( WP-T1 ) + WP-SFX1 ( SFX-D6 ) ----
	byte					softParticle;		// offset 68: 1 = particle quads ( Model_prt or deform particle ); sits in 4-byte padding after sort
	byte					particleStripFrames;// offset 69: WP-SFX1: 0 = none, 2..255 = legacy 1xN GPU strip
	// ---- END TRACK T / WP-SFX1 ----
	// ---- H6 ( Wave 4D ): GPU-authored VB/IB handle ( 0 = standard vertexCache; occupies bytes 70..71 before shaderRegisters ) ----
	uint16					gxBufferHandle;
	// ---- END H6 ----
	const float* 			shaderRegisters;	// evaluated and adjusted for referenceShaders
	drawSurf_t* 			nextOnLight;		// viewLight chains
	drawSurf_t** 			linkChain;			// defer linking to lights to a serial section to avoid a mutex
	idScreenRect			scissorRect;		// for scissor clipping, local inside renderView viewport
	const struct portalArea_s*	area;			// RB: if != NULL then the area provides valid lightgrid
	// ---- TRACK F: light-list fields ----
	lightListSurface_t*		lightList;			// F2: on a view surface that lists lights, its run of record lights and its path, in frame memory; NULL = nothing listed. On a lit surface NULL, or &lightListTwinMark in the difference view
	// ---- END TRACK F ----
};
// track F: R_FrameAlloc hands out whole cache lines of 128 bytes and clears them. The light list is a pointer because
// the struct itself ( 24 bytes ) took every surface, lit and shadow surfaces too, to two lines, with the lists off as well
compile_time_assert( sizeof( drawSurf_t ) <= 128 );

//puncho - sort index (2R R4.3): R_SortDrawSurfs packs one 64-bit key a surface: the sort value's bits, 16 bits of depth
// and, lowest, the surface's position in the view's list, counted from the list's end ( numDrawSurfs - 1 - i ). All
// 1 << DRAWSURF_SORT_INDEX_BITS positions are used, zero too; R_VerifyPrintSortKeys decodes the same way
const int DRAWSURF_SORT_INDEX_BITS = 18;
const int MAX_SORTED_DRAW_SURFS = 1 << DRAWSURF_SORT_INDEX_BITS;
const int DRAWSURF_SORT_INDEX_MASK = MAX_SORTED_DRAW_SURFS - 1;
const int DRAWSURF_SORT_VALUE_SHIFT = DRAWSURF_SORT_INDEX_BITS + 16;	// 34 (30b shifted non-negative IEEE-754 float sort | 16b dist | 18b index)
const int DRAWSURF_SORT_FLOAT_RSHIFT = 2;
compile_time_assert( DRAWSURF_SORT_VALUE_SHIFT + ( 32 - DRAWSURF_SORT_FLOAT_RSHIFT ) == 64 );

// areas have references to hold all the lights and entities in them
struct areaReference_t
{
	areaReference_t* 		areaNext;				// chain in the area
	areaReference_t* 		areaPrev;
	areaReference_t* 		ownerNext;				// chain on either the entityDef or lightDef

	idRenderEntityLocal* 	entity;					// only one of entity / light / envprobe will be non-NULL
	idRenderLightLocal* 	light;					// only one of entity / light / envprobe will be non-NULL
	RenderEnvprobeLocal*	envprobe;				// only one of entity / light / envprobe will be non-NULL

	struct portalArea_s*		area;				// so owners can find all the areas they are in
	int						packSlot;			// WP-AD2: slot in area->entityPack (-1 if not an entity ref or unlinked)
};
#if defined( __LP64__ ) || defined( _WIN64 )
compile_time_assert( sizeof( areaReference_t ) == 64 );
#endif


// idRenderLight should become the new public interface replacing the qhandle_t to light defs in the idRenderWorld interface
class idRenderLight
{
public:
	virtual					~idRenderLight() {}

	virtual void			FreeRenderLight() = 0;
	virtual void			UpdateRenderLight( const renderLight_t* re, bool forceUpdate = false ) = 0;
	virtual void			GetRenderLight( renderLight_t* re ) = 0;
	virtual void			ForceUpdate() = 0;
	virtual int				GetIndex() = 0;
};

// RB : RennderEnvprobe should become the new public interface replacing the qhandle_t to envprobe defs in the idRenderWorld interface
class RenderEnvprobe
{
public:
	virtual					~RenderEnvprobe() {}

	virtual void			FreeRenderEnvprobe() = 0;
	virtual void			UpdateRenderEnvprobe( const renderEnvironmentProbe_t* ep, bool forceUpdate = false ) = 0;
	virtual void			GetRenderEnvprobe( renderEnvironmentProbe_t* ep ) = 0;
	virtual void			ForceUpdate() = 0;
	virtual int				GetIndex() = 0;
};
// RB end

// idRenderEntity should become the new public interface replacing the qhandle_t to entity defs in the idRenderWorld interface
class idRenderEntity
{
public:
	virtual					~idRenderEntity() {}

	virtual void			FreeRenderEntity() = 0;
	virtual void			UpdateRenderEntity( const renderEntity_t* re, bool forceUpdate = false ) = 0;
	virtual void			GetRenderEntity( renderEntity_t* re ) = 0;
	virtual void			ForceUpdate() = 0;
	virtual int				GetIndex() = 0;

	// overlays are extra polygons that deform with animating models for blood and damage marks
	virtual void			ProjectOverlay( const idPlane localTextureAxis[2], const idMaterial* material ) = 0;
	virtual void			RemoveDecals() = 0;
};


class idRenderLightLocal : public idRenderLight
{
public:
	idRenderLightLocal();
	bool transitionInteractionPending = false;

	virtual void			FreeRenderLight();
	virtual void			UpdateRenderLight( const renderLight_t* re, bool forceUpdate = false );
	virtual void			GetRenderLight( renderLight_t* re );
	virtual void			ForceUpdate();
	virtual int				GetIndex();

	bool					LightCastsShadows() const
	{
		return parms.forceShadows || ( !parms.noShadows && lightShader->LightCastsShadows() );
	}

	renderLight_t			parms;					// specification

	int						lastShapeFrameNum;		// TRACK V ( V5 ): the frame the def was made or changed its shape ( not a colour-only update )
	bool					lightHasMoved;			// the light has changed its position since it was
	// first added, so the prelight model is not valid
	bool					isPrimarySun;			// X0: this parallel light is the map's sun ( D42, D73 )
	idRenderWorldLocal* 	world;
	int						index;					// in world lightdefs
	int						uniqueId;				// X0: world-monotonic id assigned at the new in RenderWorld.cpp; 0 = never assigned ( D44 )

	int						areaNum;				// if not -1, we may be able to cull all the light's
	// interactions if !viewDef->connectedAreas[areaNum]

	int						lastModifiedFrameNum;	// to determine if it is constantly changing,
	// and should go in the dynamic frame memory, or kept
	// in the cached memory

	// derived information
	idPlane					lightProject[4];		// old style light projection where Z and W are flipped and projected lights lightProject[3] is divided by ( zNear + zFar )
	idRenderMatrix			baseLightProject;		// global xyz1 to projected light strq
	idRenderMatrix			inverseBaseLightProject;// transforms the zero-to-one cube to exactly cover the light in world space

	const idMaterial* 		lightShader;			// guaranteed to be valid, even if parms.shader isn't
	idImage* 				falloffImage;

	idVec3					globalLightOrigin;		// accounting for lightCenter and parallel
	idBounds				globalLightBounds;

	int						viewCount;				// if == tr.viewCount, the light is on the viewDef->viewLights list
	viewLight_t* 			viewLight;
	int						cullCountView;			// tr.viewCount of the view that last counted its distance cull

	areaReference_t* 		references;				// each area the light is present in will have a lightRef
	idInteraction* 			firstInteraction;		// doubly linked list
	idInteraction* 			lastInteraction;

	struct doublePortal_s* 	foggedPortals;

	//puncho start - last, behind every field R_AddSingleLight reads for every light ( RV2-EP-02 ): only
	// an emitter spot reads it
	idRenderMatrix			emitterShadowProject;	// an emitter spot's shadow projection, apex on the bulb; valid for an emitter spot only, zero until one derives
	//puncho end
};


// RB begin
class RenderEnvprobeLocal : public RenderEnvprobe
{
public:
	RenderEnvprobeLocal();

	virtual void			FreeRenderEnvprobe() override;
	virtual void			UpdateRenderEnvprobe( const renderEnvironmentProbe_t* ep, bool forceUpdate = false ) override;
	virtual void			GetRenderEnvprobe( renderEnvironmentProbe_t* ep ) override;
	virtual void			ForceUpdate() override;
	virtual int				GetIndex() override;

	renderEnvironmentProbe_t	parms;					// specification

	bool						envprobeHasMoved;		// the light has changed its position since it was
	// first added, so the prelight model is not valid
	idRenderWorldLocal* 		world;
	int							index;					// in world envprobeDefs

	int							areaNum;				// if not -1, we may be able to cull all the envprobe's
	// interactions if !viewDef->connectedAreas[areaNum]

	int							lastModifiedFrameNum;	// to determine if it is constantly changing,
	// and should go in the dynamic frame memory, or kept
	// in the cached memory

	// derived information
	idRenderMatrix				inverseBaseProbeProject;// transforms the zero-to-one cube to exactly cover the light in world space

	idBounds					globalProbeBounds;

	areaReference_t* 			references;				// each area the light is present in will have a lightRef

	idImage* 					irradianceImage;		// cubemap image used for diffuse IBL by backend
	idImage* 					radianceImage;			// cubemap image used for specular IBL by backend
	idImage*					depthImage;				// secondary cubemap per-probe distance for space aware AO 

	idVec3						shIrradiance[9];		// L2 SH irradiance; zero until baked/loaded
	

	// temporary helpers
	int							viewCount;				// if == tr.viewCount, the envprobe is on the viewDef->viewEnvprobes list
	viewEnvprobe_t* 			viewEnvprobe;
};
// RB end

class idRenderEntityLocal : public idRenderEntity
{
public:
	idRenderEntityLocal();
	virtual ~idRenderEntityLocal();
	bool transitionInteractionMember = false;

	virtual void			FreeRenderEntity();
	virtual void			UpdateRenderEntity( const renderEntity_t* re, bool forceUpdate = false );
	virtual void			GetRenderEntity( renderEntity_t* re );
	virtual void			ForceUpdate();
	virtual int				GetIndex();

	// overlays are extra polygons that deform with animating models for blood and damage marks
	virtual void			ProjectOverlay( const idPlane localTextureAxis[2], const idMaterial* material );
	virtual void			RemoveDecals();

	bool					IsDirectlyVisible() const;
	renderEntity_t			parms;

	float					modelMatrix[16];		// this is just a rearrangement of parms.axis and parms.origin
	idRenderMatrix			modelRenderMatrix;
	idRenderMatrix			inverseBaseModelProject;// transforms the unit cube to exactly cover the model in world space

	idRenderWorldLocal* 	world;
	int						index;					// in world entityDefs

	int						lastModifiedFrameNum;	// to determine if it is constantly changing,
	// and should go in the dynamic frame memory, or kept
	// in the cached memory

	idRenderModel* 			dynamicModel;			// if parms.model->IsDynamicModel(), this is the generated data
	int						dynamicModelFrameCount;	// continuously animating dynamic models will recreate
	// dynamicModel if this doesn't == tr.viewCount
	int						dynamicModelGameTime = -1;	// game time when dynamicModel was built (-1 = unset; dedicated server fallback when tr.frameCount == 0)
	idRenderModel* 			cachedDynamicModel;
	bool					dynamicModelGpuSkinned;	// r_useGPUSkinning when dynamicModel was built: its vertices are the bind pose
	// for the shader or the pose skinned on the CPU, and every reader asks the cvar how to draw them
	idRenderModel*			lodDynamicModel[3];				// a snapshot per sibling level ( idRenderModel::Lod 1-3 )
	int						lodDynamicModelFrameCount[3];	// tr.frameCount of each, like dynamicModelFrameCount
	uint64					lodDynamicModelPoseVersion[3] = { 0, 0, 0 }; // WP-F1: poseVersion each lodDynamicModel slot was built for
	int						lodLevel;
	int						lodSwitchFrame;

	// WP-F1 / WP-AD2 B2.3: monotonic pose version caching, callback tracking, and shared-rig cache state
	uint64					lastBuiltPoseVersion = 0;
	uint64					lastCallbackPoseVersion = 0;
	int						callbackFrameCount = 0;
	int						callbackViewCount = 0;
	int						callbackGameTime = -1;
	int						prepareTraceFrameCount = 0;
	int						prepareTraceGameTime = -1;
	bool					sharedJointsValid = false;
	uint64					sharedJointsPoseVersion = 0;

	// the local bounds used to place entityRefs, either from parms for dynamic entities, or a model bounds
	idBounds				localReferenceBounds;

	// axis aligned bounding box in world space, derived from refernceBounds and
	// modelMatrix in R_CreateEntityRefs()
	idBounds				globalReferenceBounds;

	// a viewEntity_t is created whenever a idRenderEntityLocal is considered for inclusion
	// in a given view, even if it turns out to not be visible
	int						viewCount;				// if tr.viewCount == viewCount, viewEntity is valid,
	// but the entity may still be off screen
	viewEntity_t* 			viewEntity;				// in frame temporary memory
	int						cullCountView;			// tr.viewCount of the view that last counted its distance cull
	int						uniqueId;				// X0: world-monotonic id assigned at the new in RenderWorld.cpp; 0 = never assigned ( D44 )

	idRenderModelDecal* 	decals;					// decals that have been projected on this model
	idRenderModelOverlay* 	overlays;				// blood overlays on animated models

	areaReference_t* 		entityRefs;				// chain of all references
	idInteraction* 			firstInteraction;		// doubly linked list
	idInteraction* 			lastInteraction;
	entitySurfLights_t* 	surfLights;				// track F ( F7 ): each surface's lights, while any has one ( Interaction.cpp )

	// Track A.5: previous main-view rigid model transform tracking (in absolute world coords, like entityDef->modelMatrix)
	float					prevModelMatrix[16] = {};
	float					stagedModelMatrix[16] = {};
	int						prevModelFrame = -1;
	int						stagedModelFrame = -1;
	bool					hasPrevModelMatrix = false;
	bool					hasStagedModelMatrix = false;

	// Track A.5 (Phase 2): on-demand heap joint history for skinned MD5/glTF motion vectors
	idJointMat*				prevJoints = NULL;
	idJointMat*				stagedJoints = NULL;
	int						prevJointCap = 0;
	int						stagedJointCap = 0;
	int						prevJointCount = 0;
	int						stagedJointCount = 0;
	int						prevJointFrame = -1;
	int						stagedJointFrame = -1;
	uint64					stagedJointsPoseVersion = 0;	// WP-F1: poseVersion held by stagedJoints (skips memcpy/memcmp when unchanged)
	uint64					prevJointsPoseVersion = 0;
	const idRenderModel*	stagedJointsModel = NULL;

	void					FreeJointHistory();

	uint32					pbrStatusPacked = 0u;	// WP-RR1 (T1.8 / RR-D6): packed R8G8B8A8_UNORM (wetness, blood, char, frost); ephemeral, 0 B renderEntity_t growth
	bool					needsPortalSky;
	uint16					woundSlot = 0u;			// WP-RR10 (RR-D6): 1-based sparse slot into idRenderWorldLocal::entityWounds (0 = unwounded; fits in tail padding)
	float					appliedWindPad = 0.0f;	// WP-RR9 (A-P2-17): nominal wind sway pad baked into localReferenceBounds in R_CreateEntityRefs
};

struct shadowOnlyEntity_t
{
	shadowOnlyEntity_t* 	next;
	idRenderEntityLocal*		edef;
};

//puncho start
// An emitter's part of a view light ( G0 section 7, "The view light keeps its size" ). Allocated in
// frame memory by R_AddSingleLight for an emitter only, so a texture light pays nothing for it;
// filled there once per view, so the backend binds it without recomputing anything per stage.
struct viewEmitter_t
{
	idRenderMatrix			shadowProject;				// a spot's shadow projection, apex on the bulb, relative like
														// baseLightProject; zero for an omni or a sun
	idVec4					parms[3];					// RENDERPARM_USER0..2 of the interaction shaders, G0 section 8,
														// r_showEmitters and r_emitterEarlyOut included
	int						shape;						// emitterShape_t
	int						falloff;					// emitterFalloff_t, for the profile tags and the render log
	int						pattern;					// emitterPattern_t, likewise
};
//puncho end

// viewLights are allocated on the frame temporary stack memory
// a viewLight contains everything that the back end needs out of an idRenderLightLocal,
// which the front end may be modifying simultaniously if running in SMP mode.
// a viewLight may exist even without any surfaces, and may be relevent for fogging,
// but should never exist if its volume does not intersect the view frustum
struct viewLight_t
{
	viewLight_t* 			next;

	// back end should NOT reference the lightDef, because it can change when running SMP
	idRenderLightLocal* 	lightDef;

	// for scissor clipping, local inside renderView viewport
	// scissorRect.Empty() is true if the viewEntity_t was never actually
	// seen through any portals
	idScreenRect			scissorRect;

	//puncho start - removeFromList moved beside pointLight and parallel, into their padding, so that
	// this pointer takes the eight bytes it left and viewLight_t keeps the size it had before emitters
	int						lightRefsWalked;
	int						cullShadowSkips;
	int					gatherMismatch;
	float					cullFade;
	int					mocSpotTests;
	int					mocSpotCulls;
	int					mocIndexes;
	int					mocVerts;
	int					mocTests;
	int					mocCulled;

	// NULL unless the light is an emitter; frame memory like the view light. The backend reads an
	// emitter only through it ( G0 section 7, "The view light keeps its size" )
	viewEmitter_t* 			emitter;
	//puncho end

	// R_AddSingleLight builds this list of entities that need to be added
	// to the viewEntities list because they potentially cast shadows into
	// the view, even though the aren't directly visible
	shadowOnlyEntity_t* 	shadowOnlyViewEntities;

	enum interactionState_t
	{
		INTERACTION_UNCHECKED,
		INTERACTION_NO,
		INTERACTION_YES
	};
	byte* 					entityInteractionState;		// [numEntities]

	// the positional fields ( globalLightOrigin, lightProject, fogPlane, baseLightProject,
	// shadowV / shadowP, inverseBaseLightProject ) are relative to the view's renderOrigin:
	// R_AddSingleLight copies them from the absolute light def and translates them once
	// ( R_TranslateViewLight ), and the backend builds shadowV / shadowP from them. Pair them
	// only with relative data ( worldSpace, modelMatrixRel ), never with the light def's.
	// lightCenter is an offset from the light origin and is not translated
	idVec3					globalLightOrigin;			// light origin used by backend ( relative )
	idPlane					lightProject[4];			// light project used by backend ( relative )
	idPlane					fogPlane;					// fog plane for backend fog volume rendering ( relative )
	// RB: added for shadow mapping
	idRenderMatrix			baseLightProject;			// relative xyz1 to projected light strq
	bool					pointLight;					// otherwise a projection light (should probably invert the sense of this, because points are way more common)
	bool					parallel;					// lightCenter gives the direction to the light at infinity
	//puncho start - moved here from after scissorRect, into the padding after parallel
	// R_AddSingleLight() determined that the light isn't actually needed
	bool					removeFromList;
	// E-R4-3 (L-D1): the definition's per-view light flags, copied on the front end so the back end never reads lightDef,
	// which a game tic may free while this frame waits for the back end. Packed in the same 1-byte slot (sizeof == 1264)
	static const byte		VLSF_NO_SPECULAR			= BIT( 0 );
	static const byte		VLSF_BOUNCE_NOSPEC			= BIT( 1 );
	static const byte		VLSF_NOSPEC_MASK			= VLSF_NO_SPECULAR | VLSF_BOUNCE_NOSPEC;
	static const byte		VLSF_FAST_PCF				= BIT( 2 );
	static const byte		VLSF_MEDIA_SHADOWS			= BIT( 3 );
	static const byte		VLSF_LIGHTFROXEL_ELIGIBLE	= BIT( 4 );
	byte					noSpecular;
	//puncho end
	idVec3					lightCenter;				// offset the lighting direction for shading and
	int						shadowLOD;					// level of detail for shadowmap selection
	float					shadowFadeOut;				// blending from last shadow LOD to invisible
	idRenderMatrix			shadowV[6];					// shadow depth view matrix for lighting pass ( from relative coords )
	idRenderMatrix			shadowP[6];					// shadow depth projection matrix for lighting pass ( shadowP x shadowV takes relative coords )
	idVec2i					imageSize;
	idVec2i					imageAtlasOffset[6];
	// RB end
	idRenderMatrix			inverseBaseLightProject;	// the matrix for deforming the 'zeroOneCubeModel' to exactly cover the light volume in world space ( relative )
	// ---- TRACK J ( WP-J10 ): in the 4-byte hole before the pointers ( the struct keeps its 1264 bytes ) ----
	float					lampRadius;					// the lamp the shaders take ( R_AddSingleLight: renderLight_t::lampRadius, or on a parallel light sin of sun_angle / 2; 0 under r_lightKeys 0, on ambient, fog and blend lights and on a nospecular light )
	// ---- END TRACK J ----
	const idMaterial* 		lightShader;				// light shader used by backend
	const float*				shaderRegisters;			// shader registers used by backend
	idImage* 				falloffImage;				// falloff image used by backend

	drawSurf_t* 			globalShadows;				// shadow everything
	drawSurf_t* 			localInteractions;			// don't get local shadows
	drawSurf_t* 			localShadows;				// don't shadow local surfaces
	drawSurf_t* 			globalInteractions;			// get shadows from everything
	drawSurf_t* 			translucentInteractions;	// translucent interactions don't get shadows

	bool					ImageAtlasPlaced() const
	{
		return ( imageSize.x != -1 ) && ( imageSize.y != -1 );
	}
	static const int		SHADOW_ATLAS_DIRECT_CACHE_FLAG = ( 1 << 30 );
	bool					IsSidePlaced( int s ) const
	{
		return ( imageAtlasOffset[s].x != -1 ) && ( imageAtlasOffset[s].y != -1 );
	}
	bool					IsSideDirectCache( int s ) const
	{
		return ( imageAtlasOffset[s].x >= SHADOW_ATLAS_DIRECT_CACHE_FLAG ) && ( imageAtlasOffset[s].y >= 0 );
	}
	idVec2i					SideAtlasOrigin( int s ) const
	{
		return idVec2i( IsSideDirectCache( s ) ? ( imageAtlasOffset[s].x - SHADOW_ATLAS_DIRECT_CACHE_FLAG ) : imageAtlasOffset[s].x,
						imageAtlasOffset[s].y );
	}
	void					SetSideDirectCache( int s, int cacheX, int cacheY )
	{
		imageAtlasOffset[s].x = cacheX + SHADOW_ATLAS_DIRECT_CACHE_FLAG;
		imageAtlasOffset[s].y = cacheY;
	}

	//puncho - reconcile: emitter in place of the math light; retain every X0/track S field.
	// ---- X0: viewLight_t fields (renderer upgrade seams) ----
	int			numListedSurfs;		// F: surfaces that list this light ( C3 ); 0 until F1
	int			recordNumber;		// F: index of this light's record, -1 = none
	int			shadowOp;			// S: the decide pass's order for this light's shadow units ( D36 ); 0 = none
	bool		fogRelevant;		// F/V: set by R_NumberRecordLights only while r_volumetricFog is on
	bool		isPrimarySun;		// copied from idRenderLightLocal::isPrimarySun ( D73 )
	// ---- END X0 ----
	// ---- TRACK J ( WP-J10 ): in the 2-byte hole after the bools ( the struct keeps its 1264 bytes ) ----
	uint16		shadowStepCode;		// the shadow filter's step as a share of today's r_shadowMapJitterScale texels, x 65535 ( 65535 = 1 = today; 0.4 to 1 ): ShadowStepScale(); a softness above 1 is in shadowLOD, pushed to a smaller map
	float		ShadowStepScale() const
	{
		return float( shadowStepCode ) / 65535.0f;		// a division, so that 65535 gives exactly 1 ( today's step, bit for bit )
	}
	void		SetShadowStepScale( const float scale )
	{
		shadowStepCode = ( uint16 )idMath::ClampInt( 0, 65535, idMath::Ftoi( scale * 65535.0f + 0.5f ) );
	}
	// ---- END TRACK J ----
	// ---- TRACK S: shadow cache fields ( S2, S3 ) ----
	const byte* 	shadowCasterBits;		// S2: one byte ( SCB_* ) per surface of globalShadows, in chain order; NULL = every surface reaches every side
	int				numShadowCasterBits;	// the length of that chain when the decide pass walked it
	bool			shadowFullGather;		// S2c: set by R_AddSingleLight: the chain holds every cacheable caster of the light's volume, whatever the camera sees
	byte			shadowActiveSides;		// S2c: one bit per side that an ACTIVE caster of a cached light reaches; the backend draws no active pass into the others
	// ---- END TRACK S ----
	// ---- TRACK J ( WP-J10 ): in the struct's 2-byte tail padding, after a pointer, an int and two bytes on every ABI ( it keeps its 1264 bytes ) ----
	byte			shadowSoftHalvings;		// the halvings the softness drew the map below its picked size ( 0 = today ); the light's receiver bias grows with them ( R_SoftShadowBiasScale on a sun, R_SoftShadowDepthShift elsewhere )
	// ---- END TRACK J ----
	byte			shadowAllocatedSides;	// S2: cube faces of an uncached omni light selected for atlas placement ( 0x3F = all )
};

//puncho start - reconcile: 1264 bytes with X0/track S, still ten 128-byte frame units ( 1280 );
// every view light of every view pays for any growth ( review finding RV-C-EP-01 )
#if defined( _WIN64 )
	static_assert( sizeof( viewLight_t ) == 1264, "viewLight_t must keep its size: put an emitter's data in viewEmitter_t" );
#endif
//puncho end

// ---- TRACK J ( WP-J10 ): the receiver bias of a light whose softness drew its map `halvings` times smaller. The 16 filter taps then
// reach as many times farther over the receiver in world units, where a curved one ( a sphere ) bends away from the plane the bias
// covers and bands itself ( rings under a softened sun; stepped stripes on a sphere close to a softened local light, the owner's
// screenshots 2026-12-01 ). No halving changes nothing, bit for bit.
// A sun ( orthographic cascades: depth is linear in distance ): its receiver depth scale ( r_shadowMapSunDepthBiasScale ) has its
// 1 - scale grown r_shadowSoftnessSunBias times a halving. ----
extern idCVar r_shadowSoftnessSunBias;
ID_INLINE float R_SoftShadowBiasScale( const float scale, const int halvings )
{
	if( halvings <= 0 )
	{
		return scale;
	}
	const float grow = idMath::ClampFloat( 1.0f, 8.0f, r_shadowSoftnessSunBias.GetFloat() );
	return 1.0f - ( 1.0f - scale ) * idMath::Pow( grow, float( halvings ) );
}
// ---- A point or spot light ( perspective maps: depth is A - B / d, d the distance along the map's axis ): a scale on the depth would
// shift the receiver by a distance growing with d squared ( 129 units at d 512, Neon's review of the first form ). Instead the depth
// row is rewritten so the receiver is tested at d / ( 1 + k ): row2' = ( 1 + k ) row2 - k A row3, with A = row2.xyz . row3.xyz /
// | row3.xyz |^2 ( row2.xyz is A row3.xyz for any affine model matrix folded in ), a shift of k d / ( 1 + k ), so a constant number of
// the map's texels at every distance. k = r_shadowSoftnessLocalBias times ( 2^halvings - 1 ), the growth of the taps' reach in texels
// of the picked map. Applied to the forward rows ( R_BuildShadowRows ) and the legacy matrices alike; a row without a perspective w
// ( none here ) is left ----
extern idCVar r_shadowSoftnessLocalBias;
extern idCVar r_shadowBaseLocalBias;
extern idCVar r_shadowCascadeBlend;
extern idCVar r_shadowPcfEarlyOut;
extern idCVar r_shadowLodTapScale;
extern idCVar r_shadowReceiverPlaneBias;
extern idCVar r_shadowMapRegularDepthBiasScale;
extern idCVar r_shadowMapFrustumFOV;

// WP-RR3 (R-09): when r_shadowBaseLocalBias > 0, perspective local lights take their exact texel/FOV-scaled depth shift
// in row2 and multiply receiver depth by 1.0 (zero O(d^2) peter-panning); at 0, falls back to legacy multiplicative scale.
ID_INLINE float R_LocalShadowBiasScale()
{
	return ( r_shadowBaseLocalBias.GetFloat() > 0.0f ) ? 1.0f : r_shadowMapRegularDepthBiasScale.GetFloat();
}

// WP-RR3 (R-09): backend-safe tan(halfFov) from a spotlight's [0,1] UV-space shadowP matrix (zero lightDef read, preserves sizeof(viewLight_t) == 1264).
ID_INLINE float R_SpotShadowTanHalfFov( const idRenderMatrix& shadowP )
{
	const idVec3 r0( shadowP[0][0], shadowP[0][1], shadowP[0][2] );
	const idVec3 r1( shadowP[1][0], shadowP[1][1], shadowP[1][2] );
	const idVec3 r3( shadowP[3][0], shadowP[3][1], shadowP[3][2] );
	const float w2 = r3.LengthSqr();
	if( !( w2 > 1e-12f ) )
	{
		return 1.0f;
	}
	const float invW2 = 1.0f / w2;
	const idVec3 r0Perp = r0 - r3 * ( ( r0 * r3 ) * invW2 );
	const idVec3 r1Perp = r1 - r3 * ( ( r1 * r3 ) * invW2 );
	const float r0Len = r0Perp.Length();
	const float r1Len = r1Perp.Length();
	const float wLen = idMath::Sqrt( w2 );
	const float tanH = ( r0Len > 1e-6f ) ? ( 0.5f * wLen / r0Len ) : 1.0f;
	const float tanV = ( r1Len > 1e-6f ) ? ( 0.5f * wLen / r1Len ) : 1.0f;
	return idMath::ClampFloat( 0.05f, 4.0f, Max( tanH, tanV ) );
}

ID_INLINE float R_LocalShadowDepthShiftK( const int drawnRes, const float tanHalfFov, const int halvings )
{
	const float baseTexels = idMath::ClampFloat( 0.0f, 8.0f, r_shadowBaseLocalBias.GetFloat() );
	// drawnRes already reflects shadowSoftHalvings; do NOT double-count halvings in baseK.
	const float baseK = ( baseTexels > 0.0f && drawnRes > 0 ) ? ( baseTexels * ( 2.0f * tanHalfFov ) / float( drawnRes ) ) : 0.0f;
	const float softK = ( halvings > 0 ) ? ( idMath::ClampFloat( 0.0f, 1.0f, r_shadowSoftnessLocalBias.GetFloat() ) * float( ( 1 << halvings ) - 1 ) ) : 0.0f;
	return idMath::ClampFloat( 0.0f, 0.25f, baseK + softK );
}

ID_INLINE void R_LocalShadowDepthShift( float* row2, const float* row3, const int drawnRes, const float tanHalfFov, const int halvings )
{
	const float k = R_LocalShadowDepthShiftK( drawnRes, tanHalfFov, halvings );
	const float w2 = row3[0] * row3[0] + row3[1] * row3[1] + row3[2] * row3[2];
	if( k <= 0.0f || !( w2 > 0.0f ) )
	{
		return;
	}
	const float A = ( row2[0] * row3[0] + row2[1] * row3[1] + row2[2] * row3[2] ) / w2;
	for( int i = 0; i < 4; i++ )
	{
		row2[i] = ( 1.0f + k ) * row2[i] - k * A * row3[i];
	}
}

ID_INLINE float R_LocalShadowInvDepthShift( const int drawnRes, const float tanHalfFov, const int halvings )
{
	const float k = R_LocalShadowDepthShiftK( drawnRes, tanHalfFov, halvings );
	return ( k > 0.0f ) ? ( 1.0f / ( 1.0f + k ) ) : 1.0f;
}
// ---- END TRACK J ----

/*
====================
R_ViewLightHasShadowMap

True if this view light has a shadow map to sample. The body now lives in
ShadowCache.h ( track S's file, included at the end of this header ) so track S can change it
without touching RenderCommon.h ( C3 ).
====================
*/
bool R_ViewLightHasShadowMap( const viewLight_t* vLight );

ID_INLINE bool R_ViewLightIsLit( const viewLight_t* vLight )
{
	return vLight->localInteractions != NULL || vLight->globalInteractions != NULL || vLight->translucentInteractions != NULL
		   || vLight->numListedSurfs > 0 || vLight->fogRelevant;
}

// a viewEntity is created whenever a idRenderEntityLocal is considered for inclusion
// in the current view, but it may still turn out to be culled.
// viewEntity are allocated on the frame temporary stack memory
// a viewEntity contains everything that the back end needs out of a idRenderEntityLocal,
// which the front end may be modifying simultaneously if running in SMP mode.
// A single entityDef can generate multiple viewEntity_t in a single frame, as when seen in a mirror
struct viewEntity_t
{
	viewEntity_t* 			next;

	// back end should NOT reference the entityDef, because it can change when running SMP
	idRenderEntityLocal*		entityDef;

	// for scissor clipping, local inside renderView viewport
	// scissorRect.Empty() is true if the viewEntity_t was never actually
	// seen through any portals, but was created for shadow casting.
	// a viewEntity can have a non-empty scissorRect, meaning that an area
	// that it is in is visible, and still not be visible.
	idScreenRect			scissorRect;

	bool					isGuiSurface;			// force two sided and vertex colors regardless of material setting

	bool					skipMotionBlur;

	renderBloomStyle_t		bloomStyle;				// WP-J27: the entity's own bloom, copied from its parms ( the stage loop reads it, not the entityDef )
	bool					noGlow;					// WP-J21: renderEntity_t::noGlow, copied the same way ( review R2-N4 )

	bool					weaponDepthHack;
	bool					noShadow;				// WP-SSS0 ( Wave 4B ): renderEntity_t::noShadow, copied in R_AddSingleModel
	//puncho - E-R4-3 (L-D1): the definition's xrayIndex (0 to 2), copied at the top of R_AddSingleModel (it was copied in the
	// serial portal walk, one more cache line of every definition there): the back end must not read entityDef, which a game
	// tic may free while this frame waits for the back end. In the padding after the bools
	byte					xrayIndex;
	bool					isBeamOrMd3;			// WP-E1 (Wave 2C): legacy beam/MD3 entities reuse parms 8..11; ignore parm10 bake boost
	bool					hasWorldSplats;			// WP-RR11: entity overlaps a splatted portal area (packs with isBeamOrMd3 + woundSlot -> 0 B growth)
	uint16					woundSlot;				// WP-RR10 (RR-D6): copied from entityDef->woundSlot in R_AddSingleModel (0 = unwounded; packs in 4B word before modelDepthHack)
	float					modelDepthHack;
	uint32					pbrStatusPacked;		// WP-RR1 (T1.8 / RR-D6): copied from entityDef->pbrStatusPacked in R_AddSingleModel

	// two frames ( viewDef_t::renderOrigin ): the backend reads only the relative one
	float					modelMatrixAbs[16];		// local coords to absolute map coords, the def's matrix; frontend only
	float					modelMatrixRel[16];		// local coords to coords relative to viewDef->renderOrigin
	float					modelViewMatrix[16];	// local coords to eye coords ( modelMatrixRel x the relative view )

	idVec3					localViewOrigin;		// the eye in local coords, from modelMatrixRel and the relative eye

	idRenderMatrix			mvp;
	idRenderMatrix			unjitteredMVP;			// no TAA subpixel jittering
	float					prevModelMatrix[16];	// Track A.5: previous frame's absolute modelMatrix for rigid per-object MVs
	bool					hasPrevModelMatrix;
	bool					rigidMotionChanged;
	bool					isStaticWorldModel;		// R1-F1: packs into 6-byte padding before prevJointCache (0 B growth)
	vertCacheHandle_t		prevJointCache;			// Track A.5 (Phase 2): previous frame's joint matrices handle
	bool					skinMotionChanged;

	// parallelAddModels will build a chain of surfaces here that will need to
	// be linked to the lights or added to the drawsurf list in a serial code section
	drawSurf_t* 			drawSurfs;
	int					contactedCapHits;
	int					lodLevel;
	int					lodTrisSaved;
	int					lodSwitches;
	int					lodThrash;
	int					lodCacheBuilds;
	int					mocIndexes;
	int					mocVerts;
	int					mocTests;
	int					mocCulled;
	int					surfLightPairs;			// track F ( F7a ): pairs this entity's light loops visited, summed after the jobs

	//puncho - model-job output only; pairs and total are derived at the serial merge.
	int					shadowSideHist[6];

	// WP-AD2: pre-collected contacted lights slice for this viewEntity (frame memory, viewLights order)
	viewLight_t**		preContactedLights;
	int					numPreContactedLights;

	// WP-SK2: unified compute pre-skinning keying & per-view pool lookup
	uint64				preSkinEntityKey;		// deterministic entity/model/geomGen key (0 = ineligible)
	uint64				preSkinPoseVersion;		// WP-F1 poseVersion snapshot copied in frontend (SMP-safe)
	uint32				preSkinModelId;			// model identity hash for (entity, model, geomGen) keying
	uint32				preSkinGeomGen;			// dynamic/LOD generation counter
	mutable int32		preSkinEntryIdx;		// stamped by PreSkinManager::PreSkinView() (-1 = VS skinning fallback)
};

// RB: viewEnvprobes are allocated on the frame temporary stack memory
// a viewEnvprobe contains everything that the back end needs out of an RenderEnvprobeLocal,
// which the front end may be modifying simultaniously if running in SMP mode.

// this structure will be especially helpful when we switch RBDOOM-3-BFG to forward cluster shading
// because then we can evaluate all viewEnvprobes properly in each pixel shader along with all other lighting information
struct viewEnvprobe_t
{
	viewEnvprobe_t* 		next;

	// back end should NOT reference the lightDef, because it can change when running SMP
	RenderEnvprobeLocal* 	envprobeDef;

	// for scissor clipping, local inside renderView viewport
	// scissorRect.Empty() is true if the viewEntity_t was never actually
	// seen through any portals
	idScreenRect			scissorRect;

	// R_AddSingleEnvprobe() determined that the light isn't actually needed
	bool					removeFromList;

	idVec3					originRel;					// envprobe origin used by backend, relative to the view's renderOrigin
	idBounds				globalProbeBounds;			// absolute; unread

	idRenderMatrix			inverseBaseProbeProject;	// absolute; unread ( the only reader is #if 0 ): the matrix for deforming the 'zeroOneCubeModel' to exactly cover the light volume in world space
	idImage* 				irradianceImage;			// cubemap image used for diffuse IBL by backend
	idImage* 				radianceImage;				// cubemap image used for specular IBL by backend
};

struct calcEnvprobeParms_t
{
	// input
	byte*							radiance[6];			// HDR RGB16F standard OpenGL cubemap sides
	int								freeRadiance;
	int								samples;

	int								outWidth;
	int								outHeight;

	bool							printProgress;
	int								printWidth;
	int								printHeight;

	idStr							filename;

	// output
	halfFloat_t*					outBuffer;				// HDR RGB16F packed octahedron atlas
	int								time;					// execution time in milliseconds
	halfFloat_t*					outFaces[6][16];

	int								probeIndex;				// for SH copy-back (irradiance job)
	idVec3							shIrradiance[9];		// out: L2 SH coefficients (irradiance job only)

	// ---- TRACK J ( WP-J34 ) ----
	int								ownsFaces;				// 1: this job frees radiance[] ( before: the radiance job, its irradiance twin sharing them )
	int								gpuBlurred;				// 1: outFaces came from the GPU blur; no CalculateRadianceJob runs
	halfFloat_t*					gpuLevels;				// compareBlur: the GPU's levels ( every level's six faces in order, 3 halves a texel )
	float*							gpuSums;				// compareBlur: the GPU's floats before the store, the same layout
	float*							cpuSums;				// compareBlur: CalculateRadianceJob's floats before the store
	// ---- END TRACK J ----

	//puncho start - concurrency TB1a/TB1b: the bake's tables, read-only in the job; NULL runs today's conversions
	const float*					halfToFloat;			// bakeContext_t::halfToFloat
	const idVec3*					ggxH;					// radiance job: bakeContext_t::ggxH
	//puncho end
};


#define STORE_LIGHTGRID_SHDATA 0

// ---- TRACK J ( WP-J6 ) ----
static const int LIGHTGRID_IRRADIANCE_BORDER_SIZE = 2;	// 2 texels of border on each side (4 per axis), 12 interior texels per 16x16 tile
static const int LIGHTGRID_IRRADIANCE_SIZE = 12 + 2 * LIGHTGRID_IRRADIANCE_BORDER_SIZE;
// ---- END TRACK J ----

//puncho start - concurrency TB1c: one source texel of the light-grid job's SH projection, everything the job
// computes before it reads radiance, from the functions it calls; only valid texels, in its ( side, x, y ) order
struct lightGridShSample_t
{
	SphericalHarmonicsT<float, 4>	sh;						// shEvaluate<4>( dir ), all 25 basis values
	float							texelArea;				// CubemapTexelSolidAngle of the texel the sampler picks
	int								face;					// the face R_SampleCubeMapHDR16F picks for dir
	int								texel;					// ( y * size + x ) * 3 in that face
};
//puncho end

// ---- TRACK J ( WP-J7 ) ----
static const int LIGHTGRID_COSINE_FACE_SIZE = 32;
static const int LIGHTGRID_COSINE_BINS = 6 * LIGHTGRID_COSINE_FACE_SIZE * LIGHTGRID_COSINE_FACE_SIZE;
static const float LIGHTGRID_VALID_FLOOR = 2.44140625e-4f;	// 2^-12 (FP16 0x0C00 = 3072): exact in R11G11B10F & all BC6H modes, sum 7.32e-4 > 1e-4

struct lightGridCosineSample_t
{
	float							texelArea;
	int								face;
	int								texel;
	int								bin;
};

struct lightGridCosineTable_t
{
	idVec3							binDirs[LIGHTGRID_COSINE_BINS];
	lightGridCosineSample_t*		samples;
	int								numSamples;
};
// ---- END TRACK J ----

// ---- TRACK J ( WP-J33 ) ----
// the ray bake's bounce-0 store, per probe: the linear part of bounce 0, added by every later bounce instead of tracing
// the direct light again. Direct cosine sum: the tile before D5 and the floor ( LIGHTGRID_IRRADIANCE_SIZE^2 RGB, after
// the 1 / pi ) and the three dipoles D5 reads ( 9 floats ): 777 floats, 3,108 bytes. -harmonics: the 25 RGB L4
// coefficients before the projection's evaluation ( the first 75 floats )
static const int LIGHTGRID_BOUNCE0_TILE_FLOATS = LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE * 3;
static const int LIGHTGRID_BOUNCE0_FLOATS = LIGHTGRID_BOUNCE0_TILE_FLOATS + 9;
enum
{
	LIGHTGRID_BOUNCE0_NONE,
	LIGHTGRID_BOUNCE0_STORE,
	LIGHTGRID_BOUNCE0_ADD
};
// ---- END TRACK J ----

struct calcLightGridPointParms_t
{
	// input
	byte*							radiance[6];			// HDR RGB16F standard OpenGL cubemap sides
	int								gridCoord[3];

	//puncho start - concurrency TB1a/TB1c: the bake's tables, read-only in the job; NULL runs today's loop
	const float*					halfToFloat;			// bakeContext_t::halfToFloat
	const lightGridShSample_t*		shTable;				// bakeContext_t::shTable
	int								shTableNum;
	//puncho end

	// ---- TRACK J ( WP-J7 ) ----
	const lightGridCosineTable_t*	cosineTable;			// bakeContext_t::cosineTable; NULL with -exactSh
	float							dirGain;				// 1.0 on non-final bounces; >= 1.0 on last bounce
	bool							useHarmonics;			// false ( the default ): the tile is the direct cosine sum of the six faces
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J33 ) ----
	int								faceSize;				// side of the six faces in radiance[] and of the tables: ENVPROBE_CAPTURE_SIZE, or the ray bake's rayFace ( 32, 64, 128, 256 )
	float*							bounce0;				// ray bake only, else NULL: this probe's LIGHTGRID_BOUNCE0_FLOATS in the bake's bounce-0 store
	int								bounce0Mode;			// LIGHTGRID_BOUNCE0_NONE / _STORE ( bounce 0 writes its linear part ) / _ADD ( a later bounce adds it )
	// ---- END TRACK J ----

	int								outWidth;				// LIGHTGRID_IRRADIANCE_SIZE
	int								outHeight;

	// output
#if STORE_LIGHTGRID_SHDATA
	SphericalHarmonicsT<idVec3, 4>	shRadiance;				// L4 Spherical Harmonics
#endif

	halfFloat_t*					outBuffer;				// HDR RGB16F octahedron LIGHTGRID_IRRADIANCE_SIZE^2
	int								time;					// execution time in milliseconds
};
// RB end

//puncho start - concurrency TB0/TB1: the state of one bake command, set up on the bake's thread when it
// starts and given back when it ends ( R_BakeBegin / R_BakeEnd ); tr.bake is NULL outside a bake
static const int ENVPROBE_JOBLIST_MAX_JOBS = 2048;			// the jobs tr.envprobeJobList reserves; Submit asserts it

// TB3a: a renderer-internal renderView_t::rdflags bit; public view flags occupy bits 0 through 5.
// A bake's capture view is not shown, so the backend skips its two preview blits to the swapchain
// ( DrawViewInternal, "Blit_EnvProbeRendered" ). Nothing else reads it
static const int RDF_BAKE_NODISPLAY = BIT( 30 ); //puncho - reconcile: a high bit, clear of the RDF_ list in RenderWorld.h, which grows upward from bit 6

// ---- TRACK J ( WP-J34 ): the probe bake's capture views, renderer-internal high bits beside RDF_BAKE_NODISPLAY.
// RDF_PROBECAPTURE on both drawings of a probe face ( with RDF_IRRADIANCE, without RDF_NOAMBIENT ): the ambient pass draws
// the light grid's bounce, R_FindClosestEnvironmentProbes leaves the view no probe, reflection stages and the G-buffer fill
// are skipped. RDF_PROBEHARMONICS on the second drawing, the harmonics'. noBounce draws as before ( RDF_NOAMBIENT ) ----
static const int RDF_PROBECAPTURE = BIT( 29 );
static const int RDF_PROBEHARMONICS = BIT( 28 );
// PB-3 ( a ): the reflection's drawing fixes the ambient term at the screen's r_lightScale x r_forceAmbient at the defaults
// ( 3 x 0.5 ), as a capture fixes the direct light at 3; the harmonics' drawing at WP-J28's 1, the grid's own
static const float ENVPROBE_BOUNCE_AMBIENT_REFLECTION = 1.5f;
static const float ENVPROBE_BOUNCE_AMBIENT_HARMONICS = 1.0f;
// ---- END TRACK J ----

enum bakeStage_t
{
	BAKE_STAGE_SETUP,				// argument checks done: map hints, grid layout, old files, the tables
	BAKE_STAGE_FRONTEND,			// RenderScene of a capture view
	BAKE_STAGE_CLOSEOUT,			// the SwapCommandBuffers before and after a capture view
	BAKE_STAGE_BACKEND,				// RenderCommandBuffers of a capture view
	BAKE_STAGE_READBACK_WAIT,		// readback: command list, copy, execute and map ( the map waits for the GPU )
	BAKE_STAGE_READBACK_CONVERT,	// readback: row copy, RGBA to RGB, garbage scan; the probe depth's linearisation
	BAKE_STAGE_PROGRESS,			// progress bar and progress screens
	BAKE_STAGE_JOB_WAIT,			// job set-up, Submit and Wait
	BAKE_STAGE_WRITE,				// assemble and write: atlas, EXR, depth cube, BC6, SH sidecar, .lightgrid
	BAKE_STAGE_RELOAD,				// images read back in: LoadLightGridImages, ImageFromFile, Reload
	// ---- TRACK J ( WP-J34 ): the probe bake's GPU blur, encode jobs and second drawing ----
	BAKE_STAGE_GPU_UPLOAD,			// the faces decoded to floats and their upload recorded
	BAKE_STAGE_GPU_BLUR,			// the dispatches, their execution and the wait
	BAKE_STAGE_GPU_READBACK,		// the staging buffer mapped and unpacked into the levels
	BAKE_STAGE_ENCODE_JOBS,			// the BC6H encode jobs, submitted and waited for
	BAKE_STAGE_SECOND_DRAWING,		// the harmonics' drawing of every face: its draw, closeout and readback
	// ---- END TRACK J ----
	BAKE_STAGE_COUNT
};

struct bakeStageStats_t
{
	uint64							us[BAKE_STAGE_COUNT];	// microseconds of the bake's thread in each stage
};

struct bakeContext_t
{
	float*							halfToFloat;			// [65536] = F16toF32( pattern ); NULL with -exactHalf
	idVec3*							ggxH;					// environment: [( mip - 1 ) * samples + s]; NULL with -exactGgx
	lightGridShSample_t*			shTable;				// light grid: NULL with -exactSh
	int								shTableNum;
	// ---- TRACK J ( WP-J7 ) ----
	lightGridCosineTable_t*			cosineTable;			// light grid: direct cosine integral table; NULL with -exactSh
	float							activeDirGain;			// current bounce's D5 gain (1.0 until last bounce)
	bool							useHarmonics;			// light grid: true makes each tile from the probe's L4 harmonics, as bakes before WP-J7 did
	// ---- END TRACK J ----
	int								nonFinitePixels;		// capture pixels the readback set to black because they were not finite ( D17 )

	int								oldJitter;				// r_shadowMapRandomizeJitter
	int								oldScissor;				// r_useScissor
	int								oldAddModels;			// r_useParallelAddModels
	int								oldAddShadows;			// r_useParallelAddShadows
	int								oldAddLights;			// r_useParallelAddLights
	int								oldSwapInterval;		// r_swapInterval
	char*							oldClear;				// r_clear, the whole string ( 'r g b' is allowed ); Mem_Alloc, freed by R_BakeEnd
	bool							oldTakingEnvprobe;		// tr.takingEnvprobe

	// RA2-01: the environment probe being captured, before its two jobs own its faces; NULL otherwise. The faces
	// ( R_ReadProbeColorAndDepthRGB16FInBake ), then the linear depth, then the packed depth faces
	byte*							probeFaces[6];
	byte*							probeDepth[6];

	// RB3-03: the finalisation's packed cube mips of the specular job being written, [side * levels + level]; NULL
	// once freed
	byte*							finalMips[6 * 16];

	uint64							startMicroSec;
	bakeStageStats_t				stats;
	// ---- TRACK J ( WP-J28 ) ----
	float							bounceGain;				// capture AmbientPass multiplier ( default 1.0 )
	bool							lightGridCapture;		// true while bakeLightGrids captures; false in every other bake
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J33 ) ----
	int								lightGridFaceSize;		// the faces the light-grid jobs read and the tables are built for; 0 reads as ENVPROBE_CAPTURE_SIZE
	// ---- END TRACK J ----
};
//puncho end


const int	MAX_CLIP_PLANES	= 1;				// we may expand this to six for some subview issues

// RB: added multiple subfrustums for cascaded shadow mapping
enum frustumPlanes_t
{
	FRUSTUM_PLANE_LEFT,
	FRUSTUM_PLANE_RIGHT,
	FRUSTUM_PLANE_BOTTOM,
	FRUSTUM_PLANE_TOP,
	FRUSTUM_PLANE_NEAR,
	FRUSTUM_PLANE_FAR,
	FRUSTUM_PLANES = 6,
	FRUSTUM_CLIPALL = 1 | 2 | 4 | 8 | 16 | 32
};

enum
{
	FRUSTUM_PRIMARY,
	FRUSTUM_CASCADE1,
	FRUSTUM_CASCADE2,
	FRUSTUM_CASCADE3,
	FRUSTUM_CASCADE4,
	FRUSTUM_CASCADE5,
	MAX_FRUSTUMS,
};

typedef idPlane frustum_t[FRUSTUM_PLANES];
// RB end

// viewDefs are allocated on the frame temporary stack memory
struct lightGatherRef_t
{
	idRenderEntityLocal* entity;
	int next;
};

struct lightGatherArea_t
{
	lightGatherRef_t* refs;
	int* heads;
	int numRefs;
	int width, height;
	int oversize;
	float cellSize;
	idVec3 origin;
};

// D36: the cvars the shadow atlas pass reads, as the frontend's decide pass saw them. X0 only zeroes it
// ( valid = false ) in R_RenderView; the decide pass of track S fills it. The atlas pass takes the cascade
// count, the single-side setting and the face angle from it, and reads the two on/off cvars itself, as
// every other backend reader does.
struct shadowSkipSet_t
{
	int			shadowMapSplits;		// r_shadowMapSplits
	int			shadowMapSingleSide;	// r_shadowMapSingleSide ( -1 = all six faces of a point light )
	float		shadowMapFrustumFOV;	// r_shadowMapFrustumFOV: the faces the caster bits were culled against ( S2a )
	float		shadowMapSplitFar;		// r_shadowMapSplitFar; nothing reads it yet: the cascade cache's epoch test will ( S3a )
	bool		skipShadows;			// r_skipShadows; read only by the decide pass's own test ( the backend reads the cvar )
	bool		useShadowAtlas;			// r_useShadowAtlas; read only by the decide pass's own test ( the backend reads the cvar )
	bool		valid;					// false until the decide pass of track S fills the rest
};

// ---- WP-PPR0..2 / H4 ( Wave 3C ): CPU -> GPU planar reflector cluster descriptor ( 96 B, 16-byte aligned ) ----
static const int PPR_MAX_PLANES = 8;

struct alignas( 16 ) pprPlane_t
{
	idVec4		plane;				// xyz = unit normal ( renderOrigin-relative ), w = d ( dot( n, x ) + d = 0 )
	idVec4		centerAndExtU;		// xyz = cluster center ( renderOrigin-relative ), w = halfExtentU
	idVec4		axisUAndExtV;		// xyz = unit axis U, w = halfExtentV
	idVec4		axisVAndPad;		// xyz = unit axis V, w = 0
	int			scissor[4];			// top-down NVRHI pixel rect [ x1, y1, x2, y2 ] inclusive in view coords
	uint32		meta[4];			// [0] = occluderMask, [1] = atlasOffset ( WP-PPR2 ), [2] = atlasStride ( WP-PPR2 ), [3] = flags ( bit0 = translucent, bit1 = external H4 )
};
compile_time_assert( sizeof( pprPlane_t ) == 96 );

struct pprView_t
{
	int			numOpaquePlanes;
	int			numTranslucentPlanes;
	pprPlane_t	opaquePlanes[ PPR_MAX_PLANES ];
	pprPlane_t	translucentPlanes[ PPR_MAX_PLANES ];
};
// ---- END WP-PPR0..2 ----

// ---- WP-AD2: frame-allocated per-light contacted entity side table (keeps sizeof(viewLight_t) == 1264) ----
inline constexpr int LIGHT_CONTACT_CHUNK_CAP = 61;	// 8 + 4 + 61*4 = 256 B (exact 2 x 128 B R_FrameAlloc units)

struct lightContactChunk_t
{
	lightContactChunk_t*	next;
	int						count;
	int						entities[ LIGHT_CONTACT_CHUNK_CAP ];
};
#if defined( __LP64__ ) || defined( _WIN64 )
compile_time_assert( sizeof( lightContactChunk_t ) == 256 );
#endif

struct lightContactList_t
{
	lightContactChunk_t*	head;
	lightContactChunk_t*	tail;
	int						total;
	int						populated;		// WP-RR6 (F-09): sits in trailing padding (0 B growth); 1 once R_AddSingleLight populates slot
};
#if defined( __LP64__ ) || defined( _WIN64 )
compile_time_assert( sizeof( lightContactList_t ) == 24 );
#endif
// ---- END WP-AD2 ----

struct viewDef_t
{
	lightGatherArea_t* lightGatherAreas;
	float				modelLodPixels[3];
	float				modelLodScale;
	// specified in the call to DrawScene()
	renderView_t		renderView;

	// every relative quantity of this view is measured from here, subtracted in double:
	// renderView.vieworg with r_cameraRelative 1 ( the eye is then exactly at 0 ), zero with 0
	idVec3d				renderOrigin;

	float				projectionMatrix[16];
	idRenderMatrix		projectionRenderMatrix;	// tech5 version of projectionMatrix

	// RB begin
	float				unjitteredProjectionMatrix[16];		// second version without TAA subpixel jittering
	idRenderMatrix		unjitteredProjectionRenderMatrix;

	float				unprojectionToCameraMatrix[16];
	idRenderMatrix		unprojectionToCameraRenderMatrix;

	float				unprojectionToWorldMatrix[16];
	idRenderMatrix		unprojectionToWorldRenderMatrix;
	// RB end

	viewEntity_t		worldSpace;				// relative to renderOrigin: a rotation-only view when it is vieworg

	// absolute ( map space ) projection x view, built as worldSpace.mvp / unjitteredMVP are
	// at a zero renderOrigin: the frontend culls against absolute bounds and light projections,
	// frustums[FRUSTUM_PRIMARY] and the world and def-level debug draws use these
	idRenderMatrix		worldCullMVP;
	idRenderMatrix		worldCullUnjitteredMVP;	// no TAA subpixel jittering

	idRenderWorldLocal* renderWorld;

	idVec3				initialViewAreaOrigin;
	// Used to find the portalArea that view flooding will take place from.
	// for a normal view, the initialViewOrigin will be renderView.viewOrg,
	// but a mirror may put the projection origin outside
	// of any valid area, or in an unconnected area of the map, so the view
	// area must be based on a point just off the surface of the mirror / subview.
	// It may be possible to get a failed portal pass if the plane of the
	// mirror intersects a portal, and the initialViewAreaOrigin is on
	// a different side than the renderView.viewOrg is.

	bool				isSubview;				// true if this view is not the main view
	bool				isMirror;				// the portal is a mirror, invert the face culling
	bool				isXraySubview;

	bool				isEditor;
	bool				is2Dgui;
	bool				isMainView;				// the game's main player view ( RDF_MAINVIEW ), assigned on every R_RenderView, false on subviews
	bool				invalidateHistory;		// first main view after a map load: the backend drops previous-frame state

	bool                isObliqueProjection;    // true if this view has an oblique projection
	// ---- TRACK T ( WP-T1 ): the soft-particle cvars as this view's front end read them; the back end and the cull read
	// these, never the cvars, so a console change lands on both in the same frame ----
	bool				softParticles;			// r_softParticles
	int					softParticlesDebug;		// r_softParticlesDebug
	float				softParticlesDistance;	// r_softParticlesDistance, at least 1
	float				softParticlesNearStart;	// r_softParticlesNearStart, at least 0
	float				softParticlesNearLength;	// r_softParticlesNearLength ( 0: no near fade )
	// ---- END TRACK T ----
	int					numClipPlanes;			// mirrors will often use a single clip plane
	idPlane				clipPlanes[MAX_CLIP_PLANES];		// in world space, the positive side
	// of the plane is the visible side
	idScreenRect		viewport;				// in real pixels and proper Y flip

	// ---- TRACK J ( WP-J32 ): supersampling. A scaled view ( superSample above 1 ) draws its scene into the render-size
	// images in the viewport above, which is windowRect scaled edge by edge ( R_SupersampleRect ); the shrink after TAA
	// writes windowRect, where the tonemap, the bloom and the post process then work. Every other view has superSample 1
	// ( 0 in a cleared view counts as 1 ) and windowRect equal to its viewport. Mirror and portal subviews copy their
	// parent's view and follow it ----
	idScreenRect		windowRect;				// the view's place in the window, in window pixels
	float				superSample;			// the view's factor an axis: 1, or 1.25 to 2 in quarters
	bool				readsSceneCopy;			// a surface of the view reads the first copy of the screen ( set by R_LinkDrawSurfToView )
	bool				readsCurrentRender;		// a surface of the view reads _currentRender ( set by R_LinkDrawSurfToView )
	// ---- END TRACK J ----
	// ---- TRACK K ( WP-K4 ) ----
	bool				ssrSurfaces;			// a surface of the view has a material with the keyword "ssr" and is not translucent ( set by R_LinkDrawSurfToView, cleared by R_RenderView )
	bool				ssrBlood;				// WP-K6: a surface of the view draws the blood stage ( reflect2 over bump ), which reads the chain ( the same )
	bool				ssrGlass;				// Dedicated forward glass SSR: a translucent glass surface draws BumpyEnvironment2[_SSR]
	bool				hasBumpyEnv2;			// any active bumpyenvironment2 stage (including weapon/probe) that may sample _currentNormals
	// ---- TRACK K end ----
	// ---- WP-DEC1 ( Wave 3A / H5 ): set by R_LinkDrawSurfToView when a drawSurf material uses decalNormals ----
	bool				hasDecalNormals;
	bool				hasDecalRoughness;
	// ---- END WP-DEC1 ----
	// ---- WP-DL1 ( Wave 3D ): frame-memory decalProj snapshot built on frontend; backend never reads renderWorld ----
	bool								hasDecalProjSurfaces;
	const struct decalProjRuntime_t*	decalProjRuntimes;
	int									numDecalProjRuntimes;
	// ---- END WP-DL1 ----
	// ---- WP-PPR0..2 ( Wave 3C ): cleared in R_RenderView, set by R_LinkDrawSurfToView / R_ExtractPprPlanes ----
	bool				pprOpaqueSurfaces;
	bool				pprTranslucentSurfaces;
	pprView_t*			pprView;
	// ---- END WP-PPR0..2 ----
	struct ssrRtView_t*	ssrRtView;				// WP-RTSSR: frontend scene snapshot for RT fallback (frame memory)
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): set by R_LinkDrawSurfToView when an MF_SSS drawSurf is visible ----
	bool				hasSssSurfaces;
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- GX6: set by R_LinkDrawSurfToView when a fractalMap drawSurf is visible ----
	bool				hasFractalSurfaces;
	// ---- END GX6 ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ): refractive / frosted / hero mirror view flags ----
	bool				isRefractMirror;			// true only on the opt-in hero planar mirror subview (WP-J25)
	bool				hasRefractSurfaces;			// at least one MF_REFRACT drawSurf linked in this view
	bool				hasRefractFrostSurfaces;	// at least one MF_REFRACT drawSurf needs _currentRenderFrost
	bool				hasRefractMirrorSurfaces;	// at least one MF_REFRACT drawSurf has mirrorRenderMap
	bool				hasHeroMirrorPlane;			// true when one hero mirror plane was rendered for this view
	idPlane				heroMirrorPlane;			// world-space plane of the active hero mirror
	// ---- END WP-J15 & WP-J25 ----
	// ---- TRACK J ( WP-J17 ): the view's projection takes TAA's jitter: the frame runs TAA and the view is not a capture
	// ( R_SetupProjectionMatrix; the offset itself may be 0 at r_taaJitter 0 ). The shadow filter rotates and SSAO reads the
	// jitter only where this holds, so a view without TAA draws a still picture on a still camera ----
	bool				taaJittered;
	// ---- END TRACK J ----

	idScreenRect		scissor;
	// for scissor clipping, local inside renderView viewport
	// subviews may only be rendering part of the main view
	// these are real physical pixel values, possibly scaled and offset from the
	// renderView x/y/width/height

	viewDef_t* 			superView;				// never go into an infinite subview loop
	const drawSurf_t* 	subviewSurface;

	// drawSurfs are the visible surfaces of the viewEntities, sorted
	// by the material sort parameter
	drawSurf_t** 		drawSurfs;				// we don't use an idList for this, because
	int					numDrawSurfs;			// it is allocated in frame temporary memory
	int					maxDrawSurfs;			// may be resized

	viewLight_t*		viewLights;				// chain of all viewLights effecting view
	viewEntity_t* 		viewEntitys;			// chain of all viewEntities effecting view, including off screen ones casting shadows
	// we use viewEntities as a check to see if a given view consists solely
	// of 2D rendering, which we can optimize in certain ways.  A 2D view will
	// not have any viewEntities

	// RB begin
	frustum_t			frustums[MAX_FRUSTUMS];					// positive sides face outward, [4] is the front clip plane; [FRUSTUM_PRIMARY] is absolute, the cascade planes are relative
	float				frustumSplitDistances[MAX_FRUSTUMS];
	// ---- TRACK J ( WP-J17 ): each cascade split's radius about the centre of its eight corners, from its near and far and the
	// view's field of view alone ( R_SetupSplitFrustums ): a cascade snapped without TAA takes its texel size from it, which
	// turning the camera then does not change ( the reviews' cascade-snap finding: corners through an inverted matrix carry
	// float noise ) ----
	float				frustumSplitRadius[MAX_FRUSTUMS];
	// ---- END TRACK J ----
	idRenderMatrix		frustumMVPs[MAX_FRUSTUMS];				// relative to renderOrigin ( from worldSpace.modelViewMatrix )
	float				shadowCascadeFar;						// view-space far of the last sun cascade; beyond it surfaces are lit; frame data, uploaded for the cascade select
	// RB end

	int					areaNum;				// -1 = not in a valid area

	// An array in frame temporary memory that lists if an area can be reached without
	// crossing a closed door.  This is used to avoid drawing interactions
	// when the light is behind a closed door.
	bool* 				connectedAreas;

	// RB: collect environment probes like lights
	viewEnvprobe_t*		viewEnvprobes;

	// RB: nearest 3 probes for now
	// the bounds and positions are relative to renderOrigin: R_FindClosestEnvironmentProbes converts
	// them after their last write, unless the bounds are cleared ( no usable probe; never converted )
	idBounds			probeBoundsRel;
	idRenderMatrix		inverseBaseEnvProbeProject;	// the matrix for deforming the 'zeroOneCubeModel' to exactly cover the environent probe volume in world space
	idImage* 			irradianceImage;			// cubemap image used for diffuse IBL by backend
	idImage* 			radianceImages[3];			// cubemap image used for specular IBL by backend
	idImage*			depthImage;					// env-probe distance cube to combat light leakage
	idImage*			probeDepthImages[2];		// distance cubes between probes 1 and 2 (probe 0 of the blend = depthImage)
	idVec4				radianceImageBlends;		// blending weights
	idVec4				probePositionsRel[3];		// .w keeps its meaning ( depth-cube valid flag ); only used by parallax correction
	idVec4				shIrradiance[9];			// CPU pre-blended L2 SH for envprobe diffuse path
	// ---- TRACK J ( WP-J35 ) ----
	idVec4				probeGuardSH[9];			// the three probes' luminance harmonics, folded for the guard ( .xyz = probe 1..3; .w of 0..2: has harmonics )
	// ---- END TRACK J ----

	Framebuffer*		targetRender;				// SP: The framebuffer to render to

	int					taaFrameCount;				// RB: so we have the same frame index in frontend and backend

	//puncho - captured by the frontend owner before dispatching this view's model jobs.
	float				shadowSideFrustumFOV;
	bool				shadowSideStats;
	bool				shadowSidePSX;

	//puncho - reconcile: retain the upgrade view data alongside the concurrency snapshot.
	// ---- X0: viewDef_t fields (renderer upgrade seams) ----
	struct shadowCacheView_t* 	shadowCacheView;	// S, frame memory
	struct lightListView_t* 	lightListView;		// F, frame memory
	struct froxelView_t* 		froxelView;			// V, frame memory
	struct fogMediaList_t*		fogMediaList;		// TRACK L / V4: per-view V4 media list built once on frontend (frame memory); NULL = build on demand
	struct lightFroxelView_t*	lightFroxelView;	// TRACK L ( WP-L1 ): frontend snapshot of eligible lights & uniqueIds (frame memory); NULL = none
	struct mediaView_t* 		mediaView;			// TRACK M ( WP-M1b ): the view's placed fog volumes, frame memory ( R_MediaVolumesCullView ); NULL = none
	struct fxVolumeView_t*		fxVolumes;			// WP-SPRITE-FX ( Stage 4 ): visible 3D FX volumes, frame memory ( R_FxVolumesCullView ); NULL = none
	struct fogMedium_t*			mediaFallback;		// TRACK M ( WP-B1, review L-1 ): r_fieldFog 0: the placed volumes as V4's boxes, sigma unscaled, frame memory ( R_MediaVolumesCullView ); NULL = none
	int*						mediaFallbackStamps;	// [ numMediaFallback ] what each box adds to the list's stamp sum
	int							numMediaFallback;
	struct recordLight_t*		recordLights;		// C1 table, frame memory; NULL when the view builds no tables
	int							numRecordLights;
	struct shadowRow_t* 		shadowRows;			// C2 table, filled by the backend in R_BuildShadowRows from the backend's own memory; the frontend allocates nothing here and the backend never calls R_FrameAlloc
	int							numShadowRows;
	struct shadowRow_t*			causticRows;		// WP-J16: analytical caustics descriptors for this view (frame-allocated only when numCausticRows > 0)
	int							numCausticRows;
	struct shadowCacheOp_t* 	shadowOps;			// D36: the decide pass's ops for this view ( S defines the struct ); frame memory allocated by the decide pass ( frontend, track S )
	int							numShadowOps;
	shadowSkipSet_t				shadowSkipSet;		// D36: what the decide pass saw; the atlas pass takes the cascade count, the single-side setting and the face angle from it, and reads the two on/off cvars itself
	bool						listsBuilt;			// set by R_BuildLightLists; the only thing F's backend tests
	// ---- END X0 ----

	// ---- WP-AD2: per-light contacted entity side table (frame memory) ----
	lightContactList_t*			lightContactLists;
	int*						lightContactDefToSlot;
	int							lightContactDefToSlotCap;
	int							numLightContactLists;
	bool						hasPreContactedLights;
	// ---- END WP-AD2 ----
	// ---- WP-RR9: deterministic per-view wind snapshot (frontend -> backend) ----
	idVec3						windDirWorld;
	float						windIntensity;
	float						windTime;
	float						prevWindTime;
	// ---- END WP-RR9 ----

	// ---- WP-RR10 ( RR-D6 ): frame-memory snapshot of active GPU wound records (NULL / 0 when no entity in view is wounded) ----
	const gpuWoundRecord_t*		woundRecords;
	int							numWoundRecords;
	// ---- END WP-RR10 ----
};

/*
====================
R_RelativeEye

The eye in the frame of the view's relative data ( viewLight_t, worldSpace, frustumMVPs ):
vieworg itself at a zero renderOrigin, so r_cameraRelative 0 reads exactly today's value,
else vieworg - renderOrigin subtracted in double and rounded once ( exactly 0 when the
origin is the eye ). Pair it only with relative data; absolute data keeps vieworg.
====================
*/
ID_INLINE idVec3 R_RelativeEye( const viewDef_t* viewDef )
{
	if( viewDef->renderOrigin.IsZero() )
	{
		return viewDef->renderView.vieworg;
	}
	return ( idVec3d( viewDef->renderView.vieworg ) - viewDef->renderOrigin ).ToVec3();
}

// WP-RR3 (R-09): backend-safe tan(halfFov) for local shadow maps (point uses snapshotted FOV; spot derives from shadowP[0]).
ID_INLINE float R_LocalShadowTanHalfFov( const viewLight_t* vLight, const viewDef_t* viewDef )
{
	if( vLight == NULL || vLight->parallel )
	{
		return 1.0f;
	}
	if( vLight->pointLight )
	{
		const float fov = ( viewDef != NULL && viewDef->shadowSkipSet.valid ) ? viewDef->shadowSkipSet.shadowMapFrustumFOV : r_shadowMapFrustumFOV.GetFloat();
		return idMath::ClampFloat( 0.05f, 4.0f, idMath::Tan( fov * idMath::PI / 360.0f ) );
	}
	return vLight->ImageAtlasPlaced() ? R_SpotShadowTanHalfFov( vLight->shadowP[0] ) : 1.0f;
}

// ---- WP-PPR0 / H4 ( Wave 3C ): zero-authoring planar reflector extraction & external plane hook ----
void R_ExtractPprPlanes( viewDef_t* viewDef );
void R_PprRegisterExternalPlane( const viewDef_t* viewDef, const idPlane& worldPlane, const idBounds& worldBounds, bool translucent = true );
void R_PprClearExternalPlanes();
// ---- END WP-PPR0 / H4 ----

// ---- TRACK J ( WP-J32 ): supersampling's sizes ( supersample-2026-11-27/00-PROPOSAL.md, 2.1 and 2.2 ) ----
// A length in window pixels times the factor, which is held in quarters of a pixel an axis ( 4 = 1, 6 = 1.5, 8 = 2 ),
// rounded half up. The one rounding the render size, every scaled viewport and every image generator take, so that a
// full-window view fills the render-size images exactly
ID_INLINE int R_SupersampleScale( const int x, const int quarters )
{
	return ( x * quarters + 2 ) >> 2;
}

// a rectangle in window pixels scaled edge by edge: its first pixel's scaled edge to the scaled edge past its last pixel
ID_INLINE idScreenRect R_SupersampleRect( const idScreenRect& rect, const int quarters )
{
	idScreenRect scaled = rect;
	scaled.x1 = ( short )R_SupersampleScale( rect.x1, quarters );
	scaled.y1 = ( short )R_SupersampleScale( rect.y1, quarters );
	scaled.x2 = ( short )( R_SupersampleScale( rect.x2 + 1, quarters ) - 1 );
	scaled.y2 = ( short )( R_SupersampleScale( rect.y2 + 1, quarters ) - 1 );
	return scaled;
}

// a view drawn at a render size above its place in the window
ID_INLINE bool R_ViewIsScaled( const viewDef_t* viewDef )
{
	return viewDef->superSample > 1.0f;
}

// where the view's picture is after the shrink: the place in the window of a scaled view, the viewport of any other
ID_INLINE const idScreenRect& R_ViewWindowRect( const viewDef_t* viewDef )
{
	return R_ViewIsScaled( viewDef ) ? viewDef->windowRect : viewDef->viewport;
}

// the view's factor in quarters of a pixel an axis ( 4 in every view that is not scaled ): the sizes that keep their size
// on the screen ( 2.5 ) are a window-pixel size times it, so each product is whole
ID_INLINE int R_ViewSupersampleQuarters( const viewDef_t* viewDef )
{
	return R_ViewIsScaled( viewDef ) ? idMath::Ftoi( viewDef->superSample * 4.0f + 0.5f ) : 4;
}
// ---- END TRACK J ----


// complex light / surface interactions are broken up into multiple passes of a
// simple interaction shader
struct drawInteraction_t
{
	const viewLight_t*	vLight;

	const drawSurf_t* 	surf;

	idImage* 			bumpImage;
	idImage* 			diffuseImage;
	idImage* 			specularImage;

	idVec4				diffuseColor;	// may have a light color baked into it
	idVec4				specularColor;	// may have a light color baked into it
	stageVertexColor_t	vertexColor;	// applies to both diffuse and specular

	// these are loaded into the vertex program
	idVec4				bumpMatrix[2];
	idVec4				diffuseMatrix[2];
	idVec4				specularMatrix[2];
};

/*
=============================================================

RENDERER BACK END COMMAND QUEUE

TR_CMDS

=============================================================
*/

enum renderCommand_t
{
	RC_NOP,
	RC_DRAW_VIEW_3D,		// may be at a reduced resolution, will be upsampled before 2D GUIs
	RC_DRAW_VIEW_GUI,		// not resolution scaled
	RC_SET_BUFFER,
	RC_COPY_RENDER,
	RC_POST_PROCESS,		// postfx after scene rendering is done but before GUI rendering
	RC_CRT_POST_PROCESS,	// CRT simulation after everything has been rendered on the final swapchain image
	RC_LIGHT_SETS,			// TRACK J ( WP-J29 ): the light sets' live atlases rewritten ( RenderWorld_lightsets.cpp ) before the view that asked
};

struct emptyCommand_t
{
	renderCommand_t		commandId;
	renderCommand_t* 	next;
};

struct setBufferCommand_t
{
	renderCommand_t		commandId;
	renderCommand_t* 	next;
	int					buffer;
	// ---- TRACK J ( WP-J32 ): every frame's commands start with one; it carries the front end's decision for the frame's
	// views to the back end, which makes its images at that size at the head of the frame ----
	int					superSampleQuarters;	// the factor an axis in quarters, the cap applied ( 4: no supersampling )
	bool				superSampleTaa;			// TAA's images at the render size too ( supersampling with TAA )
	int					superSampleWindow[2];	// the window's size the factor was capped for and the views were scaled at
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J17 ): MSAA's count for the frame's main view ( 1: none ); the back end makes its targets for it ----
	int					msaaSamples;
	// ---- END TRACK J ----
};

struct drawSurfsCommand_t
{
	renderCommand_t		commandId;
	renderCommand_t* 	next;
	viewDef_t* 			viewDef;
};

struct copyRenderCommand_t
{
	renderCommand_t		commandId;
	renderCommand_t* 	next;
	int					x;
	int					y;
	int					imageWidth;
	int					imageHeight;
	idImage*				image;
	int					cubeFace;					// when copying to a cubeMap
	bool				clearColorAfterCopy;
};

struct postProcessCommand_t
{
	renderCommand_t		commandId;
	renderCommand_t* 	next;
	viewDef_t* 			viewDef;
};

struct crtPostProcessCommand_t
{
	renderCommand_t		commandId;
	renderCommand_t* 	next;
	int					padding;
};

//=======================================================================

// this is the inital allocation for max number of drawsurfs
// in a given view, but it will automatically grow if needed
const int INITIAL_DRAWSURFS =		2048;

enum frameAllocType_t
{
	FRAME_ALLOC_VIEW_DEF,
	FRAME_ALLOC_VIEW_ENTITY,
	FRAME_ALLOC_VIEW_LIGHT,
	FRAME_ALLOC_SURFACE_TRIANGLES,
	FRAME_ALLOC_DRAW_SURFACE,
	FRAME_ALLOC_INTERACTION_STATE,
	FRAME_ALLOC_SHADOW_ONLY_ENTITY,
	FRAME_ALLOC_SHADOW_VOLUME_PARMS,
	FRAME_ALLOC_SHADER_REGISTER,
	FRAME_ALLOC_DRAW_SURFACE_POINTER,
	FRAME_ALLOC_DRAW_COMMAND,
	FRAME_ALLOC_UNKNOWN,
	FRAME_ALLOC_MAX
};

// all of the information needed by the back end must be
// contained in a idFrameData.  This entire structure is
// duplicated so the front and back end can run in parallel
// on an SMP machine.
class idFrameData
{
public:
	idSysInterlockedInteger	frameMemoryAllocated;
	idSysInterlockedInteger	frameMemoryUsed;
	byte* 					frameMemory;

	int						highWaterAllocated;	// max used on any frame
	int						highWaterUsed;

	// the currently building command list commands can be inserted
	// at the front if needed, as required for dynamically generated textures
	emptyCommand_t* 		cmdHead;	// may be of other command type based on commandId
	emptyCommand_t* 		cmdTail;
};

extern	idFrameData*	frameData;

//=======================================================================

void R_AddDrawViewCmd( viewDef_t* parms, bool guiOnly );
void R_AddDrawPostProcess( viewDef_t* parms );

void R_ReloadGuis_f( const idCmdArgs& args );
void R_ListGuis_f( const idCmdArgs& args );

void* R_GetCommandBuffer( int bytes );

// this allows a global override of all materials
bool R_GlobalShaderOverride( const idMaterial** shader );

// this does various checks before calling the idDeclSkin
const idMaterial* R_RemapShaderBySkin( const idMaterial* shader, const idDeclSkin* customSkin, const idMaterial* customShader );


//====================================================

enum vertexLayoutType_t
{
	LAYOUT_UNKNOWN = 0,	// RB: TODO -1
	LAYOUT_DRAW_VERT,
	LAYOUT_DRAW_IMGUI_VERT, // unused
	LAYOUT_DRAW_VERT_SKINNED,
	LAYOUT_DRAW_VERT_PRESKINNED,
	NUM_VERTEX_LAYOUTS
};

enum bindingLayoutType_t
{
	// REGULAR AND SKINNED VERSIONS
	BINDING_LAYOUT_DEFAULT,
	BINDING_LAYOUT_DEFAULT_SKINNED,

	// SRS - new layouts for mapping renderparms to smaller constant buffer / push constant subsets
	BINDING_LAYOUT_GBUFFER,
	BINDING_LAYOUT_GBUFFER_SKINNED,

	BINDING_LAYOUT_TEXTURE,
	BINDING_LAYOUT_TEXTURE_SKINNED,
	BINDING_LAYOUT_TEXGEN,

	BINDING_LAYOUT_LEGACY,

	BINDING_LAYOUT_DEBUG,
	BINDING_LAYOUT_DEBUG_SKINNED,

	BINDING_LAYOUT_POST_PROCESS,
	// SRS end

	BINDING_LAYOUT_CONSTANT_BUFFER_ONLY,
	BINDING_LAYOUT_CONSTANT_BUFFER_ONLY_SKINNED,

	BINDING_LAYOUT_AMBIENT_LIGHTING_IBL,
	BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SKINNED,

	BINDING_LAYOUT_DRAW_INTERACTION,
	BINDING_LAYOUT_DRAW_INTERACTION_SKINNED,
	BINDING_LAYOUT_DRAW_INTERACTION_SM,
	BINDING_LAYOUT_DRAW_INTERACTION_SM_SKINNED,

	BINDING_LAYOUT_FOG,
	BINDING_LAYOUT_FOG_SKINNED,
	BINDING_LAYOUT_BLENDLIGHT,
	BINDING_LAYOUT_BLENDLIGHT_SKINNED,

	BINDING_LAYOUT_NORMAL_CUBE,
	BINDING_LAYOUT_NORMAL_CUBE_SKINNED,

	BINDING_LAYOUT_OCTAHEDRON_CUBE,
	BINDING_LAYOUT_OCTAHEDRON_CUBE_SKINNED,

	// NO GPU SKINNING ANYMORE
	BINDING_LAYOUT_POST_PROCESS_INGAME,
	BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED,
	BINDING_LAYOUT_POST_PROCESS_FINAL,
	BINDING_LAYOUT_POST_PROCESS_FINAL2,
	BINDING_LAYOUT_POST_PROCESS_CRT,

	BINDING_LAYOUT_BLIT,

	BINDING_LAYOUT_BINK_VIDEO,

	// NVRHI render passes specific
	BINDING_LAYOUT_MIPMAPGEN,

	BINDING_LAYOUT_TAA_MOTION_VECTORS,
	BINDING_LAYOUT_TAA_RESOLVE,

	BINDING_LAYOUT_TONEMAP,

	// X0: the forward light-list pass ( track F ) and the froxel-fog twins ( track V )
	BINDING_LAYOUT_FORWARD,
	BINDING_LAYOUT_FORWARD_SKINNED,
	BINDING_LAYOUT_TEXTURE_FOG,
	BINDING_LAYOUT_TEXTURE_SKINNED_FOG,
	BINDING_LAYOUT_TEXGEN_FOG,
	BINDING_LAYOUT_INTERACTION_SM_FOG,
	BINDING_LAYOUT_INTERACTION_SM_SKINNED_FOG,
	// V5 ( track V ): the fog twins of the plain interaction layouts, for the lit glass after the fog view's apply ( D83 )
	BINDING_LAYOUT_DRAW_INTERACTION_FOG,
	BINDING_LAYOUT_DRAW_INTERACTION_SKINNED_FOG,

	// ---- TRACK T ( WP-T1 ) ----
	BINDING_LAYOUT_TEXTURE_SOFT,
	BINDING_LAYOUT_TEXTURE_SOFT_FOG,
	// ---- END TRACK T ----
	// ---- TRACK K ( WP-K4 ): the G-buffer's ROUGHNESS program for materials with the keyword "ssr": the forward's parm set 9
	// ( and its ring ), the material's normal and specular, two samplers; and its census rows ( ssrCensus ), which add the base
	// colour, the BRDF table and the counters ----
	BINDING_LAYOUT_SSR_GBUFFER,
	BINDING_LAYOUT_SSR_GBUFFER_SKINNED,
	BINDING_LAYOUT_SSR_CENSUS,
	BINDING_LAYOUT_SSR_CENSUS_SKINNED,
	// ---- TRACK K end ----
	// ---- TRACK K ( WP-K5 ): the SSR twins of the opaque _ext forward and ambient rows: their bases' layouts with the resolved
	// reflections at t26 in set 2 ( LEDGER ruling 8 ), on their bases' parm rings ----
	BINDING_LAYOUT_FORWARD_SSR,
	BINDING_LAYOUT_FORWARD_SSR_SKINNED,
	BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR,
	BINDING_LAYOUT_AMBIENT_LIGHTING_IBL_SSR_SKINNED,
	// ---- TRACK K end ----
	// ---- TRACK L ( WP-L1 ): interactionSM _xlf twins ( t8 atlas, t9 rows, s4 LinearClamp ) ----
	BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL,
	BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED,
	BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_FOG,
	BINDING_LAYOUT_INTERACTION_SM_LIGHTFROXEL_SKINNED_FOG,
	// ---- TRACK L end ----
	// ---- WP-E1 ( Wave 2C ) + WP-EMISSIVE + WP-SFX2: unskinned, skinned, wounded-skinned, and soft+emissive stage variants ----
	BINDING_LAYOUT_TEXTURE_EMISSIVE,
	BINDING_LAYOUT_TEXTURE_EMISSIVE_FOG,
	BINDING_LAYOUT_TEXTURE_EMISSIVE_SKINNED,
	BINDING_LAYOUT_TEXTURE_EMISSIVE_SKINNED_FOG,
	BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED,
	BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_SKINNED_FOG,
	BINDING_LAYOUT_TEXTURE_EMISSIVE_SOFT,
	BINDING_LAYOUT_TEXTURE_EMISSIVE_SOFT_FOG,
	// ---- END WP-E1 / WP-EMISSIVE / WP-SFX2 ----
	// ---- WP-DEC1 ( Wave 3A / H5 ): _currentNormals decal stamp layouts ( 2 textures or 2 textures + prev normals ) ----
	BINDING_LAYOUT_DECAL_NORMALS,
	BINDING_LAYOUT_DECAL_NORMALS_SKINNED,
	BINDING_LAYOUT_DECAL_NORMALS_RMW,
	BINDING_LAYOUT_DECAL_NORMALS_RMW_SKINNED,
	// ---- END WP-DEC1 ----
	// ---- WP-PPR2 ( Wave 3C ): translucent planar PPR forward layouts ----
	BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR,
	BINDING_LAYOUT_FORWARD_TRANSLUCENT_PPR_SKINNED,
	// ---- END WP-PPR2 ----
	// ---- WP-DL0/1 ( Wave 3D ): one-pass Forward+ dual-layer PBR & brush-blend decal layouts ----
	BINDING_LAYOUT_GBUFFER_DUAL,
	BINDING_LAYOUT_FORWARD_DUAL,
	// ---- END WP-DL0/1 ----
	// ---- WP-SSS0/1 + WP-J14 ( Wave 4B ): Forward+ and interactionSM _xsss layouts ( t27 SSS profile buffer ) ----
	BINDING_LAYOUT_FORWARD_SSS,
	BINDING_LAYOUT_FORWARD_SSS_SKINNED,
	BINDING_LAYOUT_INTERACTION_SM_SSS,
	BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED,
	BINDING_LAYOUT_INTERACTION_SM_SSS_FOG,
	BINDING_LAYOUT_INTERACTION_SM_SSS_SKINNED_FOG,
	// ---- END WP-SSS0/1 + WP-J14 ----
	// ---- WP-J15 & WP-J25 ( Wave 4C ): unified refract/frost/mirror layouts sharing Set 9 ring ----
	BINDING_LAYOUT_REFRACT,
	BINDING_LAYOUT_REFRACT_SKINNED,
	BINDING_LAYOUT_REFRACT_FOG,
	BINDING_LAYOUT_REFRACT_SKINNED_FOG,
	// ---- END WP-J15 & WP-J25 ----
	// Unified Source-caliber + 3D volumetric glass (5-set Forward+ + SSR + FroxelFog layout)
	BINDING_LAYOUT_GLASS_PBR,
	BINDING_LAYOUT_GLASS_PBR_SKINNED,
	// ---- WP-RR9: Cross-entity depth/shadow instancing & wind-sway layouts ----
	BINDING_LAYOUT_DEPTH_INSTANCED,
	BINDING_LAYOUT_DEPTH_WINDSWAY,
	BINDING_LAYOUT_DEPTH_INSTANCED_WINDSWAY,
	BINDING_LAYOUT_GBUFFER_WINDSWAY,
	BINDING_LAYOUT_TEXTURE_WINDSWAY,
	BINDING_LAYOUT_TEXTURE_WINDSWAY_FOG,
	// ---- END WP-RR9 ----
	// ---- WP-RR10: opaque Forward+ flowmap layouts (reuse Set 1 t30..t32 dual slots) & wound-cutout depth/texture layouts ----
	BINDING_LAYOUT_GBUFFER_FLOW,
	BINDING_LAYOUT_FORWARD_FLOW,
	BINDING_LAYOUT_DEPTH_WOUND,
	BINDING_LAYOUT_DEPTH_WOUND_SKINNED,
	BINDING_LAYOUT_TEXTURE_WOUND,
	BINDING_LAYOUT_TEXTURE_WOUND_SKINNED,
	BINDING_LAYOUT_TEXTURE_WOUND_FOG,
	BINDING_LAYOUT_TEXTURE_WOUND_SKINNED_FOG,
	BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE,
	BINDING_LAYOUT_TEXTURE_WOUND_EMISSIVE_FOG,
	// ---- END WP-RR10 ----
	NUM_BINDING_LAYOUTS
};

class idParallelJobList;

const int MAX_GUI_SURFACES	= 1024;		// default size of the drawSurfs list for guis, will
// be automatically expanded as needed

static const int MAX_RENDER_CROPS = 8;

#include "RenderBackend.h"

/*
** Most renderer globals are defined here.
** backend functions should never modify any of these fields,
** but may read fields that aren't dynamically modified
** by the frontend.
*/
class idRenderSystemLocal : public idRenderSystem
{
public:
	// external functions
	virtual void			Init();
	virtual void			Shutdown();
	virtual bool			IsInitialized() const
	{
		return bInitialized;
	}
	virtual void			ResetGuiModels();
	virtual void			InitBackend();
	virtual void			ShutdownOpenGL();
	virtual bool			IsOpenGLRunning() const;
	virtual bool			IsFullScreen() const;
	virtual int				GetWidth() const;
	virtual int				GetHeight() const;
	virtual int				GetNativeWidth() const;
	virtual int				GetNativeHeight() const;
	virtual int				GetVirtualWidth() const;
	virtual int				GetVirtualHeight() const;
	virtual float			GetPixelAspect() const;
	virtual float			GetPhysicalScreenWidthInCentimeters() const;
	virtual idRenderWorld* 	AllocRenderWorld();
	virtual void			FreeRenderWorld( idRenderWorld* rw );
	virtual void			GetMapStats( renderMapStats_t& stats ) const;
	virtual void			GetMapBytes( renderMapBytes_t& bytes ) const;
	virtual void			ListMapLightGrids() const;
	virtual void			BeginLevelLoad();
	virtual void			EndLevelLoad();
	virtual void			LoadLevelImages();
	virtual void			Preload( const idPreloadManifest& manifest, const char* mapName );
	virtual void			BeginAutomaticBackgroundSwaps( autoRenderIconType_t icon = AUTORENDER_DEFAULTICON );
	virtual void			EndAutomaticBackgroundSwaps();
	virtual bool			AreAutomaticBackgroundSwapsRunning( autoRenderIconType_t* usingAlternateIcon = NULL ) const;

	virtual idFont* 		RegisterFont( const char* fontName );
	virtual void			ResetFonts();
	virtual void			PrintMemInfo( MemInfo_t* mi );

	virtual void			SetColor( const idVec4& color );
	virtual uint32			GetColor();
	virtual void			SetGLState( const uint64 glState ) ;
	virtual void			DrawFilled( const idVec4& color, float x, float y, float w, float h );
	virtual void			DrawStretchPic( float x, float y, float w, float h, float s1, float t1, float s2, float t2, const idMaterial* material, float z = 0.0f );
	virtual void			DrawStretchPic( const idVec4& topLeft, const idVec4& topRight, const idVec4& bottomRight, const idVec4& bottomLeft, const idMaterial* material, float z = 0.0f );
	virtual void			DrawStretchTri( const idVec2& p1, const idVec2& p2, const idVec2& p3, const idVec2& t1, const idVec2& t2, const idVec2& t3, const idMaterial* material );
	virtual idDrawVert* 	AllocTris( int numVerts, const triIndex_t* indexes, int numIndexes, const idMaterial* material, const stereoDepthType_t stereoType = STEREO_DEPTH_TYPE_NONE );
	virtual void			DrawSmallChar( int x, int y, int ch );
	virtual void			DrawSmallStringExt( int x, int y, const char* string, const idVec4& setColor, bool forceColor );
	virtual void			DrawBigChar( int x, int y, int ch );
	virtual void			DrawBigStringExt( int x, int y, const char* string, const idVec4& setColor, bool forceColor );

	virtual void			DrawCRTPostFX(); // RB

	virtual const emptyCommand_t* 	SwapCommandBuffers( uint64* frontEndMicroSec, uint64* backEndMicroSec, uint64* mocMicroSec, uint64* gpuMicroSec, backEndCounters_t* bc, performanceCounters_t* pc );

	virtual void					SwapCommandBuffers_FinishRendering( uint64* frontEndMicroSec, uint64* backEndMicroSec, uint64* mocMicroSec, uint64* gpuMicroSec, backEndCounters_t* bc, performanceCounters_t* pc );
	virtual const emptyCommand_t* 	SwapCommandBuffers_FinishCommandBuffers();

	virtual void			RenderCommandBuffers( const emptyCommand_t* commandBuffers );
	virtual bool			HasPendingView() const;	//puncho - E-R43-18 (2R R4.3 follow-up)
	virtual void			TakeScreenshot( int width, int height, const char* fileName, renderView_t* ref );
	virtual bool			IsTakingScreenshot()
	{
		return takingScreenshot;
	}
	virtual byte*			CaptureRenderToBuffer( int width, int height, renderView_t* ref );
	virtual void			CropRenderSize( int width, int height );
	virtual void            CropRenderSize( int x, int y, int width, int height, bool topLeftAncor );
	virtual void			CaptureRenderToImage( const char* imageName, bool clearColorAfterCopy = false );
	virtual void			UnCrop();
	virtual bool			UploadImage( const char* imageName, const byte* data, int width, int height );

	void					PrintPerformanceCounters();

	void					SetInitialized()
	{
		bInitialized = true;
	}

	void					InvalidateSwapBuffers()
	{
		omitSwapBuffers = true;
	}

	void					SetReadyToPresent()
	{
		omitSwapBuffers = false;
	}

public:
	// internal functions
	idRenderSystemLocal();
	~idRenderSystemLocal();

	void					Clear();
	void					GetCroppedViewport( idScreenRect* viewport );
	void					PerformResolutionScaling( int& newWidth, int& newHeight );
	int						GetFrameCount() const
	{
		return frameCount;
	};

	void					OnFrame();

public:
	// renderer globals

	nvrhi::CommandListHandle commandList;

	bool					registered;		// cleared at shutdown, set at InitOpenGL

	bool					takingScreenshot;
	bool					takingEnvprobe;
	bool					invalidateViewHistory;	// set by InitFromMap, consumed by the next main view ( viewDef_t::invalidateHistory )

	// ---- TRACK J ( WP-J32 ): the frame's supersampling: decided when its commands start ( R_SupersampleFrameDecide ) and
	// again at its first RenderScene where the window or a cvar changed since ( R_SupersampleFrameRefresh ); every view
	// the frame builds is scaled by it, and the frame's first command, which it is written into, carries it to the back end.
	// One value, capped for the window size the views are built at ----
	int						superSampleQuarters;	// 4: none
	bool					superSampleTaa;
	int						superSampleWindow[2];	// the window's size it was decided for
	int						superSampleRefreshFrame;	// the frame whose first RenderScene checked it
	setBufferCommand_t*		superSampleFrameHead;	// the first command of the frame being built; NULL outside a frame
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J17 ): the frame's MSAA count, decided with its supersampling ( 1: none ) ----
	int						msaaSamples;
	// ---- END TRACK J ----

	int						frameCount;		// incremented every frame
	int						levelReadyFrame;	// frameCount at the end of the last level load ( PipelineCache / R_SlowCreate )
	int						viewCount;		// incremented every view (twice a scene if subviewed)
	// and every R_MarkFragments call

	float					frameShaderTime;	// shader time for all non-world 2D rendering

	idVec4					ambientLightVector;	// used for "ambient bump mapping"

	idList<idRenderWorldLocal*>worlds;

	idRenderWorldLocal* 	primaryWorld;
	renderView_t			primaryRenderView;
	viewDef_t* 				primaryView;
	// many console commands need to know which world they should operate on

	const idMaterial* 		whiteMaterial;
	const idMaterial* 		charSetMaterial;
	const idMaterial*		imgGuiMaterial; // RB
	const idMaterial* 		defaultPointLight;
	const idMaterial* 		defaultProjectedLight;
	const idMaterial* 		defaultMaterial;
	idImage* 				testImage;
	idCinematic* 			testVideo;
	int						testVideoStartTime;

	idImage* 				ambientCubeImage;	// hack for testing dependent ambient lighting

	viewDef_t* 				viewDef;

	bool					drawSurfClampWarned;
	performanceCounters_t	pc;					// performance counters

	// ---- TRACK T ( WP-T2 ) ----
	idSysInterlockedInteger	softParticleQuadsCulled;	// written by R_AddSingleModel jobs, folded into pc in R_AddModels
	// ---- END TRACK T ----

	viewEntity_t			identitySpace;		// can use if we don't know viewDef->worldSpace is valid

	idScreenRect			renderCrops[MAX_RENDER_CROPS];
	int						currentRenderCrop;

	// GUI drawing variables for surface creation
	int						guiRecursionLevel;		// to prevent infinite overruns
	uint32					currentColorNativeBytesOrder;
	uint64					currentGLState;
	class idGuiModel* 		guiModel;

	idList<idFont*, TAG_FONT>		fonts;

	unsigned short			gammaTable[256];	// brightness / gamma modify this

	idMat3					cubeAxis[6]; // RB

	srfTriangles_t* 		unitSquareTriangles;
	srfTriangles_t* 		zeroOneCubeTriangles;
	srfTriangles_t* 		zeroOneSphereTriangles;
	srfTriangles_t* 		testImageTriangles;

	// these are allocated at buffer swap time, but
	// the back end should only use the ones in the backEnd stucture,
	// which are copied over from the frame that was just swapped.
	drawSurf_t				unitSquareSurface_;
	drawSurf_t				zeroOneCubeSurface_;
	drawSurf_t				zeroOneSphereSurface_;
	drawSurf_t				testImageSurface_;

	idParallelJobList* 		frontEndJobList;

	// RB irradiance and GGX background jobs
	idParallelJobList* 					envprobeJobList;
	idParallelJobList* 					envprobeJobList2;	//puncho - concurrency TB2: the bakes' second list, alternating with the first
	idList<calcEnvprobeParms_t*>		envprobeJobs;
	idList<calcLightGridPointParms_t*>	lightGridJobs;

	bakeContext_t* 						bake;			//puncho - concurrency TB0: set from R_BakeBegin to R_BakeEnd, else NULL

#if defined(USE_INTRINSICS_SSE)

#if MOC_MULTITHREADED
	CullingThreadpool*		maskedOcclusionThreaded;
#endif
	MaskedOcclusionCulling*	maskedOcclusionCulling;
	idVec4					maskedUnitCubeVerts[8];
	idVec4					maskedZeroOneCubeVerts[8];
	unsigned int			maskedZeroOneCubeIndexes[36];
#endif

private:
	bool					bInitialized;
	bool					omitSwapBuffers;
};

extern idRenderSystemLocal	tr;

// ---- TRACK J ( WP-J28 ) ----
// a capture view of bakeLightGrids: the probes and their reflections stay out of the grid's bounces
ID_INLINE bool R_LightGridCaptureView( const viewDef_t* viewDef )
{
	return viewDef != NULL && ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) != 0 && tr.bake != NULL && tr.bake->lightGridCapture;
}
// ---- END TRACK J ----

// ---- TRACK J ( WP-J34 ) ----
// a capture view of bakeEnvironmentProbes with bounce light: the light grid's bounce in the ambient pass, the probes and
// their reflections out, no G-buffer fill
ID_INLINE bool R_ProbeCaptureView( const viewDef_t* viewDef )
{
	return viewDef != NULL && ( viewDef->renderView.rdflags & RDF_PROBECAPTURE ) != 0;
}
// ---- END TRACK J ----

extern idRenderBackend		backEnd;
extern glconfig_t			glConfig;		// outside of TR since it shouldn't be cleared during ref re-init

//
// cvars
//
extern idCVar r_windowX;
extern idCVar r_windowY;
extern idCVar r_windowWidth;
extern idCVar r_windowHeight;

extern idCVar r_debugContext;				// enable various levels of context debug
extern idCVar r_maxSortedDrawSurfs;
extern idCVar r_useValidationLayers;
extern idCVar r_vidMode;					// video mode number
extern idCVar r_displayRefresh;				// optional display refresh rate option for vid mode
extern idCVar r_fullscreen;					// 0 = windowed, 1 = full screen
// ---- TRACK J ( WP-J32 ): SMAA removed ----
extern idCVar r_antiAliasing;				// anti aliasing mode: none, SSAA, TAA, Yes ( MSAA + TAA ), MSAA; antiAliasingMode_t ( WP-J17 )
// ---- END TRACK J ----

extern idCVar r_znear;						// near Z clip plane
extern idCVar r_cameraRelative;				// 1 = per-view matrices relative to the eye ( viewDef_t::renderOrigin )

extern idCVar r_swapInterval;				// changes wglSwapIntarval
extern idCVar r_offsetFactor;				// polygon offset parameter
extern idCVar r_offsetUnits;				// polygon offset parameter
#if ID_REVERSED_Z
extern idCVar r_offsetUnitsReversed;		// polygon offset magnitude on reversed-Z depth buffers
#endif
extern idCVar r_singleTriangle;				// only draw a single triangle per primitive
extern idCVar r_clear;						// force screen clear every frame
extern idCVar r_subviewOnly;				// 1 = don't render main view, allowing subviews to be debugged
extern idCVar r_lightScale;					// all light intensities are multiplied by this, which is normally 3
extern idCVar r_flareSize;					// scale the flare deforms from the material def

extern idCVar r_gamma;						// changes gamma tables
extern idCVar r_brightness;					// changes gamma tables

extern idCVar r_checkBounds;				// compare all surface bounds with precalculated ones
extern idCVar r_maxAnisotropicFiltering;	// texture filtering parameter
extern idCVar r_useTrilinearFiltering;		// Extra quality filtering
extern idCVar r_mocOccluderMinPixels;
extern idCVar r_mocOccluderMaxDist;
extern idCVar r_mocTriangleBudget;
extern idCVar r_mocFixes;
extern idCVar r_lightGatherGrid;
extern idCVar r_lightGatherCell;
extern idCVar r_lightGatherCompare;
extern idCVar r_modelLod;
extern idCVar r_modelLodPixels;
extern idCVar r_modelLodScale;
extern idCVar r_showModelLod;
extern idCVar r_viewDistance;
extern idCVar r_distanceCull;
extern idCVar r_cullDistanceScale;
extern idCVar r_cullPixelsScale;
extern idCVar r_cullFadeFraction;
extern idCVar r_showDistanceCull;
extern idCVar r_showOpenStats;
extern idCVar r_lodBias;					// lod bias

extern idCVar r_useLightPortalFlow;			// 1 = do a more precise area reference determination
extern idCVar r_useShadowSurfaceScissor;	// 1 = scissor shadows by the scissor rect of the interaction surfaces
extern idCVar r_useConstantMaterials;		// 1 = use pre-calculated material registers if possible
extern idCVar r_useNodeCommonChildren;		// stop pushing reference bounds early when possible
extern idCVar r_useSilRemap;				// 1 = consider verts with the same XYZ, but different ST the same for shadows
extern idCVar r_useLightPortalCulling;		// 0 = none, 1 = box, 2 = exact clip of polyhedron faces, 3 MVP to plane culling
extern idCVar r_useLightAreaCulling;		// 0 = off, 1 = on
extern idCVar r_useLightScissors;			// 1 = use custom scissor rectangle for each light
extern idCVar r_useEntityPortalCulling;		// 0 = none, 1 = box
extern idCVar r_useCachedDynamicModels;		// 1 = cache snapshots of dynamic models
extern idCVar r_useScissor;					// 1 = scissor clip as portals and lights are processed
extern idCVar r_usePortals;					// 1 = use portals to perform area culling, otherwise draw everything
extern idCVar r_useStateCaching;			// avoid redundant state changes in GL_*() calls
extern idCVar r_useEntityCallbacks;			// if 0, issue the callback immediately at update time, rather than defering
extern idCVar r_frontendCensus;				// WP-AD0: zero-alloc thread-safe frontend cull/light/model-job telemetry (logged once/sec)
extern idCVar r_areaEntityPack;				// WP-AD2: use 64 B cullHot rows, forward areaEntities[], contactedLights side table, and two-lane model batching
extern idCVar r_areaEntityVerify;			// WP-AD2: verify packed area entity walks and contactedLights against stock lists (disabled in ID_RETAIL)
extern idCVar r_modelJobBatchSize;			// WP-AD2: small static entity count per parallel R_AddModelBatch job (1 disables batching)
extern idCVar r_poseBatchSort;				// WP-AD2 B2.3: group and sort animator entity callbacks by poseSortKey in parallel R_RunPoseBatchJob
extern idCVar r_frontendPoseCache;			// WP-F1: enable poseVersion keepCachedPose, LOD pose caching, shared-rig joint reuse, and SsrRtPass pose-hash skip
extern idSysInterlockedInteger r_modelReloadGen; // WP-AD2: atomically incremented on named reloadable PurgeModel()/SetLod()/MD5::LoadModel() to invalidate cached hModel flags in cullHot
extern idCVar r_lightAllBackFaces;			// light all the back faces, even when they would be shadowed
extern idCVar r_useLightDepthBounds;		// use depth bounds test on lights to reduce both shadow and interaction fill
extern idCVar r_useShadowDepthBounds;		// use depth bounds test on individual shadows to reduce shadow fill
// RB begin
extern idCVar r_useShadowAtlas;				// temporary for perf testing: pack shadow maps into big atlas
// RB end
extern idCVar r_shadowFaceFrustumCull;		// S2: cull empty/outside cube faces of uncached omni lights
extern idCVar r_shadowCacheTransientBypass;	// S-SPLIT: keep transient lights out of shadow cache
//puncho start
extern idCVar r_profileLights;				// per-light Optick events: 0 off, 1 emitters, 2 all lights
extern idCVar r_showEmitters;				// emitter debug view: 0 off, 1 falloff t, 2 spot mask, 3 pattern, 4 unlit inside the volume
extern idCVar r_emitterEarlyOut;			// emitter pixels the light cannot reach skip the shadow taps
extern idCVar r_emitterTightSpotBounds;		// intersect spot-emitter world bounds and screen scissor with the tight cone-sphere OBB
//puncho end

extern idCVar r_skipStaticInteractions;		// skip interactions created at level load
extern idCVar r_skipDynamicInteractions;	// skip interactions created after level load
extern idCVar r_skipPostProcess;			// skip all post-process renderings
extern idCVar r_skipSuppress;				// ignore the per-view suppressions
extern idCVar r_skipInteractions;			// skip all light/surface interaction drawing
extern idCVar r_skipFrontEnd;				// bypasses all front end work, but 2D gui rendering still draws
extern idCVar r_skipBackEnd;				// don't draw anything
extern idCVar r_skipCopyTexture;			// do all rendering, but don't actually copyTexSubImage2D
extern idCVar r_skipRender;					// skip 3D rendering, but pass 2D
extern idCVar r_skipTranslucent;			// skip the translucent interaction rendering
extern idCVar r_skipAmbient;				// bypasses all non-interaction drawing
extern idCVar r_skipNewAmbient;				// bypasses all vertex/fragment program ambients
extern idCVar r_skipBlendLights;			// skip all blend lights
extern idCVar r_skipFogLights;				// skip all fog lights
extern idCVar r_skipSubviews;				// 1 = don't render any mirrors / cameras / etc
extern idCVar r_skipGuiShaders;				// 1 = don't render any gui elements on surfaces
extern idCVar r_skipParticles;				// 1 = don't render any particles
extern idCVar r_skipUpdates;				// 1 = don't accept any entity or light updates, making everything static
extern idCVar r_skipDeforms;				// leave all deform materials in their original state
extern idCVar r_skipDynamicTextures;		// don't dynamically create textures
extern idCVar r_skipBump;					// uses a flat surface instead of the bump map
extern idCVar r_skipSpecular;				// use black for specular
extern idCVar r_skipDiffuse;				// use black for diffuse
extern idCVar r_skipDecals;					// skip decal surfaces
extern idCVar r_skipOverlays;				// skip overlay surfaces
extern idCVar r_skipShadows;				// disable shadows

extern idCVar r_screenFraction;				// for testing fill rate, the resolution of the entire screen can be changed
extern idCVar r_showUnsmoothedTangents;		// highlight geometry rendered with unsmoothed tangents
extern idCVar r_showSilhouette;				// highlight edges that are casting shadow planes
extern idCVar r_showVertexColor;			// draws all triangles with the solid vertex color
extern idCVar r_showUpdates;				// report entity and light updates and ref counts
extern idCVar r_showDynamic;				// report stats on dynamic surface generation
extern idCVar r_showIntensity;				// draw the screen colors based on intensity, red = 0, green = 128, blue = 255
extern idCVar r_showTrace;					// show the intersection of an eye trace with the world
extern idCVar r_showDepth;					// 1 = main depth as linear distance, 2 = ambient occlusion's input ( the main depth ), 3 = Hi-Z mip 0, 4 = probe capture
extern idCVar r_showTris;					// enables wireframe rendering of the world
extern idCVar r_showSurfaceInfo;			// show surface material name under crosshair
extern idCVar r_showNormals;				// draws wireframe normals
extern idCVar r_showEdges;					// draw the sil edges
extern idCVar r_showViewEntitys;			// displays the bounding boxes of all view models and optionally the index
extern idCVar r_showTexturePolarity;		// shade triangles by texture area polarity
extern idCVar r_showTangentSpace;			// shade triangles by tangent space
extern idCVar r_showDominantTri;			// draw lines from vertexes to center of dominant triangles
extern idCVar r_showTextureVectors;			// draw each triangles texture (tangent) vectors
extern idCVar r_showLights;					// 1 = print light info, 2 = also draw volumes
extern idCVar r_showLightCount;				// colors surfaces based on light count
extern idCVar r_showShadows;				// visualize the stencil shadow volumes
extern idCVar r_showLightScissors;			// show light scissor rectangles
extern idCVar r_showMemory;					// print frame memory utilization
extern idCVar r_showCull;					// report sphere and box culling stats
extern idCVar r_showAddModel;				// report stats from tr_addModel
extern idCVar r_showSurfaces;				// report surface/light/shadow counts
extern idCVar r_showPrimitives;				// report vertex/index/draw counts
extern idCVar r_showPortals;				// draw portal outlines in color based on passed / not passed
extern idCVar r_showSkel;					// draw the skeleton when model animates
extern idCVar r_showOverDraw;				// show overdraw
// RB begin
extern idCVar r_showShadowMaps;
extern idCVar r_showShadowMapLODs;
// RB end
extern idCVar r_jointNameScale;				// size of joint names when r_showskel is set to 1
extern idCVar r_jointNameOffset;			// offset of joint names when r_showskel is set to 1

extern idCVar r_testGamma;					// draw a grid pattern to test gamma levels
extern idCVar r_testGammaBias;				// draw a grid pattern to test gamma levels

extern idCVar r_singleLight;				// suppress all but one light
extern idCVar r_singleEntity;				// suppress all but one entity
extern idCVar r_singleEnvprobe;				// suppress all but one envprobe
extern idCVar r_singleArea;					// only draw the portal area the view is actually in
extern idCVar r_singleSurface;				// suppress all but one surface on each entity

extern idCVar r_orderIndexes;				// perform index reorganization to optimize vertex use

extern idCVar r_debugLineDepthTest;			// perform depth test on debug lines
extern idCVar r_debugLineWidth;				// width of debug lines
extern idCVar r_debugArrowStep;				// step size of arrow cone line rotation in degrees
extern idCVar r_debugPolygonFilled;

extern idCVar r_materialOverride;			// override all materials

extern idCVar r_debugRenderToTexture;

extern idCVar stereoRender_enable;
extern idCVar stereoRender_deGhost;			// subtract from opposite eye to reduce ghosting

// RB begin
extern idCVar r_useGPUSkinning;

extern idCVar r_shadowMapAtlasSize;
extern idCVar r_shadowMapFrustumFOV;
extern idCVar r_shadowMapSingleSide;
extern idCVar r_shadowMapImageSize;
extern idCVar r_shadowMapJitterScale;
//extern idCVar r_shadowMapBiasScale;
extern idCVar r_shadowMapRandomizeJitter;
// ---- TRACK J ( WP-J17 ): the shadow filter's per-frame rotation ( r_shadowMapRandomizeJitter's frameCount % 64 ) only in a
// view whose projection takes TAA's jitter: TAA averages the rotation into a smooth penumbra; without TAA it would boil, so
// the rotation is held still ( the owner's "fold them in", 2026-11-28 ). With TAA running, and in every capture ( probe and
// light-grid bakes, which take no jitter ), as before ( phase B, the Fable review's 9 ) ----
ID_INLINE bool R_ShadowFilterRotates( const viewDef_t* viewDef )
{
	return r_shadowMapRandomizeJitter.GetBool() && viewDef != NULL && ( viewDef->taaJittered || ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) );
}
// ---- END TRACK J ----
extern idCVar r_bakeClearEmptyFaceDepth;		//puncho - concurrency D14
extern idCVar r_shadowMapSamples;
extern idCVar r_dynamicShadowMaxSize;
extern idCVar r_dynamicShadowSamples;
// ---- MS ( S-b1 EXT ) ----
extern idCVar r_shadingExtForce;
// ---- END MS ----
extern idCVar r_shadowMapSplits;
extern idCVar r_shadowMapSplitWeight;
extern idCVar r_shadowMapSplitFar;
extern idCVar r_shadowMapLodScale;
extern idCVar r_shadowMapLodBias;
extern idCVar r_shadowMapPolygonFactor;
extern idCVar r_dxShadowMapPolygonOffset;
extern idCVar r_vkShadowMapPolygonOffset;
extern idCVar r_shadowMapOccluderFacing;
extern idCVar r_shadowMapRegularDepthBiasScale;
extern idCVar r_shadowMapSunDepthBiasScale;

extern idCVar r_hdrKey;
extern idCVar r_hdrDebug;

extern idCVar r_ldrContrastThreshold;
extern idCVar r_ldrContrastOffset;

extern idCVar r_forceAmbient;

extern idCVar r_useSSAO;
extern idCVar r_gtaoBentNormal;
extern idCVar r_decalNormals;
extern idCVar r_decalNormalsStrength;
extern idCVar r_coneSpecularAO;
extern idCVar r_ssrFogAttenuate;
extern idCVar r_ppr;
extern idCVar r_pprMaxPlanes;
extern idCVar r_pprPlanarEpsilon;
extern idCVar r_pprDebug;
extern idCVar r_dualLayerPbr;
extern idCVar r_decalBrushBlend;
extern idCVar r_slotMode;
extern idCVar r_materialSlots;		// WP-BC7-SLOTS ( Stage 2 )
extern idCVar r_pomMaxSteps;
extern idCVar r_pomShadow;
extern idCVar r_caustics;
extern idCVar r_causticsScale;
extern idCVar r_causticsLights;
extern idCVar r_causticsDebug;
extern idCVar r_sss;
extern idCVar r_transmission;
extern idCVar r_sssDebug;
extern idCVar r_transmissionDebug;
extern idCVar r_refract;
extern idCVar r_refractFrost;
extern idCVar r_refractDispersion;
extern idCVar r_refractDebug;
extern idCVar r_heroMirrors;
extern idCVar r_glassPbr;
extern idCVar r_glassEnvBoost;
extern idCVar r_glassEnvContrast;
extern idCVar r_glassSpecBoost;
extern idCVar r_glassDustStrength;
extern idCVar r_glassWaveAmp;
extern idCVar r_glassRefractScale;
extern idCVar r_glassVolumeStrength;
extern idCVar r_glassDebug;
extern idCVar r_mirrorMaxRes;
extern idCVar r_particleOIT;
extern idCVar r_particleOITDebug;
extern idCVar r_particleOITHalfRes;
extern idCVar r_useForwardLists;
extern idCVar r_ssaoDebug;
extern idCVar r_useHierarchicalDepthBuffer;

// ---- TRACK T ( WP-T1 ) ----
extern idCVar r_softParticles;
extern idCVar r_softParticlesDistance;
extern idCVar r_softParticlesDebug;
// ---- END TRACK T ----
// ---- TRACK T ( WP-T2 ) ----
extern idCVar r_softParticlesNearStart;
extern idCVar r_softParticlesNearLength;
extern idCVar r_softParticlesNearCull;
// ---- END TRACK T ----

extern idCVar r_pbrDebug;
extern idCVar r_showViewEnvprobes;
extern idCVar r_showLightGrid;				// show Quake 3 style light grid points

extern idCVar r_useLightGrid;
// ---- TRACK J ( WP-J8 ) ----
extern idCVar r_probeNormalize;
extern idCVar r_ambientMultiBounce;
// ---- END TRACK J ----
// ---- TRACK J ( WP-J35 ) ----
extern idCVar r_probeReflectionDim;
// ---- END TRACK J ----
// ---- WP-RR1 ----
extern idCVar r_ssrWeightFix;
extern idCVar r_iblSpecularScale;
extern idCVar r_specularScale;
extern idCVar r_roughnessScale;
extern idCVar r_probeContactFloor;
extern idCVar r_pbrStatusOverrides;
// ---- END WP-RR1 ----
// ---- WP-RR10: Dual-Phase FLOWMAP + Sludge & Dual Ellipsoid Gore Cutouts ----
extern idCVar r_flowMap;
extern idCVar r_woundCutouts;
// ---- END WP-RR10 ----
// ---- WP-R1 / WP-R2 ( Wave 1B ) ----
extern idCVar r_probeSpecularCullThreshold;
extern idCVar r_probeRoughMarchCap;
extern idCVar r_shHemisphereOcclusion;
extern idCVar r_lightGridConeSteer;
// ---- END WP-R1 / WP-R2 ----
// ---- WP-G2 ( Track G-Core ) ----
extern idCVar r_staticModelBlocks;
extern idCVar r_sortModelSurfaces;
extern idCVar r_shadowModelLodBias;
// ---- END WP-G2 ----
// ---- WP-E1 ( Wave 2C ) ----
extern idCVar r_emissiveScale;
extern idCVar r_bakeEmissiveScale;
extern idCVar r_particleEmissiveScale;
extern idCVar r_projectileEmissiveScale;
// ---- END WP-E1 ----
// ---- MS ( S1 ) ----
extern idCVar r_diffuseModel;
extern idCVar r_diffuseOrenNayarScale;
extern idCVar r_diffuseMinnaertK;
extern idCVar r_diffuseChanRetro;
extern idCVar r_diffuseBurleyRenorm;
// ---- END MS ----
// ---- MS ( S-b2 BUMP ) ----
extern idCVar r_normalContrastScale;
// ---- END MS ----
// ---- MS ( S-b2 BEND ) ----
extern idCVar r_horizonBendStrength;
extern idCVar r_horizonBendOffset;
// ---- END MS ----
// ---- MS ( S2 ) ----
extern idCVar r_lightFacingGate;
// ---- END MS ----
// ---- MS ( S3 ) ----
extern idCVar r_diffuseSpecularShare;
// ---- END MS ----
// ---- MS ( T1 ) ----
extern idCVar r_specularAA;
extern idCVar r_specularAAStrength;
// ---- END MS ----
// ---- MS ( A2 ) ----
extern idCVar r_anisotropicSpecular;
// ---- END MS ----

extern idCVar r_exposure;
extern idCVar r_tonemapCurve;
extern idCVar r_tonemapAgxPower;
extern idCVar r_tonemapAgxSat;

// ---- WP-J1: one exposure ( the eye-adaptation routine is removed at the owner's word: "Just the one value for the
// exposure default, but effects can modify it as a part of their chain" ) ----
// The adapted luminance the removed routine always settled at, to the bit. The tonemap pass writes it once into its
// 4-byte exposure buffer, which the tonemap draw and the bloom's first passes read as before, and every fallback
// field that stood for r_hdrMinLuminance or r_hdrMaxLuminance carries it, so the scale they form is today's
static const float TONEMAP_ADAPTED_LUMINANCE = 0.5f;
// The exposure scale a view's tonemap and its bloom take: exp2( r_exposure + s ), where s is the view's
// renderView_t::exposureStops for the main view and 0 for every other view ( whose picture reaches the screen through
// the main view's frame ). s is held to -10 ... 4 stops; a NaN or an infinity counts as 0
float R_ViewExposureScale( const viewDef_t* viewDef );
// ---- END WP-J1 ----

extern idCVar r_useSSR;
extern idCVar r_ssrJitter;
extern idCVar r_ssrMaxDistance;
extern idCVar r_ssrMaxSteps;
extern idCVar r_ssrStride;
extern idCVar r_ssrZThickness;

extern idCVar r_useTemporalAA;
extern idCVar r_taaJitter;
extern idCVar r_taaEnableHistoryClamping;
extern idCVar r_taaClampingFactor;
extern idCVar r_taaNewFrameWeight;
extern idCVar r_taaMaxRadiance;
extern idCVar r_taaMotionVectors;
extern idCVar r_objectMotionVectors;
// ---- TAA REPAIR ----
extern idCVar r_taaClampCenter;
extern idCVar r_taaMotionFrameWeight;
extern idCVar r_taaHistoryTaps;
extern idCVar r_taaSharpen;
// ---- END TAA REPAIR ----

extern idCVar r_useFilmicPostFX;
// ---- WP-J3: the film finish's three parts ( the tonemap's FINISH programs ) ----
extern idCVar r_filmGrain;
extern idCVar r_filmicResponse;
extern idCVar r_outputDither;
// ---- END WP-J3 ----
extern idCVar r_useCRTPostFX;
extern idCVar r_crtCurvature;
extern idCVar r_crtVignette;

extern idCVar r_useMaskedOcclusionCulling;

enum RenderMode
{
	RENDERMODE_DOOM,
	RENDERMODE_2BIT,
	RENDERMODE_2BIT_HIGHRES,
	RENDERMODE_C64,
	RENDERMODE_C64_HIGHRES,
	RENDERMODE_CPC,
	RENDERMODE_CPC_HIGHRES,
	RENDERMODE_GENESIS,
	RENDERMODE_GENESIS_HIGHRES,
	RENDERMODE_PSX,
};

extern idCVar r_retroDitherScale;

extern idCVar r_renderMode;
extern idCVar image_pixelLook;

extern idCVar r_psxVertexJitter;
extern idCVar r_psxAffineTextures;
// RB end

/*
====================================================================

INITIALIZATION

====================================================================
*/

bool R_UsePixelatedLook();

bool R_UseTemporalAA();

// ---- TRACK J ( WP-J17 ): MSAA ( RenderSystem_init.cpp ). The front end decides the frame's count with its supersampling
// ( 1: none; 2, 4, 8 at r_antiAliasing 3 and 4, lowered to what the device makes ) and writes it into the frame's first
// command; the back end holds it ( R_MsaaSetHeld ) and makes the main view's multisampled targets for it in
// Framebuffer::ResizeFramebuffers ( R_MsaaTargetsMade ), again wherever the two differ ( R_MsaaTargetsStale ) ----
extern idCVar r_msaa;
extern idCVar r_msaaAlphaToCoverage;
extern idCVar r_windSway;
extern idCVar r_ssrFuseResolve;
extern idCVar r_rayTracing;
extern idCVar r_ssrRtFallback;
extern idCVar r_ssrRtMaxRoughness;
extern idCVar r_ssrRtConfThreshold;
extern idCVar r_ssrRtDebug;
extern idCVar r_glowRectOptimize;
int R_MsaaFrameInUse();				// the front end's count for the frame being built
int R_MsaaHeldSamples();			// the back end's: what the targets are to be made for
bool R_MsaaSetHeld( const int samples );		// true where that changed
void R_MsaaTargetsMade( const int samples );
bool R_MsaaTargetsStale();
void R_MsaaResetHeld();				// Framebuffer::Shutdown: decided again when the targets are made next
// ---- END TRACK J ----
// ---- TRACK J ( WP-J32 ): supersampling ( RenderSystem_init.cpp ) ----
extern idCVar r_supersample;
extern idCVar r_supersampleMaxPixels;
// the method supersamples: r_antiAliasing 1 ( SSAA; WP-J17: Yes is MSAA + TAA ), the Doom 3 render mode, r_supersample above 1
bool R_UseSupersampling();
// the factor in quarters lowered a quarter at a time until the render size of a window this size fits the cap
int R_SupersampleCapQuarters( const int windowWidth, const int windowHeight, const int quarters );
// the front end: the frame's factor, whether TAA's images take it and the window size it is capped for, into tr and the
// frame's first command; prints a line when the factor or the method in use changes. FrameDecide where the frame's
// commands start; FrameRefresh at each RenderScene, which decides again at the frame's first one where the window or a
// cvar changed since, so the views and the command carry one value for the size the views are built at
void R_SupersampleFrameDecide();
void R_SupersampleFrameRefresh();
// what the frame being built uses ( tr's ), for the front end's thread ( the console's frame overlay )
void R_SupersampleFrameInUse( int& quarters, bool& taa );
// what the back end's images are made for: the factor of the frame it draws, set at the frame's head, and the window size
// that factor was capped for. Read by every image generator ( start-up, reloadImages and vid_restart run outside a
// frame's commands ); reset to "not decided" by Framebuffer::Shutdown
void R_SupersampleHeld( int& quarters, bool& taa );
bool R_SupersampleSetHeld( const int quarters, const bool taa, const int windowWidth, const int windowHeight );
void R_SupersampleResetHeld();
// Framebuffer::ResizeFramebuffers says the images are made for what is held; the frame's head asks whether they still are
void R_SupersampleImagesMade();
bool R_SupersampleImagesStale();
// the size an image generator makes a scene image: the render size of what is held ( no cap of its own: the held factor
// was capped for its window size ); the window's at factor 1, and a TAA image the window's where TAA does not take it
void R_SupersampleImageSize( const bool taaImage, int& width, int& height );
// TAA runs in this view only where its images are at the view's size ( a frame's commands may name the method before the
// cvar changed it )
bool R_SupersampleTaaFits( const viewDef_t* viewDef );
// whether TAA runs in this view: in a scaled view what its frame decided ( the images' ), in every other view
// R_UseTemporalAA as before. The back end draws a frame while the cvars may already say the next frame's
bool R_SupersampleViewTaa( const viewDef_t* viewDef );
// the number TAA's sharpening is multiplied by in a view of this factor ( a look value )
float R_SupersampleSharpenScale( const float factor );
// what the last main view kept on the screen, for supersampleInfo ( the kept sizes' gate ): the light-list tiles, the
// occlusion culler's buffer, the fog's grid; subviews and captures are not noted
void R_SupersampleNoteTiles( const viewDef_t* viewDef, const int tileSize, const int tilesX, const int tilesY );
void R_SupersampleNoteCuller( const viewDef_t* viewDef, const int width, const int height );
void R_SupersampleNoteFog( const viewDef_t* viewDef, const int columnPixels, const int gridWidth, const int gridHeight, const int slices );
// the notes above are written by the front end's and the back end's threads; the frame's swap, with both still, makes them
// what supersampleInfo prints
void R_SupersampleLatchNotes();
// the first copies of the screen the views above factor 1 made and skipped: the last frame's and all since start-up
// ( RenderBackend.cpp )
void R_SupersampleFirstCopies( int lastFrame[2], int64 total[2] );
// the scene's copy of the screen at the render size and its framebuffer, made at the first copy that needs it and freed
// with the images it is sized by ( Framebuffer_NVRHI.cpp ); NULL where the device could not make it
class Framebuffer* R_SupersampleSceneCopy();
// the back end forgets an image it may still hold as bound ( a texture unit of the draw state and of the state before ),
// before the image is purged or deleted; the units take _currentRender ( RenderBackend_NVRHI.cpp )
void R_ForgetBoundImage( idImage* image );
// ---- END TRACK J ----
// ---- TRACK K ( review K-b, stage 2, 4 ): the portal sky's own picture ( _portalSkyRender, _currentRender's form ) and its
// framebuffer, made at the first capture of a portal sky; purged with the images it is sized by ( a resize, vid_restart ),
// deleted at Shutdown ( Framebuffer_NVRHI.cpp ). NULL where the device could not make it ----
class Framebuffer* R_PortalSkyCopy();
void R_PortalSkyFree( bool deleteImage );
class Framebuffer* R_SmaaBlendFBO();
void R_SmaaBlendFree( bool deleteImage );
// ---- TRACK K end ----
// ---- TRACK J ( WP-J28 ) ----
// whether a light-grid atlas was reloaded since the last time asked ( RenderWorld_lightgrid.cpp ); the back end drops the
// binding sets that still hold the old textures ( RenderBackend_NVRHI.cpp )
bool R_TakeLightGridReloadFlag();
// ---- END TRACK J ----

bool R_UseHiZ();

// ---- TRACK T ( WP-T1 ) ----
ID_INLINE int R_SoftParticleBlendRule( const uint64 stateBits )
{
	if( ( stateBits & GLS_BLENDOP_BITS ) != GLS_BLENDOP_ADD )
	{
		return -1;
	}
	if( ( stateBits & ( GLS_REDMASK | GLS_GREENMASK | GLS_BLUEMASK ) ) != 0 )
	{
		return -1;
	}
	const uint64 src = stateBits & GLS_SRCBLEND_BITS;
	const uint64 dst = stateBits & GLS_DSTBLEND_BITS;
	if( src == GLS_SRCBLEND_SRC_ALPHA && ( dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA || dst == GLS_DSTBLEND_ONE ) )
	{
		return 0;	// alpha *= f
	}
	if( ( src == GLS_SRCBLEND_ZERO || src == GLS_SRCBLEND_ONE ) && dst == GLS_DSTBLEND_ONE_MINUS_SRC_COLOR )
	{
		return 1;	// rgb *= f: the darkening ( dst x ( 1 - src ) ) and screen ( src + dst x ( 1 - src ) ) smokes, dst at f = 0 ( review Fable F6 )
	}
	if( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ONE )
	{
		return 1;	// rgb *= f
	}
	if( ( src == GLS_SRCBLEND_DST_COLOR && dst == GLS_DSTBLEND_ZERO ) || ( src == GLS_SRCBLEND_ZERO && dst == GLS_DSTBLEND_SRC_COLOR ) )
	{
		return 2;	// lerp( 1, rgb, f )
	}
	if( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA )
	{
		return 3;	// rgba *= f
	}
	return -1;
}

ID_INLINE bool R_SoftParticleDepthTarget( const viewDef_t* viewDef )
{
	return viewDef != NULL && viewDef->viewEntitys != NULL && !viewDef->is2Dgui
		   && !( viewDef->renderView.rdflags & RDF_IRRADIANCE )
		   && viewDef->targetRender == NULL && !viewDef->isObliqueProjection;
}
// a material that can draw at least one stage soft: translucent, not noSoftParticle, and an ambient stage with no program,
// no texgen, no cinematic and a blend with a soft rule ( the back end's per-stage test in DrawShaderPasses )
ID_INLINE bool R_MaterialHasSoftStage( const idMaterial* shader )
{
	if( shader == NULL || shader->Coverage() != MC_TRANSLUCENT || shader->NoSoftParticle() )
	{
		return false;
	}
	for( int i = 0; i < shader->GetNumStages(); i++ )
	{
		const shaderStage_t* s = shader->GetStage( i );
		if( s->lighting == SL_AMBIENT && s->newStage == NULL && s->texture.cinematic == NULL
			&& s->texture.texgen == TG_EXPLICIT && R_SoftParticleBlendRule( s->drawStateBits ) >= 0 )
		{
			return true;
		}
	}
	return false;
}
// ---- END TRACK T ----

// ---- TRACK T ( WP-T2 ) ----
// True when every stage of the material can take the soft-particle fade, so a whole surface of it may be culled
// against the near-camera zero zone. Mirrors what the back end's stage loop accepts ( WP-T1 ) plus the material's
// own "noSoftParticle" opt-out. A stage that passes the glow gate is left out too: culling the surface would change
// the bloom gate's state ( the view's first glow stage clears the glow mask, and the style slots depend on it ).
ID_INLINE bool R_MaterialAllStagesSoft( const idMaterial* shader )
{
	if( shader == NULL || shader->NoSoftParticle() || shader->GetNumStages() <= 0
		|| shader->HasGui() || shader->Deform() != DFRM_NONE || shader->ReceivesLighting()
		|| shader->GetSort() >= SS_POST_PROCESS || shader->Coverage() != MC_TRANSLUCENT )
	{
		return false;
	}
	for( int i = 0; i < shader->GetNumStages(); i++ )
	{
		const shaderStage_t* s = shader->GetStage( i );
		if( s->lighting != SL_AMBIENT || s->newStage != NULL || s->texture.cinematic != NULL
			|| s->texture.texgen != TG_EXPLICIT || s->stencilStage != NULL || s->glowMark != GLOW_MARK_NONE
			|| R_SoftParticleBlendRule( s->drawStateBits ) < 0 )
		{
			return false;
		}
	}
	return true;
}

// Decides whether the near-camera cull applies to this surface, and hands back the numbers it needs: the entity's
// depth along the view's forward axis, the forward axis in entity space, and the depth under which a quad is fully
// faded out. It takes the VIEW ENTITY because that is what the back end's hardness test reads ( weaponDepthHack /
// modelDepthHack ), so a culled surface is always one that would have drawn with a zero fade.
ID_INLINE bool R_SoftParticleNearCullSetup( const viewEntity_t* space, const renderEntity_t* renderEntity, const viewDef_t* viewDef,
											const idMaterial* material, float& outBaseDepth, idVec3& outLocalForward, float& outThreshold )
{
	if( viewDef == NULL || !viewDef->softParticles || !r_softParticlesNearCull.GetBool() || viewDef->softParticlesDebug != 0 )
	{
		return false;	// the debug views draw every quad, culled or not
	}
	// the view's own copies, not the cvars: with com_smp the front end of frame N + 1 runs beside the back end of
	// frame N, and the cull and the fade must read the same numbers ( R_RenderView set them for this view )
	const float nearStart = viewDef->softParticlesNearStart;
	const float nearLen = viewDef->softParticlesNearLength;
	if( nearLen <= 0.0f || nearStart <= 1e-3f )
	{
		return false;
	}
	if( space == NULL || space->weaponDepthHack || space->modelDepthHack != 0.0f || space->isGuiSurface )
	{
		return false;
	}
	// no cull in a multisampled main view: there the pixel shader runs at the pixel centre, and for a partly covered edge
	// pixel of a thin or edge-on quad that centre lies far outside the quad, where the view depth ( not affine in screen
	// space ) is extrapolated past every corner, so a quad with all corners in the zero zone can still draw a faint edge
	// ( reviews O-F3, Fable F4 ). Without MSAA a shaded pixel's centre lies inside its triangle, and the corners bound it
	if( viewDef->isMainView && !viewDef->isSubview && globalFramebuffers.msaaSamples > 1 )
	{
		return false;
	}
	if( !R_SoftParticleDepthTarget( viewDef ) || !R_MaterialAllStagesSoft( material ) )
	{
		return false;
	}
	const idVec3d delta = idVec3d( renderEntity->origin ) - idVec3d( viewDef->renderView.vieworg );
	const idVec3& fwd = viewDef->renderView.viewaxis[0];
	outBaseDepth = ( float )( delta.x * fwd.x + delta.y * fwd.y + delta.z * fwd.z );
	renderEntity->axis.ProjectVector( fwd, outLocalForward );
	// 0.05 units: the CPU's double-precision depth and the GPU's float clip w differ by up to about 1e-2 at world
	// coordinates of 1e5 with r_cameraRelative 0; a quad in this band draws with a fade of 0 anyway
	outThreshold = nearStart - 0.05f;
	return true;
}

// True when no pixel of one particle quad can have a near fade above 0: the view depth is affine in the model position, so on
// the quad it lies between the corners' least and greatest depth, and without MSAA every shaded pixel's centre lies on the
// quad ( R_SoftParticleNearCullSetup refuses multisampled views )
ID_INLINE bool R_SoftParticleQuadInZeroZone( const idDrawVert* corner, float baseDepth, const idVec3& localForward, float threshold )
{
	const float d0 = baseDepth + ( corner[0].xyz * localForward );
	const float d1 = baseDepth + ( corner[1].xyz * localForward );
	const float d2 = baseDepth + ( corner[2].xyz * localForward );
	const float d3 = baseDepth + ( corner[3].xyz * localForward );
	return Max( Max( d0, d1 ), Max( d2, d3 ) ) <= threshold;
}

// Compacts surviving 4-vertex quads in-place inside [quads, quads + createdVerts); returns kept vert count and increments culledQuads.
ID_INLINE int R_SoftParticleCullNearQuads( idDrawVert* quads, int createdVerts, float baseDepth, const idVec3& localForward, float threshold, int& culledQuads )
{
	int kept = 0;
	for( int q = 0; q + 3 < createdVerts; q += 4 )
	{
		if( R_SoftParticleQuadInZeroZone( quads + q, baseDepth, localForward, threshold ) )
		{
			culledQuads++;
			continue;
		}
		if( kept != q )
		{
			memcpy( quads + kept, quads + q, 4 * sizeof( idDrawVert ) );
		}
		kept += 4;
	}
	return kept;
}
// ---- END TRACK T ----

int R_MsaaLastDrawnSamples();			// TRACK J ( WP-J17 ): the count the last main view drew with

void R_SetNewMode( const bool fullInit );

void R_SetColorMappings();

void R_ScreenShot_f( const idCmdArgs& args );

/*
====================================================================

NVRHI helpers

====================================================================
*/
bool R_ReadPixelsRGB8( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, const char* fullname );
bool R_ReadPixelsRGB16F( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, byte** pic, int picWidth, int picHeight );
bool R_ReadProbeColorAndDepthRGB16F(nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* colorTexture, nvrhi::ITexture* depthTexture, byte** colorPic, byte** depthPic, int picWidth, int picHeight);

//puncho start - concurrency TB0 ( RenderSystem_init.cpp ): a bake's context. R_BakeBegin saves the switches a bake
// changes, forces the shadow jitter off, builds the half table unless exactHalf and sets tr.bake. R_BakeStage adds the
// time since 'since' to a stage and returns now. R_BakeEnd restores every saved switch, prints the stages and frees
// the tables, also those a command built and handed to the context
bakeContext_t*	R_BakeBegin( bool exactHalf );
void			R_BakeRestoreCaptureSwitches( const bakeContext_t* bake );
uint64			R_BakeStage( bakeContext_t* bake, bakeStage_t stage, uint64 since );
void			R_BakeEnd( bool printStages );

// ---- TRACK J ( WP-J33 ) ----
// RB-4 ( owner, 2026-11-28 ): a light-grid capture lights at LIGHTGRID_BAKE_LIGHT_SCALE, not at the baking machine's
// r_lightScale, so a grid does not depend on who baked it ( the same bytes at the default 3 ). So does a probe capture with
// bounce ( WP-J34's RDF_PROBECAPTURE, the integration of 2026-12-03 ). Every other view, a noBounce probe bake's included,
// takes r_lightScale. Read by the interaction pass, RENDERPARM_OVERBRIGHT and the view's light records
static const float LIGHTGRID_BAKE_LIGHT_SCALE = 3.0f;
float			R_LightScaleForView( const viewDef_t* viewDef );
// ---- END TRACK J ----

// RA2-01/02/04: R_BakeEnd is the one cleanup. It first quiets both bake job lists ( a list with jobs added and not
// submitted is submitted, so Wait empties it ), then releases every job a bake left ( R_FreeLightGridJobs,
// R_FreeEnvprobeJobs: faces, outputs, parms ), the probe in capture, the staging textures and the tables, and restores
// every setting the bake changed. R_BakeEndAfterError runs it for a bake an error unwound ( idCommonLocal::Frame's catch )
void			R_BakeEndAfterError();
void			R_FreeLightGridJobs();
void			R_FreeEnvprobeJobs();

// RA2-06: the readbacks a bake makes, with its timers and its half table; R_ReadPixelsRGB16F and
// R_ReadProbeColorAndDepthRGB16F stay today's code for everything else
bool			R_ReadPixelsRGB16FInBake( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, byte** pic, int picWidth, int picHeight, bakeContext_t* bake );
bool			R_ReadProbeColorAndDepthRGB16FInBake( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* colorTexture, nvrhi::ITexture* depthTexture, byte** colorPic, byte** depthPic, int picWidth, int picHeight, bakeContext_t* bake );

// TB3a ( bakeLightGrids fastReadback ), inside a bake only: R_CopyCaptureFaceRGB16F records and executes the copy of an
// RGBA16F capture target into the bake's staging texture for one face ( 0 to 5 ) and returns without waiting; after the
// sixth, R_MapCaptureFacesRGB16F waits once for all six copies, then maps the six in face order without waiting, and
// gives each face what R_ReadPixelsRGB16F would have given it
void			R_CopyCaptureFaceRGB16F( nvrhi::IDevice* device, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, int face );
void			R_MapCaptureFacesRGB16F( nvrhi::IDevice* device, byte* pics[6], int picWidth, int picHeight );
//puncho end

/*
====================================================================

IMPLEMENTATION SPECIFIC FUNCTIONS

====================================================================
*/

struct vidMode_t
{
	int width;
	int height;
	int displayHz;

	// RB begin
	vidMode_t()
	{
		width = SCREEN_WIDTH;
		height = SCREEN_HEIGHT;
		displayHz = 60;
	}

	vidMode_t( int width, int height, int displayHz ) :
		width( width ), height( height ), displayHz( displayHz ) {}
	// RB end

	bool operator==( const vidMode_t& a )
	{
		return a.width == width && a.height == height && a.displayHz == displayHz;
	}
};

// the number of displays can be found by itterating this until it returns false
// displayNum is the 0 based value passed to EnumDisplayDevices(), you must add
// 1 to this to get an r_fullScreen value.
bool R_GetModeListForDisplay( const int displayNum, idList<vidMode_t>& modeList );

struct glimpParms_t
{
	int			x;				// ignored in fullscreen
	int			y;				// ignored in fullscreen
	int			width;
	int			height;
	int			fullScreen;		// 0 = windowed, otherwise 1 based monitor number to go full screen on
	// -1 = borderless window for spanning multiple displays
	bool		startMaximized = false;
	int			displayHz;
	int			multiSamples;
};

// Eric: If on Linux using Vulkan use the sdl_vkimp.cpp methods
// SRS - Generalized Vulkan SDL platform
#if defined( VULKAN_USE_PLATFORM_SDL )
#include <vector>

#define CLAMP(x, lo, hi)    ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
// Helper function for using SDL2 and Vulkan on Linux.
std::vector<const char*> get_required_extensions();

// DG: R_GetModeListForDisplay is called before GLimp_Init(), but SDL needs SDL_Init() first.
// So add PreInit for platforms that need it, others can just stub it.
void		VKimp_PreInit();

// If the desired mode can't be set satisfactorily, false will be returned.
// If succesful, sets glConfig.nativeScreenWidth, glConfig.nativeScreenHeight, and glConfig.pixelAspect
// The renderer will then reset the glimpParms to "safe mode" of 640x480
// fullscreen and try again.  If that also fails, the error will be fatal.
bool		VKimp_Init( glimpParms_t parms );

// will set up gl up with the new parms
bool		VKimp_SetScreenParms( glimpParms_t parms );

// Destroys the rendering context, closes the window, resets the resolution,
// and resets the gamma ramps.  SRS - Optionally shuts down SDL for quit.
void		VKimp_Shutdown( bool shutdownSDL );

// Sets the hardware gamma ramps for gamma and brightness adjustment.
// These are now taken as 16 bit values, so we can take full advantage
// of dacs with >8 bits of precision
void		VKimp_SetGamma( unsigned short red[256],
							unsigned short green[256],
							unsigned short blue[256] );
#else
// DG: R_GetModeListForDisplay is called before GLimp_Init(), but SDL needs SDL_Init() first.
// So add PreInit for platforms that need it, others can just stub it.
void		GLimp_PreInit();

// If the desired mode can't be set satisfactorily, false will be returned.
// If succesful, sets glConfig.nativeScreenWidth, glConfig.nativeScreenHeight, and glConfig.pixelAspect
// The renderer will then reset the glimpParms to "safe mode" of 640x480
// fullscreen and try again.  If that also fails, the error will be fatal.
bool		GLimp_Init( glimpParms_t parms );

// will set up gl up with the new parms
bool		GLimp_SetScreenParms( glimpParms_t parms );

// Destroys the rendering context, closes the window, resets the resolution,
// and resets the gamma ramps.
void		GLimp_Shutdown();

// Sets the hardware gamma ramps for gamma and brightness adjustment.
// These are now taken as 16 bit values, so we can take full advantage
// of dacs with >8 bits of precision
void		GLimp_SetGamma( unsigned short red[256],
							unsigned short green[256],
							unsigned short blue[256] );

#endif

/*
============================================================

RENDERWORLD_DEFS

============================================================
*/

void R_DeriveEntityData( idRenderEntityLocal* def );
void R_CreateEntityRefs( idRenderEntityLocal* def );
void R_FreeEntityDefDerivedData( idRenderEntityLocal* def, bool keepDecals, bool keepCachedDynamicModel );
void R_FreeEntityDefCachedDynamicModel( idRenderEntityLocal* def );
void R_FreeEntityDefDecals( idRenderEntityLocal* def );
void R_FreeEntityDefOverlay( idRenderEntityLocal* def );
void R_FreeEntityDefFadedDecals( idRenderEntityLocal* def, int time );

// RB: for dmap
void R_DeriveLightData( idRenderLightLocal* light );
//puncho start - EC-02: a spot's shadow projection from the culling apex's inverse frame; in
// RenderWorld_defs.cpp, called by R_DeriveLightData and by le_selfTest ( RV2-EL-01: a renderer
// function, so declared here and not in the public Emitter.h )
void R_EmitterSpotShadowProject( const emitterData_t& em, float range, float pullBack, const idRenderMatrix& inverseApexMatrix, idRenderMatrix& shadowProject );
bool R_ComputeTightEmitterSpotLocalBounds( const idRenderLightLocal* light, idBounds& outLocalBounds );
//puncho end

// Called by the editor and dmap to operate on light volumes
void R_RenderLightFrustum( const renderLight_t& renderLight, idPlane lightFrustum[6] );

srfTriangles_t* R_PolytopeSurface( int numPlanes, const idPlane* planes, idWinding** windings );

void R_CreateEnvprobeRefs( RenderEnvprobeLocal* probe );
void R_FreeEnvprobeDefDerivedData( RenderEnvprobeLocal* probe );

// RB end
void R_CreateLightRefs( idRenderLightLocal* light );
void R_FreeLightDefDerivedData( idRenderLightLocal* light );

void R_FreeDerivedData();
void R_ReCreateWorldReferences();
void R_CheckForEntityDefsUsingModel( idRenderModel* model );
void R_ModulateLights_f( const idCmdArgs& args );

/*
============================================================

RENDERWORLD_PORTALS

============================================================
*/

// Pure visibility math; safe in a light job. Bounds and eye are absolute map coordinates.
struct mocNearCamera_t
{
	idVec3	localEye;
	idVec3	localReach;
	idVec3	invPerpScale;
	float	determinant;
	bool	degenerate;
};

float R_MocNearRadius( const viewDef_t* view );
void R_MocNearCamera( const idVec3& origin, const idMat3& axis, const idVec3& vieworg, float nearRadius, mocNearCamera_t& out );
bool R_MocBoxNearCamera( const idBounds& bounds, const mocNearCamera_t& cam );
bool R_MocNearBounds( const idBounds& bounds, const idVec3& origin, const idMat3& axis, const viewDef_t* view );
#if defined(USE_INTRINSICS_SSE)
bool R_MocTestBox( const idRenderMatrix& boxToClip, const idVec4* cubeVerts, const idBounds& localBounds,
				   const idScreenRect& scissorRect, int viewWidth, int viewHeight, float zNear,
				   float axisDet, unsigned int mocWidth, unsigned int mocHeight );
#endif
float R_ProjectedBoundsPixels( const idBounds& bounds, const viewDef_t* view );
float R_VisibilityFade( const idBounds& bounds, float maxDistance, float minPixels, const viewDef_t* view, int& reason );
bool R_CullEntityDistance( const idRenderEntityLocal* entity, const viewDef_t* view, int& reason );
viewEntity_t* R_SetEntityDefViewEntity( idRenderEntityLocal* def );
viewLight_t* R_SetLightDefViewLight( idRenderLightLocal* def );
bool R_BakeViewLight( const idRenderLightLocal* light, const renderView_t& view, float* regs, viewEmitter_t* emitter, viewLight_t* vLight, bool reference = false );	// TRACK J ( WP-J29 ): reference

// WP-RTSSR: frontend snapshot gather, payload reclamation, and backend/frontend state publication
void R_GatherSsrRtView( viewDef_t* viewDef );
void R_SsrRtReclaimFramePayloads( int smpSlot );
void R_SsrRtReclaimAllPayloads();
void R_SsrRtRequestWorldFlush();
void R_SsrRtPublish();

/*
============================================================

RENDERWORLD_ENVPROBES

============================================================
*/

void R_SampleCubeMapHDR( const idVec3& dir, int size, byte* buffers[6], float result[3], float& u, float& v );
void R_SampleCubeMapHDR16F( const idVec3& dir, int size, halfFloat_t* buffers[6], float result[3], float& u, float& v );
void R_CubeMapTexelHDR16F( const idVec3& dir, int size, int& axis, int& x, int& y );	//puncho - concurrency TB1c: the texel R_SampleCubeMapHDR16F reads
void R_BakeImageName( idStr& name );

idVec2 NormalizedOctCoord( int x, int y, const int probeSideLength );

/*
====================================================================

TR_FRONTEND_MAIN

====================================================================
*/

void R_InitFrameData();
void R_ShutdownFrameData();
void R_ToggleSmpFrame();
uint64 R_GetImageLoadBytes();
void* R_FrameAlloc( int bytes, frameAllocType_t type = FRAME_ALLOC_UNKNOWN );
void* R_ClearedFrameAlloc( int bytes, frameAllocType_t type = FRAME_ALLOC_UNKNOWN );

void* R_StaticAlloc( int bytes, const memTag_t tag = TAG_RENDER_STATIC );		// just malloc with error checking
void* R_ClearedStaticAlloc( int bytes );	// with memset
void R_StaticFree( void* data );

void R_RenderView( viewDef_t* parms );
void R_RenderPostProcess( viewDef_t* parms );

// ---- TRACK M ( WP-M1b ): placed fog volumes ( MediaVolumes.cpp ) ----
extern idCVar r_volumetricMediaVolumes;
void R_MediaVolumesCullView( viewDef_t* viewDef );				// R_RenderView, before the light records: viewDef_t::mediaView
bool R_MediaVolumesMayScatter();									// some world holds a volume that scatters, the switch on ( no view )
void R_MediaVolumesWorldFreed( class idRenderWorldLocal* world );	// idRenderWorldLocal::FreeDefs
void R_MediaGpuLayerToCore( const mediaGpuLayer_t& layer, struct mediaLayerCore_t& out );	// a view's layer as the CPU twin takes it
// WP-B1: the layered-field fog's switch ( r_fieldFog ) and its fallbacks
extern idCVar r_fieldFog;
bool R_FieldFogLayered();											// r_fieldFog, r_volumetricMediaVolumes and r_volumetricFogMedia ( Passes/VolumetricFogPass.cpp )
bool R_MediaFallbackDefs();											// r_fieldFog 0: a world holds placed volumes, drawn as V4's boxes ( a count: the back end asks it )
void R_MediaGpuLookToCore( const idVec4& look0, const idVec4& look1, struct mediaLayerCore_t& out );	// a layer's look keys as the CPU twin takes them
struct fogMedium_t;
int  R_MediaFallbackList( const viewDef_t* viewDef, fogMedium_t* out, int room, int* stamps );	// r_fieldFog 0: the view's placed volumes as V4's boxes ( front end only: review L-1 )
void R_MediaFallbackToCore( const fogMedium_t& box, struct mediaLayerCore_t& out );			// a fallback box as the CPU twin's layer ( fogProbe )
// ---- TRACK M end ----

// ---- WP-SPRITE-FX ( Stage 4 ): placeable 3D FX volumes ( FxVolumes.cpp ) ----
extern idCVar r_fxVolumes;
extern idCVar r_fxVolumesDebug;
extern idCVar r_fractalQuality;
extern idCVar r_clothQuality;
void R_FxVolumesCullView( viewDef_t* viewDef );
void R_EmitLaneAFxVolumeDrawSurfs( viewDef_t* viewDef );
void R_FxVolumesWorldFreed( class idRenderWorldLocal* world );
uint32 R_FxVolumesWorldSerial();
void R_FxVolumeSet_f( const idCmdArgs& args );
void R_ResolveEffectiveFxVolumeSpec( const renderFxVolume_t& vol, fxVolumeSpec_t& out );
// ---- END WP-SPRITE-FX ----
void R_LightFroxelPrepareView( viewDef_t* viewDef );

/*
============================================================

TR_FRONTEND_ADDLIGHTS

============================================================
*/

void R_ShadowBounds( const idBounds& modelBounds, const idBounds& lightBounds, const idVec3& lightOrigin, idBounds& shadowBounds );

ID_INLINE bool R_CullModelBoundsToLight( const idRenderLightLocal* light, const idBounds& localBounds, const idRenderMatrix& modelRenderMatrix )
{
	idRenderMatrix modelLightProject;
	idRenderMatrix::Multiply( light->baseLightProject, modelRenderMatrix, modelLightProject );
	return idRenderMatrix::CullBoundsToMVP( modelLightProject, localBounds, true );
}

//puncho start
/*
====================
R_LightUsesEmitterPath

The single authority on whether a light shades through EMEvaluate or through its falloff and
projection textures. The rpUser0 upload in RenderInteractions, the interaction phase split, the
per-light debug marker, the per-light Optick scopes and every light counter route through here, so no
tool can report a light into a bucket the shader did not use. There is no global switch.
R_AddSingleLight runs before the view light exists and passes renderLight_t::emitter directly; the
view light form tests the pointer R_AddSingleLight sets for an emitter only.
TRACK J ( WP-J26 ): an emitter at emit_texture 2 ( EMT_PICTURE ) is not on the path: it is drawn as
the texture light it was, everywhere this test decides ( the derive takes the same test ).
====================
*/
ID_INLINE bool R_LightUsesEmitterPath( const emitterData_t& emitter )
{
	return EM_ShadesAsEmitter( emitter );		// TRACK J ( WP-J26 )
}

ID_INLINE bool R_LightUsesEmitterPath( const viewLight_t* vLight )
{
	return vLight->emitter != NULL;
}
//puncho end

void R_AddLights();
void R_OptimizeViewLightsList();

/*
============================================================

TR_FRONTEND_ADDMODELS

============================================================
*/

int R_GetEntityCurrentGameTime( const idRenderEntityLocal* def, const viewDef_t* view = NULL );
bool R_EnsureEntityDefCallback( idRenderEntityLocal* def, const renderView_t* view );
void R_RunViewEntityCallbacks( viewDef_t* viewDef );
idRenderModel* R_EntityDefDynamicModel( idRenderEntityLocal* def );
void R_ClearEntityDefDynamicModel( idRenderEntityLocal* def );

// ---- WP-E3 ( Wave 2C ): per-panel emissive dials bound to world surfaces from .bproc / .map ----
struct emissivePanel_t
{
	idStr						name;
	unsigned int				geometryCRC;
	idVec3						color;
	float						scale;
	float						bake;
	bool						matched;
	idList<idVec2i, TAG_RENDER>	surfaces;		// ( areaNum, surfaceNum ) on world area models
};
// ---- END WP-E3 ----

// ---- WP-DL1 ( Wave 3D ): compile-time brush-blended func_decal projections in .proc / .bproc v6 ----
struct decalProj_t
{
	idStr						name;
	idStr						materialName;
	idVec4						sPlane;
	idVec4						tPlane;
	idVec4						farFadePlane;		// world normalized midpoint plane: abs(dot(p4, plane)) <= 1
	idVec3						projNormal;
	float						invFadeDepth;		// halfDepth / fade, or 0 for hard edge
	float						heightSharpness;
	float						opacity;
	int							decalMode;			// 0 = full, 1 = normalAO, 2 = heightPbr
	idList<idVec2i, TAG_RENDER>	surfaces;			// ( areaNum, surfaceNum ) on host world area models
	idList<idVec2i, TAG_RENDER>	fallbackSurfaces;	// ( areaNum, surfaceNum ) on discrete fallback surfaces
};

struct decalProjRuntime_t
{
	idVec4						sPlane;				// chunk-local shifted
	idVec4						tPlane;				// chunk-local shifted
	idVec4						farFadePlane;		// chunk-local shifted
	idVec3						projNormal;
	float						invFadeDepth;
	float						heightSharpness;
	float						opacity;
	int							decalMode;
	const idMaterial*			material;
	idImage*					bumpImage;
	idImage*					specularImage;
	idImage*					diffuseImage;
	idVec3						diffuseColor;
	idVec3						specularColor;
	bool						hasRmaodB;
};
// ---- END WP-DL1 ----

void R_SetupDrawSurfShader( drawSurf_t* drawSurf, const idMaterial* shader, const renderEntity_t* renderEntity, const emissivePanel_t* emissivePanel = NULL );
bool R_SetupDrawSurfJoints( drawSurf_t* drawSurf, const srfTriangles_t* tri, const idMaterial* shader, nvrhi::ICommandList* commandList = nullptr );
void R_LinkDrawSurfToView( drawSurf_t* drawSurf, viewDef_t* viewDef );

void R_AddModels();

/*
============================================================

TR_FRONTEND_MASKED_OCCLUSION_CULLING

============================================================
*/

void R_FillMaskedOcclusionBufferWithModels( viewDef_t* viewDef );

/*
=============================================================

TR_FRONTEND_DEFORM

=============================================================
*/

drawSurf_t* R_DeformDrawSurf( drawSurf_t* drawSurf );

drawSurf_t* R_DeformDrawSurf( drawSurf_t* drawSurf, deform_t deformType );

/*
=============================================================

TR_FRONTEND_GUISURF

=============================================================
*/

void R_SurfaceToTextureAxis( const srfTriangles_t* tri, idVec3& origin, idVec3 axis[3] );
void R_AddInGameGuis( const drawSurf_t* const drawSurfs[], const int numDrawSurfs );

/*
============================================================

TR_FRONTEND_SUBVIEW

============================================================
*/

bool R_PreciseCullSurface( const drawSurf_t* drawSurf, idBounds& ndcBounds );
bool R_GenerateSubViews( const drawSurf_t* const drawSurfs[], const int numDrawSurfs );

/*
============================================================

TR_TRISURF

============================================================
*/

srfTriangles_t* 	R_AllocStaticTriSurf();
void				R_AllocStaticTriSurfVerts( srfTriangles_t* tri, int numVerts );
void				R_AllocStaticTriSurfIndexes( srfTriangles_t* tri, int numIndexes );
void				R_AllocStaticTriSurfSilIndexes( srfTriangles_t* tri, int numIndexes );
void				R_AllocStaticTriSurfDominantTris( srfTriangles_t* tri, int numVerts );
void				R_AllocStaticTriSurfMirroredVerts( srfTriangles_t* tri, int numMirroredVerts );
void				R_AllocStaticTriSurfDupVerts( srfTriangles_t* tri, int numDupVerts );

// RB begin
void				R_AllocStaticTriSurfMocIndexes( srfTriangles_t* tri, int numIndexes );
void				R_AllocStaticTriSurfMocVerts( srfTriangles_t* tri, int numVerts );
// RB end

srfTriangles_t* 	R_CopyStaticTriSurf( const srfTriangles_t* tri );

void				R_ResizeStaticTriSurfVerts( srfTriangles_t* tri, int numVerts );
void				R_ResizeStaticTriSurfIndexes( srfTriangles_t* tri, int numIndexes );
void				R_ReferenceStaticTriSurfVerts( srfTriangles_t* tri, const srfTriangles_t* reference );
void				R_ReferenceStaticTriSurfIndexes( srfTriangles_t* tri, const srfTriangles_t* reference );

void				R_FreeStaticTriSurfSilIndexes( srfTriangles_t* tri );
void				R_FreeStaticTriSurf( srfTriangles_t* tri );
void				R_FreeStaticTriSurfVerts( srfTriangles_t* tri );
void				R_FreeStaticTriSurfVertexCaches( srfTriangles_t* tri );
int					R_TriSurfMemory( const srfTriangles_t* tri );

void				R_BoundTriSurf( srfTriangles_t* tri );
void				R_RemoveDuplicatedTriangles( srfTriangles_t* tri );
void				R_CreateSilIndexes( srfTriangles_t* tri );
void				R_CreateDupVerts( srfTriangles_t* tri );
void				R_CreateMaskedOcclusionCullingTris( srfTriangles_t* tri, bool forceRefresh = false ); // RB
void				R_RemoveDegenerateTriangles( srfTriangles_t* tri );
void				R_RemoveUnusedVerts( srfTriangles_t* tri );
void				R_RangeCheckIndexes( const srfTriangles_t* tri );
void				R_CreateVertexNormals( srfTriangles_t* tri );		// also called by dmap
// Quad-based deforms (DFRM_SPRITE / DFRM_TUBE) require numVerts % 4 == 0 and numIndexes == (numVerts >> 2) * 6,
// so mirrored-UV vertex splitting must be skipped on those surfaces to preserve quad topology.
ID_INLINE bool R_DeformSkipsMirroredVertSplit( const idMaterial* shader )
{
	if( shader == NULL )
	{
		return false;
	}
	const deform_t deform = shader->Deform();
	return ( deform == DFRM_SPRITE || deform == DFRM_TUBE );
}

void				R_CleanupTriangles( srfTriangles_t* tri, bool createNormals, bool identifySilEdges, bool useUnsmoothedTangents, bool useMikktspace, bool skipMirroredVertSplit = false );
void				R_DeriveAreaTangents( idRenderModel* model );	// track F ( F7e ): a world area's tangents across its surfaces
void				R_CountAreaTangentSeams( const idRenderModel* model, int* numCopies, int* numDiffer );	// track F ( F7e ): for r_areaTangentsLog
void				R_ReverseTriangles( srfTriangles_t* tri );

// Only deals with vertexes and indexes, not silhouettes, planes, etc.
// Does NOT perform a cleanup triangles, so there may be duplicated verts in the result.
srfTriangles_t* 	R_MergeSurfaceList( const srfTriangles_t** surfaces, int numSurfaces );
srfTriangles_t* 	R_MergeTriangles( const srfTriangles_t* tri1, const srfTriangles_t* tri2 );
// WP-G1 ( Track G-Core ): 32-bit staging weld/mirror/MikkTSpace -> lossless <=65,535-vert R16_UINT chunks
void				R_FinalizeStagingTrianglesToChunks( idList<idDrawVert, TAG_MODEL>& verts, idList<int, TAG_MODEL>& indexes,
		bool generateNormals, bool useUnsmoothedTangents, bool useMikktspace, bool fastLoad,
		const idMaterial* shader, idRenderModel* outModel, int& nextSurfId, bool skipMirroredVertSplit = false );

// if the deformed verts have significant enough texture coordinate changes to reverse the texture
// polarity of a triangle, the tangents will be incorrect
void				R_DeriveTangents( srfTriangles_t* tri );

// copy data from a front-end srfTriangles_t to a back-end drawSurf_t
void				R_InitDrawSurfFromTri( drawSurf_t& ds, srfTriangles_t& tri, nvrhi::ICommandList* commandList );

#if !defined( DMAP )
// ---- H6 ( Wave 4D ): GPU-authored VB/IB socket & pre-view simulation hook ----
static const int GX_MAX_BUFFER_HANDLES = 512;
struct gxBufferBinding_t
{
	nvrhi::BufferHandle	vertexBuffer;
	nvrhi::BufferHandle	indexBuffer;
	nvrhi::BufferHandle	prevVertexBuffer;
	uint32				vertexOffset = 0;
	uint32				indexOffset = 0;
	uint32				prevVertexOffset = 0;
	uint32				numVerts = 0;
	uint32				numIndexes = 0;
	uint32				vertexStride = 0;
	bool				index32Bit = false;
	bool				hasPrevVertexBuffer = false;
};
typedef bool ( *gxPreViewSimCallback_t )( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, void* userData );
uint16						R_GxRegisterBuffer( const gxBufferBinding_t& binding );
bool						R_GxUpdateBuffer( uint16 handle, const gxBufferBinding_t& binding );
void						R_GxReleaseBuffer( uint16 handle );
bool						R_GxGetBuffer( uint16 handle, gxBufferBinding_t& outBinding );
void						R_GxAdvanceFrame();
void						R_GxResetAll();
bool						R_RegisterPreViewGpuSim( gxPreViewSimCallback_t fn, void* userData );
void						R_UnregisterPreViewGpuSim( gxPreViewSimCallback_t fn, void* userData );
bool						R_RunPreViewGpuSim( nvrhi::ICommandList* commandList, const viewDef_t* viewDef );
// ---- END H6 ----

// ---- GX1 / GX1-2 / GX1-3: GPU-simulated cloth panels ----
#include "ClothBridge.h"
void						R_ClothAdmitView( const viewDef_t* viewDef );
uint16						R_ClothResolveGxHandleForEntity( int entityNum, int frameSeq, int surfaceIndex );
// ---- END GX1 ----
#endif

// For static surfaces, the indexes, ambient, and shadow buffers can be pre-created at load
// time, rather than being re-created each frame in the frame temporary buffers.
void				R_CreateStaticBuffersForTri( srfTriangles_t& tri, nvrhi::ICommandList* commandList );
// track F ( F7k ): a world area model's surfaces in shared static blocks ( tr_trisurf.cpp )
void				R_CreateStaticBuffersForAreaModel( idRenderModel* model, nvrhi::ICommandList* commandList );
// WP-G2 ( Track G-Core ): generalized static block packing for world areas and DM_STATIC props
void				R_CreateStaticBuffersForStaticModel( idRenderModel* model, nvrhi::ICommandList* commandList, bool useBlocks );
//puncho start - track F ( F7k ) under 2R R3.1 ( renderer join v0001.3w ): in an area's static block each surface's indexes are
// padded to a whole number of STATIC_BLOCK_RUN_ALIGN with degenerate triangles, so that each starts on a static handle's 16-byte
// unit ( R_CreateStaticBuffersForAreaModel ); RB_JoinTouching draws across a pad inside one block
const int STATIC_BLOCK_RUN_ALIGN = 24;
ID_INLINE int R_StaticBlockRun( int numIndexes )
{
	return ( numIndexes + STATIC_BLOCK_RUN_ALIGN - 1 ) / STATIC_BLOCK_RUN_ALIGN * STATIC_BLOCK_RUN_ALIGN;
}
//puncho end

// RB
idVec3				R_ClosestPointPointTriangle( const idVec3& point, const idVec3& vertex1, const idVec3& vertex2, const idVec3& vertex3 );
idVec3				R_ClosestPointOnLineSegment( const idVec3& point, const idVec3& lineStart, const idVec3& lineEnd, float& t );

// deformable meshes precalculate as much as possible from a base frame, then generate
// complete srfTriangles_t from just a new set of vertexes
struct deformInfo_t
{
	int					numSourceVerts;

	// numOutputVerts may be smaller if the input had duplicated or degenerate triangles
	// it will often be larger if the input had mirrored texture seams that needed
	// to be busted for proper tangent spaces
	int					numOutputVerts;
	idDrawVert* 		verts;

	int					numIndexes;
	triIndex_t* 		indexes;

	triIndex_t* 		silIndexes;				// indexes changed to be the first vertex with same XYZ, ignoring normal and texcoords

	int					numMirroredVerts;		// this many verts at the end of the vert list are tangent mirrors
	int* 				mirroredVerts;			// tri->mirroredVerts[0] is the mirror of tri->numVerts - tri->numMirroredVerts + 0

	int					numDupVerts;			// number of duplicate vertexes
	int* 				dupVerts;				// pairs of the number of the first vertex and the number of the duplicate vertex

	vertCacheHandle_t	staticIndexCache;		// GL_INDEX_TYPE
	vertCacheHandle_t	staticAmbientCache;		// idDrawVert

	bool				referencedData;			// WP-BC3: if true, verts/indexes/silIndexes/mirroredVerts/dupVerts point into owned binarySlab
};


// if outputVertexes is not NULL, it will point to a newly allocated set of verts that includes the mirrored ones
deformInfo_t* 		R_BuildDeformInfo( int numVerts, const idDrawVert* verts, int numIndexes, const int* indexes,
									   bool useUnsmoothedTangents, bool skipMirroredVertSplit = false );
void				R_CreateDeformStaticVertices( deformInfo_t* deform, nvrhi::ICommandList* commandList );
void				R_FreeDeformInfo( deformInfo_t* deformInfo );
int					R_DeformInfoMemoryUsed( deformInfo_t* deformInfo );

/*
=============================================================

TR_TRACE

=============================================================
*/

struct localTrace_t
{
	float		fraction;
	// only valid if fraction < 1.0
	idVec3		point;
	idVec3		normal;
	int			indexes[3];
};

localTrace_t R_LocalTrace( const idVec3& start, const idVec3& end, const float radius, const srfTriangles_t* tri );


/*
============================================================

TR_BACKEND_DRAW

============================================================
*/

// SRS - Define renderparm subset sizes for push constants and smaller constant buffer entries

typedef idVec4 rpMinimalSet[8];			// 128 bytes for minimal Vulkan push / DX12 root constant sizes
typedef idVec4 rpNominalSet[16];		// 256 bytes for nominal Vulkan push / DX12 root constant sizes
typedef idVec4 rpMaximalSet[80];		// 1280 bytes, 80 entries ( Set 11 = 75, Set 9 = 63, Set 10 = 30 since WP-BC7-SLOTS )

struct renderParmSet_t
{
	union
	{
		rpMinimalSet	minimalSet;
		rpNominalSet	nominalSet;
		rpMaximalSet	maximalSet;
	};

	renderParmSet_t() : maximalSet{}
	{
	};
};

void RB_SetMVP( const idRenderMatrix& mvp );

/*
=============================================================

TR_BACKEND_RENDERTOOLS

=============================================================
*/

float RB_DrawTextLength( const char* text, float scale, int len );
void RB_AddDebugText( const char* text, const idVec3& origin, float scale, const idVec4& color, const idMat3& viewAxis, const int align, const int lifetime, const bool depthTest );
void RB_ClearDebugText( int time );
void RB_AddDebugLine( const idVec4& color, const idVec3& start, const idVec3& end, const int lifeTime, const bool depthTest );
void RB_ClearDebugLines( int time );
void RB_AddDebugPolygon( const idVec4& color, const idWinding& winding, const int lifeTime, const bool depthTest );
void RB_ClearDebugPolygons( int time );
void RB_DrawBounds( const idBounds& bounds );

void RB_ShutdownDebugTools();
void RB_SetVertexColorParms( stageVertexColor_t svc );

// ---- WP-AD0: zero-alloc thread-safe frontend cull/light/model-job census ----
struct frontendCensus_t
{
	uint64	areaEntityRefsVisited;
	uint64	areaEntitiesCulledPortal;
	uint64	areaEntitiesCulledDist;
	uint64	areaEntitiesPassed;
	uint64	addAreaViewTicks;
	uint64	lightAreaEntityProbes;
	uint64	lightTableHits;
	uint64	lightDynamicChecks;
	uint64	lightBoundsHits;
	uint64	addLightsTicks;
	uint64	vEntityViewLightScans;
	uint64	vEntityViewLightHits;
	uint64	vEntityViewLightScanTicks;
	uint64	addSingleModelJobs;
	uint64	addSingleModelSub1usCount;
	uint64	addSingleModelSumJobTicks;
	uint64	addSingleModelMaxJobTicks;
	uint64	addModelsTicks;
};

void R_FrontendCensusCacheClockHz();
void R_FrontendCensusAddAreaView( uint64 visited, uint64 culledPortal, uint64 culledDist, uint64 passed, uint64 ticks );
void R_FrontendCensusAddLightJob( uint64 probes, uint64 tableHits, uint64 dynamicChecks, uint64 boundsHits );
void R_FrontendCensusAddLightsTotal( uint64 ticks );
void R_FrontendCensusAddModelJob( uint64 scans, uint64 hits, uint64 scanTicks, uint64 jobTicks );
void R_FrontendCensusAddModelsTotal( uint64 ticks );
void R_FrontendCensusMaybePrint();
void R_FrontendCensus_f( const idCmdArgs& args );
// ---- END WP-AD0 ----




//=============================================

#include "ResolutionScale.h"
#include "RenderLog.h"
#include "ShadowCache.h"
#include "LightLists.h"
#include "GLMatrix.h"

// WP-RR6 (R-19): compute per-view modelDepthHack without mutating persistent renderEntity_t::modelDepthHack.
ID_INLINE float R_ComputeViewModelDepthHack( const viewDef_t* viewDef, const renderEntity_t* renderEntity, const idRenderModel* sourceModel )
{
	if( renderEntity == NULL )
	{
		return 0.0f;
	}
	const float modelHack = ( sourceModel != NULL ) ? sourceModel->DepthHack() : 0.0f;
	if( modelHack != 0.0f && viewDef != NULL )
	{
		idPlane eye, clip;
		idVec3 ndc;
		const idVec3d& renderOrigin = viewDef->renderOrigin;
		const idVec3 origin = renderOrigin.IsZero() ? renderEntity->origin : ( idVec3d( renderEntity->origin ) - renderOrigin ).ToVec3();
		R_TransformModelToClip( origin, viewDef->worldSpace.modelViewMatrix, viewDef->unjitteredProjectionMatrix, eye, clip );
		R_TransformClipToDevice( clip, ndc );
#if ID_REVERSED_Z
		return modelHack * ndc.z;
#else
		return modelHack * ( 1.0f - ndc.z );
#endif
	}
	return renderEntity->modelDepthHack;
}

#include "BufferObject.h"
#include "RenderProgs.h"
#include "RenderWorld_local.h"
#include "GuiModel.h"
#include "VertexCache.h"

// ---- WP-EMISSIVE + WP-SFX1 / WP-SFX3: Shared Set 4 stageFlags, sprite-sheet resolver, emissive scale & linear stage color ----
static const uint32 STAGE_FLAG_SPRITESHEET		= 1u;
static const uint32 STAGE_FLAG_SPRITE_PER_VERT	= 2u;
static const uint32 STAGE_FLAG_SPRITE_CROSSFADE	= 4u;
static const uint32 STAGE_FLAG_TEX_LINEAR		= 8u;
static const uint32 STAGE_FLAG_LINEAR_COLOR		= 16u;

struct spriteSheetDrawParms_t
{
	bool	active;
	bool	perVertexColor2;
	bool	crossFade;
	bool	isLinearTexture;
	uint16	cols;
	uint16	rows;
	uint16	frameCount;
	uint8	playMode;
	float	uniformFrame;
	float	insetBaseU;
	float	insetBaseV;
	uint32	stageFlags;		// bits 0..3 (caller ORs STAGE_FLAG_LINEAR_COLOR bit 4)
};

bool	R_ViewIsIrradianceBake( const viewDef_t* viewDef );
float	R_SurfaceEmissiveBoost( const drawSurf_t* surf, const idMaterial* shader, bool isBake );
float	R_ComputeEmissiveStageScale( const idMaterial* shader, const float* regs, const viewEntity_t* space, const viewDef_t* viewDef, const drawSurf_t* surf = NULL );
bool	R_ResolveSpriteSheetDraw( const drawSurf_t* surf, const idMaterial* shader, const shaderStage_t* pStage, const float* regs, const viewDef_t* viewDef, const idImage* boundImage, spriteSheetDrawParms_t& out );
float	R_SrgbToLinearFloat( float c );
bool	R_StageEligibleForLinearColor( const idMaterial* shader, const shaderStage_t* pStage, const float* regs, uint64 stageGLState, const drawSurf_t* surf = NULL );
ID_INLINE bool R_IsUntaggedEmittingStage( const idMaterial* shader, const shaderStage_t* pStage )
{
	return shader != NULL && pStage != NULL
		&& !shader->IsEmissive()
		&& !shader->IsFxSpriteLaneA()
		&& ( pStage->glowMark == GLOW_MARK_SELFLIT
			 || pStage->glowMark == GLOW_MARK_UNLIT_ADD
			 || pStage->glowMark == GLOW_MARK_KEY );
}
ID_INLINE bool R_IsProjectileAdditiveEmittingStage( const drawSurf_t* surf, const idMaterial* shader, const shaderStage_t* pStage, uint64 stageGLState )
{
	if( surf == NULL || ( surf->surfFlags & SURF_FLAG_PROJECTILE ) == 0 || shader == NULL || pStage == NULL )
	{
		return false;
	}
	if( shader->GetGlowKey() == GLOW_KEY_NOGLOW || pStage->glowKey == GLOW_KEY_NOGLOW )
	{
		return false;
	}
	if( pStage->lighting != SL_AMBIENT || pStage->texture.texgen != TG_EXPLICIT || pStage->texture.cinematic != NULL )
	{
		return false;
	}
	const uint64 src = stageGLState & GLS_SRCBLEND_BITS;
	const uint64 dst = stageGLState & GLS_DSTBLEND_BITS;
	const uint64 op = stageGLState & GLS_BLENDOP_BITS;
	if( ( src != GLS_SRCBLEND_ONE && src != GLS_SRCBLEND_SRC_ALPHA ) || dst != GLS_DSTBLEND_ONE || op != GLS_BLENDOP_ADD )
	{
		return false;
	}
	return !R_GlowStageNever( pStage, stageGLState );
}
bool	R_EvalLinearStageColor( const idMaterial* shader, const shaderStage_t* pStage, const float* regs, const viewDef_t* viewDef, bool isBake, idVec4& outLinearColor, const drawSurf_t* surf = NULL );

// ---- WP-SFX5: Timed direct pipeline creation wrappers for hitch telemetry ----
ID_INLINE nvrhi::GraphicsPipelineHandle R_CreateGraphicsPipelineTimed( nvrhi::IDevice* device, const nvrhi::GraphicsPipelineDesc& desc, nvrhi::IFramebuffer* fb )
{
	const uint64 t0 = Sys_Microseconds();
	nvrhi::GraphicsPipelineHandle pso = device->createGraphicsPipeline( desc, fb );
	R_NotePipelineCompile( Sys_Microseconds() - t0 );
	return pso;
}

ID_INLINE nvrhi::ComputePipelineHandle R_CreateComputePipelineTimed( nvrhi::IDevice* device, const nvrhi::ComputePipelineDesc& desc )
{
	const uint64 t0 = Sys_Microseconds();
	nvrhi::ComputePipelineHandle pso = device->createComputePipeline( desc );
	R_NotePipelineCompile( Sys_Microseconds() - t0 );
	return pso;
}

#endif /* !__TR_LOCAL_H__ */
