/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2016 Kot in Action Creative Artel
Copyright (C) 2012-2024 Robert Beckebans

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

#include "precompiled.h"
#pragma hdrstop


#include "RenderCommon.h"
#include "Model_local.h"

idCVar idRenderModelStatic::r_mergeModelSurfaces( "r_mergeModelSurfaces", "1", CVAR_BOOL | CVAR_RENDERER, "combine model surfaces with the same material" );
idCVar idRenderModelStatic::r_slopVertex( "r_slopVertex", "0.01", CVAR_RENDERER, "merge xyz coordinates this far apart" );
idCVar idRenderModelStatic::r_slopTexCoord( "r_slopTexCoord", "0.001", CVAR_RENDERER, "merge texture coordinates this far apart" );
idCVar idRenderModelStatic::r_slopNormal( "r_slopNormal", "0.02", CVAR_RENDERER, "merge normals that dot less than this" );

static const byte BRM_VERSION_BFG = 108;
static const byte BRM_VERSION_MOC_DATA = 110;
//puncho - F-PIXEL-ORBS: a cache written before the glTF fill carries garbage vertex colours; 111 rejects it so it rebuilds from source
static const byte BRM_VERSION_GLTF_FILL = 111;
// WP-G1: srfTriangles_t::isAutoChunked is serialized; older caches are rejected and rebuilt from source
static const byte BRM_VERSION_AUTO_CHUNK = 112;
static const byte BRM_VERSION = BRM_VERSION_AUTO_CHUNK;

static const unsigned int BRM_MAGIC_BFG = ( 'B' << 24 ) | ( 'R' << 16 ) | ( 'M' << 8 ) | BRM_VERSION_BFG;
static const unsigned int BRM_MAGIC = ( 'B' << 24 ) | ( 'R' << 16 ) | ( 'M' << 8 ) | BRM_VERSION;

/*
================
idRenderModelStatic::idRenderModelStatic
================
*/
idRenderModelStatic::idRenderModelStatic()
{
	memset( lodModels, 0, sizeof( lodModels ) );
	name = "<undefined>";
	bounds.Clear();
	lastModifiedFrame = 0;
	lastArchivedFrame = 0;
	overlaysAdded = 0;
	isStaticWorldModel = false;
	defaulted = false;
	purged = false;
	fastLoad = false;
	reloadable = true;
	levelLoadReferenced = false;
	hasDrawingSurfaces = true;
	hasInteractingSurfaces = true;
	hasShadowCastingSurfaces = true;
	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	timeStamp = 0;
	declTimeStamp = 0;
	numInvertedJoints = 0;
	jointsInverted = NULL;
	jointsInvertedBuffer = 0;
	ssrRtModelId = 0;
	ssrRtGeomGen = 0;
	ssrRtCached = false;
}

/*
================
idRenderModelStatic::~idRenderModelStatic
================
*/
idRenderModelStatic::~idRenderModelStatic()
{
	PurgeModel();
}

/*
==============
idRenderModelStatic::Print
==============
*/
void idRenderModelStatic::Print() const
{
	common->Printf( "%s\n", name.c_str() );
	common->Printf( "Static model.\n" );
	common->Printf( "bounds: (%f %f %f) to (%f %f %f)\n",
					bounds[0][0], bounds[0][1], bounds[0][2],
					bounds[1][0], bounds[1][1], bounds[1][2] );

	common->Printf( "    verts  tris material\n" );
	for( int i = 0; i < NumSurfaces(); i++ )
	{
		const modelSurface_t*	surf = Surface( i );

		srfTriangles_t* tri = surf->geometry;
		const idMaterial* material = surf->shader;

		if( !tri )
		{
			common->Printf( "%2i: %s, NULL surface geometry\n", i, material->GetName() );
			continue;
		}

		common->Printf( "%2i: %5i %5i %s", i, tri->numVerts, tri->numIndexes / 3, material->GetName() );
		if( tri->generateNormals )
		{
			common->Printf( " (smoothed)\n" );
		}
		else
		{
			common->Printf( "\n" );
		}
	}
}

/*
==============
idRenderModelStatic::Memory
==============
*/
int idRenderModelStatic::Memory() const
{
	int	totalBytes = 0;

	totalBytes += sizeof( *this );
	totalBytes += name.DynamicMemoryUsed();
	totalBytes += surfaces.MemoryUsed();

	for( int j = 0; j < NumSurfaces(); j++ )
	{
		const modelSurface_t*	surf = Surface( j );
		if( !surf->geometry )
		{
			continue;
		}
		totalBytes += R_TriSurfMemory( surf->geometry );
	}

	return totalBytes;
}

/*
==============
idRenderModelStatic::List
==============
*/
void idRenderModelStatic::List() const
{
	int	totalTris = 0;
	int	totalVerts = 0;
	int	totalBytes = 0;

	totalBytes = Memory();

	char	closed = 'C';
	for( int j = 0; j < NumSurfaces(); j++ )
	{
		const modelSurface_t*	surf = Surface( j );
		if( !surf->geometry )
		{
			continue;
		}
		if( !surf->geometry->perfectHull )
		{
			closed = ' ';
		}
		totalTris += surf->geometry->numIndexes / 3;
		totalVerts += surf->geometry->numVerts;
	}
	common->Printf( "%c%4ik %3i %4i %4i '%s'", closed, totalBytes / 1024, NumSurfaces(), totalVerts, totalTris, Name() );

	if( IsDynamicModel() == DM_CACHED )
	{
		common->Printf( " (DM_CACHED)" );
	}
	if( IsDynamicModel() == DM_CONTINUOUS )
	{
		common->Printf( " (DM_CONTINUOUS)" );
	}
	if( defaulted )
	{
		common->Printf( " (DEFAULTED)" );
	}
	if( bounds[0][0] >= bounds[1][0] )
	{
		common->Printf( " (EMPTY BOUNDS)" );
	}
	if( bounds[1][0] - bounds[0][0] > 100000 )
	{
		common->Printf( " (HUGE BOUNDS)" );
	}

	common->Printf( "\n" );
}

/*
================
idRenderModelStatic::IsDefaultModel
================
*/
bool idRenderModelStatic::IsDefaultModel() const
{
	return defaulted;
}

/*
================
AddCubeFace
================
*/
static void AddCubeFace( srfTriangles_t* tri, idVec3 v1, idVec3 v2, idVec3 v3, idVec3 v4 )
{
	tri->verts[tri->numVerts + 0].Clear();
	tri->verts[tri->numVerts + 0].xyz = v1 * 8;
	tri->verts[tri->numVerts + 0].SetTexCoord( 0, 0 );

	tri->verts[tri->numVerts + 1].Clear();
	tri->verts[tri->numVerts + 1].xyz = v2 * 8;
	tri->verts[tri->numVerts + 1].SetTexCoord( 1, 0 );

	tri->verts[tri->numVerts + 2].Clear();
	tri->verts[tri->numVerts + 2].xyz = v3 * 8;
	tri->verts[tri->numVerts + 2].SetTexCoord( 1, 1 );

	tri->verts[tri->numVerts + 3].Clear();
	tri->verts[tri->numVerts + 3].xyz = v4 * 8;
	tri->verts[tri->numVerts + 3].SetTexCoord( 0, 1 );

	tri->indexes[tri->numIndexes + 0] = tri->numVerts + 0;
	tri->indexes[tri->numIndexes + 1] = tri->numVerts + 1;
	tri->indexes[tri->numIndexes + 2] = tri->numVerts + 2;
	tri->indexes[tri->numIndexes + 3] = tri->numVerts + 0;
	tri->indexes[tri->numIndexes + 4] = tri->numVerts + 2;
	tri->indexes[tri->numIndexes + 5] = tri->numVerts + 3;

	tri->numVerts += 4;
	tri->numIndexes += 6;
}

