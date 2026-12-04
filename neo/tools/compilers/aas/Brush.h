/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.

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

#ifndef __BRUSH_H__
#define __BRUSH_H__

/*
===============================================================================

	Brushes

===============================================================================
*/


#define BRUSH_PLANESIDE_FRONT		1
#define BRUSH_PLANESIDE_BACK		2
#define BRUSH_PLANESIDE_BOTH		( BRUSH_PLANESIDE_FRONT | BRUSH_PLANESIDE_BACK )
#define BRUSH_PLANESIDE_FACING		4

extern idCVar aas_brushWindingsDouble;	//puncho - Phase 2C P2.2: Brush.cpp

class idBrush;
class idBrushList;

void DisplayRealTimeString( const char* string, ... ) ID_STATIC_ATTRIBUTE_PRINTF( 1, 2 );


//===============================================================
//
//	idBrushSide
//
//===============================================================

#define SFL_SPLIT					0x0001
#define SFL_BEVEL					0x0002
#define SFL_USED_SPLITTER			0x0004
#define SFL_TESTED_SPLITTER			0x0008

class idBrushSide
{

	friend class idBrush;

public:
	idBrushSide();
	idBrushSide( const idPlane& plane, int planeNum );
	~idBrushSide();

	int						GetFlags() const
	{
		return flags;
	}
	void					SetFlag( int flag )
	{
		flags |= flag;
	}
	void					RemoveFlag( int flag )
	{
		flags &= ~flag;
	}
	const idPlane& 			GetPlane() const
	{
		return plane;
	}
	void					SetPlaneNum( int num )
	{
		planeNum = num;
	}
	int						GetPlaneNum()
	{
		return planeNum;
	}
	const idWinding* 		GetWinding() const
	{
		return winding;
	}
	idBrushSide* 			Copy() const;
	int						Split( const idPlane& splitPlane, idBrushSide** front, idBrushSide** back ) const;
	//puncho start - Phase 2C P2.2: the side's plane kept in double for aas_brushWindingsDouble
	const idDPlane& 		GetDPlane() const
	{
		return dplane;
	}
	// the same plane as GetPlane() made more exactly (a Valve 220 side's from its map points)
	void					SetDPlane( const idDPlane& p )
	{
		dplane = p;
	}
	//puncho end
	//puncho start - Phase 2C H3: the cut source of the side (idAASCutSources), -1 = none; copies and splits keep it
	int						GetCutSource() const
	{
		return cutSource;
	}
	void					SetCutSource( int source )
	{
		cutSource = source;
	}
	//puncho end

private:
	int						flags;
	int						planeNum;
	idPlane					plane;
	idDPlane				dplane;		//puncho - Phase 2C P2.2: plane widened, or made or moved in double
	idWinding* 				winding;
	int						cutSource;	//puncho - Phase 2C H3
};


//===============================================================
//
//	idBrush
//
//===============================================================

#define BFL_NO_VALID_SPLITTERS		0x0001

class idBrush
{

	friend class idBrushList;

public:
	idBrush();
	~idBrush();

