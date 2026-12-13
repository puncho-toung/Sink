//puncho - SB3 (R-SB3-30): the baked acoustics of one loaded map, as SB4 and SA3 read it
#ifndef __SND_ACOUSTICS_H__
#define __SND_ACOUSTICS_H__

#include "snd_acousticfile.h"

//puncho start - SB3-T (R-SB3-16, R-SB3-17, R-SB3-31): developer tools, off by default
extern idCVar s_acousticsShow;
extern idCVar s_acousticsLog;
void ListAcoustics_f( const idCmdArgs& args );
void AcousticsLog_Frame();
void AcousticsLog_Close();
//puncho end

/*
===============================================================================

	idSoundAcoustics is made by idSoundWorldLocal::LoadMapAcoustics when every check of the map's .sndbake has
	passed (step 10 of R-SB3-4) and deleted by FreeMapAcoustics or the world's destructor. Main thread only. Every
	pointer is valid from step 10 of the load to that delete; nothing is writable from outside SB3. The section
	pointers point into the step 1 block as read from the file: nothing is copied, converted or indexed but the
	portal graph.

===============================================================================
*/

struct sndPortalEdge_t					// 72 bytes, one per directed portal; static_assert
{
	const idWinding*  w;				// the render world's; lives until its next InitFromMap
	idPlane           plane;			// w->GetPlane(); orientation as the render world's winding gives it
	idVec3            center;			// w->GetCenter()
	idBounds          bounds;			// over w's points
	int32             otherArea;		// GetPortal().areas[1]
	int32             portal;			// double portal index = handle - 1
	int16             door;				// BAK_DOORS index or -1
	uint16            flags;			// 0 in step 1
};
struct sndPortalArea_t { int32 firstEdge; int32 numEdges; };   // 8 bytes
enum sndDoorUse_t { SND_DOOR_USED = 0, SND_DOOR_MISMATCH = 1, SND_DOOR_SHADOWED = 2 };

//puncho start - TE7f (TE7F-DESIGN 1): a static the echoes' traces see beside model 0 (snd_reverb.cpp's SndStatics_Translation):
// a BAK_STATICS `static brushes` record whose .cm model play found once by name, unscaled, its box placed by the record
//puncho - TE7g: and grown 1 unit holding the record's (the mesh kept a part of the model). The rest of the records are
// counted only (idSoundAcoustics::PlaceStatics)
#define SND_STATICS_TRACED_MAX	1024		// placed and traced at most; past it counted
struct sndPlacedStatic_t					// 76 bytes
{
	idBounds          bounds;				//puncho - TE7g: the placed model's: world (TE7f: the record's)
	idMat3            axis;					// the record's
	idVec3            origin;				// the record's
	int32             model;				// the .cm model's handle (cmHandle_t)
};
//puncho end

struct acousticRows_t;		//puncho - NPB: (A review) acoustic_shared.h's, owned by the object below
//puncho - NPB r1: (AXNPB-C-2) a segment test beside a place trace: true when something the trace does not see (a shut door)
// lies across the segment from a to b
typedef bool ( *sndSegmentBlocked_t )( const void* context, const idVec3& a, const idVec3& b );

static_assert( sizeof( sndPortalEdge_t ) == 72, "sndPortalEdge_t is 72 B" );
static_assert( sizeof( sndPortalArea_t ) == 8, "sndPortalArea_t is 8 B" );

