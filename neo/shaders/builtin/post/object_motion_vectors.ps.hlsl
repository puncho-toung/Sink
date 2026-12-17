/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 RBDOOM-3-BFG contributors

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

===========================================================================
*/

#include "vulkan.hlsli"

// *INDENT-OFF*
struct ObjectMotionVectorsConstants
{
	float4 currMVP[4];
	float4 currUnjitteredMVP[4];
	float4 prevUnjitteredMVP[4];
	float4 viewportSize;		// xy = (w, h), zw = (1/w, 1/h)
	float4 pad[3];
};

cbuffer c_ObjectMotionVectors : register( b0 )
{
	ObjectMotionVectorsConstants g_ObjMV;
};

struct PS_IN
{
	float4 position : SV_Position;
	float4 currClip : TEXCOORD0;
	float4 prevClip : TEXCOORD1;
};

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

void main( PS_IN fragment, out PS_OUT result )
{
	if( fragment.currClip.w <= 0.0 || fragment.prevClip.w <= 0.0 )
	{
		discard;
		return;
	}

	float2 currUV;
	currUV.x = 0.5 + ( fragment.currClip.x / fragment.currClip.w ) * 0.5;
	currUV.y = 0.5 - ( fragment.currClip.y / fragment.currClip.w ) * 0.5;

	float2 prevUV;
	prevUV.x = 0.5 + ( fragment.prevClip.x / fragment.prevClip.w ) * 0.5;
	prevUV.y = 0.5 - ( fragment.prevClip.y / fragment.prevClip.w ) * 0.5;

	// Same convention as motionBlur.ps.hlsl: prevWindowPos - currWindowPos (pixels)
	float2 deltaPos = ( prevUV - currUV ) * g_ObjMV.viewportSize.xy;
	result.color = float4( deltaPos, 0.0, 1.0 );
}
