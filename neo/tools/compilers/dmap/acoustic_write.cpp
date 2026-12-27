//puncho - SB1b (R-SB1b-19, R-SB1b-20, R-SB1b-23, R-SB1b-27): the end of dmap's Stage A. Validates the mesh SB1a
// hands over, places the probes (acoustic_probes.cpp), writes maps/<map>.sndmesh through the file builder, then
// keeps, restamps or removes an old maps/<map>.sndbake. Runs in dmap, dmap noAcousticBake, testmap and rbdmap alike,
// before any bake and before the manifest. Linked in the engine and in rbdmap: idLib, common, fileSystem and dmap only.
#include "precompiled.h"
#pragma hdrstop

#include "acoustic.h"
#include "CompilerPhase.h"

// acoustic_probes.cpp (SB1b-P): R-SB1b-7 to R-SB1b-15. Fills settings' probeSpacing, probeSpacingZ, probeClearance
// and the MSH_AREAS, MSH_CELLS and MSH_PROBES records; false: Stage A fails, a warning named the cause
bool AcousticProbes( const acousticMesh_t& mesh, sndMeshSettings_t& settings, idList<sndMeshArea_t>& areas, idList<int32>& cells, idList<sndMeshProbe_t>& probes );

static const int	ACOUSTIC_MESH_SECTIONS		= 12;

// R-SB1b-27: the step 1 sections of a .sndbake and BAK_DEVCHECK, first and in this order (R-SB1b-16)
static const int	ACOUSTIC_BAKE_STEP1			= 7;
static const uint32	acousticBakeIds[ACOUSTIC_BAKE_STEP1]	= { BAK_AREAS, BAK_CELLS, BAK_PROBES, BAK_ZONES, BAK_DOORS, BAK_STRINGS, BAK_DEVCHECK };
static const uint32	acousticBakeSizes[ACOUSTIC_BAKE_STEP1]	= { SND_SIZE_BAKE_AREA, SND_SIZE_CELL, SND_SIZE_BAKE_PROBE, SND_SIZE_REVERB, SND_SIZE_BAKE_DOOR, 0, 0 };
static const char*	acousticBakeNames[ACOUSTIC_BAKE_STEP1]	= { "BAK_AREAS", "BAK_CELLS", "BAK_PROBES", "BAK_ZONES", "BAK_DOORS", "BAK_STRINGS", "BAK_DEVCHECK" };
static const int	ACOUSTIC_BAKE_DOORS			= 4;	// index in the lists above
static const int	ACOUSTIC_BAKE_STRINGS		= 5;
static const int	ACOUSTIC_BAKE_DEVCHECK		= 6;

// the records of MSH_MATERIALS, MSH_DOORS, MSH_ENTITIES and their string table, built before the validation that
// checks the two CRCs over them, then written as they are
struct acousticMeshRecords_t
{
	idList<char>			strings;		// MSH_STRINGS
	idList<sndMaterial_t>	materials;
	idList<sndMeshDoor_t>	doors;
	idList<sndDevEntity_t>	entities;
};

/*
==================
AcousticWrite_MapName

<map> of the console lines: the map name as dmap is given it, without "maps/".
==================
*/
static const char* AcousticWrite_MapName()
{
	const char* base = dmapGlobals.mapFileBase;
	return ( idStr::Icmpn( base, "maps/", 5 ) == 0 ) ? base + 5 : base;
}

/*
==================
AcousticWrite_Fail

R-SB1b-19: a failure before the .sndmesh is written removes the .sndmesh and the .sndbake: a bake of a mesh that
could not be written cannot be judged.
==================
*/
static bool AcousticWrite_Fail()
{
	fileSystem->RemoveFile( va( "%s.sndmesh", dmapGlobals.mapFileBase ) );
	fileSystem->RemoveFile( va( "%s.sndbake", dmapGlobals.mapFileBase ) );
	return false;
}

// "" at offset 0, then each name in first reference order, zero-terminated; no merging (R-SB1b-16)
static uint32 AcousticWrite_AddString( idList<char>& strings, const char* name )
{
	const uint32 offset = ( uint32 )strings.Num();
	for( const char* c = name; *c != '\0'; c++ )
	{
		strings.Append( *c );
	}
	strings.Append( '\0' );
	return offset;
}

static void AcousticWrite_BuildRecords( const acousticMesh_t& mesh, acousticMeshRecords_t& records )
{
	// sized first, so the table never grows while it is filled (review F4R-5)
	int stringBytes = 1;
	for( int m = 0; m < mesh.materials.Num(); m++ )
	{
		stringBytes += mesh.materials[m].name.Length() + 1;
	}
	for( int d = 0; d < mesh.doors.Num(); d++ )
	{
		stringBytes += mesh.doors[d].name.Length() + 1;
	}
	for( int e = 0; e < mesh.entities.Num(); e++ )
	{
		stringBytes += mesh.entities[e].name.Length() + 1;
	}
	records.strings.Resize( stringBytes );
	records.strings.Append( '\0' );

	records.materials.SetNum( mesh.materials.Num() );
	for( int m = 0; m < mesh.materials.Num(); m++ )
	{
		const acousticNumbers_t& n = mesh.materials[m].n;
		sndMaterial_t& record = records.materials[m];
		record.nameOffset = AcousticWrite_AddString( records.strings, mesh.materials[m].name.c_str() );
		for( int band = 0; band < SND_NUM_BANDS; band++ )
		{
			record.absorption[band] = n.absorption[band];
			record.transmission[band] = n.transmission[band];
		}
		record.scattering = n.scattering;
	}

	records.doors.SetNum( mesh.doors.Num() );
	for( int d = 0; d < mesh.doors.Num(); d++ )
	{
		const acousticDoor_t& door = mesh.doors[d];
		sndMeshDoor_t& record = records.doors[d];
		record.nameOffset = AcousticWrite_AddString( records.strings, door.name.c_str() );
		record.portal = door.portal;
		record.area0 = door.area0;
		record.area1 = door.area1;
		record.firstPlugTri = door.firstPlugTri;
		record.plugTriCount = door.numPlugTris;
		record.material = door.material;
	}

	records.entities.SetNum( mesh.entities.Num() );
	for( int e = 0; e < mesh.entities.Num(); e++ )
	{
		sndDevEntity_t& record = records.entities[e];
		record.nameOffset = AcousticWrite_AddString( records.strings, mesh.entities[e].name.c_str() );
		record.kind = mesh.entities[e].kind;
		record.crc = mesh.entities[e].crc;
	}
}

/*
==================
AcousticWrite_Validate

R-SB1b-19 step 1 (R-SB1a-31): the hand-over. A breach is named by its first bad record.
==================
*/
static bool AcousticWrite_Validate( const acousticMesh_t& mesh, const acousticMeshRecords_t& records )
{
	const int numTris = mesh.tris.Num();
	if( mesh.worldTree == NULL || mesh.worldTree->headnode == NULL )
	{
		common->Warning( "acoustics: the mesh has no world tree" );
		return false;
	}
	if( mesh.entities.Num() != mesh.mapFile->GetNumEntities() )
	{
		common->Warning( "acoustics: %i entity records for %i map entities", mesh.entities.Num(), mesh.mapFile->GetNumEntities() );
		return false;
	}
	for( int e = 0; e < mesh.entities.Num(); e++ )
	{
		if( mesh.entities[e].entity != e )
		{
			common->Warning( "acoustics: entity record %i names entity %i", e, mesh.entities[e].entity );
			return false;
		}
	}
	if( mesh.materials.Num() > 65535 )
	{
		common->Warning( "acoustics: %i materials, more than 65,535", mesh.materials.Num() );
		return false;
	}
	if( mesh.numWorldTris < 0 || mesh.numWorldTris > numTris )
	{
		common->Warning( "acoustics: numWorldTris %i outside [0, %i]", mesh.numWorldTris, numTris );
		return false;
	}
	for( int t = 0; t < numTris; t++ )
	{
		const acousticTri_t& tri = mesh.tris[t];
		for( int k = 0; k < 3; k++ )
		{
			if( tri.v[k] < 0 || tri.v[k] >= mesh.verts.Num() )
			{
				common->Warning( "acoustics: triangle %i: vertex index %i out of range (%i vertices)", t, tri.v[k], mesh.verts.Num() );
				return false;
			}
		}
		if( tri.material >= mesh.materials.Num() )
		{
			common->Warning( "acoustics: triangle %i: material %i out of range (%i materials)", t, tri.material, mesh.materials.Num() );
			return false;
		}
		if( ( ( tri.flags & SND_TRI_PLUG ) != 0 ) != ( t >= mesh.numWorldTris ) )
		{
			common->Warning( "acoustics: triangle %i: the plugs are not exactly [%i, %i)", t, mesh.numWorldTris, numTris );
			return false;
		}
	}
	for( int b = 0; b < mesh.brushes.Num(); b++ )
	{
		const acousticBrush_t& brush = mesh.brushes[b];
		if( brush.entity < 0 || brush.entity >= mesh.entities.Num() || brush.firstPlane < 0 || brush.numPlanes < 0 ||
				brush.firstPlane + brush.numPlanes > mesh.brushPlanes.Num() )
		{
			common->Warning( "acoustics: brush record %i: entity %i, planes [%i, +%i) outside the lists", b, brush.entity, brush.firstPlane, brush.numPlanes );
			return false;
		}
	}
	if( mesh.portals.Num() != interAreaPortals.Num() )
	{
		common->Warning( "acoustics: %i portal records for %i interAreaPortals", mesh.portals.Num(), interAreaPortals.Num() );
		return false;
	}
	for( int p = 0; p < mesh.portals.Num(); p++ )
	{
		const acousticPortal_t& portal = mesh.portals[p];
		if( portal.area0 < 0 || portal.area0 >= mesh.numAreas || portal.area1 < 0 || portal.area1 >= mesh.numAreas )
		{
			common->Warning( "acoustics: portal %i: areas %i %i out of range (%i areas)", p, portal.area0, portal.area1, mesh.numAreas );
			return false;
		}
		if( portal.door < -1 || portal.door >= mesh.doors.Num() )
		{
			common->Warning( "acoustics: portal %i: door %i out of range", p, portal.door );
			return false;
		}
	}

	// every plug is inside a door's range, and every plug is covered by one
	idList<bool> covered;
	covered.SetNum( numTris - mesh.numWorldTris );
	for( int i = 0; i < covered.Num(); i++ )
	{
		covered[i] = false;
	}
	for( int d = 0; d < mesh.doors.Num(); d++ )
	{
		const acousticDoor_t& door = mesh.doors[d];
		if( door.portal < 0 || door.portal >= mesh.portals.Num() )
		{
			common->Warning( "acoustics: door %i: portal %i out of range", d, door.portal );
			return false;
		}
		if( door.area0 < 0 || door.area0 >= mesh.numAreas || door.area1 < 0 || door.area1 >= mesh.numAreas )
		{
			common->Warning( "acoustics: door %i: areas %i %i out of range (%i areas)", d, door.area0, door.area1, mesh.numAreas );
			return false;
		}
		if( door.material < -1 || door.material >= mesh.materials.Num() )
		{
			common->Warning( "acoustics: door %i: material %i out of range", d, door.material );
			return false;
		}
		if( door.numPlugTris < 0 || ( door.numPlugTris > 0 && ( door.firstPlugTri < mesh.numWorldTris || door.firstPlugTri + door.numPlugTris > numTris ) ) )
		{
			common->Warning( "acoustics: door %i: plug range [%i, +%i) outside the plugs [%i, %i)", d, door.firstPlugTri, door.numPlugTris, mesh.numWorldTris, numTris );
			return false;
		}
		for( int d2 = 0; d2 < d; d2++ )
		{
			const acousticDoor_t& other = mesh.doors[d2];
			if( other.portal == door.portal && ( other.firstPlugTri != door.firstPlugTri || other.numPlugTris != door.numPlugTris ) )
			{
				common->Warning( "acoustics: doors %i and %i on portal %i do not share a range", d2, d, door.portal );
				return false;
			}
		}
		for( int t = 0; t < door.numPlugTris; t++ )
		{
			covered[door.firstPlugTri - mesh.numWorldTris + t] = true;
		}
	}
	for( int i = 0; i < covered.Num(); i++ )
	{
		if( !covered[i] )
		{
			common->Warning( "acoustics: plug triangle %i is in no door's range", mesh.numWorldTris + i );
			return false;
		}
	}

	const uint32 entityKeysCRC = SndEntityKeysCRC( records.entities.Ptr(), records.entities.Num() );
	if( entityKeysCRC != mesh.entityKeysCRC )
	{
		common->Warning( "acoustics: entityKeysCRC %08x, the records give %08x", ( unsigned int )mesh.entityKeysCRC, ( unsigned int )entityKeysCRC );
		return false;
	}
	const uint32 materialHash = SndMaterialHash( records.materials.Ptr(), records.materials.Num(), records.strings.Ptr() );
	if( materialHash != mesh.materialHash )
	{
		common->Warning( "acoustics: materialHash %08x, the records give %08x", ( unsigned int )mesh.materialHash, ( unsigned int )materialHash );
		return false;
	}
	return true;
}

