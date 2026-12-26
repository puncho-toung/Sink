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

===========================================================================
*/

#ifndef __GAME_FXVOLUMEENTITY_H__
#define __GAME_FXVOLUMEENTITY_H__

/*
===============================================================================

	WP-SPRITE-FX (Stage 4): fx_volume / func_fx_volume placeable 3D FX volume.

===============================================================================
*/

class idFxVolume : public idEntity
{
public:
	CLASS_PROTOTYPE( idFxVolume );

	idFxVolume();
	~idFxVolume();

	void				Spawn();
	void				Save( idSaveGame* savefile ) const;
	void				Restore( idRestoreGame* savefile );

	virtual void		Think();
	virtual void		PostBind();
	virtual void		Hide() override;
	virtual void		Show() override;
	virtual void		WriteToSnapshot( idBitMsg& msg ) const;
	virtual void		ReadFromSnapshot( const idBitMsg& msg );

private:
	renderFxVolume_t	renderFx;
	qhandle_t			fxHandle;
	idVec3				localBoundsOffset;

	void				ParseSpawnArgsToFxVolume();
	void				PreserveLiveOverride();
	void				PresentFxVolume();
	void				Event_Activate( idEntity* activator );
	void				Event_PostSpawn();
};

#endif /* !__GAME_FXVOLUMEENTITY_H__ */
