/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015-2024 Robert Beckebans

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
#include "ProcCooker.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

// WP-SL5: brush sharelocks runtime stamping CVar & command
idCVar r_shareStamp( "r_shareStamp", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_INIT,
					 "WP-SL5: stamp shared copies into area models at load (0 = skip for testing)" );

CONSOLE_COMMAND( r_shareInfo, "WP-SL5: print per-area stamped sharelock copies, surfaces, vertices, and bytes", NULL )
{
	( void )args;
	const idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL )
	{
		common->Printf( "r_shareInfo: no active primaryWorld\n" );
		return;
	}
	common->Printf( "r_shareInfo: map='%s' stamped=%i r_shareStamp=%i chunks=%i places=%i areaBounds=%i\n",
					world->mapName.c_str(), world->shareStamped ? 1 : 0, r_shareStamp.GetBool() ? 1 : 0,
					world->shareChunks.Num(), world->sharePlaces.Num(), world->shareAreaBounds.Num() );
	for( int i = 0; i < world->shareAreaStats.Num(); ++i )
	{
		const idRenderWorldLocal::shareAreaStats_t& st = world->shareAreaStats[ i ];
		common->Printf( "  area %3i: copies=%5i surfaces=%4i verts=%7i indexes=%8i bytes=%zu (%.2f KB)\n",
						st.areaNum, st.copies, st.surfaces, st.verts, st.indexes,
						st.bytes, ( double )st.bytes / 1024.0 );
	}
	common->Printf( "  total: copies=%i surfaces=%i verts=%i bytes=%zu (%.2f MB)\n",
					world->shareStampedCopies, world->shareStampedSurfaces, world->shareStampedVerts,
					world->shareStampedBytes, ( double )world->shareStampedBytes / ( 1024.0 * 1024.0 ) );
}

// ---- WP-E3 ( Wave 2C ): emissive panel table, .proc / .bproc v6 serialization, and .map dials ----

void idRenderWorldLocal::ParseEmissivePanels( idLexer* src, idFile* fileOut )
{
	emissivePanels.Clear();
	src->ExpectTokenString( "{" );

	const int numPanels = src->ParseInt();
	if( numPanels < 0 )
	{
		src->Error( "ParseEmissivePanels: bad numPanels" );
	}
	emissivePanels.SetNum( numPanels );

	idToken tok;
	for( int i = 0; i < numPanels; i++ )
	{
		emissivePanel_t& p = emissivePanels[i];
		src->ExpectTokenString( "{" );
		src->ReadToken( &tok );
		p.name = tok.c_str();
		src->ReadToken( &tok );
		p.geometryCRC = ( unsigned int )strtoul( tok.c_str(), NULL, 10 );
		p.color.Set( 1.0f, 1.0f, 1.0f );
		p.scale = 1.0f;
		p.bake = 1.0f;
		p.matched = false;

		const int numSurfs = src->ParseInt();
		if( numSurfs < 0 )
		{
			src->Error( "ParseEmissivePanels: bad numSurfs" );
		}
		p.surfaces.SetNum( numSurfs );
		for( int s = 0; s < numSurfs; s++ )
		{
			src->ExpectTokenString( "(" );
			p.surfaces[s].x = src->ParseInt();
			p.surfaces[s].y = src->ParseInt();
			src->ExpectTokenString( ")" );
		}
		src->ExpectTokenString( "}" );
	}
	src->ExpectTokenString( "}" );

	if( fileOut != NULL )
	{
		fileOut->WriteString( "emissivePanels" );
		const int sizePos = fileOut->Tell();
		uint32 chunkBytes = 0;
		fileOut->WriteBig( chunkBytes );

		fileOut->WriteBig( numPanels );
		for( int i = 0; i < numPanels; i++ )
		{
			const emissivePanel_t& p = emissivePanels[i];
			fileOut->WriteString( p.name );
			fileOut->WriteBig( p.geometryCRC );
			const int numSurfs = p.surfaces.Num();
			fileOut->WriteBig( numSurfs );
			for( int s = 0; s < numSurfs; s++ )
			{
				fileOut->WriteBig( p.surfaces[s].x );
				fileOut->WriteBig( p.surfaces[s].y );
			}
		}

		const int endPos = fileOut->Tell();
		chunkBytes = ( uint32 )( endPos - ( sizePos + ( int )sizeof( uint32 ) ) );
		fileOut->Seek( sizePos, FS_SEEK_SET );
		fileOut->WriteBig( chunkBytes );
		fileOut->Seek( endPos, FS_SEEK_SET );
	}
}

static bool R_ReadBoundedBinaryString( idFile* file, int64 chunkEnd, idStr& out )
{
	const int pos = file->Tell();
	if( pos < 0 || ( int64 )pos + ( int64 )sizeof( int ) > chunkEnd )
	{
		return false;
	}
	int len = 0;
	if( file->ReadInt( len ) != ( int )sizeof( len ) || len < 0
			|| ( int64 )pos + ( int64 )sizeof( len ) + ( int64 )len > chunkEnd )
	{
		return false;
	}
	out.Clear();
	if( len > 0 )
	{
		out.Fill( ' ', len );
		if( file->Read( &out[0], len ) != len )
		{
			out.Clear();
			return false;
		}
	}
	return true;
}

bool idRenderWorldLocal::ReadBinaryEmissivePanels( idFile* file )
{
	emissivePanels.Clear();
	uint32 chunkBytes = 0;
	if( file->ReadBig( chunkBytes ) != sizeof( chunkBytes ) || chunkBytes > 0x7fffffffu )
	{
		common->Warning( "ReadBinaryEmissivePanels: bad chunk size %u", chunkBytes );
		return false;
	}
	const int startPos = file->Tell();
	const int fileLen = file->Length();
	const int64 chunkEnd = ( int64 )startPos + ( int64 )chunkBytes;
	if( startPos < 0 || fileLen < 0 || chunkEnd > ( int64 )fileLen )
	{
		common->Warning( "ReadBinaryEmissivePanels: chunk exceeds file bounds" );
		return false;
	}

	int numPanels = 0;
	if( file->ReadBig( numPanels ) != sizeof( numPanels ) || numPanels < 0 || numPanels > ( 1 << 20 ) )
	{
		common->Warning( "ReadBinaryEmissivePanels: bad numPanels %i", numPanels );
		return false;
	}
	emissivePanels.SetNum( numPanels );

	for( int i = 0; i < numPanels; i++ )
	{
		emissivePanel_t& p = emissivePanels[i];
		int numSurfs = 0;
		if( !R_ReadBoundedBinaryString( file, chunkEnd, p.name )
				|| file->ReadBig( p.geometryCRC ) != sizeof( p.geometryCRC )
				|| file->ReadBig( numSurfs ) != sizeof( numSurfs )
				|| numSurfs < 0 || ( int64 )numSurfs > ( int64 )( chunkBytes / 8 ) )
		{
			common->Warning( "ReadBinaryEmissivePanels: corrupt panel header %i", i );
			emissivePanels.Clear();
			return false;
		}
		p.color.Set( 1.0f, 1.0f, 1.0f );
		p.scale = 1.0f;
		p.bake = 1.0f;
		p.matched = false;
		p.surfaces.SetNum( numSurfs );
		for( int s = 0; s < numSurfs; s++ )
		{
			if( file->ReadBig( p.surfaces[s].x ) != sizeof( p.surfaces[s].x )
					|| file->ReadBig( p.surfaces[s].y ) != sizeof( p.surfaces[s].y ) )
			{
				common->Warning( "ReadBinaryEmissivePanels: truncated surface %i in panel %i", s, i );
				emissivePanels.Clear();
				return false;
			}
		}
	}

	if( file->Tell() != startPos + ( int )chunkBytes )
	{
		if( file->Seek( startPos + ( int )chunkBytes, FS_SEEK_SET ) != 0 )
		{
			emissivePanels.Clear();
			return false;
		}
	}
	return true;
}

