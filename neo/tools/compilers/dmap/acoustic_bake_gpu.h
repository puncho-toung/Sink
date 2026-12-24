// GPU RayQuery acoustic tracer (NVRHI / Vulkan) for Stage B (bakeAcoustics).
#ifndef __ACOUSTIC_BAKE_GPU_H__
#define __ACOUSTIC_BAKE_GPU_H__

#if !defined( DMAP ) && defined( USE_STEAMAUDIO_BAKE )

#include "acoustic.h"
#include "acoustic_phonon.h"

static const int ACOUSTIC_GPU_MAX_BINS = 416;

enum acousticGpuResult_t
{
	ACOUSTIC_GPU_OK = 0,
	ACOUSTIC_GPU_FALLBACK,
	ACOUSTIC_GPU_CANCELLED
};

struct acousticGpuInput_t
{
	const char*				mapName;
	const sndMeshVert_t*	verts;
	int						numVerts;
	const sndMeshTri_t*		tris;
	const sndMeshTriMat_t*	triMats;
	int						numTris;
	const sndMaterial_t*	materials;
	int						numMaterials;
	const sndMeshProbe_t*	probes;
	int						numProbes;
	int						numRays;
	int						numDiffuseSamples;
	int						numBounces;
	float					duration;
	float					irradianceMinDistance;
	int						batchProbesOverride;	// <= 0: auto TDR-safe batch size
	bool					( *escapeHeldFn )();	// optional ESC cancel poll (NULL = no cancel)
};

struct acousticGpuOutput_t
{
	float*					outHistograms;			// numProbes * 3 * numBins (ch 0, band-major)
	float*					outFoa;					// numProbes * 9 * numBins (ch 1..3, dir-major then band-major), may be NULL
	IPLBakeProbeStats*		outStats;				// numProbes
	int						numBins;				// (int)ceilf(duration / 0.01f)
	int						probesDone;				// probes completed before return/cancel
	int						batchUsed;				// batch size used
	double					elapsedSec;				// wall time in seconds
};

// True when the Vulkan RayQuery GPU backend is available on the active graphics device.
bool				AcousticBakeGpu_Available( bool printWhy );

// Traces all probes on the GPU via Vulkan RayQuery compute shader and fills outHistograms,
// outFoa (if non-NULL), and outStats.
// Returns ACOUSTIC_GPU_OK on success, ACOUSTIC_GPU_CANCELLED on ESC cancel (do not fall back to CPU),
// or ACOUSTIC_GPU_FALLBACK when unavailable or on GPU resource/shader failure.
acousticGpuResult_t	AcousticBakeGpu_Run( const acousticGpuInput_t& input, acousticGpuOutput_t& output );

#endif // !DMAP && USE_STEAMAUDIO_BAKE

#endif /* !__ACOUSTIC_BAKE_GPU_H__ */
