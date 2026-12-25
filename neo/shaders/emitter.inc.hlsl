/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

//puncho start
// Emitter lights: shaded from the lamp, not from the volume.
//
// The light's texgens are a box round the bulb for every emitter, so
//   p = ( 2 * tc3.x - 1, 2 * tc3.y - 1, 2 * tc2.x - 1 )
// is the light-local position in units of the box radius: p.x along the beam (axis[0]), p.y along
// axis[1], p.z along axis[2]. Box texgens are affine, so the interpolants are exact and both w are 1,
// which is why the position is not divided by them.
//
// interaction.ps.hlsl and interactionSM.ps.hlsl call EMEvaluate; interactionAmbient.ps.hlsl does not:
// that program is bound only for an ambient light material, and an emitter's material is always
// lights/defaultPointLight (G0 section 8).
//
// F3 (D61): EMEvaluate is the form for a pixel stage that reaches it in uniform control flow. It takes
// the screen step of the pattern's position (fwidth) and calls the core, EMEvaluateFootprint, which
// gets that footprint as an argument and takes no screen derivative itself. The forward pass's light
// loop calls the core with a footprint formed from the pixel's position derivatives
// (builtin/lighting/forward.ps.hlsl), so there the call may stand under a per-pixel test and inside
// the Z-bin loop; a froxel inject would pass the froxel's size in the pattern's units.
//
// Uniform packing (RENDERPARM_USER0/1/2), done once per view light in R_AddSingleLight
// (tr_frontend_addlights.cpp):
//   rpUser0 = ( mode, ids, cotH, cotV )
//       mode: below 8 is not an emitter; 8 + debug view (0 off, 1 t, 2 mask, 3 pattern,
//             4 unlit inside the volume), plus 16 when the early-out is allowed
//       ids:  shape + 8 * falloff + 64 * pattern
//       cotH, cotV: a spot's cotangents of the half beam angles. An omni or a sun has no beam, so
//             there they hold the box's proportions radius.y / radius.x and radius.z / radius.x
//   rpUser1 = ( k, inner, squareness, penumbra )
//   rpUser2 = ( patternStrength, patternScale, patternPhase, energyClamp )
//       patternScale: emit_pattern_scale * radius.x / 256 (radius.x is the range for a spot)
//
// Patterns are in world units round the bulb (G0 section 5, "Pattern position"): the pattern takes
// ( p.x, p.y * ry, p.z * rz ), the position in units of radius.x, so with the scale above a cell is
// the same size in the world whatever the light's range or box. emit_pattern_scale 1 is what a light
// of radius 256 showed before; banded takes the length of that vector, so its rings are spheres round
// the bulb; subsurface keeps t, a tint toward the end of the range.
//
// The falloff curves, the beam mask, the patterns and the energy clamp below are what EMEvaluate
// calls. The EMF_* and EMP_* numbers are those of emitterFalloff_t and emitterPattern_t in
// Emitter.h, which the frontend packs into rpUser0.y.

#define EMF_INVSQUARE          0
#define EMF_LINEAR             1
#define EMF_SMOOTH             2
#define EMF_EXPONENTIAL        3
#define EMF_INVSQUARE_CLAMPED  4

#define EMP_NONE        0
#define EMP_SUBSURFACE  1
#define EMP_ICE         2
#define EMP_CAUSTIC     3
#define EMP_BANDED      4
#define EMP_GRANULAR    5
#define EMP_OPTICAL     6

// Ceiling for the energy-clamp-OFF (HDR) path
// Below fp16 overflow (65504) with generous headroom for the specular term
// that multiplies this. 64 still blooms a hot core to full white; bloom can't
// tell 64 from 65504, but the buffer and the envprobe bake very much can.
#define EM_HDR_CEIL     64.0



float EMHash31(float3 p)
{
    p = frac(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return frac((p.x + p.y) * p.z);
}

float3 EMHash33(float3 p)
{
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.xxy + p.yxx) * p.zyx);
}

