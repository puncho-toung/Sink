/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015-2025 Robert Beckebans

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
#include "../../../idlib/MapInline.h"	//puncho - P2b.1.10b: the inline rule the game shares
#include <vector>	//puncho - Phase 2C wave 2: dmap_groupIndex


#define	 TEXTURE_OFFSET_EQUAL_EPSILON	0.005
#define	 TEXTURE_VECTOR_EQUAL_EPSILON	0.001

//puncho start - Phase 2C wave 2 (dmap_groupIndex): AddTriListToArea walks its area's whole group list for each tri
// list, and makes a new group only after a walk that found none, so the walks cost about groups x groups / 2: on the
// 2,048 S2f8 terrain tiles (307,016 groups in one area) 2,363 s of a 2,880 s dmap. From PutPrimitivesInAreas to the
// end of DressAreasPreOptimize (GroupIndexEnd, dmap.cpp), so for the decal pass's inserts too, each group
// AddTriListToArea makes also goes on a hash chain of its area, material, plane and merge group. A chain holds its
// groups newest first, as the area's list does (both only prepend, and nothing else changes the lists or those fields
// meanwhile: the dress code between only reads them), so the first group of the chain that passes the walk's own
// tests (stBase and the texture vectors too) is the first group of the area's list that passes them: the walk's group.
// MergeTriLists walks a group's whole tri list to link a new one at its end, the square of the faces of one plane (flat
// ground, water); here each entry keeps its group's last tri and the list is linked there. Nothing but this code
// writes a group's triList or the next of its tris while the index lives, so the kept tri stays the last one. The
// same groups get the same tri lists in the same order, and the .proc is the same byte for byte. A tri list added
// after GroupIndexEnd (none is now) takes the walk, as before.
idCVar dmap_groupIndex( "dmap_groupIndex", "1", CVAR_TOOL | CVAR_BOOL, "PutPrimitivesInAreas and the decal pass find the optimize group of each tri list, WriteOutputSurfaces the groups of each surface and DressChunkWorldSurfaces the surfaces of each area through hash chains that keep the order of the area's group list, and a group's or a surface's tris are linked at a kept last tri, not after a walk: the same groups and tris in the same order, the same .proc byte for byte; 0 = the walks over the whole lists, as before" );

typedef struct
{
	optimizeGroup_t*	group;
	mapTri_t*			lastTri;		// the last tri of the group's triList: AddTriListToIndexedArea links the next list there
	int					areaNum;
	unsigned int		hash;			// GroupIndexHash of the group's key
	int					next;			// the next older entry of the same chain, -1 = none
} groupIndexEntry_t;

static uEntity_t*						groupIndexEntity;		// the entity PutPrimitivesInAreas and DressAreasPreOptimize are filling, NULL = no index
static std::vector<groupIndexEntry_t>	groupIndexEntries;		// one a group, oldest first
static std::vector<int>					groupIndexHeads;		// a power of two of chains, each its newest entry or -1

static unsigned int GroupIndexHash( int areaNum, const idMaterial* material, int planeNum, const void* mergeGroup, int emissivePanel, int decalProj, int decalFallback )
{
	uint64 h = ( uint64 )( uintptr_t )material * 0x9E3779B97F4A7C15ULL;
	h ^= ( uint64 )( uintptr_t )mergeGroup * 0xC2B2AE3D27D4EB4FULL;
	h ^= ( ( uint64 )( unsigned int )planeNum << 32 ) | ( uint64 )( unsigned int )areaNum;
	h ^= ( ( uint64 )( unsigned int )emissivePanel << 32 ) ^ ( ( uint64 )( unsigned int )decalProj << 16 ) ^ ( uint64 )( unsigned int )decalFallback;
	h *= 0xFF51AFD7ED558CCDULL;
	return ( unsigned int )( h >> 32 );
}

// a new table of chains: the entries go in oldest first, so each chain again holds its entries newest first
static void GroupIndexRehash( size_t numHeads )
{
	groupIndexHeads.assign( numHeads, -1 );
	const unsigned int mask = ( unsigned int )numHeads - 1;
	for( size_t i = 0 ; i < groupIndexEntries.size() ; i++ )
	{
		int& head = groupIndexHeads[groupIndexEntries[i].hash & mask];
		groupIndexEntries[i].next = head;
		head = ( int )i;
	}
}

// on = dmap_groupIndex: the index serves this entity's PutPrimitivesInAreas and DressAreasPreOptimize, else no index
// and AddTriListToArea walks
static void GroupIndexBegin( uEntity_t* e, bool on )
{
	groupIndexEntity = on ? e : NULL;
	groupIndexEntries.clear();
	groupIndexHeads.assign( on ? 1024 : 0, -1 );
}

// dmap.cpp's ProcessModel calls it after DressAreasPreOptimize, so the decal pass's inserts take the index too
void GroupIndexEnd()
{
	groupIndexEntity = NULL;
	std::vector<groupIndexEntry_t>().swap( groupIndexEntries );
	std::vector<int>().swap( groupIndexHeads );
}

// AddTriListToArea's test of one group, as its walk makes it
static bool GroupTakesTriList( const optimizeGroup_t* group, const mapTri_t* triList, int planeNum, const textureVectors_t* texVec )
{
	int			i, j;

	if( group->material == triList->material
			&& group->planeNum == planeNum
			&& group->mergeGroup == triList->mergeGroup
			&& group->emissivePanel == triList->emissivePanel
			&& group->decalProj == triList->decalProj
			&& group->decalFallback == triList->decalFallback
			&& group->stBase == triList->stBase )
	{
		// check the texture vectors
		for( i = 0 ; i < 2 ; i++ )
		{
			for( j = 0 ; j < 3 ; j++ )
			{
				if( idMath::Fabs( texVec->v[i][j] - group->texVec.v[i][j] ) > TEXTURE_VECTOR_EQUAL_EPSILON )
				{
					break;
				}
			}
			if( j != 3 )
			{
				break;
			}
			if( idMath::Fabs( texVec->v[i][3] - group->texVec.v[i][3] ) > TEXTURE_OFFSET_EQUAL_EPSILON )
			{
				break;
			}
		}
		return ( i == 2 );
	}
	return false;
}

