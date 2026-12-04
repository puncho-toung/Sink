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

#include "precompiled.h"
#pragma hdrstop

#include "Brush.h"

#define BRUSH_EPSILON					0.1f
#define BRUSH_PLANE_NORMAL_EPSILON		0.00001f
#define BRUSH_PLANE_DIST_EPSILON		0.01f

#define OUTPUT_UPDATE_TIME				500		// update every 500 msec

//puncho start - Phase 2C P2.2: the AAS compiler's brush and BSP windings in double
idCVar aas_brushWindingsDouble( "aas_brushWindingsDouble", "1", CVAR_TOOL | CVAR_BOOL, "1 = the windings of a brush with a non-axial side, every brush split's mid winding, and the BSP's node portals, node split windings and portal splits are made in double from the planes kept in double (a Valve 220 side's from its map points, expanded planes moved in double) and rounded once per coordinate; 0 = float as in v0001.7k" );
//puncho end

//#define OUTPUT_CHOP_STATS

/*
============
DisplayRealTimeString
============
*/
void DisplayRealTimeString( const char* string, ... )
{
	va_list argPtr;
	char buf[MAX_STRING_CHARS];
	static int lastUpdateTime;
	int time;

	time = Sys_Milliseconds();
	if( time > lastUpdateTime + OUTPUT_UPDATE_TIME )
	{
		va_start( argPtr, string );
		idStr::vsnPrintf( buf, sizeof( buf ), string, argPtr );
		va_end( argPtr );
		common->Printf( buf );
		lastUpdateTime = time;
	}
}


//===============================================================
//
//	idBrushSide
//
//===============================================================

/*
============
idBrushSide::idBrushSide
============
*/
idBrushSide::idBrushSide()
{
	flags = 0;
	planeNum = -1;
	winding = NULL;
	cutSource = -1;	//puncho - Phase 2C H3
}

/*
============
idBrushSide::idBrushSide
============
*/
idBrushSide::idBrushSide( const idPlane& plane, int planeNum )
{
	this->flags = 0;
	this->plane = plane;
	this->dplane.FromPlane( plane );	//puncho - Phase 2C P2.2
	this->planeNum = planeNum;
	this->winding = NULL;
	this->cutSource = -1;	//puncho - Phase 2C H3
}

/*
============
idBrushSide::~idBrushSide
============
*/
idBrushSide::~idBrushSide()
{
	if( winding )
	{
		delete winding;
	}
}

/*
============
idBrushSide::Copy
============
*/
idBrushSide* idBrushSide::Copy() const
{
	idBrushSide* side;

	side = new idBrushSide( plane, planeNum );
	side->flags = flags;
	side->dplane = dplane;	//puncho - Phase 2C P2.2
	side->cutSource = cutSource;	//puncho - Phase 2C H3
	if( winding )
	{
		side->winding = winding->Copy();
	}
	else
	{
		side->winding = NULL;
	}
	return side;
}

/*
============
idBrushSide::Split
============
*/
int idBrushSide::Split( const idPlane& splitPlane, idBrushSide** front, idBrushSide** back ) const
{
	idWinding* frontWinding, *backWinding;

	assert( winding );

	*front = *back = NULL;

	winding->Split( splitPlane, 0.0f, &frontWinding, &backWinding );

	if( frontWinding )
	{
		( *front ) = new idBrushSide( plane, planeNum );
		( *front )->winding = frontWinding;
		( *front )->flags = flags;
		( *front )->dplane = dplane;	//puncho - Phase 2C P2.2
		( *front )->cutSource = cutSource;	//puncho - Phase 2C H3
	}

	if( backWinding )
	{
		( *back ) = new idBrushSide( plane, planeNum );
		( *back )->winding = backWinding;
		( *back )->flags = flags;
		( *back )->dplane = dplane;	//puncho - Phase 2C P2.2
		( *back )->cutSource = cutSource;	//puncho - Phase 2C H3
	}

	if( frontWinding && backWinding )
	{
		return PLANESIDE_CROSS;
	}
	else if( frontWinding )
	{
		return PLANESIDE_FRONT;
	}
	else
	{
		return PLANESIDE_BACK;
	}
}


//===============================================================
//
//	idBrushSide
//
//===============================================================

/*
============
idBrush::idBrush
============
*/
idBrush::idBrush()
{
	contents = flags = 0;
	bounds.Clear();
	sides.Clear();
	windingsValid = false;
}


/*
============
idBrush::~idBrush
============
*/
idBrush::~idBrush()
{
	for( int i = 0; i < sides.Num(); i++ )
	{
		delete sides[i];
	}
}

/*
============
idBrush::RemoveSidesWithoutWinding
============
*/
bool idBrush::RemoveSidesWithoutWinding()
{
	int i;

	for( i = 0; i < sides.Num(); i++ )
	{

		if( sides[i]->winding )
		{
			continue;
		}

		sides.RemoveIndex( i );
		i--;
	}

	return ( sides.Num() >= 4 );
}

//puncho start - Phase 2C P2.2: the brush windings in double
/*
============
idBrush::AllSidesAxial
============
*/
bool idBrush::AllSidesAxial() const
{
	for( int i = 0; i < sides.Num(); i++ )
	{
		if( sides[i]->plane.Type() >= PLANETYPE_TRUEAXIAL )
		{
			return false;
		}
	}
	return true;
}

/*
============
idBrush::CreateWindingsDouble

CreateWindings with each side's winding made from the 2^18 square at world coordinates and clipped in double
(idDWinding) by the other sides' planes kept in double, then rounded once per coordinate. In float the corner where
sides meet moves with the rounding of the coordinates, the more the nearer coplanar the sides are, so the AAS made from
such brushes changes with where the content sits (P2.2 plan D, 66 maps: with the BSP's windings in double too, the mean
aas48 area spread over copies of a map at 0, 28k and 30k fell from 5.35 to 3.16 % for integer content and from 5.39 to
4.91 % for rotated). In double a brush frame makes no measurable difference (P2.2 inv A), so the windings are made at
world coordinates. Returns false, with the bounds cleared, when a clip overflows idDWinding: the caller then clips in
float.
============
*/
bool idBrush::CreateWindingsDouble()
{
	idDWinding w;

	for( int i = 0; i < sides.Num(); i++ )
	{
		idBrushSide* side = sides[i];

		if( side->winding )
		{
			delete side->winding;
			side->winding = NULL;
		}

		w.BaseForPlane( side->dplane, MAX_WORLD_SIZE );

		bool left = true;
		for( int j = 0; j < sides.Num() && left; j++ )
		{
			if( i == j )
			{
				continue;
			}
			// keep the winding if on the clip plane
			left = w.Clip( -sides[j]->dplane, BRUSH_EPSILON, true );
		}

		if( w.Overflowed() )
		{
			bounds.Clear();
			return false;
		}

		if( left )
		{
			side->winding = w.ToWinding( vec3_origin );
			for( int j = 0; j < side->winding->GetNumPoints(); j++ )
			{
				bounds.AddPoint( ( *side->winding )[j].ToVec3() );
			}
		}
	}
	return true;
}
//puncho end

/*
============
idBrush::CreateWindings
============
*/
bool idBrush::CreateWindings()
{
	int i, j;
	idBrushSide* side;

	bounds.Clear();
	//puncho start - Phase 2C P2.2: in double for a brush with a non-axial side; the float clip below for an all-axial
	// brush (exact either way) or if a clip overflows
	if( !aas_brushWindingsDouble.GetBool() || AllSidesAxial() || !CreateWindingsDouble() )
	//puncho end
	for( i = 0; i < sides.Num(); i++ )
	{
		side = sides[i];

		if( side->winding )
		{
			delete side->winding;
		}

		side->winding = new idWinding( side->plane.Normal(), side->plane.Dist() );

		for( j = 0; j < sides.Num() && side->winding; j++ )
		{
			if( i == j )
			{
				continue;
			}
			// keep the winding if on the clip plane
			side->winding = side->winding->Clip( -sides[j]->plane, BRUSH_EPSILON, true );
		}

		if( side->winding )
		{
			for( j = 0; j < side->winding->GetNumPoints(); j++ )
			{
				bounds.AddPoint( ( *side->winding )[j].ToVec3() );
			}
		}
	}

	if( bounds[0][0] > bounds[1][0] )
	{
		return false;
	}
	for( i = 0; i < 3; i++ )
	{
		if( bounds[0][i] < MIN_WORLD_COORD || bounds[1][i] > MAX_WORLD_COORD )
		{
			return false;
		}
	}

	windingsValid = true;

	return true;
}

