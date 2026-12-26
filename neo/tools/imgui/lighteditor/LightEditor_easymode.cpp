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

// plan 3.2: the keys the tool owns; easy mode queues and swallows all of them, advanced mode F and H
static const int easyKeys[ LightEditor::NUM_EASY_KEYS ] = { K_Q, K_E, K_R, K_T, K_F, K_H, K_MOUSE1, K_MOUSE2, K_MWHEELUP, K_MWHEELDOWN, K_ENTER, K_KP_ENTER };


// ########### easy mode geometry (plan 3.3, frozen) #############
//
// Free functions on LightInfo and plain inputs, so le_selfTest can check them with no map loaded.
// idMat3 rows are the light's basis vectors: local -> world is axis * v, world -> local is
// axis.Transpose() * v (v * axis is the SAME product as axis * v). idRotation turns the other way
// from the textbook: rotation( n, a ) * v = cos( a ) v - sin( a ) ( n x v ) for v perpendicular to n.

const idVec3 LE_WorldUp( 0.0f, 0.0f, 1.0f );

// EB-10: the range of every Q and E factor
static const float MODAL_SCALE_MIN = 0.01f;
static const float MODAL_SCALE_MAX = 100.0f;

// the light's horizontal vector when the aim has none: the previous frame's, else 'first', both
// made perpendicular to n again (V-B F8); any perpendicular as the last resort
static idVec3 AutoFallbackVector( const LightAutoBase& base, const idVec3& first, const idVec3& n )
{
	idVec3 v = base.haveFallback ? base.fallback : first;
	v -= n * ( v * n );
	if( v.LengthSqr() < 1e-6f )
	{
		idVec3 up;
		n.OrthogonalBasis( v, up );
	}
	v.Normalize();
	return v;
}

// plan 3.3 autoBase, at every E1 entry
void AutoCaptureBase( const LightInfo& light, LightAutoBase& base )
{
	// the stored-to-world frame is taken once for this entry, by RunFrame on its first emitter-spot
	// AUTO frame (this function has no entity); until then, and in le_selfTest, it is the identity
	base.storedFrame.Identity();
	base.haveStoredFrame = false;
	base.farHalfWidth = 0.0f;
	base.farHalfHeight = 0.0f;
	base.handedness = -1.0f;
	base.zNear = 8.0f;
	base.centerLength = Max( light.lightCenter.Length(), 1.0f );
	base.emitterStart = light.emitter.start;
	base.haveFallback = false;
	base.fallback.Zero();

	const float targetLength = light.lightTarget.Length();
	if( light.lightType != LIGHT_SPOT || targetLength < 1e-3f )
	{
		return;
	}

	const idVec3 n = light.lightTarget / targetLength;

	// V-B F7: the far plane sits at max( end . n, 16 ) with explicit start/end, else at the target
	const float zFar = light.explicitStartEnd ? Max( light.lightEnd * n, 16.0f ) : targetLength;
	base.farHalfWidth = light.lightRight.Length() * zFar / targetLength;
	base.farHalfHeight = light.lightUp.Length() * zFar / targetLength;

	// V-B7: 0 counts as -1
	base.handedness = ( light.lightRight.Cross( light.lightUp ) * light.lightTarget > 0.0f ) ? 1.0f : -1.0f;

	if( light.explicitStartEnd )
	{
		base.zNear = light.lightStart * n;
	}
}

// S3 spot: the far plane lands on the reticle with its original size; the apex never moves.
// Returns false when the frame is skipped (aim closer than 16).
bool AutoAimSpot( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint )
{
	const idVec3 d = aimPoint - light.origin;
	const float length = d.Length();
	if( length < 16.0f )
	{
		return false;
	}

	const idMat3 axis = light.angles.ToMat3();
	const idVec3 t = axis.Transpose() * d;
	idVec3 n = t;
	n.Normalize();

	// r is the viewer's right; straight up or down it has none
	idVec3 r = n.Cross( axis.Transpose() * LE_WorldUp );
	if( r.Length() < 0.01f )
	{
		r = AutoFallbackVector( base, axis.Transpose() * idVec3( 1.0f, 0.0f, 0.0f ), n );
	}
	r.Normalize();
	base.fallback = r;
	base.haveFallback = true;

	idVec3 u = r.Cross( n );
	u.Normalize();
	const float side = ( r.Cross( u ) * n > 0.0f ) ? 1.0f : -1.0f;
	if( side != base.handedness )
	{
		u = -u;
	}

	light.lightTarget = t;
	light.lightRight = r * base.farHalfWidth;
	light.lightUp = u * base.farHalfHeight;
	if( light.explicitStartEnd )
	{
		light.lightStart = n * Min( base.zNear, 0.5f * length );
		light.lightEnd = light.lightTarget;
	}
	return true;
}

// D10 sun: only the direction follows, in world space (the renderer does not rotate a parallel
// light's lightCenter); the box stays
void AutoAimSun( LightInfo& light, const LightAutoBase& base, const idVec3& viewForward )
{
	light.lightCenter = -viewForward * base.centerLength;
	light.hasCenter = true;		// otherwise ToDict deletes the key
}

/*
S3 / D46: what AUTO does to the selected light for the aim point (and the view direction, NULL when
unknown). A spot re-aims its far plane, a sun takes the view direction, and a point light holds where
it is (D46 withdrew D25/D37: it no longer follows the player). Returns true when it wrote the light.
*/
bool AutoAimLight( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint, const idVec3* viewForward )
{
	switch( light.lightType )
	{
		case LIGHT_SPOT:
			return AutoAimSpot( light, base, aimPoint );
		case LIGHT_SUN:
			if( viewForward != NULL )
			{
				AutoAimSun( light, base, *viewForward );
				return true;
			}
			return false;
		default:
			return false;
	}
}

/*
AUTO for an emitter spot: the beam (axis[0]) through the aim point, computed in the world and stored in
the dict's space through the frame taken at entry (base.storedFrame). Under auto range the range is
max( 24, distance / 0.6 ) every frame, both ways (G0 9, choice 2), so it follows the aim and never
ratchets; otherwise the range, size and start stay. Returns false when the frame is skipped (aim
closer than 16).
*/
bool AutoAimEmitterSpot( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint )
{
	const LightStoredFrame& frame = base.storedFrame;
	const idVec3 d = aimPoint - frame.ToWorldPoint( light.origin );
	const float distance = d.Length();
	if( distance < 16.0f )
	{
		return false;
	}

	idMat3 worldAxis;
	worldAxis[0] = d / distance;
	worldAxis[1] = LE_WorldUp.Cross( worldAxis[0] );
	if( worldAxis[1].Length() < 0.01f )
	{
		// straight up or down: the previous frame's left, else the light's own
		const idMat3 current = light.angles.ToMat3() * frame.axis;
		worldAxis[1] = AutoFallbackVector( base, current[1], worldAxis[0] );
	}
	worldAxis[1].Normalize();
	worldAxis[2] = worldAxis[0].Cross( worldAxis[1] );

	// a world vector here, where a texture spot keeps a light-local one; AutoCaptureBase clears it
	base.fallback = worldAxis[1];
	base.haveFallback = true;

	// at pitch 90 ToAngles folds roll into yaw; the rotation is kept, the three numbers may change
	light.angles = frame.ToStoredAxis( worldAxis ).ToAngles();

	// G0 9: under auto range the aimed surface sits at 0.6 of the range, nearer or further, and the
	// size follows as for any range edit. Otherwise the aim turns the lamp and nothing else. The start
	// is clamped from its value at entry each frame (EmitterRangeSet clamps it to range - 1), so a near
	// aim does not eat it for the rest of the aim (DP-E4-01)
	if( EmitterAutoRangeInForce( light ) )
	{
		light.emitter.start = base.emitterStart;
		SetEmitterRange( light, distance / 0.6f );
		EmitterRangeSet( light );
	}
	return true;
}