/*
================
idRenderModelStatic::MakeDefaultModel
================
*/
void idRenderModelStatic::MakeDefaultModel()
{

	defaulted = true;

	// throw out any surfaces we already have
	PurgeModel();

	// create one new surface
	modelSurface_t	surf;

	srfTriangles_t* tri = R_AllocStaticTriSurf();

#if defined( DMAP )
	surf.shader = declManager->FindMaterial( "_default", false );
#else
	surf.shader = tr.defaultMaterial;
#endif
	surf.geometry = tri;

	R_AllocStaticTriSurfVerts( tri, 24 );
	R_AllocStaticTriSurfIndexes( tri, 36 );

	AddCubeFace( tri, idVec3( -1, 1, 1 ), idVec3( 1, 1, 1 ), idVec3( 1, -1, 1 ), idVec3( -1, -1, 1 ) );
	AddCubeFace( tri, idVec3( -1, 1, -1 ), idVec3( -1, -1, -1 ), idVec3( 1, -1, -1 ), idVec3( 1, 1, -1 ) );

	AddCubeFace( tri, idVec3( 1, -1, 1 ), idVec3( 1, 1, 1 ), idVec3( 1, 1, -1 ), idVec3( 1, -1, -1 ) );
	AddCubeFace( tri, idVec3( -1, -1, 1 ), idVec3( -1, -1, -1 ), idVec3( -1, 1, -1 ), idVec3( -1, 1, 1 ) );

	AddCubeFace( tri, idVec3( -1, -1, 1 ), idVec3( 1, -1, 1 ), idVec3( 1, -1, -1 ), idVec3( -1, -1, -1 ) );
	AddCubeFace( tri, idVec3( -1, 1, 1 ), idVec3( -1, 1, -1 ), idVec3( 1, 1, -1 ), idVec3( 1, 1, 1 ) );

	tri->generateNormals = true;

	AddSurface( surf );
	FinishSurfaces( false );
}

/*
================
idRenderModelStatic::PartialInitFromFile
================
*/
void idRenderModelStatic::PartialInitFromFile( const char* fileName )
{
	fastLoad = true;
	InitFromFile( fileName, nullptr );
}

/*
================
idRenderModelStatic::InitFromFile
================
*/
void idRenderModelStatic::InitFromFile( const char* fileName, const idImportOptions* options )
{
	bool loaded;
	idStr extension;

	InitEmpty( fileName );

	ID_TIME_T sourceTimeStamp;

	name.ExtractFileExtension( extension );
	if( extension.Icmp( "glb" ) == 0 || extension.Icmp( "gltf" ) == 0 )
	{
		loaded = false;
		reloadable = true;
	}
	else if( extension.Icmp( "ase" ) == 0 )
	{
		loaded		= LoadASE( name, &sourceTimeStamp );
		reloadable	= true;
	}
	else if( extension.Icmp( "obj" ) == 0 )
	{
		loaded		= LoadOBJ( name, &sourceTimeStamp );
		reloadable	= true;
	}
	// RB end
	else if( extension.Icmp( "lwo" ) == 0 )
	{
		loaded		= LoadLWO( name, &sourceTimeStamp );
		reloadable	= true;
	}
	else if( extension.Icmp( "ma" ) == 0 )
	{
		loaded		= LoadMA( name, &sourceTimeStamp );
		reloadable	= true;
	}
	else
	{
		common->Warning( "idRenderModelStatic::InitFromFile: unknown type for model: \'%s\'", name.c_str() );
		loaded		= false;
	}

	if( !loaded )
	{
		common->Warning( "Couldn't load model: '%s'", name.c_str() );
		MakeDefaultModel();
		return;
	}

	// it is now available for use
	purged = false;

	// RB: this is 1.1.2016 10:00 AM
	// a useful tool for this is https://www.unixtime.de/
	const ID_TIME_T min2016 = 1451638800;

	bool useMikktspace = false;
	if( sourceTimeStamp > min2016 )
	{
		// HACK: assume this is a newer asset not by id Software and its normalmaps are baked using the mikktspace standard
		useMikktspace = true;
	}

	// create the bounds for culling and dynamic surface creation
	FinishSurfaces( useMikktspace );
}

