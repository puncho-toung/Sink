#include "precompiled.h"
#pragma hdrstop

#include "../Game_local.h"
#include "../FluidSystem.h"
#include "../FluidContainer.h"
#include "../../cm/CollisionModel_world.h"
#include "../../sunkjolt/SJ_Collider.h"
#include "../../sunkjolt/SJ_Ragdoll.h"
#include "Physics_SJWorld.h"
#include "Physics_SJPlayer.h"
#include "Physics_SJLight.h"
#include "Physics_SJRagdoll.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

struct sjFluidBridgeCtx_t
{
	bool		hasFluidBounds = false;
	idBounds	activeFluidBounds;
};

static bool SJ_BridgeFluidQuery( const float worldBoundsMin[3], const float worldBoundsMax[3], sjFluidProbe_t& outProbe, void* user )
{
	outProbe = sjFluidProbe_t{};
	idBounds bounds;
	bounds[0].Set( worldBoundsMin[0], worldBoundsMin[1], worldBoundsMin[2] );
	bounds[1].Set( worldBoundsMax[0], worldBoundsMax[1], worldBoundsMax[2] );
	const sjFluidBridgeCtx_t* ctx = static_cast<const sjFluidBridgeCtx_t*>( user );
	if( ctx != NULL && ctx->hasFluidBounds )
	{
		outProbe.hasActiveBounds = true;
		for( int k = 0; k < 3; ++k )
		{
			outProbe.activeBoundsMin[k] = ctx->activeFluidBounds[0][k];
			outProbe.activeBoundsMax[k] = ctx->activeFluidBounds[1][k];
		}
		if( !bounds.IntersectsBounds( ctx->activeFluidBounds ) )
		{
			return false;
		}
	}
	sjFluidSample_t sample;
	if( !SJ_FluidSampleColumnBounds( bounds, sample ) || !sample.hasSpan || sample.totalLiquidDepth <= 0.25f )
	{
		return false;
	}
	outProbe.hasFluid = true;
	outProbe.surfaceZ = sample.surfaceZ;
	outProbe.floorZ = sample.crustTopZ;
	outProbe.relDensity = sample.effectiveDensity;
	outProbe.velocity[0] = sample.velocity.x;
	outProbe.velocity[1] = sample.velocity.y;
	outProbe.velocity[2] = sample.velocity.z;
	outProbe.linearDrag = idMath::ClampFloat( 0.5f, 4.0f, 0.75f * std::sqrt( Max( 1.0f, sample.effectiveViscosity ) ) );
	outProbe.angularDrag = 0.5f * outProbe.linearDrag;
	outProbe.wetFraction = sample.wetFraction;
	outProbe.hasWetCentroid = sample.hasWetCentroid;
	outProbe.wetCentroid[0] = sample.wetCentroidXY.x;
	outProbe.wetCentroid[1] = sample.wetCentroidXY.y;
	return true;
}

static idCVar sj_rigidBodies( "sj_rigidBodies", "1", CVAR_GAME | CVAR_BOOL,
	"simulate eligible props in sunkJolt on single-player and authoritative multiplayer hosts (0 rolls back to legacy idPhysics_RigidBody)" );

// Game thread only. A link can be temporary (push/rollback, collision
// exclusion, etc.). Sample the final state once, after native physics.
// Neither native pointers nor handles to CM's scratch trace model escape.
class idSJClipRegistry
{
	struct record_t
	{
		idClipModel* clip;
		idEntity* entity;
		idVec3 lastOrigin;
		idMat3 lastAxis;
		bool placed;
		uint64 serial;
		sjShapeRef_t shape;
		int next;
		int dynamicIndex = -1;
		bool dirty, snap, failed, held;
		bool isCompound = false;
		bool wasFluidSubmerged = false;
		bool wasFluidBuoyant = false;
		float lastFluidSurfaceZ = -1.0e30f;
		idVec3 lastFluidVel = vec3_zero;
		bool isDamming = false;
		idVec3 damRestOrigin = vec3_zero;
		bool deferredMoverPose = false;
		bool deferredMoverSnap = false;
		bool hasAppliedEdit = false;
		sjColliderEdit_t lastAppliedEdit{};
		sjRigidInput_t lastAppliedInput{};
	};
	struct movedProp_t
	{
		uint64 serial;
		unsigned spawn;
		idVec3 oldOrigin;
		idMat3 oldAxis;
		idVec3 newOrigin;
		idMat3 newAxis;
	};
	struct pendingRigid_t
	{
		int entityNum;
		idVec3 curAngMom;
		idVec3 savedAngMom;
		bool wasFluidSubmerged = false;
		bool wasFluidBuoyant = false;
		float lastFluidSurfaceZ = -1.0e30f;
		idVec3 lastFluidVel = vec3_zero;
	};
	idList<record_t> records;
	idList<int> dirty;
	idList<int> emittedDirty;
	idList<int> deferredDirty;
	idList<int> retainedDirty;
	idList<sjColliderEdit_t> edits;
	idList<sjRigidInput_t> inputs;
	idList<unsigned> visuals;
	idList<movedProp_t> movedProps;
	idList<sjContactedActor_t> contactedActors;
	idList<int> dynamics;
	idList<uint64> activeCarrySerials;
	idList<sjFluidDamBox_t> fluidDams;
	idList<sjFluidDamBox_t> lastSubmittedFluidDams;
	sjFluidBridgeCtx_t fluidBridgeCtx;
	bool fluidCallbackInstalled = false;
	bool hadAnyFluidSubmergedRecords = false;
	bool pendingHasFluidSubmergence = false;
	uint32 lastFluidWakeSimStamp = 0;
	uint64 lastFluidQueryPubStamp = 0;
	uint32 lastFluidDamSimStamp = 0;
	bool lastFluidActiveForWake = false;
	bool hasPendingFluidWake = false;
	bool anyRigidMovedOrSleptThisTick = false;
	bool grant = true, mixed = false, wasFreezeAll = false;
	bool hasPendingActorActions = false;
	bool hasPendingSleepFlush = false;
	idClipModel* publishing = NULL;
	bool enabled = false;
	unsigned credit = 0, awake = 0, relinks = 0, impacts = 0, nativeShapes = 0;
	unsigned grantedTick = 0, totalTick = 0;
	double lastStepUs = 0.0, lastRelinkUs = 0.0;
	unsigned lastRelinked = 0;
	idList<sjShapeRef_t> models;
	idHashIndex members;
	int freeHead = -1;
	int mask = 0;
	unsigned generation = 0;
	uint64 serial = 0;
	unsigned failures = 0, points = 0;
	idList<sjGameSleepEvent_t> pendingSleepEvents;
	bool hasPendingRestore = false;
	bool pendingEnabled = false;
	unsigned pendingCredit = 0;
	bool pendingGrant = true;
	bool pendingMixed = false;
	idList<pendingRigid_t> pendingRigids;
	idList<byte> pendingBlob;
	idVec3 lastRagdollGravity = vec3_zero;
	float lastRagdollSettleTime = -1.0f;
	bool ragdollParamsSynced = false;

	static int Key( const idEntity* ent ) { return int( reinterpret_cast<uintptr_t>( ent ) >> 4 ); }

	void SyncRagdollWorldParams()
	{
		if( generation == 0 ) return;
		const idVec3 rawG = gameLocal.GetGravity();
		const idVec3 g = ( std::isfinite( rawG.x ) && std::isfinite( rawG.y ) && std::isfinite( rawG.z ) ) ? rawG : idVec3( 0.0f, 0.0f, -1066.0f );
		const float rawSettle = sj_ragdollSettleTime.GetFloat();
		const float settle = ( std::isfinite( rawSettle ) && rawSettle > 0.5f ) ? rawSettle : 0.5f;
		if( !ragdollParamsSynced || g != lastRagdollGravity )
		{
			SJ_SetRagdollDefaultGravity( generation, g.ToFloatPtr() );
			lastRagdollGravity = g;
		}
		if( !ragdollParamsSynced || settle != lastRagdollSettleTime )
		{
			SJ_SetRagdollSettleTime( generation, settle );
			lastRagdollSettleTime = settle;
		}
		ragdollParamsSynced = true;
	}

	void Mark( int index )
	{
		if( !records[index].dirty )
		{
			records[index].dirty = true;
			dirty.Append( index );
		}
	}

	int FindCompoundIndex( const idEntity* ent ) const
	{
		if( ent == NULL ) return -1;
		for( int i = members.First( Key( ent ) ); i != -1; i = members.Next( i ) )
		{
			if( records[i].isCompound && records[i].entity == ent ) return i;
		}
		return -1;
	}

	int RecordIndexForEntity( const idEntity* ent, const idClipModel* clip ) const
	{
		if( ent != NULL && ent->IsType( idFuncDestruct::Type ) )
		{
			return FindCompoundIndex( ent );
		}
		return ( clip != NULL ) ? clip->sjIndex : -1;
	}

	int EnsureCompoundRecord( idEntity* ent )
	{
		if( !generation || ent == NULL || !ent->IsType( idFuncDestruct::Type ) ) return -1;
		int idx = FindCompoundIndex( ent );
		if( idx < 0 )
		{
			int index = freeHead;
			if( index < 0 ) index = records.Append( record_t{} );
			else freeHead = records[index].next;
			record_t& r = records[index];
			r = {};
			r.clip = NULL;
			r.entity = ent;
			r.isCompound = true;
			r.serial = ++serial * SJ_CLIP_SLOTS + index;
			members.Add( Key( r.entity ), index );
			idx = index;
		}
		records[idx].snap = true;
		Mark( idx );
		return idx;
	}

	bool ResolveCompound( record_t& r, const char*& error )
	{
		if( r.shape.map == generation ) return true;
		if( !r.entity || !r.entity->IsType( idFuncDestruct::Type ) )
		{
			error = "missing idFuncDestruct";
			return false;
		}
		const idFuncDestruct* dest = static_cast<const idFuncDestruct*>( r.entity );
		idList<sjCompoundPart_t> parts;
		if( !dest->BuildCompoundParts( generation, parts, error ) )
		{
			r.shape = {};
			return false;
		}
		sjShapeRef_t shape = {};
		if( !SJ_CompoundCollider( generation, parts.Ptr(), unsigned( parts.Num() ), shape, error ) )
		{
			r.shape = {};
			return false;
		}
		r.shape = shape;
		return true;
	}

	void EmitCompound( int index, sjColliderEdit_t& e, sjRigidInput_t* input, bool advance )
	{
		record_t& r = records[index];
		e = {};
		e.slot = index;
		e.serial = r.serial;
		e.shape.map = generation;
		idEntity* ent = r.entity;
		if( !ent || !ent->IsType( idFuncDestruct::Type ) ||
			ent->entityNumber < 0 || ent->entityNumber >= ENTITYNUM_WORLD ||
			gameLocal.entities[ent->entityNumber] != ent ) return;
		idFuncDestruct* dest = static_cast<idFuncDestruct*>( ent );
		uint64_t maskLo = 0ull, maskHi = 0ull;
		dest->GetAttachedMask( maskLo, maskHi );
		idPhysics* physics = ent->GetPhysics();
		if( !physics ) return;
		const bool isDyn = dest->IsDynamicVessel() && physics->IsType( idPhysics_RigidBody::Type );
		idPhysics_RigidBody* body = ( enabled && isDyn ) ? static_cast<idPhysics_RigidBody*>( physics ) : NULL;
		const bool simulate = body && body->sjBody && !body->hasMaster && !body->dropToFloor &&
			!( body->noImpact && body->IsAtRest() );
		const int physContents = physics->GetContents();
		const bool visible = !ent->IsHidden() && ( physContents & mask ) != 0;
		const bool hasAttached = ( maskLo | maskHi ) != 0ull;
		if( r.failed && !simulate ) return;
		const char* error = NULL;
		if( !ResolveCompound( r, error ) )
		{
			if( simulate ) gameLocal.Error( "sunkJolt lost compound rigid shape for %s (%s)", ent->name.c_str(), error ? error : "unknown" );
			r.failed = true;
			++failures;
			common->Warning( "sunkJolt compound %s rejected (%s)", ent->name.c_str(), error ? error : "unknown" );
			return;
		}
		if( !r.shape.index )
		{
			if( simulate ) gameLocal.Error( "sunkJolt lost compound rigid shape for %s", ent->name.c_str() );
			return;
		}
		e.shape = r.shape;
		e.spawn = gameLocal.GetSpawnId( ent );
		e.owner = 0;
		e.clipId = 0;
		e.group = 0;
		e.material = -1;
		idEntity* teamMaster = ( !ent->fl.solidForTeam ) ? ent->GetTeamMaster() : NULL;
		e.team = ( teamMaster != NULL && teamMaster->GetNextTeamEntity() != NULL ) ? unsigned( gameLocal.GetSpawnId( teamMaster ) ) : 0u;
		e.continuous = !( r.snap || r.deferredMoverSnap );
		if( !hasAttached || ( !visible && !( input && simulate ) ) )
		{
			e.contents = 0u;
			e.compoundMaskLo = 0ull;
			e.compoundMaskHi = 0ull;
			const bool isBoundRigid = body && body->sjBody && body->hasMaster;
			const bool isMover = isBoundRigid || ( ent->GetBindMaster() != NULL ) || physics->IsType( idPhysics_Parametric::Type );
			e.motion = isMover ? SJ_MOVER : SJ_FIXED;
		}
		else
		{
			e.contents = visible ? unsigned( physContents ) : 0u;
			e.compoundMaskLo = maskLo;
			e.compoundMaskHi = maskHi;
			if( simulate )
			{
				e.motion = SJ_RIGID;
				if( input )
				{
					*input = sjRigidInput_t{};
					input->held = ( mixed || CinematicFreeze() ) && Held( *ent );
					Input( *body, *input, advance && !input->held );
					// FS2-10: intact dynamic_vessel uses closed outer hull buoyancy.
					if( dest->AllPiecesAttached() && dest->GetDestructObject() != NULL )
					{
						const idBounds& lb = dest->GetDestructObject()->localBounds;
						if( !lb.IsCleared() )
						{
							input->hasBuoyancyHull = true;
							input->buoyancyOpenTop = dest->spawnArgs.GetBool( "open_top", "0" );
							for( int k = 0; k < 3; ++k )
							{
								input->buoyancyHullMin[k] = lb[0][k];
								input->buoyancyHullMax[k] = lb[1][k];
							}
							input->buoyancyRimLocalZ = lb[1].z;
							input->buoyancyInternalLiquidU3 = float( double( Max<int64_t>( 0, dest->GetSealedVolumeQ() ) ) / double( SJ_FLUID_Q_PER_U3 ) );
						}
					}
					e.rigid = input;
				}
			}
			else
			{
				const bool isBoundRigid = body && body->sjBody && body->hasMaster;
				const bool isMover = isBoundRigid || ( ent->GetBindMaster() != NULL ) || physics->IsType( idPhysics_Parametric::Type );
				e.motion = isMover ? SJ_MOVER : SJ_FIXED;
			}
		}
		const idVec3 origin = physics->GetOrigin();
		const idMat3& axis = physics->GetAxis();
		for( int i = 0; i < 3; ++i )
		{
			e.origin[i] = origin[i];
			for( int j = 0; j < 3; ++j ) e.axis[i][j] = axis[i][j];
		}
	}

	bool Resolve( record_t& r, const char*& error )
	{
		if( r.shape.map == generation ) return true;
		if( r.entity != NULL && r.entity->IsType( idFluidContainer::Type ) )
		{
			const idFluidContainer* container = static_cast<const idFluidContainer*>( r.entity );
			if( container->UsesHollowCompound() )
			{
				idList<sjCompoundPart_t> parts;
				if( !container->BuildCompoundParts( generation, parts, error ) )
				{
					r.shape = {};
					return false;
				}
				sjShapeRef_t shape = {};
				if( !SJ_CompoundCollider( generation, parts.Ptr(), unsigned( parts.Num() ), shape, error ) )
				{
					r.shape = {};
					return false;
				}
				r.shape = shape;
				return true;
			}
		}
		const idClipModel& clip = *r.clip;
		if( const idTraceModel* trm = clip.GetTraceModel() )
		{
			// A point-sized box has no surface for a rigid to collide with.
			if( trm->type == TRM_BOX && trm->numVerts == 8 )
			{
				int j = 1;
				while( j < 8 && trm->verts[j] == trm->verts[0] ) ++j;
				if( j == 8 )
				{
					r.shape = { generation, 0 };
					++points;
					return true;
				}
			}
			sjTraceInput_t in;
			in.type = trm->type;
			in.convex = trm->isConvex;
			in.numVertices = trm->numVerts;
			in.numEdges = trm->numEdges;
			in.numFaces = trm->numPolys;
			error = "trace model limits";
			if( in.numVertices < 3 || in.numVertices > 32 || in.numEdges < 3 || in.numEdges > 32 ||
				in.numFaces < 1 || in.numFaces > 16 ) return false;
			for( int i = 0; i < in.numVertices; ++i )
			{
				const idVec3& v = trm->verts[i];
				in.vertices[i] = { v.x, v.y, v.z };
			}
			for( int i = 1; i <= in.numEdges; ++i )
			{
				in.edges[i][0] = trm->edges[i].v[0];
				in.edges[i][1] = trm->edges[i].v[1];
			}
			for( int i = 0; i < in.numFaces; ++i )
			{
				const traceModelPoly_t& p = trm->polys[i];
				sjTraceFace_t& face = in.faces[i];
				if( p.numEdges < 3 || p.numEdges > 16 ) return false;
				face.numEdges = p.numEdges;
				face.dist = p.dist;
				for( int k = 0; k < 3; ++k ) face.normal[k] = p.normal[k];
				for( int j = 0; j < p.numEdges; ++j ) face.edges[j] = p.edges[j];
			}
			if( SJ_TraceCollider( generation, in, r.shape, error ) ) return true;
			r.shape = {};
			return false;
		}

		const cmHandle_t handle = clip.collisionModelHandle;
		if( !clip.collisionModelLoaded || handle <= 0 ) return true;
		models.AssureSize( handle + 1, sjShapeRef_t{} );
		sjShapeRef_t& cached = models[handle];
		if( cached.map != generation )
		{
			cmWorldSnapshot_t snapshot;
			int polygon;
			error = "collision model export";
			sjShapeRef_t shape;
			if( !CM_ExportCollider( handle, mask, snapshot, polygon ) ||
				!SJ_ModelCollider( generation, snapshot.View(), shape, error ) ) return false;
			cached = shape;
		}
		r.shape = cached;
		return true;
	}

