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

#include "precompiled.h"
#pragma hdrstop

#if !defined( ID_RETAIL )

#include "AAS_local.h"
#include "../Game_local.h"
#include "AAS_vis.h"

/*
===============================================================================

	Phase 2C K5.6: the AAS visualizer's fills ( AAS_vis.h ).

	The debug lines reach about 1,500 u at b16's density ( 8,192 of them, nearest first ). For wider views
	aasVis_fills 1 ( the default, the user's ruling ) draws the floor polygons of every area the view would colour within aasVis_fillRadius, in the
	area's colour at aasVis_fillAlpha, as one render entity of a model the view owns ( renderModelManager->AllocModel,
	the pattern of SmokeParticles.cpp and BrittleFracture.cpp ). The model is rebuilt when the colours or a cvar changed or
	the player moved an eighth of the fill radius ( never by moving with radius 0 ), not every frame; its
	surfaces have no static vertex cache, so the front end copies them into the frame's buffers when they are drawn
	( about 32 B a vertex ). One material, made in code: implicit ( no file ), so the content digests of the version
	rule ( Game_network.cpp, DeclLayerDigests ) never see it: unlit, blended, the vertex colour on _white, no shadows;
	the polygons lifted 2 u over the AAS floor.

===============================================================================
*/

idCVar aasVis_fills( "aasVis_fills", "1", CVAR_GAME | CVAR_CHEAT | CVAR_BOOL, "1 = the floors of the areas the view colours, filled in their colour within aasVis_fillRadius (one model), for views wider than the lines reach; 0 = lines only" );
idCVar aasVis_fillRadius( "aasVis_fillRadius", "4096", CVAR_GAME | CVAR_CHEAT | CVAR_FLOAT, "the fills' radius across; 0 = the whole map", 0, 1000000 );
idCVar aasVis_fillAlpha( "aasVis_fillAlpha", "0.6", CVAR_GAME | CVAR_CHEAT | CVAR_FLOAT, "the fills' opacity ( 0.6: the classes still read on a bright outdoor floor, where the tone map dims the view's colours; 1 hides the floor )", 0.05f, 1.0f );
idCVar aasVis_fillMaxVerts( "aasVis_fillMaxVerts", "500000", CVAR_GAME | CVAR_CHEAT | CVAR_INTEGER, "the most vertices the fills send, nearest areas first (32 B each a frame into the renderer's 31 MiB of frame vertex memory, which the rest of the frame needs too: past it the map ends)", 3, 800000 );

static const char* const AASVIS_FILL_MATERIAL = "_aasvis_fill";
static const int AASVIS_FILL_SURFACE_VERTS = 65000;		// triIndex_t is 16 bits: a surface holds at most 65,536 vertices
static const float AASVIS_FILL_LIFT = 2.0f;	// over the debug lines ( 1 u ): an AAS floor on terrain lies within a unit or so of the drawn ground

