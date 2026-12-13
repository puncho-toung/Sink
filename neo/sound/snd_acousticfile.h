//puncho - SB1b (R-SB1b-16, R-SB1b-17, R-SB1b-18): the one format header of .sndmesh and .sndbake
#ifndef __SND_ACOUSTICFILE_H__
#define __SND_ACOUSTICFILE_H__

#include "../idlib/hashing/CRC32.h"
#if defined( USE_SOUND_MIXER ) || defined( DMAP )
//puncho: R1a2, shared wire validation has no synthesis linkage.
#include "snd_irbuilder.h"
#include <math.h>
#include <string.h>
//puncho: R1b2a (R-R1-18): each section's version, word 0 of its header; raised when its bytes change
#define SND_BAKE_ENERGY_VERSION	1
#define SND_BAKE_IR_VERSION		1
#endif

/*
===============================================================================

	Baked room acoustics: the file layout the map compiler writes (dmap Stage A writes .sndmesh, the bake writes
	.sndbake) and the game reads. Included by the engine (game, sound, dmap) and by the standalone compiler, so
	it uses idLib types only.

	A file is the 112-byte header, a directory of numSections sndSection_t in ascending id, then the sections in
	the same order. Every section starts at a 16-byte file offset and the file ends at one; every gap is zero.
	A section of records has size == count * SND_SIZE_*; a section of bytes (MSH_STRINGS, BAK_STRINGS,
	BAK_DEVCHECK) has count 0 and its size in bytes. Every word is little-endian; there is no pointer and no
	padding inside a record, so a record is written and hashed as its bytes.

===============================================================================
*/

// the layout is written and read as raw bytes
#if defined( __BYTE_ORDER__ )
	static_assert( __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "the acoustic files are little-endian" );
#elif defined( _MSC_VER ) && ( defined( _M_X64 ) || defined( _M_IX86 ) || defined( _M_ARM64 ) )
	// MSVC defines no byte-order macro; x64, x86 and ARM64 Windows are all little-endian
#else
	#error "the acoustic files are little-endian: check this target's byte order"
#endif

#define SND_HEADER_SIZE			112
#define SND_SECTION_SIZE		16
#define SND_MAX_SECTIONS		32			// the loader refuses more (S1C-16)
#define SND_MAGIC_MESH			0x4D444E53	// "SNDM"
#define SND_MAGIC_BAKE			0x42444E53	// "SNDB"
#define SND_FORMAT_VERSION		1
#define SND_NUM_BANDS			3			// 400 Hz, 2.5 kHz, 15 kHz

// R-SB1b-17 (DR-17): A is Stage A's, raised by SB1a (rules, tables) or SB1b (probes, writer)
//puncho - NPA: (NP-DESIGN r1 A2) 2: a material's numbers follow its own surface type first, then a rows line by name
// (acoustics/rows.txt, worldspawn acoustic_rows), and MSH_SETTINGS may carry the four stage A keys; the bake refuses a
// revision 1 .sndmesh (acoustic_bake.cpp), so a mesh resolved by the old rule is never baked
// 3: architectural metal & base presets (monotonically rising L/M/H absorption and panel scattering); original Valve
// thin-metal numbers preserved as the sheetmetal preset.
#define SND_BAKER_REVISION_A	3
// Stage B's revision: this one line is SB2's and SB0's from now on (SB2-I changes it; nothing else does)
//puncho: R1b2a (DR-452): a raise stales every bake in both engines and changes no layout; the directory says the layout
//puncho - PB1: 2, the mixer's layout gains BAK_PROBE_ROOMS and BAK_ROOMS after BAK_ZONE_IR; every old bake is stale
//puncho - PB2a: 3, in the mixer's layout BAK_ZONES, BAK_ZONE_ENERGY and BAK_ZONE_IR hold one record a room (index = room,
// rooms past the zone count after the zones' own), no longer one a zone: a revision-2 file's meaning changed, so it is stale
//puncho - PB3: 4, the mixer's layout gains BAK_ROOM_OPENINGS after BAK_ROOMS (step 1 ends with it); every old bake is stale
//puncho - PB5 (DR-699): 5, no layout change: PB4 changed what a keyless map bakes (openings at reach 2, re-measured
// openings) and how its rooms play, and PB4r1 the reach-2 pairs and the fold's default, so every older bake is stale
//puncho - CR1 (DR-768): 6, no layout change: a room is cut at its necks (acoustic_roomNeck, on by default), so a keyless map's
// rooms, records, responses and openings can change; every older bake is stale
//puncho - NPA: (NP-DESIGN r1 section 3) 7: two optional step 1 sections after BAK_STATICS (BAK_ROOM_OPENINGS_ALL,
// BAK_BAKE_KEYS), the late fit and the second pass; with the four stage A keys 0 a bake's sections are revision 6's byte
// for byte (the revision words apart)
//puncho - NPA r1: 8: a keys-1 map's BAK_ROOM_OPENINGS_ALL changed (doors apart, one opening a place, every door its own) and
// its second pass is sized otherwise, and the record-only layout may hold BAK_BAKE_KEYS: every older bake is stale (a
// revision 7 keys-1 bake would pass as up to date). With the four keys 0 the sections are still revision 6's byte for byte
#define SND_BAKER_REVISION_B	8
// .sndmesh.bakerRevision = A; .sndbake.bakerRevision = this
#define SND_BAKER_REVISION_BAKE	( ( SND_BAKER_REVISION_B << 16 ) | SND_BAKER_REVISION_A )
#define SND_TOOL_VERSION	0x00040801	// Steam Audio 4.8.1, as STEAMAUDIO_VERSION packs it; the bake asserts the two equal when it lands (SEAMS D-36)

// section ids; the directory lists them ascending, the sections lie in the file in the same order
enum sndSectionId_t
{
	MSH_SETTINGS	= 1,		// sndMeshSettings_t, one
	MSH_MATERIALS	= 2,		// sndMaterial_t
	MSH_VERTS		= 3,		// sndMeshVert_t
	MSH_TRIS		= 4,		// sndMeshTri_t
	MSH_TRIMAT		= 5,		// sndMeshTriMat_t
	MSH_AREAS		= 6,		// sndMeshArea_t
	MSH_CELLS		= 7,		// int32 probe index or -1
	MSH_PROBES		= 8,		// sndMeshProbe_t
	MSH_PORTALS		= 9,		// sndPortal_t, one per interAreaPortals entry (= the game's portal handle - 1)
	MSH_DOORS		= 10,		// sndMeshDoor_t
	MSH_ENTITIES	= 11,		// sndDevEntity_t
	MSH_STRINGS		= 12,		// bytes: offset 0 is ""; names in first reference order (materials, doors, entities)
	//puncho - TE7f (TE7F-DESIGN 1): the statics play places on the collision map, bytes (sndStaticsHead_t, its records, their
	// names); written only where the map has one, so a map without writes the twelve sections it wrote before
	MSH_STATICS		= 13,

	BAK_AREAS		= 0x101,	// sndBakeArea_t
	BAK_CELLS		= 0x102,	// int32 probe index or -1
	BAK_PROBES		= 0x103,	// sndBakeProbe_t
	BAK_ZONES		= 0x104,	// sndReverb_t, index = zone; //puncho - PB2a: index = room with the room sections (room z < groups is zone z's)
	BAK_DOORS		= 0x105,	// sndBakeDoor_t
	BAK_STRINGS		= 0x106,	// bytes: offset 0 is ""; the door names in door order
	//puncho: R1b2a (R-R1-19, R-R1-23): in every build, so the off engine can keep a two-section file; together or neither
	BAK_ZONE_ENERGY	= 0x107,
	BAK_ZONE_IR		= 0x108,
	//puncho - PB1: the rooms the bake cut from its own rays, after BAK_ZONE_IR in the mixer's layout; with the two above,
	// all four or none
	BAK_PROBE_ROOMS	= 0x109,	// int32 a probe, in BAK_PROBES order: its room
	BAK_ROOMS		= 0x10A,	// sndBakeRoom_t, index = room
	BAK_ROOM_OPENINGS	= 0x10B,	//puncho - PB3: sndBakeOpening_t, the doorways between rooms of one zone; with the four above, all five or none
	//puncho - TE2 (TE-DESIGN D5, D9): the probes' traced echoes, bytes, after BAK_ROOM_OPENINGS and the last of step 1 when
	// present; optional (worldspawn acoustic_echoes 0 writes none, and a file without it loads as before), never without the five
	BAK_PROBE_ECHOES	= 0x10C,
	//puncho - TE7f (TE7F-DESIGN 1): MSH_STATICS' bytes, copied by the bake; optional (a mesh without them writes none, and a
	// file without it plays as build 172), after BAK_PROBE_ECHOES (or BAK_ROOM_OPENINGS) and the last of step 1 when present
	BAK_STATICS		= 0x10D,
	//puncho start - NPA: (NP-DESIGN r1 A1, A2, A4) two optional step 1 sections after BAK_STATICS (SndBakeStep1 wants the ids
	// ascending), each needing the five: the openings A1 adds, and the keys the bake resolved with the field it used. Both are
	// absent when all four worldspawn keys are 0, so that bake's sections are revision 6's
	BAK_ROOM_OPENINGS_ALL	= 0x10E,	// sndBakeOpening_t: between rooms of two zones, and through doors (acoustic_openingsAll)
	BAK_BAKE_KEYS	= 0x10F,	// sndBakeKeys_t, one record (any of the four keys on)
	//puncho end
	BAK_ZONE_FOA	= 0x110,	// optional 1st-order Ambisonic directional ratios (Y, Z, X in Doom world SN3D) per room/band/bin
	BAK_DEVCHECK	= 0x180,	// bytes: sndDevHead_t, entities, materials, a copy of MSH_STRINGS
	BAK_SA_BATCH	= 0x301		// reserved for step 3; not written in step 1 (DR-19)
};

// MSH_TRIMAT flags
#define SND_TRI_PLUG			0x0001		// bit 0: a door plug
#define SND_TRI_TWO_SIDED		0x0002		// bit 1: two-sided (DR-37)

struct sndSettings_t
{
	int32		probeSpacing;			// S, units
	int32		probeSpacingZ;			// Sz, units
	int32		probeClearance;			// C, units
	int32		sealDoorways;
	int32		staticTriBudget;
	int32		preset;					// 0 final, 1 fast
	int32		rays;
	int32		bounces;
	float		duration;				// s
	int32		ambisonicOrder;
	int32		diffuseSamples;
	float		irradianceMinDistance;	// m
};

struct sndFileHeader_t
{
	uint32			magic;				// SND_MAGIC_MESH or SND_MAGIC_BAKE
	uint32			version;			// SND_FORMAT_VERSION
	uint64			compileId;			// the structure id (R-SB1b-29)
	uint32			mapGeometryCRC;
	uint32			bakerRevision;
	uint32			toolVersion;
	uint32			numBands;
	uint32			entityKeysCRC;
	uint32			materialHash;
	uint64			inputHash;
	sndSettings_t	settings;
	uint32			step1Bytes;			// .sndbake: file offset of the end of BAK_STRINGS, rounded up to 16
	uint32			payloadSize;		// bytes after the header
	uint32			payloadCRC;			// CRC32 over the whole file with these four bytes taken as 0
	uint32			numSections;
};

struct sndSection_t
{
	uint32		id;
	uint32		offset;					// file offset, a multiple of 16
	uint32		size;					// bytes, no pad
	uint32		count;					// records; 0 for a section of bytes
};

struct sndMeshSettings_t
{
	int32		probeSpacing;			// S
	int32		probeSpacingZ;			// Sz
	int32		probeClearance;			// C
	int32		sealDoorways;
	int32		staticTriBudget;
	uint32		scriptCRC;				// outside the input hash
	int32		rawRays;				// worldspawn acoustic_rays, 0 absent
	int32		rawBounces;				// worldspawn acoustic_bounces, 0 absent
	float		rawDuration;			// worldspawn acoustic_duration, 0 absent
	//puncho - PB1: was reserved (always 0); outside the input hash, as the three words above
	int32		rawRooms;				// worldspawn acoustic_rooms: 0 absent (rooms by rays), 1 rooms by rays, -1 the key's 0 (one room a zone)
};

//puncho start - PB4 (PB-DESIGN D9): the rooms' limits as worldspawn keys, raw as Stage A read them, 0 for a key absent (or
// whose text reads as 0, as the Stage B words). MSH_SETTINGS holds this record after sndMeshSettings_t only when one word
// is not 0: the section is then SND_SIZE_MESH_SETTINGS_ROOMS bytes, still one record (count 1), and a map with none of
// the keys writes the 40 B it wrote before. Outside the .sndmesh input hash, as the raw words above; the bake's own
// inputHash takes the resolved limits when they are not the defaults (SndBakeInputHashRooms, acoustic_file.cpp)
struct sndMeshRoomLimits_t
{
	float		rawDecayRatio;			// acoustic_roomDecayRatio: a room's mid decays within it, max over min
	float		rawLateDb;				// acoustic_roomLateDb: its late levels within it, dB
	float		rawSizeRatio;			// acoustic_roomSizeRatio: its room sizes within it, max over min
	int32		rawMinProbes;			// acoustic_roomMinProbes: rooms under it fold into a neighbour
	int32		rawMax;					// acoustic_roomMax: rooms a zone
	int32		rawMapMax;				// acoustic_roomMapMax: rooms a map (never under the zone count)
	//puncho - PB4r1 (DR-700): as rawRooms: 0 absent (the default, on), 1 the key not 0, -1 the key's 0 (off)
	int32		rawFoldByRecord;		// acoustic_roomFoldByRecord: 1 a small room folds by the rooms' mean raw records
	int32		rawOpeningReach;		// acoustic_openingReach: cells between two rooms' probes an opening is sought across
};

//puncho start - TE2 (TE-DESIGN D9): worldspawn acoustic_echoes (default 1; 0 writes no BAK_PROBE_ECHOES), raw as Stage A read
// it: 0 absent, 1 the key not 0, -1 the key's 0 (as rawRooms). MSH_SETTINGS holds this record after the room limits (all 0,
// the defaults, when no room key is set) only when the key is there: the section is then SND_SIZE_MESH_SETTINGS_ECHOES
// bytes, one record; a map without the key writes the 40 or 72 B it wrote before. Outside every input hash: the bake's
// skip compares BAK_PROBE_ECHOES' presence with it instead (acoustic_bake.cpp), so a keyless map, and one whose key is 0,
// keep build 152's bytes
//puncho - CR1 (DR-768): and worldspawn acoustic_roomNeck in the first reserved word: the record is there when either key is
// set. Its word: 0 absent (the default, 0.25), -1 the key's 0 (no neck test, the rooms as build 178), else the ratio in
// hundredths, rounded and clamped by Stage A to SND_ROOM_NECK_MIN..MAX (SndResolveRoomNeck). A keyless .sndmesh is unchanged
struct sndMeshEchoKeys_t
{
	int32		rawEchoes;				// acoustic_echoes
	int32		rawNeck;				// acoustic_roomNeck, hundredths //puncho - CR1: was reserved[0]
	int32		reserved[2];			// 0
};
//puncho end

//puncho start - NPA: (NP-DESIGN r1 section 3) the four stage A keys, raw as Stage A read them: 0 absent, 1 the key not 0, -1
// the key's 0 (as rawRooms); each is on unless its key reads 0. MSH_SETTINGS holds this record after the echo keys (zeros
// without them, and the room limits' zeros without those) only when one of the four is set: the section is then
// SND_SIZE_MESH_SETTINGS_KEYS bytes, one record, and a map with none of them writes what it wrote before. Outside the
// .sndmesh input hash; the bake's inputHash takes the resolved keys when any is off (SndBakeInputHashKeys, acoustic_file.cpp)
struct sndMeshBakeKeys_t
{
	int32		rawOpeningsAll;			// acoustic_openingsAll (A1): openings between every two rooms, zone borders and doors
	int32		rawRows;				// acoustic_rows (A2): untyped and undeclared names read acoustics/rows.txt
	int32		rawFitLate;				// acoustic_fitLate (A3): the decay fit's late window and the sparse test's late peak
	int32		rawDurationAuto;		// acoustic_durationAuto (A4): a second pass at the field the longest decay needs
};
// BAK_BAKE_KEYS' one record: the four keys as the bake resolved them (0 or 1 each, at least one 1: with all four 0 the
// section is absent) and the field it baked. The game reads useRows from here (the stale check, the wall rays); nothing
// else of it decides play
struct sndBakeKeys_t
{
	int32		openingsAll;
	int32		useRows;
	int32		fitLate;
	int32		durationAuto;
	float		askedDuration;			// s: the header's settings.duration
	float		fieldDuration;			// s: the field the written pass baked, askedDuration unless A4 ran a second pass
	uint32		rowsCRC;				// the rows table the .sndmesh's materials were checked against (0: none read); the log's
	int32		reserved;				// 0
};
// a raw key: absent (0) and the key not 0 (1) are on, the key's 0 (-1) off
ID_INLINE int32 SndResolveBakeKey( const int32 raw )
{
	return ( raw >= 0 ) ? 1 : 0;
}
// raw NULL (a .sndmesh without the record): all four on
ID_INLINE void SndResolveBakeKeys( const sndMeshBakeKeys_t* raw, sndBakeKeys_t& keys )
{
	memset( &keys, 0, sizeof( keys ) );
	keys.openingsAll	= SndResolveBakeKey( ( raw != NULL ) ? raw->rawOpeningsAll : 0 );
	keys.useRows		= SndResolveBakeKey( ( raw != NULL ) ? raw->rawRows : 0 );
	keys.fitLate		= SndResolveBakeKey( ( raw != NULL ) ? raw->rawFitLate : 0 );
	keys.durationAuto	= SndResolveBakeKey( ( raw != NULL ) ? raw->rawDurationAuto : 0 );
}
ID_INLINE bool SndBakeKeysAnyOn( const sndBakeKeys_t& keys )
{
	return keys.openingsAll != 0 || keys.useRows != 0 || keys.fitLate != 0 || keys.durationAuto != 0;
}
//puncho end

// the limits the rooms are cut by, resolved from the raw words (SndResolveRoomLimits); every map without the keys gets
// these defaults, build 149's constants. Ratios in hundredths and the late spread in 0.01 dB, so the likeness tests stay
// integer cross-multiplications of the estimator's quantisation steps (R-SB2-18) and decide exactly
struct sndRoomLimits_t
{
	int32		decayRatio;				// hundredths: 100 * max <= decayRatio * min of the mid decays' steps
	int32		lateSteps;				// 0.01 dB: max - min of the late levels' steps
	int32		sizeRatio;				// hundredths, as decayRatio for the room sizes
	int32		minProbes;
	int32		maxPerZone;
	int32		maxPerMap;
	int32		foldByRecord;			// 0 or 1
	int32		openingReach;			// 1 or 2: openings only from links of the 26 cells round a probe, or of the 124 (2 cells)
	//puncho - CR1 (DR-768, CR-DESIGN 3): a clear link inside one zone is a neck when 100 through <= neck * side at both ends
	int32		neck;					// hundredths, SND_ROOM_NECK_MIN..MAX; 0 no neck test
};
//puncho start - CR1 (DR-768): acoustic_roomNeck, the share of each end's free section a neck's straight-through section is at most
#define SND_ROOM_NECK_DEFAULT			25			// 0.25
#define SND_ROOM_NECK_MIN				5			// 0.05 to 0.60; the key's 0 turns the test off
#define SND_ROOM_NECK_MAX				60
//puncho end
#define SND_ROOM_DECAY_RATIO_DEFAULT	120			// 1.2
#define SND_ROOM_DECAY_RATIO_MIN		105			// 1.05 to 2.00
#define SND_ROOM_DECAY_RATIO_MAX		200
#define SND_ROOM_LATE_STEPS_DEFAULT		300			// 3 dB
#define SND_ROOM_LATE_STEPS_MIN			50			// 0.5 to 12 dB
#define SND_ROOM_LATE_STEPS_MAX			1200
#define SND_ROOM_SIZE_RATIO_DEFAULT		125			// 1.25
#define SND_ROOM_SIZE_RATIO_MIN			105			// 1.05 to 2.50
#define SND_ROOM_SIZE_RATIO_MAX			250
#define SND_ROOM_MIN_PROBES_DEFAULT		4
#define SND_ROOM_MIN_PROBES_MAX			64			// 1 to 64; 1 folds no room
#define SND_ROOM_MAX_PER_ZONE_DEFAULT	8			// trap 2; 1 to SND_ROOMS_MAX_MAP
#define SND_OPENING_REACH_DEFAULT		2			// 1 gives build 149's openings; 2 finds a doorway in a wall two cells thick
//puncho - PB4r1 (DR-700): a small room folds by the rooms' mean raw records unless the key reads 0 (tester2 and testar2
// bake the same rooms, records and openings either way; the fold moves a doorway strip to its own side)
#define SND_ROOM_FOLD_BY_RECORD_DEFAULT	1
//puncho end