class idSoundAcoustics
{
public:
	const sndFileHeader_t&   GetHeader() const;
	const sndSettings_t&     GetSettings() const;               // GetHeader().settings
	int                      NumAreas() const;
	const sndBakeArea_t*     GetAreas() const;                  // NumAreas() records
	int                      NumCells() const;
	const int32*             GetCells() const;
	int                      NumProbes() const;
	const sndBakeProbe_t*    GetProbes() const;
	//puncho - PB2a: the records BAK_ZONES holds, and the responses: one a room with the room sections (room z < NumGroups()
	// is group z's main room, the rest follow), else one a group. Everything per room is sized by it
	int                      NumZones() const;
	const sndReverb_t*       GetZones() const;
	//puncho - PB2a: the groups (the zone builder's zones; BAK_AREAS.zone): everything that routes is keyed by them
	int                      NumGroups() const;
	//puncho - PB1: the rooms cut by the bake's rays; 0 and NULL when the file has none (the off engine never reads them)
	int                      NumProbeRooms() const;             // NumProbes() or 0
	const int32*             GetProbeRooms() const;             // each probe's room, in GetProbes() order
	int                      NumRooms() const;
	const sndBakeRoom_t*     GetRooms() const;
	//puncho - PB3: the doorways between rooms of one group (BAK_ROOM_OPENINGS); 0 and NULL without the room sections
	int                      NumOpenings() const;
	const sndBakeOpening_t*  GetOpenings() const;
	//puncho start - TE2 (TE-DESIGN D5): the probes' traced echoes (BAK_PROBE_ECHOES); 0 and NULL when the file has none (a
	// bake with acoustic_echoes 0, an older bake) and always in the off engine
	//puncho - TE7e (DR-736): and for a version 1 section (builds 156 to 160): none, until the map is rebaked
	int                      NumEchoProbes() const;             // NumProbes() or 0
	int                      NumEchoPlanes() const;
	const sndBakeEchoPlane_t* GetEchoPlanes() const;            // the planes the taps name
	int                      NumEchoTaps() const;
	const sndBakeEchoTap_t*  GetEchoTaps() const;               // each probe's run [firstTap, firstTap + numTaps); TE7a1: + numLate
	//puncho end
	//puncho start - TE7a1 (TE7-DESIGN D4): either version's probe record through one view (snd_acousticfile.h's
	// SndBakeEchoProbeRead): its run's first tap, window A's count (version 1: all), window B's (version 1: 0), the share,
	// the early sums (version 1's stored, version 2's from T's bins 0..7) and version 2's T
	//puncho - TE7e: version 2's record alone
	uint32                   EchoVersion() const;               // SND_BAKE_ECHO_VERSION; 0 without echoes
	int                      EchoNumBins() const;               // T's bins a band; 0 without echoes
	bool                     GetEchoProbe( int probe, sndEchoProbeView_t& out ) const;	// false, out zeroed, with none or out of range
	//puncho end
	//puncho start - TE7f (TE7F-DESIGN 1): BAK_STATICS' records (0 without it: the map plays as build 172) and the statics placed
	// from them once the collision map is up. The map's collision models load after the acoustics (idGameLocal::LoadMap), so
	// the reverb's first update that can trace calls PlaceStatics; until then, and with none placed, the traces are model 0's
	int                      NumStaticRecords() const;
	bool                     StaticsPending() const;            // records not yet placed
	void                     PlaceStatics();                    // once; finds, checks and places them, one console line
	int                      NumPlacedStatics() const;
	const sndPlacedStatic_t* GetPlacedStatics() const;
	//puncho end
	//puncho start - PB2b (D6, trap 3): the rooms by place, snd_acousticfile.h's plain rules on this bake's sections
	int                      RoomOfPoint( int area, const idVec3& pos ) const;	// -1 with no room sections: callers do as before
	int                      ProbeOfPoint( int area, const idVec3& pos ) const;	//puncho - PB5: the probe that rule finds, -1 none
	int                      GroupOfRoom( int room ) const;		// BAK_ROOMS.zone; with no room sections the room itself; -1 out of range
	int                      RoomNearestProbes( int room, const idVec3& pos, int out[SND_ROOM_TAKE_PROBES] ) const;
	int                      RoomsNearPoint( int area, const idVec3& pos, int exclude, int* list, int count, int max ) const;
	//puncho end
	//puncho start - NPA: (NP-DESIGN r1 A1, A2, A4) BAK_BAKE_KEYS (NULL when the bake's four stage A keys were 0: then useRows
	// is 0) and BAK_ROOM_OPENINGS_ALL (0 without it, and always in the off engine). No play reads the second at stage A: every
	// read goes through GetOpeningAll, which counts it (OpeningsAllRead, the gate's "none read at switch 0")
	const sndBakeKeys_t*     GetBakeKeys() const;
	bool                     UseRows() const;
	bool                     GetZoneFoa( int zone, const int16*& data, int& numBins ) const;
	//puncho - NPB: (A review, AXNPA-C-1) the rows table this object owns (step 10 takes the load's; DeleteAcoustics frees it), NULL
	// without one, and its serial (0 none)
	const acousticRows_t*    Rows() const { return rows; }
	unsigned int             RowsSerial() const { return rowsSerial; }
	int                      NumOpeningsAll() const;
	const sndBakeOpening_t*  GetOpeningAll( int opening ) const;	// NULL out of range
	int                      OpeningsAllRead() const;
	//puncho end
	//puncho start - NPB: (NP-DESIGN r2 B1) a point's room with no area. HasOpeningsAll: the bake holds A's cross-zone openings
	// (its keys asked for them); B acts only on such a bake. The place table (cell -> probes, map-wide, hash buckets) is made at
	// step 10 of a load whose bake has them and its room sections whole, its own allocation, freed in DeleteAcoustics. PlaceLabel:
	// the room of the nearest probe of the point's 27 lattice cells, in any area, that one trace (SndStatics_Translation) reaches,
	// nearest first, at most SND_PLACE_TRIES tried; trace false tries none; none reached: the nearest's. -1 with no table, no
	// lattice cell or no probe in the 27 cells. probe: the probe taken; traces: the traces it made added
#define SND_PLACE_TRIES          4
	//puncho - NPB r1: (AXNPB-O-3, -C-2, -N-2) tries: the kept probes traced, nearest first, at most SND_PLACE_KEPT (the listener's
	// all, a sound's SND_PLACE_TRIES; 0 none: the trace-free label, the nearest alone kept). reached: one of them was seen, or none
	// was tried; with none seen the nearest's room is still returned and the caller decides (he keeps his P). blocked: a test beside
	// each trace (the shut doors' windings, snd_occlusion.cpp), NULL none
#define SND_PLACE_KEPT           16
	bool                     HasOpeningsAll() const;
	int                      PlaceLabel( const idVec3& pos, int tries, int& probe, int& traces, bool& reached, sndSegmentBlocked_t blocked = NULL,
										 const void* blockedContext = NULL ) const;
	int                      PlaceTableBytes() const;
	int                      PlaceTableEntries() const;
	//puncho end
	int                      NumDoors() const;
	const sndBakeDoor_t*     GetDoors() const;
	const char*              GetDoorName( int door ) const;     // "" when out of range
	sndDoorUse_t             GetDoorUse( int door ) const;
	int                      NumEdges() const;                  // 2 x NumPortals()
	const sndPortalEdge_t*   GetEdges() const;
	const sndPortalArea_t*   GetAreaEdges() const;              // NumAreas() records
	int                      NumPortals() const;                // double portals
	const uint8*             GetPortalStates() const;           // NumPortals() blockingBits, this frame's read
	bool                     PortalStatesChanged() const;
	int                      MaxAreaEdges() const;              // k_max, with MaxAreaEdgesArea()
	int                      MaxAreaEdgesArea() const;
	bool                     IsArmed() const;
	const char*              GetMapName() const;
	uint64                   GetCompileId() const;
#ifdef USE_SOUND_MIXER
	//puncho: R1b1 (R-R1-11, DR-446): NONE until a load, then B1 or B2; the stored map only for B2.
	sndIRBakeKind_t          GetIRBakeKind() const;
	const sndIRStoredMap_t*  GetStoredIR() const;
	bool                     GetZoneIR( int zone, sndIRStoredView_t& out ) const;
#endif
private:
	friend class idSoundWorldLocal;     // SB3's load, free, ListenerPass and tools
	byte*  block;  int blockBytes;     // step 1 block, Mem_Alloc16
	const sndBakeArea_t*  areas;  const int32* cells;  const sndBakeProbe_t* probes;
	const sndReverb_t*    zones;  const sndBakeDoor_t* doors;  const char* doorStrings;
	int    numAreas, numCells, numProbes, numZones, numDoors, doorStringBytes;
	//puncho - PB1: into the block, as the sections above; set at step 10 of the load
	const int32*          probeRooms = NULL;  const sndBakeRoom_t* rooms = NULL;
	int    numProbeRooms = 0, numRooms = 0;
	const sndBakeOpening_t* openings = NULL;  int numOpenings = 0;	//puncho - PB3: as the room sections
	//puncho - TE2: as the openings, set at step 10 of the load
	const sndBakeEchoPlane_t* echoPlanes = NULL;  const sndBakeEchoTap_t* echoTaps = NULL;	//puncho - TE7e: version 1's echoProbes gone
	int    numEchoProbes = 0, numEchoPlanes = 0, numEchoTaps = 0;
	//puncho - TE7a1: the version, either version's probe records and their size, version 2's T bins (sndBakeStep1_t's)
	uint32 echoVersion = 0;  const byte* echoProbeRecords = NULL;  int echoProbeBytes = 0, echoNumBins = 0;
	int    numGroups = 0;                //puncho - PB2a: SndBakeStep1's, set at step 10 of the load
	//puncho - TE7f: BAK_STATICS (into the block, set at step 10) and the placed statics (Mem_Alloc16, freed by DeleteAcoustics)
	sndStaticsView_t statics = {};  sndPlacedStatic_t* placedStatics = NULL;  int numPlacedStatics = 0;  bool staticsPlaced = false;
	//puncho - NPA: into the block, set at step 10; the read count is the accessor's
	const sndBakeKeys_t* bakeKeys = NULL;  const sndBakeOpening_t* openingsAll = NULL;  int numOpeningsAll = 0;  mutable int openingsAllRead = 0;
	const int16* zoneFoa = NULL;  int zoneFoaBins = 0;
	//puncho - NPB: (A review, AXNPA-C-1) the rows table, the load's handed on at step 10 (mixer build), freed by DeleteAcoustics
	acousticRows_t*  rows = NULL;  unsigned int rowsSerial = 0;
	//puncho - NPB: the place table (BuildPlaceTable, step 10; Mem_Alloc16, freed by DeleteAcoustics): the buckets, then the entries
	void   BuildPlaceTable();
	byte*  placeTable = NULL;  int placeTableBytes = 0;  const int32* placeBuckets = NULL;  const int32* placeEntries = NULL;
	int    numPlaceBuckets = 0, numPlaceEntries = 0;
	byte*  graph;                     // one Mem_Alloc16: edges, area records, states, door uses
	sndPortalEdge_t* edges;  sndPortalArea_t* areaEdges;  uint8* states;  uint8* doorUse;
	int    numEdges, numPortals, maxAreaEdges, maxAreaEdgesArea;
	bool   statesChanged, armed;
	void*  mesh;                        //puncho - SB3-T (OP8-6): .sndmesh for bit 16, NULL until asked; refusal holds &acousticsMeshRefused, never freed
	idStrStatic< MAX_OSPATH > mapName;
#ifdef USE_SOUND_MIXER
	void             AdoptStoredIR( const sndIRStoredMap_t& map );	//puncho: R1b1 round 2 (DR-448): step 10's adoption, in one place
	sndIRBakeKind_t  irBakeKind = SND_IR_BAKE_NONE;	//puncho: R1b1, set by the load (step 10)
	sndIRStoredMap_t storedIR;					// borrows block; freed with it by DeleteAcoustics
#endif
};