	void Emit( int index, sjColliderEdit_t& e, sjRigidInput_t* input = NULL, bool advance = false )
	{
		record_t& r = records[index];
		if( r.isCompound )
		{
			EmitCompound( index, e, input, advance );
			return;
		}
		e = {};
		e.slot = index;
		e.serial = r.serial;
		e.shape.map = generation;
		idClipModel* c = r.clip;
		idEntity* ent = r.entity;
		if( !c || !ent || ( c->entity == gameLocal.world && c->id > 0 ) || c->IsRenderModel() ||
			ent->entityNumber < 0 || ent->entityNumber >= ENTITYNUM_WORLD ||
			gameLocal.entities[ent->entityNumber] != ent || ent->IsType( idProjectile::Type ) || ent->IsType( idDebris::Type ) ) return;
		if( ent->IsType( idFluidContainer::Type ) && static_cast<const idFluidContainer*>( ent )->IsShattered() ) return;
		idPhysics* physics = ent->GetPhysics();
		if( !physics ) return;
		// Do not keep dead, noclip, spectator, or ragdolled actor bounding boxes as solid actor proxies.
		if( ent->IsType( idPlayer::Type ) )
		{
			const idPlayer* player = static_cast<const idPlayer*>( ent );
			if( player->health <= 0 || player->noclip || player->spectating ) return;
		}
		if( ent->IsType( idAFEntity_Base::Type ) && static_cast<const idAFEntity_Base*>( ent )->IsActiveAF() &&
			!physics->IsType( idPhysics_AF::Type ) ) return;
		if( ent->IsType( idActor::Type ) && ent->health <= 0 && physics->IsType( idPhysics_Actor::Type ) ) return;
		// Hiding a moveable clears contents, but Evaluate still delegated
		// its motion. Keep that body simulated with its own clip mask.
		// Queries and contacts from other props must not see a hidden clip.
		const bool visible = c->IsLinked() && c->IsEnabled() && ( c->contents & mask );
		idPhysics_RigidBody* body = enabled && physics->IsType( idPhysics_RigidBody::Type ) ?
			static_cast<idPhysics_RigidBody*>( physics ) : NULL;
		const bool simulate = body && body->sjBody && !body->hasMaster && !body->dropToFloor &&
			!( body->noImpact && body->IsAtRest() );
		if( !visible && !( input && simulate ) ) return;
		if( r.failed && !simulate ) return;
		const int count = physics->GetNumClipModels();
		const int part = count == 1 ? 0 : c->id;
		if( part < 0 || part >= count || physics->GetClipModel( part ) != c )
		{
			// AF can renumber body slots without rewriting the native clip ID.
			int j = 0;
			while( j < count && physics->GetClipModel( j ) != c ) ++j;
			if( j == count ) return;
		}
		const char* error = NULL;
		if( !Resolve( r, error ) )
		{
			if( simulate ) gameLocal.Error( "sunkJolt lost rigid shape for %s (%s)", ent->name.c_str(), error );
			r.failed = true;
			++failures;
			common->Warning( "sunkJolt clip %s[%d] rejected (%s)", ent->name.c_str(), c->id, error );
			return;
		}
		if( !r.shape.index )
		{
			if( simulate ) gameLocal.Error( "sunkJolt lost rigid shape for %s", ent->name.c_str() );
			return;
		}

		e.shape = r.shape;
		e.spawn = gameLocal.GetSpawnId( ent );
		e.owner = c->sjOwner;
		e.clipId = c->id;
		e.group = c->group;
		e.contents = visible ? c->contents : 0;
		e.material = c->material ? c->material->Index() : -1;
		idEntity* teamMaster = ( !ent->fl.solidForTeam ) ? ent->GetTeamMaster() : NULL;
		e.team = ( teamMaster != NULL && teamMaster->GetNextTeamEntity() != NULL ) ? unsigned( gameLocal.GetSpawnId( teamMaster ) ) : 0u;
		if( ent->IsType( idFluidContainer::Type ) )
		{
			const idFluidContainer* container = static_cast<const idFluidContainer*>( ent );
			if( container->UsesHollowCompound() )
			{
				e.compoundMaskLo = container->GetCompoundPartMaskLo();
				e.compoundMaskHi = 0ull;
			}
		}
		const bool stationary = physics->IsType( idPhysics_Static::Type ) || physics->IsType( idPhysics_StaticMulti::Type );
		e.motion = stationary ? ( ent->GetBindMaster() ? SJ_MOVER : SJ_FIXED ) :
			( physics->IsType( idPhysics_Parametric::Type ) ? SJ_MOVER : SJ_PROXY );
		e.continuous = !( r.snap || r.deferredMoverSnap );
		if( body && body->sjBody && body->hasMaster ) e.motion = SJ_MOVER;
		else if( simulate )
		{
			e.motion = SJ_RIGID;
			if( input )
			{
				*input = sjRigidInput_t{};
				input->held = ( mixed || CinematicFreeze() ) && Held( *ent );
				Input( *body, *input, advance && !input->held );
				// FS2-9: hollow fluid container outer hull buoyancy descriptor.
				if( ent->IsType( idFluidContainer::Type ) )
				{
					const idFluidContainer* container = static_cast<const idFluidContainer*>( ent );
					if( container->UsesHollowCompound() )
					{
						const float rU = container->GetRimRadiusU();
						const float hU = container->GetRimHeightU();
						const float botZ = container->GetLocalBottomZ();
						input->hasBuoyancyHull = true;
						input->buoyancyOpenTop = container->IsOpenTop();
						input->buoyancyHullMin[0] = -rU;
						input->buoyancyHullMin[1] = -rU;
						input->buoyancyHullMin[2] = botZ;
						input->buoyancyHullMax[0] = rU;
						input->buoyancyHullMax[1] = rU;
						input->buoyancyHullMax[2] = botZ + hU;
						input->buoyancyRimLocalZ = botZ + hU;
						input->buoyancyInternalLiquidU3 = float( double( Max<int64_t>( 0, container->GetVolumeQ() ) ) / double( SJ_FLUID_Q_PER_U3 ) );
					}
				}
				e.rigid = input;
			}
		}
		else if( e.motion == SJ_PROXY && ent->IsType( idPlayer::Type ) && physics->IsType( idPhysics_Player::Type ) )
		{
			// FS1-12: exempt riding support contact while upward ceiling headroom is clear so rising rafts/seesaws aren't capped.
			idPhysics_Player* playerPhys = static_cast<idPhysics_Player*>( physics );
			idEntity* groundEnt = playerPhys->GetGroundEntity();
			uint64 groundSerial = 0;
			if( groundEnt != NULL && LookupRigidSerial( groundEnt, groundSerial ) &&
				!SJ_WasPlayerRideBlockedLastTick( ent->entityNumber ) )
			{
				bool headroomClear = true;
				idPhysics* gPhys = groundEnt->GetPhysics();
				const idVec3 gVel = gPhys ? gPhys->GetLinearVelocity() : vec3_zero;
				const idVec3 gAngVel = gPhys ? gPhys->GetAngularVelocity() : vec3_zero;
				if( gVel.z > 1.0f || gAngVel.LengthSqr() > 0.01f )
				{
					const float hz = Max( 1.0f, float( com_engineHz_latched ) );
					const float probeUp = Max( 12.0f, gVel.z * ( 2.0f / hz ) );
					const bool gWasEnabled = ( gPhys != NULL && gPhys->GetClipModel() != NULL ) ? gPhys->GetClipModel()->IsEnabled() : false;
					if( gPhys != NULL ) gPhys->DisableClip();
					trace_t headTr;
					gameLocal.clip.Translation( headTr, c->origin, c->origin + idVec3( 0.0f, 0.0f, probeUp ), c, c->axis, playerPhys->GetClipMask(), ent );
					if( gPhys != NULL && gWasEnabled ) gPhys->EnableClip();
					headroomClear = ( headTr.fraction >= 1.0f );
				}
				if( headroomClear )
				{
					e.groundSupportSerial = groundSerial;
				}
			}
		}
		for( int i = 0; i < 3; ++i )
		{
			e.origin[i] = c->origin[i];
			for( int j = 0; j < 3; ++j ) e.axis[i][j] = c->axis[i][j];
		}
	}

	idStr FormatColliderFailureContext( unsigned slot, const sjColliderEdit_t* edit ) const
	{
		const record_t* rec = ( slot < unsigned( records.Num() ) ) ? &records[slot] : NULL;
		const idEntity* ent = rec ? rec->entity : NULL;
		const idClipModel* c = rec ? rec->clip : NULL;
		const char* entName = ( ent != NULL && ent->name.Length() > 0 ) ? ent->name.c_str() : "<null>";
		const int entNum = ( ent != NULL ) ? ent->entityNumber : -1;
		const int clipId = ( c != NULL ) ? c->id : ( edit != NULL ? edit->clipId : -1 );

		char buf[768];
		if( edit == NULL )
		{
			const unsigned long long recSerial = rec ? static_cast<unsigned long long>( rec->serial ) : 0ULL;
			idStr::snPrintf( buf, sizeof( buf ),
				"ent=%s(#%d) clip=%d serial=%llu (no edit in batch; dirty=%d)",
				entName, entNum, clipId, recSerial, dirty.Num() );
			return idStr( buf );
		}

		const sjColliderEdit_t& e = *edit;
		const char* motionName = "INVALID";
		switch( e.motion )
		{
			case SJ_FIXED: motionName = "FIXED"; break;
			case SJ_MOVER: motionName = "MOVER"; break;
			case SJ_PROXY: motionName = "PROXY"; break;
			case SJ_RIGID: motionName = "RIGID"; break;
			default: break;
		}
		const double x0 = e.axis[0][0], x1 = e.axis[0][1], x2 = e.axis[0][2];
		const double y0 = e.axis[1][0], y1 = e.axis[1][1], y2 = e.axis[1][2];
		const double z0 = e.axis[2][0], z1 = e.axis[2][1], z2 = e.axis[2][2];
		const double lx = std::sqrt( x0 * x0 + x1 * x1 + x2 * x2 );
		const double ly = std::sqrt( y0 * y0 + y1 * y1 + y2 * y2 );
		const double lz = std::sqrt( z0 * z0 + z1 * z1 + z2 * z2 );
		const double xDotY = x0 * y0 + x1 * y1 + x2 * y2;
		const double cx = x1 * y2 - x2 * y1;
		const double cy = x2 * y0 - x0 * y2;
		const double cz = x0 * y1 - x1 * y0;
		const double dx = cx - z0, dy = cy - z1, dz = cz - z2;
		const double crossErrSq = dx * dx + dy * dy + dz * dz;
		idStr::snPrintf( buf, sizeof( buf ),
			"ent=%s(#%d) clip=%d motion=%s(%d) serial=%llu shape=%u contents=0x%x "
			"origin=(%.3f,%.3f,%.3f) "
			"axis=[(%.6g,%.6g,%.6g),(%.6g,%.6g,%.6g),(%.6g,%.6g,%.6g)] "
			"|x|=%.6g |y|=%.6g |z|=%.6g x.y=%.6g |xXy-z|^2=%.6g",
			entName, entNum, clipId, motionName, int( e.motion ),
			static_cast<unsigned long long>( e.serial ), e.shape.index, e.contents,
			double( e.origin[0] ), double( e.origin[1] ), double( e.origin[2] ),
			x0, x1, x2, y0, y1, y2, z0, z1, z2,
			lx, ly, lz, xDotY, crossErrSq );
		return idStr( buf );
	}

	static idVec3 Vector( const float v[3] )
	{
		return idVec3( v[0], v[1], v[2] );
	}

	static void Input( const idPhysics_RigidBody& b, sjRigidInput_t& input, bool advance )
	{
		input.mass = b.mass;
		input.mask = b.clipMask;
		input.sleeping = b.current.atRest >= 0;
		input.noContact = b.noContact;
		input.resetPose = ( b.sjChanges & b.SJ_POSE ) != 0;
		input.resetVelocity = ( b.sjChanges & b.SJ_VELOCITY ) != 0;
		input.setSleep = ( b.sjChanges & b.SJ_SLEEP ) != 0;
		const idVec3 linear = b.GetLinearVelocity();
		const idVec3 angular = b.GetAngularVelocity();
		for( int i = 0; i < 3; ++i )
		{
			input.center[i] = b.centerOfMass[i];
			input.gravity[i] = b.gravityVector[i];
			input.linear[i] = linear[i];
			input.angular[i] = angular[i];
			input.force[i] = advance ? b.current.externalForce[i] : 0.0f;
			input.torque[i] = advance ? b.current.externalTorque[i] : 0.0f;
			for( int j = 0; j < 3; ++j ) input.inertia[i][j] = b.inertiaTensor[i][j];
		}
	}

	record_t* Live( uint64 key, unsigned spawn, bool asTarget )
	{
		const unsigned index = unsigned( key % SJ_CLIP_SLOTS );
		if( index >= unsigned( records.Num() ) ) return NULL;
		record_t& r = records[index];
		if( r.isCompound )
		{
			if( key != r.serial || !r.entity || !r.entity->IsType( idFuncDestruct::Type ) ||
				gameLocal.entities[spawn & ( MAX_GENTITIES - 1 )] != r.entity ||
				unsigned( gameLocal.GetSpawnId( r.entity ) ) != spawn ) return NULL;
			if( asTarget )
			{
				uint64_t lo = 0ull, hi = 0ull;
				static_cast<const idFuncDestruct*>( r.entity )->GetAttachedMask( lo, hi );
				if( ( lo | hi ) == 0ull || r.entity->IsHidden() || !r.entity->GetPhysics() ||
					!( r.entity->GetPhysics()->GetContents() & mask ) ) return NULL;
			}
			return &r;
		}
		if( key != r.serial || !r.clip || !r.entity ||
			( asTarget && ( !r.clip->IsLinked() || !( r.clip->GetContents() & mask ) || !r.clip->IsEnabled() ) ) ||
			gameLocal.entities[spawn & ( MAX_GENTITIES - 1 )] != r.entity ||
			unsigned( gameLocal.GetSpawnId( r.entity ) ) != spawn ) return NULL;
		return &r;
	}

	idPhysics_RigidBody* Body( uint64 key, unsigned spawn )
	{
		record_t* r = Live( key, spawn, false );
		if( !r ) return NULL;
		idPhysics* physics = r->entity->GetPhysics();
		if( r->isCompound )
		{
			if( !physics || !physics->IsType( idPhysics_RigidBody::Type ) ) return NULL;
			idPhysics_RigidBody* b = static_cast<idPhysics_RigidBody*>( physics );
			return b->sjBody && !b->hasMaster && !b->dropToFloor ? b : NULL;
		}
		if( !physics || !physics->IsType( idPhysics_RigidBody::Type ) || physics->GetClipModel() != r->clip ) return NULL;
		idPhysics_RigidBody* b = static_cast<idPhysics_RigidBody*>( physics );
		return b->sjBody && !b->hasMaster && !b->dropToFloor ? b : NULL;
	}

	bool Contact( const sjRigidContact_t& c, contactInfo_t& out )
	{
		record_t* r = c.otherSerial ? Live( c.otherSerial, c.otherSpawn, true ) : NULL;
		int entityNum = ENTITYNUM_WORLD;
		int clipId = 0;
		if( c.otherSerial )
		{
			if( !r ) return false;
			if( r->isCompound )
			{
				entityNum = r->entity->entityNumber;
				clipId = ( c.otherPartId >= 0 ) ? c.otherPartId : c.otherClipId;
			}
			else
			{
				if( r->clip->GetId() != c.otherClipId ) return false;
				idPhysics* p = r->entity->GetPhysics();
				int part = 0;
				while( part < p->GetNumClipModels() && p->GetClipModel( part ) != r->clip ) ++part;
				if( part == p->GetNumClipModels() ) return false;
				entityNum = r->entity->entityNumber;
				clipId = c.otherClipId;
			}
		}
		else if( c.otherSpawn != 0 )
		{
			const int idx = int( c.otherSpawn & ( MAX_GENTITIES - 1 ) );
			if( idx >= 0 && idx < ENTITYNUM_WORLD )
			{
				idEntity* ent = gameLocal.entities[idx];
				if( ent != NULL && unsigned( gameLocal.GetSpawnId( ent ) ) == c.otherSpawn )
				{
					entityNum = ent->entityNumber;
					clipId = c.otherClipId;
				}
			}
		}
		out.type = CONTACT_TRMVERTEX;
		out.entityNum = entityNum;
		out.id = clipId;
		out.point = Vector( c.hit.point );
		out.normal = Vector( c.hit.normal );
		out.dist = out.point * out.normal;
		out.contents = c.hit.contents;
		out.modelFeature = int( c.hit.polygonID );
		out.trmFeature = -1;
		out.material = c.hit.materialID < unsigned( declManager->GetNumDecls( DECL_MATERIAL ) ) ?
			static_cast<const idMaterial*>( declManager->DeclByIndex( DECL_MATERIAL, c.hit.materialID, false ) ) : NULL;
		return true;
	}

