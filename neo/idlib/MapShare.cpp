/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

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

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include <cctype>
#include <cmath>
#include <cstdlib>

/*
================
MapShare_ParseDoubles

Strict whitespace-delimited parser for `count` finite doubles.
Rejects NULL, empty strings, NaN/Inf, partial tokens (e.g. "1.5x"),
fewer than `count` tokens, or trailing non-whitespace tokens.
================
*/
bool MapShare_ParseDoubles( const char* str, double* out, int count )
{
	if( str == NULL || out == NULL || count <= 0 )
	{
		return false;
	}

	const char* p = str;
	for( int i = 0; i < count; i++ )
	{
		while( *p != '\0' && std::isspace( static_cast<unsigned char>( *p ) ) )
		{
			p++;
		}
		if( *p == '\0' )
		{
			return false;
		}

		char* end = NULL;
		const double val = std::strtod( p, &end );
		if( end == p )
		{
			return false;
		}
		if( *end != '\0' && !std::isspace( static_cast<unsigned char>( *end ) ) )
		{
			return false;
		}
		if( !std::isfinite( val ) )
		{
			return false;
		}

		out[i] = val;
		p = end;
	}

	while( *p != '\0' && std::isspace( static_cast<unsigned char>( *p ) ) )
	{
		p++;
	}
	return ( *p == '\0' );
}

/*
================
MapShare_CheckRigid

Validates that `rotation` (row-major 3x3 where row j = image of chunk axis j)
is a proper rigid rotation:
  - all 9 elements finite
  - | (M^T M - I)_{a,b} | < MAP_SHARE_RIGID_EPS for all a,b in {0,1,2}
  - det(M) > 0
Never re-orthonormalizes: callers use the parsed doubles verbatim.
================
*/
bool MapShare_CheckRigid( const double rotation[9], double* outMaxErr, double* outDet )
{
	if( outMaxErr != NULL )
	{
		*outMaxErr = 0.0;
	}
	if( outDet != NULL )
	{
		*outDet = 0.0;
	}
	if( rotation == NULL )
	{
		return false;
	}

	for( int k = 0; k < 9; k++ )
	{
		if( !std::isfinite( rotation[k] ) )
		{
			if( outMaxErr != NULL )
			{
				*outMaxErr = HUGE_VAL;
			}
			return false;
		}
	}

	double maxErr = 0.0;
	for( int a = 0; a < 3; a++ )
	{
		for( int b = 0; b < 3; b++ )
		{
			const double p0 = rotation[3 * a + 0] * rotation[3 * b + 0];
			const double p1 = rotation[3 * a + 1] * rotation[3 * b + 1];
			const double p2 = rotation[3 * a + 2] * rotation[3 * b + 2];
			const double dot = ( p0 + p1 ) + p2;
			const double target = ( a == b ) ? 1.0 : 0.0;
			const double err = std::fabs( dot - target );
			if( !std::isfinite( err ) )
			{
				if( outMaxErr != NULL )
				{
					*outMaxErr = HUGE_VAL;
				}
				return false;
			}
			if( err > maxErr )
			{
				maxErr = err;
			}
		}
	}

	const double cx = rotation[4] * rotation[8] - rotation[5] * rotation[7];
	const double cy = rotation[5] * rotation[6] - rotation[3] * rotation[8];
	const double cz = rotation[3] * rotation[7] - rotation[4] * rotation[6];
	const double det = ( rotation[0] * cx + rotation[1] * cy ) + rotation[2] * cz;

	if( outMaxErr != NULL )
	{
		*outMaxErr = maxErr;
	}
	if( outDet != NULL )
	{
		*outDet = det;
	}

	return std::isfinite( maxErr ) && std::isfinite( det )
		   && maxErr < MAP_SHARE_RIGID_EPS && det > 0.0;
}

/*
================
MapShare_TransformPoint

Deterministic IEEE-754 double point transform matching idMat3::operator*(idVec3):
  q_i = ((R[0 + i] * p_0 + R[3 + i] * p_1) + R[6 + i] * p_2) + t_i
Compiled with -ffp-contract=off (GCC/Clang) / /fp:precise (MSVC).
Safe when q aliases p.
================
*/
void MapShare_TransformPoint( const double rotation[9], const double origin[3], const double p[3], double q[3] )
{
	const double px = p[0];
	const double py = p[1];
	const double pz = p[2];

	for( int i = 0; i < 3; i++ )
	{
		const double r0 = rotation[0 + i] * px;
		const double r1 = rotation[3 + i] * py;
		const double r2 = rotation[6 + i] * pz;
		q[i] = ( ( r0 + r1 ) + r2 ) + origin[i];
	}
}

