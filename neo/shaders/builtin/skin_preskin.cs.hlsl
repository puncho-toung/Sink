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

// WP-SK2: Unified GPU compute pre-skinning kernel (32 B idDrawVert -> 32 B preSkinVert_t)
// Output layout (matches LAYOUT_DRAW_VERT_PRESKINNED & ssr_rt_miss.cs.hlsl):
//   @0..11  float3 pos     (RGB32_FLOAT, precise FP32)
//   @12..15 half2  st      (RG16_FLOAT, exact copy of idDrawVert::st)
//   @16..23 int16x4 normal (RGBA16_SNORM, .w = 0)
//   @24..31 int16x4 tangent(RGBA16_SNORM, .w = +-32767 bitangent sign)

#include "vulkan.hlsli"

// *INDENT-OFF*
struct preSkinJob_t
{
	uint	srcFirstVert;
	uint	dstFirstVert;
	uint	vertCount;
	uint	jointFloat4Off;
	uint	pad0;
	uint	pad1;
	uint	pad2;
	uint	pad3;
};

cbuffer c_PreSkin : register( b0 VK_DESCRIPTOR_SET( 0 ) )
{
	uint4	g_PreSkinParms;	// x = numJobs, y = totalSkinVerts, z = totalGroups, w = 0
};