/*
R4-3: a held point light that is still a sphere shows no orientation, so at modal entry its frame is
turned to the aim: axis[2] on the aim point, axis[0] horizontal (the viewer's left, the old point
AUTO's fallback when aiming straight up or down), right-handed. R and E are then screen-relative. A
point light with unequal radii (shaped already) keeps its frame. Returns true when it set the angles.
*/
bool ModalAlignSphere( LightInfo& light, LightAutoBase& base, const idVec3& aimPoint )
{
	if( light.lightType != LIGHT_POINT || light.lightRadius.x != light.lightRadius.y || light.lightRadius.y != light.lightRadius.z )
	{
		return false;
	}

	const idVec3 d = aimPoint - light.origin;
	const float length = d.Length();
	if( length < 1.0f )
	{
		return false;
	}
	const idVec3 n = d / length;

	idMat3 axis;
	axis[2] = n;
	axis[0] = LE_WorldUp.Cross( n );
	if( axis[0].Length() < 0.01f )
	{
		axis[0] = AutoFallbackVector( base, idVec3( 1.0f, 0.0f, 0.0f ), n );
	}
	axis[0].Normalize();
	axis[1] = axis[2].Cross( axis[0] );
	base.fallback = axis[0];
	base.haveFallback = true;

	// U-4: stored as angles; axis[0] is horizontal, so ToAngles never takes its gimbal branch. An emitter
	// omni with a bulb offset turns about its bulb, as the gizmo turns it (G0 9, RV-C-ET-02): the lamp
	// and its lit volume stay where they are
	const idVec3 bulb = LightGizmoOrigin( light );
	light.angles = axis.ToAngles();
	light.origin = LightOriginFromGizmo( light, bulb );
	return true;
}

/*
R on an emitter spot is screen-relative from its first frame: at entry the roll follows AUTO's world-up
rule, axis[1] = normalize( worldUp x axis[0] ) in the world, through the stored-to-world frame. A beam
within 0.01 of vertical has no level roll and keeps its own, as AUTO keeps the previous one; a roll
already level is left alone, so a light AUTO has just aimed is not touched. The beam does not move.
Returns true when it set the angles.
*/
bool ModalLevelSpotRoll( LightInfo& light, const LightStoredFrame& frame )
{
	if( !light.emitter.enabled || light.lightType != LIGHT_SPOT )
	{
		return false;
	}

	idMat3 worldAxis = light.angles.ToMat3() * frame.axis;
	idVec3 left = LE_WorldUp.Cross( worldAxis[0] );
	if( left.Length() < 0.01f )
	{
		return false;
	}
	left.Normalize();
	if( left * worldAxis[1] > 1.0f - 1e-5f )
	{
		return false;
	}

	worldAxis[1] = left;
	worldAxis[2] = worldAxis[0].Cross( left );
	light.angles = frame.ToStoredAxis( worldAxis ).ToAngles();
	return true;
}

/*
A gesture's entry (EnterModal). 'entry' takes the light as the gesture found it; then a held sphere
turns its frame to the last aim (R4-3) and, when 'spotFrame' is given (R on an emitter spot), the roll
is levelled (F-E-09). Cancel restores 'entry', so the authored roll and frame come back (G0 9, DP-E3-02);
the gesture itself runs from the prepared light. Returns true when it changed the light.
*/
bool ModalPrepareEntry( LightInfo& light, LightInfo& entry, LightAutoBase& base, bool aimHit, const idVec3& aimPoint, const LightStoredFrame* spotFrame )
{
	entry = light;

	bool changed = false;
	if( aimHit && ModalAlignSphere( light, base, aimPoint ) )
	{
		changed = true;
	}
	if( spotFrame != NULL && ModalLevelSpotRoll( light, *spotFrame ) )
	{
		changed = true;
	}
	return changed;
}

// centre of a spot frustum's bounds in world orientation, relative to the light origin: the near
// rectangle at zNear and the far one at zFar, half extents right * z / |target| and up * z / |target|
idVec3 SpotBoundsCenter( const idMat3& axis, const idVec3& target, const idVec3& right, const idVec3& up, float zNear, float zFar )
{
	const float targetLength = target.Length();
	const idVec3 n = target / targetLength;

	idBounds bounds;
	bounds.Clear();
	for( int i = 0; i < 8; i++ )
	{
		const float z = ( i & 1 ) ? zFar : zNear;
		const float sideRight = ( i & 2 ) ? 1.0f : -1.0f;
		const float sideUp = ( i & 4 ) ? 1.0f : -1.0f;
		const idVec3 corner = n * z + right * ( sideRight * z / targetLength ) + up * ( sideUp * z / targetLength );
		bounds.AddPoint( axis * corner );
	}
	return bounds.GetCenter();
}

