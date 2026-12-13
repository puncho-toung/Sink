//puncho - TE1 (lane TE; TE-DESIGN D2 to D5, traps 1, 2, 5, 6, 7): the echo finder. Per probe, source and listener both
// at the probe (the bake's IPL_BAKEDDATAVARIATION_REVERB), the mirror paths of the acoustic mesh to 70 ms: order 1 by
// the image test with trap 1's nine-point mirror test, the edge and corner returns of perpendicular planes, other order-2
// pairs by the image test, the series between facing parallel planes. Every leg is traced clear by lane PB's tracer
// (acoustic_rooms.h) on a grid of its own. Each path's three-band energy by D3's formula, matched per 10 ms bin and band
// to the probe's traced early energy (D4). Held in memory and printed. Pure arithmetic on arrays: no Steam Audio header,
// no file, no cvar; the one print is the bake log's, AcousticEchoes_Print.
//puncho - TE2r1: AXTE2C-4 = AXTE2M-4: TE1 said "TE1 writes nothing"; since TE2 the bake writes the result as
// BAK_PROBE_ECHOES (AcousticEchoes_WriteSection fills the bytes the bake's file builder hands it)
//puncho - TE7a1 (TE7-DESIGN D2, D3, trap 9): two windows. Window A is build 160's result unchanged: paths to 70 ms, clamped
// against T's bins 0..7, merged, the 32 strongest. Window B: mirrors, series, edges and corners of 70 to 150 ms (pairs stay
// at 70 ms), clamped by the same rule against what window A left of T in bins 7..15, merged among themselves, at most 16 kept,
// at most 4 a bin, each at least 1/16 of the traced energy of its bins. Written as BAK_PROBE_ECHOES version 2
#ifndef __ACOUSTIC_ECHOES_H__
#define __ACOUSTIC_ECHOES_H__

#include "acoustic_rooms.h"

/*
===============================================================================

	The bake calls AcousticEchoes_Find, only when worldspawn's acoustic_echoes asks, while every probe's channel-0
	histogram lives (after the rooms' records), then AcousticEchoes_Print; it then frees found, planeTris and triPlane
	(NULL after: the writer reads the planes, probes and taps only), sizes and writes BAK_PROBE_ECHOES
	(AcousticEchoes_SectionBytes, AcousticEchoes_WriteSection), then calls AcousticEchoes_Free. AcousticBake_Release
	frees it again on every path (safe on a zeroed or freed struct). //puncho - TE2r1: AXTE2C-4 = AXTE2M-4, and
	AXTE2C-3 = AXTE2M-1 = AXTE2P-5's frees (TE1: Find, Print, Free)

	A plane is the unoriented plane of coplanar triangles (normal within 1e-4 a component, either sign, distance within
	1/64 unit of its first triangle's), ids in the order of their first triangle. A door plug's triangle is in no
	plane. A one-sided triangle mirrors toward its front (the air side, ( v2 - v0 ) x ( v1 - v0 )) only; a two-sided
	one (SND_TRI_TWO_SIDED) toward both. Every triangle but a plug's blocks a leg as a wall; a plug's blocks it too.

	The bodies are in acoustic_echoes.cpp, built only in the engine with USE_STEAMAUDIO_BAKE, as the rooms'.

===============================================================================
*/

//puncho - TE7a1: T and the clamp now cover bins 0..15 (160 ms); window A's own bins are ACOUSTIC_ECHO_EARLY_BINS
#define ACOUSTIC_ECHO_BINS			16		// bins 0..15: the convolver's 16-partition head (TE7-DESIGN D1, D3)
#define ACOUSTIC_ECHO_EARLY_BINS	8		// bins 0..7: the first 80 ms (acoustic_estimate.cpp:44 EST_EARLY_BINS): window A's
#define ACOUSTIC_ECHO_MAX_TAPS		32		// D4: the strongest kept a probe; TE7a1: window A's
#define ACOUSTIC_ECHO_LATE_TAPS		16		//puncho - TE7a1 (D3): window B's at most ...
#define ACOUSTIC_ECHO_LATE_BIN_TAPS	4		// ... and in one bin at most

// what a path is (D2), and so what its chain names (D5)
enum acousticEchoKind_t
{
	ACOUSTIC_ECHO_MIRROR	= 0,	// order 1 off planes[0]
	ACOUSTIC_ECHO_EDGE		= 1,	// order 2 through the edge of perpendicular planes[0] < planes[1]
	ACOUSTIC_ECHO_CORNER	= 2,	// order 3 through the corner of perpendicular planes[0] < planes[1] < planes[2]
	ACOUSTIC_ECHO_PAIR		= 3,	// order 2 by the image test, planes[0] first
	ACOUSTIC_ECHO_SERIES	= 4,	// order 2 and up between facing parallel planes: planes[0], planes[1], planes[0] ...
	ACOUSTIC_ECHO_KINDS		= 5
};

