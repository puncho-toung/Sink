#pragma once

#include "ConvTypes.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace gltfconv
{

struct VfsEntry
{
	enum class SourceType
	{
		Loose,
		Pk4,
		Resources
	};

	SourceType type = SourceType::Loose;
	std::string canonicalName; // lowercased forward-slash virtual path
	std::string containerPath; // loose file path, .pk4 path, or .resources path
	uint64_t offset = 0;
	uint64_t compressedSize = 0;
	uint64_t uncompressedSize = 0;
	uint16_t compressionMethod = 0;
};

class ConvVfs
{
public:
	// Mounts baseDir: loose files > .smf > .pk4 (reverse-lex wins) > .resources (_common > _ordered > maps/*).
	bool MountDir( const std::string& baseDir, std::string& outErr );

	bool Exists( const std::string& vpath ) const;
	bool ReadFile( const std::string& vpath, std::vector<uint8_t>& outBytes, std::string* outOrigin = nullptr ) const;

	// Lists all virtual paths matching extension (with or without leading '.', case-insensitive) or prefix.
	std::vector<std::string> ListFiles( const std::string& prefix, const std::string& ext ) const;
	std::vector<std::string> ListAllFiles() const;

	// Resolves raw source asset first, else BFG precompiled container asset (generated/rendermodels/..., generated/anim/..., generated/cameraanim/...).
	bool ResolveModel( const std::string& requestedPath, std::string& outResolvedVfsPath, bool& outIsBinary ) const;
	bool ResolveAnim( const std::string& requestedPath, std::string& outResolvedVfsPath, bool& outIsBinary ) const;
	bool ResolveCamera( const std::string& requestedPath, std::string& outResolvedVfsPath, bool& outIsBinary,
		const std::string& unambiguousAnimKey = "" ) const;

	size_t EntryCount() const { return m_entries.size(); }

	static bool ReadDiskFile( const std::string& diskPath, std::vector<uint8_t>& outBytes );
	static bool WriteDiskFile( const std::string& diskPath, const void* data, size_t size );

private:
	void MountResourcesFile( const std::string& resPath );
	void MountPk4File( const std::string& pk4Path );
	void MountLooseTree( const std::string& baseDir );

	std::unordered_map<std::string, VfsEntry> m_entries;
};

} // namespace gltfconv