/*
========================
idRenderModelStatic::LoadBinaryModel
========================
*/
bool idRenderModelStatic::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStampUnused )
{
	if( file == NULL )
	{
		return false;
	}

	struct staticBinaryFields_t
	{
		idStr		name;
		idStr		declModelDefName;
		idBounds	bounds;
		ID_TIME_T	timeStamp;
		ID_TIME_T	declTimeStamp;
		int			overlaysAdded;
		int			lastModifiedFrame;
		int			lastArchivedFrame;
		bool		isStaticWorldModel;
		bool		defaulted;
		bool		purged;
		bool		fastLoad;
		bool		reloadable;
		bool		levelLoadReferenced;
		bool		hasDrawingSurfaces;
		bool		hasInteractingSurfaces;
		bool		hasShadowCastingSurfaces;
		bool		hasOccluderSurfaces;
		bool		hasShadowProxySurfaces;
	};
	const staticBinaryFields_t before =
	{
		name, declModelDefName, bounds, timeStamp, declTimeStamp,
		overlaysAdded, lastModifiedFrame, lastArchivedFrame,
		isStaticWorldModel, defaulted, purged, fastLoad, reloadable,
		levelLoadReferenced, hasDrawingSurfaces, hasInteractingSurfaces,
		hasShadowCastingSurfaces, hasOccluderSurfaces, hasShadowProxySurfaces
	};
	auto restoreBefore = [&]()
	{
		name = before.name;
		declModelDefName = before.declModelDefName;
		bounds = before.bounds;
		timeStamp = before.timeStamp;
		declTimeStamp = before.declTimeStamp;
		overlaysAdded = before.overlaysAdded;
		lastModifiedFrame = before.lastModifiedFrame;
		lastArchivedFrame = before.lastArchivedFrame;
		isStaticWorldModel = before.isStaticWorldModel;
		defaulted = before.defaulted;
		purged = before.purged;
		fastLoad = before.fastLoad;
		reloadable = before.reloadable;
		levelLoadReferenced = before.levelLoadReferenced;
		hasDrawingSurfaces = before.hasDrawingSurfaces;
		hasInteractingSurfaces = before.hasInteractingSurfaces;
		hasShadowCastingSurfaces = before.hasShadowCastingSurfaces;
		hasOccluderSurfaces = before.hasOccluderSurfaces;
		hasShadowProxySurfaces = before.hasShadowProxySurfaces;
	};

	unsigned int magic = 0;
	if( file->ReadBig( magic ) != sizeof( magic ) )
	{
		return false;
	}
	if( magic != BRM_MAGIC_BFG && magic != BRM_MAGIC )
	{
		return false;
	}

	if( CacheFile_BytesLeft( file ) < ( int64 )sizeof( timeStamp ) )
	{
		common->Warning( "binary model %s: cut short in its header: the cache is not used", file->GetName() );
		return false;
	}
	file->ReadBig( timeStamp );

	// RB: source might be from .resources, so we ignore the time stamp and assume a release build
	if( !fileSystem->InProductionMode() && ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( sourceTimeStamp != 0 ) && ( sourceTimeStamp != timeStamp ) )
	{
		restoreBefore();
		return false;
	}
	// RB end

	common->UpdateLevelLoadPacifier();

	// P2-1: validate every count and index against remaining bytes and hard limits before allocating or reading
	const int MAX_SURFACES = 1 << 16;
	const int MAX_VERTS = 1 << 24;
	const int MAX_INDEXES = 1 << 26;
	const int MAX_NAME = 1024;
	auto readBool = [&]( bool& out ) -> bool
	{
		byte b = 0;
		if( CacheFile_BytesLeft( file ) < 1 || file->Read( &b, 1 ) != 1 || b > 1 )
		{
			return false;
		}
		out = ( b != 0 );
		return true;
	};
	auto readSurfaces = [&]() -> const char*
	{
		int numSurfaces = 0;
		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its surfaces";
		}
		file->ReadBig( numSurfaces );
		if( !CacheFile_Fits( file, numSurfaces, 9, MAX_SURFACES ) )
		{
			return "a surface count out of range";
		}
		surfaces.SetNum( numSurfaces );
		for( int i = 0; i < surfaces.Num(); i++ )
		{
			surfaces[i].geometry = NULL;
			surfaces[i].shader = NULL;
		}
		for( int i = 0; i < surfaces.Num(); i++ )
		{
			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( surfaces[i].id );
			idStr materialName;
			if( !CacheFile_ReadString( file, materialName, MAX_NAME ) )
			{
				return "a material name out of range";
			}
			surfaces[i].shader = materialName.IsEmpty() ? NULL : declManager->FindMaterial( materialName );

			bool isGeometry = false;
			if( !readBool( isGeometry ) )
			{
				return "a surface's geometry flag is not 0 or 1";
			}
			if( !isGeometry )
			{
				continue;
			}

			surfaces[i].geometry = R_AllocStaticTriSurf();
			srfTriangles_t& tri = *surfaces[i].geometry;

			const int64 headerBytes = 24 + ( magic == BRM_MAGIC_BFG ? 4 + 4 : 5 ) + 8;
			if( CacheFile_BytesLeft( file ) < headerBytes )
			{
				return "cut short in a surface's header";
			}
			file->ReadVec3( tri.bounds[0] );
			file->ReadVec3( tri.bounds[1] );

			if( magic == BRM_MAGIC_BFG )
			{
				int ambientViewCount = 0;
				file->ReadBig( ambientViewCount );
			}
			if( !readBool( tri.generateNormals ) || !readBool( tri.tangentsCalculated ) || !readBool( tri.perfectHull ) || !readBool( tri.referencedIndexes ) )
			{
				return "a surface flag is not 0 or 1";
			}
			// WP-G1: isAutoChunked was added after BRM_MAGIC_BFG; old v108 caches have none
			tri.isAutoChunked = false;
			if( magic != BRM_MAGIC_BFG && !readBool( tri.isAutoChunked ) )
			{
				return "a surface flag is not 0 or 1";
			}

			int numInFile = 0;
			file->ReadBig( tri.numVerts );
			file->ReadBig( numInFile );
			if( tri.numVerts < 0 || tri.numVerts > MAX_VERTS || ( numInFile != 0 && numInFile != tri.numVerts ) )
			{
				return "a vertex count out of range";
			}
			tri.verts = NULL;
			if( numInFile > 0 )
			{
				if( !CacheFile_Fits( file, tri.numVerts, 32, MAX_VERTS ) )
				{
					return "more vertices than bytes";
				}
				R_AllocStaticTriSurfVerts( &tri, tri.numVerts );
				assert( tri.verts != NULL );
				for( int j = 0; j < tri.numVerts; j++ )
				{
					file->ReadVec3( tri.verts[j].xyz );
					file->ReadBigArray( tri.verts[j].st, 2 );
					file->ReadBigArray( tri.verts[j].normal, 4 );
					file->ReadBigArray( tri.verts[j].tangent, 4 );
					file->ReadBigArray( tri.verts[j].color, sizeof( tri.verts[j].color ) / sizeof( tri.verts[j].color[0] ) );
					file->ReadBigArray( tri.verts[j].color2, sizeof( tri.verts[j].color2 ) / sizeof( tri.verts[j].color2[0] ) );
				}
			}

			const int vertBound = ( tri.verts != NULL ) ? tri.numVerts : 0;
			bool isBfgShadowOnly = false;
			if( magic == BRM_MAGIC_BFG )
			{
				// jmarshall - keep compatibility.
				int numShadowVerts = 0;
				if( CacheFile_BytesLeft( file ) < 4 )
				{
					return "cut short in a surface";
				}
				file->ReadBig( numShadowVerts );
				if( !CacheFile_Fits( file, numShadowVerts, 16, MAX_VERTS ) )
				{
					return "a shadow vertex count out of range";
				}
				for( int j = 0; j < numShadowVerts; j++ )
				{
					idVec4 stub;
					file->ReadVec4( stub );
				}
				isBfgShadowOnly = ( tri.verts == NULL && numShadowVerts > 0 );
				// jmarshall end
			}

			auto readIndexes = [&]( triIndex_t* list, int count, int below ) -> bool
			{
				file->ReadBigArray( list, count );
				for( int j = 0; j < count; j++ )
				{
					if( ( int )list[j] >= below )
					{
						return false;
					}
				}
				return true;
			};

			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( tri.numIndexes );
			tri.indexes = NULL;
			tri.silIndexes = NULL;
			if( !CacheFile_Fits( file, tri.numIndexes, sizeof( triIndex_t ), MAX_INDEXES ) || ( tri.numIndexes % 3 ) != 0 )
			{
				return "an index count out of range";
			}
			const int fileNumIndexes = tri.numIndexes;
			if( isBfgShadowOnly )
			{
				// Stock Doom 3 BFG _prelight_* shadow-only surfaces discard their shadow vertices above
				// (and some retail BFG mp maps contain an off-by-one cap index == numShadowVerts); skip
				// the dead shadow-volume index payload without allocating GPU buffers or leaving
				// tri.numVerts > 0 with tri.verts == NULL.
				for( int j = 0; j < fileNumIndexes; j++ )
				{
					triIndex_t stub;
					file->ReadBig( stub );
				}
				tri.numIndexes = 0;
				tri.numVerts = 0;
			}
			else if( tri.numIndexes > 0 )
			{
				R_AllocStaticTriSurfIndexes( &tri, tri.numIndexes );
				if( !readIndexes( tri.indexes, tri.numIndexes, vertBound ) )
				{
					return "an index past the vertices";
				}
			}
			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( numInFile );
			if( numInFile != 0 && numInFile != fileNumIndexes )
			{
				return "a silhouette index count out of range";
			}
			if( numInFile > 0 )
			{
				if( isBfgShadowOnly )
				{
					return "a silhouette index past the vertices";
				}
				if( !CacheFile_Fits( file, tri.numIndexes, sizeof( triIndex_t ), MAX_INDEXES ) )
				{
					return "more silhouette indexes than bytes";
				}
				R_AllocStaticTriSurfSilIndexes( &tri, tri.numIndexes );
				if( !readIndexes( tri.silIndexes, tri.numIndexes, vertBound ) )
				{
					return "a silhouette index past the vertices";
				}
			}

			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( tri.numMirroredVerts );
			tri.mirroredVerts = NULL;
			if( !CacheFile_Fits( file, tri.numMirroredVerts, sizeof( int ), tri.numVerts ) )
			{
				return "a mirrored vertex count out of range";
			}
			if( tri.numMirroredVerts > 0 )
			{
				R_AllocStaticTriSurfMirroredVerts( &tri, tri.numMirroredVerts );
				file->ReadBigArray( tri.mirroredVerts, tri.numMirroredVerts );
				for( int j = 0; j < tri.numMirroredVerts; j++ )
				{
					if( tri.mirroredVerts[j] < 0 || tri.mirroredVerts[j] >= tri.numVerts )
					{
						return "a mirrored vertex out of range";
					}
				}
			}

			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( tri.numDupVerts );
			tri.dupVerts = NULL;
			if( !CacheFile_Fits( file, tri.numDupVerts, 2 * sizeof( int ), tri.numVerts ) )
			{
				return "a duplicated vertex count out of range";
			}
			if( tri.numDupVerts > 0 )
			{
				R_AllocStaticTriSurfDupVerts( &tri, tri.numDupVerts );
				file->ReadBigArray( tri.dupVerts, tri.numDupVerts * 2 );
				for( int j = 0; j < tri.numDupVerts * 2; j++ )
				{
					if( tri.dupVerts[j] < 0 || tri.dupVerts[j] >= tri.numVerts )
					{
						return "a duplicated vertex out of range";
					}
				}
			}

			if( magic == BRM_MAGIC_BFG )
			{
				// jmarshall - keep compatibility.
				int numSilEdges = 0;
				if( CacheFile_BytesLeft( file ) < 4 )
				{
					return "cut short in a surface";
				}
				file->ReadBig( numSilEdges );
				if( !CacheFile_Fits( file, numSilEdges, 4 * sizeof( triIndex_t ), MAX_INDEXES ) )
				{
					return "a silhouette edge count out of range";
				}
				for( int j = 0; j < numSilEdges; j++ )
				{
					triIndex_t stub;
					file->ReadBig( stub );
					file->ReadBig( stub );
					file->ReadBig( stub );
					file->ReadBig( stub );
				}
				// jmarshall end
			}

			bool hasDominantTris = false;
			if( !readBool( hasDominantTris ) )
			{
				return "a surface flag is not 0 or 1";
			}
			tri.dominantTris = NULL;
			if( hasDominantTris )
			{
				if( !CacheFile_Fits( file, tri.numVerts, 2 * sizeof( triIndex_t ) + 3 * sizeof( float ), MAX_VERTS ) )
				{
					return "more dominant triangles than bytes";
				}
				R_AllocStaticTriSurfDominantTris( &tri, tri.numVerts );
				assert( tri.dominantTris != NULL );
				for( int j = 0; j < tri.numVerts; j++ )
				{
					file->ReadBig( tri.dominantTris[j].v2 );
					file->ReadBig( tri.dominantTris[j].v3 );
					file->ReadFloat( tri.dominantTris[j].normalizationScale[0] );
					file->ReadFloat( tri.dominantTris[j].normalizationScale[1] );
					file->ReadFloat( tri.dominantTris[j].normalizationScale[2] );
					if( ( int )tri.dominantTris[j].v2 >= tri.numVerts || ( int )tri.dominantTris[j].v3 >= tri.numVerts )
					{
						return "a dominant triangle past the vertices";
					}
				}
			}

			if( magic == BRM_MAGIC_BFG )
			{
				// jmarshall - keep compatibility.
				if( CacheFile_BytesLeft( file ) < 12 )
				{
					return "cut short in a surface";
				}
				int stub;
				file->ReadBig( stub );
				file->ReadBig( stub );
				file->ReadBig( stub );
				// jmarshall end
			}

			// RB: read MOC data
			tri.mocVerts = NULL;
			tri.mocIndexes = NULL;
			if( magic == BRM_MAGIC )
			{
				int numMocVerts = 0;
				if( CacheFile_BytesLeft( file ) < 4 )
				{
					return "cut short in a surface";
				}
				file->ReadBig( numMocVerts );
				if( !CacheFile_Fits( file, numMocVerts, sizeof( idVec4 ), MAX_VERTS ) )
				{
					return "an occluder vertex count out of range";
				}
				if( numMocVerts > 0 )
				{
					R_AllocStaticTriSurfMocVerts( &tri, numMocVerts );
					for( int j = 0; j < numMocVerts; j++ )
					{
						file->ReadVec4( tri.mocVerts[j] );
					}
				}

				int numMocIndexes = 0;
				if( CacheFile_BytesLeft( file ) < 4 )
				{
					return "cut short in a surface";
				}
				file->ReadBig( numMocIndexes );
				if( !CacheFile_Fits( file, numMocIndexes, sizeof( tri.mocIndexes[0] ), MAX_INDEXES ) )
				{
					return "an occluder index count out of range";
				}
				if( numMocIndexes > 0 )
				{
					R_AllocStaticTriSurfMocIndexes( &tri, numMocIndexes );
					file->ReadBigArray( tri.mocIndexes, numMocIndexes );
					for( int j = 0; j < numMocIndexes; j++ )
					{
						if( tri.mocIndexes[j] >= ( unsigned int )numMocVerts )
						{
							return "an occluder index past its vertices";
						}
					}
				}
			}
			// RB end

			tri.ambientSurface = NULL;
			tri.nextDeferredFree = NULL;
			tri.indexCache = 0;
			tri.ambientCache = 0;
		}

		if( CacheFile_BytesLeft( file ) < 24 + 12 )
		{
			return "cut short after its surfaces";
		}
		file->ReadVec3( bounds[0] );
		file->ReadVec3( bounds[1] );

		file->ReadBig( overlaysAdded );
		file->ReadBig( lastModifiedFrame );
		file->ReadBig( lastArchivedFrame );
		if( !CacheFile_ReadString( file, name, MAX_NAME ) )
		{
			return "a model name out of range";
		}
		if( !readBool( isStaticWorldModel ) || !readBool( defaulted ) || !readBool( purged ) || !readBool( fastLoad ) || !readBool( reloadable )
				|| !readBool( levelLoadReferenced ) || !readBool( hasDrawingSurfaces ) || !readBool( hasInteractingSurfaces ) || !readBool( hasShadowCastingSurfaces ) )
		{
			return "a model flag is not 0 or 1";
		}
		purged = false;
		return NULL;
	};

	const char* refusal = readSurfaces();
	if( refusal != NULL )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), refusal );
		restoreBefore();
		idRenderModelStatic::PurgeModel();
		return false;
	}

	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		srfTriangles_t* tri = surfaces[i].geometry;
		if( tri == NULL )
		{
			continue;
		}
		const bool isOcc = ( surfaces[i].shader != NULL && surfaces[i].shader->IsOccluder() );
		if( isOcc )
		{
			hasOccluderSurfaces = true;
		}
		if( surfaces[i].shader != NULL && surfaces[i].shader->IsShadowProxy() )
		{
			hasShadowProxySurfaces = true;
		}
		if( isStaticWorldModel || isOcc )
		{
			R_CreateMaskedOcclusionCullingTris( tri );
		}
		else
		{
			if( tri->mocVerts != NULL )
			{
				Mem_Free( tri->mocVerts );
				tri->mocVerts = NULL;
			}
			if( tri->mocIndexes != NULL )
			{
				Mem_Free( tri->mocIndexes );
				tri->mocIndexes = NULL;
			}
		}
	}

	return true;
}

