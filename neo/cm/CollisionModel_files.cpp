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
#include "CollisionModel_ubc.h"
#include "CollisionModel_share.h"
#include "../framework/BinaryContainer.h"
#include "../framework/AtomicFileStage.h"
#include "../framework/PositionedIO.h"
#include "../framework/Prefetch.h"
#include "../renderer/Model_gltf.h"
#include <climits>
#include <cstdint>
#include <cstring>

extern idCVar dmap_phaseTimes; //puncho - TC0

#define CM_FILE_EXT			"cm"
#define CM_BINARYFILE_EXT	"bcm"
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
idCollisionModelManagerLocal::CountPolygonMemory_r
================
*/
int idCollisionModelManagerLocal::CountPolygonMemory_r( const cm_node_t* node, cmVisitedSet_t& visited ) const
{
	const cm_polygonRef_t* pref;
	const cm_polygon_t* p;
	int memory;

	memory = 0;
	for( pref = node->polygons; pref; pref = pref->next )
	{
		p = pref->p;
		if( !visited.Visit( p ) )
		{
			continue;
		}

		memory += ( int )CM_AlignedPolygonSize( p->numEdges );
	}
	if( node->planeType != -1 )
	{
		memory += CountPolygonMemory_r( node->children[0], visited );
		memory += CountPolygonMemory_r( node->children[1], visited );
	}
	return memory;
}

/*
================
idCollisionModelManagerLocal::CountPolygonMemory
================
*/
int idCollisionModelManagerLocal::CountPolygonMemory( cm_node_t* node, int expectedPolygons ) const
{
	if( node == NULL )
	{
		return 0;
	}
	cmVisitedSet_t visited;
	visited.Reserve( expectedPolygons );
	return CountPolygonMemory_r( node, visited );
}

/*
================
idCollisionModelManagerLocal::WritePolygons_r
================
*/
void idCollisionModelManagerLocal::WritePolygons_r( idFile* fp, const cm_node_t* node, cmVisitedSet_t& visited )
{
	const cm_polygonRef_t* pref;
	const cm_polygon_t* p;
	int i;

	for( pref = node->polygons; pref; pref = pref->next )
	{
		p = pref->p;
		if( !visited.Visit( p ) )
		{
			continue;
		}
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
		WritePolygons_r( fp, node->children[0], visited );
		WritePolygons_r( fp, node->children[1], visited );
	}
}

/*
================
idCollisionModelManagerLocal::WritePolygons
================
*/
void idCollisionModelManagerLocal::WritePolygons( idFile* fp, cm_node_t* node, int expectedPolygons )
{
	if( node == NULL )
	{
		return;
	}
	cmVisitedSet_t visited;
	visited.Reserve( expectedPolygons );
	WritePolygons_r( fp, node, visited );
}

/*
================
idCollisionModelManagerLocal::CountBrushMemory_r
================
*/
int idCollisionModelManagerLocal::CountBrushMemory_r( const cm_node_t* node, cmVisitedSet_t& visited ) const
{
	const cm_brushRef_t* bref;
	const cm_brush_t* b;
	int memory;

	memory = 0;
	for( bref = node->brushes; bref; bref = bref->next )
	{
		b = bref->b;
		if( !visited.Visit( b ) )
		{
			continue;
		}

		memory += ( int )CM_AlignedBrushSize( b->numPlanes );
	}
	if( node->planeType != -1 )
	{
		memory += CountBrushMemory_r( node->children[0], visited );
		memory += CountBrushMemory_r( node->children[1], visited );
	}
	return memory;
}

/*
================
idCollisionModelManagerLocal::CountBrushMemory
================
*/
int idCollisionModelManagerLocal::CountBrushMemory( cm_node_t* node, int expectedBrushes ) const
{
	if( node == NULL )
	{
		return 0;
	}
	cmVisitedSet_t visited;
	visited.Reserve( expectedBrushes );
	return CountBrushMemory_r( node, visited );
}

/*
================
idCollisionModelManagerLocal::WriteBrushes_r
================
*/
void idCollisionModelManagerLocal::WriteBrushes_r( idFile* fp, const cm_node_t* node, cmVisitedSet_t& visited )
{
	const cm_brushRef_t* bref;
	const cm_brush_t* b;
	int i;

	for( bref = node->brushes; bref; bref = bref->next )
	{
		b = bref->b;
		if( !visited.Visit( b ) )
		{
			continue;
		}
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
		WriteBrushes_r( fp, node->children[0], visited );
		WriteBrushes_r( fp, node->children[1], visited );
	}
}

/*
================
idCollisionModelManagerLocal::WriteBrushes
================
*/
void idCollisionModelManagerLocal::WriteBrushes( idFile* fp, cm_node_t* node, int expectedBrushes )
{
	if( node == NULL )
	{
		return;
	}
	cmVisitedSet_t visited;
	visited.Reserve( expectedBrushes );
	WriteBrushes_r( fp, node, visited );
}

/*
================
idCollisionModelManagerLocal::WriteCollisionModel
================
*/
void idCollisionModelManagerLocal::WriteCollisionModel( idFile* fp, cm_model_t* model )
{
	int i, polygonMemory, brushMemory;

	fp->WriteFloatString( "collisionModel \"%s\" {\n", model->GetName() );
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
	if( model->node != NULL )
	{
		WriteNodes( fp, model->node );
	}
	else
	{
		fp->WriteFloatString( "\t( -1 0 )\n" );
	}
	fp->WriteFloatString( "\t}\n" );
	// polygons
	polygonMemory = ( model->node != NULL ) ? CountPolygonMemory( model->node, model->numPolygons ) : 0;
	fp->WriteFloatString( "\tpolygons /* polygonMemory = */ %d {\n", polygonMemory );
	if( model->node != NULL )
	{
		WritePolygons( fp, model->node, model->numPolygons );
	}
	fp->WriteFloatString( "\t}\n" );
	// brushes
	brushMemory = ( model->node != NULL ) ? CountBrushMemory( model->node, model->numBrushes ) : 0;
	fp->WriteFloatString( "\tbrushes /* brushMemory = */ %d {\n", brushMemory );
	if( model->node != NULL )
	{
		WriteBrushes( fp, model->node, model->numBrushes );
	}
	fp->WriteFloatString( "\t}\n" );
	// closing brace
	fp->WriteFloatString( "}\n" );
}

/*
================
CM_RemoveStaleBcmBothPaths
================
*/
static void CM_RemoveStaleBcmBothPaths( const char* generatedRelPath )
{
	if( generatedRelPath == NULL || generatedRelPath[ 0 ] == '\0' )
	{
		return;
	}
	idStr baseOS;
	const char* os1 = fileSystem->RelativePathToOSPath( generatedRelPath, "fs_basepath" );
	if( os1 != NULL && os1[ 0 ] != '\0' )
	{
		baseOS = os1;
		FS_RemoveExplicitOSFile( baseOS.c_str() );
	}
	const char* os2 = fileSystem->RelativePathToOSPath( generatedRelPath, "fs_savepath" );
	if( os2 != NULL && os2[ 0 ] != '\0' && ( baseOS.IsEmpty() || idStr::IcmpPath( baseOS.c_str(), os2 ) != 0 ) )
	{
		FS_RemoveExplicitOSFile( os2 );
	}
}

