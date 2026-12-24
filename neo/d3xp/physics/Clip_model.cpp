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
#include "Clip_local.h"

static idCVar g_clipSectorAuto( "g_clipSectorAuto", "0", CVAR_GAME | CVAR_BOOL, "scale clip sector depth by map extent at load; off until stock-map census passes" );
idCVar g_clipSectorPack( "g_clipSectorPack", "1", CVAR_GAME | CVAR_INTEGER, "1 = gather clip models from contiguous per-sector packed arrays, 0 = legacy linked-list walk", 0, 1 );
#if !defined( ID_RETAIL )
idCVar g_clipSectorVerify( "g_clipSectorVerify", "0", CVAR_GAME | CVAR_BOOL, "run both packed and legacy sector walks on every gather and count differences for clipCensus" );
#endif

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

void Clip_FreeSectorPacks( clipSector_t* sectors, int count )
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
	return ( traceModelCache.Num() + traceModelCache_Unsaved.Num() ) * sizeof( trmCache_t );
}

/*
===============
idClipModel::GetTraceModelCacheCount
===============
*/
int idClipModel::GetTraceModelCacheCount()
{
	return traceModelCache.Num();
}

/*
===============
Clip_GetUnsavedTraceModelCacheCount
===============
*/
int Clip_GetUnsavedTraceModelCacheCount()
{
	return traceModelCache_Unsaved.Num();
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
	entry->expandedBounds = Clip_ExpandTraceModelBounds( entry->trm );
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
		entry->expandedBounds = Clip_ExpandTraceModelBounds( entry->trm );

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
	if( sjIndex >= 0 ) SJChanged( true );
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
	if( sjIndex >= 0 ) SJChanged( true );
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
	if( sjIndex >= 0 ) SJChanged( true );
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
	touchSlot = INVALID_TOUCH_SLOT;
	clipWorld = NULL;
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
	sjOwner = model->sjOwner;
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
	touchSlot = INVALID_TOUCH_SLOT;
	clipWorld = NULL;
}

/*
================
idClipModel::~idClipModel
================
*/
idClipModel::~idClipModel()
{
	if( sjIndex >= 0 ) SJRetire();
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
	if( sjIndex >= 0 ) SJRetire();
	idStr collisionModelName;
	bool linked;

	savefile->ReadBool( enabled );
	savefile->ReadObject( reinterpret_cast<idClass*&>( entity ) );
	savefile->ReadInt( id );
	savefile->ReadObject( reinterpret_cast<idClass*&>( owner ) );
	// Owners can be later in the restore stream. The slot table is ready.
	sjOwner = 0;
	if( owner )
	{
		for( int i = 0; i < MAX_GENTITIES; ++i )
		{
			if( gameLocal.entities[i] == owner )
			{
				sjOwner = ( unsigned( gameLocal.spawnIds[i] ) << GENTITYNUM_BITS ) | unsigned( i );
				break;
			}
		}
	}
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
	if( clipWorld != NULL && touchSlot != INVALID_TOUCH_SLOT )
	{
		clipWorld->FreeTouchSlot( touchSlot );
	}
	touchSlot = INVALID_TOUCH_SLOT;
	clipWorld = NULL;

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
	return Handle( NULL );
}

