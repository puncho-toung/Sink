/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014 Robert Beckebans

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
#include <sys/DeviceManager.h>
#include "ShadowCache_local.h"

//puncho - R5: the default is 2, it was 0; on an outdoor map the shadow pass was 27 of the back end's 30 ms without the cache
idCVar r_shadowCache( "r_shadowCache", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "shadow cache: 0 = off ( today's path ), 1 = the primary sun's cascades use a map-anchored snapped window of constant size, 2 = also the frontend's snapshot, the atlas plan, the per-side caster cull, and static casters drawn through the cache images ( kept between frames with r_shadowCacheReuse 1 )", 0, 2 );
idCVar r_shadowCacheLog( "r_shadowCacheLog", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "1 = print the primary sun's cascade windows of the main view whenever one changes, and the shadow cache's counters every 64 frames; 2 = also one line per local light of the view with those counters", 0, 2 );
idCVar r_shadowCacheSize( "r_shadowCacheSize", "4096", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "side of the shadow cache atlas in texels: 8192, or 4096 for any other value; read when the cache images are created", 4096, 8192 );

idCVar r_shadowCacheReuse( "r_shadowCacheReuse", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "with r_shadowCache 2: 1 = a local light's static shadow maps are drawn once and kept until something in them changes, 0 = every static map is drawn again every frame ( the comparison image for the cache )" );
idCVar r_shadowCacheStaticFrames( "r_shadowCacheStaticFrames", "300", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "frames an entity must go unchanged before its shadow is drawn into a static shadow map", 1, 100000 );
idCVar r_shadowCacheBudget( "r_shadowCacheBudget", "10000", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "what the static shadow maps built in one frame for lights that wait for them may cost: per side of a light, 100 plus the cells of cache atlas ( 128 x 128 texels ) times the casters drawn into them, so a point light at 256 with 35 casters costs 1440; the first build of a frame is never refused; maps a change made stale are rebuilt at once and do not count", 1, 100000000 );
idCVar r_shadowCacheFlush( "r_shadowCacheFlush", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "set to 1 to throw every cached shadow map and its place away once; the engine sets it back to 0" );
idCVar r_shadowCacheDebug( "r_shadowCacheDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "S5: where the shadow cache's texels came from: 1 = the primary sun's cascade maps as stored, in panels at the bottom of the screen ( their depth in red; on D3D12 a grey panel ), the places drawn in the last views coloured ( blue a build in full, yellow a strip, green a repair, a magenta frame an addition, cyan a heal; a white cross at the window's first texel ), 2 = also the cache atlas of the local lights while r_shadowCache is 2 ( this frame's reused maps framed green )", 0, 2 );
idCVar r_shadowCacheInstancedCopy( "r_shadowCacheInstancedCopy", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "batch shadow-cache tile copies into instanced draws per source texture and use a depth-only triangle clear" );
idCVar r_shadowCacheResetOnReload( "r_shadowCacheResetOnReload", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "reset shadow cache state and sun windows on same-map reload (worldSerial)" );
idCVar r_shadowCacheDirectSample( "r_shadowCacheDirectSample", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Sample static cached local shadow maps directly from _shadowCacheAtlas when a face has no active casters" );
idCVar r_shadowCacheS2Cull( "r_shadowCacheS2Cull", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Frustum-cull off-frustum faces of cached omni lights from dynamic atlas placement and copies (static cache builds stay complete)" );
idCVar r_shadowTileClamp( "r_shadowTileClamp", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Clamp shadow PCF taps inside each shadow atlas tile to prevent cross-tile bleed" );

extern idCVar r_useAreasConnectedForShadowCulling;		// tr_frontend_addlights.cpp
extern idCVar r_forceShadowMapsOnAlphaTestedSurfaces;	// tr_frontend_addmodels.cpp
extern idCVar r_shadowFaceFrustumCull;					// RenderSystem_init.cpp

// WP-RR6 (R-15a): shared S2 cube-face frustum setup & allocation mask (frontend atlas planner + backend ShadowAtlasPass)
void R_ShadowSetupS2Frustum( const viewDef_t* viewDef, float shadowMapFrustumFOV, idPlane outPlanes[5], float& outFaceTan )
{
	idPlane relFrustum[6];
	idRenderMatrix::GetFrustumPlanes( relFrustum, viewDef->worldSpace.unjitteredMVP, false, true );
	for( int p = 0; p < 4; p++ )
	{
		outPlanes[p] = relFrustum[p];
	}
	const idVec3 relViewOrg(
		( float )( ( double )viewDef->renderView.vieworg.x - viewDef->renderOrigin.x ),
		( float )( ( double )viewDef->renderView.vieworg.y - viewDef->renderOrigin.y ),
		( float )( ( double )viewDef->renderView.vieworg.z - viewDef->renderOrigin.z ) );
	idVec3 viewFwd = viewDef->renderView.viewaxis[0];
	viewFwd.Normalize();
	outPlanes[4].SetNormal( viewFwd );
	outPlanes[4].FitThroughPoint( relViewOrg );
	outFaceTan = Max( 1.0f, idMath::Tan( DEG2RAD( Min( shadowMapFrustumFOV, 170.0f ) * 0.5f ) ) ) * 1.05f;
}

// S2: returns bitmask of active cube faces whose conservative camera-space pyramid intersects the 5-plane
// camera frustum (Left, Right, Bottom, Top, + camera eye plane with >= -pad tolerance).
byte R_ShadowComputeAllocatedSides( const viewLight_t* vLight, const idPlane planes[5],
									float faceTan, float pad, byte activeMask )
{
	if( activeMask == 0 )
	{
		return 0;
	}
	idBounds lightRelBounds;
	idRenderMatrix::ProjectedBounds( lightRelBounds, vLight->inverseBaseLightProject, bounds_zeroOneCube, false );
	const idBounds expandedBounds = lightRelBounds.Expand( pad );
	const idVec3& lightOrg = vLight->globalLightOrigin;

	byte allocMask = 0;
	for( int s = 0; s < 6; s++ )
	{
		const byte bit = ( byte )( 1u << s );
		if( ( activeMask & bit ) == 0 )
		{
			continue;
		}
		const int axis = s >> 1;
		const bool neg = ( s & 1 ) != 0;
		const int u = ( axis + 1 ) % 3;
		const int v = ( axis + 2 ) % 3;
		const float r_s = neg ? ( lightOrg[axis] - lightRelBounds[0][axis] ) : ( lightRelBounds[1][axis] - lightOrg[axis] );
		const float d = Max( r_s, 0.0f ) + pad;
		const float spread = d * faceTan;

		idVec3 verts[5];
		verts[0] = lightOrg;
		for( int k = 1; k <= 4; k++ )
		{
			verts[k] = lightOrg;
			verts[k][axis] += neg ? -d : d;
			verts[k][u] += ( ( k & 1 ) != 0 ) ? spread : -spread;
			verts[k][v] += ( ( k & 2 ) != 0 ) ? spread : -spread;
		}

		bool culled = false;
		for( int p = 0; p < 5; p++ )
		{
			if( planes[p].Distance( verts[0] ) < -pad
				&& planes[p].Distance( verts[1] ) < -pad
				&& planes[p].Distance( verts[2] ) < -pad
				&& planes[p].Distance( verts[3] ) < -pad
				&& planes[p].Distance( verts[4] ) < -pad )
			{
				culled = true;
				break;
			}
		}
		if( culled )
		{
			continue;
		}

		idBounds faceBox;
		faceBox.Clear();
		for( int k = 0; k < 5; k++ )
		{
			faceBox.AddPoint( verts[k] );
		}
		faceBox.IntersectSelf( expandedBounds );
		if( faceBox[0].x > faceBox[1].x || faceBox[0].y > faceBox[1].y || faceBox[0].z > faceBox[1].z )
		{
			continue;
		}
		for( int p = 0; p < 5; p++ )
		{
			const idVec3 pMax(
				( planes[p][0] >= 0.0f ) ? faceBox[1][0] : faceBox[0][0],
				( planes[p][1] >= 0.0f ) ? faceBox[1][1] : faceBox[0][1],
				( planes[p][2] >= 0.0f ) ? faceBox[1][2] : faceBox[0][2] );
			if( planes[p].Distance( pMax ) < -pad )
			{
				culled = true;
				break;
			}
		}
		if( !culled )
		{
			allocMask |= bit;
		}
	}
	return allocMask;
}

/*
==========================================================================================

The light frame, the window and the slice

==========================================================================================
*/

// The light frame of a directional cache: a rotation and nothing else, a pure function of the light's direction, so that
// every frame and every cascade agree on one texel grid anchored to the world. A sun that has not moved must produce a
// bit-identical direction every frame, or the grid moves and every cached texel is invalid.
// The grid runs along the shadow map's own columns and rows. With a view built by idRenderMatrix::CreateViewMatrix from
// 'axis' (view x = -axis[1], view y = axis[2]) and a target whose row 0 is NDC y = +1 (D3D12, and Vulkan through NVRHI's
// flipped viewport), columns grow along -axis[1] and rows along -axis[2]. Keeping the grid in target space makes every
// shift, rect and wrap below plain integer arithmetic on target texels, with no mirror to remember.
struct shadowLightFrame_t
{
	idVec3			axis[3];		// the rotation the light view is built from; axis[0] is the light's travel direction
	idVec3			gridX;			// world direction in which shadow-map columns grow
	idVec3			gridY;			// world direction in which shadow-map rows grow
};

static void R_ShadowCacheLightFrame( const idVec3& lightTravelDir, shadowLightFrame_t& frame )
{
	const idMat3 m = lightTravelDir.ToMat3();	// expects a unit vector; the same input always gives the same basis
	frame.axis[0] = m[0];
	frame.axis[1] = m[1];
	frame.axis[2] = m[2];
	frame.gridX = -m[1];
	frame.gridY = -m[2];
}

// A res x res window of the light frame's world-anchored texel grid. The origin is an integer: the grid texel under the
// window's column 0 and row 0. Two windows of the same cache differ by whole texels by construction, so a scroll is an
// integer shift, never a resample.
struct shadowCacheWindow_t
{
	int64			originX;
	int64			originY;
	double			texelWorld;		// world units per texel: constant for the life of the cache
	int				res;			// texels per side
};

// Light-frame coordinate of a world point along one axis, in double: in float the sub-texel part is lost far from the
// world origin, and the grid stops lining up from frame to frame.
static double R_ShadowCacheLightCoord( const idVec3& axis, const idVec3& p )
{
	return ( double )p.x * ( double )axis.x + ( double )p.y * ( double )axis.y + ( double )p.z * ( double )axis.z;
}

// Centre a window on light-frame coordinates ( gx, gy ), in whole texels. The floor puts the window's centre up to one
// texel before ( gx, gy ), never after it.
static void R_ShadowCacheSnapWindowAt( double gx, double gy, double texelWorld, int res, shadowCacheWindow_t& out )
{
	out.originX = ( int64 )floor( gx / texelWorld ) - res / 2;
	out.originY = ( int64 )floor( gy / texelWorld ) - res / 2;
	out.texelWorld = texelWorld;
	out.res = res;
}

// The window's extent along gridX and gridY, for building its orthographic projection.
static void R_ShadowCacheWindowExtent( const shadowCacheWindow_t& win, double& minX, double& maxX, double& minY, double& maxY )
{
	minX = ( double )win.originX * win.texelWorld;
	maxX = ( double )( win.originX + win.res ) * win.texelWorld;
	minY = ( double )win.originY * win.texelWorld;
	maxY = ( double )( win.originY + win.res ) * win.texelWorld;
}

// A slice of a perspective view, in the view's own terms: its near and far distances and the tangents of its four
// side planes ( -tanHalfX, tanHalfX, -tanHalfY, tanHalfY for a centred view; an off-centre projection shifts them).
struct shadowCacheSlice_t
{
	double			zNear;
	double			zFar;
	double			tanLeft;
	double			tanRight;
	double			tanBottom;
	double			tanTop;
};

// The slice's diameter: the greatest distance between two of its corners. It depends on the slice alone - not on
// where the camera is or where it looks - so a window sized from it keeps one size while the camera moves and turns.
// Compute it from these numbers, never from corners transformed by this frame's camera, whose rounding changes the
// size, and with it the grid, every frame.
static double R_ShadowCacheSliceDiameter( const shadowCacheSlice_t& s )
{
	double c[8][3];
	for( int i = 0; i < 8; i++ )
	{
		const double z = ( i & 4 ) ? s.zFar : s.zNear;
		c[i][0] = z * ( ( i & 1 ) ? s.tanRight : s.tanLeft );
		c[i][1] = z * ( ( i & 2 ) ? s.tanTop : s.tanBottom );
		c[i][2] = z;
	}
	double best = 0.0;
	for( int i = 0; i < 8; i++ )
	{
		for( int j = i + 1; j < 8; j++ )
		{
			const double dx = c[i][0] - c[j][0];
			const double dy = c[i][1] - c[j][1];
			const double dz = c[i][2] - c[j][2];
			best = Max( best, dx * dx + dy * dy + dz * dz );
		}
	}
	return sqrt( best );
}

// World units per texel of a res x res window that holds the whole slice wherever it lies on the grid, with
// 'marginTexels' to spare on every side (for filter taps that reach past a sampled point). The slice's extent along
// the grid is at most its diameter, and the snap puts the window's centre up to a texel off the slice's: so the window
// needs the diameter, one texel on each side, and the margins.
static double R_ShadowCacheTexelWorld( double diameter, int res, int marginTexels )
{
	return diameter / ( double )( res - 2 - 2 * marginTexels );
}

// Corner i of the slice in world space, in double, in the order idRenderMatrix::GetFrustumCorners uses: x from bit 0,
// y from bit 1, near or far from bit 2. The view axis is Doom's: [0] forward, [1] left, [2] up; the slice's x runs to
// the right. Built from the camera's origin and axis directly: the inverse of a view-projection matrix in float loses
// about a thousandth of the slice's size far from the world origin.
static void R_ShadowCacheSliceCorner( const shadowCacheSlice_t& s, const idVec3& viewOrigin, const idMat3& viewAxis, int i, double out[3] )
{
	const double z = ( i & 4 ) ? s.zFar : s.zNear;
	const double x = z * ( ( i & 1 ) ? s.tanRight : s.tanLeft );
	const double y = z * ( ( i & 2 ) ? s.tanTop : s.tanBottom );
	for( int k = 0; k < 3; k++ )
	{
		out[k] = ( double )viewOrigin[k] + z * ( double )viewAxis[0][k] - x * ( double )viewAxis[1][k] + y * ( double )viewAxis[2][k];
	}
}

// S4c: the extent of a slice along gridX ( [0] ) and gridY ( [1] ), in double: the box of its eight corners on the grid.
static void R_ShadowCacheSliceExtent( const shadowLightFrame_t& frame, const shadowCacheSlice_t& s, const idVec3& viewOrigin, const idMat3& viewAxis,
									  double lo[2], double hi[2] )
{
	lo[0] = 1e300;
	lo[1] = 1e300;
	hi[0] = -1e300;
	hi[1] = -1e300;
	for( int i = 0; i < 8; i++ )
	{
		double p[3];
		R_ShadowCacheSliceCorner( s, viewOrigin, viewAxis, i, p );
		const double g[2] =
		{
			frame.gridX.x * p[0] + frame.gridX.y * p[1] + frame.gridX.z * p[2],
			frame.gridY.x * p[0] + frame.gridY.y * p[1] + frame.gridY.z * p[2]
		};
		for( int k = 0; k < 2; k++ )
		{
			lo[k] = Min( lo[k], g[k] );
			hi[k] = Max( hi[k], g[k] );
		}
	}
}

// Centre a cascade's window on the middle of its slice's extent along the grid ( R_ShadowCacheSliceExtent ): not on the
// average of the corners, which lies off the middle of a slice seen at an angle.
static void R_ShadowCacheSliceWindow( const double lo[2], const double hi[2], double texelWorld, int res, shadowCacheWindow_t& out )
{
	R_ShadowCacheSnapWindowAt( 0.5 * ( lo[0] + hi[0] ), 0.5 * ( lo[1] + hi[1] ), texelWorld, res, out );
}

/*
==========================================================================================

S4: toroidal storage of the cascades ( 08 section 6, 01 section 5 )

A cascade map holds world-grid texel g at physical texel ( g - base ) mod res, where base is the
window's origin when the map was last drawn in full. The window moves by changing which physical
texel is logical texel 0: no data moves, and only the strips the window gained are cleared and
drawn. A build in full sets base to the window's origin, so such a map has no wrap and is drawn as
before S4. The depth range is fixed to the light volume ( D16 ), so a scroll moves nothing along
the light. res is a power of two ( shadowMapResolutions ). The frontend and the backend both call
these: both halves of the cache live in this file.

==========================================================================================
*/

// The texels of the current window that the previous window did not hold, after the window moved by ( dx, dy ) texels:
// texel ( x, y ) of the current window holds what texel ( x + dx, y + dy ) of the previous one held. The columns that
// came in on one side, and the rows that came in on one side between them: one or two rects, which do not overlap.
// Every static caster that overlaps a strip is drawn into it, not only those new to the window ( 01 section 5: a caster
// that straddled the old window's edge has texels in the strip too ). The caller keeps |dx| and |dy| below res.
int R_ShadowCacheExposedRects( int dx, int dy, int res, shadowCacheRect_t rects[2] )
{
	// the part of the current window that the previous one covered
	const int keepX0 = Max( 0, -dx );
	const int keepX1 = Min( res, res - dx );
	const int keepY0 = Max( 0, -dy );
	const int keepY1 = Min( res, res - dy );
	int num = 0;
	if( keepX0 >= keepX1 || keepY0 >= keepY1 )
	{
		rects[num++] = { 0, 0, res, res };
		return num;
	}
	if( keepX0 > 0 )
	{
		rects[num++] = { 0, 0, keepX0, res };
	}
	else if( keepX1 < res )
	{
		rects[num++] = { keepX1, 0, res, res };
	}
	if( keepY0 > 0 )
	{
		rects[num++] = { keepX0, 0, keepX1, keepY0 };
	}
	else if( keepY1 < res )
	{
		rects[num++] = { keepX0, keepY1, keepX1, res };
	}
	return num;
}

// Split a rect of the window into the 1, 2 or 4 physical pieces it occupies. Logical x maps to physical x + wrapX below
// res - wrapX and to x + wrapX - res from there on; the same in y. Draw each piece with the window's own projection, a
// res x res viewport whose corner is at ( viewportX, viewportY ), and the piece as the scissor: set the two apart, since
// a viewport may reach past the map or start at a negative offset and a scissor may not.
int R_ShadowCacheToroidalRects( int wrapX, int wrapY, int res, const shadowCacheRect_t& logical, shadowCacheToroidalRect_t out[4] )
{
	const int splitX = Max( logical.x0, Min( logical.x1, res - wrapX ) );
	const int splitY = Max( logical.y0, Min( logical.y1, res - wrapY ) );
	const int xs[3] = { logical.x0, splitX, logical.x1 };
	const int ys[3] = { logical.y0, splitY, logical.y1 };
	int num = 0;
	for( int j = 0; j < 2; j++ )
	{
		for( int i = 0; i < 2; i++ )
		{
			if( xs[i] >= xs[i + 1] || ys[j] >= ys[j + 1] )
			{
				continue;
			}
			const int offX = ( i == 0 ) ? wrapX : wrapX - res;
			const int offY = ( j == 0 ) ? wrapY : wrapY - res;
			shadowCacheToroidalRect_t& piece = out[num++];
			piece.physical.x0 = xs[i] + offX;
			piece.physical.x1 = xs[i + 1] + offX;
			piece.physical.y0 = ys[j] + offY;
			piece.physical.y1 = ys[j + 1] + offY;
			piece.viewportX = offX;
			piece.viewportY = offY;
		}
	}
	return num;
}

/*
==========================================================================================

S5: repairs of the cascades ( 08 section 7 )

A static caster that moves, changes or is removed leaves its old depth in every cascade map it was
drawn into, and depth cannot be un-drawn. The decide pass clears the texels its OLD bounds can have
covered, in the window the map holds after this frame's move ( the backend repairs the map as this
frame's copy reads it ), and draws again every static caster that reaches them: the strip rule, with
the same rectangles and bits as the strips. A caster that comes to rest is added without a clear.

==========================================================================================
*/

// The texels of a window that a box in its light view ( lo..hi along the view's x and y ) can have written: columns from 'left'
// along x, rows DOWN from 'top' along y, 'texelX' and 'texelY' the size of a texel, two texels wider on every side ( as the strip
// rule ) and one more on the far side for the half-open edge, clipped to the window's res texels. False when it misses the window.
// The bounds' own texels already hold every texel a caster inside them can write; the margin is against float rounding of the
// light-view boxes ( at most 0.27 texel at 120,000 units from the origin, about 0.01 at a cascade 0 texel: O1-7 ).
static bool R_ShadowCacheTexelRect( const double lo[2], const double hi[2], double left, double top, double texelX, double texelY, int res, shadowCacheRect_t& out )
{
	const double x0 = floor( ( lo[0] - left ) / texelX ) - 2.0;
	const double x1 = floor( ( hi[0] - left ) / texelX ) + 3.0;
	const double y0 = floor( ( top - hi[1] ) / texelY ) - 2.0;
	const double y1 = floor( ( top - lo[1] ) / texelY ) + 3.0;
	// clamped before the conversion: a box far outside the window gives numbers no int holds
	out.x0 = ( int )Min( Max( x0, 0.0 ), ( double )res );
	out.x1 = ( int )Min( Max( x1, 0.0 ), ( double )res );
	out.y0 = ( int )Min( Max( y0, 0.0 ), ( double )res );
	out.y1 = ( int )Min( Max( y1, 0.0 ), ( double )res );
	return out.x0 < out.x1 && out.y0 < out.y1;
}

// The texels of cascade 'c' that a caster inside the absolute world bounds 'b' can have written, in the window's logical texels
// ( R_ShadowCacheTexelRect ). The light view sits at scv.sunViewOrigin, relative to the render origin; its x runs along -axis[1]
// and its y along axis[2] ( idRenderMatrix::CreateViewMatrix, as R_ShadowCacheCasterBits has it ). In double: the bounds are absolute.
bool R_ShadowCacheFootprint( const shadowCacheView_t& scv, const shadowCacheCascade_t& c, const idVec3d& renderOrigin, const idBounds& b, shadowCacheRect_t& out )
{
	double lo[2] = { 1e300, 1e300 };
	double hi[2] = { -1e300, -1e300 };
	for( int j = 0; j < 8; j++ )
	{
		const double p[3] =
		{
			( double )b[j & 1].x - renderOrigin.x - ( double )scv.sunViewOrigin.x,
			( double )b[( j >> 1 ) & 1].y - renderOrigin.y - ( double )scv.sunViewOrigin.y,
			( double )b[( j >> 2 ) & 1].z - renderOrigin.z - ( double )scv.sunViewOrigin.z
		};
		const double v[2] =
		{
			-( p[0] * ( double )scv.sunAxis[1].x + p[1] * ( double )scv.sunAxis[1].y + p[2] * ( double )scv.sunAxis[1].z ),
			p[0] * ( double )scv.sunAxis[2].x + p[1] * ( double )scv.sunAxis[2].y + p[2] * ( double )scv.sunAxis[2].z
		};
		for( int k = 0; k < 2; k++ )
		{
			lo[k] = Min( lo[k], v[k] );
			hi[k] = Max( hi[k], v[k] );
		}
	}
	return R_ShadowCacheTexelRect( lo, hi, c.left, c.top, ( c.right - c.left ) / ( double )c.res, ( c.top - c.bottom ) / ( double )c.res, c.res, out );
}

// Adds rectangle 'r' to a cascade's list of rectangles to clear and draw again ( at most 'max' ) and keeps them apart: a rectangle
// that overlaps one of the list is merged with it into their bounding rectangle, which may then overlap another, and so on; when the
// list is full, 'r' is merged with the one whose bounding rectangle with it grows least. The rectangles cover every texel the
// separate ones did. Returns the new count.
int R_ShadowCacheAddRect( shadowCacheRect_t* rects, int num, int max, shadowCacheRect_t r )
{
	assert( max > 0 && num <= max );
	for( ;; )
	{
		int hit = -1;
		for( int i = 0; i < num && hit < 0; i++ )
		{
			if( r.x0 < rects[i].x1 && rects[i].x0 < r.x1 && r.y0 < rects[i].y1 && rects[i].y0 < r.y1 )
			{
				hit = i;
			}
		}
		if( hit < 0 && num == max )
		{
			int64 best = 0;
			for( int i = 0; i < num; i++ )
			{
				const int64 grow = ( int64 )( Max( r.x1, rects[i].x1 ) - Min( r.x0, rects[i].x0 ) ) * ( Max( r.y1, rects[i].y1 ) - Min( r.y0, rects[i].y0 ) )
								   - ( int64 )( rects[i].x1 - rects[i].x0 ) * ( rects[i].y1 - rects[i].y0 );
				if( hit < 0 || grow < best )
				{
					hit = i;
					best = grow;
				}
			}
		}
		if( hit < 0 )
		{
			rects[num++] = r;
			return num;
		}
		// the two become one, taken out of the list: it is added again by the next round, which looks for overlaps anew
		r.x0 = Min( r.x0, rects[hit].x0 );
		r.y0 = Min( r.y0, rects[hit].y0 );
		r.x1 = Max( r.x1, rects[hit].x1 );
		r.y1 = Max( r.y1, rects[hit].y1 );
		rects[hit] = rects[--num];
	}
}

// What the decide pass keeps between frames for the primary sun. Frontend-owned ( D36 ): read and
// written only by R_ShadowCacheDecide, on the thread that runs the frontend.
struct shadowCacheLogged_t
{
	double		minX;
	double		maxX;
	double		minY;
	double		maxY;
	int			res;
};

struct shadowCacheSunState_t
{
	const idRenderWorldLocal*	world;			// the reference below belongs to one render world
	int							mapHash;		// the game keeps one render world for every map: the map's name and
	ID_TIME_T					mapTimeStamp;	// time stamp tell a new map from the old one
	int							worldSerial;	// Wave 4e: disambiguates same-map reloads on the same renderWorld pointer
	double						refTanX;		// the reference half-angle tangents (WP-RR6: grows immediately, decays with hysteresis)
	double						refTanY;
	int							shrinkFrames;	// WP-RR6 (R-15b): consecutive frames where tanX/Y < 0.90 * refTanX/Y
	double						windowPeakTanX;	// WP-RR6 (R-15b): peak tanX during shrink hysteresis window
	double						windowPeakTanY;	// WP-RR6 (R-15b): peak tanY during shrink hysteresis window
	double						lastAspect;		// WP-RR6 (R-15b): last valid tanX / tanY for immediate aspect-change reset
	shadowCacheLogged_t			logged[SHADOWCACHE_MAX_CASCADES];	// what r_shadowCacheLog printed last
};

static const int    SHADOWCACHE_FOV_SHRINK_FRAMES = 180;
static const double SHADOWCACHE_FOV_SHRINK_RATIO  = 0.90;
static const double SHADOWCACHE_ASPECT_EPSILON    = 0.02;

static shadowCacheSunState_t shadowCacheSun;

// S4c: the texels a kept window must hold beyond the margin: the froxel fog ( V3 ) looks a cascade up at its columns'
// centres, up to 11 pixels past the view's right and bottom edges, about 8 texels at cascade 0's far end
#define SHADOWCACHE_KEEP_SLACK		8

// S4c: defined with the records below
static bool R_ShadowCacheKeepWindow( const viewDef_t* viewDef, const viewLight_t* sun, int cascade, int res, double texelWorld, int margin,
									 const double lo[2], const double hi[2], int64& originX, int64& originY );

/*
=====================
R_ShadowCacheSunWindows

Places the primary sun's cascade windows for this view and hangs them on viewDef->shadowCacheView.
The size of a window comes from the reference field of view, its centre from this frame's slice;
the grid is anchored to the map origin and snapped in double. The light view sits at the relative
eye, and the depth range is the light volume's along the light, from the light def's absolute box.
The extents handed to the backend are measured from that eye.
=====================
*/
void R_ShadowCacheSunWindows( viewDef_t* viewDef, const viewLight_t* sun )
{
	const renderView_t& renderView = viewDef->renderView;

	// a new map starts a new reference: the game keeps one render world for every map, so its pointer
	// alone never changes
	const int mapHash = viewDef->renderWorld->mapName.FileNameHash();
	if( shadowCacheSun.world != viewDef->renderWorld || shadowCacheSun.mapHash != mapHash || shadowCacheSun.mapTimeStamp != viewDef->renderWorld->mapTimeStamp
			|| ( r_shadowCacheResetOnReload.GetBool() && shadowCacheSun.worldSerial != viewDef->renderWorld->shadowCacheWorldSerial ) )
	{
		memset( &shadowCacheSun, 0, sizeof( shadowCacheSun ) );
		shadowCacheSun.world = viewDef->renderWorld;
		shadowCacheSun.mapHash = mapHash;
		shadowCacheSun.mapTimeStamp = viewDef->renderWorld->mapTimeStamp;
		shadowCacheSun.worldSerial = viewDef->renderWorld->shadowCacheWorldSerial;
	}

	// this view's half-angle tangents. The slice is the frustum the view is DRAWN with: R_SetupProjectionMatrix
	// applies neither r_centerX / r_centerY nor the stereo separation ( R_SetupProjectionMatrix2 does, for the
	// cascade frustums only ), and the shader selects a cascade by view depth alone
	const double tanX = tan( ( double )renderView.fov_x * ( double )idMath::PI / 360.0 );
	const double tanY = tan( ( double )renderView.fov_y * ( double )idMath::PI / 360.0 );

	// a field of view that is not a usable angle ( a first frame, a broken cinematic; NaN fails every test )
	// keeps today's crop this frame and must not reach the reference
	if( !( tanX > 0.0 && tanX < 100.0 && tanY > 0.0 && tanY < 100.0 ) )
	{
		return;
	}

	// WP-RR6 (R-15b): reference FOV grows immediately on widen, resets immediately on aspect change (> 0.02),
	// and decays to window peak after 180 consecutive frames below 0.90 * refTan (preserving RR-G4 view-axis framing).
	const double aspect = tanX / tanY;
	if( shadowCacheSun.refTanX <= 0.0 || shadowCacheSun.refTanY <= 0.0
			|| fabs( aspect - shadowCacheSun.lastAspect ) > SHADOWCACHE_ASPECT_EPSILON )
	{
		shadowCacheSun.refTanX = tanX;
		shadowCacheSun.refTanY = tanY;
		shadowCacheSun.shrinkFrames = 0;
		shadowCacheSun.windowPeakTanX = 0.0;
		shadowCacheSun.windowPeakTanY = 0.0;
	}
	else if( tanX > shadowCacheSun.refTanX || tanY > shadowCacheSun.refTanY )
	{
		shadowCacheSun.refTanX = Max( shadowCacheSun.refTanX, tanX );
		shadowCacheSun.refTanY = Max( shadowCacheSun.refTanY, tanY );
		shadowCacheSun.shrinkFrames = 0;
		shadowCacheSun.windowPeakTanX = 0.0;
		shadowCacheSun.windowPeakTanY = 0.0;
	}
	else if( tanX < shadowCacheSun.refTanX * SHADOWCACHE_FOV_SHRINK_RATIO
			 && tanY < shadowCacheSun.refTanY * SHADOWCACHE_FOV_SHRINK_RATIO )
	{
		shadowCacheSun.shrinkFrames++;
		shadowCacheSun.windowPeakTanX = Max( shadowCacheSun.windowPeakTanX, tanX );
		shadowCacheSun.windowPeakTanY = Max( shadowCacheSun.windowPeakTanY, tanY );
		if( shadowCacheSun.shrinkFrames >= SHADOWCACHE_FOV_SHRINK_FRAMES )
		{
			shadowCacheSun.refTanX = shadowCacheSun.windowPeakTanX;
			shadowCacheSun.refTanY = shadowCacheSun.windowPeakTanY;
			shadowCacheSun.shrinkFrames = 0;
			shadowCacheSun.windowPeakTanX = 0.0;
			shadowCacheSun.windowPeakTanY = 0.0;
		}
	}
	else
	{
		shadowCacheSun.shrinkFrames = 0;
		shadowCacheSun.windowPeakTanX = 0.0;
		shadowCacheSun.windowPeakTanY = 0.0;
	}
	shadowCacheSun.lastAspect = aspect;

	// the light direction, exactly as the parallel branch of SetupShadowMapMatrices computes it
	idVec3 lightDir = -sun->lightCenter;
	if( lightDir.Normalize() == 0.0f )
	{
		lightDir[2] = -1.0f;
	}
	shadowLightFrame_t frame;
	R_ShadowCacheLightFrame( lightDir, frame );

	// the light's own box on the grid and along the light, from the light DEF's absolute matrix ( bit-stable
	// while the light holds still; the frontend may read sun->lightDef )
	ALIGNTYPE16 frustumCorners_t corners;
	idRenderMatrix::GetFrustumCorners( corners, sun->lightDef->inverseBaseLightProject, bounds_zeroOneCube );
	double boxMin[3] = { 1e300, 1e300, 1e300 };
	double boxMax[3] = { -1e300, -1e300, -1e300 };
	for( int j = 0; j < 8; j++ )
	{
		const idVec3 p( corners.x[j], corners.y[j], corners.z[j] );
		const double g[3] = { R_ShadowCacheLightCoord( frame.gridX, p ), R_ShadowCacheLightCoord( frame.gridY, p ), R_ShadowCacheLightCoord( frame.axis[0], p ) };
		for( int k = 0; k < 3; k++ )
		{
			boxMin[k] = Min( boxMin[k], g[k] );
			boxMax[k] = Max( boxMax[k], g[k] );
		}
	}

	// where the backend's light view sits: at the relative eye ( exactly zero with r_cameraRelative 1, the eye
	// itself with 0 ), so every number handed over stays small on both paths. In map coordinates that point is
	// renderOrigin + the relative eye; the window and the depth range are measured from it, in double
	const idVec3 viewOrigin = R_RelativeEye( viewDef );
	const double anchor[3] = { viewDef->renderOrigin.x + ( double )viewOrigin.x, viewDef->renderOrigin.y + ( double )viewOrigin.y, viewDef->renderOrigin.z + ( double )viewOrigin.z };
	const double anchorGX = anchor[0] * ( double )frame.gridX.x + anchor[1] * ( double )frame.gridX.y + anchor[2] * ( double )frame.gridX.z;
	const double anchorGY = anchor[0] * ( double )frame.gridY.x + anchor[1] * ( double )frame.gridY.y + anchor[2] * ( double )frame.gridY.z;
	const double anchorAlong = anchor[0] * ( double )frame.axis[0].x + anchor[1] * ( double )frame.axis[0].y + anchor[2] * ( double )frame.axis[0].z;

	// the cascades R_SetupSplitFrustums gave this view: their far ends are frame data ( frustumSplitDistances
	// and, for the last one, shadowCascadeFar ), so the windows and the shader's cascade select cannot disagree
	int numCascades = 1;
	while( numCascades < SHADOWCACHE_MAX_CASCADES && viewDef->frustumSplitDistances[numCascades - 1] != idMath::INFINITUM )
	{
		numCascades++;
	}

	shadowCacheView_t* scv = ( shadowCacheView_t* )R_FrameAlloc( sizeof( shadowCacheView_t ) );
	scv->sunViewOrigin = viewOrigin;
	scv->sunAxis = idMat3( frame.axis[0], frame.axis[1], frame.axis[2] );
	// the light view looks along axis[0]: its near plane is the box's nearest point along the light
	scv->zNear = boxMin[2] - anchorAlong;
	scv->zFar = boxMax[2] - anchorAlong;
	scv->numCascades = numCascades;

	const int res = shadowMapResolutions[sun->shadowLOD];
	const int marginTexels = Max( SHADOWCACHE_MARGIN_TEXELS, ( int )ceil( r_shadowMapJitterScale.GetFloat() + 1.0f ) );

	float zNear = renderView.cramZNear ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat();

	for( int i = 0; i < numCascades; i++ )
	{
		const float zFar = ( i < numCascades - 1 ) ? viewDef->frustumSplitDistances[i] : viewDef->shadowCascadeFar;

		// the reference slice ( the size ) and this frame's slice ( the centre )
		shadowCacheSlice_t refSlice;
		refSlice.zNear = zNear;
		refSlice.zFar = zFar;
		refSlice.tanLeft = -shadowCacheSun.refTanX;
		refSlice.tanRight = shadowCacheSun.refTanX;
		refSlice.tanBottom = -shadowCacheSun.refTanY;
		refSlice.tanTop = shadowCacheSun.refTanY;

		shadowCacheSlice_t slice = refSlice;
		slice.tanLeft = -tanX;
		slice.tanRight = tanX;
		slice.tanBottom = -tanY;
		slice.tanTop = tanY;

		const double texelWorld = R_ShadowCacheTexelWorld( R_ShadowCacheSliceDiameter( refSlice ), res, marginTexels );
		double lo[2];
		double hi[2];
		R_ShadowCacheSliceExtent( frame, slice, renderView.vieworg, renderView.viewaxis, lo, hi );
		shadowCacheWindow_t win;
		R_ShadowCacheSliceWindow( lo, hi, texelWorld, res, win );

		// S4c: in mode 2 a cascade keeps the window its cached map was drawn with while this frame's slice, with its
		// margins, still lies inside it. The texels are anchored to the world, so the picture does not change; the window
		// moves ( to the slice's centre, as above ) only when the slice would leave it, so a walking camera scrolls the
		// map now and then by many texels instead of every frame by a few
		int64 keptX, keptY;
		if( R_ShadowCacheKeepWindow( viewDef, sun, i, res, texelWorld, marginTexels, lo, hi, keptX, keptY ) )
		{
			win.originX = keptX;
			win.originY = keptY;
		}

		double minX, maxX, minY, maxY;
		R_ShadowCacheWindowExtent( win, minX, maxX, minY, maxY );

		// the box clamp is per axis and all-or-nothing
		shadowCacheCascade_t& c = scv->cascades[i];
		c.originX = win.originX;
		c.originY = win.originY;
		c.texelWorld = texelWorld;
		c.res = res;
		c.clampedX = ( boxMax[0] - boxMin[0] ) <= ( maxX - minX );
		if( c.clampedX )
		{
			minX = boxMin[0];
			maxX = boxMax[0];
		}
		c.clampedY = ( boxMax[1] - boxMin[1] ) <= ( maxY - minY );
		if( c.clampedY )
		{
			minY = boxMin[1];
			maxY = boxMax[1];
		}

		// the extents measured from the light view's origin. The light view's x is the grid's x; its y is
		// MINUS the grid's y ( row 0 of the window is the top of the view )
		c.left = minX - anchorGX;
		c.right = maxX - anchorGX;
		c.bottom = -( maxY - anchorGY );
		c.top = -( minY - anchorGY );

		if( r_shadowCacheLog.GetBool() )
		{
			shadowCacheLogged_t& prev = shadowCacheSun.logged[i];
			if( prev.minX != minX || prev.maxX != maxX || prev.minY != minY || prev.maxY != maxY || prev.res != res )
			{
				prev.minX = minX;
				prev.maxX = maxX;
				prev.minY = minY;
				prev.maxY = maxY;
				prev.res = res;
				common->Printf( "shadowCache: frame %d cascade %d res %d texel %.9g origin %lld %lld clamp %d %d x %.6f %.6f y %.6f %.6f rel %.6f %.6f %.6f %.6f fold %.6f %.6f depth %.6f %.6f\n",
								tr.frameCount, i, res, texelWorld, ( long long )c.originX, ( long long )c.originY, ( int )c.clampedX, ( int )c.clampedY, minX, maxX, minY, maxY,
								c.left, c.right, c.bottom, c.top, anchorGX, anchorGY, scv->zNear + anchorAlong, scv->zFar + anchorAlong );
			}
		}

		// the next cascade begins half a percent inside this one, as R_SetupSplitFrustums has it
		zNear = zFar - ( zFar * 0.005f );
	}

	viewDef->shadowCacheView = scv;
}

/*
=====================
R_ShadowCacheParallelMatrices

The parallel-light matrices for one cascade record; called by the backend. The light view sits at
the relative eye, the depth range and the extents come finished from the frontend, and the
projection is MatrixOrthogonalProjectionRH's matrix transposed, computed in double.
=====================
*/
void R_ShadowCacheParallelMatrices( const shadowCacheView_t& scv, const shadowCacheCascade_t& cascade,
									idRenderMatrix& lightViewRenderMatrix, idRenderMatrix& lightProjectionRenderMatrix )
{
	idRenderMatrix::CreateViewMatrix( scv.sunViewOrigin, scv.sunAxis, lightViewRenderMatrix );

	lightProjectionRenderMatrix = idRenderMatrix(
									  ( float )( 2.0 / ( cascade.right - cascade.left ) ), 0.0f, 0.0f, ( float )( ( cascade.left + cascade.right ) / ( cascade.left - cascade.right ) ),
									  0.0f, ( float )( 2.0 / ( cascade.top - cascade.bottom ) ), 0.0f, ( float )( ( cascade.top + cascade.bottom ) / ( cascade.bottom - cascade.top ) ),
									  0.0f, 0.0f, ( float )( 1.0 / ( scv.zNear - scv.zFar ) ), ( float )( scv.zNear / ( scv.zNear - scv.zFar ) ),
									  0.0f, 0.0f, 0.0f, 1.0f );
}

/*
==========================================================================================

S3a: the records, the change history and reuse ( local lights )

Frontend-owned ( D36 ). The decide pass and the two notify hooks write this state on the
frontend's thread, between frames or while it is stopped; the light jobs only read it
( R_ShadowCacheWantsGather, R_ShadowCacheSunWantsGather ); R_ShadowCachePublish copies the
backend's miss count and its ring of missed serials while the frontend is idle.

==========================================================================================
*/

void R_ShadowCacheRecordChange( shadowCacheChanges_t& c, const idBounds& oldWorldBounds )
{
	c.oldBounds[ c.total & ( SHADOWCACHE_MAX_CHANGES - 1 ) ] = oldWorldBounds;
	c.total++;
}

// The changes a unit has not seen: numbers [begin, end). False when some of them have already been overwritten: the unit
// cannot know what changed, and rebuilds. Either way the unit's changesSeen becomes 'end' once its update is emitted.
bool R_ShadowCacheChangesSince( const shadowCacheChanges_t& c, int changesSeen, int& begin, int& end )
{
	const int oldest = Max( 0, c.total - SHADOWCACHE_MAX_CHANGES );
	end = c.total;
	begin = Max( changesSeen, oldest );
	return changesSeen >= oldest;
}

shadowCacheState_t shadowCacheState;

/*
=====================
R_ShadowCacheKeepWindow

S4c: the window of cascade i's cached map, when this frame's slice ( its extent along the grid, lo..hi )
still lies inside it with 'margin' texels and SHADOWCACHE_KEEP_SLACK more to spare on every side of each
axis the map does not clamp, and the map is of this grid ( size and texel ): the window then stays where it
is. A window that fails this test is centred again as S1 centres it; a slice too wide to leave the slack in
any window is centred every frame, as before S4c. Centring a still slice gives the same window again, so the
window never thrashes.
Only with the cache's records ( mode 2 ), for the sun whose records they are; reads frontend state only.
=====================
*/
static bool R_ShadowCacheKeepWindow( const viewDef_t* viewDef, const viewLight_t* sun, int cascade, int res, double texelWorld, int margin,
									 const double lo[2], const double hi[2], int64& originX, int64& originY )
{
	assert( sun->lightDef != NULL );		// R_ShadowCacheSunWindows has read it already
	const shadowCacheState_t& s = shadowCacheState;
	if( s.world == NULL || s.world != viewDef->renderWorld || s.sun.uniqueId != sun->lightDef->uniqueId
			|| cascade < 0 || cascade >= SHADOWCACHE_MAX_CASCADES )
	{
		return false;
	}
	const shadowCacheSunCascadeRec_t& crec = s.sun.cascades[cascade];
	if( !crec.valid || crec.res != res || crec.texelWorld != texelWorld )
	{
		return false;
	}
	// the slice's texels on the grid, and the margin and the fog's slack on every side of them; tested only on an axis
	// the map does not clamp: on a clamped axis it shows the light's box wherever the window stands
	const int keep = margin + SHADOWCACHE_KEEP_SLACK;
	const int64 x0 = ( int64 )floor( lo[0] / texelWorld ) - keep;
	const int64 x1 = ( int64 )floor( hi[0] / texelWorld ) + keep;
	const int64 y0 = ( int64 )floor( lo[1] / texelWorld ) - keep;
	const int64 y1 = ( int64 )floor( hi[1] / texelWorld ) + keep;
	if( ( !crec.clampedX && ( x0 < crec.originX || x1 >= crec.originX + res ) ) || ( !crec.clampedY && ( y0 < crec.originY || y1 >= crec.originY + res ) ) )
	{
		return false;
	}
	originX = crec.originX;
	originY = crec.originY;
	return true;
}

// The frame an entity last changed, for the cache. An entity not updated since the first decide pass of its
// map counts as unchanged since ever: otherwise every entity of a new map would turn static in one frame.
int R_ShadowCacheLastChanged( const idRenderEntityLocal* def )
{
	return ( def->lastModifiedFrameNum <= shadowCacheState.mapStartFrame ) ? SHADOWCACHE_LONG_AGO : def->lastModifiedFrameNum;
}

// S3b: marks every block of the record's place as the record's own, or as free, in the cell map
static void R_ShadowCacheMarkPlace( const shadowCacheLightRec_t& rec, bool used )
{
	shadowCacheState_t& s = shadowCacheState;
	const int span = rec.size / SHADOWCACHE_CELL;
	const int cells = span * span;
	const unsigned short owner = ( unsigned short )( used ? ( &rec - s.recs + 1 ) : 0 );
	for( int i = 0; i < rec.numSides; i++ )
	{
		for( int c = 0; c < cells; c++ )
		{
			s.cellOwner[rec.cell[i] + c] = owner;
		}
	}
	s.cellsUsed += used ? rec.numSides * cells : -( rec.numSides * cells );
}

// Gives the record's place in the cache atlas back; its maps are gone with it.
void R_ShadowCacheFreePlace( shadowCacheLightRec_t& rec )
{
	if( rec.size >= SHADOWCACHE_CELL )
	{
		R_ShadowCacheMarkPlace( rec, false );
	}
	rec.size = 0;
	rec.numSides = 0;
	rec.valid = false;
	rec.builtFrame = 0;
	rec.retryFrame = 0;		// a light that gave its place back asks for a new one at once ( the flush and an
							// atlas resize free every place through here; a new map zeroes the records; a
							// rebuilt or evicted record tries again now; a claimed slot is another light's )
}

// S3b: what a record's maps are worth ( D77: eviction by value ): the static caster surfaces a cached copy
// saves from being drawn each frame, per cell of the cache atlas the maps take, times 256 so that integers
// compare. A count that is not known ( -1 ) is worth 0.
int R_ShadowCacheValue( int casters, int size, int sides )
{
	const int span = size / SHADOWCACHE_CELL;
	return ( Max( 0, casters ) * 256 ) / ( sides * span * span );
}

// S3b: the a-priori price of building a light's static maps ( D77: texels times casters; the frame's GPU
// time is five frames old when the decide pass could read it ): per side, the cells of cache atlas drawn
// into times the surfaces drawn into them, and a fixed part for what a side costs before any caster ( its
// clear, its pass, the state changes around them ).
int R_ShadowCacheCost( int casters, int size, int sides )
{
	const int span = size / SHADOWCACHE_CELL;
	return sides * ( SHADOWCACHE_SIDE_COST + span * span * Max( 1, casters ) );
}

// S3b: the order in which records give their places up to a newcomer whose maps would be worth 'value': the
// smaller key first, or SHADOWCACHE_KEY_KEPT for a record that may not give way. Maps that save nothing now
// always may, the longest unused first: those of a light that is not in this view, and maps that are not
// the size the engine picks now, which are not shown. Then the maps in use, by value, and those only while
// they are worth less than the newcomer by a margin, so that two lights of nearly equal value do not take
// turns. Never a map built this frame ( its build is ordered; with 'nextFrame' the question is about the
// frame after, when that no longer holds ).
static int64 R_ShadowCacheVictimKey( const shadowCacheLightRec_t& victim, int value, bool nextFrame, bool newcomerIsProxy )
{
	if( victim.lastUsedFrame != tr.frameCount || victim.size != victim.pick )
	{
		return ( int64 )victim.lastUsedFrame;
	}
	// WP-EMISSIVE-LIGHTS (F1 P0-4, P1-3): 1-face emissive proxy lights must never evict active in-use non-proxy lights' cached shadow cells.
	if( newcomerIsProxy && !victim.isProxy && victim.lastUsedFrame == tr.frameCount )
	{
		return SHADOWCACHE_KEY_KEPT;
	}
	if( !nextFrame && victim.valid && victim.heldThrough == tr.frameCount )
	{
		return SHADOWCACHE_KEY_KEPT;
	}
	const int victimValue = R_ShadowCacheValue( victim.casters, victim.size, victim.numSides );
	if( victimValue * SHADOWCACHE_VALUE_MARGIN_NUM >= value * SHADOWCACHE_VALUE_MARGIN_DEN )
	{
		return SHADOWCACHE_KEY_KEPT;
	}
	return SHADOWCACHE_KEY_IN_USE + victimValue;
}

/*
=====================
R_ShadowCachePlace

S3b: a place in the cache atlas for the record's maps: 'sides' blocks of 'size' texels, for maps
worth 'value'. The cells of a place the record already has count as free: its maps are drawn
again in any case. With 'commit' false nothing is changed: the answer says whether the place
could be had ( pass 4 of R_ShadowCacheEmitOps asks so, with 'nextFrame', before it gives a
light a turn ).

The atlas is handed out in square blocks of 1, 4, 16 or 64 cells, each at a multiple of its own
cell count in Z order: the nodes of a quadtree, so a block never straddles a larger one. This
is a buddy allocator kept as the cell map alone: a node is free when all of its cells are, and
four free siblings are a free parent with no bookkeeping.
The map holds, per cell, the record whose map covers it.

One walk over the blocks of the size asked for finds the free ones, the lowest first ( on an
empty atlas this places the maps exactly as S2's per-frame assignment did ), and, where those
do not suffice, the occupied blocks that cost least: a block costs what its dearest occupant
is worth ( R_ShadowCacheVictimKey: maps that save nothing now before any in use, then by
value ), and is no candidate when one of its occupants may not give its place up ( a light
of this view only when it is worth less than the newcomer by the margin; S84, D77: no light
keeps a place because it came first, or because it is in view; frames in flight copy from a
freed place before any later frame draws into it ). Only the occupants of the blocks taken
lose their places, and only when all the blocks were found. False = no place, and nothing has
changed.
=====================
*/
bool R_ShadowCachePlace( shadowCacheLightRec_t& rec, int size, int sides, int value, bool nextFrame, bool commit )
{
	shadowCacheState_t& s = shadowCacheState;
	const int span = size / SHADOWCACHE_CELL;
	const int cells = span * span;
	const unsigned short self = ( unsigned short )( &rec - s.recs + 1 );

	// the 'sides' cheapest blocks so far, in order of cost ( SHADOWCACHE_KEY_FREE first ), then of position
	short block[6];
	int64 blockKey[6];
	int numBlocks = 0;
	for( int first = 0; first + cells <= s.atlasCells; first += cells )
	{
		int64 key = SHADOWCACHE_KEY_FREE;
		unsigned short lastOwner = 0;		// a map's cells follow one another: its record is asked once
		for( int c = 0; c < cells && key != SHADOWCACHE_KEY_KEPT; c++ )
		{
			const unsigned short owner = s.cellOwner[first + c];
			if( owner == 0 || owner == self || owner == lastOwner )
			{
				continue;
			}
			lastOwner = owner;
			const int64 ownerKey = R_ShadowCacheVictimKey( s.recs[owner - 1], value, nextFrame, rec.isProxy );
			key = ( ownerKey == SHADOWCACHE_KEY_KEPT ) ? SHADOWCACHE_KEY_KEPT : Max( key, ownerKey );
		}
		if( key == SHADOWCACHE_KEY_KEPT )
		{
			continue;		// one of its occupants may not give way
		}
		int at = numBlocks;
		while( at > 0 && blockKey[at - 1] > key )
		{
			at--;
		}
		if( at >= sides )
		{
			continue;		// dearer than all that are kept
		}
		for( int k = Min( numBlocks, sides - 1 ); k > at; k-- )
		{
			block[k] = block[k - 1];
			blockKey[k] = blockKey[k - 1];
		}
		block[at] = ( short )first;
		blockKey[at] = key;
		numBlocks = Min( numBlocks + 1, sides );
		if( numBlocks == sides && blockKey[sides - 1] == SHADOWCACHE_KEY_FREE )
		{
			break;		// free blocks for every side: nothing cheaper follows
		}
	}
	if( numBlocks < sides )
	{
		return false;		// nothing has changed
	}
	if( !commit )
	{
		return true;		// nothing has changed either
	}

	// the record's own old place first ( its cells may lie in the blocks taken ), then the occupants of
	// the blocks taken, and nobody else
	if( rec.size != 0 )
	{
		R_ShadowCacheMarkPlace( rec, false );
	}
	for( int k = 0; k < sides; k++ )
	{
		if( blockKey[k] == SHADOWCACHE_KEY_FREE )
		{
			continue;
		}
		for( int c = 0; c < cells; c++ )
		{
			const unsigned short owner = s.cellOwner[block[k] + c];
			if( owner != 0 )
			{
				R_ShadowCacheFreePlace( s.recs[owner - 1] );
				s.evicted++;
				s.totalEvicted++;
			}
		}
	}
	for( int k = 0; k < sides; k++ )
	{
		rec.cell[k] = block[k];
	}
	rec.size = ( short )size;
	rec.numSides = ( byte )sides;
	R_ShadowCacheMarkPlace( rec, true );
	return true;
}

// The record of a light of the map's world; NULL when the light can have none. A slot that still holds
// another light's record ( that light is gone: ids are never reused ) is claimed for this one.
shadowCacheLightRec_t* R_ShadowCacheClaimRec( const idRenderLightLocal* light )
{
	shadowCacheState_t& s = shadowCacheState;
	if( s.world == NULL || light->world != s.world || light->index < 0 || light->index >= SHADOWCACHE_MAX_LIGHTS || light->uniqueId == 0 )
	{
		return NULL;
	}
	shadowCacheLightRec_t& rec = s.recs[light->index];
	if( rec.uniqueId != light->uniqueId )
	{
		if( rec.uniqueId != 0 )
		{
			R_ShadowCacheFreePlace( rec );
		}
		memset( &rec, 0, sizeof( rec ) );		// size 0: no place
		rec.uniqueId = light->uniqueId;
		rec.casters = -1;		// never counted
		// no hook fires when a light is made: one made during play ( a projectile's, a muzzle flash ) counts as
		// changing shape from the frame it is first met, so nothing is built for it until it has held still
		rec.shapeFrame = ( light->uniqueId < s.mapStartId ) ? SHADOWCACHE_LONG_AGO : tr.frameCount;
		s.recsHigh = Max( s.recsHigh, light->index + 1 );
	}
	rec.isProxy = R_IsEmissiveProxyLight( light );
	return &rec;
}

// Which of the light's areas are connected to its own. R_AddSingleLight gathers shadow casters only from
// those ( r_useAreasConnectedForShadowCulling 2 ), so a door that opens or closes changes what a static map
// must hold. The sum of a mixed value per area does not depend on the order of the list.
unsigned int R_ShadowCacheDoorSignature( const idRenderLightLocal* light )
{
	if( light->areaNum == -1 || r_useAreasConnectedForShadowCulling.GetInteger() != 2 )
	{
		return 0;
	}
	unsigned int sig = 1;
	for( const areaReference_t* ref = light->references; ref != NULL; ref = ref->ownerNext )
	{
		if( light->world->AreasAreConnected( light->areaNum, ref->area->areaNum, PS_BLOCK_VIEW ) )
		{
			unsigned int h = ( unsigned int )( ref->area->areaNum + 1 ) * 2654435761u;
			h ^= h >> 15;
			h *= 2246822519u;
			h ^= h >> 13;
			sig += h;
		}
	}
	return sig;
}

// The cvars that shape stored depth or decide which casters a static map holds, as one number: a change
// starts a new epoch. r_shadowCacheReuse is one of them: without reuse a map holds every cacheable caster,
// with it only those that had held still, and the entity hook relies on the second rule.
static unsigned int R_ShadowCacheSettings()
{
	const float f[] = { r_shadowMapFrustumFOV.GetFloat(), r_shadowMapPolygonFactor.GetFloat(), r_dxShadowMapPolygonOffset.GetFloat(),
						r_vkShadowMapPolygonOffset.GetFloat(), r_znear.GetFloat(), r_shadowMapSplitWeight.GetFloat(), r_shadowMapSplitFar.GetFloat()
					  };
	const int n[] = { r_shadowMapOccluderFacing.GetInteger(), r_forceShadowMapsOnAlphaTestedSurfaces.GetInteger(), r_useConstantMaterials.GetInteger(),
					  r_distanceCull.GetInteger(), r_shadowMapSingleSide.GetInteger(), r_useAreasConnectedForShadowCulling.GetInteger(),
					  r_shadowCacheStaticFrames.GetInteger(), r_shadowCacheReuse.GetInteger(), r_shadowMapSplits.GetInteger(),
					  r_singleEntity.GetInteger(), r_singleSurface.GetInteger(), r_cameraRelative.GetInteger()
					};
	unsigned int hash = 2166136261u;
	for( int i = 0; i < ( int )( sizeof( f ) / sizeof( f[0] ) ); i++ )
	{
		unsigned int bits;
		memcpy( &bits, &f[i], sizeof( bits ) );
		hash = ( hash ^ bits ) * 16777619u;
	}
	for( int i = 0; i < ( int )( sizeof( n ) / sizeof( n[0] ) ); i++ )
	{
		hash = ( hash ^ ( unsigned int )n[i] ) * 16777619u;
	}
	return hash;
}

// Read only, called from the light jobs ( through R_ShadowCacheFullGather ): must this local light's chain
// hold every static caster of its volume this frame, because its static maps may be built?
static bool R_ShadowCacheWantsGather( const idRenderLightLocal* light )
{
	const shadowCacheState_t& s = shadowCacheState;
	if( s.world == NULL || light->world != s.world || light->index < 0 || light->index >= SHADOWCACHE_MAX_LIGHTS || light->uniqueId == 0 )
	{
		return false;		// it can have no record: drawn uncached
	}
	if( r_shadowCacheTransientBypass.GetBool() && ( light->parms.dynamicShadowFlags & RL_DYNSHADOW_TRANSIENT ) != 0 )
	{
		return false;		// S-SPLIT: transient lights never cache
	}
	if( light->transitionInteractionPending )
	{
		return false;		// its interactions are still being made, past every hook: drawn uncached until they are
	}
	const shadowCacheLightRec_t& rec = s.recs[light->index];
	if( rec.uniqueId != light->uniqueId )
	{
		return false;		// S3b: never a candidate so far: the decide pass gives it a record and, in its turn, a full gather
	}
	if( tr.frameCount - rec.shapeFrame < r_shadowCacheStaticFrames.GetInteger() )
	{
		return false;		// a light that is changing shape is drawn uncached
	}
	if( tr.frameCount < rec.retryFrame )
	{
		return false;		// no place was free: it waits, and need not gather in full while it waits
	}
	// S3b: maps a change made stale are built again at once; every other build waits for the turn the decide
	// pass gives ( R_ShadowCacheEmitOps, pass 4 ), so the lights that wait do not all gather in full every frame
	// ( a turn is for the frame after the decide pass that gave it: a light that then is not in the view,
	// or has no shadow to draw, must not keep gathering in full on an old turn )
	if( rec.repair || ( rec.granted && rec.lastUsedFrame == tr.frameCount - 1 ) )
	{
		return true;
	}
	if( !rec.valid || rec.epoch != s.epoch )
	{
		return false;		// its maps wait for a turn
	}
	// the changes this record has not seen: only one whose old bounds touch the light can make its maps
	// stale ( the decide pass makes the same test and latches it; this is the job's read-only copy )
	int begin, end;
	if( !R_ShadowCacheChangesSince( s.changes, rec.changesSeen, begin, end ) )
	{
		return true;
	}
	for( int n = begin; n < end; n++ )
	{
		if( light->globalLightBounds.IntersectsBounds( s.changes.oldBounds[n & ( SHADOWCACHE_MAX_CHANGES - 1 )] ) )
		{
			return true;
		}
	}
	return false;
}

/*
=====================
R_ShadowCacheSunWindowsKept

S5 ( row 78 ( a ) ): read only, from the light job. Would every cascade of the sun keep its map's window this frame, so
that nothing is drawn for a move and the chain need not hold every static caster? This frame's slices, as
R_ShadowCacheSunWindows will place them, against the windows of the cascade maps ( R_ShadowCacheKeepWindow's test ), at
the records' size and texel. False whenever it cannot tell. A wrong yes costs one frame: the decide pass then finds a
window to move without a chain gathered in full, draws the sun without the cache, and asks the next frame's light job
for a full gather ( gatherAskedFrame ).
=====================
*/
static bool R_ShadowCacheSunWindowsKept( const viewDef_t* viewDef )
{
	const shadowCacheSunRec_t& sun = shadowCacheState.sun;
	const renderView_t& renderView = viewDef->renderView;
	if( shadowCacheSun.world != viewDef->renderWorld )
	{
		return false;		// the reference field of view belongs to another world
	}
	const double tanX = tan( ( double )renderView.fov_x * ( double )idMath::PI / 360.0 );
	const double tanY = tan( ( double )renderView.fov_y * ( double )idMath::PI / 360.0 );
	if( !( tanX > 0.0 && tanX < 100.0 && tanY > 0.0 && tanY < 100.0 ) )
	{
		return false;
	}
	// WP-RR6 (R-15b): stay synchronized with R_ShadowCacheSunWindows aspect reset & hysteresis shrink
	const double aspect = tanX / tanY;
	if( shadowCacheSun.refTanX <= 0.0 || shadowCacheSun.refTanY <= 0.0
			|| fabs( aspect - shadowCacheSun.lastAspect ) > SHADOWCACHE_ASPECT_EPSILON )
	{
		return false;		// aspect changed: R_ShadowCacheSunWindows will reset refTan
	}
	if( tanX < shadowCacheSun.refTanX * SHADOWCACHE_FOV_SHRINK_RATIO
			&& tanY < shadowCacheSun.refTanY * SHADOWCACHE_FOV_SHRINK_RATIO
			&& shadowCacheSun.shrinkFrames + 1 >= SHADOWCACHE_FOV_SHRINK_FRAMES )
	{
		return false;		// hysteresis threshold reached this frame: R_ShadowCacheSunWindows will shrink refTan
	}
	const double refTanX = Max( shadowCacheSun.refTanX, tanX );
	const double refTanY = Max( shadowCacheSun.refTanY, tanY );

	int numCascades = 1;
	while( numCascades < SHADOWCACHE_MAX_CASCADES && viewDef->frustumSplitDistances[numCascades - 1] != idMath::INFINITUM )
	{
		numCascades++;
	}
	if( numCascades != sun.numCascades )
	{
		return false;
	}
	shadowLightFrame_t frame;
	memset( &frame, 0, sizeof( frame ) );
	frame.gridX = sun.gridX;		// R_ShadowCacheSliceExtent reads only the grid's axes
	frame.gridY = sun.gridY;
	const int marginTexels = Max( SHADOWCACHE_MARGIN_TEXELS, ( int )ceil( r_shadowMapJitterScale.GetFloat() + 1.0f ) );
	const int keep = marginTexels + SHADOWCACHE_KEEP_SLACK;
	float zNear = renderView.cramZNear ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat();
	for( int i = 0; i < numCascades; i++ )
	{
		const shadowCacheSunCascadeRec_t& crec = sun.cascades[i];
		const float zFar = ( i < numCascades - 1 ) ? viewDef->frustumSplitDistances[i] : viewDef->shadowCascadeFar;
		if( !crec.valid )
		{
			return false;
		}
		shadowCacheSlice_t refSlice;
		refSlice.zNear = zNear;
		refSlice.zFar = zFar;
		refSlice.tanLeft = -refTanX;
		refSlice.tanRight = refTanX;
		refSlice.tanBottom = -refTanY;
		refSlice.tanTop = refTanY;
		if( R_ShadowCacheTexelWorld( R_ShadowCacheSliceDiameter( refSlice ), crec.res, marginTexels ) != crec.texelWorld )
		{
			return false;		// another grid: the maps are drawn in full
		}
		shadowCacheSlice_t slice = refSlice;
		slice.tanLeft = -tanX;
		slice.tanRight = tanX;
		slice.tanBottom = -tanY;
		slice.tanTop = tanY;
		double lo[2];
		double hi[2];
		R_ShadowCacheSliceExtent( frame, slice, renderView.vieworg, renderView.viewaxis, lo, hi );
		// R_ShadowCacheKeepWindow's test, on the axes the map does not clamp
		const int64 x0 = ( int64 )floor( lo[0] / crec.texelWorld ) - keep;
		const int64 x1 = ( int64 )floor( hi[0] / crec.texelWorld ) + keep;
		const int64 y0 = ( int64 )floor( lo[1] / crec.texelWorld ) - keep;
		const int64 y1 = ( int64 )floor( hi[1] / crec.texelWorld ) + keep;
		if( ( !crec.clampedX && ( x0 < crec.originX || x1 >= crec.originX + crec.res ) ) || ( !crec.clampedY && ( y0 < crec.originY || y1 >= crec.originY + crec.res ) ) )
		{
			return false;		// the window would move
		}
		// the next cascade begins half a percent inside this one, as R_ShadowCacheSunWindows has it
		zNear = zFar - ( zFar * 0.005f );
	}
	return true;
}

// Read only, called from the light jobs: must the sun's chain hold every cacheable caster this frame? Yes
// when the membership must be brought up to date ( S5: a change to repair, entities that turned static to
// add ), when the last decide pass asked for it ( S5 ), and when a window would
// move ( S5: in a view that is not the one the windows were last placed for, R_ShadowCacheSunWindowsKept ): a
// moved cascade is drawn again.
static bool R_ShadowCacheSunWantsGather( const viewDef_t* viewDef, const idRenderLightLocal* light )
{
	if( light->transitionInteractionPending )
	{
		return false;		// its interactions are still being made, past every hook: drawn uncached until they are
	}
	const shadowCacheState_t& s = shadowCacheState;
	const shadowCacheSunRec_t& sun = s.sun;
	if( s.world == NULL || light->world != s.world || sun.uniqueId != light->uniqueId || !sun.valid
			|| sun.epoch != s.epoch || sun.wantSince != 0
			|| ( sun.gatherAskedFrame != 0 && sun.gatherAskedFrame == tr.frameCount - 1 ) )
	{
		return true;
	}
	// WP-RR6 (R-15b): only force a full sun gather when an unseen static change actually intersects
	// the sun's volume and projects onto at least one valid cascade window (with [-2, +3] texel margin).
	if( sun.changesSeen != s.changes.total )
	{
		int begin, end;
		if( !R_ShadowCacheChangesSince( s.changes, sun.changesSeen, begin, end ) )
		{
			return true;
		}
		for( int n = begin; n < end; n++ )
		{
			const idBounds& oldBounds = s.changes.oldBounds[n & ( SHADOWCACHE_MAX_CHANGES - 1 )];
			if( !light->globalLightBounds.IntersectsBounds( oldBounds ) )
			{
				continue;
			}
			const double loGX = ( ( sun.gridX.x >= 0.0f ) ? ( double )oldBounds[0].x : ( double )oldBounds[1].x ) * ( double )sun.gridX.x
								+ ( ( sun.gridX.y >= 0.0f ) ? ( double )oldBounds[0].y : ( double )oldBounds[1].y ) * ( double )sun.gridX.y
								+ ( ( sun.gridX.z >= 0.0f ) ? ( double )oldBounds[0].z : ( double )oldBounds[1].z ) * ( double )sun.gridX.z;
			const double hiGX = ( ( sun.gridX.x >= 0.0f ) ? ( double )oldBounds[1].x : ( double )oldBounds[0].x ) * ( double )sun.gridX.x
								+ ( ( sun.gridX.y >= 0.0f ) ? ( double )oldBounds[1].y : ( double )oldBounds[0].y ) * ( double )sun.gridX.y
								+ ( ( sun.gridX.z >= 0.0f ) ? ( double )oldBounds[1].z : ( double )oldBounds[0].z ) * ( double )sun.gridX.z;
			const double loGY = ( ( sun.gridY.x >= 0.0f ) ? ( double )oldBounds[0].x : ( double )oldBounds[1].x ) * ( double )sun.gridY.x
								+ ( ( sun.gridY.y >= 0.0f ) ? ( double )oldBounds[0].y : ( double )oldBounds[1].y ) * ( double )sun.gridY.y
								+ ( ( sun.gridY.z >= 0.0f ) ? ( double )oldBounds[0].z : ( double )oldBounds[1].z ) * ( double )sun.gridY.z;
			const double hiGY = ( ( sun.gridY.x >= 0.0f ) ? ( double )oldBounds[1].x : ( double )oldBounds[0].x ) * ( double )sun.gridY.x
								+ ( ( sun.gridY.y >= 0.0f ) ? ( double )oldBounds[1].y : ( double )oldBounds[0].y ) * ( double )sun.gridY.y
								+ ( ( sun.gridY.z >= 0.0f ) ? ( double )oldBounds[1].z : ( double )oldBounds[0].z ) * ( double )sun.gridY.z;
			for( int i = 0; i < sun.numCascades; i++ )
			{
				const shadowCacheSunCascadeRec_t& crec = sun.cascades[i];
				if( !crec.valid || crec.texelWorld <= 0.0 )
				{
					return true;
				}
				const double gx0 = floor( loGX / crec.texelWorld ) - 2.0;
				const double gx1 = floor( hiGX / crec.texelWorld ) + 3.0;
				const double gy0 = floor( loGY / crec.texelWorld ) - 2.0;
				const double gy1 = floor( hiGY / crec.texelWorld ) + 3.0;
				const bool hitX = crec.clampedX || ( gx0 < ( double )( crec.originX + crec.res ) && gx1 > ( double )crec.originX );
				const bool hitY = crec.clampedY || ( gy0 < ( double )( crec.originY + crec.res ) && gy1 > ( double )crec.originY );
				if( hitX && hitY )
				{
					return true;
				}
			}
		}
	}
	const renderView_t& rv = viewDef->renderView;
	if( rv.vieworg == sun.viewOrigin && rv.viewaxis == sun.viewAxis && rv.fov_x == sun.fovX && rv.fov_y == sun.fovY
			&& shadowCacheSun.shrinkFrames + 1 < SHADOWCACHE_FOV_SHRINK_FRAMES )
	{
		return false;		// the view the windows were last placed for: they stand
	}
	// S5 ( row 78 ( a ) ): another view. S4c keeps a window while its slice fits, so most such frames draw nothing:
	// gather in full only when a window would move
	return !R_ShadowCacheSunWindowsKept( viewDef );
}

// The backend found no map, or another one, where an op expected build serial ( the frame that drew it was
// never executed, or the cache images were lost ). The record that still expects that build is stale; one
// that has been rebuilt since has another serial and is left alone, so a miss reported late costs nothing.
// The sun: a missed cascade loses its map, and the emitter draws every cascade again when the sun is not
// valid ( the membership is one stamp for all of them ), so a missed cascade is rebuilt with the others.
// S4: a scroll whose base build is not in the map is drawn as a whole window by the backend itself
// ( ShadowCacheDrawStaticMaps, the heal ), so a lost frame that scrolled reports no miss when the next op of its
// cascade the backend executes scrolls too. When that op reuses the map ( S4c: the usual case ), its copy misses
// and every cascade is drawn again.
static void R_ShadowCacheMissed( unsigned int serial )
{
	shadowCacheState_t& s = shadowCacheState;
	for( int i = 0; i < s.recsHigh; i++ )
	{
		shadowCacheLightRec_t& rec = s.recs[i];
		if( rec.uniqueId != 0 && rec.valid && serial - rec.serial < ( unsigned int )rec.numSides )
		{
			rec.valid = false;
			rec.repair = true;		// built again at once: a lost frame costs one rebuild ( D74 )
			return;
		}
	}
	for( int i = 0; i < s.sun.numCascades; i++ )
	{
		if( s.sun.cascades[i].valid && s.sun.cascades[i].serial == serial )
		{
			s.sun.cascades[i].valid = false;
			s.sun.valid = false;	// the light job reads this flag and gathers in full
		}
	}
}

// The start of a main view's cache decisions: a new map throws every record away; a setting that shapes the
// maps or a flush starts a new epoch, which no built map passes. Misses the backend reported mark only the
// records that expect the missed builds; only more misses than the ring holds start a new epoch.
void R_ShadowCacheBeginView( const viewDef_t* viewDef )
{
	shadowCacheState_t& s = shadowCacheState;
	const idRenderWorldLocal* world = viewDef->renderWorld;
	const int mapHash = world->mapName.FileNameHash();
	if( s.world != world || s.mapHash != mapHash || s.mapTimeStamp != world->mapTimeStamp
			|| ( r_shadowCacheResetOnReload.GetBool() && s.worldSerial != world->shadowCacheWorldSerial ) )
	{
		s.world = world;
		s.mapHash = mapHash;
		s.mapTimeStamp = world->mapTimeStamp;
		s.worldSerial = world->shadowCacheWorldSerial;
		s.mapStartFrame = tr.frameCount;
		s.mapStartId = world->nextUniqueId;
		s.epoch++;
		s.settings = R_ShadowCacheSettings();
		s.recsHigh = 0;
		s.totalRebuilt = 0;
		s.totalRepaired = 0;
		s.totalSunRebuilt = 0;
		s.totalSunScrolled = 0;
		s.totalSunRepaired = 0;
		s.totalSunAdded = 0;
		s.totalSunLost = 0;
		s.totalSunGathers = 0;
		s.totalEvicted = 0;
		s.changes.total = 0;
		s.changesShown = 0;
		s.atlasCells = 0;
		s.cellsUsed = 0;
		memset( s.cellOwner, 0, sizeof( s.cellOwner ) );
		memset( s.recs, 0, sizeof( s.recs ) );
		memset( &s.sun, 0, sizeof( s.sun ) );
	}

	// the cache atlas may have been created again at another size ( r_shadowCacheSize, an image reload ): no
	// place handed out in the old one stands. ( This thread may read the image: it is written only between
	// two frames, by the engine's start, a reloadImages or R_ShadowCachePublish )
	const int atlasSide = globalImages->shadowCacheAtlasImage->GetUploadWidth() / SHADOWCACHE_CELL;
	const int atlasCells = Min( atlasSide * atlasSide, SHADOWCACHE_MAX_CELLS );
	if( atlasCells != s.atlasCells )
	{
		for( int i = 0; i < s.recsHigh; i++ )
		{
			if( s.recs[i].uniqueId != 0 )
			{
				R_ShadowCacheFreePlace( s.recs[i] );
			}
		}
		memset( s.cellOwner, 0, sizeof( s.cellOwner ) );
		s.cellsUsed = 0;
		s.atlasCells = atlasCells;
		s.epoch++;
		if( r_shadowCacheLog.GetBool() )
		{
			// S3b: the capacity, stated ( D77 ): six faces of a point light take 96 cells at 512, 24 at 256, 6 at 128
			common->Printf( "shadowCache: cache atlas %d x %d, %d cells: room for the six faces of %d point lights at 512, %d at 256, %d at 128\n",
							atlasSide * SHADOWCACHE_CELL, atlasSide * SHADOWCACHE_CELL, atlasCells, atlasCells / 96, atlasCells / 24, atlasCells / 6 );
		}
	}

	const unsigned int settings = R_ShadowCacheSettings();
	if( settings != s.settings )
	{
		s.settings = settings;
		s.epoch++;
	}
	if( c_materialFrees != s.materialFrees )
	{
		// a material was parsed again ( reloadDecls ) or purged: what it casts may have changed
		s.materialFrees = c_materialFrees;
		s.epoch++;
	}
	if( r_shadowCacheFlush.GetBool() )
	{
		// every place is given up as well, so that the next frames place the maps as a first run does
		r_shadowCacheFlush.SetBool( false );
		for( int i = 0; i < s.recsHigh; i++ )
		{
			if( s.recs[i].uniqueId != 0 )
			{
				R_ShadowCacheFreePlace( s.recs[i] );
			}
		}
		s.epoch++;
	}
	if( s.missesPublished != s.missesSeen )
	{
		if( s.missesPublished - s.missesSeen > SHADOWCACHE_MISS_RING )
		{
			s.epoch++;		// more misses than the ring holds ( the cache images were lost ): every map again
		}
		else
		{
			for( unsigned int m = s.missesSeen; m != s.missesPublished; m++ )
			{
				R_ShadowCacheMissed( s.missedPublished[m & ( SHADOWCACHE_MISS_RING - 1 )] );
			}
		}
		s.missesSeen = s.missesPublished;
	}

	s.reused = 0;
	s.rebuilt = 0;
	s.repaired = 0;
	s.waiting = 0;
	s.moving = 0;
	s.sunReused = 0;
	s.sunRebuilt = 0;
	s.sunScrolled = 0;
	s.sunRepaired = 0;
	s.sunAdded = 0;
	s.lost = 0;
	s.evicted = 0;
	s.turns = 0;
	s.costBuilt = 0;
}

/*
==========================================================================================

S2a: the snapshot, the atlas plan and the caster bits

==========================================================================================
*/

shadowCachePlanStats_t shadowCachePlan;

// The lights ShadowAtlasPass gives tiles to, by the same four tests in the same order;
// they must stay in step ( the three loops of idRenderBackend::ShadowAtlasPass ). The plan and the op
// emission call this while every light's shadowOp is still 0, so "has a shadow map" means "has a caster in
// this view's chain". A cached light's chain keeps its static surfaces ( a missed copy is then drawn as the
// engine draws the chain without the cache ), so the test stays what it is.
bool R_ShadowCacheLightHasUnits( const viewLight_t* vLight )
{
	if( vLight->lightShader->IsFogLight() || vLight->lightShader->IsBlendLight() )
	{
		return false;
	}
	return R_ViewLightIsLit( vLight ) && R_ViewLightHasShadowMap( vLight );
}

// How many maps the atlas pass draws for the light; the same sides as its tile
// collection, and the two must stay in step.
int R_ShadowCacheNumSides( const viewLight_t* vLight, const shadowSkipSet_t& skipSet )
{
	if( vLight->parallel )
	{
		return skipSet.shadowMapSplits + 1;
	}
	if( vLight->pointLight )
	{
		return ( skipSet.shadowMapSingleSide != -1 ) ? 1 : 6;
	}
	return 1;
}

/*
=====================
R_ShadowCachePlanAtlas

Fits the view's shadow maps into the per-frame atlas before anything is drawn ( S86, D77 ).
While the demand exceeds the atlas, the least important light that is still above the
smallest size goes down one size; only when every light is at the smallest size is the
least important one dropped. Importance is the light's scissor area, ties go against the
larger map and then against the light later in the view's list. Every size is a power of
two, so a demand at or below the atlas's area always packs largest first ( with the
engine's atlas of 8192 and tiles of 128 to 1024 ). It writes
viewLight_t::shadowLOD ( D43 ).
=====================
*/
static ID_INLINE byte R_ShadowPopcount6( const byte mask )
{
	byte c = 0;
	for( int s = 0; s < 6; s++ )
	{
		c += ( byte )( ( mask >> s ) & 1u );
	}
	return c;
}

struct shadowAtlasPlanEntry_t
{
	viewLight_t*	vLight;
	int				cachedSize;				// rec.size when eligible for direct-cache reuse at current shadowLOD, else 0
	byte			allocMask;				// conservative allocated sides bitmask
	byte			directExemptMask;		// conservative direct-sampled sides bitmask (0 transient atlas cost while res == cachedSize)
	byte			totalAllocSides;		// popcount( allocMask )
	byte			currentTransientSides;	// popcount( allocMask & ~directExemptMask )
};

void R_ShadowCachePlanAtlas( viewDef_t* viewDef )
{
	const shadowSkipSet_t& skipSet = viewDef->shadowSkipSet;
	const int64 atlasSize = r_shadowMapAtlasSize.GetInteger();
	const int64 capacity = atlasSize * atlasSize;
	const int smallest = shadowMapResolutions[MAX_SHADOWMAP_RESOLUTIONS - 1];

	int numEntries = 0;
	for( const viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( R_ShadowCacheLightHasUnits( vLight ) )
		{
			numEntries++;
		}
	}
	if( numEntries == 0 )
	{
		return;
	}

	const shadowCacheState_t& s = shadowCacheState;
	const bool prioTransient = r_shadowCacheTransientBypass.GetBool();
	const int staticFrames = r_shadowCacheStaticFrames.GetInteger();
	const bool reuse = r_shadowCacheReuse.GetBool();
	const bool directEnabled = r_shadowCacheDirectSample.GetBool() && reuse
							   && r_shadowCache.GetInteger() >= 2
							   && shadowMapResolutions[MAX_SHADOWMAP_RESOLUTIONS - 1] == SHADOWCACHE_CELL
							   && globalImages->shadowCacheAtlasImage != NULL
							   && globalImages->shadowCacheAtlasImage->IsLoaded();
	const bool s2CullEnabled = r_shadowFaceFrustumCull.GetBool();
	const bool s2CachedEnabled = s2CullEnabled && r_shadowCacheS2Cull.GetBool();
	idPlane s2Planes[5];
	float s2FaceTan = 1.0f;
	if( s2CullEnabled )
	{
		R_ShadowSetupS2Frustum( viewDef, skipSet.shadowMapFrustumFOV, s2Planes, s2FaceTan );
	}
	const float casterFaceTan = idMath::Tan( skipSet.shadowMapFrustumFOV * idMath::PI / 360.0f ) * 1.01f;

	// WP-RR6 (R-15a): pre-planner pass over viewLights computing conservative allocMask (S2 frustum cull)
	// and conservative direct-cache exemption BEFORE summing transient atlas demand.
	shadowAtlasPlanEntry_t* entries = ( shadowAtlasPlanEntry_t* )R_FrameAlloc( numEntries * sizeof( shadowAtlasPlanEntry_t ) );
	int entryIdx = 0;
	int64 demand = 0;

	for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )
	{
		if( !R_ShadowCacheLightHasUnits( vLight ) )
		{
			continue;
		}

		const int res = shadowMapResolutions[vLight->shadowLOD];
		const int numSides = R_ShadowCacheNumSides( vLight, skipSet );
		const idRenderLightLocal* light = vLight->lightDef;

		bool canDirectReuse = false;
		const shadowCacheLightRec_t* directRec = NULL;
		if( directEnabled && !vLight->parallel && !( vLight->pointLight && skipSet.shadowMapSingleSide != -1 )
				&& s.world != NULL && light != NULL && light->world == s.world
				&& light->index >= 0 && light->index < SHADOWCACHE_MAX_LIGHTS && light->uniqueId != 0
				&& !( prioTransient && ( light->parms.dynamicShadowFlags & RL_DYNSHADOW_TRANSIENT ) != 0 )
				&& !light->transitionInteractionPending )
		{
			const shadowCacheLightRec_t& rec = s.recs[light->index];
			if( rec.uniqueId == light->uniqueId && rec.valid && !rec.repair && rec.epoch == s.epoch
					&& rec.size > 0 && rec.size == res && rec.numSides == numSides
					&& rec.builtFrame > 0 && rec.builtFrame < tr.frameCount
					&& tr.frameCount - rec.shapeFrame >= staticFrames )
			{
				int begin = 0, end = 0;
				bool touched = !R_ShadowCacheChangesSince( s.changes, rec.changesSeen, begin, end );
				for( int n = begin; n < end && !touched; n++ )
				{
					touched = light->globalLightBounds.IntersectsBounds( s.changes.oldBounds[n & ( SHADOWCACHE_MAX_CHANGES - 1 )] );
				}
				if( !touched && R_ShadowCacheDoorSignature( light ) == rec.doorSig )
				{
					canDirectReuse = true;
					directRec = &rec;
				}
			}
		}

		// Conservative allocated sides bitmask matching ShadowAtlasPass S2 eligibility rules:
		// for 6-face omni lights with shadowFullGather == true OR (s2CullEnabled && !s2CachedEnabled),
		// conservatively charge 0x3F so an uncached/fallback light never overflows the atlas.
		byte allocMask = 0;
		if( vLight->parallel )
		{
			allocMask = ( byte )( ( 1u << numSides ) - 1u );
		}
		else if( vLight->pointLight )
		{
			if( skipSet.shadowMapSingleSide != -1 )
			{
				allocMask = ( byte )( 1u << idMath::ClampInt( 0, 5, skipSet.shadowMapSingleSide ) );
			}
			else if( !s2CullEnabled || !s2CachedEnabled || vLight->shadowFullGather )
			{
				allocMask = 0x3F;
			}
			else
			{
				allocMask = R_ShadowComputeAllocatedSides( vLight, s2Planes, s2FaceTan, 4.0f, 0x3F );
			}
		}
		else
		{
			allocMask = 0x01;
		}

		byte directExemptMask = 0;
		int cachedSize = 0;
		if( canDirectReuse && directRec != NULL && allocMask != 0 )
		{
			const bool cube = vLight->pointLight && skipSet.shadowMapSingleSide == -1;
			const int heldThrough = directRec->heldThrough;
			byte activeSides = 0;
			const viewEntity_t* lastSpace = NULL;
			bool lastSpaceCacheable = false;
			bool lastSpaceIdentity3x3 = false;

			for( const drawSurf_t* surf = vLight->globalShadows; surf != NULL; surf = surf->nextOnLight )
			{
				const srfTriangles_t* tri = surf->frontEndGeo;
				if( tri == NULL || surf->space == NULL )
				{
					activeSides |= allocMask;
					break;
				}
				if( surf->space != lastSpace )
				{
					lastSpace = surf->space;
					const float* m = surf->space->modelMatrixRel;
					lastSpaceIdentity3x3 = ( m[0] == 1.0f && m[5] == 1.0f && m[10] == 1.0f
										  && m[1] == 0.0f && m[2] == 0.0f && m[4] == 0.0f
										  && m[6] == 0.0f && m[8] == 0.0f && m[9] == 0.0f );
					const idRenderEntityLocal* def = surf->space->entityDef;
					lastSpaceCacheable = ( def != NULL ) && R_ShadowCacheEntityCacheable( def )
										 && R_ShadowCacheInUnit( R_ShadowCacheLastChanged( def ), staticFrames, heldThrough );
				}
				const bool isStatic = lastSpaceCacheable && surf->material != NULL && R_ShadowCacheSurfaceCacheable( surf->material );
				if( isStatic )
				{
					continue;
				}
				if( !cube )
				{
					activeSides |= 0x01;
					break;		// spot light has one side: first dynamic caster saturates it
				}

				idBounds box;
				if( lastSpaceIdentity3x3 && !tri->bounds.IsCleared() )
				{
					const float* m = surf->space->modelMatrixRel;
					const idVec3 t( m[12], m[13], m[14] );
					box[0] = tri->bounds[0] + t;
					box[1] = tri->bounds[1] + t;
				}
				else
				{
					idVec3 corners[8];
					tri->bounds.ToPoints( corners );
					box.Clear();
					for( int j = 0; j < 8; j++ )
					{
						idVec3 p;
						R_LocalPointToGlobal( surf->space->modelMatrixRel, corners[j], p );
						box.AddPoint( p );
					}
				}
				const idVec3 lo = box[0] - vLight->globalLightOrigin;
				const idVec3 hi = box[1] - vLight->globalLightOrigin;
				for( int axis = 0; axis < 3; axis++ )
				{
					const int u = ( axis + 1 ) % 3;
					const int v = ( axis + 2 ) % 3;
					const float along[2] = { hi[axis], -lo[axis] };
					for( int sideIdx = 0; sideIdx < 2; sideIdx++ )
					{
						const float halfWidth = along[sideIdx] * casterFaceTan;
						if( along[sideIdx] > 0.0f && lo[u] <= halfWidth && hi[u] >= -halfWidth && lo[v] <= halfWidth && hi[v] >= -halfWidth )
						{
							activeSides |= ( byte )( 1u << ( axis * 2 + sideIdx ) );
						}
					}
				}
				if( ( allocMask & ~activeSides ) == 0 )
				{
					break;
				}
			}

			directExemptMask = ( byte )( allocMask & ~activeSides );
			cachedSize = ( directExemptMask != 0 ) ? directRec->size : 0;
		}

		shadowAtlasPlanEntry_t& entry = entries[entryIdx++];
		entry.vLight = vLight;
		entry.cachedSize = cachedSize;
		entry.allocMask = allocMask;
		entry.directExemptMask = directExemptMask;
		entry.totalAllocSides = R_ShadowPopcount6( allocMask );
		entry.currentTransientSides = R_ShadowPopcount6( ( byte )( allocMask & ~directExemptMask ) );
		demand += ( int64 )entry.currentTransientSides * ( int64 )res * ( int64 )res;
	}
	assert( entryIdx == numEntries );

	while( demand > capacity )
	{
		// the victim: among the lights with transient atlas demand above the smallest size, lowest cache tier first
		// (transient < uncached < cached), then smallest scissor area, larger map, and later light in the view's list.
		shadowAtlasPlanEntry_t* victimEntry = NULL;
		bool victimShrinks = false;
		int victimTier = 0;
		int victimArea = 0;
		int victimRes = 0;
		for( int i = 0; i < numEntries; i++ )
		{
			shadowAtlasPlanEntry_t& entry = entries[i];
			viewLight_t* vLight = entry.vLight;
			if( vLight->shadowLOD < 0 || entry.currentTransientSides == 0 )
			{
				continue;
			}
			const int res = shadowMapResolutions[vLight->shadowLOD];
			const bool shrinks = res > smallest;
			int tier = 1;
			if( prioTransient )
			{
				const idRenderLightLocal* light = vLight->lightDef;
				if( light != NULL && ( light->parms.dynamicShadowFlags & RL_DYNSHADOW_TRANSIENT ) != 0 )
				{
					tier = 0;
				}
				else if( vLight->isPrimarySun && vLight->parallel )
				{
					tier = 2;
				}
				else if( s.world != NULL && light != NULL && light->world == s.world && light->index >= 0 && light->index < SHADOWCACHE_MAX_LIGHTS && light->uniqueId != 0 )
				{
					const shadowCacheLightRec_t& rec = s.recs[light->index];
					if( rec.uniqueId == light->uniqueId && rec.valid && rec.epoch == s.epoch && rec.size == res && tr.frameCount - rec.shapeFrame >= staticFrames )
					{
						tier = 2;
					}
				}
			}
			const int area = Max( 0, vLight->scissorRect.x2 - vLight->scissorRect.x1 + 1 ) * Max( 0, vLight->scissorRect.y2 - vLight->scissorRect.y1 + 1 );
			bool better;
			if( victimEntry == NULL || shrinks != victimShrinks )
			{
				better = ( victimEntry == NULL ) || shrinks;
			}
			else if( tier != victimTier )
			{
				better = tier < victimTier;
			}
			else if( area != victimArea )
			{
				better = area < victimArea;
			}
			else
			{
				better = res >= victimRes;
			}
			if( better )
			{
				victimEntry = &entry;
				victimShrinks = shrinks;
				victimTier = tier;
				victimArea = area;
				victimRes = res;
			}
		}
		if( victimEntry == NULL )
		{
			break;
		}

		viewLight_t* victim = victimEntry->vLight;
		if( victimShrinks )
		{
			// one size down: the next level with a smaller map ( two levels share one size )
			int level = victim->shadowLOD;
			while( shadowMapResolutions[level] == victimRes )
			{
				level++;
			}
			const int64 newRes = shadowMapResolutions[level];
			const int64 oldCharge = ( int64 )victimEntry->currentTransientSides * ( int64 )victimRes * ( int64 )victimRes;
			// WP-RR6 (R-15a): shrinking a cached victim below its cached size disables direct-cache reuse,
			// so re-charge its previously exempted static sides back into transient atlas demand.
			if( victimEntry->cachedSize != 0 && newRes < victimEntry->cachedSize )
			{
				victimEntry->directExemptMask = 0;
				victimEntry->cachedSize = 0;
				victimEntry->currentTransientSides = victimEntry->totalAllocSides;
			}
			const int64 newCharge = ( int64 )victimEntry->currentTransientSides * newRes * newRes;
			demand += ( newCharge - oldCharge );
			victim->shadowLOD = level;
			if( victim->shadowSoftHalvings < MAX_SHADOWMAP_RESOLUTIONS - 1 )
			{
				victim->shadowSoftHalvings++;
			}
			shadowCachePlan.demoted++;
		}
		else
		{
			demand -= ( int64 )victimEntry->currentTransientSides * ( int64 )victimRes * ( int64 )victimRes;
			victimEntry->directExemptMask = 0;
			victimEntry->cachedSize = 0;
			victimEntry->currentTransientSides = 0;
			victim->shadowLOD = -1;
			shadowCachePlan.dropped++;
		}
	}
}

/*
=====================
R_ShadowCacheFullGather

Does this light draw its static shadow maps this frame, so that its chain must hold every
cacheable caster of its volume? S3a: without reuse, every shadow-casting light of the main view
that could be cached; with reuse, a light only while its static maps may be built this frame
( R_ShadowCacheWantsGather, and for the sun R_ShadowCacheSunWantsGather ). Called from the light
job ( R_AddSingleLight ), which may run in parallel: it only reads; the model job reads the flag it sets.
=====================
*/
bool R_ShadowCacheFullGather( const viewDef_t* viewDef, const idRenderLightLocal* light )
{
	if( r_shadowCache.GetInteger() < 2 || !viewDef->isMainView || ( viewDef->renderView.rdflags & RDF_NOSHADOWS ) != 0 )
	{
		return false;
	}
	if( r_skipShadows.GetBool() || !r_useShadowAtlas.GetBool() )
	{
		return false;
	}
	// a point light restricted to one face is drawn uncached ( the same test is in pass 1 of R_ShadowCacheEmitOps )
	if( !light->parms.parallel && light->parms.pointLight && r_shadowMapSingleSide.GetInteger() != -1 )
	{
		return false;
	}
	// of the parallel lights only the primary sun is cached ( D42 )
	if( !light->LightCastsShadows() || ( light->parms.parallel && !light->isPrimarySun ) )
	{
		return false;
	}
	if( r_shadowCacheTransientBypass.GetBool() && ( light->parms.dynamicShadowFlags & RL_DYNSHADOW_TRANSIENT ) != 0 )
	{
		return false;
	}
	// S3a: without reuse every static map is drawn every frame; with it a light gathers in full only while
	// its static maps may be built this frame ( the sun: its windows may have moved with the view )
	if( !r_shadowCacheReuse.GetBool() )
	{
		return true;
	}
	if( light->parms.parallel )
	{
		return R_ShadowCacheSunWantsGather( viewDef, light );
	}
	return R_ShadowCacheWantsGather( light );
}

/*
=====================
R_ShadowCacheEntityCacheable

Can this entity's shadow go into a static map at all ( D44 as amended )? Its
geometry must stay the same until the game updates the entity: a static model, no callback,
no joints. A model with LOD siblings draws another model per view, and an entity with a
camera-dependent shadow cull comes and goes with the camera: both stay active.
An entity whose shadow is left out of one view or one light stays active too. Whether it
has held still long enough is S3a's test.
=====================
*/
bool R_ShadowCacheEntityCacheable( const idRenderEntityLocal* def )
{
	const renderEntity_t& parms = def->parms;
	const idRenderModel* model = parms.hModel;
	if( model == NULL || model->IsDynamicModel() != DM_STATIC )
	{
		return false;
	}
	if( parms.callback != NULL || parms.joints != NULL || parms.noShadow )
	{
		return false;
	}
	// WP-RR10: wounded entities perforate shadows dynamically and must stay active casters
	if( def->woundSlot != 0u )
	{
		return false;
	}
	// H7: the game flags an entity whose geometry moves on its own ( a destructible, an adaptive-subdiv
	// surface, GPU cloth, a debris shard ) so its shadow is never left in a static map
	if( ( parms.entityFlags & ( RE_FLAG_NO_STATIC_SHADOW_CACHE | RE_FLAG_GPU_CLOTH | RE_FLAG_DEBRIS_PIECE ) ) != 0 )
	{
		return false;
	}
	if( model->NumLods() > 0 )
	{
		return false;
	}
	// the cullShadow distance cull ( R_CullEntityDistance ) depends on the camera: an entity it can
	// remove is not cacheable, so it stays an active caster
	if( parms.cullShadow && r_distanceCull.GetBool() && !model->IsStaticWorldModel() && !parms.weaponDepthHack && parms.modelDepthHack == 0.0f && model->DepthHack() == 0.0f )
	{
		return false;
	}
	if( parms.suppressShadowInViewID != 0 || parms.suppressShadowInLightID != 0 )
	{
		return false;
	}
	return true;
}

// a material that moves its own geometry ( a deform ) or whose alpha test can change by itself
// ( perforated with registers that are not constant, or perforated with a cinematic stage ) is
// drawn with the active casters even on a static entity
bool R_ShadowCacheSurfaceCacheable( const idMaterial* shader )
{
	// a material with LOD keywords is skipped by its distance from the camera ( R_AddSingleModel ): it comes
	// and goes with the view, like a model with LOD siblings ( D44 )
	if( shader->IsLOD() )
	{
		return false;
	}
	if( shader->Deform() != DFRM_NONE )
	{
		return false;
	}
	// WP-RR9: swaying foliage/tarps deform in vertex shaders every frame and must never freeze into static shadow-cache tiles
	if( shader->HasWindSway() )
	{
		return false;
	}
	if( shader->Coverage() == MC_PERFORATED )
	{
		if( shader->ConstantRegisters() == NULL )
		{
			return false;
		}
		// a stage whose texture is a cinematic ( a videoMap ) changes the alpha test every frame without any
		// register: the static map would be stale the frame after it was built
		for( int i = 0; i < shader->GetNumStages(); i++ )
		{
			if( shader->GetStage( i )->texture.cinematic != NULL )
			{
				return false;
			}
		}
	}
	return true;
}

/*
=====================
R_ShadowCacheLightCacheable

May this light's units be cached in this view? S3a: local lights are decided by their
records ( R_ShadowCacheEmitOps ), so this is reached for the parallel lights only: the
primary sun, and only with its windows placed. Whether its chain holds every static caster
is the emitter's question: it draws the sun without the cache when a cascade must be drawn
again and the chain was not gathered in full.
=====================
*/
bool R_ShadowCacheLightCacheable( const viewDef_t* viewDef, const viewLight_t* vLight )
{
	return vLight->isPrimarySun && viewDef->shadowCacheView != NULL;
}

// cell ( x, y ) of a Z-order ( Morton ) index: x from the even bits, y from the odd ones
void R_ShadowCacheMortonDecode( int index, int& x, int& y )
{
	x = 0;
	y = 0;
	for( int bit = 0; bit < 15; bit++ )
	{
		x |= ( ( index >> ( 2 * bit ) ) & 1 ) << bit;
		y |= ( ( index >> ( 2 * bit + 1 ) ) & 1 ) << bit;
	}
}

// S3b: how many surfaces of the light's chain would be in static maps built this frame: the casters a cached
// copy saves from being drawn every frame. The measure of what the maps are worth ( R_ShadowCacheValue ) and
// of what a build costs ( R_ShadowCacheCost ), D77. The same tests, in the same order, as the static bit of
// R_ShadowCacheCasterBits for a map built this frame. Only asked of a chain gathered in full.
int R_ShadowCacheCountStatic( const viewLight_t* vLight, int staticFrames, bool reuse )
{
	int count = 0;
	const viewEntity_t* lastSpace = NULL;		// the surfaces of one entity follow one another in the chain
	bool lastSpaceStatic = false;
	for( const drawSurf_t* surf = vLight->globalShadows; surf != NULL; surf = surf->nextOnLight )
	{
		if( surf->frontEndGeo == NULL || surf->space == NULL )
		{
			continue;
		}
		if( surf->space != lastSpace )
		{
			lastSpace = surf->space;
			const idRenderEntityLocal* def = surf->space->entityDef;
			lastSpaceStatic = def != NULL && R_ShadowCacheEntityCacheable( def )
							  && ( !reuse || R_ShadowCacheIsStatic( tr.frameCount, R_ShadowCacheLastChanged( def ), staticFrames ) );
		}
		if( lastSpaceStatic && surf->material != NULL && R_ShadowCacheSurfaceCacheable( surf->material ) )
		{
			count++;
		}
	}
	return count;
}

/*
=====================
R_ShadowCacheBuild

S3b: orders the static maps of a pick's light built this frame, at the engine's pick: a cached
map is shown only at the size the engine picks ( a smaller one would lower the shadow's
resolution; a larger one copied reduced keeps the polygon offset of its own texels and shows
acne on surfaces the light grazes ). Where the record's maps have another size, or it has no
place, a place is searched ( R_ShadowCachePlace ). False = none was found and nothing is built:
the light is drawn without the cache, keeps the maps it has when they are for as many sides
( the pick may come back to them ), and asks again in a while.
=====================
*/
bool R_ShadowCacheBuild( shadowCachePick_t& pick )
{
	shadowCacheState_t& s = shadowCacheState;
	shadowCacheLightRec_t& rec = *pick.rec;
	if( rec.size != 0 && rec.numSides != pick.sides )
	{
		R_ShadowCacheFreePlace( rec );		// maps for another number of sides are of no use
	}
	if( rec.size != pick.size
			&& !R_ShadowCachePlace( rec, pick.size, pick.sides, R_ShadowCacheValue( pick.casters, pick.size, pick.sides ), false, true ) )
	{
		rec.retryFrame = tr.frameCount + SHADOWCACHE_RETRY_FRAMES;		// no place for maps of the pick's size: ask again in a while
		shadowCachePlan.uncachedLights++;
		return false;
	}
	if( rec.repair )
	{
		s.repaired++;
		s.totalRepaired++;
	}
	else
	{
		s.rebuilt++;
		s.totalRebuilt++;
	}
	rec.casters = pick.casters;
	rec.serial = s.nextSerial + 1;
	s.nextSerial += rec.numSides;
	rec.builtFrame = tr.frameCount;
	rec.heldThrough = tr.frameCount;
	rec.epoch = s.epoch;
	rec.doorSig = pick.doorSig;
	rec.wantSince = 0;
	rec.repair = false;
	rec.valid = true;
	return true;
}