/*
================
MapShare_TransformVector

Deterministic IEEE-754 double vector transform matching idMat3::operator*(idVec3):
  out_i = (R[0 + i] * v_0 + R[3 + i] * v_1) + R[6 + i] * v_2
Safe when out aliases v.
================
*/
void MapShare_TransformVector( const double rotation[9], const double v[3], double out[3] )
{
	const double vx = v[0];
	const double vy = v[1];
	const double vz = v[2];

	for( int i = 0; i < 3; i++ )
	{
		const double r0 = rotation[0 + i] * vx;
		const double r1 = rotation[3 + i] * vy;
		const double r2 = rotation[6 + i] * vz;
		out[i] = ( r0 + r1 ) + r2;
	}
}

/*
================
MapShare_ExpandBrush

Expands one Valve 220 brush from chunk-local space into world space using the
exact WP-SL2 double recipe:
  1. q_i  = ((R[0+i]*p_0 + R[3+i]*p_1) + R[6+i]*p_2) + t_i
  2. a'_i = (R[0+i]*a_0 + R[3+i]*a_1) + R[6+i]*a_2
     w'   = w - (a' . t) / s;  scale s unchanged.
  3. SetValve220( float(q), q, vec3_origin, material, valve', scale )
================
*/
bool MapShare_ExpandBrush( const idMapBrush& src, const idMapSharePlace& rec, idMapBrush& out, int recIndex, int chunkPrimIndex )
{
	const int numSides = src.GetNumSides();
	if( numSides <= 0 )
	{
		return false;
	}

	for( int s = 0; s < numSides; s++ )
	{
		if( src.GetSide( s )->GetProjectionType() != idMapBrushSide::PROJECTION_VALVE220 )
		{
			return false;
		}
	}

	out.epairs = src.epairs;
	out.SetFileNumbers( rec.fileNumber, chunkPrimIndex );
	out.SetShareProvenance( recIndex, chunkPrimIndex );

	for( int s = 0; s < numSides; s++ )
	{
		const idMapBrushSide* srcSide = src.GetSide( s );

		double p[3][3];
		srcSide->GetPlanePoints( p, true );

		double q[3][3];
		idVec3 qFloat[3];
		for( int k = 0; k < 3; k++ )
		{
			MapShare_TransformPoint( rec.rotation, rec.origin, p[k], q[k] );
			qFloat[k].x = static_cast<float>( q[k][0] );
			qFloat[k].y = static_cast<float>( q[k][1] );
			qFloat[k].z = static_cast<float>( q[k][2] );
		}

		float valve[2][4];
		float scale[2];
		scale[0] = srcSide->texScale[0];
		scale[1] = srcSide->texScale[1];

		for( int axis = 0; axis < 2; axis++ )
		{
			const double a[3] =
			{
				static_cast<double>( srcSide->texValve[axis][0] ),
				static_cast<double>( srcSide->texValve[axis][1] ),
				static_cast<double>( srcSide->texValve[axis][2] )
			};
			double aPrime[3];
			MapShare_TransformVector( rec.rotation, a, aPrime );

			valve[axis][0] = static_cast<float>( aPrime[0] );
			valve[axis][1] = static_cast<float>( aPrime[1] );
			valve[axis][2] = static_cast<float>( aPrime[2] );

			const double w = static_cast<double>( srcSide->texValve[axis][3] );
			const double sc = static_cast<double>( scale[axis] );
			if( sc != 0.0 )
			{
				const double d0 = aPrime[0] * rec.origin[0];
				const double d1 = aPrime[1] * rec.origin[1];
				const double d2 = aPrime[2] * rec.origin[2];
				const double dot = ( d0 + d1 ) + d2;
				valve[axis][3] = static_cast<float>( w - dot / sc );
			}
			else
			{
				valve[axis][3] = static_cast<float>( w );
			}
		}

		idMapBrushSide* outSide = new( TAG_IDLIB ) idMapBrushSide();
		outSide->SetValve220( qFloat, q, vec3_origin, srcSide->GetMaterial(), valve, scale );
		out.AddSide( outSide );
	}

	return true;
}
