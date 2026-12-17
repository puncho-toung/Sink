/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

/*
===============================================================================

	Trace model vs. polygonal model collision detection.

===============================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "CollisionModel_local.h"
#include "../renderer/Model_gltf.h"

extern idCVar dmap_phaseTimes; //puncho - TC0

#if defined( DMAP )
	#define CM_WRITE_BINARY_DEFAULT "1"
#else
	// A rebuild at load writes text: a build from before the binary container stops at a binary .cm ( "expected 'CM'" ),
	// and reads the text. It does not take the file as current, though: since the map checksum in a collision file is
	// the geometry value joined with the brushes value ( CM_MapCollisionCRC ), every build from before that finds this
	// build's file out of date, rebuilds the map once and writes its own, which this build then takes by the plain value.
	#define CM_WRITE_BINARY_DEFAULT "0"
#endif

idCVar cm_writeBinary( "cm_writeBinary", CM_WRITE_BINARY_DEFAULT, CVAR_SYSTEM | CVAR_TOOL | CVAR_BOOL, "write compiled binary CMBF v2 .cm collision files (0 = legacy ASCII .cm)" );
#if !defined( ID_RETAIL )
idCVar cm_binaryVerify( "cm_binaryVerify", "0", CVAR_SYSTEM | CVAR_TOOL | CVAR_BOOL, "round-trip verify newly written binary CMBF v2 .cm files against in-memory models" );
#endif

#define CM_FILE_EXT			"cm"
#define CM_BINARYFILE_EXT	"cmb"
#define CM_LEGACY_BCM_EXT	"bcm"
#define CM_FILEID			"CM"
#define CM_FILEVERSION		"1.00"

/*
===============================================================================

Writing of collision model file

===============================================================================
*/

void CM_GetNodeBounds( idBounds* bounds, cm_node_t* node );
int CM_GetNodeContents( cm_node_t* node );


/*
================
idCollisionModelManagerLocal::WriteNodes
================
*/
void idCollisionModelManagerLocal::WriteNodes( idFile* fp, cm_node_t* node )
{
	fp->WriteFloatString( "\t( %d %f )\n", node->planeType, node->planeDist );
	if( node->planeType != -1 )
	{
		WriteNodes( fp, node->children[0] );
		WriteNodes( fp, node->children[1] );
	}
}

/*
================
idCollisionModelManagerLocal::CountPolygonMemory
================
*/
int idCollisionModelManagerLocal::CountPolygonMemory( cm_node_t* node ) const
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;
	int memory;

	memory = 0;
	for( pref = node->polygons; pref; pref = pref->next )
	{
		p = pref->p;
		if( p->checkcount == checkCount )
		{
			continue;
		}
		p->checkcount = checkCount;

		memory += CM_PolygonByteSize( p->numEdges );
	}
	if( node->planeType != -1 )
	{
		memory += CountPolygonMemory( node->children[0] );
		memory += CountPolygonMemory( node->children[1] );
	}
	return memory;
}

/*
================
idCollisionModelManagerLocal::WritePolygons
================
*/
void idCollisionModelManagerLocal::WritePolygons( idFile* fp, cm_node_t* node )
{
	cm_polygonRef_t* pref;
	cm_polygon_t* p;
	int i;

	for( pref = node->polygons; pref; pref = pref->next )
	{
		p = pref->p;
		if( p->checkcount == checkCount )
		{
			continue;
		}
		p->checkcount = checkCount;
		fp->WriteFloatString( "\t%d (", p->numEdges );
		for( i = 0; i < p->numEdges; i++ )
		{
			fp->WriteFloatString( " %d", p->edges[i] );
		}
		fp->WriteFloatString( " ) ( %f %f %f ) %f", p->plane.Normal()[0], p->plane.Normal()[1], p->plane.Normal()[2], p->plane.Dist() );
		fp->WriteFloatString( " ( %f %f %f )", p->bounds[0][0], p->bounds[0][1], p->bounds[0][2] );
		fp->WriteFloatString( " ( %f %f %f )", p->bounds[1][0], p->bounds[1][1], p->bounds[1][2] );
		fp->WriteFloatString( " \"%s\"\n", p->material != NULL ? p->material->GetName() : "" );
	}
	if( node->planeType != -1 )
	{
		WritePolygons( fp, node->children[0] );
		WritePolygons( fp, node->children[1] );
	}
}

/*
================
idCollisionModelManagerLocal::CountBrushMemory
================
*/
int idCollisionModelManagerLocal::CountBrushMemory( cm_node_t* node ) const
{
	cm_brushRef_t* bref;
	cm_brush_t* b;
	int memory;

	memory = 0;
	for( bref = node->brushes; bref; bref = bref->next )
	{
		b = bref->b;
		if( b->checkcount == checkCount )
		{
			continue;
		}
		b->checkcount = checkCount;

		memory += CM_BrushByteSize( b->numPlanes );
	}
	if( node->planeType != -1 )
	{
		memory += CountBrushMemory( node->children[0] );
		memory += CountBrushMemory( node->children[1] );
	}
	return memory;
}

/*
================
idCollisionModelManagerLocal::WriteBrushes
================
*/
void idCollisionModelManagerLocal::WriteBrushes( idFile* fp, cm_node_t* node )
{
	cm_brushRef_t* bref;
	cm_brush_t* b;
	int i;

	for( bref = node->brushes; bref; bref = bref->next )
	{
		b = bref->b;
		if( b->checkcount == checkCount )
		{
			continue;
		}
		b->checkcount = checkCount;
		fp->WriteFloatString( "\t%d {\n", b->numPlanes );
		for( i = 0; i < b->numPlanes; i++ )
		{
			fp->WriteFloatString( "\t\t( %f %f %f ) %f\n", b->planes[i].Normal()[0], b->planes[i].Normal()[1], b->planes[i].Normal()[2], b->planes[i].Dist() );
		}
		fp->WriteFloatString( "\t} ( %f %f %f )", b->bounds[0][0], b->bounds[0][1], b->bounds[0][2] );
		fp->WriteFloatString( " ( %f %f %f ) \"%s\"\n", b->bounds[1][0], b->bounds[1][1], b->bounds[1][2], StringFromContents( b->contents ) );
	}
	if( node->planeType != -1 )
	{
		WriteBrushes( fp, node->children[0] );
		WriteBrushes( fp, node->children[1] );
	}
}

/*
================
idCollisionModelManagerLocal::WriteCollisionModel
================
*/
void idCollisionModelManagerLocal::WriteCollisionModel( idFile* fp, cm_model_t* model )
{
	int i, polygonMemory, brushMemory;

	fp->WriteFloatString( "collisionModel \"%s\" {\n", model->name.c_str() );
	// vertices
	fp->WriteFloatString( "\tvertices { /* numVertices = */ %d\n", model->numVertices );
	for( i = 0; i < model->numVertices; i++ )
	{
		fp->WriteFloatString( "\t/* %d */ ( %f %f %f )\n", i, model->vertices[i].p[0], model->vertices[i].p[1], model->vertices[i].p[2] );
	}
	fp->WriteFloatString( "\t}\n" );
	// edges
	fp->WriteFloatString( "\tedges { /* numEdges = */ %d\n", model->numEdges );
	for( i = 0; i < model->numEdges; i++ )
	{
		fp->WriteFloatString( "\t/* %d */ ( %d %d ) %d %d\n", i, model->edges[i].vertexNum[0], model->edges[i].vertexNum[1], model->edges[i].internal, model->edges[i].numUsers );
	}
	fp->WriteFloatString( "\t}\n" );
	// nodes
	fp->WriteFloatString( "\tnodes {\n" );
	WriteNodes( fp, model->node );
	fp->WriteFloatString( "\t}\n" );
	// polygons
	NextCheckCount();
	polygonMemory = CountPolygonMemory( model->node );
	fp->WriteFloatString( "\tpolygons /* polygonMemory = */ %d {\n", polygonMemory );
	NextCheckCount();
	WritePolygons( fp, model->node );
	fp->WriteFloatString( "\t}\n" );
	// brushes
	NextCheckCount();
	brushMemory = CountBrushMemory( model->node );
	fp->WriteFloatString( "\tbrushes /* brushMemory = */ %d {\n", brushMemory );
	NextCheckCount();
	WriteBrushes( fp, model->node );
	fp->WriteFloatString( "\t}\n" );
	// closing brace
	fp->WriteFloatString( "}\n" );
}

