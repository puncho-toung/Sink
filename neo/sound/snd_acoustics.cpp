//puncho - SB3 (R-SB3-1 to R-SB3-7, R-SB3-10, R-SB3-15, R-SB3-30, R-SB3-34; SB3-W: R-SB3-8, R-SB3-9, R-SB3-33, R-SB3-25 to R-SB3-27): the per-map gate of the baked acoustics
#include "precompiled.h"
#pragma hdrstop

#include "snd_local.h"
#include "snd_acoustics.h"
#include "../tools/compilers/dmap/acoustic_shared.h"	//puncho - SB3-W: the working-tree checks repeat dmap's record CRCs and script walk
#include "snd_occlusion.h"	//puncho - SA3-E (DR-193): the map hooks

/*
===============================================================================

	A map with no bake pays, per load, six NULL tests (ReleaseAcousticsLoad at step 0 and at the exit), the cvar read,
	one missed OpenFileRead and one console line; at map shutdown one virtual call and four NULL tests (three of them
	ReleaseAcousticsLoad's). Everything else here runs only once a .sndbake has been found.

===============================================================================
*/

// R-SB3-10: read once per load and once per update of a world that holds a bake; not network-synced, nothing saved
idCVar s_acoustics( "s_acoustics", "1", CVAR_INTEGER | CVAR_ARCHIVE, "baked room acoustics: 0 off, 1 on, 2 on and every off line but 's_acoustics 0' a warning; a change takes effect at once, in the same map", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );

//puncho - SB3-T: neither tool is archived or network-synced (R-SB3-16, R-SB3-18)
//puncho - PB1: bit 32, each probe in its room's colour and each room's id at its centroid
//puncho - PB3: and the doorways between rooms (BAK_ROOM_OPENINGS) in white
//puncho - TE2: bit 64, the listener's probe's traced echoes (BAK_PROBE_ECHOES): reflection points, joined, with the delay
idCVar s_acousticsShow( "s_acousticsShow", "0", CVAR_INTEGER, "draw baked acoustics: 1 probes, 2 cells, 4 zones, 8 doors, 16 plugs, 32 rooms and openings, 64 the listener probe's echoes" );
idCVar s_acousticsLog( "s_acousticsLog", "", 0, "write acousticslog/<plain name>.csv under fs_savepath; empty closes the log" );

static const int SND_ACOUSTICS_READ_CHUNK = 1024 * 1024;	// step 6 reads the block in 1 MB pieces, the pacifier between

//puncho start - SB3-T (R-SB3-18, R-SB3-31, DR-209, DR-210, DR-211): main-thread diagnostic log
static const int ACOUSTICS_LOG_BUFFER_SIZE = 64 * 1024;
static char* acousticsLogBuffer = NULL;
static int acousticsLogUsed = 0;
static uint64 acousticsLogFrame = 0;	// DR-211: next F row's number, used only while the file is open
static uint64 acousticsLogLastFlushUs = 0;
static char acousticsLogName[128];

// No pointer to a channel, voice or bake survives L1. The world pointer is compared only, never dereferenced.
struct acousticsLogWorld_t
{
	const idSoundWorldLocal*	world;
	float					dtMs;
	float					pos[3];
	int						ms;
	int						gate;
	int						cutReasons;
	int						held;
	int						area;
	bool					updated;
	bool					portalStatesChanged;	//puncho - SB3-T (TL8-1): this L1's flag, consumed with its F row
};
static acousticsLogWorld_t acousticsLogSnapshot = {};

static const char acousticsLogHeaders[] =
	"F,frame,ms,worldUpdated,dtMs,gate,cutReasons,held,lx,ly,lz,area,r_tickMs,r_dtMs,r_cut,r_held,r_area,r_areasVisited,r_cellsRead,r_probesWeighted,r_weightSum,r_floorWeight,r_target0,r_target1,r_target2,r_target3,r_target4,r_smoothed0,r_smoothed1,r_smoothed2,r_smoothed3,r_smoothed4,r_zone,r_candidate,r_dwellMs,r_pendingZone,r_fadeProgress,r_draining,r_voicesWithBus,portalStatesChanged\n"
	"S,frame,submix,state,bus,return,enabled,WetDryMix,ReflectionsDelay,ReverbDelay,RearDelay,SideDelay,PositionLeft,PositionRight,PositionMatrixLeft,PositionMatrixRight,EarlyDiffusion,LateDiffusion,LowEQGain,LowEQCutoff,HighEQGain,HighEQCutoff,RoomFilterFreq,RoomFilterMain,RoomFilterHF,ReflectionsGain,ReverbGain,DecayTime,Density,RoomSize,DisableLateField\n"
	"V,frame,emitter,channel,shader,attenTgt,attenDb,occTgt,occ,held,volumeDb,gain,offTx,offTy,offTz,offX,offY,offZ,portalLossDb,portalOcclusion,routes,occFlags,loss0,loss1,loss2,reverbSend\n";

// A full buffer costs one Write, without a per-row file flush. Clearing used before the Write also prevents a
// short write from being retried by Close and duplicating the prefix the file may already have accepted.
static bool AcousticsLog_WriteBuffer()
{
	if( acousticsLogUsed == 0 )
	{
		return true;
	}
	const int bytes = acousticsLogUsed;
	acousticsLogUsed = 0;
	if( soundSystemLocal.acousticsLog->Write( acousticsLogBuffer, bytes ) != bytes )
	{
		idLib::Warning( "s_acousticsLog: writing acousticslog/%s.csv failed; the log is off", acousticsLogName );
		s_acousticsLog.SetString( "" );
		return false;
	}
	return true;
}

void AcousticsLog_Close()
{
	if( soundSystemLocal.acousticsLog == NULL && acousticsLogBuffer == NULL )	//puncho - SB3-T (OP8-2 (a))
	{
		return;
	}
	if( soundSystemLocal.acousticsLog != NULL )
	{
		AcousticsLog_WriteBuffer();
		soundSystemLocal.acousticsLog->Flush();
		fileSystem->CloseFile( soundSystemLocal.acousticsLog );
		soundSystemLocal.acousticsLog = NULL;
	}
	Mem_Free( acousticsLogBuffer );
	acousticsLogBuffer = NULL;
	acousticsLogUsed = 0;
	acousticsLogFrame = 0;
	acousticsLogLastFlushUs = 0;
	acousticsLogName[0] = '\0';
	memset( &acousticsLogSnapshot, 0, sizeof( acousticsLogSnapshot ) );
	soundSystemLocal.acousticsLogWorld = NULL;
}

static bool AcousticsLog_AppendRow( const char* row, int bytes )
{
	assert( bytes >= 0 && bytes <= ACOUSTICS_LOG_BUFFER_SIZE );
	if( bytes > ACOUSTICS_LOG_BUFFER_SIZE - acousticsLogUsed )
	{
		if( !AcousticsLog_WriteBuffer() )
		{
			AcousticsLog_Close();
			return false;
		}
	}
	memcpy( acousticsLogBuffer + acousticsLogUsed, row, bytes );
	acousticsLogUsed += bytes;
	return true;
}

//puncho - SB3-T (OP8-1): keep the list's count out of Update's hardware-loop register allocation
void idSoundWorldLocal::AcousticsLog_World( const idStaticList< idActiveChannel, MAX_HARDWARE_VOICES >& channels, int currentTime ) const
{
	// Render owns opening, switching and closing. A cvar edit before this update must not append orphan V rows to
	// the old file; the first Render with the new name will publish the world for the following update (D-8).
	if( soundSystemLocal.acousticsLog == NULL || soundSystemLocal.acousticsGameWorld != this
			|| idStr::Cmp( s_acousticsLog.GetString(), acousticsLogName ) != 0 )
	{
		return;
	}
	acousticsLogSnapshot.world = this;
	acousticsLogSnapshot.ms = currentTime;
	acousticsLogSnapshot.dtMs = updateDtMs;
	acousticsLogSnapshot.cutReasons = listenerCutReasons;
	acousticsLogSnapshot.gate = acoustics == NULL ? 0 : ( acoustics->IsArmed() ? 2 : 1 );
	acousticsLogSnapshot.portalStatesChanged = acousticsLogSnapshot.gate == 2 && acoustics->PortalStatesChanged();	//puncho - SB3-T (TL8-1)
	for( int k = 0; k < 3; k++ )
	{
		acousticsLogSnapshot.pos[k] = listener.pos[k];
	}
	if( acousticsLogSnapshot.gate == 2 )
	{
		acousticsLogSnapshot.held = listenerAreaHeld ? 1 : 0;
		acousticsLogSnapshot.area = listener.area;
	}
	acousticsLogSnapshot.updated = true;

	// A canonical decl name is shorter than MAX_STRING_CHARS (DeclManager's canonicalName). Even doubling every
	// quote leaves room for all 25 separators and the round-trip float spellings in this fixed 4 KB row.
	char row[4096];
	for( int i = 0; i < channels.Num(); i++ )
	{
		const idSoundChannel* chan = channels[i].channel;
		const idSoundEmitterLocal* emitter = chan->emitter;
		const idSoundWorldLocal* world = emitter->soundWorld;
		const char* shader = chan->soundShader->GetName();
		if( idStr::Length( shader ) >= MAX_STRING_CHARS )
		{
			idLib::Warning( "s_acousticsLog: shader name exceeds the decl name bound; the log is off" );
			s_acousticsLog.SetString( "" );
			AcousticsLog_Close();
			return;
		}
		// DR-211: Render appends the F row with this same number, then advances it.
		int bytes = idStr::snPrintf( row, sizeof( row ), "V,%llu,%d,%d,\"", ( unsigned long long )acousticsLogFrame, emitter->index, chan->logicalChannel );
		for( const char* p = shader; *p != '\0'; p++ )
		{
			if( *p == '"' )
			{
				row[bytes++] = '"';
			}
			row[bytes++] = *p;
		}
		row[bytes++] = '"';
		const char* held = acousticsLogSnapshot.gate == 2 ? ( world->listenerAreaHeld ? "1" : "0" ) : "";
		bytes += idStr::snPrintf( row + bytes, ( int )sizeof( row ) - bytes, ",%.9g,%.9g,%.9g,%.9g,%s,%.9g,",
								 chan->excessTargetDB, chan->excessDB.value, chan->occTarget, chan->occlusion.value, held, chan->volumeDB );
		if( chan->hardwareVoice != NULL )
		{
			bytes += idStr::snPrintf( row + bytes, ( int )sizeof( row ) - bytes, "%.9g", chan->hardwareVoice->GetGain() );
		}
		// DR-211: the same target and tests as E6's UpdateHardware, including its zero for omni channels.
		const bool global = ( chan->parms.soundShaderFlags & SSF_GLOBAL ) != 0;
		const bool omni = ( chan->parms.soundShaderFlags & SSF_OMNIDIRECTIONAL ) != 0;
		const bool emitterIsListener = emitter->emitterId == world->listener.id;
		const bool occluded = !global && !emitterIsListener && ( chan->parms.soundShaderFlags & SSF_NO_OCCLUSION ) == 0;
		const idVec3 target = ( occluded && !omni ) ? ( emitter->spatializedOrigin - emitter->origin ) : vec3_zero;
		bytes += idStr::snPrintf( row + bytes, ( int )sizeof( row ) - bytes, ",%.9g,%.9g,%.9g", target.x, target.y, target.z );
		bytes += idStr::snPrintf( row + bytes, ( int )sizeof( row ) - bytes, ",%.9g,%.9g,%.9g,%.9g,%.9g",
								 chan->panOffset[0].value, chan->panOffset[1].value, chan->panOffset[2].value,
								 emitter->portalLossDb, emitter->portalOcclusion );
		sndOccLogVoice_t record;
		// D-51 / DR-209: this emitter record repeats on every channel, including global and SSF_NO_OCCLUSION.
		if( world->occlusion != NULL && world->occlusion->GetLogVoice( emitter, record ) )
		{
			bytes += idStr::snPrintf( row + bytes, ( int )sizeof( row ) - bytes, ",%u,%u,%.9g,%.9g,%.9g",
									 ( unsigned int )record.numRoutes, ( unsigned int )record.flags, record.lossDb[0], record.lossDb[1], record.lossDb[2] );
		}
		else
		{
			memcpy( row + bytes, ",,,,,", 5 );
			bytes += 5;
		}
		row[bytes++] = ',';
		if( chan->hardwareVoice != NULL )
		{
			bytes += idStr::snPrintf( row + bytes, ( int )sizeof( row ) - bytes, "%.9g", chan->hardwareVoice->GetReverbSend() );
		}
		row[bytes++] = '\n';
		if( !AcousticsLog_AppendRow( row, bytes ) )
		{
			return;
		}
	}
}

void AcousticsLog_Frame()
{
	const char* name = s_acousticsLog.GetString();
	if( name[0] == '\0' )
	{
		AcousticsLog_Close();
		return;
	}
	if( soundSystemLocal.acousticsLog != NULL && idStr::Cmp( name, acousticsLogName ) != 0 )
	{
		AcousticsLog_Close();
		// A failed final write clears the cvar and may invalidate the previous string pointer.
		name = s_acousticsLog.GetString();
		if( name[0] == '\0' )
		{
			return;
		}
	}
	const uint64 nowUs = Sys_Microseconds();
	if( soundSystemLocal.acousticsLog == NULL )
	{
		if( !ValidDiagnosticName( name ) )
		{
			idLib::Warning( "s_acousticsLog requires a plain name" );
			s_acousticsLog.SetString( "" );
			AcousticsLog_Close();
			return;
		}
		char path[160];
		idStr::snPrintf( path, sizeof( path ), "acousticslog/%s.csv", name );
		//puncho - DR-216: OpenFileAppend now appends on every platform.
		soundSystemLocal.acousticsLog = fileSystem->OpenFileAppend( path, false, "fs_savepath" );
		if( soundSystemLocal.acousticsLog == NULL )
		{
			idLib::Warning( "s_acousticsLog: could not open %s", path );
			s_acousticsLog.SetString( "" );
			AcousticsLog_Close();
			return;
		}
		acousticsLogBuffer = ( char* )Mem_Alloc( ACOUSTICS_LOG_BUFFER_SIZE, TAG_AUDIO );
		if( acousticsLogBuffer == NULL )
		{
			idLib::Warning( "s_acousticsLog: could not allocate the 64 KB buffer" );
			s_acousticsLog.SetString( "" );
			AcousticsLog_Close();
			return;
		}
		idStr::Copynz( acousticsLogName, name, sizeof( acousticsLogName ) );
		acousticsLogFrame = 0;
		acousticsLogLastFlushUs = nowUs;
		//puncho - SB3-T (TL8-4): every open starts a new header block before frame numbering restarts at 0.
		AcousticsLog_AppendRow( acousticsLogHeaders, ( int )sizeof( acousticsLogHeaders ) - 1 );
	}

	// D-8: only Render publishes the world. The destructor's NULL also invalidates a snapshot if an address is
	// reused before the next Render. No stale world pointer is dereferenced here.
	if( soundSystemLocal.acousticsLogWorld != soundSystemLocal.acousticsGameWorld )
	{
		memset( &acousticsLogSnapshot, 0, sizeof( acousticsLogSnapshot ) );
	}
	soundSystemLocal.acousticsLogWorld = soundSystemLocal.acousticsGameWorld;
	const idSoundWorldLocal* world = soundSystemLocal.acousticsLogWorld;
	const idSoundAcoustics* acoustics = world != NULL ? world->acoustics : NULL;
	const int gate = acoustics == NULL ? 0 : ( acoustics->IsArmed() ? 2 : 1 );
	char row[512];
	int bytes;
	// DR-211: ms is the last L1's emitter time, retained with the other stashed values when no update ran.
	// Recheck the live gate to mask area/held after an unload; paused rows keep the snapshot with worldUpdated 0.
	if( world != NULL && acousticsLogSnapshot.world == world )
	{
		char area[16] = "";
		const char* held = "";
		if( gate == 2 && acousticsLogSnapshot.gate == 2 )
		{
			idStr::snPrintf( area, sizeof( area ), "%d", acousticsLogSnapshot.area );
			held = acousticsLogSnapshot.held ? "1" : "0";
		}
		bytes = idStr::snPrintf( row, sizeof( row ), "F,%llu,%d,%d,%.9g,%d,%d,%s,%.9g,%.9g,%.9g,%s",
							   ( unsigned long long )acousticsLogFrame, acousticsLogSnapshot.ms,
							   acousticsLogSnapshot.updated ? 1 : 0, acousticsLogSnapshot.dtMs, gate, acousticsLogSnapshot.cutReasons, held,
							   acousticsLogSnapshot.pos[0], acousticsLogSnapshot.pos[1], acousticsLogSnapshot.pos[2], area );
	}
	else
	{
		// The opening Render (or a newly selected world) has not seen L1 yet; there is no world snapshot to invent.
		bytes = idStr::snPrintf( row, sizeof( row ), "F,%llu,,0,,%d,,,,,,", ( unsigned long long )acousticsLogFrame, gate );
	}
	// STAND-IN SB4-Z / DR-209: exactly 27 empty reverbLogFrame_t columns, tickMs through voicesWithBus. submix[]
	// belongs to the S rows, whose condition and values are also unavailable until SB4-Z. No S row is emitted yet.
	for( int c = 0; c < 27; c++ )
	{
		row[bytes++] = ',';
	}
	//puncho - SB3-T (TL8-1): no new portal-change event on opening, paused or otherwise unupdated rows.
	bytes += idStr::snPrintf( row + bytes, ( int )sizeof( row ) - bytes, ",%d\n",
							 world != NULL && acousticsLogSnapshot.world == world && acousticsLogSnapshot.updated && acousticsLogSnapshot.portalStatesChanged ? 1 : 0 );
	if( !AcousticsLog_AppendRow( row, bytes ) )
	{
		return;
	}
	acousticsLogFrame++;
	acousticsLogSnapshot.updated = false;
	if( nowUs - acousticsLogLastFlushUs >= 1000000 )
	{
		if( !AcousticsLog_WriteBuffer() )
		{
			AcousticsLog_Close();
			return;
		}
		soundSystemLocal.acousticsLog->Flush();
		acousticsLogLastFlushUs = nowUs;
	}
}
//puncho end