/*
==================
AcousticWrite_Statics

TE7f (TE7F-DESIGN 1): MSH_STATICS' bytes from the mesh's places, map order: the head, the records, the names; out empty
for a map without one (no section: the file is the twelve sections it was before). Past SND_STATICS_MAX records the
rest are left out with a warning. Tested by SndStaticsValid, the game's and the bake's own test; false names a breach
==================
*/
static bool AcousticWrite_Statics( const acousticMesh_t& mesh, idList<byte>& out )
{
	out.Clear();
	const int numStatics = Min( mesh.staticPlaces.Num(), SND_STATICS_MAX );
	if( numStatics == 0 )
	{
		return true;
	}
	if( mesh.staticPlaces.Num() > numStatics )
	{
		common->Warning( "acoustics: %i statics, the first %i recorded for play", mesh.staticPlaces.Num(), numStatics );
	}
	int nameBytes = 1;
	for( int s = 0; s < numStatics; s++ )
	{
		nameBytes += mesh.staticPlaces[s].name.Length() + 1;
	}
	const int size = SND_SIZE_STATICS_HEAD + SND_SIZE_MESH_STATIC * numStatics + nameBytes;
	out.SetNum( size );
	memset( out.Ptr(), 0, ( size_t )size );
	sndStaticsHead_t& head = *( sndStaticsHead_t* )out.Ptr();
	head.version = SND_STATICS_VERSION;
	head.numStatics = ( uint32 )numStatics;
	head.nameBytes = ( uint32 )nameBytes;
	sndMeshStatic_t* records = ( sndMeshStatic_t* )( out.Ptr() + SND_SIZE_STATICS_HEAD );
	char* names = ( char* )( records + numStatics );
	int at = 1;		// byte 0 is ""
	for( int s = 0; s < numStatics; s++ )
	{
		const acousticStaticPlace_t& place = mesh.staticPlaces[s];
		sndMeshStatic_t& record = records[s];
		record.nameOffset = ( uint32 )at;
		memcpy( names + at, place.name.c_str(), ( size_t )place.name.Length() + 1 );
		at += place.name.Length() + 1;
		for( int k = 0; k < 3; k++ )
		{
			record.origin[k] = place.origin[k];
			record.bounds[0][k] = place.bounds[0][k];
			record.bounds[1][k] = place.bounds[1][k];
			for( int j = 0; j < 3; j++ )
			{
				record.axis[k][j] = place.axis[k][j];
			}
		}
		record.kind = place.kind;
		record.flags = place.flags;
	}
	sndStaticsView_t view;
	if( !SndStaticsValid( out.Ptr(), ( uint32 )size, view ) )
	{
		common->Warning( "acoustics: MSH_STATICS fails its own test (SndStaticsValid)" );
		return false;
	}
	return true;
}

// count records of recordSize bytes, copied as they are; the builder zeroes the space and pads after it
static void AcousticWrite_AddRecords( sndFileBuilder_t& b, uint32 id, uint32 recordSize, const void* records, int count )
{
	void* out = SndFile_AddSection( b, id, recordSize, ( uint32 )count );
	if( count > 0 )
	{
		memcpy( out, records, ( size_t )recordSize * count );
	}
}

// a worldspawn integer as atoi reads it whole: an optional sign, then one or more digits and nothing else
static bool AcousticWrite_IsPlainInteger( const char* text )
{
	const char* c = text + ( ( text[0] == '-' || text[0] == '+' ) ? 1 : 0 );
	if( *c == '\0' )
	{
		return false;
	}
	for( ; *c != '\0'; c++ )
	{
		if( *c < '0' || *c > '9' )
		{
			return false;
		}
	}
	return true;
}

//puncho start - NPA: (NP-DESIGN r1 section 3)
static const char* const acousticBakeKeyNames[4] = { "acoustic_openingsAll", "acoustic_rows", "acoustic_fitLate", "acoustic_durationAuto" };

/*
==================
AcousticReadBakeKeys

The four stage A keys raw, as acoustic_rooms: 0 absent, 1 the key not 0, -1 the key's 0. True when one is set
==================
*/
bool AcousticReadBakeKeys( const idDict& worldspawn, sndMeshBakeKeys_t& raw )
{
	int32* const words[4] = { &raw.rawOpeningsAll, &raw.rawRows, &raw.rawFitLate, &raw.rawDurationAuto };
	memset( &raw, 0, sizeof( raw ) );
	bool set = false;
	for( int i = 0; i < 4; i++ )
	{
		const char* text = worldspawn.GetString( acousticBakeKeyNames[i] );
		if( text[0] != '\0' )
		{
			*words[i] = ( worldspawn.GetInt( acousticBakeKeyNames[i], 1 ) != 0 ) ? 1 : -1;
			set = true;
		}
	}
	return set;
}
//puncho end

// the name a console line gives a step 1 section id
static const char* AcousticWrite_SectionName( uint32 id )
{
	for( int k = 0; k < ACOUSTIC_BAKE_STEP1; k++ )
	{
		if( acousticBakeIds[k] == id )
		{
			return acousticBakeNames[k];
		}
	}
#if defined( USE_SOUND_MIXER ) || defined( DMAP )
	//puncho: R1b2a (EX2-5): SndBakeStep1 names the two sections in these builds
	if( id == BAK_ZONE_ENERGY || id == BAK_ZONE_IR )
	{
		return id == BAK_ZONE_ENERGY ? "BAK_ZONE_ENERGY" : "BAK_ZONE_IR";
	}
	//puncho - PB1: and the two room sections
	if( id == BAK_PROBE_ROOMS || id == BAK_ROOMS )
	{
		return id == BAK_PROBE_ROOMS ? "BAK_PROBE_ROOMS" : "BAK_ROOMS";
	}
	//puncho - PB3: and the openings
	if( id == BAK_ROOM_OPENINGS )
	{
		return "BAK_ROOM_OPENINGS";
	}
	//puncho - TE2: and the echoes
	if( id == BAK_PROBE_ECHOES )
	{
		return "BAK_PROBE_ECHOES";
	}
	//puncho - TE7f: and the statics
	if( id == BAK_STATICS )
	{
		return "BAK_STATICS";
	}
	if( id == BAK_ROOM_OPENINGS_ALL )
	{
		return "BAK_ROOM_OPENINGS_ALL";
	}
	if( id == BAK_BAKE_KEYS )
	{
		return "BAK_BAKE_KEYS";
	}
	if( id == BAK_ZONE_FOA )
	{
		return "BAK_ZONE_FOA";
	}
#endif
	return "section";
}

