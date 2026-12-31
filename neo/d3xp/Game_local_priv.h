/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2021 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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

#ifndef __GAME_LOCAL_PRIV_H__
#define __GAME_LOCAL_PRIV_H__

#if defined( USE_SOUND_MIXER )
#include "../tools/imgui/soundeditor/SoundEditor.h"	// puncho - DLE2e (R-DLE-4): the map teardown's forced close
//puncho - DLE r5 (AXDLEB-4): idlib's record of the file one parse read (Lexer.cpp), declared where it is used: idlib is
// built without USE_SOUND_MIXER and exports it with no header change
void	Lexer_ArmSourceRecord();
bool	Lexer_TakeSourceRecord( idStr& path, int& length, unsigned int& crc );
#endif

#if !defined( ID_RETAIL )
void AASVis_MapShutdown();	//puncho - Phase 2C K5.6 ( ai/AAS_vis_model.cpp )
void AASVis_FrameEnd();		//puncho - Phase 2C K5.3 ( ai/AAS_vis.cpp )
#endif

#ifdef GAME_DLL
extern idCVar com_forceGenericSIMD;
#endif

extern idCVar net_refuseMapWithPeers;
extern idCVar net_maxSkipReplicatedStatics;

struct obs2DOBB_t
{
	idVec2	center;
	idVec2	axisX;
	idVec2	axisY;
	idVec2	halfExtents;
	float	zMin;
	float	zMax;
	float	radius;
};

bool	Game_ObsExtract2DOBB( const idBounds& localBounds, const idVec3& origin, const idMat3& axis, obs2DOBB_t& out );
#if !defined( ID_RETAIL )
void	Game_ObsTest_Reset();
#endif

#endif /* !__GAME_LOCAL_PRIV_H__ */