static ID_INLINE void CM_SwapContainerHeaderLittle( cmbfContainerHeader_t& hdr )
{
	idSwap::Little( hdr.version );
	idSwap::Little( hdr.flags );
	idSwap::Little( hdr.mapFileCRC );
	idSwap::Little( hdr.sourceTimeStamp );
	idSwap::Little( hdr.numModels );
	idSwap::Little( hdr.numSections );
}

// Removes any stale v2 .cmb cache; leaves an old v100 .bcm alone if the pre-CQ6 loader would safely refuse it by CRC, else removes it.
// mapFileCRC is the map's plain idMapFile::GetGeometryCRC: the value that loader compares.
void CM_RemoveStaleCollisionCaches( const char* baseName, unsigned int mapFileCRC )
{
	if( baseName == NULL || baseName[0] == '\0' )
	{
		return;
	}

	idStrStatic< MAX_OSPATH > cmbName = baseName;
	cmbName.Insert( "generated/", 0 );
	cmbName.SetFileExtension( CM_BINARYFILE_EXT );
	fileSystem->RemoveFile( cmbName );

	idStrStatic< MAX_OSPATH > bcmName = baseName;
	bcmName.Insert( "generated/", 0 );
	bcmName.SetFileExtension( CM_LEGACY_BCM_EXT );

	bool oldLoaderRefusesByCRC = false;
	{
		idFileLocal bcm( fileSystem->OpenFileRead( bcmName, false ) );
		if( bcm == NULL )
		{
			return;
		}
		int numEntries = 0;
		idStr storedMapName, fileID, fileVersion;
		unsigned int storedCRC = 0;
		if( bcm->Length() >= 26 &&
			bcm->ReadBig( numEntries ) == sizeof( numEntries ) &&
			numEntries > 0 && numEntries <= CM_MODEL_MAX_NORMAL &&
			CM_ReadStringV100( bcm, storedMapName, ( int )CMBM_MAX_NAME_LEN ) &&
			bcm->ReadBig( storedCRC ) == sizeof( storedCRC ) &&
			CM_ReadStringV100( bcm, fileID, 31 ) &&
			CM_ReadStringV100( bcm, fileVersion, 31 ) &&
			fileID == CM_FILEID && fileVersion == CM_FILEVERSION &&
			storedCRC != mapFileCRC )
		{
			oldLoaderRefusesByCRC = true;
		}
	}
	if( !oldLoaderRefusesByCRC )
	{
		fileSystem->RemoveFile( bcmName );
	}
}

void idCollisionModelManagerLocal::FreeModelList( idList< cm_model_t*, TAG_COLLISION >& list )
{
	for( int i = 0; i < list.Num(); i++ )
	{
		if( list[i] != NULL )
		{
			FreeModel( list[i] );
		}
	}
	list.Clear();
}

// All the polygon and brush blocks one text may ask for: its size hints add up to at most half its length in the files we
// have. What a smaller block cannot hold is allocated on its own.
static int CM_TextBlockBytes( int textLength )
{
	return idMath::ClampInt( 0, 1 << 30, textLength );
}

// The text form decides polygon ids, node lists and edge normals, so a direct binary holds what its parser leaves.
cm_model_t* idCollisionModelManagerLocal::ModelThroughText( cm_model_t* model )
{
	if( model == NULL )
	{
		return NULL;
	}
	idFile_Memory text( model->name.c_str() );
	// the text of a world takes about 1.1 times the model's memory: one allocation, and a few steps for a model that needs more
	const int memory = Min( model->usedMemory, 1 << 30 );
	text.PreAllocate( memory + memory / 8 );
	text.SetGranularity( Max( 1 << 14, memory / 8 ) );
	WriteCollisionModel( &text, model );
	idLexer src( text.GetDataPtr(), text.Length(), model->name.c_str(), LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE | LEXFL_NOFATALERRORS );
	int blockBytesLeft = CM_TextBlockBytes( text.Length() );
	return src.ExpectTokenString( "collisionModel" ) ? ParseCollisionModelObject( &src, blockBytesLeft ) : NULL;
}

/*
================
idCollisionModelManagerLocal::WriteBinaryContainerToStreamV2

With throughText each model is written as its text form parses, one at a time, and goes to keepParsed or is freed.
================
*/
bool idCollisionModelManagerLocal::WriteBinaryContainerToStreamV2( idFile* fileOut, cm_model_t* const* modelList, int modelCount, unsigned int mapFileCRC, uint32 flags, ID_TIME_T sourceTimeStamp, bool throughText, idList< cm_model_t*, TAG_COLLISION >* keepParsed )
{
	if( fileOut == NULL || modelCount < 0 || modelCount > CM_MODEL_MAX_NORMAL || ( modelCount > 0 && modelList == NULL ) )
	{
		return false;
	}

	cmbfContainerHeader_t hdr;
	memset( &hdr, 0, sizeof( hdr ) );
	memcpy( hdr.magic, "CMBF", 4 );
	hdr.version = CMBF_VERSION;
	hdr.flags = flags;
	hdr.mapFileCRC = ( uint32 )mapFileCRC;
	hdr.sourceTimeStamp = ( int64 )sourceTimeStamp;
	hdr.numModels = ( uint32 )modelCount;
	hdr.numSections = 0u;

	CM_SwapContainerHeaderLittle( hdr );
	if( fileOut->Write( &hdr, sizeof( hdr ) ) != ( int )sizeof( hdr ) )
	{
		return false;
	}

	for( int i = 0; i < modelCount; i++ )
	{
		cm_model_t* model = throughText ? ModelThroughText( modelList[i] ) : modelList[i];
		if( model == NULL )
		{
			common->Warning( "collision model '%s' cannot be read back from its text form", modelList[i] != NULL ? modelList[i]->name.c_str() : "<null>" );
			return false;
		}
		const bool written = WriteBinaryModelV2( model, fileOut, 0 );
		if( keepParsed != NULL )
		{
			keepParsed->Append( model );
		}
		else if( throughText )
		{
			FreeModel( model );
		}
		if( !written )
		{
			return false;
		}
	}
	return true;
}

/*
================
idCollisionModelManagerLocal::WriteBinaryContainerV2
================
*/
bool idCollisionModelManagerLocal::WriteBinaryContainerV2( const char* fileName, cm_model_t* const* modelList, int modelCount, unsigned int mapFileCRC, uint32 flags, ID_TIME_T sourceTimeStamp, bool throughText, idList< cm_model_t*, TAG_COLLISION >* keepParsed )
{
	idFile* fp = fileSystem->OpenFileWrite( fileName, "fs_basepath" );
	if( fp == NULL )
	{
		return false;
	}

	//puncho - TC1: own the file through checked completion or abort.
	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( fp );
	if( !WriteBinaryContainerToStreamV2( &bufferedFile, modelList, modelCount, mapFileCRC, flags, sourceTimeStamp, throughText, keepParsed ) )
	{
		common->Warning( "Error serializing %s", fileName );
		return false;
	}
	if( !bufferedFile.Close() )
	{
		common->Warning( "Error writing %s", fileName );
		return false;
	}
	return true;
}

