/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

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

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "Game_local.h"
#include "FuncCloth.h"
#include "../idlib/geometry/DWinding.h"
#include "../renderer/ClothBridge.h"

#include <cmath>

namespace
{
struct keptBrushSide_t
{
	idMapBrushSide*	side;
	idDPlane		dplane;
	double			area;
	idList<idVec3>	pts;
};

static idVec3 GxVecFromDouble3( const double p[3] )
{
	return idVec3( ( float )p[0], ( float )p[1], ( float )p[2] );
}

static bool ExtractQuadFromWinding( const idList<idVec3>& rawPts, idVec3 outQuad[4] )
{
	idList<idVec3> pts = rawPts;
	bool changed = true;
	while( changed && pts.Num() > 4 )
	{
		changed = false;
		for( int i = 0; i < pts.Num(); i++ )
		{
			const int prev = ( i + pts.Num() - 1 ) % pts.Num();
			const int next = ( i + 1 ) % pts.Num();
			idVec3 seg = pts[next] - pts[prev];
			const float segLen = seg.Length();
			if( segLen <= 1e-6f )
			{
				pts.RemoveIndex( i );
				changed = true;
				break;
			}
			const float distToLine = ( pts[i] - pts[prev] ).Cross( seg ).Length() / segLen;
			if( distToLine <= 1e-4f )
			{
				pts.RemoveIndex( i );
				changed = true;
				break;
			}
		}
	}
	if( pts.Num() != 4 )
	{
		return false;
	}
	for( int i = 0; i < 4; i++ )
	{
		outQuad[i] = pts[i];
	}
	return true;
}

static double ComputeDWindingArea( const idDWinding& w )
{
	const int n = w.GetNumPoints();
	if( n < 3 )
	{
		return 0.0;
	}
	const double* p0 = w[0];
	double total = 0.0;
	for( int k = 1; k + 1 < n; k++ )
	{
		const double* p1 = w[k];
		const double* p2 = w[k + 1];
		const double ax = p1[0] - p0[0], ay = p1[1] - p0[1], az = p1[2] - p0[2];
		const double bx = p2[0] - p0[0], by = p2[1] - p0[1], bz = p2[2] - p0[2];
		const double cx = ay * bz - az * by;
		const double cy = az * bx - ax * bz;
		const double cz = ax * by - ay * bx;
		total += 0.5 * std::sqrt( cx * cx + cy * cy + cz * cz );
	}
	return total;
}

static bool EvaluateBrushSideUVCorners( const idMapBrushSide* mapSide,
										const char* inlineModelName,
										const idVec3& sideNormal,
										float sideDist,
										const idVec3 sideCorners[4],
										idVec2 outUVs[4],
										idStr& outError )
{
	if( mapSide == NULL )
	{
		outError = "missing brush side";
		return false;
	}

	const char* matName = mapSide->GetMaterial();
	const idMaterial* mat = declManager->FindMaterial( matName, false );

	// Try inline dmap model first when present (GX1-2 section 4.3)
	idRenderModel* inlineModel = ( inlineModelName != NULL && inlineModelName[0] != '\0' )
								 ? renderModelManager->CheckModel( inlineModelName )
								 : NULL;
	if( inlineModel != NULL && !inlineModel->IsDefaultModel() )
	{
		struct candTri_t
		{
			idVec3	p[3];
			idVec2	uv[3];
			float	area2;
		};
		idList<candTri_t> tris;
		int bestIdx = -1;
		float bestArea2 = 0.0f;

		for( int s = 0; s < inlineModel->NumSurfaces(); s++ )
		{
			const modelSurface_t* surf = inlineModel->Surface( s );
			if( surf == NULL || surf->geometry == NULL || surf->shader == NULL )
			{
				continue;
			}
			if( idStr::Icmp( surf->shader->GetName(), matName ) != 0 )
			{
				continue;
			}
			const srfTriangles_t* tri = surf->geometry;
			for( int i = 0; i + 2 < tri->numIndexes; i += 3 )
			{
				const idDrawVert& v0 = tri->verts[tri->indexes[i + 0]];
				const idDrawVert& v1 = tri->verts[tri->indexes[i + 1]];
				const idDrawVert& v2 = tri->verts[tri->indexes[i + 2]];

				const float d0 = idMath::Fabs( ( v0.xyz * sideNormal ) + sideDist );
				const float d1 = idMath::Fabs( ( v1.xyz * sideNormal ) + sideDist );
				const float d2 = idMath::Fabs( ( v2.xyz * sideNormal ) + sideDist );
				if( d0 > 0.01f || d1 > 0.01f || d2 > 0.01f )
				{
					continue;
				}
				const idVec3 e1 = v1.xyz - v0.xyz;
				const idVec3 e2 = v2.xyz - v0.xyz;
				idVec3 fn = ( v0.xyz - v1.xyz ).Cross( v2.xyz - v1.xyz );
				const float area2 = fn.Normalize();
				if( area2 <= 1e-4f || ( fn * sideNormal ) < ( 1.0f - 1e-4f ) )
				{
					continue;
				}
				candTri_t& ct = tris.Alloc();
				ct.p[0] = v0.xyz;
				ct.p[1] = v1.xyz;
				ct.p[2] = v2.xyz;
				ct.uv[0] = v0.GetTexCoord();
				ct.uv[1] = v1.GetTexCoord();
				ct.uv[2] = v2.GetTexCoord();
				ct.area2 = area2;
				if( area2 > bestArea2 )
				{
					bestArea2 = area2;
					bestIdx = tris.Num() - 1;
				}
			}
		}

		if( bestIdx >= 0 )
		{
			const candTri_t& ref = tris[bestIdx];
			const idVec3 e1 = ref.p[1] - ref.p[0];
			const idVec3 e2 = ref.p[2] - ref.p[0];
			const float g11 = e1 * e1;
			const float g12 = e1 * e2;
			const float g22 = e2 * e2;
			const float det = g11 * g22 - g12 * g12;
			if( idMath::Fabs( det ) > 1e-8f )
			{
				const float invDet = 1.0f / det;
				auto evalAffineUV = [&]( const idVec3& pos ) -> idVec2
				{
					const idVec3 d = pos - ref.p[0];
					const float rhs1 = d * e1;
					const float rhs2 = d * e2;
					const float a = ( rhs1 * g22 - rhs2 * g12 ) * invDet;
					const float b = ( g11 * rhs2 - g12 * rhs1 ) * invDet;
					return ref.uv[0] + ( ref.uv[1] - ref.uv[0] ) * a + ( ref.uv[2] - ref.uv[0] ) * b;
				};

				bool residualOk = true;
				for( int t = 0; t < tris.Num() && residualOk; t++ )
				{
					for( int k = 0; k < 3; k++ )
					{
						const idVec2 fit = evalAffineUV( tris[t].p[k] );
						if( ( fit - tris[t].uv[k] ).Length() > ( 1.0f / 512.0f ) )
						{
							residualOk = false;
							break;
						}
					}
				}
				if( !residualOk )
				{
					outError = "stale inline model: re-run dmap";
					return false;
				}

				idVec2 mean( 0.0f, 0.0f );
				for( int k = 0; k < 4; k++ )
				{
					outUVs[k] = evalAffineUV( sideCorners[k] );
					mean += outUVs[k];
				}
				mean *= 0.25f;
				const float shiftS = idMath::Floor( mean.x + 0.5f );
				const float shiftT = idMath::Floor( mean.y + 0.5f );
				for( int k = 0; k < 4; k++ )
				{
					outUVs[k].x -= shiftS;
					outUVs[k].y -= shiftT;
				}
				return true;
			}
		}
	}

	// Fallback for un-dmap'd map fixtures: evaluate brush texture vectors directly (MapFile.cpp:3190-3212)
	idVec4 texVec[2];
	mapSide->GetTextureVectors( texVec );
	idVec2 mean( 0.0f, 0.0f );
	for( int k = 0; k < 4; k++ )
	{
		idVec2 st;
		st.x = ( sideCorners[k] * texVec[0].ToVec3() ) + texVec[0][3];
		st.y = ( sideCorners[k] * texVec[1].ToVec3() ) + texVec[1][3];
		if( mapSide->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 )
		{
			idVec2i texSize = mapSide->GetTextureSize();
			if( mat != NULL )
			{
				idImage* img = mat->GetEditorImage();
				if( img != NULL && img->GetUploadWidth() > 0 && img->GetUploadHeight() > 0 )
				{
					texSize.x = img->GetUploadWidth();
					texSize.y = img->GetUploadHeight();
				}
			}
			texSize.x = Max( 1, texSize.x );
			texSize.y = Max( 1, texSize.y );
			st.x /= ( float )texSize.x;
			st.y /= ( float )texSize.y;
		}
		outUVs[k] = st;
		mean += st;
	}
	mean *= 0.25f;
	const float shiftS = idMath::Floor( mean.x + 0.5f );
	const float shiftT = idMath::Floor( mean.y + 0.5f );
	for( int k = 0; k < 4; k++ )
	{
		outUVs[k].x -= shiftS;
		outUVs[k].y -= shiftT;
	}
	return true;
}

static bool ComputeBrushWorldBounds( idMapEntity* mapEnt, idBounds& outWorldBounds )
{
	outWorldBounds.Clear();
	const idVec3 origin = mapEnt->epairs.GetVector( "origin", "0 0 0" );
	bool anyPt = false;
	for( int p = 0; p < mapEnt->GetNumPrimitives(); p++ )
	{
		idMapPrimitive* prim = mapEnt->GetPrimitive( p );
		if( prim == NULL || prim->GetType() != idMapPrimitive::TYPE_BRUSH )
		{
			continue;
		}
		idMapBrush* brush = static_cast<idMapBrush*>( prim );
		const int nSides = brush->GetNumSides();
		idList<idDPlane> planes;
		planes.SetNum( nSides );
		for( int s = 0; s < nSides; s++ )
		{
			planes[s].FromPlane( brush->GetSide( s )->GetPlane() );
		}
		for( int s = 0; s < nSides; s++ )
		{
			idDWinding w;
			w.BaseForPlane( planes[s], 65536.0 );
			for( int j = 0; j < nSides && w.GetNumPoints() > 0; j++ )
			{
				if( j != s )
				{
					w.Clip( -planes[j], 0.01, true );
				}
			}
			if( w.Overflowed() )
			{
				continue;
			}
			for( int k = 0; k < w.GetNumPoints(); k++ )
			{
				outWorldBounds.AddPoint( origin + GxVecFromDouble3( w[k] ) );
				anyPt = true;
			}
		}
	}
	return anyPt;
}

static bool ComputeDijkstraReach( int cols, int rows, const idList<idVec3>& pos, const idList<bool>& pinned, const idVec3& rootLocal, float& outB, float& outR )
{
	const int n = cols * rows;
	idList<float> dist;
	idList<bool> visited;
	dist.SetNum( n );
	visited.SetNum( n );
	for( int i = 0; i < n; i++ )
	{
		dist[i] = pinned[i] ? ( pos[i] - rootLocal ).Length() : 1e30f;
		visited[i] = false;
	}

	for( int iter = 0; iter < n; iter++ )
	{
		int u = -1;
		float best = 1e30f;
		for( int k = 0; k < n; k++ )
		{
			if( !visited[k] && dist[k] < best )
			{
				best = dist[k];
				u = k;
			}
		}
		if( u < 0 || best >= 1e29f )
		{
			break;
		}
		visited[u] = true;
		const int ui = u % cols;
		const int uj = u / cols;
		static const int dx[4] = { -1, 1, 0, 0 };
		static const int dy[4] = { 0, 0, -1, 1 };
		for( int d = 0; d < 4; d++ )
		{
			const int vi = ui + dx[d];
			const int vj = uj + dy[d];
			if( vi >= 0 && vi < cols && vj >= 0 && vj < rows )
			{
				const int v = vj * cols + vi;
				const float w = ( pos[v] - pos[u] ).Length();
				if( dist[u] + w < dist[v] )
				{
					dist[v] = dist[u] + w;
				}
			}
		}
	}

	float maxB = 0.0f;
	for( int i = 0; i < n; i++ )
	{
		if( dist[i] >= 1e29f )
		{
			return false;
		}
		maxB = Max( maxB, dist[i] );
	}
	outB = maxB;
	outR = Min( 256.0f, idMath::Ceil( 1.25f * maxB + 16.5f ) );
	return ( maxB + 16.5f <= 256.0f );
}
} // namespace