//puncho start - SB3-T (R-SB3-17): command and the s_showVoices marker, no per-frame work while off
const char* idSoundWorldLocal::AcousticsState() const
{
	// The stored line also names the map. Keep the loader's complete stale-record explanation.
	const char* state = strstr( acousticsLine, " off (" );
	if( state == NULL )
	{
		state = strstr( acousticsLine, " on (" );
	}
	return ( state != NULL ) ? state + 1 : "off (no map)";
}

static void SndAcoustics_PrintReverb( const sndReverb_t& r )
{
	common->Printf( " decayTime %.6g %.6g %.6g earlyDb %.6g lateDb %.6g preDelay %.6g lateDelay %.6g roomSize %.6g\n",
					r.decayTime[0], r.decayTime[1], r.decayTime[2], r.earlyDb, r.lateDb, r.preDelay, r.lateDelay, r.roomSize );
}

void idSoundWorldLocal::ListAcoustics( const idCmdArgs& args ) const
{
	common->Printf( "%s\n", acousticsLine[0] != '\0' ? acousticsLine : "acoustics: off (no map)" );
#if defined( USE_SOUND_MIXER )
	idSoundOcclusion::ListWallRays( *this ); //puncho - W1-R: also prints zero counts without a bake.
#endif
	if( acoustics == NULL )
	{
		return;
	}
	const idSoundAcoustics& a = *acoustics;
	const sndFileHeader_t& h = a.GetHeader();
	//puncho: R1b2a (SL1R-4): block, the bytes the load holds (in the off engine, to the end of BAK_STRINGS)
	common->Printf( "armed %d file %s.sndbake step1Bytes %u block %d length %llu\n", a.IsArmed() ? 1 : 0, a.GetMapName(), h.step1Bytes,
					a.blockBytes, ( unsigned long long )SND_HEADER_SIZE + h.payloadSize );
	common->Printf( "magic 0x%08x version %u compileId 0x%016llx mapGeometryCRC 0x%08x\n", h.magic, h.version,
					( unsigned long long )h.compileId, h.mapGeometryCRC );
	common->Printf( "bakerRevision 0x%08x toolVersion 0x%08x numBands %u entityKeysCRC 0x%08x materialHash 0x%08x inputHash 0x%016llx\n",
					h.bakerRevision, h.toolVersion, h.numBands, h.entityKeysCRC, h.materialHash, ( unsigned long long )h.inputHash );
	const sndSettings_t& s = h.settings;
	common->Printf( "settings probeSpacing %d probeSpacingZ %d probeClearance %d sealDoorways %d staticTriBudget %d preset %d\n",
					s.probeSpacing, s.probeSpacingZ, s.probeClearance, s.sealDoorways, s.staticTriBudget, s.preset );
	common->Printf( "settings rays %d bounces %d duration %.6g ambisonicOrder %d diffuseSamples %d irradianceMinDistance %.6g\n",
					s.rays, s.bounces, s.duration, s.ambisonicOrder, s.diffuseSamples, s.irradianceMinDistance );
	common->Printf( "payloadSize %u payloadCRC 0x%08x numSections %u\n", h.payloadSize, h.payloadCRC, h.numSections );
	const sndSection_t* sections = ( const sndSection_t* )( a.block + SND_HEADER_SIZE );
	for( uint32 i = 0; i < h.numSections; i++ )
	{
		common->Printf( "section 0x%x offset %u size %u count %u\n", sections[i].id, sections[i].offset, sections[i].size, sections[i].count );
	}
	common->Printf( "areas %d cells %d probes %d zones %d doors %d strings %d bytes\n",
					a.NumAreas(), a.NumCells(), a.NumProbes(), a.NumZones(), a.NumDoors(), a.doorStringBytes );
	//puncho - PB1: the rooms, a line of their own so the line above keeps its form
	//puncho - PB2a: and the groups beside them (the zone builder's zones; the zones line above counts the records, rooms)
	common->Printf( "rooms %d groups %d probeRooms %d %s\n", a.NumRooms(), a.NumGroups(), a.NumProbeRooms(),
					a.NumRooms() == 0 ? "(none loaded)" : ( ( a.GetRooms()[0].flags & SND_ROOM_BY_RAYS ) != 0 ? "(by rays)" : "(one a zone)" ) );
	//puncho - PB3: the doorways, a line of their own, then one each with "openings" as the argument
	common->Printf( "openings %d\n", a.NumOpenings() );
	//puncho - NPA: the stage A keys, a line of its own only for a bake that has them (a keys-0 bake lists what revision 6 listed):
	// the openings across zones and through doors and how many reads of them play made, the rows and their allocations
	if( a.GetBakeKeys() != NULL )
	{
		const sndBakeKeys_t& keys = *a.GetBakeKeys();
		common->Printf( "stage A keys openingsAll %d openings %d read %d rows %d lines %d allocations %d fitLate %d durationAuto %d field %.6g asked %.6g\n",
						keys.openingsAll, a.NumOpeningsAll(), a.OpeningsAllRead(), keys.useRows, SndAcousticRows_Lines( &a ), SndAcousticRows_Allocations(),
						keys.fitLate, keys.durationAuto, keys.fieldDuration, keys.askedDuration );
	}
	//puncho - NPB: (B) a line of its own, only for a bake with A's cross-zone openings: the place table, the switch as latched, P and
	// the echo room, the room flood's pool on this map, the sounds the trace relabelled, the rows' live allocations
#if defined( USE_SOUND_MIXER )
	if( a.HasOpeningsAll() )
	{
		common->Printf( "place: table %d entries %d bytes; s_acousticPlace %d P %d E %d; room flood most %d labels, %d full; relabelled %d; rows allocations %d\n",
						a.PlaceTableEntries(), a.PlaceTableBytes(), reverb.PlaceOn() ? 1 : 0, reverb.PhysicalZone(), reverb.EchoRoom(),
						( occlusion != NULL ) ? occlusion->RoomFloodMostLabels() : 0, ( occlusion != NULL ) ? occlusion->RoomFloodFull() : 0,
						reverb.placeRelabelled, SndAcousticRows_Allocations() );
	}
#endif
	//puncho - TE2: the echoes, a line of their own
	//puncho - TE7a1: and the section's version and T's bins (version 2)
	common->Printf( "echoes probes %d planes %d taps %d%s version %u bins %d\n", a.NumEchoProbes(), a.NumEchoPlanes(), a.NumEchoTaps(),
					a.NumEchoProbes() == 0 ? " (none loaded)" : "", a.EchoVersion(), a.EchoNumBins() );
	//puncho - PB4 (AXPB2BC-3): a line of its own: the listener's waits behind a blocked segment on this map (L-shaped rooms)
	common->Printf( "room takes: %d waits blocked past 2 s after the dwell, the longest %.0f ms\n", reverb.TakeBlockedWaits(), reverb.TakeBlockedWaitMaxMs() );
	for( int i = 0; i < a.NumOpenings() && idStr::Icmp( args.Argv( 1 ), "openings" ) == 0; i++ )
	{
		const sndBakeOpening_t& o = a.GetOpenings()[i];
		common->Printf( "opening %d rooms %d %d door %d areaM2 %.6g centre %.6g %.6g %.6g normal %.6g %.6g %.6g points %d\n", i, o.roomA, o.roomB, o.door,
						o.areaM2, o.centre[0], o.centre[1], o.centre[2], o.normal[0], o.normal[1], o.normal[2], o.numPoints );
	}
	common->Printf( "graph areas %d portals %d edges %d MaxAreaEdges %d area %d\n",
					a.NumAreas(), a.NumPortals(), a.NumEdges(), a.MaxAreaEdges(), a.MaxAreaEdgesArea() );
	// DR-209: the states, like the log frame, belong to SB4-Z.
	common->Printf( "effect and drain states come with SB4-Z\n" );
	const bool areas = idStr::Icmp( args.Argv( 1 ), "areas" ) == 0;
	const bool zones = idStr::Icmp( args.Argv( 1 ), "zones" ) == 0;
	const bool doors = idStr::Icmp( args.Argv( 1 ), "doors" ) == 0;
	const bool portals = idStr::Icmp( args.Argv( 1 ), "portals" ) == 0;
	for( int d = 0; d < a.NumDoors(); d++ )
	{
		const sndBakeDoor_t& door = a.GetDoors()[d];
		const sndDoorUse_t use = a.GetDoorUse( d );
		common->Printf( "door %d %s %s", d, a.GetDoorName( d ),
						use == SND_DOOR_USED ? "USED" : ( use == SND_DOOR_MISMATCH ? "MISMATCH" : "SHADOWED" ) );
		if( doors )
		{
			common->Printf( " portal %d areas %d %d lossDb %.6g %.6g %.6g", door.portal, door.area0, door.area1,
							door.lossDb[0], door.lossDb[1], door.lossDb[2] );
		}
		common->Printf( "\n" );
	}
	if( areas )
	{
		for( int i = 0; i < a.NumAreas(); i++ )
		{
			const sndBakeArea_t& area = a.GetAreas()[i];
			common->Printf( "area %d zone %d cellMin %d %d %d dims %d %d %d firstCell %d firstProbe %d probeCount %d firstEdge %d numEdges %d",
							i, area.zone, area.cellMin[0], area.cellMin[1], area.cellMin[2], area.dims[0], area.dims[1], area.dims[2],
							area.firstCell, area.firstProbe, area.probeCount, a.GetAreaEdges()[i].firstEdge, a.GetAreaEdges()[i].numEdges );
			SndAcoustics_PrintReverb( area.defaultReverb );
		}
	}
	if( zones )
	{
		for( int z = 0; z < a.NumZones(); z++ )
		{
			common->Printf( "zone %d", z );
			SndAcoustics_PrintReverb( a.GetZones()[z] );
		}
	}
	if( portals )
	{
		for( int i = 0; i < a.NumAreas(); i++ )
		{
			const sndPortalArea_t& area = a.GetAreaEdges()[i];
			for( int e = area.firstEdge; e < area.firstEdge + area.numEdges; e++ )
			{
				const sndPortalEdge_t& edge = a.GetEdges()[e];
				common->Printf( "edge %d area %d otherArea %d portal %d door %d state 0x%x points %d center %.6g %.6g %.6g\n",
								e, i, edge.otherArea, edge.portal, edge.door, ( unsigned int )a.GetPortalStates()[edge.portal],
								edge.w->GetNumPoints(), edge.center.x, edge.center.y, edge.center.z );
			}
		}
	}
}

void ListAcoustics_f( const idCmdArgs& args )
{
	//puncho - SB3-T (TL8-2): usage and hardware counts belong to the command, with or without a loaded bake/world.
	if( args.Argc() > 2 || ( args.Argc() == 2 && idStr::Icmp( args.Argv( 1 ), "areas" ) != 0
			&& idStr::Icmp( args.Argv( 1 ), "zones" ) != 0 && idStr::Icmp( args.Argv( 1 ), "doors" ) != 0
			&& idStr::Icmp( args.Argv( 1 ), "portals" ) != 0 && idStr::Icmp( args.Argv( 1 ), "openings" ) != 0 ) )	//puncho - PB3: openings
	{
		common->Printf( "usage: listAcoustics [areas|zones|doors|portals|openings]\n" );	//puncho - PB3: openings
	}
	const idSoundWorldLocal* world = soundSystemLocal.acousticsGameWorld;
	if( world != NULL )
	{
		world->ListAcoustics( args );
	}
	else
	{
		common->Printf( "acoustics: off (no map)\n" );
	}
	uint32 sourceVoices, submixVoices;
	if( soundSystemLocal.hardware.GetActiveVoiceCounts( sourceVoices, submixVoices ) )
	{
		common->Printf( "ActiveSourceVoiceCount %u ActiveSubmixVoiceCount %u\n", sourceVoices, submixVoices );
	}
	else
	{
		common->Printf( "ActiveSourceVoiceCount unavailable ActiveSubmixVoiceCount unavailable\n" );
	}
	soundSystemLocal.hardware.PrintReverbVoices();
}
//puncho end

//puncho start - SB3-T (R-SB3-16): one lazy mesh cache per bake, and shared drawing budgets per renderer frame
struct sndAcousticsMesh_t
{
	int numVerts;
	int numTris;
	int triOffset;
	int triMatOffset;
	// vertices immediately follow, then triangles and their material/plug flags
};
static sndAcousticsMesh_t acousticsMeshRefused = {};
static int acousticsDrawFrame = -1;
static int acousticsDrawBoxes = 0;
static int acousticsDrawTexts = 0;

