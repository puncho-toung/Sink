/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2025 Robert Beckebans
Copyright (C) 2022 Stephen Pridham

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __RENDERWORLD_LIGHTGRID_LOCAL_H__
#define __RENDERWORLD_LIGHTGRID_LOCAL_H__

class DeviceManager;
class CommandlineProgressBar;
class idCmdArgs;
class idCVar;
class idParallelJobList;
struct bakeContext_t;
struct calcLightGridPointParms_t;
struct lightGridCosineTable_t;
struct lightGridShSample_t;
struct rayBakeTimes_t;
struct rayBakeTraceParms_t;
struct viewDef_t;

#define LGRID_FILE_EXT			"lightgrid"
#define LGRID_BINARYFILE_EXT	"blightgrid"

constexpr int MAX_LIGHTGRID_ATLAS_EDGE = 16384;
constexpr int MAX_LIGHTGRID_ATLAS_SIZE = 2048;
constexpr int MAX_AREA_LIGHTGRID_POINTS = ( MAX_LIGHTGRID_ATLAS_SIZE / LIGHTGRID_IRRADIANCE_SIZE ) * ( MAX_LIGHTGRID_ATLAS_SIZE / LIGHTGRID_IRRADIANCE_SIZE );
constexpr int LIGHTGRID_SH_TABLE_SAMPLES = 6 * ENVPROBE_CAPTURE_SIZE * ENVPROBE_CAPTURE_SIZE;
constexpr int LIGHTGRID_STREAM_BATCH = 32;		// probes a batch; 32 * 2,359,296 bytes of faces
constexpr float RAYBAKE_BACK_FACE_SHARE = 0.25f;

//puncho - light-grid hints (P2 review): one atlas edge test for the bake's refusal, the stored-grid loaders and the
// image load; the atlas lays x * z probes along its width and y down its height
static ID_INLINE bool LightGridAtlasTooLarge( const int gridBounds[3], int probeSize )
{
	return ( int64 )gridBounds[0] * gridBounds[2] * probeSize > MAX_LIGHTGRID_ATLAS_EDGE || ( int64 )gridBounds[1] * probeSize > MAX_LIGHTGRID_ATLAS_EDGE;
}

struct lightGridStream_t
{
	idParallelJobList*		lists[2];
	int						first[2];		// the batch each list runs: [first, last) of tr.lightGridJobs; first -1: none
	int						last[2];
	int						current;		// the list the next batch is submitted on
	int						batchFirst;		// the first probe of tr.lightGridJobs not yet submitted
};

// part D, bite 10: the back-face census ( design 2.11 ): per probe the share of its rays ( rayFace32 raySub1, no culling ) that
// hit a back face. A probe over a quarter sits inside a prop or a wall that the area BSP does not see ( detail geometry )
struct rayCensus_t
{
	int		probes;
	int		over;			// over a quarter of the rays on back faces
	int		marked;			// marked invalid by rayValid
	int		bins[5];		// 0, up to 5 %, up to 25 %, up to 50 %, more
	double	ms;				// the census's wall time
	int		storeNext;		// the bounce-0 store's next free probe ( bite 9 )
};

// part D: what a bounce of an area needs besides the trace's parameters
struct rayAreaBounce_t
{
	int						bounce;
	float*					store;			// the bounce-0 store, NULL: none ( one bounce, or rayNoShortcut )
	int*					areaFirst;		// the area's first probe in the store ( set on bounce 0 )
	int*					areaCount;		// its probes ( set on bounce 0, checked later )
	int*					storeNext;
	int						storeCapacity;	// probes the store holds ( Neon D8 )
	bool					rayValid;
	idList<int, TAG_RENDER>*	invalid;	// the area's points rayValid marked ( indexes into lightGridPoints )
	rayCensus_t*			census;
	int						areaNum;
	int*					testBatches;	// part F: the bounce's batches so far, for r_bakeRayTestFail ( Neon F3: no statics )
	const byte*				probeMask;		// TRACK J ( WP-J29 ): a light set's pass: only the points marked here ( by grid index ), no census; NULL: every valid point
	int*					progressLastMs;	// shared 10 Hz screen-update throttle timestamp across Start() and ray batches
};

extern DeviceManager* deviceManager;
extern idCVar dmap_phaseTimes;
extern bool r_lightGridWriteOk;
extern idVec3 r_defaultLightGridSize;
extern bool r_writeEXROk;
extern bool r_writeEXRReport;

extern idCVar r_lightGridAtlasEdgeRule;
extern idCVar r_lightGridDirGain;
extern idCVar r_lightGridBounces;
extern idCVar r_bakeRayTestFail;

// Cross-TU light grid CRC & UBC console commands (RenderWorld_lightgrid.cpp / RenderWorld_lightgrid_ubc.cpp)
unsigned int R_LightGridMapCRC( int numAreas, const portalArea_t* areas );
void R_LightGridVerify_f( const idCmdArgs& args );
void R_LightGridTranscode_f( const idCmdArgs& args );
void R_LightSetsPack_f( const idCmdArgs& args );
void R_LightSetsVerify_f( const idCmdArgs& args );

// Cross-TU bake job & ray helpers defined in RenderWorld_lightgrid_bake_jobs.cpp
bool R_LightGridFaceSizeValid( const int faceSize );
int R_BuildLightGridShTable( lightGridShSample_t* table, const int faceSize );
int R_BuildLightGridCosineTable( lightGridCosineTable_t* table, const int faceSize );
void CalculateLightGridPointJob( calcLightGridPointParms_t* parms );
void R_PrepareLightGridJob( calcLightGridPointParms_t* jobParms, const bakeContext_t* bake );
void R_LightGridStreamRetire( lightGridStream_t& stream, int list );
void R_LightGridStreamSubmit( lightGridStream_t& stream, const bakeContext_t* bake, int numThreads );
void R_FreeLightGridJobs();
int R_LightGridRayTexelCheck( const int faceSize );
void R_LightGridRayCensusAdd( rayCensus_t& c, int back );
void R_LightGridRayCensusPrint( const char* label, const rayCensus_t& c, bool rayValid );
void R_LightGridRayArea( portalArea_t* area, const int gridStep[3], lightGridStream_t& stream, bakeContext_t* bake, bool streamJobs,
						 int numThreads, const rayBakeTraceParms_t& parms, CommandlineProgressBar& progressBar, rayBakeTimes_t& times, uint64& stageTime,
						 const rayAreaBounce_t& ab );
void R_LightGridRayInfo( const int faceSize, const int sub, const int bounces );
void R_LightGridRayCompare( const int perArea, const viewDef_t& primary, bakeContext_t* bake, const idList<idVec2i, TAG_RENDER>& targets );

#endif // __RENDERWORLD_LIGHTGRID_LOCAL_H__
