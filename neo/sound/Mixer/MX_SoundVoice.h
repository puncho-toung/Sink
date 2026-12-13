/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013 Robert Beckebans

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
//puncho - C3e-C: main-thread voice commands; sample views change only with a new generation.
#ifndef __MX_SOUNDVOICE_H__
#define __MX_SOUNDVOICE_H__

#include "../snd_voice.h"

class idSoundVoice;	//puncho - DL7 r2 (AXDL7-1): Reclaim's

class idSoundVoice_Mixer : public idSoundVoice_Base
{
public:
						idSoundVoice_Mixer();
	void				Create( const idSoundSample* leadinSample, const idSoundSample* loopingSample );
	void				Start( int offsetMS, int ssFlags );
	void				Stop();
	void				Pause();
	void				UnPause();
	bool				Update();
	float				GetAmplitude();
	void				SetReverbSend( float s );
	//puncho - R3b3 (R-R3-47): the room path's two sends and the source's physical zone; the slots are the publication's
	//puncho - R3b3 round 2 (AXR3b3S-3, AXR3b3S-2): stamped with its record's epoch and serial (a stale stamp publishes
	// no send) and whether its channel was admitted by its wet alone (wet-only: its dry at or below silence)
	//puncho - PB5: and the own send's early correction (the source's place, SndRoomPlace_Extra; 0 none), which Update
	// commits as the command's earlyPlace
	//puncho - TE4 (D7): and its weight in the listener's room's traced echoes (idSoundReverb::ListenerEchoWeight; 0 none),
	// which Update commits as the command's echoWeight (SndVoice_EchoQ)
	void				SetRoomSends( int sourceZone, float source, float coupled, unsigned int epoch, unsigned int serial,
									  bool wetOnly, float earlyPlace, float echoWeight, int coupledZone = -1 );
	//puncho - R3b3 round 3 (AXR3b3S2-1): both room sends muted with no stamp: every publication gives 0xff, gains 0
	void				MuteRoomSends();
	bool				RoomMode() const { return roomMode; }
	bool				RoomDrySilent() const { return roomMode && roomDrySilent; }
	static bool			FormatsMatch( const idWaveFile::waveFmt_t& a, const idWaveFile::waveFmt_t& b );
	uint32				GetSampleRate() const { return leadinView.rate; }
	static int			GetSurroundLfe() { return dstLFE; }
	bool				HasStarted() const { return started; }	//puncho - CR3 r5 (AXG-C-1): out of ID_RETAIL, the source echoes' note asks it
#ifndef ID_RETAIL
	const sndVoiceCmd_t& GetCommand() const { return command; }
	int					GetStartOffsetMS() const { return startOffsetMS; }
	float				GetLastOcclusion() const { return lastOcclusion; }
	int					GetSlot() const { return slot; }	//puncho - R3b3 round 2 (AXR3b3S-7): the capture's association
#endif

private:
	friend class idSoundHardware_Mixer;
	sndVoiceCmd_t		command;
	sndSampleView_t		leadinView;
	sndSampleView_t		loopView;
	int					slot;
	int					startOffsetMS;
	float				lastOcclusion;
	//puncho - R3b3 (R-R3-47): as SetRoomSends left them; roomMode false is the legacy send (SetReverbSend clears it)
	float				roomSource;
	float				roomCoupled;
	int					roomSourceZone;
	int					roomCoupledZone;	//puncho - NPE: -1 default (P for foreign), else spill neighbour room for own-room voice
	unsigned int		roomEpoch;			//puncho - R3b3 round 2 (AXR3b3S-3): SetRoomSends' stamp, 0 none
	unsigned int		roomSerial;
	bool				roomMode;
	bool				roomDrySilent;		//puncho - R3b3 round 2 (AXR3b3S-2): a wet-only voice
	float				roomEarlyPlace;		//puncho - PB5: SetRoomSends' early correction; 0 with no room metadata
	float				roomEchoWeight;		//puncho - TE4: SetRoomSends' echo weight; 0 with no room metadata
#ifndef ID_RETAIL
	//puncho - R3b3 round 3 (C-R3-15, DR-573): not retail; the capture's commands carry sample id 0 there
	int					sampleIds[2];		//puncho - R3b3 round 2 (AXR3b3S-7): name hashes: leadin, loop
#endif
	void				ClearRoom();		// no room metadata: the legacy send's, a new or stopped voice's, a reset's
	bool				noMeter;
	bool				started;
	//puncho start - DL7 (R-DL-12): at the class's end (DR-586). The law pair the channel set beside its targets (H1, or
	// a stop its world's admission made: snd_emitter.cpp's Mute) and the air's ell. Update commits the pair with the
	// gains it set them beside and fits the air's pole there (game thread), cached on its two inputs; Stop commits the
	// pair alone. Zero (stock, no air) until a channel sets them
public:
	void				SetLaw( unsigned char endpoint, unsigned int serial )
	{
		lawEndpoint = endpoint;
		lawSerial = serial;
	}
	void				SetAir( float lossDb )
	{
		airLossDb = lossDb;
	}
#ifndef ID_RETAIL
	float				GetAirLossDb() const { return airLossDb; }
#endif
private:
	unsigned int		lawSerial;
	unsigned char		lawEndpoint;		// SND_VOICE_LAW_*
	float				airLossDb;			// ell, dB at 8 kHz; 0 none
	float				airCoefIn;			// the cache: the stock pole and ell the fit was made from (-1: none), the fit
	float				airCoefLoss;
	float				airCoefOut;
	//puncho end
	//puncho start - DL7 r2 (AXDL7-1): at the class's end (DR-586). The slot's kept life (snd_distance.h's
	// sndDistanceKept_t): Keep records the play instance a channel's Mute takes off this voice, before FreeVoice stops
	// it; Reclaim gives a winner the free slot of its own open record back, Created for its samples, and Start then
	// takes that life's generation (reclaimed) in place of a new one. Both on the game thread
public:
	void				Keep( const sndDistanceKept_t& life );
	static idSoundVoice*	Reclaim( const sndDistanceKept_t& winner, unsigned int serial, const idSoundSample* leadinSample,
								 const idSoundSample* loopingSample );
private:
	//puncho - DL8b1 (AXDL7R-1): the slot's displaced lives the mixer may still be playing (generation 0: an empty entry)
	sndDistanceKept_t	kept[SND_DISTANCE_KEPT_LIVES];
	unsigned int		reclaimed;			// the generation Start takes; 0: a new one
	//puncho end
	//puncho start - DL8b1 (DR-631, DR-632: the changing ranks): at the class's end (DR-586). The world's pass before its
	// winners' updates: Reserve keeps the free slot of a winner's claimed record (snd_distance.h's SndDistanceKept_Find)
	// from every ordinary allocation until that winner's Reclaim takes it (1), or gives back the voice whose provisional
	// life holds that slot (2: the world mutes its channel and asks again), or reserves nothing (0); Unreserve clears every
	// reservation after the updates. startSequence: the first publication of the slot's current life (a reclaimed life's
	// own first), for SndDistanceKept_Provisional. All on the game thread
public:
	static int			Reserve( const sndDistanceKept_t& winner, unsigned int serial, idSoundVoice*& holder );
	static void			Unreserve();
private:
	unsigned long long	startSequence;
	unsigned long long	reserved;			// the identity of the winner this free slot is reserved for; 0 none
	//puncho end
	//puncho start - DL8b2 (AXDL8B1-1): at the class's end (DR-586). The channel's playback phase for the next Start (its
	// sndDistancePhase_t's ms: unity milliseconds through every pitch change, virtual intervals and its start's offset
	// included), set just before it on the game thread; an energy-law Start begins there (snd_distance.h's
	// SndDistance_StartAtPhase) and every Start or Create drops it. Without one an energy Start keeps DL8b1's reading
public:
	void				SetPhase( double ms )
	{
		phaseMs = ms;
		phaseSet = true;
	}
private:
	double				phaseMs;
	bool				phaseSet;
	//puncho end
	//puncho start - CR3 r2 (AXCR-O-6, DR-777): at the class's end (DR-586). The coupled send's own pole: with the route legs on
	// under the energy law the channel sets it beside its targets (on, the low-pass of its route picked without the legs' wall
	// loss as a glided occlusion, and that route's air); Update fits it as the dry's pole (the air's fit cached on its two
	// inputs) and commits it with the room sends (command.coupledPole, coupledFilterCoef). Off: build 179's coupled send
public:
	void				SetCoupledPole( bool on, float occlusion, float airLossDb )
	{
		coupledPoleOn = on;
		coupledOcclusion = occlusion;
		coupledAirLossDb = airLossDb;
	}
private:
	bool				coupledPoleOn;
	float				coupledOcclusion;	// 1000 / cutoff Hz, as the dry's occlusion
	float				coupledAirLossDb;	// ell, dB at 8 kHz; 0 none
	float				coupledAirIn;		// the cache, as airCoefIn's: the pole and ell the fit was made from (-1: none), the fit
	float				coupledAirLoss;
	float				coupledAirOut;
	//puncho end
};

class idSoundVoice : public idSoundVoice_Mixer
{
};

#endif
