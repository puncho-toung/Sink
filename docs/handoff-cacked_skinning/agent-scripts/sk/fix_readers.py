"""fix_readers.py: the bounds checks in the four binary cache readers of my tree ( CRLF files ), and the shared helpers in
framework/File.h / File.cpp. Each reader refuses a file it cannot trust with a warning naming the file and the reason, and
leaves the model purged ( the anim freed ) for the caller's rebuild from the source."""
import re

TREE = r"D:\NecroGame\claudespace\rbdoom-u7-sk\neo"


def crlf(t):
    return t.replace("\r\n", "\n").replace("\n", "\r\n")


def load(rel):
    return open(TREE + "\\" + rel, "rb").read().decode("utf-8")


def save(rel, s):
    open(TREE + "\\" + rel, "wb").write(s.encode("utf-8"))


def replace_function(s, start_marker, end_marker, new_body):
    i = s.index(start_marker)
    j = s.index(end_marker, i)
    return s[:i] + crlf(new_body) + s[j:]


# ---------------------------------------------------------------- File.h / File.cpp: the reading bounds
H = load("framework\\File.h")
assert "CacheFile_Fits" not in H
anchor = "idFile*\t\tCacheFile_Payload( idFile* file, bool sourceExists, idStr& refusal );\r\n"
assert anchor in H
H = H.replace(anchor, anchor + crlf("""
// the bounds a cache reader checks before it trusts a count read from the file: the elements fit the bytes left in it, and
// a limit of their own. CacheFile_ReadString reads idFile::WriteString's form with a bound on the length
ID_INLINE int64 CacheFile_BytesLeft( idFile* file )
{
	return ( int64 )file->Length() - ( int64 )file->Tell();
}
ID_INLINE bool CacheFile_Fits( idFile* file, int64 count, int64 elementBytes, int64 maxCount )
{
	return count >= 0 && count <= maxCount && count * elementBytes <= CacheFile_BytesLeft( file );
}
bool		CacheFile_ReadString( idFile* file, idStr& out, int maxLength );
"""))
save("framework\\File.h", H)

C = load("framework\\File.cpp")
assert "CacheFile_ReadString" not in C
C = C.rstrip("\r\n") + "\r\n" + crlf("""
/*
========================
CacheFile_ReadString
========================
*/
bool CacheFile_ReadString( idFile* file, idStr& out, int maxLength )
{
	int length = 0;
	out.Clear();
	if( CacheFile_BytesLeft( file ) < ( int64 )sizeof( length ) || file->ReadInt( length ) != sizeof( length ) )
	{
		return false;
	}
	if( length < 0 || length > maxLength || length > CacheFile_BytesLeft( file ) )
	{
		return false;
	}
	if( length > 0 )
	{
		out.Fill( ' ', length );
		if( file->Read( &out[ 0 ], length ) != length )
		{
			out.Clear();
			return false;
		}
	}
	return true;
}
""")
save("framework\\File.cpp", C)

