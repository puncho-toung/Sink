#pragma once

#include "ConvTypes.h"

#include <cstdint>
#include <string>
#include <vector>

namespace gltfconv
{

// Hardened Wavefront .obj loader matching RBDOOM Model_obj + ConvertOBJToModelSurfaces semantics
// (preserves coords, flips UV.y = 1 - v, triangulates polygons, flips CCW->CW to Doom winding).
bool LoadObjModel( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr );

// FBX loader via vendored ufbx (supports static, skinned, and multi-stack animation baking).
bool LoadFbxModel( const std::vector<uint8_t>& bytes, const std::string& sourcePath, int targetFps, float scaleOverride, ModelData& outModel, std::string& outErr );

} // namespace gltfconv
