#pragma once

#include "ConvTypes.h"

#include <string>
#include <vector>

namespace gltfconv
{

struct GlbWriteOptions
{
	bool computeTangents = true;
	bool embedExtrasMetadata = true;
	bool compactConstantChannels = true;
	bool legacyDoomTangents = false;
};

// Exports full model (surfaces + optional skin + embedded animations) to binary GLB 2.0.
// Input ModelData is expected in Doom Z-up / CW winding coordinates.
bool WriteModelGlb( const ModelData& model, const std::string& outPath, const GlbWriteOptions& opts, std::string& outErr,
	std::vector<std::string>* outEmittedClipNames = nullptr );

// Exports a shared skeleton + animation library (no meshes) to binary GLB 2.0.
bool WriteAnimLibraryGlb( const std::vector<Joint>& skeleton, const std::vector<AnimClip>& clips,
	const std::string& outPath, const GlbWriteOptions& opts, std::string& outErr,
	std::vector<std::string>* outEmittedClipNames = nullptr );

// Exports a Doom camera animation (.md5camera / .bcanim) to binary GLB 2.0.
// Input CameraAnimData is expected in Doom Z-up coordinates.
bool WriteCameraGlb( const CameraAnimData& cam, const std::string& outPath, const GlbWriteOptions& opts, std::string& outErr );

} // namespace gltfconv
