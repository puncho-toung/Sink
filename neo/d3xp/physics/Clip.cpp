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

#include "precompiled.h"
#pragma hdrstop


#include "../Game_local.h"

static idCVar g_clipSectorAuto( "g_clipSectorAuto", "0", CVAR_GAME | CVAR_BOOL, "scale clip sector depth by map extent at load; off until stock-map census passes" );
static idCVar g_clipSectorPack( "g_clipSectorPack", "1", CVAR_GAME | CVAR_INTEGER, "1 = gather clip models from contiguous per-sector packed arrays, 0 = legacy linked-list walk", 0, 1 );
#if !defined( ID_RETAIL )
static idCVar g_clipSectorVerify( "g_clipSectorVerify", "0", CVAR_GAME | CVAR_BOOL, "run both packed and legacy sector walks on every gather and count differences for clipCensus" );
#endif

// CQ2: contiguous hot/cold leaf storage so misses never dereference idClipModel or clipLink_t.
// Kept pure POD so rebuild copies stay warning-free on every compiler.
typedef struct clipPackHot_s
{
	float					minX;
	float					minY;
	float					minZ;
	float					maxX;
	float					maxY;
	float					maxZ;
	int						activeContents;	// enabled ? contents : 0; 0 for disabled models and tombstones
	int						live;			// 1 while occupied, 0 for tombstone (read only by CENSUS and rebuild)
} clipPackHot_t;
compile_time_assert( sizeof( clipPackHot_t ) == 32 );

typedef struct clipPackCold_s
{
	idClipModel* 			clipModel;
	struct clipLink_s* 		link;
} clipPackCold_t;

// Stored immediately ahead of packHot in one Mem_Alloc block so clipSector_t stays 32 bytes
// and queries never touch this header.
typedef struct clipPackHeader_s
{
	int						live;			// live entries in the sector
	int						cap;			// allocated slots in packHot and packCold
	int						pad[2];
} clipPackHeader_t;
compile_time_assert( sizeof( clipPackHeader_t ) == 16 );

typedef struct clipSector_s
{
	int						axis;			// -1 = leaf node
	union
	{
		float				dist;			// internal node: split plane distance
		int					packUsed;		// leaf node: high-water slot count in leaf.packHot
	};
	union
	{
		struct clipSector_s* children[2];	// internal node
		struct
		{
			clipPackHot_t* 	packHot;		// leaf node: contiguous 32-byte hot entries (NULL if empty)
			clipPackCold_t* packCold;		// leaf node: parallel cold entries (clipModel, link)
		} leaf;
	};
	struct clipLink_s* 		clipLinks;		// leaf node: legacy doubly linked list
} clipSector_t;

typedef struct clipLink_s
{
	idClipModel* 			clipModel;
	struct clipSector_s* 	sector;
	struct clipLink_s* 		prevInSector;
	struct clipLink_s* 		nextInSector;
	struct clipLink_s* 		nextLink;
	int						packSlot;		// CQ2: index into sector->leaf.packHot / packCold (fits in 16B allocator padding)
} clipLink_t;

typedef struct trmCache_s
{
	idTraceModel			trm;
	int						refCount;
	float					volume;
	idVec3					centerOfMass;
	idMat3					inertiaTensor;
} trmCache_t;

idVec3 vec3_boxEpsilon( CM_BOX_EPSILON, CM_BOX_EPSILON, CM_BOX_EPSILON );

idBlockAlloc<clipLink_t, 1024>	clipLinkAllocator;

// CQ2: per-leaf packed array helpers. Appending on Link and iterating backwards on gather preserves
// the exact LIFO order of clipLinks without shifting on Link; tombstones keep Unlink O(1).
static const int CLIP_PACK_INITIAL_CAP = 4;

static ID_INLINE clipPackHeader_t* SectorPackHeader( clipSector_t* sector )
{
	assert( sector->axis == -1 && sector->leaf.packHot != NULL );
	return ( clipPackHeader_t* )( ( byte* )sector->leaf.packHot - sizeof( clipPackHeader_t ) );
}

static void RebuildSectorPack( clipSector_t* sector, int cap )	// copies live slots in order; in place when cap is unchanged
{
	assert( sector->axis == -1 && cap > 0 );
	clipPackHeader_t* const oldHdr = sector->leaf.packHot != NULL ? SectorPackHeader( sector ) : NULL;
	const int oldLive = oldHdr != NULL ? oldHdr->live : 0;
	const int used = sector->packUsed;
	const bool inPlace = ( oldHdr != NULL && cap == oldHdr->cap );

	clipPackHot_t* newHot = sector->leaf.packHot;
	clipPackCold_t* newCold = sector->leaf.packCold;

	if( !inPlace )
	{
		assert( cap >= oldLive );
		const size_t headerBytes = sizeof( clipPackHeader_t );
		const size_t hotBytes = ( size_t )cap * sizeof( clipPackHot_t );
		const size_t coldBytes = ( size_t )cap * sizeof( clipPackCold_t );
		byte* const mem = ( byte* )Mem_Alloc( headerBytes + hotBytes + coldBytes, TAG_PHYSICS_CLIP );
		clipPackHeader_t* const newHdr = ( clipPackHeader_t* )mem;
		newHot = ( clipPackHot_t* )( mem + headerBytes );
		newCold = ( clipPackCold_t* )( mem + headerBytes + hotBytes );
		newHdr->live = oldLive;
		newHdr->cap = cap;
		newHdr->pad[0] = 0;
		newHdr->pad[1] = 0;
	}

	int dst = 0;
	if( oldHdr != NULL )
	{
		const clipPackHot_t* const oldHot = sector->leaf.packHot;
		const clipPackCold_t* const oldCold = sector->leaf.packCold;
		for( int src = 0; src < used; src++ )
		{
			if( oldHot[src].live != 0 )
			{
				if( !inPlace || dst != src )
				{
					newHot[dst] = oldHot[src];
					newCold[dst] = oldCold[src];
					newCold[dst].link->packSlot = dst;
				}
				dst++;
			}
		}
		if( !inPlace )
		{
			Mem_Free( oldHdr );
		}
	}

	assert( dst == oldLive );
	sector->leaf.packHot = newHot;
	sector->leaf.packCold = newCold;
	sector->packUsed = dst;
}

static void RemoveSectorPackSlot( clipSector_t* sector, const clipLink_t* link )
{
#if defined( _DEBUG )
	assert( gameLocal.clip.GetSectorGatherDepth() == 0 );
#endif
	clipPackHeader_t* const hdr = SectorPackHeader( sector );
	const int slot = link->packSlot;
	assert( slot >= 0 && slot < sector->packUsed );
	assert( sector->leaf.packHot[slot].live != 0 );
	assert( sector->leaf.packCold[slot].link == link );

	sector->leaf.packHot[slot].activeContents = 0;
	sector->leaf.packHot[slot].live = 0;
#ifdef _DEBUG
	sector->leaf.packCold[slot].clipModel = NULL;
	sector->leaf.packCold[slot].link = NULL;
#endif
	hdr->live--;

	if( sector->packUsed >= 32 && hdr->live * 2 < sector->packUsed )
	{
		RebuildSectorPack( sector, hdr->cap );
	}
}

static void FreeSectorPacks( clipSector_t* sectors, int count )
{
	if( sectors == NULL )
	{
		return;
	}
	for( int i = 0; i < count; i++ )
	{
		if( sectors[i].axis == -1 && sectors[i].leaf.packHot != NULL )
		{
			Mem_Free( SectorPackHeader( &sectors[i] ) );
			sectors[i].leaf.packHot = NULL;
			sectors[i].leaf.packCold = NULL;
			sectors[i].packUsed = 0;
		}
	}
}


/*
===============================================================

	idClipModel trace model cache

===============================================================
*/

static idList<trmCache_s*>		traceModelCache;
static idList<trmCache_s*>		traceModelCache_Unsaved;
static idHashIndex				traceModelHash;
static idHashIndex				traceModelHash_Unsaved;
const static int				TRACE_MODEL_SAVED = BIT( 16 );

// SRS - statically define the default trace model used for the default clip model
const static idTraceModel		defaultTraceModel = idBounds( idVec3( 0, 0, 0 ) ).Expand( 8 );

/*
===============
idClipModel::ClearTraceModelCache
===============
*/
void idClipModel::ClearTraceModelCache()
{
	traceModelCache.DeleteContents( true );
	traceModelCache_Unsaved.DeleteContents( true );
	traceModelHash.Free();
	traceModelHash_Unsaved.Free();
}

/*
===============
idClipModel::TraceModelCacheSize
===============
*/
int idClipModel::TraceModelCacheSize()
{
	return traceModelCache.Num() * sizeof( idTraceModel );
}

/*
===============
idClipModel::AllocTraceModel
===============
*/
int idClipModel::AllocTraceModel( const idTraceModel& trm, bool persistantThroughSaves )
{
	int i, hashKey, traceModelIndex;
	trmCache_t* entry;

	hashKey = GetTraceModelHashKey( trm );

	if( persistantThroughSaves )
	{
		// Look Inside the saved list.
		for( i = traceModelHash.First( hashKey ); i >= 0; i = traceModelHash.Next( i ) )
		{
			if( traceModelCache[i]->trm == trm )
			{
				traceModelCache[i]->refCount++;
				int flagged_index = i | TRACE_MODEL_SAVED;
				return flagged_index;
			}
		}
	}
	else
	{

		// Look inside the unsaved list.
		for( i = traceModelHash_Unsaved.First( hashKey ); i >= 0; i = traceModelHash_Unsaved.Next( i ) )
		{
			if( traceModelCache_Unsaved[i]->trm == trm )
			{
				traceModelCache_Unsaved[i]->refCount++;
				return i;
			}
		}
	}


	entry = new( TAG_PHYSICS_CLIP ) trmCache_t;
	entry->trm = trm;
	entry->trm.GetMassProperties( 1.0f, entry->volume, entry->centerOfMass, entry->inertiaTensor );
	entry->refCount = 1;

	if( persistantThroughSaves )
	{
		traceModelIndex = traceModelCache.Append( entry );
		traceModelHash.Add( hashKey, traceModelIndex );

		// Set the saved bit.
		traceModelIndex |= TRACE_MODEL_SAVED;

	}
	else
	{
		traceModelIndex = traceModelCache_Unsaved.Append( entry );
		traceModelHash_Unsaved.Add( hashKey, traceModelIndex );

		// remove the saved bit
		traceModelIndex &= ~TRACE_MODEL_SAVED;

	}

	return traceModelIndex;
}

/*
===============
idClipModel::FreeTraceModel
===============
*/
void idClipModel::FreeTraceModel( int traceModelIndex )
{

	int realTraceModelIndex = traceModelIndex & ~TRACE_MODEL_SAVED;

	// Check which cache we are using.
	if( traceModelIndex & TRACE_MODEL_SAVED )
	{

		if( realTraceModelIndex < 0 || realTraceModelIndex >= traceModelCache.Num() || traceModelCache[realTraceModelIndex]->refCount <= 0 )
		{
			gameLocal.Warning( "idClipModel::FreeTraceModel: tried to free uncached trace model" );
			return;
		}
		traceModelCache[realTraceModelIndex]->refCount--;

	}
	else
	{

		if( realTraceModelIndex < 0 || realTraceModelIndex >= traceModelCache_Unsaved.Num() || traceModelCache_Unsaved[realTraceModelIndex]->refCount <= 0 )
		{
			gameLocal.Warning( "idClipModel::FreeTraceModel: tried to free uncached trace model" );
			return;
		}
		traceModelCache_Unsaved[realTraceModelIndex]->refCount--;

	}
}

/*
===============
idClipModel::GetCachedTraceModel
===============
*/
idTraceModel* idClipModel::GetCachedTraceModel( int traceModelIndex )
{
	int realTraceModelIndex = traceModelIndex & ~TRACE_MODEL_SAVED;

	if( traceModelIndex & TRACE_MODEL_SAVED )
	{
		return &traceModelCache[realTraceModelIndex]->trm;
	}
	else
	{
		return &traceModelCache_Unsaved[realTraceModelIndex]->trm;
	}
}

/*
===============
idClipModel::GetCachedTraceModel
===============
*/
trmCache_t* idClipModel::GetTraceModelEntry( int traceModelIndex )
{

	int realTraceModelIndex = traceModelIndex & ~TRACE_MODEL_SAVED;

	if( traceModelIndex & TRACE_MODEL_SAVED )
	{
		return traceModelCache[realTraceModelIndex];
	}
	else
	{
		return traceModelCache_Unsaved[realTraceModelIndex];
	}
}

/*
===============
idClipModel::GetTraceModelHashKey
===============
*/
int idClipModel::GetTraceModelHashKey( const idTraceModel& trm )
{
	const idVec3& v = trm.bounds[0];
	return ( trm.type << 8 ) ^ ( trm.numVerts << 4 ) ^ ( trm.numEdges << 2 ) ^ ( trm.numPolys << 0 ) ^ idMath::FloatHash( v.ToFloatPtr(), v.GetDimension() );
}

/*
===============
idClipModel::SaveTraceModels
===============
*/
void idClipModel::SaveTraceModels( idSaveGame* savefile )
{
	int i;

	savefile->WriteInt( traceModelCache.Num() );
	for( i = 0; i < traceModelCache.Num(); i++ )
	{
		trmCache_t* entry = traceModelCache[i];

		savefile->WriteTraceModel( entry->trm );
		savefile->WriteFloat( entry->volume );
		savefile->WriteVec3( entry->centerOfMass );
		savefile->WriteMat3( entry->inertiaTensor );
	}
}

/*
===============
idClipModel::RestoreTraceModels
===============
*/
void idClipModel::RestoreTraceModels( idRestoreGame* savefile )
{
	int i, num;

	ClearTraceModelCache();

	savefile->ReadInt( num );
	traceModelCache.SetNum( num );

	for( i = 0; i < num; i++ )
	{
		trmCache_t* entry = new( TAG_PHYSICS_CLIP ) trmCache_t;

		savefile->ReadTraceModel( entry->trm );

		savefile->ReadFloat( entry->volume );
		savefile->ReadVec3( entry->centerOfMass );
		savefile->ReadMat3( entry->inertiaTensor );
		entry->refCount = 0;

		traceModelCache[i] = entry;
		traceModelHash.Add( GetTraceModelHashKey( entry->trm ), i );
	}

	// SRS - find or allocate default trace model here since it's not referenced by objects
	gameLocal.clip.DefaultClipModel()->traceModelIndex = AllocTraceModel( defaultTraceModel );
}


/*
===============================================================

	idClipModel

===============================================================
*/

/*
================
idClipModel::LoadModel
================
*/
bool idClipModel::LoadModel( const char* name )
{
	renderModelHandle = -1;
	if( traceModelIndex != -1 )
	{
		FreeTraceModel( traceModelIndex );
		traceModelIndex = -1;
	}
	//puncho start - R1.3: retain load status separately so the world's handle 0 is usable
	collisionModelHandle = 0;
	collisionModelLoaded = collisionModelManager->LoadModel( name, false, collisionModelHandle );
	if( collisionModelLoaded )
	{
		collisionModelManager->GetModelBounds( collisionModelHandle, bounds );
		collisionModelManager->GetModelContents( collisionModelHandle, contents );
		if( clipLinks != NULL && enabled )
		{
			SyncPackContents();
		}
		return true;
	}
	else
	{
		bounds.Zero();
		return false;
	}
	//puncho end
}

/*
================
idClipModel::LoadModel
================
*/
void idClipModel::LoadModel( const idTraceModel& trm, bool persistantThroughSave )
{
	collisionModelHandle = 0;
	collisionModelLoaded = false;	//puncho - R1.3: a trace model does not name a loaded collision model
	renderModelHandle = -1;
	if( traceModelIndex != -1 )
	{
		FreeTraceModel( traceModelIndex );
	}
	traceModelIndex = AllocTraceModel( trm, persistantThroughSave );
	bounds = trm.bounds;
}

/*
================
idClipModel::LoadModel
================
*/
void idClipModel::LoadModel( const int renderModelHandle )
{
	collisionModelHandle = 0;
	collisionModelLoaded = false;	//puncho - R1.3: a render model does not name a loaded collision model
	this->renderModelHandle = renderModelHandle;
	if( renderModelHandle != -1 )
	{
		const renderEntity_t* renderEntity = gameRenderWorld->GetRenderEntity( renderModelHandle );
		if( renderEntity )
		{
			bounds = renderEntity->bounds;
		}
	}
	if( traceModelIndex != -1 )
	{
		FreeTraceModel( traceModelIndex );
		traceModelIndex = -1;
	}
}

/*
================
idClipModel::Init
================
*/
void idClipModel::Init()
{
	enabled = true;
	group = 0;	//puncho - ai-avoidance (WP-A3)
	entity = NULL;
	id = 0;
	owner = NULL;
	origin.Zero();
	axis.Identity();
	bounds.Zero();
	absBounds.Zero();
	material = NULL;
	contents = CONTENTS_BODY;
	collisionModelHandle = 0;
	collisionModelLoaded = false;	//puncho - R1.3: handle 0 alone does not mean the world was loaded
	renderModelHandle = -1;
	traceModelIndex = -1;
	clipLinks = NULL;
	touchCount = 0;
}

/*
================
idClipModel::idClipModel
================
*/
idClipModel::idClipModel()
{
	Init();
}

/*
================
idClipModel::idClipModel
================
*/
idClipModel::idClipModel( const char* name )
{
	Init();
	LoadModel( name );
}

/*
================
idClipModel::idClipModel
================
*/
idClipModel::idClipModel( const idTraceModel& trm )
{
	Init();
	LoadModel( trm, true );
}

/*
================
idClipModel::idClipModel
================
*/
idClipModel::idClipModel( const idTraceModel& trm, bool persistantThroughSave )
{
	Init();
	LoadModel( trm, persistantThroughSave );
}

/*
================
idClipModel::idClipModel
================
*/
idClipModel::idClipModel( const int renderModelHandle )
{
	Init();
	contents = CONTENTS_RENDERMODEL;
	LoadModel( renderModelHandle );
}

