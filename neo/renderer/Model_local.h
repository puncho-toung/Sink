/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2012-2021 Robert Beckebans
Copyright (C) 2022 Stephen Pridham

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __MODEL_LOCAL_H__
#define __MODEL_LOCAL_H__

#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <new>
#include <type_traits>

#include "../framework/BinaryContainer.h"

/*
===============================================================================

	Zero-Copy Slab / Owned List View Helper (WP-BC3)
	Allows UBC1 single-slab model loads to point directly into binarySlab or a
	single contiguous metadata pool while preserving idList API parity for
	text parsing, legacy loaders, and Model_gltf_anim.cpp.

===============================================================================
*/
template< typename T, memTag_t Tag >
class idSlabOrList
{
public:
	idSlabOrList() noexcept
		: externalPtr( NULL )
		, externalNum( 0 )
	{
	}

	idSlabOrList( const idSlabOrList& ) = delete;
	idSlabOrList& operator=( const idSlabOrList& ) = delete;

	void SetExternal( T* ptr, int count )
	{
		owned.Clear();
		if( ptr != NULL && count > 0 )
		{
			externalPtr = ptr;
			externalNum = count;
		}
		else
		{
			externalPtr = NULL;
			externalNum = 0;
		}
	}

	void Clear()
	{
		externalPtr = NULL;
		externalNum = 0;
		owned.Clear();
	}

	void SetGranularity( int newGranularity )
	{
		owned.SetGranularity( newGranularity );
	}

	void SetNum( int newNum )
	{
		externalPtr = NULL;
		externalNum = 0;
		owned.SetNum( newNum );
	}

	int Num() const
	{
		return ( externalPtr != NULL ) ? externalNum : owned.Num();
	}

	T* Ptr()
	{
		return ( externalPtr != NULL ) ? externalPtr : owned.Ptr();
	}

	const T* Ptr() const
	{
		return ( externalPtr != NULL ) ? externalPtr : owned.Ptr();
	}

	T& operator[]( int index )
	{
		return ( externalPtr != NULL ) ? externalPtr[index] : owned[index];
	}

	const T& operator[]( int index ) const
	{
		return ( externalPtr != NULL ) ? externalPtr[index] : owned[index];
	}

	size_t MemoryUsed() const
	{
		return ( externalPtr != NULL ) ? ( ( size_t )externalNum * sizeof( T ) ) : owned.MemoryUsed();
	}

	bool IsExternal() const
	{
		return externalPtr != NULL;
	}

private:
	idList<T, Tag>	owned;
	T*				externalPtr;
	int				externalNum;
};

/*
===============================================================================

	WP-BC3 Shared UBC1 Render Model Wire Schemas ('BRMS' v113, 'BMD5' v108, 'BGLB' v111)

===============================================================================
*/

inline constexpr char     UBC_MODEL_ASSET_BRMS[4]        = { 'B', 'R', 'M', 'S' };
inline constexpr uint16_t UBC_BRMS_FORMAT_VERSION        = 113u;

inline constexpr char     UBC_MODEL_ASSET_BMD5[4]        = { 'B', 'M', 'D', '5' };
inline constexpr uint16_t UBC_BMD5_FORMAT_VERSION        = 108u;

inline constexpr char     UBC_MODEL_ASSET_BGLB[4]        = { 'B', 'G', 'L', 'B' };
inline constexpr uint16_t UBC_BGLB_FORMAT_VERSION        = 111u;

inline constexpr uint32_t UBC_MODEL_TRI_IDX_ALIGN_ELEMS  = ( sizeof( triIndex_t ) < 16u ) ? ( uint32_t )( 16u / sizeof( triIndex_t ) ) : 1u;
inline constexpr uint32_t UBC_MODEL_MOC_IDX_ALIGN_ELEMS  = 4u;

inline constexpr uint32_t UBC_SURF_FLAG_HAS_GEOMETRY        = ( 1u << 0 );
inline constexpr uint32_t UBC_SURF_FLAG_GENERATE_NORMALS    = ( 1u << 1 );
inline constexpr uint32_t UBC_SURF_FLAG_TANGENTS_CALCULATED = ( 1u << 2 );
inline constexpr uint32_t UBC_SURF_FLAG_PERFECT_HULL        = ( 1u << 3 );
inline constexpr uint32_t UBC_SURF_FLAG_IS_AUTO_CHUNKED     = ( 1u << 4 );
inline constexpr uint32_t UBC_SURF_FLAG_HAS_VERTS           = ( 1u << 5 );
inline constexpr uint32_t UBC_SURF_FLAG_HAS_SIL_INDEXES     = ( 1u << 6 );
inline constexpr uint32_t UBC_SURF_FLAG_HAS_DOMINANT_TRIS   = ( 1u << 7 );
inline constexpr uint32_t UBC_SURF_FLAG_HAS_MOC             = ( 1u << 8 );
inline constexpr uint32_t UBC_SURF_KNOWN_FLAGS              = 0x01FFu;

inline constexpr uint32_t UBC_MODEL_FLAG_STATIC_WORLD       = ( 1u << 0 );
inline constexpr uint32_t UBC_MODEL_FLAG_DEFAULTED          = ( 1u << 1 );
inline constexpr uint32_t UBC_MODEL_FLAG_FAST_LOAD          = ( 1u << 2 );
inline constexpr uint32_t UBC_MODEL_FLAG_RELOADABLE         = ( 1u << 3 );
inline constexpr uint32_t UBC_MODEL_FLAG_LEVEL_REFERENCED   = ( 1u << 4 );
inline constexpr uint32_t UBC_MODEL_FLAG_HAS_DRAW           = ( 1u << 5 );
inline constexpr uint32_t UBC_MODEL_FLAG_HAS_INTERACT       = ( 1u << 6 );
inline constexpr uint32_t UBC_MODEL_FLAG_HAS_SHADOW         = ( 1u << 7 );
inline constexpr uint32_t UBC_MODEL_FLAG_HAS_OCCLUDER       = ( 1u << 8 );
inline constexpr uint32_t UBC_MODEL_FLAG_HAS_SHADOW_PROXY   = ( 1u << 9 );
inline constexpr uint32_t UBC_MODEL_KNOWN_FLAGS             = 0x03FFu;

inline constexpr uint32_t UBC_SBND_VERSION                  = 1u;
inline constexpr uint16_t UBC_SBND_FLAG_UNTRUSTED           = ( 1u << 0 );
inline constexpr uint16_t UBC_SBND_KNOWN_FLAGS              = 0x0001u;

inline constexpr uint32_t UBC_MD5_MESH_FLAG_HAS_SIL_INDEXES = ( 1u << 0 );
inline constexpr uint32_t UBC_MD5_MESH_KNOWN_FLAGS          = 0x0001u;

inline constexpr uint32_t UBC_BGLB_AFLAG_MERGED_SKINNED     = ( 1u << 0 );
inline constexpr uint32_t UBC_BGLB_AFLAG_HAS_ANIMATIONS     = ( 1u << 1 );
inline constexpr uint32_t UBC_BGLB_AFLAG_IS_SKINNED         = ( 1u << 2 );
inline constexpr uint32_t UBC_BGLB_KNOWN_AFLAGS             = 0x0007u;

struct ubcModelSurfaceDesc_t
{
	int32_t		id;
	uint32_t	shaderStrOff;
	uint32_t	triFlags;
	uint32_t	reserved;
	float		bounds[6];
	uint32_t	numVerts;
	uint32_t	firstVert;
	uint32_t	numIndexes;
	uint32_t	firstIndex;
	uint32_t	firstSilIndex;
	uint32_t	numMirroredVerts;
	uint32_t	firstMirroredVert;
	uint32_t	numDupVerts;
	uint32_t	firstDupVert;
	uint32_t	firstDomTri;
	uint32_t	numMocVerts;
	uint32_t	firstMocVert;
	uint32_t	numMocIndexes;
	uint32_t	firstMocIndex;
};
static_assert( sizeof( ubcModelSurfaceDesc_t ) == 96 );
static_assert( std::is_trivially_copyable_v< ubcModelSurfaceDesc_t > );

struct ubcBrmsMeta_t
{
	float		bounds[6];
	uint32_t	numSurfaces;
	uint32_t	modelFlags;
	int32_t		overlaysAdded;
	int32_t		lastModifiedFrame;
	int32_t		lastArchivedFrame;
	uint32_t	nameStrOff;
};
static_assert( sizeof( ubcBrmsMeta_t ) == 48 );
static_assert( std::is_trivially_copyable_v< ubcBrmsMeta_t > );

