/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2021 Robert Beckebans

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

#ifndef __RENDERWORLDLOCAL_H__
#define __RENDERWORLDLOCAL_H__

#include <atomic>
#include "BoundsTrack.h"

//puncho - render defs (2R R4.3): the caps of the three lists of definitions, named as bit counts. They are capacities,
// not packed fields: a handle is a signed int, every slot from 0 to cap - 1 is usable and -1 is "no handle", never a
// slot. The game's table holds 1 << 15 entities and a drawn entity takes one definition or more, so the entity list
// has one bit more: a full table of entities with two definitions each only just fits, and one with three does not.
// An index at or above a cap is an internal error
const int RENDER_ENTITY_BITS = 16;
const int RENDER_LIGHT_BITS = 14;
const int RENDER_ENVPROBE_BITS = 14;
const int MAX_RENDER_ENTITY_DEFS = 1 << RENDER_ENTITY_BITS;
const int MAX_RENDER_LIGHT_DEFS = 1 << RENDER_LIGHT_BITS;
const int MAX_RENDER_ENVPROBE_DEFS = 1 << RENDER_ENVPROBE_BITS;


typedef struct portal_s
{
	int						intoArea;		// area this portal leads to
	idWinding* 				w;				// winding points have counter clockwise ordering seen this area
	idPlane					plane;			// view must be on the positive side of the plane to cross
	struct portal_s* 		next;			// next portal of the area
	struct doublePortal_s* 	doublePortal;
} portal_t;


typedef struct doublePortal_s
{
	struct portal_s*			portals[2];
	int						blockingBits;	// PS_BLOCK_VIEW, PS_BLOCK_AIR, etc, set by doors that shut them off

	// A portal will be considered closed if it is past the
	// fog-out point in a fog volume.  We only support a single
	// fog volume over each portal.
	idRenderLightLocal* 		fogLight;
	struct doublePortal_s* 	nextFoggedPortal;
} doublePortal_t;

// TRACK J ( WP-J29 ): RenderWorld_lightsets.cpp
bool R_LightSetsLive();
struct lightSetsWorld_t;

// WP-BC2: opaque single-slab ownership for UBC1 'BPRC' v2 (defined in RenderWorld_bproc.cpp)
struct bprocWorldOwned_t;

// RB: added Quake 3 style light grid
// however this 2021 version features Spherical Harmonics instead of ambient + directed color
struct lightGridPoint_t
{
	idVec3			origin;				// not saved to .proc
	byte			valid;				// is not in the void

	SphericalHarmonicsT<idVec3, 4>	shRadiance; // L4 Spherical Harmonics
};

class LightGrid
{
public:
	idVec3					lightGridOrigin;
	idVec3					lightGridSize;
	int						lightGridBounds[3];

	idList<lightGridPoint_t> lightGridPoints;

	int						area;
	idImage* 				irradianceImage;
	// ---- TRACK J ( WP-J29 ): the live copy of an area with light sets ( RenderWorld_lightsets.cpp ), set by the back end
	// once it is filled; NULL: none ----
	idImage*				liveIrradianceImage;
	// ---- END TRACK J ----
	int						imageSingleProbeSize; // including border
	int						imageBorderSize;

	LightGrid();

	// setup light grid for given world bounds
	void					SetupLightGrid( const idBounds& bounds, const char* baseName, const idRenderWorld* world, const idVec3& gridSize, int _area, int totalAreas, int maxProbes, bool printToConsole );

	void					GetBaseGridCoord( const idVec3& origin, int gridCoord[3] );

	int						GridCoordToProbeIndex( int gridCoord[3] );
	void					ProbeIndexToGridCoord( const int probeIndex, int gridCoord[3] );

	idVec3					GetGridCoordDebugColor( int gridCoord[3] );
	idVec3					GetProbeIndexDebugColor( const int probeIndex );

	int						CountValidGridPoints() const;

	idImage*				GetIrradianceImage() const
	{
		// ---- TRACK J ( WP-J29 ): the live atlas while r_lightSets is on and no light-grid bake runs; else the baked one ----
		if( liveIrradianceImage != NULL && R_LightSetsLive() )
		{
			return liveIrradianceImage;
		}
		// ---- END TRACK J ----
		return irradianceImage;
	}

	// fetch grid lighting on a per object basis
	void					SetupEntityGridLighting( idRenderEntityLocal* def );

private:
	// ---- TRACK J ( WP-J7 ) ----
	void					CalculateLightGridPointPositions( const idRenderWorld* world, int area, bool printToConsole );
	// ---- END TRACK J ----
};
// ---- TRACK J ( WP-J6 ) ----
ID_INLINE void R_LightGridTileParms( const LightGrid& lightGrid, idVec4& parms )
{
	// ---- TRACK J ( WP-J6 ) ----
	// a file whose border takes the whole tile ( inner <= 0 ) has no layout worth reading: use the one this engine bakes
	int size = lightGrid.imageSingleProbeSize;
	int border = 2 * lightGrid.imageBorderSize;
	if( size - border <= 0 )
	{
		size = LIGHTGRID_IRRADIANCE_SIZE;
		border = 2 * LIGHTGRID_IRRADIANCE_BORDER_SIZE;
	}
	// ---- END TRACK J ----
	const int inner = size - border;
	parms[0] = ( float )inner;
	parms[1] = ( float )size;
	parms[2] = ( float )border;
	parms[3] = ( size > 0 ) ? ( float )inner / ( float )size : 0.0f;
}
// ---- END TRACK J ----
// RB end

// ---- WP-AD2: 64 B manually 64-B-aligned cull hot row & POD portal area entity pack ----
inline constexpr uint32 AREA_ENTITY_TOMBSTONE = 0x80000000u;
inline constexpr int16  VIEWID_COLD_FALLBACK  = -32768; // INT16_MIN