/*
================
idClipModel::idClipModel
================
*/
idClipModel::idClipModel( const idClipModel* model )
{
	enabled = model->enabled;
	group = model->group;	//puncho - ai-avoidance (WP-A3)
	entity = model->entity;
	id = model->id;
	owner = model->owner;
	origin = model->origin;
	axis = model->axis;
	bounds = model->bounds;
	absBounds = model->absBounds;
	material = model->material;
	contents = model->contents;
	collisionModelHandle = model->collisionModelHandle;
	collisionModelLoaded = model->collisionModelLoaded;	//puncho - R1.3: preserve static load status; the trace LoadModel below clears it
	traceModelIndex = -1;
	if( model->traceModelIndex != -1 )
	{
		LoadModel( *GetCachedTraceModel( model->traceModelIndex ) );
	}
	renderModelHandle = model->renderModelHandle;
	clipLinks = NULL;
	touchCount = 0;
}

/*
================
idClipModel::~idClipModel
================
*/
idClipModel::~idClipModel()
{
	// make sure the clip model is no longer linked
	Unlink();
	if( traceModelIndex != -1 )
	{
		FreeTraceModel( traceModelIndex );
	}
}

/*
================
idClipModel::Save
================
*/
void idClipModel::Save( idSaveGame* savefile ) const
{
	savefile->WriteBool( enabled );
	savefile->WriteObject( entity );
	savefile->WriteInt( id );
	savefile->WriteObject( owner );
	savefile->WriteVec3( origin );
	savefile->WriteMat3( axis );
	savefile->WriteBounds( bounds );
	savefile->WriteBounds( absBounds );
	savefile->WriteMaterial( material );
	savefile->WriteInt( contents );
	if( collisionModelHandle >= 0 )
	{
		savefile->WriteString( collisionModelManager->GetModelName( collisionModelHandle ) );
	}
	else
	{
		savefile->WriteString( "" );
	}
	savefile->WriteInt( traceModelIndex );
	savefile->WriteRenderHandle( renderModelHandle, "idClipModel::renderModelHandle" );	//puncho - saves (P1-m10b)
	savefile->WriteBool( clipLinks != NULL );
	savefile->WriteInt( touchCount );
}

/*
================
idClipModel::Restore
================
*/
void idClipModel::Restore( idRestoreGame* savefile )
{
	idStr collisionModelName;
	bool linked;

	savefile->ReadBool( enabled );
	savefile->ReadObject( reinterpret_cast<idClass*&>( entity ) );
	savefile->ReadInt( id );
	savefile->ReadObject( reinterpret_cast<idClass*&>( owner ) );
	savefile->ReadVec3( origin );
	savefile->ReadMat3( axis );
	savefile->ReadBounds( bounds );
	savefile->ReadBounds( absBounds );
	savefile->ReadMaterial( material );
	savefile->ReadInt( contents );
	savefile->ReadString( collisionModelName );
	//puncho start - R1.3: resolve the saved name without treating the world's handle 0 as failure
	bool named = false;
	if( collisionModelName.Length() )
	{
		collisionModelHandle = 0;
		named = collisionModelManager->LoadModel( collisionModelName, false, collisionModelHandle );
	}
	else
	{
		collisionModelHandle = -1;
	}
	//puncho end
	savefile->ReadInt( traceModelIndex );
	if( traceModelIndex >= 0 )
	{
		int realIndex = traceModelIndex & ~TRACE_MODEL_SAVED;
		traceModelCache[realIndex]->refCount++;
	}
	savefile->ReadRenderHandle( renderModelHandle, "idClipModel::renderModelHandle" );	//puncho - saves (P1-m10b)
	//puncho start - R1.3: saved names must not turn trace or render clip models into static ones
	// Save writes the world's name beside a trace or render model's handle 0.
	// A static model that no longer loads refuses before any link; no byte of the save stream changes.
	// gameLocal.Error, not savefile->Error: idRestoreGame::Error deletes its restore list, which double-deletes
	// objects an entity owns (the player's weapon); MapShutdown deletes through the live entity table instead.
	collisionModelLoaded = named && traceModelIndex == -1 && renderModelHandle == -1;
	if( !named && collisionModelName.Length() && traceModelIndex == -1 && renderModelHandle == -1 )
	{
		gameLocal.Error( "idClipModel::Restore: collision model '%s' not loaded", collisionModelName.c_str() );
	}
	//puncho end
	savefile->ReadBool( linked );
	int savedTouchCount;
	savefile->ReadInt( savedTouchCount );

	// the render model will be set when the clip model is linked
	renderModelHandle = -1;
	clipLinks = NULL;
	touchCount = 0;

	if( linked )
	{
		Link( gameLocal.clip, entity, id, origin, axis, renderModelHandle );
	}
}

/*
================
idClipModel::SetPosition
================
*/
void idClipModel::SetPosition( const idVec3& newOrigin, const idMat3& newAxis )
{
	if( clipLinks )
	{
		Unlink();	// unlink from old position
	}
	origin = newOrigin;
	axis = newAxis;
}

/*
================
idClipModel::Handle
================
*/
cmHandle_t idClipModel::Handle() const
{
	assert( renderModelHandle == -1 );
	if( collisionModelLoaded )	//puncho - R1.3: a loaded model includes the world's handle 0
	{
		return collisionModelHandle;
	}
	else if( traceModelIndex != -1 )
	{
		return collisionModelManager->SetupTrmModel( *GetCachedTraceModel( traceModelIndex ), material );
	}
	else
	{
		// this happens in multiplayer on the combat models
		gameLocal.Warning( "idClipModel::Handle: clip model %d on '%s' (%x) is not a collision or trace model", id, entity->name.c_str(), entity->entityNumber );
		return 0;
	}
}

/*
================
idClipModel::GetMassProperties
================
*/
void idClipModel::GetMassProperties( const float density, float& mass, idVec3& centerOfMass, idMat3& inertiaTensor ) const
{
	if( traceModelIndex == -1 )
	{
		gameLocal.Error( "idClipModel::GetMassProperties: clip model %d on '%s' is not a trace model\n", id, entity->name.c_str() );
	}

	trmCache_t* entry = GetTraceModelEntry( traceModelIndex ); //traceModelCache[traceModelIndex];
	mass = entry->volume * density;
	centerOfMass = entry->centerOfMass;
	inertiaTensor = density * entry->inertiaTensor;
}

/*
===============
idClipModel::SyncPackContents
===============
*/
void idClipModel::SyncPackContents()
{
	const int activeContents = enabled ? contents : 0;
	for( clipLink_t* link = clipLinks; link != NULL; link = link->nextLink )
	{
		clipSector_t* const sector = link->sector;
		const int slot = link->packSlot;
		assert( sector->axis == -1 && sector->leaf.packHot != NULL );
		assert( slot >= 0 && slot < sector->packUsed );
		assert( sector->leaf.packHot[slot].live != 0 );
		assert( sector->leaf.packCold[slot].clipModel == this && sector->leaf.packCold[slot].link == link );
		sector->leaf.packHot[slot].activeContents = activeContents;
	}
}

/*
===============
idClipModel::Unlink
===============
*/
void idClipModel::Unlink()
{
	touchCount = 0;
	clipLink_t* link;

	for( link = clipLinks; link; link = clipLinks )
	{
		clipLinks = link->nextLink;
		if( link->prevInSector )
		{
			link->prevInSector->nextInSector = link->nextInSector;
		}
		else
		{
			link->sector->clipLinks = link->nextInSector;
		}
		if( link->nextInSector )
		{
			link->nextInSector->prevInSector = link->prevInSector;
		}
		RemoveSectorPackSlot( link->sector, link );
		clipLinkAllocator.Free( link );
	}
}

/*
===============
idClipModel::Link_r
===============
*/
void idClipModel::Link_r( struct clipSector_s* node )
{
	clipLink_t* link;

	while( node->axis != -1 )
	{
		if( absBounds[0][node->axis] > node->dist )
		{
			node = node->children[0];
		}
		else if( absBounds[1][node->axis] < node->dist )
		{
			node = node->children[1];
		}
		else
		{
			Link_r( node->children[0] );
			node = node->children[1];
		}
	}

	link = clipLinkAllocator.Alloc();
	link->clipModel = this;
	link->sector = node;
	link->nextInSector = node->clipLinks;
	link->prevInSector = NULL;
	if( node->clipLinks )
	{
		node->clipLinks->prevInSector = link;
	}
	node->clipLinks = link;
	link->nextLink = clipLinks;
	clipLinks = link;

	// CQ2: append to leaf packed arrays so reverse walk matches clipLinks LIFO order
#if defined( _DEBUG )
	assert( gameLocal.clip.GetSectorGatherDepth() == 0 );
#endif
	clipPackHeader_t* hdr = node->leaf.packHot != NULL ? SectorPackHeader( node ) : NULL;
	if( hdr == NULL || node->packUsed == hdr->cap )
	{
		RebuildSectorPack( node, hdr == NULL ? CLIP_PACK_INITIAL_CAP : hdr->live * 4 > hdr->cap * 3 ? hdr->cap * 2 : hdr->cap );
		hdr = SectorPackHeader( node );
	}

	const int slot = node->packUsed;
	assert( slot < hdr->cap );
	clipPackHot_t& hot = node->leaf.packHot[slot];
	hot.minX = absBounds[0][0];
	hot.minY = absBounds[0][1];
	hot.minZ = absBounds[0][2];
	hot.maxX = absBounds[1][0];
	hot.maxY = absBounds[1][1];
	hot.maxZ = absBounds[1][2];
	hot.activeContents = enabled ? contents : 0;
	hot.live = 1;

	clipPackCold_t& cold = node->leaf.packCold[slot];
	cold.clipModel = this;
	cold.link = link;

	link->packSlot = slot;
	node->packUsed = slot + 1;
	hdr->live++;
}

/*
===============
idClipModel::Link
===============
*/
void idClipModel::Link( idClip& clp )
{

	assert( idClipModel::entity );
	if( !idClipModel::entity )
	{
		return;
	}

	if( clipLinks )
	{
		Unlink();	// unlink from old position
	}

	if( bounds.IsCleared() )
	{
		return;
	}

	// set the abs box
	if( axis.IsRotated() )
	{
		// expand for rotation
		absBounds.FromTransformedBounds( bounds, origin, axis );
	}
	else
	{
		// normal
		absBounds[0] = bounds[0] + origin;
		absBounds[1] = bounds[1] + origin;
	}

	// because movement is clipped an epsilon away from an actual edge,
	// we must fully check even when bounding boxes don't quite touch
	absBounds[0] -= vec3_boxEpsilon;
	absBounds[1] += vec3_boxEpsilon;

	Link_r( clp.clipSectors );
}

/*
===============
idClipModel::Link
===============
*/
void idClipModel::Link( idClip& clp, idEntity* ent, int newId, const idVec3& newOrigin, const idMat3& newAxis, int renderModelHandle )
{

	this->entity = ent;
	this->id = newId;
	this->origin = newOrigin;
	this->axis = newAxis;
	if( renderModelHandle != -1 )
	{
		this->renderModelHandle = renderModelHandle;
		const renderEntity_t* renderEntity = gameRenderWorld->GetRenderEntity( renderModelHandle );
		if( renderEntity )
		{
			this->bounds = renderEntity->bounds;
		}
	}
	this->Link( clp );
}

/*
============
idClipModel::CheckModel
============
*/
//puncho start - R1.3: callers need load success, which includes the world's handle 0
bool idClipModel::CheckModel( const char* name )
{
	cmHandle_t handle;
	return collisionModelManager->LoadModel( name, false, handle );
}
//puncho end


/*
===============================================================

	idClip

===============================================================
*/

/*
===============
idClip::idClip
===============
*/
idClip::idClip()
{
	memset( &mapStats, 0, sizeof( mapStats ) );
	queryDepth = 0;
	profileLevel = 0;	//puncho - WP-U0
#if defined( _DEBUG )
	sectorGatherDepth = 0;
#endif
	numClipSectors = 0;
	clipSectors = NULL;
	sectorDepth = 12;
	worldBounds.Zero();
	touchCount = 0;
#if !defined( ID_RETAIL )
	verifyBuffer = NULL;
	verifyBufferCap = 0;
#endif
	numRotations = numTranslations = numMotions = numRenderModelTraces = numContents = numContacts = 0;
	numGathers = numGatherCandidates = numTrmQueries = 0;	//puncho - ai-harness
}

/*
===============
idClip::CreateClipSectors_r

Builds a uniformly subdivided tree for the given world size
===============
*/
clipSector_t* idClip::CreateClipSectors_r( const int depth, const idBounds& bounds, idVec3& maxSector )
{
	int				i;
	clipSector_t*	anode;
	idVec3			size;
	idBounds		front, back;

	anode = &clipSectors[idClip::numClipSectors];
	idClip::numClipSectors++;

	if( depth == sectorDepth )
	{
		anode->axis = -1;
		anode->packUsed = 0;
		anode->leaf.packHot = NULL;
		anode->leaf.packCold = NULL;

		for( i = 0; i < 3; i++ )
		{
			if( bounds[1][i] - bounds[0][i] > maxSector[i] )
			{
				maxSector[i] = bounds[1][i] - bounds[0][i];
			}
		}
		return anode;
	}

	size = bounds[1] - bounds[0];
	if( size[0] >= size[1] && size[0] >= size[2] )
	{
		anode->axis = 0;
	}
	else if( size[1] >= size[0] && size[1] >= size[2] )
	{
		anode->axis = 1;
	}
	else
	{
		anode->axis = 2;
	}

	anode->dist = 0.5f * ( bounds[1][anode->axis] + bounds[0][anode->axis] );

	front = bounds;
	back = bounds;

	front[0][anode->axis] = back[1][anode->axis] = anode->dist;

	anode->children[0] = CreateClipSectors_r( depth + 1, front, maxSector );
	anode->children[1] = CreateClipSectors_r( depth + 1, back, maxSector );

	return anode;
}

/*
===============
idClip::Init
===============
*/
void idClip::Init()
{
	memset( &mapStats, 0, sizeof( mapStats ) );
	queryDepth = 0;
	profileLevel = 0;	//puncho - WP-U0
#if defined( _DEBUG )
	sectorGatherDepth = 0;
#endif
	cmHandle_t h;
	idVec3 size, maxSector = vec3_origin;


	numClipSectors = 0;
	touchCount = 0;

	// get world map bounds
	//puncho start - R1.3: refuse a missing world before using its bounds
	if( !collisionModelManager->LoadModel( "worldMap", false, h ) )
	{
		gameLocal.Error( "idClip::Init: collision model worldMap not loaded" );
	}
	//puncho end
	collisionModelManager->GetModelBounds( h, worldBounds );
	sectorDepth = 12;
	float extent = Max( worldBounds[1].x - worldBounds[0].x, worldBounds[1].y - worldBounds[0].y );
	if( g_clipSectorAuto.GetBool() )
	{
		while( extent > 16384.0f && sectorDepth < 16 )
		{
			extent *= 0.5f;
			sectorDepth += 2;
		}
	}
	const int sectorCount = ( 1 << ( sectorDepth + 1 ) ) - 1;
	clipSectors = new( TAG_PHYSICS_CLIP ) clipSector_t[sectorCount];
	memset( clipSectors, 0, sectorCount * sizeof( clipSector_t ) );
	gameLocal.Printf( "clip sector depth %d (%d sectors, %d KB)\n", sectorDepth, sectorCount, int( sectorCount * sizeof( clipSector_t ) / 1024 ) );


	// create world sectors
	CreateClipSectors_r( 0, worldBounds, maxSector );

	size = worldBounds[1] - worldBounds[0];
	gameLocal.Printf( "map bounds are (%1.1f, %1.1f, %1.1f)\n", size[0], size[1], size[2] );
	gameLocal.Printf( "max clip sector is (%1.1f, %1.1f, %1.1f)\n", maxSector[0], maxSector[1], maxSector[2] );

	// initialize a default clip model
	defaultClipModel.LoadModel( defaultTraceModel );

	// set counters to zero
	numRotations = numTranslations = numMotions = numRenderModelTraces = numContents = numContacts = 0;
	numGathers = numGatherCandidates = numTrmQueries = 0;	//puncho - ai-harness
	ResetCensus();	//puncho - WP-U0: no counts of the last map, whose tic numbers this one repeats
}

/*
===============
idClip::Shutdown
===============
*/
void idClip::Shutdown()
{
	if( clipSectors != NULL )
	{
		// a clip model still linked here would, when it is destroyed later, walk freed links and write into a freed pack.
		// None is today (MapClear comes first); one that is gets unlinked now and named, instead of a crash at map end
		int stillLinked = 0;
		for( int i = 0; i < numClipSectors; i++ )
		{
			while( clipSectors[i].axis == -1 && clipSectors[i].clipLinks != NULL )
			{
				idClipModel* model = clipSectors[i].clipLinks->clipModel;
				if( stillLinked++ == 0 )
				{
					// its entity may be gone already: not read
					gameLocal.Warning( "idClip::Shutdown: a clip model (id %d, contents %08x) is still linked; unlinked here", model->GetId(), model->GetContents() );
				}
				model->Unlink();
			}
		}
		FreeSectorPacks( clipSectors, numClipSectors );
		delete[] clipSectors;
		clipSectors = NULL;
	}
	numClipSectors = 0;

#if !defined( ID_RETAIL )
	if( verifyBuffer != NULL )
	{
		Mem_Free( verifyBuffer );
		verifyBuffer = NULL;
	}
	verifyBufferCap = 0;
#endif

	// free the trace model used for the temporaryClipModel
	if( temporaryClipModel.traceModelIndex != -1 )
	{
		idClipModel::FreeTraceModel( temporaryClipModel.traceModelIndex );
		temporaryClipModel.traceModelIndex = -1;
	}

	// free the trace model used for the defaultClipModel
	if( defaultClipModel.traceModelIndex != -1 )
	{
		idClipModel::FreeTraceModel( defaultClipModel.traceModelIndex );
		defaultClipModel.traceModelIndex = -1;
	}

	clipLinkAllocator.Shutdown();
}

//puncho start - WP-U0
/*
===============================================================

	clipCensus

	What the queries of idClip cost and where they end, counted while g_clipProfile is above 0.

	One thread at a time writes it, the one inside idClip: the game thread in a tic, the main thread between tics
	(console commands, map loads). idGameThread's SignalWork and WaitForThread hand the memory from one to the other, and
	no job calls idClip. The clipCensus command reads it on the main thread between tics. So the counters are plain;
	touchCount and the collision manager's static trace work could not take a second thread either.

===============================================================
*/

