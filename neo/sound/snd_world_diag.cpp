/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2016 Robert Beckebans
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
#include "precompiled.h"
#pragma hdrstop

#if defined( USE_SOUND_MIXER ) && !defined( ID_RETAIL )

#include "snd_local.h"
#include "snd_acoustics.h"
#include "snd_occlusion.h"
#include "snd_world_local.h"

//puncho start - DL4a (R-DL-6, A-DL-4): s_distanceRoutes, the director's check of the energy law's baked dry. Alone it
// prints the playing world's latch, its flood's counts and each heard positional channel's route under the latched
// law. "check [shader]" runs the pure fixtures (impl4's probe's own expectations) through this build's code, then the
// bodies of a private emitter of the playing world: a global sibling on the group's miss, the hall at 36.6 m and the
// -60 re-entry with the taper. Nothing is voiced: the private emitter is freed before the next update
//puncho - DL4 r2: the round's fixtures too (impl4r2's probe): routes summed out to E (AXDL4-1), the split straight line
// at E (AXDL4-7), the start of the step (AXDL4-2, AXDL4-3); the bodies at a forced positive step (alpha 1, 0.75 dB):
// the re-entry strictly above -60, a silent 59 m path reopened at 5 m, and a change of winning route
//puncho - DL4 r3: round 3's fixtures (impl4r3's probe): a door's carry kept off the shared excess and bounded by the open
// path (AXDL4R-1), two chains merging at one exit keyed apart (AXDL4R-2), a negative raw length no route (AXDL4R-5)
extern idCVar s_singleEmitter;
static int distanceRouteLines;
static int distanceRouteFails;

static void DistanceRoute_Check( const char* name, const bool pass, const double actual, const double expected )
{
	distanceRouteLines++;
	distanceRouteFails += pass ? 0 : 1;
	idLib::Printf( "DL4a check %s: %s: actual %.9g expected %.9g\n", pass ? "PASS" : "FAIL", name, actual, expected );
}

static void DistanceRoute_Near( const char* name, const double actual, const double expected, const double tol )
{
	DistanceRoute_Check( name, fabs( actual - expected ) <= tol, actual, expected );
}

static sndDistanceResolved_t DistanceRoute_Curve( const float minM, const float maxM, const float channelRawM )
{
	const float raw[SND_DISTANCE_RAW_LAYERS] = { channelRawM, 0.0f, 0.0f, 0.0f };
	sndDistanceResolved_t c;
	SndDistance_Resolve( minM, maxM, raw, c );
	return c;
}

// the probe's literal expectations (impl4/probe/expect.py), a subset, in this build
static void DistanceRoute_Fixtures()
{
	const sndDistanceResolved_t c560 = DistanceRoute_Curve( 5.0f, 30.0f, 0.0f );
	const sndDistanceResolved_t c552 = DistanceRoute_Curve( 5.0f, 30.0f, 52.0f );
	const sndDistanceResolved_t c160 = DistanceRoute_Curve( 1.0f, 30.0f, 0.0f );
	const sndDistanceResolved_t c540 = DistanceRoute_Curve( 5.0f, 40.0f, 60.0f );
	sndDistanceDry_t dry;
	SndDistanceRoute_Dry( c560, 36.6, 36.6, false, true, 0.0, dry );
	DistanceRoute_Near( "the hall, 36.6 m in view at r 5, E 60: B( 25 / 183 )", dry.straightDb, -17.2310619, 2e-6 );
	SndDistanceRoute_Dry( c560, 52.5, 52.5, true, true, 36.0, dry );
	DistanceRoute_Near( "re-entry floor at 52.5 m holds the taper (-60 - B( I ) - B( T ))", -60.0 - dry.straightDb, -33.6460955, 2e-6 );
	const double g01 = 6.0 * log2( 0.01 );
	DistanceRoute_Near( "10.24 m counterexample: carried x = 1 keeps E", SndDistanceRoute_RangeM( c160, 1.0, g01, true, 0.0, false ), 60.0,
						0.0 );
	DistanceRoute_Near( "10.24 m counterexample: settled, r G / F", SndDistanceRoute_RangeM( c160, 1.0, g01, false, 0.0, false ), 10.24,
						1e-9 );
	DistanceRoute_Near( "equality: a carry at F exactly is bounded", SndDistanceRoute_RangeM( c160, 1.0, -40.0, true, -20.0, false ),
						10.0793684, 1e-6 );
	sndDistanceRoutes_t two = {};
	two.num = 2;
	two.distM[0] = 10.0f;
	two.loss[0][0] = two.loss[0][1] = two.loss[0][2] = 20.0f;
	two.lastPoint[0][0] = 100.0f;
	two.distM[1] = 50.0f;
	two.lastPoint[1][1] = 100.0f;
	two.key[0] = 7;
	two.key[1] = 9;
	const float at[3] = { 0.0f, 0.0f, 0.0f };
	const sndDistanceResolved_t* curves[2] = { &c552, &c540 };
	const double ranges[2] = { 52.0, 60.0 };
	const bool want[2] = { true, true };
	sndDistanceRoutePick_t picks[2];
	SndDistanceRoute_PickChannels( curves, ranges, want, 2, two, 5.0, at, 2.0f, 250.0f, picks );
	DistanceRoute_Near( "siblings: E 52 takes route A (10 m behind 20 dB)", picks[0].best, 0, 0.0 );
	DistanceRoute_Near( "siblings: E 60 takes route B (50 m open)", picks[1].best, 1, 0.0 );
	DistanceRoute_Near( "siblings: E 52 bearing y", picks[0].origin[1], 1.67324932, 1e-4 );
	DistanceRoute_Near( "siblings: E 60 bearing y", picks[1].origin[1], 91.2020470, 1e-4 );
	DistanceRoute_Near( "siblings: each pick gives its route's key (A 7, B 9)", picks[0].key * 100 + picks[1].key, 709, 0.0 );
	//puncho - DL4 r2 (AXDL4-1): r = d = 1, G = .01, no carry, routes 8 m behind 3 dB and 12 m open. Summed, the range is E
	// and the pair settles at -58.100 dB (heard); the single-route bound 10.24 m drops the 12 m route: -60.863 (silent)
	DistanceRoute_Near( "AXDL4-1: summed routes keep E", SndDistanceRoute_RangeM( c160, 1.0, g01, false, 0.0, true ), 60.0, 0.0 );
	DistanceRoute_Near( "AXDL4-1: summed, a straight term at F keeps the bound",
						SndDistanceRoute_RangeM( c160, 1.0, -60.0, false, 0.0, true ), 1.0, 1e-12 );
	sndDistanceRoutes_t pair = {};
	pair.num = 2;
	pair.distM[0] = 8.0f;
	pair.loss[0][0] = pair.loss[0][1] = pair.loss[0][2] = 3.0f;
	pair.lastPoint[0][0] = 100.0f;
	pair.distM[1] = 12.0f;
	pair.lastPoint[1][1] = 100.0f;
	sndDistanceRoutePick_t pick;
	SndDistanceRoute_Pick( c160, SndDistanceRoute_RangeM( c160, 1.0, g01, false, 0.0, true ), pair, 1.0, at, 2.0f, 250.0f, pick );
	SndDistanceRoute_Dry( c160, 1.0, pick.distM, true, pick.best >= 0, pick.lossDb, dry );
	DistanceRoute_Near( "AXDL4-1: the summed pair settles at -58.100 dB", g01 + dry.straightDb + dry.excessTargetDb, -58.1002494, 1e-4 );
	//puncho - DL4 r2 (AXDL4-7): 102 units straight, 14 + 88 by two collinear legs: r = p, E = d. The dry is cut at its reach
	// and the range is 0, though p rounds a hair under d
	const float split[2] = { 14.0f * 14.0f, 88.0f * 88.0f };
	const float straight = 102.0f * 102.0f;
	const float dM = straight * idMath::InvSqrt( straight ) * 0.0254f;
	const float pM = ( split[0] * idMath::InvSqrt( split[0] ) + split[1] * idMath::InvSqrt( split[1] ) ) * 0.0254f;
	const float rawAtE[SND_DISTANCE_RAW_LAYERS] = { dM, 0.0f, 0.0f, 0.0f };
	sndDistanceResolved_t cSplit;
	SndDistance_Resolve( pM, 30.0f, rawAtE, cSplit );
	SndDistanceRoute_Dry( cSplit, dM, pM, true, true, 0.0, dry );
	DistanceRoute_Check( "AXDL4-7: the split path at E is cut", dry.cut && pM < dM, pM, dM );
	DistanceRoute_Near( "AXDL4-7: and its range is 0", SndDistanceRoute_RangeM( cSplit, dM, 0.0, false, 0.0, false ), 0.0, 0.0 );
	//puncho - DL4 r2 (AXDL4-2, AXDL4-3): the start of the step. A silent 59 m path (r = d = 5, E = 60) held its excess at
	// -22.234; reopened at 5 m the step starts at the new floor, -60. A change of route takes up the taper's change
	DistanceRoute_Near( "AXDL4-2: re-entry starts at this update's floor",
						SndDistanceRoute_ExcessFrom( -22.233559f, -60.0f, true, 3, 4, -37.766441f, 0.0f ), -60.0, 0.0 );
	DistanceRoute_Near( "AXDL4-3: a handoff carries the composed gain (56 m open to 10 m behind 30 dB)",
						SndDistanceRoute_ExcessFrom( -20.912561f, -60.0f, false, 3, 4, -15.067310f, 0.0f ), -35.979871, 1e-4 );
	DistanceRoute_Near( "AXDL4-3: one route in motion keeps its excess",
						SndDistanceRoute_ExcessFrom( -20.912561f, -60.0f, false, 3, 3, -15.067310f, -14.0f ), -20.912561, 1e-6 );
	//puncho - DL4 r3 (AXDL4R-1): r = d = 5, E = 60, an open route settled (key 7), then a door: p 59 under key 8, one step
	// of E6 (0.75 dB). The carry is the law's own, the shared excess stays 0 (round 2 held +37.02 there, which a stock
	// update or a bypass played as +36.27 dB); a metre on along that route the dry stays under free field (round 2: +10.09)
	soundSmoothParms_t parms;
	parms.tauMs = 0.0f;
	parms.maxStep = 0.75f;
	parms.arrive = 0.05f;
	sndDistanceDry_t door;
	SndDistanceRoute_Dry( c560, 5.0, 59.0, true, true, 0.0, door );
	idSoundSmooth shared;
	shared.valid = true;
	shared.value = SndDistanceRoute_ExcessStart( 0.0f, 0.0f, -60.0f - door.straightDb, false, 7, 8, 0.0f, door.taperDb,
				   door.openTaperDb );
	shared.Step( door.excessTargetDb, 1.0f, parms, false );
	DistanceRoute_Near( "AXDL4R-1: the door's handoff moves the dry one step", door.straightDb + shared.value, -0.75, 1e-4 );
	float carryDb = 0.0f;
	SndDistanceRoute_SplitCarry( shared.value, carryDb );
	DistanceRoute_Near( "AXDL4R-1: the shared excess stays 0 (round 2: +37.02)", shared.value, 0.0, 0.0 );
	DistanceRoute_Near( "AXDL4R-1: the carry is the law's own", carryDb, 37.0164422, 1e-4 );
	sndDistanceDry_t closer;
	SndDistanceRoute_Dry( c560, 4.0, 58.0, true, true, 0.0, closer );
	shared.value = SndDistanceRoute_ExcessStart( shared.value, carryDb, -60.0f - closer.straightDb, false, 8, 8, door.taperDb,
				   closer.taperDb, closer.openTaperDb );
	shared.Step( closer.excessTargetDb, 1.0f, parms, false );
	DistanceRoute_Near( "AXDL4R-1: a metre on, one step under free field (round 2: +10.09)", closer.straightDb + shared.value, -0.75,
						1e-4 );
	//puncho - DL4 r3 (AXDL4R-2): the recheck's two branches through one exit edge (31) are two chains, two keys
	const int left[3] = { 31, 21, 1 };
	const int right[3] = { 31, 22, 1 };
	const int keyLeft = SndDistanceRoute_ChainKey( left, 3 );
	DistanceRoute_Check( "AXDL4R-2: two chains merging at one exit have two keys", keyLeft == 694567231 &&
						 SndDistanceRoute_ChainKey( right, 3 ) == 832217598, keyLeft, 694567231 );
	//puncho - DL4 r3 (AXDL4R-5): a negative raw length is no route (round 2 took d: p 5 at 0 dB)
	sndDistanceRoutes_t bad = {};
	bad.num = 1;
	bad.distM[0] = -1.0f;
	SndDistanceRoute_Pick( c560, 60.0, bad, 5.0, at, 2.0f, 250.0f, pick );
	DistanceRoute_Near( "AXDL4R-5: a negative raw length is no route", pick.best, -1, 0.0 );
}

