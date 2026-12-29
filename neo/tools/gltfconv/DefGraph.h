#pragma once

#include "ConvTypes.h"
#include "ConvVfs.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace gltfconv
{

struct DefTok
{
	std::string val;
	size_t rawStart = 0;
	size_t rawEnd = 0;
	bool quoted = false;
	int line = 1;
};

struct DefTokenSpan
{
	size_t start = 0;      // byte offset in original .def file (including outer quotes if quoted)
	size_t length = 0;     // byte length in original .def file
	std::string text;      // unquoted value
};

struct DefCameraRef
{
	DefTokenSpan span;
	std::string animKey;
	bool explicitLegacyExt = false;
};

struct DefAnimRef
{
	std::string alias;
	DefTokenSpan span;
	std::string resolvedSourceAnim; // canonical .md5anim / .bmd5anim virtual path
	std::string targetGlb;          // e.g. models/.../zfat.glb or models/animlibs/skel_<hash>.glb
	std::string clipName;           // e.g. walk1
};

struct DefModelDecl
{
	std::string name;
	std::string defFile;
	std::string inheritName;
	std::string ownMeshRaw;
	DefTokenSpan ownMeshSpan;
	bool hasOwnMesh = false;
	std::string resolvedMeshSource; // canonical .md5mesh path (after inherit resolution)
	std::string targetMeshGlb;      // models/.../foo.glb
	std::vector<std::string> removes;
	std::vector<DefAnimRef> anims;
};

struct DefFileRecord
{
	std::string vpath;
	std::string originalText;
	std::vector<DefModelDecl> modelDecls;
	std::vector<DefTokenSpan> entityMeshRefs;
	std::vector<DefCameraRef> entityCameraRefs;
};

struct AnimLibGroup
{
	uint64_t skelHash = 0;
	std::string glbVpath;                 // models/animlibs/skel_<hex16>.glb
	std::vector<Joint> skeleton;
	std::vector<std::string> animSources; // canonical anim paths
	std::vector<std::string> clipNames;   // parallel clip names
};

struct MeshGroupPlan
{
	std::string meshKey;                  // canonical source stem (without .md5mesh)
	std::string meshVfsPath;              // resolved VFS path (.md5mesh or generated/...bmd5mesh)
	std::string glbVpath;                 // output virtual path <stem>.glb
	uint64_t skelHash = 0;
	std::vector<std::string> embeddedAnimSources;
	std::vector<std::string> embeddedClipNames;
};

struct StaticModelPlan
{
	std::string modelKey;   // canonical source stem
	std::string vfsPath;    // resolved VFS path
	std::string glbVpath;   // output virtual path <stem>.glb
};

struct CameraModelPlan
{
	std::string camKey;
	std::string vfsPath;
	std::string glbVpath;
	bool isBinary = false;
};

struct BatchReport
{
	size_t staticConverted = 0;
	size_t staticSkippedEmpty = 0;
	size_t staticFailed = 0;
	size_t skinnedConverted = 0;
	size_t skinnedFailed = 0;
	size_t embeddedClips = 0;
	size_t animLibsWritten = 0;
	size_t sharedClips = 0;
	size_t animFailed = 0;
	size_t orphanUnmatchedAnims = 0;
	size_t camerasConverted = 0;
	size_t camerasFailed = 0;
	size_t camerasUnresolved = 0;
	size_t defsWritten = 0;
	size_t preloadsWritten = 0;
	std::vector<std::string> errors;
	std::string manifestPath;
};

std::vector<DefTok> TokenizeDef( const std::string& text );

uint64_t ComputeSkeletonSignature( const std::vector<Joint>& joints );
uint64_t ComputeSkeletonSignature( const std::vector<std::string>& jointNames, const std::vector<int>& jointParents );
std::string FormatSkelHash16( uint64_t h );

// Helper to load any supported static/skinned model bytes from raw source or binary BFG cache.
bool LoadModelFromVfsOrDisk( const std::vector<uint8_t>& bytes, const std::string& path, bool isBinary,
	int fbxFps, float scaleOverride, ModelData& outModel, std::string& outErr );

// Helper to load anim (.md5anim or .bmd5anim).
bool LoadAnimFromBytes( const std::vector<uint8_t>& bytes, const std::string& path, const std::string& clipName,
	AnimClip& outClip, std::string& outErr );

// Returns true for .md5camera, .camera, .md5cameras (case-insensitive).
bool IsLegacyCameraExt( const std::string& ext );

// Helper to load camera animation (.md5camera/.camera/.md5cameras or .bcanim).
bool LoadCameraFromBytes( const std::vector<uint8_t>& bytes, const std::string& path, bool isBinary,
	CameraAnimData& outCam, std::string& outErr );

// Runs full game-data batch conversion with bipartite modelDef <-> mesh <-> anim combining.
bool RunBatchConversion( const ConvVfs& vfs, const std::string& outDir, int numThreads, bool runVerify,
	BatchReport& outReport, std::string& outErr, bool md5Only = false );

} // namespace gltfconv