struct ubcJointDesc_t
{
	uint32_t	nameStrOff;
	int32_t		parentIndex;
};
static_assert( sizeof( ubcJointDesc_t ) == 8 );
static_assert( std::is_trivially_copyable_v< ubcJointDesc_t > );

struct ubcSkinBoundsHead_t
{
	uint32_t	version;
	uint32_t	numSurfaces;
	uint32_t	totalJointBytes;
	uint32_t	reserved;
};
static_assert( sizeof( ubcSkinBoundsHead_t ) == 16 );
static_assert( std::is_trivially_copyable_v< ubcSkinBoundsHead_t > );

struct ubcSurfaceSkinBoundsDesc_t
{
	float		staticBounds[6];
	float		maxDist;
	uint32_t	firstJoint;
	uint16_t	numJoints;
	uint16_t	flags;
	uint32_t	reserved;
};
static_assert( sizeof( ubcSurfaceSkinBoundsDesc_t ) == 40 );
static_assert( std::is_trivially_copyable_v< ubcSurfaceSkinBoundsDesc_t > );

struct ubcBmd5Meta_t
{
	float		bounds[6];
	uint32_t	numJoints;
	uint32_t	numMeshes;
	uint32_t	modelFlags;
	uint32_t	nameStrOff;
	uint32_t	reserved[2];
};
static_assert( sizeof( ubcBmd5Meta_t ) == 48 );
static_assert( std::is_trivially_copyable_v< ubcBmd5Meta_t > );

struct ubcMd5MeshDesc_t
{
	uint32_t	shaderStrOff;
	int32_t		surfaceNum;
	uint32_t	numVerts;
	uint32_t	numTris;
	uint32_t	numMeshJoints;
	uint32_t	firstMeshJoint;
	float		maxJointVertDist;
	uint32_t	numSourceVerts;
	uint32_t	numOutputVerts;
	uint32_t	numIndexes;
	uint32_t	numMirroredVerts;
	uint32_t	numDupVerts;
	uint32_t	firstVert;
	uint32_t	firstIndex;
	uint32_t	firstSilIndex;
	uint32_t	firstMirroredVert;
	uint32_t	firstDupVert;
	uint32_t	meshFlags;
};
static_assert( sizeof( ubcMd5MeshDesc_t ) == 72 );
static_assert( std::is_trivially_copyable_v< ubcMd5MeshDesc_t > );

struct ubcBglbMeta_t
{
	float		bounds[6];
	uint32_t	numSurfaces;
	uint32_t	numJoints;
	uint32_t	modelFlags;
	int32_t		modelState;
	int32_t		rootID;
	float		maxJointVertDist;
	int64_t		declSourceTimeStamp;
	int64_t		effectiveSourceTimeStamp;
	uint32_t	nameStrOff;
	uint32_t	declModelDefNameStrOff;
	uint32_t	commandLineStrOff;
	uint32_t	gltfFileNameStrOff;
	uint32_t	rootNameStrOff;
	uint32_t	resolvedGltfSourceStrOff;
	uint32_t	gltfFlags;
	uint32_t	reserved;
};
static_assert( sizeof( ubcBglbMeta_t ) == 96 );
static_assert( std::is_trivially_copyable_v< ubcBglbMeta_t > );

// NUL-terminated UTF-8 string pool builder (offset 0 is always "")
class ubcStringPoolBuilder_t
{
public:
	ubcStringPoolBuilder_t()
	{
		bytes.SetGranularity( 256 );
		offsets.SetGranularity( 64 );
		bytes.Append( '\0' );
	}

	uint32_t Add( const char* s )
	{
		if( s == NULL || s[0] == '\0' )
		{
			return 0u;
		}
		const size_t len = strlen( s );
		const int key = hash.GenerateKey( s, true );
		for( int idx = hash.First( key ); idx != -1; idx = hash.Next( idx ) )
		{
			const uint32_t off = offsets[idx];
			if( strcmp( bytes.Ptr() + off, s ) == 0 )
			{
				return off;
			}
		}
		const uint32_t newOff = ( uint32_t )bytes.Num();
		const int oldNum = bytes.Num();
		bytes.SetNum( oldNum + ( int )len + 1 );
		memcpy( bytes.Ptr() + oldNum, s, len );
		bytes[oldNum + ( int )len] = '\0';
		const int entryIdx = offsets.Append( newOff );
		hash.Add( key, entryIdx );
		return newOff;
	}

	const char* Data() const { return bytes.Ptr(); }
	uint64_t    Size() const { return ( uint64_t )bytes.Num(); }

private:
	idList<char, TAG_TEMP>		bytes;
	idList<uint32_t, TAG_TEMP>	offsets;
	idHashIndex					hash;
};

struct ubcModelSurfacesPlan_t
{
	uint32_t	totalVerts = 0;
	uint32_t	totalIndexes = 0;
	uint32_t	totalSilIndexes = 0;
	uint32_t	totalMirroredVerts = 0;
	uint32_t	totalDupVerts = 0;
	uint32_t	totalDomTris = 0;
	uint32_t	totalMocVerts = 0;
	uint32_t	totalMocIndexes = 0;
	uint16_t	numSections = 0;
	size_t		estimatedPayloadBytes = 0;
};

struct ubcModelSurfacesView_t
{
	uint32_t	numSurfaces = 0;
	uint64_t	strsOff = 0;
	uint64_t	strsSize = 0;
	uint64_t	surfOff = 0;
	uint64_t	vertOff = 0;
	uint32_t	totalVerts = 0;
	uint64_t	indxOff = 0;
	uint32_t	totalIndexes = 0;
	bool		hasSilx = false;
	uint64_t	silxOff = 0;
	uint32_t	totalSilIndexes = 0;
	bool		hasMirv = false;
	uint64_t	mirvOff = 0;
	uint32_t	totalMirroredVerts = 0;
	bool		hasDupv = false;
	uint64_t	dupvOff = 0;
	uint32_t	totalDupVerts = 0;
	bool		hasDtri = false;
	uint64_t	dtriOff = 0;
	uint32_t	totalDomTris = 0;
	bool		hasMocv = false;
	uint64_t	mocvOff = 0;
	uint32_t	totalMocVerts = 0;
	bool		hasMoci = false;
	uint64_t	mociOff = 0;
	uint32_t	totalMocIndexes = 0;
};

struct ubcRiggedSkeletonView_t
{
	uint32_t	numJoints = 0;
	uint32_t	numInvJoints = 0;
	uint32_t	numSkinBoundsSurfaces = 0;
	uint32_t	totalSbndJointBytes = 0;
	uint64_t	jntsOff = 0;
	uint64_t	dposOff = 0;
	uint64_t	iposOff = 0;
	uint64_t	sbndOff = 0;
};

struct surfaceSkinBounds_t;

bool R_ValidateUbcStringOffset( const byte* strs, uint64_t strsSize, uint32_t offset, uint32_t maxLen = 65536u ) noexcept;
bool R_AllFiniteFloats( const float* vals, int count ) noexcept;
bool R_AllZeroUbcBytes( const byte* ptr, size_t len ) noexcept;
bool R_WriteUbcMemoryToFile( const idFile_Memory& memFile, idFile* outFile );
bool R_CheckLegacyModelFallbackAllowed( const char* sourceName, const char* cacheFileName, ID_TIME_T sourceTimeStamp );

bool R_PrepareModelSurfacesUBC( const idList<modelSurface_t, TAG_MODEL>& surfaces,
								ubcStringPoolBuilder_t& strs,
								idList<ubcModelSurfaceDesc_t, TAG_TEMP>& outDescs,
								ubcModelSurfacesPlan_t& outPlan );
bool R_WriteModelSurfacesUBC( idBinContainerWriter& writer,
							  const idList<modelSurface_t, TAG_MODEL>& surfaces,
							  const idList<ubcModelSurfaceDesc_t, TAG_TEMP>& descs,
							  const ubcModelSurfacesPlan_t& plan );
bool R_ValidateModelSurfacesUBC( const idBinContainerReader& reader,
								 uint32_t expectedNumSurfaces,
								 ubcModelSurfacesView_t& outView,
								 idStr* outErr = NULL );