	// Preserve distinct ground clips before filling the native ten-contact
	// bank. Jolt may report the same witness on both collision substeps.
	void Contacts( idPhysics_RigidBody& b, const sjRigidContact_t* rows, unsigned count )
	{
		if( b.noContact ) return;
		for( int pass = 0; pass < 2 && b.contacts.Num() < 10; ++pass )
		{
			for( unsigned i = 0; i < count && b.contacts.Num() < 10; ++i )
			{
				const sjRigidContact_t& c = rows[i];
				if( !c.touching || ( !pass && Vector( c.hit.normal ) * b.gravityNormal >= 0.0f ) ) continue;
				contactInfo_t hit;
				if( !Contact( c, hit ) ) continue;
				bool found = false;
				for( int j = 0; j < b.contacts.Num(); ++j )
				{
					const contactInfo_t& old = b.contacts[j];
					if( old.entityNum == hit.entityNum && old.id == hit.id &&
						( !pass || ( old.point == hit.point && old.normal == hit.normal ) ) )
					{
						found = true;
						break;
					}
				}
				if( !found ) b.contacts.Append( hit );
			}
		}
		// FS1-2: register only support contacts with non-actor partners so motionless actors do not re-wake touched props every tick.
		for( int i = 0; i < b.contacts.Num(); ++i )
		{
			if( b.contacts[i].normal * b.gravityNormal >= 0.0f ) continue;
			idEntity* ent = gameLocal.entities[b.contacts[i].entityNum];
			if( !ent || ent == b.self ) continue;
			const idPhysics* entPhys = ent->GetPhysics();
			if( entPhys != NULL && entPhys->IsType( idPhysics_Actor::Type ) ) continue;
			ent->AddContactEntity( b.self );
		}
	}

	struct pair_t
	{
		uint64 rigid, other;
	};
	idList<pair_t> nativeAF;

	void Impact( const sjRigidContact_t& c, const sjRigidContact_t* spanRows, unsigned spanCount )
	{
		idPhysics_RigidBody* b = Body( c.serial, c.spawn );
		trace_t tr = {};
		if( !b || !Contact( c, tr.c ) ) return;
		tr.endpos = b->current.i.position;
		tr.endAxis = b->current.i.orientation;
		tr.fraction = 0.0f; // instantaneous post-step contact, no native sweep
		idEntity* other = gameLocal.entities[tr.c.entityNum];
		// A native AF sweep may already have transferred the impulse.
		bool claimed = false;
		for( int j = 0; j < nativeAF.Num(); ++j )
			if( nativeAF[j].rigid == c.serial && nativeAF[j].other == c.otherSerial ) claimed = true;
		if( !claimed && c.otherSerial != 0 && other && other->GetPhysics()->IsType( idPhysics_AF::Type ) )
		{
			idPhysics* af = other->GetPhysics();
			idClipModel* clip = records[unsigned( c.otherSerial % SJ_CLIP_SLOTS )].clip;
			int part = 0;
			while( part < af->GetNumClipModels() && af->GetClipModel( part ) != clip ) ++part;
			if( part == af->GetNumClipModels() ) return;
			float total = 0.0f;
			idVec3 impulse = vec3_zero, point = vec3_zero;
			for( unsigned i = 0; i < spanCount; ++i )
			{
				if( !spanRows[i].fresh || spanRows[i].approach <= 0 || spanRows[i].impulse <= 0 ) continue;
				total += spanRows[i].impulse;
				impulse -= Vector( spanRows[i].hit.normal ) * spanRows[i].impulse;
				point += Vector( spanRows[i].hit.point ) * spanRows[i].impulse;
			}
			if( total > 0 ) other->ApplyImpulse( b->self, part, point / total, impulse );
			b = Body( c.serial, c.spawn );
			if( !b || !Contact( c, tr.c ) ) return;
		}
		if( b->self->IsType( idMoveable::Type ) )
		{
			// FS1-11 / NM-15: sum signed normal work across the full pair span before clamping >= 0.
			double signedWork = 0.0;
			for( unsigned i = 0; i < spanCount; ++i )
			{
				signedWork += double( spanRows[i].energy );
			}
			const float dissipatedEnergy = float( Max( 0.0, signedWork ) );
			static_cast<idMoveable*>( b->self )->PlaySJDissipatedImpactSound( dissipatedEnergy );
		}
		++impacts;
		b->self->Collide( tr, Vector( c.velocity ) );
	}

	void Publish( const sjRigidFrame_t& frame )
	{
		// Commit every game image and native broad-phase link first. No
		// callback may see a mixture of this and the previous tick.
		lastRelinkUs = 0.0;
		lastRelinked = 0;
		visuals.SetNum( 0 );
		movedProps.SetNum( 0 );
		for( unsigned i = 0; i < frame.numPoses; ++i )
		{
			const sjRigidPose_t& pose = frame.poses[i];
			idPhysics_RigidBody* body = Body( pose.serial, pose.spawn );
			if( !body ) gameLocal.Error( "sunkJolt stale rigid pose at slot %u", pose.slot );
			idPhysics_RigidBody& b = *body;
			rigidBodyPState_t& cur = b.current;
			const idVec3 oldOrigin = cur.i.position;
			const idMat3 oldAxis = cur.i.orientation;
			const idVec3 origin = Vector( pose.origin );
			const idMat3 axis( pose.axis );
			const bool moved = !origin.Compare( b.clipModel->GetOrigin(), 1.0e-4f ) ||
				!axis.Compare( b.clipModel->GetAxis(), 1.0e-6f );
			const bool resting = cur.atRest >= 0;
			if( resting && pose.sleeping && !moved ) continue;
			b.ClearContacts();
			cur.i.position = origin;
			cur.i.orientation = axis;
			cur.i.linearMomentum = Vector( pose.linear ) * b.mass;
			cur.i.angularMomentum = b.SJAngularMomentum( Vector( pose.angular ) );
			cur.lastTimeStep = 1.0f / com_engineHz_latched;
			cur.pushVelocity.Zero();
			if( moved )
			{
				anyRigidMovedOrSleptThisTick = true;
				if( b.clipModel->IsLinked() )
				{
					publishing = b.clipModel;
					const uint64 relinkStart = Sys_Microseconds();
					b.LinkClip();
					const uint64 relinkEnd = Sys_Microseconds();
					if( relinkEnd >= relinkStart ) lastRelinkUs += double( relinkEnd - relinkStart );
					publishing = NULL;
					++relinks;
					++lastRelinked;
				}
				else b.clipModel->SetPosition( origin, axis );
				movedProps.Append( { pose.serial, pose.spawn, oldOrigin, oldAxis, origin, axis } );
				visuals.Append( i );
			}
			if( resting != pose.sleeping )
			{
				anyRigidMovedOrSleptThisTick = true;
				cur.atRest = pose.sleeping ? gameLocal.time : -1;
				if( pose.sleeping && b.noImpact ) Mark( pose.slot );
				if( pose.sleeping ) b.self->BecomeInactive( TH_PHYSICS );
				else b.self->BecomeActive( TH_PHYSICS );
			}
			if( !pose.sleeping || moved )
			{
				b.ActivateContactEntities();
			}
			if( moved && b.IsOutsideWorld() )
			{
				gameLocal.Warning( "sunkJolt rigid '%s' outside world", b.self->name.c_str() );
				b.PutToRest();
			}
		}
		// Phase R1: commit moved/state-changed Jolt ragdoll poses and clip links before rigid callbacks or player depenetration.
		SJ_CommitPublishedRagdollPoses( generation );
		// Run prop-riding sweeps only after every moved rigid has finished relinking.
		for( int i = 0; i < movedProps.Num(); ++i )
		{
			const movedProp_t& mp = movedProps[i];
			idPhysics_RigidBody* b = Body( mp.serial, mp.spawn );
			if( b != NULL )
			{
				SJ_NotifyPropMovedForActors( b->self, mp.oldOrigin, mp.oldAxis, mp.newOrigin, mp.newAxis );
			}
		}
		for( unsigned i = 0; i < frame.numContacts; )
		{
			const sjRigidContact_t& first = frame.contacts[i];
			unsigned end = i + 1;
			while( end < frame.numContacts && frame.contacts[end].serial == first.serial ) ++end;
			idPhysics_RigidBody* b = Body( first.serial, first.spawn );
			if( b ) Contacts( *b, &first, end - i );
			i = end;
		}
		for( int i = 0; i < visuals.Num(); ++i )
		{
			const sjRigidPose_t& pose = frame.poses[visuals[i]];
			idPhysics_RigidBody* b = Body( pose.serial, pose.spawn );
			if( !b ) continue;
			idEntity* master = b->self;
			master->UpdateVisuals();
			master->Present();

			// The team already ran against the old master. Reproject only
			// prescribed bindings, in native parent-before-child order. Never
			// run a second free-body, player, pusher or AF integration.
			for( idEntity* part = master->GetNextTeamEntity(); part; part = part->GetNextTeamEntity() )
			{
				if( !part->IsBoundTo( master ) ) continue;
				idPhysics* physics = part->GetPhysics();
				const bool boundRigid = physics->IsType( idPhysics_RigidBody::Type ) &&
					static_cast<idPhysics_RigidBody*>( physics )->sjBody &&
					static_cast<idPhysics_RigidBody*>( physics )->hasMaster;
				if( !boundRigid && !physics->IsType( idPhysics_Static::Type ) && !physics->IsType( idPhysics_StaticMulti::Type ) ) continue;
				if( physics->Evaluate( gameLocal.time - gameLocal.previousTime, gameLocal.time ) )
				{
					part->UpdateVisuals();
					part->Present();
				}
			}
		}

		// Keep the fastest loaded witness per directed pair. A continuing
		// floor contact must not swallow a new wall strike against world 0.
		for( unsigned i = 0; i < frame.numContacts; )
		{
			const unsigned spanStart = i;
			const sjRigidContact_t& first = frame.contacts[spanStart];
			unsigned end = spanStart + 1;
			while( end < frame.numContacts && frame.contacts[end].serial == first.serial &&
				frame.contacts[end].otherSerial == first.otherSerial &&
				frame.contacts[end].otherSpawn == first.otherSpawn ) ++end;
			while( i < end && ( !frame.contacts[i].fresh || frame.contacts[i].impulse <= 0.0f ) ) ++i;
			if( i < end )
			{
				const sjRigidContact_t& hit = frame.contacts[i];
				if( hit.approach > 0.0f ) Impact( hit, &frame.contacts[spanStart], end - spanStart );
			}
			i = end;
		}
		nativeAF.SetNum( 0 );

		// WP-AD9: buffer authoritative sleep/wake transition events for DrainDynamicObstacleQueue.
		constexpr int SJ_MAX_PENDING_SLEEP_EVENTS = 4096;
		uint64 overflowDropped = 0;
		for( unsigned i = 0; i < frame.numSleepEvents; ++i )
		{
			if( pendingSleepEvents.Num() >= SJ_MAX_PENDING_SLEEP_EVENTS )
			{
				++overflowDropped;
				continue;
			}
			sjGameSleepEvent_t gev;
			gev.spawnId = frame.sleepEvents[i].spawn;
			gev.asleep = frame.sleepEvents[i].asleep;
			pendingSleepEvents.Append( gev );
		}
		if( overflowDropped > 0 )
		{
			SJ_TestAdvanceSleepEventsDropped( overflowDropped );
		}

		// SJ3: Mover 5x crush damage (once per tick per crushed rigid body).
		if( frame.numCrushes > 0 && frame.crushes != nullptr )
		{
			idList<int> crushedThisTick;
			const bool hasMoverCrushDef = ( gameLocal.FindEntityDefDict( "damage_moverCrush", false ) != NULL );
			for( unsigned i = 0; i < frame.numCrushes; ++i )
			{
				const sjCrushEvent_t& cr = frame.crushes[i];
				idPhysics_RigidBody* rigidBody = Body( cr.rigidSerial, cr.rigidSpawn );
				if( !rigidBody || !rigidBody->self ) continue;
				idEntity* rigidEnt = rigidBody->self;
				if( crushedThisTick.Find( rigidEnt->entityNumber ) != NULL ) continue;
				crushedThisTick.Append( rigidEnt->entityNumber );

				record_t* moverRec = cr.moverSerial ? Live( cr.moverSerial, cr.moverSpawn, false ) : NULL;
				idEntity* moverEnt = moverRec ? moverRec->entity : gameLocal.world;
				idEntity* teamMaster = ( moverEnt != NULL && moverEnt != gameLocal.world && moverEnt->GetTeamMaster() != NULL ) ?
					moverEnt->GetTeamMaster() : moverEnt;

				float moverDmg = ( moverEnt != NULL ) ? moverEnt->spawnArgs.GetFloat( "damage", "0" ) : 0.0f;
				if( moverDmg <= 0.0f && teamMaster != NULL )
				{
					moverDmg = teamMaster->spawnArgs.GetFloat( "damage", "0" );
				}
				const bool isCrusher = ( moverEnt != NULL && moverEnt->spawnArgs.GetBool( "crusher", "0" ) ) ||
					( teamMaster != NULL && teamMaster->spawnArgs.GetBool( "crusher", "0" ) );
				if( moverDmg <= 0.0f && !isCrusher )
				{
					if( moverEnt != NULL && moverEnt != gameLocal.world && teamMaster != NULL )
					{
						teamMaster->PostEventMS( &EV_TeamBlocked, 0, moverEnt, rigidEnt );
						moverEnt->PostEventMS( &EV_PartBlocked, 0, rigidEnt );
					}
					continue;
				}

				const char* crushDamageDef = "damage_moverCrush";
				float damageScale = Max( 1.0f, moverDmg );
				if( !hasMoverCrushDef )
				{
					const char* moverDmgDef = ( moverEnt != NULL ) ? moverEnt->spawnArgs.GetString( "damage_crush", "" ) : "";
					if( moverDmgDef[0] == '\0' && teamMaster != NULL )
					{
						moverDmgDef = teamMaster->spawnArgs.GetString( "damage_crush", "" );
					}
					if( moverDmgDef[0] != '\0' && gameLocal.FindEntityDefDict( moverDmgDef, false ) != NULL )
					{
						crushDamageDef = moverDmgDef;
					}
					else
					{
						crushDamageDef = "damage_crush";
					}
					damageScale = 1.0f;
				}
				rigidEnt->Damage( moverEnt, moverEnt, vec3_origin, crushDamageDef, damageScale, INVALID_JOINT );

				if( moverEnt != NULL && moverEnt != gameLocal.world && teamMaster != NULL )
				{
					moverRec = cr.moverSerial ? Live( cr.moverSerial, cr.moverSpawn, false ) : NULL;
					moverEnt = moverRec ? moverRec->entity : NULL;
					teamMaster = ( moverEnt != NULL && moverEnt != gameLocal.world && moverEnt->GetTeamMaster() != NULL ) ?
						moverEnt->GetTeamMaster() : moverEnt;
					idPhysics_RigidBody* liveRigid = Body( cr.rigidSerial, cr.rigidSpawn );
					if( moverEnt != NULL && teamMaster != NULL && liveRigid != NULL && liveRigid->self != NULL )
					{
						idEntity* liveRigidEnt = liveRigid->self;
						if( !liveRigidEnt->IsHidden() && liveRigidEnt->GetPhysics() != NULL &&
							( liveRigidEnt->GetPhysics()->GetContents() & CONTENTS_SOLID ) != 0 )
						{
							teamMaster->PostEventMS( &EV_TeamBlocked, 0, moverEnt, liveRigidEnt );
						}
					}
				}
			}
		}

		// SJ2 / FS1-16: gather contacted live actors (players + AI) and their push-out contact normals for bounded depenetration.
		contactedActors.SetNum( 0 );
		for( unsigned i = 0; i < frame.numContacts; ++i )
		{
			const sjRigidContact_t& c = frame.contacts[i];
			if( !c.touching || c.otherSpawn == 0 ) continue;
			const int entNum = int( c.otherSpawn & ( MAX_GENTITIES - 1 ) );
			if( entNum < 0 || entNum >= ENTITYNUM_WORLD ) continue;
			idEntity* otherEnt = gameLocal.entities[entNum];
			if( otherEnt == NULL || unsigned( gameLocal.GetSpawnId( otherEnt ) ) != c.otherSpawn ||
				!otherEnt->IsType( idActor::Type ) || otherEnt->health <= 0 )
			{
				continue;
			}
			const idVec3 pushOut = -Vector( c.hit.normal ); // hit.normal points into self (rigid), so -normal points into actor
			int existingIdx = -1;
			for( int k = 0; k < contactedActors.Num(); ++k )
			{
				if( contactedActors[k].entityNum == entNum )
				{
					existingIdx = k;
					break;
				}
			}
			if( existingIdx >= 0 )
			{
				contactedActors[existingIdx].pushOutNormal += pushOut;
			}
			else
			{
				sjContactedActor_t ca;
				ca.entityNum = entNum;
				ca.pushOutNormal = pushOut;
				contactedActors.Append( ca );
			}
		}
		SJ_PostStepPlayerBridgeWithContacts( contactedActors.Ptr(), contactedActors.Num() );

		// Phase R1: dispatch buffered Jolt ragdoll impacts after all poses, clips, rigid callbacks, and player bridge updates.
		SJ_DispatchPublishedRagdollImpacts( generation );
	}

public:
	void RelinkRagdollClip( idClipModel* clip, idEntity* ent, int id, const idVec3& origin, const idMat3& axis )
	{
		if( clip == NULL || ent == NULL )
		{
			return;
		}
		idClipModel* prevPublishing = publishing;
		publishing = clip;
		clip->Link( gameLocal.clip, ent, id, origin, axis );
		publishing = prevPublishing;
	}

