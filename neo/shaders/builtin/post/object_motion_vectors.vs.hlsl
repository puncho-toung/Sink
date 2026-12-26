/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 RBDOOM-3-BFG contributors

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

===========================================================================
*/

#include "vulkan.hlsli"

#ifndef MV_MODE
#define MV_MODE 0
#endif

#if MV_MODE == 0
#include "wind_sway.inc.hlsl"
#endif

// *INDENT-OFF*
struct ObjectMotionVectorsConstants
{
	float4 currMVP[4];
	float4 currUnjitteredMVP[4];
	float4 prevUnjitteredMVP[4];
	float4 viewportSize;		// xy = (w, h), z = prevWindPhase (MV_MODE==0) or 1/w, w = 1/h
	float4 pad[3];				// MV_MODE==0: pad[0]=windDirPhaseOS, pad[1]=windAmpsAndTime, pad[2]=(prevWindDirOS, prevWindTime); MV_MODE==1/3: pad[0].xy = asuint(currJointVecOffset, prevJointVecOffset) (.y only for MV_MODE==3)
};

cbuffer c_ObjectMotionVectors : register( b0 )
{
	ObjectMotionVectorsConstants g_ObjMV;
};

#if MV_MODE == 1 || MV_MODE == 3
StructuredBuffer<float4> currMatrices : register( t0 );
StructuredBuffer<float4> prevMatrices : register( t1 );
#endif

struct VS_IN
{
#if MV_MODE == 2
	float3 position     : POSITION;
	float3 prevPosition : TEXCOORD0;
#elif MV_MODE == 3
	float3 position     : POSITION;
	float3 prevPosition : TEXCOORD0;
#if defined( USE_SKIN_VS_OPT ) && USE_SKIN_VS_OPT
	uint4 color         : BLENDINDICES0;
	float4 color2       : BLENDWEIGHT0;
#else
	float4 color        : COLOR0;
	float4 color2       : COLOR1;
#endif
#elif MV_MODE == 1
	float3 position     : POSITION;
#if defined( USE_SKIN_VS_OPT ) && USE_SKIN_VS_OPT
	uint4 color         : BLENDINDICES0;
	float4 color2       : BLENDWEIGHT0;
#else
	float4 color        : COLOR0;
	float4 color2       : COLOR1;
#endif
#else
	float3 position     : POSITION;
	float4 normal       : NORMAL;
	float4 color        : COLOR0;
#endif
};

struct VS_OUT
{
	precise float4 position : SV_Position;
	float4 currClip : TEXCOORD0;
	float4 prevClip : TEXCOORD1;
};
// *INDENT-ON*

