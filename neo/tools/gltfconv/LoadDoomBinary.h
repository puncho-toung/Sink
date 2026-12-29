#pragma once

#include "ConvTypes.h"

#include <cstdint>
#include <string>
#include <vector>

namespace gltfconv
{

// Reads BFG binary static render models: .blwo, .base, .bma, .bobj (BRM v108 and v110..v112).
bool LoadBrmStaticModel( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr );

// Reads BFG binary skinned MD5 mesh: .bmd5mesh (BRM prefix + MD5B v106/v107).
bool LoadBmd5MeshBinary( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr );

// Reads BFG binary MD5 anim: .bmd5anim (BMD v101).
bool LoadBmd5AnimBinary( const std::vector<uint8_t>& bytes, const std::string& sourcePath, const std::string& clipName, AnimClip& outClip, std::string& outErr );

// Reads BFG binary camera anim: .bcanim (ACB v100 and v101).
bool LoadBcanimBinary( const std::vector<uint8_t>& bytes, const std::string& sourcePath, CameraAnimData& outCam, std::string& outErr );

} // namespace gltfconv
