/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2025 Robert Beckebans

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "dmap.h"
#include "CompilerPhase.h" //puncho - TC0
#include "../../../renderer/ProcCooker.h"
#include "../../../framework/BinaryContainer.h"
#include "../../../framework/AtomicFileStage.h"
#include "../../../framework/PositionedIO.h"
#include <cmath>
#include <vector>	//puncho - Phase 2C wave 2: dmap_groupIndex

//=================================================================================


#if 0

should we try and snap values very close to 0.5, 0.25, 0.125, etc ?

	do we write out normals, or just a "smooth shade" flag ?
		resolved : normals.  otherwise adjacent facet shaded surfaces get their
		vertexes merged, and they would have to be split apart before drawing

		do we save out "wings" for shadow silhouette info ?


#endif

			static int c_totalObjVerts = 0;

#define	AREANUM_DIFFERENT	-2
/*
=============
PruneNodes_r

Any nodes that have all children with the same
area can be combined into a single leaf node

Returns the area number of all children, or
AREANUM_DIFFERENT if not the same.
=============
*/
int	PruneNodes_r( node_t* node )
{
	int		a1, a2;

	if( node->planenum == PLANENUM_LEAF )
	{
		return node->area;
	}

	a1 = PruneNodes_r( node->children[0] );
	a2 = PruneNodes_r( node->children[1] );

	if( a1 != a2 || a1 == AREANUM_DIFFERENT )
	{
		return AREANUM_DIFFERENT;
	}

	// free all the nodes below this point
	FreeTreePortals_r( node->children[0] );
	FreeTreePortals_r( node->children[1] );
	FreeTree_r( node->children[0] );
	FreeTree_r( node->children[1] );

	// change this node to a leaf
	node->planenum = PLANENUM_LEAF;
	node->area = a1;

	return a1;
}

static void WriteFloat( idFile* f, float v )
{
	const float r = idMath::Rint( v );
	if( idMath::Fabs( v - r ) < 0.001 && std::fabs( ( double )r ) < 2147483000.0 )
	{
		f->WriteFloatString( "%i ", ( int )r );
	}
	else
	{
		f->WriteFloatString( "%f ", v );
	}
}

void Write1DMatrix( idFile* f, int x, float* m )
{
	int		i;

	f->WriteFloatString( "( " );

	for( i = 0; i < x; i++ )
	{
		WriteFloat( f, m[i] );
	}

	f->WriteFloatString( ") " );
}

//puncho - R0 S1: node planes at full precision. WriteFloat snaps a component within 0.001 of an integer
// to it, which tilts a near-axial plane; nine significant digits bring back every float bit for bit.
// Not static: the acoustic probes (acoustic_probes.cpp, R-SB1b-26) write a node plane with it, to hold the
// plane as the game will read it; declared in acoustic.h beside Write1DMatrix
void WritePlane( idFile* f, const idPlane& plane )
{
	f->WriteFloatString( "( %.9g %.9g %.9g %.9g ) ", plane[0], plane[1], plane[2], plane[3] );
}


/*
==============
MatchVert
==============
*/
#define	XYZ_EPSILON	0.01
#define	ST_EPSILON	0.001
#define	COSINE_EPSILON	0.999

//puncho - WP-G1: cell size of the welding grid. It has to be more than twice XYZ_EPSILON so that
//two vertexes that can weld are always in the same cell or in neighbouring cells
#define	WELD_CELL_SIZE		0.05f
#define	WELD_INV_CELL_SIZE	( 1.0f / WELD_CELL_SIZE )

//puncho - camera-relative dmap st: aST and bST are the full st, the half floats of a and b are relative to their triangle's stBase
static bool MatchVert( const idDrawVert* a, const idVec2& aST, const idDrawVert* b, const idVec2& bST, const bool compareColor )
{
	if( idMath::Fabs( a->xyz[0] - b->xyz[0] ) > XYZ_EPSILON )
	{
		return false;
	}
	if( idMath::Fabs( a->xyz[1] - b->xyz[1] ) > XYZ_EPSILON )
	{
		return false;
	}
	if( idMath::Fabs( a->xyz[2] - b->xyz[2] ) > XYZ_EPSILON )
	{
		return false;
	}

	if( idMath::Fabs( aST.x - bST.x ) > ST_EPSILON )	//puncho - camera-relative dmap st
	{
		return false;
	}
	if( idMath::Fabs( aST.y - bST.y ) > ST_EPSILON )
	{
		return false;
	}

	// only where the colour is written: the verts of a surface without colour hold whatever
	// colour the tris were made with, and comparing it would change which verts weld
	if( compareColor && a->GetColor() != b->GetColor() )
	{
		return false;
	}

	// RB begin
	// if the normal is 0 (smoothed normals), consider it a match
	if( a->GetNormal().Length() == 0 && b->GetNormal().Length() == 0 )
	{
		return true;
	}

	// otherwise do a dot-product cosine check
	if( ( a->GetNormal() * b->GetNormal() ) < COSINE_EPSILON )
	{
		return false;
	}
	// RB end

	return true;
}

/*
====================
WeldCellKey

Spatial hash key for one cell of the welding grid.
====================
*/
static int WeldCellKey( const int ix, const int iy, const int iz )
{
	return ( int )( ( ( ( uint32 ) ix * 73856093u ) ^ ( ( uint32 ) iy * 19349663u ) ^ ( ( uint32 ) iz * 83492791u ) ) & 0x7fffffffu );
}

/*
====================
ShareMapTriVerts

Converts independent triangles to shared vertex triangles

Takes the tris in list order and stops before the first one whose new vertexes
would push the surface past maxVerts; that tri and all after it come back in
rest (NULL when everything fit) for the caller to share into the next surface.
A surface under the cap is built exactly as it was before the cap existed.

The colour is copied always and only tells verts apart when carriesColor is set,
the surfaces written with PROC_VERTEX_FORMAT_COLOR.

texCoords gets the full st of each shared vertex: the half floats in
uTri->verts hold only what is left after the triangle's stBase
====================
*/
srfTriangles_t*	ShareMapTriVerts( const mapTri_t* tris, const int maxVerts, const mapTri_t** rest, const bool carriesColor, idList<idVec2>& texCoords )
{
	const mapTri_t*	step;
	int			count;
	int			i;
	int			numVerts;
	int			numIndexes;
	srfTriangles_t*	uTri;

	// a tri adds at most 3 vertexes, so with room for 3 the first tri always fits and
	// every call makes progress; below that the caller's loop would never end
	if( maxVerts < 3 )
	{
		common->Error( "ShareMapTriVerts: maxVerts %i < 3", maxVerts );
	}

	// unique the vertexes
	count = CountTriList( tris );

	// the tri that goes over the cap writes up to 3 vertex slots before it is taken back;
	// the indexes are not capped, every remaining tri may still fit
	uTri = R_AllocStaticTriSurf();
	R_AllocStaticTriSurfVerts( uTri, Min( count * 3, maxVerts + 3 ) );
	R_AllocStaticTriSurfIndexes( uTri, count * 3 );
	texCoords.SetNum( Min( count * 3, maxVerts + 3 ) );	//puncho - camera-relative dmap st: one per vertex slot

	//puncho - WP-G1: one hash entry per vertex slot, the same slots uTri->verts has. The entries a
	// tri that went over the cap added are left behind, but the rollback breaks out of the loop
	// right away, so they are never searched again
	idHashIndex		vertHash( 1024, Min( count * 3, maxVerts + 3 ) );

	numVerts = 0;
	numIndexes = 0;
	*rest = NULL;

	for( step = tris ; step ; step = step->next )
	{
		// share the tri as usual, then take it back whole if it went over the cap:
		// the slots it wrote past the restored counts are simply never read
		const int prevNumVerts = numVerts;
		const int prevNumIndexes = numIndexes;

		for( i = 0 ; i < 3 ; i++ )
		{
			const idDrawVert*	dv;

			dv = &step->v[i];
			const idVec2 st = dv->GetTexCoord() + step->stBase;	//puncho - camera-relative dmap st: the absolute st, rounded only to float

			//puncho - WP-G1: search for a match. A vertex that can weld with this one is within
			// XYZ_EPSILON in every axis, and the grid is more than twice that wide, so it is in
			// this cell or one of the 26 around it. The old linear scan over every vertex made
			// welding quadratic in the vertex count. The hash chains are newest first, so
			// keeping the lowest index that matches lands on exactly the vertex the linear
			// scan stopped at
			const int ix = ( int )idMath::Floor( dv->xyz[0] * WELD_INV_CELL_SIZE );
			const int iy = ( int )idMath::Floor( dv->xyz[1] * WELD_INV_CELL_SIZE );
			const int iz = ( int )idMath::Floor( dv->xyz[2] * WELD_INV_CELL_SIZE );

			int j = numVerts;
			for( int dz = -1 ; dz <= 1 ; dz++ )
			{
				for( int dy = -1 ; dy <= 1 ; dy++ )
				{
					for( int dx = -1 ; dx <= 1 ; dx++ )
					{
						const int key = WeldCellKey( ix + dx, iy + dy, iz + dz );
						for( int cand = vertHash.First( key ) ; cand >= 0 ; cand = vertHash.Next( cand ) )
						{
							if( cand < j && MatchVert( &uTri->verts[cand], texCoords[cand], dv, st, carriesColor ) )
							{
								j = cand;
							}
						}
					}
				}
			}

			if( j == numVerts )
			{
				numVerts++;
				uTri->verts[j].xyz = dv->xyz;
				//uTri->verts[j].SetNormal( dv->normal[0], dv->normal[1], dv->normal[2] );
				uTri->verts[j].SetNormal( dv->GetNormal() );
				uTri->verts[j].SetTexCoordS( dv->GetTexCoordS() );
				uTri->verts[j].SetTexCoordT( dv->GetTexCoordT() );
				uTri->verts[j].SetColor( dv->GetColor() );
				texCoords[j] = st;	//puncho - camera-relative dmap st
				vertHash.Add( WeldCellKey( ix, iy, iz ), j );
			}

			uTri->indexes[numIndexes++] = j;
		}

		if( numVerts > maxVerts )
		{
			numVerts = prevNumVerts;
			numIndexes = prevNumIndexes;
			*rest = step;
			break;
		}
	}

	uTri->numVerts = numVerts;
	uTri->numIndexes = numIndexes;
	texCoords.SetNum( numVerts );	//puncho - camera-relative dmap st

	return uTri;
}

