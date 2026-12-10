// froxel_slices.inc.hlsl - the fog volume's slices, both ways ( track V, package V1 ): the one place that says where
// a slice lies. The kernels ( froxel_grid.inc.hlsl ) and the fog set's lookup ( froxel_fog.inc.hlsl ) call these two
// functions with the same two numbers: the bias S in units, and the step ln( 1 + farEnd / S ) / slices.
//
// Slices are slabs of constant distance along the view axis, biased logarithmic: about linear nearer than S and
// exponential beyond it. Slice 0 begins at the camera.

#ifndef FROXEL_SLICES_INC_HLSL
#define FROXEL_SLICES_INC_HLSL

// the far face of slice k, in units along the view axis; k = -1 gives 0, the camera
float FroxelSliceFarOf( float k, float sliceBias, float sliceStep )
{
	return sliceBias * ( exp( ( k + 1.0 ) * sliceStep ) - 1.0 );
}

// the slice coordinate of a distance along the view axis: 0 at the camera, k + 1 at the far face of slice k. Not
// capped: the caller caps it at the slice count
float FroxelSliceOf( float viewDepth, float sliceBias, float sliceStep )
{
	return log( 1.0 + max( viewDepth, 0.0 ) / sliceBias ) / sliceStep;
}

// WP-R4: far face of slice k under guard-sliced piecewise log-depth warp ( warpParms.x <= 0 selects uniform log )
// warpSeg[i] = ( uStart, dStart, stepL, 1 / stepL ), where d(u) = ( dStart + sliceBias ) * exp( ( u - uStart ) * stepL ) - sliceBias
float FroxelSliceFarWarped( float k, float sliceBias, float sliceStep, float4 warpParms, float4 warpSeg[9] )
{
	if( warpParms.x <= 0.5 )
	{
		return FroxelSliceFarOf( k, sliceBias, sliceStep );
	}
	const float u = k + 1.0;
	if( u <= 0.0 )
	{
		return 0.0;
	}
	const uint segCount = min( uint( warpParms.x + 0.5 ), 9u );
	float4 seg = warpSeg[0];
	[unroll]
	for( uint i = 1u; i < 9u; ++i )
	{
		if( i < segCount && u >= warpSeg[i].x )
		{
			seg = warpSeg[i];
		}
	}
	return max( 0.0, ( seg.y + sliceBias ) * exp( ( u - seg.x ) * seg.z ) - sliceBias );
}

// WP-R4: inverse piecewise log-depth warp: distance along view axis -> continuous slice coordinate
float FroxelSliceOfWarped( float viewDepth, float sliceBias, float sliceStep, float4 warpParms, float4 warpSeg[9] )
{
	if( warpParms.x <= 0.5 )
	{
		return FroxelSliceOf( viewDepth, sliceBias, sliceStep );
	}
	if( viewDepth <= 0.0 )
	{
		return 0.0;
	}
	const uint segCount = min( uint( warpParms.x + 0.5 ), 9u );
	float4 seg = warpSeg[0];
	[unroll]
	for( uint i = 1u; i < 9u; ++i )
	{
		if( i < segCount && viewDepth >= warpSeg[i].y )
		{
			seg = warpSeg[i];
		}
	}
	return seg.x + log( ( viewDepth + sliceBias ) / ( seg.y + sliceBias ) ) * seg.w;
}

#endif // FROXEL_SLICES_INC_HLSL
