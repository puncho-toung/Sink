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

// gtao_denoise.cs.hlsl - GTAO's spatial filters ( GtaoPass.h ), one pass each; all work on the term as stored ( / 1.5 )
// and the last pass of the frame unpacks and dithers it ( GTAO_FLAG_FINAL ).
//   GTAO_DENOISE 0  XeGTAO_Denoise ( the MIT notice is in gtao.inc.hlsl ): the 3 x 3 neighbours weighted by the packed
//                   edges, so nothing blurs across a depth edge; a thread filters two pixels from seven gathers
//   GTAO_DENOISE 1  the checkerboard's fill: the main pass shaded every second pixel. A pixel it skipped takes the edge-
//                   weighted mean of its four neighbours ( all shaded ); a shaded pixel is filtered with its four diagonal
//                   neighbours ( all shaded ) by the same edge weights
//   GTAO_DENOISE 2  the surface-aligned kernel: eight taps on a two-pixel ring, the ring squeezed along the direction the
//                   surface leans away so the taps keep an even spacing ON the surface, each weighted by its distance from
//                   the surface's plane. A slanted floor is filtered as a facing wall is, where the 3 x 3 kernel smears
//                   along the slant

#include "vulkan.hlsli"
#include "builtin/SSAO/gtao.inc.hlsl"

// *INDENT-OFF*
#if GTAO_BENT_NORMAL
Texture2D<float4>	t_AO		: register( t0 );	// rgb the bent normal * 0.5 + 0.5, a the term / 1.5
#else
Texture2D<float>	t_AO		: register( t0 );	// the term / 1.5
#endif
Texture2D<float>	t_Edges		: register( t1 );
Texture2D<float>	t_Center	: register( t2 );	// the shaded level's distance ( GTAO_DENOISE 2 )
Texture2D<float4>	t_Normals	: register( t3 );	// _currentNormals ( GTAO_DENOISE 2 )
SamplerState		s_Point		: register( s0 );
#if GTAO_BENT_NORMAL
VK_IMAGE_FORMAT( "rgba8" ) RWTexture2D<float4>	u_Out	: register( u0 );
#else
VK_IMAGE_FORMAT( "r8" ) RWTexture2D<float>	u_Out	: register( u0 );
#endif
// *INDENT-ON*

void GtaoOutput( int2 pixel, float value )
{
	if( g_Gtao.countParms.z & GTAO_FLAG_FINAL )
	{
		value = GtaoFinish( value * GTAO_TERM_SCALE, pixel );
	}
	u_Out[pixel] = value;
}

void GtaoAddSample( float ssaoValue, float edgeValue, inout float sum, inout float sumWeight )
{
	sum += edgeValue * ssaoValue;
	sumWeight += edgeValue;
}

#if GTAO_BENT_NORMAL
// a clamped load of a 4-channel tap ( rgb the stored bent normal, a the term ), clamped to the working grid
float4 GtaoLoadAO4( int2 coord, int2 gridMax )
{
	return t_AO.Load( int3( clamp( coord, int2( 0, 0 ), gridMax ), 0 ) );
}

void GtaoAddSample4( float4 tap, float weight, inout float3 sumN, inout float sumAO, inout float sumWeight )
{
	const float3 tn = tap.rgb * 2.0 - 1.0;
	if( dot( tn, tn ) > GTAO_BENT_ZERO_LEN2 )
	{
		sumN += tn * weight;
	}
	sumAO += tap.a * weight;
	sumWeight += weight;
}

// write the accumulated bent-normal sum ( normalized ) and the averaged term, unpacking and dithering the term when final
void GtaoOutput4( int2 pixel, float3 sumN, float ao )
{
	const float n2 = dot( sumN, sumN );
	const float3 nOut = ( n2 > GTAO_BENT_ZERO_LEN2 ) ? ( sumN * rsqrt( n2 ) ) : float3( 0.0, 0.0, 0.0 );
	if( g_Gtao.countParms.z & GTAO_FLAG_FINAL )
	{
		ao = GtaoFinish( ao * GTAO_TERM_SCALE, pixel );
	}
	u_Out[pixel] = float4( nOut * 0.5 + 0.5, ao );
}
#endif

#if GTAO_DENOISE == 0