	void Start( unsigned map, int contents )
	{
		Clear();
		generation = map;
		mask = contents;
		lastStepUs = 0.0;
		lastRelinkUs = 0.0;
		lastRelinked = 0;
		SyncRagdollWorldParams();
	}

	void Clear()
	{
		SJ_DestroyAllRagdolls();
		if( generation != 0 )
		{
			if( fluidCallbackInstalled )
			{
				SJ_SetFluidQueryCallback( generation, NULL, NULL );
			}
			SJ_ClearActorActions( generation );
		}
		if( lastSubmittedFluidDams.Num() > 0 )
		{
			SJ_FluidSetDynamicDams( NULL, 0 );
		}
		fluidDams.Clear();
		lastSubmittedFluidDams.Clear();
		fluidBridgeCtx.hasFluidBounds = false;
		fluidBridgeCtx.activeFluidBounds.Clear();
		fluidCallbackInstalled = false;
		hadAnyFluidSubmergedRecords = false;
		pendingHasFluidSubmergence = false;
		lastFluidWakeSimStamp = 0;
		lastFluidQueryPubStamp = 0;
		lastFluidDamSimStamp = 0;
		lastFluidActiveForWake = false;
		hasPendingFluidWake = false;
		anyRigidMovedOrSleptThisTick = false;
		for( int i = 0; i < records.Num(); ++i )
		{
			if( records[i].clip ) records[i].clip->sjIndex = -1;
		}
		generation = failures = points = 0;
		enabled = false;
		credit = awake = relinks = impacts = nativeShapes = 0;
		grantedTick = totalTick = 0;
		lastStepUs = 0.0;
		lastRelinkUs = 0.0;
		lastRelinked = 0;
		inputs.Clear();
		visuals.Clear();
		movedProps.Clear();
		contactedActors.Clear();
		dynamics.Clear();
		activeCarrySerials.Clear();
		grant = true;
		mixed = false;
		wasFreezeAll = false;
		hasPendingActorActions = false;
		hasPendingSleepFlush = false;
		nativeAF.Clear();
		serial = 0;
		freeHead = -1;
		members.Free();
		records.Clear();
		dirty.Clear();
		emittedDirty.Clear();
		deferredDirty.Clear();
		retainedDirty.Clear();
		edits.Clear();
		models.Clear();
		pendingSleepEvents.Clear();
		hasPendingRestore = false;
		pendingEnabled = false;
		pendingCredit = 0;
		pendingGrant = true;
		pendingMixed = false;
		pendingRigids.Clear();
		pendingBlob.Clear();
		lastRagdollGravity.Zero();
		lastRagdollSettleTime = -1.0f;
		ragdollParamsSynced = false;
		SJ_ResetPlayerBridgeState();
		SJ_ClearLightDebris();
	}

	void Changed( idClipModel& clip, bool geometry )
	{
		if( &clip == publishing ) return;
		const int index = clip.sjIndex;
		record_t& r = records[index];
		if( r.entity != clip.entity )
		{
			members.Remove( Key( r.entity ), index );
			r.entity = clip.entity;
			members.Add( Key( r.entity ), index );
			geometry = true;
		}
		if( geometry )
		{
			if( r.serial != 0 )
			{
				const int carryIdx = activeCarrySerials.FindIndex( r.serial );
				if( carryIdx >= 0 )
				{
					activeCarrySerials.RemoveIndexFast( carryIdx );
					if( generation != 0 ) SJ_ClearCarryDrive( generation, r.serial );
				}
			}
			r.serial = ++serial * SJ_CLIP_SLOTS + index;
			r.shape = {};
			r.failed = false;
			r.snap = true;
			r.hasAppliedEdit = false;
			r.deferredMoverPose = false;
			r.deferredMoverSnap = false;
		}
		Mark( index );
	}

	void Linked( idClipModel& clip )
	{
		if( !generation || &clip == publishing ) return;
		if( clip.entity != NULL && ( clip.entity->IsType( idProjectile::Type ) || clip.entity->IsType( idDebris::Type ) ) )
		{
			if( clip.sjIndex >= 0 ) Retire( clip );
			return;
		}
		if( clip.entity != NULL && clip.entity == gameLocal.world && clip.id > 0 ) return;
		if( clip.entity != NULL && clip.entity->IsType( idFuncDestruct::Type ) )
		{
			if( !static_cast<const idFuncDestruct*>( clip.entity )->OwnsLightShardClip( &clip ) )
			{
				EnsureCompoundRecord( clip.entity );
			}
			return;
		}
		if( clip.sjIndex < 0 && clip.IsRenderModel() ) return;
		if( clip.sjIndex < 0 )
		{
			int index = freeHead;
			if( index < 0 ) index = records.Append( record_t{} );
			else freeHead = records[index].next;
			record_t& r = records[index];
			r = {};
			r.clip = &clip;
			r.entity = clip.entity;
			r.serial = ++serial * SJ_CLIP_SLOTS + index;
			members.Add( Key( r.entity ), index );
			clip.sjIndex = index;
		}
		Changed( clip, false );
		records[clip.sjIndex].snap = true;
	}

	void AcceptedMove( int index, const idVec3& origin, const idMat3& axis )
	{
		// Provisional pusher relinks happen before the accepted link.
		// Never turn a teleport earlier this tick into a sweep.
		record_t& r = records[index];
		r.snap = !r.placed || origin != r.lastOrigin || axis != r.lastAxis;
	}

	void Retire( idClipModel& clip )
	{
		const int index = clip.sjIndex;
		if( index < 0 ) return;
		clip.sjIndex = -1;
		record_t& r = records[index];
		if( r.serial != 0 )
		{
			const int carryIdx = activeCarrySerials.FindIndex( r.serial );
			if( carryIdx >= 0 )
			{
				activeCarrySerials.RemoveIndexFast( carryIdx );
				if( generation != 0 ) SJ_ClearCarryDrive( generation, r.serial );
			}
		}
		members.Remove( Key( r.entity ), index );
		r.clip = NULL;
		r.entity = NULL;
		r.hasAppliedEdit = false;
		r.deferredMoverPose = false;
		r.deferredMoverSnap = false;
		Mark( index );
	}

	void EntityChanged( idEntity* ent, bool removing )
	{
		if( !generation ) return;
		for( int i = members.First( Key( ent ) ); i != -1; )
		{
			const int next = members.Next( i );
			if( records[i].entity == ent )
			{
				if( removing )
				{
					if( records[i].isCompound )
					{
						record_t& r = records[i];
						if( r.serial != 0 )
						{
							const int carryIdx = activeCarrySerials.FindIndex( r.serial );
							if( carryIdx >= 0 )
							{
								activeCarrySerials.RemoveIndexFast( carryIdx );
								SJ_ClearCarryDrive( generation, r.serial );
							}
						}
						members.Remove( Key( ent ), i );
						r.clip = NULL;
						r.entity = NULL;
						r.isCompound = false;
						r.hasAppliedEdit = false;
						r.deferredMoverPose = false;
						r.deferredMoverSnap = false;
						Mark( i );
					}
					else
					{
						Retire( *records[i].clip );
					}
				}
				else
				{
					Mark( i );
				}
			}
			i = next;
		}
	}

	// Only an initialized map can own an adapter. A failed cook leaves
	// this clip on native physics, including its normal Evaluate path.
	bool Prepare( idPhysics_RigidBody& body )
	{
		idClipModel& clip = *body.clipModel;
		if( !enabled || clip.sjIndex < 0 ) return false;
		record_t& r = records[clip.sjIndex];
		const char* error = NULL;
		sjRigidInput_t props = {};
		props.mass = body.mass;
		for( int i = 0; i < 3; ++i )
		{
			props.center[i] = body.centerOfMass[i];
			for( int j = 0; j < 3; ++j ) props.inertia[i][j] = body.inertiaTensor[i][j];
		}
		if( !Resolve( r, error ) || !SJ_CanSimulate( r.shape, &props ) )
		{
			++nativeShapes;
			return false;
		}
		return true;
	}

	bool PrepareDestructRigid( idEntity* ent, idPhysics_RigidBody& body, float mass, const idVec3& comLocal, const idMat3& inertiaLocal )
	{
		const float safeMass = Max( 0.25f, mass );
		body.mass = safeMass;
		body.centerOfMass = comLocal;
		body.inertiaTensor = inertiaLocal;
		body.inverseMass = 1.0f / safeMass;
		body.inverseInertiaTensor = inertiaLocal.Inverse() * ( 1.0f / 6.0f );

		if( !enabled || !generation || ent == NULL || !ent->IsType( idFuncDestruct::Type ) )
		{
			body.sjBody = false;
			return false;
		}

		const int idx = EnsureCompoundRecord( ent );
		if( idx < 0 )
		{
			body.sjBody = false;
			return false;
		}

		record_t& r = records[idx];
		const char* error = NULL;
		sjRigidInput_t props = {};
		props.mass = body.mass;
		for( int i = 0; i < 3; ++i )
		{
			props.center[i] = body.centerOfMass[i];
			for( int j = 0; j < 3; ++j ) props.inertia[i][j] = body.inertiaTensor[i][j];
		}
		if( !ResolveCompound( r, error ) || !SJ_CanSimulate( r.shape, &props ) )
		{
			++nativeShapes;
			body.sjBody = false;
			return false;
		}

		body.sjBody = true;
		body.sjChanges = idPhysics_RigidBody::SJ_POSE | idPhysics_RigidBody::SJ_VELOCITY | idPhysics_RigidBody::SJ_SLEEP;
		Mark( idx );
		return true;
	}

	void Select()
	{
		enabled = generation && !common->IsClient() && sj_rigidBodies.GetBool();
	}

	bool IsActive() const
	{
		return enabled && generation != 0;
	}

	unsigned Generation() const
	{
		return generation;
	}

	bool LookupEntitySerial( const idEntity* ent, uint64& outSerial ) const
	{
		outSerial = 0;
		if( !generation || ent == NULL || ent->GetPhysics() == NULL ) return false;
		const idClipModel* clip = ent->GetPhysics()->GetClipModel( 0 );
		const int idx = RecordIndexForEntity( ent, clip );
		if( idx < 0 || idx >= records.Num() ) return false;
		const record_t& r = records[idx];
		if( r.entity != ent || ( !r.isCompound && r.clip != clip ) ) return false;
		outSerial = r.serial;
		return outSerial != 0;
	}

	bool LookupRigidSerial( const idEntity* ent, uint64& outSerial ) const
	{
		outSerial = 0;
		if( !IsActive() || ent == NULL ) return false;
		const idPhysics* phys = ent->GetPhysics();
		if( phys == NULL || !phys->IsType( idPhysics_RigidBody::Type ) ||
			!static_cast<const idPhysics_RigidBody*>( phys )->UsesSunkJolt() ) return false;
		return LookupEntitySerial( ent, outSerial );
	}

	bool QueryEntityAsleep( const idEntity* ent, bool& asleep ) const
	{
		uint64 rigidSerial = 0;
		if( !LookupRigidSerial( ent, rigidSerial ) ) return false;
		return SJ_QueryRigidAsleep( rigidSerial, asleep );
	}

	int DrainSleepEvents( sjGameSleepEvent_t* out, int maxOut, uint64& outTotalDropped )
	{
		outTotalDropped = SJ_GetSleepEventsDropped();
		if( out == NULL || maxOut <= 0 || pendingSleepEvents.Num() == 0 )
		{
			return 0;
		}
		const int count = Min( maxOut, pendingSleepEvents.Num() );
		for( int i = 0; i < count; ++i )
		{
			out[i] = pendingSleepEvents[i];
		}
		const int remaining = pendingSleepEvents.Num() - count;
		if( remaining > 0 )
		{
			std::memmove( pendingSleepEvents.Ptr(), pendingSleepEvents.Ptr() + count, std::size_t( remaining ) * sizeof( sjGameSleepEvent_t ) );
		}
		pendingSleepEvents.SetNum( remaining );
		return count;
	}

	void ClearSleepEvents()
	{
		pendingSleepEvents.Clear();
	}

	void NotifyActorActionQueued()
	{
		if( IsActive() )
		{
			hasPendingActorActions = true;
		}
	}

	unsigned ClockTickForGroup( bool slowClock ) const
	{
		return slowClock ? grantedTick : totalTick;
	}

	unsigned ClockTick( const idEntity* ent ) const
	{
		return ClockTickForGroup( ent != NULL && ent->GetTimeGroup() == TIME_GROUP1 );
	}

	bool SetEntityCarryDrive( idEntity* ent, const idVec3& targetPos, const idMat3& targetAxis, float carrierMass, float strengthMod, const idVec3& carrierVel = vec3_origin )
	{
		uint64 rigidSerial = 0;
		if( !LookupRigidSerial( ent, rigidSerial ) ) return false;
		sjCarryDrive_t drive = {};
		drive.rigidSerial = rigidSerial;
		for( int i = 0; i < 3; ++i )
		{
			drive.targetPos[i] = targetPos[i];
			drive.carrierVel[i] = carrierVel[i];
			for( int j = 0; j < 3; ++j ) drive.targetAxis[i][j] = targetAxis[i][j];
		}
		drive.carrierMass = Max( 1.0f, carrierMass );
		drive.strengthMod = Max( 0.0f, strengthMod );
		drive.maxForce = -1.0f; // D20 gravity-priority 2*g*m ceiling inside SJ_Rigids
		drive.maxSpin = 12.0f;
		drive.damping = idMath::ClampFloat( 0.1f, 2.0f, g_grabberDamping.GetFloat() );
		drive.active = true;
		if( !SJ_SetCarryDrive( generation, drive ) ) return false;
		activeCarrySerials.AddUnique( rigidSerial );
		return true;
	}

	bool IsEntityCarried( const idEntity* ent ) const
	{
		if( activeCarrySerials.Num() == 0 ) return false;
		uint64 rigidSerial = 0;
		if( !LookupRigidSerial( ent, rigidSerial ) ) return false;
		return activeCarrySerials.FindIndex( rigidSerial ) >= 0;
	}

	void ClearEntityCarryDrive( idEntity* ent )
	{
		uint64 rigidSerial = 0;
		if( !LookupRigidSerial( ent, rigidSerial ) && !LookupEntitySerial( ent, rigidSerial ) ) return;
		const int carryIdx = activeCarrySerials.FindIndex( rigidSerial );
		if( carryIdx >= 0 )
		{
			activeCarrySerials.RemoveIndexFast( carryIdx );
		}
		if( generation != 0 )
		{
			SJ_ClearCarryDrive( generation, rigidSerial );
		}
	}

	bool CanLiftEntity( const idEntity* ent, float carrierMass, float strengthMod ) const
	{
		uint64 rigidSerial = 0;
		if( !LookupRigidSerial( ent, rigidSerial ) ) return false;
		const float clampedCarrier = Max( 1.0f, carrierMass );
		const float clampedStrength = Max( 0.0f, strengthMod );
		const idPhysics_RigidBody* body = static_cast<const idPhysics_RigidBody*>( ent->GetPhysics() );
		const idClipModel* clip = body->GetClipModel( 0 );
		const int recIdx = RecordIndexForEntity( ent, clip );
		if( recIdx >= 0 && recIdx < records.Num() )
		{
			const record_t& r = records[recIdx];
			if( r.entity == ent && ( r.isCompound || r.clip == clip ) && r.dirty )
			{
				if( body->hasMaster || body->noImpact )
				{
					return false;
				}
				const float propMass = body->GetMass();
				return std::isfinite( clampedCarrier ) && std::isfinite( clampedStrength ) && clampedStrength > 0.0f &&
					std::isfinite( propMass ) && propMass > 0.0f && propMass <= clampedCarrier * clampedStrength;
			}
		}
		return SJ_CanLiftRigid( rigidSerial, clampedCarrier, clampedStrength );
	}