/*
============
idBrush::BoundBrush
============
*/
void idBrush::BoundBrush( const idBrush* original )
{
	int i, j;
	idBrushSide* side;
	idWinding* w;

	assert( windingsValid );

	bounds.Clear();
	for( i = 0; i < sides.Num(); i++ )
	{
		side = sides[i];

		w = side->winding;

		if( !w )
		{
			continue;
		}

		for( j = 0; j < w->GetNumPoints(); j++ )
		{
			bounds.AddPoint( ( *w )[j].ToVec3() );
		}
	}

	if( bounds[0][0] > bounds[1][0] )
	{
		if( original )
		{
			idBrushMap* bm = new idBrushMap( "error_brush", "_original" );
			bm->WriteBrush( original );
			delete bm;
		}
		common->Error( "idBrush::BoundBrush: %s without windings", EditorName() );	//puncho - Phase 2C H3 (F4)
	}

	for( i = 0; i < 3; i++ )
	{
		if( bounds[0][i] < MIN_WORLD_COORD || bounds[1][i] > MAX_WORLD_COORD )
		{
			if( original )
			{
				idBrushMap* bm = new idBrushMap( "error_brush", "_original" );
				bm->WriteBrush( original );
				delete bm;
			}
			common->Error( "idBrush::BoundBrush: %s is unbounded", EditorName() );	//puncho - Phase 2C H3 (F4)
		}
	}
}

/*
============
idBrush::FromSides
============
*/
bool idBrush::FromSides( idList<idBrushSide*>& sideList )
{
	int i;

	for( i = 0; i < sideList.Num(); i++ )
	{
		sides.Append( sideList[i] );
	}

	sideList.Clear();

	return CreateWindings();
}

/*
============
idBrush::FromWinding
============
*/
bool idBrush::FromWinding( const idWinding& w, const idPlane& windingPlane )
{
	int i, j, bestAxis;
	idPlane plane;
	idVec3 normal, axialNormal;

	sides.Append( new idBrushSide( windingPlane, -1 ) );
	sides.Append( new idBrushSide( -windingPlane, -1 ) );

	bestAxis = 0;
	for( i = 1; i < 3; i++ )
	{
		if( idMath::Fabs( windingPlane.Normal()[i] ) > idMath::Fabs( windingPlane.Normal()[bestAxis] ) )
		{
			bestAxis = i;
		}
	}
	axialNormal = vec3_origin;
	if( windingPlane.Normal()[bestAxis] > 0.0f )
	{
		axialNormal[bestAxis] = 1.0f;
	}
	else
	{
		axialNormal[bestAxis] = -1.0f;
	}

	for( i = 0; i < w.GetNumPoints(); i++ )
	{
		j = ( i + 1 ) % w.GetNumPoints();
		normal = ( w[j].ToVec3() - w[i].ToVec3() ).Cross( axialNormal );
		if( normal.Normalize() < 0.5f )
		{
			continue;
		}
		plane.SetNormal( normal );
		plane.FitThroughPoint( w[j].ToVec3() );
		sides.Append( new idBrushSide( plane, -1 ) );
	}

	if( sides.Num() < 4 )
	{
		for( i = 0; i < sides.Num(); i++ )
		{
			delete sides[i];
		}
		sides.Clear();
		return false;
	}

	sides[0]->winding = w.Copy();
	windingsValid = true;
	BoundBrush();

	return true;
}

/*
============
idBrush::FromBounds
============
*/
bool idBrush::FromBounds( const idBounds& bounds )
{
	int axis, dir;
	idVec3 normal;
	idPlane plane;

	for( axis = 0; axis < 3; axis++ )
	{
		for( dir = -1; dir <= 1; dir += 2 )
		{
			normal = vec3_origin;
			normal[axis] = dir;
			plane.SetNormal( normal );
			plane.SetDist( dir * bounds[( dir == 1 )][axis] );
			sides.Append( new idBrushSide( plane, -1 ) );
		}
	}

	return CreateWindings();
}

/*
============
idBrush::Transform
============
*/
void idBrush::Transform( const idVec3& origin, const idMat3& axis )
{
	int i;
	bool transformed = false;

	if( axis.IsRotated() )
	{
		for( i = 0; i < sides.Num(); i++ )
		{
			sides[i]->plane.RotateSelf( vec3_origin, axis );
		}
		transformed = true;
	}
	if( origin != vec3_origin )
	{
		for( i = 0; i < sides.Num(); i++ )
		{
			sides[i]->plane.TranslateSelf( origin );
		}
		transformed = true;
	}
	if( transformed )
	{
		//puncho start - Phase 2C P2.2: a plane made in double is not carried through the transform
		for( i = 0; i < sides.Num(); i++ )
		{
			sides[i]->dplane.FromPlane( sides[i]->plane );
		}
		//puncho end
		CreateWindings();
	}
}

/*
============
idBrush::GetVolume
============
*/
float idBrush::GetVolume() const
{
	int i;
	idWinding* w;
	idVec3 corner;
	float d, area, volume;

	// grab the first valid point as a corner
	w = NULL;
	for( i = 0; i < sides.Num(); i++ )
	{
		w = sides[i]->winding;
		if( w )
		{
			break;
		}
	}
	if( !w )
	{
		return 0.0f;
	}
	corner = ( *w )[0].ToVec3();

	// create tetrahedrons to all other sides
	volume = 0.0f;
	for( ; i < sides.Num(); i++ )
	{
		w = sides[i]->winding;
		if( !w )
		{
			continue;
		}
		d = -( corner * sides[i]->plane.Normal() - sides[i]->plane.Dist() );
		area = w->GetArea();
		volume += d * area;
	}

	return ( volume * ( 1.0f / 3.0f ) );
}

/*
============
idBrush::Subtract
============
*/
bool idBrush::Subtract( const idBrush* b, idBrushList& list ) const
{
	int i;
	idBrush* front, *back;
	const idBrush* in;

	list.Clear();
	in = this;
	for( i = 0; i < b->sides.Num() && in; i++ )
	{

		in->Split( b->sides[i]->plane, b->sides[i]->planeNum, &front, &back, &b->sides[i]->dplane );	//puncho - Phase 2C P2.2: the plane in double

		if( in != this )
		{
			delete in;
		}
		if( front )
		{
			list.AddToTail( front );
		}
		in = back;
	}
	// if didn't really intersect
	if( !in )
	{
		list.Free();
		return false;
	}

	delete in;
	return true;
}

/*
============
idBrush::TryMerge
============
*/
bool idBrush::TryMerge( const idBrush* brush, const idPlaneSet& planeList )
{
	int i, j, k, l, m, seperatingPlane;
	const idBrush* brushes[2];
	const idWinding* w;
	const idPlane* plane;

	// brush bounds should overlap
	for( i = 0; i < 3; i++ )
	{
		if( bounds[0][i] > brush->bounds[1][i] + 0.1f )
		{
			return false;
		}
		if( bounds[1][i] < brush->bounds[0][i] - 0.1f )
		{
			return false;
		}
	}

	// the brushes should share an opposite plane
	seperatingPlane = -1;
	for( i = 0; i < GetNumSides(); i++ )
	{
		for( j = 0; j < brush->GetNumSides(); j++ )
		{
			if( GetSide( i )->GetPlaneNum() == ( brush->GetSide( j )->GetPlaneNum() ^ 1 ) )
			{
				// may only have one seperating plane
				if( seperatingPlane != -1 )
				{
					return false;
				}
				seperatingPlane = GetSide( i )->GetPlaneNum();
				break;
			}
		}
	}
	if( seperatingPlane == -1 )
	{
		return false;
	}

	brushes[0] = this;
	brushes[1] = brush;

	for( i = 0; i < 2; i++ )
	{

		j = !i;

		for( k = 0; k < brushes[i]->GetNumSides(); k++ )
		{

			// if the brush side plane is the seprating plane
			if( !( ( brushes[i]->GetSide( k )->GetPlaneNum() ^ seperatingPlane ) >> 1 ) )
			{
				continue;
			}

			plane = &brushes[i]->GetSide( k )->GetPlane();

			// all the non seperating brush sides of the other brush should be at the back or on the plane
			for( l = 0; l < brushes[j]->GetNumSides(); l++ )
			{

				w = brushes[j]->GetSide( l )->GetWinding();
				if( !w )
				{
					continue;
				}

				if( !( ( brushes[j]->GetSide( l )->GetPlaneNum() ^ seperatingPlane ) >> 1 ) )
				{
					continue;
				}

				for( m = 0; m < w->GetNumPoints(); m++ )
				{
					if( plane->Distance( ( *w )[m].ToVec3() ) > 0.1f )
					{
						return false;
					}
				}
			}
		}
	}

	// add any sides from the other brush to this brush
	for( i = 0; i < brush->GetNumSides(); i++ )
	{
		for( j = 0; j < GetNumSides(); j++ )
		{
			if( !( ( brush->GetSide( i )->GetPlaneNum() ^ GetSide( j )->GetPlaneNum() ) >> 1 ) )
			{
				break;
			}
		}
		if( j < GetNumSides() )
		{
			sides[j]->flags &= brush->GetSide( i )->GetFlags();
			//puncho - Phase 2C H3: the side kept stands for both now; each keeps its own cut source and winding
			if( aasCutSources && sides[j]->GetPlaneNum() == brush->GetSide( i )->GetPlaneNum() )
			{
				aasCutSources->MergeSides( sides[j], brush->GetSide( i ) );
			}
			continue;
		}
		sides.Append( brush->GetSide( i )->Copy() );
	}

	// remove any side from this brush that is the opposite of a side of the other brush
	for( i = 0; i < GetNumSides(); i++ )
	{
		for( j = 0; j < brush->GetNumSides(); j++ )
		{
			if( GetSide( i )->GetPlaneNum() == ( brush->GetSide( j )->GetPlaneNum() ^ 1 ) )
			{
				break;
			}
		}
		if( j < brush->GetNumSides() )
		{
			delete sides[i];
			sides.RemoveIndex( i );
			i--;
			continue;
		}
	}

	contents |= brush->contents;

	CreateWindings();
	BoundBrush();

	return true;
}

