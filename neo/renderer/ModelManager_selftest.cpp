/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2022 Stephen Pridham
Copyright (C) 2022-2023 Harrie van Ginneken
Copyright (C) 2022-2025 Robert Beckebans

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

#include "ModelManager.h"

#if !defined( DMAP )

#include "Model_gltf.h"
#include "Model_local.h"
#include "RenderCommon.h"
#include "../framework/BinaryContainer.h"

extern idCVar r_gltfMergeSkinnedSurfaces;

/*
===============================================================================

	bcModelSelfTest Console Command (WP-BC3-Models / Gate BC-MEM-1)

	End-to-end zero-copy round-trip, memory-accounting, trace-surface parity,
	and malformed-payload fuzz verification for all three UBC1 model formats:
	  1. 'BRMS' v113 (idRenderModelStatic)
	  2. 'BMD5' v108 (idRenderModelMD5)
	  3. 'BGLB' v111 (idRenderModelGLTF)

	100% in-memory: never writes to base/ or the repository.

===============================================================================
*/
CONSOLE_COMMAND( bcModelSelfTest, "Run WP-BC3 UBC1 model ('BRMS'/'BMD5'/'BGLB') zero-copy round-trip and fuzz self-tests", NULL )
{
	( void )args;

	common->Printf( "=== bcModelSelfTest (WP-BC3 / UBC1 'BRMS' v113 + 'BMD5' v108 + 'BGLB' v111 / Gate BC-MEM-1) ===\n" );

	int failures = 0;
	auto report = [&]( const char* label, bool ok, const char* detail = NULL )
	{
		if( ok )
		{
			common->Printf( "  [PASS] %s\n", label );
		}
		else
		{
			failures++;
			common->Printf( "  [FAIL] %s%s%s\n", label, ( detail != NULL && detail[0] != '\0' ) ? " — " : "", ( detail != NULL ) ? detail : "" );
		}
	};

	const ID_TIME_T kSrcTs = ( ID_TIME_T )1735000123;
	const uint64    kSrcLen = 4096ULL;

	// Pre-warm materials so material decl lookup does not trigger first-time allocations during BC-MEM-1 measurement
	const idMaterial* matDefault = declManager->FindMaterial( "_default", false );
	const idMaterial* matWhite   = declManager->FindMaterial( "_white", false );
	if( matDefault == NULL || matWhite == NULL )
	{
		report( "0. Pre-warm _default/_white materials", false, "declManager->FindMaterial returned NULL" );
		common->Printf( "bcModelSelfTest: FAIL (%d failures)\n", failures );
		return;
	}

	auto makeAlignedReadFile = []( const byte* data, int len, idFile_Memory& outMem ) -> bool
	{
		outMem.Clear( true );
		outMem.MakeWritable();
		outMem.SetAllocAlign( 64 );
		if( len > 0 )
		{
			outMem.PreAllocate( ( size_t )len + 1u );
			if( outMem.Write( data, len ) != len )
			{
				return false;
			}
		}
		outMem.MakeReadOnly();
		return true;
	};

	auto recomputeUbcCrcs = []( idList<byte, TAG_TEMP>& buf ) -> bool
	{
		if( ( size_t )buf.Num() < sizeof( ubcHeader_t ) )
		{
			return false;
		}
		ubcHeader_t hdr;
		memcpy( &hdr, buf.Ptr(), sizeof( hdr ) );
		const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
		if( hdr.numSections > UBC_MAX_SECTIONS || sizeof( ubcHeader_t ) + dirBytes > ( size_t )buf.Num() )
		{
			return false;
		}
		ubcSectionEntry_t* secs = reinterpret_cast<ubcSectionEntry_t*>( buf.Ptr() + sizeof( ubcHeader_t ) );
		for( uint16_t s = 0; s < hdr.numSections; ++s )
		{
			if( ( secs[s].flags & UBC_SEC_FLAG_HAS_CRC32 ) != 0u )
			{
				if( secs[s].offset > ( uint64_t )buf.Num() || secs[s].size > ( uint64_t )buf.Num() - secs[s].offset )
				{
					return false;
				}
				secs[s].crc32 = ( secs[s].size > 0u )
					? UbcCRC32( buf.Ptr() + ( size_t )secs[s].offset, ( size_t )secs[s].size )
					: UbcCRC32( NULL, 0 );
			}
		}
		hdr.sectionsCRC32 = ( hdr.numSections > 0u ) ? UbcCRC32( secs, dirBytes ) : UbcCRC32( NULL, 0 );
		hdr.headerCRC32   = UbcCRC32( &hdr, offsetof( ubcHeader_t, headerCRC32 ) );
		memcpy( buf.Ptr(), &hdr, sizeof( hdr ) );
		return true;
	};

	auto findSectionInBuf = []( const idList<byte, TAG_TEMP>& buf, const char fourCC[4], ubcSectionEntry_t& outSec ) -> bool
	{
		if( ( size_t )buf.Num() < sizeof( ubcHeader_t ) )
		{
			return false;
		}
		ubcHeader_t hdr;
		memcpy( &hdr, buf.Ptr(), sizeof( hdr ) );
		const size_t dirBytes = ( size_t )hdr.numSections * sizeof( ubcSectionEntry_t );
		if( hdr.numSections > UBC_MAX_SECTIONS || sizeof( ubcHeader_t ) + dirBytes > ( size_t )buf.Num() )
		{
			return false;
		}
		const ubcSectionEntry_t* secs = reinterpret_cast<const ubcSectionEntry_t*>( buf.Ptr() + sizeof( ubcHeader_t ) );
		for( uint16_t s = 0; s < hdr.numSections; ++s )
		{
			if( memcmp( secs[s].fourCC, fourCC, 4 ) == 0 )
			{
				outSec = secs[s];
				return true;
			}
		}
		return false;
	};

	auto weightsAreCanonical = []( const idDrawVert& dv, int numJoints ) -> bool
	{
		const int wsum = ( int )dv.color2[0] + ( int )dv.color2[1] + ( int )dv.color2[2] + ( int )dv.color2[3];
		if( wsum != 255 )
		{
			return false;
		}
		for( int k = 0; k < 4; ++k )
		{
			if( dv.color2[k] == 0 )
			{
				if( dv.color[k] != 0 )
				{
					return false;
				}
			}
			else if( ( int )dv.color[k] >= numJoints )
			{
				return false;
			}
		}
		for( int k = 0; k < 3; ++k )
		{
			if( dv.color2[k] < dv.color2[k + 1] )
			{
				return false;
			}
			if( dv.color2[k] == dv.color2[k + 1] && dv.color2[k] > 0 && dv.color[k] >= dv.color[k + 1] )
			{
				return false;
			}
		}
		return true;
	};

	// Shared synthetic 2-joint skeleton & 1-triangle rigged geometry for BMD5 & BGLB tests
	const int kRigJoints = 2;
	const int kRigRoundJoints = SIMD_ROUND_JOINTS( kRigJoints );
	idJointQuat rigDefaultPose[ kRigJoints ];
	rigDefaultPose[0].q.Set( 0.0f, 0.0f, 0.0f, 1.0f );
	rigDefaultPose[0].t.Set( 0.0f, 0.0f, 0.0f );
	rigDefaultPose[0].w = 0.0f;
	rigDefaultPose[1].q.Set( 0.0f, 0.0f, 0.0f, 1.0f );
	rigDefaultPose[1].t.Set( 0.0f, 0.0f, 16.0f );
	rigDefaultPose[1].w = 0.0f;

	idJointMat rigInvPose[ 8 ];
	for( int j = 0; j < 8; ++j )
	{
		rigInvPose[j].SetRotation( mat3_identity );
		rigInvPose[j].SetTranslation( vec3_origin );
	}
	rigInvPose[0].SetRotation( mat3_identity );
	rigInvPose[0].SetTranslation( vec3_origin );
	rigInvPose[1].SetRotation( mat3_identity );
	rigInvPose[1].SetTranslation( idVec3( 0.0f, 0.0f, -16.0f ) );
	SIMD_INIT_LAST_JOINT( rigInvPose, kRigJoints );

	idJointMat rigPosedJoints[ 8 ];
	for( int j = 0; j < 8; ++j )
	{
		rigPosedJoints[j].SetRotation( mat3_identity );
		rigPosedJoints[j].SetTranslation( vec3_origin );
	}
	rigPosedJoints[0].SetRotation( mat3_identity );
	rigPosedJoints[0].SetTranslation( vec3_origin );
	rigPosedJoints[1].SetRotation( mat3_identity );
	rigPosedJoints[1].SetTranslation( idVec3( 0.0f, 0.0f, 16.0f ) );
	SIMD_INIT_LAST_JOINT( rigPosedJoints, kRigJoints );

	renderEntity_t rigEnt;
	memset( &rigEnt, 0, sizeof( rigEnt ) );
	rigEnt.numJoints = kRigJoints;
	rigEnt.joints = rigPosedJoints;

	idDrawVert rigVerts[ 3 ];
	for( int v = 0; v < 3; ++v )
	{
		rigVerts[v].Clear();
		rigVerts[v].SetNormal( 0.0f, 0.0f, 1.0f );
	}
	rigVerts[0].xyz.Set( 0.0f, 0.0f, 0.0f );
	rigVerts[0].SetTexCoord( 0.0f, 0.0f );
	rigVerts[0].color[0] = 0;  rigVerts[0].color[1] = 0;  rigVerts[0].color[2] = 0;  rigVerts[0].color[3] = 0;
	rigVerts[0].color2[0] = 255; rigVerts[0].color2[1] = 0; rigVerts[0].color2[2] = 0; rigVerts[0].color2[3] = 0;

	rigVerts[1].xyz.Set( 8.0f, 0.0f, 0.0f );
	rigVerts[1].SetTexCoord( 1.0f, 0.0f );
	rigVerts[1].color[0] = 0;  rigVerts[1].color[1] = 1;  rigVerts[1].color[2] = 0;  rigVerts[1].color[3] = 0;
	rigVerts[1].color2[0] = 200; rigVerts[1].color2[1] = 55; rigVerts[1].color2[2] = 0; rigVerts[1].color2[3] = 0;

	rigVerts[2].xyz.Set( 0.0f, 8.0f, 16.0f );
	rigVerts[2].SetTexCoord( 0.0f, 1.0f );
	rigVerts[2].color[0] = 1;  rigVerts[2].color[1] = 0;  rigVerts[2].color[2] = 0;  rigVerts[2].color[3] = 0;
	rigVerts[2].color2[0] = 255; rigVerts[2].color2[1] = 0; rigVerts[2].color2[2] = 0; rigVerts[2].color2[3] = 0;

	const uint32_t kRigPaddedIdx = ( 3u + UBC_MODEL_TRI_IDX_ALIGN_ELEMS - 1u ) & ~( UBC_MODEL_TRI_IDX_ALIGN_ELEMS - 1u );
	triIndex_t rigIndexes[ 16 ];
	memset( rigIndexes, 0, sizeof( rigIndexes ) );
	rigIndexes[0] = 0;
	rigIndexes[1] = 1;
	rigIndexes[2] = 2;

	idBounds rigBounds;
	rigBounds.Clear();
	for( int v = 0; v < 3; ++v )
	{
		rigBounds.AddPoint( rigVerts[v].xyz );
	}

	surfaceSkinBounds_t rigSbnd;
	R_BuildSurfaceSkinBounds( rigVerts, 3, rigInvPose, kRigJoints, rigSbnd );

	idList<byte, TAG_TEMP> validBrmsBytes;
	idList<byte, TAG_TEMP> validBmd5Bytes;
	idList<byte, TAG_TEMP> validBglbBytes;

	// -------------------------------------------------------------------------
	// 1. 'BRMS' v113 (idRenderModelStatic) write -> zero-copy load -> parity -> purge/reload
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

		idRenderModelStatic srcBrms;
		srcBrms.InitEmpty( "bc_brms.lwo" );

		// Surface 0: 4-vert quad
		srfTriangles_t* tri0 = srcBrms.AllocSurfaceTriangles( 4, 6 );
		tri0->numVerts = 4;
		tri0->numIndexes = 6;
		const idVec3 quadPos[4] =
		{
			idVec3( 0.0f,  0.0f, 0.0f ),
			idVec3( 16.0f, 0.0f, 0.0f ),
			idVec3( 16.0f, 16.0f, 0.0f ),
			idVec3( 0.0f,  16.0f, 0.0f )
		};
		const float quadU[4] = { 0.0f, 1.0f, 1.0f, 0.0f };
		const float quadV[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
		for( int v = 0; v < 4; ++v )
		{
			tri0->verts[v].Clear();
			tri0->verts[v].xyz = quadPos[v];
			tri0->verts[v].SetTexCoord( quadU[v], quadV[v] );
			tri0->verts[v].SetNormal( 0.0f, 0.0f, 1.0f );
		}
		tri0->indexes[0] = 0; tri0->indexes[1] = 1; tri0->indexes[2] = 2;
		tri0->indexes[3] = 0; tri0->indexes[4] = 2; tri0->indexes[5] = 3;
		modelSurface_t surf0{};
		surf0.id = 0;
		surf0.shader = matDefault;
		surf0.geometry = tri0;
		srcBrms.AddSurface( surf0 );

		// Surface 1: 3-vert triangle
		srfTriangles_t* tri1 = srcBrms.AllocSurfaceTriangles( 3, 3 );
		tri1->numVerts = 3;
		tri1->numIndexes = 3;
		const idVec3 triPos[3] =
		{
			idVec3( 0.0f, 0.0f, 4.0f ),
			idVec3( 8.0f, 0.0f, 4.0f ),
			idVec3( 0.0f, 8.0f, 4.0f )
		};
		for( int v = 0; v < 3; ++v )
		{
			tri1->verts[v].Clear();
			tri1->verts[v].xyz = triPos[v];
			tri1->verts[v].SetTexCoord( ( v == 1 ) ? 1.0f : 0.0f, ( v == 2 ) ? 1.0f : 0.0f );
			tri1->verts[v].SetNormal( 0.0f, 0.0f, 1.0f );
		}
		tri1->indexes[0] = 0; tri1->indexes[1] = 1; tri1->indexes[2] = 2;
		modelSurface_t surf1{};
		surf1.id = 1;
		surf1.shader = matWhite;
		surf1.geometry = tri1;
		srcBrms.AddSurface( surf1 );

		srcBrms.FinishSurfaces( false );

		idFile_Memory brmsMem( "bc_brms_rt" );
		brmsMem.SetAllocAlign( 64 );
		if( !srcBrms.WriteBinaryModelWithLength( &brmsMem, kSrcTs, kSrcLen ) || brmsMem.Length64() <= 0 )
		{
			ok = false;
			detail = "WriteBinaryModelWithLength failed";
		}
		else
		{
			validBrmsBytes.SetNum( ( int )brmsMem.Length64() );
			memcpy( validBrmsBytes.Ptr(), brmsMem.GetDataPtr(), ( size_t )validBrmsBytes.Num() );
			brmsMem.MakeReadOnly();

			idRenderModelStatic dstBrms;
			dstBrms.InitEmpty( "bc_brms.lwo" );

			const unsigned int modelBefore  = Mem_GetTagAllocationCount( TAG_MODEL );
			const unsigned int idfileBefore = Mem_GetTagAllocationCount( TAG_IDFILE );
			const bool loaded = dstBrms.LoadBinaryModel( &brmsMem, kSrcTs, 0 );
			const unsigned int modelDelta  = Mem_GetTagAllocationCount( TAG_MODEL ) - modelBefore;
			const unsigned int idfileDelta = Mem_GetTagAllocationCount( TAG_IDFILE ) - idfileBefore;

			if( !loaded || !dstBrms.HasBinarySlab() || !dstBrms.BinarySlabWasAdoptedZeroCopy() )
			{
				ok = false;
				detail = "BRMS did not adopt single slab zero-copy";
			}
			else if( modelDelta > 2u || idfileDelta != 0u )
			{
				ok = false;
				detail.Format( "Gate BC-MEM-1 alloc delta exceeded (TAG_MODEL=%u limit<=2, TAG_IDFILE=%u limit==0)",
							   modelDelta, idfileDelta );
			}
			else if( dstBrms.Memory() < validBrmsBytes.Num() )
			{
				ok = false;
				detail.Format( "Memory()=%d < slabSize=%d", dstBrms.Memory(), validBrmsBytes.Num() );
			}
			else if( dstBrms.NumSurfaces() != srcBrms.NumSurfaces() ||
					 dstBrms.Bounds( NULL ) != srcBrms.Bounds( NULL ) )
			{
				ok = false;
				detail = "BRMS surface count or bounds mismatch";
			}

			for( int s = 0; ok && s < srcBrms.NumSurfaces(); ++s )
			{
				const modelSurface_t* a = srcBrms.Surface( s );
				const modelSurface_t* b = dstBrms.Surface( s );
				if( a == NULL || b == NULL || a->id != b->id || a->shader != b->shader ||
					a->geometry == NULL || b->geometry == NULL ||
					a->geometry->numVerts != b->geometry->numVerts ||
					a->geometry->numIndexes != b->geometry->numIndexes ||
					a->geometry->bounds != b->geometry->bounds )
				{
					ok = false;
					detail.Format( "BRMS surface[%d] descriptor/material mismatch", s );
					break;
				}
				for( int v = 0; v < a->geometry->numVerts; ++v )
				{
					if( a->geometry->verts[v].xyz != b->geometry->verts[v].xyz )
					{
						ok = false;
						detail.Format( "BRMS surface[%d] vertex[%d] mismatch", s, v );
						break;
					}
				}
				for( int k = 0; ok && k < a->geometry->numIndexes; ++k )
				{
					if( a->geometry->indexes[k] != b->geometry->indexes[k] )
					{
						ok = false;
						detail.Format( "BRMS surface[%d] index[%d] mismatch", s, k );
						break;
					}
				}
			}

			// PurgeModel + clean reload
			if( ok )
			{
				dstBrms.PurgeModel();
				if( dstBrms.HasBinarySlab() || dstBrms.NumSurfaces() != 0 )
				{
					ok = false;
					detail = "BRMS PurgeModel did not release slab/surfaces";
				}
				else
				{
					idFile_Memory reloadMem( "bc_brms_reload" );
					if( !makeAlignedReadFile( validBrmsBytes.Ptr(), validBrmsBytes.Num(), reloadMem ) ||
						!dstBrms.LoadBinaryModel( &reloadMem, kSrcTs, 0 ) ||
						!dstBrms.BinarySlabWasAdoptedZeroCopy() ||
						dstBrms.NumSurfaces() != srcBrms.NumSurfaces() )
					{
						ok = false;
						detail = "BRMS reload after PurgeModel failed";
					}
					dstBrms.PurgeModel();
				}
			}
		}
		report( "1. UBC1 'BRMS' v113 write, zero-copy load, parity & purge/reload", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// 2. 'BMD5' v108 (idRenderModelMD5) write -> zero-copy load -> trace/skin parity -> purge
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

		// Build synthetic valid 'BMD5' v108 seed container via idBinContainerWriter
		idFile_Memory seedMem( "bc_bmd5_seed" );
		{
			ubcStringPoolBuilder_t strs;
			ubcBmd5Meta_t meta{};
			meta.bounds[0] = rigBounds[0][0]; meta.bounds[1] = rigBounds[0][1]; meta.bounds[2] = rigBounds[0][2];
			meta.bounds[3] = rigBounds[1][0]; meta.bounds[4] = rigBounds[1][1]; meta.bounds[5] = rigBounds[1][2];
			meta.numJoints = ( uint32_t )kRigJoints;
			meta.numMeshes = 1u;
			meta.modelFlags = UBC_MODEL_FLAG_RELOADABLE | UBC_MODEL_FLAG_HAS_DRAW | UBC_MODEL_FLAG_HAS_INTERACT | UBC_MODEL_FLAG_HAS_SHADOW;
			meta.nameStrOff = strs.Add( "bc_bmd5.md5mesh" );

			ubcJointDesc_t jDescs[ kRigJoints ];
			jDescs[0].nameStrOff = strs.Add( "origin" ); jDescs[0].parentIndex = -1;
			jDescs[1].nameStrOff = strs.Add( "bone1" );  jDescs[1].parentIndex = 0;

			ubcMd5MeshDesc_t mDesc{};
			mDesc.shaderStrOff = strs.Add( "_default" );
			mDesc.surfaceNum = 0;
			mDesc.numVerts = 3u;
			mDesc.numTris = 1u;
			mDesc.numMeshJoints = 2u;
			mDesc.firstMeshJoint = 0u;
			mDesc.maxJointVertDist = rigSbnd.maxDist;
			mDesc.numSourceVerts = 3u;
			mDesc.numOutputVerts = 3u;
			mDesc.numIndexes = 3u;
			const byte mjntBytes[ 2 ] = { 0, 1 };

			const uint16_t kMeta   = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
			const uint16_t kBulk64 = kMeta | UBC_SEC_FLAG_BULK_MEDIA | UBC_SEC_FLAG_ALIGN_64;

			idBinContainerWriter w;
			ok = w.BeginMemory( &seedMem, UBC_MODEL_ASSET_BMD5, UBC_BMD5_FORMAT_VERSION, 10,
								UBC_FLAG_FROM_SOURCE_CACHE | UBC_FLAG_ALIGN_64 | UBC_FLAG_SECTION_CRCS, 4096 );
			if( ok )
			{
				w.SetMetadata( 0u, 0ULL, ( int64_t )kSrcTs, kSrcLen, 0u );
				ok = w.WriteSection( "META", &meta, sizeof( meta ), 1, kMeta, 0 ) &&
					 w.WriteSection( "STRS", strs.Data(), strs.Size(), 1, kMeta, 0 ) &&
					 R_WriteRiggedSkeletonUBC( w, NULL, kRigJoints, rigDefaultPose, kRigJoints,
											   rigInvPose, kRigRoundJoints, &rigSbnd, 1, jDescs ) &&
					 w.WriteSection( "MESH", &mDesc, sizeof( mDesc ), 1, kMeta, 1u ) &&
					 w.WriteSection( "MJNT", mjntBytes, sizeof( mjntBytes ), 1, kMeta, 2u ) &&
					 w.WriteSection( "VERT", rigVerts, sizeof( rigVerts ), 1, kBulk64, 3u ) &&
					 w.WriteSection( "INDX", rigIndexes, ( uint64_t )kRigPaddedIdx * sizeof( triIndex_t ), 1, kBulk64, kRigPaddedIdx ) &&
					 w.Commit();
			}
			if( !ok )
			{
				detail.Format( "BMD5 seed encode failed: %s", w.GetLastError() );
			}
			else
			{
				seedMem.MakeReadOnly();
			}
		}

		// Load seed -> exercise real idRenderModelMD5::WriteBinaryModelWithLength -> measure zero-copy load
		idRenderModelMD5 seedMd5;
		seedMd5.InitEmpty( "bc_bmd5.md5mesh" );
		if( ok && !seedMd5.LoadBinaryModel( &seedMem, kSrcTs, 0 ) )
		{
			ok = false;
			detail = "BMD5 seed LoadBinaryModel failed";
		}

		idFile_Memory bmd5Mem( "bc_bmd5_rt" );
		bmd5Mem.SetAllocAlign( 64 );
		if( ok && ( !seedMd5.WriteBinaryModelWithLength( &bmd5Mem, kSrcTs, kSrcLen ) || bmd5Mem.Length64() <= 0 ) )
		{
			ok = false;
			detail = "idRenderModelMD5::WriteBinaryModelWithLength failed";
		}

		if( ok )
		{
			validBmd5Bytes.SetNum( ( int )bmd5Mem.Length64() );
			memcpy( validBmd5Bytes.Ptr(), bmd5Mem.GetDataPtr(), ( size_t )validBmd5Bytes.Num() );
			bmd5Mem.MakeReadOnly();

			idRenderModelMD5 dstMd5;
			dstMd5.InitEmpty( "bc_bmd5.md5mesh" );

			const unsigned int modelBefore  = Mem_GetTagAllocationCount( TAG_MODEL );
			const unsigned int idfileBefore = Mem_GetTagAllocationCount( TAG_IDFILE );
			const bool loaded = dstMd5.LoadBinaryModel( &bmd5Mem, kSrcTs, 0 );
			const unsigned int modelDelta  = Mem_GetTagAllocationCount( TAG_MODEL ) - modelBefore;
			const unsigned int idfileDelta = Mem_GetTagAllocationCount( TAG_IDFILE ) - idfileBefore;

			if( !loaded || !dstMd5.HasBinarySlab() || !dstMd5.BinarySlabWasAdoptedZeroCopy() )
			{
				ok = false;
				detail = "BMD5 did not adopt single slab zero-copy";
			}
			else if( modelDelta > 1u || idfileDelta != 0u )
			{
				ok = false;
				detail.Format( "Gate BC-MEM-1 alloc delta exceeded (TAG_MODEL=%u limit<=1, TAG_IDFILE=%u limit==0)",
							   modelDelta, idfileDelta );
			}
			else if( dstMd5.Memory() < validBmd5Bytes.Num() )
			{
				ok = false;
				detail.Format( "BMD5 Memory()=%d < slabSize=%d", dstMd5.Memory(), validBmd5Bytes.Num() );
			}
			else if( dstMd5.NumJoints() != kRigJoints ||
					 dstMd5.GetJoints() == NULL ||
					 idStr::Cmp( dstMd5.GetJoints()[0].name.c_str(), "origin" ) != 0 ||
					 dstMd5.GetJoints()[0].parent != NULL ||
					 idStr::Cmp( dstMd5.GetJoints()[1].name.c_str(), "bone1" ) != 0 ||
					 dstMd5.GetJoints()[1].parent != &dstMd5.GetJoints()[0] ||
					 dstMd5.Bounds( NULL ) != rigBounds ||
					 dstMd5.NumTraceSurfaces() != 1 )
			{
				ok = false;
				detail = "BMD5 joints/bounds/NumTraceSurfaces mismatch";
			}

			if( ok )
			{
				traceSurface_t ts{};
				idBounds tracedBnds;
				if( !dstMd5.GetTraceSurface( 0, ts ) ||
					ts.shader != matDefault || ts.numVerts != 3 || ts.numIndexes != 3 ||
					ts.verts == NULL || ts.indexes == NULL ||
					ts.verts[0].xyz != rigVerts[0].xyz || ts.verts[1].xyz != rigVerts[1].xyz || ts.verts[2].xyz != rigVerts[2].xyz ||
					ts.indexes[0] != 0 || ts.indexes[1] != 1 || ts.indexes[2] != 2 )
				{
					ok = false;
					detail = "BMD5 GetTraceSurface parity mismatch";
				}
				else if( !dstMd5.TraceSurfaceBounds( 0, &rigEnt, tracedBnds ) ||
						 !tracedBnds.ContainsPoint( rigVerts[0].xyz ) ||
						 !tracedBnds.ContainsPoint( rigVerts[1].xyz ) ||
						 !tracedBnds.ContainsPoint( rigVerts[2].xyz ) )
				{
					ok = false;
					detail = "BMD5 TraceSurfaceBounds failed or did not enclose bind vertices";
				}
			}

			// Bit-exact re-write parity + PurgeModel
			if( ok )
			{
				idFile_Memory rtMem( "bc_bmd5_rt2" );
				if( !dstMd5.WriteBinaryModelWithLength( &rtMem, kSrcTs, kSrcLen ) ||
					( int )rtMem.Length64() != validBmd5Bytes.Num() ||
					memcmp( rtMem.GetDataPtr(), validBmd5Bytes.Ptr(), ( size_t )validBmd5Bytes.Num() ) != 0 )
				{
					ok = false;
					detail = "BMD5 re-serialized bytes differ from original";
				}
			}

			dstMd5.PurgeModel();
			if( ok && ( dstMd5.HasBinarySlab() || dstMd5.NumTraceSurfaces() != 0 ) )
			{
				ok = false;
				detail = "BMD5 PurgeModel did not release slab/trace surfaces";
			}
		}
		seedMd5.PurgeModel();
		report( "2. UBC1 'BMD5' v108 write, zero-copy load, trace/joint parity & purge", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// 3. 'BGLB' v111 (idRenderModelGLTF) write -> zero-copy load -> weight/trace parity -> purge
	// -------------------------------------------------------------------------
	{
		bool ok = true;
		idStr detail;

		idFile_Memory seedMem( "bc_bglb_seed" );
		{
			srfTriangles_t* tri = R_AllocStaticTriSurf();
			R_AllocStaticTriSurfVerts( tri, 3 );
			R_AllocStaticTriSurfIndexes( tri, 3 );
			tri->numVerts = 3;
			tri->numIndexes = 3;
			memcpy( tri->verts, rigVerts, sizeof( rigVerts ) );
			tri->indexes[0] = 0; tri->indexes[1] = 1; tri->indexes[2] = 2;
			tri->bounds = rigBounds;

			idList<modelSurface_t, TAG_MODEL> gltfSurfs;
			modelSurface_t surf{};
			surf.id = 0;
			surf.shader = matDefault;
			surf.geometry = tri;
			gltfSurfs.Append( surf );

			ubcStringPoolBuilder_t strs;
			idList<ubcModelSurfaceDesc_t, TAG_TEMP> surfDescs;
			ubcModelSurfacesPlan_t surfPlan;
			ok = R_PrepareModelSurfacesUBC( gltfSurfs, strs, surfDescs, surfPlan );

			ubcBglbMeta_t meta{};
			meta.bounds[0] = rigBounds[0][0]; meta.bounds[1] = rigBounds[0][1]; meta.bounds[2] = rigBounds[0][2];
			meta.bounds[3] = rigBounds[1][0]; meta.bounds[4] = rigBounds[1][1]; meta.bounds[5] = rigBounds[1][2];
			meta.numSurfaces = 1u;
			meta.numJoints = ( uint32_t )kRigJoints;
			meta.modelFlags = UBC_MODEL_FLAG_RELOADABLE | UBC_MODEL_FLAG_HAS_DRAW | UBC_MODEL_FLAG_HAS_INTERACT | UBC_MODEL_FLAG_HAS_SHADOW;
			meta.modelState = ( int32_t )DM_CACHED;
			meta.rootID = -1;
			meta.maxJointVertDist = rigSbnd.maxDist;
			meta.declSourceTimeStamp = 0;
			meta.effectiveSourceTimeStamp = 0;
			meta.nameStrOff = strs.Add( "bc_bglb.glb" );
			meta.gltfFileNameStrOff = strs.Add( "bc_bglb.glb" );
			meta.resolvedGltfSourceStrOff = strs.Add( "bc_bglb.glb" );

			const uint32_t aFlags = UBC_BGLB_AFLAG_IS_SKINNED |
									( r_gltfMergeSkinnedSurfaces.GetBool() ? UBC_BGLB_AFLAG_MERGED_SKINNED : 0u );
			meta.gltfFlags = aFlags;

			ubcJointDesc_t jDescs[ kRigJoints ];
			jDescs[0].nameStrOff = strs.Add( "origin" ); jDescs[0].parentIndex = -1;
			jDescs[1].nameStrOff = strs.Add( "bone1" );  jDescs[1].parentIndex = 0;

			const uint16_t kMeta = UBC_SEC_FLAG_HAS_CRC32 | UBC_SEC_FLAG_REQUIRED;
			const uint16_t totalSections = ( uint16_t )( 2u + surfPlan.numSections + 4u );

			idBinContainerWriter w;
			if( ok )
			{
				ok = w.BeginMemory( &seedMem, UBC_MODEL_ASSET_BGLB, UBC_BGLB_FORMAT_VERSION, totalSections,
									UBC_FLAG_FROM_SOURCE_CACHE | UBC_FLAG_ALIGN_64 | UBC_FLAG_SECTION_CRCS, 4096 );
			}
			if( ok )
			{
				w.SetMetadata( 0u, 0ULL, ( int64_t )kSrcTs, kSrcLen, aFlags );
				ok = w.WriteSection( "META", &meta, sizeof( meta ), 1, kMeta, 0 ) &&
					 w.WriteSection( "STRS", strs.Data(), strs.Size(), 1, kMeta, 0 ) &&
					 R_WriteModelSurfacesUBC( w, gltfSurfs, surfDescs, surfPlan ) &&
					 R_WriteRiggedSkeletonUBC( w, NULL, kRigJoints, rigDefaultPose, kRigJoints,
											   rigInvPose, kRigRoundJoints, &rigSbnd, 1, jDescs ) &&
					 w.Commit();
			}
			R_FreeStaticTriSurf( tri );
			if( !ok )
			{
				detail.Format( "BGLB seed encode failed: %s", w.GetLastError() );
			}
			else
			{
				seedMem.MakeReadOnly();
			}
		}

		idRenderModelGLTF seedGltf;
		seedGltf.SetRequestedNameAndSource( "bc_bglb.glb", "bc_bglb.glb" );
		if( ok && !seedGltf.LoadBinaryModel( &seedMem, kSrcTs, 0 ) )
		{
			ok = false;
			detail = "BGLB seed LoadBinaryModel failed";
		}

		idFile_Memory bglbMem( "bc_bglb_rt" );
		bglbMem.SetAllocAlign( 64 );
		if( ok && ( !seedGltf.WriteBinaryModelWithLength( &bglbMem, kSrcTs, kSrcLen ) || bglbMem.Length64() <= 0 ) )
		{
			ok = false;
			detail = "idRenderModelGLTF::WriteBinaryModelWithLength failed";
		}

		if( ok )
		{
			validBglbBytes.SetNum( ( int )bglbMem.Length64() );
			memcpy( validBglbBytes.Ptr(), bglbMem.GetDataPtr(), ( size_t )validBglbBytes.Num() );
			bglbMem.MakeReadOnly();

			idRenderModelGLTF dstGltf;
			dstGltf.SetRequestedNameAndSource( "bc_bglb.glb", "bc_bglb.glb" );

			const unsigned int modelBefore  = Mem_GetTagAllocationCount( TAG_MODEL );
			const unsigned int idfileBefore = Mem_GetTagAllocationCount( TAG_IDFILE );
			const bool loaded = dstGltf.LoadBinaryModel( &bglbMem, kSrcTs, 0 );
			const unsigned int modelDelta  = Mem_GetTagAllocationCount( TAG_MODEL ) - modelBefore;
			const unsigned int idfileDelta = Mem_GetTagAllocationCount( TAG_IDFILE ) - idfileBefore;

			if( !loaded || !dstGltf.HasBinarySlab() || !dstGltf.BinarySlabWasAdoptedZeroCopy() )
			{
				ok = false;
				detail = "BGLB did not adopt single slab zero-copy";
			}
			else if( modelDelta > 2u || idfileDelta != 0u )
			{
				ok = false;
				detail.Format( "Gate BC-MEM-1 alloc delta exceeded (TAG_MODEL=%u limit<=2, TAG_IDFILE=%u limit==0)",
							   modelDelta, idfileDelta );
			}
			else if( dstGltf.Memory() < validBglbBytes.Num() )
			{
				ok = false;
				detail.Format( "BGLB Memory()=%d < slabSize=%d", dstGltf.Memory(), validBglbBytes.Num() );
			}
			else if( dstGltf.NumSurfaces() != 1 || dstGltf.NumJoints() != kRigJoints ||
					 dstGltf.IsDynamicModel() != DM_CACHED ||
					 dstGltf.GetJoints() == NULL ||
					 idStr::Cmp( dstGltf.GetJoints()[0].name.c_str(), "origin" ) != 0 ||
					 dstGltf.GetJoints()[0].parent != NULL ||
					 idStr::Cmp( dstGltf.GetJoints()[1].name.c_str(), "bone1" ) != 0 ||
					 dstGltf.GetJoints()[1].parent != &dstGltf.GetJoints()[0] ||
					 dstGltf.Bounds( NULL ) != rigBounds ||
					 dstGltf.NumTraceSurfaces() != 1 )
			{
				ok = false;
				detail = "BGLB surface/joint/bounds/state mismatch";
			}

			if( ok )
			{
				const modelSurface_t* surf = dstGltf.Surface( 0 );
				if( surf == NULL || surf->shader != matDefault || surf->geometry == NULL ||
					surf->geometry->numVerts != 3 || surf->geometry->numIndexes != 3 )
				{
					ok = false;
					detail = "BGLB surface geometry mismatch";
				}
				else
				{
					for( int v = 0; v < 3; ++v )
					{
						if( surf->geometry->verts[v].xyz != rigVerts[v].xyz ||
							!weightsAreCanonical( surf->geometry->verts[v], kRigJoints ) )
						{
							ok = false;
							detail.Format( "BGLB vertex[%d] position or canonical weight parity failed", v );
							break;
						}
					}
				}
			}

			if( ok )
			{
				traceSurface_t ts{};
				idBounds tracedBnds;
				if( !dstGltf.GetTraceSurface( 0, ts ) || ts.numVerts != 3 || ts.numIndexes != 3 ||
					!dstGltf.TraceSurfaceBounds( 0, &rigEnt, tracedBnds ) ||
					!tracedBnds.ContainsPoint( rigVerts[0].xyz ) ||
					!tracedBnds.ContainsPoint( rigVerts[1].xyz ) ||
					!tracedBnds.ContainsPoint( rigVerts[2].xyz ) )
				{
					ok = false;
					detail = "BGLB trace surface or posed bounds failed";
				}
			}

			if( ok )
			{
				idFile_Memory rtMem( "bc_bglb_rt2" );
				if( !dstGltf.WriteBinaryModelWithLength( &rtMem, kSrcTs, kSrcLen ) ||
					( int )rtMem.Length64() != validBglbBytes.Num() ||
					memcmp( rtMem.GetDataPtr(), validBglbBytes.Ptr(), ( size_t )validBglbBytes.Num() ) != 0 )
				{
					ok = false;
					detail = "BGLB re-serialized bytes differ from original";
				}
			}

			dstGltf.PurgeModel();
			if( ok && ( dstGltf.HasBinarySlab() || dstGltf.NumSurfaces() != 0 ) )
			{
				ok = false;
				detail = "BGLB PurgeModel did not release slab/surfaces";
			}
		}
		seedGltf.PurgeModel();
		report( "3. UBC1 'BGLB' v111 write, zero-copy load, weight/trace parity & purge", ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	// -------------------------------------------------------------------------
	// 4. Malformed Payload Fuzz Suite across 'BRMS', 'BMD5', and 'BGLB'
	// -------------------------------------------------------------------------
	{
		bool ok = ( validBrmsBytes.Num() > 0 && validBmd5Bytes.Num() > 0 && validBglbBytes.Num() > 0 );
		idStr detail;

		auto expectRejectBrms = [&]( const char* caseName, const byte* data, int len )
		{
			if( !ok ) { return; }
			idFile_Memory fm( caseName );
			makeAlignedReadFile( data, len, fm );
			idRenderModelStatic m;
			m.InitEmpty( "bc_fuzz.lwo" );
			if( m.LoadBinaryModel( &fm, kSrcTs, 0 ) || m.HasBinarySlab() )
			{
				ok = false;
				detail.Format( "BRMS accepted malformed case '%s'", caseName );
				m.PurgeModel();
			}
		};
		auto expectRejectBmd5 = [&]( const char* caseName, const byte* data, int len )
		{
			if( !ok ) { return; }
			idFile_Memory fm( caseName );
			makeAlignedReadFile( data, len, fm );
			idRenderModelMD5 m;
			m.InitEmpty( "bc_fuzz.md5mesh" );
			if( m.LoadBinaryModel( &fm, kSrcTs, 0 ) || m.HasBinarySlab() )
			{
				ok = false;
				detail.Format( "BMD5 accepted malformed case '%s'", caseName );
				m.PurgeModel();
			}
		};
		auto expectRejectBglb = [&]( const char* caseName, const byte* data, int len )
		{
			if( !ok ) { return; }
			idFile_Memory fm( caseName );
			makeAlignedReadFile( data, len, fm );
			idRenderModelGLTF m;
			m.SetRequestedNameAndSource( "bc_fuzz.glb", "bc_fuzz.glb" );
			if( m.LoadBinaryModel( &fm, kSrcTs, 0 ) || m.HasBinarySlab() )
			{
				ok = false;
				detail.Format( "BGLB accepted malformed case '%s'", caseName );
				m.PurgeModel();
			}
		};

		if( ok )
		{
			// 4a. Truncated payloads
			expectRejectBrms( "brms_trunc_32", validBrmsBytes.Ptr(), 32 );
			expectRejectBrms( "brms_trunc_half", validBrmsBytes.Ptr(), validBrmsBytes.Num() / 2 );
			expectRejectBmd5( "bmd5_trunc_32", validBmd5Bytes.Ptr(), 32 );
			expectRejectBmd5( "bmd5_trunc_half", validBmd5Bytes.Ptr(), validBmd5Bytes.Num() / 2 );
			expectRejectBglb( "bglb_trunc_32", validBglbBytes.Ptr(), 32 );
			expectRejectBglb( "bglb_trunc_half", validBglbBytes.Ptr(), validBglbBytes.Num() / 2 );

			// 4b. Bad magic
			{
				idList<byte, TAG_TEMP> b = validBrmsBytes; memcpy( b.Ptr(), "XXXX", 4 );
				expectRejectBrms( "brms_bad_magic", b.Ptr(), b.Num() );
				b = validBmd5Bytes; memcpy( b.Ptr(), "XXXX", 4 );
				expectRejectBmd5( "bmd5_bad_magic", b.Ptr(), b.Num() );
				b = validBglbBytes; memcpy( b.Ptr(), "XXXX", 4 );
				expectRejectBglb( "bglb_bad_magic", b.Ptr(), b.Num() );
			}

			// 4c. Bad formatVersion (valid header CRC)
			auto testBadVersion = [&]( const idList<byte, TAG_TEMP>& src, auto&& rejectFn, const char* tag )
			{
				idList<byte, TAG_TEMP> b = src;
				ubcHeader_t hdr;
				memcpy( &hdr, b.Ptr(), sizeof( hdr ) );
				hdr.formatVersion = 999u;
				memcpy( b.Ptr(), &hdr, sizeof( hdr ) );
				recomputeUbcCrcs( b );
				rejectFn( tag, b.Ptr(), b.Num() );
			};
			testBadVersion( validBrmsBytes, expectRejectBrms, "brms_bad_ver" );
			testBadVersion( validBmd5Bytes, expectRejectBmd5, "bmd5_bad_ver" );
			testBadVersion( validBglbBytes, expectRejectBglb, "bglb_bad_ver" );

			// 4d. OOB triangle index in INDX (valid CRCs)
			auto testOobIndex = [&]( const idList<byte, TAG_TEMP>& src, auto&& rejectFn, const char* tag )
			{
				idList<byte, TAG_TEMP> b = src;
				ubcSectionEntry_t sec{};
				if( findSectionInBuf( b, "INDX", sec ) && sec.size >= sizeof( triIndex_t ) )
				{
					triIndex_t badIdx = ( triIndex_t )9999;
					memcpy( b.Ptr() + ( size_t )sec.offset, &badIdx, sizeof( badIdx ) );
					recomputeUbcCrcs( b );
					rejectFn( tag, b.Ptr(), b.Num() );
				}
			};
			testOobIndex( validBrmsBytes, expectRejectBrms, "brms_oob_index" );
			testOobIndex( validBmd5Bytes, expectRejectBmd5, "bmd5_oob_index" );
			testOobIndex( validBglbBytes, expectRejectBglb, "bglb_oob_index" );

			// 4e. OOB joint parentIndex in JNTS (valid CRCs)
			auto testOobJointParent = [&]( const idList<byte, TAG_TEMP>& src, auto&& rejectFn, const char* tag )
			{
				idList<byte, TAG_TEMP> b = src;
				ubcSectionEntry_t sec{};
				if( findSectionInBuf( b, "JNTS", sec ) && sec.size >= 2 * sizeof( ubcJointDesc_t ) )
				{
					ubcJointDesc_t jd{};
					memcpy( &jd, b.Ptr() + ( size_t )sec.offset + sizeof( ubcJointDesc_t ), sizeof( jd ) );
					jd.parentIndex = 5;
					memcpy( b.Ptr() + ( size_t )sec.offset + sizeof( ubcJointDesc_t ), &jd, sizeof( jd ) );
					recomputeUbcCrcs( b );
					rejectFn( tag, b.Ptr(), b.Num() );
				}
			};
			testOobJointParent( validBmd5Bytes, expectRejectBmd5, "bmd5_oob_parent" );
			testOobJointParent( validBglbBytes, expectRejectBglb, "bglb_oob_parent" );

			// 4f. Non-NUL-terminated STRS (last byte overwritten with 'X', valid CRCs)
			auto testNonNulStrs = [&]( const idList<byte, TAG_TEMP>& src, auto&& rejectFn, const char* tag )
			{
				idList<byte, TAG_TEMP> b = src;
				ubcSectionEntry_t sec{};
				if( findSectionInBuf( b, "STRS", sec ) && sec.size >= 2 )
				{
					b[ ( int )( sec.offset + sec.size - 1 ) ] = 'X';
					recomputeUbcCrcs( b );
					rejectFn( tag, b.Ptr(), b.Num() );
				}
			};
			testNonNulStrs( validBrmsBytes, expectRejectBrms, "brms_non_nul_strs" );
			testNonNulStrs( validBmd5Bytes, expectRejectBmd5, "bmd5_non_nul_strs" );
			testNonNulStrs( validBglbBytes, expectRejectBglb, "bglb_non_nul_strs" );

			// 4g. Zero total vertex skin weight in VERT (valid CRCs)
			auto testZeroWeight = [&]( const idList<byte, TAG_TEMP>& src, auto&& rejectFn, const char* tag )
			{
				idList<byte, TAG_TEMP> b = src;
				ubcSectionEntry_t sec{};
				if( findSectionInBuf( b, "VERT", sec ) && sec.size >= sizeof( idDrawVert ) )
				{
					idDrawVert dv;
					memcpy( &dv, b.Ptr() + ( size_t )sec.offset, sizeof( dv ) );
					dv.color2[0] = dv.color2[1] = dv.color2[2] = dv.color2[3] = 0;
					memcpy( b.Ptr() + ( size_t )sec.offset, &dv, sizeof( dv ) );
					recomputeUbcCrcs( b );
					rejectFn( tag, b.Ptr(), b.Num() );
				}
			};
			testZeroWeight( validBmd5Bytes, expectRejectBmd5, "bmd5_zero_weight" );
			testZeroWeight( validBglbBytes, expectRejectBglb, "bglb_zero_weight" );
		}
		report( "4. Malformed payload fuzz suite (BRMS/BMD5/BGLB: trunc, magic, ver, OOB idx/parent, non-NUL STRS, zero weight)",
				ok, detail.IsEmpty() ? NULL : detail.c_str() );
	}

	if( failures == 0 )
	{
		common->Printf( "bcModelSelfTest: PASS\n" );
	}
	else
	{
		common->Printf( "bcModelSelfTest: FAIL (%d failures)\n", failures );
	}
}

#endif // !defined( DMAP )