// renderer/tr_trace.cpp: what R_LocalTrace did on this thread since the clear, with g_clipProfile on
extern void R_ClearLocalTraceCounts();
extern void R_GetLocalTraceCounts( int& surfaces, int& surfacesCulled, int& surfacesHit, uint64& verts, uint64& ticks );

typedef struct
{
	uint64					queries;
	uint64					nested;				// of these, made by another query
	uint64					ticks;				// the whole query, with the queries and model traces inside it
	uint64					ticksSelf;			// without them
	// the gathers made for this type
	uint64					gathers;
	uint64					nodes;				// tree nodes passed on the way down
	uint64					sectors;			// leaves reached
	uint64					links;				// clip models met in them
	uint64					repeats;			// of these, already in the list
	uint64					candidates;			// clip models handed back
	// where those went. The rest were filtered (pass entity, owner, group, contents) or came after a stop at fraction 0
	uint64					modelCalls;			// to the collision manager
	uint64					modelMisses;
	uint64					renderModels;		// to TraceRenderModel
	// the collision manager against the world, which no gather hands back
	uint64					worldCalls;
	uint64					worldMisses;
} clipCensusQuery_t;

typedef struct
{
	uint64					calls;
	uint64					misses;
	uint64					ticks;				// of ModelTrace, or of the collision manager at g_clipProfile 2
} clipCensusTarget_t;

static const int CLIP_CENSUS_BUCKETS	= 17;	// the deepest tree has 2^16 sectors
static const int CLIP_CENSUS_TICS		= 256;	// how far back clipCensus <tics> can look
static const int CLIP_CENSUS_DEPTH		= 8;	// Motion, Translation and a gather are three

// only uint64 members: PrintCensus subtracts an older copy as one array
typedef struct
{
	uint64					tics;				// that made a query
	uint64					queries;			// outermost
	uint64					ticks;				// of those: every ticksSelf and modelTraceTicks together
	clipCensusQuery_t		types[CLIPQ_NUM];
	clipCensusTarget_t		targets[2][CLIPT_NUM];	// a point's, a trace model's
	uint64					sectorBuckets[CLIP_CENSUS_BUCKETS];	// gathers that reached up to 2^n sectors

	uint64					renderOutside;		// render models whose bounds the trace missed, so no ModelTrace
	uint64					modelTraces;
	uint64					modelTraceHits;
	uint64					modelTraceTicks;
	uint64					surfaces;			// R_LocalTrace calls of those
	uint64					surfacesCulled;		// all points on one side, no triangle looked at
	uint64					surfacesHit;
	uint64					surfaceVerts;
	uint64					surfaceTicks;

	// one of four for every candidate a bounds test looks at. No cull is built yet, so nothing adds to them
	uint64					cullPassed;			// the bounds meet, the collision manager is asked
	uint64					cullActiveCulled;	// skipped
	uint64					cullDryCulled;		// would have been skipped, with the cull off
	uint64					cullViolation;		// would have been skipped, and was hit: has to stay 0

#if !defined( ID_RETAIL )
	// CQ2: g_clipSectorVerify counters; same ownership as clipCensus above (written by whichever thread runs idClip
	// during a tic or console command, read by clipCensus on the main thread between tics; uint64 for window subtraction)
	uint64					sectorVerifyChecks;
	uint64					sectorVerifyDiffs;
#endif
} clipCensus_t;

compile_time_assert( sizeof( clipCensus_t ) % sizeof( uint64 ) == 0 );

// an open query
typedef struct
{
	clipQuery_t				type;
	uint64					start;
	uint64					inside;				// ticks of the queries and model traces it made
	uint64					lap;				// end of the last thing timed in it
} clipCensusFrame_t;

static clipCensus_t			clipCensus;
static clipCensus_t			clipCensusTics[CLIP_CENSUS_TICS];	// clipCensus as each of the last tics found it
static int					clipCensusFrameNum = -1;			// gameLocal.framenum of the tic being counted
static clipCensusFrame_t	clipCensusFrames[CLIP_CENSUS_DEPTH];

static ID_INLINE uint64 ClipCensus_Ticks()
{
	return ( uint64 )Sys_GetClockTicks();
}

static void ClipCensus_Begin( const clipQuery_t type, const int depth )
{
	if( depth == 0 && gameLocal.framenum != clipCensusFrameNum )
	{
		clipCensusTics[clipCensus.tics % CLIP_CENSUS_TICS] = clipCensus;
		clipCensus.tics++;
		clipCensusFrameNum = gameLocal.framenum;
	}
	if( depth >= CLIP_CENSUS_DEPTH )
	{
		return;
	}
	clipCensusFrame_t& frame = clipCensusFrames[depth];
	frame.type = type;
	frame.inside = 0;
	frame.start = ClipCensus_Ticks();
	frame.lap = frame.start;
}

static void ClipCensus_End( const int depth )
{
	if( depth >= CLIP_CENSUS_DEPTH )
	{
		return;
	}
	const clipCensusFrame_t& frame = clipCensusFrames[depth];
	const uint64 now = ClipCensus_Ticks();
	const uint64 ticks = now - frame.start;

	clipCensusQuery_t& query = clipCensus.types[frame.type];
	query.queries++;
	query.ticks += ticks;
	query.ticksSelf += ticks - frame.inside;
	if( depth == 0 )
	{
		clipCensus.queries++;
		clipCensus.ticks += ticks;
	}
	else
	{
		query.nested++;
		clipCensusFrames[depth - 1].inside += ticks;
		clipCensusFrames[depth - 1].lap = now;
	}
}

/*
============
idClip::CensusModel

  One collision manager call the open query just made. At g_clipProfile 2 its time is the lap since the last thing timed
  in the query, so the few lines between two calls are in it.
============
*/
void idClip::CensusModel( clipTarget_t target, bool hasTrm, bool hit ) const
{
	if( queryDepth > CLIP_CENSUS_DEPTH )
	{
		return;
	}
	clipCensusFrame_t& frame = clipCensusFrames[queryDepth - 1];
	clipCensusQuery_t& query = clipCensus.types[frame.type];
	if( target == CLIPT_WORLD )
	{
		query.worldCalls++;
		query.worldMisses += hit ? 0 : 1;
	}
	else
	{
		query.modelCalls++;
		query.modelMisses += hit ? 0 : 1;
	}

	clipCensusTarget_t& count = clipCensus.targets[hasTrm ? 1 : 0][target];
	count.calls++;
	count.misses += hit ? 0 : 1;
	if( profileLevel > 1 )
	{
		const uint64 now = ClipCensus_Ticks();
		count.ticks += now - frame.lap;
		frame.lap = now;
	}
}

/*
============
idClip::CensusRenderModel

  One TraceRenderModel call of the open query; traceStart is 0 when the trace missed the bounds and ModelTrace was not
  called. ModelTrace is timed like a nested query: its ticks are its own, not the query's.
============
*/
void idClip::CensusRenderModel( uint64 traceStart, bool hasTrm, bool hit ) const
{
	if( queryDepth > CLIP_CENSUS_DEPTH )
	{
		return;
	}
	clipCensusFrame_t& frame = clipCensusFrames[queryDepth - 1];
	clipCensusTarget_t& count = clipCensus.targets[hasTrm ? 1 : 0][CLIPT_RENDER];
	clipCensus.types[frame.type].renderModels++;
	count.calls++;
	count.misses += hit ? 0 : 1;
	if( traceStart == 0 )
	{
		clipCensus.renderOutside++;
		if( profileLevel > 1 )
		{
			frame.lap = ClipCensus_Ticks();		// the bounds test is not the next model's time
		}
		return;
	}

	const uint64 now = ClipCensus_Ticks();
	const uint64 ticks = now - traceStart;
	int surfaces, surfacesCulled, surfacesHit;
	uint64 surfaceVerts, surfaceTicks;
	R_GetLocalTraceCounts( surfaces, surfacesCulled, surfacesHit, surfaceVerts, surfaceTicks );

	count.ticks += ticks;
	clipCensus.modelTraces++;
	clipCensus.modelTraceHits += hit ? 1 : 0;
	clipCensus.modelTraceTicks += ticks;
	clipCensus.surfaces += surfaces;
	clipCensus.surfacesCulled += surfacesCulled;
	clipCensus.surfacesHit += surfacesHit;
	clipCensus.surfaceVerts += surfaceVerts;
	clipCensus.surfaceTicks += surfaceTicks;
	frame.inside += ticks;
	frame.lap = now;
}

ID_INLINE void idClip::CountModel( const idClipModel* touch, const idTraceModel* trm, bool hit ) const
{
	if( profileLevel > 0 )
	{
		CensusModel( touch == NULL ? CLIPT_WORLD : ( touch->IsTraceModel() ? CLIPT_TRM : CLIPT_INLINE ), trm != NULL, hit );
	}
}

// the same for the queries against a given handle: 0 is the world, and the collision manager hands a trace model the slot
// after the last one a loaded model can have
ID_INLINE void idClip::CountHandle( cmHandle_t model, const idTraceModel* trm, bool hit ) const
{
	if( profileLevel > 0 )
	{
		CensusModel( model == 0 ? CLIPT_WORLD : ( model >= collisionModelManager->GetMaxModels() ? CLIPT_TRM : CLIPT_INLINE ), trm != NULL, hit );
	}
}
//puncho end

/*
====================
idClip::ClipModelsTouchingBounds_r
====================
*/
typedef struct listParms_s
{
	idBounds		bounds;
	int				contentMask;
	idClipModel**		list;
	int				count;
	int				maxCount;
	//puncho start - WP-U0: set and counted only by the CENSUS walk
	int				nodes;
	int				sectors;
	int				links;
	int				repeats;
	//puncho end
} listParms_t;

// not static: R_LocalTrace reads it too (renderer/tr_trace.cpp)
idCVar g_clipProfile( "g_clipProfile", "0", CVAR_GAME | CVAR_INTEGER, "1 = time the outermost clip queries for MAP statistics and count and time every query for clipCensus, 2 = also time each collision model call", 0, 2 );

//puncho - WP-U0: the CENSUS walk also counts what it visits; the other one compiles to the plain walk
template< bool CENSUS >
void idClip::ClipModelsTouchingBounds_r( const struct clipSector_s* node, listParms_t& parms ) const
{

	while( node->axis != -1 )
	{
		if( CENSUS )
		{
			parms.nodes++;
		}
		if( parms.bounds[0][node->axis] > node->dist )
		{
			node = node->children[0];
		}
		else if( parms.bounds[1][node->axis] < node->dist )
		{
			node = node->children[1];
		}
		else
		{
			ClipModelsTouchingBounds_r< CENSUS >( node->children[0], parms );
			node = node->children[1];
		}
	}

	if( CENSUS )
	{
		parms.sectors++;
	}

	for( clipLink_t* link = node->clipLinks; link; link = link->nextInSector )
	{
		idClipModel*	check = link->clipModel;

		if( CENSUS )
		{
			parms.links++;
		}

		// if the clip model is enabled
		if( !check->enabled )
		{
			continue;
		}

		// avoid duplicates in the list
		if( check->touchCount == touchCount )
		{
			if( CENSUS )
			{
				parms.repeats++;
			}
			continue;
		}

		// if the clip model does not have any contents we are looking for
		if( !( check->contents & parms.contentMask ) )
		{
			continue;
		}

		// if the bounds really do overlap
		if(	check->absBounds[0][0] > parms.bounds[1][0] ||
				check->absBounds[1][0] < parms.bounds[0][0] ||
				check->absBounds[0][1] > parms.bounds[1][1] ||
				check->absBounds[1][1] < parms.bounds[0][1] ||
				check->absBounds[0][2] > parms.bounds[1][2] ||
				check->absBounds[1][2] < parms.bounds[0][2] )
		{
			continue;
		}

		if( parms.count >= parms.maxCount )
		{
			mapStats.numCapHits++;
			gameLocal.Warning( "idClip::ClipModelsTouchingBounds_r: max count" );
			return;
		}

		check->touchCount = touchCount;
		parms.list[parms.count] = check;
		parms.count++;
	}
}

#if defined( _DEBUG )
struct clipSectorGatherGuard_t
{
	int& depth;
	explicit clipSectorGatherGuard_t( int& d ) : depth( d )
	{
		depth++;
	}
	~clipSectorGatherGuard_t()
	{
		depth--;
	}
};
#endif

/*
====================
idClip::ClipModelsTouchingBoundsPacked_r

  CQ2: same tree walk and exact leaf order as ClipModelsTouchingBounds_r, scanning contiguous
  32-byte hot entries backwards so misses never touch clipLink_t or idClipModel.
====================
*/
template< bool CENSUS >
void idClip::ClipModelsTouchingBoundsPacked_r( const struct clipSector_s* node, listParms_t& parms ) const
{
	while( node->axis != -1 )
	{
		if( CENSUS )
		{
			parms.nodes++;
		}
		if( parms.bounds[0][node->axis] > node->dist )
		{
			node = node->children[0];
		}
		else if( parms.bounds[1][node->axis] < node->dist )
		{
			node = node->children[1];
		}
		else
		{
			ClipModelsTouchingBoundsPacked_r< CENSUS >( node->children[0], parms );
			node = node->children[1];
		}
	}

	if( CENSUS )
	{
		parms.sectors++;
	}

	const int used = node->packUsed;
	if( used == 0 )
	{
		return;
	}

	const float qMinX = parms.bounds[0][0];
	const float qMinY = parms.bounds[0][1];
	const float qMinZ = parms.bounds[0][2];
	const float qMaxX = parms.bounds[1][0];
	const float qMaxY = parms.bounds[1][1];
	const float qMaxZ = parms.bounds[1][2];
	const int contentMask = parms.contentMask;

	const clipPackHot_t* const hot = node->leaf.packHot;
	const clipPackCold_t* const cold = node->leaf.packCold;

	for( int i = used - 1; i >= 0; i-- )
	{
		const clipPackHot_t& e = hot[i];

		if( CENSUS )
		{
			if( e.live == 0 )
			{
				continue;
			}
			parms.links++;
		}

		// most links in a ragdoll pile are disabled bodies: one load and one well predicted branch
		if( ( e.activeContents & contentMask ) == 0 )
		{
			continue;
		}

		// Branchless bounds test keeps the same IEEE-754 NaN semantics as the legacy || chain.
		const int miss = ( e.minX > qMaxX ) | ( e.maxX < qMinX ) |
						 ( e.minY > qMaxY ) | ( e.maxY < qMinY ) |
						 ( e.minZ > qMaxZ ) | ( e.maxZ < qMinZ );
		if( miss )
		{
			continue;
		}

		idClipModel* const check = cold[i].clipModel;

		// avoid duplicates in the list (touchCount stays on idClipModel; read only after bounds hit)
		if( check->touchCount == touchCount )
		{
			if( CENSUS )
			{
				parms.repeats++;
			}
			continue;
		}

		if( parms.count >= parms.maxCount )
		{
			mapStats.numCapHits++;
			gameLocal.Warning( "idClip::ClipModelsTouchingBounds_r: max count" );
			return;
		}

		check->touchCount = touchCount;
		parms.list[parms.count] = check;
		parms.count++;
	}
}

/*
================
idClip::AdvanceTouchCount
================
*/
void idClip::AdvanceTouchCount() const
{
	if( ++touchCount == 0 )
	{
		const uint64 start = Sys_Microseconds();
		int cleared = 0;
		for( int i = 0; i < numClipSectors; i++ )
		{
			for( clipLink_t* link = clipSectors[i].clipLinks; link; link = link->nextInSector )
			{
				if( link->clipModel->touchCount != 0 )
				{
					link->clipModel->touchCount = 0;
					cleared++;
				}
			}
		}
		touchCount = 1;
		gameLocal.Printf( "touchCount wrapped: %d clip models cleared in %d us\n", cleared, ( int )( Sys_Microseconds() - start ) );
	}
}

#if !defined( ID_RETAIL )
/*
================
idClip::VerifyGather

  CQ2: runs the inactive walk into a persistent heap buffer (never on the stack) and verifies
  exact count and element-by-element order against the active walk.
================
*/
void idClip::VerifyGather( const listParms_t& parms, bool usedPack ) const
{
	if( parms.maxCount > verifyBufferCap )
	{
		const int newCap = Max( MAX_GENTITIES, parms.maxCount );
		if( verifyBuffer != NULL )
		{
			Mem_Free( verifyBuffer );
		}
		verifyBuffer = ( idClipModel** )Mem_Alloc( ( size_t )newCap * sizeof( idClipModel* ), TAG_PHYSICS_CLIP );
		verifyBufferCap = newCap;
	}

	listParms_t otherParms;
	otherParms.bounds = parms.bounds;
	otherParms.contentMask = parms.contentMask;
	otherParms.list = verifyBuffer;
	otherParms.count = 0;
	otherParms.maxCount = parms.maxCount;
	otherParms.nodes = 0;
	otherParms.sectors = 0;
	otherParms.links = 0;
	otherParms.repeats = 0;

	AdvanceTouchCount();

	const unsigned int savedCapHits = mapStats.numCapHits;
	if( usedPack )
	{
		ClipModelsTouchingBounds_r< false >( clipSectors, otherParms );
	}
	else
	{
#if defined( _DEBUG )
		clipSectorGatherGuard_t gatherGuard( sectorGatherDepth );
#endif
		ClipModelsTouchingBoundsPacked_r< false >( clipSectors, otherParms );
	}
	mapStats.numCapHits = savedCapHits;

	clipCensus.sectorVerifyChecks++;

	bool match = ( otherParms.count == parms.count );
	if( match )
	{
		for( int i = 0; i < parms.count; i++ )
		{
			if( otherParms.list[i] != parms.list[i] )
			{
				match = false;
				break;
			}
		}
	}

	if( !match )
	{
		clipCensus.sectorVerifyDiffs++;
		if( clipCensus.sectorVerifyDiffs <= 5 )
		{
			gameLocal.Warning( "g_clipSectorVerify: mismatch (usedPack=%d, active=%d, other=%d)", usedPack ? 1 : 0, parms.count, otherParms.count );
		}
	}
}
#endif

/*
================
idClip::ClipModelsTouchingBounds
================
*/
int idClip::ClipModelsTouchingBounds( const idBounds& bounds, int contentMask, idClipModel** clipModelList, int maxCount ) const
{
	return GatherClipModels( CLIPQ_GATHER, bounds, contentMask, clipModelList, maxCount );
}