void R_BindModelSurfacesFromSlab( byte* slabBase,
								  const ubcModelSurfacesView_t& view,
								  idList<modelSurface_t, TAG_MODEL>& outSurfaces,
								  srfTriangles_t* triPool );

bool R_WriteRiggedSkeletonUBC( idBinContainerWriter& writer,
							   const idMD5Joint* jointsPtr, int numJoints,
							   const idJointQuat* defaultPosePtr, int numDefaultPose,
							   const idJointMat* invPosePtr, int numInvPose,
							   const surfaceSkinBounds_t* skinBoundsPtr, int numSkinBounds,
							   const ubcJointDesc_t* jointDescs );
bool R_ValidateRiggedSkeletonUBC( const idBinContainerReader& reader,
								  const byte* strsPtr, uint64_t strsSize,
								  uint32_t expectedNumJoints,
								  uint32_t expectedNumSurfaces,
								  ubcRiggedSkeletonView_t& outView,
								  idStr* outErr = NULL );
void R_BindRiggedSkeletonFromSlab( byte* slabBase, uint64_t strsOff,
								   const ubcRiggedSkeletonView_t& view,
								   idMD5Joint* outJointsPool,
								   surfaceSkinBounds_t* outSkinBoundsPool,
								   idJointQuat*& outDefaultPosePtr,
								   idJointMat*& outInvPosePtr );

/*
===============================================================================

	Static model

===============================================================================
*/

class idJointMat;
struct deformInfo_t;
struct objModel_t;		// RB: Wavefront OBJ support

class idRenderModelStatic : public idRenderModel
{
public:
	// the inherited public interface
	static idRenderModel* 		Alloc();

	idRenderModelStatic();
	virtual						~idRenderModelStatic();

	idRenderModelStatic( const idRenderModelStatic& ) = delete;
	idRenderModelStatic&		operator=( const idRenderModelStatic& ) = delete;

	virtual void				InitFromFile( const char* fileName, const idImportOptions* options );
	virtual bool				LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp );
	virtual void				WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp = NULL ) const;
	virtual bool				WriteBinaryModelWithLength( idFile* file, ID_TIME_T sourceTimeStamp, uint64 sourceLength ) const;
	virtual bool				SupportsBinaryModel()
	{
		return true;
	}

	bool						HasBinarySlab() const noexcept
	{
		return binarySlab.Data() != NULL;
	}
	bool						BinarySlabWasAdoptedZeroCopy() const noexcept
	{
		return binarySlab.WasAdoptedZeroCopy();
	}

	bool						IsBinaryPooledTri( const srfTriangles_t* tri ) const
	{
		if( binaryTriPool == NULL || binaryTriPoolCount <= 0 || tri == NULL )
		{
			return false;
		}
		const uintptr_t p = reinterpret_cast<uintptr_t>( tri );
		const uintptr_t begin = reinterpret_cast<uintptr_t>( binaryTriPool );
		const uintptr_t end = begin + ( size_t )binaryTriPoolCount * sizeof( srfTriangles_t );
		return ( p >= begin && p < end );
	}

	// RB begin
	virtual void				ExportOBJ( idFile* objFile, idFile* mtlFile, ID_TIME_T* _timeStamp = NULL );
	// RB end

	virtual void				PartialInitFromFile( const char* fileName );
	virtual void				PurgeModel();
	virtual void				Reset() {};
	virtual void				LoadModel();
	virtual bool				IsLoaded();
	virtual void				SetLevelLoadReferenced( bool referenced );
	virtual bool				IsLevelLoadReferenced();
	virtual void				TouchData();
	virtual void				CreateBuffers( nvrhi::ICommandList* commandList );
	virtual void				InitEmpty( const char* name );
	virtual void				AddSurface( modelSurface_t surface );
	virtual void				FinishSurfaces( bool useMikktspace );
	virtual void				FreeVertexCache();
	virtual const char* 		Name() const;
	virtual void				Print() const;
	virtual void				List() const;
	virtual int					Memory() const;
	virtual ID_TIME_T			Timestamp() const;
	virtual ID_TIME_T			DeclTimestamp() const;	// RB
	virtual const char*			GetModelDefName() const;
	virtual int					NumSurfaces() const;
	virtual int					NumBaseSurfaces() const;
	virtual const modelSurface_t* Surface( int surfaceNum ) const;
	virtual srfTriangles_t* 	AllocSurfaceTriangles( int numVerts, int numIndexes ) const;
	virtual void				FreeSurfaceTriangles( srfTriangles_t* tris ) const;
	virtual bool				IsStaticWorldModel() const;
	virtual int					NumLods() const;
	virtual idRenderModel*		Lod( int level );
	virtual void				SetLod( int level, idRenderModel* model );
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual bool				IsDefaultModel() const;
	virtual bool				IsReloadable() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual int					NumJoints() const;
	virtual const idMD5Joint* 	GetJoints() const;
	virtual jointHandle_t		GetJointHandle( const char* name ) const;
	virtual const char* 		GetJointName( jointHandle_t handle ) const;
	virtual const idJointQuat* 	GetDefaultPose() const;
	virtual int					NearestJoint( int surfaceNum, int a, int b, int c ) const;
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual float				DepthHack() const;

	// WP-CQ3: default static surface trace bounds & surface descriptors
	virtual bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
	{
		( void )ent;
		const int numBase = NumBaseSurfaces();
		if( surfaceNum < 0 || surfaceNum >= numBase || surfaceNum >= surfaces.Num() )
		{
			outLocalBounds.Clear();
			return false;
		}
		const modelSurface_t* surf = Surface( surfaceNum );
		if( surf == NULL || surf->geometry == NULL || surf->geometry->numIndexes <= 0 )
		{
			outLocalBounds.Clear();
			return false;
		}
		const idBounds& b = surf->geometry->bounds;
		if( b.IsCleared() ||
			!std::isfinite( b[0][0] ) || !std::isfinite( b[0][1] ) || !std::isfinite( b[0][2] ) ||
			!std::isfinite( b[1][0] ) || !std::isfinite( b[1][1] ) || !std::isfinite( b[1][2] ) ||
			b[0][0] > b[1][0] || b[0][1] > b[1][1] || b[0][2] > b[1][2] )
		{
			outLocalBounds.Clear();
			return false;
		}
		outLocalBounds = b;
		return true;
	}
	virtual int					NumTraceSurfaces() const
	{
		return NumBaseSurfaces();
	}
	virtual bool				GetTraceSurface( int surfaceNum, traceSurface_t& out ) const
	{
		const int numBase = NumBaseSurfaces();
		if( surfaceNum < 0 || surfaceNum >= numBase || surfaceNum >= surfaces.Num() )
		{
			return false;
		}
		const modelSurface_t* surf = Surface( surfaceNum );
		if( surf == NULL || surf->geometry == NULL || surf->geometry->verts == NULL || surf->geometry->indexes == NULL ||
			surf->geometry->numVerts <= 0 || surf->geometry->numIndexes < 3 )
		{
			return false;
		}
		out.shader = surf->shader;
		out.verts = surf->geometry->verts;
		out.indexes = surf->geometry->indexes;
		out.numVerts = surf->geometry->numVerts;
		out.numIndexes = surf->geometry->numIndexes;
		out.surfaceId = surf->id;
		out.geometry = surf->geometry;
		return true;
	}

	virtual bool				ModelHasDrawingSurfaces() const
	{
		return hasDrawingSurfaces;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return hasInteractingSurfaces;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return hasShadowCastingSurfaces;
	};
	virtual bool				ModelHasOccluderSurfaces() const
	{
		return hasOccluderSurfaces;
	};
	virtual bool				ModelHasShadowProxySurfaces() const
	{
		return hasShadowProxySurfaces;
	};
	void						SetHasShadowProxySurfaces( bool has )
	{
		hasShadowProxySurfaces = has;
	}
	void						SetStaticWorldModel( bool isStatic )
	{
		isStaticWorldModel = isStatic;
	}
	void						SetUbcProcModelData( const idBounds& inBounds, ID_TIME_T inTimeStamp,
													 bool inStaticWorld, bool inDraw, bool inInteract,
													 bool inShadow, bool inOccluder, bool inShadowProxy,
													 bool inReferencedSurfaces )
	{
		bounds = inBounds;
		timeStamp = inTimeStamp;
		isStaticWorldModel = inStaticWorld;
		hasDrawingSurfaces = inDraw;
		hasInteractingSurfaces = inInteract;
		hasShadowCastingSurfaces = inShadow;
		hasOccluderSurfaces = inOccluder;
		hasShadowProxySurfaces = inShadowProxy;
		referencedSurfaces = inReferencedSurfaces;
		purged = false;
	}

	void						MakeDefaultModel();

	bool						LoadASE( const char* fileName, ID_TIME_T* sourceTimeStamp );
	bool						LoadLWO( const char* fileName, ID_TIME_T* sourceTimeStamp );
	bool						LoadMA( const char* filename, ID_TIME_T* sourceTimeStamp );
	bool						LoadOBJ( const char* fileName, ID_TIME_T* sourceTimeStamp ); // RB

	bool						ConvertOBJToModelSurfaces( const objModel_t* obj ); // RB
	bool						ConvertASEToModelSurfaces( const struct aseModel_s* ase );
	bool						ConvertLWOToModelSurfaces( const struct st_lwObject* lwo );
	bool						ConvertMAToModelSurfaces( const struct maModel_s* ma );
	bool						ConvertGltfMeshToModelsurfaces( const gltfMesh* mesh );

	struct aseModel_s* 			ConvertLWOToASE( const struct st_lwObject* obj, const char* fileName );

	bool						DeleteSurfaceWithId( int id );
	void						DeleteSurfacesWithNegativeId();
	bool						FindSurfaceWithId( int id, int& surfaceNum ) const;

	// WP-SK2 (G-2 / O2-5): zero-RTTI static model accessor & thread-safe unified model ID
	virtual idRenderModelStatic*		AsStaticModel() override { return this; }
	virtual const idRenderModelStatic*	AsStaticModel() const override { return this; }
	uint64								EnsureSsrRtModelId() const;
	virtual bool						GetPreSkinIdentity( uint32& outModelId, uint32& outGeomGen ) const override;