void main( VS_IN vertex, out VS_OUT result )
{
#if MV_MODE == 2
	const float4 currLocalPos = float4( vertex.position, 1.0 );
	const float4 prevLocalPos = float4( vertex.prevPosition, 1.0 );
#elif MV_MODE == 3
	const uint prevBase = asuint( g_ObjMV.pad[0].y );
	const float4 currLocalPos = float4( vertex.position, 1.0 );
	const float4 restPos = float4( vertex.prevPosition, 1.0 );

#if defined( USE_SKIN_VS_OPT ) && USE_SKIN_VS_OPT
	const uint j0 = vertex.color.x * 3u;
	const float4 j0PrevMatX = prevMatrices[prevBase + j0 + 0u];
	const float4 j0PrevMatY = prevMatrices[prevBase + j0 + 1u];
	const float4 j0PrevMatZ = prevMatrices[prevBase + j0 + 2u];
	const float w1 = vertex.color2.y;
	float4 prevMatX, prevMatY, prevMatZ;
	if( w1 == 0.0 )
	{
		prevMatX = j0PrevMatX;
		prevMatY = j0PrevMatY;
		prevMatZ = j0PrevMatZ;
	}
	else
	{
		const float w0 = vertex.color2.x;
		const uint j1 = vertex.color.y * 3u;
		prevMatX = j0PrevMatX * w0 + prevMatrices[prevBase + j1 + 0u] * w1;
		prevMatY = j0PrevMatY * w0 + prevMatrices[prevBase + j1 + 1u] * w1;
		prevMatZ = j0PrevMatZ * w0 + prevMatrices[prevBase + j1 + 2u] * w1;
		const float w2 = vertex.color2.z;
		if( w2 > 0.0 )
		{
			const uint j2 = vertex.color.z * 3u;
			prevMatX += prevMatrices[prevBase + j2 + 0u] * w2;
			prevMatY += prevMatrices[prevBase + j2 + 1u] * w2;
			prevMatZ += prevMatrices[prevBase + j2 + 2u] * w2;
			const float w3 = vertex.color2.w;
			if( w3 > 0.0 )
			{
				const uint j3 = vertex.color.w * 3u;
				prevMatX += prevMatrices[prevBase + j3 + 0u] * w3;
				prevMatY += prevMatrices[prevBase + j3 + 1u] * w3;
				prevMatZ += prevMatrices[prevBase + j3 + 2u] * w3;
			}
		}
	}

	float4 prevLocalPos;
	prevLocalPos.x = dot( prevMatX, restPos );
	prevLocalPos.y = dot( prevMatY, restPos );
	prevLocalPos.z = dot( prevMatZ, restPos );
	prevLocalPos.w = 1.0;
#else
	const float w0 = vertex.color2.x;
	const float w1 = vertex.color2.y;
	const float w2 = vertex.color2.z;
	const float w3 = vertex.color2.w;

	const uint j0 = uint( int( vertex.color.x * 255.1 * 3.0 ) );
	const uint j1 = uint( int( vertex.color.y * 255.1 * 3.0 ) );
	const uint j2 = uint( int( vertex.color.z * 255.1 * 3.0 ) );
	const uint j3 = uint( int( vertex.color.w * 255.1 * 3.0 ) );

	float4 prevMatX = prevMatrices[prevBase + j0 + 0u] * w0
					+ prevMatrices[prevBase + j1 + 0u] * w1
					+ prevMatrices[prevBase + j2 + 0u] * w2
					+ prevMatrices[prevBase + j3 + 0u] * w3;
	float4 prevMatY = prevMatrices[prevBase + j0 + 1u] * w0
					+ prevMatrices[prevBase + j1 + 1u] * w1
					+ prevMatrices[prevBase + j2 + 1u] * w2
					+ prevMatrices[prevBase + j3 + 1u] * w3;
	float4 prevMatZ = prevMatrices[prevBase + j0 + 2u] * w0
					+ prevMatrices[prevBase + j1 + 2u] * w1
					+ prevMatrices[prevBase + j2 + 2u] * w2
					+ prevMatrices[prevBase + j3 + 2u] * w3;

	float4 prevLocalPos;
	prevLocalPos.x = dot( prevMatX, restPos );
	prevLocalPos.y = dot( prevMatY, restPos );
	prevLocalPos.z = dot( prevMatZ, restPos );
	prevLocalPos.w = 1.0;
#endif
#elif MV_MODE == 1
	const uint currBase = asuint( g_ObjMV.pad[0].x );
	const uint prevBase = asuint( g_ObjMV.pad[0].y );
	const float4 restPos = float4( vertex.position, 1.0 );

#if defined( USE_SKIN_VS_OPT ) && USE_SKIN_VS_OPT
	const uint j0 = vertex.color.x * 3u;
	const float4 j0CurrMatX = currMatrices[currBase + j0 + 0u];
	const float4 j0CurrMatY = currMatrices[currBase + j0 + 1u];
	const float4 j0CurrMatZ = currMatrices[currBase + j0 + 2u];
	const float4 j0PrevMatX = prevMatrices[prevBase + j0 + 0u];
	const float4 j0PrevMatY = prevMatrices[prevBase + j0 + 1u];
	const float4 j0PrevMatZ = prevMatrices[prevBase + j0 + 2u];
	const float w1 = vertex.color2.y;
	float4 currMatX, currMatY, currMatZ;
	float4 prevMatX, prevMatY, prevMatZ;
	if( w1 == 0.0 )
	{
		currMatX = j0CurrMatX;
		currMatY = j0CurrMatY;
		currMatZ = j0CurrMatZ;
		prevMatX = j0PrevMatX;
		prevMatY = j0PrevMatY;
		prevMatZ = j0PrevMatZ;
	}
	else
	{
		const float w0 = vertex.color2.x;
		const uint j1 = vertex.color.y * 3u;
		currMatX = j0CurrMatX * w0 + currMatrices[currBase + j1 + 0u] * w1;
		currMatY = j0CurrMatY * w0 + currMatrices[currBase + j1 + 1u] * w1;
		currMatZ = j0CurrMatZ * w0 + currMatrices[currBase + j1 + 2u] * w1;
		prevMatX = j0PrevMatX * w0 + prevMatrices[prevBase + j1 + 0u] * w1;
		prevMatY = j0PrevMatY * w0 + prevMatrices[prevBase + j1 + 1u] * w1;
		prevMatZ = j0PrevMatZ * w0 + prevMatrices[prevBase + j1 + 2u] * w1;
		const float w2 = vertex.color2.z;
		if( w2 > 0.0 )
		{
			const uint j2 = vertex.color.z * 3u;
			currMatX += currMatrices[currBase + j2 + 0u] * w2;
			currMatY += currMatrices[currBase + j2 + 1u] * w2;
			currMatZ += currMatrices[currBase + j2 + 2u] * w2;
			prevMatX += prevMatrices[prevBase + j2 + 0u] * w2;
			prevMatY += prevMatrices[prevBase + j2 + 1u] * w2;
			prevMatZ += prevMatrices[prevBase + j2 + 2u] * w2;
			const float w3 = vertex.color2.w;
			if( w3 > 0.0 )
			{
				const uint j3 = vertex.color.w * 3u;
				currMatX += currMatrices[currBase + j3 + 0u] * w3;
				currMatY += currMatrices[currBase + j3 + 1u] * w3;
				currMatZ += currMatrices[currBase + j3 + 2u] * w3;
				prevMatX += prevMatrices[prevBase + j3 + 0u] * w3;
				prevMatY += prevMatrices[prevBase + j3 + 1u] * w3;
				prevMatZ += prevMatrices[prevBase + j3 + 2u] * w3;
			}
		}
	}

	float4 currLocalPos;
	currLocalPos.x = dot( currMatX, restPos );
	currLocalPos.y = dot( currMatY, restPos );
	currLocalPos.z = dot( currMatZ, restPos );
	currLocalPos.w = 1.0;

	float4 prevLocalPos;
	prevLocalPos.x = dot( prevMatX, restPos );
	prevLocalPos.y = dot( prevMatY, restPos );
	prevLocalPos.z = dot( prevMatZ, restPos );
	prevLocalPos.w = 1.0;
#else
	const float w0 = vertex.color2.x;
	const float w1 = vertex.color2.y;
	const float w2 = vertex.color2.z;
	const float w3 = vertex.color2.w;

	const uint j0 = uint( int( vertex.color.x * 255.1 * 3.0 ) );
	const uint j1 = uint( int( vertex.color.y * 255.1 * 3.0 ) );
	const uint j2 = uint( int( vertex.color.z * 255.1 * 3.0 ) );
	const uint j3 = uint( int( vertex.color.w * 255.1 * 3.0 ) );

	float4 currMatX = currMatrices[currBase + j0 + 0u] * w0
					+ currMatrices[currBase + j1 + 0u] * w1
					+ currMatrices[currBase + j2 + 0u] * w2
					+ currMatrices[currBase + j3 + 0u] * w3;
	float4 currMatY = currMatrices[currBase + j0 + 1u] * w0
					+ currMatrices[currBase + j1 + 1u] * w1
					+ currMatrices[currBase + j2 + 1u] * w2
					+ currMatrices[currBase + j3 + 1u] * w3;
	float4 currMatZ = currMatrices[currBase + j0 + 2u] * w0
					+ currMatrices[currBase + j1 + 2u] * w1
					+ currMatrices[currBase + j2 + 2u] * w2
					+ currMatrices[currBase + j3 + 2u] * w3;

	float4 currLocalPos;
	currLocalPos.x = dot( currMatX, restPos );
	currLocalPos.y = dot( currMatY, restPos );
	currLocalPos.z = dot( currMatZ, restPos );
	currLocalPos.w = 1.0;

	float4 prevMatX = prevMatrices[prevBase + j0 + 0u] * w0
					+ prevMatrices[prevBase + j1 + 0u] * w1
					+ prevMatrices[prevBase + j2 + 0u] * w2
					+ prevMatrices[prevBase + j3 + 0u] * w3;
	float4 prevMatY = prevMatrices[prevBase + j0 + 1u] * w0
					+ prevMatrices[prevBase + j1 + 1u] * w1
					+ prevMatrices[prevBase + j2 + 1u] * w2
					+ prevMatrices[prevBase + j3 + 1u] * w3;
	float4 prevMatZ = prevMatrices[prevBase + j0 + 2u] * w0
					+ prevMatrices[prevBase + j1 + 2u] * w1
					+ prevMatrices[prevBase + j2 + 2u] * w2
					+ prevMatrices[prevBase + j3 + 2u] * w3;

	float4 prevLocalPos;
	prevLocalPos.x = dot( prevMatX, restPos );
	prevLocalPos.y = dot( prevMatY, restPos );
	prevLocalPos.z = dot( prevMatZ, restPos );
	prevLocalPos.w = 1.0;
#endif
#else
	float3 currPosOS = vertex.position;
	float3 prevPosOS = vertex.position;
	const bool currWindActive = ( g_ObjMV.pad[1].w != 0.0 );
	const bool prevWindActive = ( g_ObjMV.pad[2].w != 0.0 );
	if( currWindActive || prevWindActive )
	{
		const float3 normalOS = vertex.normal.xyz * 2.0 - 1.0;
		if( currWindActive )
		{
			currPosOS = ApplyWindSwayOS( vertex.position, normalOS, vertex.color, g_ObjMV.pad[0], g_ObjMV.pad[1] );
		}
		if( prevWindActive )
		{
			const float4 prevWindDirPhaseOS = float4( g_ObjMV.pad[2].xyz, g_ObjMV.viewportSize.z );
			const float4 prevWindAmpsAndTime = float4( g_ObjMV.pad[1].xyz, g_ObjMV.pad[2].w );
			prevPosOS = ApplyWindSwayOS( vertex.position, normalOS, vertex.color, prevWindDirPhaseOS, prevWindAmpsAndTime );
		}
	}
	const float4 currLocalPos = float4( currPosOS, 1.0 );
	const float4 prevLocalPos = float4( prevPosOS, 1.0 );
#endif

	result.position.x = dot( g_ObjMV.currMVP[0], currLocalPos );
	result.position.y = dot( g_ObjMV.currMVP[1], currLocalPos );
	result.position.z = dot( g_ObjMV.currMVP[2], currLocalPos );
	result.position.w = dot( g_ObjMV.currMVP[3], currLocalPos );

	result.currClip.x = dot( g_ObjMV.currUnjitteredMVP[0], currLocalPos );
	result.currClip.y = dot( g_ObjMV.currUnjitteredMVP[1], currLocalPos );
	result.currClip.z = dot( g_ObjMV.currUnjitteredMVP[2], currLocalPos );
	result.currClip.w = dot( g_ObjMV.currUnjitteredMVP[3], currLocalPos );

	result.prevClip.x = dot( g_ObjMV.prevUnjitteredMVP[0], prevLocalPos );
	result.prevClip.y = dot( g_ObjMV.prevUnjitteredMVP[1], prevLocalPos );
	result.prevClip.z = dot( g_ObjMV.prevUnjitteredMVP[2], prevLocalPos );
	result.prevClip.w = dot( g_ObjMV.prevUnjitteredMVP[3], prevLocalPos );
}