[numthreads( 8, 8, 1 )]
void main( uint2 threadId : SV_DispatchThreadID )
{
	const int2 pixCoordBase = int2( threadId ) * int2( 2, 1 ) + g_Gtao.workParms.xy;

	const float blurAmount = g_Gtao.fadeParms.z;		// the centre's weight: the pass's own ( GtaoPass::Render )
	const float diagWeight = 0.85 * 0.5;

	float4 edgesC_LRTB[2];
	float weightTL[2];
	float weightTR[2];
	float weightBL[2];
	float weightBR[2];

	// gather edge and visibility quads, used later
	const float2 gatherCenter = float2( pixCoordBase ) * g_Gtao.imagePixelSize.zw;
	const float4 edgesQ0 = t_Edges.GatherRed( s_Point, gatherCenter, int2( 0, 0 ) );
	const float4 edgesQ1 = t_Edges.GatherRed( s_Point, gatherCenter, int2( 2, 0 ) );
	const float4 edgesQ2 = t_Edges.GatherRed( s_Point, gatherCenter, int2( 1, 2 ) );

#if GTAO_BENT_NORMAL
	const int2 gridMax = int2( round( 1.0 / g_Gtao.imagePixelSize.zw ) ) - 1;
#else
	float aoTerm[2];		// pixel pixCoordBase and pixel pixCoordBase + int2( 1, 0 )
	const float4 visQ0 = t_AO.GatherRed( s_Point, gatherCenter, int2( 0, 0 ) );
	const float4 visQ1 = t_AO.GatherRed( s_Point, gatherCenter, int2( 2, 0 ) );
	const float4 visQ2 = t_AO.GatherRed( s_Point, gatherCenter, int2( 0, 2 ) );
	const float4 visQ3 = t_AO.GatherRed( s_Point, gatherCenter, int2( 2, 2 ) );
#endif

	for( int side = 0; side < 2; side++ )
	{
		const int2 pixCoord = int2( pixCoordBase.x + side, pixCoordBase.y );

		const float4 edgesL_LRTB = GtaoUnpackEdges( ( side == 0 ) ? ( edgesQ0.x ) : ( edgesQ0.y ) );
		const float4 edgesT_LRTB = GtaoUnpackEdges( ( side == 0 ) ? ( edgesQ0.z ) : ( edgesQ1.w ) );
		const float4 edgesR_LRTB = GtaoUnpackEdges( ( side == 0 ) ? ( edgesQ1.x ) : ( edgesQ1.y ) );
		const float4 edgesB_LRTB = GtaoUnpackEdges( ( side == 0 ) ? ( edgesQ2.w ) : ( edgesQ2.z ) );

		edgesC_LRTB[side] = GtaoUnpackEdges( ( side == 0 ) ? ( edgesQ0.y ) : ( edgesQ1.x ) );

		// Edges aren't perfectly symmetrical: edge detection algorithm does not guarantee that a left edge on the right pixel will match the right edge on the left pixel (although
		// they will match in majority of cases). This line further enforces the symmetricity, creating a slightly sharper blur. Works real nice with TAA.
		edgesC_LRTB[side] *= float4( edgesL_LRTB.y, edgesR_LRTB.x, edgesT_LRTB.w, edgesB_LRTB.z );

		// this allows some small amount of AO leaking from neighbours if there are 3 or 4 edges; this reduces both spatial and temporal aliasing
		const float leak_threshold = 2.5;
		const float leak_strength = 0.5;
		const float edginess = ( saturate( 4.0 - leak_threshold - dot( edgesC_LRTB[side], float4( 1.0, 1.0, 1.0, 1.0 ) ) ) / ( 4.0 - leak_threshold ) ) * leak_strength;
		edgesC_LRTB[side] = saturate( edgesC_LRTB[side] + edginess );

		// for diagonals; used by first and second pass
		weightTL[side] = diagWeight * ( edgesC_LRTB[side].x * edgesL_LRTB.z + edgesC_LRTB[side].z * edgesT_LRTB.x );
		weightTR[side] = diagWeight * ( edgesC_LRTB[side].z * edgesT_LRTB.y + edgesC_LRTB[side].y * edgesR_LRTB.z );
		weightBL[side] = diagWeight * ( edgesC_LRTB[side].w * edgesB_LRTB.x + edgesC_LRTB[side].x * edgesL_LRTB.w );
		weightBR[side] = diagWeight * ( edgesC_LRTB[side].y * edgesR_LRTB.w + edgesC_LRTB[side].w * edgesB_LRTB.y );

#if GTAO_BENT_NORMAL
		// the same nine taps and weights as the scalar pass; each tap carries its bent normal too
		const float4 cTap = GtaoLoadAO4( pixCoord, gridMax );
		const float3 cN = cTap.rgb * 2.0 - 1.0;
		float3 sumN = ( dot( cN, cN ) > GTAO_BENT_ZERO_LEN2 ) ? ( cN * blurAmount ) : float3( 0.0, 0.0, 0.0 );
		float sumAO = cTap.a * blurAmount;
		float sumWeight = blurAmount;
		const float4 tL = GtaoLoadAO4( pixCoord + int2( -1, 0 ), gridMax );
		const float4 tR = GtaoLoadAO4( pixCoord + int2( 1, 0 ), gridMax );
		const float4 tT = GtaoLoadAO4( pixCoord + int2( 0, -1 ), gridMax );
		const float4 tB = GtaoLoadAO4( pixCoord + int2( 0, 1 ), gridMax );
		const float4 tTL = GtaoLoadAO4( pixCoord + int2( -1, -1 ), gridMax );
		const float4 tTR = GtaoLoadAO4( pixCoord + int2( 1, -1 ), gridMax );
		const float4 tBL = GtaoLoadAO4( pixCoord + int2( -1, 1 ), gridMax );
		const float4 tBR = GtaoLoadAO4( pixCoord + int2( 1, 1 ), gridMax );
		GtaoAddSample4( tL, edgesC_LRTB[side].x, sumN, sumAO, sumWeight );
		GtaoAddSample4( tR, edgesC_LRTB[side].y, sumN, sumAO, sumWeight );
		GtaoAddSample4( tT, edgesC_LRTB[side].z, sumN, sumAO, sumWeight );
		GtaoAddSample4( tB, edgesC_LRTB[side].w, sumN, sumAO, sumWeight );
		GtaoAddSample4( tTL, weightTL[side], sumN, sumAO, sumWeight );
		GtaoAddSample4( tTR, weightTR[side], sumN, sumAO, sumWeight );
		GtaoAddSample4( tBL, weightBL[side], sumN, sumAO, sumWeight );
		GtaoAddSample4( tBR, weightBR[side], sumN, sumAO, sumWeight );
		GtaoOutput4( pixCoord, sumN, sumAO / sumWeight );
#else
		// first pass
		const float ssaoValue = ( side == 0 ) ? ( visQ0[1] ) : ( visQ1[0] );
		const float ssaoValueL = ( side == 0 ) ? ( visQ0[0] ) : ( visQ0[1] );
		const float ssaoValueT = ( side == 0 ) ? ( visQ0[2] ) : ( visQ1[3] );
		const float ssaoValueR = ( side == 0 ) ? ( visQ1[0] ) : ( visQ1[1] );
		const float ssaoValueB = ( side == 0 ) ? ( visQ2[2] ) : ( visQ3[3] );
		const float ssaoValueTL = ( side == 0 ) ? ( visQ0[3] ) : ( visQ0[2] );
		const float ssaoValueBR = ( side == 0 ) ? ( visQ3[3] ) : ( visQ3[2] );
		const float ssaoValueTR = ( side == 0 ) ? ( visQ1[3] ) : ( visQ1[2] );
		const float ssaoValueBL = ( side == 0 ) ? ( visQ2[3] ) : ( visQ2[2] );

		float sumWeight = blurAmount;
		float sum = ssaoValue * sumWeight;

		GtaoAddSample( ssaoValueL, edgesC_LRTB[side].x, sum, sumWeight );
		GtaoAddSample( ssaoValueR, edgesC_LRTB[side].y, sum, sumWeight );
		GtaoAddSample( ssaoValueT, edgesC_LRTB[side].z, sum, sumWeight );
		GtaoAddSample( ssaoValueB, edgesC_LRTB[side].w, sum, sumWeight );

		GtaoAddSample( ssaoValueTL, weightTL[side], sum, sumWeight );
		GtaoAddSample( ssaoValueTR, weightTR[side], sum, sumWeight );
		GtaoAddSample( ssaoValueBL, weightBL[side], sum, sumWeight );
		GtaoAddSample( ssaoValueBR, weightBR[side], sum, sumWeight );

		aoTerm[side] = sum / sumWeight;

		GtaoOutput( pixCoord, aoTerm[side] );
#endif
	}
}