/*
========================
idRenderModelStatic::WriteBinaryModel
========================
*/
void idRenderModelStatic::WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp ) const
{
	if( file == NULL )
	{
		common->Printf( "Failed to WriteBinaryModel\n" );
		return;
	}

	file->WriteBig( BRM_MAGIC );

	if( _timeStamp != NULL )
	{
		file->WriteBig( *_timeStamp );
	}
	else
	{
		file->WriteBig( timeStamp );
	}

	file->WriteBig( surfaces.Num() );
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		file->WriteBig( surfaces[i].id );
		if( surfaces[i].shader != NULL && surfaces[i].shader->GetName() != NULL )
		{
			file->WriteString( surfaces[i].shader->GetName() );
		}
		else
		{
			file->WriteString( "" );
		}

		file->WriteBig( surfaces[i].geometry != NULL );
		if( surfaces[i].geometry != NULL )
		{
			srfTriangles_t& tri = *surfaces[i].geometry;

			file->WriteVec3( tri.bounds[0] );
			file->WriteVec3( tri.bounds[1] );

			file->WriteBig( tri.generateNormals );
			file->WriteBig( tri.tangentsCalculated );
			file->WriteBig( tri.perfectHull );
			file->WriteBig( tri.referencedIndexes );
			file->WriteBig( tri.isAutoChunked );		// WP-G1

			// shadow models use numVerts but have no verts
			file->WriteBig( tri.numVerts );
			if( tri.verts != NULL )
			{
				file->WriteBig( tri.numVerts );
			}
			else
			{
				file->WriteBig( ( int ) 0 );
			}

			if( tri.numVerts > 0 && tri.verts != NULL )
			{
				for( int j = 0; j < tri.numVerts; j++ )
				{
					file->WriteVec3( tri.verts[j].xyz );
					file->WriteBigArray( tri.verts[j].st, 2 );
					file->WriteBigArray( tri.verts[j].normal, 4 );
					file->WriteBigArray( tri.verts[j].tangent, 4 );
					file->WriteBigArray( tri.verts[j].color, sizeof( tri.verts[j].color ) / sizeof( tri.verts[j].color[0] ) );
					file->WriteBigArray( tri.verts[j].color2, sizeof( tri.verts[j].color2 ) / sizeof( tri.verts[j].color2[0] ) );
				}
			}

			file->WriteBig( tri.numIndexes );

			if( tri.numIndexes > 0 )
			{
				file->WriteBigArray( tri.indexes, tri.numIndexes );
			}

			if( tri.silIndexes != NULL )
			{
				file->WriteBig( tri.numIndexes );
			}
			else
			{
				file->WriteBig( ( int ) 0 );
			}

			if( tri.numIndexes > 0 && tri.silIndexes != NULL )
			{
				file->WriteBigArray( tri.silIndexes, tri.numIndexes );
			}

			file->WriteBig( tri.numMirroredVerts );
			if( tri.numMirroredVerts > 0 )
			{
				file->WriteBigArray( tri.mirroredVerts, tri.numMirroredVerts );
			}

			file->WriteBig( tri.numDupVerts );
			if( tri.numDupVerts > 0 )
			{
				file->WriteBigArray( tri.dupVerts, tri.numDupVerts * 2 );
			}

			file->WriteBig( tri.dominantTris != NULL );
			if( tri.dominantTris != NULL )
			{
				for( int j = 0; j < tri.numVerts; j++ )
				{
					file->WriteBig( tri.dominantTris[j].v2 );
					file->WriteBig( tri.dominantTris[j].v3 );
					file->WriteFloat( tri.dominantTris[j].normalizationScale[0] );
					file->WriteFloat( tri.dominantTris[j].normalizationScale[1] );
					file->WriteFloat( tri.dominantTris[j].normalizationScale[2] );
				}
			}

			// RB: write Masked Occlusion data
			if( tri.mocVerts != NULL )
			{
				file->WriteBig( tri.numVerts );
				for( int j = 0; j < tri.numVerts; j++ )
				{
					file->WriteVec4( tri.mocVerts[ j ] );
				}
			}
			else
			{
				file->WriteBig( ( int ) 0 );
			}

			if( tri.mocIndexes != NULL )
			{
				file->WriteBig( tri.numIndexes );
				file->WriteBigArray( tri.mocIndexes, tri.numIndexes );
			}
			else
			{
				file->WriteBig( ( int ) 0 );
			}
			// RB end
		}
	}

	file->WriteVec3( bounds[0] );
	file->WriteVec3( bounds[1] );
	file->WriteBig( overlaysAdded );
	file->WriteBig( lastModifiedFrame );
	file->WriteBig( lastArchivedFrame );
	file->WriteString( name );

	// shadowHull

	file->WriteBig( isStaticWorldModel );
	file->WriteBig( defaulted );
	file->WriteBig( purged );
	file->WriteBig( fastLoad );
	file->WriteBig( reloadable );
	file->WriteBig( levelLoadReferenced );
	file->WriteBig( hasDrawingSurfaces );
	file->WriteBig( hasInteractingSurfaces );
	file->WriteBig( hasShadowCastingSurfaces );
}