void idRenderWorldLocal::RebuildEmissivePanelLookup()
{
	areaSurfaceToPanel.Clear();
	if( emissivePanels.Num() == 0 || numPortalAreas <= 0 )
	{
		return;
	}
	idList<int, TAG_RENDER> areaSurfaceCounts;
	areaSurfaceCounts.SetNum( numPortalAreas );
	for( int i = 0; i < numPortalAreas; i++ )
	{
		areaSurfaceCounts[i] = 0;
	}
	for( int i = 0; i < localModels.Num(); i++ )
	{
		const int areaNum = R_AreaNumForModelName( localModels[i]->Name() );
		if( areaNum >= 0 && areaNum < numPortalAreas )
		{
			areaSurfaceCounts[areaNum] = localModels[i]->NumSurfaces();
		}
	}
	areaSurfaceToPanel.SetNum( numPortalAreas );
	for( int pIdx = 0; pIdx < emissivePanels.Num(); pIdx++ )
	{
		const emissivePanel_t& p = emissivePanels[pIdx];
		for( int s = 0; s < p.surfaces.Num(); s++ )
		{
			const int areaNum = p.surfaces[s].x;
			const int surfNum = p.surfaces[s].y;
			if( areaNum < 0 || areaNum >= numPortalAreas || surfNum < 0 || surfNum >= areaSurfaceCounts[areaNum] )
			{
				continue;
			}
			idList<int, TAG_RENDER>& areaMap = areaSurfaceToPanel[areaNum];
			if( surfNum >= areaMap.Num() )
			{
				const int oldNum = areaMap.Num();
				areaMap.SetNum( surfNum + 1 );
				for( int k = oldNum; k < areaMap.Num(); k++ )
				{
					areaMap[k] = -1;
				}
			}
			areaMap[surfNum] = pIdx;
		}
	}
}

void idRenderWorldLocal::ResetEmissivePanelDials()
{
	emissivePanelDialSerial++;
	for( int i = 0; i < emissivePanels.Num(); i++ )
	{
		emissivePanels[i].color.Set( 1.0f, 1.0f, 1.0f );
		emissivePanels[i].scale = 1.0f;
		emissivePanels[i].bake = 1.0f;
		emissivePanels[i].matched = false;
	}
}

void idRenderWorldLocal::SetEmissivePanelDials( const char* name, unsigned int geometryCRC, const idVec3& color, float scale, float bake )
{
	const bool hasName = ( name != NULL && name[0] != '\0' );
	const char* label = hasName ? name : "<unnamed>";
	int matchIdx = -1;
	if( hasName )
	{
		for( int i = 0; i < emissivePanels.Num(); i++ )
		{
			const emissivePanel_t& p = emissivePanels[i];
			if( !p.matched && p.geometryCRC == geometryCRC && p.name.Icmp( name ) == 0 )
			{
				matchIdx = i;
				break;
			}
		}
	}
	if( matchIdx < 0 )
	{
		for( int i = 0; i < emissivePanels.Num(); i++ )
		{
			const emissivePanel_t& p = emissivePanels[i];
			if( !p.matched && p.geometryCRC == geometryCRC )
			{
				matchIdx = i;
				break;
			}
		}
	}
	if( matchIdx >= 0 )
	{
		emissivePanel_t& p = emissivePanels[matchIdx];
		if( hasName )
		{
			p.name = name;
		}
		p.color = color;
		p.scale = Max( 0.0f, scale );
		p.bake = Max( 0.0f, bake );
		p.matched = true;
		emissivePanelDialSerial++;
		return;
	}
	common->Warning( "func_emissive '%s' (CRC %u): geometry not found in compiled .proc; re-run dmap to update", label, geometryCRC );
}

void idRenderWorldLocal::FinishEmissivePanelDials()
{
	emissivePanelDialSerial++;
	for( int i = 0; i < emissivePanels.Num(); i++ )
	{
		if( !emissivePanels[i].matched )
		{
			const char* label = ( emissivePanels[i].name.Length() > 0 ) ? emissivePanels[i].name.c_str() : "<unnamed>";
			common->Warning( "idRenderWorld: compiled emissive panel '%s' (CRC %u) missing from .map; re-run dmap", label, emissivePanels[i].geometryCRC );
		}
	}
	// WP-EMISSIVE-LIGHTS (SFX-D13, F1 P0-5): build Tier-1 proxy lights pre-first-view (before BeginInteractionTable)
	// so every proxy gets uniqueId < s.mapStartId (SHADOWCACHE_LONG_AGO) and fits interactionTableHeight cleanly.
	BuildEmissiveProxyLights();
}

int idRenderWorldLocal::AreaNumForWorldModel( const idRenderModel* worldModel ) const
{
	return ( worldModel != NULL ) ? R_AreaNumForModelName( worldModel->Name() ) : -1;
}

const emissivePanel_t* idRenderWorldLocal::FindEmissivePanelForAreaSurface( int areaNum, int surfaceNum ) const
{
	if( areaNum < 0 || areaNum >= areaSurfaceToPanel.Num() )
	{
		return NULL;
	}
	const idList<int, TAG_RENDER>& areaMap = areaSurfaceToPanel[areaNum];
	if( surfaceNum < 0 || surfaceNum >= areaMap.Num() )
	{
		return NULL;
	}
	const int idx = areaMap[surfaceNum];
	return ( idx >= 0 && idx < emissivePanels.Num() ) ? &emissivePanels[idx] : NULL;
}

// ---- WP-DL1 ( Wave 3D ): brush-blended func_decal .proc / .bproc v6 loader & chunk-shifted runtime lookup ----
static void R_ParseProcVec4( idLexer* src, idVec4& out )
{
	src->ExpectTokenString( "(" );
	out.x = src->ParseFloat();
	out.y = src->ParseFloat();
	out.z = src->ParseFloat();
	out.w = src->ParseFloat();
	src->ExpectTokenString( ")" );
}

static void R_WriteBinaryVec4( idFile* fileOut, const idVec4& v )
{
	fileOut->WriteBig( v.x );
	fileOut->WriteBig( v.y );
	fileOut->WriteBig( v.z );
	fileOut->WriteBig( v.w );
}

static bool R_ReadBinaryVec4( idFile* file, idVec4& v )
{
	return file->ReadBig( v.x ) == sizeof( v.x )
		   && file->ReadBig( v.y ) == sizeof( v.y )
		   && file->ReadBig( v.z ) == sizeof( v.z )
		   && file->ReadBig( v.w ) == sizeof( v.w );
}

