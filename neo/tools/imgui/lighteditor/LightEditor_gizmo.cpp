/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015 Daniel Gibson
Copyright (C) 2020-2023 Robert Beckebans

This file is part of the Doom 3 GPL Source Code ("Doom 3 Source Code").

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "LightEditor.h"

#include "../imgui/BFGimgui.h"

#include "renderer/Material.h"
#include "renderer/Image.h"

#include "../../renderer/Emitter.h"

#include "LightEditor_local.h"

namespace ImGuiTools
{

// ---- Geometry proportions & hit-test constants ----
static constexpr float	GIZMO_CUBE_HALF			= 0.27f;
static constexpr float	GIZMO_RING_RADIUS		= 0.72f;
static constexpr float	GIZMO_ARROW_START		= GIZMO_CUBE_HALF;
static constexpr float	GIZMO_ARROW_SHAFT		= 0.96f;
static constexpr float	GIZMO_ARROW_TIP			= 1.20f;
static constexpr float	GIZMO_CONE_RADIUS		= 0.075f;
static constexpr int	GIZMO_RING_SEGMENTS		= 64;
static constexpr int	GIZMO_CONE_SEGMENTS		= 12;

static constexpr float	GIZMO_HIT_CORNER_PX		= 8.0f;
static constexpr float	GIZMO_HIT_ARROW_PX		= 9.5f;
static constexpr float	GIZMO_HIT_RING_PX		= 8.5f;
static constexpr float	GIZMO_FACE_CULL_DOT		= 0.05f;

// 6 cube faces in enum order: +X, -X, +Y, -Y, +Z, -Z
struct GizmoFaceDesc
{
	int		axis;
	float	sign;
	int		corners[4];
};

static const GizmoFaceDesc GIZMO_FACES[6] =
{
	{ 0,  1.0f, { 1, 3, 7, 5 } },	// GIZMO_INTENSITY_FACE_PX
	{ 0, -1.0f, { 0, 4, 6, 2 } },	// GIZMO_INTENSITY_FACE_NX
	{ 1,  1.0f, { 2, 6, 7, 3 } },	// GIZMO_INTENSITY_FACE_PY
	{ 1, -1.0f, { 0, 1, 5, 4 } },	// GIZMO_INTENSITY_FACE_NY
	{ 2,  1.0f, { 4, 5, 7, 6 } },	// GIZMO_INTENSITY_FACE_PZ
	{ 2, -1.0f, { 0, 2, 3, 1 } }	// GIZMO_INTENSITY_FACE_NZ
};

static const int GIZMO_CUBE_EDGES[12][2] =
{
	{ 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 },
	{ 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 },
	{ 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
};

static bool IsTranslatePart( ELightGizmoPart p )
{
	return p >= GIZMO_TRANSLATE_X && p <= GIZMO_TRANSLATE_Z;
}

static bool IsRotatePart( ELightGizmoPart p )
{
	return p >= GIZMO_ROTATE_X && p <= GIZMO_ROTATE_Z;
}

static bool IsScaleCornerPart( ELightGizmoPart p )
{
	return p >= GIZMO_SCALE_CORNER_0 && p <= GIZMO_SCALE_CORNER_7;
}

static bool IsIntensityFacePart( ELightGizmoPart p )
{
	return p >= GIZMO_INTENSITY_FACE_PX && p <= GIZMO_INTENSITY_FACE_NZ;
}

static idVec3 GizmoCornerWorld( const idVec3& center, const idMat3& frameAxes, float halfExtent, int cornerIdx )
{
	const float sx = ( cornerIdx & 1 ) ? 1.0f : -1.0f;
	const float sy = ( cornerIdx & 2 ) ? 1.0f : -1.0f;
	const float sz = ( cornerIdx & 4 ) ? 1.0f : -1.0f;
	return center + ( frameAxes[0] * sx + frameAxes[1] * sy + frameAxes[2] * sz ) * halfExtent;
}

// A cube corner is front-visible (not occluded behind the cube) iff at least one of its 3 incident faces is front-facing
static bool GizmoCornerFrontVisible( const idMat3& frameAxes, const idVec3& toCam, int cornerIdx )
{
	const float sx = ( cornerIdx & 1 ) ? 1.0f : -1.0f;
	const float sy = ( cornerIdx & 2 ) ? 1.0f : -1.0f;
	const float sz = ( cornerIdx & 4 ) ? 1.0f : -1.0f;
	return ( ( frameAxes[0] * sx ) * toCam > GIZMO_FACE_CULL_DOT )
		   || ( ( frameAxes[1] * sy ) * toCam > GIZMO_FACE_CULL_DOT )
		   || ( ( frameAxes[2] * sz ) * toCam > GIZMO_FACE_CULL_DOT );
}

// Right-handed Rodrigues rotation around unitAxis by angleRad (CCW looking from +unitAxis toward origin;
// matches idAngles yaw about +Z and atan2( v . (axis x start), v . start ) on the ring plane).
static idVec3 RotateVecRightHanded( const idVec3& v, const idVec3& unitAxis, float angleRad )
{
	float s, c;
	idMath::SinCos( angleRad, s, c );
	return v * c + unitAxis.Cross( v ) * s + unitAxis * ( ( unitAxis * v ) * ( 1.0f - c ) );
}

// 2D distance from point p to segment [a, b], plus segment parameter t in [0, 1]
static float DistPointToSegment2D( const idVec2& p, const idVec2& a, const idVec2& b, float& outT )
{
	const idVec2 ab = b - a;
	const float lenSqr = ab.LengthSqr();
	if( lenSqr <= 1e-6f )
	{
		outT = 0.0f;
		return ( p - a ).Length();
	}
	const float t = idMath::ClampFloat( 0.0f, 1.0f, ( ( p - a ) * ab ) / lenSqr );
	outT = t;
	const idVec2 closest = a + ab * t;
	return ( p - closest ).Length();
}

static float Cross2D( const idVec2& a, const idVec2& b )
{
	return a.x * b.y - a.y * b.x;
}

static bool PointInTriangle2D( const idVec2& p, const idVec2& a, const idVec2& b, const idVec2& c )
{
	const float c0 = Cross2D( b - a, p - a );
	const float c1 = Cross2D( c - b, p - b );
	const float c2 = Cross2D( a - c, p - c );
	const bool hasNeg = ( c0 < -1e-4f ) || ( c1 < -1e-4f ) || ( c2 < -1e-4f );
	const bool hasPos = ( c0 >  1e-4f ) || ( c1 >  1e-4f ) || ( c2 >  1e-4f );
	return !( hasNeg && hasPos );
}

static bool PointInQuad2D( const idVec2& p, const idVec2 q[4] )
{
	bool hasNeg = false;
	bool hasPos = false;
	for( int i = 0; i < 4; i++ )
	{
		const idVec2& a = q[ i ];
		const idVec2& b = q[ ( i + 1 ) & 3 ];
		const float cr = Cross2D( b - a, p - a );
		if( cr < -1e-4f )
		{
			hasNeg = true;
		}
		else if( cr > 1e-4f )
		{
			hasPos = true;
		}
	}
	return !( hasNeg && hasPos );
}

// Closest parameter t on 3D line (lineOrigin + t * lineDir) to ray (rayOrigin + u * rayDir).
// Returns false if ray and line are nearly parallel or intersection falls behind ray origin.
static bool ClosestPointParamOnLineToRay( const idVec3& rayOrigin, const idVec3& rayDir,
		const idVec3& lineOrigin, const idVec3& lineDir, float& outT )
{
	const float b = lineDir * rayDir;
	if( idMath::Fabs( b ) > 0.985f )
	{
		return false;
	}
	const float denom = 1.0f - b * b;
	if( denom <= 1e-5f )
	{
		return false;
	}
	const idVec3 w0 = lineOrigin - rayOrigin;
	const float d = lineDir * w0;
	const float e = rayDir * w0;
	const float t = ( b * e - d ) / denom;
	const float u = e + b * t;
	if( u <= 1e-3f )
	{
		return false;
	}
	outT = t;
	return true;
}

// Ensure CW winding in screen space (+X right, +Y down) for clean Dear ImGui anti-aliased convex polygon fills
static void AddConvexPolyFilledCW( ImDrawList* dl, const ImVec2* pts, int count, ImU32 col )
{
	if( count < 3 || count > 16 )
	{
		return;
	}
	float signedArea2 = 0.0f;
	for( int i = 0; i < count; i++ )
	{
		const ImVec2& a = pts[ i ];
		const ImVec2& b = pts[ ( i + 1 ) % count ];
		signedArea2 += a.x * b.y - b.x * a.y;
	}
	if( signedArea2 >= 0.0f )
	{
		dl->AddConvexPolyFilled( pts, count, col );
	}
	else
	{
		ImVec2 rev[16];
		for( int i = 0; i < count; i++ )
		{
			rev[ i ] = pts[ count - 1 - i ];
		}
		dl->AddConvexPolyFilled( rev, count, col );
	}
}

static ImU32 AxisColor( int axis, float alphaScale, bool highlighted )
{
	const int a = idMath::ClampInt( 0, 255, ( int )( 255.0f * alphaScale ) );
	if( highlighted )
	{
		return IM_COL32( 255, 224, 96, a );
	}
	switch( axis )
	{
		case 0:
			return IM_COL32( 235, 78, 78, a );
		case 1:
			return IM_COL32( 78, 215, 98, a );
		default:
			return IM_COL32( 78, 148, 252, a );
	}
}

static ImU32 ScaleColorAlpha( ImU32 col, float factor )
{
	const int a = ( int )( ( ( col >> IM_COL32_A_SHIFT ) & 0xFF ) * factor );
	const int ca = idMath::ClampInt( 0, 255, a );
	return ( col & ~( 0xFFu << IM_COL32_A_SHIFT ) ) | ( ( ImU32 )ca << IM_COL32_A_SHIFT );
}

static void DrawGizmoPill( ImDrawList* dl, const ImVec2& anchor, const char* text, ImU32 borderCol, float displayW, float displayH )
{
	const ImVec2 pad( 8.0f, 4.0f );
	const ImVec2 textSize = ImGui::CalcTextSize( text );
	const ImVec2 boxSize( textSize.x + pad.x * 2.0f, textSize.y + pad.y * 2.0f );

	ImVec2 pos = anchor;
	if( pos.x + boxSize.x > displayW - 8.0f )
	{
		pos.x = displayW - 8.0f - boxSize.x;
	}
	if( pos.x < 8.0f )
	{
		pos.x = 8.0f;
	}
	if( pos.y + boxSize.y > displayH - 8.0f )
	{
		pos.y = displayH - 8.0f - boxSize.y;
	}
	if( pos.y < 24.0f )
	{
		pos.y = 24.0f;
	}

	const ImVec2 pMax( pos.x + boxSize.x, pos.y + boxSize.y );
	dl->AddRectFilled( pos, pMax, IM_COL32( 16, 20, 28, 224 ), 5.0f );
	dl->AddRect( pos, pMax, borderCol, 5.0f, 0, 1.5f );
	dl->AddText( ImVec2( pos.x + pad.x, pos.y + pad.y ), IM_COL32( 245, 248, 255, 255 ), text );
}

// ---- Pure, unit-testable projection, ray, radius, hit-test & apply functions ----

bool LightGizmoProjectPoint( const LightGizmoView& view, const idVec3& worldPos, idVec2& outScreen, float& outDepth )
{
	const float* m = view.m;
	const float* p = view.p;

	float eye[4];
	for( int j = 0; j < 4; j++ )
	{
		eye[ j ] = worldPos.x * m[ j ] + worldPos.y * m[ 4 + j ] + worldPos.z * m[ 8 + j ] + m[ 12 + j ];
	}

	float clip[4];
	for( int j = 0; j < 4; j++ )
	{
		clip[ j ] = eye[ 0 ] * p[ j ] + eye[ 1 ] * p[ 4 + j ] + eye[ 2 ] * p[ 8 + j ] + eye[ 3 ] * p[ 12 + j ];
	}

	if( clip[ 3 ] <= 1e-4f )
	{
		return false;
	}

	outScreen.x = ( 0.5f + 0.5f * clip[ 0 ] / clip[ 3 ] ) * view.displayW;
	outScreen.y = ( 0.5f - 0.5f * clip[ 1 ] / clip[ 3 ] ) * view.displayH;
	outDepth = clip[ 3 ];
	return true;
}

void LightGizmoScreenToRay( const LightGizmoView& view, const idVec2& screenPos, idVec3& outOrigin, idVec3& outDir )
{
	outOrigin = view.cameraPos;
	if( view.displayW <= 1e-4f || view.displayH <= 1e-4f || idMath::Fabs( view.p[0] ) <= 1e-6f || idMath::Fabs( view.p[5] ) <= 1e-6f )
	{
		outDir.Set( 1.0f, 0.0f, 0.0f );
		return;
	}

	const float ndcX = ( screenPos.x / view.displayW ) * 2.0f - 1.0f;
	const float ndcY = 1.0f - ( screenPos.y / view.displayH ) * 2.0f;

	const idVec3 eyeDir( ( ndcX + view.p[8] ) / view.p[0], ( ndcY + view.p[9] ) / view.p[5], -1.0f );

	const float* m = view.m;
	outDir.x = eyeDir.x * m[ 0 ] + eyeDir.y * m[ 1 ] + eyeDir.z * m[ 2 ];
	outDir.y = eyeDir.x * m[ 4 ] + eyeDir.y * m[ 5 ] + eyeDir.z * m[ 6 ];
	outDir.z = eyeDir.x * m[ 8 ] + eyeDir.y * m[ 9 ] + eyeDir.z * m[ 10 ];
	outDir.Normalize();
}

float LightGizmoWorldRadius( const LightGizmoView& view, const idVec3& center )
{
	idVec2 centerScreen;
	float centerDepth = 0.0f;
	if( !LightGizmoProjectPoint( view, center, centerScreen, centerDepth ) )
	{
		centerDepth = Max( ( center - view.cameraPos ).Length(), 1.0f );
	}
	const float targetPx = idMath::ClampFloat( 76.0f, 136.0f, view.displayH * 0.09f );
	const float denom = Max( 0.5f * view.displayH * idMath::Fabs( view.p[5] ), 1.0f );
	return Max( targetPx * centerDepth / denom, 0.05f );
}

ELightGizmoPart LightGizmoHitTest( const LightGizmoView& view, const idVec3& center, const idMat3& frameAxes, float worldRadius, const idVec2& mousePos )
{
	const float R = Max( worldRadius, 0.05f );
	const float cubeHalf = GIZMO_CUBE_HALF * R;

	idVec3 toCam = view.cameraPos - center;
	if( toCam.LengthSqr() > 1e-8f )
	{
		toCam.Normalize();
	}
	else
	{
		toCam.Set( 0.0f, 0.0f, 1.0f );
	}

	// Tier 1: Front-visible Cube Corners (highest priority; closest depth wins; occluded back corners skipped)
	{
		ELightGizmoPart bestPart = GIZMO_NONE;
		float bestDepth = idMath::INFINITUM;
		for( int c = 0; c < 8; c++ )
		{
			if( !GizmoCornerFrontVisible( frameAxes, toCam, c ) )
			{
				continue;
			}
			const idVec3 pt = GizmoCornerWorld( center, frameAxes, cubeHalf, c );
			idVec2 sc;
			float depth = 0.0f;
			if( LightGizmoProjectPoint( view, pt, sc, depth ) )
			{
				if( ( mousePos - sc ).Length() <= GIZMO_HIT_CORNER_PX && depth < bestDepth )
				{
					bestDepth = depth;
					bestPart = static_cast<ELightGizmoPart>( GIZMO_SCALE_CORNER_0 + c );
				}
			}
		}
		if( bestPart != GIZMO_NONE )
		{
			return bestPart;
		}
	}

	// Tier 2: 3 Translation Arrows (tip cone polygon or shaft segment; closest depth wins)
	{
		ELightGizmoPart bestPart = GIZMO_NONE;
		float bestDepth = idMath::INFINITUM;
		for( int a = 0; a < 3; a++ )
		{
			const idVec3 axisDir = frameAxes[ a ];
			const idVec3 uDir = frameAxes[ ( a + 1 ) % 3 ];
			const idVec3 vDir = frameAxes[ ( a + 2 ) % 3 ];

			const idVec3 pStart = center + axisDir * ( GIZMO_ARROW_START * R );
			const idVec3 pShaft = center + axisDir * ( GIZMO_ARROW_SHAFT * R );
			const idVec3 pTip   = center + axisDir * ( GIZMO_ARROW_TIP   * R );

			idVec2 sStart, sTip;
			float dStart = 0.0f, dTip = 0.0f;
			const bool startVis = LightGizmoProjectPoint( view, pStart, sStart, dStart );
			const bool tipVis   = LightGizmoProjectPoint( view, pTip,   sTip,   dTip );

			bool hitArrow = false;
			float hitDepth = idMath::INFINITUM;

			if( startVis && tipVis )
			{
				float segT = 0.0f;
				const float dist = DistPointToSegment2D( mousePos, sStart, sTip, segT );
				if( dist <= GIZMO_HIT_ARROW_PX )
				{
					hitArrow = true;
					hitDepth = dStart + ( dTip - dStart ) * segT;
				}
			}

			// Also test arrowhead cone facet triangles in 2D
			if( tipVis )
			{
				const float coneR = GIZMO_CONE_RADIUS * R;
				idVec2 rimScreen[ GIZMO_CONE_SEGMENTS ];
				float rimDepth[ GIZMO_CONE_SEGMENTS ];
				bool rimVis[ GIZMO_CONE_SEGMENTS ];
				for( int k = 0; k < GIZMO_CONE_SEGMENTS; k++ )
				{
					const float ang = ( ( float )k / ( float )GIZMO_CONE_SEGMENTS ) * idMath::TWO_PI;
					float s, c;
					idMath::SinCos( ang, s, c );
					const idVec3 rimW = pShaft + ( uDir * c + vDir * s ) * coneR;
					rimVis[ k ] = LightGizmoProjectPoint( view, rimW, rimScreen[ k ], rimDepth[ k ] );
				}
				for( int k = 0; k < GIZMO_CONE_SEGMENTS; k++ )
				{
					const int kNext = ( k + 1 ) % GIZMO_CONE_SEGMENTS;
					if( rimVis[ k ] && rimVis[ kNext ] )
					{
						if( PointInTriangle2D( mousePos, sTip, rimScreen[ k ], rimScreen[ kNext ] ) )
						{
							const float triDepth = ( dTip + rimDepth[ k ] + rimDepth[ kNext ] ) * ( 1.0f / 3.0f );
							if( !hitArrow || triDepth < hitDepth )
							{
								hitArrow = true;
								hitDepth = triDepth;
							}
						}
					}
				}
			}

			if( hitArrow && hitDepth < bestDepth )
			{
				bestDepth = hitDepth;
				bestPart = static_cast<ELightGizmoPart>( GIZMO_TRANSLATE_X + a );
			}
		}
		if( bestPart != GIZMO_NONE )
		{
			return bestPart;
		}
	}

	// Tier 3: 3 Rotation Rings (front-hemisphere segments; closest depth wins)
	{
		const float ringR = GIZMO_RING_RADIUS * R;
		ELightGizmoPart bestPart = GIZMO_NONE;
		float bestDepth = idMath::INFINITUM;

		for( int a = 0; a < 3; a++ )
		{
			const idVec3 uDir = frameAxes[ ( a + 1 ) % 3 ];
			const idVec3 vDir = frameAxes[ ( a + 2 ) % 3 ];

			idVec3 prevOffset = uDir * ringR;
			idVec2 prevScreen;
			float prevDepth = 0.0f;
			bool prevVis = LightGizmoProjectPoint( view, center + prevOffset, prevScreen, prevDepth );

			for( int s = 1; s <= GIZMO_RING_SEGMENTS; s++ )
			{
				const float ang = ( ( float )s / ( float )GIZMO_RING_SEGMENTS ) * idMath::TWO_PI;
				float sn, cs;
				idMath::SinCos( ang, sn, cs );
				const idVec3 curOffset = ( uDir * cs + vDir * sn ) * ringR;

				idVec2 curScreen;
				float curDepth = 0.0f;
				const bool curVis = LightGizmoProjectPoint( view, center + curOffset, curScreen, curDepth );

				if( prevVis && curVis )
				{
					// Front hemisphere (>= -0.05 so a face-on ring with dot == 0 stays fully clickable)
					idVec3 midDir = prevOffset + curOffset;
					if( midDir.LengthSqr() > 1e-8f )
					{
						midDir.Normalize();
					}
					if( midDir * toCam >= -0.05f )
					{
						float segT = 0.0f;
						const float dist = DistPointToSegment2D( mousePos, prevScreen, curScreen, segT );
						if( dist <= GIZMO_HIT_RING_PX )
						{
							const float segDepth = prevDepth + ( curDepth - prevDepth ) * segT;
							if( segDepth < bestDepth )
							{
								bestDepth = segDepth;
								bestPart = static_cast<ELightGizmoPart>( GIZMO_ROTATE_X + a );
							}
						}
					}
				}

				prevOffset = curOffset;
				prevScreen = curScreen;
				prevDepth = curDepth;
				prevVis = curVis;
			}
		}
		if( bestPart != GIZMO_NONE )
		{
			return bestPart;
		}
	}

	// Tier 4: 6 Cube Faces (front-facing quads only; closest face center depth wins)
	{
		ELightGizmoPart bestPart = GIZMO_NONE;
		float bestDepth = idMath::INFINITUM;

		for( int f = 0; f < 6; f++ )
		{
			const GizmoFaceDesc& fd = GIZMO_FACES[ f ];
			const idVec3 faceNormal = frameAxes[ fd.axis ] * fd.sign;
			if( faceNormal * toCam <= GIZMO_FACE_CULL_DOT )
			{
				continue;
			}

			idVec2 quad[4];
			bool allVis = true;
			for( int k = 0; k < 4; k++ )
			{
				float cornerDepth = 0.0f;
				const idVec3 cw = GizmoCornerWorld( center, frameAxes, cubeHalf, fd.corners[ k ] );
				if( !LightGizmoProjectPoint( view, cw, quad[ k ], cornerDepth ) )
				{
					allVis = false;
					break;
				}
			}
			if( !allVis )
			{
				continue;
			}

			if( PointInQuad2D( mousePos, quad ) )
			{
				idVec2 fcScreen;
				float fcDepth = 0.0f;
				const idVec3 fcWorld = center + faceNormal * cubeHalf;
				if( LightGizmoProjectPoint( view, fcWorld, fcScreen, fcDepth ) && fcDepth < bestDepth )
				{
					bestDepth = fcDepth;
					bestPart = static_cast<ELightGizmoPart>( GIZMO_INTENSITY_FACE_PX + f );
				}
			}
		}
		if( bestPart != GIZMO_NONE )
		{
			return bestPart;
		}
	}

	return GIZMO_NONE;
}

float LightGizmoStepRotate( LightGizmoState& state, const LightGizmoView& view, const idVec2& mousePos, bool fineMode )
{
	if( !IsRotatePart( state.activePart ) )
	{
		state.prevMouse = mousePos;
		return state.accumAngleDeg;
	}

	idVec3 rayOrigin, rayDir;
	LightGizmoScreenToRay( view, mousePos, rayOrigin, rayDir );

	const int axisIdx = state.activePart - GIZMO_ROTATE_X;
	const idVec3 ringAxis = state.startFrameAxes[ axisIdx ];
	const idVec3 perpVec = ringAxis.Cross( state.startPlaneVec );
	const float scale = fineMode ? 0.25f : 1.0f;

	if( state.planarRotate )
	{
		const float denom = rayDir * ringAxis;
		bool gotPlaneHit = false;
		if( idMath::Fabs( denom ) >= 0.08f )
		{
			const float t = ( ( state.startGizmoOrigin - rayOrigin ) * ringAxis ) / denom;
			if( t > 0.0f )
			{
				idVec3 v = ( rayOrigin + rayDir * t ) - state.startGizmoOrigin;
				v -= ringAxis * ( v * ringAxis );
				if( v.LengthSqr() > 1e-8f )
				{
					const float curAngleRad = idMath::ATan( v * perpVec, v * state.startPlaneVec );
					if( state.needReseedPlaneAngle )
					{
						state.prevPlaneAngleRad = curAngleRad;
						state.needReseedPlaneAngle = false;
					}
					else
					{
						float stepRad = curAngleRad - state.prevPlaneAngleRad;
						while( stepRad > idMath::PI )
						{
							stepRad -= idMath::TWO_PI;
						}
						while( stepRad < -idMath::PI )
						{
							stepRad += idMath::TWO_PI;
						}
						state.prevPlaneAngleRad = curAngleRad;
						state.accumAngleDeg += RAD2DEG( stepRad ) * scale;
					}
					gotPlaneHit = true;
				}
			}
		}

		if( !gotPlaneHit )
		{
			state.accumAngleDeg += ( ( mousePos - state.prevMouse ) * state.startNormalDir2D ) * 0.75f * scale;
			state.needReseedPlaneAngle = true;
		}
	}
	else
	{
		state.accumAngleDeg += ( ( mousePos - state.prevMouse ) * state.startNormalDir2D ) * 0.75f * scale;
	}

	state.prevMouse = mousePos;
	return state.accumAngleDeg;
}

void LightGizmoApplyTranslate( LightInfo& cur, const LightInfo& base, const idVec3& startGizmoOrigin, const idVec3& axisDir, float deltaT, bool useSnap, float gridSnap )
{
	float d = deltaT;
	if( useSnap && gridSnap > 1e-4f )
	{
		d = idMath::Rint( d / gridSnap ) * gridSnap;
	}
	idVec3 dir = axisDir;
	if( dir.LengthSqr() > 1e-8f )
	{
		dir.Normalize();
	}
	cur.angles = base.angles;
	cur.origin = LightOriginFromGizmo( cur, startGizmoOrigin + dir * d );
}

void LightGizmoApplyRotate( LightInfo& cur, const LightInfo& base, const idVec3& startGizmoOrigin, const idMat3& startLightAxis, const idVec3& ringAxis, float deltaDeg, bool useSnap, float angleSnap )
{
	float deg = deltaDeg;
	if( useSnap && angleSnap > 1e-4f )
	{
		deg = idMath::Rint( deg / angleSnap ) * angleSnap;
	}

	if( idMath::Fabs( deg ) <= 1e-6f )
	{
		cur.angles = base.angles;
		cur.origin = LightOriginFromGizmo( cur, startGizmoOrigin );
		return;
	}

	idVec3 axis = ringAxis;
	if( axis.LengthSqr() <= 1e-8f )
	{
		return;
	}
	axis.Normalize();

	const float rad = DEG2RAD( deg );
	idMat3 newAxis;
	for( int i = 0; i < 3; i++ )
	{
		newAxis[ i ] = RotateVecRightHanded( startLightAxis[ i ], axis, rad );
	}
	newAxis.OrthoNormalizeSelf();

	cur.angles = newAxis.ToAngles();
	cur.origin = LightOriginFromGizmo( cur, startGizmoOrigin );
}

void LightGizmoApplyUniformScale( LightInfo& cur, const LightInfo& base, float scaleFactor, bool useSnap, float scaleSnap )
{
	float s = idMath::ClampFloat( 0.05f, 20.0f, scaleFactor );
	if( useSnap && scaleSnap > 1e-4f )
	{
		s = Max( 0.05f, idMath::Rint( s / scaleSnap ) * scaleSnap );
	}
	cur.scale.Set( s, s, s );

	if( cur.lightType == LIGHT_SPOT && cur.emitter.enabled )
	{
		// Emitter spot: scale range, size and start uniformly (matching ModalScale)
		cur.emitter.size = Max( base.emitter.size * s, 1.0f );
		cur.emitter.start = base.emitter.start * s;
		SetEmitterRange( cur, Max( EM_Range( base.lightRadius ) * s, EMITTER_MIN_RANGE ) );
		EmitterRangeEdited( cur, EM_Range( base.lightRadius ) );
	}
	else if( cur.lightType == LIGHT_SPOT )
	{
		// Legacy projected spot: scale frustum vectors uniformly
		cur.lightRight  = base.lightRight  * s;
		cur.lightUp     = base.lightUp     * s;
		cur.lightTarget = base.lightTarget * s;
		cur.lightStart  = base.lightStart  * s;
		cur.lightEnd    = base.lightEnd    * s;
	}
	else
	{
		// Point / Omni / Sun: uniform radius scale >= 1.0f, preserving equalRadius
		cur.lightRadius.Set(
			Max( base.lightRadius.x * s, 1.0f ),
			Max( base.lightRadius.y * s, 1.0f ),
			Max( base.lightRadius.z * s, 1.0f ) );
		cur.equalRadius = base.equalRadius;
		if( cur.emitter.enabled && cur.lightType == LIGHT_POINT )
		{
			cur.emitter.size = Max( base.emitter.size * s, 1.0f );
			cur.emitter.start = base.emitter.start * s;
		}
		EmitterRangeEdited( cur, EM_Range( base.lightRadius ) );
	}
}

float LightGizmoApplyIntensity( LightInfo& cur, const idVec3& startTint, float startIntensity, float signedPx, bool fineMode, bool useSnap, float intensitySnap, float maxIntensity, idVec3& panelColorShown )
{
	const float effPx = signedPx * ( fineMode ? 0.25f : 1.0f );
	const float top = Max( maxIntensity, 1.0f );

	float raw = 0.0f;
	if( startIntensity < 0.05f )
	{
		raw = startIntensity + effPx * 0.008f;
	}
	else
	{
		const float exponent = idMath::ClampFloat( -20.0f, 20.0f, effPx * 0.008f );
		raw = startIntensity * idMath::Exp( exponent );
	}

	if( raw < 0.004f && effPx < -10.0f )
	{
		raw = 0.0f;
	}

	float nextIntensity = idMath::ClampFloat( 0.0f, top, raw );
	if( useSnap && intensitySnap > 1e-4f )
	{
		nextIntensity = idMath::ClampFloat( 0.0f, top, idMath::Rint( nextIntensity / intensitySnap ) * intensitySnap );
	}

	PanelTintSet( cur, startTint, nextIntensity, panelColorShown );
	return nextIntensity;
}

// ---- Interactive 4-in-1 Gizmo Update & Rendering ----

static const char* GizmoHoverLabel( ELightGizmoPart part )
{
	switch( part )
	{
		case GIZMO_TRANSLATE_X:
			return "Move X";
		case GIZMO_TRANSLATE_Y:
			return "Move Y";
		case GIZMO_TRANSLATE_Z:
			return "Move Z";
		case GIZMO_ROTATE_X:
			return "Rotate X";
		case GIZMO_ROTATE_Y:
			return "Rotate Y";
		case GIZMO_ROTATE_Z:
			return "Rotate Z";
		case GIZMO_SCALE_CORNER_0:
		case GIZMO_SCALE_CORNER_1:
		case GIZMO_SCALE_CORNER_2:
		case GIZMO_SCALE_CORNER_3:
		case GIZMO_SCALE_CORNER_4:
		case GIZMO_SCALE_CORNER_5:
		case GIZMO_SCALE_CORNER_6:
		case GIZMO_SCALE_CORNER_7:
			return "Uniform Scale";
		case GIZMO_INTENSITY_FACE_PX:
		case GIZMO_INTENSITY_FACE_NX:
		case GIZMO_INTENSITY_FACE_PY:
		case GIZMO_INTENSITY_FACE_NY:
		case GIZMO_INTENSITY_FACE_PZ:
		case GIZMO_INTENSITY_FACE_NZ:
			return "Intensity (drag normal)";
		default:
			return "";
	}
}

bool DrawUnifiedLightGizmo( const LightGizmoView& view, LightGizmoState& state, LightInfo& cur, const LightInfo& curNotMoving,
							bool localMode, bool useSnap, const float gridSnap[3], float angleSnap, float scaleSnap, float intensitySnap,
							bool& panelTintValid, idVec3& panelTint, float& panelIntensity, idVec3& panelColorShown )
{
	const ImGuiIO& io = ImGui::GetIO();
	const idVec2 mousePos( io.MousePos.x, io.MousePos.y );
	const bool fineMode = io.KeyShift;
	bool modified = false;

	idVec3 gizmoOrigin = LightGizmoOrigin( cur );
	idMat3 frameAxes = localMode ? cur.angles.ToMat3() : mat3_identity;

	// Cancel / finish drag on mouse release or RMB fly
	if( state.IsUsing() )
	{
		if( !ImGui::IsMouseDown( ImGuiMouseButton_Left ) || ImGuiHook::RightMouseActive() )
		{
			state.activePart = GIZMO_NONE;
		}
	}

	// Gate hover & drag-start so the gizmo never steals input from ImGui windows, items, popups, or RMB fly
	const bool canHover = !ImGui::IsWindowHovered( ImGuiHoveredFlags_AnyWindow )
						  && !ImGui::IsAnyItemHovered()
						  && !ImGui::IsAnyItemActive()
						  && !ImGui::IsPopupOpen( NULL, ImGuiPopupFlags_AnyPopup )
						  && !ImGuiHook::RightMouseActive();

	idVec2 centerScreen;
	float centerDepth = 0.0f;
	const bool centerVisible = LightGizmoProjectPoint( view, gizmoOrigin, centerScreen, centerDepth );

	if( !state.IsUsing() )
	{
		if( canHover && centerVisible )
		{
			const float R = LightGizmoWorldRadius( view, gizmoOrigin );
			state.hoveredPart = LightGizmoHitTest( view, gizmoOrigin, frameAxes, R, mousePos );
		}
		else
		{
			state.hoveredPart = GIZMO_NONE;
		}

		// Begin drag on LMB press over a handle
		if( state.hoveredPart != GIZMO_NONE && ImGui::IsMouseClicked( ImGuiMouseButton_Left ) )
		{
			const float R = LightGizmoWorldRadius( view, gizmoOrigin );
			state.activePart = state.hoveredPart;
			state.startGizmoOrigin = gizmoOrigin;
			state.startLightAxis = curNotMoving.angles.ToMat3();
			state.startFrameAxes = frameAxes;
			state.startMouse = mousePos;
			state.startCenterScreen = centerScreen;
			state.startWorldRadius = R;
			state.accumAngleDeg = 0.0f;
			state.prevPlaneAngleRad = 0.0f;
			state.currentDeltaValue = 0.0f;

			idVec3 rayOrigin, rayDir;
			LightGizmoScreenToRay( view, mousePos, rayOrigin, rayDir );

			if( IsTranslatePart( state.activePart ) )
			{
				const int axisIdx = state.activePart - GIZMO_TRANSLATE_X;
				const idVec3 axisDir = state.startFrameAxes[ axisIdx ];
				float t = 0.0f;
				if( ClosestPointParamOnLineToRay( rayOrigin, rayDir, state.startGizmoOrigin, axisDir, t ) )
				{
					state.startAxisT = t;
				}
				else
				{
					state.startAxisT = 0.0f;
				}
				idVec2 tipSc;
				float tipD = 0.0f;
				if( LightGizmoProjectPoint( view, state.startGizmoOrigin + axisDir * R, tipSc, tipD ) )
				{
					state.startHandleScreen = tipSc;
					idVec2 d2 = tipSc - centerScreen;
					const float len = d2.Length();
					state.startNormalDir2D = ( len > 1e-3f ) ? ( d2 / len ) : idVec2( 1.0f, 0.0f );
				}
				else
				{
					state.startHandleScreen = centerScreen + idVec2( 100.0f, 0.0f );
					state.startNormalDir2D.Set( 1.0f, 0.0f );
				}
			}
			else if( IsRotatePart( state.activePart ) )
			{
				const int axisIdx = state.activePart - GIZMO_ROTATE_X;
				const idVec3 ringAxis = state.startFrameAxes[ axisIdx ];
				const float denom = rayDir * ringAxis;
				bool gotPlaneHit = false;
				if( idMath::Fabs( denom ) >= 0.08f )
				{
					const float t = ( ( state.startGizmoOrigin - rayOrigin ) * ringAxis ) / denom;
					if( t > 0.0f )
					{
						idVec3 v = ( rayOrigin + rayDir * t ) - state.startGizmoOrigin;
						v -= ringAxis * ( v * ringAxis );
						if( v.LengthSqr() > 1e-8f )
						{
							v.Normalize();
							state.startPlaneVec = v;
							gotPlaneHit = true;
						}
					}
				}
				if( !gotPlaneHit )
				{
					state.startPlaneVec = state.startFrameAxes[ ( axisIdx + 1 ) % 3 ];
				}
				state.planarRotate = gotPlaneHit;
				state.needReseedPlaneAngle = false;
				state.prevMouse = mousePos;

				const idVec3 handleWorld = state.startGizmoOrigin + state.startPlaneVec * ( GIZMO_RING_RADIUS * R );
				const idVec3 tangentWorld = ringAxis.Cross( state.startPlaneVec );
				idVec2 hSc, tSc;
				float hD = 0.0f, tD = 0.0f;
				if( LightGizmoProjectPoint( view, handleWorld, hSc, hD )
					&& LightGizmoProjectPoint( view, handleWorld + tangentWorld * ( 0.25f * R ), tSc, tD ) )
				{
					state.startHandleScreen = hSc;
					idVec2 tan2D = tSc - hSc;
					const float len = tan2D.Length();
					state.startNormalDir2D = ( len > 1e-3f ) ? ( tan2D / len ) : idVec2( 1.0f, 0.0f );
				}
				else
				{
					state.startHandleScreen = mousePos;
					state.startNormalDir2D.Set( 1.0f, 0.0f );
				}
			}
			else if( IsScaleCornerPart( state.activePart ) )
			{
				const int cornerIdx = state.activePart - GIZMO_SCALE_CORNER_0;
				const idVec3 cw = GizmoCornerWorld( state.startGizmoOrigin, state.startFrameAxes, GIZMO_CUBE_HALF * R, cornerIdx );
				idVec2 cSc;
				float cD = 0.0f;
				if( LightGizmoProjectPoint( view, cw, cSc, cD ) )
				{
					state.startHandleScreen = cSc;
					const idVec2 radial = cSc - centerScreen;
					state.startCornerDistPx = radial.Length();
					state.startNormalDir2D = ( state.startCornerDistPx > 1e-3f ) ? ( radial / state.startCornerDistPx ) : idVec2( 1.0f, 0.0f );
				}
				else
				{
					state.startHandleScreen = mousePos;
					state.startCornerDistPx = 24.0f;
					state.startNormalDir2D.Set( 1.0f, 0.0f );
				}
				state.currentDeltaValue = 1.0f;
			}
			else if( IsIntensityFacePart( state.activePart ) )
			{
				const int faceIdx = state.activePart - GIZMO_INTENSITY_FACE_PX;
				const GizmoFaceDesc& fd = GIZMO_FACES[ faceIdx ];
				const idVec3 faceNormal = state.startFrameAxes[ fd.axis ] * fd.sign;
				const idVec3 faceCenter = state.startGizmoOrigin + faceNormal * ( GIZMO_CUBE_HALF * R );

				PanelTintSync( curNotMoving.color, panelTintValid, panelColorShown, panelTint, panelIntensity );
				state.startTint = panelTint;
				state.startIntensity = panelIntensity;
				if( Max3( state.startTint.x, state.startTint.y, state.startTint.z ) <= 1e-4f )
				{
					state.startTint.Set( 1.0f, 1.0f, 1.0f );
					state.startIntensity = 0.0f;
				}
				state.currentDeltaValue = state.startIntensity;

				idVec2 fcSc, tipSc;
				float fcD = 0.0f, tipD = 0.0f;
				if( LightGizmoProjectPoint( view, faceCenter, fcSc, fcD )
					&& LightGizmoProjectPoint( view, faceCenter + faceNormal * R, tipSc, tipD ) )
				{
					state.startHandleScreen = fcSc;
					const idVec2 n2 = tipSc - fcSc;
					const float len = n2.Length();
					state.startNormalDir2D = ( len > 2.0f ) ? ( n2 / len ) : idVec2( 0.0f, -1.0f );
				}
				else
				{
					state.startHandleScreen = mousePos;
					state.startNormalDir2D.Set( 0.0f, -1.0f );
				}
			}
		}
	}

	// Active drag update
	if( state.IsUsing() )
	{
		ImGui::SetNextFrameWantCaptureMouse( true );

		if( IsTranslatePart( state.activePart ) )
		{
			idVec3 rayOrigin, rayDir;
			LightGizmoScreenToRay( view, mousePos, rayOrigin, rayDir );

			const int axisIdx = state.activePart - GIZMO_TRANSLATE_X;
			const idVec3 axisDir = state.startFrameAxes[ axisIdx ];
			float curT = 0.0f;
			float deltaT = 0.0f;
			if( ClosestPointParamOnLineToRay( rayOrigin, rayDir, state.startGizmoOrigin, axisDir, curT ) )
			{
				deltaT = curT - state.startAxisT;
			}
			else
			{
				const float pxPerR = Max( ( state.startHandleScreen - state.startCenterScreen ).Length(), 16.0f );
				const float pxPerUnit = pxPerR / Max( state.startWorldRadius, 0.05f );
				deltaT = ( ( mousePos - state.startMouse ) * state.startNormalDir2D ) / Max( pxPerUnit, 1e-3f );
			}
			if( fineMode )
			{
				deltaT *= 0.25f;
			}
			LightGizmoApplyTranslate( cur, curNotMoving, state.startGizmoOrigin, axisDir, deltaT, useSnap, gridSnap[ axisIdx ] );
			state.currentDeltaValue = ( LightGizmoOrigin( cur ) - state.startGizmoOrigin ) * axisDir;
			modified = true;
		}
		else if( IsRotatePart( state.activePart ) )
		{
			const int axisIdx = state.activePart - GIZMO_ROTATE_X;
			const idVec3 ringAxis = state.startFrameAxes[ axisIdx ];
			const float totalDeg = LightGizmoStepRotate( state, view, mousePos, fineMode );

			LightGizmoApplyRotate( cur, curNotMoving, state.startGizmoOrigin, state.startLightAxis, ringAxis, totalDeg, useSnap, angleSnap );
			state.currentDeltaValue = ( useSnap && angleSnap > 1e-4f ) ? ( idMath::Rint( totalDeg / angleSnap ) * angleSnap ) : totalDeg;
			modified = true;
		}
		else if( IsScaleCornerPart( state.activePart ) )
		{
			const float deltaPx = ( ( mousePos - state.startMouse ) * state.startNormalDir2D ) * ( fineMode ? 0.25f : 1.0f );
			const float rawScale = ( state.startCornerDistPx + deltaPx ) / Max( state.startCornerDistPx, 14.0f );
			const float scaleFactor = idMath::ClampFloat( 0.05f, 20.0f, rawScale );
			LightGizmoApplyUniformScale( cur, curNotMoving, scaleFactor, useSnap, scaleSnap );
			state.currentDeltaValue = cur.scale.x;
			modified = true;
		}
		else if( IsIntensityFacePart( state.activePart ) )
		{
			const float signedPx = ( mousePos - state.startMouse ) * state.startNormalDir2D;
			const float maxIntensity = Max( 1.0f, le_maxIntensity.GetFloat() );
			const float newIntensity = LightGizmoApplyIntensity( cur, state.startTint, state.startIntensity, signedPx, fineMode, useSnap, intensitySnap, maxIntensity, panelColorShown );
			panelTint = state.startTint;
			panelIntensity = newIntensity;
			panelTintValid = true;
			state.currentDeltaValue = newIntensity;
			modified = true;
		}

		// Refresh live pose for drawing after drag update
		gizmoOrigin = LightGizmoOrigin( cur );
		frameAxes = localMode ? cur.angles.ToMat3() : mat3_identity;
	}

	// ---- Render gizmo ----
	idVec2 drawCenterSc;
	float drawCenterDepth = 0.0f;
	if( !LightGizmoProjectPoint( view, gizmoOrigin, drawCenterSc, drawCenterDepth ) )
	{
		return modified;
	}

	ImDrawList* dl = ImGui::GetWindowDrawList();
	if( dl == NULL )
	{
		return modified;
	}

	const float R = LightGizmoWorldRadius( view, gizmoOrigin );
	const float cubeHalf = GIZMO_CUBE_HALF * R;
	const float ringR = GIZMO_RING_RADIUS * R;
	const bool usingAny = state.IsUsing();
	const ELightGizmoPart focusPart = usingAny ? state.activePart : state.hoveredPart;

	idVec3 toCam = view.cameraPos - gizmoOrigin;
	if( toCam.LengthSqr() > 1e-8f )
	{
		toCam.Normalize();
	}
	else
	{
		toCam.Set( 0.0f, 0.0f, 1.0f );
	}

	// Pre-project 8 cube corners
	idVec2 cornerScreen[8];
	float cornerDepth[8];
	bool cornerVis[8];
	for( int c = 0; c < 8; c++ )
	{
		const idVec3 cw = GizmoCornerWorld( gizmoOrigin, frameAxes, cubeHalf, c );
		cornerVis[ c ] = LightGizmoProjectPoint( view, cw, cornerScreen[ c ], cornerDepth[ c ] );
	}

	// Normalize light color for cube face tinting
	idVec3 faceTint = cur.color;
	const float maxC = Max3( faceTint.x, faceTint.y, faceTint.z );
	if( maxC > 1e-3f )
	{
		faceTint *= ( 1.0f / maxC );
	}
	else
	{
		faceTint.Set( 0.72f, 0.76f, 0.84f );
	}

	// Pass 1: Back-hemisphere rotation ring arcs (faint)
	for( int a = 0; a < 3; a++ )
	{
		const ELightGizmoPart ringPart = static_cast<ELightGizmoPart>( GIZMO_ROTATE_X + a );
		const bool isFocused = ( focusPart == ringPart );
		const float alpha = usingAny ? ( isFocused ? 0.35f : 0.10f ) : ( isFocused ? 0.38f : 0.22f );
		const ImU32 col = AxisColor( a, alpha, isFocused );
		const idMat3& ringFrame = ( usingAny && isFocused ) ? state.startFrameAxes : frameAxes;
		const idVec3 uDir = ringFrame[ ( a + 1 ) % 3 ];
		const idVec3 vDir = ringFrame[ ( a + 2 ) % 3 ];

		idVec3 prevOff = uDir * ringR;
		idVec2 prevSc;
		float prevD = 0.0f;
		bool prevVis = LightGizmoProjectPoint( view, gizmoOrigin + prevOff, prevSc, prevD );

		for( int s = 1; s <= GIZMO_RING_SEGMENTS; s++ )
		{
			const float ang = ( ( float )s / ( float )GIZMO_RING_SEGMENTS ) * idMath::TWO_PI;
			float sn, cs;
			idMath::SinCos( ang, sn, cs );
			const idVec3 curOff = ( uDir * cs + vDir * sn ) * ringR;
			idVec2 curSc;
			float curD = 0.0f;
			const bool curVis = LightGizmoProjectPoint( view, gizmoOrigin + curOff, curSc, curD );

			if( prevVis && curVis )
			{
				idVec3 midDir = prevOff + curOff;
				if( midDir.LengthSqr() > 1e-8f )
				{
					midDir.Normalize();
				}
				if( midDir * toCam < -0.05f )
				{
					dl->AddLine( ImVec2( prevSc.x, prevSc.y ), ImVec2( curSc.x, curSc.y ), col, 1.25f );
				}
			}
			prevOff = curOff;
			prevSc = curSc;
			prevVis = curVis;
		}
	}

	// Pass 2: Active drag world guides
	if( usingAny )
	{
		if( IsTranslatePart( state.activePart ) )
		{
			const int axisIdx = state.activePart - GIZMO_TRANSLATE_X;
			const idVec3 axisDir = state.startFrameAxes[ axisIdx ];
			const float guideLen = Max( R * 4.5f, idMath::Fabs( state.currentDeltaValue ) + R * 2.0f );
			idVec2 startSc;
			float dS = 0.0f;
			if( LightGizmoProjectPoint( view, state.startGizmoOrigin, startSc, dS ) )
			{
				const ImU32 guideCol = AxisColor( axisIdx, 0.45f, false );
				idVec2 gPos, gNeg;
				float dP = 0.0f, dN = 0.0f;
				if( LightGizmoProjectPoint( view, state.startGizmoOrigin + axisDir * guideLen, gPos, dP ) )
				{
					dl->AddLine( ImVec2( startSc.x, startSc.y ), ImVec2( gPos.x, gPos.y ), guideCol, 1.5f );
				}
				if( LightGizmoProjectPoint( view, state.startGizmoOrigin - axisDir * guideLen, gNeg, dN ) )
				{
					dl->AddLine( ImVec2( startSc.x, startSc.y ), ImVec2( gNeg.x, gNeg.y ), guideCol, 1.5f );
				}
				dl->AddCircleFilled( ImVec2( startSc.x, startSc.y ), 4.0f, IM_COL32( 255, 224, 96, 220 ), 12 );
				dl->AddLine( ImVec2( startSc.x, startSc.y ), ImVec2( drawCenterSc.x, drawCenterSc.y ), IM_COL32( 255, 224, 96, 230 ), 2.5f );
			}
		}
		else if( IsRotatePart( state.activePart ) )
		{
			const int axisIdx = state.activePart - GIZMO_ROTATE_X;
			const idVec3 ringAxis = state.startFrameAxes[ axisIdx ];
			const float sweepDeg = idMath::ClampFloat( -360.0f, 360.0f, state.currentDeltaValue );
			const int steps = Max( 1, ( int )( idMath::Fabs( sweepDeg ) / 6.0f ) + 1 );
			const ImU32 wedgeCol = IM_COL32( 255, 220, 96, 72 );

			idVec3 prevVec = state.startPlaneVec;
			idVec2 prevSc;
			float prevD = 0.0f;
			bool prevVis = LightGizmoProjectPoint( view, gizmoOrigin + prevVec * ringR, prevSc, prevD );
			const idVec2 startRimSc = prevSc;
			const bool startRimVis = prevVis;

			for( int i = 1; i <= steps; i++ )
			{
				const float frac = ( float )i / ( float )steps;
				const idVec3 curVec = RotateVecRightHanded( state.startPlaneVec, ringAxis, DEG2RAD( sweepDeg * frac ) );
				idVec2 curSc;
				float curD = 0.0f;
				const bool curVis = LightGizmoProjectPoint( view, gizmoOrigin + curVec * ringR, curSc, curD );
				if( prevVis && curVis )
				{
					ImVec2 tri[3] = { ImVec2( drawCenterSc.x, drawCenterSc.y ), ImVec2( prevSc.x, prevSc.y ), ImVec2( curSc.x, curSc.y ) };
					AddConvexPolyFilledCW( dl, tri, 3, wedgeCol );
				}
				prevVec = curVec;
				prevSc = curSc;
				prevVis = curVis;
			}
			if( startRimVis )
			{
				dl->AddLine( ImVec2( drawCenterSc.x, drawCenterSc.y ), ImVec2( startRimSc.x, startRimSc.y ), IM_COL32( 220, 230, 245, 190 ), 1.75f );
			}
			if( prevVis )
			{
				dl->AddLine( ImVec2( drawCenterSc.x, drawCenterSc.y ), ImVec2( prevSc.x, prevSc.y ), IM_COL32( 255, 224, 96, 255 ), 2.5f );
			}
		}
		else if( IsScaleCornerPart( state.activePart ) )
		{
			// Ghost wireframe of start cube + radial guide from center through dragged corner
			const float startCubeHalf = GIZMO_CUBE_HALF * state.startWorldRadius;
			idVec2 ghostSc[8];
			bool ghostVis[8];
			for( int c = 0; c < 8; c++ )
			{
				float d = 0.0f;
				ghostVis[ c ] = LightGizmoProjectPoint( view, GizmoCornerWorld( state.startGizmoOrigin, state.startFrameAxes, startCubeHalf, c ), ghostSc[ c ], d );
			}
			for( int e = 0; e < 12; e++ )
			{
				const int a = GIZMO_CUBE_EDGES[ e ][ 0 ];
				const int b = GIZMO_CUBE_EDGES[ e ][ 1 ];
				if( ghostVis[ a ] && ghostVis[ b ] )
				{
					dl->AddLine( ImVec2( ghostSc[ a ].x, ghostSc[ a ].y ), ImVec2( ghostSc[ b ].x, ghostSc[ b ].y ), IM_COL32( 255, 224, 96, 110 ), 1.5f );
				}
			}

			// Preview scaled ghost cube (clamped visually so it stays legible)
			const float previewScale = idMath::ClampFloat( 0.35f, 2.25f, state.currentDeltaValue );
			const float previewHalf = cubeHalf * previewScale;
			idVec2 prevSc[8];
			bool prevVis[8];
			for( int c = 0; c < 8; c++ )
			{
				float d = 0.0f;
				prevVis[ c ] = LightGizmoProjectPoint( view, GizmoCornerWorld( gizmoOrigin, frameAxes, previewHalf, c ), prevSc[ c ], d );
			}
			for( int e = 0; e < 12; e++ )
			{
				const int a = GIZMO_CUBE_EDGES[ e ][ 0 ];
				const int b = GIZMO_CUBE_EDGES[ e ][ 1 ];
				if( prevVis[ a ] && prevVis[ b ] )
				{
					dl->AddLine( ImVec2( prevSc[ a ].x, prevSc[ a ].y ), ImVec2( prevSc[ b ].x, prevSc[ b ].y ), IM_COL32( 255, 232, 120, 210 ), 1.75f );
				}
			}

			const int activeCorner = state.activePart - GIZMO_SCALE_CORNER_0;
			if( cornerVis[ activeCorner ] )
			{
				const ImVec2 rayEnd( drawCenterSc.x + state.startNormalDir2D.x * ( state.startCornerDistPx * previewScale + 26.0f ),
									 drawCenterSc.y + state.startNormalDir2D.y * ( state.startCornerDistPx * previewScale + 26.0f ) );
				dl->AddLine( ImVec2( drawCenterSc.x, drawCenterSc.y ), rayEnd, IM_COL32( 255, 224, 96, 210 ), 2.0f );
			}
		}
	}

	// Pass 3: Front-facing cube faces (sorted back-to-front)
	struct FaceSortItem
	{
		int		faceIdx;
		float	depth;
		float	ndotv;
	};
	FaceSortItem frontFaces[6];
	int numFrontFaces = 0;
	for( int f = 0; f < 6; f++ )
	{
		const GizmoFaceDesc& fd = GIZMO_FACES[ f ];
		const idVec3 fn = frameAxes[ fd.axis ] * fd.sign;
		const float ndotv = fn * toCam;
		if( ndotv <= GIZMO_FACE_CULL_DOT )
		{
			continue;
		}
		idVec2 fcSc;
		float fcDepth = 0.0f;
		if( LightGizmoProjectPoint( view, gizmoOrigin + fn * cubeHalf, fcSc, fcDepth ) )
		{
			frontFaces[ numFrontFaces ].faceIdx = f;
			frontFaces[ numFrontFaces ].depth = fcDepth;
			frontFaces[ numFrontFaces ].ndotv = ndotv;
			numFrontFaces++;
		}
	}
	for( int i = 0; i < numFrontFaces; i++ )
	{
		for( int j = i + 1; j < numFrontFaces; j++ )
		{
			if( frontFaces[ j ].depth > frontFaces[ i ].depth )
			{
				const FaceSortItem tmp = frontFaces[ i ];
				frontFaces[ i ] = frontFaces[ j ];
				frontFaces[ j ] = tmp;
			}
		}
	}

	for( int i = 0; i < numFrontFaces; i++ )
	{
		const int f = frontFaces[ i ].faceIdx;
		const GizmoFaceDesc& fd = GIZMO_FACES[ f ];
		const ELightGizmoPart facePart = static_cast<ELightGizmoPart>( GIZMO_INTENSITY_FACE_PX + f );
		const bool isFocused = ( focusPart == facePart );
		const float dim = ( usingAny && !isFocused ) ? 0.35f : 1.0f;

		ImVec2 poly[4];
		bool allVis = true;
		for( int k = 0; k < 4; k++ )
		{
			const int ci = fd.corners[ k ];
			if( !cornerVis[ ci ] )
			{
				allVis = false;
				break;
			}
			poly[ k ] = ImVec2( cornerScreen[ ci ].x, cornerScreen[ ci ].y );
		}
		if( !allVis )
		{
			continue;
		}

		ImU32 fillCol = 0;
		if( isFocused )
		{
			fillCol = IM_COL32( 255, 218, 88, ( int )( 192.0f * dim ) );
		}
		else
		{
			const float shade = 0.55f + 0.45f * frontFaces[ i ].ndotv;
			const int r = idMath::ClampInt( 0, 255, ( int )( faceTint.x * shade * 255.0f ) );
			const int g = idMath::ClampInt( 0, 255, ( int )( faceTint.y * shade * 255.0f ) );
			const int b = idMath::ClampInt( 0, 255, ( int )( faceTint.z * shade * 255.0f ) );
			fillCol = IM_COL32( r, g, b, ( int )( 112.0f * dim ) );
		}
		AddConvexPolyFilledCW( dl, poly, 4, fillCol );
	}

	// Cube wireframe edges (crisp dark outline + bright inner edge)
	const float cubeEdgeDim = ( usingAny && !IsIntensityFacePart( focusPart ) && !IsScaleCornerPart( focusPart ) ) ? 0.35f : 1.0f;
	for( int e = 0; e < 12; e++ )
	{
		const int a = GIZMO_CUBE_EDGES[ e ][ 0 ];
		const int b = GIZMO_CUBE_EDGES[ e ][ 1 ];
		if( cornerVis[ a ] && cornerVis[ b ] )
		{
			const ImVec2 pa( cornerScreen[ a ].x, cornerScreen[ a ].y );
			const ImVec2 pb( cornerScreen[ b ].x, cornerScreen[ b ].y );
			dl->AddLine( pa, pb, IM_COL32( 16, 18, 24, ( int )( 210.0f * cubeEdgeDim ) ), 2.2f );
			dl->AddLine( pa, pb, IM_COL32( 236, 242, 252, ( int )( 175.0f * cubeEdgeDim ) ), 1.15f );
		}
	}

	// Highlighted cube face border + protruding normal pull/push indicator arrow
	if( IsIntensityFacePart( focusPart ) )
	{
		const int f = focusPart - GIZMO_INTENSITY_FACE_PX;
		const GizmoFaceDesc& fd = GIZMO_FACES[ f ];
		const idVec3 fn = frameAxes[ fd.axis ] * fd.sign;

		ImVec2 poly[4];
		bool allVis = true;
		for( int k = 0; k < 4; k++ )
		{
			const int ci = fd.corners[ k ];
			if( !cornerVis[ ci ] )
			{
				allVis = false;
				break;
			}
			poly[ k ] = ImVec2( cornerScreen[ ci ].x, cornerScreen[ ci ].y );
		}
		if( allVis )
		{
			dl->AddPolyline( poly, 4, IM_COL32( 255, 232, 120, 255 ), ImDrawFlags_Closed, 2.8f );
		}

		// Protruding normal pull/push arrow from face center
		const idVec3 fcWorld = gizmoOrigin + fn * cubeHalf;
		const idVec3 tipOutW = fcWorld + fn * ( 0.42f * R );
		const idVec3 tipInW  = fcWorld - fn * ( 0.16f * R );
		idVec2 fcSc, outSc, inSc;
		float d0 = 0.0f, d1 = 0.0f, d2 = 0.0f;
		if( LightGizmoProjectPoint( view, fcWorld, fcSc, d0 ) && LightGizmoProjectPoint( view, tipOutW, outSc, d1 ) )
		{
			idVec2 dir2 = outSc - fcSc;
			const float len2 = dir2.Length();
			if( len2 > 3.0f )
			{
				dir2 *= ( 1.0f / len2 );
				const idVec2 perp2( -dir2.y, dir2.x );
				if( LightGizmoProjectPoint( view, tipInW, inSc, d2 ) )
				{
					dl->AddLine( ImVec2( inSc.x, inSc.y ), ImVec2( fcSc.x, fcSc.y ), IM_COL32( 255, 224, 96, 150 ), 2.0f );
				}
				dl->AddLine( ImVec2( fcSc.x, fcSc.y ), ImVec2( outSc.x, outSc.y ), IM_COL32( 16, 18, 24, 220 ), 5.0f );
				dl->AddLine( ImVec2( fcSc.x, fcSc.y ), ImVec2( outSc.x, outSc.y ), IM_COL32( 255, 236, 130, 255 ), 3.0f );
				const ImVec2 headA( outSc.x, outSc.y );
				const ImVec2 headB( outSc.x - dir2.x * 10.0f + perp2.x * 5.5f, outSc.y - dir2.y * 10.0f + perp2.y * 5.5f );
				const ImVec2 headC( outSc.x - dir2.x * 10.0f - perp2.x * 5.5f, outSc.y - dir2.y * 10.0f - perp2.y * 5.5f );
				ImVec2 headTri[3] = { headA, headB, headC };
				AddConvexPolyFilledCW( dl, headTri, 3, IM_COL32( 255, 236, 130, 255 ) );
			}
			else
			{
				// Face nearly straight toward camera: draw glowing bullseye + up/down arrows
				dl->AddCircle( ImVec2( fcSc.x, fcSc.y ), 10.0f, IM_COL32( 255, 236, 130, 230 ), 20, 2.2f );
				dl->AddLine( ImVec2( fcSc.x, fcSc.y - 16.0f ), ImVec2( fcSc.x, fcSc.y + 16.0f ), IM_COL32( 255, 236, 130, 230 ), 2.2f );
			}
		}
	}

	// Pass 4: 8 Cube Corners (sorted back-to-front)
	int cornerOrder[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
	for( int i = 0; i < 8; i++ )
	{
		for( int j = i + 1; j < 8; j++ )
		{
			if( cornerVis[ cornerOrder[ j ] ] && ( !cornerVis[ cornerOrder[ i ] ] || cornerDepth[ cornerOrder[ j ] ] > cornerDepth[ cornerOrder[ i ] ] ) )
			{
				const int tmp = cornerOrder[ i ];
				cornerOrder[ i ] = cornerOrder[ j ];
				cornerOrder[ j ] = tmp;
			}
		}
	}
	for( int i = 0; i < 8; i++ )
	{
		const int c = cornerOrder[ i ];
		const ELightGizmoPart cornerPart = static_cast<ELightGizmoPart>( GIZMO_SCALE_CORNER_0 + c );
		const bool isFocused = ( focusPart == cornerPart );
		if( !cornerVis[ c ] || ( !isFocused && !GizmoCornerFrontVisible( frameAxes, toCam, c ) ) )
		{
			continue;
		}
		const float dim = ( usingAny && !isFocused ) ? 0.35f : 1.0f;
		const float rNode = isFocused ? 5.8f : 4.2f;
		const ImVec2 p( cornerScreen[ c ].x, cornerScreen[ c ].y );

		if( isFocused )
		{
			dl->AddCircle( p, 10.5f, IM_COL32( 255, 224, 96, 225 ), 20, 2.0f );
		}

		// Diamond node for tactile corner distinction
		ImVec2 diamond[4] =
		{
			ImVec2( p.x, p.y - rNode ),
			ImVec2( p.x + rNode, p.y ),
			ImVec2( p.x, p.y + rNode ),
			ImVec2( p.x - rNode, p.y )
		};
		const ImU32 nodeFill = isFocused
			? IM_COL32( 255, 232, 118, 255 )
			: IM_COL32( 236, 240, 248, ( int )( 235.0f * dim ) );
		const ImU32 nodeEdge = IM_COL32( 16, 20, 28, ( int )( 240.0f * dim ) );
		AddConvexPolyFilledCW( dl, diamond, 4, nodeFill );
		dl->AddPolyline( diamond, 4, nodeEdge, ImDrawFlags_Closed, 1.5f );
	}

	// Pass 5: Front-hemisphere rotation ring arcs (bold)
	for( int a = 0; a < 3; a++ )
	{
		const ELightGizmoPart ringPart = static_cast<ELightGizmoPart>( GIZMO_ROTATE_X + a );
		const bool isFocused = ( focusPart == ringPart );
		const float dim = ( usingAny && !isFocused ) ? 0.35f : 1.0f;
		const float thick = isFocused ? 4.2f : 2.3f;
		const ImU32 col = AxisColor( a, 0.92f * dim, isFocused );
		const idMat3& ringFrame = ( usingAny && isFocused ) ? state.startFrameAxes : frameAxes;
		const idVec3 uDir = ringFrame[ ( a + 1 ) % 3 ];
		const idVec3 vDir = ringFrame[ ( a + 2 ) % 3 ];

		idVec3 prevOff = uDir * ringR;
		idVec2 prevSc;
		float prevD = 0.0f;
		bool prevVis = LightGizmoProjectPoint( view, gizmoOrigin + prevOff, prevSc, prevD );

		for( int s = 1; s <= GIZMO_RING_SEGMENTS; s++ )
		{
			const float ang = ( ( float )s / ( float )GIZMO_RING_SEGMENTS ) * idMath::TWO_PI;
			float sn, cs;
			idMath::SinCos( ang, sn, cs );
			const idVec3 curOff = ( uDir * cs + vDir * sn ) * ringR;
			idVec2 curSc;
			float curD = 0.0f;
			const bool curVis = LightGizmoProjectPoint( view, gizmoOrigin + curOff, curSc, curD );

			if( prevVis && curVis )
			{
				idVec3 midDir = prevOff + curOff;
				if( midDir.LengthSqr() > 1e-8f )
				{
					midDir.Normalize();
				}
				if( midDir * toCam >= -0.05f )
				{
					const ImVec2 p0( prevSc.x, prevSc.y );
					const ImVec2 p1( curSc.x, curSc.y );
					if( isFocused )
					{
						dl->AddLine( p0, p1, IM_COL32( 16, 18, 24, 180 ), thick + 2.2f );
					}
					dl->AddLine( p0, p1, col, thick );
					if( isFocused )
					{
						dl->AddLine( p0, p1, IM_COL32( 255, 252, 232, 210 ), 1.35f );
					}
				}
			}
			prevOff = curOff;
			prevSc = curSc;
			prevVis = curVis;
		}
	}

	// Pass 6: 3 Translation Arrows (sorted back-to-front by midpoint depth)
	struct ArrowSortItem
	{
		int		axis;
		float	depth;
	};
	ArrowSortItem arrows[3];
	for( int a = 0; a < 3; a++ )
	{
		arrows[ a ].axis = a;
		idVec2 midSc;
		float midD = drawCenterDepth;
		LightGizmoProjectPoint( view, gizmoOrigin + frameAxes[ a ] * ( 0.7f * R ), midSc, midD );
		arrows[ a ].depth = midD;
	}
	for( int i = 0; i < 3; i++ )
	{
		for( int j = i + 1; j < 3; j++ )
		{
			if( arrows[ j ].depth > arrows[ i ].depth )
			{
				const ArrowSortItem tmp = arrows[ i ];
				arrows[ i ] = arrows[ j ];
				arrows[ j ] = tmp;
			}
		}
	}

	static const char* const AXIS_NAMES[3] = { "X", "Y", "Z" };
	for( int i = 0; i < 3; i++ )
	{
		const int a = arrows[ i ].axis;
		const ELightGizmoPart arrowPart = static_cast<ELightGizmoPart>( GIZMO_TRANSLATE_X + a );
		const bool isFocused = ( focusPart == arrowPart );
		const float dim = ( usingAny && !isFocused ) ? 0.35f : 1.0f;

		const idVec3 axisDir = frameAxes[ a ];
		const idVec3 uDir = frameAxes[ ( a + 1 ) % 3 ];
		const idVec3 vDir = frameAxes[ ( a + 2 ) % 3 ];

		const idVec3 pStart = gizmoOrigin + axisDir * ( GIZMO_ARROW_START * R );
		const idVec3 pShaft = gizmoOrigin + axisDir * ( GIZMO_ARROW_SHAFT * R );
		const idVec3 pTip   = gizmoOrigin + axisDir * ( GIZMO_ARROW_TIP   * R );
		const idVec3 pLabel = gizmoOrigin + axisDir * ( 1.32f             * R );

		idVec2 sStart, sShaft, sTip, sLabel;
		float dStart = 0.0f, dShaft = 0.0f, dTip = 0.0f, dLabel = 0.0f;
		const bool startVis = LightGizmoProjectPoint( view, pStart, sStart, dStart );
		const bool shaftVis = LightGizmoProjectPoint( view, pShaft, sShaft, dShaft );
		const bool tipVis   = LightGizmoProjectPoint( view, pTip,   sTip,   dTip );

		const ImU32 mainCol = AxisColor( a, dim, isFocused );
		if( startVis && shaftVis )
		{
			const float thick = isFocused ? 4.4f : 2.7f;
			const ImVec2 p0( sStart.x, sStart.y );
			const ImVec2 p1( sShaft.x, sShaft.y );
			dl->AddLine( p0, p1, IM_COL32( 14, 16, 22, ( int )( 195.0f * dim ) ), thick + 2.0f );
			dl->AddLine( p0, p1, mainCol, thick );
			if( isFocused )
			{
				dl->AddLine( p0, p1, IM_COL32( 255, 252, 232, 220 ), 1.4f );
			}
		}

		// 3D shaded arrowhead cone
		if( tipVis )
		{
			const float coneR = GIZMO_CONE_RADIUS * R * ( isFocused ? 1.18f : 1.0f );
			idVec3 rimWorld[ GIZMO_CONE_SEGMENTS ];
			idVec2 rimScreen[ GIZMO_CONE_SEGMENTS ];
			bool rimVis[ GIZMO_CONE_SEGMENTS ];
			for( int k = 0; k < GIZMO_CONE_SEGMENTS; k++ )
			{
				const float ang = ( ( float )k / ( float )GIZMO_CONE_SEGMENTS ) * idMath::TWO_PI;
				float sn, cs;
				idMath::SinCos( ang, sn, cs );
				rimWorld[ k ] = pShaft + ( uDir * cs + vDir * sn ) * coneR;
				float rd = 0.0f;
				rimVis[ k ] = LightGizmoProjectPoint( view, rimWorld[ k ], rimScreen[ k ], rd );
			}

			// Base cap if looking from behind cone
			if( axisDir * toCam < 0.0f )
			{
				ImVec2 capPts[ GIZMO_CONE_SEGMENTS ];
				bool allRimVis = true;
				for( int k = 0; k < GIZMO_CONE_SEGMENTS; k++ )
				{
					if( !rimVis[ k ] )
					{
						allRimVis = false;
						break;
					}
					capPts[ k ] = ImVec2( rimScreen[ k ].x, rimScreen[ k ].y );
				}
				if( allRimVis )
				{
					const int r = ( int )( ( ( mainCol >> IM_COL32_R_SHIFT ) & 0xFF ) * 0.65f );
					const int g = ( int )( ( ( mainCol >> IM_COL32_G_SHIFT ) & 0xFF ) * 0.65f );
					const int b = ( int )( ( ( mainCol >> IM_COL32_B_SHIFT ) & 0xFF ) * 0.65f );
					AddConvexPolyFilledCW( dl, capPts, GIZMO_CONE_SEGMENTS, IM_COL32( r, g, b, ( int )( 255.0f * dim ) ) );
				}
			}

			const int baseR = ( mainCol >> IM_COL32_R_SHIFT ) & 0xFF;
			const int baseG = ( mainCol >> IM_COL32_G_SHIFT ) & 0xFF;
			const int baseB = ( mainCol >> IM_COL32_B_SHIFT ) & 0xFF;

			for( int k = 0; k < GIZMO_CONE_SEGMENTS; k++ )
			{
				const int kNext = ( k + 1 ) % GIZMO_CONE_SEGMENTS;
				if( !rimVis[ k ] || !rimVis[ kNext ] )
				{
					continue;
				}
				idVec3 facetN = ( rimWorld[ k ] - pTip ).Cross( rimWorld[ kNext ] - pTip );
				if( facetN.LengthSqr() > 1e-8f )
				{
					facetN.Normalize();
				}
				const float ndotv = facetN * toCam;
				if( ndotv <= 0.0f )
				{
					continue;
				}
				const float shade = 0.62f + 0.38f * ndotv;
				const ImU32 facetCol = IM_COL32(
					idMath::ClampInt( 0, 255, ( int )( baseR * shade ) ),
					idMath::ClampInt( 0, 255, ( int )( baseG * shade ) ),
					idMath::ClampInt( 0, 255, ( int )( baseB * shade ) ),
					( int )( 255.0f * dim ) );
				ImVec2 tri[3] =
				{
					ImVec2( sTip.x, sTip.y ),
					ImVec2( rimScreen[ k ].x, rimScreen[ k ].y ),
					ImVec2( rimScreen[ kNext ].x, rimScreen[ kNext ].y )
				};
				AddConvexPolyFilledCW( dl, tri, 3, facetCol );
			}
		}

		// Axis label ("X", "Y", "Z") with subtle drop shadow
		if( LightGizmoProjectPoint( view, pLabel, sLabel, dLabel ) )
		{
			const ImVec2 ts = ImGui::CalcTextSize( AXIS_NAMES[ a ] );
			const ImVec2 lp( sLabel.x - ts.x * 0.5f, sLabel.y - ts.y * 0.5f );
			dl->AddText( ImVec2( lp.x + 1.0f, lp.y + 1.0f ), IM_COL32( 10, 12, 16, ( int )( 230.0f * dim ) ), AXIS_NAMES[ a ] );
			dl->AddText( lp, isFocused ? IM_COL32( 255, 240, 145, 255 ) : ScaleColorAlpha( mainCol, 1.0f ), AXIS_NAMES[ a ] );
		}
	}

	// Pass 7: Live HUD badge (active drag) or compact hover tooltip pill
	if( usingAny )
	{
		char badge[96];
		const char* suffix = fineMode ? "  [Fine]" : "";
		if( IsTranslatePart( state.activePart ) )
		{
			const int axisIdx = state.activePart - GIZMO_TRANSLATE_X;
			idStr::snPrintf( badge, sizeof( badge ), "Move %s: %+.1f u%s", AXIS_NAMES[ axisIdx ], state.currentDeltaValue, suffix );
		}
		else if( IsRotatePart( state.activePart ) )
		{
			const int axisIdx = state.activePart - GIZMO_ROTATE_X;
			idStr::snPrintf( badge, sizeof( badge ), "Rotate %s: %+.1f deg%s", AXIS_NAMES[ axisIdx ], state.currentDeltaValue, suffix );
		}
		else if( IsScaleCornerPart( state.activePart ) )
		{
			idStr::snPrintf( badge, sizeof( badge ), "Scale: %.2fx%s", state.currentDeltaValue, suffix );
		}
		else if( IsIntensityFacePart( state.activePart ) )
		{
			idStr::snPrintf( badge, sizeof( badge ), "Intensity: %.2f%s", state.currentDeltaValue, suffix );
		}
		else
		{
			badge[0] = '\0';
		}

		if( badge[0] != '\0' )
		{
			DrawGizmoPill( dl, ImVec2( mousePos.x + 18.0f, mousePos.y - 28.0f ), badge, IM_COL32( 255, 224, 96, 235 ), view.displayW, view.displayH );
		}
	}
	else if( state.hoveredPart != GIZMO_NONE )
	{
		const char* hint = GizmoHoverLabel( state.hoveredPart );
		if( hint[0] != '\0' )
		{
			DrawGizmoPill( dl, ImVec2( mousePos.x + 16.0f, mousePos.y + 18.0f ), hint, IM_COL32( 255, 224, 96, 170 ), view.displayW, view.displayH );
		}
	}

	return modified;
}

} //namespace ImGuiTools