#elif GTAO_DENOISE == 1

[numthreads( 8, 8, 1 )]
void main( uint2 threadId : SV_DispatchThreadID )
{
	const int2 pixel = int2( threadId ) + g_Gtao.workParms.xy;
	const float2 gatherCenter = float2( pixel ) * g_Gtao.imagePixelSize.zw;

	// TL T / L C and C R / B BR, of the edges and of the term
	const float4 edgesUL = t_Edges.GatherRed( s_Point, gatherCenter );
	const float4 edgesBR = t_Edges.GatherRed( s_Point, gatherCenter, int2( 1, 1 ) );
#if GTAO_BENT_NORMAL
	const int2 gridMax = int2( round( 1.0 / g_Gtao.imagePixelSize.zw ) ) - 1;
#else
	const float4 visUL = t_AO.GatherRed( s_Point, gatherCenter );
	const float4 visBR = t_AO.GatherRed( s_Point, gatherCenter, int2( 1, 1 ) );
#endif

	const float4 edgesL_LRTB = GtaoUnpackEdges( edgesUL.x );
	const float4 edgesT_LRTB = GtaoUnpackEdges( edgesUL.z );
	const float4 edgesR_LRTB = GtaoUnpackEdges( edgesBR.z );
	const float4 edgesB_LRTB = GtaoUnpackEdges( edgesBR.x );
	float4 edgesC_LRTB = GtaoUnpackEdges( edgesUL.y );
	edgesC_LRTB *= float4( edgesL_LRTB.y, edgesR_LRTB.x, edgesT_LRTB.w, edgesB_LRTB.z );

#if GTAO_BENT_NORMAL
	if( ( ( pixel.x ^ pixel.y ^ g_Gtao.countParms.w ) & 1 ) != 0 )
	{
		// a pixel the main pass skipped: the edge-weighted mean of its four direct neighbours ( all shaded )
		const float4 wL = GtaoLoadAO4( pixel + int2( -1, 0 ), gridMax );
		const float4 wR = GtaoLoadAO4( pixel + int2( 1, 0 ), gridMax );
		const float4 wT = GtaoLoadAO4( pixel + int2( 0, -1 ), gridMax );
		const float4 wB = GtaoLoadAO4( pixel + int2( 0, 1 ), gridMax );
		const float weightSum = dot( edgesC_LRTB, float4( 1.0, 1.0, 1.0, 1.0 ) );
		const float4 w = ( weightSum > 1e-3 ) ? ( edgesC_LRTB ) : float4( 0.25, 0.25, 0.25, 0.25 );
		float3 sumN = float3( 0.0, 0.0, 0.0 );
		float sumAO = 0.0;
		float sumWeight = 0.0;
		GtaoAddSample4( wL, w.x, sumN, sumAO, sumWeight );
		GtaoAddSample4( wR, w.y, sumN, sumAO, sumWeight );
		GtaoAddSample4( wT, w.z, sumN, sumAO, sumWeight );
		GtaoAddSample4( wB, w.w, sumN, sumAO, sumWeight );
		GtaoOutput4( pixel, sumN, sumAO / sumWeight );
	}
	else
	{
		const float leak_threshold = 2.5;
		const float leak_strength = 0.5;
		const float edginess = ( saturate( 4.0 - leak_threshold - dot( edgesC_LRTB, float4( 1.0, 1.0, 1.0, 1.0 ) ) ) / ( 4.0 - leak_threshold ) ) * leak_strength;
		edgesC_LRTB = saturate( edgesC_LRTB + edginess );

		const float diagWeight = 0.85 * 0.5;
		const float weightTL = diagWeight * ( edgesC_LRTB.x * edgesL_LRTB.z + edgesC_LRTB.z * edgesT_LRTB.x );
		const float weightTR = diagWeight * ( edgesC_LRTB.z * edgesT_LRTB.y + edgesC_LRTB.y * edgesR_LRTB.z );
		const float weightBL = diagWeight * ( edgesC_LRTB.w * edgesB_LRTB.x + edgesC_LRTB.x * edgesL_LRTB.w );
		const float weightBR = diagWeight * ( edgesC_LRTB.y * edgesR_LRTB.w + edgesC_LRTB.w * edgesB_LRTB.y );

		// the diagonals are this pixel's nearest shaded neighbours: they stand in for the four direct ones of the full kernel
		const float4 cTap = GtaoLoadAO4( pixel, gridMax );
		const float4 tTL = GtaoLoadAO4( pixel + int2( -1, -1 ), gridMax );
		const float4 tTR = GtaoLoadAO4( pixel + int2( 1, -1 ), gridMax );
		const float4 tBL = GtaoLoadAO4( pixel + int2( -1, 1 ), gridMax );
		const float4 tBR = GtaoLoadAO4( pixel + int2( 1, 1 ), gridMax );
		const float3 cN = cTap.rgb * 2.0 - 1.0;
		float sumWeight = g_Gtao.fadeParms.z * 0.5;
		float3 sumN = ( dot( cN, cN ) > GTAO_BENT_ZERO_LEN2 ) ? ( cN * sumWeight ) : float3( 0.0, 0.0, 0.0 );
		float sumAO = cTap.a * sumWeight;
		GtaoAddSample4( tTL, weightTL * 2.0, sumN, sumAO, sumWeight );
		GtaoAddSample4( tTR, weightTR * 2.0, sumN, sumAO, sumWeight );
		GtaoAddSample4( tBL, weightBL * 2.0, sumN, sumAO, sumWeight );
		GtaoAddSample4( tBR, weightBR * 2.0, sumN, sumAO, sumWeight );
		GtaoOutput4( pixel, sumN, sumAO / sumWeight );
	}
#else
	float value;
	if( ( ( pixel.x ^ pixel.y ^ g_Gtao.countParms.w ) & 1 ) != 0 )
	{
		// a pixel the main pass skipped
		const float4 neighbours = float4( visUL.x, visBR.z, visUL.z, visBR.x );		// L R T B
		const float weightSum = dot( edgesC_LRTB, float4( 1.0, 1.0, 1.0, 1.0 ) );
		value = ( weightSum > 1e-3 ) ? dot( neighbours, edgesC_LRTB ) / weightSum : dot( neighbours, float4( 0.25, 0.25, 0.25, 0.25 ) );
	}
	else
	{
		const float leak_threshold = 2.5;
		const float leak_strength = 0.5;
		const float edginess = ( saturate( 4.0 - leak_threshold - dot( edgesC_LRTB, float4( 1.0, 1.0, 1.0, 1.0 ) ) ) / ( 4.0 - leak_threshold ) ) * leak_strength;
		edgesC_LRTB = saturate( edgesC_LRTB + edginess );

		const float diagWeight = 0.85 * 0.5;
		const float weightTL = diagWeight * ( edgesC_LRTB.x * edgesL_LRTB.z + edgesC_LRTB.z * edgesT_LRTB.x );
		const float weightTR = diagWeight * ( edgesC_LRTB.z * edgesT_LRTB.y + edgesC_LRTB.y * edgesR_LRTB.z );
		const float weightBL = diagWeight * ( edgesC_LRTB.w * edgesB_LRTB.x + edgesC_LRTB.x * edgesL_LRTB.w );
		const float weightBR = diagWeight * ( edgesC_LRTB.y * edgesR_LRTB.w + edgesC_LRTB.w * edgesB_LRTB.y );

		const float visTR = t_AO.Load( int3( pixel + int2( 1, -1 ), 0 ) );
		const float visBL = t_AO.Load( int3( pixel + int2( -1, 1 ), 0 ) );

		// the diagonals are this pixel's nearest shaded neighbours: they stand in for the four direct ones of the full kernel
		float sumWeight = g_Gtao.fadeParms.z * 0.5;
		float sum = visUL.y * sumWeight;
		GtaoAddSample( visUL.w, weightTL * 2.0, sum, sumWeight );
		GtaoAddSample( visTR, weightTR * 2.0, sum, sumWeight );
		GtaoAddSample( visBL, weightBL * 2.0, sum, sumWeight );
		GtaoAddSample( visBR.y, weightBR * 2.0, sum, sumWeight );
		value = sum / sumWeight;
	}

	GtaoOutput( pixel, value );
#endif
}