void idRenderWorldLocal::ParseDecalProjs( idLexer* src, idFile* fileOut )
{
	decalProjs.Clear();

	src->ExpectTokenString( "{" );
	const int numProjs = src->ParseInt();
	if( numProjs < 0 || numProjs > 65536 )
	{
		src->Error( "ParseDecalProjs: bad numProjs" );
	}
	decalProjs.SetNum( numProjs );

	idToken tok;
	for( int i = 0; i < numProjs; i++ )
	{
		decalProj_t& dp = decalProjs[i];
		src->ExpectTokenString( "{" );
		src->ReadToken( &tok );
		dp.name = tok.c_str();
		src->ReadToken( &tok );
		dp.materialName = tok.c_str();
		R_ParseProcVec4( src, dp.sPlane );
		R_ParseProcVec4( src, dp.tPlane );
		R_ParseProcVec4( src, dp.farFadePlane );
		idVec4 normInv;
		R_ParseProcVec4( src, normInv );
		dp.projNormal = normInv.ToVec3();
		dp.invFadeDepth = normInv.w;
		dp.heightSharpness = idMath::ClampFloat( 0.01f, 0.45f, src->ParseFloat() );
		dp.opacity = idMath::ClampFloat( 0.0f, 1.0f, src->ParseFloat() );
		dp.decalMode = src->ParseInt();

		const int numSurfs = src->ParseInt();
		if( numSurfs < 0 || numSurfs > ( 1 << 20 ) )
		{
			src->Error( "ParseDecalProjs: bad numSurfs" );
		}
		dp.surfaces.SetNum( numSurfs );
		for( int s = 0; s < numSurfs; s++ )
		{
			src->ExpectTokenString( "(" );
			dp.surfaces[s].x = src->ParseInt();
			dp.surfaces[s].y = src->ParseInt();
			src->ExpectTokenString( ")" );
		}

		const int numFallback = src->ParseInt();
		if( numFallback < 0 || numFallback > ( 1 << 20 ) )
		{
			src->Error( "ParseDecalProjs: bad numFallbackSurfs" );
		}
		dp.fallbackSurfaces.SetNum( numFallback );
		for( int s = 0; s < numFallback; s++ )
		{
			src->ExpectTokenString( "(" );
			dp.fallbackSurfaces[s].x = src->ParseInt();
			dp.fallbackSurfaces[s].y = src->ParseInt();
			src->ExpectTokenString( ")" );
		}
		src->ExpectTokenString( "}" );
	}
	src->ExpectTokenString( "}" );

	if( fileOut != NULL )
	{
		fileOut->WriteString( "decalProj" );
		const int sizePos = fileOut->Tell();
		uint32 chunkBytes = 0;
		fileOut->WriteBig( chunkBytes );

		fileOut->WriteBig( numProjs );
		for( int i = 0; i < numProjs; i++ )
		{
			const decalProj_t& dp = decalProjs[i];
			fileOut->WriteString( dp.name );
			fileOut->WriteString( dp.materialName );
			R_WriteBinaryVec4( fileOut, dp.sPlane );
			R_WriteBinaryVec4( fileOut, dp.tPlane );
			R_WriteBinaryVec4( fileOut, dp.farFadePlane );
			idVec4 normInv( dp.projNormal.x, dp.projNormal.y, dp.projNormal.z, dp.invFadeDepth );
			R_WriteBinaryVec4( fileOut, normInv );
			fileOut->WriteBig( dp.heightSharpness );
			fileOut->WriteBig( dp.opacity );
			fileOut->WriteBig( dp.decalMode );

			const int numSurfs = dp.surfaces.Num();
			fileOut->WriteBig( numSurfs );
			for( int s = 0; s < numSurfs; s++ )
			{
				fileOut->WriteBig( dp.surfaces[s].x );
				fileOut->WriteBig( dp.surfaces[s].y );
			}

			const int numFallback = dp.fallbackSurfaces.Num();
			fileOut->WriteBig( numFallback );
			for( int s = 0; s < numFallback; s++ )
			{
				fileOut->WriteBig( dp.fallbackSurfaces[s].x );
				fileOut->WriteBig( dp.fallbackSurfaces[s].y );
			}
		}

		const int endPos = fileOut->Tell();
		chunkBytes = ( uint32 )( endPos - ( sizePos + ( int )sizeof( uint32 ) ) );
		fileOut->Seek( sizePos, FS_SEEK_SET );
		fileOut->WriteBig( chunkBytes );
		fileOut->Seek( endPos, FS_SEEK_SET );
	}
}

bool idRenderWorldLocal::ReadBinaryDecalProjs( idFile* file )
{
	decalProjs.Clear();
	uint32 chunkBytes = 0;
	if( file->ReadBig( chunkBytes ) != sizeof( chunkBytes ) || chunkBytes > 0x7fffffffu )
	{
		common->Warning( "ReadBinaryDecalProjs: bad chunk size %u", chunkBytes );
		return false;
	}
	const int startPos = file->Tell();
	const int fileLen = file->Length();
	const int64 chunkEnd = ( int64 )startPos + ( int64 )chunkBytes;
	if( startPos < 0 || fileLen < 0 || chunkEnd > ( int64 )fileLen )
	{
		common->Warning( "ReadBinaryDecalProjs: chunk exceeds file bounds" );
		return false;
	}

	int numProjs = 0;
	if( file->ReadBig( numProjs ) != sizeof( numProjs ) || numProjs < 0 || numProjs > ( 1 << 20 ) )
	{
		common->Warning( "ReadBinaryDecalProjs: bad numProjs %i", numProjs );
		return false;
	}
	decalProjs.SetNum( numProjs );

	for( int i = 0; i < numProjs; i++ )
	{
		decalProj_t& dp = decalProjs[i];
		idVec4 normInv;
		int numSurfs = 0;
		if( !R_ReadBoundedBinaryString( file, chunkEnd, dp.name )
				|| !R_ReadBoundedBinaryString( file, chunkEnd, dp.materialName )
				|| !R_ReadBinaryVec4( file, dp.sPlane )
				|| !R_ReadBinaryVec4( file, dp.tPlane )
				|| !R_ReadBinaryVec4( file, dp.farFadePlane )
				|| !R_ReadBinaryVec4( file, normInv )
				|| file->ReadBig( dp.heightSharpness ) != sizeof( dp.heightSharpness )
				|| file->ReadBig( dp.opacity ) != sizeof( dp.opacity )
				|| file->ReadBig( dp.decalMode ) != sizeof( dp.decalMode )
				|| file->ReadBig( numSurfs ) != sizeof( numSurfs )
				|| numSurfs < 0 || ( int64 )numSurfs > ( int64 )( chunkBytes / 8 ) )
		{
			common->Warning( "ReadBinaryDecalProjs: corrupt proj %i", i );
			decalProjs.Clear();
			return false;
		}
		if( !std::isfinite( dp.sPlane.x ) || !std::isfinite( dp.sPlane.y ) || !std::isfinite( dp.sPlane.z ) || !std::isfinite( dp.sPlane.w )
				|| !std::isfinite( dp.tPlane.x ) || !std::isfinite( dp.tPlane.y ) || !std::isfinite( dp.tPlane.z ) || !std::isfinite( dp.tPlane.w )
				|| !std::isfinite( dp.farFadePlane.x ) || !std::isfinite( dp.farFadePlane.y ) || !std::isfinite( dp.farFadePlane.z ) || !std::isfinite( dp.farFadePlane.w )
				|| !std::isfinite( normInv.x ) || !std::isfinite( normInv.y ) || !std::isfinite( normInv.z ) || !std::isfinite( normInv.w )
				|| !std::isfinite( dp.heightSharpness ) || !std::isfinite( dp.opacity ) )
		{
			common->Warning( "ReadBinaryDecalProjs: non-finite float in proj %i", i );
			decalProjs.Clear();
			return false;
		}
		dp.projNormal = normInv.ToVec3();
		dp.invFadeDepth = normInv.w;
		dp.heightSharpness = idMath::ClampFloat( 0.01f, 0.45f, dp.heightSharpness );
		dp.opacity = idMath::ClampFloat( 0.0f, 1.0f, dp.opacity );
		dp.surfaces.SetNum( numSurfs );
		for( int s = 0; s < numSurfs; s++ )
		{
			if( file->ReadBig( dp.surfaces[s].x ) != sizeof( dp.surfaces[s].x )
					|| file->ReadBig( dp.surfaces[s].y ) != sizeof( dp.surfaces[s].y ) )
			{
				common->Warning( "ReadBinaryDecalProjs: truncated host surface %i in proj %i", s, i );
				decalProjs.Clear();
				return false;
			}
		}

		int numFallback = 0;
		if( file->ReadBig( numFallback ) != sizeof( numFallback ) || numFallback < 0 || ( int64 )numFallback > ( int64 )( chunkBytes / 8 ) )
		{
			common->Warning( "ReadBinaryDecalProjs: bad fallback count in proj %i", i );
			decalProjs.Clear();
			return false;
		}
		dp.fallbackSurfaces.SetNum( numFallback );
		for( int s = 0; s < numFallback; s++ )
		{
			if( file->ReadBig( dp.fallbackSurfaces[s].x ) != sizeof( dp.fallbackSurfaces[s].x )
					|| file->ReadBig( dp.fallbackSurfaces[s].y ) != sizeof( dp.fallbackSurfaces[s].y ) )
			{
				common->Warning( "ReadBinaryDecalProjs: truncated fallback surface %i in proj %i", s, i );
				decalProjs.Clear();
				return false;
			}
		}
	}

	if( file->Tell() != startPos + ( int )chunkBytes )
	{
		if( file->Seek( startPos + ( int )chunkBytes, FS_SEEK_SET ) != 0 )
		{
			decalProjs.Clear();
			return false;
		}
	}
	return true;
}