// The directory and read scratch belong only to the first bit 16 draw, never Update's stack (D-46).
static sndAcousticsMesh_t* SndAcoustics_ReadMesh( const idSoundAcoustics& acoustics )
{
	idStrStatic< MAX_OSPATH > path = acoustics.GetMapName();
	path += ".sndmesh";
	idFile* file = fileSystem->OpenFileRead( path );
	sndAcousticsMesh_t* mesh = NULL;
	const char* refused = "open";
	do
	{
		if( file == NULL )
		{
			break;
		}
		sndFileHeader_t header;
		refused = "magic";
		if( file->Read( &header, SND_HEADER_SIZE ) != SND_HEADER_SIZE || header.magic != SND_MAGIC_MESH )
		{
			break;
		}
		refused = "version";
		if( header.version != SND_FORMAT_VERSION )
		{
			break;
		}
		refused = "compileId";
		if( header.compileId != acoustics.GetCompileId() )
		{
			break;
		}
		refused = "sections";
		const int length = file->Length();
		if( header.numSections == 0 || header.numSections > SND_MAX_SECTIONS
				|| ( uint64 )SND_HEADER_SIZE + header.payloadSize != ( uint64 )length )
		{
			break;
		}
		sndSection_t sections[SND_MAX_SECTIONS];
		const int dirBytes = ( int )header.numSections * SND_SECTION_SIZE;
		if( file->Read( sections, dirBytes ) != dirBytes )
		{
			break;
		}
		const sndSection_t* verts = NULL;
		const sndSection_t* tris = NULL;
		const sndSection_t* triMat = NULL;
		uint64 end = SND_HEADER_SIZE + dirBytes;
		bool valid = true;
		for( uint32 i = 0; i < header.numSections; i++ )
		{
			const sndSection_t& section = sections[i];
			if( section.offset < end || ( section.offset % 16 ) != 0
					|| ( uint64 )section.offset + section.size > ( uint64 )length
					|| ( i > 0 && section.id <= sections[i - 1].id ) )
			{
				valid = false;
				break;
			}
			end = ( uint64 )section.offset + section.size;
			if( section.id == MSH_VERTS )
			{
				verts = &section;
			}
			if( section.id == MSH_TRIS )
			{
				tris = &section;
			}
			if( section.id == MSH_TRIMAT )
			{
				triMat = &section;
			}
		}
		if( !valid || verts == NULL || tris == NULL || triMat == NULL
				|| ( uint64 )verts->size != ( uint64 )verts->count * SND_SIZE_MESH_VERT
				|| ( uint64 )tris->size != ( uint64 )tris->count * SND_SIZE_MESH_TRI
				|| ( uint64 )triMat->size != ( uint64 )triMat->count * SND_SIZE_MESH_TRIMAT || triMat->count != tris->count )
		{
			break;
		}
		// Non-overlapping sections inside an int-sized file; their sum plus this 16 B header fits an int too.
		const int bytes = ( int )sizeof( sndAcousticsMesh_t ) + ( int )verts->size + ( int )tris->size + ( int )triMat->size;
		mesh = ( sndAcousticsMesh_t* )Mem_Alloc16( bytes, TAG_AUDIO );
		refused = "memory";
		if( mesh == NULL )
		{
			break;
		}
		mesh->numVerts = ( int )verts->count;
		mesh->numTris = ( int )tris->count;
		mesh->triOffset = ( int )sizeof( sndAcousticsMesh_t ) + ( int )verts->size;
		mesh->triMatOffset = mesh->triOffset + ( int )tris->size;
		refused = "read";
		if( file->Seek( ( long )verts->offset, FS_SEEK_SET ) != 0 || file->Read( mesh + 1, ( int )verts->size ) != ( int )verts->size
				|| file->Seek( ( long )tris->offset, FS_SEEK_SET ) != 0 || file->Read( ( byte* )mesh + mesh->triOffset, ( int )tris->size ) != ( int )tris->size
				|| file->Seek( ( long )triMat->offset, FS_SEEK_SET ) != 0 || file->Read( ( byte* )mesh + mesh->triMatOffset, ( int )triMat->size ) != ( int )triMat->size )
		{
			break;
		}
		refused = "vertices";
		if( !SndFloatsFinite( mesh + 1, ( int )verts->size ) )
		{
			break;
		}
		const sndMeshTri_t* triangles = ( const sndMeshTri_t* )( ( const byte* )mesh + mesh->triOffset );
		refused = "indices";
		for( int t = 0; t < mesh->numTris; t++ )
		{
			for( int v = 0; v < 3; v++ )
			{
				if( triangles[t].v[v] >= verts->count )
				{
					valid = false;
				}
			}
		}
		if( !valid )
		{
			break;
		}
		refused = NULL;
	}
	while( false );
	if( file != NULL )
	{
		fileSystem->CloseFile( file );
	}
	if( refused != NULL )
	{
		Mem_Free16( mesh );
		common->Warning( "s_acousticsShow: refused %s (%s)", path.c_str(), refused );
		return &acousticsMeshRefused;	// no retry or repeated warning until a new bake object
	}
	return mesh;
}

//puncho start - PB2b (D6, trap 3): the rooms by place. The room sections are taken only whole (a room a probe); the
// lattice is the blend's, S and Sz as float (snd_reverb.cpp's cellSize, cellSizeZ)
int idSoundAcoustics::RoomOfPoint( const int area, const idVec3& pos ) const
{
	if( numRooms <= 0 || numProbeRooms != numProbes )
	{
		return -1;
	}
	const sndSettings_t& s = GetSettings();
	return SndRoomOfPoint( areas, numAreas, cells, probes, numProbes, probeRooms, ( float )s.probeSpacing, ( float )s.probeSpacingZ, area,
						   pos.ToFloatPtr() );
}

//puncho - PB5: the probe RoomOfPoint's rule finds (snd_acousticfile.h's SndProbeOfPoint), -1 none; with or without rooms
int idSoundAcoustics::ProbeOfPoint( const int area, const idVec3& pos ) const
{
	const sndSettings_t& s = GetSettings();
	return SndProbeOfPoint( areas, numAreas, cells, probes, numProbes, ( float )s.probeSpacing, ( float )s.probeSpacingZ, area, pos.ToFloatPtr() );
}

int idSoundAcoustics::RoomNearestProbes( const int room, const idVec3& pos, int out[SND_ROOM_TAKE_PROBES] ) const
{
	if( numRooms <= 0 || numProbeRooms != numProbes )
	{
		return 0;
	}
	return SndRoomNearestProbes( probes, numProbes, probeRooms, room, pos.ToFloatPtr(), out );
}

int idSoundAcoustics::RoomsNearPoint( const int area, const idVec3& pos, const int exclude, int* list, const int count, const int max ) const
{
	if( numRooms <= 0 || numProbeRooms != numProbes )
	{
		return count;
	}
	const sndSettings_t& s = GetSettings();
	return SndRoomsNearPoint( areas, numAreas, cells, probes, numProbes, probeRooms, ( float )s.probeSpacing, ( float )s.probeSpacingZ, area,
							  pos.ToFloatPtr(), exclude, list, count, max );
}
//puncho end

//puncho start - NPB: (NP-DESIGN r2 B1) the place table and a point's label. An entry is five ints: the cell ( x, y, z ), the probe,
// the next entry of its bucket (-1 none); every area's cell that holds one of the area's own probes is one entry, so a cell of two
// areas' boxes lists both probes
static ID_INLINE int Snd_PlaceBucket( const int c[3], const int numBuckets )
{
	const uint32 h = ( uint32 )c[0] * 73856093u ^ ( uint32 )c[1] * 19349663u ^ ( uint32 )c[2] * 83492791u;
	return ( int )( h & ( uint32 )( numBuckets - 1 ) );
}

void idSoundAcoustics::BuildPlaceTable()
{
	if( !HasOpeningsAll() || numRooms <= 0 || numProbeRooms != numProbes || numProbes <= 0 )
	{
		return;
	}
	int count = 0;
	for( int a = 0; a < numAreas; a++ )
	{
		const sndBakeArea_t& box = areas[a];
		const int cellsOfBox = box.dims[0] * box.dims[1] * box.dims[2];
		for( int i = 0; i < cellsOfBox; i++ )
		{
			const int p = cells[box.firstCell + i];
			count += ( p >= 0 && p < numProbes && probes[p].area == a ) ? 1 : 0;
		}
	}
	if( count <= 0 )
	{
		return;
	}
	const int buckets = idMath::CeilPowerOfTwo( Max( 2 * count, 64 ) );
	const int bytes = buckets * ( int )sizeof( int32 ) + count * 5 * ( int )sizeof( int32 );
	placeTable = ( byte* )Mem_Alloc16( bytes, TAG_AUDIO );
	if( placeTable == NULL )
	{
		common->Warning( "acoustics: %s no memory for the place table (%d bytes); s_acousticPlace plays as 0", mapName.c_str(), bytes );
		return;
	}
	int32* head = ( int32* )placeTable;
	int32* entries = head + buckets;
	for( int b = 0; b < buckets; b++ )
	{
		head[b] = -1;
	}
	int made = 0;
	for( int a = 0; a < numAreas; a++ )
	{
		const sndBakeArea_t& box = areas[a];
		for( int lz = 0; lz < box.dims[2]; lz++ )
		{
			for( int ly = 0; ly < box.dims[1]; ly++ )
			{
				for( int lx = 0; lx < box.dims[0]; lx++ )
				{
					const int p = cells[box.firstCell + lx + box.dims[0] * ( ly + box.dims[1] * lz )];
					if( p < 0 || p >= numProbes || probes[p].area != a || made >= count )
					{
						continue;
					}
					const int c[3] = { box.cellMin[0] + lx, box.cellMin[1] + ly, box.cellMin[2] + lz };
					const int b = Snd_PlaceBucket( c, buckets );
					int32* e = entries + 5 * made;
					e[0] = c[0];
					e[1] = c[1];
					e[2] = c[2];
					e[3] = p;
					e[4] = head[b];
					head[b] = made++;
				}
			}
		}
	}
	placeTableBytes = bytes;
	placeBuckets = head;
	placeEntries = entries;
	numPlaceBuckets = buckets;
	numPlaceEntries = made;
}

int idSoundAcoustics::PlaceLabel( const idVec3& pos, const int tries, int& probe, int& traces, bool& reached, const sndSegmentBlocked_t blocked,
								  const void* blockedContext ) const
{
	probe = -1;
	reached = true;
	int c[3];
	const sndSettings_t& s = GetSettings();
	if( placeTable == NULL || !SndRoomCell( pos.ToFloatPtr(), ( float )s.probeSpacing, ( float )s.probeSpacingZ, c ) )
	{
		return -1;
	}
	// the probes of the 27 cells, each once, the nearest kept in order ( distance squared, then the lower probe )
	//puncho - NPB r1: (AXNPB-N-2) as many kept as will be traced: the trace-free label keeps the nearest alone (the same probe as
	// kept[0] of the sixteen, no sort), a sound's four, the listener's sixteen
	const int keep = Max( 1, Min( tries, SND_PLACE_KEPT ) );
	int kept[SND_PLACE_KEPT];
	float keptSqr[SND_PLACE_KEPT];
	int numKept = 0;
	for( int dz = -1; dz <= 1; dz++ )
	{
		for( int dy = -1; dy <= 1; dy++ )
		{
			for( int dx = -1; dx <= 1; dx++ )
			{
				const int cell[3] = { c[0] + dx, c[1] + dy, c[2] + dz };
				for( int i = placeBuckets[Snd_PlaceBucket( cell, numPlaceBuckets )]; i >= 0; i = placeEntries[5 * i + 4] )
				{
					const int32* e = placeEntries + 5 * i;
					if( e[0] != cell[0] || e[1] != cell[1] || e[2] != cell[2] )
					{
						continue;
					}
					const int p = e[3];
					const float ex = probes[p].position[0] - pos.x;
					const float ey = probes[p].position[1] - pos.y;
					const float ez = probes[p].position[2] - pos.z;
					const float distSqr = ex * ex + ey * ey + ez * ez;
					bool listed = false;
					for( int k = 0; k < numKept && !listed; k++ )
					{
						listed = ( kept[k] == p );
					}
					int at = numKept;
					while( !listed && at > 0 && ( keptSqr[at - 1] > distSqr || ( keptSqr[at - 1] == distSqr && kept[at - 1] > p ) ) )
					{
						at--;
					}
					if( listed || at >= keep )
					{
						continue;
					}
					for( int k = Min( numKept, keep - 1 ); k > at; k-- )
					{
						kept[k] = kept[k - 1];
						keptSqr[k] = keptSqr[k - 1];
					}
					kept[at] = p;
					keptSqr[at] = distSqr;
					numKept = Min( numKept + 1, keep );
				}
			}
		}
	}
	if( numKept == 0 )
	{
		return -1;
	}
	for( int k = 0; k < numKept && k < tries; k++ )
	{
		const sndBakeProbe_t& p = probes[kept[k]];
		const idVec3 probeAt( p.position[0], p.position[1], p.position[2] );
		trace_t probeTrace;		//puncho - NPB r1: (C4459) not "tr", the renderer's global
		SndStatics_Translation( probeTrace, pos, probeAt, this );
		traces++;
		//puncho - NPB r1: (AXNPB-C-2) and no shut door across it (the trace does not see the door's mover)
		if( probeTrace.fraction >= 1.0f && ( blocked == NULL || !blocked( blockedContext, pos, probeAt ) ) )
		{
			probe = kept[k];
			return probeRooms[probe];
		}
	}
	reached = ( tries <= 0 );
	probe = kept[0];		// none reached (a speaker set in a wall) or none tried: the nearest
	return probeRooms[probe];
}
//puncho end

//puncho start - TE7f (TE7F-DESIGN 1)
/*
========================
idSoundAcoustics::PlaceStatics

TE7f (TE7F-DESIGN 1): once, from the reverb's first update with a collision map (it loads after the acoustics). Each
`static brushes` record, in file order: its name looked up among the collision manager's models (GetNumModels,
GetModelName, compared as the manager's own lookup, case-insensitive); found exactly once and unscaled, the model's
box placed by the record's origin and axis (idBounds::FromTransformedBounds, as the map compiler placed its own)
grown 1 unit must hold the record's box (puncho - TE7g; TE7f: equal to it within 1 unit), else the static is misplaced;
the placed model's box is kept. A static not found, found twice, misplaced or past SND_STATICS_TRACED_MAX is not traced; each
refusal its line (the first 8, then one line for the rest), and one line counts them all. `static collision` and scaled
records are counted. Main thread (the update's)
========================
*/
void idSoundAcoustics::PlaceStatics()
{
	staticsPlaced = true;
	if( statics.numStatics <= 0 || collisionModelManager == NULL )
	{
		return;
	}
	int numBrushes = 0;
	for( int s = 0; s < statics.numStatics; s++ )
	{
		numBrushes += ( statics.records[s].kind == SND_STATIC_BRUSHES && ( statics.records[s].flags & SND_STATIC_SCALED ) == 0 ) ? 1 : 0;
	}
	const int numModels = collisionModelManager->GetNumModels();
	idHashIndex byName;
	byName.Clear( idMath::CeilPowerOfTwo( Max( numModels, 64 ) ), Max( numModels, 1 ) );
	for( int m = 0; m < numModels; m++ )
	{
		byName.Add( idStr::IHash( collisionModelManager->GetModelName( m ) ), m );
	}
	if( numBrushes > 0 )
	{
		placedStatics = ( sndPlacedStatic_t* )Mem_Alloc16( sizeof( sndPlacedStatic_t ) * Min( numBrushes, SND_STATICS_TRACED_MAX ), TAG_AUDIO );
		//puncho - TE7f r1 (AXTE7F-M-3): no memory: none placed, model 0's traces alone, said once (as the load's other allocations)
		if( placedStatics == NULL )
		{
			common->Warning( "acoustics: %s statics: no memory for %d placed statics; none is traced", mapName.c_str(), Min( numBrushes, SND_STATICS_TRACED_MAX ) );
			return;
		}
	}
	static const int SND_STATIC_WARNINGS = 8;
	int collision = 0, scaled = 0, refused = 0, capped = 0;
	for( int s = 0; s < statics.numStatics; s++ )
	{
		const sndMeshStatic_t& record = statics.records[s];
		const char* name = statics.names + record.nameOffset;	// SndStaticsValid: terminated inside the names
		if( record.kind != SND_STATIC_BRUSHES )
		{
			collision++;
			continue;
		}
		if( ( record.flags & SND_STATIC_SCALED ) != 0 )
		{
			scaled++;
			continue;
		}
		int model = -1, found = 0;
		for( int m = byName.First( idStr::IHash( name ) ); m != -1; m = byName.Next( m ) )
		{
			if( idStr::Icmp( collisionModelManager->GetModelName( m ), name ) == 0 )
			{
				model = m;
				found++;
			}
		}
		const idVec3 origin( record.origin[0], record.origin[1], record.origin[2] );
		const idMat3 axis( record.axis[0][0], record.axis[0][1], record.axis[0][2], record.axis[1][0], record.axis[1][1], record.axis[1][2],
						   record.axis[2][0], record.axis[2][1], record.axis[2][2] );
		const idBounds box( idVec3( record.bounds[0][0], record.bounds[0][1], record.bounds[0][2] ), idVec3( record.bounds[1][0], record.bounds[1][1], record.bounds[1][2] ) );
		idBounds own, placed;
		const bool hasBox = ( found == 1 && collisionModelManager->GetModelBounds( model, own ) );
		if( hasBox )
		{
			placed.FromTransformedBounds( own, origin, axis );
		}
		//puncho - TE7g (TE7G-DESIGN 2): the record's box inside the placed model's grown 1 unit, not equal to it: Stage A's box is
		// the box of the triangles the mesh kept (the cull and the material screen drop some the .cm model holds), and a stale
		// bake is refused whole at the load (mapGeometryCRC, entityKeysCRC); this check proves the placing
		bool agrees = hasBox;
		for( int k = 0; k < 3 && agrees; k++ )
		{
			agrees = box[0][k] >= placed[0][k] - 1.0f && box[1][k] <= placed[1][k] + 1.0f;
		}
		if( !agrees )
		{
			if( refused < SND_STATIC_WARNINGS )
			{
				if( found != 1 )
				{
					common->Warning( "acoustics: %s static %d '%s' is %s among the %d collision models; it is not traced", mapName.c_str(), s, name,
									 found == 0 ? "not found" : "found more than once", numModels );
				}
				else
				{
					common->Warning( "acoustics: %s static %d '%s': the collision model's box placed at ( %.1f %.1f %.1f ) is ( %.1f %.1f %.1f ) to ( %.1f %.1f %.1f ), "
									 "the bake's ( %.1f %.1f %.1f ) to ( %.1f %.1f %.1f ) reaches out of it: misplaced; it is not traced", mapName.c_str(), s, name, origin.x,	//puncho - TE7g
									 origin.y, origin.z, placed[0].x, placed[0].y, placed[0].z, placed[1].x, placed[1].y, placed[1].z, box[0].x, box[0].y,
									 box[0].z, box[1].x, box[1].y, box[1].z );
				}
			}
			refused++;
			continue;
		}
		if( numPlacedStatics >= SND_STATICS_TRACED_MAX )
		{
			capped++;
			continue;
		}
		sndPlacedStatic_t& to = placedStatics[numPlacedStatics++];
		to.bounds = placed;		//puncho - TE7g: the placed model's box, what the trace can hit (the trace's cull)
		to.axis = axis;
		to.origin = origin;
		to.model = model;
	}
	if( refused > SND_STATIC_WARNINGS )
	{
		common->Warning( "acoustics: %s %d more statics are refused; they are not traced", mapName.c_str(), refused - SND_STATIC_WARNINGS );
	}
	common->Printf( "acoustics: %s statics: %d of %d traced with model 0 (%d refused, %d past the cap of %d); %d static collision and %d scaled counted, "
					"not traced\n", mapName.c_str(), numPlacedStatics, statics.numStatics, refused, capped, SND_STATICS_TRACED_MAX, collision, scaled );
}
//puncho end

