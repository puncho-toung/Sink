/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

Adapted XPBD distance-constraint prediction & solve structure following
Matthias Mueller's XPBD distance formulation (MIT License).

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

#define GX_CLOTH_MAX_VERTS		256
#define GX_CLOTH_MAX_CAPSULES	4

struct GxClothCapsuleGPU
{
	float4	a0;		// xyz = previous local A, w = radius
	float4	b0;		// xyz = previous local B, w = skinMargin (0.5)
	float4	a1;		// xyz = current local A, w = 0
	float4	b1;		// xyz = current local B, w = 0
};

struct GxClothPatchGPU
{
	uint4				dims;		// x = cols, y = rows, z = vertCount, w = substeps
	uint4				offsets;	// x = frontVertByteOffset, y = backVertByteOffset, z = hasBackSide, w = resetToRest
	uint4				stateInfo;	// x = slotStateVertBase (slotIndex * 256), y = numCapsules, z = flags, w = 0
	float4				scalars;	// x = dt, y = previousH, z = bendCompliance, w = envelopeR
	float4				gravity;	// xyz = gravity in panel-local frame, w = 0
	float4				wind;		// xyz = wind velocity in panel-local frame, w = 0
	float4				rootLocal;	// xyz = pinned root in entity-local space, w = 0
	float4				rootDelta;	// xyz = oldOrigin - newOrigin in entity-local space, w = 0
	GxClothCapsuleGPU	capsules[GX_CLOTH_MAX_CAPSULES];
};

struct GxClothRestVert
{
	float4	posInvMass;		// xyz = rest entity-local pos, w = invMass (0 for pin)
	float4	uvFrontBack;	// xy = front UV, zw = back UV
};

StructuredBuffer<GxClothPatchGPU>	t_Patches	: register( t0 );
StructuredBuffer<GxClothRestVert>	t_RestVerts	: register( t1 );
RWStructuredBuffer<float4>			u_StatePos	: register( u0 );	// 2 float4/vert: [0] pos.xyz + valid, [1] prev.xyz + 0
RWByteAddressBuffer					u_DrawVerts	: register( u1 );	// 32 B idDrawVert bank

groupshared float4	s_posW[GX_CLOTH_MAX_VERTS];		// xyz = current/trial pos, w = invMass
groupshared float3	s_prev[GX_CLOTH_MAX_VERTS];		// previous substep pos
groupshared float3	s_rest[GX_CLOTH_MAX_VERTS];		// rest pos
groupshared float4	s_uv[GX_CLOTH_MAX_VERTS];		// xy = front UV, zw = back UV
groupshared uint	s_auditBad;

uint PackFloat4ToByte4( float x, float y, float z, uint wByte )
{
	uint bx = ( uint )clamp( ( x + 1.0f ) * 127.5f + 0.5f, 0.0f, 255.0f );
	uint by = ( uint )clamp( ( y + 1.0f ) * 127.5f + 0.5f, 0.0f, 255.0f );
	uint bz = ( uint )clamp( ( z + 1.0f ) * 127.5f + 0.5f, 0.0f, 255.0f );
	return bx | ( by << 8u ) | ( bz << 16u ) | ( ( wByte & 0xFFu ) << 24u );
}

bool IsFinite3( float3 v )
{
	return !any( isnan( v ) ) && !any( isinf( v ) );
}

float3 SafeNorm3( float3 v, float3 fallback )
{
	float lenSq = dot( v, v );
	if( lenSq > 1e-12f && !isnan( lenSq ) && !isinf( lenSq ) )
	{
		return v * rsqrt( lenSq );
	}
	return fallback;
}

void SolveConstraintPair( uint idxA, uint idxB, float complianceOverH2 )
{
	float wa = s_posW[idxA].w;
	float wb = s_posW[idxB].w;
	float wSum = wa + wb;
	if( wSum <= 0.0f )
	{
		return;
	}

	float L = length( s_rest[idxB] - s_rest[idxA] );
	float3 d = s_posW[idxB].xyz - s_posW[idxA].xyz;
	float lenSq = dot( d, d );
	float l = ( lenSq > 1e-12f ) ? sqrt( lenSq ) : 0.0f;
	float3 dir = ( l >= 1e-6f ) ? ( d / l ) : SafeNorm3( s_rest[idxB] - s_rest[idxA], float3( 1.0f, 0.0f, 0.0f ) );

	float denom = wSum + complianceOverH2;
	float k = ( denom > 1e-12f ) ? ( ( l - L ) / denom ) : 0.0f;
	if( wa > 0.0f )
	{
		s_posW[idxA].xyz += ( wa * k ) * dir;
	}
	if( wb > 0.0f )
	{
		s_posW[idxB].xyz -= ( wb * k ) * dir;
	}
}

