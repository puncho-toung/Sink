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

===========================================================================
*/

#ifndef __GAME_FLUID_APERTURE_H__
#define __GAME_FLUID_APERTURE_H__

/*
===============================================================================

	SJ4-A <-> SJ4-B Fluid Aperture Unsealing Registry
	- Breakable containment pieces (func_destruct walls, pipes, glass vats)
	  register sealed 16u fluid-cell aperture handles while intact.
	- Shattering a piece synchronously opens its aperture handle and queues a
	  same-tick hydraulic unsealing event for Phase 3 Fluid Step (SJ4-B).

===============================================================================
*/

class idSaveGame;
class idRestoreGame;

struct sjFluidAperture_t
{
	uint32_t	handle          = 0u;
	bool		active          = false;
	bool		isOpen          = false;
	int			entityNum       = -1;
	unsigned	spawnId         = 0u;
	int			pieceId         = -1;
	idVec3		worldOrigin     = vec3_origin;
	idMat3		worldAxis       = mat3_identity;
	idBounds	localBounds;
	idBounds	worldBounds;
	idBounds	lastNotifiedBounds; // runtime-only wake hysteresis cache (not serialized)
	idVec3		breakPoint      = vec3_origin;
	idVec3		breakNormal     = vec3_origin;
	int			fluidElement    = -1;   // -1 = dam/barrier; >= 0 = sealed tank element id
	int64_t		sealedVolumeQ   = 0;    // Exact integer quanta released into 16u fluid grid upon first break
	int			thinNormalAxis  = -1;   // >= 0 (0=X, 1=Y) widens only thin sealing wall axis to nearest 16u face
	int			openedTimeMs    = 0;
};

struct sjFluidApertureEvent_t
{
	uint32_t	handle          = 0u;
	int			entityNum       = -1;
	unsigned	spawnId         = 0u;
	int			pieceId         = -1;
	idBounds	worldBounds;
	idVec3		breakPoint      = vec3_origin;
	idVec3		breakNormal     = vec3_origin;
	int			fluidElement    = -1;
	int64_t		releasedVolumeQ = 0;
	int			openedTimeMs    = 0;
};

void		SJ_FluidAperturesClear();
void		SJ_PushScratchFluidApertureContext();
void		SJ_PopScratchFluidApertureContext();

uint32_t	SJ_RegisterFluidAperture(
				int entityNum,
				unsigned spawnId,
				int pieceId,
				const idVec3& origin,
				const idMat3& axis,
				const idBounds& localBounds,
				int fluidElement = -1,
				int64_t sealedVolumeQ = 0,
				int thinNormalAxis = -1 );

void		SJ_UnregisterFluidAperture( uint32_t handle );
void		SJ_UnregisterEntityFluidApertures( int entityNum );
void		SJ_UpdateFluidApertureTransform( uint32_t handle, const idVec3& origin, const idMat3& axis );

// Flips an intact aperture open in the current tick and records an unsealing event for SJ4-B.
bool		SJ_OpenFluidAperture( uint32_t handle, const idVec3& breakPoint, const idVec3& breakNormal );
void		SJ_SetFluidApertureOpenState( uint32_t handle, bool isOpen );
bool		SJ_IsFluidApertureOpen( uint32_t handle );

// Fast query for SJ4-B 16u fluid cell faces: returns true if any active, closed aperture overlaps faceWorldBounds.
bool		SJ_FluidFaceBlockedByClosedAperture( const idBounds& faceWorldBounds );
// Wetted-slab & sill query: returns true if completely blocked over [wettedBottomZ, wettedTopZ]; otherwise writes partial sill height into outSillTopZ.
bool		SJ_FluidQueryClosedApertureSill( const idBounds& faceSlabBounds, float wettedBottomZ, float wettedTopZ, float& outSillTopZ );

int			SJ_GetFluidApertures( const sjFluidAperture_t*& outArray );
int			SJ_GetPendingFluidApertureEventCount();
void		SJ_PeekFluidApertureEvents( idList<sjFluidApertureEvent_t>& outEvents );
void		SJ_ConsumeFluidApertureEvents( idList<sjFluidApertureEvent_t>& outEvents );

void		SJ_SaveFluidApertures( idSaveGame* savefile );
void		SJ_RestoreFluidApertures( idRestoreGame* savefile );

#endif /* !__GAME_FLUID_APERTURE_H__ */