struct sndMaterial_t
{
	uint32		nameOffset;				// into the string table
	float		absorption[SND_NUM_BANDS];
	float		scattering;
	float		transmission[SND_NUM_BANDS];
};

struct sndMeshVert_t
{
	float		xyz[3];					// engine units, world space
};

struct sndMeshTri_t
{
	uint32		v[3];
};

struct sndMeshTriMat_t
{
	uint16		material;
	uint16		flags;					// SND_TRI_PLUG, SND_TRI_TWO_SIDED
};

struct sndMeshArea_t
{
	int32		cellMin[3];
	int32		dims[3];
	int32		firstCell;
	int32		firstProbe;
	int32		probeCount;
};

struct sndMeshProbe_t
{
	float		position[3];
	float		radius;
	int32		area;
};

struct sndPortal_t
{
	int32		area0;
	int32		area1;
	int32		door;					// first screened door, -1 none
};

struct sndMeshDoor_t
{
	uint32		nameOffset;
	int32		portal;
	int32		area0;
	int32		area1;
	int32		firstPlugTri;
	int32		plugTriCount;
	int32		material;
};

struct sndDevEntity_t
{
	uint32		nameOffset;
	uint32		kind;					// 0 not a candidate, 1 a candidate left out, 2 fed the mesh or a door (DR-15)
	uint32		crc;
};

struct sndReverb_t
{
	float		decayTime[SND_NUM_BANDS];	// s
	float		earlyDb;
	float		lateDb;
	float		preDelay;				// s
	float		lateDelay;				// s
	float		roomSize;				// m
};

struct sndBakeArea_t
{
	int32		zone;
	int32		cellMin[3];
	int32		dims[3];
	int32		firstCell;
	int32		firstProbe;
	int32		probeCount;
	sndReverb_t	defaultReverb;
};

struct sndBakeProbe_t
{
	float		position[3];
	float		radius;
	int32		area;
	uint32		flags;					// SB2's bits (R-SB2-19)
	sndReverb_t	reverb;
};

struct sndBakeDoor_t
{
	int32		portal;
	int32		area0;
	int32		area1;
	float		lossDb[SND_NUM_BANDS];
	uint32		nameOffset;
};

//puncho start - PB1: BAK_ROOMS, one record a room in id order. Room z < the zone count is zone z's room with the most
// probes (the lowest probe on a tie), so BAK_AREAS.zone, the routes and the response seeds keep their meaning; the other
// rooms follow from the zone count up, by zone, then lowest probe (PB-DESIGN D4)
struct sndBakeRoom_t
{
	int32		zone;					// the zone it lies in; room z < the zone count lies in zone z
	int32		probeCount;				// 0 only for the room of a zone with no probe
	int32		firstProbe;				// its lowest probe, -1 with no probe
	uint32		flags;					// SND_ROOM_BY_RAYS, the same in every room of a file
	float		centroid[3];			// the mean of its probes' positions, engine units; 0 with no probe
};
#define SND_ROOM_BY_RAYS		0x0001		// bit 0: cut by the bake's rays (worldspawn acoustic_rooms 1); clear: one room a zone
//puncho - PB1r1 (AXPB1P-4): the bake's cap on a map's rooms by rays (trap 2), never under the zone count; a file past it
// is refused, which also bounds SndBakeRoomsValid's passes
#define SND_ROOMS_MAX_MAP		256
//puncho end

//puncho start - PB4 (D9): one resolver of the room limits for Stage A's warnings and the bake. raw NULL (a .sndmesh with
// the 40 B MSH_SETTINGS) gives the defaults; else each word not 0 (a float also finite) overrides its default, rounded to
// its step (hundredths, 0.01 dB) and clamped to its range; acoustic_roomFoldByRecord is 1 for any word not 0;
// acoustic_openingReach 1 or 2 (a word not 0 clamped to them)
//puncho - PB4r1 (DR-700): acoustic_roomFoldByRecord defaults to 1; its word -1 (the key's 0) is 0, any other word not 0 is 1
ID_INLINE int32 SndRoomLimit_Steps( const float raw, const int32 fallback, const int32 low, const int32 high )
{
	if( raw == 0.0f || raw != raw || raw > 1e6f || raw < -1e6f )
	{
		return fallback;		// absent, NaN or past any range (an infinity too): the default
	}
	const double steps = floor( ( double )raw * 100.0 + 0.5 );
	return ( steps < ( double )low ) ? low : ( ( steps > ( double )high ) ? high : ( int32 )steps );
}
ID_INLINE int32 SndRoomLimit_Count( const int32 raw, const int32 fallback, const int32 low, const int32 high )
{
	return ( raw == 0 ) ? fallback : ( ( raw < low ) ? low : ( ( raw > high ) ? high : raw ) );
}
//puncho - CR1 (DR-768): acoustic_roomNeck from the echo-key record (keys NULL: a .sndmesh without it): absent the default,
// the key's 0 (-1) no test, any other word clamped to SND_ROOM_NECK_MIN..MAX
ID_INLINE int32 SndResolveRoomNeck( const sndMeshEchoKeys_t* keys )
{
	if( keys == NULL || keys->rawNeck == 0 )
	{
		return SND_ROOM_NECK_DEFAULT;
	}
	return ( keys->rawNeck == -1 ) ? 0 : SndRoomLimit_Count( keys->rawNeck, SND_ROOM_NECK_DEFAULT, SND_ROOM_NECK_MIN, SND_ROOM_NECK_MAX );
}
//puncho - CR1 (DR-768): keys, the .sndmesh's echo-key record when it has one, gives limits.neck (SndResolveRoomNeck); every
// caller that reads a .sndmesh passes it, so the bake, its skip and Stage A hash the same limits
ID_INLINE void SndResolveRoomLimits( const sndMeshRoomLimits_t* raw, sndRoomLimits_t& limits, const sndMeshEchoKeys_t* keys = NULL )
{
	limits.neck			= SndResolveRoomNeck( keys );	//puncho - CR1: before the return below, which keeps the other defaults
	limits.decayRatio	= SND_ROOM_DECAY_RATIO_DEFAULT;
	limits.lateSteps	= SND_ROOM_LATE_STEPS_DEFAULT;
	limits.sizeRatio	= SND_ROOM_SIZE_RATIO_DEFAULT;
	limits.minProbes	= SND_ROOM_MIN_PROBES_DEFAULT;
	limits.maxPerZone	= SND_ROOM_MAX_PER_ZONE_DEFAULT;
	limits.maxPerMap	= SND_ROOMS_MAX_MAP;
	limits.foldByRecord	= SND_ROOM_FOLD_BY_RECORD_DEFAULT;	//puncho - PB4r1 (DR-700): was 0
	limits.openingReach	= SND_OPENING_REACH_DEFAULT;
	if( raw == NULL )
	{
		return;
	}
	limits.decayRatio	= SndRoomLimit_Steps( raw->rawDecayRatio, SND_ROOM_DECAY_RATIO_DEFAULT, SND_ROOM_DECAY_RATIO_MIN, SND_ROOM_DECAY_RATIO_MAX );
	limits.lateSteps	= SndRoomLimit_Steps( raw->rawLateDb, SND_ROOM_LATE_STEPS_DEFAULT, SND_ROOM_LATE_STEPS_MIN, SND_ROOM_LATE_STEPS_MAX );
	limits.sizeRatio	= SndRoomLimit_Steps( raw->rawSizeRatio, SND_ROOM_SIZE_RATIO_DEFAULT, SND_ROOM_SIZE_RATIO_MIN, SND_ROOM_SIZE_RATIO_MAX );
	limits.minProbes	= SndRoomLimit_Count( raw->rawMinProbes, SND_ROOM_MIN_PROBES_DEFAULT, 1, SND_ROOM_MIN_PROBES_MAX );
	limits.maxPerZone	= SndRoomLimit_Count( raw->rawMax, SND_ROOM_MAX_PER_ZONE_DEFAULT, 1, SND_ROOMS_MAX_MAP );
	limits.maxPerMap	= SndRoomLimit_Count( raw->rawMapMax, SND_ROOMS_MAX_MAP, 1, SND_ROOMS_MAX_MAP );
	//puncho - PB4r1 (DR-700): absent the default; the key's 0 (-1) off; any other word on
	limits.foldByRecord	= ( raw->rawFoldByRecord == 0 ) ? SND_ROOM_FOLD_BY_RECORD_DEFAULT : ( ( raw->rawFoldByRecord > 0 ) ? 1 : 0 );
	limits.openingReach	= SndRoomLimit_Count( raw->rawOpeningReach, SND_OPENING_REACH_DEFAULT, 1, 2 );
}
// true when every limit is its default: the bake's bytes are then those of a map without the keys
ID_INLINE bool SndRoomLimitsDefault( const sndRoomLimits_t& limits )
{
	sndRoomLimits_t defaults;
	SndResolveRoomLimits( NULL, defaults );
	return memcmp( &limits, &defaults, sizeof( limits ) ) == 0;
}
//puncho end

//puncho - TE2 (D9): 1 when the bake writes BAK_PROBE_ECHOES: raw NULL (a .sndmesh without the record) or the key absent
// or not 0; 0 for the key's 0
ID_INLINE int SndResolveEchoes( const sndMeshEchoKeys_t* raw )
{
	return ( raw == NULL || raw->rawEchoes >= 0 ) ? 1 : 0;
}

//puncho start - PB3 (PB-DESIGN D7): BAK_ROOM_OPENINGS, one record a doorway between two rooms of one zone, measured once
// by the bake's own rays: a cluster of the two rooms' clear links, a fan of 16 rays in the plane across its most open
// link, cut to a convex winding of at most 8 points. The winding goes clockwise seen from the side the normal faces
// (idWinding::GetPlane's order), the normal pointing into roomA; a route edge keeps the same 8 points
#define SND_OPENING_MAX_POINTS	8			// as SND_ROUTE_MAX_POINTS (snd_roomroute.h)
#define SND_OPENINGS_MAX_MAP	4096		// the bake stops past it; a file past it is refused
struct sndBakeOpening_t
{
	int32		roomA;					// the lower room id
	int32		roomB;					// the higher; both rooms of one zone (BAK_ROOMS.zone)
	int32		door;					// the BAK_DOORS record whose portal the opening lies on, -1 none
	int32		numPoints;				// the winding's points, 3 to SND_OPENING_MAX_POINTS
	float		areaM2;					// the area the 16 rays measured, m^2, above 0
	float		centre[3];				// that area's centroid, engine units
	float		normal[3];				// unit, into roomA
	float		points[SND_OPENING_MAX_POINTS][3];	// the winding, engine units; 0 past numPoints
};
//puncho end

//puncho start - TE2 (TE-DESIGN D4, D5): BAK_PROBE_ECHOES, the mirror paths each probe's bake found (acoustic_echoes.cpp) with
// source and listener both at the probe, energy-matched to its traced early curve: a head, the planes the taps name
// (renumbered ascending by the bake's own plane ids), one record a probe in BAK_PROBES order, then the taps, each probe's
// run after the last one's, delay ascending. A tap is its plane chain (D5): the game mirrors its listener through it.
// Energies are the shapes' unit (0 dB is 4 pi E = 1, the direct sound at 1 m). Every record has fixed size and no padding
//puncho - TE7a1 (TE7-DESIGN D4): this build writes version 2 and reads versions 1 and 2 (SndBakeEchoVersionRead); any other
// is read as absent. Version 1 (build 160's) is the head, planes, probes and taps below; version 2 has the same planes and
// taps after its own head and probe records (sndBakeEchoHead2_t, sndBakeEchoProbe2_t and the probe's traced curve)
//puncho - TE7e (DR-736): the game reads version 2 alone; version 1 (builds 156 to 160) is read as absent, as any other, so a
// map baked then plays without echoes and says to rebake. Its head (sndBakeEchoHead_t) is kept: both versions begin with
// it, and the version is read through it. Its probe record and its test are gone
#define SND_BAKE_ECHO_VERSION	2			//puncho - TE7a1: the version this build writes (was 1)
#define SND_BAKE_ECHO_VERSION_1	1			//puncho - TE7a1: build 160's; TE7e: named only by the bake's stale rule (SndBakeEchoVersionRead)
#define SND_ECHO_BINS			8			// bins 0..7, the first 80 ms (the early partitions); TE7a1: the early sums
#define SND_ECHO_MAX_TAPS		32			// the strongest a probe keeps (D4); TE7a1: window A's (to 70 ms)
#define SND_ECHO_MAX_ORDER		64			// the longest series chain
#define SND_ECHO_MAX_DELAY		3527		// samples: inside partitions 0..7 (snd_irbuilder.h SND_IR_EARLY_SAMPLES - 1); TE7a1: window A's
//puncho start - TE7a1 (TE7-DESIGN D2 to D4): version 2's window B (paths of 70 to 150 ms at the probe) and traced curve
#define SND_ECHO_LATE_TAPS		16			// window B's taps a probe at most ...
#define SND_ECHO_LATE_BIN_TAPS	4			// ... and in one 10 ms bin at most
#define SND_ECHO_V2_BINS		16			// T's bins a band written: 0..15, the convolver's 16-partition head (160 ms)
#define SND_ECHO_BIN_SAMPLES	441			// a bin, samples (snd_irbuilder.h SND_IR_PARTITION)
#define SND_ECHO_V2_MAX_DELAY	7055		// samples: inside bins 0..15 (SND_ECHO_V2_BINS x SND_ECHO_BIN_SAMPLES - 1)
#define SND_ECHO_V2_MAX_TAPS	48			// a probe's run at most: SND_ECHO_MAX_TAPS + SND_ECHO_LATE_TAPS
//puncho - TE7a1r1: (Opus's note, DR-719) a window B tap's earliest delay: 70 ms, 3,087 samples (a path just past 70 ms
// rounds to it; bin 7's window B taps hold 3,087 to 3,527)
#define SND_ECHO_LATE_MIN_DELAY	3087
//puncho end
#define SND_ECHO_RATE			44100		// samples a second (snd_irbuilder.h SND_IR_RATE)
#define SND_ECHO_SPEED			340.0f		// m/s, the estimator's (acoustic_estimate.cpp EST_SPEED_OF_SOUND)
#define SND_ECHO_METRES			0.0254f		// m a unit (sound.h DOOM_TO_METERS)
enum sndEchoKind_t
{
	SND_ECHO_MIRROR			= 0,		// order 1 off planes[0]
	SND_ECHO_EDGE			= 1,		// order 2 through the edge of perpendicular planes[0] and planes[1]
	SND_ECHO_CORNER			= 2,		// order 3 through the corner of perpendicular planes[0], [1] and [2]
	SND_ECHO_PAIR			= 3,		// order 2 off planes[0], then planes[1]
	SND_ECHO_SERIES			= 4,		// order 2 to SND_ECHO_MAX_ORDER between facing parallel planes: [0], [1], [0] ...
	SND_ECHO_KINDS			= 5
};
struct sndBakeEchoHead_t
{
	uint32		version;				// SND_BAKE_ECHO_VERSION
	int32		numProbes;				// BAK_PROBES' count
	int32		numPlanes;
	int32		numTaps;
	float		speedOfSound;			// SND_ECHO_SPEED: the delays' and lengths' units, stated
	float		metresPerUnit;			// SND_ECHO_METRES
	int32		sampleRate;				// SND_ECHO_RATE
	int32		maxTaps;				// SND_ECHO_MAX_TAPS
};
struct sndBakeEchoPlane_t
{
	float		normal[3];				// unit
	float		dist;					// normal . x for x on it, engine units
};
struct sndBakeEchoTap_t
{
	int32		planes[3];				// the chain, into this section's planes, bounce order; -1 past the kind's count
	uint8		kind;					// sndEchoKind_t
	uint8		order;					// reflections
	uint16		delay;					// samples at the probe, 0 to SND_ECHO_MAX_DELAY
	float		length;					// the path at the probe, engine units
	float		direction[3];			// unit, from the probe toward the chain's image of it: where it arrives from
	float		energy[SND_NUM_BANDS];	// after D4's match, the shapes' unit
	float		fraction;				// the mirror tests' share of their points (trap 1), above 0 to 1
};
//puncho end
//puncho start - TE7a1 (TE7-DESIGN D3, D4): version 2. Its head is version 1's eight fields and two more; then the planes
// (16 B each, as version 1's: those window A's taps name first, ascending by the bake's ids, so window A's taps and these
// planes are a version 1 bake's to the byte, then those only window B's name); one record a probe,
// SND_SIZE_ECHO_PROBE2( numBins ) bytes: sndBakeEchoProbe2_t, then its
// traced curve T, float traced[SND_NUM_BANDS][numBins] band-major (the estimator's conversion of its histogram, the unit
// the finder clamps with); then the taps (48 B each, as version 1's). A probe's run is window A's taps (paths to 70 ms
// at the probe, at most SND_ECHO_MAX_TAPS, delays to SND_ECHO_MAX_DELAY), then window B's (70 to 150 ms, at most
// SND_ECHO_LATE_TAPS, delays to maxDelay), each window delay ascending. Version 1's rest is dropped: T less the taps at
// the probe, which nothing plays and which is stale wherever the listener stands off the probe
struct sndBakeEchoHead2_t
{
	uint32		version;				// SND_BAKE_ECHO_VERSION (2)
	int32		numProbes;				// BAK_PROBES' count
	int32		numPlanes;
	int32		numTaps;				// both windows
	float		speedOfSound;			// SND_ECHO_SPEED
	float		metresPerUnit;			// SND_ECHO_METRES
	int32		sampleRate;				// SND_ECHO_RATE
	int32		maxTaps;				// SND_ECHO_V2_MAX_TAPS: a probe's run at most
	int32		numBins;				// T's bins a band in each probe record: SND_ECHO_BINS to SND_ECHO_V2_BINS (written 16)
	int32		maxDelay;				// a tap's latest delay, samples: SND_ECHO_MAX_DELAY to numBins x 441 - 1 (written 7,055)
};
struct sndBakeEchoProbe2_t
{
	int32		firstTap;				// its run is [firstTap, firstTap + numTaps + numLate), right after the previous probe's
	uint16		numTaps;				// window A's, the run's first: 0 to SND_ECHO_MAX_TAPS (as version 1's numTaps)
	uint16		numLate;				// window B's, after them: 0 to SND_ECHO_LATE_TAPS
	float		share;					// window A's taps' energy over T's bins 0..7, bands summed (version 1's share): 0 to 1
	// then float traced[SND_NUM_BANDS][numBins]: T, never negative
};
//puncho end

//puncho start - TE7f (TE7F-DESIGN 1): MSH_STATICS and BAK_STATICS, one layout (the bake writes the mesh's bytes). The bake's
// mesh holds `static brushes` and `static collision` entities, each in its own space in the .cm (ConvertBrush takes the
// origin brush's offset out; dmap never applies the origin key), so play cannot trace them where the bake saw them without
// this: a head, one record a static, then the names ("" at 0, each zero-terminated, map order). A record is the .cm model's
// name (its model key, else its name: CollisionModelForMapEntity's), the origin the game spawns it at (origin plus pivot),
// its axis (rotation, else angles, else angle) with any scale taken out, and its box: the mesh's triangles of it taken
// into that space, their bounds placed back by origin and axis (for an axial turn the world bounds of its triangles).
// Static triangles have no collision model play could place; inlined statics are drawn into the world but keep their own
// clip model (idEntity::Hide), which model 0 does not hold: both are counted by Stage A, neither is recorded
#define SND_STATICS_VERSION		1
#define SND_STATICS_MAX			65536		// records a section at most; the loader refuses more
#define SND_STATIC_BRUSHES		0			// kind: a `static brushes` entity, its .cm model the map compiler wrote: traced at play
#define SND_STATIC_COLLISION	1			// kind: a model static with collision surfaces: recorded and counted, traced later
#define SND_STATIC_SCALED		0x0001		// flags: modelscale or modelscale_vec; the collision manager cannot scale, play skips it
struct sndStaticsHead_t
{
	uint32		version;				// SND_STATICS_VERSION
	uint32		numStatics;				// the records after the head: 1 to SND_STATICS_MAX
	uint32		nameBytes;				// the names after the records
	uint32		reserved;				// 0
};
struct sndMeshStatic_t
{
	uint32		nameOffset;				// into the names after the records, not 0
	float		origin[3];				// the game's: the origin key plus the origin brush's offset, engine units
	float		axis[3][3];				// rows, the game's spawn axis with its scale taken out (each row unit length)
	float		bounds[2][3];			// the box of its mesh triangles in its own space, placed by origin and axis: world
	uint32		kind;					// SND_STATIC_BRUSHES or SND_STATIC_COLLISION
	uint32		flags;					// SND_STATIC_SCALED
};
//puncho end