static bool CM_WriteMemoryBufferAtomic( const char* relPath, const char* basePath, const void* data, size_t size, bool durableSync, idStr* outError )
{
	idAtomicFileStage stage;
	if( !stage.BeginRelative( relPath, basePath, durableSync ) )
	{
		if( outError != NULL )
		{
			*outError = "idAtomicFileStage::BeginRelative failed";
		}
		return false;
	}
	idFile* stagedFp = stage.DetachFile();
	if( stagedFp == NULL )
	{
		stage.Abort();
		if( outError != NULL )
		{
			*outError = "idAtomicFileStage::DetachFile returned NULL";
		}
		return false;
	}
	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( stagedFp );
	if( size > 0u )
	{
		const byte* p = ( const byte* )data;
		size_t remaining = size;
		while( remaining > 0u )
		{
			const size_t chunk = ( remaining > ( size_t )( 16 * 1024 * 1024 ) ) ? ( size_t )( 16 * 1024 * 1024 ) : remaining;
			if( bufferedFile.Write( p, ( int )chunk ) != ( int )chunk )
			{
				bufferedFile.Abort();
				stage.Abort();
				if( outError != NULL )
				{
					*outError = "short write to staged file";
				}
				return false;
			}
			p += chunk;
			remaining -= chunk;
		}
	}
	const bool doSync = stage.IsDurableSync() && AtomicFileStage_IsToolMode() && bc_atomicSync.GetBool();
	const bool flushed = doSync ? bufferedFile.SyncChecked() : bufferedFile.FlushChecked();
	if( !flushed )
	{
		bufferedFile.Abort();
		stage.Abort();
		if( outError != NULL )
		{
			*outError = "FlushChecked/SyncChecked failed";
		}
		return false;
	}
	if( !bufferedFile.Close() )
	{
		stage.Abort();
		if( outError != NULL )
		{
			*outError = "bufferedFile.Close failed";
		}
		return false;
	}
	if( !stage.CommitClosed() )
	{
		if( outError != NULL )
		{
			*outError = "idAtomicFileStage::CommitClosed failed";
		}
		return false;
	}
	return true;
}

/*
================
idCollisionModelManagerLocal::CanonicalizeModelsViaText

Serializes models to canonical ASCII CM "1.00" in memory and parses them back
so direct binary .cm (cm_writeBinary 1) matches ASCII .cm -> .bcm (cm_writeBinary 0)
bit-for-bit across floats, brush metadata/contents, OQ-B4 IDs, and P2b.7.0 ref order.
================
*/
bool idCollisionModelManagerLocal::CanonicalizeModelsViaText( cm_model_t* const* srcModels, int count, unsigned int mapFileCRC, idList< cm_model_t* >& outModels )
{
	outModels.Clear();
	if( count <= 0 )
	{
		return true;
	}
	if( srcModels == NULL )
	{
		return false;
	}

	idFile_Memory textMem( "__cm_canonical.cm" );
	textMem.WriteFloatString( "%s \"%s\"\n\n", CM_FILEID, CM_FILEVERSION );
	textMem.WriteFloatString( "%u\n\n", mapFileCRC );
	for( int i = 0; i < count; i++ )
	{
		if( srcModels[ i ] == NULL )
		{
			return false;
		}
		WriteCollisionModel( &textMem, srcModels[ i ] );
	}

	const int64 textLen = textMem.Length64();
	if( textLen <= 0 || textLen > ( int64 )INT_MAX )
	{
		return false;
	}

	char* textBuf = ( char* )Mem_Alloc( ( size_t )textLen + 1u, TAG_TEMP );
	if( textBuf == NULL )
	{
		return false;
	}
	memcpy( textBuf, textMem.GetDataPtr(), ( size_t )textLen );
	textBuf[ textLen ] = '\0';

	idLexer canonSrc( textBuf, ( int )textLen, "__cm_canonical.cm",
					  LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE | LEXFL_NOERRORS | LEXFL_NOWARNINGS | LEXFL_NOFATALERRORS );
	idToken tok;
	bool parseOk = canonSrc.ExpectTokenString( CM_FILEID ) &&
				   canonSrc.ReadToken( &tok ) && ( tok == CM_FILEVERSION ) &&
				   canonSrc.ExpectTokenType( TT_NUMBER, TT_INTEGER, &tok );

	if( parseOk )
	{
		while( canonSrc.ReadToken( &tok ) )
		{
			if( tok == "collisionModel" )
			{
				cm_model_t* cm = ParseSingleCollisionModel( &canonSrc );
				if( cm == NULL )
				{
					parseOk = false;
					break;
				}
				outModels.Append( cm );
			}
			else
			{
				parseOk = false;
				break;
			}
		}
		if( canonSrc.HadError() )
		{
			parseOk = false;
		}
	}

	Mem_Free( textBuf );

	if( !parseOk || outModels.Num() != count )
	{
		for( int k = 0; k < outModels.Num(); k++ )
		{
			FreeModel( outModels[ k ] );
		}
		outModels.Clear();
		return false;
	}
	return true;
}