enum renderEntityHotFlags_t : uint32
{
	REHF_LIVE                    = 1u << 0,
	REHF_HAS_HMODEL              = 1u << 1,
	REHF_STATIC_WORLD_MODEL      = 1u << 2,
	REHF_DYNAMIC_MODEL           = 1u << 3,
	REHF_HAS_LODS                = 1u << 4,
	REHF_HAS_SHADOW_SURFS        = 1u << 5,
	REHF_HAS_INTERACTING_SURFS   = 1u << 6,
	REHF_NO_SHADOW               = 1u << 7,
	REHF_NO_DYN_INTERACTIONS     = 1u << 8,
	REHF_WEAPON_DEPTH_HACK       = 1u << 9,
	REHF_MODEL_DEPTH_HACK        = 1u << 10,
	REHF_HAS_DECALS              = 1u << 11,
	REHF_HAS_CALLBACK            = 1u << 12,
	REHF_CULL_SHADOW             = 1u << 13,
	REHF_SHADOW_LIGHT_SUPPRESS   = 1u << 14,
	REHF_SHADOW_CACHEABLE_STATIC = 1u << 15,
	REHF_RT_STATIC_MODEL         = 1u << 16,
	REHF_RT_SKINNED_MODEL        = 1u << 17,
	REHF_MOC_CANDIDATE           = 1u << 18
};

struct renderEntityCullHot_t
{
	idBounds      globalBounds;             // 24 B [0..23]
	float         maxVisDist;               //  4 B [24..27]
	float         minVisPixels;             //  4 B [28..31]
	float         modelDepthHack;           //  4 B [32..35]
	uint32        flags;                    //  4 B [36..39]
	int16         suppressSurfaceInViewID;  //  2 B [40..41]
	int16         allowSurfaceInViewID;     //  2 B [42..43]
	int16         suppressShadowInViewID;   //  2 B [44..45]
	uint16        numSurfaces;              //  2 B [46..47]
	int           viewCount;                //  4 B [48..51]
	int           cullCountView;            //  4 B [52..55]
	viewEntity_t* viewEntity;               //  8 B [56..63]
};
#if defined( __LP64__ ) || defined( _WIN64 )
compile_time_assert( sizeof( renderEntityCullHot_t ) == 64 );
#endif

struct portalAreaEntityPack_t
{
	uint32*           entries;
	areaReference_t** refs;
	int               num;
	int               cap;
	int               live;
};

ID_INLINE int16 HotPackViewID( int id )
{
	return ( id >= -32767 && id <= 32767 ) ? ( int16 )id : VIEWID_COLD_FALLBACK;
}

ID_INLINE bool HotShadowCacheEntityCacheable( const renderEntityCullHot_t& hot, bool distCullEnabled )
{
	if( ( hot.flags & REHF_SHADOW_CACHEABLE_STATIC ) == 0 )
	{
		return false;
	}
	if( distCullEnabled && ( hot.flags & REHF_CULL_SHADOW ) != 0 &&
		( hot.flags & ( REHF_STATIC_WORLD_MODEL | REHF_WEAPON_DEPTH_HACK | REHF_MODEL_DEPTH_HACK ) ) == 0 )
	{
		return false;
	}
	return true;
}

ID_INLINE bool HotIsDirectlyVisible( const renderEntityCullHot_t& hot, int viewCount )
{
	return ( hot.viewCount == viewCount && hot.viewEntity != NULL && !hot.viewEntity->scissorRect.IsEmpty() );
}
// ---- END WP-AD2 ----

typedef struct portalArea_s
{
	int				areaNum;
	int				connectedAreaNum[NUM_PORTAL_ATTRIBUTES];	// if two areas have matching connectedAreaNum, they are
	// not separated by a portal with the apropriate PS_BLOCK_* blockingBits

	idBounds		globalBounds;	// RB: AABB of the BSP area used for light grid density

	LightGrid		lightGrid;

	int				viewCount;		// set by R_FindViewLightsAndEntities
	portal_t* 		portals;		// never changes after load
	areaReference_t	entityRefs;		// head/tail of doubly linked list, may change
	areaReference_t	lightRefs;		// head/tail of doubly linked list, may change
	areaReference_t	envprobeRefs;	// head/tail of doubly linked list, may change
	portalAreaEntityPack_t entityPack;	// WP-AD2: POD dense forward-iterating entity index array (zero-init safe)
	bool			areaHasSplats;	// WP-RR11: true when any world-splat tile overlaps this area (0-cost clean-room skip)
} portalArea_t;

// ParseModel moves each world area model to a chunk origin, so the model's vertices and
// bounds are relative to it. Kept by area number from the model parse on: portalAreas
// does not exist yet then, and FreeDefs, which the retain path runs, must not lose it
struct areaChunk_t
{
	// snapped to AREA_CHUNK_SNAP when the .proc is parsed ( a .bproc cache keeps the origin
	// it was written with ); the parms.origin of the area's world entity
	idVec3			origin;
	idBounds		absBounds;		// FinishSurfaces bounds of the absolute vertices, source of globalBounds
	bool			valid;			// true once SetAreaChunk stored this area; entries the list grew past are false
};


static const int	CHILDREN_HAVE_MULTIPLE_AREAS = -2;
static const int	AREANUM_SOLID = -1;
typedef struct
{
	idPlane			plane;
	int				children[2];			// negative numbers are (-1 - areaNumber), 0 = solid
	int				commonChildrenArea;		// if all children are either solid or a single area,
	// this is the area number, else CHILDREN_HAVE_MULTIPLE_AREAS
} areaNode_t;

struct reusableDecal_t
{
	qhandle_t				entityHandle;
	int						lastStartTime;
	idRenderModelDecal* 	decals;
};

struct reusableOverlay_t
{
	qhandle_t				entityHandle;
	int						lastStartTime;
	idRenderModelOverlay* 	overlays;
};

struct portalStack_t;