// RB begin
void idRenderModelStatic::ExportOBJ( idFile* objFile, idFile* mtlFile, ID_TIME_T* _timeStamp )
{
	if( objFile == NULL || mtlFile == NULL )
	{
		common->Printf( "Failed to ExportOBJ\n" );
		return;
	}

	objFile->Printf( "# generated by %s\n\n", ENGINE_VERSION );

	int numVerts = 0;
	idList< const idMaterial* > materials;

	for( int i = 0; i < surfaces.Num(); i++ )
	{
		// shadow models use numVerts but have no verts
		if( ( surfaces[i].geometry != NULL ) && ( surfaces[i].geometry->numVerts > 0 ) && ( surfaces[i].geometry->numIndexes > 0 ) && ( surfaces[i].geometry->verts != NULL ) )
		{
			objFile->Printf( "o Geometry.%i\n", surfaces[i].id );

			srfTriangles_t& tri = *surfaces[i].geometry;

			if( tri.numVerts > 0 && tri.verts != NULL )
			{
				for( int j = 0; j < tri.numVerts; j++ )
				{
					objFile->Printf( "v %1.6f %1.6f %1.6f\n", tri.verts[j].xyz.x, tri.verts[j].xyz.y, tri.verts[j].xyz.z );
				}

				for( int j = 0; j < tri.numVerts; j++ )
				{
					const idVec2 vST =  tri.verts[j].GetTexCoord();

					objFile->Printf( "vt %1.6f %1.6f\n", vST.x, 1.0f - vST.y );
				}

				for( int j = 0; j < tri.numVerts; j++ )
				{
					const idVec3 n = tri.verts[j].GetNormalRaw();

					objFile->Printf( "vn %1.6f %1.6f %1.6f\n", n.x, n.y, n.z );
				}
			}

			if( surfaces[i].shader != NULL && surfaces[i].shader->GetName() != NULL )
			{
				objFile->Printf( "usemtl %s\n", surfaces[i].shader->GetName() );

				materials.AddUnique( surfaces[i].shader );
			}

			objFile->Printf( "s 1\n" );

			for( int j = 0; j < tri.numIndexes; j += 3 )
			{
				objFile->Printf( "f %i/%i/%i %i/%i/%i %i/%i/%i\n",
								 tri.indexes[j + 2] + 1 + numVerts,
								 tri.indexes[j + 2] + 1 + numVerts,
								 tri.indexes[j + 2] + 1 + numVerts,

								 tri.indexes[j + 1] + 1 + numVerts,
								 tri.indexes[j + 1] + 1 + numVerts,
								 tri.indexes[j + 1] + 1 + numVerts,

								 tri.indexes[j + 0] + 1 + numVerts,
								 tri.indexes[j + 0] + 1 + numVerts,
								 tri.indexes[j + 0] + 1 + numVerts );
			}

			objFile->Printf( "\n" );

			numVerts += tri.numVerts;
		}
	}

	for( int i = 0; i < materials.Num(); i++ )
	{
		const idMaterial* material = materials[i];

		mtlFile->Printf( "newmtl %s\n", material->GetName() );

		if( material->GetFastPathDiffuseImage() )
		{
			idStr path = material->GetFastPathDiffuseImage()->GetName();
			path.SlashesToBackSlashes();
			path.DefaultFileExtension( ".tga" );

			mtlFile->Printf( "\tmap_Kd //..\\..\\..\\%s\n", path.c_str() );
		}
		else if( material->GetEditorImage() )
		{
			idStr path = material->GetEditorImage()->GetName();
			path.SlashesToBackSlashes();
			path.DefaultFileExtension( ".tga" );

			mtlFile->Printf( "\tmap_Kd //..\\..\\..\\%s\n", path.c_str() );
		}


		mtlFile->Printf( "\n" );
	}
}
// RB end