//puncho start - PB1: a room's colour for bit 32, the same for one id on every frame and run. The hue steps by the golden
// ratio's fraction, so ids next to each other (rooms next to each other, mostly) land far apart on the wheel
static idVec4 SndAcoustics_RoomColor( int room )
{
	const float turns = ( float )room * 0.618034f;
	const float hue = ( turns - floorf( turns ) ) * 6.0f;
	const int sector = Min( ( int )hue, 5 );
	const float f = hue - ( float )sector;
	const float low = 0.2f;						// saturation 0.8, value 1
	const float down = 1.0f - 0.8f * f;
	const float up = 1.0f - 0.8f * ( 1.0f - f );
	switch( sector )
	{
		case 0:
			return idVec4( 1.0f, up, low, 1.0f );
		case 1:
			return idVec4( down, 1.0f, low, 1.0f );
		case 2:
			return idVec4( low, 1.0f, up, 1.0f );
		case 3:
			return idVec4( low, down, 1.0f, 1.0f );
		case 4:
			return idVec4( up, low, 1.0f, 1.0f );
		default:
			return idVec4( 1.0f, low, down, 1.0f );
	}
}
//puncho end

void idSoundWorldLocal::DrawAcoustics( int show )
{
	if( renderWorld == NULL )
	{
		return;
	}
	idSoundAcoustics* const gate = acoustics;	//puncho - SB3-T (OP8-1): ListenerPass returned this member at W2
	char text[64];	//puncho - SB3-T (OP8-5): fixed scratch for the integer labels; va() returns an allocating idStr
	const int frame = renderSystem->GetFrameCount();
	if( acousticsDrawFrame != frame )
	{
		acousticsDrawFrame = frame;
		acousticsDrawBoxes = 0;
		acousticsDrawTexts = 0;
	}
	// Read on the first request even when another bit has already spent the drawing budget.
	if( ( show & 16 ) != 0 && gate->mesh == NULL )
	{
		gate->mesh = SndAcoustics_ReadMesh( *gate );
	}
	const float rangeSqr = 2048.0f * 2048.0f;
	const int lifetime = 20;
	const idVec3 spacing( ( float )gate->GetSettings().probeSpacing, ( float )gate->GetSettings().probeSpacing,
							 ( float )gate->GetSettings().probeSpacingZ );
	if( ( show & 1 ) != 0 )
	{
		const idBounds box( idVec3( -3.0f ), idVec3( 3.0f ) );
		for( int p = 0; p < gate->NumProbes() && acousticsDrawBoxes < 512; p++ )
		{
			const sndBakeProbe_t& probe = gate->GetProbes()[p];
			const idVec3 pos( probe.position[0], probe.position[1], probe.position[2] );
			if( ( pos - listener.pos ).LengthSqr() > rangeSqr )
			{
				continue;
			}
			renderWorld->DebugBounds( colorCyan, box, pos, lifetime );
			acousticsDrawBoxes++;
			if( acousticsDrawTexts < 64 )
			{
				idStr::snPrintf( text, sizeof( text ), "probe %d area %d", p, probe.area );
				renderWorld->DrawText( text, pos, 0.1f, colorCyan, listener.axis, 1, lifetime );
				acousticsDrawTexts++;
			}
		}
	}
	if( ( show & 2 ) != 0 )
	{
		for( int a = 0; a < gate->NumAreas() && acousticsDrawBoxes < 512; a++ )
		{
			const sndBakeArea_t& area = gate->GetAreas()[a];
			const int cells = area.dims[0] * area.dims[1] * area.dims[2];
			for( int c = 0; c < cells && acousticsDrawBoxes < 512; c++ )
			{
				const int coord[3] = { c % area.dims[0], ( c / area.dims[0] ) % area.dims[1], c / ( area.dims[0] * area.dims[1] ) };
				idBounds box;
				for( int k = 0; k < 3; k++ )
				{
					box[0][k] = ( float )( ( int64 )area.cellMin[k] + coord[k] ) * spacing[k];
					box[1][k] = box[0][k] + spacing[k];
				}
				const idVec3 pos = box.GetCenter();
				if( ( pos - listener.pos ).LengthSqr() > rangeSqr )
				{
					continue;
				}
				renderWorld->DebugBounds( colorYellow, box, vec3_origin, lifetime );
				acousticsDrawBoxes++;
				if( acousticsDrawTexts < 64 )
				{
					idStr::snPrintf( text, sizeof( text ), "cell %d probe %d", area.firstCell + c, gate->GetCells()[area.firstCell + c] );
					renderWorld->DrawText( text, pos, 0.1f, colorYellow, listener.axis, 1, lifetime );
					acousticsDrawTexts++;
				}
			}
		}
	}
	if( ( show & 4 ) != 0 )
	{
		// A zone is a set of areas. Draw each area's baked lattice extent in its zone's colour; no SB4 weights yet.
		for( int a = 0; a < gate->NumAreas() && acousticsDrawBoxes < 512; a++ )
		{
			const sndBakeArea_t& area = gate->GetAreas()[a];
			if( area.probeCount == 0 )
			{
				continue;
			}
			idBounds box;
			for( int k = 0; k < 3; k++ )
			{
				box[0][k] = ( float )area.cellMin[k] * spacing[k];
				box[1][k] = ( float )( ( int64 )area.cellMin[k] + area.dims[k] ) * spacing[k];
			}
			const idVec3 pos = box.GetCenter();
			if( ( pos - listener.pos ).LengthSqr() > rangeSqr )
			{
				continue;
			}
			const idVec4& color = idStr::ColorForIndex( 1 + area.zone % 7 );
			renderWorld->DebugBounds( color, box, vec3_origin, lifetime );
			acousticsDrawBoxes++;
			if( acousticsDrawTexts < 64 )
			{
				idStr::snPrintf( text, sizeof( text ), "zone %d area %d", area.zone, a );
				renderWorld->DrawText( text, pos, 0.1f, color, listener.axis, 1, lifetime );
				acousticsDrawTexts++;
			}
		}
	}
	if( ( show & 8 ) != 0 )
	{
		for( int e = 0; e < gate->NumEdges() && acousticsDrawBoxes < 512; e++ )
		{
			const sndPortalEdge_t& edge = gate->GetEdges()[e];
			// The used door's area0 draws one of the two reciprocal windings.
			if( edge.door < 0 || gate->GetDoorUse( edge.door ) != SND_DOOR_USED
					|| edge.otherArea != gate->GetDoors()[edge.door].area1 || ( edge.center - listener.pos ).LengthSqr() > rangeSqr )
			{
				continue;
			}
			const bool shut = ( gate->GetPortalStates()[edge.portal] & ( PS_BLOCK_VIEW | PS_BLOCK_AIR ) ) != 0;
			const idVec4& color = shut ? colorRed : colorGreen;
			// Debug lines use the renderer's fixed pool; copying a debug polygon can allocate a winding.
			for( int p = 0; p < edge.w->GetNumPoints(); p++ )
			{
				renderWorld->DebugLine( color, ( *edge.w )[p].ToVec3(), ( *edge.w )[( p + 1 ) % edge.w->GetNumPoints()].ToVec3(), lifetime );
			}
			acousticsDrawBoxes++;
			if( acousticsDrawTexts < 64 )
			{
				renderWorld->DrawText( gate->GetDoorName( edge.door ), edge.center, 0.1f, color, listener.axis, 1, lifetime );
				acousticsDrawTexts++;
			}
		}
	}
	if( ( show & 16 ) != 0 && gate->mesh != &acousticsMeshRefused )
	{
		const sndAcousticsMesh_t* mesh = ( const sndAcousticsMesh_t* )gate->mesh;
		const sndMeshVert_t* verts = ( const sndMeshVert_t* )( mesh + 1 );
		const sndMeshTri_t* tris = ( const sndMeshTri_t* )( ( const byte* )mesh + mesh->triOffset );
		const sndMeshTriMat_t* triMat = ( const sndMeshTriMat_t* )( ( const byte* )mesh + mesh->triMatOffset );
		for( int t = 0; t < mesh->numTris && acousticsDrawBoxes < 512; t++ )
		{
			if( ( triMat[t].flags & SND_TRI_PLUG ) == 0 )
			{
				continue;
			}
			idVec3 points[3];
			for( int v = 0; v < 3; v++ )
			{
				const sndMeshVert_t& vert = verts[tris[t].v[v]];
				points[v].Set( vert.xyz[0], vert.xyz[1], vert.xyz[2] );
			}
			const idVec3 pos = ( points[0] + points[1] + points[2] ) * ( 1.0f / 3.0f );
			if( ( pos - listener.pos ).LengthSqr() > rangeSqr )
			{
				continue;
			}
			for( int v = 0; v < 3; v++ )
			{
				renderWorld->DebugLine( colorMagenta, points[v], points[( v + 1 ) % 3], lifetime );
			}
			acousticsDrawBoxes++;
		}
	}
	//puncho start - PB1: bit 32, the rooms the bake cut: each probe a box in its room's colour, each room's id at its
	// centroid, within the range and the shared budgets of the bits above. Nothing to draw without the two sections
	if( ( show & 32 ) != 0 && gate->NumRooms() > 0 && gate->NumProbeRooms() == gate->NumProbes() )
	{
		//puncho - PB2b: the listener's room taken (P) is labelled in white, marked "(P)", text twice the size
#if defined( USE_SOUND_MIXER )
		const int listenerRoom = reverb.PhysicalZone();
#else
		const int listenerRoom = -1;
#endif
		const idBounds box( idVec3( -4.0f ), idVec3( 4.0f ) );
		for( int p = 0; p < gate->NumProbes() && acousticsDrawBoxes < 512; p++ )
		{
			const sndBakeProbe_t& probe = gate->GetProbes()[p];
			const idVec3 pos( probe.position[0], probe.position[1], probe.position[2] );
			if( ( pos - listener.pos ).LengthSqr() > rangeSqr )
			{
				continue;
			}
			renderWorld->DebugBounds( SndAcoustics_RoomColor( gate->GetProbeRooms()[p] ), box, pos, lifetime );
			acousticsDrawBoxes++;
		}
		for( int r = 0; r < gate->NumRooms() && acousticsDrawTexts < 64; r++ )
		{
			const sndBakeRoom_t& room = gate->GetRooms()[r];
			const idVec3 pos( room.centroid[0], room.centroid[1], room.centroid[2] );
			if( room.probeCount == 0 || ( pos - listener.pos ).LengthSqr() > rangeSqr )
			{
				continue;
			}
			const bool taken = ( r == listenerRoom );	//puncho - PB2b
			idStr::snPrintf( text, sizeof( text ), "room %d zone %d probes %d%s", r, room.zone, room.probeCount, taken ? " (P)" : "" );
			renderWorld->DrawText( text, pos, taken ? 0.4f : 0.2f, taken ? colorWhite : SndAcoustics_RoomColor( r ), listener.axis, 1, lifetime );
			acousticsDrawTexts++;
		}
		//puncho - PB3: each doorway's winding in white and its two rooms at its centre, within the same range and budgets
		for( int i = 0; i < gate->NumOpenings() && acousticsDrawBoxes < 512; i++ )
		{
			const sndBakeOpening_t& o = gate->GetOpenings()[i];
			const idVec3 centre( o.centre[0], o.centre[1], o.centre[2] );
			if( ( centre - listener.pos ).LengthSqr() > rangeSqr )
			{
				continue;
			}
			for( int p = 0; p < o.numPoints; p++ )
			{
				const float* a = o.points[p];
				const float* b = o.points[( p + 1 ) % o.numPoints];
				renderWorld->DebugLine( colorWhite, idVec3( a[0], a[1], a[2] ), idVec3( b[0], b[1], b[2] ), lifetime );
			}
			acousticsDrawBoxes++;
			if( acousticsDrawTexts < 64 )
			{
				idStr::snPrintf( text, sizeof( text ), "opening %d rooms %d %d", i, o.roomA, o.roomB );
				renderWorld->DrawText( text, centre, 0.15f, colorWhite, listener.axis, 1, lifetime );
				acousticsDrawTexts++;
			}
		}
	}
	//puncho end
	//puncho start - TE2 (the TE2 row): bit 64, the listener's probe's echoes: the probe the listener's place takes (the first
	// of P's nearest he sees, idSoundReverb::ListenerProbe), else the nearest probe; a white box on it with its id; for each
	// kept tap its reflection points on the walls (the chain unfolded from the probe: order 1 one point, order 2 two, and so
	// on), joined in bounce order, in a colour by order (1 red, 2 yellow, 3 green, more cyan), its delay in samples at its
	// first point. Within the shared budgets of the bits above. Nothing to draw without the section
	if( ( show & 64 ) != 0 && gate->NumEchoProbes() == gate->NumProbes() && gate->NumProbes() > 0 )
	{
#if defined( USE_SOUND_MIXER )
		int probe = reverb.ListenerProbe( listener.pos );
#else
		int probe = -1;
#endif
		if( probe < 0 || probe >= gate->NumProbes() )
		{
			probe = -1;		//puncho - TE2r1: AXTE2M-2: the search below starts from none
			float best = 0.0f;
			for( int p = 0; p < gate->NumProbes(); p++ )
			{
				const float* q = gate->GetProbes()[p].position;
				const float distSqr = ( idVec3( q[0], q[1], q[2] ) - listener.pos ).LengthSqr();
				if( probe < 0 || distSqr < best )
				{
					probe = p;
					best = distSqr;
				}
			}
		}
		const sndBakeProbe_t& bakeProbe = gate->GetProbes()[probe];
		const idVec3 origin( bakeProbe.position[0], bakeProbe.position[1], bakeProbe.position[2] );
		//puncho - TE7a1: either version's record; a version 2 probe draws window B's taps too (the late count after the +)
		sndEchoProbeView_t record;
		gate->GetEchoProbe( probe, record );
		if( acousticsDrawBoxes < 512 )
		{
			renderWorld->DebugBounds( colorWhite, idBounds( idVec3( -4.0f ), idVec3( 4.0f ) ), origin, lifetime );
			acousticsDrawBoxes++;
		}
		if( acousticsDrawTexts < 64 )
		{
			idStr::snPrintf( text, sizeof( text ), "echo probe %d taps %d+%d share %.2f", probe, record.numTaps, record.numLate, record.share );
			renderWorld->DrawText( text, origin + idVec3( 0.0f, 0.0f, 8.0f ), 0.2f, colorWhite, listener.axis, 1, lifetime );
			acousticsDrawTexts++;
		}
		const idBounds dot( idVec3( -2.0f ), idVec3( 2.0f ) );
		for( int n = 0; n < record.numTaps + record.numLate && acousticsDrawBoxes < 512; n++ )
		{
			const sndBakeEchoTap_t& tap = gate->GetEchoTaps()[record.firstTap + n];
			const int order = tap.order;
			// the images of the probe along the chain, then each reflection where the line from the one after it (the probe
			// for the last) to its image meets its plane (SndBakeEchoesValid proved the chain's planes and the order; TE7e: SndBakeEchoes2Valid)
			idVec3 images[SND_ECHO_MAX_ORDER + 1];
			idVec3 points[SND_ECHO_MAX_ORDER];
			images[0] = origin;
			for( int b = 0; b < order; b++ )
			{
				const sndBakeEchoPlane_t& plane = gate->GetEchoPlanes()[tap.planes[( tap.kind == SND_ECHO_SERIES ) ? ( b & 1 ) : b]];
				const idVec3 normal( plane.normal[0], plane.normal[1], plane.normal[2] );
				images[b + 1] = images[b] - ( 2.0f * ( normal * images[b] - plane.dist ) ) * normal;
			}
			idVec3 from = origin;
			bool unfolded = true;
			for( int b = order - 1; b >= 0 && unfolded; b-- )
			{
				const sndBakeEchoPlane_t& plane = gate->GetEchoPlanes()[tap.planes[( tap.kind == SND_ECHO_SERIES ) ? ( b & 1 ) : b]];
				const idVec3 normal( plane.normal[0], plane.normal[1], plane.normal[2] );
				const idVec3 toward = images[b + 1] - from;
				const float across = normal * toward;
				unfolded = ( fabsf( across ) > 1e-6f );
				if( unfolded )
				{
					points[b] = from + ( ( plane.dist - normal * from ) / across ) * toward;
					from = points[b];
				}
			}
			if( !unfolded )
			{
				continue;
			}
			const idVec4& color = ( order == 1 ) ? colorRed : ( ( order == 2 ) ? colorYellow : ( ( order == 3 ) ? colorGreen : colorCyan ) );
			//puncho - TE2r1: AXTE2P-3: each distinct bounce point once, each box counted against the cap: a mirror's, an edge's
			// and a corner's points are one (an edge's and a corner's coincide on it), a pair's and a series' two (a series
			// bounces between the same two feet), joined by one line
			const int distinct = ( tap.kind == SND_ECHO_PAIR || tap.kind == SND_ECHO_SERIES ) ? 2 : 1;
			for( int b = 0; b < distinct && acousticsDrawBoxes < 512; b++ )
			{
				renderWorld->DebugBounds( color, dot, points[b], lifetime );
				acousticsDrawBoxes++;
				if( b > 0 )
				{
					renderWorld->DebugLine( color, points[b - 1], points[b], lifetime );
				}
			}
			if( acousticsDrawTexts < 64 )
			{
				idStr::snPrintf( text, sizeof( text ), "%d", ( int )tap.delay );
				renderWorld->DrawText( text, points[0], 0.15f, color, listener.axis, 1, lifetime );
				acousticsDrawTexts++;
			}
		}
	}
	//puncho end
}
//puncho end