public:
	idList<modelSurface_t, TAG_MODEL>	surfaces;
	idBounds					bounds;
	int							overlaysAdded;

	// when an md5 is instantiated, the inverted joints array is stored to allow GPU skinning
	int							numInvertedJoints;
	idJointMat* 				jointsInverted;
	vertCacheHandle_t			jointsInvertedBuffer;

	// WP-F1: validated at LOD load/reload time when invertedDefaultPose is bitwise identical to base model (NEVER on idRenderModel base interface)
	bool						sharesRigWithBase = false;

	// WP-RTSSR (R1-02) / WP-SK2 (G-2): thread-safe monotonic ID, purge generation, and cached pre-filter flag
	mutable std::atomic<uint64>	ssrRtModelId;
	mutable uint32				ssrRtGeomGen;
	mutable bool				ssrRtCached;

protected:
	idRenderModel*			lodModels[3]; // manager owns siblings; never collision models
	int							lastModifiedFrame;
	int							lastArchivedFrame;

	idStr						name;
	bool						isStaticWorldModel;
	bool						defaulted;
	bool						purged;					// eventually we will have dynamic reloading
	bool						fastLoad;				// don't generate tangents and shadow data
	bool						reloadable;				// if not, reloadModels won't check timestamp
	bool						levelLoadReferenced;	// for determining if it needs to be freed
	bool						hasDrawingSurfaces;
	bool						hasInteractingSurfaces;
	bool						hasShadowCastingSurfaces;
	bool						hasOccluderSurfaces;
	bool						hasShadowProxySurfaces;
	bool						referencedSurfaces;		// WP-BC2: surfaces[i].geometry lives in bprocWorldOwned_t::triPool
	idBinOwnedSlab				binarySlab;				// WP-BC3: single contiguous 64-B-aligned UBC1 slab
	srfTriangles_t*				binaryTriPool;			// WP-BC3: contiguous pooled srfTriangles_t[binaryTriPoolCount]
	int							binaryTriPoolCount;
	size_t						binaryTriPoolBytes;
	ID_TIME_T					timeStamp;
	ID_TIME_T					declTimeStamp;			// RB: only != 0 if initialized from modelDef
	idStr						declModelDefName;		// RB

	srfTriangles_t*				AllocateBinaryTriPool( int numSurfaces, size_t extraBytes = 0, size_t extraAlign = 16, void** outExtraPtr = NULL );
	bool						LoadLegacyBrmModel( idFile* file, const ID_TIME_T sourceTimeStamp, bool allowLegacyVersion, const byte* preSniffedMagic4 = NULL );
	bool						LoadUbcBrmsModel( idFile* file, const ID_TIME_T sourceTimeStamp );

	static idCVar				r_mergeModelSurfaces;	// combine model surfaces with the same material
	static idCVar				r_slopVertex;			// merge xyz coordinates this far apart
	static idCVar				r_slopTexCoord;			// merge texture coordinates this far apart
	static idCVar				r_slopNormal;			// merge normals that dot less than this
};

// the bounds FinishSurfaces gives a static model; also run by idRenderWorldLocal::ParseModel
// on a world area model's absolute vertices, before it moves them to the area's chunk origin
void R_BoundModelSurfaces( const modelSurface_t* surfaces, int numSurfaces, idBounds& bounds );

/*
===============================================================================

	WP-F2: Shared skinned surface bounds & canonical weight normalization

===============================================================================
*/

struct surfaceSkinBounds_t
{
	idList<byte, TAG_MODEL> joints;        // owned active joint indices (used by text parse / legacy fallback)
	const byte*             slabJoints;    // WP-BC3: non-NULL when backed directly by model binarySlab ('SBND')
	int                     slabNumJoints;
	float                   maxDist;       // max distance from active joint bind-pose origin to rest-pose dv.xyz
	idBounds                staticBounds;  // rest-pose vertex bounds
	bool                    untrusted;     // TSB_UNTRUSTED: WP-CQ3 falls back to whole-model bounds

	surfaceSkinBounds_t() : slabJoints( NULL ), slabNumJoints( 0 ), maxDist( 0.0f ), staticBounds( bounds_zero ), untrusted( true ) {}
	void Clear()
	{
		joints.Clear();
		slabJoints = NULL;
		slabNumJoints = 0;
		maxDist = 0.0f;
		staticBounds.Zero();
		untrusted = true;
	}
	int NumJoints() const
	{
		return ( slabJoints != NULL ) ? slabNumJoints : joints.Num();
	}
	const byte* JointPtr() const
	{
		return ( slabJoints != NULL ) ? slabJoints : joints.Ptr();
	}
	size_t JointsMemoryUsed() const
	{
		return ( slabJoints != NULL ) ? ( size_t )slabNumJoints : joints.MemoryUsed();
	}
	void SetSlabJoints( const byte* ptr, int count )
	{
		joints.Clear();
		if( ptr != NULL && count > 0 )
		{
			slabJoints = ptr;
			slabNumJoints = count;
		}
		else
		{
			slabJoints = NULL;
			slabNumJoints = 0;
		}
	}
};

