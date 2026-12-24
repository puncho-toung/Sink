/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

#ifndef __CLIP_H__
#define __CLIP_H__

/*
===============================================================================

  Handles collision detection with the world and between physics objects.

===============================================================================
*/

#define CLIPMODEL_ID_TO_JOINT_HANDLE( id )	( ( id ) >= 0 ? INVALID_JOINT : ((jointHandle_t) ( -1 - id )) )
#define JOINT_HANDLE_TO_CLIPMODEL_ID( id )	( -1 - id )

class idClip;
class idClipModel;
class idEntity;
struct cmQueryContext_t;

//===============================================================
//
//	idClipModel
//
//===============================================================

class idClipModel
{

	friend class idClip;

public:
	static constexpr uint32 INVALID_TOUCH_SLOT = 0xFFFFFFFFu;

	idClipModel();
	explicit idClipModel( const char* name );
	explicit idClipModel( const idTraceModel& trm );
	explicit idClipModel( const idTraceModel& trm, bool persistantThroughSave );
	explicit idClipModel( const int renderModelHandle );
	explicit idClipModel( const idClipModel* model );
	~idClipModel();

	idClipModel( const idClipModel& ) = delete;
	idClipModel&			operator=( const idClipModel& ) = delete;

	bool					LoadModel( const char* name );
	void					LoadModel( const idTraceModel& trm, bool persistantThroughSave = true );
	void					LoadModel( const int renderModelHandle );

	void					Save( idSaveGame* savefile ) const;
	void					Restore( idRestoreGame* savefile );

	void					MarkKinematicMove( const idVec3& previousOrigin, const idMat3& previousAxis );
	void					Link( idClip& clp );				// must have been linked with an entity and id before
	void					Link( idClip& clp, idEntity* ent, int newId, const idVec3& newOrigin, const idMat3& newAxis, int renderModelHandle = -1 );
	void					Unlink();						// unlink from sectors
	void					SetPosition( const idVec3& newOrigin, const idMat3& newAxis );	// unlinks the clip model
	void					Translate( const idVec3& translation );							// unlinks the clip model
	void					Rotate( const idRotation& rotation );							// unlinks the clip model
	void					Enable();						// enable for clipping
	void					Disable();					// keep linked but disable for clipping
	void					SetMaterial( const idMaterial* m );
	const idMaterial* 		GetMaterial() const;
	void					SetContents( int newContents );		// override contents
	int						GetContents() const;
	//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md §3.2, WP-A3): the collision group, 0 = none. A moving
	// model with a group never clips against a candidate of the same group (idClip::GetTraceClipModels); point traces
	// have no moving model and see everything. Set by the owner at spawn and after restore, never saved
	void					SetGroup( short newGroup );
	short					GetGroup() const;
	//puncho end
	void					SetEntity( idEntity* newEntity );
	idEntity* 				GetEntity() const;
	void					SetId( int newId );
	int						GetId() const;
	void					SetOwner( idEntity* newOwner );
	idEntity* 				GetOwner() const;
	const idBounds& 		GetBounds() const;
	const idBounds& 		GetAbsBounds() const;
	const idVec3& 			GetOrigin() const;
	const idMat3& 			GetAxis() const;
	bool					IsTraceModel() const;			// returns true if this is a trace model
	bool					IsRenderModel() const;		// returns true if this is a render model
	bool					IsLinked() const;				// returns true if the clip model is linked
	bool					IsEnabled() const;			// returns true if enabled for collision detection
	bool					IsEqual( const idTraceModel& trm ) const;
	cmHandle_t				Handle() const;				// returns handle used to collide vs this model
	cmHandle_t				Handle( cmQueryContext_t* ctx ) const;	// WP-CQ4: thread-safe handle resolution using per-worker TRM slot
	uint32					GetTouchSlot() const;		// WP-CQ4: dense free-list-recycled touch slot (INVALID_TOUCH_SLOT when unlinked)
	const idTraceModel* 	GetTraceModel() const;
	void					GetMassProperties( const float density, float& mass, idVec3& centerOfMass, idMat3& inertiaTensor ) const;