/*
========================
SndAcoustics_SectionStale

The state of a failed directory or section check, R-SB3-7: the section's K-SB6 name, or its id when unknown.
========================
*/
static void SndAcoustics_SectionStale( char* state, int stateSize, uint32 id )
{
	const char* name = NULL;
	switch( id )
	{
		case BAK_AREAS:
			name = "BAK_AREAS";
			break;
		case BAK_CELLS:
			name = "BAK_CELLS";
			break;
		case BAK_PROBES:
			name = "BAK_PROBES";
			break;
		case BAK_ZONES:
			name = "BAK_ZONES";
			break;
		case BAK_DOORS:
			name = "BAK_DOORS";
			break;
		case BAK_STRINGS:
			name = "BAK_STRINGS";
			break;
		case BAK_DEVCHECK:
			name = "BAK_DEVCHECK";
			break;
#ifdef USE_SOUND_MIXER
		case BAK_ZONE_ENERGY:	//puncho: R1b1 round 2 (QV3-E1): the factory can name the two B2 sections
			name = "BAK_ZONE_ENERGY";
			break;
		case BAK_ZONE_IR:
			name = "BAK_ZONE_IR";
			break;
		case BAK_PROBE_ROOMS:	//puncho - PB1: and the two room sections
			name = "BAK_PROBE_ROOMS";
			break;
		case BAK_ROOMS:
			name = "BAK_ROOMS";
			break;
		case BAK_ROOM_OPENINGS:	//puncho - PB3
			name = "BAK_ROOM_OPENINGS";
			break;
		case BAK_PROBE_ECHOES:	//puncho - TE2
			name = "BAK_PROBE_ECHOES";
			break;
		case BAK_STATICS:		//puncho - TE7f
			name = "BAK_STATICS";
			break;
		case BAK_ROOM_OPENINGS_ALL:	//puncho - NPA
			name = "BAK_ROOM_OPENINGS_ALL";
			break;
		case BAK_BAKE_KEYS:
			name = "BAK_BAKE_KEYS";
			break;
		case BAK_ZONE_FOA:
			name = "BAK_ZONE_FOA";
			break;
#endif
	}
	if( name != NULL )
	{
		idStr::snPrintf( state, stateSize, "off (stale: section %s)", name );
	}
	else
	{
		idStr::snPrintf( state, stateSize, "off (stale: section 0x%x)", id );
	}
}

//puncho start - SB3-W (R-SB3-8, R-SB3-9, R-SB3-33): step 8 of the load, the working-tree checks

// a material record's seven floats are acousticNumbers_t's, in its order: compared as one run of bytes
static_assert( sizeof( acousticNumbers_t ) == 7 * sizeof( float ) && sizeof( sndMaterial_t ) - offsetof( sndMaterial_t, absorption ) == sizeof( acousticNumbers_t )
			   && offsetof( sndMaterial_t, scattering ) - offsetof( sndMaterial_t, absorption ) == offsetof( acousticNumbers_t, scattering )
			   && offsetof( sndMaterial_t, transmission ) - offsetof( sndMaterial_t, absorption ) == offsetof( acousticNumbers_t, transmission ),
			   "sndMaterial_t's floats are acousticNumbers_t" );

//puncho start - NPA: (NP-DESIGN r1 A2) the rows of the armed bake and the wall rays' numbers by material pointer. The table is
// read at step 7 of a load whose bake asks for rows (BAK_BAKE_KEYS), step 8 checks the materials through it and the wall rays
// resolve through it; freed at every off of the load, the next load and DeleteAcoustics. The pointer table holds what a
// material resolved to; a decl file parsed again (c_declReloads) may change a material's type, so it is emptied then too.
// Full (three quarters of its slots), a material is resolved each time. Main thread only
//puncho - NPB: (A review, AXNPA-C-1, AXNPA-N-1) owned, no longer one static: step 7 reads the table into the world's load slot
// (acousticsLoadRows), step 8 checks through it, step 10 hands it to the object (the mixer build; the off engine frees it after
// step 8, no play reading it there), DeleteAcoustics frees the object's and ReleaseAcousticsLoad a load's that never took (an
// off, an Error unwinding through Stop). One world's teardown no longer touches another's. The pointer table stays one for the
// process, keyed by the serial of the table it was filled through and emptied at another's or a reparsed decl file
extern int c_declReloads;
static int				sndRowsAllocations = 0;		// every live table's allocations: its record, text and rows
static unsigned int		sndRowsSerial = 0;			// tables made; a table's serial is never 0
struct sndRowsCacheEntry_t
{
	const idMaterial*	material;
	acousticNumbers_t	numbers;
};
static const int		SND_ROWS_CACHE_SIZE = 2048;		// a power of two
static sndRowsCacheEntry_t	sndRowsCache[SND_ROWS_CACHE_SIZE];
static int				sndRowsCacheCount = 0;
static int				sndRowsCacheReloads = 0;		// c_declReloads when the table was last emptied
static unsigned int		sndRowsCacheSerial = 0;			//puncho - NPB: the table it was filled through; 0 none

static void SndAcousticRows_Empty( const unsigned int serial )
{
	memset( sndRowsCache, 0, sizeof( sndRowsCache ) );
	sndRowsCacheCount = 0;
	sndRowsCacheReloads = c_declReloads;
	sndRowsCacheSerial = serial;
}

//puncho - NPB: a table read from acoustics/rows.txt (a file missing or with no memory for it: an empty table), its serial; NULL
// when even its record has no memory (a warning: the load then checks and plays without rows)
static acousticRows_t* SndAcousticRows_Make( unsigned int& serial )
{
	acousticRows_t* rows = ( acousticRows_t* )Mem_ClearedAlloc( sizeof( acousticRows_t ), TAG_AUDIO );
	if( rows == NULL )
	{
		common->Warning( "acoustics: no memory for the rows table: no material reads a row" );
		serial = 0;
		return NULL;
	}
	AcousticRows_Load( *rows );
	sndRowsAllocations += 1 + ( rows->text != NULL ? 1 : 0 ) + ( rows->rows != NULL ? 1 : 0 );
	sndRowsSerial = ( sndRowsSerial + 1u != 0u ) ? sndRowsSerial + 1u : 1u;
	serial = sndRowsSerial;
	return rows;
}

//puncho - NPB: the one free of a table, a load slot's or an object's; NULL after it
static void SndAcousticRows_Free( acousticRows_t*& rows )
{
	if( rows == NULL )
	{
		return;
	}
	sndRowsAllocations -= 1 + ( rows->text != NULL ? 1 : 0 ) + ( rows->rows != NULL ? 1 : 0 );
	AcousticRows_Free( *rows );
	Mem_Free( rows );
	rows = NULL;
}

/*
========================
SndAcousticRows_Resolve
========================
*/
bool SndAcousticRows_Resolve( const idMaterial* material, const idSoundAcoustics* acoustics, acousticNumbers_t& out )
{
	const acousticRows_t* rows = ( acoustics != NULL && acoustics->UseRows() ) ? acoustics->Rows() : NULL;	//puncho - NPB: the object's
	if( rows == NULL || material == NULL )
	{
		return AcousticResolveNumbers( material, NULL, out );
	}
	if( sndRowsCacheReloads != c_declReloads || sndRowsCacheSerial != acoustics->RowsSerial() )
	{
		SndAcousticRows_Empty( acoustics->RowsSerial() );
	}
	const uintptr_t key = ( uintptr_t )material;
	int slot = ( int )( ( key >> 4 ) ^ ( key >> 14 ) ) & ( SND_ROWS_CACHE_SIZE - 1 );
	for( ; sndRowsCache[slot].material != NULL; slot = ( slot + 1 ) & ( SND_ROWS_CACHE_SIZE - 1 ) )
	{
		if( sndRowsCache[slot].material == material )
		{
			out = sndRowsCache[slot].numbers;
			return true;
		}
	}
	AcousticResolveNumbers( material, rows, out );
	if( sndRowsCacheCount >= SND_ROWS_CACHE_SIZE * 3 / 4 )
	{
		// F2-10: flush rather than permanently stalling at the load cap and degrading to linear AcousticRows_Find
		SndAcousticRows_Empty( acoustics->RowsSerial() );
		slot = ( int )( ( key >> 4 ) ^ ( key >> 14 ) ) & ( SND_ROWS_CACHE_SIZE - 1 );
	}
	sndRowsCache[slot].material = material;
	sndRowsCache[slot].numbers = out;
	sndRowsCacheCount++;
	return true;
}

int SndAcousticRows_Allocations()
{
	return sndRowsAllocations;		//puncho - NPB
}

int SndAcousticRows_Lines( const idSoundAcoustics* acoustics )
{
	return ( acoustics != NULL && acoustics->Rows() != NULL ) ? acoustics->Rows()->numRows : 0;	//puncho - NPB
}
//puncho end

/*
========================
SndAcoustics_StaleRecord

The state of a check that found its first differing record: the field, the record's index and its name, the name
cut to fit so the state keeps its closing parenthesis. SB3-T prints the record from acousticsLine.
========================
*/
static void SndAcoustics_StaleRecord( char* state, int stateSize, const char* field, const char* kind, int index, const char* name )
{
	idStr::snPrintf( state, stateSize, "off (stale: %s, %s %d )", field, kind, index );
	const int room = Max( 0, stateSize - 1 - idStr::Length( state ) );
	idStr::snPrintf( state, stateSize, "off (stale: %s, %s %d %.*s)", field, kind, index, room, name );
}

/*
========================
SndAcoustics_CRCFileRange

R-SB3-9.4: feeds the file's bytes [from, to) to crc through one 64 KB static chunk (main thread only). Nothing is
read or sought when the range is empty; the seek is made only when filePos, the file's position, is not already at
from. The CRC takes only what a read returned whole. False after a failed seek or a short read (filePos untrusted).
========================
*/
static bool SndAcoustics_CRCFileRange( idFile* file, int& filePos, int from, int to, unsigned int& crc )
{
	if( from >= to )
	{
		return true;
	}
	if( filePos != from )
	{
		if( file->Seek( ( long )from, FS_SEEK_SET ) != 0 )
		{
			return false;
		}
		filePos = from;
	}
	static byte chunk[65536];	//puncho: R1b2a (SL1-6): 64 KB; static, as the load runs on the main thread only
	while( filePos < to )
	{
		const int bytes = Min( to - filePos, ( int )sizeof( chunk ) );
		if( file->Read( chunk, bytes ) != bytes )
		{
			return false;
		}
		CRC32_UpdateChecksum( crc, chunk, bytes );
		filePos += bytes;
	}
	return true;
}