float EMNoise3D(float3 p)
{
    float3 i = floor(p);
    float3 f = frac(p);
    float3 u = f * f * (3.0 - 2.0 * f);

    float n000 = EMHash31(i);
    float n100 = EMHash31(i + float3(1.0, 0.0, 0.0));
    float n010 = EMHash31(i + float3(0.0, 1.0, 0.0));
    float n110 = EMHash31(i + float3(1.0, 1.0, 0.0));
    float n001 = EMHash31(i + float3(0.0, 0.0, 1.0));
    float n101 = EMHash31(i + float3(1.0, 0.0, 1.0));
    float n011 = EMHash31(i + float3(0.0, 1.0, 1.0));
    float n111 = EMHash31(i + float3(1.0, 1.0, 1.0));

    float nx00 = lerp(n000, n100, u.x);
    float nx10 = lerp(n010, n110, u.x);
    float nx01 = lerp(n001, n101, u.x);
    float nx11 = lerp(n011, n111, u.x);

    float nxy0 = lerp(nx00, nx10, u.y);
    float nxy1 = lerp(nx01, nx11, u.y);

    return lerp(nxy0, nxy1, u.z);
}

// 3 octaves, normalized to [0,1]
float EMFbm3(float3 p)
{
    float a = 0.5;
    float v = 0.0;
    for (int i = 0; i < 3; i++)
    {
        v += a * EMNoise3D(p);
        p = p * 2.17 + float3(11.5, 7.3, 5.1);
        a *= 0.5;
    }
    return v * (1.0 / 0.875);
}

// 3D Voronoi: distance to nearest (f1) and second-nearest (f2) feature point
// 27-cell search -- acceptable for hand-placed effect lights
void EMVoronoiF12(float3 p, out float f1, out float f2)
{
    float3 cell = floor(p);
    float3 fp = frac(p);

    f1 = 8.0;
    f2 = 8.0;

    for (int z = -1; z <= 1; z++)
    {
        for (int y = -1; y <= 1; y++)
        {
            for (int x = -1; x <= 1; x++)
            {
                float3 o = float3(x, y, z);
                float3 feature = o + EMHash33(cell + o) - fp;
                float d = dot(feature, feature);
                if (d < f1)
                {
                    f2 = f1;
                    f1 = d;
                }
                else if (d < f2)
                {
                    f2 = d;
                }
            }
        }
    }

    f1 = sqrt(f1);
    f2 = sqrt(f2);
}



// FALLOFF CURVES
//   t      - normalized distance, 0 at the source, 1 at the volume edge
//   kind   - one of EMF_*
//   k      - free exponent / sharpness (falloffExp)
//   inner  - soft inner edge (0..1); below this, atten is ~1
//
// Every curve returns exactly 0.0 at t = 1.0. linear / smooth /
// invsquare_clamped terminate by construction; exponential and raw
// invsquare are multiplied by the Karis window so the light can never
// pop against the engine's hard volume clip (triangle culling + scissor).
float EMFalloffCurve(float t, int kind, float k, float inner)
{
    const float denom = max( 1.0 - inner, 1e-3 );
    const float u = ( t >= 1.0 && ( 1.0 - inner ) >= 1e-3 ) ? 1.0 : saturate( ( t - inner ) / denom );

    if (kind == EMF_LINEAR)
    {
        return 1.0 - u;
    }
    else if (kind == EMF_SMOOTH)
    {
        return 1.0 - smoothstep(0.0, 1.0, u);
    }
    else if (kind == EMF_EXPONENTIAL)
    {
        float w = saturate(1.0 - u * u * u * u);
        return (w * w) * exp(-k * u);
    }
    else if (kind == EMF_INVSQUARE_CLAMPED)
    {
        // Karis-style windowed inverse square: bounded at u=0, zero at u=1.
        float w = saturate(1.0 - u * u * u * u);
        float d = u * k + 1e-3;
        return (w * w) / (d * d + 1.0);
    }
    else 
    {   // EMF_INVSQUARE
        // True inverse-square near-source behavior (blows up at u=0; only
        // safe with energyClamp -- or the EM_HDR_CEIL bound when clamp is off),
        // but windowed so it still reaches 0 at the volume edge instead of
        // popping at the clip boundary
        float w = saturate(1.0 - u * u * u * u);
        float d = u * k + 1e-3;
        return (w * w) / (d * d);
    }
}



// SPOT SHAPE (superellipse / Lame curve) -- unchanged, this was correct.
// R3a-10: a penumbra of 0 or less ( or one that cancels against 1.0 ) leaves smoothstep's edges unordered,
// which is undefined in SPIR-V, so the hard edge is taken as a select and the smooth edge keeps its lower
// bound at 1e-4 below 1.0
float EMSpotMask(float2 uv, float k, float penumbra)
{
    float r = pow(pow(abs(uv.x), k) + pow(abs(uv.y), k), 1.0 / k);
    return ( penumbra <= 0.0 ) ? ( ( r < 1.0 ) ? 1.0 : 0.0 ) : ( 1.0 - smoothstep( 1.0 - max( penumbra, 1e-4 ), 1.0, r ) );
}