/*
================
idClip::GatherClipModels
================
*/
int idClip::GatherClipModels( clipQuery_t type, const idBounds& bounds, int contentMask, idClipModel** clipModelList, int maxCount ) const
{
	const uint64 queryStart = BeginQuery( type );
	listParms_t parms;

	if(	bounds[0][0] > bounds[1][0] ||
			bounds[0][1] > bounds[1][1] ||
			bounds[0][2] > bounds[1][2] )
	{
		// we should not go through the tree for degenerate or backwards bounds
		assert( false );
		EndQuery( queryStart );
		return 0;
	}

	parms.bounds[0] = bounds[0] - vec3_boxEpsilon;
	parms.bounds[1] = bounds[1] + vec3_boxEpsilon;
	parms.contentMask = contentMask;
	parms.list = clipModelList;
	parms.count = 0;
	parms.maxCount = maxCount;

	AdvanceTouchCount();

	const bool usePack = ( g_clipSectorPack.GetInteger() != 0 );
	//puncho start - WP-U0
	if( profileLevel > 0 )
	{
		parms.nodes = parms.sectors = parms.links = parms.repeats = 0;
		if( usePack )
		{
#if defined( _DEBUG )
			clipSectorGatherGuard_t gatherGuard( sectorGatherDepth );
#endif
			ClipModelsTouchingBoundsPacked_r< true >( clipSectors, parms );
		}
		else
		{
			ClipModelsTouchingBounds_r< true >( clipSectors, parms );
		}
		if( queryDepth <= CLIP_CENSUS_DEPTH )
		{
			// under the query that asked, when one is open around this gather
			clipCensusQuery_t& query = clipCensus.types[clipCensusFrames[queryDepth > 1 ? queryDepth - 2 : 0].type];
			query.gathers++;
			query.nodes += parms.nodes;
			query.sectors += parms.sectors;
			query.links += parms.links;
			query.repeats += parms.repeats;
			query.candidates += parms.count;
			int bucket = 0;
			while( ( 1 << bucket ) < parms.sectors && bucket < CLIP_CENSUS_BUCKETS - 1 )
			{
				bucket++;
			}
			clipCensus.sectorBuckets[bucket]++;
		}
	}
	else
	{
		if( usePack )
		{
#if defined( _DEBUG )
			clipSectorGatherGuard_t gatherGuard( sectorGatherDepth );
#endif
			ClipModelsTouchingBoundsPacked_r< false >( clipSectors, parms );
		}
		else
		{
			ClipModelsTouchingBounds_r< false >( clipSectors, parms );
		}
	}
	//puncho end

#if !defined( ID_RETAIL )
	if( g_clipSectorVerify.GetBool() )
	{
		VerifyGather( parms, usePack );
	}
#endif

	//puncho start - ai-harness: one gather per sector walk, its candidates by count
	numGathers++;
	mapStats.numGathers++;
	numGatherCandidates += parms.count;
	mapStats.numGatherCandidates += parms.count;
	//puncho end

	EndQuery( queryStart );
	return parms.count;
}

/*
================
idClip::EntitiesTouchingBounds
================
*/
int idClip::EntitiesTouchingBounds( const idBounds& bounds, int contentMask, idEntity** entityList, int maxCount ) const
{
	int i, j, count, entCount;

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idClip::EntitiesTouchingBounds" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	count = GatherClipModels( CLIPQ_GATHER_ENTITIES, bounds, contentMask, clipModelList, MAX_GENTITIES );
	scratch.Trim( clipModelList, count );
	//puncho end
	entCount = 0;
	for( i = 0; i < count; i++ )
	{
		// entity could already be in the list because an entity can use multiple clip models
		for( j = 0; j < entCount; j++ )
		{
			if( entityList[j] == clipModelList[i]->entity )
			{
				break;
			}
		}
		if( j >= entCount )
		{
			if( entCount >= maxCount )
			{
				gameLocal.Warning( "idClip::EntitiesTouchingBounds: max count" );
				return entCount;
			}
			entityList[entCount] = clipModelList[i]->entity;
			entCount++;
		}
	}

	return entCount;
}

/*
====================
idClip::GetTraceClipModels

  an ent will be excluded from testing if:
  cm->entity == passEntity ( don't clip against the pass entity )
  cm->entity == passOwner ( missiles don't clip with owner )
  cm->owner == passEntity ( don't interact with your own missiles )
  cm->owner == passOwner ( don't interact with other missiles from same owner )
  cm->group == mdl->group ( ai-avoidance WP-A3: a moving model with a collision group passes through its group;
                            friendly minions out of each other's sweeps, plans/ai-avoidance/00-PLAN.md §3.2 )
====================
*/
int idClip::GetTraceClipModels( const idBounds& bounds, int contentMask, const idEntity* passEntity, const idClipModel* mdl, idClipModel** clipModelList ) const
{
	int i, num;
	idClipModel*	cm;
	idEntity* passOwner;

	num = ClipModelsTouchingBounds( bounds, contentMask, clipModelList, MAX_GENTITIES );

	//puncho start - ai-avoidance (WP-A3): one compare per candidate, before the pass entity tests; point traces pass
	// mdl NULL and are not touched. Counted for the think-loop census
	if( mdl != NULL && mdl->group != 0 )
	{
		const short group = mdl->group;
		for( i = 0; i < num; i++ )
		{
			if( clipModelList[i]->group == group )
			{
				clipModelList[i] = NULL;
				gameLocal.aiStats.clipGroupSkipped++;
			}
		}
	}
	//puncho end

	if( !passEntity )
	{
		return num;
	}

	if( passEntity->GetPhysics()->GetNumClipModels() > 0 )
	{
		passOwner = passEntity->GetPhysics()->GetClipModel()->GetOwner();
	}
	else
	{
		passOwner = NULL;
	}

	for( i = 0; i < num; i++ )
	{

		cm = clipModelList[i];

		if( cm == NULL )
		{
			continue;	//puncho - ai-avoidance (WP-A3): skipped by the group above
		}

		// check if we should ignore this entity
		if( cm->entity == passEntity )
		{
			clipModelList[i] = NULL;			// don't clip against the pass entity
		}
		else if( cm->entity == passOwner )
		{
			clipModelList[i] = NULL;			// missiles don't clip with their owner
		}
		else if( cm->owner )
		{
			if( cm->owner == passEntity )
			{
				clipModelList[i] = NULL;		// don't clip against own missiles
			}
			else if( cm->owner == passOwner )
			{
				clipModelList[i] = NULL;		// don't clip against other missiles from same owner
			}
		}
	}

	return num;
}

/*
============
idClip::TraceRenderModel
============
*/
void idClip::TraceRenderModel( trace_t& trace, const idVec3& start, const idVec3& end, const float radius, const idMat3& axis, idClipModel* touch ) const
{
	trace.fraction = 1.0f;
	uint64 censusStart = 0;		//puncho - WP-U0

	// if the trace is passing through the bounds
	if( touch->absBounds.Expand( radius ).LineIntersection( start, end ) )
	{
		modelTrace_t modelTrace;

		//puncho start - WP-U0
		if( profileLevel > 0 )
		{
			R_ClearLocalTraceCounts();
			censusStart = ClipCensus_Ticks();
		}
		//puncho end

		// test with exact render model and modify trace_t structure accordingly
		if( gameRenderWorld->ModelTrace( modelTrace, touch->renderModelHandle, start, end, radius ) )
		{
			trace.fraction = modelTrace.fraction;
			trace.endAxis = axis;
			trace.endpos = modelTrace.point;
			trace.c.normal = modelTrace.normal;
			trace.c.dist = modelTrace.point * modelTrace.normal;
			trace.c.point = modelTrace.point;
			trace.c.type = CONTACT_TRMVERTEX;
			trace.c.modelFeature = 0;
			trace.c.trmFeature = 0;
			trace.c.contents = modelTrace.material->GetContentFlags();
			trace.c.material = modelTrace.material;
			// NOTE: trace.c.id will be the joint number
			touch->id = JOINT_HANDLE_TO_CLIPMODEL_ID( modelTrace.jointNumber );
		}
	}

	//puncho start - WP-U0
	if( profileLevel > 0 )
	{
		CensusRenderModel( censusStart, radius > 0.0f, trace.fraction < 1.0f );
	}
	//puncho end
}

/*
============
idClip::TraceModelForClipModel
============
*/
const idTraceModel* idClip::TraceModelForClipModel( const idClipModel* mdl ) const
{
	if( !mdl )
	{
		return NULL;
	}
	else
	{
		if( !mdl->IsTraceModel() )
		{
			if( mdl->GetEntity() )
			{
				gameLocal.Error( "TraceModelForClipModel: clip model %d on '%s' is not a trace model\n", mdl->GetId(), mdl->GetEntity()->name.c_str() );
			}
			else
			{
				gameLocal.Error( "TraceModelForClipModel: clip model %d is not a trace model\n", mdl->GetId() );
			}
		}
		return idClipModel::GetCachedTraceModel( mdl->traceModelIndex );
	}
}

/*
============
idClip::TestHugeTranslation
============
*/
ID_INLINE bool TestHugeTranslation( trace_t& results, const idClipModel* mdl, const idVec3& start, const idVec3& end, const idMat3& trmAxis )
{
	if( mdl != NULL && ( end - start ).LengthSqr() > Square( CM_MAX_TRACE_DIST ) )
	{
#ifndef CTF
		// May be important: This occurs in CTF when a player connects and spawns
		// in the PVS of a player that has a flag that is spawning the idMoveableItem
		// "nuggets".  The error seems benign and the assert was getting in the way
		// of testing.
		assert( 0 );
#endif

		results.fraction = 0.0f;
		results.endpos = start;
		results.endAxis = trmAxis;
		memset( &results.c, 0, sizeof( results.c ) );
		results.c.point = start;

		if( mdl->GetEntity() )
		{
			gameLocal.Printf( "huge translation for clip model %d on entity %d '%s'\n", mdl->GetId(), mdl->GetEntity()->entityNumber, mdl->GetEntity()->GetName() );
		}
		else
		{
			gameLocal.Printf( "huge translation for clip model %d\n", mdl->GetId() );
		}
		return true;
	}
	return false;
}

/*
============
idClip::TranslationEntities
============
*/
void idClip::TranslationEntities( trace_t& results, const idVec3& start, const idVec3& end,
								  const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_TRANSLATION_ENTITIES );
	int i, num;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idBounds traceBounds;
	float radius;
	trace_t trace;
	const idTraceModel* trm;

	if( TestHugeTranslation( results, mdl, start, end, trmAxis ) )
	{
		EndQuery( queryStart );
		return;
	}

	trm = TraceModelForClipModel( mdl );

	results.fraction = 1.0f;
	results.endpos = end;
	results.endAxis = trmAxis;

	if( !trm )
	{
		traceBounds.FromPointTranslation( start, end - start );
		radius = 0.0f;
	}
	else
	{
		traceBounds.FromBoundsTranslation( trm->bounds, start, trmAxis, end - start );
		radius = trm->bounds.GetRadius();
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idClip::TranslationEntities" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList );
	scratch.Trim( clipModelList, num );
	//puncho end

	for( i = 0; i < num; i++ )
	{
		touch = clipModelList[i];

		if( !touch )
		{
			continue;
		}

		if( touch->renderModelHandle != -1 )
		{
			idClip::numRenderModelTraces++;
			mapStats.numRenderModelTraces++;
			TraceRenderModel( trace, start, end, radius, trmAxis, touch );
		}
		else
		{
			idClip::numTranslations++;
			mapStats.numTranslations++;
			collisionModelManager->Translation( &trace, start, end, trm, trmAxis, contentMask,
												touch->Handle(), touch->origin, touch->axis );
			CountModel( touch, trm, trace.fraction < 1.0f );	//puncho - WP-U0
		}

		if( trace.fraction < results.fraction )
		{
			results = trace;
			results.c.entityNum = touch->entity->entityNumber;
			results.c.id = touch->id;
			if( results.fraction == 0.0f )
			{
				break;
			}
		}
	}
	EndQuery( queryStart );
}

/*
============
idClip::Translation
============
*/
bool idClip::Translation( trace_t& results, const idVec3& start, const idVec3& end,
						  const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_TRANSLATION );
	int i, num;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idBounds traceBounds;
	float radius;
	trace_t trace;
	const idTraceModel* trm;

	if( TestHugeTranslation( results, mdl, start, end, trmAxis ) )
	{
		EndQuery( queryStart );
		return true;
	}

	trm = TraceModelForClipModel( mdl );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// test world
		idClip::numTranslations++;
		mapStats.numTranslations++;
		collisionModelManager->Translation( &results, start, end, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, results.fraction < 1.0f );	//puncho - WP-U0
		results.c.entityNum = results.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
		if( results.fraction == 0.0f )
		{
			EndQuery( queryStart );
			return true;		// blocked immediately by the world
		}
	}
	else
	{
		memset( &results, 0, sizeof( results ) );
		results.fraction = 1.0f;
		results.endpos = end;
		results.endAxis = trmAxis;
	}

	if( !trm )
	{
		traceBounds.FromPointTranslation( start, results.endpos - start );
		radius = 0.0f;
	}
	else
	{
		traceBounds.FromBoundsTranslation( trm->bounds, start, trmAxis, results.endpos - start );
		radius = trm->bounds.GetRadius();
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idClip::Translation" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList );
	scratch.Trim( clipModelList, num );
	//puncho end

	unsigned int trmQueries = 0;		//puncho - ai-harness: counted in a local, added once after the loop (00-PLAN.md §2.2)
	for( i = 0; i < num; i++ )
	{
		touch = clipModelList[i];

		if( !touch )
		{
			continue;
		}

		//puncho start - ai-harness
		if( touch->traceModelIndex != -1 )
		{
			trmQueries++;
		}
		//puncho end

		if( touch->renderModelHandle != -1 )
		{
			idClip::numRenderModelTraces++;
			mapStats.numRenderModelTraces++;
			TraceRenderModel( trace, start, end, radius, trmAxis, touch );
		}
		else
		{
			idClip::numTranslations++;
			mapStats.numTranslations++;
			collisionModelManager->Translation( &trace, start, end, trm, trmAxis, contentMask,
												touch->Handle(), touch->origin, touch->axis );
			CountModel( touch, trm, trace.fraction < 1.0f );	//puncho - WP-U0
		}

		if( trace.fraction < results.fraction )
		{
			results = trace;
			results.c.entityNum = touch->entity->entityNumber;
			results.c.id = touch->id;
			if( results.fraction == 0.0f )
			{
				break;
			}
		}
	}
	numTrmQueries += trmQueries;
	mapStats.numTrmQueries += trmQueries;	//puncho - ai-harness

	EndQuery( queryStart );
	return ( results.fraction < 1.0f );
}

/*
============
idClip::Rotation
============
*/
bool idClip::Rotation( trace_t& results, const idVec3& start, const idRotation& rotation,
					   const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_ROTATION );
	int i, num;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idBounds traceBounds;
	trace_t trace;
	const idTraceModel* trm;

	trm = TraceModelForClipModel( mdl );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// test world
		idClip::numRotations++;
		mapStats.numRotations++;
		collisionModelManager->Rotation( &results, start, rotation, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, results.fraction < 1.0f );	//puncho - WP-U0
		results.c.entityNum = results.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
		if( results.fraction == 0.0f )
		{
			EndQuery( queryStart );
			return true;		// blocked immediately by the world
		}
	}
	else
	{
		memset( &results, 0, sizeof( results ) );
		results.fraction = 1.0f;
		results.endpos = start;
		results.endAxis = trmAxis * rotation.ToMat3();
	}

	if( !trm )
	{
		traceBounds.FromPointRotation( start, rotation );
	}
	else
	{
		traceBounds.FromBoundsRotation( trm->bounds, start, trmAxis, rotation );
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idClip::Rotation" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList );
	scratch.Trim( clipModelList, num );
	//puncho end

	unsigned int trmQueries = 0;		//puncho - ai-harness: counted in a local, added once after the loop (00-PLAN.md §2.2)
	for( i = 0; i < num; i++ )
	{
		touch = clipModelList[i];

		if( !touch )
		{
			continue;
		}

		//puncho start - ai-harness
		if( touch->traceModelIndex != -1 )
		{
			trmQueries++;
		}
		//puncho end

		// no rotational collision with render models
		if( touch->renderModelHandle != -1 )
		{
			continue;
		}

		idClip::numRotations++;
		mapStats.numRotations++;
		collisionModelManager->Rotation( &trace, start, rotation, trm, trmAxis, contentMask,
										 touch->Handle(), touch->origin, touch->axis );
		CountModel( touch, trm, trace.fraction < 1.0f );	//puncho - WP-U0

		if( trace.fraction < results.fraction )
		{
			results = trace;
			results.c.entityNum = touch->entity->entityNumber;
			results.c.id = touch->id;
			if( results.fraction == 0.0f )
			{
				break;
			}
		}
	}
	numTrmQueries += trmQueries;
	mapStats.numTrmQueries += trmQueries;	//puncho - ai-harness

	EndQuery( queryStart );
	return ( results.fraction < 1.0f );
}