// what the match did with a found path (printed with the dump)
enum acousticEchoFate_t
{
	ACOUSTIC_ECHO_KEPT		= 0,	// one of the probe's taps
	ACOUSTIC_ECHO_MERGED	= 1,	// added to a stronger path within 4 samples and 15 degrees (host)
	ACOUSTIC_ECHO_CUT		= 2,	// past the 32 strongest: its energy stays in the rest; TE7a1: window B's, past its caps or
									// under its floor (its energy stays noise)
	ACOUSTIC_ECHO_EMPTY		= 3		// no energy left after the clamp (or none at all: a sky's absorption)
};

struct acousticEchoInput_t
{
	const sndMeshVert_t*		verts;
	int							numVerts;
	const sndMeshTri_t*			tris;
	const sndMeshTriMat_t*		triMats;			// SND_TRI_PLUG never mirrors; SND_TRI_TWO_SIDED mirrors both ways
	int							numTris;
	const sndMaterial_t*		materials;			// absorption and scattering per band (the triangle's material)
	int							numMaterials;
	const sndMeshProbe_t*		probes;
	int							numProbes;
	const float*				histograms;			// probe p's channel 0 at p * histogramStride: three bands, numBins each
	int							histogramStride;
	int							numBins;
	float						spacing;			// S: the tracer grid's first cell
	double						minDistance;		// settings.irradianceMinDistance, metres (D3's dMin)
	int							keepFound;			// 1: every found path is kept for the dump (acousticEchoes_t::found)
};

// one plane of the table (D5: TE2 writes the planes a tap names, 16 B each)
struct acousticEchoPlane_t
{
	double						normal[3];			// unit, its first triangle's front
	double						dist;				// normal . x for x on it, units
	double						mins[3];			// its triangles' bounds
	double						maxs[3];
	int							firstTri;			// into acousticEchoes_t::planeTris, ascending
	int							numTris;
};

// a tap (D5): its chain, its time and its energy in the shapes' unit (D3: 0 dB is 4 pi E = 1)
struct acousticEchoTap_t
{
	int32						kind;				// acousticEchoKind_t
	int32						order;				// reflections
	int32						planes[3];			// the chain, -1 past the kind's count
	int32						tris[3];			// the triangle each plane reflects at, at the path's own point (material)
	int32						delay;				// samples at 44,100 Hz, the probe's own path
	int32						fate;				// acousticEchoFate_t
	int32						host;				// merged: the probe's found path it went into; else -1
	int32						merged;				// found paths merged into it
	int32						clamped;			// 1: the clamp scaled a band of it down
	int32						reserved;
	double						length;				// | the chain's image of the probe - the probe |, units
	double						direction[3];		// unit, the probe toward the image: where it arrives from
	double						fraction;			// the mirror tests' share of their points (trap 1), product over bounces
	double						analytic[SND_NUM_BANDS];	// D3's energy times the fraction, before the match
	double						energy[SND_NUM_BANDS];		// after the clamp (and, for a kept tap, its merges)
};

// a probe's record (D4, D5): written to BAK_PROBE_ECHOES as sndBakeEchoProbe_t //puncho - TE2r1: AXTE2C-4 (TE1: "held in
// memory in TE1")
//puncho - TE7a1: written as sndBakeEchoProbe2_t and T (version 2); window A's fields keep their meaning, window B's follow
struct acousticEchoProbe_t
{
	int32						firstTap;			// into acousticEchoes_t::taps
	int32						numTaps;			// at most ACOUSTIC_ECHO_MAX_TAPS, delay ascending; TE7a1: window A's
	int32						firstFound;			// into acousticEchoes_t::found (keepFound), delay ascending
	int32						numFound;			// paths found before the match; TE7a1: window A's
	int32						numLate;			//puncho - TE7a1: window B's taps, after window A's, delay ascending
	int32						numLateFound;		//puncho - TE7a1: window B's paths, after window A's in found
	double						traced[SND_NUM_BANDS][ACOUSTIC_ECHO_BINS];	// T: its histogram through the estimator's conversion
	double						rest[SND_NUM_BANDS][ACOUSTIC_ECHO_EARLY_BINS];	// R: T minus the kept taps, never negative; TE7a1:
																			// window A's, bins 0..7, as build 160's (not written)
	double						late[SND_NUM_BANDS][ACOUSTIC_ECHO_BINS];		//puncho - TE7a1: window B's kept taps a band and bin
	double						share;				// the kept taps' energy over T, bands summed (0 with no T); TE7a1: window A's
	//puncho - TE7a1: T as version 2 stores it: each bin the float nearest its double, bins 0..7 stepped where that keeps the
	// game's early sum version 1's (Echo_EarlyFloats)
	float						stored[SND_NUM_BANDS][ACOUSTIC_ECHO_BINS];
};