// the sum UpdateVolumeBody makes before its distance terms
static float DistanceRoute_Fade( const idSoundWorldLocal* w, const idSoundChannel* chan, const int now )
{
	float fadeDB = chan->parms.volume;
	fadeDB += chan->volumeFade.GetVolume( now );
	fadeDB += w->volumeFade.GetVolume( now );
	fadeDB += w->pauseFade.GetVolume( now );
	fadeDB += w->areaFade.GetVolume( now );
	if( chan->parms.soundClass >= 0 && chan->parms.soundClass < SOUND_MAX_CLASSES )
	{
		fadeDB += w->soundClassFade[chan->parms.soundClass].GetVolume( now );
	}
	return fadeDB;
}

// the bodies on a private emitter: channel 1 global, channel 2 local, both looping; each law set for one call and put back
static void DistanceRoute_Bodies( idSoundWorldLocal* w, const char* shaderName )
{
	const idSoundShader* shader = declManager->FindSound( shaderName, false );
	const int now = w->GetSoundTime();
	if( shader == NULL || w->listener.area == -1 || soundSystemLocal.muted || s_singleEmitter.GetInteger() > 0 ||
			w->areaFade.GetVolume( now ) <= DB_SILENCE )
	{
		idLib::Printf( "DL4a check SKIP the bodies: needs the sound %s (s_distanceRoutes check <shader>) and the listener in an "
					   "area of the playing world, unmuted, s_singleEmitter 0\n", shaderName );
		return;
	}
	soundShaderParms_t none;
	memset( &none, 0, sizeof( none ) );
	const int notListener = w->listener.id + 1;
	idSoundEmitterLocal* e = ( idSoundEmitterLocal* )w->AllocSoundEmitter();
	e->UpdateEmitter( w->listener.pos + idVec3( 50.0f * METERS_TO_DOOM, 0.0f, 0.0f ), notListener, &none );
	e->StartSound( shader, 1, 0.0f, SSF_GLOBAL | SSF_LOOPING, true );
	for( int i = 0; i < e->channels.Num(); i++ )
	{
		e->channels[i]->startTime = Min( e->channels[i]->startTime, now - 1 );	// StartSound refuses a twin at its own time
	}
	e->StartSound( shader, 2, 0.0f, SSF_NO_OCCLUSION | SSF_LOOPING, true );
	idSoundChannel* global = NULL;
	idSoundChannel* local = NULL;
	for( int i = 0; i < e->channels.Num(); i++ )
	{
		global = ( e->channels[i]->logicalChannel == 1 ) ? e->channels[i] : global;
		local = ( e->channels[i]->logicalChannel == 2 ) ? e->channels[i] : local;
	}
	const int law = w->distanceLaw;
	const bool snap = w->smoothSnap;
	//puncho - DL4 r2 (AXDL4-11): a known positive step for the steps below (alpha 1, at most 0.75 dB), put back after
	const float alphaWas = w->gainAlpha;
	const soundSmoothParms_t parmsWas = w->gainParms;
	w->gainAlpha = 1.0f;
	w->gainParms.maxStep = 0.75f;
	w->gainParms.arrive = 0.05f;
	if( global != NULL && local != NULL )
	{
		global->parms.volume = 0.0f;
		local->parms.volume = 0.0f;
		// the group's miss: the local's reach 20 m, its stock maxDistance 10 m, at 50 m
		local->parms.minDistance = 1.0f;
		local->parms.maxDistance = 10.0f;
		local->parms.energy = 20.0f;
		local->ResolveDistance();
		w->distanceLaw = SND_DISTANCE_MODE_ENERGY;
		e->Update( now );
		DistanceRoute_Near( "global sibling on the group's miss keeps its own dry (energy)", global->volumeDB,
							DistanceRoute_Fade( w, global, now ), 1e-4 );
		DistanceRoute_Near( "its local sibling past its reach is silent (energy)", local->volumeDB, DB_SILENCE, 0.0 );
		w->distanceLaw = SND_DISTANCE_MODE_STOCK;
		e->Update( now );
		DistanceRoute_Near( "stock leaves the global sibling silent on the miss, as before", global->volumeDB, DB_SILENCE, 0.0 );
		// the hall: 36.6 m in view at r 5, E 60, the stock's maxDistance 30
		e->UpdateEmitter( w->listener.pos + idVec3( 36.6f * METERS_TO_DOOM, 0.0f, 0.0f ), notListener, &none );
		local->parms.minDistance = 5.0f;
		local->parms.maxDistance = 30.0f;
		local->parms.energy = 60.0f;
		local->ResolveDistance();
		w->distanceLaw = SND_DISTANCE_MODE_ENERGY;
		e->Update( now );
		const float fade = DistanceRoute_Fade( w, local, now );
		DistanceRoute_Near( "the hall at 36.6 m (energy): fade + B( 25 / 183 )", local->volumeDB - fade, -17.2310619, 2e-3 );
		w->distanceLaw = SND_DISTANCE_MODE_STOCK;
		e->Update( now );
		DistanceRoute_Near( "the hall at 36.6 m (stock): past maxDistance 30, silent", local->volumeDB, DB_SILENCE, 0.0 );
		// the -60 re-entry: occluded at d = p = 52.5 m, loss 36, no voice, the excess valid at -50; then loss 30
		//puncho - DL5b (DR-603's exception (b), DR-609): the case is built within the law. The stock hall above recorded
		// the stock kind, so a return from it is a change of kind (a cut to the law's own -36 dB target); the law's own miss
		// first (past E at 120 m) records the law's kind, and the law's return from its own miss keeps the floor re-entry
		local->parms.soundShaderFlags &= ~SSF_NO_OCCLUSION;
		w->distanceLaw = SND_DISTANCE_MODE_ENERGY;
		e->UpdateEmitter( w->listener.pos + idVec3( 120.0f * METERS_TO_DOOM, 0.0f, 0.0f ), notListener, &none );
		e->Update( now );
		w->smoothSnap = false;
		e->directDistance = 52.5f;
		local->routeM = 52.5f;
		local->routeLossDb = 36.0f;
		local->routeNoPath = false;
		local->excessDB.valid = true;
		local->excessDB.value = -50.0f;
		local->UpdateVolume( now );
		DistanceRoute_Near( "re-entry: a target under the floor waits at the floor with the taper", local->excessDB.value,
							-33.6460955 - fade, 2e-3 );
		DistanceRoute_Near( "re-entry: silent there, exactly -60", local->volumeDB, DB_SILENCE, 0.0 );
		local->routeLossDb = 30.0f;
		local->UpdateVolume( now );
		//puncho - DL4 r2 (AXDL4-11): strictly above -60 (staying there fails), by at most the step
		DistanceRoute_Check( "re-entry: rises from -60 by one step at a positive step", local->volumeDB > DB_SILENCE + 1e-3f &&
							 local->volumeDB <= DB_SILENCE + 0.75f + 1e-3f, local->volumeDB, DB_SILENCE );
		//puncho - DL4 r2 (AXDL4-2): d = 5, a silent 59 m path behind 30 dB waits at its floor (-22.234 dB of excess with
		// the fade 0); reopened at 5 m open, the dry rises from -60 by one step (DL4 started its step at -22.234)
		e->directDistance = 5.0f;
		local->routeM = 59.0f;
		local->routeLossDb = 30.0f;
		local->routeKey = 3;
		local->excessDB.valid = true;
		local->excessDB.value = -10.0f;
		local->drySilent = true;
		local->UpdateVolume( now );
		DistanceRoute_Near( "AXDL4-2: the silent 59 m path waits at its floor", local->excessDB.value, -22.2335587 - fade, 2e-3 );
		local->routeM = 5.0f;
		local->routeLossDb = 0.0f;
		local->routeKey = 4;
		local->UpdateVolume( now );
		DistanceRoute_Check( "AXDL4-2: reopened at 5 m, the dry rises from -60 by one step", local->volumeDB > DB_SILENCE + 1e-3f &&
							 local->volumeDB <= DB_SILENCE + 0.75f + 1e-3f, local->volumeDB, DB_SILENCE );
		//puncho - DL4 r2 (AXDL4-3): d = 5, the open route at 56 m (key 5) settled, then the 10 m route behind 10 dB (key
		// 6) wins, its target above the excess held (a voiceless channel's excess falls to a lower one at once): the dry
		// moves by at most one step (DL4 rose 15.8 dB at once)
		local->routeM = 56.0f;
		local->routeLossDb = 0.0f;
		local->routeKey = 5;
		local->excessDB.valid = false;
		local->UpdateVolume( now );
		const float settledA = local->volumeDB;
		DistanceRoute_Near( "AXDL4-3: the 56 m open route settles at -35.980 dB", settledA - fade, -35.9798737, 2e-3 );
		local->routeM = 10.0f;
		local->routeLossDb = 10.0f;
		local->routeKey = 6;
		local->UpdateVolume( now );
		DistanceRoute_Check( "AXDL4-3: the winner's change moves the dry by at most one step", fabsf( local->volumeDB - settledA ) <=
							 0.75f + 1e-3f, local->volumeDB - settledA, 0.75 );
	}
	else
	{
		idLib::Printf( "DL4a check SKIP the bodies: %s started no channel\n", shaderName );
	}
	w->distanceLaw = law;
	w->smoothSnap = snap;
	w->gainAlpha = alphaWas;
	w->gainParms = parmsWas;
	e->Free( true );
}

