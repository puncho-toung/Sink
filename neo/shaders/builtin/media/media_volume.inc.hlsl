// media_volume.inc.hlsl - a view's placed volume ( track M, WP-M1b ): the GPU entry of renderer/MediaVolume.h
// ( mediaGpuVolume_t, lane for lane ). Like the layer core it includes only the core, reads no resource and knows no
// renderer: the caller binds the view's volumes and layers ( mediaView_t ) and passes them in.

#ifndef MEDIA_VOLUME_INC_HLSL
#define MEDIA_VOLUME_INC_HLSL

#include "builtin/media/media_layers.inc.hlsl"

struct mediaGpuVolume_t		// 96 bytes
{
	float4 frame[3];		// coordinate i of the volume frame of a relative point p: dot( frame[i].xyz, p ) + frame[i].w
	float4 sphere;			// the padded bounds' sphere: xyz its centre in the relative frame, w its radius
	float4 cut;				// review S2 ( B5, B9 ): x the height in its frame up to which it takes a placement's fog away as a winner ( the CPU's,
							// the max over its layers ); yzw 0. Was sigma, which no kernel read
	float2 info;			// x the first layer, y the layer count
	uint2 winners;			// WP-B1: the innermost rule's mask of the volumes that win over this one ( the CPU's info.zw, written as bits ).
							// Review L-5: read as uint, never through a float lane, where a mask of low bits is a denormal and a load or move
							// that flushes it ( allowed in DXIL ) would lose the winners
};

// M1c: an element ( a kind of matter ) of the view's element table; a layer's info.x indexes it
struct mediaGpuElement_t	// 32 bytes
{
	float4 sigma;			// rgb sigma_s, a sigma_t at full density, per unit
	float4 phase;			// x g ( not read yet ), yzw 0
};

// review L-19's MediaVolumeCutTop is the CPU's now ( mediaGpuVolume_t::cut, review S2 B5 and B9 )

// a point of the view's relative frame in the volume's frame
float3 MediaVolumeFrame( mediaGpuVolume_t v, float3 p )
{
	return float3( dot( v.frame[0].xyz, p ) + v.frame[0].w, dot( v.frame[1].xyz, p ) + v.frame[1].w, dot( v.frame[2].xyz, p ) + v.frame[2].w );
}

#endif // MEDIA_VOLUME_INC_HLSL