/*
================
idCollisionModelManagerLocal::WriteCompiledModels

The binary <fileName>.cm of models that were just built, as their text form would load.
================
*/
bool idCollisionModelManagerLocal::WriteCompiledModels( const char* fileName, cm_model_t* const* modelList, int modelCount, unsigned int mapFileCRC, unsigned int olderCRC )
{
	idStr name = fileName;
	name.SetFileExtension( CM_FILE_EXT );

	idList< cm_model_t*, TAG_COLLISION > parsed;		// stays empty unless the file is verified
	bool verify = false;
#if !defined( ID_RETAIL )
	verify = cm_binaryVerify.GetBool();
#endif
	bool ok = WriteBinaryContainerV2( name, modelList, modelCount, mapFileCRC, 0u, 0, true, verify ? &parsed : NULL );
	if( ok )
	{
		CM_RemoveStaleCollisionCaches( fileName, olderCRC );
	}
	else
	{
		common->Warning( "idCollisionModelManagerLocal::WriteCompiledModels: no collision file %s", name.c_str() );
	}
#if !defined( ID_RETAIL )
	if( ok && verify )
	{
		ok = VerifyWrittenBinaryContainer( name, parsed.Ptr(), parsed.Num(), mapFileCRC );
	}
#endif
	FreeModelList( parsed );
	return ok;
}

/*
================
idCollisionModelManagerLocal::WriteCollisionModelsToFile
================
*/
bool idCollisionModelManagerLocal::WriteCollisionModelsToFile( const char* filename, int firstModel, int lastModel, unsigned int mapFileCRC, unsigned int olderCRC )
{
	int i;
	idFile* fp;
	idStr name;

	name = filename;
	name.SetFileExtension( CM_FILE_EXT );

	common->Printf( "writing %s\n", name.c_str() );

	if( cm_writeBinary.GetBool() )
	{
		return WriteCompiledModels( filename, models + firstModel, lastModel - firstModel, mapFileCRC, olderCRC );
	}

	fp = fileSystem->OpenFileWrite( name, "fs_basepath" );
	if( !fp )
	{
		common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelsToFile: Error opening file %s\n", name.c_str() );
		return false;
	}

	//puncho - TC1: own the file through checked completion or abort.
	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( fp );
	fp = &bufferedFile;

	// write file id and version
	fp->WriteFloatString( "%s \"%s\"\n\n", CM_FILEID, CM_FILEVERSION );
	// write the map file crc
	fp->WriteFloatString( "%u\n\n", mapFileCRC );

	// write the collision models
	for( i = firstModel; i < lastModel; i++ )
	{
		WriteCollisionModel( fp, models[ i ] );
	}

	//puncho - TC1
	if( !bufferedFile.Close() )
	{
		common->Warning( "Error writing %s", name.c_str() );
		return false;
	}

	CM_RemoveStaleCollisionCaches( filename, olderCRC );

	return true;
}

/*
================
idCollisionModelManagerLocal::WriteCollisionModelForMapEntity
================
*/
bool idCollisionModelManagerLocal::WriteCollisionModelForMapEntity( const idMapEntity* mapEnt, const char* filename, const bool testTraceModel )
{
	idFile* fp;
	idStr name;
	cm_model_t* model;

	SetupHash();
	model = CollisionModelForMapEntity( mapEnt );
	if( model == NULL )
	{
		return false;
	}
	model->name = filename;

	name = filename;
	name.SetFileExtension( CM_FILE_EXT );

	common->Printf( "writing %s\n", name.c_str() );

	if( cm_writeBinary.GetBool() )
	{
		if( !WriteCompiledModels( filename, &model, 1, 0u, 0u ) )
		{
			FreeModel( model );
			return false;
		}
	}
	else
	{
		fp = fileSystem->OpenFileWrite( name, "fs_basepath" );
		if( !fp )
		{
			common->Printf( "idCollisionModelManagerLocal::WriteCollisionModelForMapEntity: Error opening file %s\n", name.c_str() );
			FreeModel( model );
			return false;
		}

		//puncho - TC1
		idFile_WriteBuffer bufferedFile;
		bufferedFile.Init( fp );
		fp = &bufferedFile;

		// write file id and version
		fp->WriteFloatString( "%s \"%s\"\n\n", CM_FILEID, CM_FILEVERSION );
		// write the map file crc
		fp->WriteFloatString( "%u\n\n", 0 );

		// write the collision model
		WriteCollisionModel( fp, model );

		//puncho - TC1
		if( !bufferedFile.Close() )
		{
			FreeModel( model );
			common->Warning( "Error writing %s", name.c_str() );
			return false;
		}

		CM_RemoveStaleCollisionCaches( filename, 0u );
	}

	if( testTraceModel )
	{
		idTraceModel trm;
		TrmFromModel( model, trm );
	}

	FreeModel( model );

	return true;
}


/*
===============================================================================

Loading of collision model file

===============================================================================
*/

/*
================
idCollisionModelManagerLocal::ParseVertices
================
*/
bool idCollisionModelManagerLocal::ParseVertices( idLexer* src, cm_model_t* model )
{
	if( model->vertices != NULL || !src->ExpectTokenString( "{" ) )
	{
		return false;
	}
	const int count = src->ParseInt();
	if( src->HadError() || count < 0 || ( uint32 )count > CMBM_MAX_VERTICES )
	{
		return false;
	}
	model->numVertices = count;
	model->maxVertices = count;
	if( count > 0 )
	{
		model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( ( size_t )count * sizeof( cm_vertex_t ), TAG_COLLISION );
	}
	for( int i = 0; i < model->numVertices; i++ )
	{
		if( !src->Parse1DMatrix( 3, model->vertices[i].p.ToFloatPtr() ) || src->HadError() )
		{
			return false;
		}
		model->vertices[i].side = 0;
		model->vertices[i].sideSet = 0;
		model->vertices[i].checkcount = 0;
	}
	return src->ExpectTokenString( "}" ) != 0 && !src->HadError();
}

/*
================
idCollisionModelManagerLocal::ParseEdges
================
*/
bool idCollisionModelManagerLocal::ParseEdges( idLexer* src, cm_model_t* model )
{
	if( model->edges != NULL || !src->ExpectTokenString( "{" ) )
	{
		return false;
	}
	const int count = src->ParseInt();
	if( src->HadError() || count < 0 || ( uint32 )count > CMBM_MAX_EDGES )
	{
		return false;
	}
	model->numEdges = count;
	model->maxEdges = count;
	if( count > 0 )
	{
		model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( ( size_t )count * sizeof( cm_edge_t ), TAG_COLLISION );
	}
	for( int i = 0; i < model->numEdges; i++ )
	{
		if( !src->ExpectTokenString( "(" ) )
		{
			return false;
		}
		const int v0 = src->ParseInt();
		const int v1 = src->ParseInt();
		if( src->HadError() || !src->ExpectTokenString( ")" ) )
		{
			return false;
		}
		const bool dummyOk = ( i == 0 && model->numVertices == 0 && v0 == 0 && v1 == 0 );
		if( !dummyOk && ( v0 < 0 || v0 >= model->numVertices || v1 < 0 || v1 >= model->numVertices ) )
		{
			return false;
		}
		model->edges[i].vertexNum[0] = v0;
		model->edges[i].vertexNum[1] = v1;
		model->edges[i].side = 0;
		model->edges[i].sideSet = 0;
		model->edges[i].internal = ( unsigned short )src->ParseInt();
		model->edges[i].numUsers = ( unsigned short )src->ParseInt();
		if( src->HadError() )
		{
			return false;
		}
		model->edges[i].normal = vec3_origin;
		model->edges[i].checkcount = 0;
		model->numInternalEdges += model->edges[i].internal;
	}
	return src->ExpectTokenString( "}" ) != 0 && !src->HadError();
}

/*
================
idCollisionModelManagerLocal::ParseNodes
================
*/
cm_node_t* idCollisionModelManagerLocal::ParseNodes( idLexer* src, cm_model_t* model, cm_node_t* parent, int depth )
{
	if( depth > CMBM_MAX_TREE_DEPTH || ( uint32 )model->numNodes >= CMBM_MAX_NODES )
	{
		return NULL;
	}
	if( !src->ExpectTokenString( "(" ) )
	{
		return NULL;
	}
	const int planeType = src->ParseInt();
	const float planeDist = src->ParseFloat();
	if( src->HadError() || !src->ExpectTokenString( ")" ) || ( planeType != -1 && ( planeType < 0 || planeType >= 3 ) ) )
	{
		return NULL;
	}
	model->numNodes++;
	cm_node_t* node = AllocNode( model, model->numNodes < NODE_BLOCK_SIZE_SMALL ? NODE_BLOCK_SIZE_SMALL : NODE_BLOCK_SIZE_LARGE );
	node->brushes = NULL;
	node->polygons = NULL;
	node->parent = parent;
	node->planeType = planeType;
	node->planeDist = planeDist;
	node->children[0] = NULL;
	node->children[1] = NULL;
	if( node->planeType != -1 )
	{
		node->children[0] = ParseNodes( src, model, node, depth + 1 );
		if( node->children[0] == NULL )
		{
			return NULL;
		}
		node->children[1] = ParseNodes( src, model, node, depth + 1 );
		if( node->children[1] == NULL )
		{
			return NULL;
		}
	}
	return node;
}