//puncho start - Phase 2C P2.2
/*
============
idBrush::MidWindingDouble

Split's mid winding in double: the 2^18 square on the split plane clipped by the sides' planes kept in double, rounded
once per coordinate; NULL when nothing is left. Returns false, setting nothing, when a clip overflows idDWinding.
============
*/
bool idBrush::MidWindingDouble( const idDPlane& plane, idWinding** mid ) const
{
	idDWinding w;

	w.BaseForPlane( plane, MAX_WORLD_SIZE );
	bool left = true;
	for( int i = 0; i < sides.Num() && left; i++ )
	{
		left = w.Clip( -sides[i]->dplane, BRUSH_EPSILON, false );
	}
	if( w.Overflowed() )
	{
		return false;
	}
	*mid = left ? w.ToWinding( vec3_origin ) : NULL;
	return true;
}
//puncho end

/*
============
idBrush::Split
============
*/
int idBrush::Split( const idPlane& plane, int planeNum, idBrush** front, idBrush** back, const idDPlane* dplane ) const	//puncho - Phase 2C P2.2: dplane
{
	int res, i, j;
	idBrushSide* side, *frontSide, *backSide;
	float dist, maxBack, maxFront, *maxBackWinding, *maxFrontWinding;
	idWinding* w, *mid;

	assert( windingsValid );

	if( front )
	{
		*front = NULL;
	}
	if( back )
	{
		*back = NULL;
	}

	res = bounds.PlaneSide( plane, -BRUSH_EPSILON );
	if( res == PLANESIDE_FRONT )
	{
		if( front )
		{
			*front = Copy();
		}
		return res;
	}
	if( res == PLANESIDE_BACK )
	{
		if( back )
		{
			*back = Copy();
		}
		return res;
	}

	maxBackWinding = ( float* ) _alloca16( sides.Num() * sizeof( float ) );
	maxFrontWinding = ( float* ) _alloca16( sides.Num() * sizeof( float ) );

	maxFront = maxBack = 0.0f;
	for( i = 0; i < sides.Num(); i++ )
	{
		side = sides[i];

		w = side->winding;

		if( !w )
		{
			continue;
		}

		maxBackWinding[i] = 10.0f;
		maxFrontWinding[i] = -10.0f;

		for( j = 0; j < w->GetNumPoints(); j++ )
		{

			dist = plane.Distance( ( *w )[j].ToVec3() );
			if( dist > maxFrontWinding[i] )
			{
				maxFrontWinding[i] = dist;
			}
			if( dist < maxBackWinding[i] )
			{
				maxBackWinding[i] = dist;
			}
		}

		if( maxFrontWinding[i] > maxFront )
		{
			maxFront = maxFrontWinding[i];
		}
		if( maxBackWinding[i] < maxBack )
		{
			maxBack = maxBackWinding[i];
		}
	}

	if( maxFront < BRUSH_EPSILON )
	{
		if( back )
		{
			*back = Copy();
		}
		return PLANESIDE_BACK;
	}

	if( maxBack > -BRUSH_EPSILON )
	{
		if( front )
		{
			*front = Copy();
		}
		return PLANESIDE_FRONT;
	}

	//puncho start - Phase 2C P2.2: the split plane in double: the caller's, or the float plane widened
	idDPlane splitPlane;
	if( dplane )
	{
		splitPlane = *dplane;
	}
	else
	{
		splitPlane.FromPlane( plane );
	}

	// the mid winding in double, unless the plane is axial and the brush all-axial (exact either way); in float as before
	// if a clip overflows
	if( !aas_brushWindingsDouble.GetBool() || ( plane.Type() < PLANETYPE_TRUEAXIAL && AllSidesAxial() ) || !MidWindingDouble( splitPlane, &mid ) )
	{
		mid = new idWinding( plane.Normal(), plane.Dist() );

		for( i = 0; i < sides.Num() && mid; i++ )
		{
			mid = mid->Clip( -sides[i]->plane, BRUSH_EPSILON, false );
		}
	}
	//puncho end

	if( mid )
	{
		if( mid->IsTiny() )
		{
			delete mid;
			mid = NULL;
		}
		else if( mid->IsHuge() )
		{
			// if the winding is huge then the brush is unbounded
			common->Warning( "%s is unbounded"	//puncho - Phase 2C H3 (F4)
							 "( %1.2f %1.2f %1.2f )-( %1.2f %1.2f %1.2f )-( %1.2f %1.2f %1.2f )", EditorName(),
							 bounds[0][0], bounds[0][1], bounds[0][2], bounds[1][0], bounds[1][1], bounds[1][2],
							 bounds[1][0] - bounds[0][0], bounds[1][1] - bounds[0][1], bounds[1][2] - bounds[0][2] );
			delete mid;
			mid = NULL;
		}
	}

	if( !mid )
	{
		if( maxFront > - maxBack )
		{
			if( front )
			{
				*front = Copy();
			}
			return PLANESIDE_FRONT;
		}
		else
		{
			if( back )
			{
				*back = Copy();
			}
			return PLANESIDE_BACK;
		}
	}

	if( !front && !back )
	{
		delete mid;
		return PLANESIDE_CROSS;
	}

	*front = new idBrush();
	( *front )->SetContents( contents );
	( *front )->SetEntityNum( entityNum );
	( *front )->SetPrimitiveNum( primitiveNum );
	*back = new idBrush();
	( *back )->SetContents( contents );
	( *back )->SetEntityNum( entityNum );
	( *back )->SetPrimitiveNum( primitiveNum );

	for( i = 0; i < sides.Num(); i++ )
	{
		side = sides[i];

		if( !side->winding )
		{
			continue;
		}

		// if completely at the front
		if( maxBackWinding[i] >= BRUSH_EPSILON )
		{
			( *front )->sides.Append( side->Copy() );
		}
		// if completely at the back
		else if( maxFrontWinding[i] <= -BRUSH_EPSILON )
		{
			( *back )->sides.Append( side->Copy() );
		}
		else
		{
			// split the side
			side->Split( plane, &frontSide, &backSide );
			if( frontSide )
			{
				( *front )->sides.Append( frontSide );
			}
			else if( maxFrontWinding[i] > -BRUSH_EPSILON )
			{
				// favor an overconstrained brush
				side = side->Copy();
				side->winding = side->winding->Clip( idPlane( plane.Normal(), ( plane.Dist() - ( BRUSH_EPSILON + 0.02f ) ) ), 0.01f, true );
				assert( side->winding );
				( *front )->sides.Append( side );
			}
			if( backSide )
			{
				( *back )->sides.Append( backSide );
			}
			else if( maxBackWinding[i] < BRUSH_EPSILON )
			{
				// favor an overconstrained brush
				side = side->Copy();
				side->winding = side->winding->Clip( idPlane( -plane.Normal(), -( plane.Dist() + ( BRUSH_EPSILON + 0.02f ) ) ), 0.01f, true );
				assert( side->winding );
				( *back )->sides.Append( side );
			}
		}
	}

	side = new idBrushSide( -plane, planeNum ^ 1 );
	side->dplane = -splitPlane;	//puncho - Phase 2C P2.2
	side->winding = mid->Reverse();
	side->flags |= SFL_SPLIT;
	( *front )->sides.Append( side );
	( *front )->windingsValid = true;
	( *front )->BoundBrush( this );

	side = new idBrushSide( plane, planeNum );
	side->dplane = splitPlane;	//puncho - Phase 2C P2.2
	side->winding = mid;
	side->flags |= SFL_SPLIT;
	( *back )->sides.Append( side );
	( *back )->windingsValid = true;
	( *back )->BoundBrush( this );

	return PLANESIDE_CROSS;
}

