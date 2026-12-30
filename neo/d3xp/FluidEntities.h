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

#ifndef __GAME_FLUID_ENTITIES_H__
#define __GAME_FLUID_ENTITIES_H__

#include "FluidSystem.h"

/*
===============================================================================

	SJ4-B Fluid Map Entities & Script Events:
	- idFuncFluid       (func_fluid: brush-seeded pool volume & queries)
	- idFuncFluidSource (func_fluid_source: continuous emitter/faucet)
	- idFuncFluidDrain  (func_fluid_drain: continuous sump/drain)
	- idInfoFluid       (info_fluid: map config & global fluid body queries)

===============================================================================
*/

class idFuncFluid : public idEntity
{
public:
	CLASS_PROTOTYPE( idFuncFluid );

	idFuncFluid();

	void					Spawn();
	void					Save( idSaveGame* savefile ) const;
	void					Restore( idRestoreGame* savefile );

	const idBounds&			GetFluidWorldBounds() const { return worldBounds; }

private:
	idBounds				worldBounds;
	sjFluidElement_t		element;
	bool					igniteOnActivate;
	float					activateInjectU3;
	uint32_t				dominantBodyId;

	void					Event_Activate( idEntity* activator );
	void					Event_GetFluidVolume();
	void					Event_GetFluidBodyId();
};

class idFuncFluidSource : public idEntity
{
public:
	CLASS_PROTOTYPE( idFuncFluidSource );

	idFuncFluidSource();

	void					Spawn();
	void					Save( idSaveGame* savefile ) const;
	void					Restore( idRestoreGame* savefile );
	virtual void			Think() override;

private:
	sjFluidElement_t		element;
	float					rateQPerSec;
	idVec3					velocity;
	bool					active;
	int64_t					maxVolumeQ;
	int64_t					emittedQ;
	float					accumFracQ;
	uint32_t				preferredBodyId;
	int						lastThinkTimeMs;

	void					Event_Activate( idEntity* activator );
};

class idFuncFluidDrain : public idEntity
{
public:
	CLASS_PROTOTYPE( idFuncFluidDrain );

	idFuncFluidDrain();

	void					Spawn();
	void					Save( idSaveGame* savefile ) const;
	void					Restore( idRestoreGame* savefile );
	virtual void			Think() override;

private:
	idBounds				localDrainBounds;
	int						elemMask;
	float					rateQPerSec;
	float					drainRadius;
	bool					active;
	int64_t					drainedVolumeQ;
	float					accumFracQ;
	int						lastThinkTimeMs;
	uint32_t				lastNoDrainSimStamp;
	idVec3					lastNoDrainOrigin;

	void					Event_Activate( idEntity* activator );
	void					Event_GetDrainedVolume();
};

class idInfoFluid : public idEntity
{
public:
	CLASS_PROTOTYPE( idInfoFluid );

	idInfoFluid();

	void					Spawn();
	void					Save( idSaveGame* savefile ) const;
	void					Restore( idRestoreGame* savefile );

private:
	void					Event_GetFluidVolume();
	void					Event_GetFluidVolumeFor( const char* entName );
	void					Event_GetFluidVolumeInBounds( const idVec3& mins, const idVec3& maxs );
	void					Event_GetFluidBodyId();
	void					Event_GetNextFluidBody( float afterBodyId, float elemFilter );
	void					Event_GetFluidBodyTotal( float bodyId );
};

#endif /* !__GAME_FLUID_ENTITIES_H__ */