// the accessors are inline: SB4's and SA3's gated lines read them every frame
ID_INLINE const sndFileHeader_t& idSoundAcoustics::GetHeader() const
{
	return *( const sndFileHeader_t* )block;
}

ID_INLINE const sndSettings_t& idSoundAcoustics::GetSettings() const
{
	return GetHeader().settings;
}

ID_INLINE int idSoundAcoustics::NumAreas() const
{
	return numAreas;
}

ID_INLINE const sndBakeArea_t* idSoundAcoustics::GetAreas() const
{
	return areas;
}

ID_INLINE int idSoundAcoustics::NumCells() const
{
	return numCells;
}

ID_INLINE const int32* idSoundAcoustics::GetCells() const
{
	return cells;
}

ID_INLINE int idSoundAcoustics::NumProbes() const
{
	return numProbes;
}

ID_INLINE const sndBakeProbe_t* idSoundAcoustics::GetProbes() const
{
	return probes;
}

ID_INLINE int idSoundAcoustics::NumZones() const
{
	return numZones;
}

ID_INLINE const sndReverb_t* idSoundAcoustics::GetZones() const
{
	return zones;
}

//puncho - PB2a
ID_INLINE int idSoundAcoustics::NumGroups() const
{
	return numGroups;
}

//puncho start - PB1
ID_INLINE int idSoundAcoustics::NumProbeRooms() const
{
	return numProbeRooms;
}