// Enforces WP-F2 canonical 8-bit bone weight invariants on a single vertex:
// 1. Clamps active joint indices to [0, maxJoint] and zeroes color[k] whenever color2[k] == 0.
// 2. Merges duplicate active joint indices.
// 3. Sorts lanes strictly descending by weight (color2), breaking ties (w > 0) by ascending joint index (color),
//    with all zero-weight lanes last and color[k] == 0.
// 4. Guarantees exact sum color2[0..3] == 255 (fallback (j=0, w=255) if sum == 0).
// Returns true iff any byte of color[0..3] or color2[0..3] was modified.
ID_INLINE bool R_NormalizeSkinWeights( byte color[4], byte color2[4], int numJoints )
{
	const byte origColor[4] = { color[0], color[1], color[2], color[3] };
	const byte origWeight[4] = { color2[0], color2[1], color2[2], color2[3] };

	const int maxJoint = ( numJoints > 0 ) ? Min( numJoints - 1, 255 ) : 0;

	int j[4];
	int w[4];
	for( int k = 0; k < 4; k++ )
	{
		w[k] = color2[k];
		if( w[k] > 0 )
		{
			j[k] = ( color[k] > maxJoint ) ? maxJoint : ( int )color[k];
		}
		else
		{
			j[k] = 0;
		}
	}

	// Merge duplicate active joint indices before clamping/normalizing sum to 255
	for( int a = 0; a < 4; a++ )
	{
		if( w[a] <= 0 )
		{
			continue;
		}
		for( int b = a + 1; b < 4; b++ )
		{
			if( w[b] > 0 && j[b] == j[a] )
			{
				w[a] += w[b];
				w[b] = 0;
				j[b] = 0;
			}
		}
	}

	auto sortLanes = [&]()
	{
		for( int a = 0; a < 3; a++ )
		{
			for( int b = a + 1; b < 4; b++ )
			{
				const bool swapNeeded =
					( w[b] > w[a] ) ||
					( w[b] == w[a] && w[b] > 0 && j[b] < j[a] );
				if( swapNeeded )
				{
					SwapValues( w[a], w[b] );
					SwapValues( j[a], j[b] );
				}
			}
		}
		for( int k = 0; k < 4; k++ )
		{
			if( w[k] <= 0 )
			{
				w[k] = 0;
				j[k] = 0;
			}
		}
	};

	sortLanes();

	const int sum = w[0] + w[1] + w[2] + w[3];
	if( sum == 0 )
	{
		w[0] = 255;
		j[0] = 0;
		w[1] = w[2] = w[3] = 0;
		j[1] = j[2] = j[3] = 0;
	}
	else if( sum < 255 )
	{
		w[0] += ( 255 - sum );
		sortLanes();
	}
	else if( sum > 255 )
	{
		int excess = sum - 255;
		for( int k = 3; k >= 0 && excess > 0; k-- )
		{
			if( w[k] <= 0 )
			{
				continue;
			}
			const int take = Min( w[k], excess );
			w[k] -= take;
			excess -= take;
			if( w[k] == 0 )
			{
				j[k] = 0;
			}
		}
		sortLanes();
	}

	bool modified = false;
	for( int k = 0; k < 4; k++ )
	{
		color[k] = ( byte )j[k];
		color2[k] = ( byte )w[k];
		if( color[k] != origColor[k] || color2[k] != origWeight[k] )
		{
			modified = true;
		}
	}
	return modified;
}

ID_INLINE void R_BuildSurfaceSkinBounds( const idDrawVert* verts, int numVerts, const idJointMat* invertedDefaultPose, int numJoints, surfaceSkinBounds_t& out )
{
	out.Clear();
	if( verts == NULL || numVerts <= 0 || invertedDefaultPose == NULL || numJoints <= 0 || numJoints > 256 )
	{
		return;
	}

	bool jointMatFinite[256];
	for( int j = 0; j < numJoints; j++ )
	{
		const float* m = invertedDefaultPose[j].ToFloatPtr();
		bool ok = true;
		for( int c = 0; c < JOINTMAT_TYPESIZE; c++ )
		{
			if( !std::isfinite( m[c] ) )
			{
				ok = false;
				break;
			}
		}
		jointMatFinite[j] = ok;
	}

	bool jointUsed[256];
	memset( jointUsed, 0, sizeof( jointUsed ) );
	idBounds staticBounds;
	staticBounds.Clear();
	float maxDistSqr = 0.0f;

	for( int v = 0; v < numVerts; v++ )
	{
		const idDrawVert& dv = verts[v];
		if( !std::isfinite( dv.xyz.x ) || !std::isfinite( dv.xyz.y ) || !std::isfinite( dv.xyz.z ) )
		{
			out.Clear();
			return;
		}
		staticBounds.AddPoint( dv.xyz );

		int weightSum = 0;
		for( int k = 0; k < 4; k++ )
		{
			const int w = dv.color2[k];
			weightSum += w;
			if( w > 0 )
			{
				const int jIdx = dv.color[k];
				if( jIdx >= numJoints || !jointMatFinite[jIdx] )
				{
					out.Clear();
					return;
				}
				jointUsed[jIdx] = true;
				// Vertex position in joint bind space: exact for both rigid MD5 joints and scaled glTF IBMs
				const idVec3 localPos = invertedDefaultPose[jIdx] * idVec4( dv.xyz.x, dv.xyz.y, dv.xyz.z, 1.0f );
				const float dSqr = localPos.LengthSqr();
				if( !std::isfinite( dSqr ) )
				{
					out.Clear();
					return;
				}
				if( dSqr > maxDistSqr )
				{
					maxDistSqr = dSqr;
				}
			}
		}
		if( weightSum != 255 )
		{
			out.Clear();
			return;
		}
	}

	int activeCount = 0;
	for( int j = 0; j < numJoints; j++ )
	{
		if( jointUsed[j] )
		{
			activeCount++;
		}
	}
	if( activeCount == 0 )
	{
		out.Clear();
		return;
	}

	out.joints.SetGranularity( 1 );
	out.joints.SetNum( activeCount );
	int writeIdx = 0;
	for( int j = 0; j < numJoints; j++ )
	{
		if( jointUsed[j] )
		{
			out.joints[writeIdx++] = ( byte )j;
		}
	}

	out.staticBounds = staticBounds;
	out.maxDist = std::sqrt( maxDistSqr );
	out.untrusted = !std::isfinite( out.maxDist );
	if( out.untrusted )
	{
		out.Clear();
	}
}

ID_INLINE bool R_BoundsIsValidFinite( const idBounds& b ) noexcept
{
	return !b.IsCleared() &&
		std::isfinite( b[0][0] ) && std::isfinite( b[0][1] ) && std::isfinite( b[0][2] ) &&
		std::isfinite( b[1][0] ) && std::isfinite( b[1][1] ) && std::isfinite( b[1][2] ) &&
		b[0][0] <= b[1][0] && b[0][1] <= b[1][1] && b[0][2] <= b[1][2];
}