// PATTERN MODULATORS
//==================================================================================
//   p        - 3D light-local domain: (uv.x, uv.y, axial), each in [-1,1].
//              Varies in all three directions, so patterns no longer extrude
//              as streaks down surfaces parallel to the projection axis
//----------------------------------------------------------------------------------
//   t        - normalized distance from the source (radial for point lights)
//----------------------------------------------------------------------------------
//   footprint - the sampling step of p in domain units, per axis: what fwidth(p)
//              gives a pixel stage. An argument, so that a caller which may take
//              no screen derivative where it stands can form it (D61)
//==================================================================================
float3 EMPattern(float3 p, float3 footprint, float t, int kind, float strength, float scale, float phase)
{
    if (kind == EMP_NONE || strength <= 0.0)
    {
        return float3(1.0, 1.0, 1.0);
    }

    if (kind == EMP_SUBSURFACE)
    {
        // low frequency -- no anti-alias fade needed
        float edge = smoothstep(0.5, 1.0, t);
        float3 warm = float3(1.0, 0.62, 0.45);
        return lerp(float3(1.0, 1.0, 1.0), warm, edge * strength);
    }

    // frequency fade: as pattern features shrink toward the pixel footprint,
    // blend back to flat 1.0 instead of letting the pattern alias and shimmer.
    // length(footprint) is the sampling step in domain units (a pixel stage's fwidth(p))
    float fade = saturate(1.0 - length(footprint) * scale * 12.0);
    if (fade <= 0.0)
    {
        return float3(1.0, 1.0, 1.0);
    }

    float3 result = float3(1.0, 1.0, 1.0);

    if (kind == EMP_ICE)
    {
        float n = EMFbm3(p * scale * 8.0 + phase);
        float mod = lerp(1.0, 0.55 + 0.9 * n, strength);
        result = float3(mod, mod * 1.02, mod * 1.08);
    }
    else if (kind == EMP_CAUSTIC)
    {
        // bright filament web on Voronoi cell borders (f2 - f1 -> 0 at borders),
        // broken up by a layer of fine value noise
        float f1, f2;
        EMVoronoiF12(p * scale * 6.0 + phase, f1, f2);

        float web = pow(saturate(1.0 - (f2 - f1) * 2.5), 6.0);
        float n = EMNoise3D(p * scale * 17.0 + phase * 1.3);
        float c = saturate(web * (0.7 + 0.6 * n));

        float mod = 1.0 + (c - 0.25) * 1.6 * strength;
        result = float3(mod, mod, mod);
    }
    else if (kind == EMP_BANDED)
    {
        float ring = sin(t * scale * 20.0 + phase);
        float mod = 1.0 + ring * strength * 0.4;
        result = float3(mod, mod, mod);
    }
    else if (kind == EMP_GRANULAR)
    {
        float n = EMHash31(floor(p * scale * 32.0) + phase);
        float mod = lerp(1.0, n * 1.4 + 0.3, strength);
        result = float3(mod, mod, mod);
    }

    return lerp(float3(1.0, 1.0, 1.0), result, fade);
}