/*
================
AASVis_FillMaterial

  the fills' material: asked for by name ( an implicit material ), its text set here once, parsed again when the
  decl manager purged it
================
*/
static const idMaterial* AASVis_FillMaterial()
{
	static const char* const text =
		"material _aasvis_fill\n"
		"{\n"
		"\tnoShadows\n"
		"\tnoSelfShadow\n"
		"\ttranslucent\n"
		"\tnonsolid\n"
		"\tnoimpact\n"
		"\t{\n"
		"\t\tblend\tblend\n"
		"\t\tmap\t\t_white\n"
		"\t\tvertexColor\n"
		"\t}\n"
		"}\n";
	// the first time: made without a parse and given its text before the first one. A parse of an implicit material's
	// default text makes an image of the material's name, which has no file: "Couldn't load image: _aasvis_fill" then
	// and at every map load after ( the image stays in the image list )
	if( declManager->FindMaterial( AASVIS_FILL_MATERIAL, false ) == NULL )
	{
		// FindDeclWithoutParsing makes the decl ( implicit: no file ) at the end of the material list, but gives its idDecl
		// only once a parse or DeclByIndex allocated it ( DeclManager.cpp: a new decl's self is NULL ): the list's last
		const idDecl* decl = declManager->FindDeclWithoutParsing( DECL_MATERIAL, AASVIS_FILL_MATERIAL, true );
		if( decl == NULL )
		{
			decl = declManager->DeclByIndex( DECL_MATERIAL, declManager->GetNumDecls( DECL_MATERIAL ) - 1, false );
		}
		if( decl != NULL && idStr::Icmp( decl->GetName(), AASVIS_FILL_MATERIAL ) == 0 )
		{
			const_cast<idDecl*>( decl )->SetText( text );
		}
	}
	const idMaterial* material = declManager->FindMaterial( AASVIS_FILL_MATERIAL );
	if( material == NULL )
	{
		return NULL;
	}
	if( material->GetNumStages() != 1 || material->GetStage( 0 )->vertexColor != SVC_MODULATE )
	{
		idMaterial* mutableMaterial = const_cast<idMaterial*>( material );
		mutableMaterial->SetText( text );
		mutableMaterial->Invalidate();
		mutableMaterial->EnsureNotPurged();
	}
	return material;
}

/*
================
AASVis_MapShutdown

  from idGameLocal::MapShutdown, while gameRenderWorld still holds the map's entities: the view lets go of its fill
  entity there ( the render world is kept for the next map, and a handle of this map would name another entity in it )
================
*/
void AASVis_MapShutdown()
{
	for( int i = 0; i < gameLocal.NumAAS(); i++ )
	{
		idAASLocal* aas = static_cast<idAASLocal*>( gameLocal.GetAAS( i ) );
		if( aas != NULL )
		{
			aas->VisFree();
		}
	}
}

/*
================
idAASVis::FreeFill
================
*/
void idAASVis::FreeFill()
{
	if( fillHandle != -1 && gameRenderWorld != NULL )
	{
		gameRenderWorld->FreeEntityDef( fillHandle );
	}
	fillHandle = -1;
	if( fillEntity.hModel != NULL )
	{
		renderModelManager->FreeModel( fillEntity.hModel );
		fillEntity.hModel = NULL;
	}
	fillAreas = 0;
	fillVerts = 0;
	fillCutAreas = 0;
	fillValid = false;
}