/*
========================
SndAcoustics_WorkingTree

Step 8 of R-SB3-4: refuses a bake whose entities, materials, scripts or bytes changed under it in a working tree or
a mod. True when every check that runs passes; false with the off state written. The section's buffer is held in
scratch, the world's, so the release after an Error finds it; it is freed and scratch NULL before this returns, on
every path. The three name sets are locals, which an Error's unwinding destroys. FindMaterial can parse a material and
so raise an Error (an image); the world's ReleaseAcousticsLoad frees what the load held (W4-3).
DR-148: the entity check reads no decl and raises nothing; its two hash indexes are locals as the name sets are, and
its arrays are in the buffer.
========================
*/
//puncho - NPB: (A review, AXNPA-C-1) rows: the load slot's table (NULL: the rule without rows), no longer a static
static bool SndAcoustics_WorkingTree( idFile* file, int fileLength, const byte* block, int step1Bytes, const sndSection_t* section,
									  const idMapFile* mapFile, byte*& scratch, char* state, int stateSize, const acousticRows_t* rows,
									  const uint32 bakedRowsCRC )	//puncho - NPA r1: (AXNPA-O-5) the rows file the bake read, when rows
{
	// R-SB3-8: never on developer. A packaged game with no mod runs none and does not even seek (C-SB3)
	const bool full = !fileSystem->InProductionMode();
	const bool layers = ( fileSystem->GetNumLayers() > 1 );
	if( !full && !layers )
	{
		return true;
	}

	const sndFileHeader_t& header = *( const sndFileHeader_t* )block;
	// section: step 7's BAK_DEVCHECK entry or NULL; bounded inside the file there, so its size fits an int
	if( section == NULL || section->size < SND_SIZE_DEV_HEAD )
	{
		SndAcoustics_SectionStale( state, stateSize, BAK_DEVCHECK );
		return false;
	}

	// R-SB3-33: one buffer holds the section as read and, after it, per map entity the kind of the record that claimed
	// it (AcousticScriptCRC's kinds) and its GetEntityCRC, then a claimed byte per record, as many as the section can
	// hold (DR-148)
	const int sectionBytes = ( int )section->size;
	const int numEntities = mapFile->GetNumEntities();
	const int64 kindsOffset = ( ( int64 )sectionBytes + 3 ) & ~( int64 )3;
	const int64 crcsOffset = kindsOffset + ( int64 )numEntities * ( int64 )sizeof( uint32 );		//puncho - DR-148
	const int64 claimedOffset = crcsOffset + ( int64 )numEntities * ( int64 )sizeof( uint32 );	//puncho - DR-148
	const int64 bufferBytes = claimedOffset + ( int64 )( sectionBytes / SND_SIZE_DEV_ENTITY );	//puncho - DR-148
	if( bufferBytes > INT_MAX )
	{
		SndAcoustics_SectionStale( state, stateSize, BAK_DEVCHECK );
		return false;
	}
	assert( scratch == NULL );
	scratch = ( byte* )Mem_Alloc16( ( size_t )bufferBytes, TAG_AUDIO );
	byte* buffer = scratch;
	if( buffer == NULL )
	{
		idStr::Copynz( state, "off (no memory)", stateSize );
		return false;
	}
	uint32* kinds = ( uint32* )( buffer + kindsOffset );
	uint32* entityCRCs = ( uint32* )( buffer + crcsOffset );	//puncho - DR-148
	byte* claimed = buffer + claimedOffset;						//puncho - DR-148

	acousticNameSet_t	staticNames;		// DR-148 (Y1): the names of the claimed func_static and misc_model candidates
	acousticNameSet_t	candidateClasses;	// DR-148 (Y1): the classnames of every claimed candidate
	acousticNameSet_t	tokens;				// the script walk's tokens
	bool				passed = false;
	// about 6,000 unique tokens from 21,000 adds in the base scripts: grown in 4,096 steps, not 16 (W4-2). On an empty
	// list this only sets the step; the first Append allocates
	tokens.names.SetGranularity( 4096 );
	do
	{
		// R-SB3-33: one seek, one read, then every bound before a single record is used
		if( file->Seek( ( long )section->offset, FS_SEEK_SET ) != 0 || file->Read( buffer, sectionBytes ) != sectionBytes )
		{
			SndAcoustics_SectionStale( state, stateSize, BAK_DEVCHECK );
			break;
		}
		const sndDevHead_t& head = *( const sndDevHead_t* )buffer;
		bool bad = ( head.entitiesOffset % 16 ) != 0 || ( head.materialsOffset % 16 ) != 0 || ( head.stringsOffset % 16 ) != 0
				   || head.entitiesOffset < SND_SIZE_DEV_HEAD || head.materialsOffset < SND_SIZE_DEV_HEAD || head.stringsOffset < SND_SIZE_DEV_HEAD
				   || ( uint64 )head.entitiesOffset + ( uint64 )SND_SIZE_DEV_ENTITY * head.numEntities > ( uint64 )head.materialsOffset
				   || ( uint64 )head.materialsOffset + ( uint64 )SND_SIZE_MATERIAL * head.numMaterials > ( uint64 )head.stringsOffset
				   || ( uint64 )head.stringsOffset + head.stringsSize > ( uint64 )sectionBytes
				   || head.stringsSize == 0;
		if( bad )
		{
			SndAcoustics_SectionStale( state, stateSize, BAK_DEVCHECK );
			break;
		}
		// every table lies inside the section, so every count fits an int
		const sndDevEntity_t* entities = ( const sndDevEntity_t* )( buffer + head.entitiesOffset );
		const sndMaterial_t* materials = ( const sndMaterial_t* )( buffer + head.materialsOffset );
		const char* strings = ( const char* )( buffer + head.stringsOffset );
		const int numRecords = ( int )head.numEntities;
		const int numMaterials = ( int )head.numMaterials;
		bad = ( strings[head.stringsSize - 1] != '\0' );
		for( int i = 0; i < numRecords && !bad; i++ )
		{
			bad = entities[i].nameOffset >= head.stringsSize || entities[i].kind > 2;	//puncho - DR-148 (X4.7): a kind above 2 is the section's fault
		}
		for( int m = 0; m < numMaterials && !bad; m++ )
		{
			bad = materials[m].nameOffset >= head.stringsSize;
		}
		if( bad )
		{
			SndAcoustics_SectionStale( state, stateSize, BAK_DEVCHECK );
			break;
		}

		//puncho start - DR-148 (X4): R-SB3-9.1 entityKeysCRC, records and map entities matched by content, so an entity
		// that cannot change a bake (a light above all) may come, go, change and move. Pass or fail does not depend on
		// the map's order; only which entity a line names does. Each map entity's CRC once (GetEntityCRC walks every
		// pair), hashed in reverse so a chain yields the lowest index first, as the world store's P2.4 matching does.
		// A claimed entity or record leaves its chain (E4-5), so a chain holds only unclaimed ones; kinds[j] != 0 is map
		// entity j claimed by a candidate record (the script CRC's kinds), claimed[i] kind 0 record i claimed (pass 4)
		memset( kinds, 0, ( size_t )numEntities * sizeof( uint32 ) );
		memset( claimed, 0, ( size_t )numRecords );
		idHashIndex entityHash( 4096, numEntities );
		for( int j = numEntities - 1; j >= 0; j-- )
		{
			entityCRCs[j] = mapFile->GetEntityCRC( j );
			entityHash.Add( entityHash.GenerateKey( ( int )entityCRCs[j] ), j );
		}
		// 2: each candidate record, in record order, claims the map entity at its own index when that is unclaimed and
		// equal (E4-4), else the lowest unclaimed one with its CRC. The two sets AcousticKind0CRC reads are built from
		// the claimed entities' keys, which equal the baked ones where the CRCs do (Y1, Y3)
		int differs = -1;	// a record nothing matches
		for( int i = 0; i < numRecords && differs == -1; i++ )
		{
			if( entities[i].kind == 0 )
			{
				continue;
			}
			const uint32 crc = entities[i].crc;
			int match = -1;
			if( i < numEntities && kinds[i] == 0 && entityCRCs[i] == crc )
			{
				match = i;
			}
			for( int j = entityHash.First( entityHash.GenerateKey( ( int )crc ) ); j != -1 && match == -1; j = entityHash.Next( j ) )
			{
				if( entityCRCs[j] == crc )
				{
					match = j;
				}
			}
			if( match == -1 )
			{
				differs = i;
				continue;
			}
			kinds[match] = entities[i].kind;
			// the removal walks the chain from its head, where unclaimed entities stay: each kind 0 entity with a
			// candidate's exact key/values ahead of this one costs a step (E4R-4, ruled)
			entityHash.Remove( entityHash.GenerateKey( ( int )crc ), match );
			const idDict& epairs = mapFile->GetEntity( match )->epairs;
			const char* classname = epairs.GetString( "classname" );
			if( classname[0] != '\0' )
			{
				AcousticNameSet_Add( candidateClasses, classname, idStr::Length( classname ) );
			}
			const char* name = epairs.GetString( "name" );
			if( name[0] != '\0' && ( !idStr::Icmp( classname, "func_static" ) || !idStr::Icmp( classname, "misc_model" ) ) )
			{
				AcousticNameSet_Add( staticNames, name, idStr::Length( name ) );
			}
		}
		// 3: each unclaimed map entity claims a kind 0 record of its AcousticKind0CRC when that is not 0. No entity def
		// is read (DR-148 Z2). Refused here, by pass 2 or by the geometry CRC of step 5: a candidate changed or removed;
		// any entity added with a model key; any func_static or misc_model with no record; any entity of a baked
		// candidate's class with no record; an entity that starts or stops naming a static candidate; a brush added,
		// removed or changed. Not seen, named limits: a door-class entity of a class the bake has no candidate of,
		// added with no model key (with a model in its entityDef it gets a door record; with none its default cube can
		// take a baked door's portal); a brush entity with no model key whose class becomes such a door class; a brush
		// func_static with no model key that takes the record of an inert static leaving in the same edit; which entity
		// owns which brush; the map order of two doors on one portal; an entity made a door by a spawnclass key in the
		// map (E4S-1). Refused though no bake can change, the price of
		// reading no entity def: an entity with a model key that is no candidate added or removed; an inert func_static
		// or misc_model added or removed; an entity with no model key of a baked candidate's class added or removed.
		// Kind 0 records hashed in reverse, as above
		int added = -1;		// a map entity nothing matches
		if( differs == -1 )
		{
			idHashIndex recordHash( 1024, numRecords );
			for( int i = numRecords - 1; i >= 0; i-- )
			{
				if( entities[i].kind == 0 && entities[i].crc != 0 )
				{
					recordHash.Add( recordHash.GenerateKey( ( int )entities[i].crc ), i );
				}
			}
			for( int j = 0; j < numEntities && added == -1; j++ )
			{
				if( kinds[j] != 0 )
				{
					continue;
				}
				const uint32 crc = AcousticKind0CRC( mapFile->GetEntity( j )->epairs, staticNames, candidateClasses );
				if( crc == 0 )
				{
					continue;
				}
				int match = -1;
				for( int i = recordHash.First( recordHash.GenerateKey( ( int )crc ) ); i != -1 && match == -1; i = recordHash.Next( i ) )
				{
					if( entities[i].crc == crc )
					{
						match = i;
					}
				}
				if( match == -1 )
				{
					added = j;
				}
				else
				{
					claimed[match] = 1;
					recordHash.Remove( recordHash.GenerateKey( ( int )crc ), match );
				}
			}
			// 4: a kind 0 record of nonzero CRC (Y1) that found no entity
			for( int i = 0; i < numRecords && added == -1 && differs == -1; i++ )
			{
				if( entities[i].kind == 0 && entities[i].crc != 0 && claimed[i] == 0 )
				{
					differs = i;
				}
			}
		}
		if( differs != -1 )
		{
			SndAcoustics_StaleRecord( state, stateSize, "entityKeysCRC", "baked entity", differs, strings + entities[differs].nameOffset );	// E4-7
			break;
		}
		if( added != -1 )
		{
			SndAcoustics_StaleRecord( state, stateSize, "entityKeysCRC", "map entity", added, mapFile->GetEntity( added )->epairs.GetString( "name" ) );	// E4-7
			break;
		}
		// 5: the records themselves, as written
		//puncho end
		if( SndEntityKeysCRC( entities, numRecords ) != header.entityKeysCRC )
		{
			idStr::Copynz( state, "off (stale: entityKeysCRC)", stateSize );
			break;
		}

		// R-SB3-9.2 materialHash: each record's numbers resolved again, never creating a default material. A
		// _acoustic_ name is synthetic (R-SB1a-24): its preset's numbers, fixed by bakerRevision, checked at step 5
		int materialDiffers = -1;
		for( int m = 0; m < numMaterials && materialDiffers == -1; m++ )
		{
			const char* name = strings + materials[m].nameOffset;
			if( idStr::Cmpn( name, "_acoustic_", 10 ) == 0 )
			{
				continue;
			}
			// a name with no declaration: Stage A recorded its implicit material's numbers, which a game that has not
			// loaded the model yet cannot ask for without creating that material (W4-4)
			//puncho - NPA: (A2) through the bake's rows when it asked for them (NULL: the rule without rows)
			acousticNumbers_t numbers;
			const idMaterial* material = declManager->FindMaterial( name, false );
			if( material != NULL )
			{
				// F2-17: flagging a previously baked material SURF_NOACOUSTIC (or as a shadow proxy) invalidates the bake immediately
				if( ( material->GetSurfaceFlags() & ( SURF_NOACOUSTIC | SURF_SHADOW_PROXY ) ) != 0 )
				{
					materialDiffers = m;
					continue;
				}
				AcousticResolveNumbers( material, rows, numbers );	//puncho - NPB
			}
			else
			{
				AcousticUndeclaredNumbers( name, rows, numbers );
			}
			if( memcmp( &numbers, materials[m].absorption, sizeof( numbers ) ) != 0 )
			{
				materialDiffers = m;
			}
		}
		if( materialDiffers != -1 )
		{
			//puncho start - NPA r1: (AXNPA-O-5) a material the rows moved, with a rows file missing or other than the bake's
			// (BAK_BAKE_KEYS.rowsCRC), names that file as the cause; else the record, as before
			char field[96];
			if( rows != NULL && rows->crc != bakedRowsCRC )
			{
				if( rows->read == 0 )
				{
					idStr::snPrintf( field, sizeof( field ), "acoustics/rows.txt missing (the bake read crc %08x)", ( unsigned int )bakedRowsCRC );
				}
				else
				{
					idStr::snPrintf( field, sizeof( field ), "acoustics/rows.txt changed (crc %08x, the bake read %08x)", ( unsigned int )rows->crc,
									 ( unsigned int )bakedRowsCRC );
				}
			}
			else
			{
				idStr::Copynz( field, "materialHash", sizeof( field ) );
			}
			SndAcoustics_StaleRecord( state, stateSize, field, "material", materialDiffers, strings + materials[materialDiffers].nameOffset );
			//puncho end
			break;
		}
		// every record equals its resolved numbers, so the hash over the records is the hash over the numbers
		if( SndMaterialHash( materials, numMaterials, strings ) != header.materialHash )
		{
			idStr::Copynz( state, "off (stale: materialHash)", stateSize );
			break;
		}

		// R-SB3-9.3 scriptCRC: SB1a's walk in the game's compile order, then the sum over the script-named static
		// candidates (func_static and misc_model, DR-148 Y2). No
		// pacifier between files (W4-1): each call would be one more place an Error can be raised inside the load
		acousticScriptSink_t sink;
		sink.file = AcousticTokenSink;
		sink.context = &tokens;
		AcousticScriptWalk( mapFile->GetName(), sink );
		if( AcousticScriptCRC( tokens, *mapFile, kinds, numEntities ) != head.scriptCRC )	//puncho - DR-148: kinds is per map entity
		{
			idStr::Copynz( state, "off (stale: scriptCRC)", stateSize );
			break;
		}

		// R-SB3-9.4 payloadCRC, working tree only: the whole file with its own 4 bytes as 0, in file order. The block
		// and this section come from memory; only the bytes outside both are read: the gap before the section (in the
		// off engine a two-section file's 0x107 and 0x108, R1b2a) and what lies after it, its padding (W4-7)
		if( full )
		{
			static const byte zero[4] = { 0, 0, 0, 0 };
			const int crcOffset = ( int )offsetof( sndFileHeader_t, payloadCRC );
			unsigned int crc;
			CRC32_InitChecksum( crc );
			CRC32_UpdateChecksum( crc, block, crcOffset );
			CRC32_UpdateChecksum( crc, zero, ( int )sizeof( zero ) );
			CRC32_UpdateChecksum( crc, block + crcOffset + sizeof( zero ), step1Bytes - crcOffset - ( int )sizeof( zero ) );
			const int sectionStart = ( int )section->offset;
			const int sectionEnd = sectionStart + sectionBytes;		// inside the file, step 7
			int filePos = sectionEnd;								// where the section's read left the file
			// the gap between the block and the section
			bool readOk = SndAcoustics_CRCFileRange( file, filePos, step1Bytes, sectionStart, crc );
			// the part of the section past the block (all of it unless the section overlaps step 1)
			const int fromBuffer = Max( step1Bytes, sectionStart );
			if( readOk && sectionEnd > fromBuffer )
			{
				CRC32_UpdateChecksum( crc, buffer + ( fromBuffer - sectionStart ), sectionEnd - fromBuffer );
			}
			// what lies after the section: today its padding
			readOk = readOk && SndAcoustics_CRCFileRange( file, filePos, Max( step1Bytes, sectionEnd ), fileLength, crc );
			CRC32_FinishChecksum( crc );
			if( !readOk || crc != header.payloadCRC )
			{
				idStr::Copynz( state, "off (stale: payloadCRC)", stateSize );
				break;
			}
		}
		passed = true;
	}
	while( false );

	Mem_Free16( buffer );
	scratch = NULL;
	return passed;
}
//puncho end