/*
==================
AcousticBakeUnreadable

R-SB1b-27 step 1, for Stage A and any other reader of an old .sndbake (the bake's skip, review I4-9): the field or
section that makes the file unreadable, named in the "removed (unreadable: ...)" line, or NULL when it is sound. The
header, the whole-file CRC, the directory, the six step 1 sections and BAK_DEVCHECK first and in order (anything after
them has a higher id), the string table's leading "", the dev head, step1Bytes; then the game loader's own test of
the step 1 sections (SndBakeStep1: sizes, indices, finite floats, the strings), so a file that passes here passes the
game's test of the step 1 sections (review F4-1). The loader's header tests (toolVersion, numBands, the settings'
ranges) are not run here.
In the mixer engine and rbdmap, NULL also means an unsupported revision with either layout: its sections are not
checked, and the caller's own revision test must reject it (Stage A's stale test, the freshness test's stamps).
==================
*/
const char* AcousticBakeUnreadable( const byte* data, int length )
{
	if( length < SND_HEADER_SIZE )
	{
		return "header";
	}
	const sndFileHeader_t* header = ( const sndFileHeader_t* )data;
	if( header->magic != SND_MAGIC_BAKE )
	{
		return "magic";
	}
	if( header->version != SND_FORMAT_VERSION )
	{
		return "version";
	}
	if( header->numSections > SND_MAX_SECTIONS )
	{
		return "numSections";
	}
	if( ( int64 )length != SND_HEADER_SIZE + ( int64 )header->payloadSize )
	{
		return "payloadSize";
	}

	// over the whole file with its own four bytes taken as 0 (DR-62)
	if( SndFile_PayloadCRC( data, length ) != header->payloadCRC )
	{
		return "payloadCRC";
	}

	const int numSections = ( int )header->numSections;
	const int64 directoryEnd = SND_HEADER_SIZE + ( int64 )numSections * SND_SECTION_SIZE;
	if( directoryEnd > length )
	{
		return "directory";
	}
	const sndSection_t* directory = ( const sndSection_t* )( data + SND_HEADER_SIZE );
	int64 previousEnd = directoryEnd;
	for( int i = 0; i < numSections; i++ )
	{
		const sndSection_t& section = directory[i];
		if( ( i > 0 && section.id <= directory[i - 1].id ) || ( section.offset % 16 ) != 0 || section.offset < previousEnd ||
				( int64 )section.offset + section.size > length )
		{
			return "directory";
		}
		previousEnd = ( int64 )section.offset + section.size;
	}

	// the step 1 sections and BAK_DEVCHECK in their places; their sizes are SndBakeStep1's test below
	//puncho: R1b2a (R-R1-19, R-R1-21): the layout is the directory's in every build: BAK_ZONE_ENERGY and BAK_ZONE_IR
	// between BAK_STRINGS and BAK_DEVCHECK, or neither; one alone is unreadable with the missing one's name. No build reads
	// their bytes here; their counts are tested here, as the off engine's SndBakeStep1 skips both sections
	const sndSection_t* energy = SndFile_FindSection( data, BAK_ZONE_ENERGY );
	const sndSection_t* ir = SndFile_FindSection( data, BAK_ZONE_IR );
	if( ( energy == NULL ) != ( ir == NULL ) )
	{
		return energy == NULL ? "BAK_ZONE_ENERGY" : "BAK_ZONE_IR";
	}
	if( ir != NULL && ( energy->count != 0 || ir->count != 0 ) )
	{
		return energy->count != 0 ? "BAK_ZONE_ENERGY" : "BAK_ZONE_IR";
	}
	//puncho - PB1: BAK_PROBE_ROOMS and BAK_ROOMS, records, both directly after BAK_ZONE_IR or neither; BAK_DEVCHECK then
	// follows BAK_ROOMS and step 1 ends with it. Their sizes are tested here (the off engine's SndBakeStep1 skips them);
	// which revision needs them is SndBakeStep1's test below
	const sndSection_t* probeRooms = SndFile_FindSection( data, BAK_PROBE_ROOMS );
	const sndSection_t* rooms = SndFile_FindSection( data, BAK_ROOMS );
	if( ( probeRooms == NULL ) != ( rooms == NULL ) )
	{
		return probeRooms == NULL ? "BAK_PROBE_ROOMS" : "BAK_ROOMS";
	}
	if( rooms != NULL )
	{
		if( ir == NULL || probeRooms != ir + 1 || ( uint64 )probeRooms->size != ( uint64 )probeRooms->count * SND_SIZE_PROBE_ROOM )
		{
			return "BAK_PROBE_ROOMS";
		}
		if( rooms != ir + 2 || ( uint64 )rooms->size != ( uint64 )rooms->count * SND_SIZE_BAKE_ROOM )
		{
			return "BAK_ROOMS";
		}
	}
	//puncho - PB3: BAK_ROOM_OPENINGS, records, directly after BAK_ROOMS when present (a revision-3 bake has none: its
	// revision makes it stale, not unreadable); step 1 then ends with it. Which revision needs it is SndBakeStep1's test
	const sndSection_t* openings = SndFile_FindSection( data, BAK_ROOM_OPENINGS );
	if( openings != NULL && ( rooms == NULL || openings != rooms + 1 || ( uint64 )openings->size != ( uint64 )openings->count * SND_SIZE_BAKE_OPENING ) )
	{
		return "BAK_ROOM_OPENINGS";
	}
	//puncho - TE2 (TE-DESIGN D9): BAK_PROBE_ECHOES, bytes, directly after BAK_ROOM_OPENINGS when present (optional: a bake
	// without it, build 152's or one with acoustic_echoes 0, is readable); step 1 then ends with it. Its bytes are
	// SndBakeStep1's test below (the off engine's skips it)
	const sndSection_t* echoes = SndFile_FindSection( data, BAK_PROBE_ECHOES );
	if( echoes != NULL && ( openings == NULL || echoes != openings + 1 || echoes->count != 0 ) )
	{
		return "BAK_PROBE_ECHOES";
	}
	//puncho - TE7f (TE7F-DESIGN 1): BAK_STATICS, bytes, directly after BAK_PROBE_ECHOES (or BAK_ROOM_OPENINGS without it) when
	// present (optional: a bake of a map without statics, or of an older build, is readable); step 1 then ends with it. Its
	// bytes are SndBakeStep1's test below
	const sndSection_t* statics = SndFile_FindSection( data, BAK_STATICS );
	if( statics != NULL && ( openings == NULL || statics != ( ( echoes != NULL ) ? echoes : openings ) + 1 || statics->count != 0 ) )
	{
		return "BAK_STATICS";
	}
	const sndSection_t* tail = ( statics != NULL ) ? statics : ( ( echoes != NULL ) ? echoes : ( ( openings != NULL ) ? openings : ( ( rooms != NULL ) ? rooms : ir ) ) );	//puncho - TE2: echoes; TE7f: statics
	const sndSection_t* openingsAll = SndFile_FindSection( data, BAK_ROOM_OPENINGS_ALL );
	if( openingsAll != NULL && ( openings == NULL || openingsAll != tail + 1 || ( uint64 )openingsAll->size != ( uint64 )openingsAll->count * SND_SIZE_BAKE_OPENING ) )
	{
		return "BAK_ROOM_OPENINGS_ALL";
	}
	if( openingsAll != NULL )
	{
		tail = openingsAll;
	}
	const sndSection_t* bakeKeys = SndFile_FindSection( data, BAK_BAKE_KEYS );
	const sndSection_t* stringsSec = SndFile_FindSection( data, BAK_STRINGS );
	if( bakeKeys != NULL )
	{
		const sndSection_t* expectPrev = ( tail != NULL ) ? tail : stringsSec;
		if( expectPrev == NULL || bakeKeys != expectPrev + 1 || bakeKeys->count != 1 || bakeKeys->size != SND_SIZE_BAKE_KEYS )
		{
			return "BAK_BAKE_KEYS";
		}
		tail = bakeKeys;
	}
	const sndSection_t* zoneFoa = SndFile_FindSection( data, BAK_ZONE_FOA );
	if( zoneFoa != NULL && ( openings == NULL || zoneFoa != tail + 1 || zoneFoa->count != 0 ) )
	{
		return "BAK_ZONE_FOA";
	}
	if( zoneFoa != NULL )
	{
		tail = zoneFoa;
	}
#if defined( USE_SOUND_MIXER ) || defined( DMAP )
	const bool supported = SndBakeRevisionSupported( header->bakerRevision );
#endif
	const int required = ( ir != NULL || bakeKeys != NULL ) ? ACOUSTIC_BAKE_DEVCHECK : ACOUSTIC_BAKE_STEP1;
	for( int k = 0; k < required; k++ )
	{
		if( k >= numSections || directory[k].id != acousticBakeIds[k] )
		{
			return acousticBakeNames[k];
		}
	}
	// the string table starts with ""; the dev section holds at least its head and, in the two-section layout, follows
	// BAK_ZONE_IR directly (the mixer's nine-id order)
	//puncho - PB1: or BAK_ROOMS, in the mixer's eleven-id order (tail above)
#if defined( USE_SOUND_MIXER ) || defined( DMAP )
	const sndSection_t& strings = *SndFile_FindSection( data, BAK_STRINGS );
#else
	const sndSection_t& strings = directory[ACOUSTIC_BAKE_STRINGS];
#endif
	if( strings.size < 1 || data[strings.offset] != 0 )
	{
		return acousticBakeNames[ACOUSTIC_BAKE_STRINGS];
	}
	const sndSection_t* devcheck = SndFile_FindSection( data, BAK_DEVCHECK );
	if( devcheck == NULL || devcheck->size < SND_SIZE_DEV_HEAD )
	{
		return acousticBakeNames[ACOUSTIC_BAKE_DEVCHECK];
	}
	if( ( ir != NULL || bakeKeys != NULL ) && devcheck != tail + 1 )	//puncho - PB1: after BAK_ROOMS when the rooms are there; PB3: after the openings; TE2: or the echoes
	{
		return acousticBakeNames[ACOUSTIC_BAKE_DEVCHECK];
	}
	const sndSection_t* last = tail != NULL ? tail : &strings;	//puncho - PB1
	if( header->step1Bytes != ( ( ( uint64 )last->offset + last->size + 15 ) & ~( uint64 )15 ) || header->step1Bytes > ( uint32 )length )
	{
		return "step1Bytes";
	}

	// the game loader's test; its conditions (magic, version, numSections, the directory inside step1Bytes,
	// step1Bytes inside the file) hold here
#if defined( USE_SOUND_MIXER ) || defined( DMAP )
	//puncho: RA2-4. An unsupported revision with the legacy layout is readable here; Stage A's stale test and the
	// freshness test's stamps remove or rebake it (R-R1-6), as before R1a2. Its content is not read past this point.
	if( !supported )
	{
		return NULL;
	}
#endif
	sndBakeStep1_t step1;
	const uint32 unsound = SndBakeStep1( data, ( int )header->step1Bytes, length, step1 );
	if( unsound != 0 )
	{
		return AcousticWrite_SectionName( unsound );
	}
	return NULL;
}

