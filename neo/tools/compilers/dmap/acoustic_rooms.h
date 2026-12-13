//puncho - PB1 (lane PB; PB-DESIGN D2, D3, D4, traps 1, 2, 6): rooms cut by the bake from its own rays, the interface
// acoustic_bake.cpp calls. Pure arithmetic on arrays: no Steam Audio header, no file, no cvar; the one print is the
// bake log's, AcousticRooms_Print.
#ifndef __ACOUSTIC_ROOMS_H__
#define __ACOUSTIC_ROOMS_H__

#include "acoustic_estimate.h"

/*
===============================================================================

	The bake calls AcousticRooms_Build after AcousticBuildZones, with every probe's channel-0 histogram it kept, and
	writes BAK_PROBE_ROOMS and BAK_ROOMS from the result; then AcousticRooms_Free on every path (the bake's release).
	//puncho - PB3: and BAK_ROOM_OPENINGS, measured inside AcousticRooms_Build while its links live (D7)
	A room never leaves its zone. With acoustic_rooms 0 (in.byRays 0) each zone is one room, room z is zone z, and no
	link is traced.
	//puncho - CR1 (DR-768): by rays, a room step 4 made is then cut at its necks (in.limits->neck, acoustic_roomNeck):
	clear links whose straight-through free section is at most that share of the free section at each end

	The bodies are in acoustic_rooms.cpp, built only in the engine with USE_STEAMAUDIO_BAKE, as the estimator's.

===============================================================================
*/

// the three fields of a probe's IPLBakeProbeStats the estimator reads, copied by the bake
struct acousticRoomStats_t
{
	uint64				segmentMm;
	uint64				ceilingPathMm;
	uint32				segments;
	uint32				reserved;
};

// a link's five segments: the centre and four offset by the probe clearance, perpendicular to it (D2)
//puncho - PB1r1 (AXPB1C-1): clear also needs each offset pair (+u and -u, +v and -v) not both blocked, so a slit
// narrower than 2C along one axis is not an opening
enum acousticLinkType_t
{
	ACOUSTIC_LINK_BLOCKED	= 0,	// not clear, and a wall on one segment at least
	ACOUSTIC_LINK_CLEAR		= 1,	// three of five clear at least, no offset pair both blocked: heard through air
	ACOUSTIC_LINK_DOOR		= 2		// not clear, every blocked segment blocked by door plugs only: never joined
};

struct acousticLink_t
{
	int32				a;			// a < b
	int32				b;
	int32				type;		// acousticLinkType_t
};

//puncho start - CR1 (DR-768, CR-DESIGN 3): a neck link the cut parted a room at, for the log: its probes, their rooms after
// the ids (equal when a later step joined the two parts again) and its three counts of the window's 81 samples
struct acousticNeckCut_t
{
	int32				a;			// a < b
	int32				b;
	int32				roomA;		// out.probeRoom[a]
	int32				roomB;		// out.probeRoom[b]
	int32				through;	// a + o to b + o clear, both sides clear
	int32				sideA;		// a to a + o clear
	int32				sideB;		// b to b + o clear
};
//puncho end

struct acousticRoomsInput_t
{
	const sndMeshVert_t*		verts;
	int							numVerts;
	const sndMeshTri_t*			tris;
	const sndMeshTriMat_t*		triMats;			// SND_TRI_PLUG marks a door plug's triangle
	int							numTris;
	const sndMeshProbe_t*		probes;				// every area in [0, numAreas)
	int							numProbes;
	const int*					areaZone;			// AcousticBuildZones' output, every zone in [0, numZones)
	int							numAreas;
	int							numZones;
	const float*				histograms;			// probe p's channel 0 at p * histogramStride: three bands, numBins each
	int							histogramStride;
	int							numBins;
	const acousticRoomStats_t*	stats;				// one per probe
	float						spacing[3];			// S, S, Sz: the probes' lattice
	float						clearance;			// C, the bundle's offset (placement keeps C round each probe free)
	int							byRays;				// SndResolveRooms: 1 rooms by rays, 0 one room a zone
	//puncho - PB3: the doors, so an opening on a door's portal names it; NULL and 0: no opening names one
	const sndMeshDoor_t*		doors;
	int							numDoors;
	//puncho - PB4 (D9): the limits the rooms are cut by (SndResolveRoomLimits); NULL: the defaults, build 149's constants
	const sndRoomLimits_t*		limits;
	//puncho - NPA: (A1) acoustic_openingsAll resolved: 1 also measures the openings across zones and through doors
	// (openingsAll), after the in-zone ones, which keep their bytes; 0 none
	int							openingsAll;
	//puncho - NPA r1: (AXNPA-N-3, -N-5) 1: AcousticRooms_Build measures no opening (a first pass a second may replace); the
	// caller keeps the links and asks AcousticRooms_Openings for them once it keeps the pass. 0: as before
	int							deferOpenings;
};