/*
========================
idSoundWorldLocal::LoadMapAcoustics

R-SB3-4. Main thread, inside LOAD_ACOUSTICS. Steps in order; the first failure leaves through the one exit
(R-SB3-34) with acoustics NULL and nothing allocated. acoustics is set last, so a pacifier render during the load
runs the ungated arm. An Error raised from step 4 through step 8 leaks nothing: the file, the block and step 8's
buffer are the world's (ReleaseAcousticsLoad, W4-3). The cover ends at step 9's graph allocation: from there to
step 13 the graph and the object are held by locals only, so nothing there may raise, SB4's and SA3's hooks at
steps 11 and 12 included (D-40).
========================
*/
void idSoundWorldLocal::LoadMapAcoustics( const char* mapName, unsigned int mapGeometryCRC, const idMapFile* mapFile )
{
	// D-8: the log follows the world this was last called on
	soundSystemLocal.acousticsGameWorld = this;

	// step 0: a block left by a load that never reached its shutdown; the menu world has no render world
	if( acoustics != NULL || acousticsParked != NULL )
	{
		FreeMapAcoustics();
	}
	ReleaseAcousticsLoad();		//puncho SB3-W (W4-3): what a load an Error unwound still held
	if( renderWorld == NULL )
	{
		idStr::snPrintf( acousticsLine, sizeof( acousticsLine ), "acoustics: %s off (no render world)", mapName );
		common->Warning( "%s", acousticsLine );
		return;
	}

	char				state[96];	//puncho - SB3-W: room for the named record of a working-tree mismatch
	const int			mode = s_acoustics.GetInteger();
	idFile*				file = NULL;
	int					fileLength = 0;
	sndFileHeader_t		header;
	byte*				block = NULL;
	idSoundAcoustics*	it = NULL;

	// section pointers into the block and their counts, from step 7
	const sndBakeArea_t*	areas = NULL;
	const int32*			cells = NULL;
	const sndBakeProbe_t*	probes = NULL;
	const sndReverb_t*		zones = NULL;
	const sndBakeDoor_t*	doors = NULL;
	const char*				doorStrings = NULL;
	int						numAreas = 0, numCells = 0, numProbes = 0, numZones = 0, numDoors = 0, doorStringBytes = 0;
#ifdef USE_SOUND_MIXER
	sndIRStoredMap_t		storedIR;	//puncho: R1b1, step 7's factory; borrows the block the object adopts at step 10
#else
	sndBakeKeys_t			offBakeKeys;	//puncho - NPA: the off engine's BAK_BAKE_KEYS, read by itself at step 6
	memset( &offBakeKeys, 0, sizeof( offBakeKeys ) );
	bool					offBakeKeysValid = false;
	bool					staleBakeKeys = false;
#endif

	state[0] = '\0';
	do
	{
		// step 1 is retired: at s_acoustics 0 the bake is read and parked, so that it can be switched on in the map;
		// step 2 is retired (DR-84); step 3
		if( mode != 0 && !soundSystemLocal.hardware.SupportsReverbCarrier() )	//puncho - SB4-C (D-47): two pointer tests on every load
		{
			idStr::Copynz( state, "off (no carrier)", sizeof( state ) );
			break;
		}

		// step 4: on every load that passed step 3; a miss is the whole cost of a map with no bake (C-SB2b)
		idStrStatic< MAX_OSPATH > path = mapName;
		path += ".sndbake";
		file = fileSystem->OpenFileRead( path );
		if( file == NULL )
		{
			idStr::Copynz( state, "off (no bake)", sizeof( state ) );
			break;
		}
		acousticsLoadFile = file;		//puncho SB3-W (W4-3): reachable from the world until the load releases it

		// step 5: the fixed checks of R-SB3-6, cheapest first; a file under 112 B fails at magic
		fileLength = file->Length();
		memset( &header, 0, sizeof( header ) );
		const int headerRead = file->Read( &header, SND_HEADER_SIZE );
		const char* staleField = NULL;
		if( headerRead != SND_HEADER_SIZE || header.magic != SND_MAGIC_BAKE )
		{
			staleField = "magic";
		}
		else if( header.version != SND_FORMAT_VERSION )
		{
			staleField = "version";
		}
		else if( header.bakerRevision != SND_BAKER_REVISION_BAKE )	//puncho: R1b2a (R-R1-18): one revision, one line for both engines
		{
			staleField = "bakerRevision";
		}
		else if( header.toolVersion != SND_TOOL_VERSION )
		{
			staleField = "toolVersion";
		}
		else if( header.numBands != SND_NUM_BANDS )
		{
			staleField = "numBands";
		}
		else if( ( uint64 )SND_HEADER_SIZE + header.payloadSize != ( uint64 )fileLength )
		{
			staleField = "payloadSize";
		}
		// numSections before step1Bytes: step1Bytes' lower bound is computed from it (L3-4)
		else if( header.numSections == 0 || header.numSections > SND_MAX_SECTIONS )
		{
			staleField = "numSections";
		}
		else if( ( uint64 )header.step1Bytes < ( uint64 )SND_HEADER_SIZE + ( uint64 )SND_SECTION_SIZE * header.numSections
				 || ( uint64 )header.step1Bytes > ( uint64 )fileLength || ( header.step1Bytes % 16 ) != 0 )
		{
			staleField = "step1Bytes";
		}
		else if( !SndSettingsValid( header.settings )
				 || !SndFloatsFinite( &header.settings.duration, ( int )sizeof( header.settings.duration ) )
				 || !SndFloatsFinite( &header.settings.irradianceMinDistance, ( int )sizeof( header.settings.irradianceMinDistance ) ) )
		{
			staleField = "settings";
		}
		else if( header.mapGeometryCRC != mapGeometryCRC )
		{
			staleField = "mapGeometryCRC";
		}
		if( staleField == NULL )
		{
			// step 5a: only now, every cheaper check passed, the render world computes the structure id (C-SB5g);
			// a real id is never 0, so 0 (an empty or failed world) never matches
			const uint64 structureId = renderWorld->GetMapCompileId();
			if( structureId == 0 || structureId != header.compileId )
			{
				staleField = "structure";
			}
		}
		if( staleField != NULL )
		{
			idStr::snPrintf( state, sizeof( state ), "off (stale: %s)", staleField );
			break;
		}

		// step 6: the step 1 block, in place (R-SB3-5)
#ifdef USE_SOUND_MIXER
		const int step1Bytes = ( int )header.step1Bytes;
#else
		//puncho: R1b2a (R-R1-21): the off engine reads the record part only: the directory, then the block to the 16-aligned
		// end of BAK_STRINGS (a two-section file's two sections stay on disk). Step 5 put the directory inside the file.
		sndSection_t recordDirectory[SND_MAX_SECTIONS];
		const int directoryBytes = SND_SECTION_SIZE * ( int )header.numSections;
		if( file->Read( recordDirectory, directoryBytes ) != directoryBytes )
		{
			idStr::Copynz( state, "off (stale: payloadSize)", sizeof( state ) );
			break;
		}
		const int step1Bytes = ( int )SndBakeRecordExtent( header, recordDirectory );
		if( step1Bytes == 0 )
		{
			idStr::Copynz( state, "off (stale: step1Bytes)", sizeof( state ) );
			break;
		}
		//puncho start - NPA: (A2) the off engine's block ends at BAK_STRINGS, so BAK_BAKE_KEYS' one record (useRows, which step 8
		// resolves the materials by) is read here by itself, then the file put back where the block's read starts
		for( int s = 0; s < ( int )header.numSections; s++ )
		{
			const sndSection_t& entry = recordDirectory[s];
			if( entry.id != BAK_BAKE_KEYS )
			{
				continue;
			}
			sndBakeKeys_t keys;
			const bool placed = entry.count == 1 && entry.size == SND_SIZE_BAKE_KEYS && ( uint64 )entry.offset + entry.size <= ( uint64 )fileLength;
			const bool read = placed && file->Seek( ( long )entry.offset, FS_SEEK_SET ) == 0 && file->Read( &keys, SND_SIZE_BAKE_KEYS ) == SND_SIZE_BAKE_KEYS;
			offBakeKeysValid = read && SndBakeKeysValid( keys );
			offBakeKeys = keys;
			//puncho - NPA r1: (AXNPA-N-2) an entry that is there and not a valid record is refused and named, misplaced or not
			if( file->Seek( ( long )( SND_HEADER_SIZE + directoryBytes ), FS_SEEK_SET ) != 0 || !offBakeKeysValid )
			{
				offBakeKeysValid = false;
				staleBakeKeys = true;
			}
		}
		if( staleBakeKeys )
		{
			idStr::Copynz( state, "off (stale: section BAK_BAKE_KEYS)", sizeof( state ) );
			break;
		}
		//puncho end
#endif
		block = ( byte* )Mem_Alloc16( step1Bytes, TAG_AUDIO );
		if( block == NULL )
		{
			idStr::Copynz( state, "off (no memory)", sizeof( state ) );
			break;
		}
		acousticsLoadBlock = block;		//puncho SB3-W (W4-3): reachable from the world until step 10 hands it on
		memcpy( block, &header, SND_HEADER_SIZE );
#ifdef USE_SOUND_MIXER
		int done = SND_HEADER_SIZE;
#else
		memcpy( block + SND_HEADER_SIZE, recordDirectory, directoryBytes );
		int done = SND_HEADER_SIZE + directoryBytes;
#endif
		while( done < step1Bytes )
		{
			const int chunk = Min( step1Bytes - done, SND_ACOUSTICS_READ_CHUNK );
			if( file->Read( block + done, chunk ) != chunk )
			{
				break;
			}
			done += chunk;
			common->UpdateLevelLoadPacifier();
		}
		if( done != step1Bytes )
		{
			idStr::Copynz( state, "off (stale: payloadSize)", sizeof( state ) );
			break;
		}

		// step 7: the directory and the step 1 sections, R-SB3-7. The file's own test is SndBakeStep1, the one the
		// compiler keeps or skips a bake by; step 5 established what it relies on (magic, version, numSections at
		// most SND_MAX_SECTIONS, the directory inside step1Bytes, step1Bytes inside the file). Then the two tests
		// against this render world
		sndBakeStep1_t step1;
#ifdef USE_SOUND_MIXER
		//puncho: R1b1 (R-R1-11): the factory runs this one SndBakeStep1 scan and publishes the stored map only on success.
		const uint32 badSection = SndIR_ValidateStoredMap( block, step1Bytes, fileLength, step1, storedIR );
#else
		const uint32 badSection = SndBakeStep1( block, step1Bytes, fileLength, step1 );
#endif
		if( badSection != 0 )
		{
			SndAcoustics_SectionStale( state, sizeof( state ), badSection );
			break;
		}
		areas = step1.areas;
		numAreas = step1.numAreas;
		cells = step1.cells;
		numCells = step1.numCells;
		probes = step1.probes;
		numProbes = step1.numProbes;
		zones = step1.zones;
		numZones = step1.numZones;
		doors = step1.doors;
		numDoors = step1.numDoors;
		doorStrings = step1.doorStrings;
		doorStringBytes = step1.doorStringBytes;
		if( numAreas != renderWorld->NumAreas() )
		{
			SndAcoustics_SectionStale( state, sizeof( state ), BAK_AREAS );
			break;
		}
		const int numRenderPortals = renderWorld->NumPortals();
		bool doorsBad = false;
		for( int d = 0; d < numDoors && !doorsBad; d++ )
		{
			doorsBad = ( doors[d].portal >= numRenderPortals );
		}
		if( doorsBad )
		{
			SndAcoustics_SectionStale( state, sizeof( state ), BAK_DOORS );
			break;
		}

		//puncho - NPA: (A2) the rows the bake's materials were resolved through, read now for step 8 and the wall rays when its
		// keys ask for them (a bake with no BAK_BAKE_KEYS: none, as revision 6)
		//puncho - NPB: (A review, AXNPA-C-1) into the world's load slot, which ReleaseAcousticsLoad frees unless step 10 takes it
#ifdef USE_SOUND_MIXER
		const bool loadRows = ( step1.bakeKeys != NULL && step1.bakeKeys->useRows != 0 );
#else
		const bool loadRows = ( offBakeKeysValid && offBakeKeys.useRows != 0 );
#endif
		SndAcousticRows_Free( acousticsLoadRows );		// none: step 0's release emptied the slot
		if( loadRows )
		{
			acousticsLoadRows = SndAcousticRows_Make( acousticsLoadRowsSerial );
		}
		//puncho - NPA r1: (AXNPA-O-5) the rows file the bake read (BAK_BAKE_KEYS.rowsCRC), for step 8 to name a missing or another one
#ifdef USE_SOUND_MIXER
		const uint32 bakedRowsCRC = loadRows ? step1.bakeKeys->rowsCRC : 0u;
#else
		const uint32 bakedRowsCRC = loadRows ? offBakeKeys.rowsCRC : 0u;
#endif

		//puncho SB3-W: step 8
		// the working-tree checks, R-SB3-8, -33, -9 (C-SB3); a packaged game with no mod runs none. The state gets
		// only what acousticsLine still holds after "acoustics: <map> ", so a named record is cut there, keeping its
		// closing parenthesis (W4-5). Limit: a map name up to 67 characters leaves room for the fixed part of every named
		// state; past that (out of scope, W4R-6) idStr::snPrintf prints its overflow warning and the line loses its
		// end. No clamp avoids it: the whole line is what does not fit
		const int lineRoom = ( int )sizeof( acousticsLine ) - idStr::Length( "acoustics:  " ) - idStr::Length( mapName );
		const int stateRoom = Max( 1, Min( ( int )sizeof( state ), lineRoom ) );
		if( !SndAcoustics_WorkingTree( file, fileLength, block, step1Bytes, step1.devcheck, mapFile, acousticsLoadScratch, state, stateRoom,
									   acousticsLoadRows, bakedRowsCRC ) )	//puncho - NPB: the load slot's rows; NPA r1: and the bake's rows CRC
		{
			break;
		}
#ifndef USE_SOUND_MIXER
		SndAcousticRows_Free( acousticsLoadRows );	//puncho - NPB: (A review, AXNPA-C-1) the off engine has no wall rays: step 8 was its use
#endif

		//puncho SB3-W: step 9
		// the portal graph, R-SB3-25 to -27 (C-SB5a, C-SB5b). Edges in area order, then GetPortal order: one per
		// directed portal, so 2 x NumPortals(). One block: edges, area records, states, door uses, in that order
		int numGraphEdges = 0;
		for( int a = 0; a < numAreas; a++ )
		{
			numGraphEdges += renderWorld->NumPortalsInArea( a );
		}
		const int graphEdgeBytes = numGraphEdges * ( int )sizeof( sndPortalEdge_t );
		const int graphAreaBytes = numAreas * ( int )sizeof( sndPortalArea_t );
		byte* graph = ( byte* )Mem_Alloc16( graphEdgeBytes + graphAreaBytes + numRenderPortals + numDoors, TAG_AUDIO );
		if( graph == NULL )
		{
			idStr::Copynz( state, "off (no memory)", sizeof( state ) );
			break;
		}
		sndPortalEdge_t* graphEdges = ( sndPortalEdge_t* )graph;
		sndPortalArea_t* graphAreas = ( sndPortalArea_t* )( graph + graphEdgeBytes );
		uint8* graphStates = graph + graphEdgeBytes + graphAreaBytes;
		uint8* graphDoorUse = graphStates + numRenderPortals;
		int maxAreaEdges = 0;
		int maxAreaEdgesArea = 0;
		int edge = 0;
		for( int a = 0; a < numAreas; a++ )
		{
			const int numAreaEdges = renderWorld->NumPortalsInArea( a );
			graphAreas[a].firstEdge = edge;
			graphAreas[a].numEdges = numAreaEdges;
			if( numAreaEdges > maxAreaEdges )
			{
				maxAreaEdges = numAreaEdges;
				maxAreaEdgesArea = a;
			}
			for( int i = 0; i < numAreaEdges; i++ )
			{
				// GetPortal walks the area's list: k^2 / 2 steps per area (C-SB5a)
				const exitPortal_t portal = renderWorld->GetPortal( a, i );
				sndPortalEdge_t& e = graphEdges[edge++];
				// the winding as the render world keeps it: its plane's side is not promised (R-SB3-30)
				e.w = portal.w;
				portal.w->GetPlane( e.plane );
				e.center = portal.w->GetCenter();
				portal.w->GetBounds( e.bounds );
				e.otherArea = portal.areas[1];
				e.portal = portal.portalHandle - 1;
				e.door = -1;
				e.flags = 0;
			}
		}
		for( int p = 0; p < numRenderPortals; p++ )
		{
			graphStates[p] = ( uint8 )renderWorld->GetPortalState( p + 1 );
		}
		// R-SB3-27: doors in file order; the first record on a portal keeps it. No game entity is read, the gate stays on.
		// The first 8 mismatches warn one by one, the rest in one line: a file's count is not bounded (W4-6)
		static const int SND_DOOR_WARNINGS = 8;
		int doorMismatches = 0;
		assert( numDoors <= 0x8000 );		// step 7: every index fits an edge's int16
		for( int d = 0; d < numDoors; d++ )
		{
			const sndBakeDoor_t& door = doors[d];
			// portal p joins area0 and area1, in either order, exactly when area0's list holds p's edge into area1
			int forward = -1;
			int reverse = -1;
			for( int j = graphAreas[door.area0].firstEdge, end = j + graphAreas[door.area0].numEdges; j < end && forward == -1; j++ )
			{
				forward = ( graphEdges[j].portal == door.portal ) ? j : -1;
			}
			for( int j = graphAreas[door.area1].firstEdge, end = j + graphAreas[door.area1].numEdges; j < end && reverse == -1; j++ )
			{
				reverse = ( graphEdges[j].portal == door.portal ) ? j : -1;
			}
			if( forward == -1 || reverse == -1 || graphEdges[forward].otherArea != door.area1 )
			{
				graphDoorUse[d] = SND_DOOR_MISMATCH;
				if( doorMismatches < SND_DOOR_WARNINGS )
				{
					common->Warning( "acoustics: %s door %d '%s' names portal %d between areas %d and %d, which it does not join; the door is not used",
									 mapName, d, doorStrings + door.nameOffset, door.portal, door.area0, door.area1 );
				}
				doorMismatches++;
			}
			else if( graphEdges[forward].door != -1 )
			{
				graphDoorUse[d] = SND_DOOR_SHADOWED;
			}
			else
			{
				graphEdges[forward].door = ( int16 )d;
				graphEdges[reverse].door = ( int16 )d;
				graphDoorUse[d] = SND_DOOR_USED;
			}
		}
		if( doorMismatches > SND_DOOR_WARNINGS )
		{
			common->Warning( "acoustics: %s %d more doors name a portal between areas it does not join; they are not used",
							 mapName, doorMismatches - SND_DOOR_WARNINGS );
		}

		// step 10: the object holds the block and step 9's graph from here
		it = new( TAG_AUDIO ) idSoundAcoustics;
		it->block = block;
		it->blockBytes = step1Bytes;
		block = NULL;
		acousticsLoadBlock = NULL;	//puncho SB3-W (W4-3): the object holds it from here
		it->areas = areas;
		it->cells = cells;
		it->probes = probes;
		it->zones = zones;
		it->doors = doors;
		it->doorStrings = doorStrings;
		it->numAreas = numAreas;
		it->numCells = numCells;
		it->numProbes = numProbes;
		it->numZones = numZones;
		it->numDoors = numDoors;
		it->doorStringBytes = doorStringBytes;
		//puncho - PB1: the two room sections step 7 validated (NULL and 0 in the off engine and a record-only file)
		it->probeRooms = step1.probeRooms;
		it->numProbeRooms = step1.numProbeRooms;
		it->rooms = step1.rooms;
		it->numRooms = step1.numRooms;
		it->numGroups = step1.numGroups;	//puncho - PB2a: the routes' count; numZones is the records' (rooms with the room sections)
		it->openings = step1.openings;		//puncho - PB3: the doorways step 7 validated (NULL and 0 with the rooms' sections)
		it->numOpenings = step1.numOpenings;
		//puncho - TE2: the echoes step 7 validated (NULL and 0 without BAK_PROBE_ECHOES and in the off engine)
		it->numEchoProbes = step1.numEchoProbes;
		it->echoPlanes = step1.echoPlanes;
		it->numEchoPlanes = step1.numEchoPlanes;
		it->echoTaps = step1.echoTaps;
		it->numEchoTaps = step1.numEchoTaps;
		//puncho - TE7a1: either version's records (SndBakeEchoProbeRead reads them); TE7e: version 2's
		it->echoVersion = step1.echoVersion;
		it->echoProbeRecords = step1.echoProbeRecords;
		it->echoProbeBytes = step1.echoProbeBytes;
		it->echoNumBins = step1.echoNumBins;
		it->statics = step1.statics;	//puncho - TE7f: placed at the first update the collision map is up (PlaceStatics)
		it->bakeKeys = step1.bakeKeys;	//puncho - NPA: NULL in the off engine and for a bake whose stage A keys were 0
		it->openingsAll = step1.openingsAll;
		it->numOpeningsAll = step1.numOpeningsAll;
		it->openingsAllRead = 0;
		it->zoneFoa = step1.zoneFoa;
		it->zoneFoaBins = step1.zoneFoaBins;
		it->rows = acousticsLoadRows;		//puncho - NPB: (A review, AXNPA-C-1) the object owns the load's table from here (NULL none)
		it->rowsSerial = acousticsLoadRowsSerial;
		acousticsLoadRows = NULL;
		//puncho - TE2r1: AXTE2C-2: a section of an echo version this build does not read plays as none, said once a load
		//puncho - TE7a1: this build reads versions 1 and 2
		//puncho - TE7e (DR-736): version 2 alone; a version 1 bake (builds 156 to 160) takes this line
		if( step1.echoSkippedVersion != 0 )
		{
			common->Warning( "acoustics: %s: BAK_PROBE_ECHOES version %u is not one this build reads (%d): the map plays without "
							 "traced echoes until it is rebaked", mapName, step1.echoSkippedVersion, SND_BAKE_ECHO_VERSION );
		}
#ifdef USE_SOUND_MIXER
		it->AdoptStoredIR( storedIR );	//puncho: R1b1, borrows it->block; DeleteAcoustics frees both
#endif
		it->graph = graph;			//puncho SB3-W: step 9's graph, freed with the object by DeleteAcoustics
		it->edges = graphEdges;
		it->areaEdges = graphAreas;
		it->states = graphStates;
		it->doorUse = graphDoorUse;
		it->numEdges = numGraphEdges;
		it->numPortals = numRenderPortals;
		it->maxAreaEdges = maxAreaEdges;
		it->maxAreaEdgesArea = maxAreaEdgesArea;
		it->statesChanged = false;
		it->armed = false;			// DR-52: armed at the load cut, R-SB3-13
		it->mesh = NULL;
		it->mapName = mapName;
		it->BuildPlaceTable();		//puncho - NPB: (B1) after step 8, a bake with A's cross-zone openings only; DeleteAcoustics frees it

		// step 11: the carrier's graph made or an idle one reused; a parked bake takes none until it is switched on
		const bool carrier = mode == 0 || soundSystemLocal.hardware.AcquireReverbCarrier();	//puncho - SB4-C (D-47): raises no Error
		if( !carrier )
		{
			DeleteAcoustics( it );
			it = NULL;
			idStr::Copynz( state, "off (no carrier)", sizeof( state ) );
			break;
		}
	}
	while( false );

	//puncho SB3-W (W4-3): closes the file and, on an off, frees the block the object never took
	ReleaseAcousticsLoad();

	// R-SB3-34: the one exit of every off of steps 1 to 9 and 11
	if( it == NULL )
	{
		//puncho - NPA: (A2) no bake, no rows; NPB: (A review) ReleaseAcousticsLoad above freed the load slot's table

		idStr::snPrintf( acousticsLine, sizeof( acousticsLine ), "acoustics: %s %s", mapName, state );
		if( mode == 2 )
		{
			common->Warning( "%s", acousticsLine );
		}
		else
		{
			common->Printf( "%s\n", acousticsLine );
		}
		soundSystemLocal.hardware.ReleaseIdleReverbGraph();	//puncho - SB4-C (R-SB4-25): one compare while no voice lists the bus or is pending
		return;
	}

	// steps 12 and 13
	if( mode == 0 )
	{
		ParkAcoustics( it );
		soundSystemLocal.hardware.ReleaseIdleReverbGraph();	// as every off of the load does
	}
	else
	{
		PublishAcoustics( it );
	}
	//puncho - NPA: a line of its own, only for a bake with stage A keys (a keys-0 bake prints what revision 6 printed)
	if( it->bakeKeys != NULL )
	{
		const sndBakeKeys_t& keys = *it->bakeKeys;
		common->Printf( "acoustics: %s stage A keys: openingsAll %d (%d openings across zones and doors), rows %d (%d lines, crc %08x), fitLate %d, durationAuto %d, field %.2f s (asked %.2f)\n",
						mapName, keys.openingsAll, it->numOpeningsAll, keys.useRows, SndAcousticRows_Lines( it ), ( unsigned int )keys.rowsCRC, keys.fitLate, keys.durationAuto,
						keys.fieldDuration, keys.askedDuration );
	}
	common->DPrintf( "acoustics: %s at most %d portal edges in one area (area %d)\n", mapName, it->maxAreaEdges, it->maxAreaEdgesArea );
}