/*
============
idBrush::AddBevelsForAxialBox
============
*/
#define BRUSH_BEVEL_EPSILON		0.1f

//puncho start - Phase 2C H3
/*
============
BevelCutSource

  A bevel's cut source: a bevel of the primitive whose side it bevels ( from ), else of the first side that reaches its
  plane; the plane before the box expansion, in that primitive's file coordinates. -1 when nothing is recorded. A brush
  idBrushList::Merge joined from several map primitives ( members, filled at the first bevel ) keeps them with the
  record, so each floor edge on the bevel names the member standing at it ( idAASCutSources::ResolveBevel ).
============
*/
static int BevelCutSource( const idList<idBrushSide*>& sides, const idBrushSide* from, const idPlane& plane, idList<int>& members )
{
	if( !aasCutSources )
	{
		return -1;
	}
	int source = from ? from->GetCutSource() : -1;
	for( int i = 0; i < sides.Num() && source < 0; i++ )
	{
		const idWinding* w = sides[i]->GetWinding();
		if( sides[i]->GetCutSource() < 0 || !w )
		{
			continue;
		}
		for( int j = 0; j < w->GetNumPoints(); j++ )
		{
			if( plane.Distance( ( *w )[j].ToVec3() ) > -BRUSH_BEVEL_EPSILON )
			{
				source = sides[i]->GetCutSource();
				break;
			}
		}
	}
	if( source < 0 )
	{
		return -1;
	}
	const int prim = aasCutSources->sources[source].prim;
	const int record = aasCutSources->Add( AASCUT_BEVEL, prim, -1, aasCutSources->FilePlane( prim, plane ) );
	if( members.Num() == 0 )
	{
		aasCutSources->MergedMembers( sides, members );
	}
	if( members.Num() > 1 )
	{
		aasCutSources->BevelMembers( record, plane, members );
	}
	return record;
}
//puncho end

void idBrush::AddBevelsForAxialBox()
{
	int axis, dir, i, j, k, l, order;
	idBrushSide* side, *newSide;
	idPlane plane;
	idVec3 normal, vec;
	idWinding* w, *w2;
	float d, minBack;
	idList<int> cutMembers;	//puncho - Phase 2C H3: the map primitives of the brush's sides, for BevelCutSource

	assert( windingsValid );

	// add the axial planes
	order = 0;
	for( axis = 0; axis < 3; axis++ )
	{

		for( dir = -1; dir <= 1; dir += 2, order++ )
		{

			// see if the plane is already present
			for( i = 0; i < sides.Num(); i++ )
			{
				if( dir > 0 )
				{
					if( sides[i]->plane.Normal()[axis] >= 0.9999f )
					{
						break;
					}
				}
				else
				{
					if( sides[i]->plane.Normal()[axis] <= -0.9999f )
					{
						break;
					}
				}
			}

			if( i >= sides.Num() )
			{
				normal = vec3_origin;
				normal[axis] = dir;
				plane.SetNormal( normal );
				plane.SetDist( dir * bounds[( dir == 1 )][axis] );
				newSide = new idBrushSide( plane, -1 );
				newSide->SetFlag( SFL_BEVEL );
				newSide->SetCutSource( BevelCutSource( sides, NULL, plane, cutMembers ) );	//puncho - Phase 2C H3
				sides.Append( newSide );
			}
		}
	}

	// if the brush is pure axial we're done
	if( sides.Num() == 6 )
	{
		return;
	}

	// test the non-axial plane edges
	for( i = 0; i < sides.Num(); i++ )
	{
		side = sides[i];
		w = side->winding;
		if( !w )
		{
			continue;
		}

		for( j = 0; j < w->GetNumPoints(); j++ )
		{
			k = ( j + 1 ) % w->GetNumPoints();
			vec = ( *w )[j].ToVec3() - ( *w )[k].ToVec3();
			if( vec.Normalize() < 0.5f )
			{
				continue;
			}
			for( k = 0; k < 3; k++ )
			{
				if( vec[k] == 1.0f || vec[k] == -1.0f || ( vec[k] == 0.0f && vec[( k + 1 ) % 3] == 0.0f ) )
				{
					break;	// axial
				}
			}
			if( k < 3 )
			{
				continue;	// only test non-axial edges
			}

			// try the six possible slanted axials from this edge
			for( axis = 0; axis < 3; axis++ )
			{

				for( dir = -1; dir <= 1; dir += 2 )
				{

					// construct a plane
					normal = vec3_origin;
					normal[axis] = dir;
					normal = vec.Cross( normal );
					if( normal.Normalize() < 0.5f )
					{
						continue;
					}
					plane.SetNormal( normal );
					plane.FitThroughPoint( ( *w )[j].ToVec3() );

					// if all the points on all the sides are
					// behind this plane, it is a proper edge bevel
					for( k = 0; k < sides.Num(); k++ )
					{

						// if this plane has allready been used, skip it
						if( plane.Compare( sides[k]->plane, 0.001f, 0.1f ) )
						{
							break;
						}

						w2 = sides[k]->winding;
						if( !w2 )
						{
							continue;
						}
						minBack = 0.0f;
						for( l = 0; l < w2->GetNumPoints(); l++ )
						{
							d = plane.Distance( ( *w2 )[l].ToVec3() );
							if( d > BRUSH_BEVEL_EPSILON )
							{
								break;	// point at the front
							}
							if( d < minBack )
							{
								minBack = d;
							}
						}
						// if some point was at the front
						if( l < w2->GetNumPoints() )
						{
							break;
						}
						// if no points at the back then the winding is on the bevel plane
						if( minBack > -BRUSH_BEVEL_EPSILON )
						{
							break;
						}
					}

					if( k < sides.Num() )
					{
						continue;	// wasn't part of the outer hull
					}

					// add this plane
					newSide = new idBrushSide( plane, -1 );
					newSide->SetFlag( SFL_BEVEL );
					newSide->SetCutSource( BevelCutSource( sides, side, plane, cutMembers ) );	//puncho - Phase 2C H3
					sides.Append( newSide );
				}
			}
		}
	}
}

/*
============
idBrush::ExpandForAxialBox
============
*/
void idBrush::ExpandForAxialBox( const idBounds& bounds )
{
	int i, j;
	idBrushSide* side;
	idVec3 v;

	AddBevelsForAxialBox();

	for( i = 0; i < sides.Num(); i++ )
	{
		side = sides[i];

		for( j = 0; j < 3; j++ )
		{
			if( side->plane.Normal()[j] > 0.0f )
			{
				v[j] = bounds[0][j];
			}
			else
			{
				v[j] = bounds[1][j];
			}
		}

		side->dplane = side->dplane.Moved( v );	//puncho - Phase 2C P2.2: the same move in double, d + n.v
		side->plane.SetDist( side->plane.Dist() + v * -side->plane.Normal() );
	}

	if( !CreateWindings() )
	{
		common->Error( "idBrush::ExpandForAxialBox: %s imploded", EditorName() );	//puncho - Phase 2C H3 (F4)
	}

	/*
	// after expansion at least all non bevel sides should have a winding
	for ( i = 0; i < sides.Num(); i++ ) {
		side = sides[i];
		if ( !side->winding ) {
			if ( !( side->flags & SFL_BEVEL ) ) {
				int shit = 1;
			}
		}
	}
	*/
}

/*
============
idBrush::Copy
============
*/
idBrush* idBrush::Copy() const
{
	int i;
	idBrush* b;

	b = new idBrush();
	b->entityNum = entityNum;
	b->primitiveNum = primitiveNum;
	b->contents = contents;
	b->windingsValid = windingsValid;
	b->bounds = bounds;
	for( i = 0; i < sides.Num(); i++ )
	{
		b->sides.Append( sides[i]->Copy() );
	}
	return b;
}


//===============================================================
//
//	idBrushList
//
//===============================================================