// False for a NaN too. The tree files such a polygon or brush on one side of a plane and looks for it on the other when it
// is freed. The binary files hold their polygons and brushes in one block, which is freed whole, so their readers need no test.
static bool CM_BoundsInOrder( const idBounds& bounds )
{
	return bounds[0][0] <= bounds[1][0] && bounds[0][1] <= bounds[1][1] && bounds[0][2] <= bounds[1][2];
}

/*
================
idCollisionModelManagerLocal::ParsePolygons
================
*/
bool idCollisionModelManagerLocal::ParsePolygons( idLexer* src, cm_model_t* model, int& blockBytesLeft )
{
	cm_polygon_t* p;
	int i, numEdges;
	idVec3 normal;
	idToken token;

	if( model->node == NULL || model->polygonBlock != NULL )
	{
		return false;
	}
	if( src->CheckTokenType( TT_NUMBER, 0, &token ) )
	{
		const int hintBytes = idMath::ClampInt( 0, blockBytesLeft, token.GetIntValue() );
		blockBytesLeft -= hintBytes;
		const int maxPolysHint = ( hintBytes / 56 ) + 1;
		const int blockBytes = hintBytes + maxPolysHint * ( int )( ( sizeof( idMaterial* ) - sizeof( int ) ) + alignof( cm_polygon_t ) );
		model->polygonBlock = ( cm_polygonBlock_t* ) Mem_ClearedAlloc( sizeof( cm_polygonBlock_t ) + ( size_t )blockBytes, TAG_COLLISION );
		model->polygonBlock->bytesRemaining = blockBytes;
		model->polygonBlock->next = ( ( byte* ) model->polygonBlock ) + sizeof( cm_polygonBlock_t );
	}

	if( !src->ExpectTokenString( "{" ) )
	{
		return false;
	}
	while( !src->CheckTokenString( "}" ) )
	{
		if( src->HadError() || ( uint32 )model->numPolygons >= CMBM_MAX_POLYGONS )
		{
			return false;
		}
		numEdges = src->ParseInt();
		if( src->HadError() )
		{
			return false;
		}
		if( numEdges < CM_MIN_POLYGON_EDGES || numEdges > CM_MAX_POLYGON_EDGES )
		{
			numPolygonsRefused++;
			return false;
		}
		p = AllocPolygon( model, numEdges );
		p->numEdges = numEdges;
		if( !src->ExpectTokenString( "(" ) )
		{
			FreePolygon( model, p );
			return false;
		}
		for( i = 0; i < p->numEdges; i++ )
		{
			const int edgeNum = src->ParseInt();
			if( src->HadError() || edgeNum == 0 || edgeNum == INT32_MIN || abs( edgeNum ) >= model->numEdges )
			{
				FreePolygon( model, p );
				return false;
			}
			p->edges[i] = edgeNum;
		}
		if( !src->ExpectTokenString( ")" ) ||
			!src->Parse1DMatrix( 3, normal.ToFloatPtr() ) )
		{
			FreePolygon( model, p );
			return false;
		}
		p->plane.SetNormal( normal );
		p->plane.SetDist( src->ParseFloat() );
		if( src->HadError() ||
			!src->Parse1DMatrix( 3, p->bounds[0].ToFloatPtr() ) ||
			!src->Parse1DMatrix( 3, p->bounds[1].ToFloatPtr() ) ||
			!src->ExpectTokenType( TT_STRING, 0, &token ) ||
			src->HadError() || token.Length() >= MAX_STRING_CHARS || !CM_BoundsInOrder( p->bounds ) )
		{
			FreePolygon( model, p );
			return false;
		}
		p->material = declManager->FindMaterial( token );
		p->contents = p->material->GetContentFlags();
		p->checkcount = 0;
		R_FilterPolygonIntoTree( model, model->node, NULL, p );
	}
	return !src->HadError();
}

/*
================
idCollisionModelManagerLocal::ParseBrushes
================
*/
bool idCollisionModelManagerLocal::ParseBrushes( idLexer* src, cm_model_t* model, int& blockBytesLeft )
{
	cm_brush_t* b;
	int i, numPlanes;
	idVec3 normal;
	idToken token;

	if( model->node == NULL || model->brushBlock != NULL )
	{
		return false;
	}
	if( src->CheckTokenType( TT_NUMBER, 0, &token ) )
	{
		const int hintBytes = idMath::ClampInt( 0, blockBytesLeft, token.GetIntValue() );
		blockBytesLeft -= hintBytes;
		const int maxBrushesHint = ( hintBytes / 48 ) + 1;
		const int blockBytes = hintBytes + maxBrushesHint * ( int )( ( sizeof( idMaterial* ) - sizeof( int ) ) + alignof( cm_brush_t ) );
		model->brushBlock = ( cm_brushBlock_t* ) Mem_ClearedAlloc( sizeof( cm_brushBlock_t ) + ( size_t )blockBytes, TAG_COLLISION );
		model->brushBlock->bytesRemaining = blockBytes;
		model->brushBlock->next = ( ( byte* ) model->brushBlock ) + sizeof( cm_brushBlock_t );
	}

	if( !src->ExpectTokenString( "{" ) )
	{
		return false;
	}
	while( !src->CheckTokenString( "}" ) )
	{
		if( src->HadError() || ( uint32 )model->numBrushes >= CMBM_MAX_BRUSHES )
		{
			return false;
		}
		numPlanes = src->ParseInt();
		if( src->HadError() || numPlanes < 1 || ( uint32 )numPlanes > CMBM_MAX_BRUSH_PLANES )
		{
			return false;
		}
		b = AllocBrush( model, numPlanes );
		b->numPlanes = numPlanes;
		if( !src->ExpectTokenString( "{" ) )
		{
			FreeBrush( model, b );
			return false;
		}
		for( i = 0; i < b->numPlanes; i++ )
		{
			if( !src->Parse1DMatrix( 3, normal.ToFloatPtr() ) )
			{
				FreeBrush( model, b );
				return false;
			}
			b->planes[i].SetNormal( normal );
			b->planes[i].SetDist( src->ParseFloat() );
			if( src->HadError() )
			{
				FreeBrush( model, b );
				return false;
			}
		}
		if( !src->ExpectTokenString( "}" ) ||
			!src->Parse1DMatrix( 3, b->bounds[0].ToFloatPtr() ) ||
			!src->Parse1DMatrix( 3, b->bounds[1].ToFloatPtr() ) ||
			!src->ReadToken( &token ) ||
			src->HadError() || !CM_BoundsInOrder( b->bounds ) )
		{
			FreeBrush( model, b );
			return false;
		}
		if( token.type == TT_NUMBER )
		{
			b->contents = token.GetIntValue();		// old .cm files use a single integer
		}
		else if( token.type != TT_STRING || !ContentsFromString( token, b->contents, src->GetFileName(), src->GetLineNum() ) )
		{
			FreeBrush( model, b );
			return false;
		}
		b->checkcount = 0;
		b->primitiveNum = 0;
		b->material = NULL;
		R_FilterBrushIntoTree( model, model->node, NULL, b );
	}
	return !src->HadError();
}