	void SaveGame( idSaveGame* savefile )
	{
		const bool active = IsActive();
		savefile->WriteBool( active );
		if( !active )
		{
			return;
		}

		if( dirty.Num() > 0 )
		{
			Flush( false, false, true );
		}

		savefile->WriteInt( int( credit ) );
		savefile->WriteBool( grant );
		savefile->WriteBool( mixed );

		idList<int> rigidEnts;
		for( int entNum = 0; entNum < ENTITYNUM_WORLD; ++entNum )
		{
			const idEntity* ent = gameLocal.entities[entNum];
			if( ent == NULL ) continue;
			if( ent->IsType( idFluidContainer::Type ) && static_cast<const idFluidContainer*>( ent )->IsShattered() ) continue;
			const idPhysics* phys = ent->GetPhysics();
			if( phys != NULL && phys->IsType( idPhysics_RigidBody::Type ) &&
				static_cast<const idPhysics_RigidBody*>( phys )->UsesSunkJolt() )
			{
				rigidEnts.Append( entNum );
			}
		}

		savefile->WriteInt( rigidEnts.Num() );
		for( int i = 0; i < rigidEnts.Num(); ++i )
		{
			const idEntity* ent = gameLocal.entities[rigidEnts[i]];
			const idPhysics_RigidBody* body = static_cast<const idPhysics_RigidBody*>( ent->GetPhysics() );
			savefile->WriteInt( rigidEnts[i] );
			savefile->WriteVec3( body->current.i.angularMomentum );
			savefile->WriteVec3( body->saved.i.angularMomentum );
			const int recIdx = RecordIndexForEntity( ent, body->GetClipModel( 0 ) );
			const bool wasSub = ( recIdx >= 0 ) ? records[recIdx].wasFluidSubmerged : false;
			const bool wasBuoy = ( recIdx >= 0 ) ? records[recIdx].wasFluidBuoyant : false;
			const float lastSurfZ = ( recIdx >= 0 ) ? records[recIdx].lastFluidSurfaceZ : -1.0e30f;
			const idVec3 lastVel = ( recIdx >= 0 ) ? records[recIdx].lastFluidVel : vec3_zero;
			savefile->WriteBool( wasSub );
			savefile->WriteBool( wasBuoy );
			savefile->WriteFloat( lastSurfZ );
			savefile->WriteVec3( lastVel );
		}

		struct sjBlobSinkCtx_t
		{
			idSaveGame*	savefile;
			std::size_t	writtenSize;
			bool		overflow;
			bool		wrote;

			static void Sink( const void* data, std::size_t size, void* user )
			{
				sjBlobSinkCtx_t* ctx = static_cast<sjBlobSinkCtx_t*>( user );
				ctx->writtenSize = size;
				if( size > std::size_t( INT_MAX ) )
				{
					ctx->overflow = true;
					return;
				}
				ctx->savefile->WriteInt( int( size ) );
				if( size > 0 )
				{
					ctx->savefile->Write( data, int( size ) );
				}
				ctx->wrote = true;
			}
		};

		sjBlobSinkCtx_t sinkCtx = { savefile, 0, false, false };
		const bool ok = SJ_SaveStateBlobStream( generation, &sjBlobSinkCtx_t::Sink, &sinkCtx );
		if( sinkCtx.overflow )
		{
			gameLocal.Error( "sunkJolt rigid state blob too large (%llu bytes)", ( unsigned long long )sinkCtx.writtenSize );
		}
		if( !ok || !sinkCtx.wrote )
		{
			savefile->WriteInt( 0 );
		}

		SJ_SaveLightDebris( savefile );
	}

	void ReadSaveBlob( idRestoreGame* savefile )
	{
		hasPendingRestore = true;
		pendingEnabled = false;
		pendingCredit = 0;
		pendingGrant = true;
		pendingMixed = false;
		pendingRigids.Clear();
		pendingBlob.Clear();

		savefile->ReadBool( pendingEnabled );
		if( !pendingEnabled )
		{
			return;
		}

		int savedCredit = 0;
		savefile->ReadInt( savedCredit );
		pendingCredit = unsigned( savedCredit );
		savefile->ReadBool( pendingGrant );
		savefile->ReadBool( pendingMixed );

		int numRigids = 0;
		savefile->ReadInt( numRigids );
		if( numRigids < 0 || numRigids > MAX_GENTITIES )
		{
			savefile->Error( "SJ_ReadSaveBlob: invalid rigid count %d", numRigids );
		}
		pendingRigids.SetNum( numRigids );
		pendingHasFluidSubmergence = ( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 );
		for( int i = 0; i < numRigids; ++i )
		{
			savefile->ReadInt( pendingRigids[i].entityNum );
			savefile->ReadVec3( pendingRigids[i].curAngMom );
			savefile->ReadVec3( pendingRigids[i].savedAngMom );
			if( pendingHasFluidSubmergence )
			{
				savefile->ReadBool( pendingRigids[i].wasFluidSubmerged );
				savefile->ReadBool( pendingRigids[i].wasFluidBuoyant );
				savefile->ReadFloat( pendingRigids[i].lastFluidSurfaceZ );
				savefile->ReadVec3( pendingRigids[i].lastFluidVel );
			}
		}

		int blobSize = 0;
		savefile->ReadInt( blobSize );
		if( blobSize < 0 )
		{
			savefile->Error( "SJ_ReadSaveBlob: invalid state blob size %d", blobSize );
		}
		if( blobSize > 0 )
		{
			pendingBlob.SetNum( blobSize );
			savefile->Read( pendingBlob.Ptr(), blobSize );
		}

		SJ_ReadLightDebrisSave( savefile );
	}

	bool SavedBlobHasProxyForEntity( const idEntity* ent ) const
	{
		if( ent == NULL || pendingBlob.Num() < 24 ) return false;
		const unsigned targetSpawn = unsigned( gameLocal.GetSpawnId( ent ) );
		if( targetSpawn == 0u ) return false;

		const byte* data = pendingBlob.Ptr();
		const std::size_t size = std::size_t( pendingBlob.Num() );
		uint32 magic = 0, version = 0, numLiveSlots = 0;
		std::memcpy( &magic, data + 0, sizeof( magic ) );
		std::memcpy( &version, data + 4, sizeof( version ) );
		std::memcpy( &numLiveSlots, data + 8, sizeof( numLiveSlots ) );
		if( magic != 0x534A5354u ) return false;
		std::size_t slotBytes = 0;
		if( version == 3u ) slotBytes = 16;
		else if( version == 4u ) slotBytes = 32;
		else if( version == 5u ) slotBytes = 53;
		else return false;

		constexpr std::size_t kHeaderBytes = 20;
		if( size < kHeaderBytes + sizeof( uint32 ) ||
			std::size_t( numLiveSlots ) > ( size - kHeaderBytes - sizeof( uint32 ) ) / slotBytes )
		{
			return false;
		}
		for( uint32 i = 0; i < numLiveSlots; ++i )
		{
			const std::size_t off = kHeaderBytes + std::size_t( i ) * slotBytes;
			uint32 recSpawn = 0;
			std::memcpy( &recSpawn, data + off, sizeof( recSpawn ) );
			const uint8 recMotion = data[off + 12];
			if( recMotion == uint8( SJ_PROXY ) && recSpawn == targetSpawn )
			{
				return true;
			}
		}
		return false;
	}

	void FinishRestore()
	{
		if( !hasPendingRestore || !pendingEnabled || !sj_rigidBodies.GetBool() || !generation || common->IsClient() )
		{
			if( hasPendingRestore && pendingEnabled && !sj_rigidBodies.GetBool() )
			{
				common->Printf( "sunkJolt: rolling back saved rigid backend to legacy (sj_rigidBodies = 0)\n" );
			}
			enabled = false;
			hasPendingRestore = false;
			pendingEnabled = false;
			pendingRigids.Clear();
			pendingBlob.Clear();
			activeCarrySerials.Clear();
			hasPendingActorActions = false;
			hasPendingSleepFlush = false;
			hasPendingFluidWake = false;
			wasFreezeAll = false;
			SJ_ResetPlayerBridgeState();
			SJ_ClearLightDebris();
			Flush( false );
			return;
		}

		enabled = true;
		pendingSleepEvents.SetNum( 0 );
		activeCarrySerials.Clear();
		hasPendingActorActions = false;
		hasPendingSleepFlush = false;
		hasPendingFluidWake = false;
		wasFreezeAll = false;
		lastFluidWakeSimStamp = 0;
		lastFluidQueryPubStamp = 0;
		lastFluidDamSimStamp = 0;
		lastFluidActiveForWake = false;
		anyRigidMovedOrSleptThisTick = false;
		SJ_ResetPlayerBridgeState();

		// Restore slowmo scheduler state BEFORE syncing Jolt bodies so Flush preserves held/grant/mixed state.
		credit = pendingCredit;
		grant = pendingGrant;
		mixed = pendingMixed;

		for( int i = 0; i < pendingRigids.Num(); ++i )
		{
			const int entNum = pendingRigids[i].entityNum;
			if( entNum < 0 || entNum >= ENTITYNUM_WORLD ) continue;
			idEntity* ent = gameLocal.entities[entNum];
			if( ent == NULL ) continue;
			idPhysics* phys = ent->GetPhysics();
			if( phys == NULL || !phys->IsType( idPhysics_RigidBody::Type ) ) continue;
			idPhysics_RigidBody* body = static_cast<idPhysics_RigidBody*>( phys );

			body->sjBody = true;
			body->sjChanges = 0;
			// Overwrite with exact unscaled angularMomentum saved in <sunkjolt> (0 ULP drift across save/load).
			body->current.i.angularMomentum = pendingRigids[i].curAngMom;
			body->saved.i.angularMomentum = pendingRigids[i].savedAngMom;

			if( ent->IsType( idFuncDestruct::Type ) )
			{
				EnsureCompoundRecord( ent );
			}
			else
			{
				idClipModel* clip = body->clipModel;
				if( clip != NULL )
				{
					if( clip->sjIndex < 0 )
					{
						Linked( *clip );
					}
					else
					{
						Mark( clip->sjIndex );
					}
				}
			}
		}

		SyncRagdollWorldParams();

		// Ensure all static/bound idFuncDestruct compounds are registered and AF clips withdrawn before initial Flush.
		for( int entNum = 0; entNum < ENTITYNUM_WORLD; ++entNum )
		{
			idEntity* ent = gameLocal.entities[entNum];
			if( ent == NULL )
			{
				continue;
			}
			if( ent->IsType( idFuncDestruct::Type ) )
			{
				EnsureCompoundRecord( ent );
				continue;
			}
			if( !ent->IsType( idAFEntity_Base::Type ) )
			{
				continue;
			}
			idAFEntity_Base* afEnt = static_cast<idAFEntity_Base*>( ent );
			if( afEnt->IsActiveAF() )
			{
				afEnt->WithdrawAFClipsForSJRestore();
			}
		}

		Flush( false, false, true );

		for( int i = 0; i < pendingRigids.Num(); ++i )
		{
			const int entNum = pendingRigids[i].entityNum;
			if( entNum < 0 || entNum >= ENTITYNUM_WORLD ) continue;
			idEntity* ent = gameLocal.entities[entNum];
			if( ent == NULL ) continue;
			idPhysics* phys = ent->GetPhysics();
			if( phys == NULL || !phys->IsType( idPhysics_RigidBody::Type ) ) continue;
			idPhysics_RigidBody* body = static_cast<idPhysics_RigidBody*>( phys );
			const int recIdx = RecordIndexForEntity( ent, body->clipModel );
			if( recIdx >= 0 )
			{
				records[recIdx].held = ( mixed && Held( *ent ) );
			}
		}

		bool restoredStateBlob = false;
		if( pendingBlob.Num() > 0 )
		{
			const char* error = NULL;
			if( !SJ_RestoreStateBlob( generation, pendingBlob.Ptr(), std::size_t( pendingBlob.Num() ), error ) )
			{
				common->Warning( "sunkJolt state blob restore failed (%s); rebuilding entire collider set from game poses", error ? error : "unknown error" );
				for( int idx = 0; idx < records.Num(); ++idx )
				{
					record_t& r = records[idx];
					if( r.clip == NULL && !r.isCompound ) continue;
					r.snap = true;
					Mark( idx );
					if( r.entity != NULL && r.entity->GetPhysics() != NULL &&
						r.entity->GetPhysics()->IsType( idPhysics_RigidBody::Type ) )
					{
						idPhysics_RigidBody* body = static_cast<idPhysics_RigidBody*>( r.entity->GetPhysics() );
						if( body->UsesSunkJolt() )
						{
							body->sjChanges = idPhysics_RigidBody::SJ_POSE | idPhysics_RigidBody::SJ_VELOCITY | idPhysics_RigidBody::SJ_SLEEP;
						}
					}
				}
				for( int i = 0; i < pendingRigids.Num(); ++i )
				{
					const int entNum = pendingRigids[i].entityNum;
					if( entNum < 0 || entNum >= ENTITYNUM_WORLD ) continue;
					idEntity* ent = gameLocal.entities[entNum];
					if( ent == NULL ) continue;
					idPhysics* phys = ent->GetPhysics();
					if( phys == NULL || !phys->IsType( idPhysics_RigidBody::Type ) ) continue;
					idPhysics_RigidBody* body = static_cast<idPhysics_RigidBody*>( phys );
					body->sjChanges = idPhysics_RigidBody::SJ_POSE | idPhysics_RigidBody::SJ_VELOCITY | idPhysics_RigidBody::SJ_SLEEP;
					const int recIdx = RecordIndexForEntity( ent, body->clipModel );
					if( recIdx >= 0 )
					{
						records[recIdx].snap = true;
						Mark( recIdx );
					}
				}
				Flush( false, false, true );
				for( int i = 0; i < pendingRigids.Num(); ++i )
				{
					const int entNum = pendingRigids[i].entityNum;
					if( entNum < 0 || entNum >= ENTITYNUM_WORLD ) continue;
					idEntity* ent = gameLocal.entities[entNum];
					if( ent == NULL ) continue;
					idPhysics* phys = ent->GetPhysics();
					if( phys == NULL || !phys->IsType( idPhysics_RigidBody::Type ) ) continue;
					idPhysics_RigidBody* body = static_cast<idPhysics_RigidBody*>( phys );
					const int recIdx = RecordIndexForEntity( ent, body->clipModel );
					if( recIdx >= 0 )
					{
						records[recIdx].held = ( mixed && Held( *ent ) );
					}
				}
			}
			else
			{
				restoredStateBlob = true;
			}
		}

		bool blobIsV5 = false;
		if( restoredStateBlob && pendingBlob.Num() >= 8 )
		{
			const uint32 blobVer = uint32( pendingBlob[4] ) |
				( uint32( pendingBlob[5] ) << 8 ) |
				( uint32( pendingBlob[6] ) << 16 ) |
				( uint32( pendingBlob[7] ) << 24 );
			blobIsV5 = ( blobVer >= 5u );
		}

		if( restoredStateBlob )
		{
			// Reconcile live compound records and SJ_RIGID mass/COM/inertia so entity-side state is authoritative.
			for( int idx = 0; idx < records.Num(); ++idx )
			{
				record_t& r = records[idx];
				r.hasAppliedEdit = false;
				if( r.entity == NULL ) continue;
				if( r.isCompound )
				{
					Mark( idx );
				}
				else if( r.clip != NULL && r.entity->GetPhysics() != NULL &&
					r.entity->GetPhysics()->IsType( idPhysics_RigidBody::Type ) &&
					static_cast<const idPhysics_RigidBody*>( r.entity->GetPhysics() )->UsesSunkJolt() )
				{
					Mark( idx );
				}
			}
			if( dirty.Num() > 0 )
			{
				Flush( false, false, true );
			}
		}

		if( pendingHasFluidSubmergence && restoredStateBlob )
		{
			for( int i = 0; i < pendingRigids.Num(); ++i )
			{
				const int entNum = pendingRigids[i].entityNum;
				if( entNum < 0 || entNum >= ENTITYNUM_WORLD ) continue;
				idEntity* ent = gameLocal.entities[entNum];
				if( ent == NULL ) continue;
				idPhysics* phys = ent->GetPhysics();
				if( phys == NULL || !phys->IsType( idPhysics_RigidBody::Type ) ) continue;
				idPhysics_RigidBody* body = static_cast<idPhysics_RigidBody*>( phys );
				const int recIdx = RecordIndexForEntity( ent, body->clipModel );
				if( recIdx >= 0 )
				{
					records[recIdx].wasFluidSubmerged = pendingRigids[i].wasFluidSubmerged;
					records[recIdx].wasFluidBuoyant = pendingRigids[i].wasFluidBuoyant;
					records[recIdx].lastFluidSurfaceZ = pendingRigids[i].lastFluidSurfaceZ;
					records[recIdx].lastFluidVel = pendingRigids[i].lastFluidVel;
					if( pendingRigids[i].wasFluidSubmerged )
					{
						hadAnyFluidSubmergedRecords = true;
					}
				}
			}
		}

		sjColliderStats_t stats = {};
		if( SJ_ColliderStats( stats ) )
		{
			awake = stats.awake;
		}

		for( int i = 0; i < pendingRigids.Num(); ++i )
		{
			const int entNum = pendingRigids[i].entityNum;
			if( entNum < 0 || entNum >= ENTITYNUM_WORLD ) continue;
			idEntity* ent = gameLocal.entities[entNum];
			if( ent == NULL ) continue;
			idPhysics* phys = ent->GetPhysics();
			if( phys == NULL || !phys->IsType( idPhysics_RigidBody::Type ) ) continue;
			idPhysics_RigidBody* body = static_cast<idPhysics_RigidBody*>( phys );
			if( mixed && Held( *ent ) )
			{
				continue;
			}
			bool asleep = false;
			if( QueryEntityAsleep( ent, asleep ) )
			{
				const bool wasResting = ( body->current.atRest >= 0 );
				if( wasResting != asleep )
				{
					body->current.atRest = asleep ? gameLocal.time : -1;
				}
				if( asleep )
				{
					ent->BecomeInactive( TH_PHYSICS );
				}
				else
				{
					ent->BecomeActive( TH_PHYSICS );
				}
			}
		}

		SJ_FinishLightDebrisRestore();

		// Phase R1: recreate Jolt ragdolls for eligible active articulated figures from restored idPhysics_AF state.
		for( int entNum = 0; entNum < ENTITYNUM_WORLD; ++entNum )
		{
			idEntity* ent = gameLocal.entities[entNum];
			if( ent == NULL || !ent->IsType( idAFEntity_Base::Type ) )
			{
				continue;
			}
			idAFEntity_Base* afEnt = static_cast<idAFEntity_Base*>( ent );
			if( afEnt->IsActiveAF() )
			{
				afEnt->RestoreSJRagdoll();
			}
		}
		SJ_SetRagdollsHeld( generation, ( mixed && !grant ) || CinematicFreeze() );
		if( dirty.Num() > 0 )
		{
			Flush( false, false, true );
		}
		UpdateFluidDamsAndCoating( true, pendingHasFluidSubmergence && restoredStateBlob );
		lastFluidActiveForWake = ( generation != 0 ) && SJ_FluidHasAnyActiveOrWetState();
		lastFluidWakeSimStamp = lastFluidActiveForWake ? SJ_FluidGetSimChangeStamp() : 0u;
		if( fluidCallbackInstalled && ( !restoredStateBlob || !blobIsV5 ) )
		{
			SJ_SeedFluidSleepState( generation );
		}

		hasPendingSleepFlush = restoredStateBlob;
		pendingRigids.Clear();
		pendingBlob.Clear();
		hasPendingRestore = false;
		pendingEnabled = false;
		pendingHasFluidSubmergence = false;
	}