// the head of BAK_DEVCHECK; its four offsets are from the section start and 16-aligned
struct sndDevHead_t
{
	uint32		numEntities;
	uint32		numMaterials;
	uint32		scriptCRC;
	uint32		entitiesOffset;
	uint32		materialsOffset;
	uint32		stringsOffset;
	uint32		stringsSize;
	uint32		reserved;
};

// record sizes, the directory's size == count * SND_SIZE_*
#define SND_SIZE_SETTINGS		48
#define SND_SIZE_MESH_SETTINGS	40
#define SND_SIZE_MESH_ROOM_LIMITS	32		//puncho - PB4: sndMeshRoomLimits_t, after the settings when a room key is set
#define SND_SIZE_MESH_SETTINGS_ROOMS	72		//puncho - PB4: MSH_SETTINGS' one record with the room limits
#define SND_SIZE_MATERIAL		32
#define SND_SIZE_MESH_VERT		12
#define SND_SIZE_MESH_TRI		12
#define SND_SIZE_MESH_TRIMAT	4
#define SND_SIZE_MESH_AREA		36
#define SND_SIZE_CELL			4
#define SND_SIZE_MESH_PROBE		20
#define SND_SIZE_PORTAL			12
#define SND_SIZE_MESH_DOOR		28
#define SND_SIZE_DEV_ENTITY		12
#define SND_SIZE_REVERB			32
#define SND_SIZE_BAKE_AREA		72
#define SND_SIZE_BAKE_PROBE		56
#define SND_SIZE_BAKE_DOOR		28
#define SND_SIZE_DEV_HEAD		32
#define SND_SIZE_PROBE_ROOM		4			//puncho - PB1: BAK_PROBE_ROOMS, an int32
#define SND_SIZE_BAKE_ROOM		28			//puncho - PB1: BAK_ROOMS
#define SND_SIZE_BAKE_OPENING	140			//puncho - PB3: BAK_ROOM_OPENINGS
#define SND_SIZE_MESH_ECHO_KEYS	16			//puncho - TE2: sndMeshEchoKeys_t, after the room limits when acoustic_echoes is set
#define SND_SIZE_MESH_SETTINGS_ECHOES	88		//puncho - TE2: MSH_SETTINGS' one record with the room limits and the echo key
#define SND_SIZE_ECHO_HEAD		32			//puncho - TE2: BAK_PROBE_ECHOES' four records
#define SND_SIZE_ECHO_PLANE		16
#define SND_SIZE_ECHO_TAP		48
#define SND_SIZE_ECHO_HEAD2		40			//puncho - TE7a1: version 2's head
#define SND_SIZE_ECHO_PROBE2_FIXED	12		//puncho - TE7a1: version 2's probe record before its curve, and with it:
#define SND_SIZE_ECHO_PROBE2( numBins )	( SND_SIZE_ECHO_PROBE2_FIXED + 4 * SND_NUM_BANDS * ( numBins ) )
#define SND_SIZE_STATICS_HEAD	16			//puncho - TE7f: MSH_STATICS' and BAK_STATICS' head and record
#define SND_SIZE_MESH_STATIC	84
#define SND_SIZE_MESH_BAKE_KEYS	16			//puncho - NPA: sndMeshBakeKeys_t, after the echo keys when a stage A key is set
#define SND_SIZE_MESH_SETTINGS_KEYS	104		//puncho - NPA: MSH_SETTINGS' one record with the room limits, echo keys and stage A keys
#define SND_SIZE_BAKE_KEYS		32			//puncho - NPA: BAK_BAKE_KEYS' record

static_assert( sizeof( sndFileHeader_t ) == SND_HEADER_SIZE, "sndFileHeader_t is 112 B" );
static_assert( offsetof( sndFileHeader_t, magic ) == 0, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, version ) == 4, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, compileId ) == 8, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, mapGeometryCRC ) == 16, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, bakerRevision ) == 20, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, toolVersion ) == 24, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, numBands ) == 28, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, entityKeysCRC ) == 32, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, materialHash ) == 36, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, inputHash ) == 40, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, settings ) == 48, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, step1Bytes ) == 96, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, payloadSize ) == 100, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, payloadCRC ) == 104, "sndFileHeader_t layout" );
static_assert( offsetof( sndFileHeader_t, numSections ) == 108, "sndFileHeader_t layout" );

static_assert( sizeof( sndSettings_t ) == SND_SIZE_SETTINGS, "sndSettings_t is 48 B" );
static_assert( offsetof( sndSettings_t, probeSpacing ) == 0, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, probeSpacingZ ) == 4, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, probeClearance ) == 8, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, sealDoorways ) == 12, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, staticTriBudget ) == 16, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, preset ) == 20, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, rays ) == 24, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, bounces ) == 28, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, duration ) == 32, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, ambisonicOrder ) == 36, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, diffuseSamples ) == 40, "sndSettings_t layout" );
static_assert( offsetof( sndSettings_t, irradianceMinDistance ) == 44, "sndSettings_t layout" );

static_assert( sizeof( sndSection_t ) == SND_SECTION_SIZE, "sndSection_t is 16 B" );
static_assert( offsetof( sndSection_t, id ) == 0, "sndSection_t layout" );
static_assert( offsetof( sndSection_t, offset ) == 4, "sndSection_t layout" );
static_assert( offsetof( sndSection_t, size ) == 8, "sndSection_t layout" );
static_assert( offsetof( sndSection_t, count ) == 12, "sndSection_t layout" );
static_assert( ( SND_HEADER_SIZE % 16 ) == 0 && ( SND_SECTION_SIZE % 16 ) == 0, "the first section starts 16-aligned" );

static_assert( sizeof( sndMeshSettings_t ) == SND_SIZE_MESH_SETTINGS, "sndMeshSettings_t is 40 B" );
static_assert( offsetof( sndMeshSettings_t, probeSpacing ) == 0, "sndMeshSettings_t layout" );
static_assert( offsetof( sndMeshSettings_t, probeSpacingZ ) == 4, "sndMeshSettings_t layout" );
static_assert( offsetof( sndMeshSettings_t, probeClearance ) == 8, "sndMeshSettings_t layout" );
static_assert( offsetof( sndMeshSettings_t, sealDoorways ) == 12, "sndMeshSettings_t layout" );
static_assert( offsetof( sndMeshSettings_t, staticTriBudget ) == 16, "sndMeshSettings_t layout" );
static_assert( offsetof( sndMeshSettings_t, scriptCRC ) == 20, "sndMeshSettings_t layout" );
static_assert( offsetof( sndMeshSettings_t, rawRays ) == 24, "sndMeshSettings_t layout" );
static_assert( offsetof( sndMeshSettings_t, rawBounces ) == 28, "sndMeshSettings_t layout" );
static_assert( offsetof( sndMeshSettings_t, rawDuration ) == 32, "sndMeshSettings_t layout" );
static_assert( offsetof( sndMeshSettings_t, rawRooms ) == 36, "sndMeshSettings_t layout" );	//puncho - PB1: was reserved
//puncho start - PB4: the room limits after it, one MSH_SETTINGS record of 72 B; the resolved limits hashed as their bytes
static_assert( sizeof( sndMeshRoomLimits_t ) == SND_SIZE_MESH_ROOM_LIMITS, "sndMeshRoomLimits_t is 32 B" );
static_assert( offsetof( sndMeshRoomLimits_t, rawDecayRatio ) == 0, "sndMeshRoomLimits_t layout" );
static_assert( offsetof( sndMeshRoomLimits_t, rawLateDb ) == 4, "sndMeshRoomLimits_t layout" );
static_assert( offsetof( sndMeshRoomLimits_t, rawSizeRatio ) == 8, "sndMeshRoomLimits_t layout" );
static_assert( offsetof( sndMeshRoomLimits_t, rawMinProbes ) == 12, "sndMeshRoomLimits_t layout" );
static_assert( offsetof( sndMeshRoomLimits_t, rawMax ) == 16, "sndMeshRoomLimits_t layout" );
static_assert( offsetof( sndMeshRoomLimits_t, rawMapMax ) == 20, "sndMeshRoomLimits_t layout" );
static_assert( offsetof( sndMeshRoomLimits_t, rawFoldByRecord ) == 24, "sndMeshRoomLimits_t layout" );
static_assert( offsetof( sndMeshRoomLimits_t, rawOpeningReach ) == 28, "sndMeshRoomLimits_t layout" );
static_assert( SND_SIZE_MESH_SETTINGS_ROOMS == SND_SIZE_MESH_SETTINGS + SND_SIZE_MESH_ROOM_LIMITS, "MSH_SETTINGS with the room limits" );
static_assert( sizeof( sndRoomLimits_t ) == 9 * sizeof( int32 ), "sndRoomLimits_t has no padding" );	//puncho - CR1: and the neck
//puncho end

static_assert( sizeof( sndMaterial_t ) == SND_SIZE_MATERIAL, "sndMaterial_t is 32 B" );
static_assert( offsetof( sndMaterial_t, nameOffset ) == 0, "sndMaterial_t layout" );
static_assert( offsetof( sndMaterial_t, absorption ) == 4, "sndMaterial_t layout" );
static_assert( offsetof( sndMaterial_t, scattering ) == 16, "sndMaterial_t layout" );
static_assert( offsetof( sndMaterial_t, transmission ) == 20, "sndMaterial_t layout" );

static_assert( sizeof( sndMeshVert_t ) == SND_SIZE_MESH_VERT, "sndMeshVert_t is 12 B" );
static_assert( sizeof( sndMeshTri_t ) == SND_SIZE_MESH_TRI, "sndMeshTri_t is 12 B" );
static_assert( sizeof( sndMeshTriMat_t ) == SND_SIZE_MESH_TRIMAT, "sndMeshTriMat_t is 4 B" );
static_assert( offsetof( sndMeshTriMat_t, material ) == 0, "sndMeshTriMat_t layout" );
static_assert( offsetof( sndMeshTriMat_t, flags ) == 2, "sndMeshTriMat_t layout" );

static_assert( sizeof( sndMeshArea_t ) == SND_SIZE_MESH_AREA, "sndMeshArea_t is 36 B" );
static_assert( offsetof( sndMeshArea_t, cellMin ) == 0, "sndMeshArea_t layout" );
static_assert( offsetof( sndMeshArea_t, dims ) == 12, "sndMeshArea_t layout" );
static_assert( offsetof( sndMeshArea_t, firstCell ) == 24, "sndMeshArea_t layout" );
static_assert( offsetof( sndMeshArea_t, firstProbe ) == 28, "sndMeshArea_t layout" );
static_assert( offsetof( sndMeshArea_t, probeCount ) == 32, "sndMeshArea_t layout" );

static_assert( sizeof( int32 ) == SND_SIZE_CELL, "a cell is 4 B" );

static_assert( sizeof( sndMeshProbe_t ) == SND_SIZE_MESH_PROBE, "sndMeshProbe_t is 20 B" );
static_assert( offsetof( sndMeshProbe_t, position ) == 0, "sndMeshProbe_t layout" );
static_assert( offsetof( sndMeshProbe_t, radius ) == 12, "sndMeshProbe_t layout" );
static_assert( offsetof( sndMeshProbe_t, area ) == 16, "sndMeshProbe_t layout" );

static_assert( sizeof( sndPortal_t ) == SND_SIZE_PORTAL, "sndPortal_t is 12 B" );
static_assert( offsetof( sndPortal_t, area0 ) == 0, "sndPortal_t layout" );
static_assert( offsetof( sndPortal_t, area1 ) == 4, "sndPortal_t layout" );
static_assert( offsetof( sndPortal_t, door ) == 8, "sndPortal_t layout" );

static_assert( sizeof( sndMeshDoor_t ) == SND_SIZE_MESH_DOOR, "sndMeshDoor_t is 28 B" );
static_assert( offsetof( sndMeshDoor_t, nameOffset ) == 0, "sndMeshDoor_t layout" );
static_assert( offsetof( sndMeshDoor_t, portal ) == 4, "sndMeshDoor_t layout" );
static_assert( offsetof( sndMeshDoor_t, area0 ) == 8, "sndMeshDoor_t layout" );
static_assert( offsetof( sndMeshDoor_t, area1 ) == 12, "sndMeshDoor_t layout" );
static_assert( offsetof( sndMeshDoor_t, firstPlugTri ) == 16, "sndMeshDoor_t layout" );
static_assert( offsetof( sndMeshDoor_t, plugTriCount ) == 20, "sndMeshDoor_t layout" );
static_assert( offsetof( sndMeshDoor_t, material ) == 24, "sndMeshDoor_t layout" );

static_assert( sizeof( sndDevEntity_t ) == SND_SIZE_DEV_ENTITY, "sndDevEntity_t is 12 B" );
static_assert( offsetof( sndDevEntity_t, nameOffset ) == 0, "sndDevEntity_t layout" );
static_assert( offsetof( sndDevEntity_t, kind ) == 4, "sndDevEntity_t layout" );
static_assert( offsetof( sndDevEntity_t, crc ) == 8, "sndDevEntity_t layout" );

static_assert( sizeof( sndReverb_t ) == SND_SIZE_REVERB, "sndReverb_t is 32 B" );
static_assert( offsetof( sndReverb_t, decayTime ) == 0, "sndReverb_t layout" );
static_assert( offsetof( sndReverb_t, earlyDb ) == 12, "sndReverb_t layout" );
static_assert( offsetof( sndReverb_t, lateDb ) == 16, "sndReverb_t layout" );
static_assert( offsetof( sndReverb_t, preDelay ) == 20, "sndReverb_t layout" );
static_assert( offsetof( sndReverb_t, lateDelay ) == 24, "sndReverb_t layout" );
static_assert( offsetof( sndReverb_t, roomSize ) == 28, "sndReverb_t layout" );

static_assert( sizeof( sndBakeArea_t ) == SND_SIZE_BAKE_AREA, "sndBakeArea_t is 72 B" );
static_assert( offsetof( sndBakeArea_t, zone ) == 0, "sndBakeArea_t layout" );
static_assert( offsetof( sndBakeArea_t, cellMin ) == 4, "sndBakeArea_t layout" );
static_assert( offsetof( sndBakeArea_t, dims ) == 16, "sndBakeArea_t layout" );
static_assert( offsetof( sndBakeArea_t, firstCell ) == 28, "sndBakeArea_t layout" );
static_assert( offsetof( sndBakeArea_t, firstProbe ) == 32, "sndBakeArea_t layout" );
static_assert( offsetof( sndBakeArea_t, probeCount ) == 36, "sndBakeArea_t layout" );
static_assert( offsetof( sndBakeArea_t, defaultReverb ) == 40, "sndBakeArea_t layout" );

static_assert( sizeof( sndBakeProbe_t ) == SND_SIZE_BAKE_PROBE, "sndBakeProbe_t is 56 B" );
static_assert( offsetof( sndBakeProbe_t, position ) == 0, "sndBakeProbe_t layout" );
static_assert( offsetof( sndBakeProbe_t, radius ) == 12, "sndBakeProbe_t layout" );
static_assert( offsetof( sndBakeProbe_t, area ) == 16, "sndBakeProbe_t layout" );
static_assert( offsetof( sndBakeProbe_t, flags ) == 20, "sndBakeProbe_t layout" );
static_assert( offsetof( sndBakeProbe_t, reverb ) == 24, "sndBakeProbe_t layout" );

static_assert( sizeof( sndBakeDoor_t ) == SND_SIZE_BAKE_DOOR, "sndBakeDoor_t is 28 B" );
static_assert( offsetof( sndBakeDoor_t, portal ) == 0, "sndBakeDoor_t layout" );
static_assert( offsetof( sndBakeDoor_t, area0 ) == 4, "sndBakeDoor_t layout" );
static_assert( offsetof( sndBakeDoor_t, area1 ) == 8, "sndBakeDoor_t layout" );
static_assert( offsetof( sndBakeDoor_t, lossDb ) == 12, "sndBakeDoor_t layout" );
static_assert( offsetof( sndBakeDoor_t, nameOffset ) == 24, "sndBakeDoor_t layout" );

//puncho start - PB1: the two room sections' records
static_assert( sizeof( int32 ) == SND_SIZE_PROBE_ROOM, "a probe's room is 4 B" );
static_assert( sizeof( sndBakeRoom_t ) == SND_SIZE_BAKE_ROOM, "sndBakeRoom_t is 28 B" );
static_assert( offsetof( sndBakeRoom_t, zone ) == 0, "sndBakeRoom_t layout" );
static_assert( offsetof( sndBakeRoom_t, probeCount ) == 4, "sndBakeRoom_t layout" );
static_assert( offsetof( sndBakeRoom_t, firstProbe ) == 8, "sndBakeRoom_t layout" );
static_assert( offsetof( sndBakeRoom_t, flags ) == 12, "sndBakeRoom_t layout" );
static_assert( offsetof( sndBakeRoom_t, centroid ) == 16, "sndBakeRoom_t layout" );
//puncho - PB3: the opening record
static_assert( sizeof( sndBakeOpening_t ) == SND_SIZE_BAKE_OPENING, "sndBakeOpening_t is 140 B" );
static_assert( offsetof( sndBakeOpening_t, roomA ) == 0, "sndBakeOpening_t layout" );
static_assert( offsetof( sndBakeOpening_t, roomB ) == 4, "sndBakeOpening_t layout" );
static_assert( offsetof( sndBakeOpening_t, door ) == 8, "sndBakeOpening_t layout" );
static_assert( offsetof( sndBakeOpening_t, numPoints ) == 12, "sndBakeOpening_t layout" );
static_assert( offsetof( sndBakeOpening_t, areaM2 ) == 16, "sndBakeOpening_t layout" );
static_assert( offsetof( sndBakeOpening_t, centre ) == 20, "sndBakeOpening_t layout" );
static_assert( offsetof( sndBakeOpening_t, normal ) == 32, "sndBakeOpening_t layout" );
static_assert( offsetof( sndBakeOpening_t, points ) == 44, "sndBakeOpening_t layout" );
static_assert( offsetof( sndBakeOpening_t, areaM2 ) + sizeof( float ) * ( 7 + 3 * SND_OPENING_MAX_POINTS ) == sizeof( sndBakeOpening_t ),
			   "sndBakeOpening_t's floats are one run, tested whole" );
//puncho end