/*
================
idCollisionModelManagerLocal::ParseCollisionModelObject
================
*/
cm_model_t* idCollisionModelManagerLocal::ParseCollisionModelObject( idLexer* src, int& blockBytesLeft )
{
	idToken token;
	if( !src->ExpectTokenType( TT_STRING, 0, &token ) || !src->ExpectTokenString( "{" ) )
	{
		return NULL;
	}

	cm_model_t* model = AllocModel();
	model->name = token;
	while( !src->CheckTokenString( "}" ) )
	{
		if( !src->ReadToken( &token ) || src->HadError() )
		{
			FreeModel( model );
			return NULL;
		}

		if( token == "vertices" )
		{
			if( !ParseVertices( src, model ) )
			{
				FreeModel( model );
				return NULL;
			}
			continue;
		}

		if( token == "edges" )
		{
			if( !ParseEdges( src, model ) )
			{
				FreeModel( model );
				return NULL;
			}
			continue;
		}

		if( token == "nodes" )
		{
			if( model->node != NULL || !src->ExpectTokenString( "{" ) )
			{
				FreeModel( model );
				return NULL;
			}
			model->node = ParseNodes( src, model, NULL, 0 );
			if( model->node == NULL || !src->ExpectTokenString( "}" ) )
			{
				FreeModel( model );
				return NULL;
			}
			continue;
		}

		if( token == "polygons" )
		{
			if( !ParsePolygons( src, model, blockBytesLeft ) )
			{
				FreeModel( model );
				return NULL;
			}
			continue;
		}

		if( token == "brushes" )
		{
			if( !ParseBrushes( src, model, blockBytesLeft ) )
			{
				FreeModel( model );
				return NULL;
			}
			continue;
		}

		FreeModel( model );
		return NULL;
	}
	if( model->node == NULL || src->HadError() )
	{
		FreeModel( model );
		return NULL;
	}
	// calculate edge normals
	NextCheckCount();
	CalculateEdgeNormals( model, model->node );
	// get model bounds from brush and polygon bounds
	CM_GetNodeBounds( &model->bounds, model->node );
	// get model contents
	model->contents = CM_GetNodeContents( model->node );
	// total memory used by this model
	model->usedMemory = model->numVertices * sizeof( cm_vertex_t ) +
						model->numEdges * sizeof( cm_edge_t ) +
						model->polygonMemory +
						model->brushMemory +
						model->numNodes * sizeof( cm_node_t ) +
						model->numPolygonRefs * sizeof( cm_polygonRef_t ) +
						model->numBrushRefs * sizeof( cm_brushRef_t );

	NumberPolygons( model );	//puncho - OQ-B4

	return model;
}

/*
================
idCollisionModelManagerLocal::ParseTextContainerModels
================
*/
bool idCollisionModelManagerLocal::ParseTextContainerModels( const char* fileName, unsigned int mapFileCRC, unsigned int olderCRC, int maxAllowedModels, idList< cm_model_t*, TAG_COLLISION >& outModels, uint32* outCRC )
{
	outModels.Clear();
	idLexer src( fileName, LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE | LEXFL_NOERRORS | LEXFL_NOFATALERRORS );
	if( !src.IsLoaded() )
	{
		return false;
	}

	idToken token;
	if( !src.ExpectTokenString( CM_FILEID ) )
	{
		common->Warning( "%s, line %d: not a CM file, file refused", fileName, src.GetLineNum() );
		return false;
	}
	if( !src.ReadToken( &token ) || token != CM_FILEVERSION )
	{
		common->Warning( "%s, line %d: version '%s' instead of '%s', file refused", fileName, src.GetLineNum(), token.c_str(), CM_FILEVERSION );
		return false;
	}
	if( !src.ExpectTokenType( TT_NUMBER, TT_INTEGER, &token ) )
	{
		common->Warning( "%s, line %d: missing map file CRC, file refused", fileName, src.GetLineNum() );
		return false;
	}

	const uint32 crc = ( uint32 )token.GetUnsignedLongValue();
	if( outCRC != NULL )
	{
		*outCRC = crc;
	}
	if( mapFileCRC != 0 && crc != mapFileCRC && crc != olderCRC )
	{
		common->Printf( "%s is out of date\n", fileName );
		return false;
	}

	int blockBytesLeft = CM_TextBlockBytes( fileSystem->ReadFile( fileName, NULL ) );
	while( src.ReadToken( &token ) )
	{
		if( token != "collisionModel" )
		{
			common->Warning( "%s, line %d: bad token \"%s\", file refused", fileName, src.GetLineNum(), token.c_str() );
			FreeModelList( outModels );
			return false;
		}
		if( outModels.Num() >= maxAllowedModels )
		{
			common->Warning( "%s, line %d: exceeds %d available model slots, file refused", fileName, src.GetLineNum(), Max( 0, maxAllowedModels ) );
			FreeModelList( outModels );
			return false;
		}
		cm_model_t* model = ParseCollisionModelObject( &src, blockBytesLeft );
		if( model == NULL )
		{
			common->Warning( "%s, line %d: collision model %d is damaged, file refused", fileName, src.GetLineNum(), outModels.Num() );
			FreeModelList( outModels );
			return false;
		}
		outModels.Append( model );
	}

	if( src.HadError() )
	{
		common->Warning( "%s, line %d: trailing syntax error, file refused", fileName, src.GetLineNum() );
		FreeModelList( outModels );
		return false;
	}
	if( outModels.Num() == 0 )
	{
		common->Warning( "%s: no collision models, file refused", fileName );
		return false;
	}
	return true;
}