static void DistanceRoute_List( idSoundWorldLocal* w )
{
	const bool energy = ( w->distanceLaw != SND_DISTANCE_MODE_STOCK );
	idLib::Printf( "s_distanceRoutes: law %d (%s), serial %u, s_distanceLaw %d\n", w->distanceLaw, energy ? "energy" : "stock",
				   w->distanceLawSerial, s_distanceLaw.GetInteger() );
	if( w->occlusion != NULL && w->acoustics != NULL && w->acoustics->IsArmed() )
	{
		int made, settled;
		unsigned int inspections;
		float requested;
		w->occlusion->FloodCounts( made, settled, inspections, requested );
		idLib::Printf( "flood: %d labels made, %d settled, %u edge inspections, extended to %.2f m%s\n", made, settled, inspections,
					   requested * DOOM_TO_METERS, w->occlusion->LabelCapHit() ? ", stopped at its 1,024 labels" : "" );
	}
	else
	{
		idLib::Printf( "flood: none (no armed bake)\n" );
	}
	//puncho - DL4b (R-DL-7): the unbaked walks of the last update, and the cumulative starts and shots
	//puncho - DL4 r2 (AXDL4-4, AXDL4-5): the portals read (edges, evaluations, revalidations) and the tiers of the waits
	idLib::Printf( "walks: %d walkers, share %d, %d deferred, %d portals read (at most 16384), %d part way; tiers: full from "
				   "wait %d, partial at wait %d (64: none); %u delayed starts, %u one-shots ended before a route\n", w->walks.walkers,
				   w->walks.share, w->walks.deferred, w->walks.inspected, w->walks.backlog, w->walks.fullAge, w->walks.tierAge,
				   w->walks.delayedStarts, w->walks.expiredShots );
	for( int e = 0; e < w->emitters.Num(); e++ )
	{
		const idSoundEmitterLocal* emitter = w->emitters[e];
		for( int c = 0; c < emitter->channels.Num(); c++ )
		{
			const idSoundChannel* chan = emitter->channels[c];
			const bool bypass = ( chan->parms.soundShaderFlags & SSF_GLOBAL ) != 0 || emitter->emitterId == w->listener.id;
			//puncho - DL4 r2 (AXDL4-11): under the law a silent channel is listed too (a waiter, a cut, a re-entry)
			if( bypass || ( !energy && chan->hardwareVoice == NULL && chan->volumeDB <= DB_SILENCE ) || chan->soundShader == NULL )
			{
				continue;
			}
			if( energy )
			{
				//puncho - DL4 r2 (AXDL4-10): p is the gather's observation (the dry's path; d not occluded), "not
				// gathered" when none; the route's key, the excess the dry applies, its target and the path excess; the
				// voice's state. DL4 r3 (AXDL4R-1): the law's carry beside the shared excess (the dry applies their sum)
				const idSoundVoice* voice = chan->hardwareVoice;
				//puncho - DL8a (AXDL5AR2-3): the coupled send's physical path excess (pathExcessDB), printed only while the
				// armed rooms path observed it in the last update (its serial and epoch the reverb's now, the smoother
				// valid); "unobserved" otherwise (unbaked, gated, no room): never a zero or an older value as the path's
				const bool coupledSeen = chan->pathSeen.serial != 0 && chan->pathSeen.serial == w->reverb.RoomSerial() &&
										 chan->pathSeen.epoch == w->reverb.RoomSourceEpoch() && chan->pathExcessDB.valid;
				//puncho - CR3 r2 (AXCR-O-6, DR-777): and the coupled send's filter, its own pole's target with the route legs on
				// (the pick without their loss: build 179's filter), the dry's with them off (its pole is the dry's)
				idLib::Printf( "emitter %d channel %d %s: d %.2f r %.2f E %.2f range %.2f p %.2f%s key %d bearing ( %.0f %.0f %.0f ) loss "
							   "%.2f filter %.3f excess %.2f carry %.2f to %.2f coupled excess %s coupled filter %.3f dry %.2f dB%s voice %s\n", e,
							   chan->logicalChannel, chan->soundShader->GetName(), emitter->directDistance, chan->distance.nearM,
							   chan->distance.reachM, chan->routeRangeM, chan->routeM, !chan->routeObserved ? " (not gathered)" :
							   ( chan->routeNoPath ? " (no path)" : "" ), chan->routeKey, chan->routeOrigin.x, chan->routeOrigin.y,
							   chan->routeOrigin.z, chan->routeLossDb, chan->routeOcclusion, chan->excessDB.value, chan->dryCarryDb,
							   chan->excessTargetDB, coupledSeen ? va( "%.2f", chan->pathExcessDB.value ) : "unobserved",
							   ( ( s_occlusionRouteWalls.GetInteger() & 3 ) != 0 && w->occlusion != NULL ) ? chan->routePathOcclusion :
							   chan->routeOcclusion, chan->volumeDB, chan->drySilent ? " (silent)" : "",
							   ( voice == NULL ) ? "none" : ( voice->RoomDrySilent() ? "wet-only" : "dry" ) );
				if( emitter->walk.sourceArea >= 0 )
				{
					idLib::Printf( "  walk: areas %d to %d, %u cycles, %u portals read and %u moves since its root, waited %d, %s\n",
								   emitter->walk.sourceArea, emitter->walk.listenerArea, emitter->walk.cycles, emitter->walk.inspected,
								   emitter->walk.moves, emitter->walk.waited, ( emitter->walk.bestHops > 0 ) ?
								   va( "best %d portals (shut 0x%x, serial %u)", emitter->walk.bestHops, emitter->walk.bestShut,
									   emitter->walk.bestSerial ) : "no route held" );
				}
			}
			else
			{
				idLib::Printf( "emitter %d channel %d %s: d %.2f min %.2f max %.2f p %.2f (the emitter's) loss %.2f dry %.2f dB\n", e,
							   chan->logicalChannel, chan->soundShader->GetName(), emitter->directDistance, chan->parms.minDistance,
							   chan->parms.maxDistance, emitter->spatializedDistance, emitter->portalLossDb, chan->volumeDB );
			}
		}
	}
}