// Beam-space optical lens / reflector pattern for spots (and fallback 2D plane for omni/sun).
// Output is kept in [0, 1] so energyClamp never clips hotspot or diffraction rings near walls.
float3 EMOpticalPattern( float2 uv, float uvStep, float strength, float scale, float phase )
{
	float r = length( uv );
	float ang = ( r > 1e-4 ) ? atan2( uv.y, ( r > 1e-4 ) ? uv.x : 1.0 ) : 0.0;
	float s = max( scale, 0.01 );
	float st = saturate( strength );

	// Low-frequency reflector double-lobe (always active, no distance pop)
	float hotspot = exp( -r * r * 7.5 );
	float ringDist = ( r - 0.42 ) / 0.09;
	float darkRing = exp( -( ringDist * ringDist ) );
	float spill = 0.68 + 0.32 * hotspot - 0.14 * darkRing;

	// Anti-aliased concentric Fresnel/diffraction rings + subtle angular lens warp
	float ringFade = saturate( 1.0 - uvStep * s * 16.0 );
	float ringEnv = smoothstep( 0.06, 0.24, r ) * ( 1.0 - smoothstep( 0.78, 0.99, r ) );
	float rings = ( 0.65 * cos( r * 22.0 * s + phase ) + 0.35 * cos( r * 44.0 * s - phase * 1.37 ) ) * ringEnv * ringFade;
	float imperfEnv = smoothstep( 0.08, 0.35, r ) * ( 1.0 - smoothstep( 0.82, 1.0, r ) );
	float imperf = ( 0.55 * cos( 2.0 * ang + 0.7 + r * 5.0 * s )
				   + 0.30 * sin( 3.0 * ang - 1.1 - r * 7.5 * s )
				   + 0.15 * cos( 5.0 * ang + r * 11.0 * s + phase ) ) * imperfEnv * ringFade;
	float luma = saturate( spill + rings * 0.16 + imperf * 0.10 );

	// Subtle chromatic dispersion near outer lens rim
	float rimBand = smoothstep( 0.58, 0.88, r ) * ( 1.0 - smoothstep( 0.92, 1.0, r ) );
	float edgeShift = smoothstep( 0.74, 0.96, r ) * 2.0 - 1.0;
	float3 chroma = float3( 1.0 + 0.06 * ( 1.0 - r ) - 0.14 * edgeShift * rimBand, 1.0, 1.0 - 0.04 * ( 1.0 - r ) + 0.16 * edgeShift * rimBand );
	float3 opticalRGB = saturate( luma * chroma );

	return lerp( float3( 1.0, 1.0, 1.0 ), opticalRGB, st );
}



// ENERGY CLAMP for PBR compatibility.
float3 EMEnergyClamp(float3 rgb, bool clampOn)
{
    if (!clampOn)
    {
        return min(rgb, _float3(EM_HDR_CEIL));
    }
    // Per-channel clamp to [0, 1] matches the legacy texture-sampled range
    // exactly, so a clamped emitter stays in a light texture's range
    return saturate(rgb);
}

#define EM_OMNI			0
#define EM_SPOT			1
#define EM_SUN			2
#define EM_SPOT_PANEL	3

// Whether the light has a pattern to evaluate: its kind and its strength, in the lanes of rpUser0 and rpUser2.
// One test for the core, for EMEvaluate's derivative and for a caller that forms the footprint itself
bool EMHasPattern( float4 flags, float4 pattern )
{
	return ( int( flags.y + 0.5 ) >> 6 ) != EMP_NONE && pattern.x > 0.0;
}

// The pattern's position is the light-local position p ( each axis in [-1, 1] ) in units of radius.x on all
// three axes; a spot's radii are equal. This is the scale that takes p there, per axis
float3 EMPatternAxisScale( float4 flags )
{
	int emShape = int( flags.y + 0.5 ) & 7;
	return ( emShape == EM_SPOT || emShape == EM_SPOT_PANEL ) ? float3( 1.0, 1.0, 1.0 ) : float3( 1.0, flags.z, flags.w );
}

// The lamp's falloff curve and beam mask alone: no pattern, no energy clamp, no debug view. EMEvaluateFootprint
// combines these with the pattern below, and EMShouldEarlyOut tests their product ahead of a caller's shadows
// and pattern noise. The same math as the core had, in one place so the two cannot drift
void EMEvaluateFalloffMask(
	float4 tc2, float4 tc3,
	int emShape, int falloffId,
	float cotH, float cotV,
	float k, float inner, float squareness, float penumbra,
	out float3 p, out float t, out float falloff, out float mask )
{
	// POSITION. An emitter's texgens are a box, which is affine, so tc3.w and tc2.w are exactly 1 and
	// the position needs no divide (G0 section 5). EMEvaluate ( below ) and the footprint that
	// LL_EvaluateRecord forms ( lightrecord.inc.hlsl ) repeat this mapping, 2 * texgen - 1 and then the
	// pattern's axis scale: change all three together
	p = float3( 2.0 * tc3.x - 1.0, 2.0 * tc3.y - 1.0, 2.0 * tc2.x - 1.0 );

	t = saturate( length( p ) );

	falloff = ( emShape != EM_SUN ) ? EMFalloffCurve( t, falloffId, k, inner ) : 1.0;

	mask = 1.0;
	if( emShape == EM_SPOT || emShape == EM_SPOT_PANEL )
	{
		// the divide is guarded and the zero behind the bulb is a select, not a branch
		float a = p.x;
		float safeA = max( a, 1e-4 );
		float2 uv = float2( p.y * cotH / safeA, p.z * cotV / safeA );

		float beam;
		if( abs( squareness - 2.0 ) < 1e-3 )
		{
			// a round beam needs no pow(). R3a-10: the same penumbra guard as EMSpotMask
			const float rr = length( uv );
			beam = ( penumbra <= 0.0 ) ? ( ( rr < 1.0 ) ? 1.0 : 0.0 ) : ( 1.0 - smoothstep( 1.0 - max( penumbra, 1e-4 ), 1.0, rr ) );
		}
		else
		{
			beam = EMSpotMask( uv, squareness, penumbra );
		}

		if( emShape == EM_SPOT_PANEL )
		{
			beam *= a / max( length( p ), 1e-4 ); // cos(theta) Lambertian area-panel emission
		}

		mask = ( a > 0.0 ) ? beam : 0.0;
	}
}