	void BeginTick( float scale )
	{
		if( !enabled ) return;
		// Accumulate fractions of the game tick, never rounded milliseconds.
		const unsigned tick = 1u << 16;
		credit += unsigned( idMath::ClampFloat( 0.0f, 1.0f, scale ) * tick + 0.5f );
		grant = credit >= tick;
		if( grant )
		{
			credit -= tick;
			++grantedTick;
		}
		++totalTick;
	}

	bool CinematicFreeze() const
	{
		return g_cinematic.GetBool() && gameLocal.inCinematic;
	}

	bool Held( const idEntity& ent ) const
	{
		return ( !grant && ent.GetTimeGroup() == TIME_GROUP1 ) || ( CinematicFreeze() && !ent.IsCinematic() );
	}

	void SyncFluidCallbackState( bool fluidActive, bool hasFluidBounds = false, const idBounds& activeFluidBounds = idBounds() )
	{
		fluidBridgeCtx.hasFluidBounds = fluidActive && hasFluidBounds;
		if( fluidBridgeCtx.hasFluidBounds )
		{
			fluidBridgeCtx.activeFluidBounds = activeFluidBounds;
		}
		if( fluidActive != fluidCallbackInstalled )
		{
			if( generation != 0 )
			{
				SJ_SetFluidQueryCallback( generation, fluidActive ? &SJ_BridgeFluidQuery : NULL, fluidActive ? &fluidBridgeCtx : NULL );
			}
			fluidCallbackInstalled = fluidActive;
			lastFluidQueryPubStamp = 0;
		}
		if( fluidActive && generation != 0 )
		{
			const uint64 pubStamp = SJ_FluidGetSnapshotPublishCount();
			if( pubStamp != lastFluidQueryPubStamp )
			{
				SJ_SetFluidQueryStamp( generation, pubStamp );
				lastFluidQueryPubStamp = pubStamp;
			}
		}
	}

	void SyncFluidPropSubmergence( bool seedRestoreOnly, bool fluidActive, bool hasFluidBounds, const idBounds& activeFluidBounds,
								   bool restrictSleepersToSteppedBounds = false, const idBounds& steppedBounds = idBounds() )
	{
		if( !fluidActive )
		{
			if( hadAnyFluidSubmergedRecords )
			{
				for( int i = 0; i < dynamics.Num(); ++i )
				{
					record_t& r = records[dynamics[i]];
					if( !seedRestoreOnly && r.wasFluidSubmerged && r.entity != NULL && r.entity->GetPhysics() != NULL &&
						r.entity->GetPhysics()->IsType( idPhysics_RigidBody::Type ) )
					{
						idPhysics_RigidBody* body = static_cast<idPhysics_RigidBody*>( r.entity->GetPhysics() );
						if( body->IsAtRest() && ( body->GetMass() < SJ_FLUID_DAM_MIN_MASS_LB || r.wasFluidBuoyant ) )
						{
							body->Activate();
						}
					}
					r.wasFluidSubmerged = false;
					r.wasFluidBuoyant = false;
					r.lastFluidSurfaceZ = -1.0e30f;
					r.lastFluidVel.Zero();
				}
				hadAnyFluidSubmergedRecords = false;
			}
			return;
		}

		const bool hasSteppedFilter = restrictSleepersToSteppedBounds && !steppedBounds.IsCleared();
		bool anySubmerged = false;
		for( int i = 0; i < dynamics.Num(); ++i )
		{
			record_t& r = records[dynamics[i]];
			if( r.entity == NULL || r.entity->GetPhysics() == NULL ||
				!r.entity->GetPhysics()->IsType( idPhysics_RigidBody::Type ) )
			{
				continue;
			}
			idPhysics_RigidBody* body = static_cast<idPhysics_RigidBody*>( r.entity->GetPhysics() );
			if( body->clipModel == NULL )
			{
				continue;
			}
			const idBounds& worldBounds = body->clipModel->GetAbsBounds();
			const bool atRest = body->IsAtRest();
			// FS2-20 / FS1-19: skip sleepers outside the stepped fluid bounds when fluid only changed elsewhere.
			if( !seedRestoreOnly && atRest && hasSteppedFilter && !worldBounds.IntersectsBounds( steppedBounds ) )
			{
				if( r.wasFluidSubmerged )
				{
					anySubmerged = true;
				}
				continue;
			}
			sjFluidSample_t s;
			bool sub = false;
			if( hasFluidBounds && worldBounds.IntersectsBounds( activeFluidBounds ) && SJ_FluidSampleColumnBounds( worldBounds, s ) )
			{
				sub = s.hasSpan && s.totalLiquidDepth > 0.25f && s.surfaceZ > worldBounds[0].z + 0.1f;
			}
			const idBounds& localBounds = body->clipModel->GetBounds();
			const idVec3 localSize = localBounds[1] - localBounds[0];
			const float fullBoxVol = Max( 0.0f, localSize.x ) * Max( 0.0f, localSize.y ) * Max( 0.0f, localSize.z );
			const float worldHeight = worldBounds[1].z - worldBounds[0].z;
			const float subFrac = ( sub && worldHeight > 1.0e-4f )
				? idMath::ClampFloat( 0.0f, 1.0f, ( s.surfaceZ - worldBounds[0].z ) / worldHeight )
				: 0.0f;
			const float wf = sub ? idMath::ClampFloat( 0.0f, 1.0f, s.wetFraction ) : 0.0f;
			const float rhoLbPerU3 = ( sub ? s.effectiveDensity : 1.0f ) * 0.0361273f;
			const float displacedMass = fullBoxVol * subFrac * wf * rhoLbPerU3;
			const float fullBoxDisplacedMass = fullBoxVol * wf * rhoLbPerU3;
			const float bodyMass = body->GetMass();
			const bool isLight = ( bodyMass < SJ_FLUID_DAM_MIN_MASS_LB );
			const bool isBuoyant = sub && ( displacedMass > 0.5f * bodyMass || fullBoxDisplacedMass >= 0.85f * bodyMass );
			const bool isFastCurrent = sub && ( s.velocity.LengthSqr() > 32.0f * 32.0f );

			bool shouldWake = false;
			if( !seedRestoreOnly && atRest )
			{
				const bool stateChanged = ( sub != r.wasFluidSubmerged );
				const bool surfaceChanged = sub && ( idMath::Fabs( s.surfaceZ - r.lastFluidSurfaceZ ) > 0.25f );
				const bool velChanged = sub && ( ( s.velocity - r.lastFluidVel ).LengthSqr() > 4.0f );
				if( isLight || isBuoyant || ( !sub && r.wasFluidBuoyant ) )
				{
					shouldWake = stateChanged || surfaceChanged || velChanged;
				}
				else if( isFastCurrent )
				{
					shouldWake = stateChanged || surfaceChanged || velChanged;
				}
				if( shouldWake )
				{
					body->Activate();
				}
			}

			if( seedRestoreOnly || !atRest || shouldWake )
			{
				r.wasFluidSubmerged = sub;
				r.wasFluidBuoyant = isBuoyant;
				r.lastFluidSurfaceZ = sub ? s.surfaceZ : -1.0e30f;
				r.lastFluidVel = sub ? s.velocity : vec3_zero;
			}
			if( r.wasFluidSubmerged )
			{
				anySubmerged = true;
			}
		}
		hadAnyFluidSubmergedRecords = anySubmerged;
	}

	void Tick()
	{
		if( !enabled )
		{
			Flush( false );
			return;
		}
		anyRigidMovedOrSleptThisTick = false;
		// The grabber changes an already-live prop's time group; cinematic freeze holds non-cinematic bodies.
		const bool freezeAll = CinematicFreeze();
		const bool wasMixed = mixed;
		mixed = false;
		if( !grant || freezeAll )
		{
			for( int i = 0; i < dynamics.Num() && !mixed; ++i )
			{
				const idEntity* ent = records[dynamics[i]].entity;
				mixed = ent && !Held( *ent );
			}
			for( int i = 0; i < dirty.Num() && !mixed; ++i )
			{
				idEntity* ent = records[dirty[i]].entity;
				if( !ent || Held( *ent ) ) continue;
				idPhysics* p = ent->GetPhysics();
				mixed = p && p->IsType( idPhysics_RigidBody::Type ) &&
					static_cast<idPhysics_RigidBody*>( p )->UsesSunkJolt();
			}
			if( !mixed )
			{
				mixed = idPhysics_SJRagdoll::HasAnyFastGroupAwake( generation );
			}
		}
		if( mixed || wasMixed || freezeAll || wasFreezeAll )
		{
			for( int i = 0; i < dynamics.Num(); ++i )
			{
				const record_t& r = records[dynamics[i]];
				if( r.entity && r.held != ( ( mixed || freezeAll ) && Held( *r.entity ) ) ) Mark( dynamics[i] );
			}
		}
		wasFreezeAll = freezeAll;
		SyncRagdollWorldParams();
		SJ_SetRagdollsHeld( generation, ( mixed && !grant ) || freezeAll );
		const bool advanceStep = ( grant && !freezeAll ) || mixed;
		if( advanceStep )
		{
			SJ_RefreshSkippedAIStandingWeights();
		}
		// FS1-12: keep grounded player proxy groundSupportSerial fresh if headroom/support changes while standing still.
		const int maxClients = Min( gameLocal.numClients, MAX_CLIENTS );
		for( int ci = 0; ci < maxClients; ++ci )
		{
			idEntity* pEnt = gameLocal.entities[ci];
			if( pEnt == NULL || !pEnt->IsType( idPlayer::Type ) || pEnt->health <= 0 ) continue;
			idPhysics* pPhys = pEnt->GetPhysics();
			if( pPhys == NULL || !pPhys->IsType( idPhysics_Player::Type ) ) continue;
			idClipModel* pClip = pPhys->GetClipModel();
			if( pClip == NULL || pClip->sjIndex < 0 ) continue;
			idEntity* gEnt = static_cast<idPhysics_Player*>( pPhys )->GetGroundEntity();
			uint64 dummySerial = 0;
			if( ( gEnt != NULL && LookupRigidSerial( gEnt, dummySerial ) ) ||
				( records[pClip->sjIndex].hasAppliedEdit && records[pClip->sjIndex].lastAppliedEdit.groundSupportSerial != 0 ) )
			{
				Mark( pClip->sjIndex );
			}
		}
		const bool fluidActive = ( generation != 0 ) && SJ_FluidHasAnyActiveOrWetState();
		idBounds activeFluidBounds;
		const bool hasFluidBounds = fluidActive && SJ_FluidGetActiveWorldBounds( activeFluidBounds );
		SyncFluidCallbackState( fluidActive, hasFluidBounds, activeFluidBounds );
		const uint32 fluidSimStamp = fluidActive ? SJ_FluidGetSimChangeStamp() : 0u;
		const bool fluidChanged = ( fluidActive != lastFluidActiveForWake ) || ( fluidActive && fluidSimStamp != lastFluidWakeSimStamp );
		if( fluidChanged )
		{
			idBounds steppedBounds;
			const bool hasSteppedBounds = fluidActive && SJ_FluidGetLastSteppedBounds( steppedBounds );
			const idBounds& wakeBounds = hasSteppedBounds ? steppedBounds : activeFluidBounds;
			if( fluidActive && ( hasSteppedBounds || hasFluidBounds ) )
			{
				idPhysics_SJRagdoll::WakeSleepingInFluid( generation, wakeBounds );
			}
			if( fluidActive || hadAnyFluidSubmergedRecords )
			{
				SyncFluidPropSubmergence( false, fluidActive, hasFluidBounds, activeFluidBounds, hasSteppedBounds, steppedBounds );
			}
			hasPendingFluidWake = true;
			lastFluidWakeSimStamp = fluidSimStamp;
			lastFluidActiveForWake = fluidActive;
		}
		Flush( advanceStep, true );
		nativeAF.SetNum( 0 );
		UpdateFluidDamsAndCoating( false );
		anyRigidMovedOrSleptThisTick = false;
	}

	void UpdateFluidDamsAndCoating( bool seedRestoreOnly = false, bool keepSavedFluidSubmergence = false )
	{
		const bool fluidActive = ( generation != 0 ) && SJ_FluidHasAnyActiveOrWetState();
		idBounds activeFluidBounds;
		const bool hasFluidBounds = fluidActive && SJ_FluidGetActiveWorldBounds( activeFluidBounds );
		SyncFluidCallbackState( fluidActive, hasFluidBounds, activeFluidBounds );
		if( !fluidActive )
		{
			for( int i = 0; i < dynamics.Num(); ++i )
			{
				records[dynamics[i]].isDamming = false;
			}
			if( lastSubmittedFluidDams.Num() > 0 )
			{
				SJ_FluidSetDynamicDams( NULL, 0 );
				lastSubmittedFluidDams.SetNum( 0 );
			}
			if( hadAnyFluidSubmergedRecords && !keepSavedFluidSubmergence )
			{
				SyncFluidPropSubmergence( seedRestoreOnly, false, false, idBounds() );
			}
			lastFluidDamSimStamp = 0;
			return;
		}

		if( seedRestoreOnly && !keepSavedFluidSubmergence )
		{
			SyncFluidPropSubmergence( true, true, hasFluidBounds, activeFluidBounds );
		}

		const uint32 curDamStamp = SJ_FluidGetSimChangeStamp();
		if( !seedRestoreOnly && curDamStamp == lastFluidDamSimStamp && !anyRigidMovedOrSleptThisTick && awake == 0 )
		{
			return;
		}
		const bool fluidStampChanged = ( curDamStamp != lastFluidDamSimStamp );

		idBounds damBounds = activeFluidBounds;
		if( hasFluidBounds )
		{
			damBounds.ExpandSelf( 32.0f );
		}

		fluidDams.SetNum( 0 );
		for( int i = 0; i < dynamics.Num(); ++i )
		{
			record_t& r = records[dynamics[i]];
			if( r.entity == NULL || r.entity->GetPhysics() == NULL ||
				!r.entity->GetPhysics()->IsType( idPhysics_RigidBody::Type ) )
			{
				r.isDamming = false;
				continue;
			}
			idPhysics_RigidBody* body = static_cast<idPhysics_RigidBody*>( r.entity->GetPhysics() );
			const bool atRest = body->IsAtRest();
			bool excludeDestructDam = false;
			if( r.entity->IsType( idFuncDestruct::Type ) )
			{
				const idFuncDestruct* dest = static_cast<const idFuncDestruct*>( r.entity );
				if( !dest->AllPiecesAttached() || dest->HasFluidApertures() )
				{
					excludeDestructDam = true;
				}
			}
			if( !excludeDestructDam && body->GetMass() >= SJ_FLUID_DAM_MIN_MASS_LB && body->clipModel != NULL && hasFluidBounds )
			{
				const idBounds& b = body->clipModel->GetAbsBounds();
				const bool nearWet = r.wasFluidSubmerged || r.isDamming || SJ_FluidHasWetCellNearBounds( b.Expand( 20.0f ) );
				const bool eligible = ( b[1].x - b[0].x ) > SJ_FLUID_DAM_MIN_EXTENT_U &&
					( b[1].y - b[0].y ) > SJ_FLUID_DAM_MIN_EXTENT_U &&
					b.IntersectsBounds( damBounds ) && nearWet;
				const idVec3 curOrigin = body->GetOrigin();
				const float speedSq = body->GetLinearVelocity().LengthSqr();
				if( atRest && eligible )
				{
					r.isDamming = true;
					r.damRestOrigin = curOrigin;
				}
				else if( r.isDamming && eligible &&
					( curOrigin - r.damRestOrigin ).LengthSqr() < ( 1.0f * 1.0f ) &&
					speedSq < ( 4.0f * 4.0f ) )
				{
					// Keep dam active across brief Jolt island wakes without real displacement.
				}
				else
				{
					r.isDamming = false;
				}
				if( r.isDamming )
				{
					sjFluidDamBox_t dam;
					dam.worldBounds = b;
					dam.serial = r.serial;
					fluidDams.Append( dam );
				}
			}
			else
			{
				r.isDamming = false;
			}
			if( !seedRestoreOnly && ( !atRest || ( fluidStampChanged && ( ( gameLocal.framenum & 3 ) == ( r.entity->entityNumber & 3 ) ) ) ) )
			{
				const bool nearFluid = !hasFluidBounds ||
					( ( body->clipModel != NULL ) ? body->clipModel->GetAbsBounds().IntersectsBounds( damBounds ) : damBounds.ContainsPoint( body->GetOrigin() ) );
				if( nearFluid )
				{
					sjFluidSample_t sample;
					if( SJ_FluidSamplePoint( body->GetOrigin(), sample ) && ( sample.submersionDepth > 0.0f || sample.isBurning ) )
					{
						SJ_FluidApplyEntityCoat( body->self, sample, gameLocal.time );
					}
				}
			}
		}

		if( fluidDams.Num() > 1 )
		{
			std::sort( fluidDams.Ptr(), fluidDams.Ptr() + fluidDams.Num(),
				[]( const sjFluidDamBox_t& a, const sjFluidDamBox_t& b ) { return a.serial < b.serial; } );
		}

		bool damsChanged = ( fluidDams.Num() != lastSubmittedFluidDams.Num() );
		if( !damsChanged )
		{
			for( int i = 0; i < fluidDams.Num(); ++i )
			{
				if( fluidDams[i].serial != lastSubmittedFluidDams[i].serial ||
					!fluidDams[i].worldBounds.Compare( lastSubmittedFluidDams[i].worldBounds, 0.05f ) )
				{
					damsChanged = true;
					break;
				}
			}
		}

		if( seedRestoreOnly )
		{
			SJ_FluidRebindRestoredDamSerials( fluidDams.Ptr(), fluidDams.Num() );
			lastSubmittedFluidDams = fluidDams;
			lastFluidWakeSimStamp = curDamStamp;
			lastFluidActiveForWake = true;
		}
		else if( damsChanged )
		{
			SJ_FluidSetDynamicDams( fluidDams.Ptr(), fluidDams.Num() );
			lastSubmittedFluidDams = fluidDams;
		}
		lastFluidDamSimStamp = curDamStamp;
	}