// WP-CQ3: Computes an airtight per-axis local AABB for a skinned surface from its WP-F2 surfaceSkinBounds_t
// and posed entity joints. For each active joint j with linear basis L_j and translation t_j:
// |(L_j * localPos)_r| <= ||row_r(L_j)||_2 * ||localPos||_2 <= ||row_r(L_j)||_2 * ssb->maxDist,
// valid for arbitrary rotation, non-uniform scale, and shear. Returns false if untrusted or non-finite.
ID_INLINE bool R_ComputePosedSurfaceSkinBounds( const surfaceSkinBounds_t* ssb, const idJointMat* entJoints,
												int numModelJoints, int entNumJoints, idBounds& outLocalBounds )
{
	outLocalBounds.Clear();
	if( ssb == NULL || ssb->untrusted || entJoints == NULL || numModelJoints <= 0 || entNumJoints != numModelJoints || ssb->NumJoints() <= 0 )
	{
		return false;
	}

	const float maxDist = ssb->maxDist;
	if( !std::isfinite( maxDist ) || maxDist < 0.0f )
	{
		return false;
	}

	const int numActive = ssb->NumJoints();
	const byte* activeJoints = ssb->JointPtr();
	if( activeJoints == NULL )
	{
		return false;
	}

#if defined( USE_INTRINSICS_SSE )
	const __m128 vMaxDist = _mm_set1_ps( maxDist );
	__m128 minVec = _mm_set1_ps( FLT_MAX );
	__m128 maxVec = _mm_set1_ps( -FLT_MAX );
	__m128 badBits = _mm_setzero_ps();

	for( int k = 0; k < numActive; k++ )
	{
		const int j = ( int )activeJoints[k];
		if( j >= entNumJoints )
		{
			return false;
		}

		const float* m = entJoints[j].ToFloatPtr();
		const __m128 r0 = _mm_loadu_ps( m + 0 );
		const __m128 r1 = _mm_loadu_ps( m + 4 );
		const __m128 r2 = _mm_loadu_ps( m + 8 );

		// Transpose 3x4 -> 4x3 (XYZ lanes hold columns of L_j and translation; W lane is masked out)
		const __m128 t0 = _mm_unpacklo_ps( r0, r1 );							// m00, m10, m01, m11
		const __m128 t1 = _mm_unpackhi_ps( r0, r1 );							// m02, m12, tx,  ty
		const __m128 c0 = _mm_movelh_ps( t0, r2 );								// m00, m10, m20, *
		const __m128 c1 = _mm_shuffle_ps( t0, r2, _MM_SHUFFLE( 3, 1, 3, 2 ) );	// m01, m11, m21, *
		const __m128 c2 = _mm_shuffle_ps( t1, r2, _MM_SHUFFLE( 3, 2, 1, 0 ) );	// m02, m12, m22, *
		const __m128 trans = _mm_shuffle_ps( t1, r2, _MM_SHUFFLE( 3, 3, 3, 2 ) );	// tx,  ty,  tz,  *

		const __m128 lenSqr = _mm_add_ps( _mm_add_ps( _mm_mul_ps( c0, c0 ), _mm_mul_ps( c1, c1 ) ), _mm_mul_ps( c2, c2 ) );
		const __m128 ext = _mm_mul_ps( _mm_sqrt_ps( lenSqr ), vMaxDist );
		const __m128 lo = _mm_sub_ps( trans, ext );
		const __m128 hi = _mm_add_ps( trans, ext );

		// Branchless IEEE-754 NaN/Inf detection: finite x gives (x - x) == +0.0f; Inf/NaN produces non-zero NaN bits
		badBits = _mm_or_ps( badBits, _mm_or_ps( _mm_sub_ps( lo, lo ), _mm_sub_ps( hi, hi ) ) );

		minVec = _mm_min_ps( minVec, lo );
		maxVec = _mm_max_ps( maxVec, hi );
	}

	const __m128i maskXYZ = _mm_set_epi32( 0, -1, -1, -1 );
	const __m128i badInt = _mm_and_si128( _mm_castps_si128( badBits ), maskXYZ );
	if( _mm_movemask_epi8( _mm_cmpeq_epi32( badInt, _mm_setzero_si128() ) ) != 0xFFFF )
	{
		return false;
	}

	alignas( 16 ) float minF[4];
	alignas( 16 ) float maxF[4];
	_mm_store_ps( minF, minVec );
	_mm_store_ps( maxF, maxVec );
	if( minF[0] > maxF[0] || minF[1] > maxF[1] || minF[2] > maxF[2] )
	{
		return false;
	}

	outLocalBounds[0].Set( minF[0], minF[1], minF[2] );
	outLocalBounds[1].Set( maxF[0], maxF[1], maxF[2] );
	return true;
#else
	float minX = FLT_MAX, minY = FLT_MAX, minZ = FLT_MAX;
	float maxX = -FLT_MAX, maxY = -FLT_MAX, maxZ = -FLT_MAX;
	for( int k = 0; k < numActive; k++ )
	{
		const int j = ( int )activeJoints[k];
		if( j >= entNumJoints )
		{
			return false;
		}

		const float* m = entJoints[j].ToFloatPtr();
		const float tx = m[0 * 4 + 3];
		const float ty = m[1 * 4 + 3];
		const float tz = m[2 * 4 + 3];
		const float r0Sqr = m[0 * 4 + 0] * m[0 * 4 + 0] + m[0 * 4 + 1] * m[0 * 4 + 1] + m[0 * 4 + 2] * m[0 * 4 + 2];
		const float r1Sqr = m[1 * 4 + 0] * m[1 * 4 + 0] + m[1 * 4 + 1] * m[1 * 4 + 1] + m[1 * 4 + 2] * m[1 * 4 + 2];
		const float r2Sqr = m[2 * 4 + 0] * m[2 * 4 + 0] + m[2 * 4 + 1] * m[2 * 4 + 1] + m[2 * 4 + 2] * m[2 * 4 + 2];
		if( !std::isfinite( tx ) || !std::isfinite( ty ) || !std::isfinite( tz ) ||
			!std::isfinite( r0Sqr ) || !std::isfinite( r1Sqr ) || !std::isfinite( r2Sqr ) )
		{
			return false;
		}

		const float ex = std::sqrt( r0Sqr ) * maxDist;
		const float ey = std::sqrt( r1Sqr ) * maxDist;
		const float ez = std::sqrt( r2Sqr ) * maxDist;
		const float loX = tx - ex, hiX = tx + ex;
		const float loY = ty - ey, hiY = ty + ey;
		const float loZ = tz - ez, hiZ = tz + ez;
		if( !std::isfinite( loX ) || !std::isfinite( hiX ) ||
			!std::isfinite( loY ) || !std::isfinite( hiY ) ||
			!std::isfinite( loZ ) || !std::isfinite( hiZ ) )
		{
			return false;
		}

		if( loX < minX ) minX = loX;
		if( hiX > maxX ) maxX = hiX;
		if( loY < minY ) minY = loY;
		if( hiY > maxY ) maxY = hiY;
		if( loZ < minZ ) minZ = loZ;
		if( hiZ > maxZ ) maxZ = hiZ;
	}

	if( minX > maxX || minY > maxY || minZ > maxZ )
	{
		return false;
	}

	outLocalBounds[0].Set( minX, minY, minZ );
	outLocalBounds[1].Set( maxX, maxY, maxZ );
	return true;
#endif
}

// Scale-safe whole-skeleton fallback bounds when per-surface surfaceSkinBounds_t is untrusted or unavailable.
// Expands each posed joint's translation by ||row_r(L_j)||_2 * expandDist, falling back to finite entBounds / modelBounds / zero.
ID_INLINE void R_ComputeWholeSkeletonFallbackBounds( const idJointMat* entJoints, int numJoints, float expandDist,
													 const idBounds& entBounds, const idBounds& modelBounds, idBounds& outBounds )
{
	auto fallback = [&]()
	{
		if( R_BoundsIsValidFinite( entBounds ) )
		{
			outBounds = entBounds;
		}
		else if( R_BoundsIsValidFinite( modelBounds ) )
		{
			outBounds = modelBounds;
		}
		else
		{
			outBounds.Zero();
		}
	};

	if( entJoints == NULL || numJoints <= 0 || !std::isfinite( expandDist ) || expandDist < 0.0f )
	{
		fallback();
		return;
	}

#if defined( USE_INTRINSICS_SSE )
	const __m128 vExpand = _mm_set1_ps( expandDist );
	__m128 minVec = _mm_set1_ps( FLT_MAX );
	__m128 maxVec = _mm_set1_ps( -FLT_MAX );
	__m128 badBits = _mm_setzero_ps();

	for( int j = 0; j < numJoints; j++ )
	{
		const float* m = entJoints[j].ToFloatPtr();
		const __m128 r0 = _mm_loadu_ps( m + 0 );
		const __m128 r1 = _mm_loadu_ps( m + 4 );
		const __m128 r2 = _mm_loadu_ps( m + 8 );

		const __m128 t0 = _mm_unpacklo_ps( r0, r1 );							// m00, m10, m01, m11
		const __m128 t1 = _mm_unpackhi_ps( r0, r1 );							// m02, m12, tx,  ty
		const __m128 c0 = _mm_movelh_ps( t0, r2 );								// m00, m10, m20, *
		const __m128 c1 = _mm_shuffle_ps( t0, r2, _MM_SHUFFLE( 3, 1, 3, 2 ) );	// m01, m11, m21, *
		const __m128 c2 = _mm_shuffle_ps( t1, r2, _MM_SHUFFLE( 3, 2, 1, 0 ) );	// m02, m12, m22, *
		const __m128 trans = _mm_shuffle_ps( t1, r2, _MM_SHUFFLE( 3, 3, 3, 2 ) );	// tx,  ty,  tz,  *

		const __m128 lenSqr = _mm_add_ps( _mm_add_ps( _mm_mul_ps( c0, c0 ), _mm_mul_ps( c1, c1 ) ), _mm_mul_ps( c2, c2 ) );
		const __m128 ext = _mm_mul_ps( _mm_sqrt_ps( lenSqr ), vExpand );
		const __m128 lo = _mm_sub_ps( trans, ext );
		const __m128 hi = _mm_add_ps( trans, ext );

		badBits = _mm_or_ps( badBits, _mm_or_ps( _mm_sub_ps( lo, lo ), _mm_sub_ps( hi, hi ) ) );

		minVec = _mm_min_ps( minVec, lo );
		maxVec = _mm_max_ps( maxVec, hi );
	}

	const __m128i maskXYZ = _mm_set_epi32( 0, -1, -1, -1 );
	const __m128i badInt = _mm_and_si128( _mm_castps_si128( badBits ), maskXYZ );
	if( _mm_movemask_epi8( _mm_cmpeq_epi32( badInt, _mm_setzero_si128() ) ) != 0xFFFF )
	{
		fallback();
		return;
	}

	alignas( 16 ) float minF[4];
	alignas( 16 ) float maxF[4];
	_mm_store_ps( minF, minVec );
	_mm_store_ps( maxF, maxVec );
	if( minF[0] > maxF[0] || minF[1] > maxF[1] || minF[2] > maxF[2] )
	{
		fallback();
		return;
	}

	outBounds[0].Set( minF[0], minF[1], minF[2] );
	outBounds[1].Set( maxF[0], maxF[1], maxF[2] );
#else
	float minX = FLT_MAX, minY = FLT_MAX, minZ = FLT_MAX;
	float maxX = -FLT_MAX, maxY = -FLT_MAX, maxZ = -FLT_MAX;
	for( int j = 0; j < numJoints; j++ )
	{
		const float* m = entJoints[j].ToFloatPtr();
		const float tx = m[0 * 4 + 3];
		const float ty = m[1 * 4 + 3];
		const float tz = m[2 * 4 + 3];
		const float r0Sqr = m[0 * 4 + 0] * m[0 * 4 + 0] + m[0 * 4 + 1] * m[0 * 4 + 1] + m[0 * 4 + 2] * m[0 * 4 + 2];
		const float r1Sqr = m[1 * 4 + 0] * m[1 * 4 + 0] + m[1 * 4 + 1] * m[1 * 4 + 1] + m[1 * 4 + 2] * m[1 * 4 + 2];
		const float r2Sqr = m[2 * 4 + 0] * m[2 * 4 + 0] + m[2 * 4 + 1] * m[2 * 4 + 1] + m[2 * 4 + 2] * m[2 * 4 + 2];
		if( !std::isfinite( tx ) || !std::isfinite( ty ) || !std::isfinite( tz ) ||
			!std::isfinite( r0Sqr ) || !std::isfinite( r1Sqr ) || !std::isfinite( r2Sqr ) )
		{
			fallback();
			return;
		}

		const float ex = std::sqrt( r0Sqr ) * expandDist;
		const float ey = std::sqrt( r1Sqr ) * expandDist;
		const float ez = std::sqrt( r2Sqr ) * expandDist;
		const float loX = tx - ex, hiX = tx + ex;
		const float loY = ty - ey, hiY = ty + ey;
		const float loZ = tz - ez, hiZ = tz + ez;
		if( !std::isfinite( loX ) || !std::isfinite( hiX ) ||
			!std::isfinite( loY ) || !std::isfinite( hiY ) ||
			!std::isfinite( loZ ) || !std::isfinite( hiZ ) )
		{
			fallback();
			return;
		}

		if( loX < minX ) minX = loX;
		if( hiX > maxX ) maxX = hiX;
		if( loY < minY ) minY = loY;
		if( hiY > maxY ) maxY = hiY;
		if( loZ < minZ ) minZ = loZ;
		if( hiZ > maxZ ) maxZ = hiZ;
	}

	if( minX > maxX || minY > maxY || minZ > maxZ )
	{
		fallback();
		return;
	}

	outBounds[0].Set( minX, minY, minZ );
	outBounds[1].Set( maxX, maxY, maxZ );
#endif
}