// S8 Q: uniform scale about the centre of the light's bounds
void ModalScale( LightInfo& light, const LightInfo& base, float mouseX, float scaleSens )
{
	// EB-10: bounded, so no inf (exp overflows near 22000 counts) can reach cur or the dict
	float s = idMath::ClampFloat( MODAL_SCALE_MIN, MODAL_SCALE_MAX, idMath::Exp( mouseX * scaleSens ) );

	if( base.emitter.enabled && base.lightType != LIGHT_SUN )
	{
		// the lamp scales as a whole: range, size and start together; the cone and the bulb stay
		light.origin = base.origin;
		light.lightRadius = base.lightRadius * s;
		light.emitter.size = Max( base.emitter.size * s, 1.0f );
		light.emitter.start = base.emitter.start * s;
		EmitterRangeEdited( light, EM_Range( base.lightRadius ) );
		return;
	}

	if( base.lightType != LIGHT_SPOT )
	{
		// the box is centred on the origin, which stays
		light.lightRadius = base.lightRadius * s;
		light.origin = base.origin;
		return;
	}

	const float targetLength = base.lightTarget.Length();
	if( targetLength < 1e-3f )
	{
		return;
	}
	const idVec3 n = base.lightTarget / targetLength;

	// D26 / V-B F6: implicit start/end made explicit as the renderer was already clamping them (start
	// at 8 along the aim, end at the target), so the near plane scales too; derived from the base
	// every frame, so a cancel restores the implicit form exactly
	const idVec3 start = base.explicitStartEnd ? base.lightStart : n * 8.0f;
	const idVec3 end = base.explicitStartEnd ? base.lightEnd : base.lightTarget;
	const float zNear = base.explicitStartEnd ? start * n : 8.0f;
	const float zFar = base.explicitStartEnd ? end * n : targetLength;
	if( zFar < 1e-3f )
	{
		return;
	}

	// MA-1: only the far plane's minimum (16) limits the scale; the near plane is pinned at the
	// renderer's 8 rather than stopping it, so Q-left shrinks every spot and nothing jumps at entry.
	// VF-1: a far plane the renderer already holds at 16 never forces s above 1
	s = Max( s, Min( 16.0f / zFar, 1.0f ) );
	const float zNearScaled = Max( zNear * s, 8.0f );

	// both centres with the depths the renderer uses and in world orientation, so the bounds the
	// renderer culls with keep their centre exactly for every s and every axis
	const idMat3 axis = base.angles.ToMat3();
	const idVec3 centerBefore = SpotBoundsCenter( axis, base.lightTarget, base.lightRight, base.lightUp, Max( zNear, 8.0f ), Max( zFar, 16.0f ) );
	const idVec3 centerAfter = SpotBoundsCenter( axis, base.lightTarget * s, base.lightRight * s, base.lightUp * s, zNearScaled, Max( zFar * s, 16.0f ) );

	light.origin = base.origin + centerBefore - centerAfter;
	light.lightTarget = base.lightTarget * s;
	light.lightRight = base.lightRight * s;
	light.lightUp = base.lightUp * s;
	light.lightStart = n * zNearScaled;
	light.lightEnd = end * s;
	light.explicitStartEnd = true;
}

// S9 E: per-axis scale; mouse x widens, mouse up heightens, the wheel stretches along the aim
void ModalStretch( LightInfo& light, const LightInfo& base, float mouseX, float mouseY, float wheel, float scaleSens, float wheelSens )
{
	// EB-10: bounded like Q
	const float sx = idMath::ClampFloat( MODAL_SCALE_MIN, MODAL_SCALE_MAX, idMath::Exp( mouseX * scaleSens ) );
	const float sy = idMath::ClampFloat( MODAL_SCALE_MIN, MODAL_SCALE_MAX, idMath::Exp( -mouseY * scaleSens ) );
	float sz = idMath::ClampFloat( MODAL_SCALE_MIN, MODAL_SCALE_MAX, idMath::Exp( wheel * wheelSens ) );

	if( base.emitter.enabled && base.lightType == LIGHT_SPOT )
	{
		// mouse x widens cone h, mouse y cone v, the wheel moves the range; the bulb stays
		SetEmitterConeFromTan( light.emitter, base.emitter.tanHalfH * sx, base.emitter.tanHalfV * sy );
		light.emitter.size = base.emitter.size;
		light.origin = base.origin;
		SetEmitterRange( light, EM_Range( base.lightRadius ) * sz );
		EmitterRangeEdited( light, EM_Range( base.lightRadius ) );
		return;
	}

	if( base.lightType == LIGHT_SPOT )
	{
		const float targetLength = base.lightTarget.Length();
		if( base.explicitStartEnd && targetLength > 1e-3f )
		{
			// MA-4: wheel down must not pull the far plane inside the near one (zFar < zNear inverts
			// the falloff); end stays at least one unit beyond max( start . n, 8 ). VF-1: an end that
			// is already closer is left where it was authored, never pushed out at entry
			const idVec3 n = base.lightTarget / targetLength;
			const float startDepth = base.lightStart * n;
			const float endDepth = base.lightEnd * n;
			if( endDepth > 1e-3f )
			{
				sz = Max( sz, Min( ( Max( startDepth, 8.0f ) + 1.0f ) / endDepth, 1.0f ) );
			}
		}

		// the far plane moves through the reticle; start and the apex stay
		light.lightRight = base.lightRight * sx;
		light.lightUp = base.lightUp * sy;
		light.lightTarget = base.lightTarget * sz;
		if( base.explicitStartEnd )
		{
			light.lightEnd = base.lightEnd * sz;
		}
		light.origin = base.origin;
		return;
	}

	light.lightRadius.Set( base.lightRadius.x * sx, base.lightRadius.y * sy, base.lightRadius.z * sz );
	light.equalRadius = ( light.lightRadius.x == light.lightRadius.y && light.lightRadius.y == light.lightRadius.z );

	if( base.emitter.enabled && base.lightType == LIGHT_POINT )
	{
		// an emitter's origin is the lamp: the radii scale about the bulb, which stays in its fixture
		light.origin = base.origin;
	}
	else
	{
		// D11 / Q5: the near (-Z) face stays put, so the origin travels half the stretch along the aim
		const idMat3 axis = base.angles.ToMat3();
		light.origin = base.origin + axis[2] * ( base.lightRadius.z * sz - base.lightRadius.z );
	}

	// an emitter's radius is its range
	light.emitter.size = base.emitter.size;
	EmitterRangeEdited( light, EM_Range( base.lightRadius ) );
}

// S10 R / D12: roll about the aim, pitch about the viewer's right, yaw about the frame's up, by
// on-screen effect (mouse right = clockwise seen from behind, mouse up = aim up, wheel up = aim
// left); the signs are the ones that make le_selfTest's three exact checks pass. The axes are the
// frame at modal entry, which AUTO has aligned with the view.
void ModalRotate( LightInfo& light, const LightInfo& base, float mouseX, float mouseY, float wheel, float rotSens, float rotWheelSens )
{
	const float rollAngle = -mouseX * rotSens;
	const float pitchAngle = mouseY * rotSens;
	const float yawAngle = -wheel * rotWheelSens;

	if( base.lightType != LIGHT_SPOT || base.emitter.enabled )
	{
		// right-handed frames. A point light aims along axis[2], with axis[0] the viewer's left and
		// axis[1] up; an emitter spot's beam is axis[0], with axis[1] left and axis[2] up
		const bool beamIsX = ( base.lightType == LIGHT_SPOT );
		const int aim = beamIsX ? 0 : 2;
		const int left = beamIsX ? 1 : 0;
		const int up = beamIsX ? 2 : 1;

		const idMat3 axis = base.angles.ToMat3();
		const idRotation roll( vec3_origin, axis[aim], rollAngle );
		const idRotation pitch( vec3_origin, -axis[left], pitchAngle );
		const idRotation yaw( vec3_origin, axis[up], yawAngle );

		idMat3 rotated;
		for( int i = 0; i < 3; i++ )
		{
			rotated[i] = yaw * ( pitch * ( roll * axis[i] ) );
		}
		light.angles = rotated.ToAngles();		// U-4
		return;
	}

	// spot: rotate the five vectors inside light space, apex fixed; angles stay
	const float targetLength = base.lightTarget.Length();
	if( targetLength < 1e-3f )
	{
		return;
	}
	const idVec3 n = base.lightTarget / targetLength;
	idVec3 right = base.lightRight - n * ( base.lightRight * n );
	if( right.LengthSqr() < 1e-6f )
	{
		// MA-6: no right vector (zero, or along the target) gives no frame; Normalize would make NaNs
		return;
	}
	right.Normalize();

	// right x n is the frame's up whatever the spot's handedness (it equals up for Doom's default)
	idVec3 up = right.Cross( n );
	up.Normalize();

	const idRotation roll( vec3_origin, n, rollAngle );
	const idRotation pitch( vec3_origin, right, pitchAngle );
	const idRotation yaw( vec3_origin, up, yawAngle );

	light.lightTarget = yaw * ( pitch * ( roll * base.lightTarget ) );
	light.lightRight = yaw * ( pitch * ( roll * base.lightRight ) );
	light.lightUp = yaw * ( pitch * ( roll * base.lightUp ) );
	light.lightStart = yaw * ( pitch * ( roll * base.lightStart ) );
	light.lightEnd = yaw * ( pitch * ( roll * base.lightEnd ) );
}

