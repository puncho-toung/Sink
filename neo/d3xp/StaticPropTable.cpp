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

#include "Game_local.h"
#include "StaticPropTable.h"
#include "../aas/AASFile.h"

compile_time_assert( CLIPMODEL_ID_TO_JOINT_HANDLE( 1 ) == INVALID_JOINT );

namespace
{
struct staticPropCandidate_t
{
	int32	mapEntityIndex;
	idStr	modelName;
	idVec3	origin;
	idMat3	axis;
	uint8	flags;
};
}

/*
================
idStaticPropTable::~idStaticPropTable
================
*/
idStaticPropTable::~idStaticPropTable()
{
	Shutdown();
}

/*
================
idStaticPropTable::BuildFromMap

  Scans map entities for eligible solid static props, validates collision models
  and bounds into a temporary candidate list, then allocates clipModels[] and
  meta[] once so clipModel pointers remain immovable for sector clipLinks.
================
*/
void idStaticPropTable::BuildFromMap( const idMapFile* mapFile, bool active, const idHashIndex* prebuiltRefHash, const idList<aasMapStaticRef_t>* prebuiltRefs )
{
	Shutdown();

	if( !active || mapFile == NULL || mapFile->GetNumEntities() <= 1 || collisionModelManager == NULL )
	{
		return;
	}

	const int numMapEntities = mapFile->GetNumEntities();
	mapEntityToRow.SetNum( numMapEntities );
	for( int i = 0; i < numMapEntities; i++ )
	{
		mapEntityToRow[i] = -1;
	}

	idHashIndex localRefHash;
	idList<aasMapStaticRef_t> localRefs;
	if( prebuiltRefHash == NULL || prebuiltRefs == NULL )
	{
		AAS_BuildMapStaticRefs( mapFile, localRefHash, localRefs );
		prebuiltRefHash = &localRefHash;
		prebuiltRefs = &localRefs;
	}
	const idHashIndex& refHash = *prebuiltRefHash;
	const idList<aasMapStaticRef_t>& refs = *prebuiltRefs;

	// Keep row id = r + 1 strictly positive in int32 and MAX_GENTITIES + numRows
	// within both idScratchStack::Alloc<idClipModel*> arithmetic and 1/4 of the live
	// scratch arena so 4-deep nested queries fit cleanly on large prop maps.
	int maxRowCap = ( INT_MAX / ( int )sizeof( idClipModel* ) ) - MAX_GENTITIES - 1;
	if( threadScratchStack != NULL )
	{
		const int arenaQuarterBytes = Max( 0, threadScratchStack->Capacity() / 4 );
		const int arenaRowCap = ( arenaQuarterBytes / ( int )sizeof( idClipModel* ) ) - MAX_GENTITIES;
		maxRowCap = Min( maxRowCap, Max( 0, arenaRowCap ) );
	}

	idList<staticPropCandidate_t, TAG_PHYSICS_CLIP> candidates;
	idStr reason;

	for( int e = 1; e < numMapEntities; e++ )
	{
		common->UpdateLevelLoadPacifier();

		const idMapEntity* mapEnt = mapFile->GetEntity( e );
		if( mapEnt == NULL )
		{
			continue;
		}

		const idDict& args = mapEnt->epairs;
		const char* classname = args.GetString( "classname" );
		const idDict* entityDefDict = ( classname[0] != '\0' ) ? gameLocal.FindEntityDefDict( classname, false ) : NULL;

		reason.Clear();
		if( !AAS_MapStaticPropRowEligible( mapFile, e, refHash, refs, entityDefDict, reason ) )
		{
			continue;
		}

		idStr modelName = args.GetString( "model" );
		if( modelName.IsEmpty() && entityDefDict != NULL )
		{
			modelName = entityDefDict->GetString( "model" );
		}
		if( modelName.IsEmpty() )
		{
			continue;
		}

		idVec3 origin = vec3_origin;
		idMat3 axis = mat3_identity;
		bool hasNonUnitScale = false;
		bool hasNonOrthonormalRot = false;
		idVec3 scaleVec( 1.0f, 1.0f, 1.0f );
		if( !AAS_ExtractMapEntityTransform( args, origin, axis, hasNonUnitScale, hasNonOrthonormalRot, scaleVec ) )
		{
			continue;
		}
		if( hasNonUnitScale || hasNonOrthonormalRot )
		{
			continue;
		}

		cmHandle_t cmHandle = -1;
		if( !collisionModelManager->LoadModel( modelName.c_str(), false, cmHandle ) )
		{
			continue;
		}

		int contents = 0;
		if( !collisionModelManager->GetModelContents( cmHandle, contents ) || ( contents & CONTENTS_SOLID ) == 0 )
		{
			continue;
		}

		idBounds bounds;
		bounds.Clear();
		if( !collisionModelManager->GetModelBounds( cmHandle, bounds ) || bounds.IsCleared() )
		{
			continue;
		}

		if( candidates.Num() >= maxRowCap )
		{
			gameLocal.Warning( "idStaticPropTable::BuildFromMap: row cap (%d) reached; remaining static props will spawn as entities", maxRowCap );
			break;
		}

		staticPropCandidate_t& c = candidates.Alloc();
		c.mapEntityIndex = e;
		c.modelName = modelName;
		c.origin = origin;
		c.axis = axis;
		c.flags = 0;
	}

	if( candidates.Num() <= 0 )
	{
		mapEntityToRow.Clear();
		return;
	}

	const int count = candidates.Num();
	clipModels = new( TAG_PHYSICS_CLIP ) idClipModel[count];
	meta = new( TAG_PHYSICS_CLIP ) staticPropMeta_t[count];
	numRows = count;

	for( int r = 0; r < numRows; r++ )
	{
		const staticPropCandidate_t& c = candidates[r];
		if( !clipModels[r].LoadModel( c.modelName.c_str() ) )
		{
			clipModels[r].SetContents( 0 );
			clipModels[r].SetPosition( c.origin, c.axis );
			clipModels[r].SetId( r + 1 );
			clipModels[r].SetEntity( NULL );
			clipModels[r].Disable();

			meta[r].mapEntityIndex = c.mapEntityIndex;
			meta[r].propGridSlot = -1;
			meta[r].flags = 0;
			memset( meta[r].pad, 0, sizeof( meta[r].pad ) );
			continue;
		}

		// Match idStaticEntity::Spawn() solidity (CONTENTS_SOLID) for trace parity.
		clipModels[r].SetContents( CONTENTS_SOLID );
		clipModels[r].SetPosition( c.origin, c.axis );
		clipModels[r].SetId( r + 1 );
		clipModels[r].SetEntity( NULL );
		clipModels[r].Enable();

		meta[r].mapEntityIndex = c.mapEntityIndex;
		meta[r].propGridSlot = -1;
		meta[r].flags = c.flags;
		memset( meta[r].pad, 0, sizeof( meta[r].pad ) );

		mapEntityToRow[c.mapEntityIndex] = r;
	}
}