void GX_CaptureClothBrushes( idMapFile* mapFile, idList<gxClothBrush_t>& outBrushes )
{
	if( mapFile == NULL )
	{
		return;
	}

	bool anyPrimitives = false;
	for( int i = 1; i < mapFile->GetNumEntities(); i++ )
	{
		idMapEntity* ent = mapFile->GetEntity( i );
		const char* cls = ent->epairs.GetString( "classname", "" );
		const idDeclEntityDef* edef = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, cls, false ) );
		const bool isCloth = ( idStr::Icmp( cls, "func_cloth" ) == 0 ) ||
							 ( edef != NULL && idStr::Icmp( edef->dict.GetString( "spawnclass" ), "idFuncCloth" ) == 0 );
		if( isCloth && ent->GetNumPrimitives() > 0 )
		{
			anyPrimitives = true;
			break;
		}
	}

	// Preserve captured records across sameMap restart after primitives were already stripped
	if( !anyPrimitives && outBrushes.Num() > 0 )
	{
		return;
	}

	outBrushes.Clear();

	// Gather func_destruct bounds first for DX overlap warning (GX1-2 section 4.7)
	idList<idBounds> destructBounds;
	for( int i = 1; i < mapFile->GetNumEntities(); i++ )
	{
		idMapEntity* ent = mapFile->GetEntity( i );
		const char* cls = ent->epairs.GetString( "classname", "" );
		if( idStr::Icmp( cls, "func_destruct" ) == 0 && ent->GetNumPrimitives() > 0 )
		{
			idBounds db;
			if( ComputeBrushWorldBounds( ent, db ) )
			{
				destructBounds.Append( db );
			}
		}
	}

	for( int i = 1; i < mapFile->GetNumEntities(); i++ )
	{
		idMapEntity* mapEnt = mapFile->GetEntity( i );
		const char* cls = mapEnt->epairs.GetString( "classname", "" );
		const idDeclEntityDef* edef = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, cls, false ) );
		const bool isCloth = ( idStr::Icmp( cls, "func_cloth" ) == 0 ) ||
							 ( edef != NULL && idStr::Icmp( edef->dict.GetString( "spawnclass" ), "idFuncCloth" ) == 0 );
		if( !isCloth )
		{
			continue;
		}

		gxClothBrush_t rec = {};
		rec.name = mapEnt->epairs.GetString( "name", "" );
		rec.ordinal = i;

		auto refuse = [&]( const char* reason )
		{
			rec.refused = true;
			rec.refusalReason = reason;
			common->Warning( "func_cloth '%s' (map entity %d): %s", rec.name.c_str(), i, reason );
			outBrushes.Append( rec );
			mapEnt->RemovePrimitiveData();
		};

		if( rec.name.Length() <= 0 || rec.name.Length() >= 64 )
		{
			refuse( "name invalid (must be 1..63 bytes)" );
			continue;
		}
		bool dupName = false;
		for( int k = 0; k < outBrushes.Num(); k++ )
		{
			if( idStr::Icmp( outBrushes[k].name, rec.name ) == 0 )
			{
				dupName = true;
				break;
			}
		}
		if( dupName )
		{
			refuse( "duplicate func_cloth name" );
			continue;
		}

		if( mapEnt->GetNumPrimitives() != 1 || mapEnt->GetPrimitive( 0 )->GetType() != idMapPrimitive::TYPE_BRUSH )
		{
			refuse( "requires exactly one brush primitive" );
			continue;
		}

		idMapBrush* brush = static_cast<idMapBrush*>( mapEnt->GetPrimitive( 0 ) );
		const int nSides = brush->GetNumSides();
		if( nSides < 5 )
		{
			refuse( "not a slab" );
			continue;
		}

		idList<keptBrushSide_t> kept;
		idBounds localBrushBounds;
		localBrushBounds.Clear();
		bool overflow = false;

		idList<idDPlane> allPlanes;
		allPlanes.SetNum( nSides );
		for( int s = 0; s < nSides; s++ )
		{
			allPlanes[s].FromPlane( brush->GetSide( s )->GetPlane() );
		}

		for( int s = 0; s < nSides; s++ )
		{
			idDWinding w;
			w.BaseForPlane( allPlanes[s], 65536.0 );
			for( int j = 0; j < nSides && w.GetNumPoints() > 0; j++ )
			{
				if( j != s )
				{
					w.Clip( -allPlanes[j], 0.01, true );
				}
			}
			if( w.Overflowed() )
			{
				overflow = true;
				break;
			}
			if( w.GetNumPoints() < 3 )
			{
				continue;
			}
			keptBrushSide_t& ks = kept.Alloc();
			ks.side = brush->GetSide( s );
			ks.dplane = allPlanes[s];
			ks.area = ComputeDWindingArea( w );
			ks.pts.SetNum( w.GetNumPoints() );
			for( int p = 0; p < w.GetNumPoints(); p++ )
			{
				ks.pts[p] = GxVecFromDouble3( w[p] );
				localBrushBounds.AddPoint( ks.pts[p] );
			}
		}
		if( overflow || kept.Num() < 5 )
		{
			refuse( "not a slab" );
			continue;
		}

		int fIdx = 0;
		for( int s = 1; s < kept.Num(); s++ )
		{
			if( kept[s].area > kept[fIdx].area )
			{
				fIdx = s;
			}
		}
		int bIdx = -1;
		for( int s = 0; s < kept.Num(); s++ )
		{
			if( s == fIdx )
			{
				continue;
			}
			const double dot = kept[fIdx].dplane.n[0] * kept[s].dplane.n[0] +
							   kept[fIdx].dplane.n[1] * kept[s].dplane.n[1] +
							   kept[fIdx].dplane.n[2] * kept[s].dplane.n[2];
			if( dot <= -( 1.0 - 1e-6 ) )
			{
				bIdx = s;
				break;
			}
		}
		if( bIdx < 0 )
		{
			refuse( "not a slab" );
			continue;
		}
		const double thicknessD = -( kept[fIdx].dplane.d + kept[bIdx].dplane.d );
		if( thicknessD <= 0.0 )
		{
			refuse( "not a slab" );
			continue;
		}
		bool rightPrism = true;
		for( int s = 0; s < kept.Num(); s++ )
		{
			if( s == fIdx || s == bIdx )
			{
				continue;
			}
			const double dot = kept[s].dplane.n[0] * kept[fIdx].dplane.n[0] +
							   kept[s].dplane.n[1] * kept[fIdx].dplane.n[1] +
							   kept[s].dplane.n[2] * kept[fIdx].dplane.n[2];
			if( std::fabs( dot ) > 1e-4 )
			{
				rightPrism = false;
				break;
			}
		}
		if( !rightPrism )
		{
			refuse( "not a right prism" );
			continue;
		}

		const idMaterial* matF = declManager->FindMaterial( kept[fIdx].side->GetMaterial(), false );
		const idMaterial* matB = declManager->FindMaterial( kept[bIdx].side->GetMaterial(), false );
		const bool drawnF = ( matF != NULL ) && matF->IsDrawn();
		const bool drawnB = ( matB != NULL ) && matB->IsDrawn();
		if( !drawnF && !drawnB )
		{
			refuse( "no drawable face" );
			continue;
		}

		int frontIdx = fIdx;
		int backIdx = bIdx;
		if( !drawnF && drawnB )
		{
			frontIdx = bIdx;
			backIdx = fIdx;
		}
		else if( drawnF && drawnB )
		{
			const idVec3 nf = kept[fIdx].side->GetPlane().Normal();
			bool fPos = true;
			for( int a = 0; a < 3; a++ )
			{
				if( idMath::Fabs( nf[a] ) > 1e-6f )
				{
					fPos = ( nf[a] > 0.0f );
					break;
				}
			}
			if( !fPos )
			{
				frontIdx = bIdx;
				backIdx = fIdx;
			}
		}

		idVec3 frontQuad[4];
		if( !ExtractQuadFromWinding( kept[frontIdx].pts, frontQuad ) )
		{
			refuse( "outline not a quadrilateral" );
			continue;
		}

		idVec3 n = kept[frontIdx].side->GetPlane().Normal();
		n.Normalize();
		const float thickness = ( float )thicknessD;
		rec.normal = n;
		rec.thickness = thickness;

		idVec3 mid[4];
		idVec3 centroid( 0.0f, 0.0f, 0.0f );
		for( int k = 0; k < 4; k++ )
		{
			mid[k] = frontQuad[k] - n * ( 0.5f * thickness );
			centroid += mid[k];
		}
		centroid *= 0.25f;

		idVec3 zAxis( 0.0f, 0.0f, 1.0f );
		idVec3 u = zAxis - n * ( zAxis * n );
		if( u.Length() < 0.1f )
		{
			idVec3 xAxis( 1.0f, 0.0f, 0.0f );
			u = xAxis - n * ( xAxis * n );
		}
		u.Normalize();
		idVec3 r = ( -n ).Cross( u );
		r.Normalize();

		int bestTopEdge = -1;
		float bestEdgeU = -1e30f;
		float bestEdgeR = 1e30f;
		for( int e = 0; e < 4; e++ )
		{
			const int eNext = ( e + 1 ) % 4;
			const idVec3 edgeMid = 0.5f * ( mid[e] + mid[eNext] ) - centroid;
			const float eu = edgeMid * u;
			const float er = edgeMid * r;
			if( eu > bestEdgeU + 1e-5f || ( idMath::Fabs( eu - bestEdgeU ) <= 1e-5f && er < bestEdgeR ) )
			{
				bestEdgeU = eu;
				bestEdgeR = er;
				bestTopEdge = e;
			}
		}

		const int t0 = bestTopEdge;
		const int t1 = ( bestTopEdge + 1 ) % 4;
		int idxTL = t0, idxTR = t1;
		if( ( ( mid[t1] - centroid ) * r ) < ( ( mid[t0] - centroid ) * r ) )
		{
			idxTL = t1;
			idxTR = t0;
		}
		// Remaining two corners adjacent along quad loop
		const int idxBL = ( ( ( idxTL + 1 ) % 4 ) == idxTR ) ? ( ( idxTL + 3 ) % 4 ) : ( ( idxTL + 1 ) % 4 );
		const int idxBR = ( ( ( idxTR + 1 ) % 4 ) == idxTL ) ? ( ( idxTR + 3 ) % 4 ) : ( ( idxTR + 1 ) % 4 );

		rec.corner[0] = mid[idxTL];
		rec.corner[1] = mid[idxTR];
		rec.corner[2] = mid[idxBL];
		rec.corner[3] = mid[idxBR];

		const float Wd = Max( ( rec.corner[1] - rec.corner[0] ).Length(), ( rec.corner[3] - rec.corner[2] ).Length() );
		const float Hd = Max( ( rec.corner[2] - rec.corner[0] ).Length(), ( rec.corner[3] - rec.corner[1] ).Length() );
		if( thickness > 0.5f * Min( Wd, Hd ) )
		{
			refuse( "not thin" );
			continue;
		}

		rec.m = idMath::ClampInt( 3, 16, ( int )idMath::Floor( Wd * 0.25f ) + 1 );
		rec.n = idMath::ClampInt( 3, 16, ( int )idMath::Floor( Hd * 0.25f ) + 1 );
		if( ( Wd / ( float )( rec.m - 1 ) ) < 1.0f || ( Hd / ( float )( rec.n - 1 ) ) < 1.0f )
		{
			refuse( "below grid minimum" );
			continue;
		}

		const int pinStep = mapEnt->epairs.GetInt( "cloth_pin_step", "1" );
		if( pinStep < 1 || pinStep > 15 )
		{
			refuse( "cloth_pin_step out of range [1..15]" );
			continue;
		}
		rec.density = mapEnt->epairs.GetFloat( "cloth_density", "0.00390625" );
		if( rec.density < ( 1.0f / 4096.0f ) || rec.density > 0.25f )
		{
			refuse( "cloth_density out of range" );
			continue;
		}
		rec.bend = mapEnt->epairs.GetFloat( "cloth_bend", "0.001953125" );
		if( rec.bend < 0.0f || rec.bend > ( 1.0f / 16.0f ) )
		{
			refuse( "cloth_bend out of range" );
			continue;
		}
		rec.wind = mapEnt->epairs.GetVector( "cloth_wind", "0 0 0" );
		if( rec.wind.Length() > 256.0f + 1e-3f )
		{
			refuse( "cloth_wind magnitude > 256" );
			continue;
		}
		rec.clothBacking = mapEnt->epairs.GetBool( "cloth_backing", "0" );

		const int vCount = rec.m * rec.n;
		idList<idVec3> restPos;
		restPos.SetNum( vCount );
		for( int j = 0; j < rec.n; j++ )
		{
			const float bFrac = ( float )j / ( float )( rec.n - 1 );
			const idVec3 leftP = Lerp( rec.corner[0], rec.corner[2], bFrac );
			const idVec3 rightP = Lerp( rec.corner[1], rec.corner[3], bFrac );
			for( int col = 0; col < rec.m; col++ )
			{
				const float aFrac = ( float )col / ( float )( rec.m - 1 );
				restPos[j * rec.m + col] = Lerp( leftP, rightP, aFrac );
			}
		}

		// Validate GX1 segment & triangle minimums
		bool badGeo = false;
		const float cellDiag = idMath::Sqrt( Square( Wd / ( float )( rec.m - 1 ) ) + Square( Hd / ( float )( rec.n - 1 ) ) );
		for( int j = 0; j < rec.n - 1 && !badGeo; j++ )
		{
			for( int col = 0; col < rec.m - 1; col++ )
			{
				const int a = j * rec.m + col;
				const int b = a + 1;
				const int c = a + rec.m;
				const int d = c + 1;
				const float eH = ( restPos[b] - restPos[a] ).Length();
				const float eV = ( restPos[c] - restPos[a] ).Length();
				const float a1 = 0.5f * ( restPos[b] - restPos[a] ).Cross( restPos[d] - restPos[a] ).Length();
				const float a2 = 0.5f * ( restPos[d] - restPos[a] ).Cross( restPos[c] - restPos[a] ).Length();
				if( eH < ( 1.0f / 16.0f ) || eH > 64.0f || eV < ( 1.0f / 16.0f ) || eV > 64.0f ||
						a1 < ( 1.0f / 256.0f ) || a2 < ( 1.0f / 256.0f ) )
				{
					badGeo = true;
					break;
				}
			}
		}
		if( badGeo )
		{
			refuse( "grid edges or triangle areas out of GX1 bounds" );
			continue;
		}

		// Parse cloth_pin tokens
		idList<bool> pinnedMask;
		pinnedMask.SetNum( vCount );
		for( int k = 0; k < vCount; k++ )
		{
			pinnedMask[k] = false;
		}
		idStr pinSpec = mapEnt->epairs.GetString( "cloth_pin", "top" );
		idLexer lex( pinSpec.c_str(), pinSpec.Length(), "cloth_pin",
					 LEXFL_ONLYSTRINGS | LEXFL_ALLOWPATHNAMES | LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_NOFATALERRORS );
		idToken tok;
		bool badPin = false;
		const idVec3 entOrigin = mapEnt->epairs.GetVector( "origin", "0 0 0" );
		while( lex.ReadToken( &tok ) )
		{
			auto pinLine = [&]( bool isRow, int fixedIdx )
			{
				const int len = isRow ? rec.m : rec.n;
				for( int p = 0; p < len; p += pinStep )
				{
					const int idx = isRow ? ( fixedIdx * rec.m + p ) : ( p * rec.m + fixedIdx );
					pinnedMask[idx] = true;
				}
				const int lastIdx = isRow ? ( fixedIdx * rec.m + ( rec.m - 1 ) ) : ( ( rec.n - 1 ) * rec.m + fixedIdx );
				pinnedMask[lastIdx] = true;
			};

			if( idStr::Icmp( tok, "top" ) == 0 )
			{
				pinLine( true, 0 );
			}
			else if( idStr::Icmp( tok, "bottom" ) == 0 )
			{
				pinLine( true, rec.n - 1 );
			}
			else if( idStr::Icmp( tok, "left" ) == 0 )
			{
				pinLine( false, 0 );
			}
			else if( idStr::Icmp( tok, "right" ) == 0 )
			{
				pinLine( false, rec.m - 1 );
			}
			else if( idStr::Icmp( tok, "top_left" ) == 0 )
			{
				pinnedMask[0] = true;
			}
			else if( idStr::Icmp( tok, "top_right" ) == 0 )
			{
				pinnedMask[rec.m - 1] = true;
			}
			else if( idStr::Icmp( tok, "bottom_left" ) == 0 )
			{
				pinnedMask[( rec.n - 1 ) * rec.m] = true;
			}
			else if( idStr::Icmp( tok, "bottom_right" ) == 0 )
			{
				pinnedMask[( rec.n - 1 ) * rec.m + ( rec.m - 1 )] = true;
			}
			else if( tok[0] == '@' && tok.Length() > 1 )
			{
				idMapEntity* targetEnt = mapFile->FindEntity( tok.c_str() + 1 );
				if( targetEnt == NULL )
				{
					badPin = true;
					break;
				}
				const idVec3 localTarget = targetEnt->epairs.GetVector( "origin", "0 0 0" ) - entOrigin;
				int bestV = -1;
				float bestD = 1e30f;
				for( int k = 0; k < vCount; k++ )
				{
					const float d = ( restPos[k] - localTarget ).Length();
					if( d < bestD - 1e-4f )
					{
						bestD = d;
						bestV = k;
					}
				}
				if( bestV < 0 || bestD > cellDiag + 1e-3f )
				{
					badPin = true;
					break;
				}
				pinnedMask[bestV] = true;
			}
			else
			{
				badPin = true;
				break;
			}
		}
		if( badPin || lex.HadError() )
		{
			refuse( "cloth_pin invalid token or missing @target" );
			continue;
		}

		rec.pinnedVerts.Clear();
		idVec3 rootAccum( 0.0f, 0.0f, 0.0f );
		for( int k = 0; k < vCount; k++ )
		{
			if( pinnedMask[k] )
			{
				rec.pinnedVerts.Append( k );
				rootAccum += restPos[k];
			}
		}
		if( rec.pinnedVerts.Num() <= 0 || rec.pinnedVerts.Num() > 16 || rec.pinnedVerts.Num() >= vCount )
		{
			refuse( "pin count must be in 1..16 with at least one free vertex" );
			continue;
		}
		rec.rootLocal = rootAccum / ( float )rec.pinnedVerts.Num();

		if( !ComputeDijkstraReach( rec.m, rec.n, restPos, pinnedMask, rec.rootLocal, rec.envelopeB, rec.envelopeR ) )
		{
			refuse( "too large" );
			continue;
		}
		if( rec.envelopeR >= 256.0f )
		{
			common->Printf( "func_cloth '%s' (map entity %d): envelope clamped to 256\n", rec.name.c_str(), i );
		}

		// Evaluate UVs on front face
		const idMaterial* matFront = declManager->FindMaterial( kept[frontIdx].side->GetMaterial(), false );
		const idMaterial* matBack = declManager->FindMaterial( kept[backIdx].side->GetMaterial(), false );
		rec.matFront = kept[frontIdx].side->GetMaterial();

		const float frontDist = kept[frontIdx].side->GetPlane()[3];
		idVec3 frontSideCorners[4] =
		{
			rec.corner[0] + n * ( 0.5f * thickness ),
			rec.corner[1] + n * ( 0.5f * thickness ),
			rec.corner[2] + n * ( 0.5f * thickness ),
			rec.corner[3] + n * ( 0.5f * thickness )
		};
		idStr uvErr;
		if( !EvaluateBrushSideUVCorners( kept[frontIdx].side, rec.name.c_str(), n, frontDist, frontSideCorners, rec.uvCorner[0], uvErr ) )
		{
			refuse( uvErr.c_str() );
			continue;
		}

		// Back side rules 1-3 (GX1-2 section 4.3)
		const bool frontTwoSided = ( matFront != NULL ) && matFront->ShouldCreateBackSides();
		const bool backDrawn = ( matBack != NULL ) && matBack->IsDrawn();
		if( frontTwoSided )
		{
			rec.hasBackSide = true;
			rec.matBack = rec.matFront;
			for( int k = 0; k < 4; k++ )
			{
				rec.uvCorner[1][k] = rec.uvCorner[0][k];
			}
			if( backDrawn )
			{
				common->Printf( "func_cloth '%s': front material creates back sides; ignoring brush back material\n", rec.name.c_str() );
			}
		}
		else if( backDrawn )
		{
			if( matBack->ShouldCreateBackSides() )
			{
				refuse( "back material creates back sides" );
				continue;
			}
			rec.hasBackSide = true;
			rec.matBack = kept[backIdx].side->GetMaterial();
			const idVec3 nBack = -n;
			const float backDist = kept[backIdx].side->GetPlane()[3];
			idVec3 backSideCorners[4] =
			{
				rec.corner[0] - n * ( 0.5f * thickness ),
				rec.corner[1] - n * ( 0.5f * thickness ),
				rec.corner[2] - n * ( 0.5f * thickness ),
				rec.corner[3] - n * ( 0.5f * thickness )
			};
			if( !EvaluateBrushSideUVCorners( kept[backIdx].side, rec.name.c_str(), nBack, backDist, backSideCorners, rec.uvCorner[1], uvErr ) )
			{
				refuse( uvErr.c_str() );
				continue;
			}
		}
		else
		{
			rec.hasBackSide = false;
		}

		// Destructible brush overlap warning
		idBounds worldClothBounds( localBrushBounds[0] + entOrigin, localBrushBounds[1] + entOrigin );
		worldClothBounds.ExpandSelf( 1.0f );
		for( int d = 0; d < destructBounds.Num(); d++ )
		{
			if( worldClothBounds.IntersectsBounds( destructBounds[d] ) )
			{
				common->Warning( "func_cloth '%s' (map entity %d): stays when the wall breaks", rec.name.c_str(), i );
				break;
			}
		}

		outBrushes.Append( rec );
		mapEnt->RemovePrimitiveData();
	}
}