float DistSqPointSegment( float3 p, float3 a, float3 b, out float outT )
{
	float3 ab = b - a;
	float abLenSq = dot( ab, ab );
	if( abLenSq <= 1e-10f )
	{
		outT = 0.0f;
		float3 d = p - a;
		return dot( d, d );
	}
	outT = saturate( dot( p - a, ab ) / abLenSq );
	float3 c = a + ab * outT;
	float3 d = p - c;
	return dot( d, d );
}

float3 ClosestPointOnSegment( float3 p, float3 a, float3 b )
{
	float t;
	DistSqPointSegment( p, a, b, t );
	return a + ( b - a ) * t;
}

void ProjectSweptCapsule( uint v, GxClothCapsuleGPU cap )
{
	float wa = s_posW[v].w;
	if( wa <= 0.0f )
	{
		return;
	}

	float3 P = s_prev[v];
	float3 Q = s_posW[v].xyz;

	float3 A0 = cap.a0.xyz;
	float3 B0 = cap.b0.xyz;
	float3 A1 = cap.a1.xyz;
	float3 B1 = cap.b1.xyz;
	float rSkin = cap.a0.w + cap.b0.w;

	float3 midA = 0.5f * ( A0 + A1 );
	float3 midB = 0.5f * ( B0 + B1 );
	float travel = max( length( A1 - A0 ), length( B1 - B0 ) );
	float rInfl = rSkin + 0.5f * travel;

	// Quick segment vs midpoint segment test using 3-sample envelope + endpoints
	float dummyT;
	float dSq = min(
		DistSqPointSegment( P, midA, midB, dummyT ),
		min(
			DistSqPointSegment( Q, midA, midB, dummyT ),
			DistSqPointSegment( 0.5f * ( P + Q ), midA, midB, dummyT )
		)
	);
	float dEndSq = DistSqPointSegment( Q, A1, B1, dummyT );

	if( dSq > rInfl * rInfl && dEndSq > rSkin * rSkin )
	{
		return;
	}

	float3 nearest0 = ClosestPointOnSegment( P, A0, B0 );
	float3 diff = P - nearest0;
	float3 n;
	if( dot( diff, diff ) > 1e-10f )
	{
		n = normalize( diff );
	}
	else
	{
		float3 axis = A0 - B0;
		if( dot( axis, axis ) <= 1e-10f )
		{
			n = float3( 1.0f, 0.0f, 0.0f );
		}
		else
		{
			float3 absA = abs( axis );
			float3 ortho = ( absA.x <= absA.y && absA.x <= absA.z ) ? float3( 1.0f, 0.0f, 0.0f )
						 : ( absA.y <= absA.z ) ? float3( 0.0f, 1.0f, 0.0f ) : float3( 0.0f, 0.0f, 1.0f );
			n = SafeNorm3( cross( axis, ortho ), float3( 1.0f, 0.0f, 0.0f ) );
		}
	}

	float planeDist = max( dot( n, A1 ), dot( n, B1 ) ) + rSkin;
	float push = max( 0.0f, planeDist - dot( n, Q ) );
	if( push > 0.0f )
	{
		s_posW[v].xyz = Q + n * push;
	}
}

void EmitPackedVertex( uint byteAddr, float3 pos, float2 uv, float3 normal, float3 tangent, uint polarityByte )
{
	u_DrawVerts.Store3( byteAddr + 0u, uint3( asuint( pos.x ), asuint( pos.y ), asuint( pos.z ) ) );
	uint stPacked = ( f32tof16( uv.x ) & 0xFFFFu ) | ( ( f32tof16( uv.y ) & 0xFFFFu ) << 16u );
	uint nPacked = PackFloat4ToByte4( normal.x, normal.y, normal.z, 0u );
	uint tPacked = PackFloat4ToByte4( tangent.x, tangent.y, tangent.z, polarityByte );
	u_DrawVerts.Store4( byteAddr + 12u, uint4( stPacked, nPacked, tPacked, 0xFFFFFFFFu ) );
	u_DrawVerts.Store( byteAddr + 28u, 0u );
}

