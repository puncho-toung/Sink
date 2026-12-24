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

#ifndef __MAPSHARE_H__
#define __MAPSHARE_H__

static constexpr int    MAP_SHARE_VERSION   = 1;
static constexpr double MAP_SHARE_RIGID_EPS = 1e-4;

class idMapEntity;
class idMapBrush;

struct idMapShareChunk
{
	idStr			name;
	int				fileNumber;		// original entity block index in .map
	idMapEntity*	entity;			// owns parsed chunk entity & its brushes (deleted in ~idMapFile)
	unsigned int	geometryCRC;

	idMapShareChunk() : fileNumber( -1 ), entity( NULL ), geometryCRC( 0 ) {}
};

struct idMapSharePlace
{
	int				chunkIndex;		// index into idMapFile::shareChunks (-1 if invalid)
	int				fileNumber;		// original entity block index in .map
	double			origin[3];		// parsed via %lf
	double			rotation[9];	// row-major 3x3 parsed via %lf (row j = image of chunk axis j)
	unsigned int	flags;			// bit 0: invalid/error

	idMapSharePlace() : chunkIndex( -1 ), fileNumber( -1 ), flags( 0 )
	{
		origin[0] = origin[1] = origin[2] = 0.0;
		rotation[0] = 1.0; rotation[1] = 0.0; rotation[2] = 0.0;
		rotation[3] = 0.0; rotation[4] = 1.0; rotation[5] = 0.0;
		rotation[6] = 0.0; rotation[7] = 0.0; rotation[8] = 1.0;
	}
};

// Parse `count` doubles strictly from whitespace-delimited text (rejects NaN/Inf/short/extra tokens).
bool	MapShare_ParseDoubles( const char* str, double* out, int count );

// Rigid rotation validation: |R^T R - I| < MAP_SHARE_RIGID_EPS per element AND det(R) > 0, all finite.
bool	MapShare_CheckRigid( const double rotation[9], double* outMaxErr = NULL, double* outDet = NULL );

// Transform a point / vector in IEEE-exact double (no FMA):
// In idTech4 idMat3 (Matrix.h:524), mat[row][col] has mat * vec = (mat[0].x*v.x + mat[1].x*v.y + mat[2].x*v.z, ...),
// i.e., row j = R[3*j + 0..2] is the image of chunk axis j, so:
//   q_i = ((R[0 + i] * p_0 + R[3 + i] * p_1) + R[6 + i] * p_2) + t_i
void	MapShare_TransformPoint( const double rotation[9], const double origin[3], const double p[3], double q[3] );
void	MapShare_TransformVector( const double rotation[9], const double v[3], double out[3] );

// Expand one Valve 220 brush from chunk space to world space using the exact double recipe:
//   q_i = ((R[0+i]*p_0 + R[3+i]*p_1) + R[6+i]*p_2) + t_i
//   a'_i = (R[0+i]*a_0 + R[3+i]*a_1) + R[6+i]*a_2;  w' = w - (a' . t) / s;  scale s unchanged.
//   Populates out's Valve220 sides, SetFileNumbers(rec.fileNumber, chunkPrimIndex), SetShareProvenance(recIndex, chunkPrimIndex).
bool	MapShare_ExpandBrush( const idMapBrush& src, const idMapSharePlace& rec, idMapBrush& out, int recIndex, int chunkPrimIndex );

#endif // __MAPSHARE_H__