/*
============
idClip::Motion
============
*/
bool idClip::Motion( trace_t& results, const idVec3& start, const idVec3& end, const idRotation& rotation,
					 const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_MOTION );
	mapStats.numMotions++;
	int i, num;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idVec3 dir, endPosition;
	idBounds traceBounds;
	float radius;
	trace_t translationalTrace, rotationalTrace, trace;
	idRotation endRotation;
	const idTraceModel* trm;

	assert( rotation.GetOrigin() == start );

	if( TestHugeTranslation( results, mdl, start, end, trmAxis ) )
	{
		EndQuery( queryStart );
		return true;
	}

	if( mdl != NULL && rotation.GetAngle() != 0.0f && rotation.GetVec() != vec3_origin )
	{
		// if no translation
		if( start == end )
		{
			// pure rotation
			const bool queryResult = Rotation( results, start, rotation, mdl, trmAxis, contentMask, passEntity );
			EndQuery( queryStart );
			return queryResult;
		}
	}
	else if( start != end )
	{
		// pure translation
		const bool queryResult = Translation( results, start, end, mdl, trmAxis, contentMask, passEntity );
		EndQuery( queryStart );
		return queryResult;
	}
	else
	{
		// no motion
		results.fraction = 1.0f;
		results.endpos = start;
		results.endAxis = trmAxis;
		EndQuery( queryStart );
		return false;
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, after the pure rotation and translation hand-offs,
	// so neither nests under an unfilled list; one of the two fills below runs, and it trims
	idScratchScope scratch( "idClip::Motion" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	//puncho end

	trm = TraceModelForClipModel( mdl );

	radius = trm->bounds.GetRadius();

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// translational collision with world
		idClip::numTranslations++;
		mapStats.numTranslations++;
		collisionModelManager->Translation( &translationalTrace, start, end, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, translationalTrace.fraction < 1.0f );	//puncho - WP-U0
		translationalTrace.c.entityNum = translationalTrace.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
	}
	else
	{
		memset( &translationalTrace, 0, sizeof( translationalTrace ) );
		translationalTrace.fraction = 1.0f;
		translationalTrace.endpos = end;
		translationalTrace.endAxis = trmAxis;
	}

	if( translationalTrace.fraction != 0.0f )
	{

		traceBounds.FromBoundsRotation( trm->bounds, start, trmAxis, rotation );
		dir = translationalTrace.endpos - start;
		for( i = 0; i < 3; i++ )
		{
			if( dir[i] < 0.0f )
			{
				traceBounds[0][i] += dir[i];
			}
			else
			{
				traceBounds[1][i] += dir[i];
			}
		}

		num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList );
		scratch.Trim( clipModelList, num );		//puncho - MP-A4 (K26a)

		for( i = 0; i < num; i++ )
		{
			touch = clipModelList[i];

			if( !touch )
			{
				continue;
			}

			if( touch->renderModelHandle != -1 )
			{
				idClip::numRenderModelTraces++;
				mapStats.numRenderModelTraces++;
				TraceRenderModel( trace, start, end, radius, trmAxis, touch );
			}
			else
			{
				idClip::numTranslations++;
				mapStats.numTranslations++;
				collisionModelManager->Translation( &trace, start, end, trm, trmAxis, contentMask,
													touch->Handle(), touch->origin, touch->axis );
				CountModel( touch, trm, trace.fraction < 1.0f );	//puncho - WP-U0
			}

			if( trace.fraction < translationalTrace.fraction )
			{
				translationalTrace = trace;
				translationalTrace.c.entityNum = touch->entity->entityNumber;
				translationalTrace.c.id = touch->id;
				if( translationalTrace.fraction == 0.0f )
				{
					break;
				}
			}
		}
	}
	else
	{
		num = -1;
	}

	endPosition = translationalTrace.endpos;
	endRotation = rotation;
	endRotation.SetOrigin( endPosition );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// rotational collision with world
		idClip::numRotations++;
		mapStats.numRotations++;
		//puncho start - WP-U0: the gather's filter and the candidates passed over above are not the world's time
		if( profileLevel > 1 && queryDepth <= CLIP_CENSUS_DEPTH )
		{
			clipCensusFrames[queryDepth - 1].lap = ClipCensus_Ticks();
		}
		//puncho end
		collisionModelManager->Rotation( &rotationalTrace, endPosition, endRotation, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, rotationalTrace.fraction < 1.0f );	//puncho - WP-U0
		rotationalTrace.c.entityNum = rotationalTrace.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;
	}
	else
	{
		memset( &rotationalTrace, 0, sizeof( rotationalTrace ) );
		rotationalTrace.fraction = 1.0f;
		rotationalTrace.endpos = endPosition;
		rotationalTrace.endAxis = trmAxis * rotation.ToMat3();
	}

	if( rotationalTrace.fraction != 0.0f )
	{

		if( num == -1 )
		{
			traceBounds.FromBoundsRotation( trm->bounds, endPosition, trmAxis, endRotation );
			num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList );
			scratch.Trim( clipModelList, num );		//puncho - MP-A4 (K26a)
		}

		for( i = 0; i < num; i++ )
		{
			touch = clipModelList[i];

			if( !touch )
			{
				continue;
			}

			// no rotational collision detection with render models
			if( touch->renderModelHandle != -1 )
			{
				continue;
			}

			idClip::numRotations++;
			mapStats.numRotations++;
			collisionModelManager->Rotation( &trace, endPosition, endRotation, trm, trmAxis, contentMask,
											 touch->Handle(), touch->origin, touch->axis );
			CountModel( touch, trm, trace.fraction < 1.0f );	//puncho - WP-U0

			if( trace.fraction < rotationalTrace.fraction )
			{
				rotationalTrace = trace;
				rotationalTrace.c.entityNum = touch->entity->entityNumber;
				rotationalTrace.c.id = touch->id;
				if( rotationalTrace.fraction == 0.0f )
				{
					break;
				}
			}
		}
	}

	if( rotationalTrace.fraction < 1.0f )
	{
		results = rotationalTrace;
	}
	else
	{
		results = translationalTrace;
		results.endAxis = rotationalTrace.endAxis;
	}

	results.fraction = Max( translationalTrace.fraction, rotationalTrace.fraction );

	EndQuery( queryStart );
	return ( translationalTrace.fraction < 1.0f || rotationalTrace.fraction < 1.0f );
}

/*
============
idClip::Contacts
============
*/
int idClip::Contacts( contactInfo_t* contacts, const int maxContacts, const idVec3& start, const idVec6& dir, const float depth,
					  const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_CONTACTS );
	int i, j, num, n, numContacts;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idBounds traceBounds;
	const idTraceModel* trm;

	trm = TraceModelForClipModel( mdl );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// test world
		idClip::numContacts++;
		mapStats.numContacts++;
		numContacts = collisionModelManager->Contacts( contacts, maxContacts, start, dir, depth, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, numContacts > 0 );	//puncho - WP-U0
	}
	else
	{
		numContacts = 0;
	}

	for( i = 0; i < numContacts; i++ )
	{
		contacts[i].entityNum = ENTITYNUM_WORLD;
		contacts[i].id = 0;
	}

	if( numContacts >= maxContacts )
	{
		EndQuery( queryStart );
		return numContacts;
	}

	if( !trm )
	{
		traceBounds = idBounds( start ).Expand( depth );
	}
	else
	{
		traceBounds.FromTransformedBounds( trm->bounds, start, trmAxis );
		traceBounds.ExpandSelf( depth );
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idClip::Contacts" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	num = GetTraceClipModels( traceBounds, contentMask, passEntity, mdl, clipModelList );
	scratch.Trim( clipModelList, num );
	//puncho end

	unsigned int trmQueries = 0;		//puncho - ai-harness: counted in a local, added once after the loop (00-PLAN.md §2.2)
	for( i = 0; i < num; i++ )
	{
		touch = clipModelList[i];

		if( !touch )
		{
			continue;
		}

		//puncho start - ai-harness
		if( touch->traceModelIndex != -1 )
		{
			trmQueries++;
		}
		//puncho end

		// no contacts with render models
		if( touch->renderModelHandle != -1 )
		{
			continue;
		}

		idClip::numContacts++;
		mapStats.numContacts++;
		n = collisionModelManager->Contacts( contacts + numContacts, maxContacts - numContacts,
											 start, dir, depth, trm, trmAxis, contentMask,
											 touch->Handle(), touch->origin, touch->axis );
		CountModel( touch, trm, n > 0 );	//puncho - WP-U0

		for( j = 0; j < n; j++ )
		{
			contacts[numContacts].entityNum = touch->entity->entityNumber;
			contacts[numContacts].id = touch->id;
			numContacts++;
		}

		if( numContacts >= maxContacts )
		{
			break;
		}
	}
	numTrmQueries += trmQueries;
	mapStats.numTrmQueries += trmQueries;	//puncho - ai-harness

	EndQuery( queryStart );
	return numContacts;
}

/*
============
idClip::Contents
============
*/
int idClip::Contents( const idVec3& start, const idClipModel* mdl, const idMat3& trmAxis, int contentMask, const idEntity* passEntity )
{
	const uint64 queryStart = BeginQuery( CLIPQ_CONTENTS );
	int i, num, contents;
	idClipModel* touch;		//puncho - MP-A4: the list moved to the scratch arena
	idBounds traceBounds;
	const idTraceModel* trm;

	trm = TraceModelForClipModel( mdl );

	if( !passEntity || passEntity->entityNumber != ENTITYNUM_WORLD )
	{
		// test world
		idClip::numContents++;
		mapStats.numContents++;
		contents = collisionModelManager->Contents( start, trm, trmAxis, contentMask, 0, vec3_origin, mat3_default );
		CountModel( NULL, trm, contents != 0 );	//puncho - WP-U0
	}
	else
	{
		contents = 0;
	}

	if( !trm )
	{
		traceBounds[0] = start;
		traceBounds[1] = start;
	}
	else if( trmAxis.IsRotated() )
	{
		traceBounds.FromTransformedBounds( trm->bounds, start, trmAxis );
	}
	else
	{
		traceBounds[0] = trm->bounds[0] + start;
		traceBounds[1] = trm->bounds[1] + start;
	}

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idClip::Contents" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	num = GetTraceClipModels( traceBounds, -1, passEntity, mdl, clipModelList );
	scratch.Trim( clipModelList, num );
	//puncho end

	for( i = 0; i < num; i++ )
	{
		touch = clipModelList[i];

		if( !touch )
		{
			continue;
		}

		// no contents test with render models
		if( touch->renderModelHandle != -1 )
		{
			continue;
		}

		// if the entity does not have any contents we are looking for
		if( ( touch->contents & contentMask ) == 0 )
		{
			continue;
		}

		// if the entity has no new contents flags
		if( ( touch->contents & contents ) == touch->contents )
		{
			continue;
		}

		idClip::numContents++;
		mapStats.numContents++;
		//puncho start - WP-U0: the result is kept for the census
		const int touchContents = collisionModelManager->Contents( start, trm, trmAxis, contentMask, touch->Handle(), touch->origin, touch->axis );
		CountModel( touch, trm, touchContents != 0 );
		//puncho end
		if( touchContents )
		{
			contents |= ( touch->contents & contentMask );
		}
	}

	EndQuery( queryStart );
	return contents;
}

/*
============
idClip::TranslationModel
============
*/
void idClip::TranslationModel( trace_t& results, const idVec3& start, const idVec3& end,
							   const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
							   cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis )
{
	const uint64 queryStart = BeginQuery( CLIPQ_MODEL );
	const idTraceModel* trm = TraceModelForClipModel( mdl );
	idClip::numTranslations++;
	mapStats.numTranslations++;
	collisionModelManager->Translation( &results, start, end, trm, trmAxis, contentMask, model, modelOrigin, modelAxis );
	CountHandle( model, trm, results.fraction < 1.0f );	//puncho - WP-U0
	EndQuery( queryStart );
}

/*
============
idClip::RotationModel
============
*/
void idClip::RotationModel( trace_t& results, const idVec3& start, const idRotation& rotation,
							const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
							cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis )
{
	const uint64 queryStart = BeginQuery( CLIPQ_MODEL );
	const idTraceModel* trm = TraceModelForClipModel( mdl );
	idClip::numRotations++;
	mapStats.numRotations++;
	collisionModelManager->Rotation( &results, start, rotation, trm, trmAxis, contentMask, model, modelOrigin, modelAxis );
	CountHandle( model, trm, results.fraction < 1.0f );	//puncho - WP-U0
	EndQuery( queryStart );
}

/*
============
idClip::ContactsModel
============
*/
int idClip::ContactsModel( contactInfo_t* contacts, const int maxContacts, const idVec3& start, const idVec6& dir, const float depth,
						   const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
						   cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis )
{
	const uint64 queryStart = BeginQuery( CLIPQ_MODEL );
	const idTraceModel* trm = TraceModelForClipModel( mdl );
	idClip::numContacts++;
	mapStats.numContacts++;
	const int queryResult = collisionModelManager->Contacts( contacts, maxContacts, start, dir, depth, trm, trmAxis, contentMask, model, modelOrigin, modelAxis );
	CountHandle( model, trm, queryResult > 0 );	//puncho - WP-U0
	EndQuery( queryStart );
	return queryResult;
}

/*
============
idClip::ContentsModel
============
*/
int idClip::ContentsModel( const idVec3& start,
						   const idClipModel* mdl, const idMat3& trmAxis, int contentMask,
						   cmHandle_t model, const idVec3& modelOrigin, const idMat3& modelAxis )
{
	const uint64 queryStart = BeginQuery( CLIPQ_MODEL );
	const idTraceModel* trm = TraceModelForClipModel( mdl );
	idClip::numContents++;
	mapStats.numContents++;
	const int queryResult = collisionModelManager->Contents( start, trm, trmAxis, contentMask, model, modelOrigin, modelAxis );
	CountHandle( model, trm, queryResult != 0 );	//puncho - WP-U0
	EndQuery( queryStart );
	return queryResult;
}

/*
============
idClip::GetModelContactFeature
============
*/
bool idClip::GetModelContactFeature( const contactInfo_t& contact, const idClipModel* clipModel, idFixedWinding& winding ) const
{
	int i;
	cmHandle_t handle;
	idVec3 start, end;

	handle = -1;
	winding.Clear();

	if( clipModel == NULL )
	{
		handle = 0;
	}
	else
	{
		if( clipModel->renderModelHandle != -1 )
		{
			winding += contact.point;
			return true;
		}
		else if( clipModel->traceModelIndex != -1 )
		{
			handle = collisionModelManager->SetupTrmModel( *idClipModel::GetCachedTraceModel( clipModel->traceModelIndex ), clipModel->material );
		}
		else
		{
			handle = clipModel->collisionModelHandle;
		}
	}

	// if contact with a collision model
	if( handle != -1 )
	{
		switch( contact.type )
		{
			case CONTACT_EDGE:
			{
				// the model contact feature is a collision model edge
				collisionModelManager->GetModelEdge( handle, contact.modelFeature, start, end );
				winding += start;
				winding += end;
				break;
			}
			case CONTACT_MODELVERTEX:
			{
				// the model contact feature is a collision model vertex
				collisionModelManager->GetModelVertex( handle, contact.modelFeature, start );
				winding += start;
				break;
			}
			case CONTACT_TRMVERTEX:
			case CONTACT_TRMEDGE:	//puncho - OQ-B4
			{
				// the model contact feature is a collision model polygon
				collisionModelManager->GetModelPolygon( handle, contact.modelFeature, winding );
				break;
			}
		}
	}

	// transform the winding to world space
	if( clipModel )
	{
		for( i = 0; i < winding.GetNumPoints(); i++ )
		{
			winding[i].ToVec3() *= clipModel->axis;
			winding[i].ToVec3() += clipModel->origin;
		}
	}

	return true;
}

/*
============
idClip::PrintStatistics
============
*/
void idClip::PrintStatistics()
{
	gameLocal.Printf( "t = %-3d, r = %-3d, m = %-3d, render = %-3d, contents = %-3d, contacts = %-3d, gathers = %-3u, cand = %-3u, trm = %-3u\n",	//puncho - ai-harness: the three new counters
					  numTranslations, numRotations, numMotions, numRenderModelTraces, numContents, numContacts,
					  numGathers, numGatherCandidates, numTrmQueries );	//puncho - ai-harness
	numRotations = numTranslations = numMotions = numRenderModelTraces = numContents = numContacts = 0;
	numGathers = numGatherCandidates = numTrmQueries = 0;	//puncho - ai-harness
}

//puncho start - ai-harness
/*
===============
idClip::GetStatistics

  The nine counters as one block, not zeroed: RunFrame reads them by difference around the think
  loop while PrintStatistics (g_showCollisionTraces) keeps its own print-and-zero cadence.
===============
*/
void idClip::GetStatistics( clipStats_t& stats ) const
{
	stats.numTranslations = numTranslations;
	stats.numRotations = numRotations;
	stats.numMotions = numMotions;
	stats.numRenderModelTraces = numRenderModelTraces;
	stats.numContents = numContents;
	stats.numContacts = numContacts;
	stats.numGathers = numGathers;
	stats.numGatherCandidates = numGatherCandidates;
	stats.numTrmQueries = numTrmQueries;
	stats.usQueries = mapStats.usQueries;
	stats.numCapHits = mapStats.numCapHits;
}
//puncho end

//puncho start - WP-U0
static const char* clipQueryNames[] =
{
	"Translation",
	"Rotation",
	"Motion",
	"Contents",
	"Contacts",
	"TranslationEntities",
	"...Model",
	"ClipModelsTouching",
	"EntitiesTouching"
};
compile_time_assert( sizeof( clipQueryNames ) / sizeof( clipQueryNames[0] ) == CLIPQ_NUM );

static const char* clipTargetNames[] =
{
	"world",
	"inline model",
	"trace model",
	"render model"
};
compile_time_assert( sizeof( clipTargetNames ) / sizeof( clipTargetNames[0] ) == CLIPT_NUM );

// a as a share of b: a rate, a mean or, times 100, a percentage
static double ClipCensus_Over( const uint64 a, const uint64 b )
{
	return b > 0 ? ( double )a / ( double )b : 0.0;
}