# ---------------------------------------------------------------- idRenderModelStatic ( Model.cpp )
STATIC = r'''bool idRenderModelStatic::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStampUnused )
{
	if( file == NULL )
	{
		return false;
	}

	unsigned int magic = 0;
	if( file->ReadBig( magic ) != sizeof( magic ) )
	{
		return false;
	}
	if( magic != BRM_MAGIC_BFG && magic != BRM_MAGIC_AUTO_CHUNK && magic != BRM_MAGIC )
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
		return false;
	}
	// RB end

	common->UpdateLevelLoadPacifier();

	// every count is checked against the bytes left and a limit before anything is allocated or read with it, and every index
	// against what it indexes: a cut or damaged file ( a build stopped half-way, a tool of another version ) is refused with
	// its reason, and the model left purged for the caller's rebuild from the source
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
			if( tri.numIndexes > 0 )
			{
				R_AllocStaticTriSurfIndexes( &tri, tri.numIndexes );
				if( !readIndexes( tri.indexes, tri.numIndexes, tri.numVerts ) )
				{
					return "an index past the vertices";
				}
			}
			if( CacheFile_BytesLeft( file ) < 4 )
			{
				return "cut short in a surface";
			}
			file->ReadBig( numInFile );
			if( numInFile != 0 && numInFile != tri.numIndexes )
			{
				return "a silhouette index count out of range";
			}
			if( numInFile > 0 )
			{
				if( !CacheFile_Fits( file, tri.numIndexes, sizeof( triIndex_t ), MAX_INDEXES ) )
				{
					return "more silhouette indexes than bytes";
				}
				R_AllocStaticTriSurfSilIndexes( &tri, tri.numIndexes );
				if( !readIndexes( tri.silIndexes, tri.numIndexes, tri.numVerts ) )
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
			if( magic != BRM_MAGIC_BFG )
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
		// a cache is written from a loaded model that is not the default one
		if( defaulted || purged )
		{
			return "a model flag says default or purged";
		}
		return NULL;
	};

	const char* refusal = readSurfaces();
	if( refusal != NULL )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), refusal );
		idRenderModelStatic::PurgeModel();
		return false;
	}

	if( magic == BRM_MAGIC )
	{
		uint32 materialsHash = 0;
		if( file->ReadBig( materialsHash ) != sizeof( materialsHash ) )
		{
			common->Warning( "binary model %s: cut short at its end: the cache is not used", file->GetName() );
			idRenderModelStatic::PurgeModel();
			return false;
		}
		if( !fileSystem->InProductionMode() && ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( sourceTimeStamp != 0 ) && materialsHash != R_FinishedMaterialsHash( surfaces ) )
		{
			PurgeModel();
			return false;
		}
	}

'''
M = load("renderer\\Model.cpp")
i = M.index("bool idRenderModelStatic::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStampUnused )")
j = M.index("\t// the materials may not be what they were when the file was written", i)
M = M[:i] + crlf(STATIC) + M[j:]
save("renderer\\Model.cpp", M)
print("Model.cpp done")