ID_INLINE const int32* idSoundAcoustics::GetProbeRooms() const
{
	return probeRooms;
}

ID_INLINE int idSoundAcoustics::NumRooms() const
{
	return numRooms;
}

ID_INLINE const sndBakeRoom_t* idSoundAcoustics::GetRooms() const
{
	return rooms;
}

//puncho - PB3
ID_INLINE int idSoundAcoustics::NumOpenings() const
{
	return numOpenings;
}

ID_INLINE const sndBakeOpening_t* idSoundAcoustics::GetOpenings() const
{
	return openings;
}
//puncho end

//puncho start - NPA
ID_INLINE const sndBakeKeys_t* idSoundAcoustics::GetBakeKeys() const
{
	return bakeKeys;
}

ID_INLINE bool idSoundAcoustics::UseRows() const
{
	return bakeKeys != NULL && bakeKeys->useRows != 0;
}

ID_INLINE bool idSoundAcoustics::GetZoneFoa( int zone, const int16*& data, int& numBins ) const
{
	if( zoneFoa == NULL || zoneFoaBins <= 0 || zone < 0 || zone >= numZones )
	{
		data = NULL;
		numBins = 0;
		return false;
	}
	data = zoneFoa + ( size_t )zone * SND_ZONE_FOA_DIRS * SND_NUM_BANDS * zoneFoaBins;
	numBins = zoneFoaBins;
	return true;
}