[numthreads( 128, 1, 1 )]
void main( uint3 groupIdx : SV_GroupID, uint3 threadIdx : SV_GroupThreadID )
{
	uint tid = threadIdx.x;
	uint patchIdx = groupIdx.x;
	GxClothPatchGPU patch = t_Patches[patchIdx];

	uint cols = patch.dims.x;
	uint rows = patch.dims.y;
	uint vertCount = min( patch.dims.z, ( uint )GX_CLOTH_MAX_VERTS );
	uint substeps = max( patch.dims.w, 1u );
	uint stateBase = patch.stateInfo.x;
	uint numCapsules = min( patch.stateInfo.y, ( uint )GX_CLOTH_MAX_CAPSULES );
	uint freezeIntegrate = ( patch.stateInfo.z & 1u );
	uint resetFlag = patch.offsets.w;

	if( tid == 0u )
	{
		s_auditBad = 0u;
	}

	// Load rest pose, UVs, and persistent pos/prev into groupshared (2 verts per lane)
	[unroll]
	for( uint k = 0u; k < 2u; k++ )
	{
		uint v = tid + k * 128u;
		if( v < vertCount )
		{
			GxClothRestVert rv = t_RestVerts[stateBase + v];
			s_rest[v] = rv.posInvMass.xyz;
			s_uv[v] = rv.uvFrontBack;

			float4 st0 = u_StatePos[stateBase * 2u + v * 2u + 0u];
			float4 st1 = u_StatePos[stateBase * 2u + v * 2u + 1u];
			if( resetFlag != 0u || st0.w < 0.5f || !IsFinite3( st0.xyz ) || !IsFinite3( st1.xyz ) )
			{
				s_posW[v] = float4( rv.posInvMass.xyz, rv.posInvMass.w );
				s_prev[v] = rv.posInvMass.xyz;
			}
			else
			{
				// Translate world-origin change for moving masters on non-pinned verts
				float3 shift = ( rv.posInvMass.w > 0.0f ) ? patch.rootDelta.xyz : float3( 0.0f, 0.0f, 0.0f );
				s_posW[v] = float4( ( rv.posInvMass.w > 0.0f ) ? ( st0.xyz + shift ) : rv.posInvMass.xyz, rv.posInvMass.w );
				s_prev[v] = ( rv.posInvMass.w > 0.0f ) ? ( st1.xyz + shift ) : rv.posInvMass.xyz;
			}
		}
	}
	GroupMemoryBarrierWithGroupSync();

	float dt = max( patch.scalars.x, 1e-4f );
	float h = dt / ( float )substeps;
	float prevH = max( patch.scalars.y, 1e-4f );
	float bendOverH2 = patch.scalars.z / ( h * h );
	float envelopeR = patch.scalars.w;
	bool hasWind = dot( patch.wind.xyz, patch.wind.xyz ) > 1e-8f;
	bool allowDeadband = ( !hasWind && numCapsules == 0u );

	// Substep XPBD integration loop (skipped when frozen / paused)
	if( freezeIntegrate == 0u )
	{
	for( uint step = 0u; step < substeps; step++ )
	{
		float curPrevH = ( step == 0u ) ? prevH : h;

		// Compute surface normals & predict positions BEFORE updating any s_posW
		float3 predPos[2];
		float3 oldPos[2];
		[unroll]
		for( uint k = 0u; k < 2u; k++ )
		{
			uint v = tid + k * 128u;
			if( v < vertCount )
			{
				float3 P = s_posW[v].xyz;
				oldPos[k] = P;
				float invM = s_posW[v].w;
				if( invM <= 0.0f )
				{
					predPos[k] = s_rest[v];
				}
				else
				{
					uint i = v % cols;
					uint j = v / cols;
					uint iL = ( i > 0u ) ? ( i - 1u ) : i;
					uint iR = ( i + 1u < cols ) ? ( i + 1u ) : i;
					uint jU = ( j > 0u ) ? ( j - 1u ) : j;
					uint jD = ( j + 1u < rows ) ? ( j + 1u ) : j;

					float3 dPi = s_posW[j * cols + iR].xyz - s_posW[j * cols + iL].xyz;
					float3 dPj = s_posW[jD * cols + i].xyz - s_posW[jU * cols + i].xyz;
					float3 nrm = SafeNorm3( cross( dPj, dPi ), float3( 1.0f, 0.0f, 0.0f ) );

					float3 vel = ( P - s_prev[v] ) / curPrevH;
					float vLenSq = dot( vel, vel );
					if( vLenSq > ( 1024.0f * 1024.0f ) )
					{
						vel *= 1024.0f * rsqrt( vLenSq );
					}

					float nVel = clamp( 2.0f * dot( patch.wind.xyz - vel, nrm ), -512.0f, 512.0f );
					float3 accel = patch.gravity.xyz + nrm * nVel;
					float3 Q = P + h * vel + ( h * h ) * accel;

					// Rest deadband: zero stationary drift when wind == 0, no capsules, and already near rest
					if( allowDeadband && length( Q - P ) < 1e-4f && length( P - s_rest[v] ) < 1e-4f )
					{
						Q = P;
					}
					predPos[k] = Q;
				}
			}
		}
		GroupMemoryBarrierWithGroupSync();

		[unroll]
		for( uint k = 0u; k < 2u; k++ )
		{
			uint v = tid + k * 128u;
			if( v < vertCount )
			{
				s_prev[v] = oldPos[k];
				s_posW[v].xyz = predPos[k];
			}
		}
		GroupMemoryBarrierWithGroupSync();

		// 12-color graph-colored XPBD stretch (cS = 0) & bend (patch.scalars.z) solves
		// 1-2: Horizontal stretch (1, 0), parity i % 2
		for( uint p = 0u; p < 2u; p++ )
		{
			for( uint e = tid; e < cols * rows; e += 128u )
			{
				uint i = e % cols;
				uint j = e / cols;
				if( ( i & 1u ) == p && ( i + 1u ) < cols )
				{
					SolveConstraintPair( j * cols + i, j * cols + i + 1u, 0.0f );
				}
			}
			GroupMemoryBarrierWithGroupSync();
		}

		// 3-4: Vertical stretch (0, 1), parity j % 2
		for( uint p = 0u; p < 2u; p++ )
		{
			for( uint e = tid; e < cols * rows; e += 128u )
			{
				uint i = e % cols;
				uint j = e / cols;
				if( ( j & 1u ) == p && ( j + 1u ) < rows )
				{
					SolveConstraintPair( j * cols + i, ( j + 1u ) * cols + i, 0.0f );
				}
			}
			GroupMemoryBarrierWithGroupSync();
		}

		// 5-6: Diagonal shear stretch (1, 1), parity i % 2
		for( uint p = 0u; p < 2u; p++ )
		{
			for( uint e = tid; e < cols * rows; e += 128u )
			{
				uint i = e % cols;
				uint j = e / cols;
				if( ( i & 1u ) == p && ( i + 1u ) < cols && ( j + 1u ) < rows )
				{
					SolveConstraintPair( j * cols + i, ( j + 1u ) * cols + i + 1u, 0.0f );
				}
			}
			GroupMemoryBarrierWithGroupSync();
		}

		// 7-8: Cell cross-diagonal bend (1, -1), parity i % 2
		for( uint p = 0u; p < 2u; p++ )
		{
			for( uint e = tid; e < cols * rows; e += 128u )
			{
				uint i = e % cols;
				uint j = e / cols;
				if( ( i & 1u ) == p && ( i + 1u ) < cols && j >= 1u )
				{
					SolveConstraintPair( j * cols + i, ( j - 1u ) * cols + i + 1u, bendOverH2 );
				}
			}
			GroupMemoryBarrierWithGroupSync();
		}

		// 9-10: Bend across horizontal shared edge (1, 2), parity i % 2
		for( uint p = 0u; p < 2u; p++ )
		{
			for( uint e = tid; e < cols * rows; e += 128u )
			{
				uint i = e % cols;
				uint j = e / cols;
				if( ( i & 1u ) == p && ( i + 1u ) < cols && ( j + 2u ) < rows )
				{
					SolveConstraintPair( j * cols + i, ( j + 2u ) * cols + i + 1u, bendOverH2 );
				}
			}
			GroupMemoryBarrierWithGroupSync();
		}

		// 11-12: Bend across vertical shared edge (2, 1), parity j % 2
		for( uint p = 0u; p < 2u; p++ )
		{
			for( uint e = tid; e < cols * rows; e += 128u )
			{
				uint i = e % cols;
				uint j = e / cols;
				if( ( j & 1u ) == p && ( i + 2u ) < cols && ( j + 1u ) < rows )
				{
					SolveConstraintPair( j * cols + i, ( j + 1u ) * cols + i + 2u, bendOverH2 );
				}
			}
			GroupMemoryBarrierWithGroupSync();
		}

		// Capsule projection + reassert exact pins
		for( uint c = 0u; c < numCapsules; c++ )
		{
			[unroll]
			for( uint k = 0u; k < 2u; k++ )
			{
				uint v = tid + k * 128u;
				if( v < vertCount )
				{
					ProjectSweptCapsule( v, patch.capsules[c] );
				}
			}
		}
		[unroll]
		for( uint k = 0u; k < 2u; k++ )
		{
			uint v = tid + k * 128u;
			if( v < vertCount && s_posW[v].w <= 0.0f )
			{
				s_posW[v].xyz = s_rest[v];
			}
		}
		GroupMemoryBarrierWithGroupSync();
	}
	}

	// Kind-3 audit (finite + within envelope radius R + margin); snap cleanly to rest pose on failure
	[unroll]
	for( uint k = 0u; k < 2u; k++ )
	{
		uint v = tid + k * 128u;
		if( v < vertCount )
		{
			float3 p = s_posW[v].xyz;
			if( !IsFinite3( p ) || length( p - patch.rootLocal.xyz ) > ( envelopeR + 2.0f ) )
			{
				InterlockedOr( s_auditBad, 1u );
			}
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if( s_auditBad != 0u )
	{
		[unroll]
		for( uint k = 0u; k < 2u; k++ )
		{
			uint v = tid + k * 128u;
			if( v < vertCount )
			{
				s_posW[v].xyz = s_rest[v];
				s_prev[v] = s_rest[v];
			}
		}
		GroupMemoryBarrierWithGroupSync();
	}

	// Recompute surface normals & tangents, pack exact 32 B idDrawVerts, and commit persistent history
	[unroll]
	for( uint k = 0u; k < 2u; k++ )
	{
		uint v = tid + k * 128u;
		if( v < vertCount )
		{
			uint i = v % cols;
			uint j = v / cols;
			uint iL = ( i > 0u ) ? ( i - 1u ) : i;
			uint iR = ( i + 1u < cols ) ? ( i + 1u ) : i;
			uint jU = ( j > 0u ) ? ( j - 1u ) : j;
			uint jD = ( j + 1u < rows ) ? ( j + 1u ) : j;

			uint vL = j * cols + iL;
			uint vR = j * cols + iR;
			uint vU = jU * cols + i;
			uint vD = jD * cols + i;

			float3 pos = s_posW[v].xyz;
			float3 dPi = s_posW[vR].xyz - s_posW[vL].xyz;
			float3 dPj = s_posW[vD].xyz - s_posW[vU].xyz;
			float3 normal = SafeNorm3( cross( dPj, dPi ), float3( 1.0f, 0.0f, 0.0f ) );

			// Front tangent & polarity from front UVs
			float2 dUViF = s_uv[vR].xy - s_uv[vL].xy;
			float2 dUVjF = s_uv[vD].xy - s_uv[vU].xy;
			float detF = dUViF.x * dUVjF.y - dUViF.y * dUVjF.x;
			float3 tRawF = ( abs( detF ) > 1e-8f ) ? ( ( dPi * dUVjF.y - dPj * dUViF.y ) / detF ) : dPi;
			float3 tangF = SafeNorm3( tRawF - normal * dot( normal, tRawF ), SafeNorm3( dPi, float3( 0.0f, 1.0f, 0.0f ) ) );
			float3 bRawF = ( abs( detF ) > 1e-8f ) ? ( ( dPj * dUViF.x - dPi * dUVjF.x ) / detF ) : dPj;
			uint polF = ( dot( cross( normal, tangF ), bRawF ) < 0.0f ) ? 0u : 255u;

			EmitPackedVertex( patch.offsets.x + v * 32u, pos, s_uv[v].xy, normal, tangF, polF );

			if( patch.offsets.z != 0u )
			{
				float3 backN = -normal;
				float2 dUViB = s_uv[vR].zw - s_uv[vL].zw;
				float2 dUVjB = s_uv[vD].zw - s_uv[vU].zw;
				float detB = dUViB.x * dUVjB.y - dUViB.y * dUVjB.x;
				float3 tRawB = ( abs( detB ) > 1e-8f ) ? ( ( dPi * dUVjB.y - dPj * dUViB.y ) / detB ) : dPi;
				float3 tangB = SafeNorm3( tRawB - backN * dot( backN, tRawB ), tangF );
				float3 bRawB = ( abs( detB ) > 1e-8f ) ? ( ( dPj * dUViB.x - dPi * dUVjB.x ) / detB ) : dPj;
				uint polB = ( dot( cross( backN, tangB ), bRawB ) < 0.0f ) ? 0u : 255u;

				EmitPackedVertex( patch.offsets.y + v * 32u, pos, s_uv[v].zw, backN, tangB, polB );
			}

			u_StatePos[stateBase * 2u + v * 2u + 0u] = float4( s_posW[v].xyz, 1.0f );
			float3 prevOut = s_prev[v];
			if( allowDeadband && length( s_posW[v].xyz - prevOut ) < 1e-4f && length( s_posW[v].xyz - s_rest[v] ) < 1e-3f )
			{
				prevOut = s_posW[v].xyz;
			}
			u_StatePos[stateBase * 2u + v * 2u + 1u] = float4( prevOut, 0.0f );
		}
	}
}