//puncho start - TE2: the echo key's record and BAK_PROBE_ECHOES' four records, no padding (trap 5: the builder zeroes them)
static_assert( sizeof( sndMeshEchoKeys_t ) == SND_SIZE_MESH_ECHO_KEYS, "sndMeshEchoKeys_t is 16 B" );
static_assert( offsetof( sndMeshEchoKeys_t, rawEchoes ) == 0, "sndMeshEchoKeys_t layout" );
static_assert( offsetof( sndMeshEchoKeys_t, rawNeck ) == 4, "sndMeshEchoKeys_t layout" );	//puncho - CR1
static_assert( SND_SIZE_MESH_SETTINGS_ECHOES == SND_SIZE_MESH_SETTINGS_ROOMS + SND_SIZE_MESH_ECHO_KEYS, "MSH_SETTINGS with the echo key" );
//puncho start - NPA: the stage A keys' two records, no padding
static_assert( sizeof( sndMeshBakeKeys_t ) == SND_SIZE_MESH_BAKE_KEYS, "sndMeshBakeKeys_t is 16 B" );
static_assert( SND_SIZE_MESH_SETTINGS_KEYS == SND_SIZE_MESH_SETTINGS_ECHOES + SND_SIZE_MESH_BAKE_KEYS, "MSH_SETTINGS with the stage A keys" );
static_assert( sizeof( sndBakeKeys_t ) == SND_SIZE_BAKE_KEYS, "sndBakeKeys_t is 32 B" );
static_assert( offsetof( sndBakeKeys_t, askedDuration ) == 16 && offsetof( sndBakeKeys_t, rowsCRC ) == 24, "sndBakeKeys_t layout" );
//puncho end
static_assert( sizeof( sndBakeEchoHead_t ) == SND_SIZE_ECHO_HEAD, "sndBakeEchoHead_t is 32 B" );
static_assert( offsetof( sndBakeEchoHead_t, version ) == 0, "sndBakeEchoHead_t layout" );
static_assert( offsetof( sndBakeEchoHead_t, numProbes ) == 4, "sndBakeEchoHead_t layout" );
static_assert( offsetof( sndBakeEchoHead_t, numPlanes ) == 8, "sndBakeEchoHead_t layout" );
static_assert( offsetof( sndBakeEchoHead_t, numTaps ) == 12, "sndBakeEchoHead_t layout" );
static_assert( offsetof( sndBakeEchoHead_t, speedOfSound ) == 16, "sndBakeEchoHead_t layout" );
static_assert( offsetof( sndBakeEchoHead_t, metresPerUnit ) == 20, "sndBakeEchoHead_t layout" );
static_assert( offsetof( sndBakeEchoHead_t, sampleRate ) == 24, "sndBakeEchoHead_t layout" );
static_assert( offsetof( sndBakeEchoHead_t, maxTaps ) == 28, "sndBakeEchoHead_t layout" );
static_assert( sizeof( sndBakeEchoPlane_t ) == SND_SIZE_ECHO_PLANE, "sndBakeEchoPlane_t is 16 B" );
static_assert( offsetof( sndBakeEchoPlane_t, normal ) == 0, "sndBakeEchoPlane_t layout" );
static_assert( offsetof( sndBakeEchoPlane_t, dist ) == 12, "sndBakeEchoPlane_t layout" );
static_assert( sizeof( sndBakeEchoTap_t ) == SND_SIZE_ECHO_TAP, "sndBakeEchoTap_t is 48 B" );
static_assert( offsetof( sndBakeEchoTap_t, planes ) == 0, "sndBakeEchoTap_t layout" );
static_assert( offsetof( sndBakeEchoTap_t, kind ) == 12, "sndBakeEchoTap_t layout" );
static_assert( offsetof( sndBakeEchoTap_t, order ) == 13, "sndBakeEchoTap_t layout" );
static_assert( offsetof( sndBakeEchoTap_t, delay ) == 14, "sndBakeEchoTap_t layout" );
static_assert( offsetof( sndBakeEchoTap_t, length ) == 16, "sndBakeEchoTap_t layout" );
static_assert( offsetof( sndBakeEchoTap_t, direction ) == 20, "sndBakeEchoTap_t layout" );
static_assert( offsetof( sndBakeEchoTap_t, energy ) == 32, "sndBakeEchoTap_t layout" );
static_assert( offsetof( sndBakeEchoTap_t, fraction ) == 44, "sndBakeEchoTap_t layout" );
static_assert( offsetof( sndBakeEchoTap_t, length ) + sizeof( float ) * ( 8 ) == sizeof( sndBakeEchoTap_t ), "sndBakeEchoTap_t's floats are one run, tested whole" );
static_assert( SND_ECHO_MAX_DELAY < 65536 && SND_ECHO_MAX_ORDER < 256 && SND_ECHO_KINDS < 256, "a tap's small fields hold their ranges" );
//puncho end
//puncho start - TE7a1: version 2's head and probe record, no padding; its first eight fields are version 1's head's
static_assert( sizeof( sndBakeEchoHead2_t ) == SND_SIZE_ECHO_HEAD2, "sndBakeEchoHead2_t is 40 B" );
static_assert( offsetof( sndBakeEchoHead2_t, version ) == offsetof( sndBakeEchoHead_t, version ) && offsetof( sndBakeEchoHead2_t, numProbes ) ==
			   offsetof( sndBakeEchoHead_t, numProbes ) && offsetof( sndBakeEchoHead2_t, numPlanes ) == offsetof( sndBakeEchoHead_t, numPlanes ) &&
			   offsetof( sndBakeEchoHead2_t, numTaps ) == offsetof( sndBakeEchoHead_t, numTaps ) && offsetof( sndBakeEchoHead2_t, speedOfSound ) ==
			   offsetof( sndBakeEchoHead_t, speedOfSound ) && offsetof( sndBakeEchoHead2_t, metresPerUnit ) == offsetof( sndBakeEchoHead_t, metresPerUnit ) &&
			   offsetof( sndBakeEchoHead2_t, sampleRate ) == offsetof( sndBakeEchoHead_t, sampleRate ) && offsetof( sndBakeEchoHead2_t, maxTaps ) ==
			   offsetof( sndBakeEchoHead_t, maxTaps ), "sndBakeEchoHead2_t begins as sndBakeEchoHead_t" );
static_assert( offsetof( sndBakeEchoHead2_t, numBins ) == 32 && offsetof( sndBakeEchoHead2_t, maxDelay ) == 36, "sndBakeEchoHead2_t layout" );
static_assert( sizeof( sndBakeEchoProbe2_t ) == SND_SIZE_ECHO_PROBE2_FIXED, "sndBakeEchoProbe2_t is 12 B" );
static_assert( offsetof( sndBakeEchoProbe2_t, firstTap ) == 0 && offsetof( sndBakeEchoProbe2_t, numTaps ) == 4 && offsetof( sndBakeEchoProbe2_t, numLate ) == 6
			   && offsetof( sndBakeEchoProbe2_t, share ) == 8, "sndBakeEchoProbe2_t layout: the share and the curve are one float run" );
static_assert( SND_SIZE_ECHO_PROBE2( SND_ECHO_V2_BINS ) == 204, "version 2's probe record is 204 B at 16 bins" );
static_assert( SND_ECHO_MAX_DELAY == SND_ECHO_BINS * SND_ECHO_BIN_SAMPLES - 1 && SND_ECHO_V2_MAX_DELAY == SND_ECHO_V2_BINS * SND_ECHO_BIN_SAMPLES - 1
			   && SND_ECHO_V2_MAX_DELAY < 65536, "the delays' bounds are their bins' ends, in a tap's uint16" );
static_assert( SND_ECHO_V2_MAX_TAPS == SND_ECHO_MAX_TAPS + SND_ECHO_LATE_TAPS && SND_ECHO_MAX_TAPS < 65536 && SND_ECHO_LATE_TAPS < 65536,
			   "version 2's run is both windows, each count in a uint16" );
static_assert( SND_ECHO_LATE_MIN_DELAY == ( 7 * SND_ECHO_RATE + 50 ) / 100 && SND_ECHO_LATE_MIN_DELAY <= SND_ECHO_MAX_DELAY,
			   "TE7a1r1: 70 ms rounded to a sample, inside bin 7" );
//puncho end
//puncho start - TE7f: the statics' head and record, no padding; the record's floats are one run, tested whole
static_assert( sizeof( sndStaticsHead_t ) == SND_SIZE_STATICS_HEAD, "sndStaticsHead_t is 16 B" );
static_assert( offsetof( sndStaticsHead_t, version ) == 0 && offsetof( sndStaticsHead_t, numStatics ) == 4 && offsetof( sndStaticsHead_t, nameBytes ) == 8
			   && offsetof( sndStaticsHead_t, reserved ) == 12, "sndStaticsHead_t layout" );
static_assert( sizeof( sndMeshStatic_t ) == SND_SIZE_MESH_STATIC, "sndMeshStatic_t is 84 B" );
static_assert( offsetof( sndMeshStatic_t, nameOffset ) == 0 && offsetof( sndMeshStatic_t, origin ) == 4 && offsetof( sndMeshStatic_t, axis ) == 16
			   && offsetof( sndMeshStatic_t, bounds ) == 52 && offsetof( sndMeshStatic_t, kind ) == 76 && offsetof( sndMeshStatic_t, flags ) == 80,
			   "sndMeshStatic_t layout: origin, axis and bounds one run of 18 floats" );
//puncho end

static_assert( sizeof( sndDevHead_t ) == SND_SIZE_DEV_HEAD, "sndDevHead_t is 32 B" );
static_assert( offsetof( sndDevHead_t, numEntities ) == 0, "sndDevHead_t layout" );
static_assert( offsetof( sndDevHead_t, numMaterials ) == 4, "sndDevHead_t layout" );
static_assert( offsetof( sndDevHead_t, scriptCRC ) == 8, "sndDevHead_t layout" );
static_assert( offsetof( sndDevHead_t, entitiesOffset ) == 12, "sndDevHead_t layout" );
static_assert( offsetof( sndDevHead_t, materialsOffset ) == 16, "sndDevHead_t layout" );
static_assert( offsetof( sndDevHead_t, stringsOffset ) == 20, "sndDevHead_t layout" );
static_assert( offsetof( sndDevHead_t, stringsSize ) == 24, "sndDevHead_t layout" );
static_assert( offsetof( sndDevHead_t, reserved ) == 28, "sndDevHead_t layout" );

/*
===============================================================================

	Hash and CRC helpers (R-SB1b-18), one copy for every package. Each word is hashed as its little-endian bytes
	(the target is little-endian, asserted above), never a struct's padding.

===============================================================================
*/

// CRC32 over each record's kind then crc, in map order (DR-15)
ID_INLINE uint32 SndEntityKeysCRC( const sndDevEntity_t* records, int numRecords )
{
	unsigned int crc;
	CRC32_InitChecksum( crc );
	for( int i = 0; i < numRecords; i++ )
	{
		CRC32_UpdateChecksum( crc, &records[i].kind, ( int )sizeof( records[i].kind ) );
		CRC32_UpdateChecksum( crc, &records[i].crc, ( int )sizeof( records[i].crc ) );
	}
	CRC32_FinishChecksum( crc );
	return crc;
}

// CRC32 over, per material in table order, its name's bytes, one 0, its seven floats as stored; the caller has
// checked that every nameOffset points at a zero-terminated name inside strings
ID_INLINE uint32 SndMaterialHash( const sndMaterial_t* records, int numRecords, const char* strings )
{
	unsigned int crc;
	CRC32_InitChecksum( crc );
	for( int i = 0; i < numRecords; i++ )
	{
		const char* name = strings + records[i].nameOffset;
		CRC32_UpdateChecksum( crc, name, ( int )strlen( name ) + 1 );
		CRC32_UpdateChecksum( crc, records[i].absorption, ( int )( sizeof( records[i] ) - offsetof( sndMaterial_t, absorption ) ) );
	}
	CRC32_FinishChecksum( crc );
	return crc;
}

// R-SB1b-7: the loader's range check of the lattice spacing
ID_INLINE bool SndSettingsValid( const sndSettings_t& settings )
{
	return settings.probeSpacing >= 32 && settings.probeSpacing <= 1024 && settings.probeSpacingZ >= 32 && settings.probeSpacingZ <= 1024;
}

// R-SB1b-24: every probe is at least this far from every triangle, max( C / 2, 6 ) units
ID_INLINE int SndProbeMinClearance( int clearance )
{
	const int half = clearance / 2;
	return ( half > 6 ) ? half : 6;
}

//puncho start - SB3-W (R-SB3-7): the step 1 sections' own test, one copy for the loader and the compiler

// the runs SndBakeStep1 tests are all floats: a field added later must fail here, not go untested (L3R-5)
static_assert( sizeof( sndReverb_t ) == 8 * sizeof( float ), "sndReverb_t is eight floats, tested as one run" );
static_assert( offsetof( sndBakeProbe_t, position ) == 0 && offsetof( sndBakeProbe_t, radius ) == 3 * sizeof( float )
			   && offsetof( sndBakeProbe_t, area ) == 4 * sizeof( float ), "sndBakeProbe_t's tested run is position[3] and radius" );
static_assert( offsetof( sndBakeProbe_t, reverb ) + sizeof( sndReverb_t ) == sizeof( sndBakeProbe_t ), "sndBakeProbe_t ends with its reverb" );
static_assert( offsetof( sndBakeArea_t, defaultReverb ) + sizeof( sndReverb_t ) == sizeof( sndBakeArea_t ), "sndBakeArea_t ends with its reverb" );
static_assert( sizeof( sndBakeDoor_t::lossDb ) == SND_NUM_BANDS * sizeof( float ) && offsetof( sndBakeDoor_t, nameOffset ) == offsetof( sndBakeDoor_t, lossDb ) + SND_NUM_BANDS * sizeof( float ),
			   "sndBakeDoor_t's tested run is lossDb[SND_NUM_BANDS], floats" );
static_assert( sizeof( sndSettings_t::duration ) == sizeof( float ) && sizeof( sndSettings_t::irradianceMinDistance ) == sizeof( float ), "the settings' two floats" );

// true when every float of a run of bytes is finite. Tests the exponent bits, not the value, so a NaN or an infinity
// read from a file never reaches a float compare. The run is 4-aligned
ID_INLINE bool SndFloatsFinite( const void* floats, int bytes )
{
	const uint32* words = ( const uint32* )floats;
	const int numWords = bytes / 4;
	for( int i = 0; i < numWords; i++ )
	{
		if( ( words[i] & 0x7f800000 ) == 0x7f800000 )
		{
			return false;
		}
	}
	return true;
}

//puncho start - PB1: the two room sections' own tests, in every build (SndBakeStep1 runs them in the mixer and rbdmap,
// after its record checks: every probe's area and every area's zone in range by then)

// BAK_PROBE_ROOMS: one record a probe, each a room in [0, numRooms)
ID_INLINE bool SndBakeProbeRoomsValid( const int32* probeRooms, int numProbeRooms, int numProbes, int numRooms )
{
	if( numProbeRooms != numProbes )
	{
		return false;
	}
	for( int p = 0; p < numProbeRooms; p++ )
	{
		if( probeRooms[p] < 0 || probeRooms[p] >= numRooms )
		{
			return false;
		}
	}
	return true;
}

// rooms a pass of SndBakeRoomsValid's count over the probes: its scratch is on the stack, nothing is allocated
#define SND_ROOMS_VALID_CHUNK	256

// BAK_ROOMS against BAK_PROBE_ROOMS (passed SndBakeProbeRoomsValid), the probes and their areas. Refuses: fewer rooms
// than zones; without SND_ROOM_BY_RAYS, not one room a zone; flags that differ or are unknown; a zone out of range;
// room z < numZones not in zone z; a centroid not finite; a room with no probe, unless it is the room of a zone with no
// probe; a lowest probe that is not the room's lowest; counts that are not each room's own or do not sum to the probe
// count; a probe whose room lies in a zone other than its area's
//puncho - PB1r1 (AXPB1P-4): and, by rays, more rooms than Max( SND_ROOMS_MAX_MAP, numZones )
//puncho - PB2a: numZones is the group count (SndBakeStep1's numGroups, 1 + the largest BAK_AREAS.zone), the zone
// builder's zone count, no longer BAK_ZONES' count (that is numRooms in this layout): room z < numZones lies in group z
ID_INLINE bool SndBakeRoomsValid( const sndBakeRoom_t* rooms, int numRooms, const int32* probeRooms, const sndBakeProbe_t* probes, int numProbes,
								  const sndBakeArea_t* areas, int numZones )
{
	if( numRooms < numZones )
	{
		return false;
	}
	const uint32 flags = ( numRooms > 0 ) ? rooms[0].flags : 0;
	if( ( flags & ~( uint32 )SND_ROOM_BY_RAYS ) != 0 || ( ( flags & SND_ROOM_BY_RAYS ) == 0 && numRooms != numZones ) )
	{
		return false;
	}
	//puncho - PB1r1 (AXPB1P-4): by rays, at most the bake's cap (one room a zone already holds numRooms to numZones)
	if( numRooms > ( ( numZones > SND_ROOMS_MAX_MAP ) ? numZones : SND_ROOMS_MAX_MAP ) )
	{
		return false;
	}
	int64 total = 0;
	for( int r = 0; r < numRooms; r++ )
	{
		const sndBakeRoom_t& room = rooms[r];
		if( room.flags != flags || room.zone < 0 || room.zone >= numZones || ( r < numZones && room.zone != r ) || room.probeCount < 0
				|| !SndFloatsFinite( room.centroid, ( int )sizeof( room.centroid ) ) )
		{
			return false;
		}
		// the named lowest probe is a member; the probe loop below proves no member lies under it
		const bool noProbe = ( room.probeCount == 0 );
		if( noProbe ? ( room.firstProbe != -1 || r >= numZones )
				: ( room.firstProbe < 0 || room.firstProbe >= numProbes || probeRooms[room.firstProbe] != r ) )
		{
			return false;
		}
		total += room.probeCount;
	}
	if( total != numProbes )
	{
		return false;
	}
	// a zone holding a probe has its own room holding one (zone < numZones <= numRooms)
	for( int p = 0; p < numProbes; p++ )
	{
		const int zone = areas[probes[p].area].zone;
		const sndBakeRoom_t& room = rooms[probeRooms[p]];
		if( room.zone != zone || room.firstProbe > p || rooms[zone].probeCount == 0 )
		{
			return false;
		}
	}
	int32 counts[SND_ROOMS_VALID_CHUNK];
	for( int first = 0; first < numRooms; first += SND_ROOMS_VALID_CHUNK )
	{
		const int end = ( numRooms - first < SND_ROOMS_VALID_CHUNK ) ? numRooms : first + SND_ROOMS_VALID_CHUNK;
		for( int r = first; r < end; r++ )
		{
			counts[r - first] = 0;
		}
		for( int p = 0; p < numProbes; p++ )
		{
			if( probeRooms[p] >= first && probeRooms[p] < end )
			{
				counts[probeRooms[p] - first]++;
			}
		}
		for( int r = first; r < end; r++ )
		{
			if( counts[r - first] != rooms[r].probeCount )
			{
				return false;
			}
		}
	}
	return true;
}

//puncho - PB3: BAK_ROOM_OPENINGS against BAK_ROOMS (passed SndBakeRoomsValid) and the door count. Refuses: more than
// SND_OPENINGS_MAX_MAP; roomA not below roomB or out of range; the two rooms in different zones; a door that is not -1 or
// a record; 3 to SND_OPENING_MAX_POINTS points not held; a float not finite (all of them, the unused points' too); an area
// not above 0; a normal not of unit length within 1e-3. Zero openings is valid
//puncho - NPA: (A1) anyZone true for BAK_ROOM_OPENINGS_ALL, whose openings may join rooms of two zones; every other test holds
ID_INLINE bool SndBakeOpeningsValid( const sndBakeOpening_t* openings, int numOpenings, const sndBakeRoom_t* rooms, int numRooms, int numDoors,
									 bool anyZone = false )
{
	//puncho - PB3r1 (AXPB3M-3): a caller giving openings to test with no array, or no rooms, is refused, not read
	if( numOpenings < 0 || numOpenings > SND_OPENINGS_MAX_MAP || ( numOpenings > 0 && ( openings == NULL || rooms == NULL ) ) )
	{
		return false;
	}
	for( int i = 0; i < numOpenings; i++ )
	{
		const sndBakeOpening_t& o = openings[i];
		if( o.roomA < 0 || o.roomA >= o.roomB || o.roomB >= numRooms || ( !anyZone && rooms[o.roomA].zone != rooms[o.roomB].zone )
				|| o.door < -1 || o.door >= numDoors || o.numPoints < 3 || o.numPoints > SND_OPENING_MAX_POINTS
				|| !SndFloatsFinite( &o.areaM2, ( int )( sizeof( sndBakeOpening_t ) - offsetof( sndBakeOpening_t, areaM2 ) ) ) || !( o.areaM2 > 0.0f ) )
		{
			return false;
		}
		const float lengthSqr = o.normal[0] * o.normal[0] + o.normal[1] * o.normal[1] + o.normal[2] * o.normal[2];
		if( !( lengthSqr > 0.998f && lengthSqr < 1.002f ) )
		{
			return false;
		}
	}
	return true;
}
//puncho end
//puncho - NPA: BAK_BAKE_KEYS' record. Refuses: a key not 0 or 1, all four 0 (the section is then absent), a duration not in
// [0.1, 4] s or a field shorter than the asked one (a NaN fails each test), reserved not 0
ID_INLINE bool SndBakeKeysValid( const sndBakeKeys_t& keys )
{
	const int32 words[4] = { keys.openingsAll, keys.useRows, keys.fitLate, keys.durationAuto };
	for( int i = 0; i < 4; i++ )
	{
		if( words[i] != 0 && words[i] != 1 )
		{
			return false;
		}
	}
	return SndBakeKeysAnyOn( keys ) && keys.reserved == 0 && keys.askedDuration >= 0.1f && keys.askedDuration <= 4.0f
		   && keys.fieldDuration >= keys.askedDuration && keys.fieldDuration <= 4.0f;
}