CONSOLE_COMMAND( s_distanceRoutes, "the energy law's baked dry: the latch, the flood and each heard channel's route; check [shader] runs DL4a's checks", NULL )
{
	idSoundWorldLocal* w = soundSystemLocal.currentSoundWorld;
	if( w == NULL )
	{
		idLib::Printf( "s_distanceRoutes: no playing sound world\n" );
		return;
	}
	if( args.Argc() < 2 || idStr::Icmp( args.Argv( 1 ), "check" ) != 0 )
	{
		DistanceRoute_List( w );
		return;
	}
	distanceRouteLines = 0;
	distanceRouteFails = 0;
	DistanceRoute_Fixtures();
	DistanceRoute_Bodies( w, ( args.Argc() > 2 ) ? args.Argv( 2 ) : "player_chaingun_fire" );
	idLib::Printf( "DL4a check: %d of %d passed\n", distanceRouteLines - distanceRouteFails, distanceRouteLines );
}
//puncho end

//puncho start - DL5b (R-DL-10; A-DL-5 5b, AXDL4-12): s_distanceAdmit, the director's view of the last update's voice
// admission under its latched law. Alone (or with a count of rows, 8 by default) it reads every channel that update
// visited (admitSerial): how many were muted at the floor, admitted (127 at most beside the insertion spare) or refused
// and dropped, and their rows; the order (the lowest winner's sort key against the highest loser's); exact ties in the
// traversal's order; the cushion's moves of the winners' raw pre-cushion dry (cushion-muted: pre above -60, post -60);
// on the rooms path each zone's W^2 added again over every current candidate, losers among them, in the traversal's
// order, against the reverb's frozen sum; then the lowest winners and the highest losers. "check" runs dltest admit's
// literal fixtures through this build's helpers. Nothing is changed
//puncho - DL5b r2 (AXDL5B-1, AXDL5B-5): under the law ties are read in its stable order (SndRoomLaw_TieOrder); the visit
// list only grows; every zone is listed; each zone's expected sum is derived apart from the sums' own answer; the order
// line takes the earliest of the highest loser's equals. The fixtures add the power sum, the tap's cap and the overflow
static_assert( SND_ROOMLAW_TAP_MAX == SND_ROOM_GAIN_MAX, "DL5b r2 (AXDL5B-2): the law's tap cap is the mixer's" );
static int distanceAdmitLines;
static int distanceAdmitFails;

static void DistanceAdmit_Check( const char* name, const bool pass, const double actual, const double expected )
{
	distanceAdmitLines++;
	distanceAdmitFails += pass ? 0 : 1;
	idLib::Printf( "DL5b check %s: %s: actual %.9g expected %.9g\n", pass ? "PASS" : "FAIL", name, actual, expected );
}

// the estimate of a unit room under the law: send s, G 1 ( fade 0 ), window 1, IR and route 1, c, T( p ) 1 when coupled
//puncho - DL5b r2 (AXDL5B-2, AXDL5B-3): and a fade (G = L( fade )) and a source IR, 1 and 0 dB above
static sndRoomSendEstimate_t DistanceAdmit_Estimate( const float preDb, const float send, const float coupled, const bool unclamped,
		const float fadeDb = 0.0f, const float irSource = 1.0f )
{
	sndRoomSendIn_t in;
	memset( &in, 0, sizeof( in ) );
	in.preCushionDb = preDb;
	in.fadeDb = fadeDb;
	in.straightDb = DB_SILENCE;
	in.send = send;
	in.coupled = coupled;
	in.irSource = in.irListener = in.routeEnergy = 1.0f;
	in.irSource = irSource;
	in.unclamped = unclamped;
	sndRoomLawIn_t law;
	memset( &law, 0, sizeof( law ) );
	law.window = 1.0f;
	law.taperP = ( coupled > 0.0f ) ? 1.0f : 0.0f;
	law.energy = true;
	sndRoomSendEstimate_t est;
	SndRoomLaw_Estimate( in, law, est );
	return est;
}

// dltest admit's literal expectations (a subset), in this build
static void DistanceAdmit_Fixtures()
{
	const float F = SND_ROOMLAW_FLOOR_GAIN;
	DistanceAdmit_Check( "a clamped +12 dB dry keys at 1, what H1 plays", SndRoomLaw_AdmitGain( false, 0.0f, 12.0f, 0.0f, false ) == 1.0f,
						 SndRoomLaw_AdmitGain( false, 0.0f, 12.0f, 0.0f, false ), 1.0 );
	const float six = SndRoomLaw_AdmitGain( false, 0.0f, 6.0f, 0.0f, true );
	DistanceAdmit_Check( "an unclamped +6 dB dry keys at 2", fabsf( six - 2.0f ) <= 1e-6f, six, 2.0 );
	DistanceAdmit_Check( "and sorts above the clamped +12 dB (the sort keys' difference above 0)", SndRoomLaw_SortKey( six, true ) >
						 SndRoomLaw_SortKey( 1.0f, true ), SndRoomLaw_SortKey( six, true ) - SndRoomLaw_SortKey( 1.0f, true ), 0.0 );
	const sndRoomSendEstimate_t twelve = DistanceAdmit_Estimate( 12.0f, 0.0f, 0.0f, false );
	DistanceAdmit_Check( "a current record's clamped +12 dB dry keys at 1 too (AXDL5A-10; DL5a keyed it at 4)", twelve.keyGain == 1.0f,
						 twelve.keyGain, 1.0 );
	DistanceAdmit_Check( "a dry at -60 keys at 0 and is muted", SndRoomLaw_Muted( true, SndRoomLaw_AdmitGain( false, 0.0f, -60.0f, 0.0f,
						 false ) ), SndRoomLaw_AdmitGain( false, 0.0f, -60.0f, 0.0f, false ), 0.0 );
	const float above = SndRoomLaw_AdmitGain( false, 0.0f, -59.99f, 0.0f, false );
	DistanceAdmit_Check( "a dry at -59.99 dB is admitted", !SndRoomLaw_Muted( true, above ), above, F );
	const sndRoomSendEstimate_t both = DistanceAdmit_Estimate( DB_SILENCE, 0.8f * F, 1.0f, false );
	DistanceAdmit_Check( ".8 F each of W and C: sqrt( W^2 + C^2 ) = 1.131 F, admitted", !SndRoomLaw_Muted( true,
						 SndRoomLaw_AdmitGain( true, both.keyGain, DB_SILENCE, 0.0f, false ) ) && fabsf( both.keyGain - 0.8f * sqrtf( 2.0f ) * F ) <=
						 1e-9f, both.keyGain / F, 0.8 * sqrt( 2.0 ) );
	const sndRoomSendEstimate_t wetW = DistanceAdmit_Estimate( DB_SILENCE, 0.8f * F, 0.0f, false );
	DistanceAdmit_Check( ".8 F of W alone is muted", SndRoomLaw_Muted( true, SndRoomLaw_AdmitGain( true, wetW.keyGain, DB_SILENCE, 0.0f,
						 false ) ), wetW.keyGain / F, 0.8 );
	DistanceAdmit_Check( "a stale wet stamp keys at D alone (0 at -60): muted", SndRoomLaw_Muted( true, SndRoomLaw_AdmitGain( false,
						 both.keyGain, DB_SILENCE, 0.0f, false ) ), SndRoomLaw_AdmitGain( false, both.keyGain, DB_SILENCE, 0.0f, false ), 0.0 );
	const sndRoomSendEstimate_t wetOnly = DistanceAdmit_Estimate( -75.0f, 0.01f, 0.0f, false );
	DistanceAdmit_Check( "a wet-only key (dry -75, W .01) is the wet's", fabsf( SndRoomLaw_AdmitGain( true, wetOnly.keyGain, -75.0f, 0.0f,
						 false ) - 0.01f ) <= 1e-9f, wetOnly.keyGain, 0.01 );
	const float g20 = SndRoomLaw_AdmitGain( false, 0.0f, -20.0f, 0.0f, false );
	const float g20b = SndRoomLaw_AdmitGain( false, 0.0f, -20.004f, 0.0f, false );
	DistanceAdmit_Check( "a .004 dB difference sorts by the gain, its keys' difference above 0 (the stock law's hundredths tie)",
						 SndRoomLaw_SortKey( g20, true ) > SndRoomLaw_SortKey( g20b, true ) && idMath::Ftoi( -20.0f * 100.0f ) ==
						 idMath::Ftoi( -20.004f * 100.0f ), SndRoomLaw_SortKey( g20, true ) - SndRoomLaw_SortKey( g20b, true ), 0.0 );
	// the dry cushion in the key's order: u = 3 - 1 = 2, a wet-only -75 first, then dry -40, -20, -35: the cutoff is the
	// third dry by dry (-40), not by the list; -40 becomes -60 (a cushion-muted winner), -35 -45, -20 kept, -75 -60
	float db[4] = { -75.0f, -40.0f, -20.0f, -35.0f };
	float target = 0.0f;
	SndRoomCushion_ApplyInPlace( db, 4, 3, 1, -30.0f, 10.0f, DB_SILENCE, 100.0f, target, sndRoomCushionListOrder_t() );
	DistanceAdmit_Check( "the cushion's cutoff is the third dry by dry, -40", target == -40.0f, target, -40.0 );
	DistanceAdmit_Check( "its posts -60, -60, -20, -45", db[0] == DB_SILENCE && db[1] == DB_SILENCE && db[2] == -20.0f &&
						 fabsf( db[3] + 45.0f ) <= 1e-4f, db[3], -45.0 );
	//puncho start - DL5b r2 (DR-616): the power sum. A dry at -6 dB ( D .5 ) and W .5 key at sqrt( .5 ), not max()'s .5
	const sndRoomSendEstimate_t sum = DistanceAdmit_Estimate( -6.0f, 0.5f, 0.0f, false );
	DistanceAdmit_Check( "a dry .5 and a wet .5 key at their power sum, sqrt( .5 ) (max() gave .5)", fabsf( sum.keyGain - 0.70710678f ) <=
						 1e-6f, sum.keyGain, 0.70710678 );
	// the hall's case: an even wet .66 above two dries, .5 and .25: the louder dry sorts first (max() tied them at .66)
	const sndRoomSendEstimate_t nearDry = DistanceAdmit_Estimate( -6.0f, 0.66f, 0.0f, false );
	const sndRoomSendEstimate_t farDry = DistanceAdmit_Estimate( -12.0f, 0.66f, 0.0f, false );
	DistanceAdmit_Check( "an even wet .66 above dries .5 and .25: the louder dry first (the sort keys' difference above 0)",
						 SndRoomLaw_SortKey( nearDry.keyGain, true ) > SndRoomLaw_SortKey( farDry.keyGain, true ), SndRoomLaw_SortKey( nearDry.keyGain,
								 true ) - SndRoomLaw_SortKey( farDry.keyGain, true ), 0.0 );
	// AXDL5B-2: a wet-only +30 dB own-room loop, s 3 / 64: its tap 32 is played at 16 (the mixer's contract), key .75
	const sndRoomSendEstimate_t loud = DistanceAdmit_Estimate( DB_SILENCE, 3.0f / 64.0f, 0.0f, true, 30.0f );
	DistanceAdmit_Check( "a +30 dB wet-only tap capped at 16 as the mixer plays it: key .75 (1.5 uncapped)", loud.keyGain == 0.75f,
						 loud.keyGain, 0.75 );
	DistanceAdmit_Check( "and its zone power .5625 (2.25 uncapped)", loud.sourceWetPower == 0.5625f, loud.sourceWetPower, 0.5625 );
	const float taps[6] = { 32.0f, -32.0f, 16.0f, 15.5f, FLT_MAX, -FLT_MAX };
	int tapsSame = 0;
	for( int k = 0; k < 6; k++ )
	{
		tapsSame += ( SndRoomLaw_CleanTap( taps[k] ) == SndRoom_CleanGain( taps[k] ) ) ? 1 : 0;
	}
	DistanceAdmit_Check( "the law's tap cap is the mixer's SndRoom_CleanGain (6 values)", tapsSame == 6, tapsSame, 6.0 );
	// AXDL5B-3: a +768 dB clamped shader overflows L: an invalid estimate, key 0 (-999 dB), no zone power
	const sndRoomSendEstimate_t over = DistanceAdmit_Estimate( 768.0f, 0.35f, 0.0f, false, 768.0f, 4.0f );
	DistanceAdmit_Check( "a +768 dB clamped dry overflows: invalid, key 0, -999 dB, no zone power", !over.valid && over.keyGain == 0.0f &&
						 over.keyDb == SND_ROOMSEND_NONE_DB && over.sourceWetPower == 0.0f, over.keyGain, 0.0 );
	// AXDL5B-1: the stable order of equal keys, the newer emitter first, then the earlier channel in one emitter
	DistanceAdmit_Check( "equal keys: the newer emitter first, then the earlier channel (the order's comparisons)",
						 SndRoomLaw_TieFirst( 7, SndRoomLaw_TieOrder( 5, 3 ), 7, SndRoomLaw_TieOrder( 4, 0 ) ) &&
						 SndRoomLaw_TieFirst( 7, SndRoomLaw_TieOrder( 5, 0 ), 7, SndRoomLaw_TieOrder( 5, 1 ) ) &&
						 !SndRoomLaw_TieFirst( 7, SndRoomLaw_TieOrder( 5, 1 ), 7, SndRoomLaw_TieOrder( 5, 0 ) ) &&
						 !SndRoomLaw_TieFirst( 6, SndRoomLaw_TieOrder( 9, 0 ), 7, SndRoomLaw_TieOrder( 1, 0 ) ), 1.0, 1.0 );
	//puncho end
}

