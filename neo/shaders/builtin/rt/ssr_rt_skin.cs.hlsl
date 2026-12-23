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

#include "global_inc.hlsl"
#include "builtin/rt/ssr_rt_common.inc.hlsl"

// *INDENT-OFF*
struct rtSkinVert_t
{
	float3	pos;
	uint	jointsPacked;
	float4	normalS;
	float4	tangentT;
	uint	weightsPacked;
	float	bitangentSign;
	uint	pad0;
	uint	pad1;
};

struct rtSkinJob_t
{
	uint	dispatchStart;
	uint	srcFirstVert;
	uint	dstFirstVert;
	uint	vertCount;
	uint	jointFloat4Off;
	uint	pad0;
	uint	pad1;
	uint	pad2;
};

cbuffer c_Skin : register( b0 VK_DESCRIPTOR_SET( 0 ) )
{
	uint4	g_SkinParms;	// x = numJobs, y = totalSkinVerts, z = totalGroups
};

StructuredBuffer<rtSkinVert_t>	t_SkinSrc		: register( t0 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>		t_AnimJoints	: register( t1 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<rtSkinJob_t>	t_SkinJobs		: register( t2 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>			t_GroupToJob	: register( t3 VK_DESCRIPTOR_SET( 0 ) );
RWStructuredBuffer<rtVertex_t>	u_AnimVerts		: register( u0 VK_DESCRIPTOR_SET( 0 ) );
// *INDENT-ON*

[numthreads( 64, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex )
{
	const uint flatGroup = groupId.y * 64u + groupId.x;
	if( flatGroup >= g_SkinParms.z )
	{
		return;
	}

	const uint packed = t_GroupToJob[flatGroup];
	const uint jobIdx = packed >> 16u;
	const uint localGroupIdx = packed & 0xFFFFu;

	const rtSkinJob_t job = t_SkinJobs[jobIdx];
	const uint localV = localGroupIdx * 64u + groupIndex;
	if( localV >= job.vertCount )
	{
		return;
	}

	const rtSkinVert_t sv = t_SkinSrc[job.srcFirstVert + localV];

	const uint j0 = sv.jointsPacked & 0xFFu;
	const uint w1Byte = ( sv.weightsPacked >> 8u ) & 0xFFu;
	const uint baseJ0 = job.jointFloat4Off + j0 * 3u;
	const float4 j0MatX = t_AnimJoints[baseJ0 + 0u];
	const float4 j0MatY = t_AnimJoints[baseJ0 + 1u];
	const float4 j0MatZ = t_AnimJoints[baseJ0 + 2u];
	float4 matX, matY, matZ;
	if( w1Byte == 0u )
	{
		matX = j0MatX;
		matY = j0MatY;
		matZ = j0MatZ;
	}
	else
	{
		const float inv255 = 1.0 / 255.0;
		const float w0 = float( sv.weightsPacked & 0xFFu ) * inv255;
		const float w1 = float( w1Byte ) * inv255;
		const uint j1 = ( sv.jointsPacked >> 8u ) & 0xFFu;
		const uint baseJ1 = job.jointFloat4Off + j1 * 3u;
		matX = j0MatX * w0 + t_AnimJoints[baseJ1 + 0u] * w1;
		matY = j0MatY * w0 + t_AnimJoints[baseJ1 + 1u] * w1;
		matZ = j0MatZ * w0 + t_AnimJoints[baseJ1 + 2u] * w1;

		const uint w2Byte = ( sv.weightsPacked >> 16u ) & 0xFFu;
		if( w2Byte != 0u )
		{
			const float w2 = float( w2Byte ) * inv255;
			const uint j2 = ( sv.jointsPacked >> 16u ) & 0xFFu;
			const uint baseJ2 = job.jointFloat4Off + j2 * 3u;
			matX += t_AnimJoints[baseJ2 + 0u] * w2;
			matY += t_AnimJoints[baseJ2 + 1u] * w2;
			matZ += t_AnimJoints[baseJ2 + 2u] * w2;

			const uint w3Byte = ( sv.weightsPacked >> 24u ) & 0xFFu;
			if( w3Byte != 0u )
			{
				const float w3 = float( w3Byte ) * inv255;
				const uint j3 = ( sv.jointsPacked >> 24u ) & 0xFFu;
				const uint baseJ3 = job.jointFloat4Off + j3 * 3u;
				matX += t_AnimJoints[baseJ3 + 0u] * w3;
				matY += t_AnimJoints[baseJ3 + 1u] * w3;
				matZ += t_AnimJoints[baseJ3 + 2u] * w3;
			}
		}
	}

	const float4 pos4 = float4( sv.pos, 1.0 );
	const float3 outPos = float3( dot( matX, pos4 ), dot( matY, pos4 ), dot( matZ, pos4 ) );

	const float3 inN = sv.normalS.xyz;
	float3 outN = float3( dot( matX.xyz, inN ), dot( matY.xyz, inN ), dot( matZ.xyz, inN ) );
	const float nLen2 = dot( outN, outN );
	outN = ( nLen2 > 1e-20 ) ? ( outN * rsqrt( nLen2 ) ) : float3( 0.0, 0.0, 1.0 );

	const float3 inT = sv.tangentT.xyz;
	float3 outT = float3( dot( matX.xyz, inT ), dot( matY.xyz, inT ), dot( matZ.xyz, inT ) );
	const float tLen2 = dot( outT, outT );
	outT = ( tLen2 > 1e-20 ) ? ( outT * rsqrt( tLen2 ) ) : float3( 1.0, 0.0, 0.0 );

	const float3 rawB = cross( outN, outT );
	const float bLen2 = dot( rawB, rawB );
	const float3 outB = ( bLen2 > 1e-20 ) ? ( rawB * rsqrt( bLen2 ) * sv.bitangentSign ) : float3( 0.0, 0.0, 0.0 );

	rtVertex_t dst;
	dst.pos = outPos;
	dst.color = 0xFFFFFFFFu;
	dst.normalS = float4( outN, sv.normalS.w );
	dst.tangentT = float4( outT, sv.tangentT.w );
	dst.bitangent = float4( outB, 0.0 );
	u_AnimVerts[job.dstFirstVert + localV] = dst;
}
