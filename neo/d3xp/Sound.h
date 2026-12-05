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

#ifndef __GAME_SOUND_H__
#define __GAME_SOUND_H__

/*
===============================================================================

  Generic sound emitter.

===============================================================================
*/

class idSound : public idEntity
{
public:
	CLASS_PROTOTYPE( idSound );

	idSound();

	void			Save( idSaveGame* savefile ) const;
	void			Restore( idRestoreGame* savefile );

	virtual void	UpdateChangeableSpawnArgs( const idDict* source );

	void			Spawn();
	void			CarryTransitionSound();

	void			ToggleOnOff( idEntity* other, idEntity* activator );
	void			Think();
	void			SetSound( const char* sound, int channel = SND_CHANNEL_ANY );

	virtual void	ShowEditingDialog();

private:
	float			lastSoundVol;
	float			soundVol;
	float			random;
	float			wait;
	bool			timerOn;
	idVec3			shakeTranslate;
	idAngles		shakeRotate;
	int				playingUntilTime;

	void			Event_Trigger( idEntity* activator );
	void			Event_Timer();
	void			Event_On();
	void			Event_Off();
	void			DoSound( bool play );

#if defined( USE_SOUND_MIXER )
	//puncho - DLE r2 (DR-586): the editor's additions sit at the class end, after every shared member
public:
	//puncho - DLE3e (R-DLE-3): the editor's play, stop and reconcile for the real speaker; Play is idempotent
	enum { DLE_SPEAKER_PLAY = 1, DLE_SPEAKER_STOP = 2, DLE_SPEAKER_RECONCILE = 3 };
	bool			EditSpeakerPlayback( int action );
	//puncho - DLE r2 (AXDLEB-13): the playback a discard captures, and its restore
	void			GetEditorPlayback( bool& playing, bool& timerPosted ) const;
	void			RestoreEditorPlayback( bool reparse, bool playing, bool timerPosted );
	//puncho - DLE r5 (AXDLEBR3-4): the sound editor placed this speaker: it is no map spawn and, saved or not, never a
	// world-store created entity until an ordinary map spawn replaces it (a reload or a restart makes a new, unmarked
	// entity); DleEditorPlaced is the world store's test for any entity
	void			DleMarkEditorPlaced();
	static bool		DleEditorPlaced( const idEntity* ent );
	//puncho - DLE6 (R-DLE-8, R-DLE-9): the inspector's inputs, and a live reach and dB edit (GameEdit.cpp's bridge)
	void			DleGetDistance( dleSpeakerDistance_t& out ) const;
	bool			DleEditDistance( const idDict& keys, idStr& why );

private:
	//puncho - DLE r2 (AXDLEB-14): the editor's Play or Stop runs this speaker's playback: one continuing loop and at
	// most one repeat; neither is saved, so a loaded game plays as authored
	bool			dleOwned;
	//puncho - DLE r2 (AXDLEB-13): the editor's last word was Stop: the stopped voice can still read as playing
	// this turn, so the next Play starts a fresh one
	bool			dleStopped;
	//puncho - DLE r2 (AXDLEB-13): the editor's re-read of the speaker keys, its emitter and listener kept
	void			DleReparse();
	//puncho - DLE r5 (AXDLEBR3-4, DR-586): the placement mark, the class's last member; never saved (a placement never
	// reaches a gameplay save: DR-611)
	bool			dleEditorPlaced;
#endif
};

#endif /* !__GAME_SOUND_H__ */