//puncho start - TE2 (TE-DESIGN D5, D9): BAK_PROBE_ECHOES' own test, in the builds that read it (SndBakeStep1 in the mixer and
// rbdmap, after BAK_ROOM_OPENINGS). Refuses: a size under the head's or unlike its counts; a version, unit, rate or tap cap
// not this build's; a probe count unlike BAK_PROBES'; a plane not finite or not of unit length within 1e-3; a probe's taps
// not right after the previous probe's, more than SND_ECHO_MAX_TAPS, or the runs not ending at the tap count (a tap range
// out of bounds); a share, traced sum or rest not finite or negative, a share over 1; a kind unknown, or an order its kind
// does not allow; a chain naming another count of planes than its kind (mirror 1, corner 3, the others 2: so never more
// than its order), a plane id out of range or one twice; a delay past SND_ECHO_MAX_DELAY or more than a sample from its
// length's; a length not above 0, a direction not of unit length within 1e-3; an energy not finite or negative; a fraction
// not in ( 0, 1 ]. data is 4-aligned (the section's offset is 16-aligned)
ID_INLINE int SndEchoKindPlanes( const int kind )
{
	return ( kind == SND_ECHO_MIRROR ) ? 1 : ( ( kind == SND_ECHO_CORNER ) ? 3 : 2 );
}
//puncho - TE2r1: AXTE2M-3, AXTE2P-1: every float word of the section tested by its bits before any arithmetic on it: finite,
// not subnormal (a build with denormals-are-zero, the game's, reads it as 0 and one without, rbdmap's, does not) and not
// -0.0 (the writer flushes both to +0.0). The run is 4-aligned
ID_INLINE bool SndEchoFloatsClean( const void* floats, int bytes )
{
	const uint32* words = ( const uint32* )floats;
	const int numWords = bytes / 4;
	for( int i = 0; i < numWords; i++ )
	{
		const uint32 exponent = words[i] & 0x7f800000u;
		if( exponent == 0x7f800000u || ( exponent == 0 && ( words[i] & 0x007fffffu ) != 0 ) || words[i] == 0x80000000u )
		{
			return false;
		}
	}
	return true;
}
//puncho start - TE7a1: the plane and tap tests, version 1's code moved here unchanged (a tap's latest delay now an argument:
// SND_ECHO_MAX_DELAY for window A, the head's maxDelay for window B); TE7e: version 2's alone
ID_INLINE bool SndBakeEchoPlanesValid( const sndBakeEchoPlane_t* planes, const int numPlanes )
{
	for( int i = 0; i < numPlanes; i++ )
	{
		const sndBakeEchoPlane_t& plane = planes[i];
		if( !SndEchoFloatsClean( &plane, SND_SIZE_ECHO_PLANE ) )	//puncho - TE2r1: AXTE2M-3: before its length
		{
			return false;
		}
		const float lengthSqr = plane.normal[0] * plane.normal[0] + plane.normal[1] * plane.normal[1] + plane.normal[2] * plane.normal[2];
		if( !( lengthSqr > 0.998f && lengthSqr < 1.002f ) )
		{
			return false;
		}
	}
	return true;
}
ID_INLINE bool SndBakeEchoTapValid( const sndBakeEchoTap_t& tap, const int numPlanes, const int maxDelay )
{
	const int order = tap.order;
	const bool orderBad = ( tap.kind == SND_ECHO_MIRROR ) ? order != 1 : ( ( tap.kind == SND_ECHO_CORNER ) ? order != 3 :
						  ( ( tap.kind == SND_ECHO_SERIES ) ? ( order < 2 || order > SND_ECHO_MAX_ORDER ) : order != 2 ) );
	if( tap.kind >= SND_ECHO_KINDS || orderBad || tap.delay > maxDelay
			|| !SndEchoFloatsClean( &tap.length, SND_SIZE_ECHO_TAP - ( int )offsetof( sndBakeEchoTap_t, length ) ) || !( tap.length > 0.0f )
			|| !( tap.fraction > 0.0f && tap.fraction <= 1.0f ) )
	{
		return false;
	}
	const int named = SndEchoKindPlanes( tap.kind );
	for( int k = 0; k < 3; k++ )
	{
		const bool used = k < named;
		if( ( used && ( tap.planes[k] < 0 || tap.planes[k] >= numPlanes || ( k > 0 && tap.planes[k] == tap.planes[0] )
						|| ( k > 1 && tap.planes[k] == tap.planes[1] ) ) ) || ( !used && tap.planes[k] != -1 ) )
		{
			return false;
		}
	}
	const float lengthSqr = tap.direction[0] * tap.direction[0] + tap.direction[1] * tap.direction[1] + tap.direction[2] * tap.direction[2];
	const double samples = ( double )tap.length * ( double )SND_ECHO_METRES / ( double )SND_ECHO_SPEED * ( double )SND_ECHO_RATE;
	if( !( lengthSqr > 0.998f && lengthSqr < 1.002f ) || !( tap.energy[0] >= 0.0f && tap.energy[1] >= 0.0f && tap.energy[2] >= 0.0f )
			|| samples - ( double )tap.delay > 1.0 || ( double )tap.delay - samples > 1.0 )
	{
		return false;
	}
	return true;
}
//puncho end
//puncho start - TE7a1 (TE7-DESIGN D4): version 2's own test. Refuses as version 1's does (a size unlike the counts; a
// version, unit, rate or run cap not version 2's; a plane, a tap as SndBakeEchoTapValid), and: numBins under SND_ECHO_BINS
// (the early span T's bins 0..7 must be there) or over SND_ECHO_V2_BINS; maxDelay under SND_ECHO_MAX_DELAY or past its
// bins' end; a probe's run not right after the previous one's, more than SND_ECHO_MAX_TAPS in window A or
// SND_ECHO_LATE_TAPS in window B, the runs not ending at the tap count; its share or curve not finite, negative or the
// share over 1; a window A tap past SND_ECHO_MAX_DELAY, a window B tap past maxDelay; either window out of delay order
//puncho - TE7a1r1: and, as the format promises: a window B pair (pairs stay at 70 ms) or a window B delay under 70 ms
// (SND_ECHO_LATE_MIN_DELAY; Opus's closing note); AXTE7A1-M-3 (Neon): an early sum that is not finite (bins 0..7 can each be
// finite and still sum past FLT_MAX), so a version 2 view's early sums are finite, as version 1's stored ones
ID_INLINE float SndBakeEchoEarlySum( const float* bins );
ID_INLINE bool SndBakeEchoes2Valid( const byte* data, const uint32 bytes, const int numProbes )
{
	if( data == NULL || bytes < SND_SIZE_ECHO_HEAD2 )
	{
		return false;
	}
	const sndBakeEchoHead2_t& head = *( const sndBakeEchoHead2_t* )data;
	if( head.version != SND_BAKE_ECHO_VERSION || numProbes < 0 || head.numProbes != numProbes || head.numPlanes < 0 || head.numTaps < 0
			|| ( int64 )head.numTaps > ( int64 )SND_ECHO_V2_MAX_TAPS * numProbes || ( int64 )head.numPlanes > 3 * ( int64 )head.numTaps
			|| !SndEchoFloatsClean( &head.speedOfSound, 2 * ( int )sizeof( float ) ) || head.speedOfSound != SND_ECHO_SPEED
			|| head.metresPerUnit != SND_ECHO_METRES || head.sampleRate != SND_ECHO_RATE || head.maxTaps != SND_ECHO_V2_MAX_TAPS
			|| head.numBins < SND_ECHO_BINS || head.numBins > SND_ECHO_V2_BINS || head.maxDelay < SND_ECHO_MAX_DELAY
			|| head.maxDelay > head.numBins * SND_ECHO_BIN_SAMPLES - 1 )
	{
		return false;
	}
	const int probeBytes = SND_SIZE_ECHO_PROBE2( head.numBins );
	const uint64 expected = ( uint64 )SND_SIZE_ECHO_HEAD2 + ( uint64 )SND_SIZE_ECHO_PLANE * ( uint32 )head.numPlanes
							+ ( uint64 )probeBytes * ( uint32 )head.numProbes + ( uint64 )SND_SIZE_ECHO_TAP * ( uint32 )head.numTaps;
	if( expected != ( uint64 )bytes )
	{
		return false;
	}
	const sndBakeEchoPlane_t* planes = ( const sndBakeEchoPlane_t* )( data + SND_SIZE_ECHO_HEAD2 );
	const byte* records = ( const byte* )( planes + head.numPlanes );
	const sndBakeEchoTap_t* taps = ( const sndBakeEchoTap_t* )( records + ( size_t )probeBytes * head.numProbes );
	if( !SndBakeEchoPlanesValid( planes, head.numPlanes ) )
	{
		return false;
	}
	int64 next = 0;
	for( int p = 0; p < head.numProbes; p++ )
	{
		const sndBakeEchoProbe2_t& probe = *( const sndBakeEchoProbe2_t* )( records + ( size_t )probeBytes * p );
		const float* traced = ( const float* )( records + ( size_t )probeBytes * p + SND_SIZE_ECHO_PROBE2_FIXED );
		if( probe.firstTap != next || probe.numTaps > SND_ECHO_MAX_TAPS || probe.numLate > SND_ECHO_LATE_TAPS
				|| !SndEchoFloatsClean( &probe.share, probeBytes - ( int )offsetof( sndBakeEchoProbe2_t, share ) )
				|| !( probe.share >= 0.0f && probe.share <= 1.0f ) )
		{
			return false;
		}
		for( int i = 0; i < SND_NUM_BANDS * head.numBins; i++ )
		{
			if( !( traced[i] >= 0.0f ) )
			{
				return false;
			}
		}
		//puncho - TE7a1r1: AXTE7A1-M-3: each band's early sum as the game takes it, finite (a sum past FLT_MAX is +Inf)
		for( int b = 0; b < SND_NUM_BANDS; b++ )
		{
			const float early = SndBakeEchoEarlySum( traced + b * head.numBins );
			if( !SndEchoFloatsClean( &early, ( int )sizeof( early ) ) )
			{
				return false;
			}
		}
		next += ( int64 )probe.numTaps + probe.numLate;
	}
	if( next != head.numTaps )
	{
		return false;
	}
	// each probe's run, proved above to tile the taps: window A's to SND_ECHO_MAX_DELAY, window B's to maxDelay, each window
	// in delay order (equal delays allowed, as version 1's)
	for( int p = 0; p < head.numProbes; p++ )
	{
		const sndBakeEchoProbe2_t& probe = *( const sndBakeEchoProbe2_t* )( records + ( size_t )probeBytes * p );
		const int numRun = probe.numTaps + probe.numLate;
		for( int n = 0; n < numRun; n++ )
		{
			const sndBakeEchoTap_t& tap = taps[probe.firstTap + n];
			//puncho - TE7a1r1: a window B tap no pair and not under 70 ms
			if( !SndBakeEchoTapValid( tap, head.numPlanes, ( n < probe.numTaps ) ? SND_ECHO_MAX_DELAY : head.maxDelay )
					|| ( n > 0 && n != probe.numTaps && tap.delay < taps[probe.firstTap + n - 1].delay )
					|| ( n >= probe.numTaps && ( tap.kind == SND_ECHO_PAIR || tap.delay < SND_ECHO_LATE_MIN_DELAY ) ) )
			{
				return false;
			}
		}
	}
	return true;
}
//puncho end
//puncho - TE2r1: AXTE2C-2 (the director's ruling): a BAK_PROBE_ECHOES head of another version than this build's is treated as
// absent: SndBakeStep1 still proves its place and size, then leaves out's echo records NULL and names the version in
// echoSkippedVersion, so the file loads and plays without echoes, Stage A keeps it, and the bake's stale rule asks this:
// true only for a section this build reads (present, at least a head, of SND_BAKE_ECHO_VERSION). data is a whole file
// whose directory the caller has proved
//puncho start - TE7a1 (TE7-DESIGN D4): the head version of the file's BAK_PROBE_ECHOES (data a whole file whose directory
// the caller has proved), 0 with none or one under a head (the scan SndBakeEchoesKnown made, moved here)
ID_INLINE uint32 SndBakeEchoesVersion( const byte* data )
{
	const sndFileHeader_t* header = ( const sndFileHeader_t* )data;
	const sndSection_t* dir = ( const sndSection_t* )( data + SND_HEADER_SIZE );
	for( uint32 i = 0; i < header->numSections; i++ )
	{
		if( dir[i].id == BAK_PROBE_ECHOES )
		{
			return ( dir[i].size >= SND_SIZE_ECHO_HEAD ) ? ( ( const sndBakeEchoHead_t* )( data + dir[i].offset ) )->version : 0;
		}
	}
	return 0;
}
//puncho end
//puncho - TE7a1 (TE7-DESIGN D4): the version this build writes (2) only: a version 1 bake is stale for the key's echoes, so
// every map rebakes into version 2, though the game still plays version 1 (acoustic_bake.cpp's stale rule asks
// SndBakeEchoesVersion for its other half)
//puncho - TE7e: the game no longer plays version 1 (it loads as no echoes until the rebake)
ID_INLINE bool SndBakeEchoesKnown( const byte* data )
{
	return SndBakeEchoesVersion( data ) == SND_BAKE_ECHO_VERSION;
}
//puncho start - TE7a1: the versions this build reads, each with its own test (SndBakeEchoesValid, SndBakeEchoes2Valid);
// SndBakeStep1 reads any other as absent
//puncho - TE7e (DR-736): no longer the game's: it reads version 2 alone (SndBakeStep1). Kept, unchanged, for the bake's stale
// rule (acoustic_bake.cpp): with the key's 0 a section of either version is stale, so a version 1 section is rebaked away
// rather than kept to say "rebake" at every load
ID_INLINE bool SndBakeEchoVersionRead( const uint32 version )
{
	return version == SND_BAKE_ECHO_VERSION_1 || version == SND_BAKE_ECHO_VERSION;
}

// a probe's echo record as either version gives it (SndBakeEchoProbeRead). early is T's bins 0..7 a band, the sums the
// player scales the taps by (snd_reverb.cpp's SndMixEarly_Fill call): version 1's stored sums; version 2's
// SndBakeEchoEarlySum of its curve, which the writer rounds so that a version 2 bake gives the float version 1's would
//puncho - TE7e: version 2's record alone
struct sndEchoProbeView_t
{
	int				firstTap;			// into the section's taps
	int				numTaps;			// window A's, the run's first
	int				numLate;			// window B's, after them
	float			share;				// window A's taps over T's bins 0..7, bands summed
	float			early[SND_NUM_BANDS];
	const float*	traced;				// T, numBins a band, band-major
	int				numBins;
};

// one band's bins 0..SND_ECHO_BINS - 1 of T, summed in double from bin 0 up, rounded once to float, a sum under FLT_MIN made
// +0.0: version 1's writer's rule (acoustic_echoes.cpp's Echo_Float on the double sum). The game's and the writer's one rule
ID_INLINE float SndBakeEchoEarlySum( const float* bins )
{
	double sum = 0.0;
	for( int i = 0; i < SND_ECHO_BINS; i++ )
	{
		sum += ( double )bins[i];
	}
	const float rounded = ( float )sum;
	uint32 bits;
	memcpy( &bits, &rounded, sizeof( bits ) );
	return ( ( bits & 0x7f800000u ) == 0 ) ? 0.0f : rounded;
}

// probe p's record from a section its version's test passed: records, recordBytes and numBins as sndBakeStep1_t gives them
// (echoProbeRecords, echoProbeBytes, echoNumBins)
//puncho - TE7e: a version 2 section's (SndBakeEchoes2Valid passed): the version argument and version 1's record are gone
ID_INLINE void SndBakeEchoProbeRead( const byte* records, const int recordBytes, const int numBins, const int p, sndEchoProbeView_t& out )
{
	memset( &out, 0, sizeof( out ) );
	const byte* at = records + ( size_t )recordBytes * p;
	const sndBakeEchoProbe2_t& record = *( const sndBakeEchoProbe2_t* )at;
	out.firstTap = record.firstTap;
	out.numTaps = record.numTaps;
	out.numLate = record.numLate;
	out.share = record.share;
	out.traced = ( const float* )( at + SND_SIZE_ECHO_PROBE2_FIXED );
	out.numBins = numBins;
	for( int b = 0; b < SND_NUM_BANDS; b++ )
	{
		out.early[b] = SndBakeEchoEarlySum( out.traced + b * numBins );
	}
}
//puncho end

//puncho start - PB2b (PB-DESIGN D6, trap 3): the room of a point, a room's nearest probes and the listener's take, plain,
// so that the game (idSoundAcoustics, idSoundReverb, the emitters, the neighbour preparation) and the offline test run
// one rule. Each reads the sections SndBakeStep1 validated: every cell -1 or under numProbes, every probe's room in range
// and in its area's zone. Nothing here traces: the take asks its caller for that

// a point's lattice cell as the probe blend takes it (snd_reverb.cpp's Reverb_Cell, R-SB1b-8): q / S in float, floored.
// False past +-2^28 cells (the blend's REVERB_CELL_LIMIT) or not a number: such a point lies in no area's box
ID_INLINE bool SndRoomCell( const float q[3], const float S, const float Sz, int c[3] )
{
	const float limit = 268435456.0f;
	for( int k = 0; k < 3; k++ )
	{
		const float f = q[k] / ( ( k < 2 ) ? S : Sz );
		if( !( f >= -limit && f <= limit ) )
		{
			return false;
		}
		int i = ( int )f;					// toward 0, exact here; one down for a negative fraction: floorf's value
		i -= ( ( float )i > f ) ? 1 : 0;
		c[k] = i;
	}
	return true;
}

// the probe of cell c + ( dx, dy, dz ) in area's box when it is one of area's own probes, else -1 (outside the box, an
// empty cell, or a damaged one naming another area's probe). R-SB1b-9's arithmetic: the offsets in int64, as the blend's
ID_INLINE int SndRoomCellProbe( const sndBakeArea_t& box, const int32* cells, const sndBakeProbe_t* probes, const int numProbes, const int area,
								const int c[3], const int dx, const int dy, const int dz )
{
	const int64 lx = ( int64 )c[0] + dx - box.cellMin[0];
	const int64 ly = ( int64 )c[1] + dy - box.cellMin[1];
	const int64 lz = ( int64 )c[2] + dz - box.cellMin[2];
	if( lx < 0 || lx >= box.dims[0] || ly < 0 || ly >= box.dims[1] || lz < 0 || lz >= box.dims[2] )
	{
		return -1;
	}
	const int p = cells[box.firstCell + ( int )lx + box.dims[0] * ( ( int )ly + box.dims[1] * ( int )lz )];
	return ( p >= 0 && p < numProbes && probes[p].area == area ) ? p : -1;
}

// D6: the room of a point in an area. The point's cell in the area's box gives its probe's room; an empty cell takes the
// room of the area's probe nearest the point (straight distance squared in float; a tie, the lower probe) among the 27
// cells round it; with none, the area's main room, its zone (BAK_AREAS.zone, room z < the groups). -1 with no room
// sections (probeRooms NULL) or an area out of range: every caller then does what it did before the rooms
//puncho - PB5: the rule split in two: SndProbeOfPoint is the probe it finds (-1 none: the point's cell outside every
// limit, or no probe of the area in the 27 cells), SndRoomOfPoint that probe's room, else the area's zone, as before
ID_INLINE int SndProbeOfPoint( const sndBakeArea_t* areas, const int numAreas, const int32* cells, const sndBakeProbe_t* probes, const int numProbes,
							   const float S, const float Sz, const int area, const float pos[3] )
{
	if( areas == NULL || area < 0 || area >= numAreas )
	{
		return -1;
	}
	const sndBakeArea_t& box = areas[area];
	int c[3];
	if( !SndRoomCell( pos, S, Sz, c ) )
	{
		return -1;
	}
	const int own = SndRoomCellProbe( box, cells, probes, numProbes, area, c, 0, 0, 0 );
	if( own >= 0 )
	{
		return own;
	}
	int best = -1;
	float bestDistSqr = 0.0f;
	for( int dz = -1; dz <= 1; dz++ )
	{
		for( int dy = -1; dy <= 1; dy++ )
		{
			for( int dx = -1; dx <= 1; dx++ )
			{
				const int p = SndRoomCellProbe( box, cells, probes, numProbes, area, c, dx, dy, dz );
				if( p < 0 )
				{
					continue;
				}
				const float ex = probes[p].position[0] - pos[0];
				const float ey = probes[p].position[1] - pos[1];
				const float ez = probes[p].position[2] - pos[2];
				const float distSqr = ex * ex + ey * ey + ez * ez;
				if( best < 0 || distSqr < bestDistSqr || ( distSqr == bestDistSqr && p < best ) )
				{
					best = p;
					bestDistSqr = distSqr;
				}
			}
		}
	}
	return best;
}
ID_INLINE int SndRoomOfPoint( const sndBakeArea_t* areas, const int numAreas, const int32* cells, const sndBakeProbe_t* probes, const int numProbes,
							  const int32* probeRooms, const float S, const float Sz, const int area, const float pos[3] )
{
	if( probeRooms == NULL || areas == NULL || area < 0 || area >= numAreas )
	{
		return -1;
	}
	const int probe = SndProbeOfPoint( areas, numAreas, cells, probes, numProbes, S, Sz, area, pos );
	return ( probe >= 0 ) ? probeRooms[probe] : areas[area].zone;
}

