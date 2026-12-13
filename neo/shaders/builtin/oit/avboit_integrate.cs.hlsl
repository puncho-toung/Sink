// avboit_integrate.cs.hlsl - Wave 4D ( AVBOIT ) Pass 2:
// Front-to-back optical-depth prefix integration per 8x8 tile column into R16_FLOAT transmittance volume.

#define AVBOIT_NO_DRAW_BINDINGS
#include "builtin/oit/avboit_common.inc.hlsl"

// *INDENT-OFF*
Texture3D<uint>								t_Extinction	: register( t0 );
VK_IMAGE_FORMAT( "r16f" ) RWTexture3D<float> u_Transmittance : register( u0 );
// *INDENT-ON*

[numthreads( 8, 8, 1 )]
void main( uint3 dtid : SV_DispatchThreadID )
{
	// Integrate active columns plus one padding column/row (if within volume) so bilinear clamps stay clean
	const uint fillW = min( g_AvboitView.gridParms.x + 1u, g_AvboitView.msaaParms.w );
	uint volW, volH, volD;
	u_Transmittance.GetDimensions( volW, volH, volD );
	const uint fillH = min( g_AvboitView.gridParms.y + 1u, volH );
	if( dtid.x >= fillW || dtid.y >= fillH )
	{
		return;
	}

	const uint slices = min( g_AvboitView.gridParms.z, volD );
	float T = 1.0;
	for( uint k = 0u; k < slices; ++k )
	{
		const uint qTau = t_Extinction.Load( int4( int2( dtid.xy ), int( k ), 0 ) );
		const float tau = float( qTau ) * AVBOIT_INV_EXTINCTION_SCALE;
		T *= exp( -tau );
		u_Transmittance[ uint3( dtid.xy, k ) ] = T;
	}
}