void idRenderWorldLocal::RebuildDecalProjLookup()
{
	decalProjRuntimes.Clear();
	areaSurfaceToDecalProj.Clear();
	if( decalProjs.Num() == 0 || numPortalAreas <= 0 )
	{
		return;
	}

	idList<int, TAG_RENDER> areaSurfaceCounts;
	areaSurfaceCounts.SetNum( numPortalAreas );
	for( int i = 0; i < numPortalAreas; i++ )
	{
		areaSurfaceCounts[i] = 0;
	}
	for( int i = 0; i < localModels.Num(); i++ )
	{
		const int areaNum = R_AreaNumForModelName( localModels[i]->Name() );
		if( areaNum >= 0 && areaNum < numPortalAreas )
		{
			areaSurfaceCounts[areaNum] = localModels[i]->NumSurfaces();
		}
	}
	areaSurfaceToDecalProj.SetNum( numPortalAreas );

	auto ensureSlot = [&]( int areaNum, int surfNum ) -> int&
	{
		idList<int, TAG_RENDER>& areaMap = areaSurfaceToDecalProj[areaNum];
		if( surfNum >= areaMap.Num() )
		{
			const int oldNum = areaMap.Num();
			areaMap.SetNum( surfNum + 1 );
			for( int k = oldNum; k < areaMap.Num(); k++ )
			{
				areaMap[k] = 0;
			}
		}
		return areaMap[surfNum];
	};

	bool hitRuntimeLimit = false;
	for( int pIdx = 0; pIdx < decalProjs.Num(); pIdx++ )
	{
		const decalProj_t& dp = decalProjs[pIdx];
		const idMaterial* mat = declManager->FindMaterial( dp.materialName );
		idImage* bumpImg = NULL;
		idImage* specImg = NULL;
		idImage* diffImg = NULL;
		idImage* ambImg = NULL;
		bool hasRmaodB = false;

		if( mat != NULL )
		{
			for( int s = 0; s < mat->GetNumStages(); s++ )
			{
				const shaderStage_t* stage = mat->GetStage( s );
				if( stage->texture.image == NULL )
				{
					continue;
				}
				if( bumpImg == NULL && stage->lighting == SL_BUMP )
				{
					bumpImg = stage->texture.image;
				}
				else if( specImg == NULL && stage->lighting == SL_SPECULAR )
				{
					specImg = stage->texture.image;
				}
				else if( diffImg == NULL && stage->lighting == SL_DIFFUSE )
				{
					diffImg = stage->texture.image;
				}
				else if( ambImg == NULL && stage->lighting == SL_AMBIENT )
				{
					ambImg = stage->texture.image;
				}
			}
		}

		if( bumpImg == NULL )
		{
			bumpImg = globalImages->flatNormalMap;
		}
		const bool hasAuthoredSpec = ( specImg != NULL && specImg != globalImages->blackImage );
		if( hasAuthoredSpec )
		{
			const textureUsage_t u = specImg->GetUsage();
			if( u == TD_SPECULAR_PBR_RMAOD )
			{
				hasRmaodB = true;
			}
		}
		else
		{
			specImg = globalImages->defaultRmaoImage;
		}

		idImage* chosenDiff = ( diffImg != NULL ) ? diffImg : ambImg;
		if( chosenDiff == NULL )
		{
			chosenDiff = globalImages->whiteImage;
		}

		// One runtime entry per (projector, area) with planes shifted into the area model's chunk-local coordinates
		idList<idVec2i, TAG_RENDER> areaToRuntime;	// ( areaNum, 1-based runtimeId )
		for( int s = 0; s < dp.surfaces.Num(); s++ )
		{
			const int areaNum = dp.surfaces[s].x;
			const int surfNum = dp.surfaces[s].y;
			if( areaNum < 0 || areaNum >= numPortalAreas || surfNum < 0 || surfNum >= areaSurfaceCounts[areaNum] )
			{
				continue;
			}

			int runtimeId = 0;
			for( int k = 0; k < areaToRuntime.Num(); k++ )
			{
				if( areaToRuntime[k].x == areaNum )
				{
					runtimeId = areaToRuntime[k].y;
					break;
				}
			}
			if( runtimeId == 0 )
			{
				if( decalProjRuntimes.Num() >= 0xFFFF )
				{
					common->Warning( "RebuildDecalProjLookup: reached 65535 decalProj runtime limit" );
					hitRuntimeLimit = true;
					break;
				}
				const idVec3 chunkOrigin = ( areaNum < areaChunks.Num() ) ? areaChunks[areaNum].origin : vec3_zero;
				decalProjRuntime_t& rt = decalProjRuntimes.Alloc();
				rt.sPlane = dp.sPlane;
				rt.sPlane.w += rt.sPlane.ToVec3() * chunkOrigin;
				rt.tPlane = dp.tPlane;
				rt.tPlane.w += rt.tPlane.ToVec3() * chunkOrigin;
				rt.farFadePlane = dp.farFadePlane;
				rt.farFadePlane.w += rt.farFadePlane.ToVec3() * chunkOrigin;
				rt.projNormal = dp.projNormal;
				rt.invFadeDepth = dp.invFadeDepth;
				rt.heightSharpness = dp.heightSharpness;
				rt.opacity = dp.opacity;
				rt.decalMode = dp.decalMode;
				rt.material = mat;
				rt.bumpImage = bumpImg;
				rt.specularImage = specImg;
				rt.diffuseImage = chosenDiff;
				rt.diffuseColor.Set( 1.0f, 1.0f, 1.0f );
				if( hasAuthoredSpec )
				{
					rt.specularColor.Set( 1.0f, 1.0f, 1.0f );
				}
				else
				{
					rt.specularColor.Zero();
				}
				rt.hasRmaodB = hasRmaodB;

				runtimeId = decalProjRuntimes.Num();	// 1-based!
				areaToRuntime.Append( idVec2i( areaNum, runtimeId ) );
			}
			ensureSlot( areaNum, surfNum ) = runtimeId;
		}

		for( int s = 0; s < dp.fallbackSurfaces.Num(); s++ )
		{
			const int areaNum = dp.fallbackSurfaces[s].x;
			const int surfNum = dp.fallbackSurfaces[s].y;
			if( areaNum < 0 || areaNum >= numPortalAreas || surfNum < 0 || surfNum >= areaSurfaceCounts[areaNum] )
			{
				continue;
			}
			if( hitRuntimeLimit )
			{
				bool areaHasRuntime = false;
				for( int k = 0; k < areaToRuntime.Num(); k++ )
				{
					if( areaToRuntime[k].x == areaNum )
					{
						areaHasRuntime = true;
						break;
					}
				}
				if( !areaHasRuntime )
				{
					continue;
				}
			}
			int& slot = ensureSlot( areaNum, surfNum );
			if( slot == 0 )
			{
				slot = -1;
			}
		}
		if( hitRuntimeLimit )
		{
			break;
		}
	}
}

uint16 idRenderWorldLocal::FindDecalProjForAreaSurface( int areaNum, int surfaceNum, bool& isFallback ) const
{
	isFallback = false;
	if( areaNum < 0 || areaNum >= areaSurfaceToDecalProj.Num() )
	{
		return 0;
	}
	const idList<int, TAG_RENDER>& areaMap = areaSurfaceToDecalProj[areaNum];
	if( surfaceNum < 0 || surfaceNum >= areaMap.Num() )
	{
		return 0;
	}
	const int val = areaMap[surfaceNum];
	if( val < 0 )
	{
		isFallback = true;
		return 0;
	}
	return ( uint16 )val;
}

const decalProjRuntime_t* idRenderWorldLocal::GetDecalProjRuntime( uint16 decalProjId ) const
{
	if( decalProjId == 0 || ( int )decalProjId > decalProjRuntimes.Num() )
	{
		return NULL;
	}
	return &decalProjRuntimes[ ( int )decalProjId - 1 ];
}
// ---- END WP-DL1 ----

// ---- WP-SL5: ASCII .proc sharePlaces parser & Candidate (B) (material, 512-cell) area stamping ----

static double R_ParseExactProcDouble( idLexer* src )
{
	double val = 0.0;
	src->ParseFloat( NULL, &val );
	return val;
}