CLASS_DECLARATION( idEntity, idFuncCloth )
END_CLASS

idFuncCloth::idFuncCloth()
	: panelId( 0 )
	, clothModel( NULL )
	, authoredOrigin( vec3_origin )
	, authoredAxis( mat3_identity )
	, rootLocal( vec3_origin )
	, envelopeR( 64.0f )
	, lastPushedOrigin( vec3_origin )
	, lastPushedAxis( mat3_identity )
	, hasLastTransform( false )
	, lastCapsuleCount( 0 )
{
}

idFuncCloth::~idFuncCloth()
{
	ReleaseClothState();
}

void idFuncCloth::ReleaseClothState()
{
	if( panelId > 0 )
	{
		R_ClothUnregisterPanel( panelId );
		panelId = 0;
	}
	hasLastTransform = false;
	lastCapsuleCount = 0;
	FreeModelDef();
	if( clothModel != NULL )
	{
		renderEntity.hModel = NULL;
		renderModelManager->FreeModel( clothModel );
		clothModel = NULL;
	}
}

bool idFuncCloth::BuildFromCaptureRecord( const gxClothBrush_t& rec )
{
	ReleaseClothState();

	if( rec.refused || rec.m < 2 || rec.n < 2 || rec.m * rec.n > GX_CLOTH_MAX_GRID_VERTS )
	{
		renderEntity.hModel = NULL;
		UpdateVisuals();
		return false;
	}

	const int cols = rec.m;
	const int rows = rec.n;
	const int vCount = cols * rows;

	idList<bool> pinned;
	pinned.SetNum( vCount );
	for( int i = 0; i < vCount; i++ )
	{
		pinned[i] = false;
	}
	for( int k = 0; k < rec.pinnedVerts.Num(); k++ )
	{
		const int idx = rec.pinnedVerts[k];
		if( idx >= 0 && idx < vCount )
		{
			pinned[idx] = true;
		}
	}

	gxClothPanelDesc_t desc = {};
	desc.ordinal = rec.ordinal;
	desc.entityNumber = entityNumber;
	desc.cols = cols;
	desc.rows = rows;
	desc.hasBackSide = rec.hasBackSide;
	desc.origin = GetPhysics()->GetOrigin();
	desc.axis = GetPhysics()->GetAxis();
	desc.rootLocal = rec.rootLocal;
	desc.envelopeR = rec.envelopeR;
	desc.envelopeB = rec.envelopeB;
	desc.bendCompliance = rec.bend;
	desc.windWorld = rec.wind;
	desc.localRestBounds.Clear();

	for( int j = 0; j < rows; j++ )
	{
		const float bf = ( float )j / ( float )( rows - 1 );
		const idVec3 leftP = Lerp( rec.corner[0], rec.corner[2], bf );
		const idVec3 rightP = Lerp( rec.corner[1], rec.corner[3], bf );
		const idVec2 leftF = Lerp( rec.uvCorner[0][0], rec.uvCorner[0][2], bf );
		const idVec2 rightF = Lerp( rec.uvCorner[0][1], rec.uvCorner[0][3], bf );
		const idVec2 leftB = Lerp( rec.uvCorner[1][0], rec.uvCorner[1][2], bf );
		const idVec2 rightB = Lerp( rec.uvCorner[1][1], rec.uvCorner[1][3], bf );
		for( int i = 0; i < cols; i++ )
		{
			const float af = ( float )i / ( float )( cols - 1 );
			const int idx = j * cols + i;
			desc.verts[idx].posLocal = Lerp( leftP, rightP, af );
			desc.verts[idx].uvFront = Lerp( leftF, rightF, af );
			desc.verts[idx].uvBack = Lerp( leftB, rightB, af );
			desc.localRestBounds.AddPoint( desc.verts[idx].posLocal );
		}
	}

	float vertArea[GX_CLOTH_MAX_GRID_VERTS] = {};
	for( int j = 0; j < rows - 1; j++ )
	{
		for( int i = 0; i < cols - 1; i++ )
		{
			const int a = j * cols + i;
			const int b = a + 1;
			const int c = a + cols;
			const int d = c + 1;
			const idVec3& pa = desc.verts[a].posLocal;
			const idVec3& pb = desc.verts[b].posLocal;
			const idVec3& pc = desc.verts[c].posLocal;
			const idVec3& pd = desc.verts[d].posLocal;
			const float qa = 0.25f * ( ( pb - pa ).Cross( pd - pa ).Length() + ( pd - pa ).Cross( pc - pa ).Length() ) * 0.5f;
			vertArea[a] += qa;
			vertArea[b] += qa;
			vertArea[c] += qa;
			vertArea[d] += qa;
		}
	}

	for( int k = 0; k < vCount; k++ )
	{
		if( pinned[k] || vertArea[k] <= 1e-6f )
		{
			desc.verts[k].invMass = 0.0f;
		}
		else
		{
			desc.verts[k].invMass = 1.0f / ( rec.density * vertArea[k] );
		}
	}

	rootLocal = rec.rootLocal;
	envelopeR = rec.envelopeR;
	panelId = R_ClothRegisterPanel( desc );
	if( panelId == 0 )
	{
		common->Warning( "func_cloth '%s': exceeded %d GX1 panel budget; staying REST", GetName(), GX_CLOTH_MAX_REGISTERED );
	}
	else
	{
		lastPushedOrigin = desc.origin;
		lastPushedAxis = desc.axis;
		hasLastTransform = true;
		lastCapsuleCount = 0;
	}

	clothModel = renderModelManager->AllocModel();
	clothModel->InitEmpty( va( "_gxcloth_%s_%d", GetName(), entityNumber ) );

	const idBounds renderBounds = ( panelId > 0 )
								  ? idBounds( rootLocal - idVec3( envelopeR, envelopeR, envelopeR ),
											  rootLocal + idVec3( envelopeR, envelopeR, envelopeR ) )
								  : desc.localRestBounds;

	const int numIndexes = ( cols - 1 ) * ( rows - 1 ) * 6;
	auto buildSurface = [&]( int surfId, const idMaterial* mat, bool isBack )
	{
		srfTriangles_t* tri = clothModel->AllocSurfaceTriangles( vCount, numIndexes );
		tri->numVerts = vCount;
		tri->numIndexes = numIndexes;
		const idVec3 baseN = isBack ? -rec.normal : rec.normal;
		for( int j = 0; j < rows; j++ )
		{
			for( int i = 0; i < cols; i++ )
			{
				const int v = j * cols + i;
				idDrawVert& dv = tri->verts[v];
				dv.Clear();
				dv.xyz = desc.verts[v].posLocal;
				dv.SetTexCoord( isBack ? desc.verts[v].uvBack : desc.verts[v].uvFront );
				dv.SetNormal( baseN );
				dv.color[0] = dv.color[1] = dv.color[2] = dv.color[3] = 255;

				const int iL = ( i > 0 ) ? ( i - 1 ) : i;
				const int iR = ( i + 1 < cols ) ? ( i + 1 ) : i;
				const int jU = ( j > 0 ) ? ( j - 1 ) : j;
				const int jD = ( j + 1 < rows ) ? ( j + 1 ) : j;
				const idVec3 dPi = desc.verts[j * cols + iR].posLocal - desc.verts[j * cols + iL].posLocal;
				const idVec3 dPj = desc.verts[jD * cols + i].posLocal - desc.verts[jU * cols + i].posLocal;
				const idVec2 duvi = ( isBack ? desc.verts[j * cols + iR].uvBack : desc.verts[j * cols + iR].uvFront ) -
									( isBack ? desc.verts[j * cols + iL].uvBack : desc.verts[j * cols + iL].uvFront );
				const idVec2 duvj = ( isBack ? desc.verts[jD * cols + i].uvBack : desc.verts[jD * cols + i].uvFront ) -
									( isBack ? desc.verts[jU * cols + i].uvBack : desc.verts[jU * cols + i].uvFront );
				const float det = duvi.x * duvj.y - duvi.y * duvj.x;
				idVec3 tang = ( idMath::Fabs( det ) > 1e-8f )
							  ? ( ( dPi * duvj.y - dPj * duvi.y ) * ( 1.0f / det ) )
							  : dPi;
				tang -= baseN * ( baseN * tang );
				if( tang.Normalize() <= 1e-6f )
				{
					tang = dPi;
					tang.Normalize();
				}
				const idVec3 bitang = ( idMath::Fabs( det ) > 1e-8f )
									  ? ( ( dPj * duvi.x - dPi * duvj.x ) * ( 1.0f / det ) )
									  : dPj;
				dv.SetTangent( tang );
				dv.SetBiTangentSign( ( baseN.Cross( tang ) * bitang ) < 0.0f ? -1.0f : 1.0f );
			}
		}

		int idxOut = 0;
		for( int j = 0; j < rows - 1; j++ )
		{
			for( int i = 0; i < cols - 1; i++ )
			{
				const triIndex_t a = ( triIndex_t )( j * cols + i );
				const triIndex_t b = a + 1;
				const triIndex_t c = a + ( triIndex_t )cols;
				const triIndex_t d = c + 1;
				if( !isBack )
				{
					tri->indexes[idxOut++] = a;
					tri->indexes[idxOut++] = b;
					tri->indexes[idxOut++] = d;
					tri->indexes[idxOut++] = a;
					tri->indexes[idxOut++] = d;
					tri->indexes[idxOut++] = c;
				}
				else
				{
					tri->indexes[idxOut++] = a;
					tri->indexes[idxOut++] = d;
					tri->indexes[idxOut++] = b;
					tri->indexes[idxOut++] = a;
					tri->indexes[idxOut++] = c;
					tri->indexes[idxOut++] = d;
				}
			}
		}

		tri->bounds = renderBounds;
		tri->tangentsCalculated = true;

		modelSurface_t surf = {};
		surf.id = surfId;
		surf.shader = mat;
		surf.geometry = tri;
		clothModel->AddSurface( surf );
	};

	const idMaterial* matFront = declManager->FindMaterial( rec.matFront );
	buildSurface( 0, matFront, false );
	if( rec.hasBackSide )
	{
		const idMaterial* matBack = declManager->FindMaterial( rec.matBack );
		buildSurface( 1, matBack, true );
	}

	renderEntity.hModel = clothModel;
	renderEntity.bounds = renderBounds;
	if( panelId > 0 )
	{
		renderEntity.entityFlags |= RE_FLAG_GPU_CLOTH;
		R_ClothSetPanelHidden( panelId, IsHidden() );
	}
	renderEntity.skipMotionBlur = true;
	UpdateVisuals();
	BecomeActive( TH_THINK );
	return true;
}