// D6: the probes of room nearest a point, at most SND_ROOM_TAKE_PROBES, nearest first (straight distance squared in
// float; a tie, the lower probe); their count. One pass over the probes in order, no allocation
#define SND_ROOM_TAKE_PROBES	4
ID_INLINE int SndRoomNearestProbes( const sndBakeProbe_t* probes, const int numProbes, const int32* probeRooms, const int room, const float pos[3],
									int out[SND_ROOM_TAKE_PROBES] )
{
	float outDistSqr[SND_ROOM_TAKE_PROBES];
	int count = 0;
	for( int p = 0; p < numProbes && probeRooms != NULL; p++ )
	{
		if( probeRooms[p] != room )
		{
			continue;
		}
		const float ex = probes[p].position[0] - pos[0];
		const float ey = probes[p].position[1] - pos[1];
		const float ez = probes[p].position[2] - pos[2];
		const float distSqr = ex * ex + ey * ey + ez * ez;
		// probes come in ascending order, so one equal to a kept probe goes after it
		int at = count;
		while( at > 0 && outDistSqr[at - 1] > distSqr )
		{
			at--;
		}
		if( at >= SND_ROOM_TAKE_PROBES )
		{
			continue;
		}
		const int last = ( count < SND_ROOM_TAKE_PROBES ) ? count : SND_ROOM_TAKE_PROBES - 1;
		for( int i = last; i > at; i-- )
		{
			out[i] = out[i - 1];
			outDistSqr[i] = outDistSqr[i - 1];
		}
		out[at] = p;
		outDistSqr[at] = distSqr;
		count = ( count < SND_ROOM_TAKE_PROBES ) ? count + 1 : count;
	}
	return count;
}

// trap 3: the rooms owning one of the area's own probes in the 27 cells round a point (cells z, then y, then x
// ascending, as the room lookup reads them), appended to list[ count, max ) each once, leaving out exclude and every
// room already in list[ 0, count ); the new count. count unchanged with no room sections or an area out of range
ID_INLINE int SndRoomsNearPoint( const sndBakeArea_t* areas, const int numAreas, const int32* cells, const sndBakeProbe_t* probes, const int numProbes,
								 const int32* probeRooms, const float S, const float Sz, const int area, const float pos[3], const int exclude, int* list,
								 int count, const int max )
{
	int c[3];
	if( probeRooms == NULL || areas == NULL || area < 0 || area >= numAreas || !SndRoomCell( pos, S, Sz, c ) )
	{
		return count;
	}
	for( int dz = -1; dz <= 1; dz++ )
	{
		for( int dy = -1; dy <= 1; dy++ )
		{
			for( int dx = -1; dx <= 1 && count < max; dx++ )
			{
				const int p = SndRoomCellProbe( areas[area], cells, probes, numProbes, area, c, dx, dy, dz );
				if( p < 0 || probeRooms[p] == exclude )
				{
					continue;
				}
				bool listed = false;
				for( int i = 0; i < count && !listed; i++ )
				{
					listed = ( list[i] == probeRooms[p] );
				}
				if( !listed )
				{
					list[count++] = probeRooms[p];
				}
			}
		}
	}
	return count;
}

// D6: the listener's take of a candidate room (R-SB4-14's rule, keyed by room). A candidate of another group than the
// room taken (or with none taken) is taken as before the rooms: at a cut, after the dwell, or when the hysteresis test
// says so. One of the same group only at a cut, or after the dwell and when the segment test finds one clear segment.
// Each test is the caller's (the world's traces), asked only when the decision needs it: hysteresis NULL takes at once,
// segment NULL never. Without room sections a candidate and its group are the area's zone, so no two differ but by
// group: the rule is the one before the rooms
struct sndRoomTakeIn_t
{
	int			candidate;			// the room by place (SndRoomOfPoint), else the area's zone
	int			candidateGroup;		// its group (BAK_ROOMS.zone)
	int			current;			// the room taken; -1 none
	int			currentGroup;		// its group; -1 none
	float		dwellMs;			// how long candidate has been the candidate without a break
	float		dwellLimitMs;		// s_acousticReverbDwellMs
	bool		cut;				// a teleport, a load or the arm
	bool		pad[3];
};
typedef bool ( *sndRoomTakeTest_t )( void* ctx );
enum sndRoomTake_t
{
	SND_ROOMTAKE_STAY	= 0,		// the room taken stays
	SND_ROOMTAKE_TAKE	= 1,		// taken with no segment: a cut, or another group (the dwell or the hysteresis)
	SND_ROOMTAKE_CLEAR	= 2			// taken in the same group: the dwell and one clear segment
};
ID_INLINE int SndRoomTake_Decide( const sndRoomTakeIn_t& in, const sndRoomTakeTest_t hysteresis, const sndRoomTakeTest_t segment, void* ctx )
{
	if( in.candidate == in.current )
	{
		return SND_ROOMTAKE_STAY;
	}
	if( in.cut )
	{
		return SND_ROOMTAKE_TAKE;
	}
	const bool sameGroup = ( in.current >= 0 && in.candidateGroup >= 0 && in.candidateGroup == in.currentGroup );
	const bool dwelt = ( in.dwellMs >= in.dwellLimitMs );
	if( !sameGroup )
	{
		return ( dwelt || hysteresis == NULL || hysteresis( ctx ) ) ? SND_ROOMTAKE_TAKE : SND_ROOMTAKE_STAY;
	}
	return ( dwelt && segment != NULL && segment( ctx ) ) ? SND_ROOMTAKE_CLEAR : SND_ROOMTAKE_STAY;
}

//puncho - PB2br1 (AXPB2BC-1): after both takes of an update, Zc (own) follows P when the two rooms lie in one group. Zc's
// take into another group needs no segment (the dwell or the hysteresis) while P's inside its group does, so behind a thin
// wall Zc could hold the room P refused, and P, no longer OWN, would glide to the directional role. One room a group (no
// room sections, or every zone one room) makes two rooms of one group the same room: nothing changes there
ID_INLINE int SndRoomTake_OwnFollowsP( const int own, const int ownGroup, const int P, const int pGroup )
{
	return ( own >= 0 && P >= 0 && own != P && ownGroup >= 0 && ownGroup == pGroup ) ? P : own;
}
//puncho end

#if defined( USE_SOUND_MIXER ) || defined( DMAP )
//puncho: R1a2. Explicit little-endian words, including unaligned float64 levels.
ID_INLINE uint32 SndBakeReadU32( const byte* p )
{
	return ( uint32 )p[0] | ( ( uint32 )p[1] << 8 ) | ( ( uint32 )p[2] << 16 ) | ( ( uint32 )p[3] << 24 );
}
ID_INLINE void SndBakeWriteU32( byte* p, uint32 value )
{
	for( int i = 0; i < 4; i++ )
	{
		p[i] = ( byte )( value >> ( 8 * i ) );
	}
}
ID_INLINE float SndBakeReadFloat( const byte* p )
{
	const uint32 bits = SndBakeReadU32( p );
	float value;
	memcpy( &value, &bits, 4 );
	return value;
}
ID_INLINE void SndBakeWriteFloat( byte* p, float value )
{
	uint32 bits;
	memcpy( &bits, &value, 4 );
	SndBakeWriteU32( p, bits );
}
ID_INLINE double SndBakeReadDouble( const byte* p )
{
	const uint64 bits = SndBakeReadU32( p ) | ( ( uint64 )SndBakeReadU32( p + 4 ) << 32 );
	double value;
	memcpy( &value, &bits, 8 );
	return value;
}
ID_INLINE void SndBakeWriteDouble( byte* p, double value )
{
	uint64 bits;
	memcpy( &bits, &value, 8 );
	SndBakeWriteU32( p, ( uint32 )bits );
	SndBakeWriteU32( p + 4, ( uint32 )( bits >> 32 ) );
}
ID_INLINE bool SndBakeRevisionSupported( uint32 revision )
{
	return revision == SND_BAKER_REVISION_BAKE;
}
ID_INLINE bool SndBakeEnergyValid( const byte* data, uint32 bytes, const sndReverb_t* zones, uint32 numZones )
{
	if( bytes < 32 )
	{
		return false;
	}
	const uint32 bins = SndBakeReadU32( data + 20 );
	if( bins < 1 || bins > 400 )
	{
		return false;
	}
	const uint32 stride = 16 + 12 * bins;
	const uint32 fields[8] = { SND_BAKE_ENERGY_VERSION, 32, numZones, 3, 1, bins, 441, stride };
	for( int i = 0; i < 8; i++ )
	{
		if( SndBakeReadU32( data + 4 * i ) != fields[i] )
		{
			return false;
		}
	}
	if( ( uint64 )bytes != 32 + ( uint64 )numZones * stride )
	{
		return false;
	}
	for( uint32 z = 0; z < numZones; z++ )
	{
		const byte* record = data + 32 + ( size_t )z * stride;
		const uint32 usable = SndBakeReadU32( record );
		if( usable > bins )
		{
			return false;
		}
		for( uint32 i = 4; i < stride; i += 4 )
		{
			const uint32 bits = SndBakeReadU32( record + i );
			if( bits >= 0x7f800000u || ( usable == 0 && bits != 0 ) )
			{
				return false;
			}
		}
		for( int band = 0; band < 3; band++ )
		{
			if( SndBakeReadU32( record + 4 + 4 * band ) != 0 &&
				!( zones[z].decayTime[band] >= 0.1f && zones[z].decayTime[band] <= 20.0f ) )
			{
				return false;
			}
		}
	}
	return true;
}
ID_INLINE bool SndBakeIRValid( const byte* data, uint32 bytes, const sndReverb_t* zones, uint32 numZones )
{
	const uint64 start = 48 + ( uint64 )80 * numZones;
	if( bytes < start )
	{
		return false;
	}
	const uint32 fields[12] = { SND_BAKE_IR_VERSION, 48, numZones, 80, 1, 44100, 441, 2, 1772, ( uint32 )start, 0, 0 };
	for( int i = 0; i < 12; i++ )
	{
		if( SndBakeReadU32( data + 4 * i ) != fields[i] )
		{
			return false;
		}
	}
	uint64 cursor = start;
	for( uint32 z = 0; z < numZones; z++ )
	{
		const byte* record = data + 48 + ( size_t )80 * z;
		const uint32 parts = SndBakeReadU32( record ), flags = SndBakeReadU32( record + 4 );
		if( parts > 400 || flags > 1 || ( flags != 0 && parts != 400 ) ||
			SndBakeReadU32( record + 8 ) != ( parts == 0 ? 0 : cursor ) ||
			( uint64 )1000 + z > 0xffffffffu || SndBakeReadU32( record + 12 ) != 1000 + z ||
			cursor + ( uint64 )1772 * parts > bytes )
		{
			return false;
		}
		double energy[2] = {};
		for( uint32 part = 0; part < parts; part++ )
		{
			const byte* block = data + ( size_t )cursor + 1772 * part;
			for( int channel = 0; channel < 2; channel++ )
			{
				const uint32 bits = SndBakeReadU32( block + 4 * channel );
				if( bits >= 0x7f800000u )
				{
					return false;
				}
				const float scale = SndBakeReadFloat( block + 4 * channel );
				if( bits != 0 && !( scale >= 1e-30f && scale <= SND_IR_MAX_STORED_SCALE ) )
				{
					return false;
				}
				int peak = 0;
				int64 squares = 0;
				for( int i = 0; i < 441; i++ )
				{
					const byte* p = block + 8 + 882 * channel + 2 * i;
					const int word = p[0] | ( p[1] << 8 );
					const int q = word < 32768 ? word : word - 65536;
					if( q == -32768 )
					{
						return false;
					}
					const int magnitude = q < 0 ? -q : q;
					if( magnitude > peak )
					{
						peak = magnitude;
					}
					squares += ( int64 )q * q;
				}
				if( peak != ( bits == 0 ? 0 : 32767 ) )
				{
					return false;
				}
				const double factor = ( double )scale / 32767.0;
				energy[part < 8 ? 0 : 1] += factor * factor * ( double )squares;
			}
		}
		cursor += ( uint64 )1772 * parts;
		for( int group = 0; group < 2; group++ )
		{
			const byte* level = record + 16 + 32 * group;
			for( int i = 0; i < 3; i++ )
			{
				const uint32 low = SndBakeReadU32( level + 8 * i ), high = SndBakeReadU32( level + 8 * i + 4 );
				if( ( high & 0x7ff00000u ) == 0x7ff00000u || ( high == 0x80000000u && low == 0 ) )
				{
					return false;
				}
			}
			//puncho: DAZ must not turn a nonzero wire value into an accepted numeric zero.
			const bool savedZero = ( SndBakeReadU32( level ) | SndBakeReadU32( level + 4 ) ) == 0;
			const bool offsetZero = ( SndBakeReadU32( level + 16 ) | SndBakeReadU32( level + 20 ) ) == 0;
			const double saved = SndBakeReadDouble( level ), db = SndBakeReadDouble( level + 8 );
			if( saved < 0.0 || ( energy[group] == 0.0 ? !savedZero : fabs( saved - energy[group] ) > 2e-6 * energy[group] ) )
			{
				return false;
			}
			const bool silent = energy[group] == 0.0;
			const float recordDb = group == 0 ? zones[z].earlyDb : zones[z].lateDb;
			const bool valid = recordDb > SND_IR_SILENT_DB;
			const bool offsetValid = valid && !silent;
			const uint32 expectedFlags = ( silent ? 1u : 0u ) | ( valid ? 2u : 0u ) | ( offsetValid ? 4u : 0u );
			const double expectedDb = silent ? -100.0 : 10.0 * log10( saved / 1.00000004909 );
			const double offset = SndBakeReadDouble( level + 16 );
			if( SndBakeReadU32( level + 24 ) != expectedFlags || SndBakeReadU32( level + 28 ) != 0 ||
				fabs( db - expectedDb ) > 1e-6 || ( offsetValid ? fabs( offset - ( db - recordDb ) ) > 1e-6 : !offsetZero ) )
			{
				return false;
			}
		}
	}
	return cursor == bytes;
}
#endif

//puncho start - TE7f (TE7F-DESIGN 1): MSH_STATICS' and BAK_STATICS' test, one for Stage A's writer, the bake's mesh read, the
// game's load and Stage A's and the bake's test of an old bake. Refuses: a size unlike the head's counts; a version not
// SND_STATICS_VERSION or a reserved word not 0; no record (the section is written only where a map has one) or more than
// SND_STATICS_MAX; names not starting and ending with a 0; a name offset of 0 or outside them or naming ""; a float not
// finite; a box whose min passes its max; a kind or flag this build does not know. data is 4-aligned (16-aligned section)
struct sndStaticsView_t
{
	const sndMeshStatic_t*	records;
	int						numStatics;
	const char*				names;			// nameBytes bytes, ends with a 0: every record's name is terminated inside it
	int						nameBytes;
};
ID_INLINE bool SndStaticsValid( const byte* data, const uint32 size, sndStaticsView_t& out )
{
	memset( &out, 0, sizeof( out ) );
	if( data == NULL || size < SND_SIZE_STATICS_HEAD )
	{
		return false;
	}
	const sndStaticsHead_t& head = *( const sndStaticsHead_t* )data;
	if( head.version != SND_STATICS_VERSION || head.reserved != 0 || head.numStatics == 0 || head.numStatics > SND_STATICS_MAX || head.nameBytes < 2
			|| ( uint64 )SND_SIZE_STATICS_HEAD + ( uint64 )head.numStatics * SND_SIZE_MESH_STATIC + head.nameBytes != ( uint64 )size )
	{
		return false;
	}
	const sndMeshStatic_t* records = ( const sndMeshStatic_t* )( data + SND_SIZE_STATICS_HEAD );
	const char* names = ( const char* )( records + head.numStatics );
	if( names[0] != '\0' || names[head.nameBytes - 1] != '\0' )
	{
		return false;
	}
	for( uint32 i = 0; i < head.numStatics; i++ )
	{
		const sndMeshStatic_t& s = records[i];
		if( s.nameOffset == 0 || s.nameOffset >= head.nameBytes || names[s.nameOffset] == '\0' || s.kind > SND_STATIC_COLLISION
				|| ( s.flags & ~( uint32 )SND_STATIC_SCALED ) != 0
				|| !SndFloatsFinite( s.origin, ( int )( offsetof( sndMeshStatic_t, kind ) - offsetof( sndMeshStatic_t, origin ) ) ) )
		{
			return false;
		}
		for( int k = 0; k < 3; k++ )
		{
			if( !( s.bounds[0][k] <= s.bounds[1][k] ) )
			{
				return false;
			}
		}
		//puncho - TE7f r1 (AXTE7F-M-2): the axis is three unit rows (Stage A writes them normalized: a length squared within 2e-3 of
		// 1) and, unless flagged scaled or skewed, square to each other (a dot product within 2e-3), as the opening and echo plane
		// tests ask of their normals; a record's huge or zero axis would otherwise reach the collision manager's transform
		for( int r = 0; r < 3; r++ )
		{
			const float* row = s.axis[r];
			const float* next = s.axis[( r + 1 ) % 3];
			const float lengthSqr = row[0] * row[0] + row[1] * row[1] + row[2] * row[2];
			const float square = row[0] * next[0] + row[1] * next[1] + row[2] * next[2];
			if( !( lengthSqr > 0.998f && lengthSqr < 1.002f ) || ( ( s.flags & SND_STATIC_SCALED ) == 0 && !( square >= -2e-3f && square <= 2e-3f ) ) )
			{
				return false;
			}
		}
	}
	out.records = records;
	out.numStatics = ( int )head.numStatics;
	out.names = names;
	out.nameBytes = ( int )head.nameBytes;
	return true;
}
//puncho end

struct sndBakeZoneFoaHead_t
{
	uint32		numZones;
	uint32		numBins;
};
#define SND_SIZE_ZONE_FOA_HEAD	8
#define SND_ZONE_FOA_DIRS		3		// Y (+left), Z (+up), X (+forward) in Doom world SN3D

ID_INLINE bool SndBakeZoneFoaValid( const byte* data, const uint32 bytes, const int numZones )
{
	if( data == NULL || bytes < SND_SIZE_ZONE_FOA_HEAD || numZones < 1 )
	{
		return false;
	}
	const sndBakeZoneFoaHead_t& head = *( const sndBakeZoneFoaHead_t* )data;
	if( head.numZones != ( uint32 )numZones || head.numBins == 0 || head.numBins > 400u )
	{
		return false;
	}
	const uint64 expected = ( uint64 )SND_SIZE_ZONE_FOA_HEAD + ( uint64 )head.numZones * SND_ZONE_FOA_DIRS * SND_NUM_BANDS * head.numBins * sizeof( int16 );
	return expected == ( uint64 )bytes;
}