ByteAddressBuffer				t_StaticDrawVerts	: register( t0 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<float4>		t_Joints			: register( t1 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<preSkinJob_t>	t_SkinJobs			: register( t2 VK_DESCRIPTOR_SET( 0 ) );
StructuredBuffer<uint>			t_GroupToJob		: register( t3 VK_DESCRIPTOR_SET( 0 ) );
RWByteAddressBuffer				u_PreSkinPool		: register( u0 VK_DESCRIPTOR_SET( 0 ) );
// *INDENT-ON*

float3 UnpackUnorm8ToSnorm3( uint packed )
{
	const float scale = 2.0 / 255.0;
	return float3(
		float( packed & 0xFFu ) * scale - 1.0,
		float( ( packed >> 8u ) & 0xFFu ) * scale - 1.0,
		float( ( packed >> 16u ) & 0xFFu ) * scale - 1.0 );
}

uint PackSnorm16x2( float a, float b )
{
	const int ia = int( clamp( round( a * 32767.0 ), -32767.0, 32767.0 ) );
	const int ib = int( clamp( round( b * 32767.0 ), -32767.0, 32767.0 ) );
	return ( uint( ia ) & 0xFFFFu ) | ( ( uint( ib ) & 0xFFFFu ) << 16u );
}

[numthreads( 64, 1, 1 )]
void main( uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex )
{
	const uint flatGroup = groupId.x;
	if( flatGroup >= g_PreSkinParms.z )
	{
		return;
	}

	const uint packed = t_GroupToJob[flatGroup];
	const uint jobIdx = packed >> 16u;
	const uint localGroupIdx = packed & 0xFFFFu;

	const preSkinJob_t job = t_SkinJobs[jobIdx];
	const uint localV = localGroupIdx * 64u + groupIndex;
	if( localV >= job.vertCount )
	{
		return;
	}

	// Read 32-byte idDrawVert:
	//   raw0 = { xyz.x, xyz.y, xyz.z, stPacked }
	//   raw1 = { normalPacked, tangentPacked, colorPacked (joint indices), color2Packed (joint weights) }
	const uint srcByteOff = ( job.srcFirstVert + localV ) * 32u;
	const uint4 raw0 = t_StaticDrawVerts.Load4( srcByteOff );
	const uint4 raw1 = t_StaticDrawVerts.Load4( srcByteOff + 16u );

	const uint stPacked = raw0.w;
	const uint normalPacked = raw1.x;
	const uint tangentPacked = raw1.y;
	const uint colorPacked = raw1.z;
	const uint color2Packed = raw1.w;

	// Hoist j0 matrix load above w1Byte == 0u branch so divergent warps never fetch joint 0 twice
	const uint j0 = colorPacked & 0xFFu;
	const uint baseJ0 = job.jointFloat4Off + j0 * 3u;
	const float4 j0MatX = t_Joints[baseJ0 + 0u];
	const float4 j0MatY = t_Joints[baseJ0 + 1u];
	const float4 j0MatZ = t_Joints[baseJ0 + 2u];

	float4 matX, matY, matZ;
	const uint w1Byte = ( color2Packed >> 8u ) & 0xFFu;
	if( w1Byte == 0u )
	{
		matX = j0MatX;
		matY = j0MatY;
		matZ = j0MatZ;
	}
	else
	{
		const float inv255 = 1.0 / 255.0;
		const float w0 = float( color2Packed & 0xFFu ) * inv255;
		const float w1 = float( w1Byte ) * inv255;
		const uint j1 = ( colorPacked >> 8u ) & 0xFFu;
		const uint baseJ1 = job.jointFloat4Off + j1 * 3u;
		matX = j0MatX * w0 + t_Joints[baseJ1 + 0u] * w1;
		matY = j0MatY * w0 + t_Joints[baseJ1 + 1u] * w1;
		matZ = j0MatZ * w0 + t_Joints[baseJ1 + 2u] * w1;

		const uint w2Byte = ( color2Packed >> 16u ) & 0xFFu;
		if( w2Byte != 0u )
		{
			const float w2 = float( w2Byte ) * inv255;
			const uint j2 = ( colorPacked >> 16u ) & 0xFFu;
			const uint baseJ2 = job.jointFloat4Off + j2 * 3u;
			matX += t_Joints[baseJ2 + 0u] * w2;
			matY += t_Joints[baseJ2 + 1u] * w2;
			matZ += t_Joints[baseJ2 + 2u] * w2;

			const uint w3Byte = ( color2Packed >> 24u ) & 0xFFu;
			if( w3Byte != 0u )
			{
				const float w3 = float( w3Byte ) * inv255;
				const uint j3 = ( colorPacked >> 24u ) & 0xFFu;
				const uint baseJ3 = job.jointFloat4Off + j3 * 3u;
				matX += t_Joints[baseJ3 + 0u] * w3;
				matY += t_Joints[baseJ3 + 1u] * w3;
				matZ += t_Joints[baseJ3 + 2u] * w3;
			}
		}
	}

	const float4 pos4 = float4( asfloat( raw0.x ), asfloat( raw0.y ), asfloat( raw0.z ), 1.0 );
	precise float3 outPos;
	outPos.x = dot( matX, pos4 );
	outPos.y = dot( matY, pos4 );
	outPos.z = dot( matZ, pos4 );

	const float3 inN = UnpackUnorm8ToSnorm3( normalPacked );
	float3 outN = float3( dot( matX.xyz, inN ), dot( matY.xyz, inN ), dot( matZ.xyz, inN ) );
	const float nLen2 = dot( outN, outN );
	outN = ( nLen2 > 1e-20 ) ? ( outN * rsqrt( nLen2 ) ) : float3( 0.0, 0.0, 1.0 );

	const float3 inT = UnpackUnorm8ToSnorm3( tangentPacked );
	float3 outT = float3( dot( matX.xyz, inT ), dot( matY.xyz, inT ), dot( matZ.xyz, inT ) );
	const float tLen2 = dot( outT, outT );
	outT = ( tLen2 > 1e-20 ) ? ( outT * rsqrt( tLen2 ) ) : float3( 1.0, 0.0, 0.0 );

	// Matches idDrawVert::GetBiTangentSign() and VS vertex.tangent.w * 2.0 - 1.0
	const uint tangentByte3 = ( tangentPacked >> 24u ) & 0xFFu;
	const float bitangentSign = ( tangentByte3 >= 128u ) ? 1.0 : -1.0;

	const uint nPack0 = PackSnorm16x2( outN.x, outN.y );
	const uint nPack1 = PackSnorm16x2( outN.z, 0.0 );
	const uint tPack0 = PackSnorm16x2( outT.x, outT.y );
	const uint tPack1 = PackSnorm16x2( outT.z, bitangentSign );

	const uint dstByteOff = ( job.dstFirstVert + localV ) * 32u;
	u_PreSkinPool.Store4( dstByteOff, uint4( asuint( outPos.x ), asuint( outPos.y ), asuint( outPos.z ), stPacked ) );
	u_PreSkinPool.Store4( dstByteOff + 16u, uint4( nPack0, nPack1, tPack0, tPack1 ) );
}