/*
================
idClipModel::Handle
================
*/
cmHandle_t idClipModel::Handle( cmQueryContext_t* ctx ) const
{
	assert( renderModelHandle == -1 );
	if( collisionModelLoaded )	//puncho - R1.3: a loaded model includes the world's handle 0
	{
		return collisionModelHandle;
	}
	else if( traceModelIndex != -1 )
	{
		if( ctx != NULL )
		{
			return collisionModelManager->SetupTrmModelWithContext( ctx, *GetCachedTraceModel( traceModelIndex ), material );
		}
		return collisionModelManager->SetupTrmModel( *GetCachedTraceModel( traceModelIndex ), material );
	}
	else
	{
		// this happens in multiplayer on the combat models
		if( ctx == NULL )
		{
			gameLocal.Warning( "idClipModel::Handle: clip model %d on '%s' (%x) is not a collision or trace model",
							   id, entity != NULL ? entity->name.c_str() : "<null>", entity != NULL ? entity->entityNumber : -1 );
		}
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
idClipModel::UnlinkSectorNodes
===============
*/
void idClipModel::UnlinkSectorNodes()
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
idClipModel::Unlink
===============
*/
void idClipModel::Unlink()
{
	if( sjIndex >= 0 ) SJChanged();
	UnlinkSectorNodes();

	if( clipWorld != NULL && touchSlot != INVALID_TOUCH_SLOT )
	{
		clipWorld->FreeTouchSlot( touchSlot );
		touchSlot = INVALID_TOUCH_SLOT;
		clipWorld = NULL;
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

	if( bounds.IsCleared() )
	{
		if( clipLinks || ( clipWorld != NULL && touchSlot != INVALID_TOUCH_SLOT ) )
		{
			Unlink();
		}
		return;
	}

	if( clipWorld == &clp && touchSlot != INVALID_TOUCH_SLOT )
	{
		if( clipLinks )
		{
			UnlinkSectorNodes();	// unlink from old sectors while preserving touchSlot
		}
	}
	else
	{
		if( clipLinks || ( clipWorld != NULL && touchSlot != INVALID_TOUCH_SLOT ) )
		{
			Unlink();	// unlink from old position / previous clipWorld
		}
		touchSlot = clp.AllocTouchSlot();
		clipWorld = &clp;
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
	SJLinked( &clp == &gameLocal.clip );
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
	nextTouchSlot = 0;
#if !defined( ID_RETAIL )
	verifyBuffer = NULL;
	verifyBufferCap = 0;
#endif
	numRotations = numTranslations = numMotions = numRenderModelTraces = numContents = numContacts = 0;
	numGathers = numGatherCandidates = numTrmQueries = numDeferredRenderTraces = 0;	//puncho - ai-harness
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
	nextTouchSlot = 0;
	freeTouchSlots.Clear();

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
	numGathers = numGatherCandidates = numTrmQueries = numDeferredRenderTraces = 0;	//puncho - ai-harness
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
		Clip_FreeSectorPacks( clipSectors, numClipSectors );
		delete[] clipSectors;
		clipSectors = NULL;
	}
	numClipSectors = 0;
	nextTouchSlot = 0;
	freeTouchSlots.Clear();

#if !defined( ID_RETAIL )
	if( verifyBuffer != NULL )
	{
		Mem_Free( verifyBuffer );
		verifyBuffer = NULL;
	}
	verifyBufferCap = 0;
#endif

	// free the trace model used for the defaultClipModel
	if( defaultClipModel.traceModelIndex != -1 )
	{
		idClipModel::FreeTraceModel( defaultClipModel.traceModelIndex );
		defaultClipModel.traceModelIndex = -1;
	}

	clipLinkAllocator.Shutdown();
}

/*
===============
idClip::AllocTouchSlot
===============
*/
uint32 idClip::AllocTouchSlot()
{
	if( freeTouchSlots.Num() > 0 )
	{
		const int last = freeTouchSlots.Num() - 1;
		const uint32 slot = freeTouchSlots[last];
		freeTouchSlots.SetNum( last );
		return slot;
	}
	return nextTouchSlot++;
}

/*
===============
idClip::FreeTouchSlot
===============
*/
void idClip::FreeTouchSlot( uint32 slot )
{
	if( clipSectors == NULL || slot == idClipModel::INVALID_TOUCH_SLOT || slot >= nextTouchSlot )
	{
		return;
	}
	freeTouchSlots.Append( slot );
}

/*
===============
idClip::GetMaxTouchSlot
===============
*/
uint32 idClip::GetMaxTouchSlot() const
{
	return ( nextTouchSlot > 0 ) ? ( nextTouchSlot - 1 ) : 0u;
}