void idRenderWorldLocal::ParseSharePlaces( idLexer* src )
{
	shareChunks.Clear();
	sharePlaces.Clear();
	shareAreaBounds.Clear();
	shareAreaStats.Clear();
	shareStamped = false;
	shareStampedCopies = 0;
	shareStampedSurfaces = 0;
	shareStampedVerts = 0;
	shareStampedBytes = 0;

	src->ExpectTokenString( "{" );

	const int numChunks     = src->ParseInt();
	const int numPlaces     = src->ParseInt();
	const int numAreaBounds = src->ParseInt();
	if( numChunks < 0 || numChunks > ( 1 << 16 ) ||
		numPlaces < 0 || numPlaces > ( 1 << 22 ) ||
		numAreaBounds < 0 || numAreaBounds > PROC_MAX_AREA_CHUNKS )
	{
		src->Error( "ParseSharePlaces: invalid counts (chunks=%i places=%i areaBounds=%i)",
					numChunks, numPlaces, numAreaBounds );
		return;
	}

	idToken tok;
	shareChunks.SetNum( numChunks );
	for( int i = 0; i < numChunks; ++i )
	{
		src->ExpectTokenType( TT_STRING, 0, &tok );
		shareChunks[ i ].modelName = tok.c_str();
	}

	static constexpr double kMaxShareOriginCoord = ( double )MAX_WORLD_COORD * 4.0;
	sharePlaces.SetGranularity( 1024 );
	for( int i = 0; i < numPlaces; ++i )
	{
		sharePlace_t sp;
		src->ExpectTokenString( "(" );
		sp.chunkIndex = src->ParseInt();
		sp.flags      = ( uint32_t )src->ParseInt();
		sp.areaNum    = src->ParseInt();
		for( int k = 0; k < 3; ++k )
		{
			sp.origin[ k ] = R_ParseExactProcDouble( src );
		}
		for( int k = 0; k < 9; ++k )
		{
			sp.rotation[ k ] = R_ParseExactProcDouble( src );
		}
		src->ExpectTokenString( ")" );
		if( sp.chunkIndex < 0 || sp.chunkIndex >= numChunks )
		{
			src->Error( "ParseSharePlaces: place[%i] chunkIndex %i OOB (%i)", i, ( int )sp.chunkIndex, numChunks );
			return;
		}
		if( ( sp.flags & ~BPRC_KNOWN_SHARE_PLACE_FLAGS ) != 0u )
		{
			src->Error( "ParseSharePlaces: place[%i] unknown flags 0x%x", i, ( unsigned int )sp.flags );
			return;
		}
		if( sp.areaNum < -1 || ( numPortalAreas > 0 && sp.areaNum >= numPortalAreas ) )
		{
			src->Error( "ParseSharePlaces: place[%i] areaNum %i OOB (%i)", i, ( int )sp.areaNum, numPortalAreas );
			return;
		}
		for( int k = 0; k < 3; ++k )
		{
			if( !std::isfinite( sp.origin[ k ] ) || std::fabs( sp.origin[ k ] ) > kMaxShareOriginCoord )
			{
				src->Error( "ParseSharePlaces: place[%i] invalid origin[%i]", i, k );
				return;
			}
		}
		if( !MapShare_CheckRigid( sp.rotation ) )
		{
			src->Error( "ParseSharePlaces: place[%i] non-rigid rotation", i );
			return;
		}
		sharePlaces.Append( sp );
	}

	shareAreaBounds.SetNum( numAreaBounds );
	for( int i = 0; i < numAreaBounds; ++i )
	{
		shareAreaBounds_t& ab = shareAreaBounds[ i ];
		src->ExpectTokenString( "areaBounds" );
		src->ExpectTokenString( "(" );
		ab.areaNum = src->ParseInt();
		ab.bounds[ 0 ][ 0 ] = src->ParseFloat();
		ab.bounds[ 0 ][ 1 ] = src->ParseFloat();
		ab.bounds[ 0 ][ 2 ] = src->ParseFloat();
		ab.bounds[ 1 ][ 0 ] = src->ParseFloat();
		ab.bounds[ 1 ][ 1 ] = src->ParseFloat();
		ab.bounds[ 1 ][ 2 ] = src->ParseFloat();
		src->ExpectTokenString( ")" );
		if( ab.areaNum < 0 || ( numPortalAreas > 0 && ab.areaNum >= numPortalAreas ) )
		{
			src->Error( "ParseSharePlaces: areaBounds[%i] areaNum %i OOB (%i)", i, ( int )ab.areaNum, numPortalAreas );
			return;
		}
		for( int k = 0; k < 3; ++k )
		{
			if( !std::isfinite( ab.bounds[ 0 ][ k ] ) || !std::isfinite( ab.bounds[ 1 ][ k ] ) ||
				ab.bounds[ 0 ][ k ] > ab.bounds[ 1 ][ k ] )
			{
				src->Error( "ParseSharePlaces: areaBounds[%i] invalid bounds", i );
				return;
			}
		}
	}

	src->ExpectTokenString( "}" );
}

