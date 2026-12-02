// raybake.inc.hlsl - WP-J33, the light grid by rays ( bakeLightGrids rays ): what the bake's programs share. The C++
// side of every struct and constant here is renderer/RenderWorld_lightgrid_rays.cpp; the two change together.
//
// A batch holds bc.probes probes. A probe's rays are ordered face texel by face texel, a texel's sub-rays together:
// ray r of a probe is texel r / ( sub * sub ), sub-ray r % ( sub * sub ); texel t is side t / ( F * F ), row
// ( t % ( F * F ) ) / F, column t % F, F the face size. The directions are MapXYSToDirection's
// ( RenderWorld_lightgrid.cpp ) at the sub-ray's point inside the texel, so a texel's centre ray is the direction
// CalculateLightGridPointJob gives that texel.

#include "vulkan.hlsli"

// the instance masks ( RenderWorld_lightgrid_rays.cpp, RB_MASK_* )
#define RB_MASK_OPAQUE		0x01	// visible, opaque
#define RB_MASK_ALPHA		0x02	// visible, alpha-tested ( non-opaque instances: the candidate loop decides )
#define RB_MASK_ADDITIVE	0x04	// a translucent surface whose stages only add ( non-opaque )
#define RB_MASK_CASTER		0x08	// casts shadows

#define RB_SHADE_STANDIN	0
#define RB_SHADE_DISTANCE	1
#define RB_SHADE_NOSHADOW	2

#define RB_TRACE_CULL		1		// bc.mode.y: the primary rays cull back faces

#define RB_LIGHT_SHADOWS	1		// bakeLight_t flags
#define RB_LIGHT_PARALLEL	2
#define RB_LIGHT_AMBIENT	4

#define RB_NO_HIT			0xFFFFFFFFu
#define RB_DISTANCE_SCALE	( 1.0 / 16.0 )	// RB_SHADE_DISTANCE's red: distances to a million units in a half float

// counters ( u_Counters )
#define RB_COUNT_PRIMARY	0
#define RB_COUNT_ADDITIVE	1
#define RB_COUNT_HITS		2
#define RB_COUNT_FRONT		3
#define RB_COUNT_SHADOW		4
#define RB_COUNTERS			8

struct bakeConstants_t
{
	uint4	batch;		// x face size F, y sub-rays a texel side, z probes in the batch, w rays a probe ( 6 F F sub sub )
	uint4	mode;		// x shade ( RB_SHADE_* ), y trace flags ( RB_TRACE_* ), z lights, w texels a probe ( 6 F F )
	float4	parms;		// x near plane ( > 0: rayCompare ), y the shadow ray's start offset, zw unused
};

struct bakeLight_t
{
	float4	originFlags;	// xyz the light's origin ( a parallel light's: far along its direction ), w asfloat( RB_LIGHT_* )
	float4	boundsMin;		// xyz its world bounds, w its radius ( the falloff's reach )
	float4	boundsMax;
	float4	color;			// rgb the light's colour at the bake's scale
};

cbuffer c_Bake : register( b0 VK_DESCRIPTOR_SET( 0 ) )
{
	bakeConstants_t bc;
};

// MapXYSToDirection at a point ( fx, fy ) of a face, in texels from the face's corner
float3 RB_FaceDirection( uint side, float fx, float fy, float faceSize )
{
	const float u = ( fx / faceSize ) * 2.0 - 1.0;
	const float v = -( ( fy / faceSize ) * 2.0 - 1.0 );

	float3 dir;
	if( side == 0 )
	{
		dir = float3( 1.0, v, -u );
	}
	else if( side == 1 )
	{
		dir = float3( -1.0, v, u );
	}
	else if( side == 2 )
	{
		dir = float3( u, 1.0, -v );
	}
	else if( side == 3 )
	{
		dir = float3( u, -1.0, v );
	}
	else if( side == 4 )
	{
		dir = float3( u, v, 1.0 );
	}
	else
	{
		dir = float3( -u, v, -1.0 );
	}
	return normalize( dir );
}

// the face's own axis: the direction of its centre
float3 RB_FaceAxis( uint side )
{
	const float3 axes[6] = { float3( 1, 0, 0 ), float3( -1, 0, 0 ), float3( 0, 1, 0 ), float3( 0, -1, 0 ), float3( 0, 0, 1 ), float3( 0, 0, -1 ) };
	return axes[side];
}

// ray r of a probe: its direction and its face
float3 RB_RayDirection( uint r, out uint side )
{
	const uint sub = bc.batch.y;
	const uint faceSize = bc.batch.x;
	const uint texel = r / ( sub * sub );
	const uint s = r - texel * ( sub * sub );
	side = texel / ( faceSize * faceSize );
	const uint t = texel - side * ( faceSize * faceSize );
	const uint y = t / faceSize;
	const uint x = t - y * faceSize;
	const uint sy = s / sub;
	const uint sx = s - sy * sub;
	const float fx = float( x ) + ( float( sx ) + 0.5 ) / float( sub );
	const float fy = float( y ) + ( float( sy ) + 0.5 ) / float( sub );
	return RB_FaceDirection( side, fx, fy, float( faceSize ) );
}

// the ray's start distance: 0, or where it crosses the capture's near plane ( rayCompare )
float RB_RayTMin( float3 dir, uint side )
{
	if( bc.parms.x <= 0.0 )
	{
		return 0.0;
	}
	return bc.parms.x / max( dot( dir, RB_FaceAxis( side ) ), 1e-4 );
}