// the step 1 sections of a .sndbake, pointers into the caller's data
struct sndBakeStep1_t
{
	const sndBakeArea_t*	areas;
	int						numAreas;
	const int32*			cells;
	int						numCells;
	const sndBakeProbe_t*	probes;
	int						numProbes;
	const sndReverb_t*		zones;
	int						numZones;			//puncho - PB2a: BAK_ZONES' records: one a room with the room sections, else one a group
	//puncho - PB2a: the groups (the zone builder's zones, by which sounds route): 1 + the largest BAK_AREAS.zone, 0 with no
	// area. Every area's zone is under it; with the room sections room z < numGroups lies in group z and every room's group
	// is under it (SndBakeRoomsValid), and numZones == numRooms
	int						numGroups;
	const sndBakeDoor_t*	doors;
	int						numDoors;
	const char*				doorStrings;
	int						doorStringBytes;
	const sndSection_t*		devcheck;			// the BAK_DEVCHECK directory entry, NULL when absent
	//puncho - PB1: the two room sections; NULL and 0 in the record-only layout and in the off engine, which skips them
	const int32*			probeRooms;			// numProbeRooms == numProbes when present
	int						numProbeRooms;
	const sndBakeRoom_t*	rooms;
	int						numRooms;
	//puncho - PB3: the doorways, with the room sections (0 of them is valid); NULL and 0 where those are
	const sndBakeOpening_t*	openings;
	int						numOpenings;
	//puncho - TE2: the probes' echoes (BAK_PROBE_ECHOES, SndBakeEchoesValid passed), when the bake wrote them; NULL and 0
	// otherwise, and always in the off engine
	//puncho - TE7e: SndBakeEchoes2Valid's; version 1's probe records (echoProbes) are gone with their reader
	const sndBakeEchoPlane_t*	echoPlanes;
	int						numEchoPlanes;
	int						numEchoProbes;		// numProbes records when present
	const sndBakeEchoTap_t*	echoTaps;
	int						numEchoTaps;
	//puncho - TE2r1: AXTE2C-2: the version of a BAK_PROBE_ECHOES this build does not read (its records left NULL above); 0 none
	//puncho - TE7e: version 1's among them
	uint32					echoSkippedVersion;
	//puncho start - TE7a1 (TE7-DESIGN D4): the section's version when read (SND_BAKE_ECHO_VERSION_1 or SND_BAKE_ECHO_VERSION,
	// 0 none), its probe records of either version (echoProbeBytes each: read them through SndBakeEchoProbeRead) and
	// version 2's curve bins and latest delay (0 for version 1). echoProbes above is version 1's records only, NULL for 2
	//puncho - TE7e: SND_BAKE_ECHO_VERSION or 0, the records version 2's
	uint32					echoVersion;
	const byte*				echoProbeRecords;
	int						echoProbeBytes;
	int						echoNumBins;
	int						echoMaxDelay;
	//puncho end
	//puncho - TE7f: BAK_STATICS (SndStaticsValid passed), when the bake wrote it; zeroed otherwise, and always in the off engine
	sndStaticsView_t		statics;
	//puncho - NPA: (A1, A2, A4) BAK_ROOM_OPENINGS_ALL (SndBakeOpeningsValid, any zones) and BAK_BAKE_KEYS (SndBakeKeysValid),
	// when the bake wrote them; NULL and 0 otherwise (a bake whose four stage A keys are 0), and always in the off engine
	const sndBakeOpening_t*	openingsAll;
	int						numOpeningsAll;
	const sndBakeKeys_t*	bakeKeys;
	const int16*			zoneFoa;		// optional BAK_ZONE_FOA payload: [numZones][3][3][zoneFoaBins]
	int						zoneFoaBins;
};