	static bool SameNonRigidEdit( const sjColliderEdit_t& a, const sjColliderEdit_t& b )
	{
		if( a.serial != b.serial || a.slot != b.slot || a.spawn != b.spawn || a.owner != b.owner ||
			a.contents != b.contents || a.material != b.material || a.clipId != b.clipId ||
			a.group != b.group || a.motion != b.motion ||
			a.shape.map != b.shape.map || a.shape.index != b.shape.index ||
			a.compoundMaskLo != b.compoundMaskLo || a.compoundMaskHi != b.compoundMaskHi ||
			a.team != b.team || a.groundSupportSerial != b.groundSupportSerial )
		{
			return false;
		}
		for( int i = 0; i < 3; ++i )
		{
			if( a.origin[i] != b.origin[i] ) return false;
			for( int j = 0; j < 3; ++j )
			{
				if( a.axis[i][j] != b.axis[i][j] ) return false;
			}
		}
		return true;
	}

	static bool SameRigidEdit( const sjColliderEdit_t& a, const sjColliderEdit_t& b, const sjRigidInput_t& ia, const sjRigidInput_t& ib )
	{
		if( ib.resetPose || ib.resetVelocity || ib.setSleep ) return false;
		if( ib.force[0] != 0.0f || ib.force[1] != 0.0f || ib.force[2] != 0.0f ||
			ib.torque[0] != 0.0f || ib.torque[1] != 0.0f || ib.torque[2] != 0.0f )
		{
			return false;
		}
		if( a.serial != b.serial || a.slot != b.slot || a.spawn != b.spawn || a.owner != b.owner ||
			a.contents != b.contents || a.material != b.material || a.clipId != b.clipId ||
			a.group != b.group || a.motion != b.motion ||
			a.shape.map != b.shape.map || a.shape.index != b.shape.index ||
			a.compoundMaskLo != b.compoundMaskLo || a.compoundMaskHi != b.compoundMaskHi ||
			a.team != b.team || a.groundSupportSerial != b.groundSupportSerial )
		{
			return false;
		}
		if( ia.mass != ib.mass || ia.mask != ib.mask || ia.noContact != ib.noContact ||
			ia.held != ib.held || ia.moverFrameSleepOk != ib.moverFrameSleepOk ||
			ia.hasBuoyancyHull != ib.hasBuoyancyHull || ia.buoyancyOpenTop != ib.buoyancyOpenTop ||
			ia.buoyancyRimLocalZ != ib.buoyancyRimLocalZ || ia.buoyancyInternalLiquidU3 != ib.buoyancyInternalLiquidU3 )
		{
			return false;
		}
		for( int i = 0; i < 3; ++i )
		{
			if( ia.center[i] != ib.center[i] || ia.gravity[i] != ib.gravity[i] ||
				ia.buoyancyHullMin[i] != ib.buoyancyHullMin[i] || ia.buoyancyHullMax[i] != ib.buoyancyHullMax[i] )
			{
				return false;
			}
			for( int j = 0; j < 3; ++j )
			{
				if( ia.inertia[i][j] != ib.inertia[i][j] ) return false;
			}
		}
		return true;
	}

	void Flush( bool advance, bool tick = false, bool preserveClock = false )
	{
		if( tick || advance )
		{
			lastStepUs = 0.0;
			lastRelinkUs = 0.0;
			lastRelinked = 0;
		}
		if( !tick )
		{
			if( !preserveClock )
			{
				credit = 0;
				grant = true;
				if( mixed )
				{
					for( int i = 0; i < dynamics.Num(); ++i )
						if( records[dynamics[i]].held ) Mark( dynamics[i] );
					mixed = false;
				}
				SJ_SetRagdollsHeld( generation, false );
				if( generation != 0 )
				{
					SJ_ClearActorActions( generation );
				}
				hasPendingActorActions = false;
			}
			nativeAF.SetNum( 0 );
		}
		const bool hasActiveRagdolls = advance && enabled && ( generation != 0 ) && idPhysics_SJRagdoll::HasAnyAwake( generation );
		const bool mustStepIfNoEdits = advance && ( awake || hasPendingActorActions || activeCarrySerials.Num() > 0 || hasPendingSleepFlush || hasActiveRagdolls || hasPendingFluidWake );
		if( !dirty.Num() && !mustStepIfNoEdits ) return;
		if( dirty.Num() > 1 ) std::sort( dirty.Ptr(), dirty.Ptr() + dirty.Num() );
		edits.SetNum( dirty.Num() );
		// Edits borrow their inputs until the call returns. No growth after
		// taking the first address, even during a full map population.
		if( enabled ) inputs.SetNum( dirty.Num() );
		emittedDirty.SetNum( 0 );
		deferredDirty.SetNum( 0 );
		retainedDirty.SetNum( 0 );
		int emittedCount = 0;
		bool hadRigidEdit = false;
		for( int i = 0; i < dirty.Num(); ++i )
		{
			const int index = dirty[i];
			record_t& r = records[index];
			// FS1-4: defer pure-pose edits on already-placed TIME_GROUP1 SJ_MOVERs during ungranted slow-mo ticks.
			if( tick && !grant && r.placed && r.hasAppliedEdit && r.lastAppliedEdit.motion == SJ_MOVER &&
				r.entity != NULL && r.entity->GetTimeGroup() == TIME_GROUP1 )
			{
				sjColliderEdit_t tmpEdit{};
				Emit( index, tmpEdit, NULL, false );
				if( tmpEdit.shape.index != 0 && tmpEdit.motion == SJ_MOVER &&
					tmpEdit.shape.index == r.lastAppliedEdit.shape.index &&
					tmpEdit.contents == r.lastAppliedEdit.contents &&
					tmpEdit.owner == r.lastAppliedEdit.owner &&
					tmpEdit.group == r.lastAppliedEdit.group &&
					tmpEdit.team == r.lastAppliedEdit.team &&
					tmpEdit.compoundMaskLo == r.lastAppliedEdit.compoundMaskLo &&
					tmpEdit.compoundMaskHi == r.lastAppliedEdit.compoundMaskHi )
				{
					if( r.isCompound && r.entity->GetPhysics() != NULL )
					{
						r.lastOrigin = r.entity->GetPhysics()->GetOrigin();
						r.lastAxis = r.entity->GetPhysics()->GetAxis();
					}
					else if( r.clip != NULL )
					{
						r.lastOrigin = r.clip->origin;
						r.lastAxis = r.clip->axis;
					}
					r.deferredMoverSnap |= r.snap;
					r.deferredMoverPose = true;
					r.snap = false;
					deferredDirty.Append( index );
					continue;
				}
			}

			Emit( index, edits[emittedCount], enabled ? &inputs[emittedCount] : NULL, advance );

			// FS1-20: suppress unchanged edits so idle/team DisableClip+EnableClip churn doesn't reach Jolt.
			if( r.hasAppliedEdit && edits[emittedCount].shape.index != 0 && !r.deferredMoverPose )
			{
				if( edits[emittedCount].motion == SJ_RIGID )
				{
					if( edits[emittedCount].rigid != nullptr &&
						SameRigidEdit( r.lastAppliedEdit, edits[emittedCount], r.lastAppliedInput, *edits[emittedCount].rigid ) )
					{
						r.dirty = r.snap = false;
						continue;
					}
				}
				else if( SameNonRigidEdit( r.lastAppliedEdit, edits[emittedCount] ) )
				{
					r.dirty = r.snap = false;
					continue;
				}
			}

			if( edits[emittedCount].motion == SJ_RIGID ) hadRigidEdit = true;
			emittedDirty.Append( index );
			++emittedCount;
		}
		edits.SetNum( emittedCount );
		if( emittedCount == 0 && !mustStepIfNoEdits )
		{
			dirty = deferredDirty;
			return;
		}
		auto findDirtyIndex = [&]( unsigned slot ) -> int
		{
			if( slot >= unsigned( records.Num() ) || emittedDirty.Num() == 0 ) return -1;
			const int target = int( slot );
			const int* begin = emittedDirty.Ptr();
			const int* end = begin + emittedDirty.Num();
			const int* it = std::lower_bound( begin, end, target );
			return ( it != end && *it == target ) ? int( it - begin ) : -1;
		};

		const char* error = NULL;
		sjRigidFrame_t frame = {};
		sjUpdateResult_t result = {};
		const int maxQuarantineRetries = enabled ? 0 : emittedDirty.Num();
		for( int retry = 0; ; ++retry )
		{
			error = NULL;
			frame = {};
			if( advance )
			{
				const uint64 stepStart = Sys_Microseconds();
				result = SJ_StepColliders( generation, edits.Ptr(), edits.Num(), com_engineHz_latched, frame, error );
				const uint64 stepEnd = Sys_Microseconds();
				lastStepUs = ( stepEnd >= stepStart ) ? double( stepEnd - stepStart ) : 0.0;
			}
			else
			{
				result = SJ_UpdateColliders( generation, edits.Ptr(), edits.Num(), com_engineHz_latched, error );
			}
			if( result ) break;

			if( !error ) error = "unspecified collider failure";
			const int dirtyIdx = findDirtyIndex( result.slot );
			const sjColliderEdit_t* failedEdit = ( dirtyIdx >= 0 ) ? &edits[dirtyIdx] : NULL;
			const idStr context = FormatColliderFailureContext( result.slot, failedEdit );

			// Once Evaluate yields authority, silently retrying would lose a
			// tick or replay inputs. Never continue with two different worlds.
			if( enabled )
			{
				gameLocal.Error( "sunkJolt rigid update failed at slot %d (%s) %s", int( result.slot ), error, context.c_str() );
			}
			if( result.status == sjUpdateResult_t::StepFailed )
			{
				++failures;
				common->Warning( "sunkJolt collider update failed at slot %d (%s) %s", int( result.slot ), error, context.c_str() );
				SJ_ShutdownWorld();
				return;
			}
			if( result.status == sjUpdateResult_t::Rejected &&
				dirtyIdx >= 0 && result.slot < unsigned( records.Num() ) &&
				!records[result.slot].failed && retry < maxQuarantineRetries )
			{
				common->Warning( "sunkJolt collider update rejected at slot %d (%s) %s — quarantining slot",
					int( result.slot ), error, context.c_str() );
				record_t& bad = records[result.slot];
				bad.failed = true;
				++failures;
				Emit( emittedDirty[dirtyIdx], edits[dirtyIdx], NULL, false );
				continue;
			}
			++failures;
			common->Warning( "sunkJolt collider update failed at slot %d (%s) %s — shutting down observer world",
				int( result.slot ), error, context.c_str() );
			SJ_ShutdownWorld();
			return;
		}
		if( advance )
		{
			hasPendingActorActions = false;
			hasPendingSleepFlush = false;
			hasPendingFluidWake = false;
		}
		else if( hadRigidEdit )
		{
			hasPendingSleepFlush = true;
		}
		for( int i = 0; i < emittedDirty.Num(); ++i )
		{
			const int index = emittedDirty[i];
			record_t& r = records[index];
			r.dirty = r.snap = false;
			r.deferredMoverPose = r.deferredMoverSnap = false;
			const bool rigid = edits[i].motion == SJ_RIGID;
			const bool newlyAdmitted = rigid && r.dynamicIndex < 0;
			if( newlyAdmitted ) r.dynamicIndex = dynamics.Append( index );
			if( tick && !advance && newlyAdmitted && edits[i].rigid != nullptr && edits[i].rigid->sleeping &&
				r.entity && r.entity->IsType( idMoveable::Type ) )
			{
				gameLocal.NotifyObstacleSleep( r.entity );
			}
			if( !rigid && r.dynamicIndex >= 0 )
			{
				const int old = r.dynamicIndex;
				dynamics.RemoveIndexFast( old );
				if( old < dynamics.Num() ) records[dynamics[old]].dynamicIndex = old;
				r.dynamicIndex = -1;
				if( r.serial != 0 )
				{
					const int carryIdx = activeCarrySerials.FindIndex( r.serial );
					if( carryIdx >= 0 )
					{
						activeCarrySerials.RemoveIndexFast( carryIdx );
						if( generation != 0 ) SJ_ClearCarryDrive( generation, r.serial );
					}
				}
			}
			r.held = rigid && edits[i].rigid != nullptr && edits[i].rigid->held;
			r.placed = edits[i].shape.index && edits[i].motion == SJ_MOVER;
			r.hasAppliedEdit = ( edits[i].shape.index != 0 );
			if( r.hasAppliedEdit )
			{
				r.lastAppliedEdit = edits[i];
				r.lastAppliedEdit.rigid = nullptr;
				if( edits[i].rigid != nullptr )
				{
					r.lastAppliedInput = *edits[i].rigid;
				}
			}
			if( r.placed )
			{
				if( r.isCompound && r.entity != NULL && r.entity->GetPhysics() != NULL )
				{
					r.lastOrigin = r.entity->GetPhysics()->GetOrigin();
					r.lastAxis = r.entity->GetPhysics()->GetAxis();
				}
				else if( r.clip != NULL )
				{
					r.lastOrigin = r.clip->origin;
					r.lastAxis = r.clip->axis;
				}
			}
			if( !r.clip && !r.isCompound )
			{
				r.hasAppliedEdit = false;
				r.next = freeHead;
				freeHead = index;
			}
			else if( edits[i].motion == SJ_RIGID )
			{
				idPhysics_RigidBody& b = *static_cast<idPhysics_RigidBody*>( r.entity->GetPhysics() );
				b.sjChanges = 0;
				if( tick )
				{
					b.current.externalForce.Zero();
					b.current.externalTorque.Zero();
				}
				else if( b.current.externalForce != vec3_zero || b.current.externalTorque != vec3_zero )
				{
					// An ungranted tick gives continuous forces zero duration.
					// A lifecycle flush must preserve forces until the first tick.
					r.dirty = true;
					retainedDirty.Append( index );
				}
			}
		}
		dirty.SetNum( 0 );
		for( int i = 0; i < deferredDirty.Num(); ++i ) dirty.Append( deferredDirty[i] );
		for( int i = 0; i < retainedDirty.Num(); ++i ) dirty.Append( retainedDirty[i] );
		if( enabled )
		{
			sjColliderStats_t stats;
			if( !SJ_ColliderStats( stats ) ) gameLocal.Error( "sunkJolt lost the active world" );
			awake = stats.awake;
			if( advance ) Publish( frame );
		}
	}

	void GetLastStepTiming( sjStepTiming_t& out ) const
	{
		out = {};
		out.stepUs = lastStepUs;
		out.relinkUs = lastRelinkUs;
		out.awake = awake;
		out.relinked = lastRelinked;
		out.rigids = unsigned( dynamics.Num() );
		if( generation != 0 )
		{
			sjColliderStats_t s;
			if( SJ_ColliderStats( s ) )
			{
				out.awake = s.awake;
				out.rigids = s.rigids;
			}
			sjMapStats_t ms;
			if( SJ_MapStats( ms ) )
			{
				out.totalBodies = ms.numBodies;
				out.maxBodies = ms.maxBodies;
			}
		}
	}

	void Stats() const
	{
		sjColliderStats_t s;
		if( SJ_ColliderStats( s ) )
		{
			common->Printf( "sunkJolt clips %u fixed, %u movers, %u proxies, %u shapes, %u reused, %u creates, %u destroys, %u targets, %u snaps, %u steps, %u points, %u rejected, %d pending\n",
				s.fixed, s.movers, s.proxies, s.shapes, s.reused, s.created, s.destroyed, s.targets, s.snaps, s.steps, points, failures, dirty.Num() );
			if( enabled ) common->Printf( "sunkJolt rigids %u, awake %u, relinks %u, impacts %u, native shapes %u, lastStep %.1f us, lastRelink %.1f us (%u)\n",
				s.rigids, s.awake, relinks, impacts, nativeShapes, lastStepUs, lastRelinkUs, lastRelinked );
		}
	}