/*
================
idCollisionModelManagerLocal::WriteCollisionModelsToFile
================
*/
bool idCollisionModelManagerLocal::WriteCollisionModelsToFile( const char* filename, int firstModel, int lastModel, unsigned int mapFileCRC, const idMapFile* shareMapFile )
{
	idStr name = filename;
	name.SetFileExtension( CM_FILE_EXT );

	idStrStatic< MAX_OSPATH > generatedFileName = filename;
	generatedFileName.Insert( "generated/", 0 );
	generatedFileName.SetFileExtension( CM_BINARYFILE_EXT );

	const int modelCount = Max( 0, lastModel - firstModel );
	const bool toolDurable = AtomicFileStage_IsToolMode();

	// WP-SL4: extract sharelock chunks/records when writing world model 0 from a sharelocked map
	const bool emitShare = ( shareMapFile != NULL && firstModel == 0 && modelCount > 0 &&
							 cm_shareWrite.GetBool() && shareMapFile->GetNumSharePlaces() > 0 );
	cmShareEncodeInput_t shareInput;
	if( emitShare )
	{
		idStr shareErr;
		if( !CM_BuildShareEncodeInputFromMap( shareMapFile, true /* textCanonFloats */, shareInput, &shareErr ) )
		{
			common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelsToFile: failed extracting sharelock input for %s (%s)",
							 name.c_str(), shareErr.c_str() );
			return false;
		}
	}

	auto verifyUbcBufferInMemory = [&]( const idFile_Memory& ubcMem, const char* label, cm_model_t* const* expectedModels, int expectedCount, bool checkShareDigest ) -> bool
	{
		const int64 ubcLen = ubcMem.Length64();
		if( ubcLen <= 0 || ubcLen > ( int64 )INT_MAX )
		{
			common->Warning( "WriteCollisionModelsToFile: verify invalid buffer size for %s", label );
			return false;
		}
		byte* alignedCopy = ( byte* )Mem_AllocAligned( ( size_t )ubcLen, 64, TAG_IDFILE );
		if( alignedCopy == NULL )
		{
			common->Warning( "WriteCollisionModelsToFile: verify OOM for %s", label );
			return false;
		}
		memcpy( alignedCopy, ubcMem.GetDataPtr(), ( size_t )ubcLen );
		idFile_Memory verifyMem( label );
		verifyMem.SetData( ( const char* )alignedCopy, ( int )ubcLen );
		verifyMem.TakeDataOwnership( 64 );

		idList< cm_model_t* > rtModels;
		rtModels.SetNum( Max( 1, expectedCount ) );
		for( int k = 0; k < rtModels.Num(); k++ )
		{
			rtModels[ k ] = NULL;
		}
		int rtCount = 0;
		idStr loadErr;
		bool verifyOk = LoadUbcCollisionModelsFromFile( &verifyMem, CM_UBC_ASSET_MAP, mapFileCRC,
														rtModels.Ptr(), expectedCount, rtCount, &loadErr ) &&
						( rtCount == expectedCount );
		if( verifyOk )
		{
			idStr diff;
			for( int k = 0; k < expectedCount; k++ )
			{
				if( !CompareCollisionModels( expectedModels[ k ], rtModels[ k ], 0.0f, NULL, &diff ) )
				{
					common->Warning( "WriteCollisionModelsToFile: verify mismatch on %s model[%d] '%s': %s",
									 label, k, expectedModels[ k ]->GetName(), diff.c_str() );
					verifyOk = false;
					break;
				}
			}
			if( verifyOk && checkShareDigest && expectedCount > 0 )
			{
				const uint64_t expectedDigest = CM_ComputeModelDigest64( expectedModels[ 0 ] );
				const uint64_t actualDigest   = CM_ComputeModelDigest64( rtModels[ 0 ] );
				if( expectedDigest != actualDigest )
				{
					common->Warning( "WriteCollisionModelsToFile: cm_shareVerify 64-bit digest mismatch on %s model[0] (expected 0x%016llx != actual 0x%016llx)",
									 label, ( unsigned long long )expectedDigest, ( unsigned long long )actualDigest );
					verifyOk = false;
				}
			}
		}
		else
		{
			common->Warning( "WriteCollisionModelsToFile: verify reload failed for %s (%s, count=%d/%d)",
							 label, loadErr.c_str(), rtCount, expectedCount );
		}
		for( int k = 0; k < rtModels.Num(); k++ )
		{
			if( rtModels[ k ] != NULL )
			{
				FreeModel( rtModels[ k ] );
				rtModels[ k ] = NULL;
			}
		}
		return verifyOk;
	};

	if( cm_writeBinary.GetBool() )
	{
		// Branch A: canonicalize via in-memory text round-trip (Gate BC-FLOAT bit-exact parity with Branch B),
		// serialize UBC1 'CMBF' v2 in memory, optionally verify BEFORE commit, then atomically commit to .cm.
		common->Printf( "writing binary %s\n", name.c_str() );

		idList< cm_model_t* > canonModels;
		if( modelCount > 0 && !CanonicalizeModelsViaText( &models[ firstModel ], modelCount, mapFileCRC, canonModels ) )
		{
			common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelsToFile: canonicalization failed for %s", name.c_str() );
			return false;
		}

		idFile_Memory ubcMem( name.c_str() );
		idStr err;
		const bool builtOk = WriteUbcCollisionToMemory( &ubcMem, CM_UBC_ASSET_MAP,
														( modelCount > 0 ) ? canonModels.Ptr() : NULL, modelCount,
														mapFileCRC, false /* fromSourceCache */, 0, 0, &err,
														emitShare ? &shareInput : NULL );
		bool ok = builtOk;
		if( !builtOk )
		{
			common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelsToFile: Error serializing binary %s (%s)", name.c_str(), err.c_str() );
		}
		if( ok && ( cm_binaryVerify.GetBool() || ( emitShare && cm_shareVerify.GetBool() ) ) )
		{
			ok = verifyUbcBufferInMemory( ubcMem, name.c_str(), ( modelCount > 0 ) ? canonModels.Ptr() : NULL, modelCount, emitShare );
		}
		for( int k = 0; k < canonModels.Num(); k++ )
		{
			FreeModel( canonModels[ k ] );
		}
		canonModels.Clear();

		if( !ok )
		{
			return false;
		}

		if( !CM_WriteMemoryBufferAtomic( name.c_str(), "fs_basepath", ubcMem.GetDataPtr(), ( size_t )ubcMem.Length64(), toolDurable, &err ) )
		{
			common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelsToFile: Error committing binary %s (%s)", name.c_str(), err.c_str() );
			return false;
		}

		// Delete any stale loose generated/<filename>.bcm in fs_basepath and fs_savepath only after .cm commits cleanly
		CM_RemoveStaleBcmBothPaths( generatedFileName.c_str() );
		return true;
	}

	// Branch B (Phase 1 default): atomically stage canonical ASCII .cm, then emit UBC1 'CMBF' v2 cache from it
	common->Printf( "writing %s\n", name.c_str() );
	idAtomicFileStage stage;
	if( !stage.BeginRelative( name.c_str(), "fs_basepath", toolDurable ) )
	{
		common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelsToFile: Error opening file %s", name.c_str() );
		return false;
	}

	idFile* stagedFp = stage.DetachFile();
	if( stagedFp == NULL )
	{
		stage.Abort();
		common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelsToFile: Error detaching staged file %s", name.c_str() );
		return false;
	}

	idFile_WriteBuffer bufferedFile;
	bufferedFile.Init( stagedFp );
	idFile* fp = &bufferedFile;

	// write file id and version
	fp->WriteFloatString( "%s \"%s\"\n\n", CM_FILEID, CM_FILEVERSION );
	// write the map file crc
	fp->WriteFloatString( "%u\n\n", mapFileCRC );

	// write the collision models
	for( int i = firstModel; i < lastModel; i++ )
	{
		WriteCollisionModel( fp, models[ i ] );
	}

	const bool doSync = stage.IsDurableSync() && AtomicFileStage_IsToolMode() && bc_atomicSync.GetBool();
	const bool flushed = doSync ? bufferedFile.SyncChecked() : bufferedFile.FlushChecked();
	if( !flushed )
	{
		bufferedFile.Abort();
		stage.Abort();
		common->Warning( "Error flushing %s", name.c_str() );
		return false;
	}

	if( !bufferedFile.Close() )
	{
		stage.Abort();
		common->Warning( "Error writing %s", name.c_str() );
		return false;
	}

	if( !stage.CommitClosed() )
	{
		common->Warning( "Error committing %s", name.c_str() );
		return false;
	}

	bcCacheFreshness_t fresh;
	BC_EvaluateCacheFreshness( generatedFileName.c_str(), name.c_str(), NULL, false, -1, NULL, fresh );
	bool verifyFailed = false;
	if( !fresh.suppressLooseWrite && !fileSystem->InProductionMode() && modelCount > 0 )
	{
		bool bcmWritten = false;
		idPositionedFile posFile;
		uint64 cmSize = 0;
		ID_TIME_T cmTime = 0;
		if( posFile.Open( stage.GetFinalOSPath() ) && posFile.GetFileSizeAndTime( cmSize, cmTime ) &&
			cmSize > 0 && cmSize <= ( uint64 )INT_MAX )
		{
			char* cmBuf = ( char* )Mem_Alloc( ( size_t )cmSize + 1, TAG_TEMP );
			if( cmBuf != NULL )
			{
				const int64 got = posFile.ReadAt( 0, cmBuf, ( size_t )cmSize, false );
				posFile.Close();
				if( got == ( int64 )cmSize )
				{
					cmBuf[ cmSize ] = '\0';
					idLexer canonSrc( cmBuf, ( int )cmSize, name.c_str(),
									  LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE | LEXFL_NOERRORS | LEXFL_NOWARNINGS | LEXFL_NOFATALERRORS );
					idToken tok;
					bool parseOk = canonSrc.ExpectTokenString( CM_FILEID ) &&
								   canonSrc.ReadToken( &tok ) && ( tok == CM_FILEVERSION ) &&
								   canonSrc.ExpectTokenType( TT_NUMBER, TT_INTEGER, &tok );

					idList< cm_model_t* > canonModels;
					if( parseOk )
					{
						while( canonSrc.ReadToken( &tok ) )
						{
							if( tok == "collisionModel" )
							{
								cm_model_t* cm = ParseSingleCollisionModel( &canonSrc );
								if( cm == NULL )
								{
									parseOk = false;
									break;
								}
								canonModels.Append( cm );
							}
							else
							{
								parseOk = false;
								break;
							}
						}
						if( canonSrc.HadError() )
						{
							parseOk = false;
						}
					}

					if( parseOk && canonModels.Num() > 0 )
					{
						idFile_Memory bcmMem( generatedFileName.c_str() );
						idStr err;
						if( WriteUbcCollisionToMemory( &bcmMem, CM_UBC_ASSET_MAP,
													   canonModels.Ptr(), canonModels.Num(), mapFileCRC,
													   true /* fromSourceCache */, cmTime, cmSize, &err,
													   emitShare ? &shareInput : NULL ) )
						{
							bool okToCommit = true;
							if( cm_binaryVerify.GetBool() || ( emitShare && cm_shareVerify.GetBool() ) )
							{
								okToCommit = verifyUbcBufferInMemory( bcmMem, generatedFileName.c_str(), canonModels.Ptr(), canonModels.Num(), emitShare );
								if( !okToCommit )
								{
									verifyFailed = true;
								}
							}
							if( okToCommit )
							{
								if( CM_WriteMemoryBufferAtomic( generatedFileName.c_str(), "fs_basepath",
																bcmMem.GetDataPtr(), ( size_t )bcmMem.Length64(),
																false /* durableSync=false for cache */, &err ) )
								{
									bcmWritten = true;
								}
								else
								{
									common->Warning( "WriteCollisionModelsToFile: failed committing cache %s (%s)", generatedFileName.c_str(), err.c_str() );
								}
							}
						}
						else
						{
							common->Warning( "WriteCollisionModelsToFile: failed serializing cache %s (%s)", generatedFileName.c_str(), err.c_str() );
							if( emitShare && cm_shareVerify.GetBool() )
							{
								verifyFailed = true;
							}
						}
					}

					for( int k = 0; k < canonModels.Num(); k++ )
					{
						FreeModel( canonModels[ k ] );
					}
				}
				Mem_Free( cmBuf );
			}
			else
			{
				posFile.Close();
			}
		}

		if( !bcmWritten )
		{
			CM_RemoveStaleBcmBothPaths( generatedFileName.c_str() );
		}
	}
	else
	{
		CM_RemoveStaleBcmBothPaths( generatedFileName.c_str() );
	}

	return !verifyFailed;
}

