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

#ifndef __STATICPROPTABLE_H__
#define __STATICPROPTABLE_H__

/*
===============================================================================

	WP-AD8: Non-entity solid static prop clip table.

	Owns a fixed, immovable heap array of idClipModel entries for eligible
	dmap-inlined solid static props so they never consume gentity slots while
	preserving full collision, sector linking, and contact-feature lookup via
	ENTITYNUM_WORLD with clip model id = row + 1.

===============================================================================
*/

class idClip;
class idClipModel;
class idEntity;
class idHashIndex;
class idMapFile;
struct aasMapStaticRef_t;

enum staticPropRowFlags_t : uint8
{
	STATICPROP_FLAG_AVOIDABLE		= BIT( 0 ),
	STATICPROP_FLAG_ARCH			= BIT( 1 ),
	STATICPROP_FLAG_AAS_SOLID		= BIT( 2 ),
	STATICPROP_FLAG_FORCE_OBSTACLE	= BIT( 3 ),
	STATICPROP_FLAG_ARCH_CHECKED	= BIT( 4 )
};

struct staticPropMeta_t
{
	int32	mapEntityIndex;	// positional index in idMapFile::entities (1..N-1)
	int32	propGridSlot;	// WP-AD5 aiPropObstacles slot (-1 if not in prop grid)
	uint8	flags;			// staticPropRowFlags_t
	uint8	pad[3];
};
compile_time_assert( sizeof( staticPropMeta_t ) == 12 );

class idStaticPropTable
{
public:
	idStaticPropTable()
		: clipModels( NULL )
		, meta( NULL )
		, numRows( 0 )
		, linked( false )
	{
	}
	~idStaticPropTable();

	idStaticPropTable( const idStaticPropTable& ) = delete;
	idStaticPropTable& operator=( const idStaticPropTable& ) = delete;

	void						BuildFromMap( const idMapFile* mapFile, bool active, const idHashIndex* prebuiltRefHash = NULL, const idList<aasMapStaticRef_t>* prebuiltRefs = NULL );
	void						BindAndLinkAll( idClip& clip, idEntity* worldEnt );
	void						UnlinkAll();
	void						Shutdown();

	int							Num() const
	{
		return numRows;
	}
	bool						IsLinked() const
	{
		return linked;
	}
	bool						IsMapEntityRow( int mapEntityIndex ) const
	{
		return ( mapEntityIndex >= 0 && mapEntityIndex < mapEntityToRow.Num() && mapEntityToRow[mapEntityIndex] >= 0 );
	}
	int							MapEntityToRow( int mapEntityIndex ) const
	{
		if( mapEntityIndex < 0 || mapEntityIndex >= mapEntityToRow.Num() )
		{
			return -1;
		}
		return mapEntityToRow[mapEntityIndex];
	}

	const idClipModel*			GetClipModel( int row ) const;
	idClipModel*				GetClipModelMutable( int row );
	cmHandle_t					GetCMHandle( int row ) const;

	const staticPropMeta_t&		GetMeta( int row ) const
	{
		assert( row >= 0 && row < numRows && meta != NULL );
		return meta[row];
	}
	staticPropMeta_t&			GetMetaMutable( int row )
	{
		assert( row >= 0 && row < numRows && meta != NULL );
		return meta[row];
	}

	size_t						MemoryBytes() const;

private:
	idClipModel*						clipModels;
	staticPropMeta_t*					meta;
	int									numRows;
	bool								linked;
	idList<int32, TAG_PHYSICS_CLIP>		mapEntityToRow;
};

#endif /* !__STATICPROPTABLE_H__ */