#else

// the eight taps: a ring of two pixels
static const float2 g_Ring[8] =
{
	float2( 2.0, 0.0 ), float2( -2.0, 0.0 ), float2( 0.0, 2.0 ), float2( 0.0, -2.0 ),
	float2( 1.4142, 1.4142 ), float2( -1.4142, 1.4142 ), float2( 1.4142, -1.4142 ), float2( -1.4142, -1.4142 )
};

[numthreads( 8, 8, 1 )]
void main( uint2 threadId : SV_DispatchThreadID )
{
	const int2 pixel = int2( threadId ) + g_Gtao.workParms.xy;
	const float texelPixels = g_Gtao.depthParms.w;

#if GTAO_BENT_NORMAL
	const int2 gridMax = int2( round( 1.0 / g_Gtao.imagePixelSize.zw ) ) - 1;
	const float4 centerTap = GtaoLoadAO4( pixel, gridMax );
#else
	const float centerValue = t_AO.Load( int3( pixel, 0 ) );
#endif
	const float centerZ = abs( t_Center.Load( int3( pixel, 0 ) ) );
	if( centerZ >= g_Gtao.depthParms.y )
	{
#if GTAO_BENT_NORMAL
		GtaoOutput4( pixel, centerTap.rgb * 2.0 - 1.0, centerTap.a );
#else
		GtaoOutput( pixel, centerValue );
#endif
		return;
	}

	const float2 centerPosition = ( float2( pixel ) + 0.5 ) * texelPixels;
	const float3 centerPos = GtaoViewPos( centerPosition, centerZ );
	const float3 viewVec = normalize( -centerPos );

	const float3 worldNormal = t_Normals.Load( int3( int2( float2( pixel ) * texelPixels ), 0 ) ).rgb * 2.0 - 1.0;
	float3 normal = float3( dot( g_Gtao.worldToView[0].xyz, worldNormal ), dot( g_Gtao.worldToView[1].xyz, worldNormal ), dot( g_Gtao.worldToView[2].xyz, worldNormal ) );
	const float normalLength = length( normal );
	normal = ( normalLength > 1e-4 ) ? normal / normalLength : viewVec;

	// on screen the surface is shortened along the direction its normal leans ( y runs down ), by the cosine of its lean
	float2 lean = float2( normal.x, -normal.y );
	const float leanLength = length( lean );
	lean = ( leanLength > 1e-3 ) ? lean / leanLength : float2( 1.0, 0.0 );
	const float squeeze = clamp( abs( dot( normal, viewVec ) ), 0.25, 1.0 ) - 1.0;

	// a tap counts while it lies within about two texels' width of the surface's plane
	const float planeTolerance = 1.0 / ( 2.0 * centerZ * g_Gtao.pixToView.x * texelPixels + 0.002 * centerZ );

#if GTAO_BENT_NORMAL
	const float3 cN = centerTap.rgb * 2.0 - 1.0;
	float sumWeight = g_Gtao.fadeParms.z * 0.5;
	float3 sumN = ( dot( cN, cN ) > GTAO_BENT_ZERO_LEN2 ) ? ( cN * sumWeight ) : float3( 0.0, 0.0, 0.0 );
	float sumAO = centerTap.a * sumWeight;
#else
	float sumWeight = g_Gtao.fadeParms.z * 0.5;
	float sum = centerValue * sumWeight;
#endif

	[unroll]
	for( int i = 0; i < 8; i++ )
	{
		const float2 offset = g_Ring[i] + lean * ( squeeze * dot( g_Ring[i], lean ) );
		const int2 tap = pixel + int2( round( offset ) );
		const float tapZ = abs( t_Center.Load( int3( tap, 0 ) ) );
		const float3 tapPos = GtaoViewPos( ( float2( tap ) + 0.5 ) * texelPixels, tapZ );
		const float planeDistance = abs( dot( normal, tapPos - centerPos ) );
		const float weight = saturate( 1.0 - planeDistance * planeTolerance ) * ( ( tapZ > 0.0 ) ? 1.0 : 0.0 );
#if GTAO_BENT_NORMAL
		const float4 tapAO = GtaoLoadAO4( tap, gridMax );
		const float3 tn = tapAO.rgb * 2.0 - 1.0;
		if( dot( tn, tn ) > GTAO_BENT_ZERO_LEN2 )
		{
			sumN += tn * weight;
		}
		sumAO += tapAO.a * weight;
#else
		sum += t_AO.Load( int3( tap, 0 ) ) * weight;
#endif
		sumWeight += weight;
	}

#if GTAO_BENT_NORMAL
	GtaoOutput4( pixel, sumN, sumAO / sumWeight );
#else
	GtaoOutput( pixel, sum / sumWeight );
#endif
}

#endif