/*
============
idBrushList::idBrushList
============
*/
idBrushList::idBrushList()
{
	numBrushes = numBrushSides = 0;
	head = tail = NULL;
}

/*
============
idBrushList::~idBrushList
============
*/
idBrushList::~idBrushList()
{
}

/*
============
idBrushList::GetBounds
============
*/
idBounds idBrushList::GetBounds() const
{
	idBounds bounds;
	idBrush* b;

	bounds.Clear();
	for( b = Head(); b; b = b->Next() )
	{
		bounds += b->GetBounds();
	}
	return bounds;
}

/*
============
idBrushList::AddToTail
============
*/
void idBrushList::AddToTail( idBrush* brush )
{
	brush->next = NULL;
	if( tail )
	{
		tail->next = brush;
	}
	tail = brush;
	if( !head )
	{
		head = brush;
	}
	numBrushes++;
	numBrushSides += brush->sides.Num();
}

/*
============
idBrushList::AddToTail
============
*/
void idBrushList::AddToTail( idBrushList& list )
{
	idBrush* brush, *next;

	for( brush = list.head; brush; brush = next )
	{
		next = brush->next;
		brush->next = NULL;
		if( tail )
		{
			tail->next = brush;
		}
		tail = brush;
		if( !head )
		{
			head = brush;
		}
		numBrushes++;
		numBrushSides += brush->sides.Num();
	}
	list.head = list.tail = NULL;
	list.numBrushes = 0;
}

/*
============
idBrushList::AddToFront
============
*/
void idBrushList::AddToFront( idBrush* brush )
{
	brush->next = head;
	head = brush;
	if( !tail )
	{
		tail = brush;
	}
	numBrushes++;
	numBrushSides += brush->sides.Num();
}

/*
============
idBrushList::AddToFront
============
*/
void idBrushList::AddToFront( idBrushList& list )
{
	idBrush* brush, *next;

	for( brush = list.head; brush; brush = next )
	{
		next = brush->next;
		brush->next = head;
		head = brush;
		if( !tail )
		{
			tail = brush;
		}
		numBrushes++;
		numBrushSides += brush->sides.Num();
	}
	list.head = list.tail = NULL;
	list.numBrushes = 0;
}

/*
============
idBrushList::Remove
============
*/
void idBrushList::Remove( idBrush* brush )
{
	idBrush*	b, *last;

	last = NULL;
	for( b = head; b; b = b->next )
	{
		if( b == brush )
		{
			if( last )
			{
				last->next = b->next;
			}
			else
			{
				head = b->next;
			}
			if( b == tail )
			{
				tail = last;
			}
			numBrushes--;
			numBrushSides -= brush->sides.Num();
			return;
		}
		last = b;
	}
}

/*
============
idBrushList::Delete
============
*/
void idBrushList::Delete( idBrush* brush )
{
	idBrush*	b, *last;

	last = NULL;
	for( b = head; b; b = b->next )
	{
		if( b == brush )
		{
			if( last )
			{
				last->next = b->next;
			}
			else
			{
				head = b->next;
			}
			if( b == tail )
			{
				tail = last;
			}
			numBrushes--;
			numBrushSides -= b->sides.Num();
			delete b;
			return;
		}
		last = b;
	}
}

/*
============
idBrushList::Copy
============
*/
idBrushList* idBrushList::Copy() const
{
	idBrush* brush;
	idBrushList* list;

	list = new idBrushList;

	for( brush = head; brush; brush = brush->next )
	{
		list->AddToTail( brush->Copy() );
	}
	return list;
}

/*
============
idBrushList::Free
============
*/
void idBrushList::Free()
{
	idBrush* brush, *next;

	for( brush = head; brush; brush = next )
	{
		next = brush->next;
		delete brush;
	}
	head = tail = NULL;
	numBrushes = numBrushSides = 0;
}

/*
============
idBrushList::Split
============
*/
void idBrushList::Split( const idPlane& plane, int planeNum, idBrushList& frontList, idBrushList& backList, bool useBrushSavedPlaneSide )
{
	idBrush* b, *front, *back;

	frontList.Clear();
	backList.Clear();

	if( !useBrushSavedPlaneSide )
	{
		for( b = head; b; b = b->next )
		{
			b->Split( plane, planeNum, &front, &back );
			if( front )
			{
				frontList.AddToTail( front );
			}
			if( back )
			{
				backList.AddToTail( back );
			}
		}
		return;
	}

	for( b = head; b; b = b->next )
	{
		if( b->savedPlaneSide & BRUSH_PLANESIDE_BOTH )
		{
			b->Split( plane, planeNum, &front, &back );
			if( front )
			{
				frontList.AddToTail( front );
			}
			if( back )
			{
				backList.AddToTail( back );
			}
		}
		else if( b->savedPlaneSide & BRUSH_PLANESIDE_FRONT )
		{
			frontList.AddToTail( b->Copy() );
		}
		else
		{
			backList.AddToTail( b->Copy() );
		}
	}
}

/*
============
idBrushList::Chop
============
*/
void idBrushList::Chop( bool ( *ChopAllowed )( idBrush* b1, idBrush* b2 ) )
{
	idBrush*	b1, *b2, *next;
	idBrushList sub1, sub2, keep;
	int i, j, c1, c2;
	idPlaneSet planeList;

#ifdef OUTPUT_CHOP_STATS
	common->Printf( "[Brush CSG]\n" );
	common->Printf( "%6d original brushes\n", this->Num() );
#endif

	CreatePlaneList( planeList );

	for( b1 = this->Head(); b1; b1 = this->Head() )
	{

		for( b2 = b1->next; b2; b2 = next )
		{

			next = b2->next;

			for( i = 0; i < 3; i++ )
			{
				if( b1->bounds[0][i] >= b2->bounds[1][i] )
				{
					break;
				}
				if( b1->bounds[1][i] <= b2->bounds[0][i] )
				{
					break;
				}
			}
			if( i < 3 )
			{
				continue;
			}

			for( i = 0; i < b1->GetNumSides(); i++ )
			{
				for( j = 0; j < b2->GetNumSides(); j++ )
				{
					if( b1->GetSide( i )->GetPlaneNum() == ( b2->GetSide( j )->GetPlaneNum() ^ 1 ) )
					{
						// opposite planes, so not touching
						break;
					}
				}
				if( j < b2->GetNumSides() )
				{
					break;
				}
			}
			if( i < b1->GetNumSides() )
			{
				continue;
			}

			sub1.Clear();
			sub2.Clear();

			c1 = 999999;
			c2 = 999999;

			// if b2 may chop up b1
			if( !ChopAllowed || ChopAllowed( b2,  b1 ) )
			{
				if( !b1->Subtract( b2, sub1 ) )
				{
					// didn't really intersect
					continue;
				}
				if( sub1.IsEmpty() )
				{
					// b1 is swallowed by b2
					this->Delete( b1 );
					break;
				}
				c1 = sub1.Num();
			}

			// if b1 may chop up b2
			if( !ChopAllowed || ChopAllowed( b1,  b2 ) )
			{
				if( !b2->Subtract( b1, sub2 ) )
				{
					// didn't really intersect
					continue;
				}
				if( sub2.IsEmpty() )
				{
					// b2 is swallowed by b1
					sub1.Free();
					this->Delete( b2 );
					continue;
				}
				c2 = sub2.Num();
			}

			if( sub1.IsEmpty() && sub2.IsEmpty() )
			{
				continue;
			}

			// don't allow too much fragmentation
			if( c1 > 2 && c2 > 2 )
			{
				sub1.Free();
				sub2.Free();
				continue;
			}

			if( c1 < c2 )
			{
				sub2.Free();
				this->AddToTail( sub1 );
				this->Delete( b1 );
				break;
			}
			else
			{
				sub1.Free();
				this->AddToTail( sub2 );
				this->Delete( b2 );
				continue;
			}
		}

		if( !b2 )
		{
			// b1 is no longer intersecting anything, so keep it
			this->Remove( b1 );
			keep.AddToTail( b1 );
#ifdef OUTPUT_CHOP_STATS
			DisplayRealTimeString( "\r%6d", keep.numBrushes );
#endif
		}
	}

	*this = keep;

#ifdef OUTPUT_CHOP_STATS
	common->Printf( "\r%6d output brushes\n", Num() );
#endif
}


