#pragma once

#include "ConvTypes.h"

#include <cstdint>
#include <string>
#include <vector>

namespace gltfconv
{

bool LoadMd5MeshText( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr );
bool LoadMd5AnimText( const std::vector<uint8_t>& bytes, const std::string& sourcePath, const std::string& clipName, AnimClip& outClip, std::string& outErr );
bool LoadMd5CameraText( const std::vector<uint8_t>& bytes, const std::string& sourcePath, CameraAnimData& outCam, std::string& outErr );

bool LoadLwoBinary( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr );
bool LoadAseText( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr );
bool LoadMaText( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr );
bool LoadMd3Binary( const std::vector<uint8_t>& bytes, const std::string& sourcePath, ModelData& outModel, std::string& outErr );

} // namespace gltfconv