struct acousticRooms_t
{
	int32*				probeRoom;			// numProbes: BAK_PROBE_ROOMS
	sndBakeRoom_t*		rooms;				// numRooms: BAK_ROOMS
	sndReverb_t*		roomReverb;			// numRooms: the estimate of each room's mean histogram, for the log
	acousticLink_t*		links;				// numLinks, ascending ( a, b ); none with acoustic_rooms 0
	int					numRooms;
	int					numLinks;
	int					numClear;
	int					numDoor;
	int					numBlocked;
	int					numSmallFolds;		// rooms under four probes folded into a neighbour
	int					numCapFolds;		// rooms folded by the cap
	int					numUnlinkedFolds;	// of both, folded into a room of their zone with no clear link to it
	int					numRecordMerges;	//puncho - PB1r1 (AXPB1C-3): rooms joined on their mean raw records
	double				gridCellSize;		//puncho - PB1r1 (AXPB1P-1): the tracer's cell, units; 0 with no link
	//puncho start - PB3 (D7): the doorways between rooms of one zone, BAK_ROOM_OPENINGS in ( roomA, roomB, cluster ) order
	sndBakeOpening_t*	openings;			// numOpenings; none with acoustic_rooms 0
	int					numOpenings;
	int					numCrossLinks;		// clear links between two rooms of one zone, the openings' input
	int					numClusters;		// their clusters, one opening each unless dropped
	int					numFlatOpenings;	// clusters whose fan gave no winding of 3 points and an area (none written)
	int					numCutOpenings;		// clusters past SND_OPENINGS_MAX_MAP (none written)
	//puncho end
	//puncho - PB3r1 (AXPB3C-1): each opening's rays of the 16 that met nothing within 2 S, for the log (numOpenings)
	int*				openingOpenRays;
	//puncho - PB4 (the doorway strip): small-room folds whose target by the rooms' mean raw records is another room than
	// by their smoothed records (one of the two rules made the fold, acoustic_roomFoldByRecord's)
	int					numFoldsByRecordDiffer;
	//puncho start - PB4 (acoustic_openingReach 2): the pairs of two rooms' probes two cells apart, those traced clear, their
	// clusters dropped (a link of the pair touches them: measured already) and the openings they gave
	int					numReachPairs;
	int					numReachClear;
	int					numReachDropped;
	int					numReachOpenings;
	int					numReachSpans;		//puncho - PB4r1 (AXPB4C-1): pairs left out across a third room's probe
	//puncho end
	//puncho start - CR1 (DR-768, CR-DESIGN 3): the neck test (4a) and the cut (4b), for the log
	int					neckRatio;			// limits.neck: hundredths, 0 no test
	int					numNeckTested;		// clear links inside one zone, each tested
	int					numNecks;			// of them, necks
	int					numNeckRoomsCut;	// step 4's rooms the cut parted
	int					numNeckParts;		// the parts they became
	int					numNeckSmallJoined;	// parts under the least probes joined to a neighbouring part
	acousticNeckCut_t*	neckCuts;			// numNeckCuts, ascending ( a, b ): the neck links between two parts of a cut room
	int					numNeckCuts;
	//puncho end
	//puncho start - NPA: (A1) BAK_ROOM_OPENINGS_ALL in ( roomA, roomB, reach, cluster ) order, with in.openingsAll; and its log
	sndBakeOpening_t*	openingsAll;		// numOpeningsAll
	int					numOpeningsAll;
	int					numAllClearLinks;	// clear links between rooms of two zones
	int					numAllDoorLinks;	// links between two rooms not clear with the door plugs, clear without them
	int					numAllReachPairs;	// pairs two cells apart of two rooms, any zone, traced
	int					numAllReachKept;	// of them clear across zones, or doors
	int					numAllClusters;
	int					numAllDropped;		// reach-2 clusters touching a link of the pair
	int					numAllFlat;			// clusters whose fan enclosed no area
	int					numAllCut;			// clusters past SND_OPENINGS_MAX_MAP
	//puncho start - NPA r1: (the plug-box guess is gone) the crossings not traced again, no plug near; openings dropped as a
	// place's second; archways dropped on an in-zone opening's place; doors given an opening from their plugs, and given none
	int					numAllRetraceSkipped;
	int					numAllDuplicates;
	int					numAllDupBySeen;	// of them, the kept one chosen by the nearer probe seen past the doorway
	int					numAllDupBySize;	// or, that too close to call, by the room of fewer probes
	int					numAllOnInZone;
	int					numInZoneDuplicates;	// in-zone openings dropped as a place's second (a keys-1 bake only)
	int					numAllDoorBuilt;
	int					numAllDoorNone;
	//puncho end
	//puncho end
};