ID_INLINE int idSoundAcoustics::NumOpeningsAll() const
{
	return numOpeningsAll;
}

ID_INLINE const sndBakeOpening_t* idSoundAcoustics::GetOpeningAll( const int opening ) const
{
	if( opening < 0 || opening >= numOpeningsAll )
	{
		return NULL;
	}
	openingsAllRead++;
	return &openingsAll[opening];
}

ID_INLINE int idSoundAcoustics::OpeningsAllRead() const
{
	return openingsAllRead;
}
//puncho end

//puncho start - NPB
ID_INLINE bool idSoundAcoustics::HasOpeningsAll() const
{
	return bakeKeys != NULL && bakeKeys->openingsAll != 0;
}

ID_INLINE int idSoundAcoustics::PlaceTableBytes() const
{
	return placeTableBytes;
}

ID_INLINE int idSoundAcoustics::PlaceTableEntries() const
{
	return numPlaceEntries;
}
//puncho end

//puncho start - TE2
ID_INLINE int idSoundAcoustics::NumEchoProbes() const
{
	return numEchoProbes;
}

ID_INLINE int idSoundAcoustics::NumEchoPlanes() const
{
	return numEchoPlanes;
}

ID_INLINE const sndBakeEchoPlane_t* idSoundAcoustics::GetEchoPlanes() const
{
	return echoPlanes;
}

ID_INLINE int idSoundAcoustics::NumEchoTaps() const
{
	return numEchoTaps;
}

ID_INLINE const sndBakeEchoTap_t* idSoundAcoustics::GetEchoTaps() const
{
	return echoTaps;
}
//puncho end

//puncho start - TE7a1
ID_INLINE uint32 idSoundAcoustics::EchoVersion() const
{
	return echoVersion;
}

ID_INLINE int idSoundAcoustics::EchoNumBins() const
{
	return echoNumBins;
}

ID_INLINE bool idSoundAcoustics::GetEchoProbe( const int probe, sndEchoProbeView_t& out ) const
{
	if( echoProbeRecords == NULL || probe < 0 || probe >= numEchoProbes )
	{
		memset( &out, 0, sizeof( out ) );
		return false;
	}
	SndBakeEchoProbeRead( echoProbeRecords, echoProbeBytes, echoNumBins, probe, out );
	return true;
}
//puncho end

//puncho start - TE7f
ID_INLINE int idSoundAcoustics::NumStaticRecords() const
{
	return statics.numStatics;
}

ID_INLINE bool idSoundAcoustics::StaticsPending() const
{
	return !staticsPlaced && statics.numStatics > 0;
}

ID_INLINE int idSoundAcoustics::NumPlacedStatics() const
{
	return numPlacedStatics;
}