/*
============
idBrushList::Merge
============
*/
void idBrushList::Merge( bool ( *MergeAllowed )( idBrush* b1, idBrush* b2 ) )
{
	idPlaneSet planeList;
	idBrush* b1, *b2, *nextb2;
	int numMerges;

	common->Printf( "[Brush Merge]\n" );
	common->Printf( "%6d original brushes\n", Num() );

	CreatePlaneList( planeList );

	numMerges = 0;
	for( b1 = Head(); b1; b1 = b1->next )
	{

		for( b2 = Head(); b2; b2 = nextb2 )
		{
			nextb2 = b2->Next();

			if( b2 == b1 )
			{
				continue;
			}

			if( MergeAllowed && !MergeAllowed( b1, b2 ) )
			{
				continue;
			}

			if( b1->TryMerge( b2, planeList ) )
			{
				Delete( b2 );
				DisplayRealTimeString( "\r%6d", ++numMerges );
				nextb2 = Head();
			}
		}
	}

	common->Printf( "\r%6d brushes merged\n", numMerges );
}

/*
============
idBrushList::SetFlagOnFacingBrushSides
============
*/
void idBrushList::SetFlagOnFacingBrushSides( const idPlane& plane, int flag )
{
	int i;
	idBrush* b;
	const idWinding* w;

	for( b = head; b; b = b->next )
	{
		if( idMath::Fabs( b->GetBounds().PlaneDistance( plane ) ) > 0.1f )
		{
			continue;
		}
		for( i = 0; i < b->GetNumSides(); i++ )
		{
			w = b->GetSide( i )->GetWinding();
			if( !w )
			{
				if( b->GetSide( i )->GetPlane().Compare( plane, BRUSH_PLANE_NORMAL_EPSILON, BRUSH_PLANE_DIST_EPSILON ) )
				{
					b->GetSide( i )->SetFlag( flag );
				}
				continue;
			}
			if( w->PlaneSide( plane ) == SIDE_ON )
			{
				b->GetSide( i )->SetFlag( flag );
			}
		}
	}
}

/*
============
idBrushList::CreatePlaneList
============
*/
void idBrushList::CreatePlaneList( idPlaneSet& planeList ) const
{
	int i;
	idBrush* b;
	idBrushSide* side;

	planeList.Resize( 512, 128 );
	for( b = Head(); b; b = b->Next() )
	{
		for( i = 0; i < b->GetNumSides(); i++ )
		{
			side = b->GetSide( i );
			side->SetPlaneNum( planeList.FindPlane( side->GetPlane(), BRUSH_PLANE_NORMAL_EPSILON, BRUSH_PLANE_DIST_EPSILON ) );
		}
	}
}

/*
============
idBrushList::CreatePlaneList
============
*/
void idBrushList::WriteBrushMap( const idStr& fileName, const idStr& ext ) const
{
	idBrushMap* map;

	map = new idBrushMap( fileName, ext );
	map->WriteBrushList( *this );
	delete map;
}


//===============================================================
//
//	idBrushMap
//
//===============================================================

/*
============
idBrushMap::idBrushMap
============
*/
idBrushMap::idBrushMap( const idStr& fileName, const idStr& ext )
{
	idStr qpath;

	qpath = fileName;
	qpath.StripFileExtension();
	qpath += ext;
	qpath.SetFileExtension( "map" );

	common->Printf( "writing %s...\n", qpath.c_str() );

	fp = fileSystem->OpenFileWrite( qpath, "fs_devpath" );
	if( !fp )
	{
		common->Error( "Couldn't open %s\n", qpath.c_str() );
		return;
	}

	texture = "textures/washroom/btile01";

	fp->WriteFloatString( "Version %1.2f\n", ( float ) CURRENT_MAP_VERSION );
	fp->WriteFloatString( "{\n" );
	fp->WriteFloatString( "\"classname\" \"worldspawn\"\n" );

	brushCount = 0;
}

/*
============
idBrushMap::~idBrushMap
============
*/
idBrushMap::~idBrushMap()
{
	if( !fp )
	{
		return;
	}
	fp->WriteFloatString( "}\n" );
	fileSystem->CloseFile( fp );
}

/*
============
idBrushMap::WriteBrush
============
*/
void idBrushMap::WriteBrush( const idBrush* brush )
{
	int i;
	idBrushSide* side;

	if( !fp )
	{
		return;
	}

	fp->WriteFloatString( "// primitive %d\n{\nbrushDef3\n{\n", brushCount++ );

	for( i = 0; i < brush->GetNumSides(); i++ )
	{
		side = brush->GetSide( i );
		fp->WriteFloatString( " ( %f %f %f %f ) ", side->GetPlane()[0], side->GetPlane()[1], side->GetPlane()[2], -side->GetPlane().Dist() );
		fp->WriteFloatString( "( ( 0.031250 0 0 ) ( 0 0.031250 0 ) ) %s 0 0 0\n", texture.c_str() );

	}
	fp->WriteFloatString( "}\n}\n" );
}

/*
============
idBrushMap::WriteBrushList
============
*/
void idBrushMap::WriteBrushList( const idBrushList& brushList )
{
	idBrush* b;

	if( !fp )
	{
		return;
	}

	for( b = brushList.Head(); b; b = b->Next() )
	{
		WriteBrush( b );
	}
}

//puncho start - Phase 2C H3: the cut sources ( Brush.h )
/*
============
idBrush::EditorName

  The brush in a message as the mapper finds it in sinkbroom: "brush M on entity N" in the editor's numbering ( the
  "// entity N" / "// brush M" comments of the exported map: entities in file order, brushes and patches counted together
  in their entity ). A brush the terrain fold made names its func_terrain.
============
*/
const char* idBrush::EditorName() const
{
	if( entityNum >= 0 && primitiveNum >= 0 )
	{
		return va( "brush %d on entity %d", primitiveNum, entityNum );
	}
	if( entityNum >= 0 )
	{
		return va( "a brush the terrain fold made from entity %d", entityNum );
	}
	return "a brush the map file does not hold";
}

idAASCutSources* aasCutSources = NULL;

/*
============
idAASCutSources::idAASCutSources
============
*/
idAASCutSources::idAASCutSources()
{
	lastXform = -1;
	gravitySource = -1;
	numBrushSplits = numSharedSplits = numGridGroups = numResolved = numResolvedOther = 0;
	numMerged = numResolvedMerged = numResolvedMergedOther = 0;
	numBevelGroups = numResolvedBevel = numResolvedBevelOther = numLedgeFloor = 0;
	xforms.SetGranularity( 64 );
	prims.SetGranularity( 4096 );
	sources.SetGranularity( 16384 );
	groups.SetGranularity( 1024 );
	candidates.SetGranularity( 4096 );
	mergeParts.SetGranularity( 4096 );
	mergeFirst.SetGranularity( 16384 );
	bevels.SetGranularity( 1024 );
	bevelMembers.SetGranularity( 4096 );
	bevelRecords.SetGranularity( 4096 );
	bevelOf.SetGranularity( 16384 );
}

/*
============
idAASCutSources::~idAASCutSources
============
*/
idAASCutSources::~idAASCutSources()
{
	for( int i = 0; i < candidates.Num(); i++ )
	{
		delete candidates[i].winding;
	}
	for( int i = 0; i < mergeParts.Num(); i++ )
	{
		delete mergeParts[i].winding;
	}
}

/*
============
idAASCutSources::AddXform
============
*/
int idAASCutSources::AddXform( const idVec3& parseOrigin, const idVec3& origin, const idMat3& axis )
{
	if( lastXform >= 0 )
	{
		const aasCutXform_t& x = xforms[lastXform];
		if( x.parseOrigin == parseOrigin && x.origin == origin && x.axis == axis )
		{
			return lastXform;
		}
	}
	aasCutXform_t x;
	x.parseOrigin = parseOrigin;
	x.origin = origin;
	x.axis = axis;
	x.rotated = axis.IsRotated();
	lastXform = xforms.Append( x );
	return lastXform;
}

/*
============
idAASCutSources::AddPrim
============
*/
int idAASCutSources::AddPrim( int type, int entity, int brush, int sides, const idBounds& fileBounds, const idVec3& fileCentroid, int xform )
{
	aasCutPrim_t p;
	p.type = type;
	p.entity = entity;
	p.brush = brush;
	p.sides = sides;
	p.bounds = fileBounds;
	p.centroid = fileCentroid;
	p.xform = xform;
	p.firstSource = sources.Num();
	return prims.Append( p );
}

/*
============
idAASCutSources::Add
============
*/
int idAASCutSources::Add( int kind, int prim, int side, const idPlane& plane, int flags )
{
	aasCutSource_t s;
	s.kind = kind;
	s.flags = flags;
	s.prim = prim;
	s.side = side;
	s.plane = plane;
	return sources.Append( s );
}

