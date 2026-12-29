#pragma once

#include "ConvTypes.h"
#include "ConvVfs.h"

#include <string>
#include <vector>

namespace gltfconv
{

struct VerifySummary
{
	size_t filesChecked = 0;
	size_t filesPassed = 0;
	size_t filesFailed = 0;
	size_t clipsChecked = 0;
	size_t clipsFailed = 0;
	size_t camerasChecked = 0;
	size_t camerasFailed = 0;
	size_t defsChecked = 0;
	size_t defRefsMissing = 0;
	size_t preloadsChecked = 0;
	size_t preloadErrors = 0;
	std::vector<std::string> errors;
};

// Stage 1: Parse + load buffers + cgltf_validate().
bool VerifyGlbSchema( const std::string& glbPath, std::string& outErr );

// Stage 2: Round-trip geometry, materials, bounds, joints, weights, and IBMs against source ModelData.
bool VerifyModelRoundTrip( const ModelData& expected, const std::string& glbPath, float boundsTol, std::string& outErr );

// Stage 3: Sample clips at keyframes from glTF and verify local joint poses + root totalDelta against source AnimClips.
bool VerifyAnimClipsRoundTrip( const std::vector<AnimClip>& expectedClips, const std::vector<Joint>& skeleton,
	const std::string& glbPath, bool checkAllFrames, std::string& outErr );

// Stage 4: Verify camera GLB schema, asset.extras.rbdoom_camera metadata, and per-frame pos/rot/fov round-trip.
bool VerifyCameraRoundTrip( const CameraAnimData& expected, const std::string& glbPath, std::string& outErr );

// Full batch verifier: checks manifest entries against source --base VFS + validates every shadowed .def link.
bool VerifyManifestAndDefs( const std::string& manifestPath, const std::string& baseDir, const std::string& outDir,
	VerifySummary& outSummary, std::string& outErr );

// Inspects a .glb/.gltf file and prints human-readable summary to stdout.
bool InspectGltfFile( const std::string& gltfPath, std::string& outErr );

} // namespace gltfconv