/*
============
idClip::PrintCensus
============
*/
void idClip::PrintCensus( int numTics ) const
{
	if( clipCensus.queries == 0 )
	{
		gameLocal.Printf( "clipCensus: nothing counted since the reset or the map load; g_clipProfile is %d ( 1 counts and times the queries, 2 also times each collision model call )\n", g_clipProfile.GetInteger() );
#if !defined( ID_RETAIL )
		if( clipCensus.sectorVerifyChecks > 0 || g_clipSectorVerify.GetBool() )
		{
			gameLocal.Printf( "sectorPack: %d, sectorVerify: %llu checks, %llu diffs\n",
							  g_clipSectorPack.GetInteger(), ( unsigned long long )clipCensus.sectorVerifyChecks,
							  ( unsigned long long )clipCensus.sectorVerifyDiffs );
		}
#endif
		return;
	}

	// the last numTics tics are the counters now, less the copy the first of those tics started from
	clipCensus_t census = clipCensus;
	if( numTics > 0 )
	{
		const uint64 back = Min( Min( ( uint64 )numTics, ( uint64 )CLIP_CENSUS_TICS ), clipCensus.tics );
		const uint64* then = ( const uint64* )&clipCensusTics[( clipCensus.tics - back ) % CLIP_CENSUS_TICS];
		uint64* now = ( uint64* )&census;
		for( size_t i = 0; i < sizeof( clipCensus_t ) / sizeof( uint64 ); i++ )
		{
			now[i] -= then[i];
		}
	}

	// the slowest tic of those that are still kept
	const uint64 kept = Min( census.tics, ( uint64 )CLIP_CENSUS_TICS );
	uint64 slowest = 0;
	uint64 ticEnd = clipCensus.ticks;
	for( uint64 i = 1; i <= kept; i++ )
	{
		const uint64 ticStart = clipCensusTics[( clipCensus.tics - i ) % CLIP_CENSUS_TICS].ticks;
		slowest = Max( slowest, ticEnd - ticStart );
		ticEnd = ticStart;
	}

	const double msPerTick = 1000.0 / Sys_ClockTicksPerSecond();
	gameLocal.Printf( "clipCensus: %llu tics, g_clipProfile %d now\n", ( unsigned long long )census.tics, g_clipProfile.GetInteger() );
	gameLocal.Printf( "outermost: %llu queries ( %.1f a tic ), %.3f ms ( %.4f a tic, %.4f in the slowest of the last %llu )\n",
					  ( unsigned long long )census.queries, ClipCensus_Over( census.queries, census.tics ), census.ticks * msPerTick,
					  ClipCensus_Over( census.ticks, census.tics ) * msPerTick, slowest * msPerTick, ( unsigned long long )kept );

	gameLocal.Printf( "\n%-20s %9s %9s %10s %10s %8s | %8s %7s | %9s %5s | %9s %5s | %8s\n", "query", "calls", "nested", "ms", "self ms", "us each",
					  "gathered", "each", "to model", "miss%", "to world", "miss%", "render" );
	uint64 selfTicks = census.modelTraceTicks;
	clipCensusQuery_t sum;			// the gathers of every type
	clipCensusQuery_t asked;		// where the candidates went, of the types that ask the collision manager about theirs
	memset( &sum, 0, sizeof( sum ) );
	memset( &asked, 0, sizeof( asked ) );
	for( int i = 0; i < CLIPQ_NUM; i++ )
	{
		const clipCensusQuery_t& q = census.types[i];
		if( q.queries == 0 )
		{
			continue;
		}
		gameLocal.Printf( "%-20s %9llu %9llu %10.3f %10.3f %8.3f | %8llu %7.2f | %9llu %5.1f | %9llu %5.1f | %8llu\n", clipQueryNames[i],
						  ( unsigned long long )q.queries, ( unsigned long long )q.nested, q.ticks * msPerTick, q.ticksSelf * msPerTick,
						  ClipCensus_Over( q.ticks, q.queries ) * msPerTick * 1000.0,
						  ( unsigned long long )q.candidates, ClipCensus_Over( q.candidates, q.gathers ),
						  ( unsigned long long )q.modelCalls, ClipCensus_Over( q.modelMisses, q.modelCalls ) * 100.0,
						  ( unsigned long long )q.worldCalls, ClipCensus_Over( q.worldMisses, q.worldCalls ) * 100.0,
						  ( unsigned long long )q.renderModels );
		selfTicks += q.ticksSelf;
		sum.gathers += q.gathers;
		sum.nodes += q.nodes;
		sum.sectors += q.sectors;
		sum.links += q.links;
		sum.repeats += q.repeats;
		sum.candidates += q.candidates;
		if( i < CLIPQ_MODEL )
		{
			// the rest ask about a model they were given, or only gather
			asked.candidates += q.candidates;
			asked.modelCalls += q.modelCalls;
			asked.renderModels += q.renderModels;
		}
	}
	gameLocal.Printf( "%-20s %9llu %9llu %10.3f %10.3f %8.3f |\n", "ModelTrace", ( unsigned long long )census.modelTraces, ( unsigned long long )census.modelTraces,
					  census.modelTraceTicks * msPerTick, census.modelTraceTicks * msPerTick, ClipCensus_Over( census.modelTraceTicks, census.modelTraces ) * msPerTick * 1000.0 );
	gameLocal.Printf( "ms holds the queries and traces inside a query, self ms does not: self ms adds up to %.3f of the outermost %.3f\n", selfTicks * msPerTick, census.ticks * msPerTick );

	gameLocal.Printf( "\ngathers: %llu; each passes %.1f nodes, reaches %.1f sectors, meets %.1f clip models ( %.1f of them again ), hands back %.2f\n",
					  ( unsigned long long )sum.gathers, ClipCensus_Over( sum.nodes, sum.gathers ), ClipCensus_Over( sum.sectors, sum.gathers ),
					  ClipCensus_Over( sum.links, sum.gathers ), ClipCensus_Over( sum.repeats, sum.gathers ), ClipCensus_Over( sum.candidates, sum.gathers ) );
	gameLocal.Printf( "the %llu handed back to traces, contents and contacts made %llu collision model calls ( Motion makes up to two for each ) and %llu render model tests\n",
					  ( unsigned long long )asked.candidates, ( unsigned long long )asked.modelCalls, ( unsigned long long )asked.renderModels );
	gameLocal.Printf( "gathers by sectors reached:" );
	for( int i = 0; i < CLIP_CENSUS_BUCKETS; i++ )
	{
		if( census.sectorBuckets[i] > 0 )
		{
			gameLocal.Printf( "  to %d: %llu", 1 << i, ( unsigned long long )census.sectorBuckets[i] );
		}
	}
	gameLocal.Printf( "\n" );

	gameLocal.Printf( "\n%-20s %10s %5s %10s | %10s %5s %10s\n", "against", "points", "miss%", "ms", "trace mdls", "miss%", "ms" );
	for( int i = 0; i < CLIPT_NUM; i++ )
	{
		const clipCensusTarget_t& point = census.targets[0][i];
		const clipCensusTarget_t& trm = census.targets[1][i];
		gameLocal.Printf( "%-20s %10llu %5.1f %10.3f | %10llu %5.1f %10.3f\n", clipTargetNames[i],
						  ( unsigned long long )point.calls, ClipCensus_Over( point.misses, point.calls ) * 100.0, point.ticks * msPerTick,
						  ( unsigned long long )trm.calls, ClipCensus_Over( trm.misses, trm.calls ) * 100.0, trm.ticks * msPerTick );
	}
	gameLocal.Printf( "the ms of the first three rows are counted at g_clipProfile 2 only\n" );

	gameLocal.Printf( "\nModelTrace: %llu render models, %llu outside their bounds, %llu traced: %llu hit, %llu miss\n",
					  ( unsigned long long )( census.renderOutside + census.modelTraces ), ( unsigned long long )census.renderOutside, ( unsigned long long )census.modelTraces,
					  ( unsigned long long )census.modelTraceHits, ( unsigned long long )( census.modelTraces - census.modelTraceHits ) );
	gameLocal.Printf( "  %llu surfaces tested ( %.2f a trace ), %llu with no triangle looked at, %llu hit; %.0f vertices a trace; %.3f ms in the surfaces, %.3f ms elsewhere ( mostly the dynamic model )\n",
					  ( unsigned long long )census.surfaces, ClipCensus_Over( census.surfaces, census.modelTraces ), ( unsigned long long )census.surfacesCulled,
					  ( unsigned long long )census.surfacesHit, ClipCensus_Over( census.surfaceVerts, census.modelTraces ), census.surfaceTicks * msPerTick,
					  ( census.modelTraceTicks - census.surfaceTicks ) * msPerTick );

	gameLocal.Printf( "cull: %llu passed, %llu culled, %llu dry culled, %llu violations ( no cull is built in this version, so nothing is counted here )\n",
					  ( unsigned long long )census.cullPassed, ( unsigned long long )census.cullActiveCulled, ( unsigned long long )census.cullDryCulled,
					  ( unsigned long long )census.cullViolation );
#if !defined( ID_RETAIL )
	gameLocal.Printf( "sectorPack: %d, sectorVerify: %llu checks, %llu diffs\n",
					  g_clipSectorPack.GetInteger(), ( unsigned long long )census.sectorVerifyChecks,
					  ( unsigned long long )census.sectorVerifyDiffs );
#else
	gameLocal.Printf( "sectorPack: %d\n", g_clipSectorPack.GetInteger() );
#endif
}

/*
============
idClip::ResetCensus
============
*/
void idClip::ResetCensus()
{
	memset( &clipCensus, 0, sizeof( clipCensus ) );
	clipCensusFrameNum = -1;
}
//puncho end

/*
============
idClip::DrawClipModels
============
*/
void idClip::DrawClipModels( const idVec3& eye, const float radius, const idEntity* passEntity )
{
	int				i, num;
	idBounds		bounds;
	idClipModel*		clipModel;

	bounds = idBounds( eye ).Expand( radius );

	//puncho start - MP-A4 (K26a): the list is in the scratch arena, cut to its results
	idScratchScope scratch( "idClip::DrawClipModels" );
	idClipModel** clipModelList = scratch.Alloc< idClipModel* >( MAX_GENTITIES );
	num = idClip::ClipModelsTouchingBounds( bounds, -1, clipModelList, MAX_GENTITIES );
	scratch.Trim( clipModelList, num );
	//puncho end

	for( i = 0; i < num; i++ )
	{
		clipModel = clipModelList[i];
		if( clipModel->GetEntity() == passEntity )
		{
			continue;
		}
		if( clipModel->renderModelHandle != -1 )
		{
			gameRenderWorld->DebugBounds( colorCyan, clipModel->GetAbsBounds() );
		}
		else
		{
			collisionModelManager->DrawModel( clipModel->Handle(), clipModel->GetOrigin(), clipModel->GetAxis(), eye, radius );
		}
	}
}

/*
============
idClip::DrawModelContactFeature
============
*/
bool idClip::DrawModelContactFeature( const contactInfo_t& contact, const idClipModel* clipModel, int lifetime ) const
{
	int i;
	idMat3 axis;
	idFixedWinding winding;

	if( !GetModelContactFeature( contact, clipModel, winding ) )
	{
		return false;
	}

	axis = contact.normal.ToMat3();

	if( winding.GetNumPoints() == 1 )
	{
		gameRenderWorld->DebugLine( colorCyan, winding[0].ToVec3(), winding[0].ToVec3() + 2.0f * axis[0], lifetime );
		gameRenderWorld->DebugLine( colorWhite, winding[0].ToVec3() - 1.0f * axis[1], winding[0].ToVec3() + 1.0f * axis[1], lifetime );
		gameRenderWorld->DebugLine( colorWhite, winding[0].ToVec3() - 1.0f * axis[2], winding[0].ToVec3() + 1.0f * axis[2], lifetime );
	}
	else
	{
		for( i = 0; i < winding.GetNumPoints(); i++ )
		{
			gameRenderWorld->DebugLine( colorCyan, winding[i].ToVec3(), winding[( i + 1 ) % winding.GetNumPoints()].ToVec3(), lifetime );
		}
	}

	axis[0] = -axis[0];
	axis[2] = -axis[2];
	gameRenderWorld->DrawText( contact.material->GetName(), winding.GetCenter() - 4.0f * axis[2], 0.1f, colorWhite, axis, 1, 5000 );

	return true;
}

#if !defined( ID_RETAIL )	//puncho - dev guard (P2 review): clipSelfTest rewrites the live touchCount; test scaffolding
void idClip::SelfTest( int count, int seed )
{
	if( clipSectors == NULL )
	{
		gameLocal.Printf( "clipSelfTest: load a map first\n" );
		return;
	}
	count = idMath::ClampInt( 1, 100000, count );
	unsigned int digests[2];
	// Fixed command-only storage: never consume the game scratch arena or allocate in a query.
	static idClipModel* touched[MAX_GENTITIES];
	for( int pass = 0; pass < 2; pass++ )
	{
		if( pass == 1 )
		{
			touchCount = 0xFFFFFFFFU - count / 2;
		}
		idRandom random( seed );
		CRC32_InitChecksum( digests[pass] );
		for( int i = 0; i < count; i++ )
		{
			idVec3 center;
			for( int j = 0; j < 3; j++ )
			{
				center[j] = worldBounds[0][j] + random.RandomFloat() * ( worldBounds[1][j] - worldBounds[0][j] );
			}
			idBounds bounds( center );
			bounds.ExpandSelf( 1.0f + random.RandomFloat() * 1024.0f );
			int n = ClipModelsTouchingBounds( bounds, -1, touched, MAX_GENTITIES );
			CRC32_UpdateChecksum( digests[pass], &n, sizeof( n ) );
			for( int j = 0; j < n; j++ )
			{
				int entityNum = touched[j]->GetEntity() ? touched[j]->GetEntity()->entityNumber : ENTITYNUM_NONE;
				CRC32_UpdateChecksum( digests[pass], &entityNum, sizeof( entityNum ) );
			}
		}
		CRC32_FinishChecksum( digests[pass] );
	}
	gameLocal.Printf( "clipSelfTest: gathers %d digest 0x%08x wrap %s\n", count, digests[0], digests[0] == digests[1] ? "equal" : "DIFFERENT" );
}

//puncho start - WP-U0
/*
===============================================================

	clipTraceTest and clipSectorTest

	They print digests of what idClip returns, to compare one build with another: the same map, count and seed have to
	give the same digest. So nothing a player or a running game can change is in them:

	- The tests run in a scene of their own. The sector tree is set aside and an empty one of the same depth put in its
	  place, which only the probes are linked into, in a fixed order. No entity is a candidate, moving or not, and no
	  entity's clip model is unlinked or stamped.
	- touchCount starts over and is put back at the end, so the stamps of the real clip models stay behind it. The
	  counters of idClip are put back too.
	- The random numbers are the test's own, seeded for each case, so the first n cases are the same for every count.
	- A result is digested field by field: materials by name, no padding, and the contact only when something was hit. On a
	  miss the collision manager leaves the contact of an earlier trace in it.
	- The default and the temporary clip model are not used, and the trace models go into the cache that is not saved.

	What a test does read is the map: the collision models of its brushes, and its first opaque render surface.

	The probes name the world as their entity, so none has to be spawned. EndTest deletes them before the command returns,
	and a saved game only ever holds clip models that an entity saves.

	Everything a test needs is made before BeginTest sets the tree aside: a full render world, for one, raises an Error,
	which unloads the map, and that has to find the real tree in its place.

===============================================================
*/
typedef struct clipTestScene_s
{
	idList<idClipModel*, TAG_PHYSICS_CLIP>	probes;			// BeginTest links them; the id is the index + 1
	idList<int>				renderHandles;		// of the render model probes
	// idClip's own, while the test's are in their place
	clipSector_t* 			liveSectors;
	int						liveNumSectors;
	unsigned int			liveTouchCount;
	clipStats_t				liveMapStats;
	clipStats_t				liveStats;			// the num* counters
	uint64					liveVerifyChecks;	// CQ2: keep clipCensus untouched by tests
	uint64					liveVerifyDiffs;
} clipTestScene_t;

static void ClipTest_AddProbe( clipTestScene_t& scene, idClipModel* probe, const idVec3& origin, const idMat3& axis )
{
	probe->SetEntity( gameLocal.entities[ENTITYNUM_WORLD] );
	probe->SetId( scene.probes.Num() + 1 );
	probe->SetPosition( origin, axis );
	scene.probes.Append( probe );
}

/*
================
idClip::BeginTest

Links the probes of the scene into a tree of their own.
================
*/
void idClip::BeginTest( clipTestScene_t& scene )
{
	scene.liveSectors = clipSectors;
	scene.liveNumSectors = numClipSectors;
	scene.liveTouchCount = touchCount;
	scene.liveMapStats = mapStats;
	GetStatistics( scene.liveStats );
	scene.liveVerifyChecks = clipCensus.sectorVerifyChecks;
	scene.liveVerifyDiffs = clipCensus.sectorVerifyDiffs;

	idVec3 maxSector = vec3_origin;
	clipSectors = new( TAG_PHYSICS_CLIP ) clipSector_t[scene.liveNumSectors];
	memset( clipSectors, 0, scene.liveNumSectors * sizeof( clipSector_t ) );
	numClipSectors = 0;
	CreateClipSectors_r( 0, worldBounds, maxSector );
	touchCount = 0;
	for( int i = 0; i < scene.probes.Num(); i++ )
	{
		scene.probes[i]->Link( *this );
	}

	// the test is one open query with the profile off, so nothing it does is timed or counted for clipCensus
	queryDepth++;
	profileLevel = 0;
}

/*
================
idClip::EndTest
================
*/
void idClip::EndTest( clipTestScene_t& scene )
{
	scene.probes.DeleteContents( true );		// unlinks them
	clipLinkAllocator.FreeEmptyBlocks();		// the large ones had a link in every sector
	FreeSectorPacks( clipSectors, numClipSectors );
	delete[] clipSectors;

	clipSectors = scene.liveSectors;
	numClipSectors = scene.liveNumSectors;
	touchCount = scene.liveTouchCount;
	queryDepth--;

	mapStats = scene.liveMapStats;
	numTranslations = scene.liveStats.numTranslations;
	numRotations = scene.liveStats.numRotations;
	numMotions = scene.liveStats.numMotions;
	numRenderModelTraces = scene.liveStats.numRenderModelTraces;
	numContents = scene.liveStats.numContents;
	numContacts = scene.liveStats.numContacts;
	numGathers = scene.liveStats.numGathers;
	numGatherCandidates = scene.liveStats.numGatherCandidates;
	numTrmQueries = scene.liveStats.numTrmQueries;
	clipCensus.sectorVerifyChecks = scene.liveVerifyChecks;
	clipCensus.sectorVerifyDiffs = scene.liveVerifyDiffs;

	for( int i = 0; i < scene.renderHandles.Num(); i++ )
	{
		gameRenderWorld->FreeEntityDef( scene.renderHandles[i] );
	}
}

// Every call below draws its random numbers in a fixed order: never two draws in one expression, which the compiler may
// evaluate either way round.
static float ClipTest_Range( idRandom2& random, const float low, const float high )
{
	return low + random.RandomFloat() * ( high - low );
}

// idRandom2::RandomInt( max ) does not reach the upper half of every range
static int ClipTest_Pick( idRandom2& random, const int num )
{
	return Min( num - 1, ( int )( random.RandomFloat() * num ) );
}

static float ClipTest_Sign( idRandom2& random )
{
	return random.RandomFloat() < 0.5f ? -1.0f : 1.0f;
}

static idVec3 ClipTest_Vec( idRandom2& random, const float scale )
{
	idVec3 v;
	for( int i = 0; i < 3; i++ )
	{
		v[i] = random.CRandomFloat() * scale;
	}
	return v;
}

static idVec3 ClipTest_Point( idRandom2& random, const idBounds& bounds )
{
	idVec3 v;
	for( int i = 0; i < 3; i++ )
	{
		v[i] = ClipTest_Range( random, bounds[0][i], bounds[1][i] );
	}
	return v;
}