// BAK_DEVCHECK from the new .sndmesh's records, by the one builder SB2 uses too: the keep test compares it with the
// old section, the restamp writes it
static void AcousticWrite_DevCheck( const acousticMesh_t& mesh, const acousticMeshRecords_t& records, idList<byte>& dev )
{
	dev.SetNum( SndFile_DevCheckSize( records.entities.Num(), records.materials.Num(), records.strings.Num() ) );
	SndFile_BuildDevCheck( dev.Ptr(), records.entities.Ptr(), records.entities.Num(), records.materials.Ptr(), records.materials.Num(),
						   records.strings.Ptr(), records.strings.Num(), mesh.scriptCRC );
}

/*
==================
AcousticWrite_Gone

True when relativePath exists in neither write folder (fs_basepath, fs_savepath: a stat, no open, so a file another
process holds open for writing still counts as there) and opens nowhere else on the search path, packs and layers
included, the place the game loads it from (reviews F4-2, F4R-1). The open does not copy the file (fs_copyfiles).
==================
*/
static bool AcousticWrite_Gone( const char* relativePath )
{
	// an empty fs_savepath (rbdmap's default) would make IsFolder stat a path at the root of the current drive
	const bool hasSavePath = ( cvarSystem->GetCVarString( "fs_savepath" )[0] != '\0' );
	if( fileSystem->IsFolder( relativePath, "fs_basepath" ) != FOLDER_ERROR || ( hasSavePath && fileSystem->IsFolder( relativePath, "fs_savepath" ) != FOLDER_ERROR ) )
	{
		return false;	// FOLDER_ERROR is the stat's "no such path"; anything else exists
	}
	idFile* file = fileSystem->OpenFileRead( relativePath, false );
	if( file == NULL )
	{
		return true;
	}
	fileSystem->CloseFile( file );
	return false;
}

/*
==================
AcousticWrite_Remove

RemoveFile, then the test that the path is gone (RemoveFile reports nothing). False, with a warning naming the
file, when it still opens: the stage fails, as for a failed restamp.
==================
*/
static bool AcousticWrite_Remove( const char* relativePath, bool allowPackedShadow = false )
{
	fileSystem->RemoveFile( relativePath );
	if( AcousticWrite_Gone( relativePath ) )
	{
		return true;
	}
	if( allowPackedShadow )
	{
		const bool hasSavePath = ( cvarSystem->GetCVarString( "fs_savepath" )[0] != '\0' );
		const bool looseGone =
			fileSystem->IsFolder( relativePath, "fs_basepath" ) == FOLDER_ERROR &&
			( !hasSavePath || fileSystem->IsFolder( relativePath, "fs_savepath" ) == FOLDER_ERROR );
		if( looseGone && fileSystem->UsingSmfFiles() && cvarSystem->GetCVarInteger( "fs_resourceLoadPriority" ) == 0 )
		{
			common->Printf( "acoustics: %s in mounted .smf pack is stale (will be shadowed/replaced on bake)\n", relativePath );
			return true;
		}
	}
	common->Warning( "acoustics: %s could not be removed (read-only, locked or open, or in a pack or a layer above the write folders fs_basepath and fs_savepath)", relativePath );
	return false;
}

enum acousticRestamp_t
{
	ACOUSTIC_RESTAMP_WRITTEN,		// written, and the path opens as the file written
	ACOUSTIC_RESTAMP_FAILED,		// over the size limit, or the builder printed Error writing <path>; the old file is as it was
	ACOUSTIC_RESTAMP_SHADOWED		// written, but the path opens as another file
};

/*
==================
AcousticWrite_Restamp

R-SB1b-27 step 3: a new .sndbake through the builder. The old header with the four stamps of the new .sndmesh; the
areas, cells, probes and zones byte for byte; the doors with their name offsets rewritten into BAK_STRINGS, rebuilt
from the new door names in door order; BAK_DEVCHECK as dev (built from the new .sndmesh); every other section after
BAK_STRINGS, BAK_ZONE_ENERGY and BAK_ZONE_IR included, copied unchanged (SEAMS D-26). inputHash, settings,
toolVersion, numBands and bakerRevision stay. After the rename
the path is read back and must be the bytes written (review F4-2).
==================
*/
//puncho: R1a2. The builder can move on every Add: retain only source offsets.
//puncho: R1b2a (R-R1-21, R-R1-23): in every build; the off engine restamps by id through it
//puncho - TE2 (TE-DESIGN D9): BAK_PROBE_ECHOES is one of the sections copied here, byte for byte with its count (0), before
// BAK_DEVCHECK's SndFile_EndStep1, so a restamp keeps it inside step 1; its bytes hold no file offset, so the move of every
// section after a rebuilt BAK_STRINGS leaves them valid. The restamp's SndBakeStep1 below tests it again
//puncho - TE7f r1 (AXTE7F-O-2): BAK_STATICS is written as this mesh's MSH_STATICS (statics, staticsBytes) where both have one, so a
// static renamed with no change of geometry is restamped under its new name; where only one has it the copy stands and the bake's
// skip rebakes (the restamp keeps the section count)
static void AcousticWrite_CopyTail( sndFileBuilder_t& b, const byte* data, const byte* dev, uint32 devBytes, const byte* statics, uint32 staticsBytes )
{
	const sndFileHeader_t* old = ( const sndFileHeader_t* )data;
	const sndSection_t* directory = ( const sndSection_t* )( data + SND_HEADER_SIZE );
	for( uint32 k = 0; k < old->numSections; k++ )
	{
		const sndSection_t& section = directory[k];
		if( section.id <= BAK_STRINGS )
		{
			continue;
		}
		if( section.id == BAK_DEVCHECK )
		{
			SndFile_EndStep1( b );
			memcpy( SndFile_AddBlob( b, section.id, devBytes ), dev, devBytes );
		}
		else if( section.id == BAK_STATICS && staticsBytes > 0 )
		{
			memcpy( SndFile_AddBlob( b, section.id, staticsBytes ), statics, staticsBytes );	//puncho - TE7f r1
		}
		else
		{
			memcpy( SndFile_AddBlob( b, section.id, section.size ), data + section.offset, section.size );
			( ( sndSection_t* )( b.data + SND_HEADER_SIZE ) )[b.nextSection - 1].count = section.count;
		}
	}
}

