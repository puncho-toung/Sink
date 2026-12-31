/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2024-2026 Robert Beckebans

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

#ifndef __COLLISIONMODEL_UBC_LOCAL_H__
#define __COLLISIONMODEL_UBC_LOCAL_H__

// Private shared declarations for CollisionModel_ubc.cpp and CollisionModel_ubc_verify.cpp.
// Never include from CollisionModel.h, CollisionModel_local.h, or CollisionModel_ubc.h.
// INVARIANT: ZERO mutable static variables and ZERO non-inline static functions.

#include "CollisionModel_ubc.h"

static constexpr uint16_t CM_UBC_SECTION_VERSION = 1u;

extern idCollisionModelManagerLocal collisionModelManagerLocal;

void	CM_GetNodeBounds( idBounds* bounds, cm_node_t* node );
int		CM_GetNodeContents( cm_node_t* node );

#endif // !__COLLISIONMODEL_UBC_LOCAL_H__