	static bool				CheckModel( const char* name );	//puncho - R1.3: report load success independently of the world's handle 0
	static void				ClearTraceModelCache();
	static int				TraceModelCacheSize();
	static int				GetTraceModelCacheCount();

	static void				SaveTraceModels( idSaveGame* savefile );
	static void				RestoreTraceModels( idRestoreGame* savefile );

private:
	bool					enabled;				// true if this clip model is used for clipping
	short					group;					// ai-avoidance (WP-A3): collision group, 0 = none; in the padding after enabled
	//puncho start - R1.3: collisionModelHandle names a loaded model, the world's 0 included; unsaved, in the padding before entity
	bool					collisionModelLoaded;
	//puncho end
	idEntity* 				entity;					// entity using this clip model
	int						id;						// id for entities that use multiple clip models
	idEntity* 				owner;					// owner of the entity that owns this clip model
	idVec3					origin;					// origin of clip model
	idMat3					axis;					// orientation of clip model
	idBounds				bounds;					// bounds
	idBounds				absBounds;				// absolute bounds
	const idMaterial* 		material;				// material for trace models
	int						contents;				// all contents ored together
	cmHandle_t				collisionModelHandle;	// handle to collision model
	int						traceModelIndex;		// trace model used for collision detection
	int						renderModelHandle;		// render model def handle

	struct clipLink_s* 		clipLinks;				// links into sectors
	unsigned int			touchCount;
	uint32					touchSlot;				// WP-CQ4: dense per-clipWorld dedup slot (unsaved; assigned in Link, recycled in Unlink)
	idClip*					clipWorld;				// WP-CQ4: clip world owning touchSlot (unsaved; NULL when unlinked)
	int						sjIndex = -1;			// transient game-thread registry slot, never serialized
	unsigned				sjOwner = 0;			// packed owner identity at assignment
	friend class idSJClipRegistry;
	void					SJChanged( bool geometry = false );
	void					SJLinked( bool gameClip );
	void					SJRetire();

	void					Init();			// initialize
	void					UnlinkSectorNodes();	// unlink from sector tree without releasing touchSlot
	void					Link_r( struct clipSector_s* node );
	void					SyncPackContents();		// CQ2: keep linked sectors' packed activeContents true

	static int				AllocTraceModel( const idTraceModel& trm, bool persistantThroughSaves = true );
	static void				FreeTraceModel( int traceModelIndex );
	static idTraceModel* 	GetCachedTraceModel( int traceModelIndex );
	static int				GetTraceModelHashKey( const idTraceModel& trm );
	static struct trmCache_s* 		GetTraceModelEntry( int traceModelIndex );
};


ID_INLINE void idClipModel::Translate( const idVec3& translation )
{
	Unlink();
	origin += translation;
}

ID_INLINE void idClipModel::Rotate( const idRotation& rotation )
{
	Unlink();
	origin *= rotation;
	axis *= rotation.ToMat3();
}

ID_INLINE void idClipModel::Enable()
{
	if( !enabled )
	{
		enabled = true;
		if( clipLinks != NULL )
		{
			SyncPackContents();
		}
		if( sjIndex >= 0 ) SJChanged();
	}
}

ID_INLINE void idClipModel::Disable()
{
	if( enabled )
	{
		enabled = false;
		if( clipLinks != NULL )
		{
			SyncPackContents();
		}
		if( sjIndex >= 0 ) SJChanged();
	}
}

ID_INLINE void idClipModel::SetMaterial( const idMaterial* m )
{
	if( material != m )
	{
		material = m;
		if( sjIndex >= 0 ) SJChanged();
	}
}

ID_INLINE const idMaterial* idClipModel::GetMaterial() const
{
	return material;
}

ID_INLINE void idClipModel::SetContents( int newContents )
{
	if( contents != newContents )
	{
		contents = newContents;
		if( clipLinks != NULL && enabled )
		{
			SyncPackContents();
		}
		if( sjIndex >= 0 ) SJChanged();
	}
}

ID_INLINE int idClipModel::GetContents() const
{
	return contents;
}

//puncho start - ai-avoidance (WP-A3)
ID_INLINE void idClipModel::SetGroup( short newGroup )
{
	if( group != newGroup )
	{
		group = newGroup;
		if( sjIndex >= 0 ) SJChanged();
	}
}