/*
================
idCollisionModelManagerLocal::ReadBinaryContainerV2
================
*/
bool idCollisionModelManagerLocal::ReadBinaryContainerV2( idFile* fileIn, const char* debugName, unsigned int mapFileCRC, unsigned int olderCRC, ID_TIME_T expectedTimeStamp, bool requireAsciiCacheFlag, bool silentCacheMiss, int maxAllowedModels, idList< cm_model_t*, TAG_COLLISION >& outModels, uint32* outCRC )
{
	outModels.Clear();
	const char* label = ( debugName != NULL && debugName[0] != '\0' ) ? debugName : ( fileIn != NULL ? fileIn->GetName() : "<memory>" );
	if( fileIn == NULL )
	{
		return false;
	}

	auto refuse = [&]( const char* fmt, ... ) -> bool
	{
		if( !silentCacheMiss )
		{
			char msg[512];
			va_list args;
			va_start( args, fmt );
			idStr::vsnPrintf( msg, sizeof( msg ), fmt, args );
			va_end( args );
			common->Warning( "CMBF %s: %s", label, msg );
		}
		FreeModelList( outModels );
		return false;
	};

	const int fileLen = fileIn->Length();
	const int startPos = fileIn->Tell();
	if( fileLen < 0 || startPos < 0 || startPos > fileLen || ( fileLen - startPos ) < ( int )sizeof( cmbfContainerHeader_t ) )
	{
		return refuse( "truncated container header (%d of %d bytes)", ( fileLen >= startPos && startPos >= 0 ) ? ( fileLen - startPos ) : 0, ( int )sizeof( cmbfContainerHeader_t ) );
	}

	cmbfContainerHeader_t hdr;
	if( fileIn->Read( &hdr, sizeof( hdr ) ) != ( int )sizeof( hdr ) )
	{
		return refuse( "failed reading container header" );
	}
	CM_SwapContainerHeaderLittle( hdr );

	if( memcmp( hdr.magic, "CMBF", 4 ) != 0 )
	{
		return refuse( "invalid container magic" );
	}
	if( hdr.version != CMBF_VERSION )
	{
		return refuse( "unsupported container version %u (expected %u)", hdr.version, CMBF_VERSION );
	}
	if( ( hdr.flags & ~CMBF_FLAG_FROM_ASCII_CACHE ) != 0 || hdr.numSections != 0 )
	{
		return refuse( "unsupported container flags 0x%x or non-zero numSections %u", hdr.flags, hdr.numSections );
	}
	if( requireAsciiCacheFlag && ( hdr.flags & CMBF_FLAG_FROM_ASCII_CACHE ) == 0 )
	{
		return false;
	}
	if( outCRC != NULL )
	{
		*outCRC = hdr.mapFileCRC;
	}
	if( mapFileCRC != 0 && hdr.mapFileCRC != mapFileCRC && hdr.mapFileCRC != olderCRC )
	{
		if( !silentCacheMiss )
		{
			common->Printf( "%s is out of date\n", label );
		}
		return false;
	}
	if( requireAsciiCacheFlag && !fileSystem->InProductionMode() )
	{
		if( expectedTimeStamp == FILE_NOT_FOUND_TIMESTAMP || hdr.sourceTimeStamp != ( int64 )expectedTimeStamp )
		{
			return false;
		}
	}
	if( hdr.numModels == 0 )
	{
		return refuse( "no collision models" );
	}
	if( maxAllowedModels < 0 || hdr.numModels > ( uint32 )maxAllowedModels )
	{
		common->Warning( "idCollisionModelManagerLocal::LoadCollisionModelFile: %s holds %u models, %d free (CM_MODEL_MAX_NORMAL %d of MAX_CM_MODELS %d): container refused", label, hdr.numModels, Max( 0, maxAllowedModels ), CM_MODEL_MAX_NORMAL, MAX_CM_MODELS );
		return false;
	}

	const uint64 availAfterHdr = ( uint64 )( fileLen - fileIn->Tell() );
	if( ( uint64 )hdr.numModels * ( sizeof( cmbmModelHeader_t ) + 2ULL * sizeof( uint32 ) ) > availAfterHdr )
	{
		return refuse( "truncated container (%u models exceed %llu remaining bytes)", hdr.numModels, ( unsigned long long )availAfterHdr );
	}

	outModels.Resize( ( int )hdr.numModels );
	idList< const idMaterial*, TAG_COLLISION > changedMaterials;
	for( uint32 i = 0; i < hdr.numModels; i++ )
	{
		cm_model_t* model = ReadBinaryModelV2( fileIn, label, 0, false, false, &changedMaterials );
		if( model == NULL )
		{
			FreeModelList( outModels );
			return false;
		}
		outModels.Append( model );
	}

	if( fileIn->Tell() != fileLen )
	{
		return refuse( "%d trailing unexpected bytes after %u models", fileLen - fileIn->Tell(), hdr.numModels );
	}

	// a compiled map's own .cm: polygons take the contents of their material as it is now, brushes keep the compiled ones
	if( mapFileCRC != 0 && ( hdr.flags & CMBF_FLAG_FROM_ASCII_CACHE ) == 0 && changedMaterials.Num() > 0 )
	{
		common->Warning( "%s: the contents of %d material(s) changed since it was compiled ( %s ), and its brushes keep the old ones: run rbdmap again", label, changedMaterials.Num(), changedMaterials[0]->GetName() );
	}

	return true;
}

/*
================
idCollisionModelManagerLocal::ReadLegacyBcmContainerV100

Kept solely for reading version 100 .bcm collision files inside stock .resources archives when no .cm exists.
================
*/
bool idCollisionModelManagerLocal::ReadLegacyBcmContainerV100( idFile* fileIn, const char* debugName, unsigned int mapFileCRC, unsigned int olderCRC, int maxAllowedModels, idList< cm_model_t*, TAG_COLLISION >& outModels, uint32* outCRC )
{
	outModels.Clear();
	const char* label = ( debugName != NULL && debugName[0] != '\0' ) ? debugName : ( fileIn != NULL ? fileIn->GetName() : "<memory>" );
	if( fileIn == NULL || fileIn->Length() - fileIn->Tell() < 26 )
	{
		common->Warning( "BCM v100 %s: truncated container header", label );
		return false;
	}

	int numEntries = 0;
	idStr storedMapName;
	unsigned int crc = 0;
	idStr fileID;
	idStr fileVersion;
	if( fileIn->ReadBig( numEntries ) != sizeof( numEntries ) ||
		!CM_ReadStringV100( fileIn, storedMapName, ( int )CMBM_MAX_NAME_LEN ) ||
		fileIn->ReadBig( crc ) != sizeof( crc ) ||
		!CM_ReadStringV100( fileIn, fileID, 31 ) ||
		!CM_ReadStringV100( fileIn, fileVersion, 31 ) ||
		fileID != CM_FILEID || fileVersion != CM_FILEVERSION || numEntries <= 0 )
	{
		common->Warning( "BCM v100 %s: invalid container header", label );
		return false;
	}
	if( outCRC != NULL )
	{
		*outCRC = crc;
	}
	if( mapFileCRC != 0 && crc != mapFileCRC && crc != olderCRC )
	{
		common->Printf( "%s is out of date\n", label );
		return false;
	}
	if( maxAllowedModels < 0 || numEntries > maxAllowedModels )
	{
		common->Warning( "idCollisionModelManagerLocal::LoadCollisionModelFile: %s holds %d models, %d free (CM_MODEL_MAX_NORMAL %d of MAX_CM_MODELS %d): cache refused", label, numEntries, Max( 0, maxAllowedModels ), CM_MODEL_MAX_NORMAL, MAX_CM_MODELS );
		return false;
	}

	outModels.Resize( numEntries );
	for( int i = 0; i < numEntries; i++ )
	{
		cm_model_t* model = LoadBinaryModelFromFile_V100( fileIn, FILE_NOT_FOUND_TIMESTAMP );
		if( model == NULL )
		{
			FreeModelList( outModels );
			return false;
		}
		outModels.Append( model );
	}
	return true;
}

/*
================
idCollisionModelManagerLocal::TryLoadCmFile
================
*/
bool idCollisionModelManagerLocal::TryLoadCmFile( idFile* cmFile, const char* cmFileName, const char* cmbFileName, unsigned int mapFileCRC, unsigned int olderCRC, int maxAllowedModels, idList< cm_model_t*, TAG_COLLISION >& outModels )
{
	outModels.Clear();
	const cmFileKind_t kind = CM_SniffCollisionFile( cmFile, cmFileName, true );
	if( kind == CM_KIND_CMBF )
	{
		// whole into memory: the reader takes thousands of small pieces
		const int length = cmFile->Length();
		idFile_Memory binaryFile( cmFileName );
		binaryFile.SetLength( length );
		if( cmFile->Read( binaryFile.GetDataPtr(), length ) != length )
		{
			common->Warning( "%s: failed reading collision file", cmFileName );
			return false;
		}
		binaryFile.MakeReadOnly();
		return ReadBinaryContainerV2( &binaryFile, cmFileName, mapFileCRC, olderCRC, 0, false, false, maxAllowedModels, outModels );
	}
	if( kind != CM_KIND_TEXT_CM )
	{
		if( kind != CM_KIND_INVALID )
		{
			common->Warning( "%s: unexpected binary format in .cm collision file", cmFileName );
		}
		return false;
	}

	// Legacy ASCII .cm: check generated/<name>.cmb CMBF v2 cache against the resolved .cm timestamp.
	const ID_TIME_T cmTimeStamp = fileSystem->GetTimestamp( cmFileName );
	{
		idFileLocal cmbFile( fileSystem->OpenFileReadMemory( cmbFileName ) );
		if( cmbFile != NULL && CM_SniffCollisionFile( cmbFile, cmbFileName, false ) == CM_KIND_CMBF )
		{
			if( ReadBinaryContainerV2( cmbFile, cmbFileName, mapFileCRC, olderCRC, cmTimeStamp, true, true, maxAllowedModels, outModels ) )
			{
				return true;
			}
		}
	}

	const bool loadPhaseTimes = dmap_phaseTimes.GetBool();
	const int loadPhaseStart = loadPhaseTimes ? Sys_Milliseconds() : 0;

	uint32 parsedCRC = 0;
	if( !ParseTextContainerModels( cmFileName, mapFileCRC, olderCRC, maxAllowedModels, outModels, &parsedCRC ) )
	{
		return false;
	}

	// the cache carries what its text carries, and so is taken exactly when the text would be
	const uint32 cacheCRC = parsedCRC;
	WriteBinaryContainerV2( cmbFileName, outModels.Ptr(), outModels.Num(), cacheCRC, CMBF_FLAG_FROM_ASCII_CACHE, cmTimeStamp );

	if( loadPhaseTimes )
	{
		common->Printf( "load phase cmb %i\n", Sys_Milliseconds() - loadPhaseStart );
	}
	return true;
}