// S11 T / D13 / Q7: mouse x walks the hue forever, mouse y the intensity, the saturation stays. A white
// or grey light has no hue to walk, so it starts as gold at 25 % saturation: entering T shows the gold
// at once and a cancel restores the white. The two ImGui converters are pure (no context).
void ModalColor( LightInfo& light, const LightInfo& base, float mouseX, float mouseY, float hueSens, float intSens, float maxIntensity )
{
	float intensity = Max3( base.color.x, base.color.y, base.color.z );
	if( intensity <= 0.0f )
	{
		intensity = 1.0f;
	}

	float h, s, v;
	ImGui::ColorConvertRGBtoHSV( base.color.x / intensity, base.color.y / intensity, base.color.z / intensity, h, s, v );
	if( s < 0.001f )
	{
		h = 0.125f;		// 45 degrees
		s = 0.25f;
	}

	// wrap before ImGui, whose ImFmod keeps the sign of a negative hue
	h = idMath::Frac( h + mouseX * hueSens );
	intensity = idMath::ClampFloat( 0.01f, maxIntensity, intensity * idMath::Exp( -mouseY * intSens ) );

	float r, g, b;
	ImGui::ColorConvertHSVtoRGB( h, s, 1.0f, r, g, b );
	light.color.Set( r * intensity, g * intensity, b * intensity );
}

// ########### easy mode (plan 3.1, plan 3.2, plan 3.6, plan 3.8, plan 3.9) #############

static int EasyKeySlot( int keyNum )
{
	for( int i = 0; i < LightEditor::NUM_EASY_KEYS; i++ )
	{
		if( easyKeys[ i ] == keyNum )
		{
			return i;
		}
	}
	return -1;
}

static bool IsModalKey( int keyNum )
{
	return ( keyNum == K_Q || keyNum == K_E || keyNum == K_R || keyNum == K_T );
}

/*
plan 3.2: every SE_KEY, before ImGuiHook::InjectSysEvent's gate. One edge source in both modes: a down
with the latch clear is one press, a down with the latch set is WM_KEYDOWN auto-repeat, an up clears
the latch. The latch is kept whatever the mode; only the queuing depends on it. Returns true to
swallow the event (no binding fires, ImGui never sees it).
*/
bool LightEditor::KeyEvent( int keyNum, bool down )
{
	// TRACK J ( J-d editor, V8 ): Escape, sent here by idCommonLocal::ProcessEvent in place of the pause menu while the
	// panel has a light and the cursor. With a text field or a popup active it is ImGui's ( it ends the field, closes the
	// popup ); otherwise the down is taken and the panel's next frame cancels the light. Its up is never taken: ImGui
	// did not see that down, and an up without one changes nothing there
	if( keyNum == K_ESCAPE )
	{
		if( down && !EasyModeActive() && isShown && lightEntity != NULL && !panelWantsText && !panelPopupOpen )
		{
			escapePressed = true;
			return true;
		}
		return false;
	}

	const int slot = EasyKeySlot( keyNum );
	if( slot < 0 )
	{
		return false;
	}

	// WP-LE1 runtime check: do mouse buttons or the wheel reach SE_KEY twice under DirectInput?
	if( le_logInput.GetBool() && editorOpen && ( keyNum == K_MOUSE1 || keyNum == K_MOUSE2 || keyNum == K_MWHEELUP || keyNum == K_MWHEELDOWN ) )
	{
		common->Printf( "le_logInput: frame %d %s %s\n", idLib::frameNumber, idKeyInput::KeyNumToString( ( keyNum_t )keyNum ), down ? "down" : "up" );
	}

	if( !down )
	{
		// an up is taken exactly when its down was, so ImGui never sees half a press
		const bool swallow = keySwallowed[ slot ];
		keyLatched[ slot ] = false;
		keySwallowed[ slot ] = false;
		return swallow;
	}

	if( keyLatched[ slot ] )
	{
		return keySwallowed[ slot ];
	}
	keyLatched[ slot ] = true;

	// D39: F and H belong to the tool in both modes, the rest only in easy mode
	bool own = editorOpen && ( easyMode || keyNum == K_F || keyNum == K_H );
	if( own && !easyMode && ImGuiHook::IsInitialized() && ImGui::GetIO().WantTextInput )
	{
		// silent while typing: in a focused text field F and H are letters
		own = false;
	}
	keySwallowed[ slot ] = own;

	// a full queue drops the newest press (idStaticList::Append asserts when full, so test first)
	if( own && pressQueue.Num() < pressQueue.Max() )
	{
		pressQueue.Append( keyNum );
	}
	return own;
}