ID_INLINE short idClipModel::GetGroup() const
{
	return group;
}
//puncho end

ID_INLINE void idClipModel::SetEntity( idEntity* newEntity )
{
	if( entity != newEntity )
	{
		entity = newEntity;
		if( sjIndex >= 0 ) SJChanged( true );
	}
}

ID_INLINE idEntity* idClipModel::GetEntity() const
{
	return entity;
}

ID_INLINE void idClipModel::SetId( int newId )
{
	if( id != newId )
	{
		id = newId;
		if( sjIndex >= 0 ) SJChanged();
	}
}

ID_INLINE int idClipModel::GetId() const
{
	return id;
}

ID_INLINE idEntity* idClipModel::GetOwner() const
{
	return owner;
}

ID_INLINE const idBounds& idClipModel::GetBounds() const
{
	return bounds;
}

ID_INLINE const idBounds& idClipModel::GetAbsBounds() const
{
	return absBounds;
}

ID_INLINE const idVec3& idClipModel::GetOrigin() const
{
	return origin;
}

ID_INLINE const idMat3& idClipModel::GetAxis() const
{
	return axis;
}

ID_INLINE bool idClipModel::IsRenderModel() const
{
	return ( renderModelHandle != -1 );
}

ID_INLINE bool idClipModel::IsTraceModel() const
{
	return ( traceModelIndex != -1 );
}

ID_INLINE bool idClipModel::IsLinked() const
{
	return ( clipLinks != NULL );
}

ID_INLINE bool idClipModel::IsEnabled() const
{
	return enabled;
}

ID_INLINE bool idClipModel::IsEqual( const idTraceModel& trm ) const
{
	return ( traceModelIndex != -1 && *GetCachedTraceModel( traceModelIndex ) == trm );
}

ID_INLINE const idTraceModel* idClipModel::GetTraceModel() const
{
	if( !IsTraceModel() )
	{
		return NULL;
	}
	return idClipModel::GetCachedTraceModel( traceModelIndex );
}

ID_INLINE uint32 idClipModel::GetTouchSlot() const
{
	return touchSlot;
}


//===============================================================
//
//	idClip
//
//===============================================================

extern idCVar g_clipParallel;

#ifdef _MSC_VER
	#pragma warning( push )
	#pragma warning( disable : 4324 )	// structure was padded due to alignment specifier
#endif
// WP-CQ4: Per-worker collision query context aligned to 128 B to eliminate L2 cache-line false sharing.
struct alignas( 128 ) clipQueryContext_t
{
	cmQueryContext_t*		cmCtx;
	uint32					touchCount;
	uint32*					touchStamps;
	int						touchStampsCap;
	idClipModel**			gatherBuf;
	int						gatherBufCap;

	// Per-context local stat accumulators (workers never write shared idClip/mapStats/aiStats)
	uint64					translations;
	uint64					rotations;
	uint64					motions;
	uint64					renderModelTraces;
	uint64					contents;
	uint64					contacts;
	uint64					gathers;
	uint64					gatherCandidates;
	uint64					trmQueries;
	uint64					capHits;
	uint64					clipGroupSkipped;

	uint32					deferredRenderTraces = 0;	// cumulative across queries on this context (summed on merge)
	uint32					invalidMoverErrors = 0;		// cumulative non-TRM mover errors (reported on main-thread merge)

	bool					parallelWorker = false;
	bool					deferredRenderTrace = false;	// per-query flag reset at top of each top-level query
};
#ifdef _MSC_VER
	#pragma warning( pop )
#endif

//puncho start - ai-harness: the statistics as one block, so idGameLocal::RunFrame can read them by
// difference around the think loop (plans/ai-harness/00-PLAN.md §2.2, measure-plan §2.1)
// unsigned: the three new counters are never zeroed between PrintStatistics calls and wrap within
// minutes at 200 minions, and the differences RunFrame takes must not overflow signed
struct clipStats_t
{
	unsigned int	numTranslations;
	unsigned int	numRotations;
	unsigned int	numMotions;
	unsigned int	numRenderModelTraces;
	unsigned int	numContents;
	unsigned int	numContacts;
	unsigned int	numGathers;				// ClipModelsTouchingBounds calls (one sector walk each)
	unsigned int	numGatherCandidates;	// clip models those walks handed back
	unsigned int	usQueries;
	unsigned int	numCapHits;
	unsigned int	numTrmQueries;			// touched models with a trace model in Translation, Rotation and Contacts
};
//puncho end