struct shProbeEntry_t
{
	int			areaNum;
	idVec3		origin;						// snapped, same key as the envprobe image filenames
	idVec3		sh[9];						// L2 SH irradiance, RGB per coefficient
};

struct interactionIndexSlot_t
{
	int entity;
	idInteraction* value;
};

//puncho - interaction index (P2b.1.7): the sparse index is one open-addressed segment of slots per light, keyed by
// entity index, so a light's walk probes its own segment rather than one table the size of the world
struct interactionIndexLight_t
{
	int					base;		// the segment's first slot; -1: no segment ( no pairs when the index was sized )
	int					shift;		// 32 - log2( slots ): an entity's home slot is ( entity * 0x9E3779B1 ) >> shift
	int					entries;	// occupied slots: one stays empty, so every probe chain ends
};

// ---- WP-EMISSIVE-LIGHTS ( SFX-D13 ): Tier-1 zero-entity-slot shadow-casting emissive proxy lights ----
extern idCVar r_emissiveLights;
extern idCVar r_emissiveLightMinArea;
extern idCVar r_emissiveLightMaxClusterSpan;
extern idCVar r_emissiveLightCone;
extern idCVar r_emissiveLightShadowSoftness;
extern idCVar r_emissiveLightSpecular;
extern idCVar r_emissiveLightMaxDist;
extern idCVar r_emissiveLightsVolumetric;

struct emissiveProxyLight_t
{
	qhandle_t				lightHandle;		// index in lightDefs[]
	int						areaNum;			// portal area owning the cluster
	int						emissivePanelId;	// >= 0 if bound to a func_emissive panel dial, else -1
	const idMaterial*		shader;				// emissive world material
	idVec3					bulbOrigin;			// validated PointInArea(bulb) == areaNum
	idVec3					normal;				// unit cluster emission normal
	idMat3					axis;				// emitter basis (+X = normal)
	float					area;				// total cluster surface area (sq u)
	float					diskRadius;			// R = sqrt(area / pi)
	float					range;				// fixed reference cutoff range [64, 768]
	idVec3					baseLinearRGB;		// UV-footprint-integrated mean texture*mask linear RGB
	idList<int, TAG_RENDER>	surfaceNums;		// area surface indices covered by this proxy (for ray-bake skip)
	bool					materialIsConstant;	// true if shader color/emissive regs have no time/global dependence
	idVec3					lastUploadedRGB;	// cached last shaderParms[0..2] to skip redundant updates
};
// ---- END WP-EMISSIVE-LIGHTS ----

class idRenderWorldLocal : public idRenderWorld
{
public:
	idRenderWorldLocal();
	virtual					~idRenderWorldLocal();

	virtual	bool			InitFromMap( const char* mapName );
	virtual void			ResetLocalRenderModels();				// Fixes a crash when switching between expansion packs in Doom3:BFG

	virtual	qhandle_t		AddEntityDef( const renderEntity_t* re );
	virtual	void			UpdateEntityDef( qhandle_t entityHandle, const renderEntity_t* re );
	virtual	void			FreeEntityDef( qhandle_t entityHandle );
	virtual const renderEntity_t* GetRenderEntity( qhandle_t entityHandle ) const;
	virtual void			SetEntityPbrStatus( qhandle_t entityHandle, const renderEntityPbrStatus_t& status ) override;
	virtual void			ClearEntityPbrStatus( qhandle_t entityHandle ) override;
	virtual uint32			GetEntityPbrStatusPacked( qhandle_t entityHandle ) const override;
	virtual void			SetEntityWounds( qhandle_t entityHandle, const renderWoundDesc_t* desc ) override;
	virtual bool			HasEntityWounds( qhandle_t entityHandle ) const override;

	virtual	qhandle_t		AddLightDef( const renderLight_t* rlight );
	virtual	void			UpdateLightDef( qhandle_t lightHandle, const renderLight_t* rlight );
	virtual	void			FreeLightDef( qhandle_t lightHandle );
	virtual const renderLight_t* GetRenderLight( qhandle_t lightHandle ) const;

	// RB: environment probes for IBL
	virtual	qhandle_t		AddEnvprobeDef( const renderEnvironmentProbe_t* ep );
	virtual	void			UpdateEnvprobeDef( qhandle_t envprobeHandle, const renderEnvironmentProbe_t* ep );
	virtual	void			FreeEnvprobeDef( qhandle_t envprobeHandle );
	virtual const renderEnvironmentProbe_t* GetRenderEnvprobe( qhandle_t envprobeHandle ) const;
	// RB end

	// ---- TRACK M ( WP-M1b ): placed fog volumes ( MediaVolumes.cpp ) ----
	virtual	qhandle_t		AddMediaDef( const renderMedia_t* media );
	virtual	void			UpdateMediaDef( qhandle_t mediaHandle, const renderMedia_t* media );
	virtual	void			FreeMediaDef( qhandle_t mediaHandle );
	virtual const renderMedia_t* GetRenderMedia( qhandle_t mediaHandle ) const;
	virtual void			SetMediaElement( int index, const renderMediaElement_t& element );
	virtual void			AddFieldEvent( const renderFieldEvent_t& ev );
	renderMediaElement_t	mediaElements[MAX_MEDIA_ELEMENTS] = {};	// M1c: the element table ( zeroed: empty )
	int						mediaElementStamp = 0;					// M1c: counts the table's changes ( a view's volumes take it into their stamps )
	int						mediaElementDeclSerial = 0;				// WP-M1d: idDeclElement::GetRevision() last synced into mediaElements[]
	struct mediaDynamicEddy_t
	{
		idVec3	worldOrigin;
		idVec3	axis;
		float	radius;
		float	strength;
		float	decayRate;
	};
	idList<renderFieldEvent_t, TAG_RENDER>	pendingFieldEvents;		// WP-M2: queued disturbances drained on main non-subview cull
	idList<mediaDynamicEddy_t, TAG_RENDER>	dynamicEddies;			// WP-M2: decaying kinematic eddies driven by FIELD_EVENT_STIR/BLAST
	int										lastStirTimeMs = -1;	// WP-M2: last view time[0] stepped (paused/still views have dt = 0)
	// ---- TRACK M end ----