// AddTriListToArea with the index: the group its walk would find, else a new group made as it makes one; the tri list
// is linked after the group's last tri, which its entry keeps, where MergeTriLists walks the group's list to find it
static void AddTriListToIndexedArea( uEntity_t* e, mapTri_t* triList, int planeNum, int areaNum, textureVectors_t* texVec, bool brushSide )
{
	uArea_t*			area = &e->areas[areaNum];
	optimizeGroup_t*	group = NULL;
	int					entryNum = -1;
	const unsigned int	hash = GroupIndexHash( areaNum, triList->material, planeNum, triList->mergeGroup, triList->emissivePanel, triList->decalProj, triList->decalFallback );

	for( int i = groupIndexHeads[hash & ( unsigned int )( groupIndexHeads.size() - 1 )] ; i >= 0 ; i = groupIndexEntries[i].next )
	{
		const groupIndexEntry_t& entry = groupIndexEntries[i];
		if( entry.hash == hash && entry.areaNum == areaNum && GroupTakesTriList( entry.group, triList, planeNum, texVec ) )
		{
			group = entry.group;
			entryNum = i;
			break;
		}
	}

	if( !group )
	{
		group = ( optimizeGroup_t* )Mem_Alloc( sizeof( *group ), TAG_TOOLS );
		memset( group, 0, sizeof( *group ) );
		group->planeNum = planeNum;
		group->mergeGroup = triList->mergeGroup;
		group->emissivePanel = triList->emissivePanel;
		group->decalProj = triList->decalProj;
		group->decalFallback = triList->decalFallback;
		group->material = triList->material;
		group->nextGroup = area->groups;
		group->texVec = *texVec;
		group->stBase = triList->stBase;	//puncho - camera-relative dmap st
		area->groups = group;

		if( groupIndexEntries.size() >= groupIndexHeads.size() )
		{
			GroupIndexRehash( 2 * groupIndexHeads.size() );
		}
		groupIndexEntry_t entry;
		entry.group = group;
		entry.lastTri = NULL;
		entry.areaNum = areaNum;
		entry.hash = hash;
		int& head = groupIndexHeads[hash & ( unsigned int )( groupIndexHeads.size() - 1 )];
		entry.next = head;
		head = ( int )groupIndexEntries.size();
		entryNum = head;
		groupIndexEntries.push_back( entry );
	}

	if( !brushSide )
	{
		group->notBrushSides = true;
	}

	// group->triList = MergeTriLists( group->triList, triList ) without the walk: a new group's triList is NULL, and an
	// older group's last tri is the one its entry keeps, as only this function links tris while the index lives
	groupIndexEntry_t& groupEntry = groupIndexEntries[entryNum];
	assert( groupEntry.lastTri == NULL ? group->triList == NULL : groupEntry.lastTri->next == NULL );
	if( groupEntry.lastTri == NULL )
	{
		group->triList = triList;
	}
	else
	{
		groupEntry.lastTri->next = triList;
	}
	groupEntry.lastTri = triList;
	while( groupEntry.lastTri->next != NULL )
	{
		groupEntry.lastTri = groupEntry.lastTri->next;
	}
}
//puncho end

/*
===============
AddTriListToArea

The triList is appended to the apropriate optimzeGroup_t,
creating a new one if needed.
The entire list is assumed to come from the same planar primitive
===============
*/
static void AddTriListToArea( uEntity_t* e, mapTri_t* triList, int planeNum, int areaNum, textureVectors_t* texVec, bool brushSide )	//puncho - Phase 2C P3: brushSide
{
	uArea_t*		area;
	optimizeGroup_t*	group;
	int			i, j;

	if( !triList )
	{
		return;
	}

	//puncho start - Phase 2C wave 2: dmap_groupIndex
	if( groupIndexEntity == e )
	{
		AddTriListToIndexedArea( e, triList, planeNum, areaNum, texVec, brushSide );
		return;
	}
	//puncho end

	area = &e->areas[areaNum];
	for( group = area->groups ; group ; group = group->nextGroup )
	{
		if( group->material == triList->material
				&& group->planeNum == planeNum
				&& group->mergeGroup == triList->mergeGroup
				&& group->emissivePanel == triList->emissivePanel
				&& group->decalProj == triList->decalProj
				&& group->decalFallback == triList->decalFallback
				&& group->stBase == triList->stBase )	//puncho - camera-relative dmap st: the optimizer shares st between the tris of a group
		{
			// check the texture vectors
			for( i = 0 ; i < 2 ; i++ )
			{
				for( j = 0 ; j < 3 ; j++ )
				{
					if( idMath::Fabs( texVec->v[i][j] - group->texVec.v[i][j] ) > TEXTURE_VECTOR_EQUAL_EPSILON )
					{
						break;
					}
				}
				if( j != 3 )
				{
					break;
				}
				if( idMath::Fabs( texVec->v[i][3] - group->texVec.v[i][3] ) > TEXTURE_OFFSET_EQUAL_EPSILON )
				{
					break;
				}
			}
			if( i == 2 )
			{
				break;	// exact match
			}
			else
			{
				// different texture offsets
				i = 1;	// just for debugger breakpoint
			}
		}
	}

	if( !group )
	{
		group = ( optimizeGroup_t* )Mem_Alloc( sizeof( *group ), TAG_TOOLS );
		memset( group, 0, sizeof( *group ) );
		group->planeNum = planeNum;
		group->mergeGroup = triList->mergeGroup;
		group->emissivePanel = triList->emissivePanel;
		group->decalProj = triList->decalProj;
		group->decalFallback = triList->decalFallback;
		group->material = triList->material;
		group->nextGroup = area->groups;
		group->texVec = *texVec;
		group->stBase = triList->stBase;	//puncho - camera-relative dmap st
		area->groups = group;
	}

	//puncho start - Phase 2C P3: only groups made of brush sides alone get smoothed normals (dress_smooth.cpp); not part of the
	// group key, so the groups and every byte stay as they were
	if( !brushSide )
	{
		group->notBrushSides = true;
	}
	//puncho end

	group->triList = MergeTriLists( group->triList, triList );
}

/*
===================
TexVecForTri
===================
*/
static void TexVecForTri( textureVectors_t* texVec, mapTri_t* tri )
{
	float	area, inva;
	idVec3	temp;
	idVec5	d0, d1;
	idDrawVert*	a, *b, *c;

	a = &tri->v[0];
	b = &tri->v[1];
	c = &tri->v[2];

	d0[0] = b->xyz[0] - a->xyz[0];
	d0[1] = b->xyz[1] - a->xyz[1];
	d0[2] = b->xyz[2] - a->xyz[2];

	// RB begin
	const idVec2 aST = a->GetTexCoord();
	const idVec2 bST = b->GetTexCoord();
	d0[3] = bST.x - aST.x;
	d0[4] = bST.y - aST.y;

	d1[0] = c->xyz[0] - a->xyz[0];
	d1[1] = c->xyz[1] - a->xyz[1];
	d1[2] = c->xyz[2] - a->xyz[2];

	const idVec2 cST = c->GetTexCoord();
	d1[3] = cST.x - aST.x;
	d1[4] = cST.y - aST.y;

	area = d0[3] * d1[4] - d0[4] * d1[3];
	inva = 1.0 / area;

	temp[0] = ( d0[0] * d1[4] - d0[4] * d1[0] ) * inva;
	temp[1] = ( d0[1] * d1[4] - d0[4] * d1[1] ) * inva;
	temp[2] = ( d0[2] * d1[4] - d0[4] * d1[2] ) * inva;
	temp.Normalize();
	texVec->v[0].ToVec3() = temp;
	texVec->v[0][3] = tri->v[0].xyz * texVec->v[0].ToVec3() - tri->v[0].GetTexCoord().x;

	temp[0] = ( d0[3] * d1[0] - d0[0] * d1[3] ) * inva;
	temp[1] = ( d0[3] * d1[1] - d0[1] * d1[3] ) * inva;
	temp[2] = ( d0[3] * d1[2] - d0[2] * d1[3] ) * inva;
	temp.Normalize();
	texVec->v[1].ToVec3() = temp;
	texVec->v[1][3] = tri->v[0].xyz * texVec->v[0].ToVec3() - tri->v[0].GetTexCoord().y;
	// RB end
}


/*
=================
TriListForSide
=================
*/
//#define	SNAP_FLOAT_TO_INT	8
#define	SNAP_FLOAT_TO_INT	256
#define	SNAP_INT_TO_FLOAT	(1.0/SNAP_FLOAT_TO_INT)

//puncho start - camera-relative dmap st: a power of two, so subtracting a multiple of it from a nearby xyz is exact
#define	ST_CELL_SIZE		8192.0f
//puncho end

