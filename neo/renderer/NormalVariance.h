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
#ifndef __NORMALVARIANCE_H__
#define __NORMALVARIANCE_H__

/*
================================================================================================

	TRACK J ( WP-J12, WP-J12b ): normal variance in the normal map's red channel, its direction in blue ( NormalVariance.cpp )

The engine's only: rbdmap builds Image_load.cpp but not NormalVariance.cpp or the DXT decoder, so every caller sits
under #if !defined( DMAP ).

================================================================================================
*/

class idBinaryImage;

// the widening's cap in GGX's alpha squared ( Tokuyoshi's 0.18, as the shaders' SpecularAAKernel ): a side file's red
// holds e = sqrt( 2 sigma^2 / cap ), and the shaders add cap * e * e
#define NORMAL_VARIANCE_CAP		0.18f

// WP-J12b: the stretched highlights' switch, read per view by the backend ( rpShading.z bit 32 )
extern idCVar r_normalVarianceAniso;

// true when base is a chain the bake takes: 2D, DXT5, CFM_NORMAL_DXT5, more than one level, every level whole
bool	R_NormalVarianceEligible( const idBinaryImage& base );

// the side file's key, kept where a generated file keeps its source time: a CRC-32 of the base chain ( its header's
// texture type, format, colour format, size and level count, then every level's level, slice, width, height and block
// bytes, and those bytes ). Never 0, which LoadFromGeneratedFile would take as "no time to compare"
uint32	R_NormalVarianceBaseCRC( const idBinaryImage& base );

// the side file's generated name: the base's resolved generated name with _nv2 before any extension
// ( foo#__0300 -> foo#__0300_nv2, foo#__0300_m1 -> foo#__0300_m1_nv2 ). WP-J12b: _nv2, not WP-J12's _nv, as blue now holds
// the anisotropy: a build of either kind neither reads nor overwrites the other's files ( the director's decision 5 )
#define NORMAL_VARIANCE_SIDE_SUFFIX	"_nv2"
void	R_NormalVarianceSideName( idStr& sideName, const char* generatedName );

#endif // __NORMALVARIANCE_H__
