/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

WP-RR9: GPU Procedural Wind Sway (Mode 1: L4D2 3-tier tree/foliage sway; Mode 2: corner-pinned tarp billowing).
Shared across depth, shadow, G-buffer, Forward+, IBL, Interaction, Dual-Layer, SSR, and Object Motion Vector VS.

===========================================================================
*/

#ifndef WIND_SWAY_INC_HLSL
#define WIND_SWAY_INC_HLSL

float3 ApplyWindSwayOS( float3 posOS, float3 normalOS, float4 vertexColor, float4 windDirPhaseOS, float4 windAmpsAndTime )
{
	if( windAmpsAndTime.w == 0.0 )
	{
		return posOS;
	}

	const float t = windAmpsAndTime.w;
	const float phase = windDirPhaseOS.w;
	const float3 windVec = windDirPhaseOS.xyz;
	const float windSpeed = length( windVec );
	if( windSpeed <= 1e-5 )
	{
		return posOS;
	}
	const float3 windDir = windVec / windSpeed;
	const uint packedZ = asuint( windAmpsAndTime.z );

	if( ( packedZ & 0x80000000u ) != 0u )
	{
		// Mode 2: Corner-pinned tarp / hanging banner billowing (vertexColor.r: 0 = pinned, 1 = free)
		const float pinWeight = saturate( vertexColor.r );
		if( pinWeight <= 0.0 )
		{
			return posOS;
		}
		const float amp = windAmpsAndTime.x * windSpeed;
		const float freq = windAmpsAndTime.y;
		const float spatial = dot( posOS, windDir ) * 0.045 + dot( posOS, float3( 0.023, 0.031, 0.019 ) );
		const float wave1 = sin( t * freq + phase + spatial );
		const float wave2 = sin( t * ( freq * 1.73 ) + phase * 1.37 + spatial * 2.1 ) * 0.35;
		const float gust = 0.75 + 0.25 * sin( t * ( freq * 0.37 ) + phase * 0.7 );
		const float disp = ( wave1 + wave2 ) * gust * amp * pinWeight;
		const float nLen = length( normalOS );
		const float3 billowAxis = ( nLen > 1e-4 ) ? ( normalOS / nLen ) : windDir;
		return posOS + ( billowAxis * 0.75 + windDir * 0.25 ) * disp;
	}
	else
	{
		// Mode 1: L4D2 3-tier botanical wind sway (trunk bend + orthogonal branch sway + leaf flutter)
		// Bit 15 of packedZ (unused sign bit of non-negative f16 flutterAmp) signals a static world-space
		// .proc brush where posOS is in world coordinates rather than root-anchored local coordinates.
		// Note: phase arrives continuously unwrapped (no fmodf(2*PI) snap on non-integer harmonics).
		const bool isWorldBrush = ( ( packedZ & 0x00008000u ) != 0u );
		const float trunkAmp = windAmpsAndTime.x * windSpeed;
		const float branchAmp = windAmpsAndTime.y * windSpeed;
		const float flutterAmp = f16tof32( packedZ & 0x7FFFu ) * windSpeed;
		const float invHeightScale = f16tof32( ( packedZ >> 16 ) & 0x7FFFu );

		// For static .proc world brushes (A-P2-18), CPU passes per-surface world baseZ in phase (dirPhase.w).
		// Anchor height above baseZ and modulate by vertex color weight so uncolored brushes (opaqueWhite)
		// anchor cleanly at baseZ while vertex-painted roots still attenuate to 0.
		const float h = isWorldBrush
			? ( saturate( ( posOS.z - phase ) * invHeightScale ) * saturate( max( vertexColor.b, max( vertexColor.r, vertexColor.g ) ) ) )
			: saturate( max( posOS.z, 0.0 ) * invHeightScale );
		const float hBend = h * h;
		const float entityPhase = isWorldBrush ? 0.0 : phase;
		const float trunkPhase = isWorldBrush ? dot( posOS.xy, float2( 0.008, 0.006 ) ) : phase;

		// Tier 1: primary trunk bend along wind direction + low-frequency gust modulation
		const float trunkWave = sin( t * 1.35 + trunkPhase ) + 0.45 * sin( t * 0.61 + trunkPhase * 1.7 );
		float3 delta = windDir * ( trunkAmp * hBend * trunkWave );

		// Orthogonal horizontal axis for secondary branch sway
		float3 ortho = cross( float3( 0.0, 0.0, 1.0 ), windDir );
		const float orthoLen = length( ortho );
		ortho = ( orthoLen > 1e-4 ) ? ( ortho / orthoLen ) : float3( 0.0, 1.0, 0.0 );

		// Tier 2: secondary branch sway
		const float branchWeight = h * saturate( vertexColor.r );
		const float branchPhase = entityPhase * 1.31 + dot( posOS.xy, float2( 0.031, 0.027 ) );
		const float branchWave = sin( t * 2.45 + branchPhase ) + 0.35 * cos( t * 3.87 + branchPhase * 1.4 );
		delta += ( ortho * 0.75 + float3( 0.0, 0.0, 0.25 ) ) * ( branchAmp * branchWeight * branchWave );

		// Tier 3: high-frequency leaf edge flutter / scrumble
		const float flutterWeight = h * saturate( vertexColor.g );
		const float flutterPhase = entityPhase * 2.13 + dot( posOS, float3( 0.11, 0.13, 0.09 ) );
		const float flutterWave = sin( t * 6.8 + flutterPhase ) * cos( t * 4.3 + flutterPhase * 0.7 );
		const float nLen = length( normalOS );
		const float3 flutterAxis = ( nLen > 1e-4 ) ? ( normalOS / nLen ) : ortho;
		delta += flutterAxis * ( flutterAmp * flutterWeight * flutterWave );

		return posOS + delta;
	}
}

#endif // WIND_SWAY_INC_HLSL
