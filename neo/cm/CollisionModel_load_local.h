/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2016 Robert Beckebans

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

#ifndef __COLLISIONMODEL_LOAD_LOCAL_H__
#define __COLLISIONMODEL_LOAD_LOCAL_H__

// Collision-model-loader private shared declarations for:
//   CollisionModel_load.cpp, CollisionModel_build.cpp, CollisionModel_convert.cpp.
// Never include this header from CollisionModel.h or CollisionModel_local.h.
// INVARIANT: ZERO mutable static variables and ZERO non-inline static functions.

#define CMODEL_BINARYFILE_EXT	"bcmodel"
#define NORMAL_EPSILON			0.01f
#define CM_MERGE_PLANE_EPSILON	0.05f	//puncho - Phase 2C P2 (F1d): a merged polygon's vertices lie this close to the other polygon's plane

extern idCollisionModelManagerLocal	collisionModelManagerLocal;

extern cm_windingList_t* 			cm_windingList;
extern cm_windingList_t* 			cm_outList;
extern cm_windingList_t* 			cm_tmpList;

extern idHashIndex* 				cm_vertexHash;
extern idHashIndex* 				cm_edgeHash;

extern idBounds						cm_modelBounds;
extern int							cm_vertexShift;

extern idCVar						cm_brushLocalWindings;	//puncho - Phase 2C P2 (F1d)

// F1-01/F1-02: shared predicate for back-side collision polygon generation and internal-edge exemption
ID_INLINE bool CM_HasBackSide( const idMaterial* m, bool allowAcousticThin = true )
{
	return m->GetCullType() == CT_TWO_SIDED || m->ShouldCreateBackSides() || ( allowAcousticThin && ( m->GetSurfaceFlags() & SURF_ACOUSTIC_THIN ) != 0 );
}

idStr CM_BuildGeneratedCollisionFileName( const char* modelName );

#endif // __COLLISIONMODEL_LOAD_LOCAL_H__
