/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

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

#pragma once

static const int GX_CLOTH_MAX_REGISTERED	= 96;
static const int GX_CLOTH_MAX_CAPSULES		= 4;
static const int GX_CLOTH_MAX_GRID_VERTS	= 256;
static const int GX_CLOTH_MAX_SLOTS			= 4;

struct gxClothRestVertDesc_t
{
	idVec3	posLocal;
	float	invMass;
	idVec2	uvFront;
	idVec2	uvBack;
};

struct gxClothCapsule_t
{
	idVec3	aWorld;
	idVec3	bWorld;
	float	radius;
};

struct gxClothPanelDesc_t
{
	int						ordinal;
	int						entityNumber;
	int						cols;
	int						rows;
	bool					hasBackSide;
	idVec3					origin;
	idMat3					axis;
	idVec3					rootLocal;
	float					envelopeR;
	float					envelopeB;
	float					bendCompliance;
	idVec3					windWorld;
	idBounds				localRestBounds;
	gxClothRestVertDesc_t	verts[GX_CLOTH_MAX_GRID_VERTS];
};

int		R_ClothRegisterPanel( const gxClothPanelDesc_t& desc );
void	R_ClothUpdatePanelTransform( int panelId, const idVec3& origin, const idMat3& axis, bool resetPose );
void	R_ClothSetPanelHidden( int panelId, bool hidden );
void	R_ClothUpdateCapsules( int panelId, const gxClothCapsule_t* capsules, int numCapsules );
void	R_ClothUnregisterPanel( int panelId );
void	R_ClothClearAllPanels();
bool	R_ClothHasRegisteredPanels();
bool	R_ClothIsPanelAdmitted( int panelId );