mapTri_t* TriListForSide( const side_t* s, const idWinding* w )
{
	int				i, j;
	idDrawVert*		dv;
	mapTri_t*		tri, *triList;
	const idVec3*		vec;
	const idMaterial*	si;

	si = s->material;

	// skip any generated faces
	if( !si )
	{
		return NULL;
	}

	// don't create faces for non-visible sides
	//puncho - P2.4b review: occluder sides now emit faces for the masked occlusion fill. Only RBDOOM's "occlusion"
	// keyword sets SURF_OCCLUSION, and the stock id maps predate it, so their .proc output is unchanged
	if( !si->SurfaceCastsShadow() && !si->IsDrawn() && !si->IsOccluder() )
	{
		return NULL;
	}

	//puncho start - camera-relative dmap st
	// idDrawVert keeps st as half floats, which resolve about 1/1024 of their magnitude
	// (and F32toF16 truncates), so a side textured far from the origin loses up to a
	// whole tile, as does every vertex that light carving, t-junction fixing and the
	// optimizer later interpolate from it.  So texture each side as if it sat within
	// ST_CELL_SIZE / 2 of the origin: evaluate the projection about stOrigin, the
	// multiple of ST_CELL_SIZE nearest the centre of the side, and keep the whole tiles
	// the projection has at stOrigin out of the half floats in stBase, which mapTri_t
	// and optimizeGroup_t carry and ShareMapTriVerts adds back, so the .proc keeps the
	// absolute st.  The side goes through the same float arithmetic it would get at the
	// origin, so one moved by a multiple of ST_CELL_SIZE stores the same half floats,
	// and one centred within ST_CELL_SIZE / 2 of the origin on every axis gets a zero
	// stOrigin and the original arithmetic exactly, so maps near the origin compile
	// byte-identical.  The base is per side, not per fragment, so the fragments of a
	// side still share an optimize group.
	idVec3	stOrigin;
	idVec2	stBase( 0.0f, 0.0f );
	float	stOffset[2] = { s->texVec.v[0][3], s->texVec.v[1][3] };

	stOrigin.Zero();
	if( s->winding )
	{
		const idVec3 center = s->winding->GetCenter();
		for( i = 0 ; i < 3 ; i++ )
		{
			stOrigin[i] = ST_CELL_SIZE * idMath::Floor( center[i] / ST_CELL_SIZE + 0.5f );
		}
	}

	if( stOrigin != vec3_origin )
	{
		for( i = 0 ; i < 2 ; i++ )
		{
			const idVec3 axis = s->texVec.v[i].ToVec3();
			const double size = s->texValve220 ? s->texSize[i] : 1.0;

			// in double, so the whole tiles split off exactly
			const double tiles = ( ( double )stOrigin.x * axis.x + ( double )stOrigin.y * axis.y + ( double )stOrigin.z * axis.z ) / size;
			stBase[i] = ( float )floor( tiles + 0.5 );

			// ComputeAxisBase builds the axes with float trig (sin( M_PI ) is not 0), so a
			// world aligned texture still leaves a fraction of about 2^-24 * |stOrigin| * |axis|
			// here.  Kept, it would move st that sit exactly on a half float step to just
			// below it in magnitude, where the truncating F32toF16 drops them a whole step;
			// 2^-20 leaves a margin of 16 over that noise
			double frac = tiles - stBase[i];
			if( fabs( frac ) <= stOrigin.Length() * axis.Length() / size * ( 1.0 / ( 1 << 20 ) ) )
			{
				frac = 0.0;
			}
			stOffset[i] = ( float )( s->texVec.v[i][3] + frac * size );
		}
	}
	//puncho end

	if( 1 )
	{
		// triangle fan using only the outer verts
		// this gives the minimum triangle count,
		// but may have some very distended triangles
		triList = NULL;
		for( i = 2 ; i < w->GetNumPoints() ; i++ )
		{
			tri = AllocTri();
			tri->material = si;
			tri->stBase = stBase;	//puncho - camera-relative dmap st
			tri->next = triList;
			triList = tri;

			for( j = 0 ; j < 3 ; j++ )
			{
				if( j == 0 )
				{
					vec = &( ( *w )[0] ).ToVec3();
				}
				else if( j == 1 )
				{
					vec = &( ( *w )[i - 1] ).ToVec3();
				}
				else
				{
					vec = &( ( *w )[i] ).ToVec3();
				}

				dv = tri->v + j;
#if 0
				// round the xyz to a given precision
				for( k = 0 ; k < 3 ; k++ )
				{
					dv->xyz[k] = SNAP_INT_TO_FLOAT * floor( vec[k] * SNAP_FLOAT_TO_INT + 0.5 );
				}
#else
				dv->xyz = *vec;
#endif

				// calculate texture s/t from brush primitive texture matrix
				//puncho start - camera-relative dmap st: about stOrigin, see above
				const idVec3 local = dv->xyz - stOrigin;
				idVec2 st;
				st.x = ( local * s->texVec.v[0].ToVec3() ) + stOffset[0];
				st.y = ( local * s->texVec.v[1].ToVec3() ) + stOffset[1];
				//puncho end

				// RB: support Valve 220 projection
				if( s->texValve220 )
				{
					st.x /= s->texSize[0];
					st.y /= s->texSize[1];
				}

				dv->SetTexCoord( st );

				// copy normal
				dv->SetNormal( dmapGlobals.mapPlanes[s->planenum].Normal() );
				if( dv->GetNormal().Length() < 0.9 || dv->GetNormal().Length() > 1.1 )
				{
					common->Error( "Bad normal in TriListForSide" );
				}
			}
		}
	}
	else
	{
		// triangle fan from central point, more verts and tris, but less distended
		// I use this when debugging some tjunction problems
		triList = NULL;
		for( i = 0 ; i < w->GetNumPoints() ; i++ )
		{
			idVec3	midPoint;

			tri = AllocTri();
			tri->material = si;
			tri->stBase = stBase;	//puncho - camera-relative dmap st
			tri->next = triList;
			triList = tri;

			for( j = 0 ; j < 3 ; j++ )
			{
				if( j == 0 )
				{
					vec = &midPoint;
					midPoint = w->GetCenter();
				}
				else if( j == 1 )
				{
					vec = &( ( *w )[i] ).ToVec3();
				}
				else
				{
					vec = &( ( *w )[( i + 1 ) % w->GetNumPoints()] ).ToVec3();
				}

				dv = tri->v + j;
				dv->xyz = *vec;

				// calculate texture s/t from brush primitive texture matrix
				//puncho start - camera-relative dmap st: about stOrigin, see above
				const idVec3 local = dv->xyz - stOrigin;
				idVec2 st;
				st.x = ( local * s->texVec.v[0].ToVec3() ) + stOffset[0];
				st.y = ( local * s->texVec.v[1].ToVec3() ) + stOffset[1];
				//puncho end

				// RB: support Valve 220 projection
				if( s->texValve220 )
				{
					st.x /= s->texSize[0];
					st.y /= s->texSize[1];
				}

				dv->SetTexCoord( st );

				// copy normal
				dv->SetNormal( dmapGlobals.mapPlanes[s->planenum].Normal() );
				if( dv->GetNormal().Length() < 0.9f || dv->GetNormal().Length() > 1.1f )
				{
					common->Error( "Bad normal in TriListForSide" );
				}
			}
		}
	}

	// set merge groups if needed, to prevent multiple sides from being
	// merged into a single surface in the case of gui shaders, mirrors, and autosprites
	if( s->material->IsDiscrete() )
	{
		if( s->emissivePanel > 0 && s->material->IsEmissive() )
		{
			common->Warning( "func_emissive: discrete material '%s' cannot join an emissive panel group", s->material->GetName() );
		}
		for( tri = triList ; tri ; tri = tri->next )
		{
			tri->mergeGroup = ( void* )s;
		}
	}
	else if( s->emissivePanel > 0 && s->material->IsEmissive() )
	{
		// the whole side joins its panel's merge group so it stays a panel surface
		for( tri = triList ; tri ; tri = tri->next )
		{
			tri->mergeGroup = &dmapGlobals.emissivePanels[ s->emissivePanel - 1 ];
			tri->emissivePanel = s->emissivePanel;
		}
	}

	return triList;
}