// fills out; its arrays are TAG_TOOLS, freed by AcousticRooms_Free. out need not be zeroed first
//puncho - PB1r1 (AXPB1M-1): NULL, or the reason the rooms cannot be counted (the caller fails the bake with it); out
// is then partly filled and still freed by AcousticRooms_Free
const char*	AcousticRooms_Build( const acousticRoomsInput_t& in, acousticRooms_t& out );
//puncho - NPA r1: the openings AcousticRooms_Build left out with in.deferOpenings, measured now as it would have: the same
// input, out as it filled it with its links still held. Nothing with rooms not cut by rays
void		AcousticRooms_Openings( const acousticRoomsInput_t& in, acousticRooms_t& out );
#ifdef USE_SOUND_MIXER
//puncho - PB2a: each room's record and packed shape for BAK_ZONES, BAK_ZONE_ENERGY and BAK_ZONE_IR, in room-id order:
// the mean of its own probes' histograms summed as AcousticZoneRecords sums a zone's (each area's probes in probe order,
// the areas ascending, in double; AcousticEstimateSum), so a zone that is one room gets its zone's record and shape
// exactly. in is AcousticRooms_Build's, its histograms and statistics still alive; roomReverb[rooms.numRooms]; shapes
// rooms.numRooms * ( 16 + 12 * in.numBins ) bytes
void	AcousticRooms_Records( const acousticRoomsInput_t& in, const acousticRooms_t& rooms, sndReverb_t* roomReverb, byte* shapes );
//puncho - PB2b (AXPB2AC-2): an area with no probe in a zone that split takes its zone's main room's record (records[z],
// AcousticRooms_Records'), the one its group plays; every other area keeps its bytes. areaProbes: each area's probe
// count (the area sums'). Returns the areas changed
int		AcousticRooms_AreaRecords( const acousticRooms_t& rooms, int numZones, const int* areaZone, const int* areaProbes, int numAreas,
								   const sndReverb_t* records, sndReverb_t* areaReverb );
#endif
// safe on a zeroed struct and on one already freed
void	AcousticRooms_Free( acousticRooms_t& out );
// the bake log: the link counts, each zone's room count, each room's id, zone, probes, lowest probe, mid decay, late
// level and centroid
//puncho - CR1 (DR-768): and the necks: the counts, each cut's neck links, each pair of rooms a cut parted with its openings'
// area and the coupling figures k1, k2, K from the two rooms' records (printed, never deciding)
//puncho - PB2b (AXPB2AC-3): records, when given, are the ones the file holds (AcousticRooms_Records'); else the log's
// own estimate of each room's mean (roomReverb)
void	AcousticRooms_Print( const char* mapName, const acousticRooms_t& rooms, int numZones, const sndReverb_t* records = NULL );

//puncho start - TE1 (TE-DESIGN trap 7): the tracer exported unchanged for the echo finder (acoustic_echoes.cpp), which plans
// its own grid over its own box; the rooms' grid and every result are as before (the same bodies, only no longer static)
/*
===============================================================================

	The tracer: a uniform grid of the triangles' bounds, every triangle in every cell its box touches, each cell's
	list ascending. A segment tests the triangles of the cells its box touches, each once (a stamp per triangle).
	The box is the caller's: every segment end must lie inside it, or a triangle outside it is missed.

===============================================================================
*/
struct roomGrid_t
{
	const sndMeshVert_t*	verts;
	const sndMeshTri_t*		tris;
	const sndMeshTriMat_t*	triMats;
	int						numTris;
	double					mins[3];
	double					maxs[3];		//puncho - PB1r1 (AXPB1P-1): the box's far corner
	double					cellSize;
	int						dims[3];
	int						numCells;
	int						numEntries;
	int*					cellFirst;		// numCells + 1
	int*					cellTris;		// numEntries
	int*					stamp;			// numTris: the last query that tested the triangle
	int						query;
	//puncho - NPA: (A1, AXNPR-C-2) true: RoomGrid_Segment and RoomGrid_Nearest pass through door plugs, so A1's door openings
	// are measured as open doorways; RoomGrid_Plan sets it false (every other user, the in-zone openings and the echoes)
	bool					skipPlugs;
};

// the cell of x on axis, clamped to the grid (a NaN reads 0)
int		RoomGrid_Cell( const roomGrid_t& grid, int axis, double x );
// the box, then the cell: in.spacing[0] doubled until the cells and entries are under their limits; reads in.verts,
// in.tris, in.triMats, in.numTris and in.spacing[0] only. Sets every field but the three arrays
void	RoomGrid_Plan( const acousticRoomsInput_t& in, const double boxMins[3], const double boxMaxs[3], roomGrid_t& grid );
// the lists, into arrays the caller sized from the plan: cellFirst numCells + 1, cellTris numEntries, stamp numTris
void	RoomGrid_Fill( roomGrid_t& grid, int* cellFirst, int* cellTris, int* stamp );
// Moller-Trumbore in double on segment [a, b] against triangle t, every bound inclusive; hitAlong, when given, gets the
// hit's place, 0 at a and 1 at b
bool	Room_SegmentHitsTri( const roomGrid_t& grid, int t, const double a[3], const double b[3], double* hitAlong = NULL );
// what crosses segment [a, b]: bit 0 a world triangle, bit 1 a door plug's. A world hit ends the search
int		RoomGrid_Segment( roomGrid_t& grid, const double a[3], const double b[3] );
//puncho end

#endif /* !__ACOUSTIC_ROOMS_H__ */