static acousticRestamp_t AcousticWrite_Restamp( const acousticMesh_t& mesh, const sndFileHeader_t& meshHeader, const idList<byte>& dev,
		const byte* data, const char* bakePath )
{
	const sndFileHeader_t* old = ( const sndFileHeader_t* )data;
	const sndSection_t* directory = ( const sndSection_t* )( data + SND_HEADER_SIZE );
	const int numSections = ( int )old->numSections;

	// BAK_STRINGS: "" then each door name zero-terminated, in door order, no merging; sized first (review F4-8)
	int stringBytes = 1;
	for( int d = 0; d < mesh.doors.Num(); d++ )
	{
		stringBytes += mesh.doors[d].name.Length() + 1;
	}
	idList<char> strings;
	idList<uint32> nameOffsets;
	strings.Resize( stringBytes );
	strings.Append( '\0' );
	nameOffsets.SetNum( mesh.doors.Num() );
	for( int d = 0; d < mesh.doors.Num(); d++ )
	{
		nameOffsets[d] = AcousticWrite_AddString( strings, mesh.doors[d].name.c_str() );
	}

	idList<byte> statics;	//puncho - TE7f r1 (AXTE7F-O-2): this mesh's MSH_STATICS bytes (none: the old section is copied)
	if( !AcousticWrite_Statics( mesh, statics ) )
	{
		statics.Clear();
	}
	// the file's size before the builder starts: past its limit the builder raises an Error (review F4R-5)
	int64 fileSize = SND_HEADER_SIZE + ( int64 )numSections * SND_SECTION_SIZE;
	for( int k = 0; k < numSections; k++ )
	{
		//puncho: R1b2a (R-R1-21): by id in every build
		const int64 size = directory[k].id == BAK_STRINGS ? strings.Num() : ( directory[k].id == BAK_DEVCHECK ? dev.Num() :
						   ( ( directory[k].id == BAK_STATICS && statics.Num() > 0 ) ? statics.Num() : ( int64 )directory[k].size ) );	//puncho - TE7f r1
		fileSize += ( size + 15 ) & ~( int64 )15;
	}
	if( fileSize > SND_FILE_MAX_SIZE )
	{
		common->Warning( "acoustics: the restamped %s would be %lld bytes, over the format's limit of %lld", bakePath, fileSize, SND_FILE_MAX_SIZE );
		return ACOUSTIC_RESTAMP_FAILED;
	}

	sndFileBuilder_t b;
	SndFile_Begin( b, SND_MAGIC_BAKE, numSections );
	// the old header; the builder rewrites its own fields at Finish, SndFile_EndStep1 sets step1Bytes
	memcpy( b.header, old, SND_HEADER_SIZE );

	for( int k = 0; k < ACOUSTIC_BAKE_STRINGS; k++ )
	{
		const sndSection_t& section = directory[k];
		byte* out = ( byte* )SndFile_AddSection( b, section.id, acousticBakeSizes[k], section.count );
		memcpy( out, data + section.offset, section.size );
		if( k == ACOUSTIC_BAKE_DOORS )
		{
			// the count equals mesh.doors.Num(): step 2 removed the file otherwise
			sndBakeDoor_t* doors = ( sndBakeDoor_t* )out;
			for( int d = 0; d < mesh.doors.Num(); d++ )
			{
				doors[d].nameOffset = nameOffsets[d];
			}
		}
	}
	memcpy( SndFile_AddBlob( b, BAK_STRINGS, ( uint32 )strings.Num() ), strings.Ptr(), strings.Num() );
	//puncho: R1b2a (R-R1-21): one tail for every build, by id; a record-only restamp is byte-equal to the old off tail's
	AcousticWrite_CopyTail( b, data, dev.Ptr(), ( uint32 )dev.Num(), statics.Ptr(), ( uint32 )statics.Num() );	//puncho - TE7f r1

	b.header->compileId = meshHeader.compileId;
	b.header->mapGeometryCRC = meshHeader.mapGeometryCRC;
	b.header->entityKeysCRC = meshHeader.entityKeysCRC;
	b.header->materialHash = meshHeader.materialHash;

#if defined( USE_SOUND_MIXER ) || defined( DMAP )
	//puncho: validate the rebuilt step 1 before the atomic writer can replace the old file.
	sndBakeStep1_t parsed;
	if( SndBakeStep1( b.data, ( int )b.header->step1Bytes, b.size, parsed ) != 0 )
	{
		SndFile_Free( b );
		return ACOUSTIC_RESTAMP_FAILED;
	}
#endif
	acousticRestamp_t result = ACOUSTIC_RESTAMP_FAILED;
	if( SndFile_Finish( b, bakePath ) )
	{
		// the path must now open as these bytes, not as a copy under fs_savepath, in a pack or in a layer above
		void* readBack = NULL;
		const int length = fileSystem->ReadFile( bakePath, &readBack );
		const bool same = ( readBack != NULL && length == b.size && memcmp( readBack, b.data, b.size ) == 0 );
		if( readBack != NULL )
		{
			fileSystem->FreeFile( readBack );
		}
		result = same ? ACOUSTIC_RESTAMP_WRITTEN : ACOUSTIC_RESTAMP_SHADOWED;
	}
	SndFile_Free( b );
	return result;
}

/*
==================
AcousticWrite_OldBake

R-SB1b-27: after the .sndmesh is written, before any bake and before the manifest (SEAMS D-38). No .sndbake:
nothing. Else exactly one of: removed (unreadable), removed (stale), restamped, or kept (a line under
dmap_acousticVerbose only). Kept means the four header stamps are equal, every door's old name is its new one
(review F4R-2), and the old BAK_DEVCHECK is byte for byte the one a restamp would write now (review F4-1).
False fails the stage: a restamp that failed (the old file is removed), a file that still opens after its removal,
or a restamp that does not open as the file written (review F4-2). The caller then removes every acoustic output,
the .sndmesh of this compile included (ruled, F4-4).
==================
*/
//puncho - PB4 (D9): roomLimits, the limits this .sndmesh asks for (SndResolveRoomLimits): an old bake cut by others is stale
// by its inputHash (SndBakeInputHashRooms), so its rooms are not restamped as this map's
//puncho - NPA: and bakeKeys, the four stage A keys this .sndmesh asks for (SndBakeInputHashKeys): a bake made with others is stale
static bool AcousticWrite_OldBake( const acousticMesh_t& mesh, const sndFileHeader_t& meshHeader, const acousticMeshRecords_t& records,
								   int numCells, int numProbes, const sndRoomLimits_t& roomLimits, const sndBakeKeys_t& bakeKeys )
{
	idStr bakePath;
	bakePath.Format( "%s.sndbake", dmapGlobals.mapFileBase );
	const char* mapName = AcousticWrite_MapName();

	void* buffer = NULL;
	const int length = fileSystem->ReadFile( bakePath.c_str(), &buffer );
	if( length < 0 || buffer == NULL )
	{
		if( buffer != NULL )
		{
			fileSystem->FreeFile( buffer );
		}
		// no old bake, or one that exists and does not read (held open by another process, unreadable): removed all
		// the same, and it must be gone, by a stat of both write folders and an open of the search path (F4R-1)
		return AcousticWrite_Remove( bakePath.c_str(), true );
	}
	const byte* data = ( const byte* )buffer;

	// 1. unreadable
	const char* field = AcousticBakeUnreadable( data, length );
	if( field != NULL )
	{
		fileSystem->FreeFile( buffer );
		if( !AcousticWrite_Remove( bakePath.c_str(), true ) )
		{
			return false;
		}
		common->Printf( "acoustics: %s.sndbake removed (unreadable: %s)\n", mapName, field );
		return true;
	}

	// step 1 proved every section's place, so the directory is indexed
	const sndFileHeader_t* old = ( const sndFileHeader_t* )data;
	const sndSection_t* directory = ( const sndSection_t* )( data + SND_HEADER_SIZE );
#if defined( USE_SOUND_MIXER ) || defined( DMAP )
	const sndSection_t& oldDoors = *SndFile_FindSection( data, BAK_DOORS );
	const sndSection_t& oldStrings = *SndFile_FindSection( data, BAK_STRINGS );
#else
	const sndSection_t& oldDoors = directory[ACOUSTIC_BAKE_DOORS];
	const sndSection_t& oldStrings = directory[ACOUSTIC_BAKE_STRINGS];
#endif
	//puncho: R1b2a (R-R1-21): by id in every build; AcousticBakeUnreadable has already required and validated devcheck.
	const sndSection_t& oldDev = *SndFile_FindSection( data, BAK_DEVCHECK );

	// 2. needs a new bake: another baker, another input, or a layout that is not the new mesh's
	if( old->bakerRevision != SND_BAKER_REVISION_BAKE )	//puncho: R1b2a (R-R1-18): one revision, one line for every build
	{
		field = "bakerRevision";
	}
	else if( SndBakeInputHashKeys( SndBakeInputHashRooms( meshHeader.inputHash, old->settings, roomLimits ), bakeKeys ) != old->inputHash )	//puncho - PB4: with the room limits; NPA: and the keys
	{
		field = "inputHash";
	}
	else if( oldDoors.count != ( uint32 )mesh.doors.Num() )
	{
		field = acousticBakeNames[ACOUSTIC_BAKE_DOORS];
	}
	else if( directory[0].count != ( uint32 )mesh.numAreas )
	{
		field = acousticBakeNames[0];
	}
	else if( directory[1].count != ( uint32 )numCells )
	{
		field = acousticBakeNames[1];
	}
	else if( directory[2].count != ( uint32 )numProbes )
	{
		field = acousticBakeNames[2];
	}
	else
	{
		const sndBakeDoor_t* doors = ( const sndBakeDoor_t* )( data + oldDoors.offset );
		for( int d = 0; d < mesh.doors.Num(); d++ )
		{
			const sndMeshDoor_t& door = records.doors[d];
			if( doors[d].portal != door.portal || doors[d].area0 != door.area0 || doors[d].area1 != door.area1 )
			{
				field = acousticBakeNames[ACOUSTIC_BAKE_DOORS];
				break;
			}
		}
	}
	if( field != NULL )
	{
		fileSystem->FreeFile( buffer );
		if( !AcousticWrite_Remove( bakePath.c_str(), true ) )
		{
			return false;
		}
		common->Printf( "acoustics: %s.sndbake removed (stale: %s)\n", mapName, field );
		return true;
	}

	// 3. stamps differ: the four header stamps, the dev head's script CRC, the door names, then the rest of BAK_DEVCHECK

	// each door's old name: step 1 (SndBakeStep1) proved every nameOffset a terminated name inside BAK_STRINGS
	bool namesDiffer = false;
	{
		const sndBakeDoor_t* doors = ( const sndBakeDoor_t* )( data + oldDoors.offset );
		const char* oldNames = ( const char* )( data + oldStrings.offset );
		for( int d = 0; d < mesh.doors.Num() && !namesDiffer; d++ )
		{
			namesDiffer = ( idStr::Cmp( oldNames + doors[d].nameOffset, mesh.doors[d].name.c_str() ) != 0 );
		}
	}

	idList<byte> dev;
	AcousticWrite_DevCheck( mesh, records, dev );
	const byte* oldDevData = data + oldDev.offset;
	const int scriptOffset = ( int )offsetof( sndDevHead_t, scriptCRC );
	uint32 oldScriptCRC;
	memcpy( &oldScriptCRC, oldDevData + scriptOffset, sizeof( oldScriptCRC ) );
	const bool devDiffers = ( oldDev.size != ( uint32 )dev.Num() || memcmp( oldDevData, dev.Ptr(), scriptOffset ) != 0 ||
							  memcmp( oldDevData + scriptOffset + 4, dev.Ptr() + scriptOffset + 4, dev.Num() - scriptOffset - 4 ) != 0 );

	idStr fields;
	if( old->compileId != meshHeader.compileId )
	{
		fields += "compileId";
	}
	if( old->mapGeometryCRC != meshHeader.mapGeometryCRC )
	{
		fields += fields.IsEmpty() ? "mapGeometryCRC" : ", mapGeometryCRC";
	}
	if( old->entityKeysCRC != meshHeader.entityKeysCRC )
	{
		fields += fields.IsEmpty() ? "entityKeysCRC" : ", entityKeysCRC";
	}
	if( old->materialHash != meshHeader.materialHash )
	{
		fields += fields.IsEmpty() ? "materialHash" : ", materialHash";
	}
	if( oldScriptCRC != mesh.scriptCRC )
	{
		fields += fields.IsEmpty() ? "scriptCRC" : ", scriptCRC";
	}
	if( namesDiffer )
	{
		fields += fields.IsEmpty() ? "BAK_STRINGS" : ", BAK_STRINGS";
	}
	if( devDiffers )
	{
		fields += fields.IsEmpty() ? "BAK_DEVCHECK" : ", BAK_DEVCHECK";
	}

	// 4. all equal: keep, nothing written
	if( fields.IsEmpty() )
	{
		fileSystem->FreeFile( buffer );
		if( dmap_acousticVerbose.GetBool() )
		{
			common->Printf( "acoustics: %s.sndbake up to date\n", mapName );
		}
		return true;
	}

	const acousticRestamp_t restamped = AcousticWrite_Restamp( mesh, meshHeader, dev, data, bakePath.c_str() );
	fileSystem->FreeFile( buffer );
	if( restamped == ACOUSTIC_RESTAMP_FAILED )
	{
		// it would carry wrong stamps; a warning or the builder's Error writing <path> named the cause, the old file is left
		if( AcousticWrite_Remove( bakePath.c_str() ) )
		{
			common->Printf( "acoustics: %s.sndbake removed (restamp failed)\n", mapName );
		}
		return false;
	}
	if( restamped == ACOUSTIC_RESTAMP_SHADOWED )
	{
		common->Warning( "acoustics: %s was restamped in the write folder but opens as another file (a copy under fs_savepath, or one in a pack or a layer above the write folder)", bakePath.c_str() );
		return false;
	}
	common->Printf( "acoustics: %s.sndbake restamped (%s)\n", mapName, fields.c_str() );
	return true;
}