/*
================
idStaticPropTable::BindAndLinkAll
================
*/
void idStaticPropTable::BindAndLinkAll( idClip& clip, idEntity* worldEnt )
{
	if( numRows == 0 || clipModels == NULL || worldEnt == NULL )
	{
		return;
	}

	assert( worldEnt->entityNumber == ENTITYNUM_WORLD );

	if( linked )
	{
		UnlinkAll();
	}

	for( int r = 0; r < numRows; r++ )
	{
		if( !clipModels[r].IsEnabled() )
		{
			continue;
		}
		clipModels[r].Link( clip, worldEnt, r + 1, clipModels[r].GetOrigin(), clipModels[r].GetAxis() );
	}

	linked = true;
}

/*
================
idStaticPropTable::UnlinkAll
================
*/
void idStaticPropTable::UnlinkAll()
{
	if( clipModels != NULL )
	{
		for( int r = 0; r < numRows; r++ )
		{
			clipModels[r].Unlink();
			clipModels[r].SetEntity( NULL );
		}
	}
	linked = false;
}

/*
================
idStaticPropTable::Shutdown
================
*/
void idStaticPropTable::Shutdown()
{
	UnlinkAll();
	delete[] clipModels;
	clipModels = NULL;
	delete[] meta;
	meta = NULL;
	mapEntityToRow.Clear();
	numRows = 0;
}

/*
================
idStaticPropTable::GetClipModel
================
*/
const idClipModel* idStaticPropTable::GetClipModel( int row ) const
{
	if( row < 0 || row >= numRows || clipModels == NULL )
	{
		return NULL;
	}
	return &clipModels[row];
}

/*
================
idStaticPropTable::GetClipModelMutable
================
*/
idClipModel* idStaticPropTable::GetClipModelMutable( int row )
{
	if( row < 0 || row >= numRows || clipModels == NULL )
	{
		return NULL;
	}
	return &clipModels[row];
}

/*
================
idStaticPropTable::GetCMHandle
================
*/
cmHandle_t idStaticPropTable::GetCMHandle( int row ) const
{
	if( row < 0 || row >= numRows || clipModels == NULL || ( !clipModels[row].IsEnabled() && clipModels[row].GetContents() == 0 ) )
	{
		return -1;
	}
	return clipModels[row].Handle();
}

/*
================
idStaticPropTable::MemoryBytes
================
*/
size_t idStaticPropTable::MemoryBytes() const
{
	return sizeof( *this )
		   + ( size_t )numRows * ( sizeof( idClipModel ) + sizeof( staticPropMeta_t ) )
		   + mapEntityToRow.Allocated();
}