/*
================
idCollisionModelManagerLocal::LoadCollisionModelFile
================
*/
bool idCollisionModelManagerLocal::LoadCollisionModelFile( const char* name, unsigned int mapFileCRC, unsigned int olderCRC )
{
	idStrStatic< MAX_OSPATH > baseFileName = name;
	if( gltfManager::IsGltfFile( baseFileName ) )
	{
		// only file.glb#mesh loses its mesh: the old form file.mesh.glb has a file.mesh.cm of its own
		idStr stripped = baseFileName;
		gltfManager::StripIdentifier( stripped );
		baseFileName = stripped;
	}

	idStrStatic< MAX_OSPATH > cmFileName = baseFileName;
	cmFileName.SetFileExtension( CM_FILE_EXT );

	idStrStatic< MAX_OSPATH > cmbFileName = baseFileName;
	cmbFileName.Insert( "generated/", 0 );
	cmbFileName.SetFileExtension( CM_BINARYFILE_EXT );

	idStrStatic< MAX_OSPATH > bcmFileName = baseFileName;
	bcmFileName.Insert( "generated/", 0 );
	bcmFileName.SetFileExtension( CM_LEGACY_BCM_EXT );

	if( numModels < 0 || numModels > CM_MODEL_MAX_NORMAL )
	{
		return false;
	}
	const int maxAllowed = CM_MODEL_MAX_NORMAL - numModels;
	idList< cm_model_t*, TAG_COLLISION > loadedModels;

	// Step 1: Try <name>.cm first (direct CMBF v2, or ASCII cached to generated/<name>.cmb).
	{
		// not into memory: a text .cm is many megabytes, and with a current cache only its first bytes are looked at
		idFileLocal cmFile( fileSystem->OpenFileRead( cmFileName ) );
		if( cmFile != NULL )
		{
			if( TryLoadCmFile( cmFile, cmFileName, cmbFileName, mapFileCRC, olderCRC, maxAllowed, loadedModels ) )
			{
				for( int i = 0; i < loadedModels.Num(); i++ )
				{
					models[ numModels++ ] = loadedModels[i];
				}
				return true;
			}
			FreeModelList( loadedModels );
			if( mapFileCRC == 0 )
			{
				return false;
			}
			// the map's own .cm is there and is not of this map: a cache that agrees in the plain checksum alone
			// ( the stock .bcm of an edited stock map ) proves nothing more. Only the full value from here on
			olderCRC = mapFileCRC;
		}
	}

	// Step 2: Try generated/<name>.cmb (CMBF v2 cache / stripped container).
	if( mapFileCRC == 0 && !fileSystem->InProductionMode() )
	{
		return false;	// without its .cm a model's cache has nothing to prove it current; .bcmodel and the render model follow
	}
	{
		idFileLocal cmbFile( fileSystem->OpenFileReadMemory( cmbFileName ) );
		if( cmbFile != NULL )
		{
			const cmFileKind_t cmbKind = CM_SniffCollisionFile( cmbFile, cmbFileName, true );
			if( cmbKind == CM_KIND_CMBF && ReadBinaryContainerV2( cmbFile, cmbFileName, mapFileCRC, olderCRC, 0, false, false, maxAllowed, loadedModels ) )
			{
				for( int i = 0; i < loadedModels.Num(); i++ )
				{
					models[ numModels++ ] = loadedModels[i];
				}
				return true;
			}
			if( cmbKind != CM_KIND_CMBF && cmbKind != CM_KIND_INVALID )
			{
				common->Warning( "%s: unexpected collision format in .cmb file", cmbFileName.c_str() );
			}
			FreeModelList( loadedModels );
			if( mapFileCRC == 0 )
			{
				return false;
			}
		}
	}

	// Step 3: Read-only legacy version 100 generated/<name>.bcm fallback (stock .resources or pre-CQ6 builds).
	idFileLocal bcmFile( fileSystem->OpenFileReadMemory( bcmFileName ) );
	if( bcmFile == NULL )
	{
		return false;
	}

	const cmFileKind_t bcmKind = CM_SniffCollisionFile( bcmFile, bcmFileName, true );
	if( bcmKind != CM_KIND_BCM_V100 )
	{
		if( bcmKind != CM_KIND_INVALID )
		{
			common->Warning( "%s: unexpected collision format in legacy .bcm file", bcmFileName.c_str() );
		}
		return false;
	}
	if( !ReadLegacyBcmContainerV100( bcmFile, bcmFileName, mapFileCRC, olderCRC, maxAllowed, loadedModels ) )
	{
		return false;
	}

	for( int i = 0; i < loadedModels.Num(); i++ )
	{
		models[ numModels++ ] = loadedModels[i];
	}
	return true;
}

#if !defined( ID_RETAIL )

bool idCollisionModelManagerLocal::ModelsByteEqual( const cm_model_t* a, const cm_model_t* b )
{
	if( a == NULL || b == NULL || a->numPolygonIds != a->numPolygons || b->numPolygonIds != b->numPolygons )
	{
		return false;
	}
	for( int i = 0; i < a->numPolygonIds; i++ )
	{
		if( PolygonId( a, a->polygonsById[i] ) != i )
		{
			return false;
		}
	}
	for( int i = 0; i < b->numPolygonIds; i++ )
	{
		if( PolygonId( b, b->polygonsById[i] ) != i )
		{
			return false;
		}
	}

	idFile_Memory memA( "cmVerifyA" );
	idFile_Memory memB( "cmVerifyB" );
	memA.SetGranularity( 1 << 18 );
	memB.SetGranularity( 1 << 18 );
	if( !WriteBinaryModelV2( a, &memA, 0 ) || !WriteBinaryModelV2( b, &memB, 0 ) )
	{
		return false;
	}
	return ( memA.Length() == memB.Length() ) &&
		( memA.Length() == 0 || memcmp( memA.GetDataPtr(), memB.GetDataPtr(), ( size_t )memA.Length() ) == 0 );
}

bool idCollisionModelManagerLocal::VerifyWrittenBinaryContainer( const char* fileName, cm_model_t* const* expectedModels, int expectedCount, unsigned int expectedCRC )
{
	idFileLocal file( fileSystem->OpenFileReadMemory( fileName ) );
	if( file == NULL )
	{
		common->Warning( "cm_binaryVerify: failed to re-open written binary %s", fileName );
		return false;
	}

	idList< cm_model_t*, TAG_COLLISION > roundTrip;
	uint32 readCRC = 0;
	if( CM_SniffCollisionFile( file, fileName, true ) != CM_KIND_CMBF ||
		!ReadBinaryContainerV2( file, fileName, expectedCRC, expectedCRC, 0, false, false, CM_MODEL_MAX_NORMAL, roundTrip, &readCRC ) )
	{
		common->Warning( "cm_binaryVerify: failed reading back %s", fileName );
		return false;
	}

	bool ok = ( roundTrip.Num() == expectedCount ) && ( readCRC == ( uint32 )expectedCRC );
	int badModel = -1;
	for( int i = 0; i < roundTrip.Num() && ok; i++ )
	{
		if( !ModelsByteEqual( expectedModels[i], roundTrip[i] ) )
		{
			ok = false;
			badModel = i;
		}
	}
	FreeModelList( roundTrip );

	if( !ok )
	{
		common->Warning( "cm_binaryVerify FAILED on %s (badModel %d)", fileName, badModel );
		return false;
	}
	common->Printf( "cm_binaryVerify: %s (%d models, crc %u) PASS\n", fileName, expectedCount, ( uint32 )expectedCRC );
	return true;
}