/*
==================
AcousticFinishStageA

R-SB1b-19, in this order: (1) validate the hand-over; (2) settings, the game's planes, bins, placement, self-check,
timed as acousticProbes; (3) the twelve sections in id order; (4) the header; (5) the .sndmesh, then the old bake
(R-SB1b-27); (3) to (5) timed as acousticWrite. A failure before the .sndmesh is written removes the .sndmesh and the
.sndbake. Called by acoustic_mesh.cpp's AcousticStageA, which writes the manifest after this returns true; on false it
removes every acoustic output, the .sndmesh this call wrote included (a failed old-bake step, ruled F4-4).
==================
*/
bool AcousticFinishStageA( const acousticMesh_t& mesh )
{
	// R-SB1b-30 (SEAMS D-35): with no areas the tree is never pruned or numbered, so the structure id has nothing to read
	if( mesh.numAreas <= 0 )
	{
		common->Printf( "acoustics: %s has no areas\n", AcousticWrite_MapName() );
		return AcousticWrite_Fail();
	}

	// (1) the records the two CRCs are checked over, then the hand-over
	acousticMeshRecords_t records;
	AcousticWrite_BuildRecords( mesh, records );
	if( !AcousticWrite_Validate( mesh, records ) )
	{
		return AcousticWrite_Fail();
	}

	// (2) the probes
	const int probesStart = Sys_Milliseconds();
	sndMeshSettings_t meshSettings;
	memset( &meshSettings, 0, sizeof( meshSettings ) );
	idList<sndMeshArea_t> areas;
	idList<int32> cells;
	idList<sndMeshProbe_t> probes;
	const bool placed = AcousticProbes( mesh, meshSettings, areas, cells, probes );
	AcousticPhaseEnd( DP_ACOUSTIC_PROBES, probesStart );
	if( !placed )
	{
		return AcousticWrite_Fail();
	}

	// (3) the twelve sections in id order
	const int writeStart = Sys_Milliseconds();

	// the raw worldspawn Stage B words, 0 absent; outside the input hash (S1A-21)
	const idDict& worldspawn = mesh.mapFile->GetEntity( 0 )->epairs;
	meshSettings.sealDoorways = mesh.settings.sealDoorways;
	meshSettings.staticTriBudget = mesh.settings.staticTriBudget;
	meshSettings.scriptCRC = mesh.scriptCRC;
	meshSettings.rawRays = worldspawn.GetInt( "acoustic_rays", 0 );
	meshSettings.rawBounces = worldspawn.GetInt( "acoustic_bounces", 0 );
	meshSettings.rawDuration = worldspawn.GetFloat( "acoustic_duration", 0.0f );
	const bool durationNotFinite = IEEE_FLT_IS_NAN( meshSettings.rawDuration ) || IEEE_FLT_IS_INF( meshSettings.rawDuration );
	if( durationNotFinite )
	{
		common->Warning( "acoustics: acoustic_duration '%s' is not a finite number, ignored", worldspawn.GetString( "acoustic_duration" ) );
		meshSettings.rawDuration = 0.0f;
	}
	//puncho - PB1: worldspawn acoustic_rooms (default 1; 0 one room a zone) for the bake (SndResolveRooms): 0 absent, so a
	// map without the key writes the bytes it wrote before; 1 the key non-zero; -1 the key's 0
	const char* roomsText = worldspawn.GetString( "acoustic_rooms" );
	const int roomsValue = worldspawn.GetInt( "acoustic_rooms", 1 );
	meshSettings.rawRooms = ( roomsText[0] == '\0' ) ? 0 : ( ( roomsValue != 0 ) ? 1 : -1 );
	//puncho start - PB4 (D9): the room limits' keys, raw, 0 absent (a float not finite is absent too, with a warning
	// below); MSH_SETTINGS carries them only when one is not 0, so a map without them writes the bytes it wrote before
	static const char* const roomLimitKeys[8] = { "acoustic_roomDecayRatio", "acoustic_roomLateDb", "acoustic_roomSizeRatio",
		"acoustic_roomMinProbes", "acoustic_roomMax", "acoustic_roomMapMax", "acoustic_roomFoldByRecord", "acoustic_openingReach" };
	sndMeshRoomLimits_t roomLimitsRaw;
	memset( &roomLimitsRaw, 0, sizeof( roomLimitsRaw ) );
	float* const roomFloats[3] = { &roomLimitsRaw.rawDecayRatio, &roomLimitsRaw.rawLateDb, &roomLimitsRaw.rawSizeRatio };
	int32* const roomInts[5] = { &roomLimitsRaw.rawMinProbes, &roomLimitsRaw.rawMax, &roomLimitsRaw.rawMapMax, &roomLimitsRaw.rawFoldByRecord,
								  &roomLimitsRaw.rawOpeningReach };
	bool roomNotFinite[3] = { false, false, false };
	for( int i = 0; i < 3; i++ )
	{
		*roomFloats[i] = worldspawn.GetFloat( roomLimitKeys[i], 0.0f );
		if( IEEE_FLT_IS_NAN( *roomFloats[i] ) || IEEE_FLT_IS_INF( *roomFloats[i] ) )
		{
			common->Warning( "acoustics: %s '%s' is not a finite number, ignored", roomLimitKeys[i], worldspawn.GetString( roomLimitKeys[i] ) );
			*roomFloats[i] = 0.0f;
			roomNotFinite[i] = true;
		}
	}
	for( int i = 0; i < 5; i++ )
	{
		*roomInts[i] = worldspawn.GetInt( roomLimitKeys[3 + i], 0 );
	}
	//puncho - PB4r1 (DR-700): the fold's default is on, so its key's 0 must reach the bake: as acoustic_rooms, 0 absent, 1
	// the key not 0, -1 the key's 0. foldRead keeps the value read, for the warning below
	const int32 foldRead = roomLimitsRaw.rawFoldByRecord;
	if( worldspawn.GetString( roomLimitKeys[6] )[0] != '\0' )
	{
		roomLimitsRaw.rawFoldByRecord = ( foldRead != 0 ) ? 1 : -1;
	}
	const bool roomLimitsSet = roomLimitsRaw.rawDecayRatio != 0.0f || roomLimitsRaw.rawLateDb != 0.0f || roomLimitsRaw.rawSizeRatio != 0.0f ||
							   roomLimitsRaw.rawMinProbes != 0 || roomLimitsRaw.rawMax != 0 || roomLimitsRaw.rawMapMax != 0 || roomLimitsRaw.rawFoldByRecord != 0 ||
							   roomLimitsRaw.rawOpeningReach != 0;
	//puncho - CR1 (DR-768): the limits are resolved below, after the echo-key record that holds acoustic_roomNeck
	//puncho end
	//puncho start - TE2 (TE-DESIGN D9): worldspawn acoustic_echoes (default 1; 0 writes no BAK_PROBE_ECHOES) for the bake
	// (SndResolveEchoes): as acoustic_rooms, 0 absent, 1 the key not 0, -1 the key's 0. MSH_SETTINGS carries it after the
	// room limits (zeros, the defaults, without a room key) only when the key is set, so a map without it writes the bytes
	// it wrote before; outside every input hash, as the other raw words
	sndMeshEchoKeys_t echoKeysRaw;
	memset( &echoKeysRaw, 0, sizeof( echoKeysRaw ) );
	const char* echoesText = worldspawn.GetString( "acoustic_echoes" );
	const int echoesValue = worldspawn.GetInt( "acoustic_echoes", 1 );
	echoKeysRaw.rawEchoes = ( echoesText[0] == '\0' ) ? 0 : ( ( echoesValue != 0 ) ? 1 : -1 );
	//puncho start - CR1 (DR-768, CR-DESIGN 3): worldspawn acoustic_roomNeck (default 0.25; 0 no neck test, the rooms as build
	// 178) in the same record's rawNeck: 0 absent, -1 the key's 0, else hundredths rounded and clamped to 5..60 (SndRoomLimit_Steps;
	// a value not finite is absent, with a warning below). The record is written when either key is set, so a map with neither
	// writes the bytes it wrote before
	const char* neckText = worldspawn.GetString( "acoustic_roomNeck" );
	const float neckValue = worldspawn.GetFloat( "acoustic_roomNeck", 0.0f );
	const bool neckNotFinite = IEEE_FLT_IS_NAN( neckValue ) || IEEE_FLT_IS_INF( neckValue );
	if( neckText[0] != '\0' && !neckNotFinite )
	{
		echoKeysRaw.rawNeck = ( neckValue == 0.0f ) ? -1 : SndRoomLimit_Steps( neckValue, SND_ROOM_NECK_DEFAULT, SND_ROOM_NECK_MIN, SND_ROOM_NECK_MAX );
	}
	const bool echoKeySet = ( echoKeysRaw.rawEchoes != 0 ) || ( echoKeysRaw.rawNeck != 0 );
	sndRoomLimits_t roomLimits;
	SndResolveRoomLimits( roomLimitsSet ? &roomLimitsRaw : NULL, roomLimits, &echoKeysRaw );
	//puncho end
	//puncho end
	//puncho start - NPA: (NP-DESIGN r1 section 3) the four stage A keys after the echo keys (zeros without them) only when one is
	// set, so a map with none writes the bytes it wrote before; their resolved values enter the bake's inputHash when one is off
	sndMeshBakeKeys_t bakeKeysRaw;
	const bool bakeKeySet = AcousticReadBakeKeys( worldspawn, bakeKeysRaw );
	sndBakeKeys_t bakeKeys;
	SndResolveBakeKeys( &bakeKeysRaw, bakeKeys );
	//puncho end
	//puncho start - TE7f (TE7F-DESIGN 1): MSH_STATICS after MSH_STRINGS, only where the map has a static play can place
	idList<byte> staticsBytes;
	if( !AcousticWrite_Statics( mesh, staticsBytes ) )
	{
		AcousticPhaseEnd( DP_ACOUSTIC_WRITE, writeStart );
		return AcousticWrite_Fail();
	}
	const int numMeshSections = ACOUSTIC_MESH_SECTIONS + ( staticsBytes.Num() > 0 ? 1 : 0 );
	if( mesh.staticPlaces.Num() > 0 || mesh.numStaticTriangles > 0 || mesh.numInlined > 0 )
	{
		int brushes = 0, scaled = 0;
		for( int s = 0; s < mesh.staticPlaces.Num(); s++ )
		{
			brushes += ( mesh.staticPlaces[s].kind == SND_STATIC_BRUSHES ) ? 1 : 0;
			scaled += ( mesh.staticPlaces[s].flags & SND_STATIC_SCALED ) != 0 ? 1 : 0;
		}
		common->Printf( "acoustics: %s statics for play: %i recorded (%i brushes, traced; %i collision, counted; %i scaled, skipped), "
						"%i static triangles and %i inlined not recorded\n", AcousticWrite_MapName(), mesh.staticPlaces.Num(), brushes,
						mesh.staticPlaces.Num() - brushes, scaled, mesh.numStaticTriangles, mesh.numInlined );
	}
	//puncho end

	// the file's size before the builder starts: past its limit the builder raises an Error, which would end rbdmap
	// with the new .proc beside the old acoustic files (review F4-3)
	{
		const int64 sizes[ACOUSTIC_MESH_SECTIONS] =
		{
			bakeKeySet ? SND_SIZE_MESH_SETTINGS_KEYS : ( echoKeySet ? SND_SIZE_MESH_SETTINGS_ECHOES : ( roomLimitsSet ? SND_SIZE_MESH_SETTINGS_ROOMS : SND_SIZE_MESH_SETTINGS ) ),	//puncho - PB4; TE2: 88 B with the echo key; NPA: 104 B with a stage A key
			( int64 )SND_SIZE_MATERIAL * records.materials.Num(),
			( int64 )SND_SIZE_MESH_VERT * mesh.verts.Num(),
			( int64 )SND_SIZE_MESH_TRI * mesh.tris.Num(),
			( int64 )SND_SIZE_MESH_TRIMAT * mesh.tris.Num(),
			( int64 )SND_SIZE_MESH_AREA * areas.Num(),
			( int64 )SND_SIZE_CELL * cells.Num(),
			( int64 )SND_SIZE_MESH_PROBE * probes.Num(),
			( int64 )SND_SIZE_PORTAL * mesh.portals.Num(),
			( int64 )SND_SIZE_MESH_DOOR * records.doors.Num(),
			( int64 )SND_SIZE_DEV_ENTITY * records.entities.Num(),
			( int64 )records.strings.Num()
		};
		int64 fileSize = SND_HEADER_SIZE + ( int64 )numMeshSections * SND_SECTION_SIZE;	//puncho - TE7f: with MSH_STATICS' entry
		for( int i = 0; i < ACOUSTIC_MESH_SECTIONS; i++ )
		{
			fileSize += ( sizes[i] + 15 ) & ~( int64 )15;
		}
		fileSize += ( ( int64 )staticsBytes.Num() + 15 ) & ~( int64 )15;	//puncho - TE7f
		if( fileSize > SND_FILE_MAX_SIZE )
		{
			common->Warning( "acoustics: the .sndmesh would be %lld bytes, over the format's limit of %lld", fileSize, SND_FILE_MAX_SIZE );
			AcousticPhaseEnd( DP_ACOUSTIC_WRITE, writeStart );
			return AcousticWrite_Fail();
		}
	}

	sndFileBuilder_t b;
	SndFile_Begin( b, SND_MAGIC_MESH, numMeshSections );	//puncho - TE7f: 13 with MSH_STATICS
	//puncho start - PB4: one record either way; with a room key set it is the settings, then the room limits
	//puncho - TE2: with acoustic_echoes set, the settings, the room limits (zeros without a room key) and the echo key
	//puncho - NPA: with a stage A key set, those three (zeros where absent) and the four keys
	if( bakeKeySet )
	{
		byte* settingsRecord = ( byte* )SndFile_AddSection( b, MSH_SETTINGS, SND_SIZE_MESH_SETTINGS_KEYS, 1 );
		memcpy( settingsRecord, &meshSettings, SND_SIZE_MESH_SETTINGS );
		memcpy( settingsRecord + SND_SIZE_MESH_SETTINGS, &roomLimitsRaw, SND_SIZE_MESH_ROOM_LIMITS );
		memcpy( settingsRecord + SND_SIZE_MESH_SETTINGS_ROOMS, &echoKeysRaw, SND_SIZE_MESH_ECHO_KEYS );
		memcpy( settingsRecord + SND_SIZE_MESH_SETTINGS_ECHOES, &bakeKeysRaw, SND_SIZE_MESH_BAKE_KEYS );
	}
	else if( echoKeySet )
	{
		byte* settingsRecord = ( byte* )SndFile_AddSection( b, MSH_SETTINGS, SND_SIZE_MESH_SETTINGS_ECHOES, 1 );
		memcpy( settingsRecord, &meshSettings, SND_SIZE_MESH_SETTINGS );
		memcpy( settingsRecord + SND_SIZE_MESH_SETTINGS, &roomLimitsRaw, SND_SIZE_MESH_ROOM_LIMITS );
		memcpy( settingsRecord + SND_SIZE_MESH_SETTINGS_ROOMS, &echoKeysRaw, SND_SIZE_MESH_ECHO_KEYS );
	}
	else if( roomLimitsSet )
	{
		byte* settingsRecord = ( byte* )SndFile_AddSection( b, MSH_SETTINGS, SND_SIZE_MESH_SETTINGS_ROOMS, 1 );
		memcpy( settingsRecord, &meshSettings, SND_SIZE_MESH_SETTINGS );
		memcpy( settingsRecord + SND_SIZE_MESH_SETTINGS, &roomLimitsRaw, SND_SIZE_MESH_ROOM_LIMITS );
	}
	else
	{
		AcousticWrite_AddRecords( b, MSH_SETTINGS, SND_SIZE_MESH_SETTINGS, &meshSettings, 1 );
	}
	//puncho end
	AcousticWrite_AddRecords( b, MSH_MATERIALS, SND_SIZE_MATERIAL, records.materials.Ptr(), records.materials.Num() );
	{
		sndMeshVert_t* verts = ( sndMeshVert_t* )SndFile_AddSection( b, MSH_VERTS, SND_SIZE_MESH_VERT, ( uint32 )mesh.verts.Num() );
		for( int v = 0; v < mesh.verts.Num(); v++ )
		{
			verts[v].xyz[0] = mesh.verts[v].x;
			verts[v].xyz[1] = mesh.verts[v].y;
			verts[v].xyz[2] = mesh.verts[v].z;
		}
	}
	{
		sndMeshTri_t* tris = ( sndMeshTri_t* )SndFile_AddSection( b, MSH_TRIS, SND_SIZE_MESH_TRI, ( uint32 )mesh.tris.Num() );
		for( int t = 0; t < mesh.tris.Num(); t++ )
		{
			for( int k = 0; k < 3; k++ )
			{
				tris[t].v[k] = ( uint32 )mesh.tris[t].v[k];
			}
		}
	}
	{
		sndMeshTriMat_t* trimat = ( sndMeshTriMat_t* )SndFile_AddSection( b, MSH_TRIMAT, SND_SIZE_MESH_TRIMAT, ( uint32 )mesh.tris.Num() );
		for( int t = 0; t < mesh.tris.Num(); t++ )
		{
			trimat[t].material = mesh.tris[t].material;
			trimat[t].flags = mesh.tris[t].flags;
		}
	}
	AcousticWrite_AddRecords( b, MSH_AREAS, SND_SIZE_MESH_AREA, areas.Ptr(), areas.Num() );
	AcousticWrite_AddRecords( b, MSH_CELLS, SND_SIZE_CELL, cells.Ptr(), cells.Num() );
	AcousticWrite_AddRecords( b, MSH_PROBES, SND_SIZE_MESH_PROBE, probes.Ptr(), probes.Num() );
	{
		sndPortal_t* portals = ( sndPortal_t* )SndFile_AddSection( b, MSH_PORTALS, SND_SIZE_PORTAL, ( uint32 )mesh.portals.Num() );
		for( int p = 0; p < mesh.portals.Num(); p++ )
		{
			portals[p].area0 = mesh.portals[p].area0;
			portals[p].area1 = mesh.portals[p].area1;
			portals[p].door = mesh.portals[p].door;
		}
	}
	AcousticWrite_AddRecords( b, MSH_DOORS, SND_SIZE_MESH_DOOR, records.doors.Ptr(), records.doors.Num() );
	AcousticWrite_AddRecords( b, MSH_ENTITIES, SND_SIZE_DEV_ENTITY, records.entities.Ptr(), records.entities.Num() );
	memcpy( SndFile_AddBlob( b, MSH_STRINGS, ( uint32 )records.strings.Num() ), records.strings.Ptr(), records.strings.Num() );
	if( staticsBytes.Num() > 0 )
	{
		memcpy( SndFile_AddBlob( b, MSH_STATICS, ( uint32 )staticsBytes.Num() ), staticsBytes.Ptr(), staticsBytes.Num() );	//puncho - TE7f
	}

	// (4) the header; step1Bytes, toolVersion and numBands stay 0 in a .sndmesh
	sndFileHeader_t& header = *b.header;
	header.compileId = AcousticStructureId( mesh );
	header.mapGeometryCRC = mesh.mapFile->GetGeometryCRC();
	header.bakerRevision = SND_BAKER_REVISION_A;
	header.entityKeysCRC = mesh.entityKeysCRC;
	header.materialHash = mesh.materialHash;
	header.inputHash = SndFile_MeshInputHash( b.data );	// the builder's buffer: SndFile_Begin set numSections
	header.settings.probeSpacing = meshSettings.probeSpacing;
	header.settings.probeSpacingZ = meshSettings.probeSpacingZ;
	header.settings.probeClearance = meshSettings.probeClearance;
	header.settings.sealDoorways = meshSettings.sealDoorways;
	header.settings.staticTriBudget = meshSettings.staticTriBudget;
	// the Stage B words are the resolved request, by the bake's own resolver (R-SB2-6): the preset of dmap's
	// acousticFast word, then the map's raw values
	SndResolveStageB( header.settings, dmapAcousticFast, meshSettings.rawRays, meshSettings.rawBounces, meshSettings.rawDuration );
	header.settings.diffuseSamples = 0;
	header.settings.irradianceMinDistance = 0.0f;
	const sndFileHeader_t meshHeader = header;

	// one warning per key whose text is present and not used as written: an integer key whose text is not an optional
	// sign and digits, or a duration idStr::IsNumeric refuses (atoi reads "1e3" as 1, "64k" as 64); text that reads
	// as 0, which counts as absent (F4R-5); a value the resolver clamps or rounds (F4-5, F4S-1). A duration that is not
	// finite has its own warning above and none here
	const char* raysText = worldspawn.GetString( "acoustic_rays" );
	const char* bouncesText = worldspawn.GetString( "acoustic_bounces" );
	const char* durationText = worldspawn.GetString( "acoustic_duration" );
	if( raysText[0] != '\0' && ( !AcousticWrite_IsPlainInteger( raysText ) || meshSettings.rawRays == 0 || meshSettings.rawRays != meshHeader.settings.rays ) )
	{
		common->Warning( "acoustics: acoustic_rays '%s' read as %i, using %i", raysText, meshSettings.rawRays, meshHeader.settings.rays );
	}
	if( bouncesText[0] != '\0' && ( !AcousticWrite_IsPlainInteger( bouncesText ) || meshSettings.rawBounces == 0 || meshSettings.rawBounces != meshHeader.settings.bounces ) )
	{
		common->Warning( "acoustics: acoustic_bounces '%s' read as %i, using %i", bouncesText, meshSettings.rawBounces, meshHeader.settings.bounces );
	}
	if( durationText[0] != '\0' && !durationNotFinite &&
			( !idStr::IsNumeric( durationText ) || meshSettings.rawDuration == 0.0f || meshSettings.rawDuration != meshHeader.settings.duration ) )
	{
		common->Warning( "acoustics: acoustic_duration '%s' read as %g, using %g", durationText, meshSettings.rawDuration, meshHeader.settings.duration );
	}
	//puncho - PB1: acoustic_rooms is 0 or 1; anything else is read as atoi reads it, non-zero as 1
	if( roomsText[0] != '\0' && ( !AcousticWrite_IsPlainInteger( roomsText ) || ( roomsValue != 0 && roomsValue != 1 ) ) )
	{
		common->Warning( "acoustics: acoustic_rooms '%s' read as %i, using %i", roomsText, roomsValue, SndResolveRooms( meshSettings.rawRooms ) );
	}
	//puncho - TE2: acoustic_echoes likewise
	if( echoesText[0] != '\0' && ( !AcousticWrite_IsPlainInteger( echoesText ) || ( echoesValue != 0 && echoesValue != 1 ) ) )
	{
		common->Warning( "acoustics: acoustic_echoes '%s' read as %i, using %i", echoesText, echoesValue, SndResolveEchoes( &echoKeysRaw ) );
	}
	//puncho start - CR1 (DR-768): acoustic_roomNeck as the room limits' floats: not finite, not a number, or rounded or clamped
	if( neckNotFinite )
	{
		common->Warning( "acoustics: acoustic_roomNeck '%s' is not a finite number, ignored", neckText );
	}
	else if( neckText[0] != '\0' && ( !idStr::IsNumeric( neckText ) || ( neckValue != 0.0f && fabs( ( double )neckValue * 100.0 - ( double )roomLimits.neck ) > 1e-3 ) ) )
	{
		common->Warning( "acoustics: acoustic_roomNeck '%s' read as %g, using %.2f", neckText, neckValue, ( double )roomLimits.neck / 100.0 );
	}
	//puncho end
	//puncho start - NPA: the four stage A keys as acoustic_echoes: anything but 0 or 1 is read as atoi reads it, non-zero as 1;
	// then one line of what the bake is asked for
	{
		const int32 used[4] = { bakeKeys.openingsAll, bakeKeys.useRows, bakeKeys.fitLate, bakeKeys.durationAuto };
		for( int i = 0; i < 4; i++ )
		{
			const char* text = worldspawn.GetString( acousticBakeKeyNames[i] );
			const int value = worldspawn.GetInt( acousticBakeKeyNames[i], 1 );
			if( text[0] != '\0' && ( !AcousticWrite_IsPlainInteger( text ) || ( value != 0 && value != 1 ) ) )
			{
				common->Warning( "acoustics: %s '%s' read as %i, using %i", acousticBakeKeyNames[i], text, value, used[i] );
			}
		}
		common->Printf( "acoustics: %s stage A keys: openingsAll %i, rows %i, fitLate %i, durationAuto %i (%s)\n", AcousticWrite_MapName(), bakeKeys.openingsAll,
						bakeKeys.useRows, bakeKeys.fitLate, bakeKeys.durationAuto, bakeKeySet ? "the map's" : "the defaults" );
	}
	//puncho end
	//puncho start - PB4 (D9): the room limits, one warning per key as above: text not a number, text that reads as 0
	// (absent), a value rounded to its step (hundredths, 0.01 dB) or clamped to its range, a fold word not 0 or 1
	{
		const int32 usedSteps[3] = { roomLimits.decayRatio, roomLimits.lateSteps, roomLimits.sizeRatio };
		for( int i = 0; i < 3; i++ )
		{
			const char* text = worldspawn.GetString( roomLimitKeys[i] );
			const double asked = ( double )*roomFloats[i] * 100.0;
			if( text[0] != '\0' && !roomNotFinite[i] && ( !idStr::IsNumeric( text ) || *roomFloats[i] == 0.0f || fabs( asked - ( double )usedSteps[i] ) > 1e-3 ) )
			{
				common->Warning( "acoustics: %s '%s' read as %g, using %.2f", roomLimitKeys[i], text, *roomFloats[i], ( double )usedSteps[i] / 100.0 );
			}
		}
		const int32 usedCounts[5] = { roomLimits.minProbes, roomLimits.maxPerZone, roomLimits.maxPerMap, roomLimits.foldByRecord, roomLimits.openingReach };
		for( int i = 0; i < 5; i++ )
		{
			const char* text = worldspawn.GetString( roomLimitKeys[3 + i] );
			// the fold word's 0 is not a count read as absent
			//puncho - PB4r1 (DR-700): the fold's 0 turns it off (its word -1; on is the default); compared as read (foldRead)
			const int32 readValue = ( i == 3 ) ? foldRead : *roomInts[i];
			if( text[0] != '\0' && ( !AcousticWrite_IsPlainInteger( text ) || ( readValue == 0 && i != 3 ) || readValue != usedCounts[i] ) )
			{
				common->Warning( "acoustics: %s '%s' read as %i, using %i", roomLimitKeys[3 + i], text, readValue, usedCounts[i] );
			}
		}
	}
	//puncho end

	// (5) the .sndmesh, atomically; then the old bake
	idStr meshPath;
	meshPath.Format( "%s.sndmesh", dmapGlobals.mapFileBase );
	const bool written = SndFile_Finish( b, meshPath.c_str() );
	SndFile_Free( b );
	if( !written )
	{
		AcousticPhaseEnd( DP_ACOUSTIC_WRITE, writeStart );
		return AcousticWrite_Fail();
	}

	const bool kept = AcousticWrite_OldBake( mesh, meshHeader, records, cells.Num(), probes.Num(), roomLimits, bakeKeys );	//puncho - PB4; NPA: and the keys
	AcousticPhaseEnd( DP_ACOUSTIC_WRITE, writeStart );
	return kept;
}