// a unit vector, one in four along an axis
static idVec3 ClipTest_Dir( idRandom2& random )
{
	idVec3 dir;
	const int axial = ClipTest_Pick( random, 12 );
	if( axial >= 3 )
	{
		dir = ClipTest_Vec( random, 1.0f );
		if( dir.Normalize() > 0.0f )
		{
			return dir;
		}
	}
	dir.Zero();
	dir[axial % 3] = ClipTest_Sign( random );
	return dir;
}

// one in four unrotated, one in four at 45 degrees about an axis, the rest at any angle
static idMat3 ClipTest_Axis( idRandom2& random )
{
	const int kind = ClipTest_Pick( random, 4 );
	if( kind == 0 )
	{
		return mat3_identity;
	}
	if( kind == 1 )
	{
		idVec3 about = vec3_origin;
		about[ClipTest_Pick( random, 3 )] = 1.0f;
		return idRotation( vec3_origin, about, 45.0f ).ToMat3();
	}
	idAngles angles;
	angles.pitch = ClipTest_Range( random, 0.0f, 360.0f );
	angles.yaw = ClipTest_Range( random, 0.0f, 360.0f );
	angles.roll = ClipTest_Range( random, 0.0f, 360.0f );
	return angles.ToMat3();
}

// The trace model cache takes two boxes or cylinders for the same one when their bounds are equal, so these sizes are ones
// no entity has. They do not come from the seed: the cache never shrinks, and this way it grows once.
static const int CLIP_TEST_SHAPES = 9;

static void ClipTest_Shape( const int shape, idTraceModel& trm )
{
	switch( shape )
	{
		case 0:
			trm.SetupBox( idBounds( idVec3( -15.375f, -15.375f, -15.375f ), idVec3( 15.375f, 15.375f, 15.375f ) ) );
			break;
		case 1:		// the size of an actor, with the origin at the feet
			trm.SetupBox( idBounds( idVec3( -15.875f, -15.875f, 0.0f ), idVec3( 15.875f, 15.875f, 73.625f ) ) );
			break;
		case 2:
			trm.SetupBox( idBounds( idVec3( -1.125f, -1.125f, -1.125f ), idVec3( 1.125f, 1.125f, 1.125f ) ) );
			break;
		case 3:		// a slab, with the origin off its center
			trm.SetupBox( idBounds( idVec3( -8.375f, -40.25f, -0.625f ), idVec3( 63.125f, 12.5f, 0.375f ) ) );
			break;
		case 4:
			trm.SetupCylinder( idBounds( idVec3( -13.625f, -13.625f, -20.125f ), idVec3( 13.625f, 13.625f, 20.125f ) ), 8 );
			break;
		case 5:
			trm.SetupDodecahedron( idBounds( idVec3( -12.875f, -12.875f, -12.875f ), idVec3( 12.875f, 12.875f, 12.875f ) ) );
			break;
		case 6:
			trm.SetupOctahedron( idBounds( idVec3( -10.375f, -14.125f, -18.625f ), idVec3( 10.375f, 14.125f, 18.625f ) ) );
			break;
		case 7:
			trm.SetupCone( idBounds( idVec3( -11.625f, -11.625f, -9.125f ), idVec3( 11.625f, 11.625f, 27.375f ) ), 7 );
			break;
		default:
			trm.SetupBone( 30.625f, 8.375f );
			break;
	}
}

static const int NUM_CLIP_TEST_CONTENTS = 5;
static const int clipTestContents[NUM_CLIP_TEST_CONTENTS] = { CONTENTS_SOLID, CONTENTS_BODY, CONTENTS_SOLID | CONTENTS_BODY, CONTENTS_MOVEABLECLIP, CONTENTS_TRIGGER };
static const int NUM_CLIP_TEST_MASKS = 6;
static const int clipTestMasks[NUM_CLIP_TEST_MASKS] = { MASK_ALL, MASK_ALL, MASK_SOLID, MASK_PLAYERSOLID, MASK_SHOT_BOUNDINGBOX, MASK_SHOT_RENDERMODEL };

static void ClipTest_ContactCRC( unsigned int& crc, const contactInfo_t& contact )
{
	const int type = contact.type;
	CRC32_UpdateChecksum( crc, &type, sizeof( type ) );
	CRC32_UpdateChecksum( crc, &contact.point, sizeof( contact.point ) );
	CRC32_UpdateChecksum( crc, &contact.normal, sizeof( contact.normal ) );
	CRC32_UpdateChecksum( crc, &contact.dist, sizeof( contact.dist ) );
	CRC32_UpdateChecksum( crc, &contact.contents, sizeof( contact.contents ) );
	CRC32_UpdateChecksum( crc, &contact.modelFeature, sizeof( contact.modelFeature ) );
	CRC32_UpdateChecksum( crc, &contact.trmFeature, sizeof( contact.trmFeature ) );
	CRC32_UpdateChecksum( crc, &contact.entityNum, sizeof( contact.entityNum ) );
	CRC32_UpdateChecksum( crc, &contact.id, sizeof( contact.id ) );
	const char* material = contact.material != NULL ? contact.material->GetName() : "";
	CRC32_UpdateChecksum( crc, material, idStr::Length( material ) );
}

// TraceRenderModel puts the joint in the id, which is 0 for a model without joints as it is for the world. What it leaves
// in the features tells them apart; a world contact with the same is vertex 0 of a mover on polygon 0 of that material
static bool ClipTest_OnProbe( const contactInfo_t& contact, const idMaterial* renderMaterial )
{
	return contact.id > 0 || ( renderMaterial != NULL && contact.material == renderMaterial && contact.type == CONTACT_TRMVERTEX
							   && contact.modelFeature == 0 && contact.trmFeature == 0 );
}

/*
================
ClipTest_Beside

An origin at which the mover touches one side of the probe's box: the support of its trace model along the side's normal
lies in the plane of that side.
================
*/
static idVec3 ClipTest_Beside( idRandom2& random, const idClipModel* probe, const int side, const float sign, const idTraceModel* trm, const idMat3& trmAxis )
{
	const idBounds& bounds = probe->GetBounds();
	const idMat3& axis = probe->GetAxis();
	const idVec3 normal = axis[side] * sign;

	float support = 0.0f;
	if( trm != NULL )
	{
		support = -idMath::INFINITUM;
		for( int i = 0; i < trm->numVerts; i++ )
		{
			support = Max( support, -( ( trm->verts[i] * trmAxis ) * normal ) );
		}
	}

	idVec3 local = ClipTest_Point( random, bounds );
	local[side] = sign > 0.0f ? bounds[1][side] : bounds[0][side];
	return probe->GetOrigin() + local * axis + normal * support;
}

/*
================
idClip::TraceTest

clipTraceTest: every kind of query with everything the culls of WP-CQ1 can get wrong. It runs twice in one call, the second
time over a wrap of touchCount, and says so when the two differ.
================
*/
void idClip::TraceTest( int count, int seed )
{
	enum
	{
		TEST_POINT,
		TEST_BOX,			// any shape, unrotated
		TEST_ROTATED,
		TEST_FAR,			// around the probes past 131072
		TEST_GRAZE,			// along, up to and past the side of a probe, a hair off it
		TEST_LONG,			// points across the map and beyond; shapes as far as a trace model may go
		TEST_ROTATION,
		TEST_MOTION,
		TEST_CONTACTS,
		TEST_CONTENTS,
		TEST_NUM
	};
	static const char* testNames[TEST_NUM] = { "point", "box", "rotated box", "past 131072", "grazing", "long", "Rotation", "Motion", "Contacts", "Contents" };
	// distances that decide a hit: touching, and the two epsilons movement is clipped by
	static const int NUM_GAPS = 7;
	static const float gaps[NUM_GAPS] = { 0.0f, 0.0001f, 0.01f, CM_CLIP_EPSILON - 0.01f, CM_CLIP_EPSILON + 0.01f, CM_BOX_EPSILON - 0.01f, CM_BOX_EPSILON + 0.01f };
	static const int MAX_TEST_CONTACTS = 16;

	if( clipSectors == NULL || gameLocal.entities[ENTITYNUM_WORLD] == NULL )
	{
		gameLocal.Printf( "clipTraceTest: load a map first\n" );
		return;
	}
	count = idMath::ClampInt( 1, 1000000, count );

	clipTestScene_t scene;
	idRandom2 random( seed );

	// Half of the probes are near the origin, where a gap of 0.0001 is more than the last bit of a coordinate. The others
	// are anywhere in the map, and beside it, where no brush stops a trace first.
	const int NUM_SHAPE_PROBES = 48;
	for( int i = 0; i < NUM_SHAPE_PROBES; i++ )
	{
		idTraceModel trm;
		ClipTest_Shape( i % CLIP_TEST_SHAPES, trm );
		idClipModel* probe = new( TAG_PHYSICS_CLIP ) idClipModel( trm, false );
		probe->SetContents( clipTestContents[i % NUM_CLIP_TEST_CONTENTS] );
		idVec3 origin = ClipTest_Vec( random, 256.0f );
		if( ( i & 3 ) == 1 )
		{
			origin = ClipTest_Point( random, worldBounds );
		}
		else if( ( i & 3 ) == 3 )
		{
			origin.x = worldBounds[1].x + ClipTest_Range( random, 256.0f, 1024.0f );
		}
		ClipTest_AddProbe( scene, probe, origin, ClipTest_Axis( random ) );
	}

	// Brush models of the map. They are the first models after the world; the model files that follow have a path for a
	// name, and which of those are loaded depends on what has been spawned.
	const int MAX_INLINE_PROBES = 8;
	int numInline = 0;
	for( int h = 1; h < collisionModelManager->GetNumModels() && numInline < MAX_INLINE_PROBES; h++ )
	{
		const idStr name( collisionModelManager->GetModelName( h ) );
		if( name.Length() == 0 || name.Find( '/' ) >= 0 )
		{
			break;
		}
		const idVec3 origin = ClipTest_Vec( random, 256.0f );
		ClipTest_AddProbe( scene, new( TAG_PHYSICS_CLIP ) idClipModel( name.c_str() ), origin, ClipTest_Axis( random ) );
		numInline++;
	}

	// The renderer's default box as a render model. Its own material is translucent, which ModelTrace skips, so it wears one
	// from the map.
	const idMaterial* opaque = NULL;
	const idRenderModel* area = renderModelManager->CheckModel( "_area0" );
	for( int i = 0; area != NULL && opaque == NULL && i < area->NumSurfaces(); i++ )
	{
		const idMaterial* material = area->Surface( i )->shader;
		if( material != NULL && material->IsDrawn() && material->Coverage() == MC_OPAQUE )
		{
			opaque = material;
		}
	}
	const int NUM_RENDER_PROBES = 4;
	for( int i = 0; opaque != NULL && i < NUM_RENDER_PROBES; i++ )
	{
		renderEntity_t renderEntity;
		memset( &renderEntity, 0, sizeof( renderEntity ) );
		renderEntity.hModel = renderModelManager->DefaultModel();
		renderEntity.entityNum = ENTITYNUM_NONE;
		renderEntity.customShader = opaque;
		renderEntity.bounds = renderEntity.hModel->Bounds();
		renderEntity.noShadow = true;
		renderEntity.origin = ClipTest_Vec( random, 256.0f );
		renderEntity.axis = ClipTest_Axis( random );
		const int handle = gameRenderWorld->AddEntityDef( &renderEntity );
		scene.renderHandles.Append( handle );
		ClipTest_AddProbe( scene, new( TAG_PHYSICS_CLIP ) idClipModel( handle ), renderEntity.origin, renderEntity.axis );
	}

	const int numNear = scene.probes.Num();
	const int numFar = 4;
	static const float farOrigins[numFar][3] = { { 131200.0f, 64.0f, 32.0f }, { -200000.0f, 150000.0f, -3000.0f }, { 300.0f, 100.0f, 262144.0f }, { 1000000.0f, -1000000.0f, 0.0f } };
	for( int i = 0; i < numFar; i++ )
	{
		idTraceModel trm;
		ClipTest_Shape( i, trm );
		ClipTest_AddProbe( scene, new( TAG_PHYSICS_CLIP ) idClipModel( trm, false ), idVec3( farOrigins[i][0], farOrigins[i][1], farOrigins[i][2] ), ClipTest_Axis( random ) );
	}

	idList<idClipModel*, TAG_PHYSICS_CLIP> movers;
	for( int i = 0; i < CLIP_TEST_SHAPES; i++ )
	{
		idTraceModel trm;
		ClipTest_Shape( i, trm );
		movers.Append( new( TAG_PHYSICS_CLIP ) idClipModel( trm, false ) );
	}
	BeginTest( scene );

	unsigned int inputCRC;
	unsigned int crcs[2][TEST_NUM];
	int cases[TEST_NUM], hits[TEST_NUM], probeHits[TEST_NUM];
	memset( cases, 0, sizeof( cases ) );
	memset( hits, 0, sizeof( hits ) );
	memset( probeHits, 0, sizeof( probeHits ) );
	CRC32_InitChecksum( inputCRC );

	// of the last case, which is printed
	trace_t trace;
	idVec3 start = vec3_origin;
	idVec3 end = vec3_origin;
	int result = 0;
	memset( &trace, 0, sizeof( trace ) );

	for( int pass = 0; pass < 2; pass++ )
	{
		touchCount = pass == 0 ? 0 : 0xFFFFFFFFU - count / 4;
		for( int i = 0; i < TEST_NUM; i++ )
		{
			CRC32_InitChecksum( crcs[pass][i] );
		}

		for( int i = 0; i < count; i++ )
		{
			random.SetSeed( ( unsigned int )seed * 7919U + ( unsigned int )i * 65537U );
			const int test = i % TEST_NUM;

			// the probe to aim at
			int probeNum;
			if( test == TEST_FAR )
			{
				probeNum = numNear + ClipTest_Pick( random, numFar );
			}
			else
			{
				probeNum = ClipTest_Pick( random, test < TEST_ROTATION ? numNear : scene.probes.Num() );
			}
			const idClipModel* probe = scene.probes[probeNum];

			// what moves: NULL is a point
			const idClipModel* mdl = NULL;
			idMat3 axis = mat3_identity;
			const bool point = random.RandomFloat() < 0.25f;
			if( test == TEST_BOX || test == TEST_ROTATED || ( test != TEST_POINT && !point ) )
			{
				mdl = movers[ClipTest_Pick( random, movers.Num() )];
				if( test != TEST_BOX )
				{
					// flush with the probe one time in four
					const bool flush = random.RandomFloat() < 0.25f;
					axis = flush ? probe->GetAxis() : ClipTest_Axis( random );
				}
			}
			const int contentMask = clipTestMasks[ClipTest_Pick( random, NUM_CLIP_TEST_MASKS )];

			// the side of the probe for the tests that work along one
			const int side = ClipTest_Pick( random, 3 );
			const float sign = ClipTest_Sign( random );
			const idVec3 normal = probe->GetAxis()[side] * sign;
			const idVec3& slide = probe->GetAxis()[( side + 1 ) % 3];
			const float gapSign = ClipTest_Sign( random );
			const float gap = gaps[ClipTest_Pick( random, NUM_GAPS )] * gapSign;
			const idVec3 beside = ClipTest_Beside( random, probe, side, sign, mdl != NULL ? mdl->GetTraceModel() : NULL, axis );

			// a line through the probe for the others
			const idVec3 aim = ClipTest_Point( random, probe->GetAbsBounds() );
			const idVec3 dir = ClipTest_Dir( random );
			const float before = ClipTest_Range( random, 32.0f, 512.0f );
			const float after = ClipTest_Range( random, 0.0f, 256.0f );
			start = aim - dir * before;
			end = aim + dir * after;
			idRotation rotation( start, dir, 0.0f );

			switch( test )
			{
				case TEST_GRAZE:
				{
					// from clear of the probe on one side to clear of it on the other, within CM_MAX_TRACE_DIST for a large brush model
					const float width = probe->GetBounds()[1][( side + 1 ) % 3] - probe->GetBounds()[0][( side + 1 ) % 3];
					const float reach = Min( width + 96.0f, CM_MAX_TRACE_DIST * 0.48f );
					end = beside + normal * gap;
					start = end - slide * reach;
					const int kind = ClipTest_Pick( random, 3 );
					if( kind == 0 )
					{
						end += slide * reach;				// along it
					}
					else if( kind == 1 )
					{
						start = end + normal * 32.0f;		// straight at it
					}
					else
					{
						start += normal * 4.0f;				// down to it at a small angle
					}
					break;
				}
				case TEST_LONG:
				{
					// idClip refuses a trace model that goes CM_MAX_TRACE_DIST
					const float length = mdl != NULL ? CM_MAX_TRACE_DIST - 64.0f : ClipTest_Range( random, 8192.0f, 262144.0f );
					const float share = random.RandomFloat();
					start = aim - dir * ( length * share );
					end = start + dir * length;
					break;
				}
				case TEST_ROTATION:
				{
					start = beside + normal * ClipTest_Range( random, 1.0f, 33.0f );
					end = start;
					const idVec3 pivot = start + ClipTest_Vec( random, 64.0f );
					const float angle = ClipTest_Range( random, 5.0f, 300.0f ) * sign;
					rotation.Set( pivot, dir, angle );
					break;
				}
				case TEST_MOTION:
				{
					start = beside + normal * ClipTest_Range( random, 1.0f, 33.0f );
					end = start - normal * ClipTest_Range( random, 0.0f, 64.0f );
					end += ClipTest_Vec( random, 16.0f );
					const float angle = ClipTest_Range( random, 5.0f, 120.0f ) * sign;
					rotation.Set( start, dir, angle );
					break;
				}
				case TEST_CONTACTS:
				case TEST_CONTENTS:
				{
					start = beside + normal * gap;
					end = start;
					break;
				}
			}

			if( pass == 0 )
			{
				const float angle = rotation.GetAngle();
				cases[test]++;
				CRC32_UpdateChecksum( inputCRC, &start, sizeof( start ) );
				CRC32_UpdateChecksum( inputCRC, &end, sizeof( end ) );
				CRC32_UpdateChecksum( inputCRC, &axis, sizeof( axis ) );
				CRC32_UpdateChecksum( inputCRC, &rotation.GetOrigin(), sizeof( idVec3 ) );
				CRC32_UpdateChecksum( inputCRC, &rotation.GetVec(), sizeof( idVec3 ) );
				CRC32_UpdateChecksum( inputCRC, &angle, sizeof( angle ) );
				CRC32_UpdateChecksum( inputCRC, &contentMask, sizeof( contentMask ) );
			}

			// result says whether the contact of the trace is valid: Motion returns a fraction of 1 and a contact when only the
			// translation hits
			unsigned int& crc = crcs[pass][test];
			contactInfo_t contacts[MAX_TEST_CONTACTS];
			bool onProbe = false;
			memset( &trace, 0, sizeof( trace ) );
			switch( test )
			{
				case TEST_ROTATION:
					result = Rotation( trace, start, rotation, mdl, axis, contentMask, NULL );
					break;
				case TEST_MOTION:
					result = Motion( trace, start, end, rotation, mdl, axis, contentMask, NULL );
					break;
				case TEST_CONTACTS:
				{
					idVec6 into;
					into.Zero();
					into.SubVec3( 0 ) = -normal;
					result = Contacts( contacts, MAX_TEST_CONTACTS, start, into, CONTACT_EPSILON, mdl, axis, contentMask, NULL );
					for( int j = 0; j < result; j++ )
					{
						ClipTest_ContactCRC( crc, contacts[j] );
						onProbe |= contacts[j].id > 0;
					}
					break;
				}
				case TEST_CONTENTS:
					result = Contents( start, mdl, axis, contentMask, NULL );
					break;
				default:
				{
					const bool entitiesOnly = random.RandomFloat() < 0.5f;
					if( entitiesOnly )
					{
						TranslationEntities( trace, start, end, mdl, axis, contentMask, NULL );
						result = trace.fraction < 1.0f;
						onProbe = result != 0;
					}
					else
					{
						result = Translation( trace, start, end, mdl, axis, contentMask, NULL );
					}
					break;
				}
			}

			CRC32_UpdateChecksum( crc, &result, sizeof( result ) );
			if( test != TEST_CONTACTS && test != TEST_CONTENTS )
			{
				CRC32_UpdateChecksum( crc, &trace.fraction, sizeof( trace.fraction ) );
				CRC32_UpdateChecksum( crc, &trace.endpos, sizeof( trace.endpos ) );
				CRC32_UpdateChecksum( crc, &trace.endAxis, sizeof( trace.endAxis ) );
				if( result )
				{
					ClipTest_ContactCRC( crc, trace.c );
					onProbe |= ClipTest_OnProbe( trace.c, opaque );
				}
			}
			if( pass == 0 && result )
			{
				hits[test]++;
				probeHits[test] += onProbe ? 1 : 0;
			}
		}

		for( int i = 0; i < TEST_NUM; i++ )
		{
			CRC32_FinishChecksum( crcs[pass][i] );
		}
	}
	CRC32_FinishChecksum( inputCRC );

	movers.DeleteContents( true );
	const int numProbes = scene.probes.Num();
	const int numRender = scene.renderHandles.Num();
	EndTest( scene );

	const bool repeats = memcmp( crcs[0], crcs[1], sizeof( crcs[0] ) ) == 0;
	gameLocal.Printf( "clipTraceTest: %s, count %d, seed %d: %d probes ( %d brush models, %d render models, %d past 131072 ), input 0x%08x\n",
					  gameLocal.GetMapName(), count, seed, numProbes, numInline, numRender, numFar, inputCRC );
	for( int i = 0; i < TEST_NUM; i++ )
	{
		gameLocal.Printf( "  %-12s %7d cases %7d hit %7d on a probe  digest 0x%08x%s\n", testNames[i], cases[i], hits[i], probeHits[i], crcs[0][i],
						  crcs[0][i] == crcs[1][i] ? "" : "  the second run DIFFERS" );
	}
	gameLocal.Printf( "  last case: %s from ( %.9g %.9g %.9g ) to ( %.9g %.9g %.9g ): result %d fraction %.9g end ( %.9g %.9g %.9g )\n", testNames[( count - 1 ) % TEST_NUM],
					  start.x, start.y, start.z, end.x, end.y, end.z, result, trace.fraction, trace.endpos.x, trace.endpos.y, trace.endpos.z );
	gameLocal.Printf( "clipTraceTest: digest 0x%08x, second run %s\n", CRC32_BlockChecksum( crcs[0], sizeof( crcs[0] ) ), repeats ? "equal" : "DIFFERENT" );
}