//puncho start - WP-U0: clipCensus (Clip.cpp) counts a query under its entry point while g_clipProfile is above 0
enum clipQuery_t
{
	CLIPQ_TRANSLATION,
	CLIPQ_ROTATION,
	CLIPQ_MOTION,
	CLIPQ_CONTENTS,
	CLIPQ_CONTACTS,
	CLIPQ_TRANSLATION_ENTITIES,
	CLIPQ_MODEL,						// TranslationModel, RotationModel, ContactsModel and ContentsModel
	CLIPQ_GATHER,						// ClipModelsTouchingBounds, on its own or inside one of the queries above
	CLIPQ_GATHER_ENTITIES,				// the gather of EntitiesTouchingBounds
	CLIPQ_NUM
};

// what a query is tested against
enum clipTarget_t
{
	CLIPT_WORLD,
	CLIPT_INLINE,						// a loaded collision model: a brush model of the map or a model file
	CLIPT_TRM,							// a clip model made from a trace model
	CLIPT_RENDER,						// a render model, through idRenderWorld::ModelTrace
	CLIPT_NUM
};
//puncho end

class idClip
{

	friend class idClipModel;

public:
	idClip();

	void					Init();
	void					Shutdown();

	// clip versus the rest of the world
	bool					Translation( trace_t& results, const idVec3& start, const idVec3& end,
										 const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity );
	bool					Rotation( trace_t& results, const idVec3& start, const idRotation& rotation,
									  const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity );
	bool					Motion( trace_t& results, const idVec3& start, const idVec3& end, const idRotation& rotation,
									const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity );
	int						Contacts( contactInfo_t* contacts, const int maxContacts, const idVec3& start, const idVec6& dir, const float depth,
									  const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity );
	int						Contents( const idVec3& start,
									  const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity );

	// special case translations versus the rest of the world
	bool					TracePoint( trace_t& results, const idVec3& start, const idVec3& end,
										int contentMask, const idEntity* passEntity );
	bool					TraceBounds( trace_t& results, const idVec3& start, const idVec3& end, const idBounds& bounds,
										 int contentMask, const idEntity* passEntity );

	// clip versus a specific model
	void					TranslationModel( trace_t& results, const idVec3& start, const idVec3& end,
			const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
			cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis );
	void					RotationModel( trace_t& results, const idVec3& start, const idRotation& rotation,
										   const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
										   cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis );
	int						ContactsModel( contactInfo_t* contacts, const int maxContacts, const idVec3& start, const idVec6& dir, const float depth,
										   const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
										   cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis );
	int						ContentsModel( const idVec3& start,
										   const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
										   cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis );

	// clip versus all entities but not the world
	void					TranslationEntities( trace_t& results, const idVec3& start, const idVec3& end,
			const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity );

	// get a contact feature
	bool					GetModelContactFeature( const contactInfo_t& contact, const idClipModel* clipModel, idFixedWinding& winding, cmQueryContext_t* ctx = NULL ) const;

	// get entities/clip models within or touching the given bounds
	int						EntitiesTouchingBounds( const idBounds& bounds, int contentMask, idEntity** entityList, int maxCount ) const;
	int						ClipModelsTouchingBounds( const idBounds& bounds, int contentMask, idClipModel** clipModelList, int maxCount ) const;
	int						GetMaxGatherClipModels() const;
	uint32					GetMaxTouchSlot() const;

	// WP-CQ4: thread-safe parallel collision query API
	clipQueryContext_t*		AllocQueryContext() const;
	void					FreeQueryContext( clipQueryContext_t* ctx ) const;
	void					MergeQueryContextStats( clipQueryContext_t& ctx );
	void					PrepareRenderModelsForParallelQueries() const;