	int						GetFlags() const
	{
		return flags;
	}
	void					SetFlag( int flag )
	{
		flags |= flag;
	}
	void					RemoveFlag( int flag )
	{
		flags &= ~flag;
	}
	void					SetEntityNum( int num )
	{
		entityNum = num;
	}
	void					SetPrimitiveNum( int num )
	{
		primitiveNum = num;
	}
	void					SetContents( int contents )
	{
		this->contents = contents;
	}
	int						GetContents() const
	{
		return contents;
	}
	const idBounds& 		GetBounds() const
	{
		return bounds;
	}
	float					GetVolume() const;
	int						GetNumSides() const
	{
		return sides.Num();
	}
	idBrushSide* 			GetSide( int i ) const
	{
		return sides[i];
	}
	void					SetPlaneSide( int s )
	{
		planeSide = s;
	}
	void					SavePlaneSide()
	{
		savedPlaneSide = planeSide;
	}
	int						GetSavedPlaneSide() const
	{
		return savedPlaneSide;
	}
	bool					FromSides( idList<idBrushSide*>& sideList );
	bool					FromWinding( const idWinding& w, const idPlane& windingPlane );
	bool					FromBounds( const idBounds& bounds );
	void					Transform( const idVec3& origin, const idMat3& axis );
	idBrush* 				Copy() const;
	bool					TryMerge( const idBrush* brush, const idPlaneSet& planeList );
	// returns true if the brushes did intersect
	bool					Subtract( const idBrush* b, idBrushList& list ) const;
	// split the brush into a front and back brush
	int						Split( const idPlane& plane, int planeNum, idBrush** front, idBrush** back, const idDPlane* dplane = NULL ) const;	//puncho - Phase 2C P2.2: dplane = the plane in double, if known
	// expand the brush for an axial bounding box
	void					ExpandForAxialBox( const idBounds& bounds );
	// next brush in list
	idBrush* 				Next() const
	{
		return next;
	}
	//puncho - Phase 2C H3 (F4): the brush in a message, as the mapper finds it (see Brush.cpp)
	const char* 			EditorName() const;

private:
	mutable idBrush* 		next;				// next brush in list
	int						entityNum;			// entity number in editor
	int						primitiveNum;		// primitive number in editor
	int						flags;				// brush flags
	bool					windingsValid;		// set when side windings are valid
	int						contents;			// contents of brush
	int						planeSide;			// side of a plane this brush is on
	int						savedPlaneSide;		// saved plane side
	idBounds				bounds;				// brush bounds
	idList<idBrushSide*>	sides;				// list with sides

private:
	bool					CreateWindings();
	bool					CreateWindingsDouble();	//puncho - Phase 2C P2.2
	bool					MidWindingDouble( const idDPlane& plane, idWinding** mid ) const;	//puncho - Phase 2C P2.2
	bool					AllSidesAxial() const;	//puncho - Phase 2C P2.2
	void					BoundBrush( const idBrush* original = NULL );
	void					AddBevelsForAxialBox();
	bool					RemoveSidesWithoutWinding();
};


//===============================================================
//
//	idBrushList
//
//===============================================================

class idBrushList
{
public:
	idBrushList();
	~idBrushList();

	int						Num() const
	{
		return numBrushes;
	}
	int						NumSides() const
	{
		return numBrushSides;
	}
	idBrush* 				Head() const
	{
		return head;
	}
	idBrush* 				Tail() const
	{
		return tail;
	}
	void					Clear()
	{
		head = tail = NULL;
		numBrushes = 0;
	}
	bool					IsEmpty() const
	{
		return ( numBrushes == 0 );
	}
	idBounds				GetBounds() const;
	// add brush to the tail of the list
	void					AddToTail( idBrush* brush );
	// add list to the tail of the list
	void					AddToTail( idBrushList& list );
	// add brush to the front of the list
	void					AddToFront( idBrush* brush );
	// add list to the front of the list
	void					AddToFront( idBrushList& list );
	// remove the brush from the list
	void					Remove( idBrush* brush );
	// remove the brush from the list and delete the brush
	void					Delete( idBrush* brush );
	// returns a copy of the brush list
	idBrushList* 			Copy() const;
	// delete all brushes in the list
	void					Free();
	// split the brushes in the list into two lists
	void					Split( const idPlane& plane, int planeNum, idBrushList& frontList, idBrushList& backList, bool useBrushSavedPlaneSide = false );
	// chop away all brush overlap
	void					Chop( bool ( *ChopAllowed )( idBrush* b1, idBrush* b2 ) );
	// merge brushes
	void					Merge( bool ( *MergeAllowed )( idBrush* b1, idBrush* b2 ) );
	// set the given flag on all brush sides facing the plane
	void					SetFlagOnFacingBrushSides( const idPlane& plane, int flag );
	// get a list with planes for all brushes in the list
	void					CreatePlaneList( idPlaneSet& planeList ) const;
	// write a brush map with the brushes in the list
	void					WriteBrushMap( const idStr& fileName, const idStr& ext ) const;

private:
	idBrush* 				head;
	idBrush* 				tail;
	int						numBrushes;
	int						numBrushSides;
};


//===============================================================
//
//	idBrushMap
//
//===============================================================

class idBrushMap
{

public:
	idBrushMap( const idStr& fileName, const idStr& ext );
	~idBrushMap();
	void					SetTexture( const idStr& textureName )
	{
		texture = textureName;
	}
	void					WriteBrush( const idBrush* brush );
	void					WriteBrushList( const idBrushList& brushList );

private:
	idFile* 				fp;
	idStr					texture;
	int						brushCount;
};