// Collapses a Cleared() dynamic model bounds to a finite zero-volume center point so callers such as
// idBounds::FromTransformedBounds never invert [+1e30, -1e30] into [-1e30, +1e30].
ID_INLINE void R_CollapseEmptyDynamicModelBounds( const idBounds& entBounds, const idJointMat* entJoints, int entNumJoints,
												  const idBounds& refModelBounds, idBounds& ioBounds )
{
	if( !ioBounds.IsCleared() )
	{
		return;
	}

	auto vecFinite = []( const idVec3& v ) noexcept -> bool
	{
		return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
	};

	idVec3 c = vec3_origin;
	if( R_BoundsIsValidFinite( entBounds ) )
	{
		const idVec3 candidate = entBounds.GetCenter();
		if( vecFinite( candidate ) )
		{
			c = candidate;
			ioBounds[0] = c;
			ioBounds[1] = c;
			return;
		}
	}
	if( entJoints != NULL && entNumJoints > 0 )
	{
		const idVec3 candidate = entJoints[0].GetTranslation();
		if( vecFinite( candidate ) )
		{
			c = candidate;
			ioBounds[0] = c;
			ioBounds[1] = c;
			return;
		}
	}
	if( R_BoundsIsValidFinite( refModelBounds ) )
	{
		const idVec3 candidate = refModelBounds.GetCenter();
		if( vecFinite( candidate ) )
		{
			c = candidate;
			ioBounds[0] = c;
			ioBounds[1] = c;
			return;
		}
	}

	ioBounds[0] = c;
	ioBounds[1] = c;
}

// Dev-only WP-F2 audit helper implemented in Model_md5.cpp and invoked by ModelManager.cpp
#if !defined( DMAP ) && !defined( ID_RETAIL )
void R_AuditSkinnedSurfaceVerts( const char* modelName, int surfIdx, const idDrawVert* verts, int numVerts,
								 const idJointMat* invPose, const idJointMat* posedJoints, const idJointMat* skinMats,
								 int numJoints, const surfaceSkinBounds_t* ssb,
								 int& outVerts, int& outViolations, int& outUntrusted, int& maxLogRemaining );
#endif


#if !defined( DMAP )

/*
===============================================================================

	MD5 animated model

===============================================================================
*/

class idMD5Mesh
{
	friend class				idRenderModelMD5;
	friend class				idRenderModelGLTF;

public:
	idMD5Mesh();
	~idMD5Mesh();

	void						ParseMesh( idLexer& parser, int numJoints, const idJointMat* joints );

	int							NumVerts() const
	{
		return numVerts;
	}
	int							NumTris() const
	{
		return numTris;
	}

	void						UpdateSurface( const struct renderEntity_s* ent, const idJointMat* joints,
			const idJointMat* entJointsInverted, int numJoints, modelSurface_t* surf, const idBounds* precomputedBounds = NULL );
	void						CalculateBounds( const idJointMat* entJoints, idBounds& bounds ) const;
	int							NearestJoint( int a, int b, int c ) const;

private:
	const idMaterial* 			shader;				// material applied to mesh
	int							numVerts;			// number of vertices
	int							numTris;			// number of triangles
	byte* 						meshJoints;			// the joints used by this mesh
	int							numMeshJoints;		// number of mesh joints
	float						maxJointVertDist;	// maximum distance a vertex is separated from a joint
	deformInfo_t* 				deformInfo;			// used to create srfTriangles_t from base frames and new vertexes
	int							surfaceNum;			// number of the static surface created for this mesh
};

class idRenderModelMD5 : public idRenderModelStatic
{
	friend class				idRenderModelGLTF;
public:
	idRenderModelMD5();
	virtual						~idRenderModelMD5() override;

	void				InitFromFile( const char* fileName, const idImportOptions* options ) override;
	bool				LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp ) override;
	void				WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp = NULL ) const override;
	bool				WriteBinaryModelWithLength( idFile* file, ID_TIME_T sourceTimeStamp, uint64 sourceLength ) const override;
	dynamicModel_t		IsDynamicModel() const override;
	idBounds			Bounds( const struct renderEntity_s* ent ) const override;
	void				Print() const override;
	void				List() const override;
	void				TouchData() override;
	void				PurgeModel() override;
	void				LoadModel() override;
	void				CreateBuffers( nvrhi::ICommandList* commandList ) override;
	void				FreeVertexCache() override;
	int					Memory() const override;
	idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel ) override;
	int					NumJoints() const override;
	const idMD5Joint* 	GetJoints() const override;
	jointHandle_t		GetJointHandle( const char* name ) const override;
	const char* 		GetJointName( jointHandle_t handle ) const override;
	const idJointQuat* 	GetDefaultPose() const override;
	int					NearestJoint( int surfaceNum, int a, int b, int c ) const override;
	int					NumRtSkinSurfaces() const override;
	bool				GetRtSkinSurface( int index, rtSkinSurface_t& out ) const override;
	const idJointMat*	GetInvertedDefaultPose() const override;
	bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const override;
	int					NumTraceSurfaces() const override;
	bool				GetTraceSurface( int surfaceNum, traceSurface_t& out ) const override;

	bool				SupportsBinaryModel() override
	{
		return true;
	}

	// Index corresponds to surf->id (mesh index); maxDist is exact unpadded joint-local distance
	// (callers such as WP-CQ3 TraceSurfaceBounds add any desired float slack).
	const surfaceSkinBounds_t*	GetSurfaceSkinBounds( int index ) const
	{
		return ( !purged && index >= 0 && index < surfaceSkinBounds.Num() ) ? &surfaceSkinBounds[index] : NULL;
	}
	int							NumSurfaceSkinBounds() const
	{
		return purged ? 0 : surfaceSkinBounds.Num();
	}

#if !defined( ID_RETAIL )
	void						AuditSkinnedInvariants( int& outSurfaces, int& outVerts, int& outViolations, int& outUntrusted, int& maxLogRemaining ) const;