/*
================
idCollisionModelManagerLocal::WriteCollisionModelForMapEntity
================
*/
bool idCollisionModelManagerLocal::WriteCollisionModelForMapEntity( const idMapEntity* mapEnt, const char* filename, const bool testTraceModel )
{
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

	idStrStatic< MAX_OSPATH > generatedFileName = filename;
	generatedFileName.Insert( "generated/", 0 );
	generatedFileName.SetFileExtension( CM_BINARYFILE_EXT );

	const bool toolDurable = AtomicFileStage_IsToolMode();

	if( cm_writeBinary.GetBool() )
	{
		common->Printf( "writing binary %s\n", name.c_str() );
		idList< cm_model_t* > canonModels;
		if( !CanonicalizeModelsViaText( &model, 1, 0, canonModels ) || canonModels.Num() != 1 )
		{
			common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelForMapEntity: canonicalization failed for %s", name.c_str() );
			FreeModel( model );
			return false;
		}
		idFile_Memory ubcMem( name.c_str() );
		idStr err;
		bool ok = WriteUbcCollisionToMemory( &ubcMem, CM_UBC_ASSET_MAP, canonModels.Ptr(), 1, 0,
											 false /* fromSourceCache */, 0, 0, &err );
		if( !ok )
		{
			common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelForMapEntity: Error serializing binary %s (%s)", name.c_str(), err.c_str() );
		}
		if( ok && cm_binaryVerify.GetBool() )
		{
			const int64 ubcLen = ubcMem.Length64();
			byte* alignedCopy = ( ubcLen > 0 && ubcLen <= ( int64 )INT_MAX ) ? ( byte* )Mem_AllocAligned( ( size_t )ubcLen, 64, TAG_IDFILE ) : NULL;
			if( alignedCopy == NULL )
			{
				ok = false;
			}
			else
			{
				memcpy( alignedCopy, ubcMem.GetDataPtr(), ( size_t )ubcLen );
				idFile_Memory verifyMem( name.c_str() );
				verifyMem.SetData( ( const char* )alignedCopy, ( int )ubcLen );
				verifyMem.TakeDataOwnership( 64 );
				cm_model_t* rtModel = NULL;
				int rtCount = 0;
				idStr loadErr;
				idStr diff;
				ok = LoadUbcCollisionModelsFromFile( &verifyMem, CM_UBC_ASSET_MAP, 0, &rtModel, 1, rtCount, &loadErr ) &&
					 ( rtCount == 1 ) && ( rtModel != NULL ) &&
					 CompareCollisionModels( canonModels[ 0 ], rtModel, 0.0f, NULL, &diff );
				if( !ok )
				{
					common->Warning( "WriteCollisionModelForMapEntity: cm_binaryVerify failed for %s (%s %s)",
									 name.c_str(), loadErr.c_str(), diff.c_str() );
				}
				if( rtModel != NULL )
				{
					FreeModel( rtModel );
				}
			}
		}
		FreeModel( canonModels[ 0 ] );
		canonModels.Clear();

		if( !ok || !CM_WriteMemoryBufferAtomic( name.c_str(), "fs_basepath", ubcMem.GetDataPtr(), ( size_t )ubcMem.Length64(), toolDurable, &err ) )
		{
			if( ok )
			{
				common->Warning( "idCollisionModelManagerLocal::WriteCollisionModelForMapEntity: Error committing binary %s (%s)", name.c_str(), err.c_str() );
			}
			FreeModel( model );
			return false;
		}
	}
	else
	{
		common->Printf( "writing %s\n", name.c_str() );
		idAtomicFileStage stage;
		if( !stage.BeginRelative( name.c_str(), "fs_basepath", toolDurable ) )
		{
			common->Printf( "idCollisionModelManagerLocal::WriteCollisionModelForMapEntity: Error opening file %s\n", name.c_str() );
			FreeModel( model );
			return false;
		}

		idFile* stagedFp = stage.DetachFile();
		if( stagedFp == NULL )
		{
			stage.Abort();
			FreeModel( model );
			return false;
		}

		idFile_WriteBuffer bufferedFile;
		bufferedFile.Init( stagedFp );
		idFile* fp = &bufferedFile;

		// write file id and version
		fp->WriteFloatString( "%s \"%s\"\n\n", CM_FILEID, CM_FILEVERSION );
		// write the map file crc
		fp->WriteFloatString( "%u\n\n", 0 );

		// write the collision model
		WriteCollisionModel( fp, model );

		const bool doSync = stage.IsDurableSync() && AtomicFileStage_IsToolMode() && bc_atomicSync.GetBool();
		const bool flushed = doSync ? bufferedFile.SyncChecked() : bufferedFile.FlushChecked();
		if( !flushed )
		{
			bufferedFile.Abort();
			stage.Abort();
			FreeModel( model );
			common->Warning( "Error flushing %s", name.c_str() );
			return false;
		}

		if( !bufferedFile.Close() )
		{
			stage.Abort();
			FreeModel( model );
			common->Warning( "Error writing %s", name.c_str() );
			return false;
		}

		if( !stage.CommitClosed() )
		{
			FreeModel( model );
			common->Warning( "Error committing %s", name.c_str() );
			return false;
		}
	}

	CM_RemoveStaleBcmBothPaths( generatedFileName.c_str() );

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
void idCollisionModelManagerLocal::ParseVertices( idLexer* src, cm_model_t* model )
{
	int i;

	src->ExpectTokenString( "{" );
	model->numVertices = src->ParseInt();
	if( model->numVertices < 0 || src->HadError() )
	{
		model->numVertices = 0;
		return;
	}
	model->maxVertices = model->numVertices;
	model->vertices = ( cm_vertex_t* ) Mem_ClearedAlloc( model->maxVertices * sizeof( cm_vertex_t ), TAG_COLLISION );
	for( i = 0; i < model->numVertices; i++ )
	{
		src->Parse1DMatrix( 3, model->vertices[i].p.ToFloatPtr() );
	}
	src->ExpectTokenString( "}" );
}

/*
================
idCollisionModelManagerLocal::ParseEdges
================
*/
void idCollisionModelManagerLocal::ParseEdges( idLexer* src, cm_model_t* model )
{
	int i;

	src->ExpectTokenString( "{" );
	model->numEdges = src->ParseInt();
	if( model->numEdges < 0 || src->HadError() )
	{
		model->numEdges = 0;
		return;
	}
	model->maxEdges = model->numEdges;
	model->edges = ( cm_edge_t* ) Mem_ClearedAlloc( model->maxEdges * sizeof( cm_edge_t ), TAG_COLLISION );
	for( i = 0; i < model->numEdges; i++ )
	{
		src->ExpectTokenString( "(" );
		model->edges[i].vertexNum[0] = src->ParseInt();
		model->edges[i].vertexNum[1] = src->ParseInt();
		src->ExpectTokenString( ")" );
		model->edges[i].internal = src->ParseInt();
		model->edges[i].numUsers = src->ParseInt();
		model->edges[i].normal = vec3_origin;
		model->numInternalEdges += model->edges[i].internal;
	}
	src->ExpectTokenString( "}" );
}

/*
================
idCollisionModelManagerLocal::ParseNodes
================
*/
cm_node_t* idCollisionModelManagerLocal::ParseNodes( idLexer* src, cm_model_t* model, cm_node_t* parent, int depth )
{
	cm_node_t* node;

	if( src->EndOfFile() || src->HadError() )
	{
		return NULL;
	}
	if( depth > CM_MAX_BSP_TREE_DEPTH )
	{
		src->Error( "ParseNodes: BSP tree depth exceeds maximum %d", CM_MAX_BSP_TREE_DEPTH );
		return NULL;
	}
	model->numNodes++;
	node = AllocNode( model, model->numNodes < NODE_BLOCK_SIZE_SMALL ? NODE_BLOCK_SIZE_SMALL : NODE_BLOCK_SIZE_LARGE );
	node->brushes = NULL;
	node->polygons = NULL;
	node->parent = parent;
	node->planeType = -1;
	node->children[0] = NULL;
	node->children[1] = NULL;
	src->ExpectTokenString( "(" );
	node->planeType = src->ParseInt();
	node->planeDist = src->ParseFloat();
	src->ExpectTokenString( ")" );
	if( src->HadError() || node->planeType < -1 || node->planeType > 2 )
	{
		if( !src->HadError() )
		{
			src->Error( "ParseNodes: invalid planeType %d", node->planeType );
		}
		node->planeType = -1;
		return NULL;
	}
	if( node->planeType != -1 )
	{
		node->children[0] = ParseNodes( src, model, node, depth + 1 );
		node->children[1] = ParseNodes( src, model, node, depth + 1 );
		if( node->children[0] == NULL || node->children[1] == NULL )
		{
			node->planeType = -1;
			return NULL;
		}
	}
	return node;
}

/*
================
idCollisionModelManagerLocal::ParsePolygons
================
*/
bool idCollisionModelManagerLocal::ParsePolygons( idLexer* src, cm_model_t* model )
{
	cm_polygon_t* p;
	int i, numEdges;
	idVec3 normal;
	idToken token;

	if( model->node == NULL || model->polygonBlock != NULL )
	{
		common->Warning( "ParsePolygons: missing nodes or duplicate polygons section" );
		return false;
	}

	if( src->CheckTokenType( TT_NUMBER, 0, &token ) )
	{
		const size_t hint = ( size_t )Max( 0, token.GetIntValue() );
		if( hint > 0 )
		{
			const size_t pad = ( hint / 32u + 1u ) * alignof( cm_polygon_t );
			const size_t maxBytes = ( size_t )INT_MAX - sizeof( cm_polygonBlock_t );
			const size_t allocBytes = ( hint <= maxBytes && pad <= maxBytes - hint ) ? ( hint + pad ) : maxBytes;
			model->polygonBlock = ( cm_polygonBlock_t* ) Mem_ClearedAlloc( sizeof( cm_polygonBlock_t ) + allocBytes, TAG_COLLISION );
			model->polygonBlock->bytesRemaining = ( int )allocBytes;
			model->polygonBlock->next = ( ( byte* ) model->polygonBlock ) + sizeof( cm_polygonBlock_t );
			model->polygonBlock->end = model->polygonBlock->next + allocBytes;
		}
	}

	src->ExpectTokenString( "{" );
	while( !src->CheckTokenString( "}" ) )
	{
		if( src->EndOfFile() || src->HadError() )
		{
			return false;
		}
		// parse polygon
		numEdges = src->ParseInt();
		if( numEdges < 0 || numEdges > CM_MAX_POLYGON_EDGES )
		{
			numPolygonsRefused++;
			common->Warning( "collision polygon has %d edges (maximum %d), rebuilding collision", numEdges, CM_MAX_POLYGON_EDGES );
			return false;
		}
		p = AllocPolygon( model, numEdges );
		p->numEdges = numEdges;
		src->ExpectTokenString( "(" );
		for( i = 0; i < p->numEdges; i++ )
		{
			p->edges[i] = src->ParseInt();
		}
		src->ExpectTokenString( ")" );
		src->Parse1DMatrix( 3, normal.ToFloatPtr() );
		p->plane.SetNormal( normal );
		p->plane.SetDist( src->ParseFloat() );
		src->Parse1DMatrix( 3, p->bounds[0].ToFloatPtr() );
		src->Parse1DMatrix( 3, p->bounds[1].ToFloatPtr() );
		src->ExpectTokenType( TT_STRING, 0, &token );
		// get material
		p->material = declManager->FindMaterial( token );
		p->contents = ( p->material != NULL ) ? p->material->GetContentFlags() : 0;
		p->checkIndex = -1;
		// filter polygon into tree
		R_FilterPolygonIntoTree( model, model->node, NULL, p );
	}
	return !src->HadError();
}

/*
================
idCollisionModelManagerLocal::ParseBrushes
================
*/
bool idCollisionModelManagerLocal::ParseBrushes( idLexer* src, cm_model_t* model )
{
	cm_brush_t* b;
	int i, numPlanes;
	idVec3 normal;
	idToken token;

	if( model->node == NULL || model->brushBlock != NULL )
	{
		common->Warning( "ParseBrushes: missing nodes or duplicate brushes section" );
		return false;
	}

	if( src->CheckTokenType( TT_NUMBER, 0, &token ) )
	{
		const size_t hint = ( size_t )Max( 0, token.GetIntValue() );
		if( hint > 0 )
		{
			const size_t pad = ( hint / 32u + 1u ) * alignof( cm_brush_t );
			const size_t maxBytes = ( size_t )INT_MAX - sizeof( cm_brushBlock_t );
			const size_t allocBytes = ( hint <= maxBytes && pad <= maxBytes - hint ) ? ( hint + pad ) : maxBytes;
			model->brushBlock = ( cm_brushBlock_t* ) Mem_ClearedAlloc( sizeof( cm_brushBlock_t ) + allocBytes, TAG_COLLISION );
			model->brushBlock->bytesRemaining = ( int )allocBytes;
			model->brushBlock->next = ( ( byte* ) model->brushBlock ) + sizeof( cm_brushBlock_t );
			model->brushBlock->end = model->brushBlock->next + allocBytes;
		}
	}

	src->ExpectTokenString( "{" );
	while( !src->CheckTokenString( "}" ) )
	{
		if( src->EndOfFile() || src->HadError() )
		{
			return false;
		}
		// parse brush
		numPlanes = src->ParseInt();
		if( numPlanes < 0 || numPlanes > CM_MAX_BRUSH_PLANES )
		{
			common->Warning( "collision brush has %d planes (maximum %d), rejecting collision", numPlanes, CM_MAX_BRUSH_PLANES );
			return false;
		}
		b = AllocBrush( model, numPlanes );
		b->numPlanes = numPlanes;
		src->ExpectTokenString( "{" );
		for( i = 0; i < b->numPlanes; i++ )
		{
			src->Parse1DMatrix( 3, normal.ToFloatPtr() );
			b->planes[i].SetNormal( normal );
			b->planes[i].SetDist( src->ParseFloat() );
		}
		src->ExpectTokenString( "}" );
		src->Parse1DMatrix( 3, b->bounds[0].ToFloatPtr() );
		src->Parse1DMatrix( 3, b->bounds[1].ToFloatPtr() );
		src->ReadToken( &token );
		if( token.type == TT_NUMBER )
		{
			b->contents = token.GetIntValue();		// old .cm files use a single integer
		}
		else
		{
			b->contents = ContentsFromString( token );
		}
		b->checkIndex = -1;
		b->primitiveNum = 0;
		b->material = NULL;
		// filter brush into tree
		R_FilterBrushIntoTree( model, model->node, NULL, b );
	}
	return !src->HadError();
}

/*
================
idCollisionModelManagerLocal::ParseSingleCollisionModel
================
*/
cm_model_t* idCollisionModelManagerLocal::ParseSingleCollisionModel( idLexer* src )
{
	cm_model_t* model;
	idToken token;
	bool hasVertices = false;
	bool hasEdges = false;
	bool hasNodes = false;
	bool hasPolygons = false;
	bool hasBrushes = false;

	model = AllocModel();
	// parse the file
	src->ExpectTokenType( TT_STRING, 0, &token );
	model->name = token;
	src->ExpectTokenString( "{" );
	while( !src->CheckTokenString( "}" ) )
	{
		if( !src->ReadToken( &token ) || src->HadError() )
		{
			FreeModel( model );
			return NULL;
		}

		if( token == "vertices" )
		{
			if( hasVertices )
			{
				src->Error( "ParseCollisionModel: duplicate vertices section" );
				FreeModel( model );
				return NULL;
			}
			hasVertices = true;
			ParseVertices( src, model );
			continue;
		}

		if( token == "edges" )
		{
			if( hasEdges )
			{
				src->Error( "ParseCollisionModel: duplicate edges section" );
				FreeModel( model );
				return NULL;
			}
			hasEdges = true;
			ParseEdges( src, model );
			continue;
		}

		if( token == "nodes" )
		{
			if( hasNodes )
			{
				src->Error( "ParseCollisionModel: duplicate nodes section" );
				FreeModel( model );
				return NULL;
			}
			hasNodes = true;
			src->ExpectTokenString( "{" );
			model->node = ParseNodes( src, model, NULL, 0 );
			src->ExpectTokenString( "}" );
			if( model->node == NULL )
			{
				FreeModel( model );
				return NULL;
			}
			continue;
		}

		if( token == "polygons" )
		{
			if( hasPolygons || !ParsePolygons( src, model ) )
			{
				if( hasPolygons )
				{
					src->Error( "ParseCollisionModel: duplicate polygons section" );
				}
				FreeModel( model );
				return NULL;
			}
			hasPolygons = true;
			continue;
		}

		if( token == "brushes" )
		{
			if( hasBrushes || !ParseBrushes( src, model ) )
			{
				if( hasBrushes )
				{
					src->Error( "ParseCollisionModel: duplicate brushes section" );
				}
				FreeModel( model );
				return NULL;
			}
			hasBrushes = true;
			continue;
		}

		src->Error( "ParseCollisionModel: bad token \"%s\"", token.c_str() );
		FreeModel( model );
		return NULL;
	}

	if( src->HadError() || model->node == NULL )
	{
		FreeModel( model );
		return NULL;
	}

	// calculate edge normals
	CalculateEdgeNormals( model, model->node );
	// get model bounds from brush and polygon bounds
	CM_GetNodeBounds( &model->bounds, model->node );
	// get model contents
	model->contents = CM_GetNodeContents( model->node );
	// total memory used by this model (SL4 §2.9 64-bit accumulation)
	model->usedMemory = ( int64 )model->numVertices * ( int64 )sizeof( cm_vertex_t ) +
						( int64 )model->numEdges * ( int64 )sizeof( cm_edge_t ) +
						( int64 )model->polygonMemory +
						( int64 )model->brushMemory +
						( int64 )model->numNodes * ( int64 )sizeof( cm_node_t ) +
						( int64 )model->numPolygonRefs * ( int64 )sizeof( cm_polygonRef_t ) +
						( int64 )model->numBrushRefs * ( int64 )sizeof( cm_brushRef_t );

	NumberPolygons( model );	//puncho - OQ-B4
	AssignCheckIndices( model );

	return model;
}

/*
================
idCollisionModelManagerLocal::ParseCollisionModel
================
*/
cm_model_t* idCollisionModelManagerLocal::ParseCollisionModel( idLexer* src )
{
	//puncho start - R1.3: refuse ordinary appends before allocating or storing into the trace slot
	if( numModels >= CM_MODEL_MAX_NORMAL )
	{
		common->Error( "idCollisionModelManagerLocal::ParseCollisionModel: %s: collision model %d refused, %d loaded (CM_MODEL_MAX_NORMAL %d of MAX_CM_MODELS %d)", src->GetFileName(), numModels + 1, numModels, CM_MODEL_MAX_NORMAL, MAX_CM_MODELS );
		return NULL;
	}
	//puncho end
	cm_model_t* model = ParseSingleCollisionModel( src );
	if( model == NULL )
	{
		return NULL;
	}
	models[ numModels ] = model;
	numModels++;
	return model;
}

/*
================
idCollisionModelManagerLocal::LoadCollisionModelFile
================
*/
bool idCollisionModelManagerLocal::LoadCollisionModelFile( const char* name, unsigned int mapFileCRC )
{
	idToken token;
	unsigned int crc = 0;

	// Strip/extract any glTF sub-mesh identifier BEFORE SetFileExtension so dot-in-fragment names
	// (e.g. bar.glb#Cube.001) resolve cleanly, and always evaluate .bcm freshness against cmFileName.
	idStr baseName = name;
	if( gltfManager::IsGltfFile( name ) )
	{
		int gltfId = -1;
		idStr gltfTmp;
		gltfManager::ExtractIdentifier( baseName, gltfId, gltfTmp );
	}

	idStrStatic< MAX_OSPATH > cmFileName = baseName.c_str();
	cmFileName.SetFileExtension( CM_FILE_EXT );

	idStrStatic< MAX_OSPATH > sourceRelPath = cmFileName;

	idStrStatic< MAX_OSPATH > generatedFileName = baseName.c_str();
	generatedFileName.Insert( "generated/", 0 );
	generatedFileName.SetFileExtension( CM_BINARYFILE_EXT );

	const int firstModel = numModels;
	bool loaded = false;

	// Step 1: try generated/<name>.bcm (scoped so handle closes before any Step 2 write on Win32)
	{
		idFileLocal file( fileSystem->OpenFileReadMemory( generatedFileName ) );
		if( file != NULL )
		{
			resolvedFile_t cacheLoc;
			memset( &cacheLoc, 0, sizeof( cacheLoc ) );
			const bool located = fileSystem->LocateFile( generatedFileName, cacheLoc, FSFLAG_SEARCH_DIRS );
			const bool cachedFromPack = located && ( cacheLoc.kind != 0 );
			const int cacheLayer = fileSystem->GetFileLayer( generatedFileName );
			const char* cachedLooseOSPath = ( located && cacheLoc.kind == 0 && cacheLoc.osPath[ 0 ] != '\0' ) ? cacheLoc.osPath : NULL;

			int64 memLen = 0;
			const byte* memPtr = file->GetMemoryBuffer( &memLen );
			bool startsWithUbc = false;
			bool hasUbcHdr = false;
			ubcHeader_t hdr;
			memset( &hdr, 0, sizeof( hdr ) );

			if( memPtr != NULL )
			{
				if( memLen >= 4 && memcmp( memPtr, UBC_MAGIC, 4 ) == 0 )
				{
					startsWithUbc = true;
					if( memLen >= ( int64 )sizeof( ubcHeader_t ) )
					{
						memcpy( &hdr, memPtr, sizeof( hdr ) );
						hasUbcHdr = true;
					}
				}
			}
			else
			{
				byte sniff[ 4 ] = {};
				if( file->Read( sniff, 4 ) == 4 && memcmp( sniff, UBC_MAGIC, 4 ) == 0 )
				{
					startsWithUbc = true;
					file->Seek64( 0, FS_SEEK_SET );
					if( file->Read( &hdr, ( int )sizeof( hdr ) ) == ( int )sizeof( hdr ) )
					{
						hasUbcHdr = true;
					}
				}
				file->Seek64( 0, FS_SEEK_SET );
			}

			if( startsWithUbc )
			{
				// Case 1A: UBC1 'CMBF' v2 single-slab cache
				bcCacheFreshness_t fresh;
				BC_EvaluateCacheFreshness( generatedFileName, sourceRelPath, hasUbcHdr ? &hdr : NULL,
										   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
				const bool crcMatches = hasUbcHdr && ( mapFileCRC == 0 || hdr.sourceCRC == ( uint32_t )mapFileCRC );
				if( hasUbcHdr && crcMatches && fresh.useCached )
				{
					const int freeSlots = ( numModels >= 0 && numModels <= CM_MODEL_MAX_NORMAL ) ? ( CM_MODEL_MAX_NORMAL - numModels ) : 0;
					if( freeSlots >= 0 )
					{
						int loadedCount = 0;
						idStr err;
						if( LoadUbcCollisionModelsFromFile( file, CM_UBC_ASSET_MAP, mapFileCRC,
															( freeSlots > 0 ) ? &models[ numModels ] : NULL, freeSlots, loadedCount, &err ) )
						{
							numModels += loadedCount;
							loaded = true;
						}
						else
						{
							if( !cachedFromPack && fresh.hasSource && cachedLooseOSPath != NULL &&
								err.Find( "exceeds maxOutModels" ) < 0 )
							{
								FS_RemoveExplicitOSFile( cachedLooseOSPath );
							}
						}
					}
				}
				else
				{
					if( !fresh.deletedStaleLoose && !cachedFromPack && fresh.hasSource && cachedLooseOSPath != NULL )
					{
						FS_RemoveExplicitOSFile( cachedLooseOSPath );
					}
				}
			}
			else
			{
				// Case 1B: Legacy retail 0x424F0064 multi-model .bcm
				bcCacheFreshness_t fresh;
				BC_EvaluateCacheFreshness( generatedFileName, sourceRelPath, NULL,
										   cachedFromPack, cacheLayer, cachedLooseOSPath, fresh );
				const bool tryLegacyDevKeep = ( !fresh.useLegacyOrPackedFallback && !cachedFromPack &&
												fresh.hasSource && !bc_upgradeCaches.GetBool() );
				if( fresh.useLegacyOrPackedFallback || tryLegacyDevKeep )
				{
					const ID_TIME_T legacySrcTs = tryLegacyDevKeep ? fresh.sourceTimestamp : 0;
					const bool checkLegacyTs = tryLegacyDevKeep && ( legacySrcTs != 0 && legacySrcTs != FILE_NOT_FOUND_TIMESTAMP );
					int numEntries = 0;
					idStr storedMapName;
					idStr fileID;
					idStr fileVersion;
					if( file->ReadBig( numEntries ) == sizeof( numEntries ) &&
						CacheFile_ReadString( file, storedMapName, MAX_OSPATH ) &&
						file->ReadBig( crc ) == sizeof( crc ) &&
						CacheFile_ReadString( file, fileID, 32 ) &&
						CacheFile_ReadString( file, fileVersion, 32 ) &&
						fileID == CM_FILEID && fileVersion == CM_FILEVERSION &&
						( mapFileCRC == 0 || crc == mapFileCRC ) &&
						numEntries > 0 )
					{
						const bool validCount = ( numModels >= 0 && numModels <= CM_MODEL_MAX_NORMAL );
						if( validCount && numEntries <= CM_MODEL_MAX_NORMAL - numModels )
						{
							loaded = true;
							for( int i = 0; i < numEntries; i++ )
							{
								if( numModels >= CM_MODEL_MAX_NORMAL )
								{
									loaded = false;
									break;
								}
								cm_model_t* model = LoadLegacyBinaryModelFromFile( file, legacySrcTs, checkLegacyTs );
								if( model == NULL )
								{
									loaded = false;
									break;
								}
								models[ numModels ] = model;
								numModels++;
							}
						}
						else if( validCount )
						{
							common->Warning( "idCollisionModelManagerLocal::LoadCollisionModelFile: %s holds %d models, %d free (CM_MODEL_MAX_NORMAL %d of MAX_CM_MODELS %d): cache refused",
											 generatedFileName.c_str(), numEntries, CM_MODEL_MAX_NORMAL - numModels, CM_MODEL_MAX_NORMAL, MAX_CM_MODELS );
						}
					}
					if( !loaded && tryLegacyDevKeep && cachedLooseOSPath != NULL )
					{
						FS_RemoveExplicitOSFile( cachedLooseOSPath );
					}
				}
				else
				{
					// Dev mode with loose source & bc_upgradeCaches 1: remove loose legacy .bcm so Step 2 upgrades to UBC1 'CMBF' v2
					if( !cachedFromPack && fresh.hasSource && cachedLooseOSPath != NULL )
					{
						FS_RemoveExplicitOSFile( cachedLooseOSPath );
					}
				}
			}
		}
	}

	// Step 2: load from <name>.cm (direct UBC1 'CMBF' v2 or canonical ASCII .cm)
	if( !loaded )
	{
		while( numModels > firstModel )
		{
			FreeModel( models[ --numModels ] );
			models[ numModels ] = NULL;
		}
		numModelsHashed = 0;

		idFileLocal cmFile( fileSystem->OpenFileReadMemory( cmFileName ) );
		if( cmFile == NULL )
		{
			return false;
		}

		int64 cmLen = 0;
		const byte* cmBuf = cmFile->GetMemoryBuffer( &cmLen );
		bool cmIsUbc = false;
		if( cmBuf != NULL )
		{
			cmIsUbc = ( cmLen >= 4 && memcmp( cmBuf, UBC_MAGIC, 4 ) == 0 );
		}
		else
		{
			byte sniff[ 4 ] = {};
			cmIsUbc = ( cmFile->Read( sniff, 4 ) == 4 && memcmp( sniff, UBC_MAGIC, 4 ) == 0 );
			cmFile->Seek64( 0, FS_SEEK_SET );
		}

		if( cmIsUbc )
		{
			// Case 2A: Direct binary UBC1 'CMBF' v2 .cm (loads straight into single slab; no duplicate generated/*.bcm)
			const int freeSlots = ( numModels >= 0 && numModels <= CM_MODEL_MAX_NORMAL ) ? ( CM_MODEL_MAX_NORMAL - numModels ) : 0;
			int loadedCount = 0;
			idStr err;
			if( !LoadUbcCollisionModelsFromFile( cmFile, CM_UBC_ASSET_MAP, mapFileCRC,
												 ( freeSlots > 0 ) ? &models[ numModels ] : NULL, freeSlots, loadedCount, &err ) )
			{
				while( numModels > firstModel )
				{
					FreeModel( models[ --numModels ] );
					models[ numModels ] = NULL;
				}
				numModelsHashed = 0;
				if( !err.IsEmpty() )
				{
					common->Warning( "idCollisionModelManagerLocal::LoadCollisionModelFile: failed loading binary %s (%s)",
									 cmFileName.c_str(), err.c_str() );
				}
				return false;
			}
			numModels += loadedCount;
			return true;
		}

		// Case 2B: Canonical ASCII .cm (zero second disk open; NUL-terminated copy for idLexer)
		const bool loadPhaseTimes = dmap_phaseTimes.GetBool();
		const int loadPhaseStart = loadPhaseTimes ? Sys_Milliseconds() : 0;

		const int64 lexLen = ( cmBuf != NULL ) ? cmLen : cmFile->Length64();
		if( lexLen <= 0 || lexLen > ( int64 )INT_MAX )
		{
			return false;
		}

		struct scopedTempBuf_t
		{
			char* ptr = NULL;
			~scopedTempBuf_t()
			{
				if( ptr != NULL )
				{
					Mem_Free( ptr );
					ptr = NULL;
				}
			}
		} lexStorage;

		lexStorage.ptr = ( char* )Mem_Alloc( ( size_t )lexLen + 1, TAG_TEMP );
		if( lexStorage.ptr == NULL )
		{
			return false;
		}
		if( cmBuf != NULL )
		{
			memcpy( lexStorage.ptr, cmBuf, ( size_t )lexLen );
		}
		else if( cmFile->Read( lexStorage.ptr, ( int )lexLen ) != ( int )lexLen )
		{
			return false;
		}
		lexStorage.ptr[ lexLen ] = '\0';

		idLexer src( lexStorage.ptr, ( int )lexLen, cmFileName.c_str(), LEXFL_NOSTRINGCONCAT | LEXFL_NODOLLARPRECOMPILE );

		auto rollbackAscii = [&]()
		{
			while( numModels > firstModel )
			{
				FreeModel( models[ --numModels ] );
				models[ numModels ] = NULL;
			}
			numModelsHashed = 0;
		};

		if( !src.ExpectTokenString( CM_FILEID ) )
		{
			common->Warning( "%s is not an CM file.", cmFileName.c_str() );
			rollbackAscii();
			return false;
		}

		if( !src.ReadToken( &token ) || token != CM_FILEVERSION )
		{
			common->Warning( "%s has version %s instead of %s", cmFileName.c_str(), token.c_str(), CM_FILEVERSION );
			rollbackAscii();
			return false;
		}

		if( !src.ExpectTokenType( TT_NUMBER, TT_INTEGER, &token ) )
		{
			common->Warning( "%s has no map file CRC", cmFileName.c_str() );
			rollbackAscii();
			return false;
		}

		crc = token.GetUnsignedLongValue();
		if( mapFileCRC && crc != mapFileCRC )
		{
			common->Printf( "%s is out of date\n", cmFileName.c_str() );
			rollbackAscii();
			return false;
		}

		// parse the file
		while( 1 )
		{
			if( !src.ReadToken( &token ) )
			{
				break;
			}

			if( token == "collisionModel" )
			{
				cm_model_t* model = ParseCollisionModel( &src );
				if( model == NULL )
				{
					rollbackAscii();
					return false;
				}
				continue;
			}

			src.Error( "idCollisionModelManagerLocal::LoadCollisionModelFile: bad token \"%s\"", token.c_str() );
			rollbackAscii();
			return false;
		}

		// After all models parse cleanly, emit UBC1 'CMBF' v2 cache (runtime durableSync=false)
		bcCacheFreshness_t fresh;
		BC_EvaluateCacheFreshness( generatedFileName, cmFileName, NULL, false, -1, NULL, fresh );
		if( !fresh.suppressLooseWrite && !fileSystem->InProductionMode() && numModels > firstModel )
		{
			const ID_TIME_T srcTs = fresh.hasSource ? fresh.sourceTimestamp : cmFile->Timestamp();
			const uint64 srcLen = fresh.hasSource ? ( uint64 )fresh.sourceLength : ( uint64 )lexLen;
			idStr err;
			if( !WriteUbcCollisionModelsFile( generatedFileName.c_str(), "fs_basepath", CM_UBC_ASSET_MAP,
											  &models[ firstModel ], numModels - firstModel, crc,
											  true /* fromSourceCache */, srcTs, srcLen,
											  false /* durableSync=false */, &err ) )
			{
				common->Warning( "Error writing %s: %s", generatedFileName.c_str(), err.c_str() );
			}
		}

		if( loadPhaseTimes )
		{
			common->Printf( "load phase bcm %i\n", Sys_Milliseconds() - loadPhaseStart );
		}
	}

	return true;
}