	// ---- WP-SPRITE-FX ( Stage 4 ): placeable 3D FX volumes ( FxVolumes.cpp ) ----
	virtual	qhandle_t		AddFxVolumeDef( const renderFxVolume_t* vol );
	virtual	void			UpdateFxVolumeDef( qhandle_t volHandle, const renderFxVolume_t* vol );
	virtual	void			FreeFxVolumeDef( qhandle_t volHandle );
	virtual const renderFxVolume_t* GetRenderFxVolume( qhandle_t volHandle ) const;
	virtual int				GetNumFxVolumeDefs() const;
	// ---- END WP-SPRITE-FX ----

	virtual bool			CheckAreaForPortalSky( int areaNum );

	virtual	void			GenerateAllInteractions();
	virtual void GenerateTransitionInteractions( const idVec3* origins, int count );
	virtual void FinishInteractionSlice();
	void BeginInteractionTable();
	int GenerateInteractionsForLight( int index, nvrhi::ICommandList* commands, bool initialOnly );
	virtual void			RegenerateWorld();

	virtual void			ProjectDecalOntoWorld( const idFixedWinding& winding, const idVec3& projectionOrigin, const bool parallel, const float fadeDepth, const idMaterial* material, const int startTime );
	virtual void			ProjectDecal( qhandle_t entityHandle, const idFixedWinding& winding, const idVec3& projectionOrigin, const bool parallel, const float fadeDepth, const idMaterial* material, const int startTime );
	virtual void			ProjectOverlay( qhandle_t entityHandle, const idPlane localTextureAxis[2], const idMaterial* material, const int startTime );
	virtual void			RemoveDecals( qhandle_t entityHandle );

	virtual void			SetRenderView( const renderView_t* renderView );
	virtual	void			RenderScene( const renderView_t* renderView );

	virtual	int				NumAreas() const;
	virtual int				PointInArea( const idVec3& point ) const;
	virtual int				BoundsInAreas( const idBounds& bounds, int* areas, int maxAreas ) const;
	virtual	int				NumPortalsInArea( int areaNum );
	virtual exitPortal_t	GetPortal( int areaNum, int portalNum );
	virtual	idBounds		AreaBounds( int areaNum ) const; // RB
	virtual uint64			GetMapCompileId() const;	//puncho - SB1b (R-SB1b-31), RenderWorld_load.cpp

	virtual	guiPoint_t		GuiTrace( qhandle_t entityHandle, const idVec3 start, const idVec3 end ) const;
	virtual bool			ModelTrace( modelTrace_t& trace, qhandle_t entityHandle, const idVec3& start, const idVec3& end, const float radius ) const;
	virtual void			PrepareModelTrace( qhandle_t entityHandle ) const override;
	virtual bool			ModelTraceReadOnly( modelTrace_t& trace, qhandle_t entityHandle, const idVec3& start, const idVec3& end, const float radius, bool& outNeedsSerialPrepare ) const override;
	virtual bool			Trace( modelTrace_t& trace, const idVec3& start, const idVec3& end, const float radius, bool skipDynamic = true, bool skipPlayer = false ) const;
	virtual bool			FastWorldTrace( modelTrace_t& trace, const idVec3& start, const idVec3& end ) const;

	virtual void			DebugClearLines( int time );
	virtual void			DebugLine( const idVec4& color, const idVec3& start, const idVec3& end, const int lifetime = 0, const bool depthTest = false );
	virtual void			DebugArrow( const idVec4& color, const idVec3& start, const idVec3& end, int size, const int lifetime = 0 );
	virtual void			DebugWinding( const idVec4& color, const idWinding& w, const idVec3& origin, const idMat3& axis, const int lifetime = 0, const bool depthTest = false );
	virtual void			DebugCircle( const idVec4& color, const idVec3& origin, const idVec3& dir, const float radius, const int numSteps, const int lifetime = 0, const bool depthTest = false );
	virtual void			DebugSphere( const idVec4& color, const idSphere& sphere, const int lifetime = 0, bool depthTest = false );
	virtual void			DebugBounds( const idVec4& color, const idBounds& bounds, const idVec3& org = vec3_origin, const int lifetime = 0 );
	virtual void			DebugBox( const idVec4& color, const idBox& box, const int lifetime = 0 );
	virtual void			DebugCone( const idVec4& color, const idVec3& apex, const idVec3& dir, float radius1, float radius2, const int lifetime = 0 );
	virtual void			DebugScreenRect( const idVec4& color, const idScreenRect& rect, const viewDef_t* viewDef, const int lifetime = 0 );
	virtual void			DebugAxis( const idVec3& origin, const idMat3& axis );

	virtual void			DebugClearPolygons( int time );
	virtual void			DebugPolygon( const idVec4& color, const idWinding& winding, const int lifeTime = 0, const bool depthTest = false );

	virtual void			DrawText( const char* text, const idVec3& origin, float scale, const idVec4& color, const idMat3& viewAxis, const int align = 1, const int lifetime = 0, bool depthTest = false );

	//-----------------------

	idStr					mapName;				// ie: maps/tim_dm2.proc, written to demoFile
	ID_TIME_T				mapTimeStamp;			// for fast reloads of the same level
	bool					isExternalBridge = false; // Sink Render Bridge synthetic world

	areaNode_t* 			areaNodes;
	int						numAreaNodes;

	portalArea_t* 			portalAreas;
	int						numPortalAreas;
	int						connectedAreaNum;		// incremented every time a door portal state changes

	idScreenRect* 			areaScreenRect;

	doublePortal_t* 		doublePortals;
	int						numInterAreaPortals;