/*
================
idAASVis::UpdateFill

  after a reselection: the floor polygons ( the core's, after Normalize: convex, counter-clockwise from above ) of the
  areas the mode colours within aasVis_fillRadius, as triangle fans in surfaces of at most 65,000 vertices
================
*/
void idAASVis::UpdateFill( const idVec3& origin )
{
	if( !aasVis_fills.GetBool() || gameRenderWorld == NULL )
	{
		if( fillHandle != -1 || fillEntity.hModel != NULL )
		{
			FreeFill();
		}
		return;
	}
	const idMaterial* material = AASVis_FillMaterial();
	if( material == NULL )
	{
		return;
	}
	const float radius = aasVis_fillRadius.GetFloat();
	const bool whole = ( radius <= 0.0f );
	const float alpha = aasVis_fillAlpha.GetFloat();
	// rebuilt when the colours or the cvars changed ( fillValid ), or the player moved an eighth of the fill radius ( of
	// the distance the vertex budget kept when it cut the last fill: the nearest areas follow the player, also with radius 0 )
	const bool wasCut = ( fillCutAreas > 0 );
	const float moveLimit = Max( 256.0f, ( wasCut ? fillKeptDist : radius ) * 0.125f );
	if( fillValid && fillEntity.hModel != NULL && ( ( whole && !wasCut ) || ( origin - fillOrigin ).LengthSqr() <= moveLimit * moveLimit ) )
	{
		return;
	}
	fillValid = true;
	fillOrigin = origin;
	const int startTime = Sys_Milliseconds();

	if( fillEntity.hModel == NULL )
	{
		memset( &fillEntity, 0, sizeof( fillEntity ) );
		fillEntity.axis = mat3_identity;
		fillEntity.shaderParms[ SHADERPARM_RED ] = 1.0f;
		fillEntity.shaderParms[ SHADERPARM_GREEN ] = 1.0f;
		fillEntity.shaderParms[ SHADERPARM_BLUE ] = 1.0f;
		fillEntity.shaderParms[ SHADERPARM_ALPHA ] = 1.0f;
		fillEntity.noShadow = true;
		fillEntity.noSelfShadow = true;
		fillEntity.noDynamicInteractions = true;
		fillEntity.hModel = renderModelManager->AllocModel();
	}
	fillEntity.hModel->InitEmpty( AASVIS_FILL_MATERIAL );

	// the areas: drawn by the mode, within the radius; a floor polygon list is grouped by area after Normalize
	stamp++;
	idBounds all;
	all.Clear();
	fillAreas = 0;
	fillVerts = 0;
	fillCutAreas = 0;
	const size_t numFloors = data.floors.size();
	long long wantVerts = 0;
	auto drawable = []( const aasvis::Floor& floor )
	{
		return floor.count >= 3 && floor.count <= ( uint32_t )AASVIS_FILL_SURFACE_VERTS;	// ( a polygon over a whole surface is left out: the surface loop would never pass it )
	};
	for( size_t f = 0; f < numFloors; f++ )
	{
		const aasvis::Floor& floor = data.floors[f];
		const int areaNum = floor.area;
		if( areaStamp[areaNum] != stamp )
		{
			areaStamp[areaNum] = stamp;
			areaInFill[areaNum] = 0;
			if( Wanted( areaNum ) && result.areas[areaNum].floor > 0.0 )
			{
				const idBounds& b = areaBounds[areaNum];
				float dx = 0.0f, dy = 0.0f;
				if( !b.IsCleared() )
				{
					dx = ( origin.x < b[0].x ) ? b[0].x - origin.x : ( ( origin.x > b[1].x ) ? origin.x - b[1].x : 0.0f );
					dy = ( origin.y < b[0].y ) ? b[0].y - origin.y : ( ( origin.y > b[1].y ) ? origin.y - b[1].y : 0.0f );
				}
				if( whole || dx * dx + dy * dy <= radius * radius )
				{
					areaInFill[areaNum] = 1;
					fillAreas++;
				}
			}
		}
		if( areaInFill[areaNum] && drawable( floor ) )
		{
			wantVerts += floor.count;
		}
	}
	// the vertex budget: the surfaces have no static vertex cache, so the front end copies them into the frame's 31 MiB
	// ( VertexCache.h ) each frame they are drawn, beside everything else of the frame, and a frame past it ends the map
	// ( om64k hull, whole map: 1.39M vertices ). Past aasVis_fillMaxVerts the nearest areas are kept, the farther left out
	const int maxVerts = aasVis_fillMaxVerts.GetInteger();
	if( wantVerts > maxVerts )
	{
		struct fillArea_t
		{
			float	dist;
			int		areaNum;
			int		verts;
		};
		std::vector<fillArea_t> byDist;
		byDist.reserve( ( size_t )fillAreas );
		for( size_t f = 0; f < numFloors; f++ )
		{
			const aasvis::Floor& floor = data.floors[f];
			if( !areaInFill[floor.area] || !drawable( floor ) )
			{
				continue;
			}
			if( byDist.empty() || byDist.back().areaNum != floor.area )
			{
				// the distance to the area's bounds, as the reselection sorts by
				const idBounds& b = areaBounds[floor.area];
				idVec3 d( 0.0f, 0.0f, 0.0f );
				for( int k = 0; k < 3 && !b.IsCleared(); k++ )
				{
					d[k] = ( origin[k] < b[0][k] ) ? b[0][k] - origin[k] : ( ( origin[k] > b[1][k] ) ? origin[k] - b[1][k] : 0.0f );
				}
				byDist.push_back( fillArea_t{ d.LengthFast(), floor.area, 0 } );
			}
			byDist.back().verts += ( int )floor.count;
		}
		std::sort( byDist.begin(), byDist.end(), []( const fillArea_t& a, const fillArea_t& b )
		{
			return ( a.dist != b.dist ) ? ( a.dist < b.dist ) : ( a.areaNum < b.areaNum );
		} );
		long long kept = 0;
		for( size_t k = 0; k < byDist.size(); k++ )
		{
			if( fillCutAreas > 0 || kept + byDist[k].verts > maxVerts )
			{
				areaInFill[ byDist[k].areaNum ] = 0;	// past the budget: this one and every farther one
				fillCutAreas++;
				fillAreas--;
				continue;
			}
			kept += byDist[k].verts;
			fillKeptDist = byDist[k].dist;
		}
	}
	size_t f = 0;
	while( f < numFloors )
	{
		// one surface
		const size_t first = f;
		int numVerts = 0, numIndexes = 0;
		for( ; f < numFloors; f++ )
		{
			const aasvis::Floor& floor = data.floors[f];
			if( !areaInFill[floor.area] || !drawable( floor ) )
			{
				continue;
			}
			if( numVerts + ( int )floor.count > AASVIS_FILL_SURFACE_VERTS )
			{
				break;
			}
			numVerts += floor.count;
			numIndexes += ( floor.count - 2 ) * 3;
		}
		if( numVerts == 0 )
		{
			continue;
		}
		srfTriangles_t* tri = fillEntity.hModel->AllocSurfaceTriangles( numVerts, numIndexes );
		tri->numVerts = 0;
		tri->numIndexes = 0;
		for( size_t k = first; k < f; k++ )
		{
			const aasvis::Floor& floor = data.floors[k];
			if( !areaInFill[floor.area] || floor.count < 3 || floor.count > ( uint32_t )AASVIS_FILL_SURFACE_VERTS )
			{
				continue;
			}
			const idVec4& c = AASVis_PaletteColor( areaColor[floor.area] );
			const dword packed = PackColor( idVec4( c.x, c.y, c.z, alpha ) );
			const int base = tri->numVerts;
			for( uint32_t v = 0; v < floor.count; v++ )
			{
				const aasvis::Vec3& p = data.vertices[ data.floorVerts[ floor.first + v ] ];
				idDrawVert& dv = tri->verts[tri->numVerts++];
				dv.Clear();
				dv.xyz.Set( p.x, p.y, p.z + AASVIS_FILL_LIFT );
				dv.SetTexCoord( 0.0f, 0.0f );
				dv.SetNormal( idVec3( 0.0f, 0.0f, 1.0f ) );
				dv.SetColor( packed );
			}
			// a fan, clockwise seen from above: the renderer's front faces ( the core's polygons run counter-clockwise )
			for( uint32_t v = 2; v < floor.count; v++ )
			{
				tri->indexes[tri->numIndexes++] = ( triIndex_t )base;
				tri->indexes[tri->numIndexes++] = ( triIndex_t )( base + v );
				tri->indexes[tri->numIndexes++] = ( triIndex_t )( base + v - 1 );
			}
		}
		tri->tangentsCalculated = true;
		SIMDProcessor->MinMax( tri->bounds[0], tri->bounds[1], tri->verts, tri->numVerts );
		all += tri->bounds;
		fillVerts += tri->numVerts;
		modelSurface_t surface;
		memset( &surface, 0, sizeof( surface ) );
		surface.id = fillEntity.hModel->NumSurfaces();
		surface.shader = material;
		surface.geometry = tri;
		fillEntity.hModel->AddSurface( surface );
	}
	if( all.IsCleared() )
	{
		all.Zero();
	}
	fillEntity.bounds = all;
	fillEntity.forceUpdate = 1;	// the same model, new surfaces: the render world must not keep what it derived from the old ones
	if( fillHandle == -1 )
	{
		fillHandle = gameRenderWorld->AddEntityDef( &fillEntity );
	}
	else
	{
		gameRenderWorld->UpdateEntityDef( fillHandle, &fillEntity );
	}
	fillMs = Sys_Milliseconds() - startTime;
}

#endif /* !ID_RETAIL */