ID_INLINE const sndPlacedStatic_t* idSoundAcoustics::GetPlacedStatics() const
{
	return placedStatics;
}
//puncho end

//puncho start - TE7f (TE7F-DESIGN 1): the echoes' one point trace, for the probe pick, the ring, the legs and the on-wall rays:
// model 0 as before, then each static the bake took in and play placed (idSoundAcoustics::PlaceStatics) whose world box,
// grown by a unit, meets the segment's, by the same call at its record's place, CONTENTS_SOLID whatever its solid key says
// (the bake took its brushes); the least fraction is kept with its contact (Translation gives the contact in world space).
// Six compares a static a trace; with none placed (a bake without BAK_STATICS: every map baked before TE7f) model 0's alone
//puncho - TE7g (TE7G-DESIGN 1): moved here from snd_reverb.cpp, one body for the echo sites and the wall rays (snd_occlusion.cpp's
// WallTrace); returns which answered: -1 model 0 (or no hit), else the placed static's index. The echo sites ignore it
//puncho - TE7g (step 4): gathered, when given, the placed statics to test, ascending (the wall rays' list for one sound); NULL all
ID_INLINE int SndStatics_Translation( trace_t& trace, const idVec3& start, const idVec3& end, const idSoundAcoustics* acoustics,
									  const int* gathered = NULL, const int numGathered = 0 )
{
	collisionModelManager->Translation( &trace, start, end, NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
	const int count = ( gathered != NULL ) ? numGathered : acoustics->NumPlacedStatics();
	if( count <= 0 )
	{
		return -1;
	}
	const sndPlacedStatic_t* statics = acoustics->GetPlacedStatics();
	idBounds segment;
	segment.Clear();
	segment.AddPoint( start );
	segment.AddPoint( end );
	segment.ExpandSelf( 1.0f );
	//puncho - TE7f c1 (the 1,024-static run): a box the segment's box meets is then tested against the segment itself, by slabs,
	// over [0, the least fraction so far]: a slanted ray's box meets many a static the ray passes far from, and one met only
	// beyond the first hit cannot be nearer (the box is grown by a unit, so no static the trace would hit is passed over)
	const idVec3 dir = end - start;
	float inverse[3];
	for( int k = 0; k < 3; k++ )
	{
		inverse[k] = ( idMath::Fabs( dir[k] ) > 1e-6f ) ? 1.0f / dir[k] : 0.0f;
	}
	int answered = -1;
	for( int i = 0; i < count; i++ )
	{
		const int s = ( gathered != NULL ) ? gathered[i] : i;	//puncho - TE7g (step 4)
		const sndPlacedStatic_t& placed = statics[s];
		if( placed.bounds[0].x > segment[1].x || placed.bounds[1].x < segment[0].x || placed.bounds[0].y > segment[1].y ||
				placed.bounds[1].y < segment[0].y || placed.bounds[0].z > segment[1].z || placed.bounds[1].z < segment[0].z )
		{
			continue;
		}
		float enter = 0.0f, leave = trace.fraction;
		for( int k = 0; k < 3 && enter <= leave; k++ )
		{
			if( inverse[k] == 0.0f )
			{
				continue;		// along the slab: the box test above has it inside (start's coordinate is end's)
			}
			const float a = ( placed.bounds[0][k] - 1.0f - start[k] ) * inverse[k];
			const float b = ( placed.bounds[1][k] + 1.0f - start[k] ) * inverse[k];
			enter = Max( enter, Min( a, b ) );
			leave = Min( leave, Max( a, b ) );
		}
		if( enter > leave )
		{
			continue;
		}
		trace_t hit;
		collisionModelManager->Translation( &hit, start, end, NULL, mat3_identity, CONTENTS_SOLID, placed.model, placed.origin, placed.axis );
		if( hit.fraction < trace.fraction )
		{
			trace = hit;
			answered = s;
		}
	}
	return answered;
}
//puncho end

//puncho - PB2b: the load proved every BAK_ROOMS.zone a group (SndBakeRoomsValid)
ID_INLINE int idSoundAcoustics::GroupOfRoom( const int room ) const
{
	if( rooms != NULL )
	{
		return ( room >= 0 && room < numRooms ) ? rooms[room].zone : -1;
	}
	return ( room >= 0 && room < numGroups ) ? room : -1;
}

#ifdef USE_SOUND_MIXER
ID_INLINE sndIRBakeKind_t idSoundAcoustics::GetIRBakeKind() const
{
	return irBakeKind;
}

ID_INLINE const sndIRStoredMap_t* idSoundAcoustics::GetStoredIR() const
{
	return ( irBakeKind == SND_IR_BAKE_B2 && storedIR.IsValid() ) ? &storedIR : NULL;
}

ID_INLINE bool idSoundAcoustics::GetZoneIR( int zone, sndIRStoredView_t& out ) const
{
	return irBakeKind == SND_IR_BAKE_B2 && storedIR.GetZoneIR( zone, out );
}

ID_INLINE void idSoundAcoustics::AdoptStoredIR( const sndIRStoredMap_t& map )
{
	storedIR = map;
	irBakeKind = map.IsValid() ? SND_IR_BAKE_B2 : SND_IR_BAKE_B1;
}
#endif

ID_INLINE int idSoundAcoustics::NumDoors() const
{
	return numDoors;
}

ID_INLINE const sndBakeDoor_t* idSoundAcoustics::GetDoors() const
{
	return doors;
}

ID_INLINE const char* idSoundAcoustics::GetDoorName( int door ) const
{
	if( door < 0 || door >= numDoors )
	{
		return "";
	}
	return doorStrings + doors[door].nameOffset;		// checked against the string table at load, step 7
}

ID_INLINE sndDoorUse_t idSoundAcoustics::GetDoorUse( int door ) const
{
	assert( doorUse != NULL && door >= 0 && door < numDoors );
	return ( sndDoorUse_t )doorUse[door];
}

ID_INLINE int idSoundAcoustics::NumEdges() const
{
	return numEdges;
}

ID_INLINE const sndPortalEdge_t* idSoundAcoustics::GetEdges() const
{
	return edges;
}

ID_INLINE const sndPortalArea_t* idSoundAcoustics::GetAreaEdges() const
{
	return areaEdges;
}

ID_INLINE int idSoundAcoustics::NumPortals() const
{
	return numPortals;
}

ID_INLINE const uint8* idSoundAcoustics::GetPortalStates() const
{
	return states;
}

ID_INLINE bool idSoundAcoustics::PortalStatesChanged() const
{
	return statesChanged;
}

ID_INLINE int idSoundAcoustics::MaxAreaEdges() const
{
	return maxAreaEdges;
}

ID_INLINE int idSoundAcoustics::MaxAreaEdgesArea() const
{
	return maxAreaEdgesArea;
}

ID_INLINE bool idSoundAcoustics::IsArmed() const
{
	return armed;
}

ID_INLINE const char* idSoundAcoustics::GetMapName() const
{
	return mapName.c_str();
}

ID_INLINE uint64 idSoundAcoustics::GetCompileId() const
{
	return GetHeader().compileId;
}

//puncho start - NPA: (NP-DESIGN r1 A2) the rows of the armed bake, snd_acoustics.cpp. Read at each load that reaches step 7
// with a bake whose keys ask for rows (acoustics/rows.txt, fs_savepath first), freed at the next load, at every off of the load
// and in DeleteAcoustics (unload, failed load, the world's destructor). Main thread only
struct acousticNumbers_t;
class idMaterial;
// a material's numbers for the wall rays: useRows false is AcousticResolveNumbers' own rule; true its rows line by name, through
// a table by material pointer filled on first sight and emptied at every arm, disarm and decl reload (c_declReloads). false:
// material NULL
//puncho - NPB: (A review, AXNPA-C-1, AXNPA-N-1) the table is the bake object's own (idSoundAcoustics::Rows, NULL when its keys ask
// for none); the pointer table is keyed by its serial too, so another object's table, a new one or a reparsed decl file empties it
bool	SndAcousticRows_Resolve( const idMaterial* material, const idSoundAcoustics* acoustics, acousticNumbers_t& out );
// every live rows table's allocations (3 a table: its record, text and rows; the load slots' and the objects', every world's) and
// one object's lines, for listAcoustics and the leak gate
int		SndAcousticRows_Allocations();
int		SndAcousticRows_Lines( const idSoundAcoustics* acoustics );
//puncho end

#endif /* !__SND_ACOUSTICS_H__ */
