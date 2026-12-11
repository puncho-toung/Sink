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
};

// Exports full model (surfaces + optional skin + embedded animations) to binary GLB 2.0.
// Input ModelData is expected in Doom Z-up / CW winding coordinates.
bool WriteModelGlb( const ModelData& model, const std::string& outPath, const GlbWriteOptions& opts, std::string& outErr );

// Exports a shared skeleton + animation library (no meshes) to binary GLB 2.0.
bool WriteAnimLibraryGlb( const std::vector<Joint>& skeleton, const std::vector<AnimClip>& clips,
	const std::string& outPath, const GlbWriteOptions& opts, std::string& outErr );

} // namespace gltfconv