/*
============
idAASCutSources::Gravity
============
*/
int idAASCutSources::Gravity( int floor )
{
	if( floor < 0 || sources[floor].prim < 0 )
	{
		if( gravitySource < 0 )
		{
			idPlane none;
			none.Zero();
			gravitySource = Add( AASCUT_GRAVITY, -1, -1, none );
		}
		return gravitySource;
	}
	gravityOf.AssureSize( sources.Num(), -1 );
	if( gravityOf[floor] < 0 )
	{
		const aasCutSource_t f = sources[floor];
		gravityOf[floor] = Add( AASCUT_GRAVITY, f.prim, f.kind == AASCUT_BEVEL ? -1 : f.side, f.plane );
	}
	return gravityOf[floor];
}

/*
============
idAASCutSources::Pick
============
*/
int idAASCutSources::Pick( int value, const idVec3& point, const idVec3& towardArea, const idBounds& box, bool open )
{
	int flags;
	return ResolveBevel( ResolveMerged( Resolve( value, point, towardArea, open, flags, false ), point, box, false ), point, box, false );
}

/*
============
idAASCutSources::FilePlane

  undoes the compile's placement ( idBrush::Transform: turned by axis, moved by origin ) and puts back the origin the
  parser took off
============
*/
idPlane idAASCutSources::FilePlane( int prim, const idPlane& worldPlane ) const
{
	if( prim < 0 || prims[prim].xform < 0 )
	{
		return worldPlane;
	}
	const aasCutXform_t& x = xforms[prims[prim].xform];
	idPlane p = worldPlane;
	p.TranslateSelf( -x.origin );
	if( x.rotated )
	{
		p.RotateSelf( vec3_origin, x.axis.Transpose() );
	}
	p.TranslateSelf( x.parseOrigin );
	return p;
}

/*
============
idAASCutSources::FromCandidates

  candidates from first on are the sides on a split's plane, own sides before bevels: none or one primitive's gives no
  group ( the split's own source, or that primitive's own side when the split took a bevel ), several primitives' a
  group with their windings, its face in open space taking the split's own side ( an own side over a bevel );
  alwaysGroup ( a grid or midsplit cut ): a group whenever a side lies on the plane
============
*/
int idAASCutSources::FromCandidates( int first, int open, bool alwaysGroup )
{
	int num = candidates.Num() - first;
	bool several = false;
	for( int i = first + 1; i < candidates.Num() && !several; i++ )
	{
		several = sources[candidates[i].source].prim != sources[candidates[first].source].prim;
	}
	if( num == 0 || ( !several && !alwaysGroup ) )
	{
		// one primitive: the split's own source, or that primitive's side for a bevel the split took
		const int one = ( num > 0 && ( open < 0 || sources[open].kind == AASCUT_BEVEL ) ) ? candidates[first].source : open;
		candidates.SetNum( first );
		return one;
	}
	aasCutGroup_t g;
	g.first = first;
	g.num = num;
	g.open = ( open < 0 || ( sources[open].kind == AASCUT_BEVEL && sources[candidates[first].source].kind != AASCUT_BEVEL ) ) ? candidates[first].source : open;
	g.flags = several ? AASCUT_FLAG_SHARED : 0;
	for( int i = first; i < candidates.Num(); i++ )
	{
		candidates[i].winding = candidates[i].winding->Copy();
	}
	return AASCUT_GROUP( groups.Append( g ) );
}

/*
============
idAASCutSources::BrushSplit

  The sides of the node's brushes on the split's plane, either way round ( a split side, one made by cutting a brush,
  never counts ), the map's own sides before the bevels: one primitive's give its source ( its own side over a bevel ),
  several primitives' a group, and each face on the plane later takes the side or bevel it stands against ( Resolve ).
  This only reads the brushes: the BSP is the same with or without it.
============
*/
int idAASCutSources::BrushSplit( const idBrushList& brushes, int planeNum, const idBrushSide* chosen )
{
	numBrushSplits++;
	const int first = candidates.Num();
	for( int pass = 0; pass < 2; pass++ )	// the map's own sides first, then the bevels
	{
		for( idBrush* b = brushes.Head(); b; b = b->Next() )
		{
			for( int i = 0; i < b->GetNumSides(); i++ )
			{
				idBrushSide* side = b->GetSide( i );
				if( ( side->GetFlags() & SFL_SPLIT ) || side->GetCutSource() < 0 || !side->GetWinding() || ( ( side->GetPlaneNum() ^ planeNum ) >> 1 ) )
				{
					continue;
				}
				if( ( ( side->GetFlags() & SFL_BEVEL ) != 0 ) != ( pass == 1 ) )
				{
					continue;
				}
				aasCutCandidate_t c;
				c.source = side->GetCutSource();
				c.plane = side->GetPlane();
				c.winding = const_cast<idWinding*>( side->GetWinding() );	// copied only for a group
				side->GetWinding()->GetBounds( c.bounds );
				candidates.Append( c );
			}
		}
	}
	const int source = FromCandidates( first, chosen ? chosen->GetCutSource() : -1, false );
	if( source < -1 )
	{
		numSharedSplits++;
	}
	return source;
}

/*
============
idAASCutSources::GridSplit

  A grid or midsplit cut: the sides of the node's brushes on its plane ( compared as CreatePlaneList compares, the
  plane numbers are made later ) let a wall on it name its brush; a face in open space keeps the cut's own source.
============
*/
int idAASCutSources::GridSplit( const idBrushList& brushes, const idPlane& plane, int source )
{
	const int first = candidates.Num();
	for( int pass = 0; pass < 2; pass++ )	// the map's own sides first, then the bevels
	{
		for( idBrush* b = brushes.Head(); b; b = b->Next() )
		{
			if( idMath::Fabs( b->GetBounds().PlaneDistance( plane ) ) > 0.1f )
			{
				continue;	// no side of the brush can lie on the plane
			}
			for( int i = 0; i < b->GetNumSides(); i++ )
			{
				idBrushSide* side = b->GetSide( i );
				if( ( side->GetFlags() & SFL_SPLIT ) || side->GetCutSource() < 0 || !side->GetWinding() ||
						( ( ( side->GetFlags() & SFL_BEVEL ) != 0 ) != ( pass == 1 ) ) )
				{
					continue;
				}
				if( !side->GetPlane().Compare( plane, 0.00001f, 0.01f ) && !side->GetPlane().Compare( -plane, 0.00001f, 0.01f ) )
				{
					continue;
				}
				aasCutCandidate_t c;
				c.source = side->GetCutSource();
				c.plane = side->GetPlane();
				c.winding = const_cast<idWinding*>( side->GetWinding() );
				side->GetWinding()->GetBounds( c.bounds );
				candidates.Append( c );
			}
		}
	}
	if( candidates.Num() == first )
	{
		return source;
	}
	numGridGroups++;
	return FromCandidates( first, source, true );
}

/*
============
CutWindingDistance

  how far the point is from the winding ( on its plane: 0 inside )
============
*/
static float CutWindingDistance( const idWinding& w, const idPlane& plane, const idVec3& p )
{
	const idVec3& n = plane.Normal();
	const idVec3 q = p - plane.Distance( p ) * n;
	int left = 0, right = 0;
	float best = 1e30f;
	for( int i = 0; i < w.GetNumPoints(); i++ )
	{
		const idVec3 a = w[i].ToVec3();
		const idVec3 b = w[( i + 1 ) % w.GetNumPoints()].ToVec3();
		const idVec3 ab = b - a;
		// inside, q is on one side of every edge ( either way round, whichever way the winding runs )
		const float turn = ab.Cross( q - a ) * n;
		left += turn > 0.01f ? 1 : 0;
		right += turn < -0.01f ? 1 : 0;
		const float len2 = ab.LengthSqr();
		float t = len2 > 0.0f ? ( ( p - a ) * ab ) / len2 : 0.0f;
		t = idMath::ClampFloat( 0.0f, 1.0f, t );
		const float d = ( p - ( a + t * ab ) ).Length();
		if( d < best )
		{
			best = d;
		}
	}
	return ( left == 0 || right == 0 ) ? idMath::Fabs( plane.Distance( p ) ) : best;
}

/*
============
idAASCutSources::WindingDistance
============
*/
float idAASCutSources::WindingDistance( const idWinding& w, const idPlane& plane, const idVec3& p )
{
	return CutWindingDistance( w, plane, p );
}