/*
==================
CleanupUTriangles
==================
*/
static void CleanupUTriangles( srfTriangles_t* tri )
{
	// perform cleanup operations

	R_RangeCheckIndexes( tri );
	R_CreateSilIndexes( tri );
//	R_RemoveDuplicatedTriangles( tri );	// this may remove valid overlapped transparent triangles
	R_RemoveDegenerateTriangles( tri );
//	R_RemoveUnusedVerts( tri );

	R_FreeStaticTriSurfSilIndexes( tri );
}

/*
====================
WriteUTriangles

Writes text verts and indexes to procfile: PROC_VERTEX_FORMAT_BASIC writes 8 floats per
vertex (xyz st normal), PROC_VERTEX_FORMAT_COLOR adds the colour as 4 more (rgba 0..1)
====================
*/
static void WriteUTriangles( idFile* procFile, const srfTriangles_t* uTris, const idList<idVec2>& texCoords, const idVec3& offsetOrigin, const int vertexFormat )
{
	int			col;
	int			i;

	// ShareMapTriVerts has already stored the indexes as triIndex_t, so past 65535 vertexes they
	// wrapped and no later check (R_RangeCheckIndexes included) can see it; only a dmap_maxSurfaceVerts
	// above 65535 gets here
	if( uTris->numVerts > 65535 )
	{
		//puncho - WriteOutputFile owns procFile; its buffer aborts the output when Error unwinds
		common->Error( "WriteUTriangles: %i vertexes in one surface, the .proc index is 16-bit (max 65535)", uTris->numVerts );
	}

	// emit this chain
	procFile->WriteFloatString( "/* numVerts = */ %i /* numIndexes = */ %i /* vertexFormat = */ %i\n",
								uTris->numVerts, uTris->numIndexes, vertexFormat );

	// verts
	col = 0;
	for( i = 0 ; i < uTris->numVerts ; i++ )
	{
		float	vec[PROC_VERTEX_FLOATS_COLOR];
		const idDrawVert* dv;

		dv = &uTris->verts[i];

		vec[0] = dv->xyz[0] - offsetOrigin.x;
		vec[1] = dv->xyz[1] - offsetOrigin.y;
		vec[2] = dv->xyz[2] - offsetOrigin.z;

		vec[3] = texCoords[i].x;	//puncho - camera-relative dmap st: from ShareMapTriVerts, dv holds only half floats
		vec[4] = texCoords[i].y;

		idVec3 normal = dv->GetNormal();
		vec[5] = normal.x;
		vec[6] = normal.y;
		vec[7] = normal.z;

		if( vertexFormat == PROC_VERTEX_FORMAT_COLOR )
		{
			idVec4 color;
			UnpackColor( dv->GetColor(), color );
			vec[8] = color.x;
			vec[9] = color.y;
			vec[10] = color.z;
			vec[11] = color.w;
			Write1DMatrix( procFile, PROC_VERTEX_FLOATS_COLOR, vec );
		}
		else
		{
			Write1DMatrix( procFile, PROC_VERTEX_FLOATS_BASIC, vec );
		}

		if( ++col == 3 )
		{
			col = 0;
			procFile->WriteFloatString( "\n" );
		}
	}
	if( col != 0 )
	{
		procFile->WriteFloatString( "\n" );
	}

	// indexes
	col = 0;
	for( i = 0 ; i < uTris->numIndexes ; i++ )
	{
		procFile->WriteFloatString( "%i ", uTris->indexes[i] );

		if( ++col == 18 )
		{
			col = 0;
			procFile->WriteFloatString( "\n" );
		}
	}
	if( col != 0 )
	{
		procFile->WriteFloatString( "\n" );
	}
}

// RB begin
static void WriteObjTriangles( idFile* objFile, int area, const srfTriangles_t* uTris, const idList<idVec2>& texCoords, const idMat4& entityToWorldTransform, const char* materialName )
{
	idVec4 c = PickDebugColor( area );

	objFile->Printf( "usemtl %s\n", materialName );

	// verts
	for( int i = 0 ; i < uTris->numVerts ; i++ )
	{
		const idDrawVert* dv = &uTris->verts[i];

		idVec3 pos = ( entityToWorldTransform * idVec4( dv->xyz[0], dv->xyz[1], dv->xyz[2], 1 ) ).ToVec3();
		idVec2 st = texCoords[i];	//puncho - camera-relative dmap st
		idVec3 n = dv->GetNormal();

		objFile->Printf( "v %1.6f %1.6f %1.6f %1.6f %1.6f %1.6f\n", pos.x, pos.y, pos.z, c.x, c.y, c.z );
		objFile->Printf( "vt %1.6f %1.6f\n", st.x, 1.0f - st.y );
		objFile->Printf( "vn %1.6f %1.6f %1.6f\n", n.x, n.y, n.z );
	}

	// indexes

	// flip order for OBJ
	for( int j = 0; j < uTris->numIndexes; j += 3 )
	{
		objFile->Printf( "f %i/%i/%i %i/%i/%i %i/%i/%i\n",
						 uTris->indexes[j + 2] + 1 + c_totalObjVerts,
						 uTris->indexes[j + 2] + 1 + c_totalObjVerts,
						 uTris->indexes[j + 2] + 1 + c_totalObjVerts,

						 uTris->indexes[j + 1] + 1 + c_totalObjVerts,
						 uTris->indexes[j + 1] + 1 + c_totalObjVerts,
						 uTris->indexes[j + 1] + 1 + c_totalObjVerts,

						 uTris->indexes[j + 0] + 1 + c_totalObjVerts,
						 uTris->indexes[j + 0] + 1 + c_totalObjVerts,
						 uTris->indexes[j + 0] + 1 + c_totalObjVerts );
	}

	c_totalObjVerts += uTris->numVerts;

	objFile->Printf( "\n\n" );
}
// RB end


/*
=======================
GroupsAreSurfaceCompatible

Planes, texcoords, and groupLights can differ,
but the material and mergegroup must match
=======================
*/
static bool GroupsAreSurfaceCompatible( const optimizeGroup_t* a, const optimizeGroup_t* b )
{
	if( a->material != b->material )
	{
		return false;
	}
	if( a->mergeGroup != b->mergeGroup )
	{
		return false;
	}
	if( a->emissivePanel != b->emissivePanel )
	{
		return false;
	}
	if( a->decalProj != b->decalProj || a->decalFallback != b->decalFallback )
	{
		return false;
	}
	return true;
}