	idList<idRenderModel*, TAG_MODEL>	localModels;
	idList<areaChunk_t, TAG_RENDER>		areaChunks;		// by area number, cleared in FreeWorld only
	bprocWorldOwned_t*					bprocOwned;		// WP-BC2: opaque single-slab + triPool ownership

	idList<idRenderEntityLocal*, TAG_ENTITY>		entityDefs;
	// ---- WP-AD2: 64 B manually 64-B-aligned cull hot rows & portal area entity pack helpers ----
	void*					cullHotRaw;
	renderEntityCullHot_t*	cullHot;
	int						cullHotCap;
	int						cullHotReloadGen;

	void					EnsureCullHotCapacity( int count );
	void					FreeCullHot();
	void					SyncEntityCullHot( const idRenderEntityLocal* def );
	void					SyncEntityCullHotDynamicModel( const idRenderEntityLocal* def );
	void					SyncEntityCullHotDecalFlag( const idRenderEntityLocal* def );
	void					ClearEntityCullHot( int index );
	void					SyncAllLiveCullHot();
	void					PackAppendEntityRef( portalArea_t* area, areaReference_t* ref, int entityIndex );
	void					PackRemoveEntityRef( portalArea_t* area, areaReference_t* ref );
	void					PackCompactArea( portalArea_t* area );
	void					FreeAreaEntityPack( portalArea_t* area );
	void					ResetAllAreaEntityPacksKeepBuffers();
#if !defined( ID_RETAIL )
	void					VerifyAreaEntityPack( const char* where ) const;
#endif
	// ---- END WP-AD2 ----
	idList<idRenderLightLocal*, TAG_LIGHT>			lightDefs;
	lightSetsWorld_t*		lightSets;		// TRACK J ( WP-J29 ): the map's light sets ( RenderWorld_lightsets.cpp ), NULL: none
	idList<RenderEnvprobeLocal*, TAG_ENVPROBE>		envprobeDefs; // RB
	idList<struct idRenderMediaLocal*, TAG_RENDER>	mediaDefs;		// TRACK M ( WP-M1b ): placed fog volumes, NULL where freed
	idList<struct idRenderFxVolumeLocal*, TAG_RENDER> fxVolumeDefs;	// WP-SPRITE-FX ( Stage 4 ): placeable 3D FX volumes, NULL where freed

	int						nextUniqueId;			// X0 ( D44 ): source of the defs' uniqueId; 1 in the constructor, never reset by InitFromMap
	int						shadowCacheWorldSerial;	// Wave 4: incremented in FreeDefs() so same-map/same-world reloads flush shadow cache state

	// lazy once-per-map cache of <mapbase>.shprobes
	idList<shProbeEntry_t>	shProbeEntries;
	idStr					shProbesLoadedForMap;
	void					LoadSHProbesFile();

	idBlockAlloc<areaReference_t, 1024> areaReferenceAllocator;
	idBlockAlloc<idInteraction, 256>	interactionAllocator;

#if 1 //def ID_PC
	static const int MAX_DECAL_SURFACES = 32;
#else
	static const int MAX_DECAL_SURFACES = 16;
#endif
	idArray<reusableDecal_t, MAX_DECAL_SURFACES>	decals;
	idArray<reusableOverlay_t, MAX_DECAL_SURFACES>	overlays;

	// all light / entity interactions are referenced here for fast lookup without
	// having to crawl the doubly linked lists.  EnntityDefs are sequential for better
	// cache access, because the table is accessed by light in idRenderWorldLocal::CreateLightDefInteractions()
	// Growing this table is time consuming, so we add a pad value to the number
	// of entityDefs and lightDefs
	idInteraction** 		interactionTable;
	interactionIndexSlot_t* interactionIndex;
	interactionIndexLight_t* interactionIndexLights;	// interactionTableHeight segments
	int					interactionIndexCapacity;
	int					interactionIndexEntries;
	int					interactionMaxProbe;
	int					interactionLateInserts;
	int					interactionGenerateMS;
	bool				interactionIndexSparse;
	bool				interactionIndexVerify;
	mutable idSysInterlockedInteger interactionMismatches;
	idInteraction*		GetInteraction( int light, int entity ) const;
	idInteraction*		GetIndexedInteraction( int light, int entity ) const;
	void					SetInteraction( int light, int entity, idInteraction* value );
	void					FreeInteractionIndex();
	size_t				InteractionIndexBytes() const;
	void					ListInteractionIndex() const;
	int						interactionTableWidth;		// entityDefs
	int						interactionTableHeight;		// lightDefs

	bool					generateAllInteractionsCalled;
	idList<int, TAG_RENDER> lazyInteractionLights;
	int lazyInteractionCursor = 0;
	int lazyInteractionCount = 0;
	uint64 lazyInteractionTotalUs = 0;
	nvrhi::CommandListHandle lazyInteractionCommands;
	int						tightSpotBoundsState;		// tracks r_emitterTightSpotBounds && r_showEmitters == 0 across static spot re-derives

	//-----------------------
	// RenderWorld_load.cpp

	idRenderModel* 			ParseModel( idLexer* src, const char* mapName, ID_TIME_T mapTimeStamp, idFile* fileOut, const int procVersion );
	void					SetupAreaRefs();
	void					ParseInterAreaPortals( idLexer* src, idFile* fileOut );
	void					ParseNodes( idLexer* src, idFile* fileOut );
	int						CommonChildrenArea_r( areaNode_t* node );
	void					FreeWorld();
	void					ClearWorld();
	void					FreeDefs();
	void					TouchWorldModels();
	void					AddWorldModelEntities();
	void					ClearPortalStates();
	bool					ReadBinaryAreaPortals( idFile* file );
	bool					ReadBinaryNodes( idFile* file );
	idRenderModel* 			ReadBinaryModel( idFile* file );
	void					SetAreaChunk( int areaNum, const idVec3& origin, const idBounds& absBounds );
	void					FreeBprocOwned();
	bool					LoadUbcProcFromFile( idFile* file, const char* debugPath, const char* inMapName, ID_TIME_T inMapTimeStamp, bool isCache, bool hasSource, bool registerModels, bool& outRecipeMismatch, bool& outWasZeroCopy );