// Fast pre-shadow outside-emitter test for Forward+ and froxels: evaluates only falloff and
// beam mask without pattern noise/Voronoi. mode 24 = 8 (emitter) + 16 (earlyOutAllowed) + 0 (debug off).
bool EMShouldEarlyOut( float4 tc2, float4 tc3, float4 flags, float4 shape )
{
	if( int( flags.x + 0.5 ) != 24 )
	{
		return false;
	}
	int ids = int( flags.y + 0.5 );
	int emShape = ids & 7;
	if( emShape == EM_SUN )
	{
		return false;
	}
	int falloffId = ( ids >> 3 ) & 7;
	float3 p;
	float t, falloff, mask;
	EMEvaluateFalloffMask( tc2, tc3, emShape, falloffId, flags.z, flags.w, shape.x, shape.y, shape.z, shape.w, p, t, falloff, mask );
	return ( falloff * mask <= 0.0 );
}

// The core ( F3, D61 ). True when the emitter path ran. Outputs are linear.
// earlyOut is true when the caller may return black before the shadow taps.
// patternFootprint is the sampling step of the pattern's position, per axis ( EMPattern's footprint ). The
// function takes no screen derivative, so it may be called under a per-pixel test and in a loop whose trip
// count differs between the pixels of a quad
bool EMEvaluateFootprint(
	float4 tc2, float4 tc3, float3 patternFootprint,
	float4 flags, float4 shape, float4 pattern,
	out float3 lightFalloffRGB,
	out float3 lightProjRGB,
	out bool earlyOut )
{
	int mode = int( flags.x + 0.5 );
	if( mode < 8 )
	{
		lightFalloffRGB = float3( 1.0, 1.0, 1.0 );
		lightProjRGB = float3( 1.0, 1.0, 1.0 );
		earlyOut = false;
		return false;
	}

	mode -= 8;
	bool earlyOutAllowed = false;
	if( mode >= 16 )
	{
		earlyOutAllowed = true;
		mode -= 16;
	}
	int debugMode = mode; // 0 off, 1 t, 2 mask, 3 pattern, 4 unlit inside the volume

	int ids = int( flags.y + 0.5 );
	int emShape = ids & 7;
	int falloffId = ( ids >> 3 ) & 7;
	int patternId = ids >> 6;

	float cotH = flags.z;
	float cotV = flags.w;

	float k = shape.x;
	float inner = shape.y;
	float squareness = shape.z;
	float penumbra = shape.w;

	float pStrength = pattern.x;
	float pScale = pattern.y;
	float pPhase = pattern.z;
	bool energyClamp = pattern.w > 0.5;

	// POSITION, FALLOFF AND MASK first: their product is what the early-out below tests, so a pixel outside
	// the beam or past the end of the curve pays nothing for the pattern noise that follows. The mapping is
	// EMEvaluateFalloffMask's now, which EMShouldEarlyOut ( above ) runs the same way ( the comment stands there )
	float3 p;
	float t;
	float falloff;
	float mask;
	EMEvaluateFalloffMask( tc2, tc3, emShape, falloffId, cotH, cotV, k, inner, squareness, penumbra, p, t, falloff, mask );

	// r_emitterEarlyOut is on by default (only debug views suppress it): skip pattern evaluation when falloff * mask is zero
	// (mode gate is uniform; falloff * mask <= 0.0 is per-pixel)
	earlyOut = false;
	[branch]
	if( earlyOutAllowed && debugMode == 0 && ( falloff * mask <= 0.0 ) )
	{
		lightFalloffRGB = float3( 0.0, 0.0, 0.0 );
		lightProjRGB = float3( 0.0, 0.0, 0.0 );
		earlyOut = true;
		return true;
	}

	// PATTERN. patternId and pStrength belong to the light, so a light without a pattern pays for none of
	// this and only banded pays for the length (DP-E4-03). The pattern's footprint is the caller's
	// ( patternFootprint ): nothing below takes a screen derivative, so the block need not stand before
	// the per-pixel selects and returns that follow it
	float3 patternRGB = float3( 1.0, 1.0, 1.0 );
	[branch]
	if( EMHasPattern( flags, pattern ) )
	{
		if( patternId == EMP_OPTICAL )
		{
			if( emShape == EM_SPOT || emShape == EM_SPOT_PANEL )
			{
				float safeA = max( p.x, 1e-4 );
				float2 optUV = float2( p.y * cotH / safeA, p.z * cotV / safeA );
				float optStep = length( float2( patternFootprint.y * cotH + abs( optUV.x ) * patternFootprint.x,
												patternFootprint.z * cotV + abs( optUV.y ) * patternFootprint.x ) / safeA );
				patternRGB = EMOpticalPattern( optUV, optStep, pStrength, pScale, pPhase );
			}
			else
			{
				patternRGB = EMOpticalPattern( p.yz, length( patternFootprint ), pStrength, pScale, pPhase );
			}
		}
		else
		{
			// the position scaled to radius.x units on all three axes; a spot's radii are equal
			float3 patternPos = p * EMPatternAxisScale( flags );
			float patternT = t;
			[branch]
			if( patternId == EMP_BANDED )
			{
				patternT = length( patternPos );
			}
			patternRGB = EMPattern( patternPos, patternFootprint, patternT, patternId, pStrength, pScale, pPhase );
		}
	}

	// COMBINE: clamp the curve, then the patterned curve
	float3 falloffRGB = EMEnergyClamp( float3( falloff, falloff, falloff ), energyClamp );

	lightFalloffRGB = EMEnergyClamp( falloffRGB * patternRGB, energyClamp );
	lightProjRGB = float3( mask, mask, mask );

	// DEBUG (r_showEmitters). Output still passes through the BRDF, shadow and colour, so this is a
	// field over lit surfaces, not a flat overlay
	if( debugMode == 1 )
	{
		lightFalloffRGB = float3( t, t, t );
		lightProjRGB = float3( 1.0, 1.0, 1.0 );
	}
	else if( debugMode == 2 )
	{
		lightFalloffRGB = float3( mask, mask, mask );
		lightProjRGB = float3( 1.0, 1.0, 1.0 );
	}
	else if( debugMode == 3 )
	{
		lightFalloffRGB = patternRGB;
		lightProjRGB = float3( 1.0, 1.0, 1.0 );
	}
	else if( debugMode == 4 )
	{
		// red where the volume was drawn but the lamp gives nothing: the price of the square
		// culling volume round a round beam
		if( falloff * mask <= 0.0 )
		{
			lightFalloffRGB = float3( 1.0, 0.0, 0.0 );
			lightProjRGB = float3( 1.0, 1.0, 1.0 );
		}
	}

	return true;
}

// The pixel-stage form, as the two interaction shaders call it: the pattern's footprint is the screen step of
// its position, taken HERE. So the call has to stand where every pixel of the quad is still running: before
// any per-pixel select or return, and in no loop whose trip count differs between pixels. flags and pattern
// are the same for every pixel of such a draw, so only an emitter with a pattern pays for the derivative
bool EMEvaluate(
	float4 tc2, float4 tc3,
	float4 flags, float4 shape, float4 pattern,
	out float3 lightFalloffRGB,
	out float3 lightProjRGB,
	out bool earlyOut )
{
	float3 patternFootprint = float3( 0.0, 0.0, 0.0 );
	[branch]
	if( int( flags.x + 0.5 ) >= 8 && EMHasPattern( flags, pattern ) )
	{
		// the position as the core forms it
		const float3 p = float3( 2.0 * tc3.x - 1.0, 2.0 * tc3.y - 1.0, 2.0 * tc2.x - 1.0 );
		patternFootprint = fwidth( p * EMPatternAxisScale( flags ) );
	}
	return EMEvaluateFootprint( tc2, tc3, patternFootprint, flags, shape, pattern, lightFalloffRGB, lightProjRGB, earlyOut );
}
//puncho end