	int						ClipModelsTouchingBoundsWithContext( clipQueryContext_t& ctx, const idBounds& bounds, int contentMask, idClipModel** clipModelList, int maxCount ) const;
	bool					TranslationWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
													const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity ) const;
	bool					TracePointWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
												   int contentMask, const idEntity* passEntity ) const;
	bool					TraceBoundsWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
													const idBounds& bounds, int contentMask, const idEntity* passEntity ) const;
	bool					RotationWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idRotation& rotation,
												 const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity ) const;
	bool					MotionWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
											   const idRotation& rotation, const idClipModel* mdl, const idMat3& trmAxis,
											   int contentMask, const idEntity* passEntity ) const;
	int						ContentsWithContext( clipQueryContext_t& ctx, const idVec3& start,
												 const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity ) const;
	int						ContactsWithContext( clipQueryContext_t& ctx, contactInfo_t* contacts, const int maxContacts,
												 const idVec3& start, const idVec6& dir, const float depth,
												 const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity ) const;

	const idBounds& 		GetWorldBounds() const;
	idClipModel* 			DefaultClipModel();

	// stats and debug drawing
#if !defined( ID_RETAIL )
	void					SelfTest( int count, int seed );	//puncho - dev guard (P2 review): clipSelfTest
	//puncho start - WP-U0: clipTraceTest and clipSectorTest, digests to compare one build's queries with another's
	void					TraceTest( int count, int seed );
	void					SectorTest( int count, int seed );
	//puncho end
	void					ParallelTest( int count, int seed, int numThreads );
#endif
	void					PrintStatistics();
	//puncho start - WP-U0: clipCensus; the last numTics tics, or everything since the reset or the map load when numTics is 0
	void					PrintCensus( int numTics ) const;
	void					ResetCensus();
	//puncho end
	//puncho start - ai-harness: copies all nine counters without zeroing them
	void					GetStatistics( clipStats_t& stats ) const;
	void GetMapStatistics( clipStats_t& stats ) const { stats = mapStats; }
	//puncho end
	void					DrawClipModels( const idVec3& eye, const float radius, const idEntity* passEntity );
	bool					DrawModelContactFeature( const contactInfo_t& contact, const idClipModel* clipModel, int lifetime ) const;

private:
	int						sectorDepth;
	int						numClipSectors;
	struct clipSector_s* 	clipSectors;
	idBounds				worldBounds;
	idClipModel				defaultClipModel;
	mutable clipStats_t mapStats;
	mutable int queryDepth;
	mutable int				profileLevel;	//puncho - WP-U0: g_clipProfile as the outermost open query found it
#if defined( _DEBUG )
	mutable int				sectorGatherDepth;
public:
	int						GetSectorGatherDepth() const
	{
		return sectorGatherDepth;
	}
private:
#endif
	uint64 BeginQuery( clipQuery_t type ) const;
	void EndQuery( uint64 start ) const;
	mutable unsigned int				touchCount;
	uint32								nextTouchSlot;
	idList<uint32, TAG_PHYSICS_CLIP>	freeTouchSlots;
#if !defined( ID_RETAIL )
	mutable idClipModel**	verifyBuffer;		// CQ2: persistent heap scratch for g_clipSectorVerify (never on stack)
	mutable int				verifyBufferCap;
#endif
	// statistics
	int						numTranslations;
	int						numRotations;
	int						numMotions;
	int						numRenderModelTraces;
	int						numContents;
	int						numContacts;
	//puncho start - ai-harness: mutable like touchCount, ClipModelsTouchingBounds is const; unsigned so the wrap is defined
	mutable unsigned int	numGathers;
	mutable unsigned int	numGatherCandidates;
	unsigned int			numTrmQueries;
	unsigned int			numDeferredRenderTraces;
	//puncho end