//=================================================================================

/*
====================
ClipSideByTree_r

Adds non-opaque leaf fragments to the convex hull
====================
*/

//puncho start - Phase 2C P2 (V1), Opus A review: idWinding::AddToConvexHull classifies a point against unit edge directions with an
// epsilon; a hull that holds near-coincident points (the tip of a cone or many-sided spire, cut by every side plane that
// meets there) has micro-edges whose directions are noise, and adding the next fragment then drops real hull points
// (a third of a cone side lost). The convex hull of the fragments of a side none of which is in an opaque leaf is the
// side's own winding; otherwise the hull is made once from all fragment points by a monotone chain in the plane.
idCVar dmap_visibleHullFix( "dmap_visibleHullFix", "1", CVAR_TOOL | CVAR_BOOL, "a test switch, with dmap_brushBaseWindings 1 only: a side whose fragments are all in non-opaque leafs keeps its whole winding, others get a monotone-chain hull of their fragments; 0 = stock AddToConvexHull (with dmap_brushSourcePlanes on, worse than both off far from the origin)" );
static bool				clipHitOpaque;
static idList<idVec5>	clipHullPoints;

static idWinding* MonotoneHull( const idList<idVec5>& pts, const idVec3& normal )
{
	idVec3 u, unused;
	normal.NormalVectors( u, unused );
	const idVec3 v = normal.Cross( u );	// u x v = normal: counter clockwise in (u, v) is counter clockwise seen from the front
	struct hp_t
	{
		double x, y;
		int i;
	};
	idList<hp_t> p;
	p.SetNum( pts.Num() );
	for( int k = 0; k < pts.Num(); k++ )
	{
		const idVec3& q = pts[k].ToVec3();
		p[k].x = ( double )q.x * u.x + ( double )q.y * u.y + ( double )q.z * u.z;
		p[k].y = ( double )q.x * v.x + ( double )q.y * v.y + ( double )q.z * v.z;
		p[k].i = k;
	}
	std::sort( p.Ptr(), p.Ptr() + p.Num(), []( const hp_t & a, const hp_t & b )
	{
		return a.x < b.x || ( a.x == b.x && a.y < b.y );
	} );
	// drop near-coincident points ( closer than 1/1024 )
	idList<hp_t> q;
	q.Resize( p.Num() );
	int runStart = 0;	// q[runStart..] share q's last x exactly, in ascending y
	for( int k = 0; k < p.Num(); k++ )
	{
		bool dup = false;
		int m = q.Num() - 1;
		if( m >= 0 && q[m].x == p[k].x )
		{
			// the run's y are <= p[k].y and ascending: if its last point is 1/1024 away or more, all of it is
			dup = idMath::Fabs( ( float )( p[k].y - q[m].y ) ) < 1.0f / 1024.0f;
			m = runStart - 1;
		}
		for( ; !dup && m >= 0 && p[k].x - q[m].x < 1.0 / 1024.0; m-- )
		{
			if( idMath::Fabs( ( float )( p[k].y - q[m].y ) ) < 1.0f / 1024.0f )
			{
				dup = true;
			}
		}
		if( !dup )
		{
			if( q.Num() == 0 || q[q.Num() - 1].x != p[k].x )
			{
				runStart = q.Num();
			}
			q.Append( p[k] );
		}
	}
	if( q.Num() < 3 )
	{
		return NULL;
	}
	auto cross = []( const hp_t & o, const hp_t & a, const hp_t & b )
	{
		return ( a.x - o.x ) * ( b.y - o.y ) - ( a.y - o.y ) * ( b.x - o.x );
	};
	idList<hp_t> h;
	h.SetNum( 2 * q.Num() );
	int n = 0;
	for( int k = 0; k < q.Num(); k++ )
	{
		while( n >= 2 && cross( h[n - 2], h[n - 1], q[k] ) <= 0 )
		{
			n--;
		}
		h[n++] = q[k];
	}
	for( int k = q.Num() - 2, lower = n + 1; k >= 0; k-- )
	{
		while( n >= lower && cross( h[n - 2], h[n - 1], q[k] ) <= 0 )
		{
			n--;
		}
		h[n++] = q[k];
	}
	n--;	// the last point repeats the first
	if( n < 3 )
	{
		return NULL;
	}
	idWinding* w = new idWinding( n );
	for( int k = 0; k < n; k++ )
	{
		w->AddPoint( pts[h[k].i] );
	}
	// the side windings' order: the same normal as the side's plane
	idVec3 wn;
	float wd;
	w->GetPlane( wn, wd );
	if( wn * normal < 0.0f )
	{
		w->ReverseSelf();
	}
	return w;
}
//puncho end
static void ClipSideByTree_r( idWinding* w, side_t* side, node_t* node )
{
	idWinding*		front, *back;

	if( !w )
	{
		return;
	}

	if( node->planenum != PLANENUM_LEAF )
	{
		if( side->planenum == node->planenum )
		{
			ClipSideByTree_r( w, side, node->children[0] );
			return;
		}
		if( side->planenum == ( node->planenum ^ 1 ) )
		{
			ClipSideByTree_r( w, side, node->children[1] );
			return;
		}

		w->Split( dmapGlobals.mapPlanes[ node->planenum ], ON_EPSILON, &front, &back );
		delete w;

		ClipSideByTree_r( front, side, node->children[0] );
		ClipSideByTree_r( back, side, node->children[1] );

		return;
	}

	//puncho start - Phase 2C P2 (V1)
	if( node->opaque )
	{
		clipHitOpaque = true;
	}
	else if( dmap_visibleHullFix.GetBool() && dmap_brushBaseWindings.GetBool() )	//puncho - Phase 2C P2.1: V1 follows S5
	{
		for( int k = 0; k < w->GetNumPoints(); k++ )
		{
			if( clipHullPoints.Num() == clipHullPoints.NumAllocated() )
			{
				clipHullPoints.Resize( Max( 1024, 2 * clipHullPoints.NumAllocated() ) );	// doubling: Append alone grows by 16
			}
			clipHullPoints.Append( ( *w )[k] );
		}
	}
	//puncho end
	// if opaque leaf, don't add
	if( !node->opaque )
	{
		if( !side->visibleHull )
		{
			side->visibleHull = w->Copy();
		}
		else
		{
			side->visibleHull->AddToConvexHull( w, dmapGlobals.mapPlanes[ side->planenum ].Normal() );
		}
	}

	delete w;
	return;
}