// the world's sort key of a channel's last admission key under the latched law (the loop's two expressions)
static int DistanceAdmit_SortKey( const idSoundChannel* chan, const bool energy )
{
	return energy ? SndRoomLaw_SortKey( chan->admitKey, chan->CanMute() ) :
		   idMath::Ftoi( chan->admitKey * 100.0f + ( chan->CanMute() ? 0.0f : 100000.0f ) );
}

//puncho - DL5b r2 (AXDL5B-1, AXDL5B-5): a goes before b in the last update's admission: a larger sort key, or an equal one
// earlier in the law's stable order (the emitter's creation, newest first, then the channel) or the stock law's traversal
static bool DistanceAdmit_Before( const idSoundChannel* a, const idSoundChannel* b, const bool energy )
{
	const int keyA = DistanceAdmit_SortKey( a, energy );
	const int keyB = DistanceAdmit_SortKey( b, energy );
	if( keyA != keyB )
	{
		return keyA > keyB;
	}
	return energy ? ( a->admitTie > b->admitTie ) : ( a->roomState.record.traversal < b->roomState.record.traversal );
}

static void DistanceAdmit_List( idSoundWorldLocal* w, const int listRows )
{
	const bool energy = ( w->distanceLaw != SND_DISTANCE_MODE_STOCK );
	const unsigned int serial = w->admitSerial;
	const idSoundChannel* winners[MAX_HARDWARE_VOICES] = {};
	idList< const idSoundChannel* > visit;		// the visited channels in the traversal's order
	int muted = 0, admitted = 0, refused = 0, rows = 0, moved = 0, cushionMuted = 0;
	const idSoundChannel* highLoser = NULL;
	for( int e = 0; e < w->emitters.Num(); e++ )
	{
		for( int c = 0; c < w->emitters[e]->channels.Num(); c++ )
		{
			const idSoundChannel* chan = w->emitters[e]->channels[c];
			const int t = chan->roomState.record.traversal;
			if( serial == 0 || chan->admitSerial != serial || t < 0 )
			{
				continue;
			}
			//puncho - DL5b r2 (AXDL5B-5): grow only (AssureSize sets the count to t + 1 when that is smaller too, and this
			// reads the emitters opposite the traversal's way)
			if( t >= visit.Num() )
			{
				visit.AssureSize( t + 1, NULL );
			}
			visit[t] = chan;
			if( chan->admitRank >= 0 && chan->admitRank < MAX_HARDWARE_VOICES )
			{
				winners[chan->admitRank] = chan;
				admitted++;
				rows += ( chan->leadinSample != NULL ) ? chan->leadinSample->NumChannels() : 0;
				moved += ( chan->volumeDB != chan->dryPreDb ) ? 1 : 0;
				cushionMuted += ( chan->dryPreDb > DB_SILENCE && chan->volumeDB <= DB_SILENCE ) ? 1 : 0;
			}
			else if( energy ? SndRoomLaw_Muted( chan->CanMute(), chan->admitKey ) : ( chan->CanMute() && chan->admitKey <= DB_SILENCE ) )
			{
				muted++;
			}
			else
			{
				refused++;
				//puncho - DL5b r2 (AXDL5B-5): the highest loser is the earliest of its equals in the admission's order
				if( highLoser == NULL || DistanceAdmit_Before( chan, highLoser, energy ) )
				{
					highLoser = chan;
				}
			}
		}
	}
	idLib::Printf( "s_distanceAdmit: law %d (%s), update %u: %d channels visited, %d muted at the floor, %d admitted (at most 127 "
				   "beside the insertion spare), %d refused or dropped; %d of %d rows\n", w->distanceLaw, energy ?
				   "energy, keys are receiver gains" : "stock, keys are dB in hundredths", serial, muted + admitted + refused, muted, admitted,
				   refused, rows, MAX_HARDWARE_CHANNELS );
	int ties = 0, tieBreaks = 0, unsorted = 0;
	for( int r = 0; r < admitted; r++ )
	{
		if( winners[r] == NULL )
		{
			idLib::Printf( "  ranks: BROKEN (rank %d of %d holds no channel)\n", r, admitted );
			return;
		}
		const int key = DistanceAdmit_SortKey( winners[r], energy );
		const int above = ( r > 0 ) ? DistanceAdmit_SortKey( winners[r - 1], energy ) : key;
		unsorted += ( key > above ) ? 1 : 0;
		if( r > 0 && key == above )
		{
			ties++;
			//puncho - DL5b r2 (AXDL5B-1): the law's ties in its stable order, the stock law's in the traversal's
			tieBreaks += DistanceAdmit_Before( winners[r - 1], winners[r], energy ) ? 0 : 1;
		}
	}
	if( admitted > 0 )
	{
		const idSoundChannel* low = winners[admitted - 1];
		const int lowKey = DistanceAdmit_SortKey( low, energy );
		const int highKey = ( highLoser != NULL ) ? DistanceAdmit_SortKey( highLoser, energy ) : lowKey;
		//puncho - DL5b r2 (AXDL5B-5): at a tie the lowest winner goes before the earliest tied loser, in the order's terms
		const bool cutoff = ( highLoser == NULL ) || DistanceAdmit_Before( low, highLoser, energy );
		idLib::Printf( "  order: the winners %s; the lowest winner's key %.9g (sort %d), the highest loser's %.9g (sort %d, the earliest "
					   "of its equals, traversal %d): %s\n", ( unsorted == 0 ) ? "descend" : "do NOT descend", low->admitKey, lowKey,
					   ( highLoser != NULL ) ? highLoser->admitKey : 0.0f, highKey, ( highLoser != NULL ) ? highLoser->roomState.record.traversal : -1,
					   ( unsorted == 0 && cutoff ) ? "holds" : "BROKEN (or a loser refused for its rows)" );
	}
	//puncho - DL5b r2 (AXDL5B-1): the law's ties in its stable order; the cushion's value is the drifted cutoff (AXDL5B-6)
	const char* tieOrder = energy ? "the stable order (the emitter's creation, newest first, then the channel)" : "the traversal's order";
	idLib::Printf( "  ties: %d equal sort keys among the winners, %s\n", ties, ( tieBreaks == 0 ) ? va( "each in %s: holds", tieOrder ) :
				   va( "%d out of %s: BROKEN", tieBreaks, tieOrder ) );
	idLib::Printf( "  cushion: %.2f dB (the drifted cutoff); %d winners' dry moved from its raw pre-cushion dB, %d cushion-muted (pre above "
				   "-60, post -60)\n", w->currentCushionDB, moved, cushionMuted );
	// the rooms path's zone sums: each current candidate's W^2, the losers' too, in the traversal's order (the order the
	// emitter loop added them in), against the reverb's frozen sum and count
	const idSoundReverb& reverb = w->reverb;
	const unsigned int roomSerial = reverb.RoomSerial();
	//puncho start - DL5b r2 (AXDL5B-5): every zone an offered record names (current, a zone, a valid estimate: what
	// UpdateRoomSource offers the sums), with no cap; each zone's expected W^2 and count added here in double in the
	// traversal's order (the sums' own), whatever the sums answered: a record they refused (pad 1) is counted apart
	idList< int > zones;
	for( int t = 0; t < visit.Num() && roomSerial != 0; t++ )
	{
		const sndRoomRecord_t* r = ( visit[t] != NULL ) ? &visit[t]->roomState.record : NULL;
		if( r != NULL && SndRoomAdmit_Current( *r, reverb.RoomSourceEpoch(), roomSerial ) && r->sourceZone >= 0 && r->estimate.valid )
		{
			zones.AddUnique( r->sourceZone );
			if( r->law.energy && r->law.spillZonePlus1 > 0 && visit[t]->spillWetPower > 0.0f )
			{
				zones.AddUnique( ( int )r->law.spillZonePlus1 - 1 );
			}
		}
	}
	for( int z = 0; z < zones.Num(); z++ )
	{
		double sum = 0.0;
		int count = 0, losers = 0, refusedSums = 0;
		for( int t = 0; t < visit.Num(); t++ )
		{
			const sndRoomRecord_t* r = ( visit[t] != NULL ) ? &visit[t]->roomState.record : NULL;
			if( r == NULL || !SndRoomAdmit_Current( *r, reverb.RoomSourceEpoch(), roomSerial ) || !r->estimate.valid )
			{
				continue;
			}
			if( r->sourceZone == zones[z] )
			{
				sum += ( double )r->estimate.sourceWetPower;
				count++;
				losers += ( visit[t]->admitRank < 0 ) ? 1 : 0;
				refusedSums += ( r->pad != 0 ) ? 1 : 0;
			}
			if( r->law.energy && r->law.spillZonePlus1 == zones[z] + 1 && visit[t]->spillWetPower > 0.0f )
			{
				sum += ( double )visit[t]->spillWetPower;
				count++;
				losers += ( visit[t]->admitRank < 0 ) ? 1 : 0;
				refusedSums += visit[t]->spillRefused ? 1 : 0;
			}
		}
		double frozen = 0.0;
		int frozenCount = 0;
		bool hasSource = false;
		const bool got = reverb.RoomCandidate( roomSerial, zones[z], frozen, frozenCount, hasSource );
		idLib::Printf( "  zone %d: W2 %.9g over %d candidates (%d of them not admitted, %d refused by the sums), the reverb's %.9g over "
					   "%d: %s\n", zones[z], sum, count, losers, refusedSums, frozen, frozenCount, !got ? "not frozen in that serial (no "
					   "preparation ran)" : ( ( frozen == sum && frozenCount == count ) ? "same" : "DIFFERENT" ) );
	}
	//puncho end
	if( zones.Num() == 0 )
	{
		idLib::Printf( "  zones: no current candidate (no rooms path in that update)\n" );
	}
	for( int r = Max( 0, admitted - listRows ); r < admitted; r++ )
	{
		const idSoundChannel* chan = winners[r];
		idLib::Printf( "  rank %d: key %.9g pre %.2f post %.2f dB traversal %d voice %s %s\n", r, chan->admitKey, chan->dryPreDb, chan->volumeDB,
					   chan->roomState.record.traversal, ( chan->hardwareVoice == NULL ) ? "none" : "held",
					   ( chan->soundShader != NULL ) ? chan->soundShader->GetName() : "<no shader>" );
	}
	if( highLoser != NULL )
	{
		idLib::Printf( "  the highest loser: key %.9g pre %.2f dB traversal %d %s\n", highLoser->admitKey, highLoser->dryPreDb,
					   highLoser->roomState.record.traversal, ( highLoser->soundShader != NULL ) ? highLoser->soundShader->GetName() : "<no shader>" );
	}
}