# ---------------------------------------------------------------- idRenderModelMD5 ( Model_md5.cpp )
MD5 = r'''bool idRenderModelMD5::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp )
{
	// the name the model was asked for: the file's stored name must not replace it ( a purged model is loaded again by its
	// name, and LoadModel opens that name when the cache is refused )
	const idStr requestedName = name;
	if( !idRenderModelStatic::LoadBinaryModel( file, sourceTimeStamp, declSourceTimeStamp ) )
	{
		return false;
	}
	if( !requestedName.IsEmpty() )
	{
		name = requestedName;
	}

	unsigned int magic = 0;
	if( file->ReadBig( magic ) != sizeof( magic ) || magic != MD5B_MAGIC )
	{
		idRenderModelStatic::PurgeModel();
		PurgeModel();
		return false;
	}

	// every count against the bytes left and its limit, every index against what it indexes ( the rules the text parser and
	// the skinning code rely on: one root, joint 0, and a parent before its joint; vertex joints below the joint count and
	// byte weights that sum to 255 ), so that a cut or damaged file is refused with its reason
	const int MAX_NAME = 1024;
	auto readMD5 = [&]() -> const char*
	{
		if( surfaces.Num() != 0 )
		{
			return "static surfaces in an md5 model";
		}
		int numJoints = 0;
		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its joints";
		}
		file->ReadBig( numJoints );
		if( !CacheFile_Fits( file, numJoints, 8, 256 ) )
		{
			return "a joint count out of range";
		}
		joints.SetNum( numJoints );
		for( int i = 0; i < joints.Num(); i++ )
		{
			if( !CacheFile_ReadString( file, joints[i].name, MAX_NAME ) || CacheFile_BytesLeft( file ) < 4 )
			{
				return "a joint name out of range";
			}
			int offset = -1;
			file->ReadBig( offset );
			if( ( i == 0 ) ? ( offset != -1 ) : ( offset < 0 || offset >= i ) )
			{
				return "a joint parent out of order";
			}
			joints[i].parent = ( offset >= 0 ) ? ( joints.Ptr() + offset ) : NULL;
		}

		int num = 0;
		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its default pose";
		}
		file->ReadBig( num );
		if( num != joints.Num() || !CacheFile_Fits( file, num, 7 * sizeof( float ), 256 ) )
		{
			return "a default pose of another joint count";
		}
		defaultPose.SetNum( num );
		for( int i = 0; i < defaultPose.Num(); i++ )
		{
			file->ReadBig( defaultPose[i].q.x );
			file->ReadBig( defaultPose[i].q.y );
			file->ReadBig( defaultPose[i].q.z );
			file->ReadBig( defaultPose[i].q.w );
			file->ReadVec3( defaultPose[i].t );
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its inverted pose";
		}
		file->ReadBig( num );
		if( num != SIMD_ROUND_JOINTS( joints.Num() ) || !CacheFile_Fits( file, num, JOINTMAT_TYPESIZE * sizeof( float ), SIMD_ROUND_JOINTS( 256 ) ) )
		{
			return "an inverted pose of another joint count";
		}
		invertedDefaultPose.SetNum( num );
		for( int i = 0; i < invertedDefaultPose.Num(); i++ )
		{
			file->ReadBigArray( invertedDefaultPose[ i ].ToFloatPtr(), JOINTMAT_TYPESIZE );
		}
		SIMD_INIT_LAST_JOINT( invertedDefaultPose.Ptr(), joints.Num() );

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its meshes";
		}
		file->ReadBig( num );
		if( !CacheFile_Fits( file, num, 4 + 12 + 4 + 24 + 4, 1 << 12 ) )
		{
			return "a mesh count out of range";
		}
		meshes.SetNum( num );
		for( int i = 0; i < meshes.Num(); i++ )
		{
			idMD5Mesh& mesh = meshes[i];
			idStr materialName;
			if( !CacheFile_ReadString( file, materialName, MAX_NAME ) )
			{
				return "a material name out of range";
			}
			mesh.shader = materialName.IsEmpty() ? NULL : declManager->FindMaterial( materialName );

			if( CacheFile_BytesLeft( file ) < 12 )
			{
				return "cut short in a mesh";
			}
			file->ReadBig( mesh.numVerts );
			file->ReadBig( mesh.numTris );
			file->ReadBig( mesh.numMeshJoints );
			if( !CacheFile_Fits( file, mesh.numMeshJoints, 1, joints.Num() ) )
			{
				return "a mesh joint count out of range";
			}
			mesh.meshJoints = ( byte* ) Mem_Alloc( Max( mesh.numMeshJoints, 1 ) * sizeof( mesh.meshJoints[0] ), TAG_MODEL );
			file->ReadBigArray( mesh.meshJoints, mesh.numMeshJoints );
			for( int j = 0; j < mesh.numMeshJoints; j++ )
			{
				if( mesh.meshJoints[j] >= joints.Num() )
				{
					return "a mesh joint past the joints";
				}
			}
			if( CacheFile_BytesLeft( file ) < 4 + 24 )
			{
				return "cut short in a mesh";
			}
			file->ReadBig( mesh.maxJointVertDist );

			mesh.deformInfo = ( deformInfo_t* )R_ClearedStaticAlloc( sizeof( deformInfo_t ) );
			deformInfo_t& deform = *mesh.deformInfo;
			int numSilEdges = 0;
			file->ReadBig( deform.numSourceVerts );
			file->ReadBig( deform.numOutputVerts );
			file->ReadBig( deform.numIndexes );
			file->ReadBig( deform.numMirroredVerts );
			file->ReadBig( deform.numDupVerts );
			file->ReadBig( numSilEdges );

			// R_BuildDeformInfo's relations: the mirrored copies follow the source vertices, every index fits 16 bits
			if( deform.numSourceVerts < 0 || deform.numSourceVerts != mesh.numVerts || deform.numMirroredVerts < 0
					|| deform.numOutputVerts != deform.numSourceVerts + deform.numMirroredVerts || deform.numOutputVerts > 65536
					|| deform.numIndexes < 0 || deform.numIndexes != mesh.numTris * 3 || deform.numDupVerts < 0
					|| deform.numDupVerts > deform.numOutputVerts || numSilEdges < 0 )
			{
				return "a mesh count out of range";
			}
			const int64 meshBytes = ( int64 )deform.numOutputVerts * sizeof( idDrawVert ) + ( int64 )deform.numIndexes * 2 * sizeof( triIndex_t )
									+ ( int64 )deform.numMirroredVerts * sizeof( int ) + ( int64 )deform.numDupVerts * 2 * sizeof( int )
									+ ( int64 )numSilEdges * 4 * sizeof( triIndex_t ) + sizeof( int );
			if( meshBytes > CacheFile_BytesLeft( file ) )
			{
				return "more mesh data than bytes";
			}

			srfTriangles_t	tri;
			memset( &tri, 0, sizeof( srfTriangles_t ) );

			if( deform.numOutputVerts > 0 )
			{
				R_AllocStaticTriSurfVerts( &tri, deform.numOutputVerts );
				deform.verts = tri.verts;
				file->ReadBigArray( deform.verts, deform.numOutputVerts );
				for( int v = 0; v < deform.numOutputVerts; v++ )
				{
					const idDrawVert& dv = deform.verts[v];
					if( dv.color[0] >= joints.Num() || dv.color[1] >= joints.Num() || dv.color[2] >= joints.Num() || dv.color[3] >= joints.Num()
							|| dv.color2[0] + dv.color2[1] + dv.color2[2] + dv.color2[3] != 255 )
					{
						return "a vertex weight past the joints";
					}
				}
			}

			if( deform.numIndexes > 0 )
			{
				R_AllocStaticTriSurfIndexes( &tri, deform.numIndexes );
				R_AllocStaticTriSurfSilIndexes( &tri, deform.numIndexes );
				deform.indexes = tri.indexes;
				deform.silIndexes = tri.silIndexes;
				file->ReadBigArray( deform.indexes, deform.numIndexes );
				file->ReadBigArray( deform.silIndexes, deform.numIndexes );
				for( int j = 0; j < deform.numIndexes; j++ )
				{
					if( ( int )deform.indexes[j] >= deform.numOutputVerts || ( int )deform.silIndexes[j] >= deform.numOutputVerts )
					{
						return "an index past the vertices";
					}
				}
			}

			if( deform.numMirroredVerts > 0 )
			{
				R_AllocStaticTriSurfMirroredVerts( &tri, deform.numMirroredVerts );
				deform.mirroredVerts = tri.mirroredVerts;
				file->ReadBigArray( deform.mirroredVerts, deform.numMirroredVerts );
				for( int j = 0; j < deform.numMirroredVerts; j++ )
				{
					if( deform.mirroredVerts[j] < 0 || deform.mirroredVerts[j] >= deform.numSourceVerts )
					{
						return "a mirrored vertex out of range";
					}
				}
			}

			if( deform.numDupVerts > 0 )
			{
				R_AllocStaticTriSurfDupVerts( &tri, deform.numDupVerts );
				deform.dupVerts = tri.dupVerts;
				file->ReadBigArray( deform.dupVerts, deform.numDupVerts * 2 );
				for( int j = 0; j < deform.numDupVerts * 2; j++ )
				{
					if( deform.dupVerts[j] < 0 || deform.dupVerts[j] >= deform.numOutputVerts )
					{
						return "a duplicated vertex out of range";
					}
				}
			}
	// jmarshall - compatibility
			for( int j = 0; j < numSilEdges; j++ )
			{
				triIndex_t stub;
				file->ReadBig( stub );
				file->ReadBig( stub );
				file->ReadBig( stub );
				file->ReadBig( stub );
			}
	// jmarshall end

			file->ReadBig( mesh.surfaceNum );
		}
		if( CacheFile_BytesLeft( file ) != 0 )
		{
			return "bytes after the model";
		}
		return NULL;
	};

	const char* refusal = readMD5();
	if( refusal != NULL )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), refusal );
		idRenderModelStatic::PurgeModel();
		PurgeModel();
		return false;
	}

	hasOccluderSurfaces = false;
	for( int i = 0; i < meshes.Num(); i++ )
	{
		if( meshes[i].shader != NULL && meshes[i].shader->IsOccluder() )
		{
			hasOccluderSurfaces = true;
			break;
		}
	}

	return true;
}

'''
M5 = load("renderer\\Model_md5.cpp")
i = M5.index("bool idRenderModelMD5::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp )")
j = M5.index("/*\r\n========================\r\nidRenderModelMD5::WriteBinaryModel", i)
M5 = M5[:i] + crlf(MD5) + M5[j:]
save("renderer\\Model_md5.cpp", M5)
print("Model_md5.cpp done")