//===============================================================
//
//	idAASCutSources ( puncho - Phase 2C H3, "why is this AAS edge here" )
//
//	The source of every plane the AAS compiler cuts on: a map primitive's side, a bevel, the BSP's grid or midsplit, a
//	gravity, ledge or air split cut, the outer bounds. A brush side carries its source through copies, splits and
//	merges; a BSP node takes the source of its split, a portal its node's, a face its portal's, and each floor edge the
//	source of the area's other face along it (AASBuild_vis.cpp). Where the sides of several map primitives lie on a
//	split's plane the node keeps them as a group, and a face takes the one it stands against. Only built while the
//	compiler writes the AAS visualizer's overlay (aas_visFile); aasCutSources is NULL otherwise and nothing is recorded.
//
//===============================================================

// the core's numbers ( AasVis.h: aasvis::CutKind, PrimType, CUT_FLAG_*; AASBuild_vis.cpp asserts they agree )
enum
{
	AASCUT_UNKNOWN, AASCUT_SIDE, AASCUT_BEVEL, AASCUT_PATCH, AASCUT_TERRAIN, AASCUT_GRID, AASCUT_MIDSPLIT, AASCUT_GRAVITY,
	AASCUT_LEDGE, AASCUT_AIR, AASCUT_BOUNDS, AASCUT_NUM_KINDS
};
enum { AASCUTPRIM_BRUSH, AASCUTPRIM_PATCH, AASCUTPRIM_TERRAIN };
#define AASCUT_FLAG_SHARED			1
#define AASCUT_FLAG_OPEN			2

// how the compile placed a primitive: the file's coordinates less parseOrigin (the entity origin the parser took off),
// turned by axis and moved by origin
typedef struct aasCutXform_s
{
	idVec3					parseOrigin;
	idVec3					origin;
	idMat3					axis;
	bool					rotated;
} aasCutXform_t;

typedef struct aasCutPrim_s
{
	int						type;			// AASCUTPRIM_*
	int						entity;			// the editor's numbers: idMapPrimitive::GetFileEntity, GetFilePrimitive; -1 = none
	int						brush;
	int						sides;			// as written ( a patch: 0 )
	idBounds				bounds;			// the file's coordinates
	idVec3					centroid;		// the mean of its distinct vertices, the file's coordinates ( aasvis::PointCentroid )
	int						xform;			// into idAASCutSources::xforms
	int						firstSource;	// its sides' sources follow AddPrim in the file's order ( a brush, terrain )
} aasCutPrim_t;

typedef struct aasCutSource_s
{
	int						kind;			// AASCUT_*
	int						flags;			// AASCUT_FLAG_*
	int						prim;			// into idAASCutSources::prims, -1 = none
	int						side;			// the side in the file's order, -1 = none
	idPlane					plane;			// what the core's Cut holds for the kind ( a side's: the file's coordinates )
} aasCutSource_t;

// one side of a map primitive on a split's plane, as the node held it
typedef struct aasCutCandidate_s
{
	int						source;
	idPlane					plane;			// the side's plane in the node ( expanded ), its normal out of the brush
	idWinding* 				winding;
	idBounds				bounds;
} aasCutCandidate_t;

// a map side that idBrush::TryMerge folded into another's coplanar side, before the expansion ( world coordinates )
typedef struct aasCutMergePart_s
{
	int						source;
	idPlane					plane;
	idWinding* 				winding;
	int						next;			// the next part of the same merged side, -1 = last
} aasCutMergePart_t;

// a bevel of a brush idBrushList::Merge joined from several map primitives: one bevel side stands for the whole joined
// shape, so each floor edge on it names the member standing at the edge ( ResolveBevel )
typedef struct aasCutBevel_s
{
	idPlane					plane;			// the bevel, world coordinates, before the box expansion
	int						first;			// into idAASCutSources::bevelMembers and bevelRecords
	int						num;
} aasCutBevel_t;

typedef struct aasCutGroup_s
{
	int						first;			// into idAASCutSources::candidates
	int						num;
	int						open;			// the source a face in open space takes ( the split's own )
	int						flags;			// AASCUT_FLAG_SHARED when the candidates come from several primitives
} aasCutGroup_t;

// a node's, a portal's or a face's source: >= 0 a source, -1 none, <= -2 the group -2 - value
#define AASCUT_GROUP( value )		( -2 - ( value ) )

class idAASCutSources
{
public:
	idAASCutSources();
	~idAASCutSources();