	//--------------------------
	// RenderWorld_portals.cpp

	// R7.2: a portal stack's plane space is 1 << PORTAL_PLANE_BITS = 32 slots, every one of them inside the array.
	// A stack uses at most MAX_PORTAL_SIDE_PLANES side planes; a view's stack keeps the portal's own plane behind
	// them ( PORTAL_PLANE_RESERVE ). At the side limit we just stop cropping the view down, which is still
	// correct, just conservative
	static const int PORTAL_PLANE_BITS		= 5;
	static const int MAX_PORTAL_PLANES		= 1 << PORTAL_PLANE_BITS;
	static const int MAX_PORTAL_SIDE_PLANES	= 20;
	static const int PORTAL_PLANE_RESERVE	= 1;
	static_assert( MAX_PORTAL_SIDE_PLANES + PORTAL_PLANE_RESERVE <= MAX_PORTAL_PLANES, "a portal stack's side planes and the portal's own plane must fit its plane space" );

	struct portalStack_t
	{
		const portal_t* 		p;
		const portalStack_t* 	next;
		// positive side is outside the visible frustum
		int						numPortalPlanes;
		idPlane					portalPlanes[MAX_PORTAL_PLANES];
		idScreenRect			rect;
	};

	bool					CullEntityByPortals( const idRenderEntityLocal* entity, const portalStack_t* ps );
	void					AddAreaViewEntities( int areaNum, const portalStack_t* ps );

	bool					CullLightByPortals( const idRenderLightLocal* light, const portalStack_t* ps );
	void					AddAreaViewLights( int areaNum, const portalStack_t* ps );

	// RB begin
	bool					CullEnvprobeByPortals( const RenderEnvprobeLocal* probe, const portalStack_t* ps );
	void					AddAreaViewEnvprobes( int areaNum, const portalStack_t* ps );
	// RB end

	void					AddAreaToView( int areaNum, const portalStack_t* ps );
	idScreenRect			ScreenRectFromWinding( const idWinding* w, const viewEntity_t* space );
	bool					PortalIsFoggedOut( const portal_t* p );
	void					FloodViewThroughArea_r( const idVec3& origin, int areaNum, const portalStack_t* ps );
	void					FlowViewThroughPortals( const idVec3& origin, int numPlanes, const idPlane* planes );
	void					BuildConnectedAreas_r( int areaNum );
	void					BuildConnectedAreas();
	void					FindViewLightsAndEntities();

	void					FloodLightThroughArea_r( idRenderLightLocal* light, int areaNum, const portalStack_t* ps );
	void					FlowLightThroughPortals( idRenderLightLocal* light );

	int						NumPortals() const;
	qhandle_t				FindPortal( const idBounds& b ) const;
	void					SetPortalState( qhandle_t portal, int blockingBits );
	int						GetPortalState( qhandle_t portal );
	bool					AreasAreConnected( int areaNum1, int areaNum2, portalConnection_t connection ) const;
	void					FloodConnectedAreas( portalArea_t* area, int portalAttributeIndex );
	idScreenRect& 			GetAreaScreenRect( int areaNum ) const
	{
		return areaScreenRect[areaNum];
	}


	//--------------------------
	// RenderWorld.cpp


	void					AddEntityRefToArea( idRenderEntityLocal* def, portalArea_t* area );
	void					AddLightRefToArea( idRenderLightLocal* light, portalArea_t* area );
	void					AddEnvprobeRefToArea( RenderEnvprobeLocal* probe, portalArea_t* area ); // RB

	void					RecurseProcBSP_r( modelTrace_t* results, int parentNodeNum, int nodeNum, float p1f, float p2f, const idVec3& p1, const idVec3& p2 ) const;
	void					BoundsInAreas_r( int nodeNum, const idBounds& bounds, int* areas, int* numAreas, int maxAreas ) const;

	float					DrawTextLength( const char* text, float scale, int len = 0 );

	void					FreeInteractions();

	void					PushFrustumIntoTree_r( idRenderEntityLocal* def, idRenderLightLocal* light, const frustumCorners_t& corners, int nodeNum );
	void					PushFrustumIntoTree( idRenderEntityLocal* def, idRenderLightLocal* light, const idRenderMatrix& frustumTransform, const idBounds& frustumBounds );
	void					PushEnvprobeIntoTree_r( RenderEnvprobeLocal* probe, int nodeNum ); // RB

	idRenderModelDecal* 	AllocDecal( qhandle_t newEntityHandle, int startTime );
	idRenderModelOverlay* 	AllocOverlay( qhandle_t newEntityHandle, int startTime );

	//-------------------------------
	// tr_light.c
	void					CreateLightDefInteractions( idRenderLightLocal* const ldef, const int renderViewID );

// RB begin

	//--------------------------
	// RenderWorld_lightgrid.cpp

//private:
	void					SetupLightGrid();

	void					WriteLightGridsToFile( const char* filename );
	void					WriteLightGrid( idFile* fp, const LightGrid& lightGrid );

	bool					LoadLightGridFile( const char* name );
	// ---- TRACK J ( WP-J28 ) ----
	// forceReload: the bake has just written the atlases, so every image is read from its file again, even one
	// ImageFromFile found still loaded ( an older atlas of the same name )
	void					LoadLightGridImages( bool forceReload = false );
	// ---- END TRACK J ----

	bool					ParseLightGridPoints( idLexer* src, idFile* fileOut );
	bool					ReadBinaryLightGridPoints( idFile* file );
	bool					loadedLightGridHasMapCRC;
	unsigned int			loadedLightGridMapCRC;
	uint32_t				loadedLightGridSourceVersion;
// RB end