struct acousticEchoes_t
{
	acousticEchoPlane_t*		planes;				// numPlanes
	int*						planeTris;			// every plane's triangles
	int*						triPlane;			// numTris: the triangle's plane, -1 a plug's or a degenerate one
	int							numPlanes;
	acousticEchoProbe_t*		probes;				// numProbes
	int							numProbes;
	acousticEchoTap_t*			taps;				// numTaps, the probes' in probe order
	int							numTaps;
	int							tapCapacity;
	acousticEchoTap_t*			found;				// numFound with keepFound, the probes' in probe order
	int							numFound;
	int							foundCapacity;
	// the summary
	int64						foundByKind[ACOUSTIC_ECHO_KINDS];
	int64						foundTotal;
	double						analyticTotal;		// every found path, bands summed, before the clamp
	double						clampedTotal;		// and after it
	int							numClampedTaps;		// kept taps the clamp scaled
	int							minTaps;
	int							maxTaps;
	double						ratioTraced[ACOUSTIC_ECHO_EARLY_BINS];	// D3: the mid band traced in bins an order-1 path touches
	double						ratioAnalytic[ACOUSTIC_ECHO_EARLY_BINS];	// and those paths' analytic mid band there
	double						gridCellSize;		// the tracer's cell, units; 0 with no probe
	double						reach;				// units: half the 70 ms path
	//puncho start - TE7a1: window B's summary (the fields above are window A's, as build 160's)
	double						lateReach;			// units: half the 150 ms path (the search's and the grid's)
	int64						lateFoundByKind[ACOUSTIC_ECHO_KINDS];
	int64						lateFoundTotal;
	double						lateAnalyticTotal;
	double						lateClampedTotal;
	int							numLateTaps;
	int							lateTapsByKind[ACOUSTIC_ECHO_KINDS];
	int							numLateClampedTaps;
	int							numLateCut;			// merged window B paths past the caps or under the floor
	int							minLateTaps;
	int							maxLateTaps;
	double						lateShareSum[ACOUSTIC_ECHO_BINS];	// per bin, window B's taps over T (bands summed), probes with T
	double						lateShareMax[ACOUSTIC_ECHO_BINS];
	int							lateShareProbes[ACOUSTIC_ECHO_BINS];
	int							earlyRoundFailed;	// probe bands whose T bins 0..7 could not be stored to give version 1's sum
	//puncho end
};

// fills out (need not be zeroed); its arrays are TAG_TOOLS, freed by AcousticEchoes_Free. Single threaded, in doubles,
// every sort fully tie-broken: the same input gives the same bytes
//puncho - TE1r1: AXTE1M-1: NULL, or the reason the echoes cannot be kept (more taps or found paths than INT_MAX / 2, no
// memory for them): the caller fails the bake with it; out is then partly filled and still freed by AcousticEchoes_Free
const char*	AcousticEchoes_Find( const acousticEchoInput_t& in, acousticEchoes_t& out );
// safe on a zeroed struct and on one already freed
void	AcousticEchoes_Free( acousticEchoes_t& out );
// the bake log: one summary line always; with dump, each probe's taps, found paths and bins, and the planes they name.
// ms: the pass's time, measured by the caller
void	AcousticEchoes_Print( const char* mapName, const acousticEchoInput_t& in, const acousticEchoes_t& echoes, bool dump, int ms );
//puncho start - TE2 (TE-DESIGN D5, trap 5): BAK_PROBE_ECHOES (snd_acousticfile.h) from Find's result: its size, then its bytes
// into section (that many, zeroed by the file builder): the head, the planes a kept tap names renumbered ascending by their
// ids here, one record a probe, the taps. Doubles rounded to float once; nothing ordered by address, no padding
//puncho - TE2r1: AXTE2P-1: every float under FLT_MIN written +0.0: no subnormal and no -0.0 in the section. Both read
// the planes, probes and taps only (the bake frees found, planeTris and triPlane before them)
//puncho - TE7a1 (TE7-DESIGN D4): version 2: sndBakeEchoHead2_t, the named planes, per probe sndBakeEchoProbe2_t and T as
// acousticEchoProbe_t::stored holds it, the taps (each probe's window A, then window B)
uint32	AcousticEchoes_SectionBytes( const acousticEchoes_t& echoes );
void	AcousticEchoes_WriteSection( const acousticEchoes_t& echoes, byte* section );
//puncho end

#endif /* !__ACOUSTIC_ECHOES_H__ */