/*
=====================
ClipSidesByTree

Creates side->visibleHull for all visible sides

The visible hull for a side will consist of the convex hull of
all points in non-opaque clusters, which allows overlaps
to be trimmed off automatically.
=====================
*/
void ClipSidesByTree( uEntity_t* e )
{
	uBrush_t*		b;
	int				i;
	idWinding*		w;
	side_t*			side;
	primitive_t*		prim;

	common->VerbosePrintf( "----- ClipSidesByTree -----\n" );

	for( prim = e->primitives ; prim ; prim = prim->next )
	{
		b = prim->brush;
		if( !b )
		{
			// FIXME: other primitives!
			continue;
		}
		for( i = 0 ; i < b->numsides ; i++ )
		{
			side = &b->sides[i];
			if( !side->winding )
			{
				continue;
			}
			w = side->winding->Copy();
			side->visibleHull = NULL;
			clipHitOpaque = false;	//puncho - Phase 2C P2 (V1)
			clipHullPoints.SetNum( 0 );	//puncho - Phase 2C P2 (V1)
			ClipSideByTree_r( w, side, e->tree->headnode );
			//puncho start - Phase 2C P2 (V1), Opus A review: replace the incremental hull
			if( side->visibleHull && dmap_visibleHullFix.GetBool() && dmap_brushBaseWindings.GetBool() )	//puncho - Phase 2C P2.1: V1 follows S5
			{
				idWinding* fixed = clipHitOpaque ? MonotoneHull( clipHullPoints, dmapGlobals.mapPlanes[ side->planenum ].Normal() ) : side->winding->Copy();
				if( fixed )
				{
					delete side->visibleHull;
					side->visibleHull = fixed;
				}
			}
			//puncho end
			// for debugging, we can choose to use the entire original side
			// but we skip this if the side was completely clipped away
			if( side->visibleHull && dmapGlobals.noClipSides )
			{
				delete side->visibleHull;
				side->visibleHull = side->winding->Copy();
			}
		}
	}
	clipHullPoints.Clear();	//puncho - Phase 2C P2 (V1): the scratch list keeps no memory between entities
}



//=================================================================================

/*
====================
ClipTriIntoTree_r

This is used for adding curve triangles
The winding will be freed before it returns
====================
*/
void ClipTriIntoTree_r( idWinding* w, mapTri_t* originalTri, uEntity_t* e, node_t* node )
{
	idWinding*		front, *back;

	if( !w )
	{
		return;
	}

	if( node->planenum != PLANENUM_LEAF )
	{
		//common->Printf( "ClipTriIntoTree_r: splitting triangle with splitplane %i\n", node->nodeNumber );

		w->Split( dmapGlobals.mapPlanes[ node->planenum ], ON_EPSILON, &front, &back );
		delete w;

		ClipTriIntoTree_r( front, originalTri, e, node->children[0] );
		ClipTriIntoTree_r( back, originalTri, e, node->children[1] );

		return;
	}

	//common->Printf( "ClipTriIntoTree_r: leaf area = %i, opaque = %i, occupied = %i\n", node->area, node->occupied );

	// if opaque leaf, don't add
	if( !node->opaque && node->area >= 0 )
	{
		mapTri_t*	list;
		int			planeNum;
		idPlane		plane;
		textureVectors_t	texVec;

		list = WindingToTriList( w, originalTri );

		PlaneForTri( originalTri, plane );
		planeNum = FindFloatPlane( plane );

		TexVecForTri( &texVec, originalTri );

		AddTriListToArea( e, list, planeNum, node->area, &texVec, false );	//puncho - Phase 2C P3
	}

	delete w;
	return;
}





//=============================================================

/*
====================
CheckWindingInAreas_r

Returns the area number that the winding is in, or
-2 if it crosses multiple areas.

====================
*/
static int CheckWindingInAreas_r( const idWinding* w, node_t* node )
{
	idWinding*		front, *back;

	if( !w )
	{
		return -1;
	}

	if( node->planenum != PLANENUM_LEAF )
	{
		int		a1, a2;
#if 0
		if( side->planenum == node->planenum )
		{
			return CheckWindingInAreas_r( w, node->children[0] );
		}
		if( side->planenum == ( node->planenum ^ 1 ) )
		{
			return CheckWindingInAreas_r( w, node->children[1] );
		}
#endif
		w->Split( dmapGlobals.mapPlanes[ node->planenum ], ON_EPSILON, &front, &back );

		a1 = CheckWindingInAreas_r( front, node->children[0] );
		delete front;
		a2 = CheckWindingInAreas_r( back, node->children[1] );
		delete back;

		if( a1 == -2 || a2 == -2 )
		{
			return -2;	// different
		}
		if( a1 == -1 )
		{
			return a2;	// one solid
		}
		if( a2 == -1 )
		{
			return a1;	// one solid
		}

		if( a1 != a2 )
		{
			return -2;	// cross areas
		}
		return a1;
	}

	return node->area;
}



/*
====================
PutWindingIntoAreas_r

Clips a winding down into the bsp tree, then converts
the fragments to triangles and adds them to the area lists
====================
*/
static void PutWindingIntoAreas_r( uEntity_t* e, const idWinding* w, side_t* side, node_t* node )
{
	idWinding*		front, *back;
	int				area;

	if( !w )
	{
		return;
	}

	if( node->planenum != PLANENUM_LEAF )
	{
		if( side->planenum == node->planenum )
		{
			PutWindingIntoAreas_r( e, w, side, node->children[0] );
			return;
		}
		if( side->planenum == ( node->planenum ^ 1 ) )
		{
			PutWindingIntoAreas_r( e, w, side, node->children[1] );
			return;
		}

		// see if we need to split it
		// adding the "noFragment" flag to big surfaces like sky boxes
		// will avoid potentially dicing them up into tons of triangles
		// that take forever to optimize back together
		if( !dmapGlobals.fullCarve || side->material->NoFragment() )
		{
			area = CheckWindingInAreas_r( w, node );
			if( area >= 0 )
			{
				mapTri_t*	tri;

				// put in single area
				tri = TriListForSide( side, w );
				AddTriListToArea( e, tri, side->planenum, area, &side->texVec, true );	//puncho - Phase 2C P3
				return;
			}
		}

		w->Split( dmapGlobals.mapPlanes[ node->planenum ], ON_EPSILON, &front, &back );

		PutWindingIntoAreas_r( e, front, side, node->children[0] );
		if( front )
		{
			delete front;
		}

		PutWindingIntoAreas_r( e, back, side, node->children[1] );
		if( back )
		{
			delete back;
		}

		return;
	}

	//common->Printf( "PutWindingIntoAreas_r: leaf area = %i, opaque = %i\n", node->area, (int) node->opaque );

	// if opaque leaf, don't add
	if( node->area >= 0 && !node->opaque )
	{
		mapTri_t*	tri;

		tri = TriListForSide( side, w );
		AddTriListToArea( e, tri, side->planenum, node->area, &side->texVec, true );	//puncho - Phase 2C P3
	}
}

/*
====================
WP-SL3 / WP-SL6: CollectWindingAreas_r & ShareCensusAndBounds

Routes a visible hull down e->tree->headnode identically to PutWindingIntoAreas_r
(including on-plane handling and !fullCarve/NoFragment handling) to:
  1. Classify each info_shareplace record as 0-area, single-area, or multi-area (C-14: drawn/shadow/occluder sides only).
  2. Accumulate exact visible-hull area bounds for every copy's visible faces (C-22, later unioned with world area vertices in output.cpp).
====================
*/
static bool SideHasVisibleOutput( const side_t* s )
{
	const idMaterial* si = s->material;
	if( !si )
	{
		return false;
	}
	if( !si->SurfaceCastsShadow() && !si->IsDrawn() && !si->IsOccluder() )
	{
		return false;
	}
	return true;
}