	// ---- WP-E3 ( Wave 2C ): baked emissive panels & .map dials ----
	idList<emissivePanel_t, TAG_RENDER>			emissivePanels;
	idList<idList<int, TAG_RENDER>, TAG_RENDER>	areaSurfaceToPanel;

	void					ParseEmissivePanels( idLexer* src, idFile* fileOut );
	bool					ReadBinaryEmissivePanels( idFile* file );
	void					RebuildEmissivePanelLookup();
	virtual void			ResetEmissivePanelDials() override;
	virtual void			SetEmissivePanelDials( const char* name, unsigned int geometryCRC, const idVec3& color, float scale, float bake ) override;
	virtual void			FinishEmissivePanelDials() override;
	virtual int				AreaNumForWorldModel( const idRenderModel* worldModel ) const override;
	virtual bool			HasEmissivePanels() const override
	{
		return emissivePanels.Num() > 0;
	}
	virtual const emissivePanel_t* FindEmissivePanelForAreaSurface( int areaNum, int surfaceNum ) const override;
	// ---- END WP-E3 ----

	// ---- WP-DL1 ( Wave 3D ): brush-blended func_decal projections from .proc / .bproc v6 ----
	idList<decalProj_t, TAG_RENDER>				decalProjs;
	idList<decalProjRuntime_t, TAG_RENDER>		decalProjRuntimes;
	idList<idList<int, TAG_RENDER>, TAG_RENDER>	areaSurfaceToDecalProj;	// > 0: 1-based decalProjRuntimes index; -1: discrete fallback

	void					ParseDecalProjs( idLexer* src, idFile* fileOut );
	bool					ReadBinaryDecalProjs( idFile* file );
	void					RebuildDecalProjLookup();
	virtual bool			HasDecalProjs() const override
	{
		return decalProjs.Num() > 0;
	}
	virtual uint16			FindDecalProjForAreaSurface( int areaNum, int surfaceNum, bool& isFallback ) const override;
	virtual const decalProjRuntime_t* GetDecalProjRuntime( uint16 decalProjId ) const override;
	// ---- END WP-DL1 ----

	// ---- WP-J16 ( Wave 4A ): static level water/transmitter surfaces carrying "caustics [amp]" ----
	struct causticSurface_t
	{
		idBounds	bounds;
		float		planeZ;
		float		amp;
	};
	idList<causticSurface_t, TAG_RENDER>		causticSurfaces;
	// ---- END WP-J16 ----

	// ---- WP-SL5: brush sharelocks ('SHRL') & Candidate (B) area stamping ----
	struct shareChunk_t
	{
		idStr		modelName;
	};
	struct sharePlace_t
	{
		int32_t		chunkIndex = -1;
		uint32_t	flags = 0u;
		int32_t		areaNum = -1;
		double		origin[3] = { 0.0, 0.0, 0.0 };
		double		rotation[9] = { 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0 };
	};
	struct shareAreaBounds_t
	{
		int32_t		areaNum = -1;
		idBounds	bounds;
		shareAreaBounds_t() { bounds.Clear(); }
	};
	struct shareAreaStats_t
	{
		int			areaNum = -1;
		int			copies = 0;
		int			surfaces = 0;
		int			verts = 0;
		int			indexes = 0;
		size_t		bytes = 0;
	};

	idList<shareChunk_t, TAG_RENDER>			shareChunks;
	idList<sharePlace_t, TAG_RENDER>			sharePlaces;
	idList<shareAreaBounds_t, TAG_RENDER>		shareAreaBounds;
	bool										shareStamped = false;
	int											shareStampedCopies = 0;
	int											shareStampedSurfaces = 0;
	int											shareStampedVerts = 0;
	size_t										shareStampedBytes = 0;
	idList<shareAreaStats_t, TAG_RENDER>		shareAreaStats;

	void					ParseSharePlaces( idLexer* src );
	void					StampSharePlaces( bool registerNewAreaModels = true );
	bool					IsBprocReferencedModel( const idRenderModel* model ) const;
	void					TrackBprocStampedTri( srfTriangles_t* tri );
	// ---- END WP-SL5 ----

	// ---- WP-RR10 ( RR-D6 ): sparse per-world ellipsoid gore cutout pool (RenderWorld_wounds.cpp; slot 0 = inactive sentinel) ----
	idList<gpuWoundRecord_t, TAG_RENDER>		entityWounds;
	idList<int16, TAG_RENDER>					entityWoundSlot;	// indexed by entityHandle (-1 = unwounded)
	idList<uint16, TAG_RENDER>					freeEntityWoundSlots;

	void					ResetEntityWounds();
	void					ClearEntityWoundSlot( qhandle_t entityHandle );
	// ---- END WP-RR10 ----

	// ---- WP-RR11 ( RR-D8 ): sparse world-space splat atlas ----
	std::atomic<class idWorldSplatAtlas*>	worldSplats{ nullptr };
	virtual bool				ProjectWorldSplat( const idVec3& origin, const idVec3& dir, float radius, byte splatType, float strength = 1.0f ) override;
	virtual void				ClearWorldSplats() override;
	virtual bool				HasAnyWorldSplats() const override;
	bool						BoundsTouchWorldSplats( int areaIndex, const idBounds& worldBounds ) const;
	virtual void				SerializeWorldSplatsRLE( idList<byte>& outBytes ) const override;
	virtual bool				DeserializeWorldSplatsRLE( const byte* data, int len ) override;
	// ---- END WP-RR11 ----

	// Sink Render Bridge: synthetic single-area world
	virtual bool				InitForExternalBridge( const char* sceneName, const idBounds& initialBounds ) override;
	virtual void				SetExternalBridgeWorldBounds( const idBounds& bounds ) override;
	virtual void				SetExternalBridgeMapName( const char* sceneName ) override;