	int						AddXform( const idVec3& parseOrigin, const idVec3& origin, const idMat3& axis );
	int						AddPrim( int type, int entity, int brush, int sides, const idBounds& fileBounds, const idVec3& fileCentroid, int xform );
	int						Add( int kind, int prim, int side, const idPlane& plane, int flags = 0 );
	// the plane of a world plane in the primitive's file coordinates
	idPlane					FilePlane( int prim, const idPlane& worldPlane ) const;
	// a BSP split on planeNum that FindSplitter took from chosen: the sides on the plane give the source
	int						BrushSplit( const idBrushList& brushes, int planeNum, const idBrushSide* chosen );
	// a grid or midsplit cut ( source ): the sides on its plane, if any, give a wall its source
	int						GridSplit( const idBrushList& brushes, const idPlane& plane, int source );
	// the source of a gravity cut at the rim of the floor whose source is floor ( one record a floor side; floor -1: the
	// cut's own, one record for all, no primitive, no plane )
	int						Gravity( int floor );
	// the source a face of the value gives at the point, as Resolve, ResolveMerged and ResolveBevel give it, with no count
	int						Pick( int value, const idVec3& point, const idVec3& towardArea, const idBounds& box, bool open = false );
	// the source and flags a face of the value gives at a point of its edge; towardArea: the face's normal into the area
	int						Resolve( int value, const idVec3& point, const idVec3& towardArea, bool open, int& flags, bool count = true );
	// idBrush::TryMerge keeps kept for itself and other, coplanar: both sources stay, with their windings
	void					MergeSides( const idBrushSide* kept, const idBrushSide* other );
	// a source whose side took in others ( MergeSides ): the one whose side holds the point of the expanded plane
	int						ResolveMerged( int source, const idVec3& point, const idBounds& box, bool count = true );
	// the map primitives a brush's sides come from ( its own and the parts MergeSides kept ), once each
	void					MergedMembers( const idList<idBrushSide*>& sides, idList<int>& members ) const;
	// a bevel record of a brush joined from several members ( two or more ): ResolveBevel may name another member
	void					BevelMembers( int record, const idPlane& worldPlane, const idList<int>& members );
	// a bevel of a joined brush: the bevel of the member whose expanded side planes hold the point ( the own first )
	int						ResolveBevel( int source, const idVec3& point, const idBounds& box, bool count = true );
	// how far the point lies outside the primitive's side planes moved out by the box ( 0 inside; 1e29: no planes )
	float					PrimDistance( int prim, const idVec3& point, const idBounds& box ) const;
	// the distance from p to the winding on plane: 0 ( the plane's distance ) inside it, else to its nearest edge
	static float			WindingDistance( const idWinding& w, const idPlane& plane, const idVec3& p );

	idList<aasCutXform_t>	xforms;
	idList<aasCutPrim_t>	prims;
	idList<aasCutSource_t>	sources;
	idList<aasCutGroup_t>	groups;
	idList<aasCutCandidate_t> candidates;
	idList<aasCutMergePart_t> mergeParts;
	idList<int>				mergeFirst;				// per source: its first merge part, -1 = none
	idList<int>				gravityOf;				// per floor source: its gravity cut record, -1 = none yet
	idList<aasCutBevel_t>	bevels;
	idList<int>				bevelMembers;			// per bevel: its members' prims
	idList<int>				bevelRecords;			// parallel: that member's bevel record, -1 = none yet
	idList<int>				bevelOf;				// per source: its bevel of a joined brush, -1 = none

	// counts for the log
	int						numBrushSplits;
	int						numSharedSplits;		// brush splits whose plane held sides of several primitives
	int						numGridGroups;			// grid or midsplit cuts on a plane sides of the node lie on
	int						numResolved;			// group look-ups ( floor edges whose face had a group )
	int						numResolvedOther;		// of those, a side other than the split's own
	int						numMerged;				// sides TryMerge folded into others
	int						numResolvedMerged;		// floor edges whose side took in others ( ResolveMerged )
	int						numResolvedMergedOther;	// of those, another part than the side's own
	int						numBevelGroups;			// bevels of brushes joined from several members
	int						numResolvedBevel;		// floor edges on such a bevel ( ResolveBevel )
	int						numResolvedBevelOther;	// of those, another member than the bevel's own
	int						numLedgeFloor;			// ledges whose side names no primitive: named by their floor

private:
	int						lastXform;
	int						gravitySource;
	int						FromCandidates( int first, int open, bool alwaysGroup );
};

extern idAASCutSources* aasCutSources;	// NULL: no cut sources recorded ( Brush.cpp )

#endif /* !__BRUSH_H__ */