bool idCollisionModelManagerLocal::LoadContainerForTool( const char* path, bool binaryOnly, idList< cm_model_t*, TAG_COLLISION >& outModels, uint32& outCRC )
{
	outModels.Clear();
	outCRC = 0;

	idFileLocal file( fileSystem->OpenFileReadMemory( path ) );
	if( file == NULL )
	{
		return false;
	}

	switch( CM_SniffCollisionFile( file, path, true ) )
	{
		case CM_KIND_CMBF:
			return ReadBinaryContainerV2( file, path, 0, 0, 0, false, false, CM_MODEL_MAX_NORMAL, outModels, &outCRC );

		case CM_KIND_CMBM:
		{
			cm_model_t* m = ReadBinaryModelV2( file, path, FILE_NOT_FOUND_TIMESTAMP, false, true );
			if( m == NULL )
			{
				return false;
			}
			outModels.Append( m );
			return true;
		}

		case CM_KIND_BCM_V100:
			return ReadLegacyBcmContainerV100( file, path, 0, 0, CM_MODEL_MAX_NORMAL, outModels, &outCRC );

		case CM_KIND_BCMODEL_V100:
		{
			cm_model_t* m = LoadBinaryModelFromFile_V100( file, FILE_NOT_FOUND_TIMESTAMP );
			if( m == NULL )
			{
				return false;
			}
			outModels.Append( m );
			return true;
		}

		case CM_KIND_TEXT_CM:
			if( binaryOnly )
			{
				common->Warning( "%s: expected binary collision file, found ASCII CM", path );
				return false;
			}
			return ParseTextContainerModels( path, 0, 0, CM_MODEL_MAX_NORMAL, outModels, &outCRC );

		default:
			return false;
	}
}

/*
================
idCollisionModelManagerLocal::VerifyBinaryCommand
================
*/
bool idCollisionModelManagerLocal::VerifyBinaryCommand( const idCmdArgs& args )
{
	if( args.Argc() != 3 )
	{
		common->Printf( "usage: cmVerifyBinary <fileA> <fileB>\n" );
		return false;
	}

	idList< cm_model_t*, TAG_COLLISION > listA, listB;
	uint32 crcA = 0, crcB = 0;
	if( !LoadContainerForTool( args.Argv( 1 ), false, listA, crcA ) )
	{
		common->Warning( "cmVerifyBinary: failed to load '%s'", args.Argv( 1 ) );
		return false;
	}
	if( !LoadContainerForTool( args.Argv( 2 ), false, listB, crcB ) )
	{
		FreeModelList( listA );
		common->Warning( "cmVerifyBinary: failed to load '%s'", args.Argv( 2 ) );
		return false;
	}

	bool pass = ( listA.Num() == listB.Num() ) && ( crcA == crcB );
	int firstBad = -1;
	const int commonCount = Min( listA.Num(), listB.Num() );
	for( int i = 0; i < commonCount; i++ )
	{
		if( !ModelsByteEqual( listA[i], listB[i] ) )
		{
			pass = false;
			if( firstBad < 0 )
			{
				firstBad = i;
			}
			break;
		}
	}

	if( pass )
	{
		common->Printf( "cmVerifyBinary: %s (%d models, crc %u) vs %s (%d models, crc %u) -> PASS\n",
			args.Argv( 1 ), listA.Num(), crcA, args.Argv( 2 ), listB.Num(), crcB );
	}
	else if( firstBad >= 0 )
	{
		common->Printf( "cmVerifyBinary: %s (%d models, crc %u) vs %s (%d models, crc %u) -> FAIL (model %d '%s' differs)\n",
			args.Argv( 1 ), listA.Num(), crcA, args.Argv( 2 ), listB.Num(), crcB, firstBad, listA[firstBad]->name.c_str() );
	}
	else
	{
		common->Printf( "cmVerifyBinary: %s (%d models, crc %u) vs %s (%d models, crc %u) -> FAIL (%s)\n",
			args.Argv( 1 ), listA.Num(), crcA, args.Argv( 2 ), listB.Num(), crcB,
			( listA.Num() != listB.Num() ) ? "model count" : "crc" );
	}

	FreeModelList( listA );
	FreeModelList( listB );
	return pass;
}

/*
================
idCollisionModelManagerLocal::DumpTextCommand
================
*/
bool idCollisionModelManagerLocal::DumpTextCommand( const idCmdArgs& args )
{
	if( args.Argc() < 2 || args.Argc() > 3 )
	{
		common->Printf( "usage: cmDumpText <binary_cm_cmb_or_bcm> [output_txt_path]\n" );
		return false;
	}

	idStr inPath = args.Argv( 1 );
	inPath.BackSlashesToSlashes();
	idStr ext;
	inPath.ExtractFileExtension( ext );
	if( ext.IsEmpty() )
	{
		idStr base = inPath;
		if( base.Find( '/' ) < 0 )
		{
			base = "maps/" + base;
		}
		idStr cmPath = base;
		cmPath.SetFileExtension( CM_FILE_EXT );
		idStr cmbPath = "generated/" + base;
		cmbPath.SetFileExtension( CM_BINARYFILE_EXT );
		idFileLocal probeCm( fileSystem->OpenFileRead( cmPath ) );
		if( probeCm != NULL )
		{
			inPath = cmPath;
		}
		else
		{
			idFileLocal probeCmb( fileSystem->OpenFileRead( cmbPath ) );
			if( probeCmb != NULL )
			{
				inPath = cmbPath;
			}
			else
			{
				inPath = "generated/" + base;
				inPath.SetFileExtension( CM_LEGACY_BCM_EXT );
			}
		}
	}

	idList< cm_model_t*, TAG_COLLISION > dumpModels;
	uint32 crc = 0;
	if( !LoadContainerForTool( inPath, true, dumpModels, crc ) )
	{
		if( fileSystem->GetFileLength( inPath ) < 0 )
		{
			common->Warning( "cmDumpText: there is no file '%s'", ext.IsEmpty() ? args.Argv( 1 ) : inPath.c_str() );
			return false;
		}
		common->Warning( "cmDumpText: '%s' is not a valid binary collision file", inPath.c_str() );
		return false;
	}

	idStr outPath = ( args.Argc() == 3 ) ? idStr( args.Argv( 2 ) ) : ( inPath + ".txt" );
	outPath.BackSlashesToSlashes();

	idFile* fp = fileSystem->OpenFileWrite( outPath, "fs_basepath" );
	if( fp == NULL )
	{
		FreeModelList( dumpModels );
		common->Warning( "cmDumpText: failed opening '%s' for writing", outPath.c_str() );
		return false;
	}

	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( fp );
	bufferedFile.WriteFloatString( "%s \"%s\"\n\n", CM_FILEID, CM_FILEVERSION );
	bufferedFile.WriteFloatString( "%u\n\n", crc );
	for( int i = 0; i < dumpModels.Num(); i++ )
	{
		WriteCollisionModel( &bufferedFile, dumpModels[i] );
	}
	const bool closedOk = bufferedFile.Close();
	const int dumpedCount = dumpModels.Num();
	FreeModelList( dumpModels );

	if( !closedOk )
	{
		common->Warning( "cmDumpText: error writing '%s'", outPath.c_str() );
		return false;
	}

	common->Printf( "cmDumpText: wrote %d models (crc %u) from %s to %s\n", dumpedCount, crc, inPath.c_str(), outPath.c_str() );
	return true;
}

bool CM_VerifyBinary( const idCmdArgs& args )
{
	return collisionModelManagerLocal.VerifyBinaryCommand( args );
}

bool CM_DumpText( const idCmdArgs& args )
{
	return collisionModelManagerLocal.DumpTextCommand( args );
}

CONSOLE_COMMAND( cmVerifyBinary, "verifies two collision files for byte-exact CMBM v2 equivalence", idCmdSystem::ArgCompletion_MapName )
{
	collisionModelManagerLocal.VerifyBinaryCommand( args );
}

CONSOLE_COMMAND( cmDumpText, "exports a binary CMBF/CMBM/BCM collision file to human-readable ASCII .cm.txt", idCmdSystem::ArgCompletion_MapName )
{
	collisionModelManagerLocal.DumpTextCommand( args );
}

#endif /* !ID_RETAIL */