#endif

	// RB begin
	void				ExportOBJ( idFile* objFile, idFile* mtlFile, ID_TIME_T* _timeStamp = NULL ) override;
	// RB end

private:
	idSlabOrList<idMD5Joint, TAG_MODEL>		joints;
	idSlabOrList<idJointQuat, TAG_MODEL>	defaultPose;
	idSlabOrList<idJointMat, TAG_MODEL>		invertedDefaultPose;
	idSlabOrList<idMD5Mesh, TAG_MODEL>		meshes;
	idSlabOrList<surfaceSkinBounds_t, TAG_MODEL>	surfaceSkinBounds;

	// WP-BC3: single-slab deformInfo_t pool (+ aligned tail for pooled joints/meshes/skinBounds)
	deformInfo_t*							binaryDeformPool;
	int										binaryDeformPoolCount;
	size_t									binaryDeformPoolBytes;
	idMD5Joint*								binaryJointsPool;
	int										binaryJointsPoolCount;
	idMD5Mesh*								binaryMeshesPool;
	int										binaryMeshesPoolCount;
	surfaceSkinBounds_t*					binarySkinBoundsPool;
	int										binarySkinBoundsPoolCount;

	bool						IsBinaryPooledDeform( const deformInfo_t* deform ) const
	{
		if( binaryDeformPool == NULL || binaryDeformPoolCount <= 0 || deform == NULL )
		{
			return false;
		}
		const uintptr_t p = reinterpret_cast<uintptr_t>( deform );
		const uintptr_t begin = reinterpret_cast<uintptr_t>( binaryDeformPool );
		const uintptr_t end = begin + ( size_t )binaryDeformPoolCount * sizeof( deformInfo_t );
		return ( p >= begin && p < end );
	}
	bool						LoadUbcBmd5Model( idFile* file, const ID_TIME_T sourceTimeStamp );

	void						ClearMD5Data();
	void						BuildSurfaceSkinBounds();
	void						DrawJoints( const renderEntity_t* ent, const viewDef_t* view ) const;
	void						ParseJoint( idLexer& parser, idMD5Joint* joint, idJointQuat* defaultPose );
};

/*
===============================================================================

	MD3 animated model

===============================================================================
*/

struct md3Header_s;
struct md3Surface_s;

class idRenderModelMD3 : public idRenderModelStatic
{
public:
	idRenderModelMD3();

	virtual void				InitFromFile( const char* fileName, const idImportOptions* options );
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
	{
		( void )surfaceNum;
		( void )ent;
		outLocalBounds.Clear();
		return false;
	}

	// WP-E1 (Wave 2C): MD3 reuses shader parms 8..11 for its own animation, not for the emissive dials
	virtual bool				UsesLegacyModelParms() const override { return true; }

private:
	int							index;			// model = tr.models[model->index]
	int							dataSize;		// just for listing purposes
	struct md3Header_s* 		md3;			// only if type == MOD_MESH
	int							numLods;
	idList<const idMaterial*>	shaders;		// DG: md3Shader_t::shaderIndex indexes into this array

	void						LerpMeshVertexes( srfTriangles_t* tri, const struct md3Surface_s* surf, const float backlerp, const int frame, const int oldframe ) const;
};

/*
===============================================================================

	Liquid model

===============================================================================
*/

class idRenderModelLiquid : public idRenderModelStatic
{
public:
	idRenderModelLiquid();

	virtual void				InitFromFile( const char* fileName, nvrhi::ICommandList* commandList, const idImportOptions* options );
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
	{
		( void )surfaceNum;
		( void )ent;
		outLocalBounds.Clear();
		return false;
	}
	virtual void				CreateBuffers( nvrhi::ICommandList* commandList );

	virtual void				Reset();
	void						IntersectBounds( const idBounds& bounds, float displacement );

private:
	modelSurface_t				GenerateSurface( float lerp );
	void						WaterDrop( int x, int y, float* page );
	void						Update();

	int							verts_x;
	int							verts_y;
	float						scale_x;
	float						scale_y;
	int							time;
	int							liquid_type;
	int							update_tics;
	int							seed;

	idRandom					random;

	const idMaterial* 			shader;
	deformInfo_t* 				deformInfo;		// used to create srfTriangles_t from base frames
	// and new vertexes

	float						density;
	float						drop_height;
	int							drop_radius;
	float						drop_delay;

	idList<float, TAG_MODEL>	pages;
	float* 						page1;
	float* 						page2;

	idList<idDrawVert, TAG_MODEL>	verts;

	int							nextDropTime;

};

/*
===============================================================================

	PRT model

===============================================================================
*/

class idRenderModelPrt : public idRenderModelStatic
{
public:
	idRenderModelPrt();

	virtual void				InitFromFile( const char* fileName, const idImportOptions* options );
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual void				TouchData();
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
	{
		( void )surfaceNum;
		( void )ent;
		outLocalBounds.Clear();
		return false;
	}
	virtual float				DepthHack() const;
	virtual int					Memory() const;

	// with the addModels2 arrangement we could have light accepting and
	// shadowing dynamic models, but the original game never did
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return false;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return false;
	};

private:
	const idDeclParticle* 		particleSystem;
};

/*
===============================================================================

	Beam model

===============================================================================
*/

class idRenderModelBeam : public idRenderModelStatic
{
public:
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual bool				IsLoaded() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
	{
		( void )surfaceNum;
		( void )ent;
		outLocalBounds.Clear();
		return false;
	}

	// with the addModels2 arrangement we could have light accepting and
	// shadowing dynamic models, but the original game never did
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return false;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return false;
	};

	// WP-E1 (Wave 2C): the beam builds its quads with the parms it needs, not the emissive dials
	virtual bool				UsesLegacyModelParms() const override { return true; }
};

/*
===============================================================================

	Beam model

===============================================================================
*/
#define MAX_TRAIL_PTS	20

struct Trail_t
{
	int							lastUpdateTime;
	int							duration;

	idVec3						pts[MAX_TRAIL_PTS];
	int							numPoints;
};

class idRenderModelTrail : public idRenderModelStatic
{
	idList<Trail_t, TAG_MODEL>	trails;
	int							numActive;
	idBounds					trailBounds;

public:
	idRenderModelTrail();

	virtual dynamicModel_t		IsDynamicModel() const;
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual bool				IsLoaded() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
	{
		( void )surfaceNum;
		( void )ent;
		outLocalBounds.Clear();
		return false;
	}

	// with the addModels2 arrangement we could have light accepting and
	// shadowing dynamic models, but the original game never did
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return false;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return false;
	};

	int							NewTrail( idVec3 pt, int duration );
	void						UpdateTrail( int index, idVec3 pt );
	void						DrawTrail( int index, const struct renderEntity_s* ent, srfTriangles_t* tri, float globalAlpha );
};

/*
===============================================================================

	Lightning model

===============================================================================
*/

class idRenderModelLightning : public idRenderModelStatic
{
public:
	virtual dynamicModel_t		IsDynamicModel() const;
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual bool				IsLoaded() const;
	virtual idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
	{
		( void )surfaceNum;
		( void )ent;
		outLocalBounds.Clear();
		return false;
	}

	// with the addModels2 arrangement we could have light accepting and
	// shadowing dynamic models, but the original game never did
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return false;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return false;
	};
};

/*
================================================================================

	idRenderModelSprite

================================================================================
*/
class idRenderModelSprite : public idRenderModelStatic
{
public:
	virtual	dynamicModel_t		IsDynamicModel() const;
	virtual bool				SupportsBinaryModel()
	{
		return false;
	}
	virtual	bool				IsLoaded() const;
	virtual	idRenderModel* 		InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel );
	virtual	idBounds			Bounds( const struct renderEntity_s* ent ) const;
	virtual bool				TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const
	{
		( void )surfaceNum;
		( void )ent;
		outLocalBounds.Clear();
		return false;
	}

	// with the addModels2 arrangement we could have light accepting and
	// shadowing dynamic models, but the original game never did
	virtual bool				ModelHasDrawingSurfaces() const
	{
		return true;
	};
	virtual bool				ModelHasInteractingSurfaces() const
	{
		return false;
	};
	virtual bool				ModelHasShadowCastingSurfaces() const
	{
		return false;
	};
};

#endif // #if !defined( DMAP )

#endif /* !__MODEL_LOCAL_H__ */