/*
========================
idSoundWorldLocal::PublishAcoustics

The begin hooks, then the pointer last: steps 12 and 13 of a load, and a parked bake switched on again. The carrier is
held already. Raises no Error (D-43)
========================
*/
void idSoundWorldLocal::PublishAcoustics( idSoundAcoustics* it )
{
	assert( acoustics == NULL && acousticsParked == NULL );
	reverb.OnMapAcousticsLoaded( *it );	//puncho - SB4-L (D-48, TW-20): the director's line
	idSoundOcclusion::OnMapAcousticsLoaded( *this, *it );	//puncho - SA3-E (R-SA3-23): creates the world's occlusion object
	acoustics = it;
	idStr::snPrintf( acousticsLine, sizeof( acousticsLine ), "acoustics: %s on (%d probes, %d zones)", it->GetMapName(), it->numProbes, it->numZones );
	common->Printf( "%s\n", acousticsLine );
}

/*
========================
idSoundWorldLocal::UnhookAcoustics

The pointer goes first, so nothing reads the object while the end hooks run. The object is the caller's, to delete or park
========================
*/
idSoundAcoustics* idSoundWorldLocal::UnhookAcoustics()
{
	idSoundAcoustics* const it = acoustics;
	acoustics = NULL;
	idSoundOcclusion::OnMapAcousticsFreed( *this );	//puncho - SA3-E (R-SA3-23)
	reverb.OnMapAcousticsFreed();	//puncho - SB4-L (D-48, TW-20): the director's line; before the object is deleted
	return it;
}

/*
========================
idSoundWorldLocal::ParkAcoustics

s_acoustics 0: the world plays as one with no bake, and keeps the object for ResumeAcoustics
========================
*/
void idSoundWorldLocal::ParkAcoustics( idSoundAcoustics* it )
{
	assert( acoustics == NULL && acousticsParked == NULL );
	acousticsParked = it;
	idStr::snPrintf( acousticsLine, sizeof( acousticsLine ), "acoustics: %s off (s_acoustics 0)", it->GetMapName() );
	common->Printf( "%s\n", acousticsLine );
}

/*
========================
idSoundWorldLocal::ResumeAcoustics

s_acoustics back to 1 or 2 in the same map: what a load does after its file is read, with the load's own cut, so that
the bake is armed and every glide starts at its target. Called by Update before it takes the cut
========================
*/
void idSoundWorldLocal::ResumeAcoustics()
{
	idSoundAcoustics* const it = acousticsParked;
	acousticsParked = NULL;
	if( !soundSystemLocal.hardware.SupportsReverbCarrier() || !soundSystemLocal.hardware.AcquireReverbCarrier() )
	{
		idStr::snPrintf( acousticsLine, sizeof( acousticsLine ), "acoustics: %s off (no carrier)", it->GetMapName() );
		common->Warning( "%s", acousticsLine );
		DeleteAcoustics( it );
		return;
	}
	it->armed = false;
	it->statesChanged = false;
	it->openingsAllRead = 0;
	PublishAcoustics( it );
	ListenerCut( LCUT_LOAD );
}

/*
========================
idSoundWorldLocal::FreeMapAcoustics

R-SB3-15, at map shutdown inside LOAD_UNLOAD. The pointer goes first, so nothing reads the object while the hooks
run. Stores the line; prints nothing.
========================
*/
void idSoundWorldLocal::FreeMapAcoustics()
{
	// W4-3: an Error raised inside the load reaches here through Stop, UnloadMap and the game's MapShutdown before
	// its exception unwinds the load: the file closes and the block and step 8's buffer are freed now. Right only
	// because every path that reaches here while LoadMapAcoustics is on the stack ends in a throw (today one re-entry
	// point, the pacifier at step 6); a caller that returned instead would leave the load reading a freed block (W4R-5)
	ReleaseAcousticsLoad();
	if( acoustics == NULL && acousticsParked == NULL )
	{
		return;
	}
	idSoundAcoustics* it = ( acoustics != NULL ) ? UnhookAcoustics() : acousticsParked;
	acousticsParked = NULL;
	idStr::snPrintf( acousticsLine, sizeof( acousticsLine ), "acoustics: %s off (unloaded)", it->mapName.c_str() );
	DeleteAcoustics( it );
}

/*
========================
idSoundWorldLocal::DeleteAcoustics

L3-3: the one teardown of the object, for FreeMapAcoustics, a load that fails after step 10 and the world's
destructor. The callers run their hooks first.
========================
*/
void idSoundWorldLocal::DeleteAcoustics( idSoundAcoustics* it )
{
	//puncho - SB3-T (D-37): the one teardown covers unload, destructor and failed load; refusal holds no allocation
	if( it->mesh != &acousticsMeshRefused )
	{
		Mem_Free16( it->mesh );
	}
	Mem_Free16( it->placedStatics );	//puncho - TE7f: NULL until PlaceStatics
	Mem_Free16( it->placeTable );		//puncho - NPB: NULL without A's cross-zone openings
	Mem_Free16( it->graph );
	Mem_Free16( it->block );
	SndAcousticRows_Free( it->rows );	//puncho - NPA: (A2) the rows go with the bake that asked for them; NPB: its own, not every world's
	delete it;
}

/*
========================
idSoundWorldLocal::ReleaseAcousticsLoad

SB3-W (W4-3): the one release of what a load in progress holds: the open .sndbake, the step 1 block before step 10
takes it, step 8's buffer. The load's own exit calls it; so do step 0 of the next load, FreeMapAcoustics (which an
Error inside the load reaches through Stop before its exception unwinds) and the world's destructor. Three NULL
tests when nothing is held.
========================
*/
void idSoundWorldLocal::ReleaseAcousticsLoad()
{
	if( acousticsLoadFile != NULL )
	{
		fileSystem->CloseFile( acousticsLoadFile );
		acousticsLoadFile = NULL;
	}
	if( acousticsLoadBlock != NULL )
	{
		Mem_Free16( acousticsLoadBlock );
		acousticsLoadBlock = NULL;
	}
	SndAcousticRows_Free( acousticsLoadRows );	//puncho - NPB: (A review, AXNPA-C-1) a load's table that step 10 never took
	if( acousticsLoadScratch != NULL )
	{
		Mem_Free16( acousticsLoadScratch );
		acousticsLoadScratch = NULL;
	}
}