CONSOLE_COMMAND( s_distanceAdmit, "the last update's voice admission under its law: counts, order, ties, cushion, zone sums; [rows] or check", NULL )
{
	idSoundWorldLocal* w = soundSystemLocal.currentSoundWorld;
	if( w == NULL )
	{
		idLib::Printf( "s_distanceAdmit: no playing sound world\n" );
		return;
	}
	if( args.Argc() < 2 || idStr::Icmp( args.Argv( 1 ), "check" ) != 0 )
	{
		DistanceAdmit_List( w, ( args.Argc() > 1 ) ? Max( 0, atoi( args.Argv( 1 ) ) ) : 8 );
		return;
	}
	distanceAdmitLines = 0;
	distanceAdmitFails = 0;
	DistanceAdmit_Fixtures();
	idLib::Printf( "DL5b check: %d of %d passed\n", distanceAdmitLines - distanceAdmitFails, distanceAdmitLines );
}
//puncho end

//puncho start - DL7 (R-DL-12, A-DL-7; WP-DL section 7's reversal probe): s_distanceSwitch [publications], the director's
// trace of a law switch through the live publication, on DL5a's PublishFrame observer (MX_SoundHardware.cpp, main thread,
// after Publish; not retail). Each of the next publications (default 8, at most 64) prints the playing world's latch,
// the commands that start, stop or hold, the law pair each carries, and whether every start and stop carries the latch
// (a held voice keeps the pair of its last targets); beside it the newest status the mixer returned (blocks between two
// updates are not seen one by one): its sequence, the pairs its slots adopted and the releases it flagged, and where the
// switch's serial was first consumed. "s_distanceSwitch air" lists each voiced positional channel's air: p, r, ell, the
// stock pole, the command's, and the loss the command's pole adds at 1, 4 and 8 kHz (the one-pole's response, apart
// from the fit), against ell at 8 kHz
//puncho - DL7 (R-DL-12): the definition's two top-level consts kept: MSVC decorates a pointer parameter's const
void Mixer_SetFrameObserver( void ( * const observer )( void* ctx, const sndMixFrame_t& frame ), void* const ctx );
extern idCVar s_distanceAir;	// snd_emitter.cpp

struct distanceSwitchSlot_t
{
	unsigned int	generation;
	unsigned int	lawSerial;
	unsigned char	state;
	unsigned char	lawEndpoint;
};
static distanceSwitchSlot_t	distanceSwitchLast[SND_MIX_MAX_VOICES];
static int					distanceSwitchLeft;			// publications still to trace
static int					distanceSwitchSeen;			// publications traced
static unsigned int			distanceSwitchSerial;		// the latch's serial at the last publication traced
static unsigned long long	distanceSwitchAt;			// the publication whose latch changed last, 0 none
static unsigned long long	distanceSwitchStatus;		// the newest status sequence printed
static int					distanceSwitchTagged;		// starts and stops checked against the latch
static int					distanceSwitchWrong;
//puncho - DL8a (AXDL7-5, AXDL6R-8): the trace's own counts. A start in a slot whose last publication still played
// another generation is a replacement (the old voice's end, which the mixer releases reflected, not a stop); a run with
// no start or stop proves nothing (UNPROVEN, never PASS); a held voice carrying an older pair than the latch is stale (a
// fence copy may keep one for a publication: two in a row fail); the switch's publication is reported once, consumed in
// the block of a status with its own sequence, or unobserved when the newest status passed it before the trace saw it
static int					distanceSwitchStarts, distanceSwitchStops, distanceSwitchReplaced;
static int					distanceSwitchStalePubs, distanceSwitchStaleRun, distanceSwitchStaleMax;
static int					distanceSwitchConsumed;		// the last switch's: 0 not yet, 1 in its block, 2 unobserved
//puncho - DL8a r2 (AXDL8A-2): each start traced is followed to its consumption by its slot and generation: the first
// status at or past its publication either holds that generation in the slot (consumed: played or silent, its rms) or
// another one (not seen consumed: the slot moved on before the trace looked). A rendered block's rms is not the first
// sample's time: the rig reports publication latency only, the sample onset stays unverified until device events exist
struct distanceSwitchStart_t
{
	unsigned long long	publication;
	unsigned int		generation;
	int					slot;
	int					emitter;	// the holder's world index, -1 none
	bool				resolved;
};
static const int			DISTANCE_SWITCH_STARTS = 32;
static distanceSwitchStart_t	distanceSwitchFollow[DISTANCE_SWITCH_STARTS];
static int					distanceSwitchFollowed;