# ---------------------------------------------------------------- idRenderModelGLTF ( Model_gltf.cpp )
GLTF = r'''bool idRenderModelGLTF::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp )
{
	const idStr savedName = name;
	const idStr savedResolvedSource = resolvedGltfSource;

	hasAnimations = false;
	maxJointVertDist = 1.0f;

	if( !idRenderModelStatic::LoadBinaryModel( file, sourceTimeStamp, declSourceTimeStamp ) )
	{
		return false;
	}

	if( !savedName.IsEmpty() )
	{
		name = savedName;
	}

	unsigned int magic = 0;
	if( file->ReadBig( magic ) != sizeof( magic ) || magic != GLMB_MAGIC )
	{
		PurgeModel();
		return false;
	}

	// every count against the bytes left and its limit, every index against what it indexes ( InitFromFile's rules: one root,
	// joint 0, a parent before its joint; skinned vertices on joints that exist, byte weights summing to 255 ), so that a cut
	// or damaged file is refused with its reason
	const int MAX_NAME = 4096;
	auto readGLTF = [&]() -> const char*
	{
		if( CacheFile_BytesLeft( file ) < ( int64 )sizeof( declTimeStamp ) )
		{
			return "cut short in its header";
		}
		file->ReadBig( declTimeStamp );
		if( !CacheFile_ReadString( file, declModelDefName, MAX_NAME ) || !CacheFile_ReadString( file, commandLine, MAX_NAME ) )
		{
			return "a name out of range";
		}
		if( CacheFile_BytesLeft( file ) < 4 + 4 + 1 + 4 )
		{
			return "cut short in its header";
		}
		int state = 0;
		file->ReadBig( state );
		if( state != DM_STATIC && state != DM_CACHED && state != DM_CONTINUOUS )
		{
			return "a model state out of range";
		}
		model_state = ( dynamicModel_t )state;
		file->ReadBig( rootID );
		byte animated = 0;
		file->Read( &animated, 1 );
		if( animated > 1 )
		{
			return "a flag is not 0 or 1";
		}
		hasAnimations = ( animated != 0 );
		file->ReadFloat( maxJointVertDist );
		if( !CacheFile_ReadString( file, gltfFileName, MAX_NAME ) || !CacheFile_ReadString( file, rootName, MAX_NAME )
				|| !CacheFile_ReadString( file, resolvedGltfSource, MAX_NAME ) )
		{
			return "a name out of range";
		}
		if( !savedResolvedSource.IsEmpty() )
		{
			resolvedGltfSource = savedResolvedSource;
		}

		int num = 0;
		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its joints";
		}
		file->ReadBig( num );
		if( !CacheFile_Fits( file, num, 8, 256 ) )
		{
			return "a joint count out of range";
		}
		md5joints.SetNum( num );
		for( int i = 0; i < md5joints.Num(); i++ )
		{
			if( !CacheFile_ReadString( file, md5joints[i].name, MAX_NAME ) || CacheFile_BytesLeft( file ) < 4 )
			{
				return "a joint name out of range";
			}
			int offset = -1;
			file->ReadBig( offset );
			if( ( i == 0 ) ? ( offset != -1 ) : ( offset < 0 || offset >= i ) )
			{
				return "a joint parent out of order";
			}
			md5joints[i].parent = ( offset >= 0 ) ? ( md5joints.Ptr() + offset ) : NULL;
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its default pose";
		}
		file->ReadBig( num );
		if( num != md5joints.Num() || !CacheFile_Fits( file, num, 7 * sizeof( float ), 256 ) )
		{
			return "a default pose of another joint count";
		}
		defaultPose.SetNum( num );
		for( int i = 0; i < defaultPose.Num(); i++ )
		{
			file->ReadBig( defaultPose[i].q.x );
			file->ReadBig( defaultPose[i].q.y );
			file->ReadBig( defaultPose[i].q.z );
			file->ReadBig( defaultPose[i].q.w );
			file->ReadVec3( defaultPose[i].t );
			defaultPose[i].w = 0.0f;
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its inverted pose";
		}
		file->ReadBig( num );
		if( num != SIMD_ROUND_JOINTS( md5joints.Num() ) || !CacheFile_Fits( file, num, JOINTMAT_TYPESIZE * sizeof( float ), SIMD_ROUND_JOINTS( 256 ) ) )
		{
			return "an inverted pose of another joint count";
		}
		invertedDefaultPose.SetNum( num );
		for( int i = 0; i < invertedDefaultPose.Num(); i++ )
		{
			file->ReadBigArray( invertedDefaultPose[i].ToFloatPtr(), JOINTMAT_TYPESIZE );
		}
		if( CacheFile_BytesLeft( file ) != 0 )
		{
			return "bytes after the model";
		}

		if( md5joints.Num() > 0 )
		{
			SIMD_INIT_LAST_JOINT( invertedDefaultPose.Ptr(), md5joints.Num() );
			// the skinned vertices are in the static surfaces: every one on joints that exist, its weights the 255 AppendCgltfPrimitiveToStaging gives
			for( int s = 0; s < surfaces.Num(); s++ )
			{
				const srfTriangles_t* tri = surfaces[s].geometry;
				if( tri == NULL || tri->verts == NULL )
				{
					continue;
				}
				for( int v = 0; v < tri->numVerts; v++ )
				{
					const idDrawVert& dv = tri->verts[v];
					if( dv.color[0] >= md5joints.Num() || dv.color[1] >= md5joints.Num() || dv.color[2] >= md5joints.Num() || dv.color[3] >= md5joints.Num()
							|| dv.color2[0] + dv.color2[1] + dv.color2[2] + dv.color2[3] != 255 )
					{
						return "a vertex weight past the joints";
					}
				}
			}
		}
		return NULL;
	};

	const char* refusal = readGLTF();
	if( refusal != NULL )
	{
		common->Warning( "binary model %s: %s: the cache is not used", file->GetName(), refusal );
		PurgeModel();
		return false;
	}

	model_state = ( md5joints.Num() > 0 ) ? DM_CACHED : DM_STATIC;
	purged = false;
	return true;
}

'''
G = load("renderer\\Model_gltf.cpp")
i = G.index("bool idRenderModelGLTF::LoadBinaryModel( idFile* file, const ID_TIME_T sourceTimeStamp, const ID_TIME_T declSourceTimeStamp )")
j = G.index("void idRenderModelGLTF::WriteBinaryModel( idFile* file, ID_TIME_T* _timeStamp ) const", i)
G = G[:i] + crlf(GLTF) + G[j:]
save("renderer\\Model_gltf.cpp", G)
print("Model_gltf.cpp done")