/*
the frame between the light's spawn dict pose and the world, read as idLight::UpdateChangeableSpawnArgs
derives the entity frame from the same dict; nowOrigin and nowAxis are the entity's physics pose.
A light without light_origin gets the identity: its entity frame comes from "angles", the key the
editor writes the light's own rotation to, so E would follow every edit (RV-G4-04). Unbound it is the
identity anyway; bound, the light is aimed in its stored space, which is right while the bind master
is at its spawn pose. Pure, so le_selfTest can call it with no entity
*/
void LightStoredFrameFromDict( const idDict& args, const idVec3& nowOrigin, const idMat3& nowAxis, LightStoredFrame& frame )
{
	frame.Identity();

	if( args.FindKey( "light_origin" ) == NULL )
	{
		return;
	}

	idVec3 entOrigin;
	idMat3 entAxis;
	args.GetVector( "origin", "0 0 0", entOrigin );
	if( args.GetString( "model" )[0] != '\0' )
	{
		// only entities with a model have origin brushes (BRUSH_ORIGIN_KEY of the game)
		entOrigin += args.GetVector( "__brushOrigin", "0 0 0" );
	}

	if( !args.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", entAxis ) )
	{
		idAngles entAngles;

		entAxis.Identity();
		if( args.GetAngles( "angles", "0 0 0", entAngles ) )
		{
			if( entAngles.pitch != 0.0f || entAngles.yaw != 0.0f || entAngles.roll != 0.0f )
			{
				entAxis = entAngles.ToMat3();
			}
		}
		else
		{
			const float angle = args.GetFloat( "angle" );
			if( angle != 0.0f )
			{
				entAxis = idAngles( 0.0f, angle, 0.0f ).ToMat3();
			}
		}
	}

	frame.storedOrigin = entOrigin;
	frame.worldOrigin = nowOrigin;
	frame.axis = entAxis.Transpose() * nowAxis;
}

// the same for a live light entity: its spawn args and its physics pose now
static void LightStoredFrameOf( idEntity* light, LightStoredFrame& frame )
{
	frame.Identity();

	const idDict* args = gameEdit->EntityGetSpawnArgs( light );
	if( args == NULL )
	{
		return;
	}

	idVec3 nowOrigin;
	idMat3 nowAxis;
	gameEdit->EntityGetOrigin( light, nowOrigin );
	gameEdit->EntityGetAxis( light, nowAxis );
	LightStoredFrameFromDict( *args, nowOrigin, nowAxis, frame );
}

/*
plan 3.9: once per frame from the top of idCommonLocal::Draw's map-spawned branch, before the scene is
drawn. Consumes the presses in order, runs the state machine and applies the preview through the
panel's own TempApplyChanges when cur changed. No ImGui frame or draw call.
*/
void LightEditor::RunFrame()
{
	// Draw() also runs from UpdateScreen and StartWipe
	if( !editorOpen || idLib::frameNumber == lastRunFrame )
	{
		return;
	}

	// D27: a skipped frame (the Esc shell, a wipe, a load) drops what piled up meanwhile
	const bool resumed = ( idLib::frameNumber != lastRunFrame + 1 );
	lastRunFrame = idLib::frameNumber;

	// the engine's key table sees every SE_KEY, also those the console or a menu ate
	for( int i = 0; i < NUM_EASY_KEYS; i++ )
	{
		if( keyLatched[ i ] && !idKeyInput::IsDown( easyKeys[ i ] ) )
		{
			keyLatched[ i ] = false;
		}
	}

	int mouseX, mouseY, mouseButton;
	bool mouseDown;
	usercmdGen->MouseState( &mouseX, &mouseY, &mouseButton, &mouseDown );
	if( resumed )
	{
		pressQueue.Clear();
		lastMouseX = mouseX;
		lastMouseY = mouseY;
	}
	if( easyMode && easyState == EASY_MODAL && !console->Active() && !common->Dialog().IsDialogActive() )
	{
		modalX += mouseX - lastMouseX;
		modalY += mouseY - lastMouseY;
	}
	lastMouseX = mouseX;
	lastMouseY = mouseY;

	// presses that write cur (undo, cancel) raise applyPending themselves
	for( int i = 0; i < pressQueue.Num(); i++ )
	{
		if( !HandlePress( pressQueue[ i ] ) )
		{
			break;
		}
	}
	pressQueue.Clear();

	lastAimHit = false;
	if( easyMode && lightEntity != NULL )
	{
		// AUTO and the modals recompute the pose every frame; only a frame whose result differs has
		// written anything, so a still view applies nothing (no sound restart while you look)
		LightPose before;
		before.Capture( cur );
		const LightInfo frameStart = cur;		// TRACK J ( J-d editor, V4 ): for PanelGuardEdits below

		if( easyState == EASY_AUTO )
		{
			// D8: the light's own clip model is out of this one trace, so a fixture never catches the aim
			idVec3 hitNormal;
			lastAimHit = gameEdit->PlayerTraceFromEye( le_traceDist.GetFloat(), lightEntity, lastAim, hitNormal );

			// S3: on a miss nothing moves this frame; a point light holds anyway (D46), the trace only
			// feeds the reticle. TRACK J ( J-d editor ): a sun takes the view direction and never the aim point, so it
			// follows on a miss too: looking at the open sky, where a sun is aimed from, no longer freezes it
			if( cur.lightType == LIGHT_SUN || ( lastAimHit && cur.lightType != LIGHT_POINT ) )
			{
				if( cur.emitter.enabled && cur.lightType == LIGHT_SPOT )
				{
					// the aim is a world point; a light_origin light on a moved entity stores its pose in the
					// dict's space. The frame is taken once per AUTO entry, before AUTO writes anything, and
					// kept: read back every frame it would follow the rotation AUTO writes (RV-G4-04)
					if( !autoBase.haveStoredFrame )
					{
						LightStoredFrameOf( lightEntity, autoBase.storedFrame );
						autoBase.haveStoredFrame = true;
					}
					AutoAimEmitterSpot( cur, autoBase, lastAim );
				}
				else
				{
					// PlayerGetRenderView dereferences the local player unchecked
					renderView_t view;
					const bool haveView = ( cur.lightType == LIGHT_SUN && gameEdit->PlayerIsValid() && gameEdit->PlayerGetRenderView( view ) );
					AutoAimLight( cur, autoBase, lastAim, haveView ? &view.viewaxis[0] : NULL );
				}
			}
		}
		else if( easyState == EASY_MODAL )
		{
			// D17: a pure function of modalBase and the counts since modal entry, no integration
			const float mouseX = ( float )modalX;
			const float mouseY = ( float )modalY;
			const float wheel = ( float )modalWheel;
			switch( modalKey )
			{
				case K_Q:
					ModalScale( cur, modalBase, mouseX, le_scaleSens.GetFloat() );
					break;
				case K_E:
					ModalStretch( cur, modalBase, mouseX, mouseY, wheel, le_scaleSens.GetFloat(), le_wheelSens.GetFloat() );
					break;
				case K_R:
					ModalRotate( cur, modalBase, mouseX, mouseY, wheel, le_rotSens.GetFloat(), le_rotWheelSens.GetFloat() );
					break;
				case K_T:
					ModalColor( cur, modalBase, mouseX, mouseY, le_hueSens.GetFloat(), le_intSens.GetFloat(), le_maxIntensity.GetFloat() );
					// under auto range an emitter's range follows its intensity
					EmitterReachChanged( cur );
					break;
				default:
					break;
			}
		}

		// TRACK J ( J-d editor, V4 ): what the panel's edits may not leave on a light, a gesture may not either: Q and E
		// scaled a texture light's radius below 1 ( written "0 0 0" ) and a spot's vectors to nothing
		PanelGuardEdits( cur, frameStart );

		LightPose after;
		after.Capture( cur );
		if( memcmp( &before, &after, sizeof( before ) ) != 0 )
		{
			applyPending = true;
		}
	}

	// ST-3: the panel's rule, apply only what was written; TempApplyChanges clears the flag
	if( applyPending )
	{
		TempApplyChanges();
	}
}

/*
plan 3.1: one counted press. Returns false when the rest of this frame's presses must be dropped
(a mode switch: F, or RMB out of easy mode).
*/
bool LightEditor::HandlePress( int key )
{
	// UI-5: any press ends the "nothing selected" hint
	hintUntilFrame = 0;

	if( key == K_H )
	{
		le_showLegend.SetBool( !le_showLegend.GetBool() );
		return true;
	}

	if( key == K_F )
	{
		SwitchMode();
		return false;
	}

	// advanced mode queues only F and H
	if( !easyMode )
	{
		return true;
	}

	// D49: Enter saves the light to the .map (with the panel's own save, the only writers). A modal
	// ends first, keeping its result as a checkpoint as LMB does. On success the saved shape gives
	// AUTO its new endpoint dimensions and AUTO resumes; on any failure (no locator, refused file,
	// skipped block, short write) the state stays, a checkpoint keeps its undo, the warning shows,
	// and Enter again retries
	if( key == K_ENTER || key == K_KP_ENTER )
	{
		if( easyState == EASY_MODAL )
		{
			TakeCheckpoint( modalEntry );
			easyState = EASY_CHECKPOINT;
		}
		if( easyState != EASY_NONE && SaveChanges( true, true ) )
		{
			checkpointUndo.Defaults();
			checkpointEmit.Clear();
			AutoCaptureBase( cur, autoBase );
			easyState = EASY_AUTO;
		}
		return true;
	}

	switch( easyState )
	{
		case EASY_NONE:
			if( key == K_MOUSE1 )
			{
				// D30 / D4: AUTO only if LightEditorInit ran during the call; its return value only says
				// the click was consumed (it is true inside SelectEntity's 300 ms debounce)
				gameEdit->EditEntitySelectFromView();
				if( lightEntity != NULL )
				{
					easyState = EASY_AUTO;
				}
				else
				{
					// UI-5: a miss, a non-light or the debounce: say so instead of staying silent
					hintText = "nothing selected: aim at a light's volume (r_showLights 3) and press LMB";
					hintUntilFrame = idLib::frameNumber + 90;
				}
			}
			else if( key == K_MOUSE2 )
			{
				// S4: back out of easy mode to the state editLights opened in (nothing shown, the
				// game's mouse, lights pickable); the editor stays open, only the command closes it
				SwitchMode();
				return false;
			}
			break;

		case EASY_AUTO:
			if( key == K_MOUSE1 )
			{
				// S5: freeze; nothing is applied, cur stays
				TakeCheckpoint( cur );
				easyState = EASY_CHECKPOINT;
			}
			else if( key == K_MOUSE2 )
			{
				// S4 / D7: revert, deselect, and back out of easy mode as from NONE
				Deselect( false );
				SwitchMode();
				return false;
			}
			else if( IsModalKey( key ) )
			{
				EnterModal( key );
			}
			break;

		case EASY_CHECKPOINT:
			if( key == K_MOUSE1 )
			{
				// D49: LMB releases the checkpoint (Enter saves): cur kept, and its shape gives AUTO
				// its new endpoint dimensions
				checkpointUndo.Defaults();
				checkpointEmit.Clear();
				AutoCaptureBase( cur, autoBase );
				easyState = EASY_AUTO;
			}
			else if( key == K_MOUSE2 )
			{
				// D7: undo the checkpoint; AUTO resumes from the state the checkpoint was made from
				UndoCheckpoint();
				checkpointEmit.Clear();
				easyState = EASY_AUTO;
			}
			// S8: Q, E, R and T do nothing here
			break;

		case EASY_MODAL:
			if( key == K_MOUSE1 )
			{
				TakeCheckpoint( modalEntry );
				easyState = EASY_CHECKPOINT;
			}
			else if( key == K_MOUSE2 || key == modalKey )
			{
				// U-2: the same key again, or RMB, cancels exactly (D17), to the light as the gesture found
				// it: before ModalAlignSphere or ModalLevelSpotRoll touched it (G0 9, DP-E3-02)
				cur = modalEntry;
				applyPending = true;
				easyState = EASY_AUTO;
			}
			else if( key == K_MWHEELUP || key == K_MWHEELDOWN )
			{
				modalWheel += ( key == K_MWHEELUP ) ? 1 : -1;
			}
			// another modal key is ignored: one modalBase at a time keeps the undo exact
			break;
	}

	return true;
}

// E2's entry (LMB in AUTO or in a gesture, Enter in a gesture): the light to come back to, with the emit
// keys it has then (RV-C-ET-01), because F may open the panel and its tabs while the checkpoint stands
void LightEditor::TakeCheckpoint( const LightInfo& undo )
{
	checkpointUndo = undo;
	checkpointEmit.Clear();
	if( lightEntity != NULL )
	{
		CheckpointKeys( *gameEdit->EntityGetSpawnArgs( lightEntity ), undo, checkpointEmit );
	}
}

// RMB on a checkpoint: the light as it was, its kind included. Applied here as Cancel applies, since
// TempApplyChanges writes only what ToDict writes and would leave an emitter "1"
void LightEditor::UndoCheckpoint()
{
	cur = checkpointUndo;
	applyPending = false;
	if( lightEntity != NULL )
	{
		idDict d;
		CheckpointUndoDict( cur, *gameEdit->EntityGetSpawnArgs( lightEntity ), checkpointEmit, d );
		gameEdit->EntityChangeSpawnArgs( lightEntity, &d );
		gameEdit->EntityUpdateChangeableSpawnArgs( lightEntity, NULL );
		entityTouched = true;
	}
	// TRACK J ( J-d editor, C6 ): the panel's combos follow the light that came back
	SelectCurrentTexture();
	currentStyleIndex = ( cur.lightStyle >= 0 && cur.lightStyle < styleNames.Num() ) ? cur.lightStyle + 1 : 0;
}

// S6: F in both directions, and RMB out of easy mode (NONE, or AUTO after its deselect)
void LightEditor::SwitchMode()
{
	gizmoState.Reset();

	if( easyMode )
	{
		if( easyState == EASY_MODAL )
		{
			cur = modalEntry;
			applyPending = true;
			easyState = EASY_AUTO;
		}
		easyMode = false;
	}
	else
	{
		easyMode = true;
		if( lightEntity == NULL )
		{
			easyState = EASY_NONE;
		}
		else if( easyState == EASY_AUTO )
		{
			// panel edits become AUTO's new endpoint dimensions
			AutoCaptureBase( cur, autoBase );
		}
	}

	// easy mode draws its overlay; advanced mode draws the panel only with a light, else it waits for
	// a pick with the game's mouse, as the editor did before easy mode
	isShown = easyMode || lightEntity != NULL;
	// the panel gets the cursor; easy mode, and advanced mode with no light, keep the grabbed mouse
	SetReleaseToolMouse( !easyMode && lightEntity != NULL );

	// D5: never usercmdGen->Clear() (the grab change runs it already); the key latches stay, the
	// keys are still down. The caller drops the rest of this frame's presses.
	ImGuiHook::ResetInputLatches();

	int mouseButton;
	bool mouseDown;
	usercmdGen->MouseState( &lastMouseX, &lastMouseY, &mouseButton, &mouseDown );
}

// U-2: Q, E, R or T pressed in AUTO
void LightEditor::EnterModal( int key )
{
	// an emitter spot's R works in the light's frame, so its roll is levelled first (in the world, through
	// the frame AUTO took for this entry, else the light's own now)
	LightStoredFrame frame;
	const LightStoredFrame* spotFrame = NULL;
	if( key == K_R && cur.emitter.enabled && cur.lightType == LIGHT_SPOT && lightEntity != NULL )
	{
		if( autoBase.haveStoredFrame )
		{
			frame = autoBase.storedFrame;
		}
		else
		{
			LightStoredFrameOf( lightEntity, frame );
		}
		spotFrame = &frame;
	}

	if( ModalPrepareEntry( cur, modalEntry, autoBase, lastAimHit, lastAim, spotFrame ) )
	{
		applyPending = true;
	}

	modalKey = key;
	modalBase = cur;
	modalX = 0;
	modalY = 0;
	modalWheel = 0;
	easyState = EASY_MODAL;

	// the mouse reference was re-based before this frame's presses ran
}

// D30: the one deselect routine of Apply, Cancel, RMB in AUTO and the editLights off path
bool LightEditor::Deselect( bool commit )
{
	if( commit )
	{
		// D48: Apply is the original editor's in-memory commit, written by the panel's save; a commit
		// that cannot be located keeps the light selected and the warning says why
		if( !SaveChanges( false, false ) )
		{
			return false;
		}
	}
	else
	{
		CancelChanges();
	}

	gameEdit->ClearEntitySelection();
	Reset();
	entityName.Clear();
	easyState = EASY_NONE;
	checkpointEmit.Clear();
	return true;
}

// plan 3.8: editLights on
void LightEditor::Open()
{
	// D48: opened again while open never writes; it says what it drops
	if( editorOpen )
	{
		WarnUnsavedApplies();
	}

	editorOpen = true;
	hintUntilFrame = 0;
	// le_startEasy picks the opening mode; F switches either way (S6). Advanced mode starts as the
	// editor did before easy mode: nothing shown and the game's mouse, until a pick (LightEditorInit)
	// shows the panel and releases the cursor
	easyMode = le_startEasy.GetBool();
	isShown = easyMode;
	easyState = EASY_NONE;

	Reset();
	entityName.Clear();

	// TRACK J ( J-d editor, C2 and V3 ): the list of what was applied on this map is kept from the last editLights, without
	// its pending flags; a map shutdown has cleared it ( Close )
	for( int i = 0; i < committed.Num(); i++ )
	{
		committed[ i ].pending = false;
	}
	lastWarning.Clear();

	// G0 9: a new session; Equilateral shows ticked again for an emitter omni with equal radii
	equilateralUnticked = false;

	// required: the off path never cleared releaseMouse
	SetReleaseToolMouse( false );
	ImGuiHook::ResetInputLatches();

	pressQueue.Clear();
	int mouseButton;
	bool mouseDown;
	usercmdGen->MouseState( &lastMouseX, &lastMouseY, &mouseButton, &mouseDown );
	lastRunFrame = -2;
}

/*
plan 3.8 / D16 / D48: editLights off and map shutdown. Never saves and is idempotent. Pending panel
Applies are dropped after one console warning; that printf is its only engine call (on a quit the
first MapShutdown has already emptied the list, so the second one, after ImGui and the renderer
are gone, prints nothing).
*/
void LightEditor::Close()
{
	WarnUnsavedApplies();

	Reset();
	entityName.Clear();

	// TRACK J ( J-d editor, C2 and V3 ): the pending Applies are dropped, as the warning says. Where each committed light
	// sits in the file ( its origin on disk, a name given in memory only, a new light ) describes the loaded map's
	// in-memory copy, which holds the applied edits, so it lives as long as that copy is in use and no longer:
	// - the mapper's close ( the editLights command, the window's X ) keeps the list for the next editLights. Cmd_EditLights_f
	//   clears EDITOR_LIGHT from com_editors before it calls this, which is how the two closes are told apart;
	// - a map shutdown ( idGameLocal::MapShutdown: EDITOR_LIGHT still set, or the editor not open at all ) clears it. The
	//   .map's time, which phase 2 went by, was wrong both ways: a save from TrenchBroom without a reload dropped a list
	//   that still held, and a reload could keep one that did not.
	// Known limit: a reload of the same, unchanged map keeps the in-memory copy ( idGameLocal::LoadMap parses again only
	// where the file changed ), so a light applied but never saved before that reload is again refused by the save, with
	// its warning, as before phase 2. No engine call here
	const bool mappersClose = editorOpen && ( com_editors & EDITOR_LIGHT ) == 0;
	if( !mappersClose )
	{
		committed.Clear();
	}
	for( int i = 0; i < committed.Num(); i++ )
	{
		committed[ i ].pending = false;
	}
	lastWarning.Clear();

	easyState = EASY_NONE;
	checkpointEmit.Clear();
	easyMode = true;
	isShown = false;
	editorOpen = false;
	pressQueue.Clear();

	SetReleaseToolMouse( false );
}

/*
D32: from idGameLocal::UnregisterEntity, after ~idLight has run. Compares and assigns only; it also
fires during the second MapShutdown of a quit and for MP predicted entities.
*/
void LightEditor::EntityRemoved( idEntity* ent )
{
	if( ent == NULL || ent != lightEntity )
	{
		return;
	}

	// a light created in this session and removed again is not appended to the file (its pending
	// Apply, if any, goes with it)
	const int commitNum = entityNameFromDict ? FindCommit( entityName ) : -1;
	if( commitNum >= 0 && committed[ commitNum ].isNew )
	{
		committed.RemoveIndex( commitNum );
	}

	Reset();
	entityName.Clear();
	easyState = EASY_NONE;

	// the checkpoint and the modal snapshot belonged to the removed light
	checkpointUndo.Defaults();
	checkpointEmit.Clear();
	modalBase.Defaults();
	modalEntry.Defaults();
	modalKey = 0;
	modalX = 0;
	modalY = 0;
	modalWheel = 0;
}

// plan 3.6: drawn in Draw() (the ImGui pass), never in RunFrame
void LightEditor::DrawEasyOverlay()
{
	ImGuiIO& io = ImGui::GetIO();

	const char* stateText = "NONE";
	ImU32 reticleColor = IM_COL32( 255, 255, 255, 255 );
	switch( easyState )
	{
		case EASY_NONE:
			break;
		case EASY_AUTO:
			// D46: a point light holds where it is; spots and suns follow the aim
			stateText = ( cur.lightType == LIGHT_POINT ) ? "HOLD (LMB checkpoints, ENTER saves)" : "AUTO (LMB checkpoints, ENTER saves)";
			reticleColor = lastAimHit ? IM_COL32( 64, 255, 64, 255 ) : IM_COL32( 128, 128, 128, 255 );
			break;
		case EASY_CHECKPOINT:
			stateText = "CHECKPOINT (ENTER saves, LMB releases, RMB undoes)";
			reticleColor = IM_COL32( 64, 255, 255, 255 );
			break;
		case EASY_MODAL:
			reticleColor = IM_COL32( 255, 160, 0, 255 );
			switch( modalKey )
			{
				case K_Q:
					stateText = "Q: scaling (Q again or RMB cancels, LMB checkpoints, ENTER saves)";
					break;
				case K_E:
					stateText = "E: stretching (E again or RMB cancels, LMB checkpoints, ENTER saves)";
					break;
				case K_R:
					stateText = "R: rotating (R again or RMB cancels, LMB checkpoints, ENTER saves)";
					break;
				default:
					stateText = "T: colour (T again or RMB cancels, LMB checkpoints, ENTER saves)";
					break;
			}
			break;
	}

	// NoInputs is load-bearing: io.MouseDown is fed from the key state even without ImGui input
	ImGui::SetNextWindowPos( ImVec2( 10.0f, 10.0f ) );
	ImGui::Begin( "##lightEditorEasy", NULL, ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings );

	// UI-5 / D48: a transient note ("saved <name>", "nothing selected ...") replaces the subject
	const char* subject = "aim at a light and press LMB";
	if( idLib::frameNumber < hintUntilFrame )
	{
		subject = hintText.c_str();
	}
	else if( lightEntity != NULL )
	{
		subject = entityName.c_str();
	}
	ImGui::Text( "Light editor - EASY | %s | %s%s", stateText, subject, le_showLegend.GetBool() ? "" : "  H: legend" );

	if( lightEntity != NULL )
	{
		static const char* falloffNames[] = { "inverse square", "linear", "smooth", "exponential", "inverse square clamped" };
		const int falloff = idMath::ClampInt( 0, IM_ARRAYSIZE( falloffNames ) - 1, cur.emitter.falloff );
		const char* autoText = cur.autoRange ? ", auto range" : "";
		if( cur.emitter.enabled && cur.lightType == LIGHT_SPOT )
		{
			ImGui::Text( "emitter spot: range %.0f, cone %.0f x %.0f, %s, size %.0f%s", EM_Range( cur.lightRadius ), cur.emitter.coneH, cur.emitter.coneV, falloffNames[ falloff ], cur.emitter.size, autoText );
		}
		else if( cur.emitter.enabled && cur.lightType == LIGHT_POINT )
		{
			ImGui::Text( "emitter omni: range %.0f, %s, size %.0f%s", EM_Range( cur.lightRadius ), falloffNames[ falloff ], cur.emitter.size, autoText );
		}
		else if( cur.emitter.enabled )
		{
			ImGui::TextUnformatted( "emitter sun" );
		}
		else if( cur.pictureEmitter )
		{
			// TRACK J ( WP-J26 ): an emitter drawn as its texture light
			ImGui::TextUnformatted( ( cur.lightType == LIGHT_SPOT ) ? "emitter spot ( picture )" : ( cur.lightType == LIGHT_SUN ) ? "emitter sun ( picture )" : "emitter point ( picture )" );
		}
		else
		{
			// TRACK J ( J-d editor, rough edges ): which of the three it is
			ImGui::TextUnformatted( ( cur.lightType == LIGHT_SPOT ) ? "texture spot" : ( cur.lightType == LIGHT_SUN ) ? "texture sun" : "texture point" );
		}
		// TRACK J ( J-d editor ): where the sun stands, as the panel's sliders show it; in AUTO it follows the view
		if( cur.lightType == LIGHT_SUN )
		{
			float sunAzimuth = SUN_AIM_DEFAULT_AZIMUTH;
			float sunElevation = SUN_AIM_DEFAULT_ELEVATION;
			SunAimFromCenter( SunAimStoredCenter( cur ), sunAzimuth, sunElevation );
			ImGui::Text( "sun aim: azimuth %.1f, elevation %.1f", sunAzimuth, sunElevation );
		}
	}

	if( !lastWarning.IsEmpty() )
	{
		ImGui::TextColored( ImVec4( 1.0f, 0.75f, 0.2f, 1.0f ), "%s", lastWarning.c_str() );
	}

	// D48: only the panel's save writes panel Applies; leaving drops them
	const int pendingApplies = PendingApplies();
	if( pendingApplies > 0 )
	{
		ImGui::Text( "%d applied in the panel, not saved (F, then Ctrl+S)", pendingApplies );
	}

	if( le_showLegend.GetBool() )
	{
		ImGui::Separator();
		ImGui::TextUnformatted( "LMB  select / checkpoint / release checkpoint" );
		ImGui::TextUnformatted( "ENTER  save the light to the map" );
		ImGui::TextUnformatted( "RMB  back: cancel modal / undo checkpoint / leave easy mode" );
		ImGui::TextUnformatted( "Q    scale (mouse x)                 E    scale X/Y (mouse), Z (wheel)" );
		ImGui::TextUnformatted( "R    rotate Z (mouse x) X (mouse y) Y (wheel)        modal keys toggle; same key or RMB cancels" );
		ImGui::TextUnformatted( "T    hue (mouse x), brightness (mouse y)" );
		ImGui::TextUnformatted( "F    advanced panel                  H    hide this legend" );
	}

	ImGui::End();

	// the reticle: a cross at the screen centre, a circle where AUTO aims
	ImDrawList* drawList = ImGui::GetForegroundDrawList();
	const ImVec2 center( io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f );
	drawList->AddLine( ImVec2( center.x - 6.0f, center.y ), ImVec2( center.x + 6.0f, center.y ), reticleColor, 2.0f );
	drawList->AddLine( ImVec2( center.x, center.y - 6.0f ), ImVec2( center.x, center.y + 6.0f ), reticleColor, 2.0f );

	viewDef_t viewDef;
	if( easyState == EASY_AUTO && lastAimHit && SetupToolView( viewDef ) )
	{
		// V-B20: idLib row-vector matrices, translation at 12..14
		const float* m = viewDef.worldSpace.modelViewMatrix;
		const float* p = viewDef.unjitteredProjectionMatrix;

		float eye[4];
		for( int j = 0; j < 4; j++ )
		{
			eye[ j ] = lastAim.x * m[ j ] + lastAim.y * m[ 4 + j ] + lastAim.z * m[ 8 + j ] + m[ 12 + j ];
		}

		float clip[4];
		for( int j = 0; j < 4; j++ )
		{
			clip[ j ] = eye[ 0 ] * p[ j ] + eye[ 1 ] * p[ 4 + j ] + eye[ 2 ] * p[ 8 + j ] + eye[ 3 ] * p[ 12 + j ];
		}

		if( clip[ 3 ] > 0.0f )
		{
			const float sx = ( 0.5f + 0.5f * clip[ 0 ] / clip[ 3 ] ) * io.DisplaySize.x;
			const float sy = ( 0.5f - 0.5f * clip[ 1 ] / clip[ 3 ] ) * io.DisplaySize.y;
			drawList->AddCircle( ImVec2( sx, sy ), 8.0f, reticleColor, 0, 2.0f );
		}
	}
}


} //namespace ImGuiTools