/*
====================
WriteOutputSurfaces
====================
*/
static void WriteOutputSurfaces( int entityNum, int areaNum, idFile* procFile, idFile* objFile, procCookInput_t* cookInput )
{
	//puncho - TC0: include sharing and cleanup in surface construction, without moving either.
	const bool phaseTimes = dmap_phaseTimes.GetBool();
	int phaseStart = phaseTimes ? Sys_Milliseconds() : 0;
	mapTri_t*	ambient, *copy;
	int			surfaceNum;
	idMapEntity*	entity;
	uArea_t*		area;
	optimizeGroup_t*	group, *groupStep;
//	int			col;
	srfTriangles_t*	uTri;
//	mapTri_t	*tri;
	const char*	name = "";

	// all .proc surfaces of the area are built before anything is written, because the
	// model header must carry the real count once a surface was split at the vertex cap
	typedef struct
	{
		const idMaterial*	material;
		srfTriangles_t*		tri;
		int					vertexFormat;
		idList<idVec2>		texCoords;		//puncho - camera-relative dmap st: the full st of each vertex of tri
	} outputSurface_t;

	idList<outputSurface_t>	surfaces;
	const int				maxVerts = dmap_maxSurfaceVerts.GetInteger();

	area = &dmapGlobals.uEntities[entityNum].areas[areaNum];
	entity = dmapGlobals.uEntities[entityNum].mapEntity;

	if( entityNum != 0 )
	{
		entity->epairs.GetString( "name", "", &name );
		if( !name[0] )
		{
			common->Error( "Entity %i has surfaces, but no name key", entityNum );
		}
	}

	//puncho start - Phase 2C wave 2 (dmap_groupIndex): the walk below starts a surface at each group no surface took yet
	// and looks at every later group of the area for those of its material and merge group, so it costs about surfaces
	// x groups: on the 2,048 S2f8 terrain tiles (25,665 surfaces of 433,972 groups in one area) 249 s of a 2,880 s dmap.
	// Here one pass puts each group no surface took on the chain of its material and merge group, the chains in the
	// order of their first groups and each in list order: the walk's surfaces, of the same groups in the same order. It
	// takes every group, so the walk below finds none left. A surface's list grows at its last tri, which is kept, where
	// MergeTriLists walks the list so far for each group (groups x tris of a surface): the same list in the same order
	if( dmap_groupIndex.GetBool() )
	{
		std::vector<optimizeGroup_t*>	members;		// the groups no surface took yet, in list order
		for( group = area->groups ; group ; group = group->nextGroup )
		{
			if( !group->surfaceEmited )
			{
				members.push_back( group );
			}
		}

		// a chain a material and merge group: its first and last member, the members linked in list order
		std::vector<int>	chainFirst, chainLast, nextMember( members.size(), -1 );
		size_t				numSlots = 16;
		while( numSlots < 2 * members.size() )
		{
			numSlots *= 2;
		}
		std::vector<int>	slots( numSlots, -1 );	// the chains by material and merge group, open addressing
		for( int m = 0 ; m < ( int )members.size() ; m++ )
		{
			const optimizeGroup_t* member = members[m];
			uint64 key = ( uint64 )( uintptr_t )member->material * 0x9E3779B97F4A7C15ULL;
			key = ( key ^ ( uint64 )( uintptr_t )member->mergeGroup ) * 0xC2B2AE3D27D4EB4FULL;
			key = ( key ^ ( ( ( uint64 )( unsigned int )member->emissivePanel << 32 ) ^ ( ( uint64 )( unsigned int )member->decalProj << 16 ) ^ ( uint64 )( unsigned int )member->decalFallback ) ) * 0xFF51AFD7ED558CCDULL;
			size_t slot = ( size_t )( key >> 32 ) & ( numSlots - 1 );
			while( slots[slot] >= 0 && !GroupsAreSurfaceCompatible( members[chainFirst[slots[slot]]], member ) )
			{
				slot = ( slot + 1 ) & ( numSlots - 1 );
			}
			if( slots[slot] < 0 )
			{
				slots[slot] = ( int )chainFirst.size();
				chainFirst.push_back( m );
				chainLast.push_back( m );
			}
			else
			{
				nextMember[chainLast[slots[slot]]] = m;
				chainLast[slots[slot]] = m;
			}
		}

		for( size_t c = 0 ; c < chainFirst.size() ; c++ )
		{
			group = members[chainFirst[c]];
			ambient = NULL;
			mapTri_t*	ambientLast = NULL;	// the last tri of ambient

			for( int m = chainFirst[c] ; m >= 0 ; m = nextMember[m] )
			{
				groupStep = members[m];

				// the colour pass flags every group of a merge group, so one surface never mixes;
				// if one did, the writer would drop the colour of part of it
				if( groupStep->vertexColor != group->vertexColor )
				{
					common->Error( "WriteOutputSurfaces: merge group of '%s' mixes coloured and plain groups", group->material->GetName() );
				}

				// copy it out to the ambient list
				copy = CopyTriList( groupStep->triList );
				if( copy != NULL )	// ambient = MergeTriLists( ambient, copy ), linked at the kept last tri
				{
					if( ambientLast == NULL )
					{
						ambient = copy;
					}
					else
					{
						ambientLast->next = copy;
					}
					ambientLast = copy;
					while( ambientLast->next != NULL )
					{
						ambientLast = ambientLast->next;
					}
				}
				groupStep->surfaceEmited = true;
			}

			if( !ambient )
			{
				continue;
			}

			// as the walk below shares and splits them
			const int		firstSurface = surfaces.Num();
			int				totalVerts = 0;
			const mapTri_t*	tris = ambient;
			while( tris != NULL )
			{
				outputSurface_t& surface = surfaces.Alloc();
				surface.material = ambient->material;
				surface.tri = ShareMapTriVerts( tris, maxVerts, &tris, group->vertexColor, surface.texCoords );
				surface.vertexFormat = group->vertexColor ? PROC_VERTEX_FORMAT_COLOR : PROC_VERTEX_FORMAT_BASIC;
				totalVerts += surface.tri->numVerts;
			}

			if( surfaces.Num() - firstSurface > 1 )
			{
				common->Printf( "%s: surface %i (%s) split into %i parts (%i vertexes)\n", ( entityNum == 0 ) ? va( "_area%i", areaNum ) : name,
								firstSurface, ambient->material->GetName(), surfaces.Num() - firstSurface, totalVerts );
			}

			if( entityNum == 0 && group->emissivePanel > 0 )
			{
				dmapEmissivePanel_t& panel = dmapGlobals.emissivePanels[ group->emissivePanel - 1 ];
				for( int sIdx = firstSurface; sIdx < surfaces.Num(); sIdx++ )
				{
					panel.surfaces.Append( idVec2i( areaNum, sIdx ) );
				}
			}
			if( entityNum == 0 && group->decalProj > 0 )
			{
				dmapDecalProj_t& dp = dmapGlobals.decalProjs[ group->decalProj - 1 ];
				for( int sIdx = firstSurface; sIdx < surfaces.Num(); sIdx++ )
				{
					dp.surfaces.Append( idVec2i( areaNum, sIdx ) );
				}
			}
			if( entityNum == 0 && group->decalFallback > 0 )
			{
				dmapDecalProj_t& dp = dmapGlobals.decalProjs[ group->decalFallback - 1 ];
				for( int sIdx = firstSurface; sIdx < surfaces.Num(); sIdx++ )
				{
					dp.fallbackSurfaces.Append( idVec2i( areaNum, sIdx ) );
				}
			}

			FreeTriList( ambient );
		}
	}
	//puncho end

	for( group = area->groups ; group ; group = group->nextGroup )
	{
		if( group->surfaceEmited )
		{
			continue;
		}

		// combine all groups compatible with this one
		// usually several optimizeGroup_t can be combined into a single
		// surface, even though they couldn't be merged together to save
		// vertexes because they had different planes, texture coordinates, or lights.
		// Different mergeGroups will stay in separate surfaces.
		ambient = NULL;

		for( groupStep = group ; groupStep ; groupStep = groupStep->nextGroup )
		{
			if( groupStep->surfaceEmited )
			{
				continue;
			}
			if( !GroupsAreSurfaceCompatible( group, groupStep ) )
			{
				continue;
			}

			// the colour pass flags every group of a merge group, so one surface never mixes;
			// if one did, the writer would drop the colour of part of it
			if( groupStep->vertexColor != group->vertexColor )
			{
				common->Error( "WriteOutputSurfaces: merge group of '%s' mixes coloured and plain groups", group->material->GetName() );
			}

			// copy it out to the ambient list
			copy = CopyTriList( groupStep->triList );
			ambient = MergeTriLists( ambient, copy );
			groupStep->surfaceEmited = true;
		}

		if( !ambient )
		{
			continue;
		}

		// a surface is one draw with 16 bit indexes: share the vertexes into as many
		// surfaces as it takes to keep each one within maxVerts
		const int		firstSurface = surfaces.Num();
		int				totalVerts = 0;
		const mapTri_t*	tris = ambient;
		while( tris != NULL )
		{
			outputSurface_t& surface = surfaces.Alloc();
			surface.material = ambient->material;
			surface.tri = ShareMapTriVerts( tris, maxVerts, &tris, group->vertexColor, surface.texCoords );
			surface.vertexFormat = group->vertexColor ? PROC_VERTEX_FORMAT_COLOR : PROC_VERTEX_FORMAT_BASIC;
			totalVerts += surface.tri->numVerts;
		}

		if( surfaces.Num() - firstSurface > 1 )
		{
			common->Printf( "%s: surface %i (%s) split into %i parts (%i vertexes)\n", ( entityNum == 0 ) ? va( "_area%i", areaNum ) : name,
							firstSurface, ambient->material->GetName(), surfaces.Num() - firstSurface, totalVerts );
		}

		if( entityNum == 0 && group->emissivePanel > 0 )
		{
			dmapEmissivePanel_t& panel = dmapGlobals.emissivePanels[ group->emissivePanel - 1 ];
			for( int sIdx = firstSurface; sIdx < surfaces.Num(); sIdx++ )
			{
				panel.surfaces.Append( idVec2i( areaNum, sIdx ) );
			}
		}
		if( entityNum == 0 && group->decalProj > 0 )
		{
			dmapDecalProj_t& dp = dmapGlobals.decalProjs[ group->decalProj - 1 ];
			for( int sIdx = firstSurface; sIdx < surfaces.Num(); sIdx++ )
			{
				dp.surfaces.Append( idVec2i( areaNum, sIdx ) );
			}
		}
		if( entityNum == 0 && group->decalFallback > 0 )
		{
			dmapDecalProj_t& dp = dmapGlobals.decalProjs[ group->decalFallback - 1 ];
			for( int sIdx = firstSurface; sIdx < surfaces.Num(); sIdx++ )
			{
				dp.fallbackSurfaces.Append( idVec2i( areaNum, sIdx ) );
			}
		}

		FreeTriList( ambient );
	}

	//puncho - TC0
	if( phaseTimes )
	{
		DmapPhaseAdd( DP_WRITE_SURFACES, Sys_Milliseconds() - phaseStart );
	}

	const char* modelName = ( entityNum == 0 ) ? va( "_area%i", areaNum ) : name;
	if( procFile != NULL )
	{
		procFile->WriteFloatString( "model { /* name = */ \"%s\" /* numSurfaces = */ %i\n\n",
									modelName, surfaces.Num() );
	}
	if( objFile != NULL )
	{
		if( entityNum == 0 )
		{
			objFile->Printf( "g _area%i\n", areaNum );
		}
		else
		{
			objFile->Printf( "g model_%s\n", name );
		}
	}

	procRawModelInput_t* rawModel = NULL;
	if( cookInput != NULL )
	{
		cookInput->models.emplace_back();
		rawModel = &cookInput->models.back();
		rawModel->name        = modelName;
		rawModel->isWorldArea = ( entityNum == 0 );
		rawModel->areaNum     = ( entityNum == 0 ) ? areaNum : -1;
		rawModel->surfaces.reserve( ( size_t )surfaces.Num() );
	}

	for( surfaceNum = 0 ; surfaceNum < surfaces.Num() ; surfaceNum++ )
	{
		uTri = surfaces[surfaceNum].tri;
		const char* matName = surfaces[surfaceNum].material->GetName();

		//puncho - TC0
		if( phaseTimes )
		{
			phaseStart = Sys_Milliseconds();
		}
		CleanupUTriangles( uTri );
		if( phaseTimes )
		{
			DmapPhaseAdd( DP_WRITE_SURFACES, Sys_Milliseconds() - phaseStart );
		}

		if( uTri->numVerts > 65535 )
		{
			common->Error( "WriteUTriangles: %i vertexes in one surface, the .proc index is 16-bit (max 65535)", uTri->numVerts );
		}

		// WP-SL6 (C-22): union emitted world area vertices (curves, meshes, inlined models, decals, emitted-in-world copies)
		// into shareAreaBounds so the bounds cover every drawn vertex in the area without buried copy faces.
		if( entityNum == 0 && dmap_shareExpand.GetInteger() == 1
				&& areaNum >= 0 && areaNum < dmapGlobals.shareAreaBounds.Num() )
		{
			idBounds& ab = dmapGlobals.shareAreaBounds[areaNum];
			for( int v = 0; v < uTri->numVerts; v++ )
			{
				const idDrawVert* dv = &uTri->verts[v];
				ab.AddPoint( idVec3( dv->xyz[0] - entity->originOffset.x,
									 dv->xyz[1] - entity->originOffset.y,
									 dv->xyz[2] - entity->originOffset.z ) );
			}
		}

		if( procFile != NULL )
		{
			procFile->WriteFloatString( "/* surface %i */ { ", surfaceNum );
			procFile->WriteFloatString( "\"%s\" ", matName );
			WriteUTriangles( procFile, uTri, surfaces[surfaceNum].texCoords, entity->originOffset, surfaces[surfaceNum].vertexFormat );
		}

		if( rawModel != NULL )
		{
			rawModel->surfaces.emplace_back();
			procRawSurfaceInput_t& rawSurf = rawModel->surfaces.back();
			rawSurf.materialName = matName;
			rawSurf.vertexFormat = surfaces[surfaceNum].vertexFormat;
			rawSurf.numVerts     = uTri->numVerts;
			rawSurf.numIndexes   = uTri->numIndexes;
			const int floatsPerVert = ( rawSurf.vertexFormat == PROC_VERTEX_FORMAT_COLOR ) ? PROC_VERTEX_FLOATS_COLOR : PROC_VERTEX_FLOATS_BASIC;
			rawSurf.verts.resize( ( size_t )uTri->numVerts * ( size_t )floatsPerVert );
			for( int v = 0; v < uTri->numVerts; v++ )
			{
				const idDrawVert* dv = &uTri->verts[v];
				float* dst = &rawSurf.verts[ ( size_t )v * ( size_t )floatsPerVert ];
				dst[ 0 ] = Proc_CanonicalizeWriteFloat( dv->xyz[ 0 ] - entity->originOffset.x );
				dst[ 1 ] = Proc_CanonicalizeWriteFloat( dv->xyz[ 1 ] - entity->originOffset.y );
				dst[ 2 ] = Proc_CanonicalizeWriteFloat( dv->xyz[ 2 ] - entity->originOffset.z );
				dst[ 3 ] = Proc_CanonicalizeWriteFloat( surfaces[surfaceNum].texCoords[ v ].x );
				dst[ 4 ] = Proc_CanonicalizeWriteFloat( surfaces[surfaceNum].texCoords[ v ].y );
				const idVec3 normal = dv->GetNormal();
				dst[ 5 ] = Proc_CanonicalizeWriteFloat( normal.x );
				dst[ 6 ] = Proc_CanonicalizeWriteFloat( normal.y );
				dst[ 7 ] = Proc_CanonicalizeWriteFloat( normal.z );
				if( rawSurf.vertexFormat == PROC_VERTEX_FORMAT_COLOR )
				{
					idVec4 color;
					UnpackColor( dv->GetColor(), color );
					dst[ 8 ]  = Proc_CanonicalizeWriteFloat( color.x );
					dst[ 9 ]  = Proc_CanonicalizeWriteFloat( color.y );
					dst[ 10 ] = Proc_CanonicalizeWriteFloat( color.z );
					dst[ 11 ] = Proc_CanonicalizeWriteFloat( color.w );
				}
			}
			rawSurf.indexes.assign( uTri->indexes, uTri->indexes + uTri->numIndexes );
		}

		// RB
		if( objFile )
		{
			idMat4 entityToWorldTransform( mat3_identity, entity->originOffset );

			if( entityNum != 0 )
			{
				idVec3 origin;
				origin.Zero();

				idMat3 rot;
				rot.Identity();

				origin = entity->epairs.GetVector( "origin", "0 0 0" );

				if( !entity->epairs.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", rot ) )
				{
					idAngles angles;

					if( entity->epairs.GetAngles( "angles", "0 0 0", angles ) )
					{
						if( angles.pitch != 0.0f || angles.yaw != 0.0f || angles.roll != 0.0f )
						{
							rot = angles.ToMat3();
						}
						else
						{
							rot.Identity();
						}
					}
					else
					{
						float angle = entity->epairs.GetFloat( "angle" );
						if( angle != 0.0f )
						{
							rot = idAngles( 0.0f, angle, 0.0f ).ToMat3();
						}
						else
						{
							rot.Identity();
						}
					}
				}

				idMat4 transform( rot, origin );
				entityToWorldTransform = transform;
			}

			int debugArea = ( entityNum == 0 ) ? areaNum : -1;
			WriteObjTriangles( objFile, debugArea, uTri, surfaces[surfaceNum].texCoords, entityToWorldTransform, matName );
		}
		// RB end

		R_FreeStaticTriSurf( uTri );

		if( procFile != NULL )
		{
			procFile->WriteFloatString( "}\n\n" );
		}
	}

	if( procFile != NULL )
	{
		procFile->WriteFloatString( "}\n\n" );
	}
}

/*
====================
WP-SL3: WriteShareChunkModel

Emits a single model block named "<chunkName>" combining surfaces across ALL
areas of a sharelocked chunk (C-3: hollow chunks must NOT drop areas > 0).
If 0 non-degenerate surfaces remain (C-14: caulk/portal-only chunk), emits no model and flags
all placements referencing this chunk with DMAP_SHARE_PLACE_NOTHING_TO_DRAW.
====================
*/
static void WriteShareChunkModel( int chunkIdx, dmapShareChunk_t& sc, idFile* procFile, idFile* objFile, procCookInput_t* cookInput )
{
	const bool phaseTimes = dmap_phaseTimes.GetBool();
	int phaseStart = phaseTimes ? Sys_Milliseconds() : 0;

	sc.numOutSurfaces = 0;
	sc.numOutTris = 0;

	if( !sc.hasDrawnGeometry || sc.entity.areas == NULL || sc.entity.numAreas <= 0 )
	{
		sc.hasDrawnGeometry = false;
		return;
	}

	typedef struct
	{
		const idMaterial*	material;
		srfTriangles_t*		tri;
		int					vertexFormat;
		idList<idVec2>		texCoords;
	} chunkOutputSurface_t;

	idList<chunkOutputSurface_t> surfaces;
	const int maxVerts = dmap_maxSurfaceVerts.GetInteger();

	// Collect all unemitted optimizeGroups across EVERY area of the chunk (C-3)
	std::vector<optimizeGroup_t*> members;
	for( int a = 0; a < sc.entity.numAreas; a++ )
	{
		for( optimizeGroup_t* group = sc.entity.areas[a].groups; group != NULL; group = group->nextGroup )
		{
			if( !group->surfaceEmited )
			{
				members.push_back( group );
			}
		}
	}

	std::vector<int> chainFirst, chainLast, nextMember( members.size(), -1 );
	size_t numSlots = 16;
	while( numSlots < 2 * members.size() )
	{
		numSlots *= 2;
	}
	std::vector<int> slots( numSlots, -1 );
	for( int m = 0; m < ( int )members.size(); m++ )
	{
		const optimizeGroup_t* member = members[m];
		uint64 key = ( uint64 )( uintptr_t )member->material * 0x9E3779B97F4A7C15ULL;
		key = ( key ^ ( uint64 )( uintptr_t )member->mergeGroup ) * 0xC2B2AE3D27D4EB4FULL;
		key = ( key ^ ( ( ( uint64 )( unsigned int )member->emissivePanel << 32 ) ^ ( ( uint64 )( unsigned int )member->decalProj << 16 ) ^ ( uint64 )( unsigned int )member->decalFallback ) ) * 0xFF51AFD7ED558CCDULL;
		size_t slot = ( size_t )( key >> 32 ) & ( numSlots - 1 );
		while( slots[slot] >= 0 && !GroupsAreSurfaceCompatible( members[chainFirst[slots[slot]]], member ) )
		{
			slot = ( slot + 1 ) & ( numSlots - 1 );
		}
		if( slots[slot] < 0 )
		{
			slots[slot] = ( int )chainFirst.size();
			chainFirst.push_back( m );
			chainLast.push_back( m );
		}
		else
		{
			nextMember[chainLast[slots[slot]]] = m;
			chainLast[slots[slot]] = m;
		}
	}

	for( size_t c = 0; c < chainFirst.size(); c++ )
	{
		optimizeGroup_t* group = members[chainFirst[c]];
		mapTri_t* ambient = NULL;
		mapTri_t* ambientLast = NULL;

		for( int m = chainFirst[c]; m >= 0; m = nextMember[m] )
		{
			optimizeGroup_t* groupStep = members[m];
			if( groupStep->vertexColor != group->vertexColor )
			{
				common->Error( "WriteShareChunkModel: merge group of '%s' in chunk '%s' mixes coloured and plain groups",
							   group->material->GetName(), sc.name.c_str() );
			}
			mapTri_t* copy = CopyTriList( groupStep->triList );
			if( copy != NULL )
			{
				if( ambientLast == NULL )
				{
					ambient = copy;
				}
				else
				{
					ambientLast->next = copy;
				}
				ambientLast = copy;
				while( ambientLast->next != NULL )
				{
					ambientLast = ambientLast->next;
				}
			}
			groupStep->surfaceEmited = true;
		}

		if( ambient == NULL )
		{
			continue;
		}

		const mapTri_t* tris = ambient;
		while( tris != NULL )
		{
			chunkOutputSurface_t& surface = surfaces.Alloc();
			surface.material = ambient->material;
			surface.tri = ShareMapTriVerts( tris, maxVerts, &tris, group->vertexColor, surface.texCoords );
			surface.vertexFormat = group->vertexColor ? PROC_VERTEX_FORMAT_COLOR : PROC_VERTEX_FORMAT_BASIC;
		}

		FreeTriList( ambient );
	}

	// Clean up each surface up front so degenerate-only chunks emit no empty model (C-14)
	int keptSurfaces = 0;
	for( int s = 0; s < surfaces.Num(); s++ )
	{
		CleanupUTriangles( surfaces[s].tri );
		if( surfaces[s].tri->numVerts <= 0 || surfaces[s].tri->numIndexes <= 0 )
		{
			R_FreeStaticTriSurf( surfaces[s].tri );
			continue;
		}
		if( keptSurfaces != s )
		{
			surfaces[keptSurfaces] = surfaces[s];
		}
		keptSurfaces++;
	}
	surfaces.SetNum( keptSurfaces );

	if( phaseTimes )
	{
		DmapPhaseAdd( DP_WRITE_SURFACES, Sys_Milliseconds() - phaseStart );
	}

	if( surfaces.Num() == 0 )
	{
		sc.hasDrawnGeometry = false;
		for( int r = 0; r < dmapGlobals.sharePlaces.Num(); r++ )
		{
			dmapSharePlace_t& sp = dmapGlobals.sharePlaces[r];
			if( sp.chunkIndex == chunkIdx )
			{
				sp.flags |= DMAP_SHARE_PLACE_NOTHING_TO_DRAW;
				sp.flags &= ~DMAP_SHARE_PLACE_EMITTED_IN_WORLD;
				sp.areaNum = -1;
			}
		}
		return;
	}

	sc.numOutSurfaces = surfaces.Num();
	const char* modelName = sc.name.c_str();
	if( procFile != NULL )
	{
		procFile->WriteFloatString( "model { /* name = */ \"%s\" /* numSurfaces = */ %i\n\n",
									modelName, surfaces.Num() );
	}
	if( objFile != NULL )
	{
		objFile->Printf( "g sharechunk_%s\n", modelName );
	}

	procRawModelInput_t* rawModel = NULL;
	if( cookInput != NULL )
	{
		cookInput->models.emplace_back();
		rawModel = &cookInput->models.back();
		rawModel->name        = modelName;
		rawModel->isWorldArea = false;
		rawModel->areaNum     = -1;
		rawModel->surfaces.reserve( ( size_t )surfaces.Num() );
	}

	for( int surfaceNum = 0; surfaceNum < surfaces.Num(); surfaceNum++ )
	{
		srfTriangles_t* uTri = surfaces[surfaceNum].tri;
		const char* matName = surfaces[surfaceNum].material->GetName();
		sc.numOutTris += uTri->numIndexes / 3;

		if( uTri->numVerts > 65535 )
		{
			common->Error( "WriteUTriangles: %i vertexes in one surface, the .proc index is 16-bit (max 65535)", uTri->numVerts );
		}

		if( procFile != NULL )
		{
			procFile->WriteFloatString( "/* surface %i */ { ", surfaceNum );
			procFile->WriteFloatString( "\"%s\" ", matName );
			WriteUTriangles( procFile, uTri, surfaces[surfaceNum].texCoords, vec3_origin, surfaces[surfaceNum].vertexFormat );
		}

		if( rawModel != NULL )
		{
			rawModel->surfaces.emplace_back();
			procRawSurfaceInput_t& rawSurf = rawModel->surfaces.back();
			rawSurf.materialName = matName;
			rawSurf.vertexFormat = surfaces[surfaceNum].vertexFormat;
			rawSurf.numVerts     = uTri->numVerts;
			rawSurf.numIndexes   = uTri->numIndexes;
			const int floatsPerVert = ( rawSurf.vertexFormat == PROC_VERTEX_FORMAT_COLOR ) ? PROC_VERTEX_FLOATS_COLOR : PROC_VERTEX_FLOATS_BASIC;
			rawSurf.verts.resize( ( size_t )uTri->numVerts * ( size_t )floatsPerVert );
			for( int v = 0; v < uTri->numVerts; v++ )
			{
				const idDrawVert* dv = &uTri->verts[v];
				float* dst = &rawSurf.verts[ ( size_t )v * ( size_t )floatsPerVert ];
				dst[ 0 ] = Proc_CanonicalizeWriteFloat( dv->xyz[ 0 ] );
				dst[ 1 ] = Proc_CanonicalizeWriteFloat( dv->xyz[ 1 ] );
				dst[ 2 ] = Proc_CanonicalizeWriteFloat( dv->xyz[ 2 ] );
				dst[ 3 ] = Proc_CanonicalizeWriteFloat( surfaces[surfaceNum].texCoords[ v ].x );
				dst[ 4 ] = Proc_CanonicalizeWriteFloat( surfaces[surfaceNum].texCoords[ v ].y );
				const idVec3 normal = dv->GetNormal();
				dst[ 5 ] = Proc_CanonicalizeWriteFloat( normal.x );
				dst[ 6 ] = Proc_CanonicalizeWriteFloat( normal.y );
				dst[ 7 ] = Proc_CanonicalizeWriteFloat( normal.z );
				if( rawSurf.vertexFormat == PROC_VERTEX_FORMAT_COLOR )
				{
					idVec4 color;
					UnpackColor( dv->GetColor(), color );
					dst[ 8 ]  = Proc_CanonicalizeWriteFloat( color.x );
					dst[ 9 ]  = Proc_CanonicalizeWriteFloat( color.y );
					dst[ 10 ] = Proc_CanonicalizeWriteFloat( color.z );
					dst[ 11 ] = Proc_CanonicalizeWriteFloat( color.w );
				}
			}
			rawSurf.indexes.assign( uTri->indexes, uTri->indexes + uTri->numIndexes );
		}

		if( objFile != NULL )
		{
			WriteObjTriangles( objFile, -1, uTri, surfaces[surfaceNum].texCoords, mat4_identity, matName );
		}

		R_FreeStaticTriSurf( uTri );

		if( procFile != NULL )
		{
			procFile->WriteFloatString( "}\n\n" );
		}
	}

	if( procFile != NULL )
	{
		procFile->WriteFloatString( "}\n\n" );
	}
}

/*
===============
WriteNode_r

===============
*/
//puncho - SB1b: this walk and its child numbers are mirrored by AcousticStructureId (acoustic_structure.cpp) and idRenderWorldLocal::GetMapCompileId; change them with it
static void WriteNode_r( node_t* node, idFile* procFile, procCookInput_t* cookInput )
{
	int		child[2];
	int		i;
	idPlane*	plane;

	if( node->planenum == PLANENUM_LEAF )
	{
		// we shouldn't get here unless the entire world
		// was a single leaf
		if( procFile != NULL )
		{
			procFile->WriteFloatString( "/* node 0 */ ( 0 0 0 0 ) -1 -1\n" );
		}
		if( cookInput != NULL )
		{
			bprocDiskNode_t dn = { { 0.0f, 0.0f, 0.0f, 0.0f }, { -1, -1 } };
			cookInput->nodes.push_back( dn );
		}
		return;
	}

	for( i = 0 ; i < 2 ; i++ )
	{
		if( node->children[i]->planenum == PLANENUM_LEAF )
		{
			child[i] = -1 - node->children[i]->area;
		}
		else
		{
			child[i] = node->children[i]->nodeNumber;
		}
	}

	plane = &dmapGlobals.mapPlanes[node->planenum];

	if( procFile != NULL )
	{
		procFile->WriteFloatString( "/* node %i */ ", node->nodeNumber );
		WritePlane( procFile, *plane );
		procFile->WriteFloatString( "%i %i\n", child[0], child[1] );
	}
	if( cookInput != NULL )
	{
		bprocDiskNode_t dn;
		dn.plane[ 0 ]    = Proc_CanonicalizeG9Float( ( *plane )[ 0 ] );
		dn.plane[ 1 ]    = Proc_CanonicalizeG9Float( ( *plane )[ 1 ] );
		dn.plane[ 2 ]    = Proc_CanonicalizeG9Float( ( *plane )[ 2 ] );
		dn.plane[ 3 ]    = Proc_CanonicalizeG9Float( ( *plane )[ 3 ] );
		dn.children[ 0 ] = child[ 0 ];
		dn.children[ 1 ] = child[ 1 ];
		cookInput->nodes.push_back( dn );
	}

	if( child[0] > 0 )
	{
		WriteNode_r( node->children[0], procFile, cookInput );
	}
	if( child[1] > 0 )
	{
		WriteNode_r( node->children[1], procFile, cookInput );
	}
}

int NumberNodes_r( node_t* node, int nextNumber )
{
	if( node->planenum == PLANENUM_LEAF )
	{
		return nextNumber;
	}
	node->nodeNumber = nextNumber;
	nextNumber++;
	nextNumber = NumberNodes_r( node->children[0], nextNumber );
	nextNumber = NumberNodes_r( node->children[1], nextNumber );

	return nextNumber;
}

// RB begin
// https://stackoverflow.com/questions/801740/c-how-to-draw-a-binary-tree-to-the-console
//
static int WriteASCIIArtNode_r( node_t* node, bool is_left, int offset, int depth, char s[20][2048], idFile* procFile )
{
	char b[20];
	int width = 5;

	if( node->planenum == PLANENUM_LEAF )
	{
		int val = -1 - node->area;

		if( val == 0 )
		{
			// is in solid / touches the outside void
			idStr::snPrintf( b, 20, "(666)", val );
		}
		else
		{
			// leaf is area
			idStr::snPrintf( b, 20, "(A%02d)", val );
		}
	}
	else
	{
		int val = node->nodeNumber;
		idStr::snPrintf( b, 20, "(%03d)", val );
	}

	int left = 0;
	int right = 0;

	if( node->planenum != PLANENUM_LEAF )
	{
		/*
		int		child[2];

		for( int i = 0 ; i < 2 ; i++ )
		{
			if( node->children[i]->planenum == PLANENUM_LEAF )
			{
				child[i] = -1 - node->children[i]->area;
			}
			else
			{
				child[i] = node->children[i]->nodeNumber;
			}
		}
		*/

		if( depth < 19 )
		{
			//if( child[0] > 0 )
			{
				left = WriteASCIIArtNode_r( node->children[0], true, offset, depth + 1, s, procFile );
			}

			//if( child[1] > 0 )
			{
				right = WriteASCIIArtNode_r( node->children[1], false, offset + left + width, depth + 1, s, procFile );
			}
		}
	}

	for( int i = 0; i < width; i++ )
	{
		s[depth][offset + left + i] = b[i];
	}

	if( depth && is_left )
	{
		for( int i = 0; i < width + right; i++ )
		{
			s[depth - 1][offset + left + width / 2 + i] = '-';
		}

		s[depth - 1][offset + left + width / 2] = '.';
	}
	else if( depth && !is_left )
	{
		for( int i = 0; i < left + width; i++ )
		{
			s[depth - 1][offset - width / 2 + i] = '-';
		}

		s[depth - 1][offset + left + width / 2] = '.';
	}

	return left + width + right;
}

static void WriteVisualBSPTree( node_t* node, idFile* procFile )
{
	// TODO calculuate depth instead of assuming 20

	int s_len = 20;
	char s[20][2048];

	// output
	procFile->WriteFloatString( "/* BSP tree visualization:\n\n" );

	for( int i = 0; i < 20; i++ )
	{
		idStr::snPrintf( s[i], 2048, "%640s", " " );
	}

	WriteASCIIArtNode_r( node, 0, 0, 0, s, procFile );

	for( int i = 0; i < 20; i++ )
	{
		procFile->WriteFloatString( "%s\n", s[i] );
	}

	procFile->WriteFloatString( "*/\n\n" );
}
// RB end

/*
====================
WriteOutputNodes
====================
*/
static void WriteOutputNodes( node_t* node, idFile* procFile, procCookInput_t* cookInput )
{
	int		numNodes;

	// prune unneeded nodes and count (always runs identically for both text and binary .proc so AcousticStructureId sees the exact same world tree)
	PruneNodes_r( node );
	numNodes = NumberNodes_r( node, 0 );

	// a world that pruned down to a single leaf still writes the one
	// dummy node of WriteNode_r, so count it or the loaders choke on it
	if( numNodes == 0 )
	{
		numNodes = 1;
	}

	if( procFile != NULL )
	{
		// output
		procFile->WriteFloatString( "nodes { /* numNodes = */ %i\n\n", numNodes );
		procFile->WriteFloatString( "/* node format is: ( planeVector ) positiveChild negativeChild */\n" );
		procFile->WriteFloatString( "/* a child number of 0 is an opaque, solid area */\n" );
		procFile->WriteFloatString( "/* negative child numbers are areas: (-1-child) */\n" );

		// RB: draw an extra ASCII BSP tree visualization for YouTube tutorial
		if( dmapGlobals.asciiTree )
		{
			WriteVisualBSPTree( node, procFile );
		}
		// RB end
	}
	if( cookInput != NULL )
	{
		cookInput->nodes.reserve( ( size_t )numNodes );
	}

	WriteNode_r( node, procFile, cookInput );

	if( procFile != NULL )
	{
		procFile->WriteFloatString( "}\n\n" );
	}
}

/*
====================
WriteOutputPortals
====================
*/
static void WriteOutputPortals( uEntity_t* e, idFile* procFile, procCookInput_t* cookInput )
{
	int			i, j;
	interAreaPortal_t*	iap;
	idWinding*			w;

	if( procFile != NULL )
	{
		procFile->WriteFloatString( "interAreaPortals { /* numAreas = */ %i /* numIAP = */ %i\n\n",
									e->numAreas, interAreaPortals.Num() );
		procFile->WriteFloatString( "/* interAreaPortal format is: numPoints positiveSideArea negativeSideArea ( point) ... */\n" );
	}
	if( cookInput != NULL )
	{
		cookInput->numPortalAreas = ( uint32_t )e->numAreas;
		cookInput->portals.reserve( ( size_t )interAreaPortals.Num() );
	}

	for( i = 0 ; i < interAreaPortals.Num() ; i++ )
	{
		iap = &interAreaPortals[i];

		//puncho - SB1b: this winding choice is mirrored by AcousticStructureId (acoustic_structure.cpp) and AcousticMesh_PortalWinding (acoustic_mesh.cpp); change them with it
		// RB: support new area portals
		if( iap->side )
		{
			w = iap->side->winding;
		}
		else
		{
			w = & iap->w;
		}
		// RB end

		if( procFile != NULL )
		{
			procFile->WriteFloatString( "/* iap %i */ %i %i %i ", i, w->GetNumPoints(), iap->area0, iap->area1 );
			for( j = 0 ; j < w->GetNumPoints() ; j++ )
			{
				Write1DMatrix( procFile, 3, ( *w )[j].ToFloatPtr() );
			}
			procFile->WriteFloatString( "\n" );
		}
		if( cookInput != NULL )
		{
			procPortalInput_t pi;
			pi.area0 = iap->area0;
			pi.area1 = iap->area1;
			const int numPts = w->GetNumPoints();
			pi.points.reserve( ( size_t )numPts );
			for( j = 0; j < numPts; j++ )
			{
				pi.points.push_back( idVec3(
					Proc_CanonicalizeWriteFloat( ( *w )[ j ][ 0 ] ),
					Proc_CanonicalizeWriteFloat( ( *w )[ j ][ 1 ] ),
					Proc_CanonicalizeWriteFloat( ( *w )[ j ][ 2 ] ) ) );
			}
			cookInput->portals.push_back( std::move( pi ) );
		}
	}

	if( procFile != NULL )
	{
		procFile->WriteFloatString( "}\n\n" );
	}
}

// RB begin
static void WriteObjOutputPortals( uEntity_t* e, idFile* objFile )
{
	int			i, j;
	interAreaPortal_t*	iap;
	idWinding*			w;

	if( !objFile )
	{
		return;
	}

	idVec4 c = colorBlack;

	for( i = 0 ; i < interAreaPortals.Num() ; i++ )
	{
		iap = &interAreaPortals[i];

		if( iap->side )
		{
			w = iap->side->winding;
		}
		else
		{
			w = & iap->w;
		}

		objFile->WriteFloatString( "g interAreaPortal.%i\n", i );
		for( j = 0 ; j < w->GetNumPoints() ; j++ )
		{
			idVec5 v = ( *w )[j];

			objFile->Printf( "v %1.6f %1.6f %1.6f %1.6f %1.6f %1.6f\n",
							 v.x, v.y, v.z, c.x, c.y, c.z );
		}

		objFile->Printf( "f " );
		for( j = 0; j < w->GetNumPoints(); j++ )
		{
			objFile->Printf( "%i// ", c_totalObjVerts + 1 + j );
		}

		c_totalObjVerts += w->GetNumPoints();

		objFile->Printf( "\n\n" );
	}
}
// RB end


/*
====================
WriteOutputEntity
====================
*/
static void WriteOutputEntity( int entityNum, idFile* procFile, idFile* objFile, procCookInput_t* cookInput )
{
	int		i;
	uEntity_t* e;

	e = &dmapGlobals.uEntities[entityNum];

	if( entityNum != 0 )
	{
		// entities may have enclosed, empty areas that we don't need to write out
		if( e->numAreas > 1 )
		{
			e->numAreas = 1;
		}
	}

	for( i = 0 ; i < e->numAreas ; i++ )
	{
		WriteOutputSurfaces( entityNum, i, procFile, objFile, cookInput );
	}

	// a single area world gets the portals (none) and nodes as well:
	// without nodes the renderer falls back to ClearWorld(), whose dummy node
	// makes PointInArea() return area 0 for every point, even inside solid
	// brushes, so the light grid bake, env probe placement and everything
	// else that asks PointInArea() for "solid" can never get -1
	if( entityNum == 0 && e->numAreas > 0 )
	{
		// output the area portals
		WriteOutputPortals( e, procFile, cookInput );
		WriteObjOutputPortals( e, objFile );

		// output the nodes
		WriteOutputNodes( e->tree->headnode, procFile, cookInput );
	}
}


/*
====================
WriteOutputFile
====================
*/
bool WriteOutputFile() //puncho - TC1: return through dmap cleanup before reporting failure
{
	//puncho - TC0: formatting is the residual after surface construction and destination I/O.
	const bool phaseTimes = dmap_phaseTimes.GetBool();
	const int started = phaseTimes ? Sys_Milliseconds() : 0;
	const int surfacesBefore = phaseTimes ? DmapPhaseMilliseconds( DP_WRITE_SURFACES ) : 0;
	int fileMilliseconds = 0;
	int fileStarted = 0;
	int				i;
	uEntity_t*		entity;

	// WP-BC2: enable tool-mode durable sync for primary .proc atomic commits
	idScopedAtomicToolMode toolScope( true );

	// write the file
	common->Printf( "----- WriteOutputFile -----\n" );

	idStrStatic< MAX_OSPATH > qpath;
	qpath.Format( "%s." PROC_FILE_EXT, dmapGlobals.mapFileBase );

	idStrStatic< MAX_OSPATH > generatedQPath;
	generatedQPath.Format( "generated/%s.bproc", dmapGlobals.mapFileBase );

	const bool writeBinary = proc_writeBinary.GetBool();
	common->Printf( writeBinary ? "writing binary %s\n" : "writing %s\n", qpath.c_str() );

	idAtomicFileStage textStage;
	idFile_WriteBuffer bufferedFile;
	idFile* procFile = NULL;
	if( !writeBinary )
	{
		if( phaseTimes )
		{
			fileStarted = Sys_Milliseconds();
		}
		if( !textStage.BeginRelative( qpath, "fs_basepath", /*durableSync=*/true ) )
		{
			common->Warning( "Error opening %s", qpath.c_str() );
			return false;
		}
		idFile* stagedFp = textStage.DetachFile();
		if( stagedFp == NULL )
		{
			textStage.Abort();
			common->Warning( "Error detaching staged %s", qpath.c_str() );
			return false;
		}
		if( phaseTimes )
		{
			fileMilliseconds += Sys_Milliseconds() - fileStarted;
		}
		bufferedFile.Init( stagedFp, phaseTimes );
		procFile = &bufferedFile;
	}

	// RB: write area models as OBJ file
	idFile* objFile = NULL;
	if( dmapGlobals.exportObj )
	{
		idStrStatic< MAX_OSPATH > objPath;
		objPath.Format( "%s.obj", dmapGlobals.mapFileBase );
		objFile = fileSystem->OpenFileWrite( objPath, "fs_basepath" );
		if( !objFile )
		{
			if( !writeBinary )
			{
				bufferedFile.Abort();
				textStage.Abort();
			}
			common->Warning( "Error opening %s", objPath.c_str() );
			return false;
		}

		c_totalObjVerts = 0;
	}

	procCookInput_t cookInput;
	cookInput.procSourceVersion  = 5u;
	cookInput.mapFileGeometryCRC = ( dmapGlobals.dmapFile != NULL ) ? ( uint32_t )dmapGlobals.dmapFile->GetGeometryCRC() : 0u;

	if( procFile != NULL )
	{
		procFile->WriteFloatString( "%s\n\n", PROC_FILE_ID );
	}

	// WP-SL3: emit non-empty sharelocked chunk models before world entity 0 (and before interAreaPortals / nodes)
	if( dmap_shareExpand.GetInteger() == 1 && dmapGlobals.shareChunks.Num() > 0 )
	{
		for( int c = 0; c < dmapGlobals.shareChunks.Num(); c++ )
		{
			WriteShareChunkModel( c, dmapGlobals.shareChunks[c], procFile, objFile, &cookInput );
		}
	}

	// write the entity models and information, writing entities first
	for( i = dmapGlobals.numEntities - 1 ; i >= 0 ; i-- )
	{
		entity = &dmapGlobals.uEntities[i];

		if( !entity->primitives )
		{
			continue;
		}
		if( entity->mapEntity != NULL &&
			idStr::Icmp( entity->mapEntity->epairs.GetString( "classname", "" ), "func_destruct" ) == 0 )
		{
			continue;
		}

		WriteOutputEntity( i, procFile, objFile, &cookInput );
	}

	if( dmapGlobals.emissivePanels.Num() > 0 )
	{
		common->Printf( "writing %i emissive panels\n", dmapGlobals.emissivePanels.Num() );
		if( procFile != NULL )
		{
			procFile->WriteFloatString( "emissivePanels { /* numPanels = */ %i\n", dmapGlobals.emissivePanels.Num() );
		}
		cookInput.emissivePanels.reserve( ( size_t )dmapGlobals.emissivePanels.Num() );
		for( int p = 0; p < dmapGlobals.emissivePanels.Num(); p++ )
		{
			const dmapEmissivePanel_t& panel = dmapGlobals.emissivePanels[p];
			if( procFile != NULL )
			{
				procFile->WriteFloatString( "\t/* panel %i */ { \"%s\" %u %i", p, panel.name.c_str(), panel.geometryCRC, panel.surfaces.Num() );
				for( int s = 0; s < panel.surfaces.Num(); s++ )
				{
					procFile->WriteFloatString( " ( %i %i )", panel.surfaces[s].x, panel.surfaces[s].y );
				}
				procFile->WriteFloatString( " }\n" );
			}
			procEmissivePanelInput_t ep;
			ep.name        = panel.name;
			ep.geometryCRC = panel.geometryCRC;
			ep.surfaces.reserve( ( size_t )panel.surfaces.Num() );
			for( int s = 0; s < panel.surfaces.Num(); s++ )
			{
				ep.surfaces.push_back( panel.surfaces[s] );
			}
			cookInput.emissivePanels.push_back( std::move( ep ) );
		}
		if( procFile != NULL )
		{
			procFile->WriteFloatString( "}\n\n" );
		}
	}

	if( dmapGlobals.decalProjs.Num() > 0 )
	{
		common->Printf( "writing %i decal projections\n", dmapGlobals.decalProjs.Num() );
		if( procFile != NULL )
		{
			procFile->WriteFloatString( "decalProj { /* numProjs = */ %i\n", dmapGlobals.decalProjs.Num() );
		}
		cookInput.decalProjs.reserve( ( size_t )dmapGlobals.decalProjs.Num() );
		for( int p = 0; p < dmapGlobals.decalProjs.Num(); p++ )
		{
			const dmapDecalProj_t& dp = dmapGlobals.decalProjs[p];
			if( procFile != NULL )
			{
				procFile->WriteFloatString( "\t/* proj %i */ { \"%s\" \"%s\" ( %.9g %.9g %.9g %.9g ) ( %.9g %.9g %.9g %.9g ) ( %.9g %.9g %.9g %.9g ) ( %.9g %.9g %.9g %.9g ) %.9g %.9g %i %i",
											p, dp.name.c_str(), dp.material->GetName(),
											dp.sPlane.x, dp.sPlane.y, dp.sPlane.z, dp.sPlane.w,
											dp.tPlane.x, dp.tPlane.y, dp.tPlane.z, dp.tPlane.w,
											dp.farFadePlane.x, dp.farFadePlane.y, dp.farFadePlane.z, dp.farFadePlane.w,
											dp.projNormal.x, dp.projNormal.y, dp.projNormal.z, dp.invFadeDepth,
											dp.heightSharpness, dp.opacity, dp.decalMode, dp.surfaces.Num() );
				for( int s = 0; s < dp.surfaces.Num(); s++ )
				{
					procFile->WriteFloatString( " ( %i %i )", dp.surfaces[s].x, dp.surfaces[s].y );
				}
				procFile->WriteFloatString( " %i", dp.fallbackSurfaces.Num() );
				for( int s = 0; s < dp.fallbackSurfaces.Num(); s++ )
				{
					procFile->WriteFloatString( " ( %i %i )", dp.fallbackSurfaces[s].x, dp.fallbackSurfaces[s].y );
				}
				procFile->WriteFloatString( " }\n" );
			}
			procDecalProjInput_t dst;
			dst.name            = dp.name;
			dst.materialName    = ( dp.material != NULL ) ? dp.material->GetName() : "";
			dst.sPlane.Set( Proc_CanonicalizeG9Float( dp.sPlane.x ), Proc_CanonicalizeG9Float( dp.sPlane.y ),
							Proc_CanonicalizeG9Float( dp.sPlane.z ), Proc_CanonicalizeG9Float( dp.sPlane.w ) );
			dst.tPlane.Set( Proc_CanonicalizeG9Float( dp.tPlane.x ), Proc_CanonicalizeG9Float( dp.tPlane.y ),
							Proc_CanonicalizeG9Float( dp.tPlane.z ), Proc_CanonicalizeG9Float( dp.tPlane.w ) );
			dst.farFadePlane.Set( Proc_CanonicalizeG9Float( dp.farFadePlane.x ), Proc_CanonicalizeG9Float( dp.farFadePlane.y ),
								  Proc_CanonicalizeG9Float( dp.farFadePlane.z ), Proc_CanonicalizeG9Float( dp.farFadePlane.w ) );
			dst.projNormal.Set( Proc_CanonicalizeG9Float( dp.projNormal.x ), Proc_CanonicalizeG9Float( dp.projNormal.y ),
								Proc_CanonicalizeG9Float( dp.projNormal.z ) );
			dst.invFadeDepth    = Proc_CanonicalizeG9Float( dp.invFadeDepth );
			dst.heightSharpness = idMath::ClampFloat( 0.01f, 0.45f, Proc_CanonicalizeG9Float( dp.heightSharpness ) );
			dst.opacity         = idMath::ClampFloat( 0.0f, 1.0f, Proc_CanonicalizeG9Float( dp.opacity ) );
			dst.decalMode       = dp.decalMode;
			dst.surfaces.reserve( ( size_t )dp.surfaces.Num() );
			for( int s = 0; s < dp.surfaces.Num(); s++ )
			{
				dst.surfaces.push_back( dp.surfaces[s] );
			}
			dst.fallbackSurfaces.reserve( ( size_t )dp.fallbackSurfaces.Num() );
			for( int s = 0; s < dp.fallbackSurfaces.Num(); s++ )
			{
				dst.fallbackSurfaces.push_back( dp.fallbackSurfaces[s] );
			}
			cookInput.decalProjs.push_back( std::move( dst ) );
		}
		if( procFile != NULL )
		{
			procFile->WriteFloatString( "}\n\n" );
		}
	}

	// WP-SL3 / WP-SL5 / WP-SL6: write sharePlaces block AFTER nodes (and after emissivePanels / decalProj, per C-5)
	// ONLY when dmap_shareExpand == 1 and sharePlaces.Num() > 0. Maps without share records stay 100% byte-identical.
	if( dmap_shareExpand.GetInteger() == 1 && dmapGlobals.sharePlaces.Num() > 0 )
	{
		static_assert( DMAP_SHARE_PLACE_EMITTED_IN_WORLD == PROC_SHARE_PLACE_EMITTED_IN_WORLD, "share flag mismatch" );
		static_assert( DMAP_SHARE_PLACE_NO_AREA          == PROC_SHARE_PLACE_NO_AREA, "share flag mismatch" );
		static_assert( DMAP_SHARE_PLACE_NOTHING_TO_DRAW  == PROC_SHARE_PLACE_NOTHING_TO_DRAW, "share flag mismatch" );

		const int numChunks = dmapGlobals.shareChunks.Num();
		const int numPlaces = dmapGlobals.sharePlaces.Num();

		idList<int> validBoundAreas;
		for( int a = 0; a < dmapGlobals.shareAreaBounds.Num(); a++ )
		{
			if( !dmapGlobals.shareAreaBounds[a].IsCleared() )
			{
				validBoundAreas.Append( a );
			}
		}
		const int numAreaBounds = validBoundAreas.Num();

		if( procFile != NULL )
		{
			procFile->WriteFloatString( "sharePlaces { /* numChunks = */ %i /* numPlaces = */ %i /* numAreaBounds = */ %i\n",
										numChunks, numPlaces, numAreaBounds );
			for( int c = 0; c < numChunks; c++ )
			{
				procFile->WriteFloatString( "\"%s\"\n", dmapGlobals.shareChunks[c].name.c_str() );
			}
			for( int r = 0; r < numPlaces; r++ )
			{
				const dmapSharePlace_t& sp = dmapGlobals.sharePlaces[r];
				procFile->WriteFloatString( "( %i %u %i  %.17g %.17g %.17g  %.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g %.17g )\n",
											sp.chunkIndex, sp.flags, sp.areaNum,
											sp.origin[0], sp.origin[1], sp.origin[2],
											sp.rotation[0], sp.rotation[1], sp.rotation[2],
											sp.rotation[3], sp.rotation[4], sp.rotation[5],
											sp.rotation[6], sp.rotation[7], sp.rotation[8] );
			}
			for( int b = 0; b < numAreaBounds; b++ )
			{
				const int a = validBoundAreas[b];
				const idBounds& ab = dmapGlobals.shareAreaBounds[a];
				procFile->WriteFloatString( "areaBounds ( %i  %.9g %.9g %.9g  %.9g %.9g %.9g )\n",
											a,
											( double )ab[0][0], ( double )ab[0][1], ( double )ab[0][2],
											( double )ab[1][0], ( double )ab[1][1], ( double )ab[1][2] );
			}
			procFile->WriteFloatString( "}\n\n" );
		}

		cookInput.shareChunks.reserve( ( size_t )numChunks );
		for( int c = 0; c < numChunks; c++ )
		{
			procShareChunk_t sc;
			sc.modelName = dmapGlobals.shareChunks[c].name;
			cookInput.shareChunks.push_back( std::move( sc ) );
		}
		cookInput.sharePlaces.reserve( ( size_t )numPlaces );
		for( int r = 0; r < numPlaces; r++ )
		{
			const dmapSharePlace_t& sp = dmapGlobals.sharePlaces[r];
			procSharePlace_t dst;
			dst.chunkIndex = sp.chunkIndex;
			dst.flags      = sp.flags;
			dst.areaNum    = sp.areaNum;
			memcpy( dst.origin, sp.origin, sizeof( dst.origin ) );
			memcpy( dst.rotation, sp.rotation, sizeof( dst.rotation ) );
			cookInput.sharePlaces.push_back( dst );
		}
		cookInput.shareAreaBounds.reserve( ( size_t )numAreaBounds );
		for( int b = 0; b < numAreaBounds; b++ )
		{
			const int a = validBoundAreas[b];
			const idBounds& ab = dmapGlobals.shareAreaBounds[a];
			procShareAreaBounds_t dst;
			dst.areaNum = a;
			dst.bounds[0].Set( Proc_CanonicalizeG9Float( ab[0][0] ), Proc_CanonicalizeG9Float( ab[0][1] ), Proc_CanonicalizeG9Float( ab[0][2] ) );
			dst.bounds[1].Set( Proc_CanonicalizeG9Float( ab[1][0] ), Proc_CanonicalizeG9Float( ab[1][1] ), Proc_CanonicalizeG9Float( ab[1][2] ) );
			cookInput.shareAreaBounds.push_back( dst );
		}

		if( dmap_shareReport.GetBool() )
		{
			common->Printf( "--- Sharelocked Chunks (%i chunks, %i places, %i area bounds) ---\n",
							numChunks, numPlaces, numAreaBounds );
			for( int c = 0; c < numChunks; c++ )
			{
				const dmapShareChunk_t& sc = dmapGlobals.shareChunks[c];
				common->Printf( "  chunk '%s': %i places (0-area: %i, 1-area: %i, multi-area: %i, emitted-in-world: %i), model: %i surfs, %i tris%s\n",
								sc.name.c_str(), sc.numPlaces, sc.numNoArea, sc.numSingleArea, sc.numStraddle, sc.numEmittedInWorld,
								sc.numOutSurfaces, sc.numOutTris, sc.hasDrawnGeometry ? "" : " [nothing to draw]" );
			}
		}
	}

	if( dmapGlobals.destructObjects.Num() > 0 )
	{
		if( !Destruct_SerializeDstrSection( dmapGlobals.destructObjects, cookInput.dstrBytes ) )
		{
			common->Warning( "WriteOutputFile: Destruct_SerializeDstrSection failed for %s", qpath.c_str() );
			cookInput.dstrBytes.clear();
		}
		else if( procFile != NULL && !cookInput.dstrBytes.empty() )
		{
			common->Printf( "writing %i destruct objects (%i bytes)\n",
							dmapGlobals.destructObjects.Num(), static_cast<int>( cookInput.dstrBytes.size() ) );
			procFile->WriteFloatString( "destructObject { 1 %i\n", static_cast<int>( cookInput.dstrBytes.size() ) );
			static constexpr char kHex[] = "0123456789abcdef";
			static constexpr size_t kChunkBytes = 64;
			char hexBuf[ kChunkBytes * 2 + 1 ];
			for( size_t offset = 0; offset < cookInput.dstrBytes.size(); offset += kChunkBytes )
			{
				const size_t n = Min( kChunkBytes, cookInput.dstrBytes.size() - offset );
				for( size_t j = 0; j < n; ++j )
				{
					const uint8_t b = cookInput.dstrBytes[ offset + j ];
					hexBuf[ j * 2 ]     = kHex[ ( b >> 4 ) & 0xF ];
					hexBuf[ j * 2 + 1 ] = kHex[ b & 0xF ];
				}
				hexBuf[ n * 2 ] = '\0';
				procFile->WriteFloatString( "\t\"%s\"\n", hexBuf );
			}
			procFile->WriteFloatString( "}\n\n" );
		}
	}

	if( objFile )
	{
		delete objFile;
	}

	if( !writeBinary )
	{
		// Branch B (default): atomically commit text .proc, stat it, cook & emit UBC1 generated/<map>.bproc
		int writesBeforeClose = 0;
		if( phaseTimes )
		{
			writesBeforeClose = bufferedFile.GetWriteMilliseconds();
			fileStarted = Sys_Milliseconds();
		}

		const bool doSync = textStage.IsDurableSync() && AtomicFileStage_IsToolMode() && bc_atomicSync.GetBool();
		const bool flushed = doSync ? bufferedFile.SyncChecked() : bufferedFile.FlushChecked();
		if( !flushed )
		{
			bufferedFile.Abort();
			textStage.Abort();
			common->Warning( "Error flushing %s", qpath.c_str() );
			return false;
		}
		if( !bufferedFile.Close() )
		{
			textStage.Abort();
			common->Warning( "Error writing %s", qpath.c_str() );
			return false;
		}
		if( !textStage.CommitClosed() )
		{
			common->Warning( "Error committing %s", qpath.c_str() );
			return false;
		}

		bool verifyFailed = false;
		bcCacheFreshness_t fresh;
		BC_EvaluateCacheFreshness( generatedQPath, qpath, NULL, false, -1, NULL, fresh );
		if( !fresh.suppressLooseWrite && !fileSystem->InProductionMode() )
		{
			bool bprocWritten = false;
			fsStat64_t procStat;
			if( FS_Stat64( textStage.GetFinalOSPath(), procStat ) && procStat.isRegular )
			{
				procCookedWorld_t cooked;
				idStr cookErr;
				if( Proc_CookWorld( cookInput, cooked, &cookErr ) )
				{
					// Clear any stale loose cache in both fs_basepath and fs_savepath before writing fs_basepath
					Proc_RemoveStaleBprocBothPaths( generatedQPath );
					idStr writeErr;
					if( WriteUbcProcAtomic( generatedQPath, "fs_basepath", cooked,
											/*fromSourceCache=*/true, ( int64_t )procStat.mtime, procStat.size,
											/*durableSync=*/false, proc_binaryVerify.GetBool(), &writeErr ) )
					{
						bprocWritten = true;
					}
					else
					{
						common->Warning( "WriteOutputFile: failed writing %s (%s)", generatedQPath.c_str(), writeErr.c_str() );
						if( proc_binaryVerify.GetBool() )
						{
							verifyFailed = true;
						}
					}
				}
				else
				{
					common->Warning( "WriteOutputFile: Proc_CookWorld failed for %s (%s)", generatedQPath.c_str(), cookErr.c_str() );
					if( proc_binaryVerify.GetBool() )
					{
						verifyFailed = true;
					}
				}
			}
			if( !bprocWritten )
			{
				Proc_RemoveStaleBprocBothPaths( generatedQPath );
			}
		}
		else
		{
			Proc_RemoveStaleBprocBothPaths( generatedQPath );
		}

		if( phaseTimes )
		{
			const int ended = Sys_Milliseconds();
			fileMilliseconds += ended - fileStarted + writesBeforeClose;
			const int surfaceMilliseconds = DmapPhaseMilliseconds( DP_WRITE_SURFACES ) - surfacesBefore;
			DmapPhaseAdd( DP_WRITE_FILE, fileMilliseconds );
			DmapPhaseAdd( DP_WRITE_FORMAT, Max( 0, ended - started - surfaceMilliseconds - fileMilliseconds ) );
		}
		return !verifyFailed;
	}

	// Branch A (proc_writeBinary 1): cook and atomically write UBC1 BPRC v2 directly to maps/<map>.proc
	if( phaseTimes )
	{
		fileStarted = Sys_Milliseconds();
	}

	procCookedWorld_t cooked;
	idStr err;
	if( !Proc_CookWorld( cookInput, cooked, &err ) )
	{
		common->Warning( "WriteOutputFile: Proc_CookWorld failed for %s (%s)", qpath.c_str(), err.c_str() );
		return false;
	}
	if( !WriteUbcProcAtomic( qpath, "fs_basepath", cooked,
							 /*fromSourceCache=*/false, 0, 0,
							 /*durableSync=*/true, proc_binaryVerify.GetBool(), &err ) )
	{
		common->Warning( "WriteOutputFile: Error writing binary %s (%s)", qpath.c_str(), err.c_str() );
		return false;
	}

	// Delete any stale loose generated/<map>.bproc from both fs_basepath and fs_savepath only after .proc commits
	Proc_RemoveStaleBprocBothPaths( generatedQPath );

	if( phaseTimes )
	{
		const int ended = Sys_Milliseconds();
		fileMilliseconds += ended - fileStarted;
		const int surfaceMilliseconds = DmapPhaseMilliseconds( DP_WRITE_SURFACES ) - surfacesBefore;
		DmapPhaseAdd( DP_WRITE_FILE, fileMilliseconds );
		DmapPhaseAdd( DP_WRITE_FORMAT, Max( 0, ended - started - surfaceMilliseconds - fileMilliseconds ) );
	}
	return true;
}