# ---------------------------------------------------------------- idMD5Anim ( Anim.cpp )
ANIM = r'''bool idMD5Anim::LoadBinary( idFile* file, ID_TIME_T sourceTimeStamp )
{

	if( file == NULL )
	{
		return false;
	}

	unsigned int magic = 0;
	if( file->ReadBig( magic ) != sizeof( magic ) || magic != B_ANIM_MD5_MAGIC )
	{
		return false;
	}

	ID_TIME_T loadedTimeStamp = 0;
	if( CacheFile_BytesLeft( file ) < ( int64 )sizeof( loadedTimeStamp ) )
	{
		common->Warning( "binary anim %s: cut short in its header: the cache is not used", file->GetName() );
		return false;
	}
	file->ReadBig( loadedTimeStamp );

	// RB: source might be from .resources, so we ignore the time stamp and assume a release build
	if( !fileSystem->InProductionMode() && ( sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP ) && ( sourceTimeStamp != 0 ) && ( sourceTimeStamp != loadedTimeStamp ) )
	{
		return false;
	}
	// RB end

	// what the text parser refuses, the binary copy must not bring in, and every count and index against what it counts:
	// the decode ( GetInterpolatedFrame ) reads componentFrames at firstComponent of every joint, and BlendAnim decodes into a
	// frame of numJoints. A cut or damaged file is refused with its reason, and the anim left empty
	auto readAnim = [&]() -> const char*
	{
		if( CacheFile_BytesLeft( file ) < 5 * 4 )
		{
			return "cut short in its header";
		}
		file->ReadBig( numFrames );
		file->ReadBig( frameRate );
		file->ReadBig( animLength );
		file->ReadBig( numJoints );
		file->ReadBig( numAnimatedComponents );
		if( ( frameRate <= 0 ) || ( numFrames <= 0 ) || ( numJoints <= 0 ) || ( numJoints > 256 ) || ( numAnimatedComponents < 0 ) || ( numAnimatedComponents > numJoints * 6 ) )
		{
			return "a header value out of range";
		}
		if( animLength != ( int )( ( ( int64 )( numFrames - 1 ) * 1000 + frameRate - 1 ) / frameRate ) )
		{
			return "a length that is not its frames'";
		}

		int num = 0;
		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its bounds";
		}
		file->ReadBig( num );
		if( num != numFrames || !CacheFile_Fits( file, num, sizeof( idBounds ), num ) )
		{
			return "bounds of another frame count";
		}
		bounds.SetNum( num );
		for( int i = 0; i < num; i++ )
		{
			idBounds& b = bounds[i];
			file->ReadBig( b[0] );
			file->ReadBig( b[1] );
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its joints";
		}
		file->ReadBig( num );
		if( num != numJoints || !CacheFile_Fits( file, num, 4 + 3 * 4, num ) )
		{
			return "joints of another count";
		}
		jointInfo.SetNum( num );
		for( int i = 0; i < num; i++ )
		{
			jointAnimInfo_t& j = jointInfo[i];

			idStr jointName;
			if( !CacheFile_ReadString( file, jointName, 1024 ) || jointName.IsEmpty() || CacheFile_BytesLeft( file ) < 3 * 4 )
			{
				return "a joint name out of range";
			}
			j.nameIndex = animationLib.JointIndex( jointName.c_str() );

			file->ReadBig( j.parentNum );
			file->ReadBig( j.animBits );
			file->ReadBig( j.firstComponent );
			// the text parser's hierarchy rules, and the components the joint's bits decode from its first one
			int componentsOfJoint = 0;
			for( int bit = 0; bit < 6; bit++ )
			{
				componentsOfJoint += ( j.animBits >> bit ) & 1;
			}
			if( ( i == 0 ) ? ( j.parentNum != -1 ) : ( j.parentNum < 0 || j.parentNum >= i ) )
			{
				return "a joint parent out of order";
			}
			if( j.animBits < 0 || j.animBits > ( ANIM_TX | ANIM_TY | ANIM_TZ | ANIM_QX | ANIM_QY | ANIM_QZ ) || j.firstComponent < 0
					|| j.firstComponent + componentsOfJoint > numAnimatedComponents )
			{
				return "a joint's components out of range";
			}
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its base frame";
		}
		file->ReadBig( num );
		if( num != numJoints || !CacheFile_Fits( file, num, 7 * sizeof( float ), num ) )
		{
			return "a base frame of another joint count";
		}
		baseFrame.SetNum( num );
		for( int i = 0; i < num; i++ )
		{
			idJointQuat& j = baseFrame[i];
			file->ReadBig( j.q.x );
			file->ReadBig( j.q.y );
			file->ReadBig( j.q.z );
			file->ReadBig( j.q.w );
			file->ReadVec3( j.t );
			j.w = 0.0f;
		}

		if( CacheFile_BytesLeft( file ) < 4 )
		{
			return "cut short before its frames";
		}
		file->ReadBig( num );
		if( ( int64 )num != ( int64 )numFrames * numAnimatedComponents || !CacheFile_Fits( file, ( int64 )num + JOINT_FRAME_PAD, sizeof( float ), ( int64 )num + JOINT_FRAME_PAD ) )
		{
			return "frames of another size";
		}
		componentFrames.SetNum( num + JOINT_FRAME_PAD );
		for( int i = 0; i < componentFrames.Num(); i++ )
		{
			file->ReadFloat( componentFrames[i] );
		}

		//file->ReadString( name );
		if( CacheFile_BytesLeft( file ) != 3 * sizeof( float ) )
		{
			return ( CacheFile_BytesLeft( file ) < 3 * sizeof( float ) ) ? "cut short at its end" : "bytes after the anim";
		}
		file->ReadVec3( totaldelta );
		//file->ReadBig( ref_count );
		return NULL;
	};

	const char* refusal = readAnim();
	if( refusal != NULL )
	{
		common->Warning( "binary anim %s: %s: the cache is not used", file->GetName(), refusal );
		Free();
		return false;
	}
	return true;
}

'''
A = load("d3xp\\anim\\Anim.cpp")
i = A.index("bool idMD5Anim::LoadBinary( idFile* file, ID_TIME_T sourceTimeStamp )")
j = A.index("/*\r\n========================\r\nidMD5Anim::WriteBinary", i)
A = A[:i] + crlf(ANIM) + A[j:]
save("d3xp\\anim\\Anim.cpp", A)
print("Anim.cpp done")