/*
================
idClip::SectorTest

clipSectorTest: what ClipModelsTouchingBounds hands back for probes and bounds of every size, on the planes between sectors,
outside the map and past 131072. The set digest does not depend on the order of the list, the order digest does; both
depend on the depth of the tree (g_clipSectorAuto), which the planes are taken from. Each list is also held against a plain
scan of the probes.
================
*/
void idClip::SectorTest( int count, int seed )
{
	// half sizes; few of the large ones, which are linked into every sector they reach
	static const int NUM_SMALL_SIZES = 5;
	static const float smallSizes[NUM_SMALL_SIZES] = { 1.375f, 7.625f, 16.875f, 33.125f, 65.625f };
	static const float largeSizes[4] = { 513.375f, 2049.625f, 513.375f, 131073.5f };

	if( clipSectors == NULL || gameLocal.entities[ENTITYNUM_WORLD] == NULL )
	{
		gameLocal.Printf( "clipSectorTest: load a map first\n" );
		return;
	}
	count = idMath::ClampInt( 1, 100000, count );

	clipTestScene_t scene;
	idRandom2 random( seed );

	const int NUM_PROBES = 512;
	const int NUM_LARGE = 8;
	for( int i = 0; i < NUM_PROBES; i++ )
	{
		const float size = i < NUM_LARGE ? largeSizes[i & 3] : smallSizes[i % NUM_SMALL_SIZES];
		idTraceModel trm;
		trm.SetupBox( size * 2.0f );
		idClipModel* probe = new( TAG_PHYSICS_CLIP ) idClipModel( trm, false );
		probe->SetContents( clipTestContents[ClipTest_Pick( random, NUM_CLIP_TEST_CONTENTS )] );

		idVec3 origin = ClipTest_Point( random, worldBounds );
		idMat3 axis = mat3_identity;
		const int place = i & 7;
		if( place == 0 )
		{
			// a side of the linked bounds exactly in the plane between two sectors: the real tree's, which the test's repeats
			const clipSector_t& sector = clipSectors[ClipTest_Pick( random, numClipSectors )];
			if( sector.axis != -1 )
			{
				origin[sector.axis] = sector.dist + ClipTest_Sign( random ) * ( size + CM_BOX_EPSILON );
			}
		}
		else if( place == 1 )
		{
			// outside the map
			const int out = ClipTest_Pick( random, 3 );
			const float off = ClipTest_Range( random, 64.0f, 4096.0f );
			const float sign = ClipTest_Sign( random );
			origin[out] = sign > 0.0f ? worldBounds[1][out] + off : worldBounds[0][out] - off;
		}
		else if( place == 2 && ( i & 8 ) )
		{
			// past 131072, at either end
			const int out = ClipTest_Pick( random, 3 );
			const float sign = ClipTest_Sign( random );
			origin[out] = sign * ClipTest_Range( random, 131072.0f, 400000.0f );
		}
		else if( place > 3 )
		{
			axis = ClipTest_Axis( random );
		}
		ClipTest_AddProbe( scene, probe, origin, axis );
		if( ( i & 15 ) == 15 )
		{
			probe->Disable();		// linked, and never handed back
		}
	}
	BeginTest( scene );

	idList<idClipModel*, TAG_PHYSICS_CLIP> touched;
	touched.SetNum( NUM_PROBES );
	int lastCase[NUM_PROBES];		// the case that handed the probe back last
	int missed = 0;
	int wrong = 0;
	int64 handedBack = 0;
	unsigned int orderCRC[2], setCRC[2];

	for( int pass = 0; pass < 2; pass++ )
	{
		touchCount = pass == 0 ? 0 : 0xFFFFFFFFU - count / 2;
		CRC32_InitChecksum( orderCRC[pass] );
		CRC32_InitChecksum( setCRC[pass] );
		for( int i = 0; i < NUM_PROBES; i++ )
		{
			lastCase[i] = -1;
		}

		for( int i = 0; i < count; i++ )
		{
			random.SetSeed( ( unsigned int )seed * 7919U + ( unsigned int )i * 65537U );

			const idClipModel* probe = scene.probes[ClipTest_Pick( random, NUM_PROBES )];
			const bool atProbe = random.RandomFloat() < 0.5f;
			idVec3 center = atProbe ? probe->GetAbsBounds().GetCenter() : ClipTest_Point( random, worldBounds );
			center += ClipTest_Vec( random, 64.0f );
			float extent = ClipTest_Range( random, 1.0f, 256.0f );
			const int kind = ClipTest_Pick( random, 32 );
			if( kind < 4 )
			{
				extent = 0.0f;
			}
			else if( kind < 6 )
			{
				extent = 4096.0f;
			}
			idBounds bounds( center );
			bounds.ExpandSelf( extent );
			if( kind == 6 )
			{
				bounds = worldBounds;
				bounds.ExpandSelf( 8192.0f );
			}
			else if( kind >= 24 )
			{
				// a side, with the epsilon the gather adds, exactly in the plane between two sectors
				const clipSector_t& sector = clipSectors[ClipTest_Pick( random, numClipSectors )];
				if( sector.axis != -1 && kind < 28 )
				{
					bounds[0][sector.axis] = sector.dist + CM_BOX_EPSILON;
					bounds[1][sector.axis] = bounds[0][sector.axis] + extent * 2.0f;
				}
				else if( sector.axis != -1 )
				{
					bounds[1][sector.axis] = sector.dist - CM_BOX_EPSILON;
					bounds[0][sector.axis] = bounds[1][sector.axis] - extent * 2.0f;
				}
			}
			const int contentMask = clipTestMasks[ClipTest_Pick( random, NUM_CLIP_TEST_MASKS )];

			const int num = ClipModelsTouchingBounds( bounds, contentMask, touched.Ptr(), NUM_PROBES );
			CRC32_UpdateChecksum( orderCRC[pass], &num, sizeof( num ) );
			CRC32_UpdateChecksum( setCRC[pass], &num, sizeof( num ) );
			for( int j = 0; j < num; j++ )
			{
				const int id = touched[j]->GetId();
				CRC32_UpdateChecksum( orderCRC[pass], &id, sizeof( id ) );
				if( lastCase[id - 1] == i )
				{
					wrong++;		// in the list twice
				}
				lastCase[id - 1] = i;
			}
			handedBack += num;

			// the same test on every probe, in the order of their ids
			idBounds expanded;
			expanded[0] = bounds[0] - vec3_boxEpsilon;
			expanded[1] = bounds[1] + vec3_boxEpsilon;
			for( int j = 0; j < NUM_PROBES; j++ )
			{
				const idClipModel* check = scene.probes[j];
				const bool expected = check->IsEnabled() && ( check->GetContents() & contentMask ) != 0 && check->GetAbsBounds().IntersectsBounds( expanded );
				const bool got = lastCase[j] == i;
				missed += expected && !got ? 1 : 0;
				wrong += got && !expected ? 1 : 0;
				if( got )
				{
					CRC32_UpdateChecksum( setCRC[pass], &j, sizeof( j ) );
				}
			}
		}
		CRC32_FinishChecksum( orderCRC[pass] );
		CRC32_FinishChecksum( setCRC[pass] );
	}

	// CQ2: dynamic mutation parity pass (after the baseline digests above so their CRCs stay untouched).
	// Exercises unlinks, relinks (growth + compaction + drain), Enable/Disable, SetContents, SetOwner,
	// Translate, and touchCount wraparound; checks exact pointer order and CENSUS counts against legacy walk.
	int packChecks = 0;
	int packDiffs = 0;
	{
		idList<idClipModel*, TAG_PHYSICS_CLIP> legacyList;
		idList<idClipModel*, TAG_PHYSICS_CLIP> packedList;
		legacyList.SetNum( NUM_PROBES );
		packedList.SetNum( NUM_PROBES );
		idRandom2 mutRandom( ( unsigned int )seed ^ 0x5A5A5A5AU );
		const int MUT_STEPS = 256;
		const idVec3 clusterCenter = worldBounds.GetCenter();

		for( int step = 0; step < MUT_STEPS; step++ )
		{
			if( ( step & 31 ) == 0 )
			{
				for( int i = NUM_LARGE; i < 64 && i < NUM_PROBES; i++ )
				{
					const idVec3 pos = clusterCenter + ClipTest_Vec( mutRandom, 32.0f );
					const idMat3 axis = ClipTest_Axis( mutRandom );
					scene.probes[i]->Link( *this, gameLocal.entities[ENTITYNUM_WORLD], scene.probes[i]->GetId(), pos, axis );
				}
			}
			else
			{
				for( int i = NUM_LARGE; i < 64 && i < NUM_PROBES; i++ )
				{
					if( scene.probes[i]->IsLinked() )
					{
						scene.probes[i]->Link( *this );
					}
				}
			}

			if( step == MUT_STEPS / 2 )
			{
				touchCount = 0xFFFFFFFFU - 4;
			}

			for( int m = 0; m < 8; m++ )
			{
				const int idx = NUM_LARGE + ClipTest_Pick( mutRandom, NUM_PROBES - NUM_LARGE );
				idClipModel* const p = scene.probes[idx];
				const int op = ClipTest_Pick( mutRandom, 9 );
				switch( op )
				{
					case 0:
						p->Unlink();
						break;
					case 1:
					case 2:
					{
						const idVec3 pos = ( idx < 64 ) ? ( clusterCenter + ClipTest_Vec( mutRandom, 48.0f ) ) : ClipTest_Point( mutRandom, worldBounds );
						const idMat3 axis = ClipTest_Axis( mutRandom );
						p->Link( *this, gameLocal.entities[ENTITYNUM_WORLD], p->GetId(), pos, axis );
						break;
					}
					case 3:
						p->Disable();
						break;
					case 4:
						p->Enable();
						break;
					case 5:
						p->SetContents( clipTestContents[ClipTest_Pick( mutRandom, NUM_CLIP_TEST_CONTENTS )] );
						break;
					case 6:
						p->SetContents( 0 );
						break;
					case 7:
						p->Translate( ClipTest_Vec( mutRandom, 16.0f ) );
						p->Link( *this );
						break;
					default:
						p->SetOwner( ( m & 1 ) ? gameLocal.entities[ENTITYNUM_WORLD] : NULL );
						break;
				}
			}

			if( ( step & 31 ) == 31 )
			{
				for( int i = NUM_LARGE; i < 64 && i < NUM_PROBES; i++ )
				{
					scene.probes[i]->Unlink();
				}
			}

			const idVec3 qCenter = ( step & 1 ) ? ( clusterCenter + ClipTest_Vec( mutRandom, 64.0f ) ) : ClipTest_Point( mutRandom, worldBounds );
			idBounds qBounds( qCenter );
			qBounds.ExpandSelf( ClipTest_Range( mutRandom, 8.0f, 512.0f ) );
			const int qMask = clipTestMasks[ClipTest_Pick( mutRandom, NUM_CLIP_TEST_MASKS )];

			listParms_t legParms;
			legParms.bounds[0] = qBounds[0] - vec3_boxEpsilon;
			legParms.bounds[1] = qBounds[1] + vec3_boxEpsilon;
			legParms.contentMask = qMask;
			legParms.list = legacyList.Ptr();
			legParms.count = 0;
			legParms.maxCount = NUM_PROBES;
			legParms.nodes = legParms.sectors = legParms.links = legParms.repeats = 0;

			listParms_t packParms = legParms;
			packParms.list = packedList.Ptr();

			AdvanceTouchCount();
			ClipModelsTouchingBounds_r< true >( clipSectors, legParms );
			AdvanceTouchCount();
			ClipModelsTouchingBoundsPacked_r< true >( clipSectors, packParms );

			packChecks++;
			bool match = ( legParms.count == packParms.count ) &&
						 ( legParms.nodes == packParms.nodes ) &&
						 ( legParms.sectors == packParms.sectors ) &&
						 ( legParms.links == packParms.links ) &&
						 ( legParms.repeats == packParms.repeats );
			if( match )
			{
				for( int j = 0; j < legParms.count; j++ )
				{
					if( legacyList[j] != packedList[j] )
					{
						match = false;
						break;
					}
				}
			}
			if( !match )
			{
				packDiffs++;
			}
		}
	}

	const int numSectors = numClipSectors;
	EndTest( scene );

	const bool repeats = orderCRC[0] == orderCRC[1] && setCRC[0] == setCRC[1];
	gameLocal.Printf( "clipSectorTest: %s, count %d, seed %d: %d probes in %d sectors and nodes ( depth %d ), %.2f handed back a gather\n",
					  gameLocal.GetMapName(), count, seed, NUM_PROBES, numSectors, sectorDepth, ( double )handedBack / ( 2.0 * count ) );
	gameLocal.Printf( "clipSectorTest: set digest 0x%08x, order digest 0x%08x, second run %s; against a plain scan %d missed, %d wrong: %s\n",
					  setCRC[0], orderCRC[0], repeats ? "equal" : "DIFFERENT", missed, wrong, repeats && missed == 0 && wrong == 0 ? "PASS" : "FAIL" );
	gameLocal.Printf( "clipSectorTest: pack parity %d gathers (links, unlinks, enable/disable, contents, wrap): %d diffs: %s\n",
					  packChecks, packDiffs, packDiffs == 0 ? "PASS" : "FAIL" );
}
//puncho end
#endif

uint64 idClip::BeginQuery( clipQuery_t type ) const
{
	const bool outermost = queryDepth++ == 0;
	//puncho start - WP-U0: the level is latched for the whole query, so one that is open is counted to its end or not at all
	if( outermost )
	{
		profileLevel = g_clipProfile.GetInteger();
	}
	if( profileLevel <= 0 )
	{
		return 0;
	}
	ClipCensus_Begin( type, queryDepth - 1 );
	return outermost ? Sys_Microseconds() : 0;
	//puncho end
}

void idClip::EndQuery( uint64 start ) const
{
	assert( queryDepth > 0 );
	queryDepth--;
	//puncho start - WP-U0
	if( profileLevel <= 0 )
	{
		return;
	}
	//puncho end
	if( start != 0 )
	{
		mapStats.usQueries += ( unsigned int )( Sys_Microseconds() - start );
	}
	ClipCensus_End( queryDepth );	//puncho - WP-U0
}