static void CollectWindingAreas_r( const idWinding* w, const side_t* side, node_t* node,
								   idList<int>* outAreas, idList<idBounds>& areaBounds )
{
	if( !w )
	{
		return;
	}

	if( node->planenum != PLANENUM_LEAF )
	{
		if( side->planenum == node->planenum )
		{
			CollectWindingAreas_r( w, side, node->children[0], outAreas, areaBounds );
			return;
		}
		if( side->planenum == ( node->planenum ^ 1 ) )
		{
			CollectWindingAreas_r( w, side, node->children[1], outAreas, areaBounds );
			return;
		}

		if( !dmapGlobals.fullCarve || side->material->NoFragment() )
		{
			const int area = CheckWindingInAreas_r( w, node );
			if( area >= 0 )
			{
				if( w->GetNumPoints() >= 3 )
				{
					if( outAreas != NULL )
					{
						outAreas->AddUnique( area );
					}
					if( area < areaBounds.Num() )
					{
						for( int k = 0; k < w->GetNumPoints(); k++ )
						{
							areaBounds[area].AddPoint( ( *w )[k].ToVec3() );
						}
					}
				}
				return;
			}
		}

		idWinding* front = NULL;
		idWinding* back = NULL;
		w->Split( dmapGlobals.mapPlanes[ node->planenum ], ON_EPSILON, &front, &back );

		CollectWindingAreas_r( front, side, node->children[0], outAreas, areaBounds );
		if( front )
		{
			delete front;
		}

		CollectWindingAreas_r( back, side, node->children[1], outAreas, areaBounds );
		if( back )
		{
			delete back;
		}
		return;
	}

	if( node->area >= 0 && !node->opaque && w->GetNumPoints() >= 3 )
	{
		const int area = node->area;
		if( outAreas != NULL )
		{
			outAreas->AddUnique( area );
		}
		if( area < areaBounds.Num() )
		{
			for( int k = 0; k < w->GetNumPoints(); k++ )
			{
				areaBounds[area].AddPoint( ( *w )[k].ToVec3() );
			}
		}
	}
}

void ShareCensusAndBounds( uEntity_t* e )
{
	const int numPlaces = dmapGlobals.sharePlaces.Num();
	if( numPlaces <= 0 || e == NULL || e->tree == NULL || e->tree->headnode == NULL )
	{
		return;
	}

	dmapGlobals.shareAreaBounds.SetNum( Max( e->numAreas, 0 ) );
	for( int a = 0; a < dmapGlobals.shareAreaBounds.Num(); a++ )
	{
		dmapGlobals.shareAreaBounds[a].Clear();
	}

	idList< idList<int> > recAreas;
	recAreas.SetNum( numPlaces );

	for( primitive_t* prim = e->primitives; prim != NULL; prim = prim->next )
	{
		uBrush_t* b = prim->brush;
		if( b == NULL )
		{
			continue;
		}

		const int rec = b->shareRecord;
		if( rec >= 0 && rec < numPlaces )
		{
			for( int i = 0; i < b->numsides; i++ )
			{
				const side_t* side = &b->sides[i];
				if( side->visibleHull == NULL || !SideHasVisibleOutput( side ) )
				{
					continue;
				}
				CollectWindingAreas_r( side->visibleHull, side, e->tree->headnode,
									   &recAreas[rec], dmapGlobals.shareAreaBounds );
			}
		}
		else
		{
			// Also accumulate ordinary world brushes' visible hulls so C-22 shareAreaBounds covers
			// every drawn/shadow/occluder brush face (world curves/inlined models are also unioned in output.cpp).
			for( int i = 0; i < b->numsides; i++ )
			{
				const side_t* side = &b->sides[i];
				if( side->visibleHull == NULL || !SideHasVisibleOutput( side ) )
				{
					continue;
				}
				CollectWindingAreas_r( side->visibleHull, side, e->tree->headnode,
									   NULL, dmapGlobals.shareAreaBounds );
			}
		}
	}

	// WP-SL3 / WP-SL5 (Fable M2): Candidate B stamps each record whole into its _area<N> model, so
	// linking a straddling copy into multiple areas causes double-drawing & doubled additive lights
	// through open portals. Force straddling copies into world geometry until Candidate A exists.
	if( dmap_shareStraddle.GetInteger() != 0 )
	{
		common->Warning( "dmap_shareStraddle 1 is disabled under Candidate B area stamping (would double-draw across open portals); emitting straddling copies in world" );
	}
	const bool keepStraddlingShared = false;
	for( int r = 0; r < numPlaces; r++ )
	{
		dmapSharePlace_t& place = dmapGlobals.sharePlaces[r];
		dmapShareChunk_t* chunk = ( place.chunkIndex >= 0 && place.chunkIndex < dmapGlobals.shareChunks.Num() )
								  ? &dmapGlobals.shareChunks[place.chunkIndex]
								  : NULL;
		idList<int>& areas = recAreas[r];
		if( areas.Num() == 0 )
		{
			place.flags = DMAP_SHARE_PLACE_NO_AREA;
			place.areaNum = -1;
			if( chunk != NULL )
			{
				chunk->numNoArea++;
			}
		}
		else if( areas.Num() == 1 )
		{
			place.flags = 0;
			place.areaNum = areas[0];
			if( chunk != NULL )
			{
				chunk->numSingleArea++;
			}
		}
		else
		{
			if( chunk != NULL )
			{
				chunk->numStraddle++;
			}
			( void )keepStraddlingShared;
			place.flags = DMAP_SHARE_PLACE_EMITTED_IN_WORLD;
			place.areaNum = -1;
			if( chunk != NULL )
			{
				chunk->numEmittedInWorld++;
			}
		}
	}
}

/*
==================
AddMapTriToAreas

Used for curves and inlined models
==================
*/
void AddMapTriToAreas( mapTri_t* tri, uEntity_t* e )
{
	int				area;
	idWinding*		w;

	// skip degenerate triangles from pinched curves
	if( MapTriArea( tri ) <= 0 )
	{
		return;
	}

	if( dmapGlobals.fullCarve )
	{
		// always fragment into areas
		w = WindingForTri( tri );
		ClipTriIntoTree_r( w, tri, e, e->tree->headnode );
		return;
	}

	w = WindingForTri( tri );
	area = CheckWindingInAreas_r( w, e->tree->headnode );
	delete w;

	if( area == -1 )
	{
		return;
	}

	if( area >= 0 )
	{
		mapTri_t*	newTri;
		idPlane		plane;
		int			planeNum;
		textureVectors_t	texVec;

		// put in single area
		newTri = CopyMapTri( tri );
		newTri->next = NULL;

		PlaneForTri( tri, plane );
		planeNum = FindFloatPlane( plane );

		TexVecForTri( &texVec, newTri );

		AddTriListToArea( e, newTri, planeNum, area, &texVec, false );	//puncho - Phase 2C P3
	}
	else
	{
		// fragment into areas
		w = WindingForTri( tri );
		ClipTriIntoTree_r( w, tri, e, e->tree->headnode );
	}
}