	void Claim( idClipModel* af, idEntity* ent )
	{
		if( !enabled || !af || af->sjIndex < 0 || !ent->GetPhysics()->IsType( idPhysics_RigidBody::Type ) ) return;
		idClipModel* c = ent->GetPhysics()->GetClipModel();
		const int recIdx = RecordIndexForEntity( ent, c );
		if( recIdx >= 0 && static_cast<idPhysics_RigidBody*>( ent->GetPhysics() )->sjBody )
			nativeAF.Append( { records[recIdx].serial, records[af->sjIndex].serial } );
	}

	void MarkClipMove( idClipModel& clip, const idVec3& previousOrigin, const idMat3& previousAxis )
	{
		const int idx = ( clip.sjIndex >= 0 ) ? clip.sjIndex : RecordIndexForEntity( clip.entity, &clip );
		if( idx >= 0 ) AcceptedMove( idx, previousOrigin, previousAxis );
	}

	void ClipChanged( idClipModel& clip, bool geometry )
	{
		if( clip.sjIndex >= 0 )
		{
			Changed( clip, geometry );
			return;
		}
		const int idx = RecordIndexForEntity( clip.entity, &clip );
		if( idx >= 0 ) Mark( idx );
	}

	void Test();
};

static idSJClipRegistry sjClips;

void idClipModel::MarkKinematicMove( const idVec3& previousOrigin, const idMat3& previousAxis )
{
	sjClips.MarkClipMove( *this, previousOrigin, previousAxis );
}
void idClipModel::SJLinked( bool gameClip )
{
	if( gameClip ) sjClips.Linked( *this );
	else SJRetire();
}
void idClipModel::SetOwner( idEntity* newOwner )
{
	// Capture identity while the caller holds a live entity. Even an
	// identical address can now refer to a different generation.
	owner = newOwner;
	sjOwner = newOwner && newOwner->entityNumber >= 0 && newOwner->entityNumber < ENTITYNUM_NONE &&
		gameLocal.entities[newOwner->entityNumber] == newOwner ? unsigned( gameLocal.GetSpawnId( newOwner ) ) : 0;
	if( sjIndex >= 0 ) SJChanged();
}
void idClipModel::SJChanged( bool geometry ) { sjClips.ClipChanged( *this, geometry ); }
void idClipModel::SJRetire() { sjClips.Retire( *this ); }
void SJ_StartClips( unsigned generation, int mask ) { sjClips.Start( generation, mask ); }
void SJ_ClearClips() { sjClips.Clear(); }
void SJ_FlushClips() { sjClips.Flush( false ); }
void SJ_InvalidateClipGeometry( idClipModel* clip )
{
	if( clip != NULL )
	{
		sjClips.ClipChanged( *clip, true );
	}
}
void SJ_SelectRigidBackend() { sjClips.Select(); }
bool SJ_RigidBackendActive() { return sjClips.IsActive(); }
bool SJ_PrepareRigid( idPhysics_RigidBody& body ) { return sjClips.Prepare( body ); }
bool SJ_PrepareDestructRigid( idEntity* ent, idPhysics_RigidBody& body, float mass, const idVec3& comLocal, const idMat3& inertiaLocal ) { return sjClips.PrepareDestructRigid( ent, body, mass, comLocal, inertiaLocal ); }
void SJ_BeginRigidTick( float timeScale ) { sjClips.BeginTick( timeScale ); }
bool SJ_RigidHeld( const idEntity& entity ) { return sjClips.Held( entity ); }
void SJ_RunRigidTick() { sjClips.Tick(); }
void SJ_SaveGame( idSaveGame* savefile ) { sjClips.SaveGame( savefile ); }
void SJ_ReadSaveBlob( idRestoreGame* savefile ) { sjClips.ReadSaveBlob( savefile ); }
void SJ_FinishRestore() { sjClips.FinishRestore(); }
bool SJ_SavedBlobHasProxyForEntity( const idEntity* ent ) { return sjClips.SavedBlobHasProxyForEntity( ent ); }
bool SJ_QueryEntityAsleep( const idEntity* ent, bool& asleep ) { return sjClips.QueryEntityAsleep( ent, asleep ); }
int SJ_DrainSleepEvents( sjGameSleepEvent_t* out, int maxOut, uint64& outTotalDropped ) { return sjClips.DrainSleepEvents( out, maxOut, outTotalDropped ); }
void SJ_ClearSleepEvents() { sjClips.ClearSleepEvents(); }
uint64 SJ_GetGameSleepEventsDropped() { return SJ_GetSleepEventsDropped(); }
void SJ_TestAdvanceGameSleepEventsDropped( uint64 delta ) { SJ_TestAdvanceSleepEventsDropped( delta ); }
bool SJ_SetEntityCarryDrive( idEntity* ent, const idVec3& targetPos, const idMat3& targetAxis, float carrierMass, float strengthMod ) { return sjClips.SetEntityCarryDrive( ent, targetPos, targetAxis, carrierMass, strengthMod, vec3_origin ); }
bool SJ_SetEntityCarryDrive( idEntity* ent, const idVec3& targetPos, const idMat3& targetAxis, float carrierMass, float strengthMod, const idVec3& carrierVel ) { return sjClips.SetEntityCarryDrive( ent, targetPos, targetAxis, carrierMass, strengthMod, carrierVel ); }
void SJ_ClearEntityCarryDrive( idEntity* ent ) { sjClips.ClearEntityCarryDrive( ent ); }
bool SJ_CanLiftEntity( const idEntity* ent, float carrierMass, float strengthMod ) { return sjClips.CanLiftEntity( ent, carrierMass, strengthMod ); }
bool SJ_IsEntityCarried( const idEntity* ent ) { return sjClips.IsEntityCarried( ent ); }
unsigned SJ_GetActiveWorldGeneration() { return sjClips.Generation(); }
unsigned SJ_GetCurrentMapGeneration() { return sjClips.Generation(); }
void SJ_RelinkRagdollClip( idClipModel* clip, idEntity* ent, int id, const idVec3& origin, const idMat3& axis ) { sjClips.RelinkRagdollClip( clip, ent, id, origin, axis ); }
bool SJ_LookupEntitySerial( const idEntity* ent, uint64& outSerial ) { return sjClips.LookupEntitySerial( ent, outSerial ); }
bool SJ_LookupRigidSerial( const idEntity* ent, uint64& outSerial ) { return sjClips.LookupRigidSerial( ent, outSerial ); }
void SJ_NotifyActorActionQueued() { sjClips.NotifyActorActionQueued(); }
unsigned SJ_GetRigidClockTick( const idEntity* ent ) { return sjClips.ClockTick( ent ); }
unsigned SJ_GetRigidClockTickForGroup( bool slowClock ) { return sjClips.ClockTickForGroup( slowClock ); }
void SJ_ClaimAFImpact( idClipModel* af, idEntity* ent ) { sjClips.Claim( af, ent ); }
void SJ_EntityClipsChanged( idEntity* entity, bool removing ) { sjClips.EntityChanged( entity, removing ); }
void SJ_ClipStats() { sjClips.Stats(); }
void SJ_GetLastStepTiming( sjStepTiming_t& out ) { sjClips.GetLastStepTiming( out ); }

// Distinguish non-unique source hits from a displaced collider. Native
// point traces intersect a stored plane even when its merged boundary
// isn't coplanar. Jolt intersects the triangles of that same boundary.
static bool SJ_SourceVariation( const idClipModel& c, const trace_t& tr, const sjMapHit_t& hit, const idVec3& point, float dot )
{
	if( c.IsTraceModel() || dot < .996194698f ) return false; // Jolt's five-degree smooth edge limit
	const cmHandle_t model = c.Handle();
	idFixedWinding a, b;
	if( !collisionModelManager->GetModelPolygon( model, tr.c.modelFeature, a ) ) return false;
	const float residual = point * tr.c.normal - tr.c.dist;
	if( unsigned( tr.c.modelFeature ) == hit.polygonID )
	{
		// Bound displacement by this polygon's actual vertex residuals.
		float lo = FLT_MAX, hi = -FLT_MAX;
		for( int i = 0; i < a.GetNumPoints(); ++i )
		{
			const idVec3 p = c.GetOrigin() + a[i].ToVec3() * c.GetAxis();
			const float h = tr.c.normal * p - tr.c.dist;
			lo = Min( lo, h );
			hi = Max( hi, h );
		}
		return hi - lo > .125f && residual >= lo && residual <= hi;
	}
	if( idMath::Fabs( residual ) > .125f || !collisionModelManager->GetModelPolygon( model, hit.polygonID, b ) ) return false;
	const idVec3 local = ( point - c.GetOrigin() ) * c.GetAxis().Transpose();
	for( int i = 0; i < a.GetNumPoints(); ++i )
	{
		const idVec3& p = a[i].ToVec3();
		const idVec3& q = a[( i + 1 ) % a.GetNumPoints()].ToVec3();
		for( int j = 0; j < b.GetNumPoints(); ++j )
		{
			const idVec3& u = b[j].ToVec3();
			const idVec3& v = b[( j + 1 ) % b.GetNumPoints()].ToVec3();
			if( !( ( p == u && q == v ) || ( p == v && q == u ) ) ) continue;
			const idVec3 d = q - p;
			if( d.LengthSqr() == 0 ) continue;
			const float t = idMath::ClampFloat( 0, 1, ( local - p ) * d / d.LengthSqr() );
			if( ( local - p - t * d ).LengthSqr() <= .1f * .1f ) return true;
		}
	}
	return false;
}

// Compare actual placements against CM on the game thread. Rays are
// object-local and slightly off center to avoid symmetric edge ties.
void idSJClipRegistry::Test()
{
	int tested = 0, modelsHit = 0, rays = 0, mismatch = 0, variations = 0, grazing = 0;
	sjColliderStats_t stats = {};
	const bool loaded = generation && SJ_ColliderStats( stats );
	for( int i = 0; loaded && i < records.Num(); ++i )
	{
		const record_t& r = records[i];
		if( ( !r.clip && !r.isCompound ) || r.dirty || !r.shape.index ) continue;
		sjColliderEdit_t e;
		Emit( i, e );
		if( !e.shape.index || ( r.isCompound && ( !e.contents || ( e.compoundMaskLo | e.compoundMaskHi ) == 0ull ) ) ) continue;
		++tested;
		if( r.isCompound )
		{
			idFuncDestruct* dest = static_cast<idFuncDestruct*>( r.entity );
			const idPhysics* phys = dest->GetPhysics();
			const idBounds& b = phys->GetBounds();
			const idVec3 orig = phys->GetOrigin();
			const idMat3 ax = phys->GetAxis();
			const idVec3 center = b.GetCenter();
			const idVec3 extent = b[1] - center;
			const sjColliderQuery_t query = { unsigned( mask ), 0, 0, 0, r.serial };
			bool any = false;
			for( int k = 0; k < 6; ++k )
			{
				const int axis = k % 3;
				idVec3 point = center;
				point[( axis + 1 ) % 3] += .03125f * extent[( axis + 1 ) % 3];
				point[( axis + 2 ) % 3] += .046875f * extent[( axis + 2 ) % 3];
				point = orig + point * ax;
				const idVec3 delta = ax[axis] * ( extent[axis] + 8 ) * ( k < 3 ? 1 : -1 );
				const idVec3 start = point + delta, end = point - delta;
				trace_t bestTr = {};
				dest->TraceAttachedPieces( bestTr, start, end, mask );
				sjColliderHit_t hit = {};
				const bool found = SJ_ColliderRay( start.ToFloatPtr(), end.ToFloatPtr(), query, hit );
				const bool native = bestTr.fraction < 1.0f;
				if( !native && !found ) continue;
				++rays;
				any = true;
				const idVec3 normal( hit.hit.normal[0], hit.hit.normal[1], hit.hit.normal[2] );
				const idVec3 hp( hit.hit.point[0], hit.hit.point[1], hit.hit.point[2] );
				const bool identity = found && hit.serial == r.serial && hit.slot == unsigned( i ) &&
					hit.spawn == e.spawn && hit.map == generation;
				if( native && identity && normal * bestTr.c.normal >= .999f && idMath::Fabs( hp * bestTr.c.normal - bestTr.c.dist ) <= .125f ) continue;
				if( !native || !identity )
				{
					if( mismatch < 8 ) common->Printf( "sunkJolt mismatch compound %s ray %d CM %d SJ %d\n", dest->name.c_str(), k, native, found );
					++mismatch;
				}
			}
			if( any ) ++modelsHit;
			continue;
		}
		const idClipModel& c = *r.clip;
		const idBounds& b = c.GetBounds();
		const idVec3 center = b.GetCenter();
		const idVec3 extent = b[1] - center;
		const sjColliderQuery_t query = { unsigned( mask ), 0, 0, 0, r.serial };
		const bool isHollowContainer = ( r.entity != NULL && r.entity->IsType( idFluidContainer::Type ) &&
			static_cast<const idFluidContainer*>( r.entity )->UsesHollowCompound() );
		bool any = false, transverse = false;
		const int before = grazing;
		for( int k = 0; k < 6; ++k )
		{
			const int axis = k % 3;
			idVec3 point = center;
			point[( axis + 1 ) % 3] += .03125f * extent[( axis + 1 ) % 3];
			point[( axis + 2 ) % 3] += .046875f * extent[( axis + 2 ) % 3];
			point = c.origin + point * c.axis;
			const idVec3 delta = c.axis[axis] * ( extent[axis] + 8 ) * ( k < 3 ? 1 : -1 );
			const idVec3 start = point + delta, end = point - delta;
			trace_t tr = {};
			if( isHollowContainer )
			{
				static_cast<const idFluidContainer*>( r.entity )->TraceCompoundParts( tr, start, end, mask );
			}
			else
			{
				collisionModelManager->Translation( &tr, start, end, NULL, mat3_identity, mask, c.Handle(), c.origin, c.axis );
			}
			sjColliderHit_t hit = {};
			const bool found = SJ_ColliderRay( start.ToFloatPtr(), end.ToFloatPtr(), query, hit );
			const bool native = tr.fraction < 1.0f;
			if( !native && !found ) continue;
			++rays;
			const idVec3 normal( hit.hit.normal[0], hit.hit.normal[1], hit.hit.normal[2] );
			const idVec3 p( hit.hit.point[0], hit.hit.point[1], hit.hit.point[2] );
			const bool identity = found && hit.serial == r.serial && hit.slot == unsigned( i ) &&
				hit.spawn == e.spawn && hit.map == generation && ( isHollowContainer || hit.clipId == e.clipId );
			// A ray travelling less than one native clip epsilon along
			// the normal cannot distinguish a miss from a coplanar hit.
			// Report those separately and require a transverse hit too.
			if( !isHollowContainer && native != found && ( !found || identity ) && !c.IsTraceModel() &&
				idMath::Fabs( ( end - start ) * ( native ? tr.c.normal : normal ) ) < CM_CLIP_EPSILON )
			{
				++grazing;
				continue;
			}
			any = true;
			if( native && identity && idMath::Fabs( ( end - start ) * normal ) >= CM_CLIP_EPSILON &&
				idMath::Fabs( ( end - start ) * tr.c.normal ) >= CM_CLIP_EPSILON ) transverse = true;
			if( native && identity && normal * tr.c.normal >= .999f && idMath::Fabs( p * tr.c.normal - tr.c.dist ) <= .125f ) continue;
			if( !isHollowContainer && native && identity && SJ_SourceVariation( c, tr, hit.hit, p, normal * tr.c.normal ) )
			{
				++variations;
				continue;
			}
			{
				if( mismatch < 8 ) common->Printf( "sunkJolt mismatch %s[%d] ray %d CM %d SJ %d\n", r.entity->name.c_str(), c.id, k, native, found );
				++mismatch;
			}
		}
		if( any ) ++modelsHit;
		if( grazing != before && !transverse ) ++mismatch;
	}
	const bool ok = loaded && !dirty.Num() && !failures && !mismatch && rays && unsigned( tested ) == stats.fixed + stats.movers + stats.proxies + stats.rigids;
	common->Printf( "sunkJolt collider test %s, world %u, %d placements, %d hit, %d rays, %d source variations, %d grazing, %d mismatches\n",
		ok ? "PASS" : "FAIL", generation, tested, modelsHit, rays, variations, grazing, mismatch );
	if( !ok )
	{
		common->Printf( "sunkJolt collider test diag: loaded=%d dirty=%d failures=%u mismatch=%d rays=%d tested=%d jolt=%u (fixed=%u movers=%u proxies=%u rigids=%u)\n",
			loaded ? 1 : 0, dirty.Num(), failures, mismatch, rays, tested,
			stats.fixed + stats.movers + stats.proxies + stats.rigids,
			stats.fixed, stats.movers, stats.proxies, stats.rigids );
	}
}

static void SJ_ColliderTest_f( const idCmdArgs& args ) { sjClips.Test(); }

#ifdef SJ_HOST_TESTS
#include "tests/SJ_RigidHostTest.inl"
#endif

void SJ_RegisterClipCommands()
{
#ifdef SJ_HOST_TESTS
	cmdSystem->AddCommand( "sj_rigidTest", SJ_RigidTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "exercise the physics API on a disposable moveable" );
#endif
	cmdSystem->AddCommand( "sj_colliderTest", SJ_ColliderTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "compare entity collider rays with native clip models" );
}