//puncho - DL8a r2 (AXDL8A-2): the channel holding slot i's voice after this publication (main thread: the observer runs
// after Publish), so a start or stop names its emitter, channel, shader and origin; NULL when none holds it (a stop
// whose channel let its voice go)
static const idSoundChannel* DistanceSwitch_Holder( const idSoundWorldLocal* w, const int slot, const idSoundEmitterLocal*& owner )
{
	owner = NULL;
	for( int e = 0; w != NULL && e < w->emitters.Num(); e++ )
	{
		const idSoundEmitterLocal* emitter = w->emitters[e];
		for( int c = 0; c < emitter->channels.Num(); c++ )
		{
			const idSoundChannel* chan = emitter->channels[c];
			if( chan->hardwareVoice != NULL && chan->hardwareVoice->GetSlot() == slot )
			{
				owner = emitter;
				return chan;
			}
		}
	}
	return NULL;
}

static void DistanceSwitch_Observe( void* ctx, const sndMixFrame_t& frame )
{
	( void )ctx;
	const idSoundWorldLocal* w = soundSystemLocal.currentSoundWorld;
	const int law = ( w != NULL ) ? w->distanceLaw : 0;
	const unsigned int serial = ( w != NULL ) ? w->distanceLawSerial : 0;
	const unsigned char endpoint = ( law != SND_DISTANCE_MODE_STOCK ) ? SND_VOICE_LAW_ENERGY : SND_VOICE_LAW_STOCK;
	if( distanceSwitchSeen > 0 && serial != distanceSwitchSerial )
	{
		distanceSwitchAt = frame.sequence;
		distanceSwitchConsumed = 0;
	}
	int playing = 0, energy = 0, starts = 0, replaced = 0, stops = 0, held = 0, heldLatch = 0, details = 0;
	for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
	{
		const sndVoiceCmd_t& c = frame.voices[i];
		distanceSwitchSlot_t& last = distanceSwitchLast[i];
		playing += ( c.state == SND_VOICE_PLAY ) ? 1 : 0;
		energy += ( c.state == SND_VOICE_PLAY && c.lawEndpoint == SND_VOICE_LAW_ENERGY ) ? 1 : 0;
		const bool tagged = c.lawEndpoint == endpoint && c.lawSerial == serial;
		const bool start = distanceSwitchSeen > 0 && c.state == SND_VOICE_PLAY && c.generation != last.generation;
		const bool replace = start && last.state != SND_VOICE_OFF;	// both generations compared: the old one ends here
		const bool stop = distanceSwitchSeen > 0 && c.state == SND_VOICE_OFF && last.state != SND_VOICE_OFF &&
						  c.generation == last.generation;
		if( start || stop )
		{
			distanceSwitchTagged++;
			distanceSwitchWrong += tagged ? 0 : 1;
			starts += start ? 1 : 0;
			replaced += replace ? 1 : 0;
			stops += stop ? 1 : 0;
			//puncho - DL8a r2 (AXDL8A-2): the holder named on the line; a start kept to be followed to its consumption, and
			// its line printed past the 16 (the world's channels searched only for a line printed or a start kept)
			const bool follow = start && distanceSwitchFollowed < DISTANCE_SWITCH_STARTS;
			const bool print = follow || details < 16;
			const idSoundEmitterLocal* owner = NULL;
			const idSoundChannel* holder = print ? DistanceSwitch_Holder( w, i, owner ) : NULL;
			if( follow )
			{
				distanceSwitchStart_t& f = distanceSwitchFollow[distanceSwitchFollowed++];
				f.publication = frame.sequence;
				f.generation = c.generation;
				f.slot = i;
				f.emitter = ( owner != NULL ) ? owner->index : -1;
				f.resolved = false;
			}
			details++;
			if( print )
			{
				idLib::Printf( "  slot %d: %s generation %u, pair %u/%u (was %u/%u)%s dry %.4f, %s\n", i, !start ? "stop" : replace ?
							   va( "start (replacing generation %u)", last.generation ) : "start", c.generation, c.lawEndpoint,
							   c.lawSerial, last.lawEndpoint, last.lawSerial, tagged ? "" : " NOT the latch", c.dryGain,
							   ( holder == NULL || owner == NULL ) ? "held by no channel" : va( "emitter %d channel %d %s at ( %.0f %.0f %.0f )",
									   owner->index, holder->logicalChannel, ( holder->soundShader != NULL ) ? holder->soundShader->GetName() :
									   "<no shader>", owner->origin.x, owner->origin.y, owner->origin.z ) );
			}
		}
		else if( distanceSwitchSeen > 0 && c.state != SND_VOICE_OFF && c.generation == last.generation )
		{
			held++;
			heldLatch += tagged ? 1 : 0;
		}
		last.generation = c.generation;
		last.lawSerial = c.lawSerial;
		last.state = c.state;
		last.lawEndpoint = c.lawEndpoint;
	}
	distanceSwitchStarts += starts;
	distanceSwitchStops += stops;
	distanceSwitchReplaced += replaced;
	distanceSwitchStalePubs += ( held > heldLatch ) ? 1 : 0;
	distanceSwitchStaleRun = ( held > heldLatch ) ? distanceSwitchStaleRun + 1 : 0;
	distanceSwitchStaleMax = Max( distanceSwitchStaleMax, distanceSwitchStaleRun );
	idLib::Printf( "DL7 switch: publication %llu (latch law %d serial %u): playing %d (energy pair %d), starts %d (%d replacing a "
				   "generation in their slot), stops %d, held %d (%d with the latch, %d keep an older pair)\n", frame.sequence, law, serial,
				   playing, energy, starts, replaced, stops, held, heldLatch, held - heldLatch );
	// the newest status the sink returned, once a sequence
	const sndMixStatus_t& status = soundSystemLocal.hardware.GetStatus();
	if( status.sequence != distanceSwitchStatus )
	{
		const unsigned long long previous = distanceSwitchStatus;
		distanceSwitchStatus = status.sequence;
		int adopted = 0, adoptedLatch = 0, released = 0, mixed = 0;
		int flags[5] = { 0, 0, 0, 0, 0 };
		for( int i = 0; i < SND_MIX_MAX_VOICES; i++ )
		{
			adopted += ( status.law[i].endpoint == SND_VOICE_LAW_ENERGY ) ? 1 : 0;
			adoptedLatch += ( status.law[i].serial == serial && status.law[i].endpoint == endpoint ) ? 1 : 0;
			mixed += status.voices[i].playing ? 1 : 0;
			const unsigned char r = status.law[i].release;
			released += ( r != 0 ) ? 1 : 0;
			for( int b = 0; b < 5; b++ )
			{
				flags[b] += ( r & ( 1 << b ) ) ? 1 : 0;
			}
			if( r != 0 && released <= 16 )
			{
				idLib::Printf( "  consumed slot %d: release flags %d (reflected 1: a reuse, a lost loop or the outgoing stream's cut; stop 2; "
							   "window 4; EOF join 8; declick 16: the outgoing stream's cut), pair %u/%u, generation %u %s\n", i, r,
							   status.law[i].endpoint, status.law[i].serial, status.voices[i].generation,
							   status.voices[i].playing ? "playing" : "silent" );
			}
		}
		const char* consumed = "";
		if( distanceSwitchAt != 0 && distanceSwitchConsumed == 0 && status.sequence >= distanceSwitchAt )
		{
			distanceSwitchConsumed = ( status.sequence == distanceSwitchAt ) ? 1 : 2;
			consumed = ( distanceSwitchConsumed == 1 ) ? va( "; the switch's publication %llu consumed in this block", distanceSwitchAt ) :
					   va( "; the switch's publication %llu not seen consumed (the newest status went from %llu to %llu): unobserved",
						   distanceSwitchAt, previous, status.sequence );
		}
		idLib::Printf( "DL7 switch: consumed %llu (block %u): %d voices played, %d slots adopted the energy pair, %d the latch's pair; "
					   "releases %d (reflected %d, stop %d, window %d, EOF join %d, declick %d)%s\n", status.sequence, status.blocks, mixed,
					   adopted, adoptedLatch, released, flags[0], flags[1], flags[2], flags[3], flags[4], consumed );
		//puncho - DL8a r2 (AXDL8A-2): each start traced and not yet resolved, at the first status at or past its publication
		for( int k = 0; k < distanceSwitchFollowed; k++ )
		{
			distanceSwitchStart_t& f = distanceSwitchFollow[k];
			if( f.resolved || status.sequence < f.publication )
			{
				continue;
			}
			f.resolved = true;
			const sndMixVoiceStatus_t& v = status.voices[f.slot];
			if( v.generation == f.generation )
			{
				idLib::Printf( "DL7 switch: start consumed: slot %d generation %u emitter %d (publication %llu) in status %llu (block %u), "
							   "%s, rms %.6g\n", f.slot, f.generation, f.emitter, f.publication, status.sequence, status.blocks,
							   v.playing ? "playing" : "silent", v.rms );
			}
			else
			{
				idLib::Printf( "DL7 switch: start not seen consumed: slot %d generation %u emitter %d (publication %llu); status %llu (block "
							   "%u) holds generation %u: unobserved\n", f.slot, f.generation, f.emitter, f.publication, status.sequence,
							   status.blocks, v.generation );
			}
		}
	}
	distanceSwitchSerial = serial;
	distanceSwitchSeen++;
	if( --distanceSwitchLeft <= 0 )
	{
		const char* verdict = ( distanceSwitchTagged == 0 ) ? "UNPROVEN (no start or stop traced)" : ( distanceSwitchWrong != 0 ) ?
							  va( "FAIL (%d not)", distanceSwitchWrong ) : ( distanceSwitchStaleMax >= 2 ) ?
							  va( "FAIL (held voices kept an older pair %d publications in a row)", distanceSwitchStaleMax ) : "PASS";
		idLib::Printf( "DL7 switch: done, %d publications: %d starts (%d replacing a generation in their slot) and %d stops, each with "
					   "its world's latch; held voices with an older pair in %d publications (%d in a row at most); the switch's "
					   "publication %s: %s\n", distanceSwitchSeen, distanceSwitchStarts, distanceSwitchReplaced, distanceSwitchStops,
					   distanceSwitchStalePubs, distanceSwitchStaleMax, ( distanceSwitchAt == 0 ) ? "none (no switch traced)" :
					   ( distanceSwitchConsumed == 1 ) ? va( "%llu consumed in its block", distanceSwitchAt ) : ( distanceSwitchConsumed == 2 ) ?
					   va( "%llu unobserved", distanceSwitchAt ) : va( "%llu not yet consumed", distanceSwitchAt ), verdict );
		//puncho - DL8a r2 (AXDL8A-2): a start whose publication no status reached before the trace ended
		for( int k = 0; k < distanceSwitchFollowed; k++ )
		{
			const distanceSwitchStart_t& f = distanceSwitchFollow[k];
			if( !f.resolved )
			{
				idLib::Printf( "DL7 switch: start not resolved: slot %d generation %u emitter %d (publication %llu): the trace ended first\n",
							   f.slot, f.generation, f.emitter, f.publication );
			}
		}
		Mixer_SetFrameObserver( NULL, NULL );
	}
}