/*
================
idRenderModelStatic::LoadModel
================
*/
void idRenderModelStatic::LoadModel()
{
	PurgeModel();
	InitFromFile( name, nullptr );
}

/*
================
idRenderModelStatic::InitEmpty
================
*/
void idRenderModelStatic::InitEmpty( const char* fileName )
{
	// model names of the form _area* are static parts of the
	// world, and have already been considered for optimized shadows
	// other model names are inline entity models, and need to be
	// shadowed normally
	if( !idStr::Cmpn( fileName, "_area", 5 ) )
	{
		isStaticWorldModel = true;
	}
	else
	{
		isStaticWorldModel = false;
	}

	name = fileName;
	reloadable = false;	// if it didn't come from a file, we can't reload it
	PurgeModel();
	purged = false;
	bounds.Zero();
}

/*
================
idRenderModelStatic::AddSurface
================
*/
void idRenderModelStatic::AddSurface( modelSurface_t surface )
{
	surfaces.Append( surface );
	if( surface.geometry )
	{
		bounds += surface.geometry->bounds;
	}
	if( surface.shader != NULL && surface.shader->IsOccluder() )
	{
		hasOccluderSurfaces = true;
	}
	if( surface.shader != NULL && surface.shader->IsShadowProxy() )
	{
		hasShadowProxySurfaces = true;
	}
}

/*
================
idRenderModelStatic::Name
================
*/
const char* idRenderModelStatic::Name() const
{
	return name;
}

/*
================
idRenderModelStatic::Timestamp
================
*/
ID_TIME_T idRenderModelStatic::Timestamp() const
{
	return timeStamp;
}

// RB begin
ID_TIME_T idRenderModelStatic::DeclTimestamp() const
{
	return declTimeStamp;
}

const char* idRenderModelStatic::GetModelDefName() const
{
	return declModelDefName;
}
// RB end

/*
================
idRenderModelStatic::NumSurfaces
================
*/
int idRenderModelStatic::NumSurfaces() const
{
	return surfaces.Num();
}

/*
================
idRenderModelStatic::NumBaseSurfaces
================
*/
int idRenderModelStatic::NumBaseSurfaces() const
{
	return surfaces.Num() - overlaysAdded;
}

/*
================
idRenderModelStatic::Surface
================
*/
const modelSurface_t* idRenderModelStatic::Surface( int surfaceNum ) const
{
	return &surfaces[surfaceNum];
}

/*
================
idRenderModelStatic::AllocSurfaceTriangles
================
*/
srfTriangles_t* idRenderModelStatic::AllocSurfaceTriangles( int numVerts, int numIndexes ) const
{
	srfTriangles_t* tri = R_AllocStaticTriSurf();
	R_AllocStaticTriSurfVerts( tri, numVerts );
	R_AllocStaticTriSurfIndexes( tri, numIndexes );
	return tri;
}

/*
================
idRenderModelStatic::FreeSurfaceTriangles
================
*/
void idRenderModelStatic::FreeSurfaceTriangles( srfTriangles_t* tris ) const
{
	R_FreeStaticTriSurf( tris );
}

/*
================
idRenderModelStatic::IsStaticWorldModel
================
*/
int idRenderModelStatic::NumLods() const
{
	int count = 0;
	while( count < 3 && lodModels[count] != NULL )
	{
		count++;
	}
	return count;
}

idRenderModel* idRenderModelStatic::Lod( int level )
{
	return level > 0 && level <= NumLods() ? lodModels[level - 1] : this;
}

void idRenderModelStatic::SetLod( int level, idRenderModel* model )
{
	assert( level >= 1 && level <= 3 );
	if( lodModels[level - 1] != model )
	{
		lodModels[level - 1] = model;
		if( reloadable && !name.IsEmpty() )
		{
			r_modelReloadGen.Increment();
		}
	}
}

bool idRenderModelStatic::IsStaticWorldModel() const
{
	return isStaticWorldModel;
}

/*
================
idRenderModelStatic::IsDynamicModel
================
*/
dynamicModel_t idRenderModelStatic::IsDynamicModel() const
{
	// dynamic subclasses will override this
	return DM_STATIC;
}

/*
================
idRenderModelStatic::IsReloadable
================
*/
bool idRenderModelStatic::IsReloadable() const
{
	return reloadable;
}

/*
================
idRenderModelStatic::Bounds
================
*/
idBounds idRenderModelStatic::Bounds( const struct renderEntity_s* mdef ) const
{
	return bounds;
}

/*
================
idRenderModelStatic::DepthHack
================
*/
float idRenderModelStatic::DepthHack() const
{
	return 0.0f;
}