	// ---- WP-EMISSIVE-LIGHTS ( SFX-D13 ): authoritative world-owned Tier-1 emissive proxy tables ----
	idList<emissiveProxyLight_t, TAG_RENDER>		emissiveProxyLights;
	idList<byte, TAG_RENDER>						lightHandleIsEmissiveProxy;
	idList<int, TAG_RENDER>							lightHandleToEmissiveProxy;
	idList<idList<byte, TAG_RENDER>, TAG_RENDER>	areaSurfaceHasEmissiveProxy;
	bool											emissiveProxyLightsBuilt;
	bool											lightGridHasBakedFile;
	bool											lightGridEmissiveProxiesBaked;
	bool											emissiveProxyBakeOverride;
	int												emissivePanelDialSerial;
	int												emissiveProxyCachedPanelSerial;
	float											emissiveProxyCachedMinArea;
	float											emissiveProxyCachedMaxSpan;
	float											emissiveProxyCachedCone;
	int												emissiveProxyCachedMode;
	bool											emissiveProxyCachedActive;
	float											emissiveProxyCachedScale;
	float											emissiveProxyCachedLightScale;
	float											emissiveProxyCachedShadowSoftness;
	bool											emissiveProxyCachedSpecular;
	float											emissiveProxyCachedMaxDist;
	bool											emissiveProxyCachedVolumetric;
	int												emissiveProxyLastUpdateFrame;
	bool											emissiveProxyInteractionsBuilt;
	int												emissiveProxyRebuildPendingFrames;
	bool											emissiveProxyInteractBuildPending;
	bool											emissiveProxyCachedIsBake;
	int												emissiveProxyCachedMaterialFrees;

	bool						AreEmissiveProxiesActive() const;
	bool						HasEmissiveProxyLights() const
	{
		return emissiveProxyLights.Num() > 0;
	}
	ID_INLINE bool				IsLightHandleEmissiveProxy( qhandle_t lightHandle ) const
	{
		return lightHandle >= 0 && lightHandle < lightHandleIsEmissiveProxy.Num() && lightHandleIsEmissiveProxy[lightHandle] != 0;
	}
	const emissiveProxyLight_t*	FindEmissiveProxyByLightHandle( qhandle_t lightHandle ) const;
	bool						IsAreaSurfaceCoveredByEmissiveProxy( int areaNum, int surfaceNum ) const;
	idVec3						EvaluateEmissiveProxyRadiance( const emissiveProxyLight_t& proxy, const renderView_t* view, bool isBake, bool reference ) const;
	void						ClearEmissiveProxyLights( bool freeLightDefs );
	void						BuildEmissiveProxyLights();
	void						UpdateEmissiveProxyLights( const viewDef_t* viewDef, const renderView_t* fallbackView = NULL );
	void						FlushPendingEmissiveProxyWork( bool immediate = false );
	// ---- END WP-EMISSIVE-LIGHTS ----
};

// WP-EMISSIVE-LIGHTS (SFX-G4, F1 P0-2): 0 B growth on viewLight_t and idRenderLightLocal;
// survives R_ReCreateWorldReferences automatically via authoritative idRenderWorldLocal::lightHandleIsEmissiveProxy.
ID_INLINE bool R_IsEmissiveProxyLight( const idRenderLightLocal* light )
{
	return light != NULL && light->world != NULL && light->world->IsLightHandleEmissiveProxy( light->index );
}

// if an entity / light combination has been evaluated and found to not genrate any surfaces or shadows,
// the constant INTERACTION_EMPTY will be stored in the interaction table, int contrasts to NULL, which
// means that the combination has not yet been tested for having surfaces.
static idInteraction* const INTERACTION_EMPTY = ( idInteraction* )1;

/*
===================
idRenderWorldLocal::GetInteraction
===================
*/
//puncho - interaction index (P2 review): the light walk reads this once per entity ref, so the dense table alone,
// the default and stock case, stays inline; the sparse index and the verify mode that keeps both tables go out of
// line. Defs added after the table was sized have no row or column, and a world without a table has zero of each
ID_INLINE idInteraction* idRenderWorldLocal::GetInteraction( int light, int entity ) const
{
	if( interactionIndex != NULL )
	{
		return GetIndexedInteraction( light, entity );
	}
	if( ( unsigned int )light >= ( unsigned int )interactionTableHeight || ( unsigned int )entity >= ( unsigned int )interactionTableWidth )
	{
		return NULL;
	}
	return interactionTable[( size_t )light * interactionTableWidth + entity];
}

void R_ListRenderLightDefs_f( const idCmdArgs& args );
void R_CheckOpenAreas_f( const idCmdArgs& args );
void R_ListRenderEntityDefs_f( const idCmdArgs& args );
void R_ListRenderDefCounts_f( const idCmdArgs& args );	//puncho - render defs (2R R4.3)
void R_ListEmissivePanels_f( const idCmdArgs& args );		// WP-E3 (Wave 2C)
void R_ProcVerifyBinary_f( const idCmdArgs& args );			// WP-BC2
void R_ProcDumpText_f( const idCmdArgs& args );				// WP-BC2
void R_TestWorldSplats_f( const idCmdArgs& args );			// WP-RR11
void R_ClearWorldSplats_f( const idCmdArgs& args );			// WP-RR11
void R_WorldSplatInfo_f( const idCmdArgs& args );			// WP-RR11
bool R_WorldSplatsNeedsFlush( const idRenderWorldLocal* world );	// WP-RR11
void R_WorldSplatsShutdownWorlds();							// WP-RR11

// X0 ( D42, D73 ): flags the one parallel light of the world that is its sun; per world, never per view
void R_PickPrimarySun( idRenderWorldLocal* world );

// WP-RR9 (A-P2-17): conservative local-space wind sway displacement pad for entity bounds & portal culling
float R_ComputeEntityWindSwayPad( const idRenderEntityLocal* entity, float windIntensity );

#endif /* !__RENDERWORLDLOCAL_H__ */