// the one-pole z += c( x - z )'s loss in dB at hz; 0 for c at or above 1
static double DistanceSwitch_PoleLoss( const double c, const double hz )
{
	if( !( c < 1.0 ) )
	{
		return 0.0;
	}
	const double k = 1.0 - cos( 2.0 * idMath::PI * hz / ( double )SND_MIX_SAMPLE_RATE );
	return -20.0 * log10( c / sqrt( c * c + 2.0 * ( 1.0 - c ) * k ) );
}

//puncho - DL8a (AXDL7-6): each voice's air against an expectation derived here, apart from what H1 supplied: the law,
// s_distanceAir, the dry's path (d, or an occluded channel's route never below d; none without one) and the near distance
// give ell = min( 6, .105291 ( p - r ) ), and R-DL-12's fit from the stock pole gives the expected command pole; H1's ell,
// the command's pole and the loss it adds at 8 kHz must each meet them. A coupled-only voice whose dry route failed takes
// the room route's air (AXDL7-2), which this check cannot read without a pick that writes the flood: SKIP, dltest air's.
// With a shader named, a voice of it must be listed
static void DistanceSwitch_Air( const idSoundWorldLocal* w, const char* named )
{
	int listed = 0, fails = 0, skips = 0, namedSeen = 0;
	const bool airOn = s_distanceAir.GetInteger() != 0;
	const bool energyLaw = ( w->distanceLaw == SND_DISTANCE_MODE_ENERGY );
	const double k = 1.0 - cos( 2.0 * idMath::PI * 8000.0 / ( double )SND_MIX_SAMPLE_RATE );
	for( int e = 0; e < w->emitters.Num(); e++ )
	{
		const idSoundEmitterLocal* emitter = w->emitters[e];
		for( int i = 0; i < emitter->channels.Num(); i++ )
		{
			const idSoundChannel* chan = emitter->channels[i];
			const bool global = ( chan->parms.soundShaderFlags & SSF_GLOBAL ) != 0;
			if( chan->hardwareVoice == NULL || !chan->hardwareVoice->HasStarted() || global || emitter->emitterId == w->listener.id )
			{
				continue;
			}
			const bool occluded = ( chan->parms.soundShaderFlags & SSF_NO_OCCLUSION ) == 0;
			const double d = emitter->directDistance;
			bool path = SndDistance_FiniteD( d ) && d >= 0.0;
			double p = d;
			if( occluded )
			{
				path = path && !chan->routeNoPath && SndDistance_FiniteD( chan->routeM ) && chan->routeM >= 0.0;
				p = Max( d, ( double )chan->routeM );
			}
			const double r = chan->distance.nearM;
			const double expected = ( airOn && energyLaw && path && SndDistance_FiniteD( r ) && r > 0.0 ) ?
									Min( 6.0, 0.105291 * Max( 0.0, p - r ) ) : 0.0;
			const double ell = chan->hardwareVoice->GetAirLossDb();
			const float stock = SoundFilterFrequency( 1000.0f / Max( 0.01f, chan->hardwareVoice->GetLastOcclusion() ),
								( float )SND_MIX_SAMPLE_RATE );
			const sndVoiceCmd_t& command = chan->hardwareVoice->GetCommand();
			const float coef = command.filterCoef;
			double pole = stock;
			if( expected > 0.0 && stock > 0.0f )
			{
				const double c = Min( ( double )stock, 1.0 );
				const double h = c * pow( 10.0, -expected / 20.0 ) / sqrt( c * c + 2.0 * ( 1.0 - c ) * k );
				const double fit = 2.0 / ( 1.0 + sqrt( 1.0 + 2.0 * ( 1.0 / ( h * h ) - 1.0 ) / k ) );
				pole = ( fit > 0.0 ) ? Min( fit, c ) : 0.0;
			}
			const double added = DistanceSwitch_PoleLoss( coef, 8000.0 ) - DistanceSwitch_PoleLoss( stock, 8000.0 );
			const bool coupledOnly = !path && command.dryGain == 0.0f && command.coupledGain > 0.0f;
			const bool pass = fabs( ell - expected ) <= 0.002 && fabs( ( double )coef - pole ) <= 1e-5 &&
							  ( ( expected > 0.0 ) ? fabs( added - expected ) <= 0.002 : coef == stock );
			const char* shader = ( chan->soundShader != NULL ) ? chan->soundShader->GetName() : "<no shader>";
			namedSeen += ( named != NULL && idStr::Icmp( shader, named ) == 0 ) ? 1 : 0;
			fails += ( !coupledOnly && !pass ) ? 1 : 0;
			skips += coupledOnly ? 1 : 0;
			idLib::Printf( "DL7 air: %s emitter %d channel %d: d %.3f p %.3f (%s) r %.3f ell %.4f dB expected %.4f, pole stock %.6f "
						   "command %.6f expected %.6f, loss 1/4/8 kHz %.3f/%.3f/%.3f dB (stock %.3f/%.3f/%.3f), added at 8 kHz %.4f: %s\n",
						   shader, emitter->index, chan->logicalChannel, d, p, path ? "valid" : "no path", r, ell, expected, stock, coef, pole,
						   DistanceSwitch_PoleLoss( coef, 1000.0 ), DistanceSwitch_PoleLoss( coef, 4000.0 ), DistanceSwitch_PoleLoss( coef, 8000.0 ),
						   DistanceSwitch_PoleLoss( stock, 1000.0 ), DistanceSwitch_PoleLoss( stock, 4000.0 ), DistanceSwitch_PoleLoss( stock, 8000.0 ),
						   added, coupledOnly ? "SKIP (a coupled-only voice: the room route's air, dltest air)" : pass ? "PASS" : "FAIL" );
			listed++;
		}
	}
	const bool absent = ( named != NULL && namedSeen == 0 );
	idLib::Printf( "DL7 air: s_distanceAir %d, law %d: %d voices, %d FAIL, %d SKIP%s\n", s_distanceAir.GetInteger(), w->distanceLaw,
				   listed, fails + ( absent ? 1 : 0 ), skips, ( named == NULL ) ? "" : absent ?
				   va( "; FAIL: no voice of %s listed", named ) : va( "; %s listed: %d", named, namedSeen ) );
}

CONSOLE_COMMAND( s_distanceSwitch, "trace a law switch through the next [publications] (default 8, at most 64); air [shader]: each voice's air", NULL )
{
	idSoundWorldLocal* w = soundSystemLocal.currentSoundWorld;
	if( w == NULL )
	{
		idLib::Printf( "s_distanceSwitch: no playing sound world\n" );
		return;
	}
	if( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "air" ) == 0 )
	{
		DistanceSwitch_Air( w, ( args.Argc() > 2 ) ? args.Argv( 2 ) : NULL );	//puncho - DL8a (AXDL7-6): [shader]
		return;
	}
	distanceSwitchLeft = ( args.Argc() > 1 ) ? idMath::ClampInt( 1, 64, atoi( args.Argv( 1 ) ) ) : 8;
	distanceSwitchSeen = 0;
	distanceSwitchSerial = w->distanceLawSerial;
	distanceSwitchAt = 0;
	distanceSwitchStatus = 0;
	distanceSwitchTagged = 0;
	distanceSwitchWrong = 0;
	distanceSwitchStarts = distanceSwitchStops = distanceSwitchReplaced = 0;	//puncho - DL8a (AXDL7-5)
	distanceSwitchStalePubs = distanceSwitchStaleRun = distanceSwitchStaleMax = distanceSwitchConsumed = 0;
	distanceSwitchFollowed = 0;	//puncho - DL8a r2 (AXDL8A-2)
	idLib::Printf( "DL7 switch: tracing %d publications, latch law %d serial %u, s_distanceLaw %d\n", distanceSwitchLeft, w->distanceLaw,
				   w->distanceLawSerial, s_distanceLaw.GetInteger() );
	Mixer_SetFrameObserver( DistanceSwitch_Observe, NULL );
}
//puncho end
#endif