private:
	struct clipSector_s* 	CreateClipSectors_r( const int depth, const idBounds& bounds, idVec3& maxSector );
	uint32					AllocTouchSlot();
	void					FreeTouchSlot( uint32 slot );
	void					AdvanceTouchCount() const;
	template< bool CENSUS >
	void					ClipModelsTouchingBounds_r( const struct clipSector_s* node, struct listParms_s& parms ) const;
	template< bool CENSUS >
	void					ClipModelsTouchingBoundsPacked_r( const struct clipSector_s* node, struct listParms_s& parms ) const;
	void					ClipModelsTouchingBoundsCtx_r( const struct clipSector_s* node, struct ctxListParms_s& parms ) const;
	void					ClipModelsTouchingBoundsPackedCtx_r( const struct clipSector_s* node, struct ctxListParms_s& parms ) const;
#if !defined( ID_RETAIL )
	void					VerifyGather( const struct listParms_s& parms, bool usedPack ) const;
#endif
	int						GatherClipModels( clipQuery_t type, const idBounds& bounds, int contentMask, idClipModel** clipModelList, int maxCount ) const;	//puncho - WP-U0: ClipModelsTouchingBounds, filed under type
	const idTraceModel* 	TraceModelForClipModel( const idClipModel* mdl ) const;
	int						GetTraceClipModels( const idBounds& bounds, int contentMask, const idEntity* passEntity, const idClipModel* mdl, idClipModel** clipModelList, int maxCount ) const;	//puncho - ai-avoidance (WP-A3): mdl is the moving model, its group skips candidates
	int						GetTraceClipModelsWithContext( clipQueryContext_t& ctx, const idBounds& bounds, int contentMask, const idEntity* passEntity, const idClipModel* mdl, idClipModel** clipModelList, int maxCount ) const;
	bool					TranslationWithTrm( trace_t& results, const idVec3& start, const idVec3& end,
												const idClipModel* mdl, const idTraceModel* trm, const idMat3& trmAxis,
												int contentMask, const idEntity* passEntity );
	bool					TranslationWithTrmWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
														   const idClipModel* mdl, const idTraceModel* trm, const idMat3& trmAxis,
														   int contentMask, const idEntity* passEntity ) const;
	bool					TestCandidateTranslation( trace_t& results, const idVec3& start, const idVec3& end,
													  const idTraceModel* trm, const idMat3& trmAxis, const float radius,
													  int contentMask, idClipModel* touch, const struct clipCullQuery_s* cullQuery,
													  bool cullEnabled, bool verifyEnabled, unsigned int* trmQueries );
	bool					TestCandidateTranslationWithContext( clipQueryContext_t& ctx, trace_t& results, const idVec3& start, const idVec3& end,
																 const idTraceModel* trm, const idMat3& trmAxis, const float radius,
																 int contentMask, const idClipModel* touch, const struct clipCullQuery_s* cullQuery,
																 bool cullEnabled, uint64* trmQueries ) const;
	void					TraceRenderModel( trace_t& trace, const idVec3& start, const idVec3& end, const float radius, const idMat3& axis, const idClipModel* touch, int& outHitId ) const;
	bool					TraceRenderModelWithContext( clipQueryContext_t& ctx, trace_t& trace, const idVec3& start, const idVec3& end, const float radius, const idMat3& axis, const idClipModel* touch, int& outHitId ) const;
	//puncho start - WP-U0: one collision manager call just made, for the census; touch is NULL for the world
	void					CountModel( const idClipModel* touch, const idTraceModel* trm, bool hit ) const;
	void					CountHandle( cmHandle_t model, const idTraceModel* trm, bool hit ) const;
	void					CensusModel( clipTarget_t target, bool hasTrm, bool hit ) const;
	void					CensusRenderModel( uint64 traceStart, bool hasTrm, bool hit ) const;
#if !defined( ID_RETAIL )
	void					BeginTest( struct clipTestScene_s& scene );
	void					EndTest( struct clipTestScene_s& scene );
#endif
	//puncho end
};


ID_INLINE bool idClip::TracePoint( trace_t& results, const idVec3& start, const idVec3& end, int contentMask, const idEntity* passEntity )
{
	Translation( results, start, end, NULL, mat3_identity, contentMask, passEntity );
	return ( results.fraction < 1.0f );
}

ID_INLINE const idBounds& idClip::GetWorldBounds() const
{
	return worldBounds;
}

ID_INLINE idClipModel* idClip::DefaultClipModel()
{
	return &defaultClipModel;
}

#endif /* !__CLIP_H__ */
