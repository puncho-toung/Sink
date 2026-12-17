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

#ifndef __GAME_FUNCCLOTH_H__
#define __GAME_FUNCCLOTH_H__

#include "../renderer/ClothBridge.h"

void GX_CaptureClothBrushes( idMapFile* mapFile, idList<gxClothBrush_t>& outBrushes );

class idFuncCloth : public idEntity
{
public:
	CLASS_PROTOTYPE( idFuncCloth );

	idFuncCloth();
	~idFuncCloth();

	void				Spawn();
	void				Save( idSaveGame* savefile ) const;
	void				Restore( idRestoreGame* savefile );

	virtual void		Think() override;
	virtual void		PostBind() override;
	virtual void		Hide() override;
	virtual void		Show() override;

private:
	int					panelId;
	idRenderModel*		clothModel;
	idVec3				authoredOrigin;
	idMat3				authoredAxis;
	idVec3				rootLocal;
	float				envelopeR;
	idVec3				lastPushedOrigin;
	idMat3				lastPushedAxis;
	bool				hasLastTransform;
	int					lastCapsuleCount;

	bool				BuildFromCaptureRecord( const gxClothBrush_t& rec );
	void				ReleaseClothState();
	void				UpdateNearbyCapsules();
};

#endif /* !__GAME_FUNCCLOTH_H__ */