/*
============
idAASCutSources::Resolve

  A face in open space takes the cut's own source; a wall the side of the group it stands against: of the sides facing
  the area ( a side of a brush across the plane faces away ), the one nearest the point, inside its winding at 0.
============
*/
int idAASCutSources::Resolve( int value, const idVec3& point, const idVec3& towardArea, bool open, int& flags, bool count )
{
	flags = open ? AASCUT_FLAG_OPEN : 0;
	if( value >= -1 )
	{
		return value;
	}
	const aasCutGroup_t& g = groups[AASCUT_GROUP( value )];
	flags |= g.flags;
	numResolved += count ? 1 : 0;
	if( open )
	{
		return g.open;
	}
	int best = -1;
	float bestDist = 1e30f;
	for( int facing = 1; facing >= 0 && best < 0; facing-- )
	{
		for( int i = g.first; i < g.first + g.num; i++ )
		{
			const aasCutCandidate_t& c = candidates[i];
			if( facing && c.plane.Normal() * towardArea <= 0.0f )
			{
				continue;
			}
			// the bounds' distance is no more than the winding's: a winding farther off cannot win
			if( best >= 0 && c.bounds.Expand( bestDist ).ContainsPoint( point ) == false )
			{
				continue;
			}
			const float d = CutWindingDistance( *c.winding, c.plane, point );
			if( d < bestDist )
			{
				bestDist = d;
				best = c.source;
			}
		}
	}
	if( best < 0 )
	{
		best = g.open;
	}
	if( best != g.open && count )
	{
		numResolvedOther++;
	}
	return best;
}

/*
============
idAASCutSources::MergeSides

  idBrush::TryMerge keeps one side for two coplanar ones of the brushes it joins: the kept side's source then stands
  for a list of parts, each map side with its winding as the merge found it ( before the box expansion ), so a face
  on the joined side can still name the map side it stands against ( ResolveMerged ). A list joined in again moves
  over whole.
============
*/
void idAASCutSources::MergeSides( const idBrushSide* kept, const idBrushSide* other )
{
	const int ks = kept->GetCutSource();
	const int os = other->GetCutSource();
	if( ks < 0 || os < 0 || ks == os || !kept->GetWinding() || !other->GetWinding() )
	{
		return;
	}
	mergeFirst.AssureSize( sources.Num(), -1 );
	numMerged++;
	if( mergeFirst[ks] < 0 )
	{
		aasCutMergePart_t p;
		p.source = ks;
		p.plane = kept->GetPlane();
		p.winding = kept->GetWinding()->Copy();
		p.next = -1;
		mergeFirst[ks] = mergeParts.Append( p );
	}
	int last = mergeFirst[ks];
	while( mergeParts[last].next >= 0 )
	{
		last = mergeParts[last].next;
	}
	if( mergeFirst[os] >= 0 )
	{
		mergeParts[last].next = mergeFirst[os];	// the other side took in others before: its parts move over
		mergeFirst[os] = -1;
		return;
	}
	aasCutMergePart_t p;
	p.source = os;
	p.plane = other->GetPlane();
	p.winding = other->GetWinding()->Copy();
	p.next = -1;
	mergeParts[last].next = mergeParts.Append( p );
}

/*
============
idAASCutSources::ResolveMerged

  the part of a merged side whose winding holds the point, taken back from the expanded plane by the expansion's move
  ( ExpandForAxialBox moves a plane by v: v[j] = box[0][j] where the normal is above 0, else box[1][j] ); the nearest
  part when none holds it
============
*/
int idAASCutSources::ResolveMerged( int source, const idVec3& point, const idBounds& box, bool count )
{
	if( source < 0 || source >= mergeFirst.Num() || mergeFirst[source] < 0 )
	{
		return source;
	}
	numResolvedMerged += count ? 1 : 0;
	int best = source;
	float bestDist = 1e30f;
	for( int i = mergeFirst[source]; i >= 0; i = mergeParts[i].next )
	{
		const aasCutMergePart_t& p = mergeParts[i];
		idVec3 v;
		for( int j = 0; j < 3; j++ )
		{
			v[j] = p.plane.Normal()[j] > 0.0f ? box[0][j] : box[1][j];
		}
		const float d = CutWindingDistance( *p.winding, p.plane, point + v );
		if( d < bestDist )
		{
			bestDist = d;
			best = p.source;
		}
	}
	if( best != source && count )
	{
		numResolvedMergedOther++;
	}
	return best;
}

/*
============
idAASCutSources::MergedMembers
============
*/
void idAASCutSources::MergedMembers( const idList<idBrushSide*>& sides, idList<int>& members ) const
{
	members.Clear();
	for( int i = 0; i < sides.Num(); i++ )
	{
		const int s = sides[i]->GetCutSource();
		if( s < 0 || ( sides[i]->GetFlags() & SFL_BEVEL ) )
		{
			continue;
		}
		if( sources[s].prim >= 0 )
		{
			members.AddUnique( sources[s].prim );
		}
		for( int m = ( s < mergeFirst.Num() ) ? mergeFirst[s] : -1; m >= 0; m = mergeParts[m].next )
		{
			if( sources[mergeParts[m].source].prim >= 0 )
			{
				members.AddUnique( sources[mergeParts[m].source].prim );
			}
		}
	}
}

/*
============
idAASCutSources::BevelMembers
============
*/
void idAASCutSources::BevelMembers( int record, const idPlane& worldPlane, const idList<int>& members )
{
	aasCutBevel_t b;
	b.plane = worldPlane;
	b.first = bevelMembers.Num();
	b.num = members.Num();
	for( int i = 0; i < members.Num(); i++ )
	{
		bevelMembers.Append( members[i] );
		bevelRecords.Append( members[i] == sources[record].prim ? record : -1 );
	}
	bevelOf.AssureSize( sources.Num(), -1 );
	bevelOf[record] = bevels.Append( b );
	numBevelGroups++;
}

/*
============
idAASCutSources::PrimDistance

  the primitive's side planes back in world coordinates ( FilePlane undone ) and moved out by the box as
  idBrush::ExpandForAxialBox moves them: the point's largest distance in front of them
============
*/
float idAASCutSources::PrimDistance( int prim, const idVec3& point, const idBounds& box ) const
{
	const aasCutPrim_t& p = prims[prim];
	float worst = 0.0f;
	bool any = false;
	for( int i = 0; i < p.sides && p.firstSource + i < sources.Num(); i++ )
	{
		const aasCutSource_t& s = sources[p.firstSource + i];
		if( s.prim != prim || s.side != i )
		{
			break;
		}
		idPlane w = s.plane;
		if( p.xform >= 0 )
		{
			const aasCutXform_t& x = xforms[p.xform];
			w.TranslateSelf( -x.parseOrigin );
			if( x.rotated )
			{
				w.RotateSelf( vec3_origin, x.axis );
			}
			w.TranslateSelf( x.origin );
		}
		float d = w.Distance( point );
		for( int j = 0; j < 3; j++ )
		{
			d += w.Normal()[j] * ( w.Normal()[j] > 0.0f ? box[0][j] : box[1][j] );
		}
		if( !any || d > worst )
		{
			worst = d;
			any = true;
		}
	}
	return any ? Max( worst, 0.0f ) : 1e29f;
}

/*
============
idAASCutSources::ResolveBevel

  a bevel side of a joined brush spans every member: the edge names the bevel of the member whose expanded side planes
  hold the point, the bevel's own member on a tie ( 0.01 u ); that member's record made the first time
============
*/
int idAASCutSources::ResolveBevel( int source, const idVec3& point, const idBounds& box, bool count )
{
	if( source < 0 || source >= bevelOf.Num() || bevelOf[source] < 0 )
	{
		return source;
	}
	const aasCutBevel_t b = bevels[bevelOf[source]];
	const int own = sources[source].prim;
	numResolvedBevel += count ? 1 : 0;
	int best = -1;
	float bestDist = 1e30f;
	for( int i = b.first; i < b.first + b.num; i++ )
	{
		const float d = PrimDistance( bevelMembers[i], point, box );
		if( d < bestDist - 0.01f || ( bevelMembers[i] == own && d < bestDist + 0.01f ) )
		{
			bestDist = d;
			best = i;
		}
	}
	if( best < 0 || bevelMembers[best] == own )
	{
		return source;
	}
	if( bevelRecords[best] < 0 )
	{
		const int prim = bevelMembers[best];
		const int record = Add( AASCUT_BEVEL, prim, -1, FilePlane( prim, b.plane ) );
		bevelRecords[best] = record;
	}
	numResolvedBevelOther += count ? 1 : 0;
	return bevelRecords[best];
}
//puncho end