/*
================
idRenderModelStatic::InstantiateDynamicModel
================
*/
idRenderModel* idRenderModelStatic::InstantiateDynamicModel( const struct renderEntity_s* ent, const viewDef_t* view, idRenderModel* cachedModel )
{
	if( cachedModel )
	{
		delete cachedModel;
		cachedModel = NULL;
	}
	common->Error( "InstantiateDynamicModel called on static model '%s'", name.c_str() );
	return NULL;
}

/*
================
idRenderModelStatic::NumJoints
================
*/
int idRenderModelStatic::NumJoints() const
{
	return 0;
}

/*
================
idRenderModelStatic::GetJoints
================
*/
const idMD5Joint* idRenderModelStatic::GetJoints() const
{
	return NULL;
}

/*
================
idRenderModelStatic::GetJointHandle
================
*/
jointHandle_t idRenderModelStatic::GetJointHandle( const char* name ) const
{
	return INVALID_JOINT;
}

/*
================
idRenderModelStatic::GetJointName
================
*/
const char* idRenderModelStatic::GetJointName( jointHandle_t handle ) const
{
	return "";
}

/*
================
idRenderModelStatic::GetDefaultPose
================
*/
const idJointQuat* idRenderModelStatic::GetDefaultPose() const
{
	return NULL;
}

/*
================
idRenderModelStatic::NearestJoint
================
*/
int idRenderModelStatic::NearestJoint( int surfaceNum, int a, int b, int c ) const
{
	return INVALID_JOINT;
}


//=====================================================================


/*
================
SortStaticModelSurfaces

WP-G2 ( Track G-Core ): the canonical FinishSurfaces order for a static prop
model. MC_OPAQUE surfaces group by material name (ASLR-invariant across .brm
cache runs, so auto-chunk groups stay contiguous for RB_JoinTouching);
MC_PERFORATED and MC_TRANSLUCENT surfaces keep the exact authoring order (the
name key is empty for them and surf.id restores the original sequence).
================
*/
static int SortStaticModelSurfaces( const void* a, const void* b )
{
	const modelSurface_t*	s1 = ( const modelSurface_t* )a;
	const modelSurface_t*	s2 = ( const modelSurface_t* )b;

	if( s1->shader->Coverage() != s2->shader->Coverage() )
	{
		return ( s1->shader->Coverage() < s2->shader->Coverage() ) ? -1 : 1;
	}
	if( s1->shader->Coverage() == MC_OPAQUE )
	{
		const int cmp = idStr::Cmp( s1->shader->GetName(), s2->shader->GetName() );
		if( cmp != 0 )
		{
			return ( cmp < 0 ) ? -1 : 1;
		}
	}
	if( s1->id != s2->id )
	{
		return ( s1->id < s2->id ) ? -1 : 1;
	}
	return 0;
}

/*
================
idRenderModelStatic::FinishSurfaces

The mergeShadows option allows surfaces with different textures to share
silhouette edges for shadow calculation, instead of leaving shared edges
hanging.

If any of the original shaders have the noSelfShadow flag set, the surfaces
can't be merged, because they will need to be drawn in different order.

If there is only one surface, a separate merged surface won't be generated.

A model with multiple surfaces can't later have a skinned shader change the
state of the noSelfShadow flag.

-----------------

Creates mirrored copies of two sided surfaces with normal maps, which would
otherwise light funny.

Extends the bounds of deformed surfaces so they don't cull incorrectly at screen edges.

================
*/
void idRenderModelStatic::FinishSurfaces( bool useMikktspace )
{
	int			i;
	int			totalVerts, totalIndexes;

	hasDrawingSurfaces = false;
	hasInteractingSurfaces = false;
	hasShadowCastingSurfaces = false;
	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;
	purged = false;

	// make sure we don't have a huge bounds even if we don't finish everything
	bounds.Zero();


	if( surfaces.Num() == 0 )
	{
		return;
	}

	// renderBump doesn't care about most of this
	if( fastLoad )
	{
		bounds.Zero();
		for( i = 0; i < surfaces.Num(); i++ )
		{
			const modelSurface_t*	surf = &surfaces[i];

			R_BoundTriSurf( surf->geometry );
			bounds.AddBounds( surf->geometry->bounds );
		}

		return;
	}

	// cleanup all the final surfaces, but don't create sil edges
	totalVerts = 0;
	totalIndexes = 0;

	// decide if we are going to merge all the surfaces into one shadower
	int	numOriginalSurfaces = surfaces.Num();

	// make sure there aren't any NULL shaders or geometry
	for( i = 0; i < numOriginalSurfaces; i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];

		if( surf->geometry == NULL || surf->shader == NULL )
		{
			MakeDefaultModel();
			common->Error( "Model %s, surface %i had NULL geometry", name.c_str(), i );
		}
		if( surf->shader == NULL )
		{
			MakeDefaultModel();
			common->Error( "Model %s, surface %i had NULL shader", name.c_str(), i );
		}
	}

	// duplicate and reverse triangles for two sided bump mapped surfaces
	// note that this won't catch surfaces that have their shaders dynamically
	// changed, and won't work with animated models.
	// It is better to create completely separate surfaces, rather than
	// add vertexes and indexes to the existing surface, because the
	// tangent generation wouldn't like the acute shared edges
	for( i = 0; i < numOriginalSurfaces; i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];

		if( surf->shader->ShouldCreateBackSides() && !( surf->geometry->tangentsCalculated && surf->geometry->silIndexes != NULL ) )
		{
			srfTriangles_t* newTri;

			newTri = R_CopyStaticTriSurf( surf->geometry );
			R_ReverseTriangles( newTri );

			modelSurface_t	newSurf;

			// WP-G1: the copy has tangentsCalculated = false and no silIndexes, so the cleanup loop
			// below derives the back side's tangents cleanly; an auto-chunked source was already
			// mirror-split, so the copy cannot exceed the 65,535-vert limit either
			newSurf.id = this->NumSurfaces();
			newSurf.shader = surf->shader;
			newSurf.geometry = newTri;

			AddSurface( newSurf );
		}
	}

	// clean the surfaces
	for( i = 0; i < surfaces.Num(); i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];

		bool mikktspace = useMikktspace || surf->shader->UseMikkTSpace();

		// WP-G1: a surface finalized by 32-bit staging already has valid normals, tangents, and silIndexes;
		// re-running R_CleanupTriangles would clear/overwrite smoothed tangents or recompute across chunk seams
		const bool preCleaned = surf->geometry->tangentsCalculated && surf->geometry->silIndexes != NULL;
		if( !preCleaned )
		{
			R_CleanupTriangles( surf->geometry, surf->geometry->generateNormals, true, surf->shader->UseUnsmoothedTangents(), mikktspace );
		}
		if( isStaticWorldModel || surf->shader->IsOccluder() )
		{
			R_CreateMaskedOcclusionCullingTris( surf->geometry );
		}
		if( surf->shader->SurfaceCastsShadow() )
		{
			totalVerts += surf->geometry->numVerts;
			totalIndexes += surf->geometry->numIndexes;
		}
	}

	// add up the total surface area for development information
	for( i = 0; i < surfaces.Num(); i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];
		srfTriangles_t*	tri = surf->geometry;

		for( int j = 0; j < tri->numIndexes; j += 3 )
		{
			float	area = idWinding::TriangleArea( tri->verts[tri->indexes[j]].xyz,
													tri->verts[tri->indexes[j + 1]].xyz,  tri->verts[tri->indexes[j + 2]].xyz );
			const_cast<idMaterial*>( surf->shader )->AddToSurfaceArea( area );
		}
	}

	// set flags for whole-model rejection
	for( i = 0; i < surfaces.Num(); i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];
		if( surf->shader->IsDrawn() )
		{
			hasDrawingSurfaces = true;
		}
		if( surf->shader->SurfaceCastsShadow() )
		{
			hasShadowCastingSurfaces = true;
		}
		if( surf->shader->ReceivesLighting() )
		{
			hasInteractingSurfaces = true;
		}
		if( surf->shader->IsOccluder() )
		{
			hasOccluderSurfaces = true;
		}
		if( surf->shader->IsShadowProxy() )
		{
			hasShadowProxySurfaces = true;
		}
		if( strstr( surf->shader->GetName(), "trigger" ) )
		{
			static int breakHere;
			breakHere++;
		}
	}

	// WP-G2: canonical surface order for static prop models (never world areas, never animated
	// DM_CACHED models — those rely on surfaces[i].id == i in UpdateSurface)
	if( !isStaticWorldModel && IsDynamicModel() == DM_STATIC && surfaces.Num() > 1 )
	{
		qsort( surfaces.Ptr(), surfaces.Num(), sizeof( modelSurface_t ), SortStaticModelSurfaces );
	}

	// calculate the bounds
	R_BoundModelSurfaces( surfaces.Ptr(), surfaces.Num(), bounds );
}