void idRenderWorldLocal::StampSharePlaces( bool registerNewAreaModels )
{
	// Gate SL5-D: never double-stamp on retained-map reload / restartMap
	if( shareStamped )
	{
		return;
	}

	shareAreaStats.Clear();
	shareStampedCopies   = 0;
	shareStampedSurfaces = 0;
	shareStampedVerts    = 0;
	shareStampedBytes    = 0;

	if( sharePlaces.Num() == 0 && shareAreaBounds.Num() == 0 )
	{
		shareStamped = true;
		return;
	}
	if( numPortalAreas <= 0 )
	{
		shareStamped = true;
		return;
	}

	// Build area -> idRenderModelStatic* map (last "_area<N>" in localModels wins, matching SetAreaChunk)
	std::vector<idRenderModelStatic*> areaModels( ( size_t )numPortalAreas, NULL );
	for( int i = 0; i < localModels.Num(); ++i )
	{
		idRenderModel* m = localModels[ i ];
		if( m == NULL )
		{
			continue;
		}
		const int a = R_AreaNumForModelName( m->Name() );
		if( a >= 0 && a < numPortalAreas )
		{
			areaModels[ ( size_t )a ] = m->AsStaticModel();
		}
	}

	auto ensureAreaModel = [&]( int areaNum ) -> idRenderModelStatic*
	{
		if( areaModels[ ( size_t )areaNum ] != NULL )
		{
			return areaModels[ ( size_t )areaNum ];
		}
		idRenderModelStatic* created = new( TAG_MODEL ) idRenderModelStatic();
		created->InitEmpty( va( "_area%i", areaNum ) );
		created->SetUbcProcModelData( bounds_zero, mapTimeStamp, true, false, false, false, false, false, false );
		if( registerNewAreaModels && renderModelManager != NULL )
		{
			renderModelManager->AddModel( created );
		}
		localModels.Append( created );
		areaModels[ ( size_t )areaNum ] = created;
		return created;
	};

	auto snapChunkOrigin = []( const idBounds& b ) -> idVec3
	{
		idVec3 origin = vec3_origin;
		if( !b.IsCleared() )
		{
			for( int k = 0; k < 3; ++k )
			{
				const double center = ( ( double )b[ 0 ][ k ] + ( double )b[ 1 ][ k ] ) * 0.5;
				origin[ k ] = ( float )( PROC_AREA_CHUNK_SNAP * std::floor( center / PROC_AREA_CHUNK_SNAP + 0.5 ) );
			}
		}
		return origin;
	};

	// Phase 1 — C-22 exact visible-hull area bounds (must run BEFORE AddWorldModelEntities derives globalBounds!)
	for( int i = 0; i < shareAreaBounds.Num(); ++i )
	{
		const shareAreaBounds_t& sab = shareAreaBounds[ i ];
		if( sab.areaNum < 0 || sab.areaNum >= numPortalAreas )
		{
			continue;
		}
		if( sab.bounds.IsCleared() ||
			!std::isfinite( sab.bounds[ 0 ][ 0 ] ) || !std::isfinite( sab.bounds[ 0 ][ 1 ] ) || !std::isfinite( sab.bounds[ 0 ][ 2 ] ) ||
			!std::isfinite( sab.bounds[ 1 ][ 0 ] ) || !std::isfinite( sab.bounds[ 1 ][ 1 ] ) || !std::isfinite( sab.bounds[ 1 ][ 2 ] ) )
		{
			continue;
		}

		idRenderModelStatic* areaModel = ensureAreaModel( sab.areaNum );
		const bool hadWorldSurfs = ( areaModel != NULL && areaModel->NumSurfaces() > 0 );
		const bool chunkValid    = ( sab.areaNum < areaChunks.Num() && areaChunks[ sab.areaNum ].valid );

		if( !chunkValid || !hadWorldSurfs )
		{
			// Copy-only area (no world surfaces of its own): establish snapped chunkOrigin and exact C-22 absBounds
			// without polluting bounds with the placeholder (0,0,0) box from an empty area model.
			const idVec3 chunkOrigin = snapChunkOrigin( sab.bounds );
			SetAreaChunk( sab.areaNum, chunkOrigin, sab.bounds );
		}
		else
		{
			// Existing area with world surfaces: preserve chunkOrigin (existing vertices are relative to it)
			// and expand absBounds to include exact C-22 visible-hull union.
			idBounds expanded = areaChunks[ sab.areaNum ].absBounds;
			expanded.AddBounds( sab.bounds );
			SetAreaChunk( sab.areaNum, areaChunks[ sab.areaNum ].origin, expanded );
		}
	}

	// WP-SL5 (BLOCKER-4): guarantee every portal area has an _area<N> model and valid areaChunks[a]
	// before any early return (e.g. r_shareStamp 0, caulk-only placements, or missing chunk models),
	// so AddWorldModelEntities() never aborts on a copy-only area omitted from MODL.
	for( int a = 0; a < numPortalAreas; ++a )
	{
		if( areaModels[ ( size_t )a ] == NULL )
		{
			ensureAreaModel( a );
		}
		if( a >= areaChunks.Num() || !areaChunks[ a ].valid )
		{
			SetAreaChunk( a, vec3_origin, bounds_zero );
		}
	}

	if( !r_shareStamp.GetBool() || sharePlaces.Num() == 0 )
	{
		shareStamped = true;
		return;
	}

	// Group eligible single-area share records first, then resolve ONLY chunks referenced by stampable records
	// from localModels front-to-back (SL3 §2.7.4 / Fable m1 & m8: never look up or warn on NOTHING_TO_DRAW chunks
	// and never call FindModel() which registers default placeholder models).
	static constexpr uint32_t kSkipPlaceFlags =
		PROC_SHARE_PLACE_EMITTED_IN_WORLD | PROC_SHARE_PLACE_NO_AREA | PROC_SHARE_PLACE_NOTHING_TO_DRAW;

	std::vector<uint8_t> chunkNeeded( ( size_t )shareChunks.Num(), 0u );
	for( int r = 0; r < sharePlaces.Num(); ++r )
	{
		const sharePlace_t& rec = sharePlaces[ r ];
		if( ( rec.flags & kSkipPlaceFlags ) != 0u )
		{
			continue;
		}
		if( rec.areaNum < 0 || rec.areaNum >= numPortalAreas )
		{
			continue;
		}
		if( rec.chunkIndex < 0 || rec.chunkIndex >= shareChunks.Num() )
		{
			continue;
		}
		chunkNeeded[ ( size_t )rec.chunkIndex ] = 1u;
	}

	std::vector<const idRenderModel*> chunkModels( ( size_t )shareChunks.Num(), NULL );
	for( int c = 0; c < shareChunks.Num(); ++c )
	{
		if( chunkNeeded[ ( size_t )c ] == 0u )
		{
			continue;
		}
		const char* cname = shareChunks[ c ].modelName.c_str();
		if( cname == NULL || cname[ 0 ] == '\0' )
		{
			continue;
		}
		const idRenderModel* found = NULL;
		for( int i = 0; i < localModels.Num(); ++i )
		{
			if( localModels[ i ] != NULL && idStr::Icmp( localModels[ i ]->Name(), cname ) == 0 )
			{
				found = localModels[ i ];
				break;
			}
		}
		if( found == NULL )
		{
			common->Warning( "StampSharePlaces: missing chunk model '%s'; skipping its placements", cname );
		}
		chunkModels[ ( size_t )c ] = found;
	}

	std::vector<std::vector<int>> areaRecords( ( size_t )numPortalAreas );
	for( int r = 0; r < sharePlaces.Num(); ++r )
	{
		const sharePlace_t& rec = sharePlaces[ r ];
		if( ( rec.flags & kSkipPlaceFlags ) != 0u )
		{
			continue;
		}
		if( rec.areaNum < 0 || rec.areaNum >= numPortalAreas )
		{
			continue;
		}
		if( rec.chunkIndex < 0 || rec.chunkIndex >= shareChunks.Num() )
		{
			continue;
		}
		if( chunkModels[ ( size_t )rec.chunkIndex ] == NULL )
		{
			continue;
		}
		areaRecords[ ( size_t )rec.areaNum ].push_back( r );
	}

	struct stampBucketKey_t
	{
		const idMaterial* material;
		int32_t           cellX;
		int32_t           cellY;
		int32_t           cellZ;

		bool operator==( const stampBucketKey_t& o ) const noexcept
		{
			return material == o.material && cellX == o.cellX && cellY == o.cellY && cellZ == o.cellZ;
		}
	};

	struct stampBucketKeyHash_t
	{
		size_t operator()( const stampBucketKey_t& k ) const noexcept
		{
			uint64_t h = 14695981039346656037ULL;
			const uintptr_t mp = reinterpret_cast<uintptr_t>( k.material );
			h = ( h ^ ( uint64_t )mp ) * 1099511628211ULL;
			h = ( h ^ ( uint64_t )( uint32_t )k.cellX ) * 1099511628211ULL;
			h = ( h ^ ( uint64_t )( uint32_t )k.cellY ) * 1099511628211ULL;
			h = ( h ^ ( uint64_t )( uint32_t )k.cellZ ) * 1099511628211ULL;
			return ( size_t )h;
		}
	};

	struct stampBucketChunk_t
	{
		uint32_t                chunkId = 0u;
		std::vector<idDrawVert> verts;
		std::vector<triIndex_t> indexes;
	};

	struct stampBucket_t
	{
		stampBucketKey_t                key;
		std::vector<stampBucketChunk_t> chunks;
	};

	struct vertRemapSlot_t
	{
		uint64_t   token = 0ULL;
		triIndex_t mappedIdx = 0u;
	};

	struct discreteStampSurf_t
	{
		const idMaterial*       material = NULL;
		std::vector<idDrawVert> verts;
		std::vector<triIndex_t> indexes;
	};

	static constexpr size_t kMaxVertsPerStampedSurface = 65535u;
	std::vector<idDrawVert>      transformedVerts;
	std::vector<vertRemapSlot_t> vertRemap;
	// WP-SL5 (BLOCKER-1): surfStampSeq MUST persist across portal areas because vertRemap is reused across areas.
	uint32_t                     surfStampSeq = 0u;

	// Phase 2 — C-8 (material, 512-cell) bucketed stamping per area
	for( int a = 0; a < numPortalAreas; ++a )
	{
		const std::vector<int>& recs = areaRecords[ ( size_t )a ];
		if( recs.empty() )
		{
			continue;
		}

		idRenderModelStatic* areaModel = ensureAreaModel( a );
		if( areaModel == NULL )
		{
			continue;
		}

		// Ensure areaChunks[a] has a valid chunk origin even if shareAreaBounds omitted area a
		if( a >= areaChunks.Num() || !areaChunks[ a ].valid )
		{
			const sharePlace_t& firstRec = sharePlaces[ recs[ 0 ] ];
			idBounds fallbackBounds;
			fallbackBounds.Clear();
			fallbackBounds.AddPoint( idVec3( ( float )firstRec.origin[ 0 ], ( float )firstRec.origin[ 1 ], ( float )firstRec.origin[ 2 ] ) );
			SetAreaChunk( a, snapChunkOrigin( fallbackBounds ), fallbackBounds );
		}

		const idVec3 chunkOriginF = areaChunks[ a ].origin;
		const double areaChunkOrigin[ 3 ] =
		{
			( double )chunkOriginF.x,
			( double )chunkOriginF.y,
			( double )chunkOriginF.z
		};

		std::unordered_map<stampBucketKey_t, size_t, stampBucketKeyHash_t> bucketIndexMap;
		std::vector<stampBucket_t> buckets;
		std::vector<discreteStampSurf_t> discreteSurfs;
		uint32_t nextChunkId = 1u;

		for( size_t ri = 0; ri < recs.size(); ++ri )
		{
			const sharePlace_t& rec = sharePlaces[ recs[ ri ] ];
			const idRenderModel* chunkModel = chunkModels[ ( size_t )rec.chunkIndex ];
			const double* R = rec.rotation;
			const double relOrigin[ 3 ] =
			{
				rec.origin[ 0 ] - areaChunkOrigin[ 0 ],
				rec.origin[ 1 ] - areaChunkOrigin[ 1 ],
				rec.origin[ 2 ] - areaChunkOrigin[ 2 ]
			};

			const int numChunkSurfs = chunkModel->NumSurfaces();
			for( int s = 0; s < numChunkSurfs; ++s )
			{
				const modelSurface_t* srcSurf = chunkModel->Surface( s );
				if( srcSurf == NULL || srcSurf->shader == NULL || srcSurf->geometry == NULL )
				{
					continue;
				}
				const srfTriangles_t* srcTri = srcSurf->geometry;
				if( srcTri->numVerts <= 0 || srcTri->numIndexes < 3 || srcTri->verts == NULL || srcTri->indexes == NULL )
				{
					continue;
				}

				// Transform all vertices of this chunk surface ONCE in IEEE-754 double matching MapShare_TransformPoint/Vector
				transformedVerts.resize( ( size_t )srcTri->numVerts );
				for( int v = 0; v < srcTri->numVerts; ++v )
				{
					const idDrawVert& sv = srcTri->verts[ v ];
					idDrawVert& dv = transformedVerts[ ( size_t )v ];
					dv.Clear();

					const double px = ( double )sv.xyz.x;
					const double py = ( double )sv.xyz.y;
					const double pz = ( double )sv.xyz.z;
					const double qx = ( R[ 0 ] * px + R[ 3 ] * py ) + R[ 6 ] * pz + relOrigin[ 0 ];
					const double qy = ( R[ 1 ] * px + R[ 4 ] * py ) + R[ 7 ] * pz + relOrigin[ 1 ];
					const double qz = ( R[ 2 ] * px + R[ 5 ] * py ) + R[ 8 ] * pz + relOrigin[ 2 ];
					dv.xyz.Set( ( float )qx, ( float )qy, ( float )qz );

					dv.SetTexCoordNative( sv.GetTexCoordNativeS(), sv.GetTexCoordNativeT() );

					const idVec3 sn = sv.GetNormal();
					double rnx = ( R[ 0 ] * ( double )sn.x + R[ 3 ] * ( double )sn.y ) + R[ 6 ] * ( double )sn.z;
					double rny = ( R[ 1 ] * ( double )sn.x + R[ 4 ] * ( double )sn.y ) + R[ 7 ] * ( double )sn.z;
					double rnz = ( R[ 2 ] * ( double )sn.x + R[ 5 ] * ( double )sn.y ) + R[ 8 ] * ( double )sn.z;
					const double nLen = std::sqrt( rnx * rnx + rny * rny + rnz * rnz );
					if( nLen > 1e-12 )
					{
						rnx /= nLen; rny /= nLen; rnz /= nLen;
					}
					dv.SetNormal( ( float )rnx, ( float )rny, ( float )rnz );
					dv.normal[ 3 ] = sv.normal[ 3 ];

					const idVec3 st = sv.GetTangent();
					double rtx = ( R[ 0 ] * ( double )st.x + R[ 3 ] * ( double )st.y ) + R[ 6 ] * ( double )st.z;
					double rty = ( R[ 1 ] * ( double )st.x + R[ 4 ] * ( double )st.y ) + R[ 7 ] * ( double )st.z;
					double rtz = ( R[ 2 ] * ( double )st.x + R[ 5 ] * ( double )st.y ) + R[ 8 ] * ( double )st.z;
					const double tLen = std::sqrt( rtx * rtx + rty * rty + rtz * rtz );
					if( tLen > 1e-12 )
					{
						rtx /= tLen; rty /= tLen; rtz /= tLen;
					}
					dv.SetTangent( ( float )rtx, ( float )rty, ( float )rtz );
					dv.tangent[ 3 ] = sv.tangent[ 3 ]; // preserves exact bitangent sign bit

					std::memcpy( dv.color,  sv.color,  sizeof( dv.color ) );
					std::memcpy( dv.color2, sv.color2, sizeof( dv.color2 ) );
				}

				// WP-SL5 (BLOCKER-2): discrete & deform shaders (tube, flare, autosprite, eyeball, turb, move, expand)
				// must never be split across 512-cell boundaries or merged across copies. Emit 1:1 verbatim copy.
				if( srcSurf->shader->IsDiscrete() || srcSurf->shader->Deform() != DFRM_NONE )
				{
					discreteStampSurf_t ds;
					ds.material = srcSurf->shader;
					ds.verts.assign( transformedVerts.begin(), transformedVerts.end() );
					ds.indexes.assign( srcTri->indexes, srcTri->indexes + srcTri->numIndexes );
					discreteSurfs.push_back( std::move( ds ) );
					continue;
				}

				if( vertRemap.size() < ( size_t )srcTri->numVerts )
				{
					vertRemap.resize( ( size_t )srcTri->numVerts );
				}
				if( surfStampSeq == UINT32_MAX )
				{
					for( size_t vi = 0; vi < vertRemap.size(); ++vi )
					{
						vertRemap[ vi ].token = 0ULL;
					}
					surfStampSeq = 0u;
				}
				++surfStampSeq;

				// Bucket every triangle by (material, floor(triCenterWorld / 512.0))
				for( int t = 0; t + 2 < srcTri->numIndexes; t += 3 )
				{
					const triIndex_t i0 = srcTri->indexes[ t + 0 ];
					const triIndex_t i1 = srcTri->indexes[ t + 1 ];
					const triIndex_t i2 = srcTri->indexes[ t + 2 ];
					if( ( int )i0 >= srcTri->numVerts || ( int )i1 >= srcTri->numVerts || ( int )i2 >= srcTri->numVerts )
					{
						continue;
					}
					const idVec3& p0 = transformedVerts[ i0 ].xyz;
					const idVec3& p1 = transformedVerts[ i1 ].xyz;
					const idVec3& p2 = transformedVerts[ i2 ].xyz;

					const double cx = ( ( double )p0.x + ( double )p1.x + ( double )p2.x ) * ( 1.0 / 3.0 ) + areaChunkOrigin[ 0 ];
					const double cy = ( ( double )p0.y + ( double )p1.y + ( double )p2.y ) * ( 1.0 / 3.0 ) + areaChunkOrigin[ 1 ];
					const double cz = ( ( double )p0.z + ( double )p1.z + ( double )p2.z ) * ( 1.0 / 3.0 ) + areaChunkOrigin[ 2 ];

					stampBucketKey_t key;
					key.material = srcSurf->shader;
					key.cellX    = ( int32_t )std::floor( cx / 512.0 );
					key.cellY    = ( int32_t )std::floor( cy / 512.0 );
					key.cellZ    = ( int32_t )std::floor( cz / 512.0 );

					size_t bucketIdx = 0;
					auto it = bucketIndexMap.find( key );
					if( it == bucketIndexMap.end() )
					{
						bucketIdx = buckets.size();
						bucketIndexMap.emplace( key, bucketIdx );
						buckets.emplace_back();
						buckets.back().key = key;
						buckets.back().chunks.emplace_back();
						buckets.back().chunks.back().chunkId = nextChunkId++;
					}
					else
					{
						bucketIdx = it->second;
					}

					stampBucket_t& bucket = buckets[ bucketIdx ];
					if( bucket.chunks.back().verts.size() + 3u > kMaxVertsPerStampedSurface )
					{
						bucket.chunks.emplace_back();
						bucket.chunks.back().chunkId = nextChunkId++;
					}
					stampBucketChunk_t& dstChunk = bucket.chunks.back();
					const uint64_t remapToken = ( ( uint64_t )surfStampSeq << 32 ) | ( uint64_t )dstChunk.chunkId;

					const triIndex_t srcTris[ 3 ] = { i0, i1, i2 };
					for( int k = 0; k < 3; ++k )
					{
						const triIndex_t svIdx = srcTris[ k ];
						vertRemapSlot_t& slot = vertRemap[ svIdx ];
						triIndex_t dstIdx = 0u;
						if( slot.token == remapToken )
						{
							dstIdx = slot.mappedIdx;
						}
						else
						{
							dstIdx = ( triIndex_t )dstChunk.verts.size();
							dstChunk.verts.push_back( transformedVerts[ svIdx ] );
							slot.token     = remapToken;
							slot.mappedIdx = dstIdx;
						}
						dstChunk.indexes.push_back( dstIdx );
					}
				}
			}
		}

		if( buckets.empty() && discreteSurfs.empty() )
		{
			continue;
		}

		// Deterministic output order: (materialName, cellX, cellY, cellZ)
		std::vector<size_t> bucketOrder( buckets.size() );
		for( size_t i = 0; i < buckets.size(); ++i )
		{
			bucketOrder[ i ] = i;
		}
		std::sort( bucketOrder.begin(), bucketOrder.end(), [&]( size_t lhs, size_t rhs ) -> bool
		{
			const stampBucketKey_t& ka = buckets[ lhs ].key;
			const stampBucketKey_t& kb = buckets[ rhs ].key;
			const int cmp = idStr::Cmp( ka.material->GetName(), kb.material->GetName() );
			if( cmp != 0 )
			{
				return cmp < 0;
			}
			if( ka.cellX != kb.cellX ) { return ka.cellX < kb.cellX; }
			if( ka.cellY != kb.cellY ) { return ka.cellY < kb.cellY; }
			return ka.cellZ < kb.cellZ;
		} );

		const bool areaIsBprocRef = IsBprocReferencedModel( areaModel );
		const int preStampNumSurfs = areaModel->NumSurfaces();
		shareAreaStats_t areaStat;
		areaStat.areaNum = a;
		areaStat.copies  = ( int )recs.size();

		auto emitStampedSurf = [&]( const idMaterial* material,
									const std::vector<idDrawVert>& verts,
									const std::vector<triIndex_t>& indexes )
		{
			if( verts.empty() || indexes.empty() )
			{
				return;
			}

			srfTriangles_t* tri = R_AllocStaticTriSurf();
			R_AllocStaticTriSurfVerts( tri, ( int )verts.size() );
			R_AllocStaticTriSurfIndexes( tri, ( int )indexes.size() );
			tri->numVerts           = ( int )verts.size();
			tri->numIndexes         = ( int )indexes.size();
			tri->tangentsCalculated = true;
			tri->generateNormals    = false;
			std::memcpy( tri->verts, verts.data(), verts.size() * sizeof( idDrawVert ) );
			std::memcpy( tri->indexes, indexes.data(), indexes.size() * sizeof( triIndex_t ) );

			R_BoundTriSurf( tri );
			R_CreateMaskedOcclusionCullingTris( tri );

			if( areaIsBprocRef )
			{
				TrackBprocStampedTri( tri );
			}

			modelSurface_t surf;
			surf.id       = areaModel->NumSurfaces();
			surf.shader   = material;
			surf.geometry = tri;
			const_cast<idMaterial*>( surf.shader )->AddReference();

			// Strictly append AFTER dmap's surfaces to preserve emissivePanels / decalProjs index tables!
			areaModel->AddSurface( surf );

			const size_t surfBytes = ( size_t )R_TriSurfMemory( tri );
			areaStat.surfaces += 1;
			areaStat.verts    += tri->numVerts;
			areaStat.indexes  += tri->numIndexes;
			areaStat.bytes    += surfBytes;
		};

		for( size_t oi = 0; oi < bucketOrder.size(); ++oi )
		{
			const stampBucket_t& bucket = buckets[ bucketOrder[ oi ] ];
			for( size_t ci = 0; ci < bucket.chunks.size(); ++ci )
			{
				const stampBucketChunk_t& ch = bucket.chunks[ ci ];
				emitStampedSurf( bucket.key.material, ch.verts, ch.indexes );
			}
		}

		for( size_t di = 0; di < discreteSurfs.size(); ++di )
		{
			const discreteStampSurf_t& ds = discreteSurfs[ di ];
			emitStampedSurf( ds.material, ds.verts, ds.indexes );
		}

		// Refresh area model bounds & whole-model rejection flags across ALL surfaces without re-sorting
		// (only widen deformed bounds on newly stamped surfaces so pre-existing dmap surfaces aren't widened twice!)
		if( areaModel->NumSurfaces() > preStampNumSurfs )
		{
			idBounds stampedOnlyBounds;
			R_BoundModelSurfaces( areaModel->surfaces.Ptr() + preStampNumSurfs,
								  areaModel->NumSurfaces() - preStampNumSurfs,
								  stampedOnlyBounds );
		}
		idBounds newLocalBounds;
		if( areaModel->NumSurfaces() == 0 )
		{
			newLocalBounds.Zero();
		}
		else
		{
			newLocalBounds.Clear();
			for( int si = 0; si < areaModel->NumSurfaces(); ++si )
			{
				const modelSurface_t* ms = areaModel->Surface( si );
				if( ms != NULL && ms->geometry != NULL )
				{
					newLocalBounds.AddBounds( ms->geometry->bounds );
				}
			}
			if( newLocalBounds.IsCleared() )
			{
				newLocalBounds.Zero();
			}
		}
		bool hasDraw        = false;
		bool hasInteract    = false;
		bool hasShadow      = false;
		bool hasOccluder    = false;
		bool hasShadowProxy = false;
		for( int si = 0; si < areaModel->NumSurfaces(); ++si )
		{
			const modelSurface_t* ms = areaModel->Surface( si );
			if( ms == NULL || ms->shader == NULL )
			{
				continue;
			}
			if( ms->shader->IsDrawn() )            { hasDraw        = true; }
			if( ms->shader->ReceivesLighting() )   { hasInteract    = true; }
			if( ms->shader->SurfaceCastsShadow() ) { hasShadow      = true; }
			if( ms->shader->IsOccluder() )         { hasOccluder    = true; }
			if( ms->shader->IsShadowProxy() )      { hasShadowProxy = true; }
		}
		areaModel->SetUbcProcModelData( newLocalBounds, areaModel->Timestamp(), true,
										hasDraw, hasInteract, hasShadow, hasOccluder, hasShadowProxy,
										areaIsBprocRef );

		shareAreaStats.Append( areaStat );
		shareStampedCopies   += areaStat.copies;
		shareStampedSurfaces += areaStat.surfaces;
		shareStampedVerts    += areaStat.verts;
		shareStampedBytes    += areaStat.bytes;
	}

	shareStamped = true;
}
// ---- END WP-SL5 ----

void R_ListEmissivePanels_f( const idCmdArgs& args )
{
	const idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL )
	{
		common->Printf( "listEmissivePanels: no active primaryWorld\n" );
		return;
	}
	common->Printf( "emissive panels (%i):\n", world->emissivePanels.Num() );
	for( int i = 0; i < world->emissivePanels.Num(); i++ )
	{
		const emissivePanel_t& p = world->emissivePanels[i];
		const char* label = ( p.name.Length() > 0 ) ? p.name.c_str() : "<unnamed>";
		idStr surfStr;
		for( int s = 0; s < p.surfaces.Num(); s++ )
		{
			if( s > 0 )
			{
				surfStr += " ";
			}
			surfStr += va( "(_area%i:%i)", p.surfaces[s].x, p.surfaces[s].y );
		}
		common->Printf( "  [%i] %-24s crc=%u matched=%i color=(%.3f %.3f %.3f) scale=%.3f bake=%.3f surfs=[%s]\n",
						i, label, p.geometryCRC, p.matched ? 1 : 0, p.color.x, p.color.y, p.color.z, p.scale, p.bake, surfStr.c_str() );
	}
}
// ---- END WP-E3 ----