void idFuncCloth::Spawn()
{
	GetPhysics()->SetClipModel( NULL, 1.0f );
	SetSkipReplication( true );

	authoredOrigin = GetPhysics()->GetOrigin();
	authoredAxis = GetPhysics()->GetAxis();

	const gxClothBrush_t* rec = gameLocal.FindClothBrush( GetName() );
	if( rec == NULL || rec->refused )
	{
		renderEntity.hModel = NULL;
		UpdateVisuals();
		return;
	}

	BuildFromCaptureRecord( *rec );
}

void idFuncCloth::Save( idSaveGame* savefile ) const
{
	// GX1-2 section 4.7 / I8: 0 incremental save bytes
	( void )savefile;
}

void idFuncCloth::Restore( idRestoreGame* savefile )
{
	// GX1-2 section 4.7: rebuild rest model cleanly from captured map record
	( void )savefile;
	panelId = 0;
	clothModel = NULL;
	hasLastTransform = false;
	lastCapsuleCount = 0;
	authoredOrigin = GetPhysics()->GetOrigin();
	authoredAxis = GetPhysics()->GetAxis();

	const gxClothBrush_t* rec = gameLocal.FindClothBrush( GetName() );
	if( rec == NULL || rec->refused )
	{
		FreeModelDef();
		renderEntity.hModel = NULL;
		UpdateVisuals();
		return;
	}
	BuildFromCaptureRecord( *rec );
}