/*
================
R_BoundModelSurfaces

The model bounds FinishSurfaces derives: the union of the surfaces' triangle bounds,
which R_BoundTriSurf must already have set, after widening in place the bounds of
every surface whose material deforms.

idRenderWorldLocal::ParseModel runs it on the absolute vertices of a world area model
before it moves them to the area's chunk origin, so the area's global bounds come from
this one copy and stay what they were before the move.
================
*/
void R_BoundModelSurfaces( const modelSurface_t* surfaces, int numSurfaces, idBounds& bounds )
{
	if( numSurfaces == 0 )
	{
		bounds.Zero();
	}
	else
	{
		bounds.Clear();
		for( int i = 0; i < numSurfaces; i++ )
		{
			const modelSurface_t*	surf = &surfaces[i];

			// if the surface has a deformation, increase the bounds
			// the amount here is somewhat arbitrary, designed to handle
			// autosprites and flares, but could be done better with exact
			// deformation information.
			// Note that this doesn't handle deformations that are skinned in
			// at run time...
			if( surf->shader->Deform() != DFRM_NONE )
			{
				srfTriangles_t*	tri = surf->geometry;
				idVec3	mid = ( tri->bounds[1] + tri->bounds[0] ) * 0.5f;
				float	radius = ( tri->bounds[0] - mid ).Length();
				radius += 20.0f;

				tri->bounds[0][0] = mid[0] - radius;
				tri->bounds[0][1] = mid[1] - radius;
				tri->bounds[0][2] = mid[2] - radius;

				tri->bounds[1][0] = mid[0] + radius;
				tri->bounds[1][1] = mid[1] + radius;
				tri->bounds[1][2] = mid[2] + radius;
			}

			// add to the model bounds
			bounds.AddBounds( surf->geometry->bounds );

		}
	}
}

//=============================================================================

// WP-AD2: atomically incremented when a named reloadable model is purged/reloaded/re-LODed so render worlds re-sync cached hModel flags in cullHot
idSysInterlockedInteger r_modelReloadGen;

/*
================
idRenderModelStatic::PurgeModel
================
*/
void idRenderModelStatic::PurgeModel()
{
#if !defined( DMAP )
	if( ssrRtCached )
	{
		backEnd.SsrRtInvalidateModel( ssrRtModelId, ssrRtGeomGen );
		ssrRtCached = false;
	}
	ssrRtGeomGen++;
#endif
	// Only named reloadable file-backed models invalidate cullHot; dynamic snapshots (including unnamed liquid/MD3 snapshots
	// freed inside parallel R_AddSingleModel jobs) have reloadable == false or empty name.
	if( reloadable && !name.IsEmpty() )
	{
		r_modelReloadGen.Increment();
	}
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		modelSurface_t* surf = &surfaces[i];

		if( surf->geometry )
		{
			R_FreeStaticTriSurf( surf->geometry );
		}
	}
	surfaces.Clear();
	hasOccluderSurfaces = false;
	hasShadowProxySurfaces = false;

	if( jointsInverted != NULL )
	{
		Mem_Free( jointsInverted );
		jointsInverted = NULL;
	}

	purged = true;
}

/*
==============
idRenderModelStatic::FreeVertexCache

We are about to restart the vertex cache, so dump everything
==============
*/
void idRenderModelStatic::FreeVertexCache()
{
	for( int j = 0; j < surfaces.Num(); j++ )
	{
		srfTriangles_t* tri = surfaces[j].geometry;
		if( tri == NULL )
		{
			continue;
		}
		R_FreeStaticTriSurfVertexCaches( tri );
	}
}

/*
================
idRenderModelStatic::IsLoaded
================
*/
bool idRenderModelStatic::IsLoaded()
{
	return !purged;
}

/*
================
idRenderModelStatic::SetLevelLoadReferenced
================
*/
void idRenderModelStatic::SetLevelLoadReferenced( bool referenced )
{
	levelLoadReferenced = referenced;
}

/*
================
idRenderModelStatic::IsLevelLoadReferenced
================
*/
bool idRenderModelStatic::IsLevelLoadReferenced()
{
	return levelLoadReferenced;
}

/*
=================
idRenderModelStatic::TouchData
=================
*/
void idRenderModelStatic::TouchData()
{
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		const modelSurface_t*	surf = &surfaces[i];

		// re-find the material to make sure it gets added to the
		// level keep list
		declManager->FindMaterial( surf->shader->GetName() );
	}
}

/*
=================
idRenderModelStatic::CreateBuffers
=================
*/
void idRenderModelStatic::CreateBuffers( nvrhi::ICommandList* commandList )
{
}

/*
=================
idRenderModelStatic::DeleteSurfaceWithId
=================
*/
bool idRenderModelStatic::DeleteSurfaceWithId( int id )
{
	int i;

	for( i = 0; i < surfaces.Num(); i++ )
	{
		if( surfaces[i].id == id )
		{
			R_FreeStaticTriSurf( surfaces[i].geometry );
			surfaces.RemoveIndex( i );
			return true;
		}
	}
	return false;
}

/*
=================
idRenderModelStatic::DeleteSurfacesWithNegativeId
=================
*/
void idRenderModelStatic::DeleteSurfacesWithNegativeId()
{
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		if( surfaces[i].id < 0 )
		{
			R_FreeStaticTriSurf( surfaces[i].geometry );
			surfaces.RemoveIndex( i );
			i--;
		}
	}
}

/*
=================
idRenderModelStatic::FindSurfaceWithId
=================
*/
bool idRenderModelStatic::FindSurfaceWithId( int id, int& surfaceNum ) const
{
	for( int i = 0; i < surfaces.Num(); i++ )
	{
		if( surfaces[i].id == id )
		{
			surfaceNum = i;
			return true;
		}
	}
	return false;
}