/*
SndBakeStep1, R-SB3-7 without the render world: the directory and the six step 1 sections, one pass each, in this
order: each directory entry (ascending ids, offset 16-aligned and past the directory; a step 1 section inside
step1Bytes with size == count * record size, BAK_STRINGS count 0 and size > 0; BAK_DEVCHECK inside fileLength
with count 0; other ids skipped), the six present, then the records: areas (zone, dims, firstCell, probe range, the
stepwise lattice product, finite reverb), cells (-1 or a probe), probes (area < the file's area count, finite),
zones (finite), doors (at most 32,768 for the edges' int16; portal >= 0, areas in range, name inside the strings,
finite), the last string byte 0. Returns 0 with out filled, or the id of the first section that fails; a failing
directory entry whose id is 0 returns 0xffffffff, since 0 is the pass.

Off builds rely on, and do not test, what the caller has established: data holds at least step1Bytes bytes from
the file's byte 0, 4-aligned; numSections <= SND_MAX_SECTIONS, so the directory (112 + 16 * numSections bytes) lies
inside data; step1Bytes <= fileLength. The magic and outer version are the caller's checks, as are the area count
and each door's portal against the render world.
//puncho: RA2-5. Mixer and DMAP builds also test the caller's bounds, the revision (the current one), every directory entry
inside the file without overlap, and for the two-section layout (either 0x107 or 0x108 in the directory; one alone gives
the missing id) the nine sections in order, both new sections by SndBakeEnergyValid and SndBakeIRValid, every step 1 gap
zero and step1Bytes the end of BAK_ZONE_IR rounded to 16. Bounds and revision failures return 0xffffffff. out is filled
only on success and holds no pointer to BAK_ZONE_IR: a stored-map factory finds it in the validated directory.
//puncho - PB1: in those builds the two-section layout is four sections: any of 0x107 to 0x10A present needs all four,
BAK_PROBE_ROOMS by SndBakeProbeRoomsValid, BAK_ROOMS by SndBakeRoomsValid, the eleven ids in order, the gaps zero to the
end of BAK_ROOMS and step1Bytes that end rounded to 16. out holds the two room sections (NULL and 0 otherwise).
//puncho - PB2a: every build: numGroups = 1 + the largest area zone (each area's zone already under BAK_ZONES' count). In
the four-section layout BAK_ZONES' count must equal BAK_ROOMS' (else BAK_ZONES), so BAK_ZONE_ENERGY and BAK_ZONE_IR, tested
against it, hold one record a room; SndBakeRoomsValid takes numGroups: room z < numGroups in group z, every room's group
under numGroups, at least numGroups rooms. The off engine reads no room section: its numZones is the rooms' count when the
file has them, and an area's zone (its group) is its main room, so the zone records it reads by area are the right ones.
//puncho - PB3: the layout is five sections: any of 0x107 to 0x10B present needs all five, BAK_ROOM_OPENINGS (records,
size == count * 140) by SndBakeOpeningsValid, the twelve ids in order, the gaps zero to the end of BAK_ROOM_OPENINGS and
step1Bytes that end rounded to 16. out holds the openings (NULL and 0 otherwise).
//puncho - TE2 (TE-DESIGN D9): 12 or 13 sections: BAK_PROBE_ECHOES (bytes, count 0, inside step 1) is optional, needs the
five, lies between BAK_ROOM_OPENINGS and BAK_DEVCHECK and passes SndBakeEchoesValid against BAK_PROBES' count; with it the
thirteen ids in order, the gaps zero to its end and step1Bytes that end rounded to 16. out holds its records (NULL and 0
otherwise). A file without it is the twelve-section layout, unchanged.
//puncho - TE7e (DR-736): a section of version 2 passes SndBakeEchoes2Valid; one whose head names another nonzero version
(version 1 among them) is placed and sized as above and left unread past that word: out's records NULL and 0, its version in
echoSkippedVersion.
//puncho - TE7f (TE7F-DESIGN 1): BAK_STATICS (bytes, count 0, inside step 1) is optional, needs the five, lies after
BAK_PROBE_ECHOES (or BAK_ROOM_OPENINGS without it) and before BAK_DEVCHECK and passes SndStaticsValid; with it the ids in that
order, the gaps zero to its end and step1Bytes that end rounded to 16. out.statics holds it (zeroed otherwise).
//puncho - NPA: (NP-DESIGN r1 A1, A2, A4) BAK_ROOM_OPENINGS_ALL (records of 140 B) and BAK_BAKE_KEYS (one record of 32 B), each
optional, inside step 1, needing the five, after BAK_STATICS (or the last step 1 section before it) in that order and before
BAK_DEVCHECK; the openings by SndBakeOpeningsValid with any zones, the keys by SndBakeKeysValid; the gaps zero to the last
one's end and step1Bytes that end rounded to 16. out holds them (NULL and 0 otherwise).
//puncho - NPA r1: (AXNPA-O-1, -C-3, -N-2) BAK_BAKE_KEYS needs the five no more: the record-only layout may hold it too, right
after BAK_STRINGS and before BAK_DEVCHECK, by SndBakeKeysValid, the bytes around it zero and step1Bytes its end rounded to 16.
*/
ID_INLINE uint32 SndBakeStep1( const byte* data, int step1Bytes, int fileLength, sndBakeStep1_t& out )
{
#if defined( USE_SOUND_MIXER ) || defined( DMAP )
	//puncho: check the caller's bounds too, before the directory or any blob is indexed.
	if( data == NULL || fileLength < SND_HEADER_SIZE || step1Bytes < SND_HEADER_SIZE || step1Bytes > fileLength )
	{
		return 0xffffffffu;
	}
#endif
	const sndFileHeader_t* header = ( const sndFileHeader_t* )data;
#if defined( USE_SOUND_MIXER ) || defined( DMAP )
	if( !SndBakeRevisionSupported( header->bakerRevision ) || header->numSections > SND_MAX_SECTIONS ||
		SND_HEADER_SIZE + ( uint64 )SND_SECTION_SIZE * header->numSections > ( uint64 )step1Bytes )
	{
		return 0xffffffffu;
	}
	const sndSection_t* energySection = NULL;
	const sndSection_t* irSection = NULL;
	const sndSection_t* probeRoomsSection = NULL;	//puncho - PB1
	const sndSection_t* roomsSection = NULL;
	const sndSection_t* openingsSection = NULL;		//puncho - PB3
	const sndSection_t* echoesSection = NULL;		//puncho - TE2
	const sndSection_t* staticsSection = NULL;		//puncho - TE7f
	const sndSection_t* openingsAllSection = NULL;	//puncho - NPA
	const sndSection_t* bakeKeysSection = NULL;
	const sndSection_t* zoneFoaSection = NULL;
#endif
	const sndSection_t* dir = ( const sndSection_t* )( data + SND_HEADER_SIZE );
	const int numSections = ( int )header->numSections;
	const sndSection_t* step1[BAK_STRINGS - BAK_AREAS + 1] = { NULL, NULL, NULL, NULL, NULL, NULL };
	static const uint32 recordSizes[BAK_DOORS - BAK_AREAS + 1] = { SND_SIZE_BAKE_AREA, SND_SIZE_CELL, SND_SIZE_BAKE_PROBE, SND_SIZE_REVERB, SND_SIZE_BAKE_DOOR };
	const uint32 firstSectionOffset = SND_HEADER_SIZE + SND_SECTION_SIZE * header->numSections;	// none lies over the header or the directory
	const sndSection_t* devcheck = NULL;
	for( int i = 0; i < numSections; i++ )
	{
		const sndSection_t& s = dir[i];
		bool bad = ( i > 0 && s.id <= dir[i - 1].id ) || ( s.offset % 16 ) != 0 || s.offset < firstSectionOffset;
		if( !bad && s.id >= BAK_AREAS && s.id <= BAK_STRINGS )
		{
			bad = ( uint64 )s.offset + s.size > ( uint64 )step1Bytes;
			if( s.id == BAK_STRINGS )
			{
				bad = bad || s.count != 0 || s.size == 0;		// bytes; offset 0 is ""
			}
			else
			{
				bad = bad || ( uint64 )s.size != ( uint64 )s.count * recordSizes[s.id - BAK_AREAS];
			}
			step1[s.id - BAK_AREAS] = &s;
		}
		else if( !bad && s.id == BAK_DEVCHECK )
		{
			bad = ( uint64 )s.offset + s.size > ( uint64 )fileLength || s.count != 0;
			devcheck = &s;
		}
#if defined( USE_SOUND_MIXER ) || defined( DMAP )
		//puncho: reject overlaps for all ids, including opaque sections retained by Stage A.
		bad = bad || ( uint64 )s.offset + s.size > ( uint64 )fileLength ||
			( i > 0 && s.offset < ( uint64 )dir[i - 1].offset + dir[i - 1].size );
		if( s.id == BAK_ZONE_ENERGY || s.id == BAK_ZONE_IR )
		{
			bad = bad || s.count != 0 ||
				( uint64 )s.offset + s.size > ( uint64 )step1Bytes;
			if( s.id == BAK_ZONE_ENERGY )
			{
				energySection = &s;
			}
			else
			{
				irSection = &s;
			}
		}
		//puncho - PB1: the two room sections are records inside step 1
		if( s.id == BAK_PROBE_ROOMS || s.id == BAK_ROOMS )
		{
			bad = bad || ( uint64 )s.offset + s.size > ( uint64 )step1Bytes
				  || ( uint64 )s.size != ( uint64 )s.count * ( s.id == BAK_ROOMS ? SND_SIZE_BAKE_ROOM : SND_SIZE_PROBE_ROOM );
			if( s.id == BAK_PROBE_ROOMS )
			{
				probeRoomsSection = &s;
			}
			else
			{
				roomsSection = &s;
			}
		}
		//puncho - PB3: and the openings
		if( s.id == BAK_ROOM_OPENINGS )
		{
			bad = bad || ( uint64 )s.offset + s.size > ( uint64 )step1Bytes || ( uint64 )s.size != ( uint64 )s.count * SND_SIZE_BAKE_OPENING;
			openingsSection = &s;
		}
		//puncho - TE2: and the echoes, bytes inside step 1
		if( s.id == BAK_PROBE_ECHOES )
		{
			bad = bad || ( uint64 )s.offset + s.size > ( uint64 )step1Bytes || s.count != 0;
			echoesSection = &s;
		}
		//puncho - TE7f: and the statics, bytes inside step 1
		if( s.id == BAK_STATICS )
		{
			bad = bad || ( uint64 )s.offset + s.size > ( uint64 )step1Bytes || s.count != 0;
			staticsSection = &s;
		}
		//puncho - NPA: and the two stage A sections, records inside step 1 (the keys one record)
		if( s.id == BAK_ROOM_OPENINGS_ALL || s.id == BAK_BAKE_KEYS )
		{
			bad = bad || ( uint64 )s.offset + s.size > ( uint64 )step1Bytes
				  || ( uint64 )s.size != ( uint64 )s.count * ( ( s.id == BAK_BAKE_KEYS ) ? SND_SIZE_BAKE_KEYS : SND_SIZE_BAKE_OPENING )
				  || ( s.id == BAK_BAKE_KEYS && s.count != 1 );
			if( s.id == BAK_ROOM_OPENINGS_ALL )
			{
				openingsAllSection = &s;
			}
			else
			{
				bakeKeysSection = &s;
			}
		}
		if( s.id == BAK_ZONE_FOA )
		{
			bad = bad || ( uint64 )s.offset + s.size > ( uint64 )step1Bytes || s.count != 0;
			zoneFoaSection = &s;
		}
#endif
		// any other id is skipped
		if( bad )
		{
			return ( s.id != 0 ) ? s.id : 0xffffffffu;
		}
	}
	for( int i = 0; i <= BAK_STRINGS - BAK_AREAS; i++ )
	{
		if( step1[i] == NULL )
		{
			return BAK_AREAS + i;
		}
	}

	// every size is inside step1Bytes, so every count fits an int
	const sndBakeArea_t* areas = ( const sndBakeArea_t* )( data + step1[BAK_AREAS - BAK_AREAS]->offset );
	const int numAreas = ( int )step1[BAK_AREAS - BAK_AREAS]->count;
	const int32* cells = ( const int32* )( data + step1[BAK_CELLS - BAK_AREAS]->offset );
	const int numCells = ( int )step1[BAK_CELLS - BAK_AREAS]->count;
	const sndBakeProbe_t* probes = ( const sndBakeProbe_t* )( data + step1[BAK_PROBES - BAK_AREAS]->offset );
	const int numProbes = ( int )step1[BAK_PROBES - BAK_AREAS]->count;
	const sndReverb_t* zones = ( const sndReverb_t* )( data + step1[BAK_ZONES - BAK_AREAS]->offset );
	const int numZones = ( int )step1[BAK_ZONES - BAK_AREAS]->count;
	const sndBakeDoor_t* doors = ( const sndBakeDoor_t* )( data + step1[BAK_DOORS - BAK_AREAS]->offset );
	const int numDoors = ( int )step1[BAK_DOORS - BAK_AREAS]->count;
	const char* doorStrings = ( const char* )( data + step1[BAK_STRINGS - BAK_AREAS]->offset );
	const int doorStringBytes = ( int )step1[BAK_STRINGS - BAK_AREAS]->size;

	// every index in range
	int numGroups = 0;	//puncho - PB2a: 1 + the largest area zone, taken in the area loop below
	for( int a = 0; a < numAreas; a++ )
	{
		const sndBakeArea_t& area = areas[a];
		bool areasBad = area.zone < 0 || area.zone >= numZones
						|| area.dims[0] < 0 || area.dims[0] > numCells
						|| area.dims[1] < 0 || area.dims[1] > numCells
						|| area.dims[2] < 0 || area.dims[2] > numCells
						|| area.firstCell < 0
						|| area.firstProbe < 0 || area.probeCount < 0 || ( int64 )area.firstProbe + area.probeCount > numProbes
						|| !SndFloatsFinite( &area.defaultReverb, SND_SIZE_REVERB );
		if( !areasBad )
		{
			// in steps, each partial product at most numCells, so none can wrap (L3-1)
			int64 areaCells = ( int64 )area.dims[0] * area.dims[1];
			if( areaCells > numCells )
			{
				areasBad = true;
			}
			else
			{
				areaCells *= area.dims[2];
				areasBad = areaCells > numCells || ( int64 )area.firstCell + areaCells > numCells;
			}
		}
		if( areasBad )
		{
			return BAK_AREAS;
		}
		numGroups = ( area.zone + 1 > numGroups ) ? area.zone + 1 : numGroups;	//puncho - PB2a: area.zone < numZones here
	}
	for( int c = 0; c < numCells; c++ )
	{
		if( cells[c] < -1 || cells[c] >= numProbes )
		{
			return BAK_CELLS;
		}
	}
	for( int p = 0; p < numProbes; p++ )
	{
		if( probes[p].area < 0 || probes[p].area >= numAreas
				|| !SndFloatsFinite( probes[p].position, ( int )( sizeof( probes[p].position ) + sizeof( probes[p].radius ) ) )
				|| !SndFloatsFinite( &probes[p].reverb, SND_SIZE_REVERB ) )
		{
			return BAK_PROBES;
		}
	}
	for( int z = 0; z < numZones; z++ )
	{
		if( !SndFloatsFinite( &zones[z], SND_SIZE_REVERB ) )
		{
			return BAK_ZONES;
		}
	}
	// an edge holds a door's index in an int16 (R-SB3-30): more records than that cannot be used (W4-6)
	if( numDoors > 0x8000 )
	{
		return BAK_DOORS;
	}
	for( int d = 0; d < numDoors; d++ )
	{
		const sndBakeDoor_t& door = doors[d];
		if( door.portal < 0
				|| door.area0 < 0 || door.area0 >= numAreas || door.area1 < 0 || door.area1 >= numAreas
				|| door.nameOffset >= ( uint32 )doorStringBytes
				|| !SndFloatsFinite( door.lossDb, ( int )sizeof( door.lossDb ) ) )
		{
			return BAK_DOORS;
		}
	}
	if( doorStrings[doorStringBytes - 1] != '\0' )
	{
		return BAK_STRINGS;
	}

#if defined( USE_SOUND_MIXER ) || defined( DMAP )
	//puncho - PB1: NULL and 0 outside the four-section layout
	const int32* probeRooms = NULL;
	int numProbeRooms = 0;
	const sndBakeRoom_t* rooms = NULL;
	int numRooms = 0;
	const sndBakeOpening_t* openings = NULL;	//puncho - PB3
	int numOpenings = 0;
	const sndBakeEchoHead2_t* echoHead = NULL;	//puncho - TE2; TE7e: version 2's head alone
	uint32 echoSkippedVersion = 0;				//puncho - TE2r1: AXTE2C-2
	uint32 echoVersion = 0;						//puncho - TE7a1: 1 or 2 when read; TE7e: 2
	sndStaticsView_t statics;					//puncho - TE7f: zeroed without BAK_STATICS
	memset( &statics, 0, sizeof( statics ) );
	const sndBakeOpening_t* openingsAll = NULL;	//puncho - NPA
	int numOpeningsAll = 0;
	const sndBakeKeys_t* bakeKeys = NULL;
	const int16* zoneFoa = NULL;
	int zoneFoaBins = 0;
	//puncho: the two sections are indivisible, and both belong to step 1.
	//puncho - PB1: with the two room sections, four
	//puncho - PB3: with the openings, five
	//puncho - TE2: or the echoes, which need the five
	//puncho - TE7f: or the statics, which need them too
	//puncho - NPA: or a stage A section, which needs them too
	//puncho - NPA r1: (AXNPA-O-1, -C-3, -N-2) but for BAK_BAKE_KEYS, which the record-only layout may hold as well (below)
	if( energySection != NULL || irSection != NULL || probeRoomsSection != NULL || roomsSection != NULL || openingsSection != NULL || echoesSection != NULL ||
			staticsSection != NULL || openingsAllSection != NULL || zoneFoaSection != NULL )	//puncho: R1b2a (R-R1-19): the layout is the directory's
	{
		if( energySection == NULL || !SndBakeEnergyValid( data + energySection->offset, energySection->size, zones, numZones ) )
		{
			return BAK_ZONE_ENERGY;
		}
		if( irSection == NULL || !SndBakeIRValid( data + irSection->offset, irSection->size, zones, numZones ) )
		{
			return BAK_ZONE_IR;
		}
		//puncho - PB1: the room sections after the records they name; each count fits an int (inside step1Bytes)
		if( probeRoomsSection == NULL )
		{
			return BAK_PROBE_ROOMS;
		}
		if( roomsSection == NULL )
		{
			return BAK_ROOMS;
		}
		probeRooms = ( const int32* )( data + probeRoomsSection->offset );
		numProbeRooms = ( int )probeRoomsSection->count;
		rooms = ( const sndBakeRoom_t* )( data + roomsSection->offset );
		numRooms = ( int )roomsSection->count;
		//puncho - PB2a: the zone sections hold one record a room (the two above were tested against BAK_ZONES' count)
		if( numZones != numRooms )
		{
			return BAK_ZONES;
		}
		if( !SndBakeProbeRoomsValid( probeRooms, numProbeRooms, numProbes, numRooms ) )
		{
			return BAK_PROBE_ROOMS;
		}
		if( !SndBakeRoomsValid( rooms, numRooms, probeRooms, probes, numProbes, areas, numGroups ) )	//puncho - PB2a: by group
		{
			return BAK_ROOMS;
		}
		//puncho - PB3: the openings after the rooms they name; the count fits an int (inside step1Bytes)
		if( openingsSection == NULL )
		{
			return BAK_ROOM_OPENINGS;
		}
		openings = ( const sndBakeOpening_t* )( data + openingsSection->offset );
		numOpenings = ( int )openingsSection->count;
		if( !SndBakeOpeningsValid( openings, numOpenings, rooms, numRooms, numDoors ) )
		{
			return BAK_ROOM_OPENINGS;
		}
		//puncho - TE2: the echoes after the openings, when the bake wrote them: one record a BAK_PROBES record
		//puncho - TE2r1: AXTE2C-2: a head of another version is left unread (its place and size are still proved below)
		//puncho - TE3r1: AXTE3M-1 (= AXTE2C-R1-1): another version is a nonzero one; a head of version 0 is a broken section,
		// which the validator below refuses (0 is also echoSkippedVersion's "none", so it is never skipped in silence)
		//puncho - TE7a1 (TE7-DESIGN D4): versions 1 and 2 are read, each by its own test; another is left unread as before
		//puncho - TE7e (DR-736): version 2 alone is read. Version 1 is skipped as any other nonzero version: its head's version
		// word is the one read of the section (its place and size proved below), and the load says to rebake. Anything else (a
		// head of version 0, a section under a head) is version 2's test's, which refuses it, as version 1's did
		if( echoesSection != NULL && echoesSection->size >= SND_SIZE_ECHO_HEAD &&
				( ( const sndBakeEchoHead_t* )( data + echoesSection->offset ) )->version != 0 &&
				( ( const sndBakeEchoHead_t* )( data + echoesSection->offset ) )->version != SND_BAKE_ECHO_VERSION )
		{
			echoSkippedVersion = ( ( const sndBakeEchoHead_t* )( data + echoesSection->offset ) )->version;
		}
		else if( echoesSection != NULL )
		{
			if( !SndBakeEchoes2Valid( data + echoesSection->offset, echoesSection->size, numProbes ) )
			{
				return BAK_PROBE_ECHOES;
			}
			echoHead = ( const sndBakeEchoHead2_t* )( data + echoesSection->offset );
			echoVersion = SND_BAKE_ECHO_VERSION;
		}
		//puncho - TE7f: the statics after the echoes, when the bake wrote them
		if( staticsSection != NULL && !SndStaticsValid( data + staticsSection->offset, staticsSection->size, statics ) )
		{
			return BAK_STATICS;
		}
		//puncho start - NPA: (A1) the openings across zones and through doors, against the rooms and the doors; (A2, A4) the keys
		if( openingsAllSection != NULL )
		{
			openingsAll = ( const sndBakeOpening_t* )( data + openingsAllSection->offset );
			numOpeningsAll = ( int )openingsAllSection->count;
			if( !SndBakeOpeningsValid( openingsAll, numOpeningsAll, rooms, numRooms, numDoors, true ) )
			{
				return BAK_ROOM_OPENINGS_ALL;
			}
		}
		if( bakeKeysSection != NULL )
		{
			bakeKeys = ( const sndBakeKeys_t* )( data + bakeKeysSection->offset );
			if( !SndBakeKeysValid( *bakeKeys ) )
			{
				return BAK_BAKE_KEYS;
			}
		}
		if( zoneFoaSection != NULL )
		{
			if( !SndBakeZoneFoaValid( data + zoneFoaSection->offset, zoneFoaSection->size, numZones ) )
			{
				return BAK_ZONE_FOA;
			}
			const sndBakeZoneFoaHead_t& foaHead = *( const sndBakeZoneFoaHead_t* )( data + zoneFoaSection->offset );
			zoneFoa = ( const int16* )( data + zoneFoaSection->offset + SND_SIZE_ZONE_FOA_HEAD );
			zoneFoaBins = ( int )foaHead.numBins;
		}
		//puncho end
		//puncho - PB1: eleven ids, the gaps to the end of BAK_ROOMS
		//puncho - PB3: twelve, to the end of BAK_ROOM_OPENINGS
		//puncho - TE2: thirteen with BAK_PROBE_ECHOES, to its end; the last step 1 section is stepEnd
		//puncho - TE7f: and BAK_STATICS after it (or after the openings), one more; stepEnd the last of them
		//puncho - NPA: and the two stage A sections after them, the last of them stepEnd
		const sndSection_t* stepEnd = ( zoneFoaSection != NULL ) ? zoneFoaSection :
									  ( ( bakeKeysSection != NULL ) ? bakeKeysSection : ( ( openingsAllSection != NULL ) ? openingsAllSection :
									  ( ( staticsSection != NULL ) ? staticsSection : ( ( echoesSection != NULL ) ? echoesSection : openingsSection ) ) ) );
		uint32 ids[17] = { BAK_AREAS, BAK_CELLS, BAK_PROBES, BAK_ZONES, BAK_DOORS, BAK_STRINGS, BAK_ZONE_ENERGY, BAK_ZONE_IR, BAK_PROBE_ROOMS, BAK_ROOMS,
						   BAK_ROOM_OPENINGS, BAK_DEVCHECK, BAK_DEVCHECK, BAK_DEVCHECK, BAK_DEVCHECK, BAK_DEVCHECK, BAK_DEVCHECK };
		int numIds = 11;
		if( echoesSection != NULL )
		{
			ids[numIds++] = BAK_PROBE_ECHOES;
		}
		if( staticsSection != NULL )
		{
			ids[numIds++] = BAK_STATICS;
		}
		if( openingsAllSection != NULL )	//puncho - NPA
		{
			ids[numIds++] = BAK_ROOM_OPENINGS_ALL;
		}
		if( bakeKeysSection != NULL )
		{
			ids[numIds++] = BAK_BAKE_KEYS;
		}
		if( zoneFoaSection != NULL )
		{
			ids[numIds++] = BAK_ZONE_FOA;
		}
		ids[numIds++] = BAK_DEVCHECK;
		for( int i = 0; i < numIds; i++ )
		{
			if( i >= numSections || dir[i].id != ids[i] )
			{
				return ids[i];
			}
		}
		uint64 previous = firstSectionOffset;
		for( int i = 0; i < numSections && dir[i].id <= stepEnd->id; i++ )	//puncho - TE2: was BAK_ROOM_OPENINGS
		{
			if( dir[i].offset > ( uint32 )step1Bytes )
			{
				return dir[i].id;
			}
			for( uint64 at = previous; at < dir[i].offset; at++ )
			{
				if( data[( size_t )at] != 0 )
				{
					return dir[i].id;
				}
			}
			previous = ( uint64 )dir[i].offset + dir[i].size;
		}
		for( uint64 at = previous; at < ( uint64 )step1Bytes; at++ )
		{
			if( data[( size_t )at] != 0 )
			{
				return stepEnd->id;	//puncho - PB1: the last step 1 section; PB3: the openings now; TE2: or the echoes
			}
		}
	}
	//puncho start - NPA r1: (AXNPA-O-1, -C-3, -N-2) the record-only layout with BAK_BAKE_KEYS (a keys-1 bake of the off build):
	// the six, BAK_BAKE_KEYS, BAK_DEVCHECK in that order, the keys by SndBakeKeysValid, the bytes from BAK_STRINGS' end to the
	// keys and from their end to step1Bytes zero (step1Bytes the keys' end rounded to 16, tested below)
	else if( bakeKeysSection != NULL )
	{
		static const uint32 recordIds[8] = { BAK_AREAS, BAK_CELLS, BAK_PROBES, BAK_ZONES, BAK_DOORS, BAK_STRINGS, BAK_BAKE_KEYS, BAK_DEVCHECK };
		for( int i = 0; i < 8; i++ )
		{
			if( i >= numSections || dir[i].id != recordIds[i] )
			{
				return recordIds[i];
			}
		}
		bakeKeys = ( const sndBakeKeys_t* )( data + bakeKeysSection->offset );
		if( !SndBakeKeysValid( *bakeKeys ) )
		{
			return BAK_BAKE_KEYS;
		}
		const sndSection_t* strings = step1[BAK_STRINGS - BAK_AREAS];
		for( uint64 at = ( uint64 )strings->offset + strings->size; at < ( uint64 )bakeKeysSection->offset; at++ )
		{
			if( data[( size_t )at] != 0 )
			{
				return BAK_BAKE_KEYS;
			}
		}
		for( uint64 at = ( uint64 )bakeKeysSection->offset + bakeKeysSection->size; at < ( uint64 )step1Bytes; at++ )
		{
			if( data[( size_t )at] != 0 )
			{
				return BAK_BAKE_KEYS;
			}
		}
	}
	//puncho end
	//puncho - PB1: step 1 ends with BAK_ROOMS in the four-section layout (present here exactly when it is)
	//puncho - PB3: with BAK_ROOM_OPENINGS in the five-section layout
	//puncho - TE2: with BAK_PROBE_ECHOES when the bake wrote it (present here only with the five)
	//puncho - TE7f: with BAK_STATICS when the bake wrote it (the same)
	//puncho - NPA: with the stage A sections when the bake wrote them (present here only with the five)
	const sndSection_t* last = zoneFoaSection != NULL ? zoneFoaSection :
							   ( bakeKeysSection != NULL ? bakeKeysSection : ( openingsAllSection != NULL ? openingsAllSection :
							   ( staticsSection != NULL ? staticsSection : ( echoesSection != NULL ? echoesSection :
							   ( openingsSection != NULL ? openingsSection : step1[BAK_STRINGS - BAK_AREAS] ) ) ) ) );
	if( ( ( ( uint64 )last->offset + last->size + 15 ) & ~( uint64 )15 ) != ( uint64 )step1Bytes )
	{
		return last->id;
	}
#endif

	out.areas = areas;
	out.numAreas = numAreas;
	out.cells = cells;
	out.numCells = numCells;
	out.probes = probes;
	out.numProbes = numProbes;
	out.zones = zones;
	out.numZones = numZones;
	out.numGroups = numGroups;	//puncho - PB2a
	out.doors = doors;
	out.numDoors = numDoors;
	out.doorStrings = doorStrings;
	out.doorStringBytes = doorStringBytes;
	out.devcheck = devcheck;
	//puncho - PB1: the off engine's block ends with BAK_STRINGS: it never reads the room sections
#if defined( USE_SOUND_MIXER ) || defined( DMAP )
	out.probeRooms = probeRooms;
	out.numProbeRooms = numProbeRooms;
	out.rooms = rooms;
	out.numRooms = numRooms;
	out.openings = openings;	//puncho - PB3
	out.numOpenings = numOpenings;
	//puncho - TE2: the echo records, after the head (SndBakeEchoesValid proved the counts and the size)
	//puncho - TE7a1: either version's: version 2's after its 40 B head, its probe records SND_SIZE_ECHO_PROBE2( numBins ) each
	// (SndBakeEchoes2Valid proved them); the first eight head fields are version 1's in both. Version 1's pointers as before
	//puncho - TE7e: version 2's alone
	const int echoProbeBytes = ( echoHead != NULL ) ? SND_SIZE_ECHO_PROBE2( echoHead->numBins ) : 0;
	out.echoPlanes = ( echoHead != NULL ) ? ( const sndBakeEchoPlane_t* )( ( const byte* )echoHead + SND_SIZE_ECHO_HEAD2 ) : NULL;
	out.numEchoPlanes = ( echoHead != NULL ) ? echoHead->numPlanes : 0;
	out.echoProbeRecords = ( echoHead != NULL ) ? ( const byte* )( out.echoPlanes + echoHead->numPlanes ) : NULL;
	out.numEchoProbes = ( echoHead != NULL ) ? echoHead->numProbes : 0;
	out.echoTaps = ( echoHead != NULL ) ? ( const sndBakeEchoTap_t* )( out.echoProbeRecords + ( size_t )echoProbeBytes * echoHead->numProbes ) : NULL;
	out.numEchoTaps = ( echoHead != NULL ) ? echoHead->numTaps : 0;
	out.echoSkippedVersion = echoSkippedVersion;	//puncho - TE2r1: AXTE2C-2
	out.echoVersion = echoVersion;
	out.echoProbeBytes = echoProbeBytes;
	out.echoNumBins = ( echoHead != NULL ) ? echoHead->numBins : 0;
	out.echoMaxDelay = ( echoHead != NULL ) ? echoHead->maxDelay : 0;
	out.statics = statics;		//puncho - TE7f
	out.openingsAll = openingsAll;	//puncho - NPA
	out.numOpeningsAll = numOpeningsAll;
	out.bakeKeys = bakeKeys;
	out.zoneFoa = zoneFoa;
	out.zoneFoaBins = zoneFoaBins;
#else
	out.probeRooms = NULL;
	out.numProbeRooms = 0;
	out.rooms = NULL;
	out.numRooms = 0;
	out.openings = NULL;		//puncho - PB3
	out.numOpenings = 0;
	out.echoPlanes = NULL;		//puncho - TE2
	out.numEchoPlanes = 0;
	out.numEchoProbes = 0;
	out.echoTaps = NULL;
	out.numEchoTaps = 0;
	out.echoSkippedVersion = 0;		//puncho - TE2r1: AXTE2C-2
	out.echoVersion = 0;			//puncho - TE7a1
	out.echoProbeRecords = NULL;
	out.echoProbeBytes = 0;
	out.echoNumBins = 0;
	out.echoMaxDelay = 0;
	memset( &out.statics, 0, sizeof( out.statics ) );	//puncho - TE7f
	out.openingsAll = NULL;		//puncho - NPA
	out.numOpeningsAll = 0;
	out.bakeKeys = NULL;
	out.zoneFoa = NULL;
	out.zoneFoaBins = 0;
#endif
	return 0;
}
//puncho: R1b2a (R-R1-21, DR-454): the off engine's load block, the 16-aligned end of the BAK_STRINGS entry; 0 when there
// is no BAK_STRINGS or that end lies before the directory's end or past header.step1Bytes. directory holds numSections entries.
ID_INLINE uint32 SndBakeRecordExtent( const sndFileHeader_t& header, const sndSection_t* directory )
{
	for( uint32 i = 0; i < header.numSections; i++ )
	{
		if( directory[i].id == BAK_STRINGS )
		{
			const uint64 extent = ( ( uint64 )directory[i].offset + directory[i].size + 15 ) & ~( uint64 )15;
			const uint64 directoryEnd = SND_HEADER_SIZE + ( uint64 )SND_SECTION_SIZE * header.numSections;
			return ( extent >= directoryEnd && extent <= header.step1Bytes ) ? ( uint32 )extent : 0;
		}
	}
	return 0;
}
#ifdef USE_SOUND_MIXER
//puncho: R1b1 (R-R1-11, DR-446): the loader's one SndBakeStep1 scan; the stored map is published only on success.
inline unsigned int SndIR_ValidateStoredMap( const unsigned char* block, int step1Bytes, int fileBytes, sndBakeStep1_t& parsed, sndIRStoredMap_t& out )
{
	out = sndIRStoredMap_t();
	sndBakeStep1_t step1;
	const uint32 bad = SndBakeStep1( block, step1Bytes, fileBytes, step1 );
	if( bad != 0 )
	{
		return bad;
	}
	//puncho: R1b2a (R-R1-19): the map is valid exactly for a two-section file, which SndBakeStep1 has just proved whole
	const sndFileHeader_t* header = ( const sndFileHeader_t* )block;
	const sndSection_t* dir = ( const sndSection_t* )( block + SND_HEADER_SIZE );
	for( uint32 i = 0; i < header->numSections && out.section == NULL; i++ )
	{
		if( dir[i].id == BAK_ZONE_IR )
		{
			out.section = block + dir[i].offset;
			out.sectionBytes = dir[i].size;
			out.numZones = step1.numZones;
		}
	}
	parsed = step1;
	return 0;
}
#endif
//puncho end

// R-SB1b-23, defined in tools/compilers/dmap/acoustic_file.cpp (linked in the engine and rbdmap): the .sndbake
// inputHash, H64 over meshHash (8 bytes little-endian) then the 48 settings bytes
uint64 SndBakeInputHash( uint64 meshHash, const sndSettings_t& settings );

/*
===============================================================================

	The structure id (R-SB1b-29), fed the same way by dmap (AcousticStructureId) and the game
	(idRenderWorldLocal::GetMapCompileId):

		sndStructureHash_t s;
		SndStructureBegin( s, numAreas, numPortals );
		per portal:			SndStructurePortal( s, numPoints, area0, area1 );
		per node, preorder:	SndStructureNode( s, child0, child1 );
		uint64 id = SndStructureEnd( s );

	CRC32 over those int32 words, little-endian; the node count is not hashed. id = crc << 32 | the low 16 bits
	of numAreas << 16 | the low 16 bits of numPortals; 0 becomes 1.

===============================================================================
*/

struct sndStructureHash_t
{
	uint32		crc;
	int32		numAreas;
	int32		numPortals;
};

ID_INLINE void SndStructureBegin( sndStructureHash_t& state, int numAreas, int numPortals )
{
	const int32 words[2] = { numAreas, numPortals };
	state.numAreas = numAreas;
	state.numPortals = numPortals;
	CRC32_InitChecksum( state.crc );
	CRC32_UpdateChecksum( state.crc, words, ( int )sizeof( words ) );
}

ID_INLINE void SndStructurePortal( sndStructureHash_t& state, int numPoints, int area0, int area1 )
{
	const int32 words[3] = { numPoints, area0, area1 };
	CRC32_UpdateChecksum( state.crc, words, ( int )sizeof( words ) );
}

ID_INLINE void SndStructureNode( sndStructureHash_t& state, int child0, int child1 )
{
	const int32 words[2] = { child0, child1 };
	CRC32_UpdateChecksum( state.crc, words, ( int )sizeof( words ) );
}

ID_INLINE uint64 SndStructureEnd( sndStructureHash_t& state )
{
	CRC32_FinishChecksum( state.crc );
	const uint64 id = ( ( uint64 )state.crc << 32 ) | ( ( uint64 )( state.numAreas & 0xffff ) << 16 ) | ( uint64 )( state.numPortals & 0xffff );
	return ( id != 0 ) ? id : 1;
}

#endif /* !__SND_ACOUSTICFILE_H__ */