void idFuncCloth::PostBind()
{
	idEntity* master = GetBindMaster();
	if( master != NULL )
	{
		const idTypeInfo* t = master->GetType();
		const bool managed = t != NULL && !master->IsType( idPlayer::Type ) && !master->IsType( idItemTeam::Type ) &&
			( master->IsType( idActor::Type ) || master->IsType( idAFEntity_Base::Type ) || master->IsType( idMoveable::Type ) ||
			  master->IsType( idItem::Type ) || master->IsType( idProjectile::Type ) || master->IsType( idDebris::Type ) );
		if( managed )
		{
			gameLocal.Warning( "func_cloth '%s': bind to managed entity '%s' (%s) refused; staying unbound",
							   GetName(), master->GetName(), t->classname );
			Unbind();
			SetOrigin( authoredOrigin );
			SetAxis( authoredAxis );
			UpdateVisuals();
		}
	}
}

void idFuncCloth::Hide()
{
	idEntity::Hide();
	if( panelId > 0 )
	{
		R_ClothSetPanelHidden( panelId, true );
	}
}

void idFuncCloth::Show()
{
	idEntity::Show();
	if( panelId > 0 )
	{
		R_ClothSetPanelHidden( panelId, false );
	}
}

void idFuncCloth::UpdateNearbyCapsules()
{
	if( panelId <= 0 || IsHidden() )
	{
		return;
	}

	const idVec3 rootWorld = renderEntity.origin + renderEntity.axis * rootLocal;
	const float maxRange = envelopeR + 64.0f;
	const float maxRangeSqr = maxRange * maxRange;

	gxClothCapsule_t outCaps[GX_CLOTH_MAX_CAPSULES] = {};
	float outDistSqr[GX_CLOTH_MAX_CAPSULES] = {};
	int emitCount = 0;

	const idVec3 radiusVec( maxRange, maxRange, maxRange );
	const idBounds queryBounds( rootWorld - radiusVec, rootWorld + radiusVec );
	idScratchScope scratch( "idFuncCloth::UpdateNearbyCapsules" );
	idEntity** entList = scratch.Alloc< idEntity* >( MAX_GENTITIES );
	const int count = gameLocal.clip.EntitiesTouchingBounds( queryBounds, CONTENTS_BODY, entList, MAX_GENTITIES );
	scratch.Trim( entList, count );
	for( int i = 0; i < count; i++ )
	{
		idEntity* ent = entList[i];
		if( ent == NULL || ent->IsHidden() || !ent->IsType( idActor::Type ) )
		{
			continue;
		}
		idActor* actor = static_cast<idActor*>( ent );
		if( actor->health <= 0 )
		{
			continue;
		}
		const idBounds absBounds = actor->GetPhysics()->GetAbsBounds();
		const idVec3 size = absBounds[1] - absBounds[0];
		const float radius = idMath::ClampFloat( 8.0f, 32.0f, 0.5f * Min( size.x, size.y ) );
		const idVec3 center = actor->GetPhysics()->GetOrigin();
		const float dSqr = ( center - rootWorld ).LengthSqr();
		if( dSqr > maxRangeSqr )
		{
			continue;
		}
		if( emitCount == GX_CLOTH_MAX_CAPSULES && dSqr >= outDistSqr[GX_CLOTH_MAX_CAPSULES - 1] )
		{
			continue;
		}

		gxClothCapsule_t cap;
		cap.radius = radius;
		const float lowZ = absBounds[0].z + radius;
		const float highZ = Max( lowZ, absBounds[1].z - radius );
		cap.aWorld.Set( 0.5f * ( absBounds[0].x + absBounds[1].x ), 0.5f * ( absBounds[0].y + absBounds[1].y ), lowZ );
		cap.bWorld.Set( cap.aWorld.x, cap.aWorld.y, highZ );

		int insertAt = emitCount;
		if( insertAt < GX_CLOTH_MAX_CAPSULES )
		{
			emitCount++;
		}
		else
		{
			insertAt = GX_CLOTH_MAX_CAPSULES - 1;
		}
		while( insertAt > 0 && dSqr < outDistSqr[insertAt - 1] )
		{
			outCaps[insertAt] = outCaps[insertAt - 1];
			outDistSqr[insertAt] = outDistSqr[insertAt - 1];
			insertAt--;
		}
		outCaps[insertAt] = cap;
		outDistSqr[insertAt] = dSqr;
	}

	if( emitCount > 0 || lastCapsuleCount > 0 )
	{
		R_ClothUpdateCapsules( panelId, outCaps, emitCount );
		lastCapsuleCount = emitCount;
	}
}

void idFuncCloth::Think()
{
	idEntity::Think();
	Present();

	if( panelId <= 0 || cvarSystem->GetCVarInteger( "r_clothQuality" ) <= 0 )
	{
		return;
	}

	if( !hasLastTransform || renderEntity.origin != lastPushedOrigin || renderEntity.axis != lastPushedAxis )
	{
		R_ClothUpdatePanelTransform( panelId, renderEntity.origin, renderEntity.axis, false );
		lastPushedOrigin = renderEntity.origin;
		lastPushedAxis = renderEntity.axis;
		hasLastTransform = true;
	}

	if( !IsHidden() && R_ClothIsPanelAdmitted( panelId ) )
	{
		UpdateNearbyCapsules();
	}
}