/*
=====================
PutPrimitivesInAreas
=====================
*/
void PutPrimitivesInAreas( uEntity_t* e )
{
	uBrush_t*		b;
	int				i;
	side_t*			side;
	primitive_t*		prim;
	mapTri_t*		tri;

	common->VerbosePrintf( "----- PutPrimitivesInAreas -----\n" );

	// allocate space for surface chains for each area
	e->areas = ( uArea_t* )Mem_Alloc( e->numAreas * sizeof( e->areas[0] ), TAG_TOOLS );
	memset( e->areas, 0, e->numAreas * sizeof( e->areas[0] ) );

	GroupIndexBegin( e, dmap_groupIndex.GetBool() );	//puncho - Phase 2C wave 2

	// for each primitive, clip it to the non-solid leafs
	// and divide it into different areas
	for( prim = e->primitives ; prim ; prim = prim->next )
	{
		b = prim->brush;

		if( !b )
		{
			// add curve triangles
			for( tri = prim->curveTris ; tri ; tri = tri->next )
			{
				AddMapTriToAreas( tri, e );
			}

			// RB: add new polygon mesh
			for( tri = prim->polyTris ; tri ; tri = tri->next )
			{
				// we reversed the order for the BSP builder in ParsePolygonMesh, so put it back
				idDrawVert tmp = tri->v[0];
				tri->v[0] = tri->v[2];
				tri->v[2] = tmp;

				AddMapTriToAreas( tri, e );
			}
			// RB end
			continue;
		}

		// WP-SL3: skip emitting world area faces for sharelocked copy brushes that remain shared (or have no area).
		// Copies flagged EMITTED_IN_WORLD (straddling a visportal with dmap_shareStraddle 0) and dmap_shareExpand 2 emit normally.
		if( e == &dmapGlobals.uEntities[0]
				&& b->shareRecord >= 0
				&& dmap_shareExpand.GetInteger() == 1
				&& b->shareRecord < dmapGlobals.sharePlaces.Num() )
		{
			if( ( dmapGlobals.sharePlaces[b->shareRecord].flags & DMAP_SHARE_PLACE_EMITTED_IN_WORLD ) == 0 )
			{
				continue;
			}
		}

		// clip in brush sides
		for( i = 0 ; i < b->numsides ; i++ )
		{
			side = &b->sides[i];
			if( !side->visibleHull )
			{
				continue;
			}
			PutWindingIntoAreas_r( e, side->visibleHull, side, e->tree->headnode );
		}
	}

#if DMAP_INLINE_MODELS

	// optionally inline some of the func_static models
	if( dmapGlobals.entityNum == 0 )
	{
		//puncho - P2b.1.10b: MapInlineEligible decides, the rule idStaticEntity::Spawn hides by; the worldspawn's
		// inlineAllStatics is the one switch (dmap's inlineAll option is refused)
		const idDict& world = dmapGlobals.uEntities[0].mapEntity->epairs;
		const bool inlineAll = world.GetBool( "inlineAllStatics" );

		for( int eNum = 1 ; eNum < dmapGlobals.numEntities ; eNum++ )
		{
			uEntity_t* entity = &dmapGlobals.uEntities[eNum];
			const char* inlineReason;
			if( !MapInlineEligible( world, entity->mapEntity->epairs, inlineReason ) )
			{
				continue;
			}

			idStr modelName = entity->mapEntity->epairs.GetString( "model" );
			const char* entityName = entity->mapEntity->epairs.GetString( "name" );

			idRenderModel*	model = renderModelManager->FindModel( modelName );

			common->Printf( "inlining %s.%s\n", entityName, modelName.c_str() );
			dmapGlobals.totalInlinedModels++;

			idMat3	axis;
			axis.Identity();

			// get the rotation matrix in either full form, or single angle form
			if( !entity->mapEntity->epairs.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", axis ) )
			{
				// RB: TrenchBroom interop
				// support "angles", "modelscale" and "modelscale_vec" like in Quake 3
				idAngles angles;
				idMat3 rotMat;
				idMat3 scaleMat;

				rotMat.Identity();
				scaleMat.Identity();

				if( entity->mapEntity->epairs.GetAngles( "angles", "0 0 0", angles ) )
				{
					if( angles.pitch != 0.0f || angles.yaw != 0.0f || angles.roll != 0.0f )
					{
						rotMat = angles.ToMat3();
					}
				}
				else
				{
					float angle = entity->mapEntity->epairs.GetFloat( "angle" );
					if( angle != 0.0f )
					{
						rotMat = idAngles( 0.0f, angle, 0.0f ).ToMat3();
					}
					else
					{
						rotMat.Identity();
					}
				}

				idVec3 scaleVec;
				if( entity->mapEntity->epairs.GetVector( "modelscale_vec", "1 1 1", scaleVec ) )
				{
					// don't allow very small and negative values
					if( ( scaleVec.x != 1.0f || scaleVec.y != 1.0f || scaleVec.z != 1.0f ) && ( scaleVec.x > 0.01f && scaleVec.y > 0.01f && scaleVec.z > 0.01f ) )
					{
						scaleMat[0][0] = scaleVec.x;
						scaleMat[1][1] = scaleVec.y;
						scaleMat[2][2] = scaleVec.z;
					}
				}
				else
				{
					float scale = entity->mapEntity->epairs.GetFloat( "modelscale", 1.0f );
					if( scale != 1.0f && scale > 0.01f )
					{
						scaleMat[0][0] = scale;
						scaleMat[1][1] = scale;
						scaleMat[2][2] = scale;
					}
				}

				axis = scaleMat * rotMat;
			}

			idVec3	origin = entity->mapEntity->epairs.GetVector( "origin" );

			// TODO support skins

			for( i = 0 ; i < model->NumSurfaces() ; i++ )
			{
				const modelSurface_t* surface = model->Surface( i );
				const srfTriangles_t* tri = surface->geometry;

				mapTri_t	mapTri;
				memset( &mapTri, 0, sizeof( mapTri ) );
				mapTri.material = surface->shader;

				// don't let discretes (autosprites, etc) merge together
				if( mapTri.material->IsDiscrete() )
				{
					mapTri.mergeGroup = ( void* )surface;
				}

				if( inlineAll )
				{
					const char* materialName = mapTri.material->GetName();
					if( !mapTri.material->IsValid() || idStr::Cmp( materialName, "_default" ) == 0 )
					{
						continue;
					}
				}

				for( int j = 0 ; j < tri->numIndexes ; j += 3 )
				{
					for( int k = 0 ; k < 3 ; k++ )
					{
						idVec3 v = tri->verts[tri->indexes[j + k]].xyz;

						mapTri.v[k].xyz = v * axis + origin;

						mapTri.v[k].SetNormal( tri->verts[tri->indexes[j + k]].GetNormal() * axis );
						mapTri.v[k].SetTexCoord( tri->verts[tri->indexes[j + k]].GetTexCoord() );
					}

					AddMapTriToAreas( &mapTri, e );
				}
			}
		}
	}
#endif

	//puncho - Phase 2C wave 2: the index lives on through DressAreasPreOptimize; dmap.cpp calls GroupIndexEnd after it
}

//============================================================================


// RB begin
int FilterMeshesIntoTree_r( idWinding* w, mapTri_t* originalTri, node_t* node )
{
	idWinding*		front, *back;
	int				c;

	if( !w )
	{
		return 0;
	}

	if( node->planenum == PLANENUM_LEAF )
	{
		// add it to the leaf list
		if( originalTri->material->GetContentFlags() & CONTENTS_AREAPORTAL )
		{
			mapTri_t* list = CopyMapTri( originalTri );
			list->next = NULL;

			node->areaPortalTris = MergeTriLists( node->areaPortalTris, list );
		}

		const MapPolygonMesh* mapMesh = originalTri->originalMapMesh;

		// classify the leaf by the structural brush
		if( mapMesh->IsOpaque() )
		{
			node->opaque = true;
		}

		delete w;
		return 1;
	}

	// split it by the node plane
	w->Split( dmapGlobals.mapPlanes[ node->planenum ], ON_EPSILON, &front, &back );
	delete w;

	c = 0;
	c += FilterMeshesIntoTree_r( front, originalTri, node->children[0] );
	c += FilterMeshesIntoTree_r( back, originalTri, node->children[1] );

	return c;
}


/*
=====================
FilterMeshesIntoTree

Mark the leafs as opaque and areaportals and put mesh
fragments in each leaf so portal surfaces can be matched
to materials
=====================
*/
void FilterMeshesIntoTree( uEntity_t* e )
{
	uBrush_t*		b;
	primitive_t*	prim;
	mapTri_t*		tri;
	int				r;
	int				c_unique, c_clusters;

	common->VerbosePrintf( "----- FilterMeshesIntoTree -----\n" );

	c_unique = 0;
	c_clusters = 0;
	for( prim = e->primitives ; prim ; prim = prim->next )
	{
		b = prim->brush;

		if( !b )
		{
			// add BSP triangles
			for( tri = prim->polyTris ; tri ; tri = tri->next )
			{
				idWinding* w = WindingForTri( tri );

				c_unique++;
				r = FilterMeshesIntoTree_r( w, tri, e->tree->headnode );
				c_clusters += r;
			}
			continue;
		}
	}

	common->VerbosePrintf( "%5i total BSP triangles\n", c_unique );
	common->VerbosePrintf( "%5i cluster references\n", c_clusters );
}
// RB end

//============================================================================

/*
=================
ClipTriByLight

Carves a triangle by the frustom planes of a light, producing
a (possibly empty) list of triangles on the inside and outside.

The original triangle is not modified.

If no clipping is required, the result will be a copy of the original.

If clipping was required, the outside fragments will be planar clips, which
will benefit from re-optimization.
=================
*/
static void ClipTriByLight( const mapLight_t* light, const mapTri_t* tri,
							mapTri_t** in, mapTri_t** out )
{
	idWinding*	inside, *oldInside;
	idWinding*	outside[6];
	bool	hasOutside;
	int			i;

	*in = NULL;
	*out = NULL;

	// clip this winding to the light
	inside = WindingForTri( tri );
	hasOutside = false;
	for( i = 0 ; i < 6 ; i++ )
	{
		oldInside = inside;
		if( oldInside )
		{
			// RB begin
			oldInside->Split( light->frustumPlanes[i], 0, &outside[i], &inside );
			delete oldInside;
			// RB end
		}
		else
		{
			outside[i] = NULL;
		}
		if( outside[i] )
		{
			hasOutside = true;
		}
	}

	if( !inside )
	{
		// the entire winding is outside this light

		// free the clipped fragments
		for( i = 0 ; i < 6 ; i++ )
		{
			if( outside[i] )
			{
				delete outside[i];
			}
		}

		*out = CopyMapTri( tri );
		( *out )->next = NULL;

		return;
	}

	if( !hasOutside )
	{
		// the entire winding is inside this light

		// free the inside copy
		delete inside;

		*in = CopyMapTri( tri );
		( *in )->next = NULL;

		return;
	}

	// the winding is split
	*in = WindingToTriList( inside, tri );
	delete inside;

	// combine all the outside fragments
	for( i = 0 ; i < 6 ; i++ )
	{
		if( outside[i] )
		{
			mapTri_t*	list;

			list = WindingToTriList( outside[i], tri );
			delete outside[i];
			*out = MergeTriLists( *out, list );
		}
	}
}

/*
=================
BoundOptimizeGroup
=================
*/
static void BoundOptimizeGroup( optimizeGroup_t* group )
{
	group->bounds.Clear();
	for( mapTri_t* tri = group->triList ; tri ; tri = tri->next )
	{
		group->bounds.AddPoint( tri->v[0].xyz );
		group->bounds.AddPoint( tri->v[1].xyz );
		group->bounds.AddPoint( tri->v[2].xyz );
	}
}

/*
====================
CarveGroupsByLight

Divide each group into an inside group and an outside group, based
on which fragments are illuminated by the light's beam tree
====================
*/
static void CarveGroupsByLight( uEntity_t* e, mapLight_t* light )
{
	int			i;
	optimizeGroup_t*	group, *newGroup, *carvedGroups, *nextGroup;
	mapTri_t*	tri, *inside, *outside;
	uArea_t*		area;

	for( i = 0 ; i < e->numAreas ; i++ )
	{
		area = &e->areas[i];
		carvedGroups = NULL;

		// we will be either freeing or reassigning the groups as we go
		for( group = area->groups ; group ; group = nextGroup )
		{
			nextGroup = group->nextGroup;

			// if the surface doesn't get lit, don't carve it up
			if( ( light->def.lightShader->IsFogLight() && !group->material->ReceivesFog() )
					|| ( !light->def.lightShader->IsFogLight() && !group->material->ReceivesLighting() )
					|| !group->bounds.IntersectsBounds( light->def.globalLightBounds ) )
			{

				group->nextGroup = carvedGroups;
				carvedGroups = group;
				continue;
			}

			if( group->numGroupLights == MAX_GROUP_LIGHTS )
			{
				common->Error( "MAX_GROUP_LIGHTS around %f %f %f",
							   group->triList->v[0].xyz[0], group->triList->v[0].xyz[1], group->triList->v[0].xyz[2] );
			}

			// if the group doesn't face the light,
			// it won't get carved at all
			if( !light->def.lightShader->LightEffectsBackSides() &&
					!group->material->ReceivesLightingOnBackSides() &&
					dmapGlobals.mapPlanes[ group->planeNum ].Distance( light->def.parms.origin ) <= 0 )
			{

				group->nextGroup = carvedGroups;
				carvedGroups = group;
				continue;
			}

			// split into lists for hit-by-light, and not-hit-by-light
			inside = NULL;
			outside = NULL;

			for( tri = group->triList ; tri ; tri = tri->next )
			{
				mapTri_t*	in, *out;

				ClipTriByLight( light, tri, &in, &out );
				inside = MergeTriLists( inside, in );
				outside = MergeTriLists( outside, out );
			}

			if( inside )
			{
				newGroup = ( optimizeGroup_t* )Mem_Alloc( sizeof( *newGroup ), TAG_TOOLS );
				*newGroup = *group;
				newGroup->groupLights[newGroup->numGroupLights] = light;
				newGroup->numGroupLights++;
				newGroup->triList = inside;
				newGroup->nextGroup = carvedGroups;
				carvedGroups = newGroup;
			}

			if( outside )
			{
				newGroup = ( optimizeGroup_t* )Mem_Alloc( sizeof( *newGroup ), TAG_TOOLS );
				*newGroup = *group;
				newGroup->triList = outside;
				newGroup->nextGroup = carvedGroups;
				carvedGroups = newGroup;
			}

			// free the original
			group->nextGroup = NULL;
			FreeOptimizeGroupList( group );
		}

		// replace this area's group list with the new one
		area->groups = carvedGroups;
	}
}

/*
=====================
Prelight

Break optimize groups up into additional groups at light boundaries, so
optimization won't cross light bounds
=====================
*/
void Prelight( uEntity_t* e )
{
	int			i;
	int			start, end;
	mapLight_t*	light;

	// don't prelight anything but the world entity
	if( dmapGlobals.entityNum != 0 )
	{
		return;
	}

	if( !dmapGlobals.noMerge )
	{
		common->VerbosePrintf( "----- BuildLightShadows -----\n" );
		start = Sys_Milliseconds();

		// calc bounds for all the groups to speed things up
		for( i = 0 ; i < e->numAreas ; i++ )
		{
			uArea_t* area = &e->areas[i];

			for( optimizeGroup_t* group = area->groups ; group ; group = group->nextGroup )
			{
				BoundOptimizeGroup( group );
			}
		}

		end = Sys_Milliseconds();
		common->VerbosePrintf( "%5.1f seconds for BuildLightShadows\n", ( end - start ) / 1000.0 );
	}


	if( !dmapGlobals.noLightCarve )
	{
		common->VerbosePrintf( "----- CarveGroupsByLight -----\n" );
		start = Sys_Milliseconds();
		// now subdivide the optimize groups into additional groups for
		// each light that illuminates them
		for( i = 0 ; i < dmapGlobals.mapLights.Num() ; i++ )
		{
			light = dmapGlobals.mapLights[i];
			CarveGroupsByLight( e, light );
		}

		end = Sys_Milliseconds();
		common->VerbosePrintf( "%5.1f seconds for CarveGroupsByLight\n", ( end - start ) / 1000.0 );
	}

}



