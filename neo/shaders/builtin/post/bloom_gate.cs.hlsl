// bloom_gate.cs.hlsl - WP-J21, the bloom's gate: the frame as the bloom may see it. The stages that pass the gate wrote
// their luminance into the glow mask in their own draws ( texture_color's and bink's USE_GLOW twins ); here each frame
// pixel keeps only what the mask vouches for, less the lit floor round it ( plan section 07, "The bloom's first pass" ):
//   F    the frame's luminance where the mask, widened over 3 x 3, is 0: the lit surfaces near an emitter
//   L0   the lit floor: the least F within 5 pixels ( 11 x 11 ); 0 where every pixel there is masked ( a wide panel )
//   m    1.002 x the mask's largest value over the pixel's 3 x 3 ( the widening covers the pixel TAA spreads a lamp by;
//        the factor lets a pure emitter's pixel through the mask's 16-bit rounding )
//   e    min( max( 0, L - L0 ), m ): the floor first, then the cap ( the order the model held steady )
//   est  R where e >= L, else R x e / L: the pixel's colour, its luminance cut to e
// The bloom's first pass ( bloom_down FIRST 3 and 4 ) then reads est in place of the frame, by today's rules.
// One group a tile of 16 x 16 view pixels. A tile with no mask within 8 pixels writes its flag 0 and nothing else: the
// first pass reads est only through a tile whose flag is 1, so what such a tile holds from an earlier frame is never
// read. The floor is per pixel over 11 x 11, the form the section's model measured.
//
// WP-J27, the sources' own blooms and the hot-pixel boost ( the owner, 2026-11-27 ):
//   slot   the mask's green is its red times 2^slot, the style slot of the source that drew it ( texture_color's twin ); a
//          pixel takes the slot of the mask's largest value over its 3 x 3, the pixel its cap came from. A ratio that is
//          not within 0.1 of a power of two in its log ( two slots blended ) is the view's slot ( review R2-F2 )
//   gain   est times the slot's strength ( a light's bloom_intensity; 1 for the view's slot )
//   boost  the alpha written beside est: how much brighter the pixel enters the transform ( the first pass's wide
//          source ), 2^( stops x s ), s rising smoothly from 0 at the threshold to 1 at the hot level in the log of
//          the pixel's exposed brightness; 1 where the slot has no boost. The core ( level 0 ) is not boosted. The same
//          at every distance: the size rule that faded it on emitters wide on screen made a lamp's glow strong far away
//          and gone up close, and the owner had it removed ( 2026-11-27 )
//   share  where the bloom tells sources apart ( params.y 1 ), each 4 x 4 block of the view gets the light of each slot
//          that will pass the threshold, boosted, summed ( a texel of level 1 ): bloom_share.cs.hlsl spreads it into
//          the shares the transform splits its source by
// STYLES 0 is the form for a view with no style of its own in it: every pixel is slot 0, no sums ( the slots' decode, their
// group-shared memory and the sums' barrier are compiled out ); STYLES 1 reads the slots

#include "vulkan.hlsli"

// *INDENT-OFF*
struct BloomGateConstants
{
	int4	rect;		// xy the view rectangle's origin in the frame, zw its size ( pixels )
	float4	params;		// x the cap's factor ( 1.002 ); y 1 = write the blocks' slot sums; z the hot level, w the threshold ( exposed, the bias divided out )
	float4	expo;		// x the exposure scale exp2( r_exposure + the main view's offset ), y the fallback adapted luminance ( 0.5, WP-J1; the first pass's E ); z 1 = expo.y holds constant adapted luminance; w 0
	float4	slotGain;	// each slot's strength
	float4	slotBoost;	// each slot's boost in stops ( 0: none )
	int4	glowRect;		// Wave 5B (M7): inclusive view-relative [x1, y1, x2, y2] of emitting stages
	float4	weaponDepth;	// F4: x weapon depth bound, y sign (0 = depth unavailable), zw unused
};
VK_PUSH_CONSTANT ConstantBuffer<BloomGateConstants> g_Gate : register( b0 );

Texture2D t_Frame : register( t0 );
Texture2D t_Mask : register( t1 );
Buffer<uint> t_Exposure : register( t2 );
Texture2D<float> t_Depth : register( t3 );
VK_IMAGE_FORMAT( "rgba16f" ) RWTexture2D<float4> u_Gated : register( u0 );
VK_IMAGE_FORMAT( "r32ui" ) RWTexture2D<uint> u_Flags : register( u1 );
VK_IMAGE_FORMAT( "rgba32f" ) RWTexture2D<float4> u_Share : register( u2 );
// *INDENT-ON*

#define GATE_TILE 16
#define GATE_APRON 8
#define GATE_REGION 32		// the tile and its apron on either side
#define GATE_MASK_DIM 28	// [2..29]
#define GATE_F_DIM 26		// [3..28]
#define GATE_CORE_DIM 18	// [7..24]
#define GATE_BLOCK 4		// a block of the share sums: a texel of level 1
#define GATE_SLOTS 4		// BLOOM_STYLE_SLOTS

static const float GATE_NO_FLOOR = 65504.0;

// WP-EMISSIVE (SFX-D3): SoA per-channel RGB floor arrays (16,244 B STYLES 0 / 19,588 B STYLES 1 < 32,768 B LDS)
groupshared float s_Mask[GATE_MASK_DIM][GATE_MASK_DIM];		// [y-2][x-2], the mask over [2..29]^2
groupshared float s_F[3][GATE_F_DIM][GATE_F_DIM];			// RGB floor over [3..28]^2 ( GATE_NO_FLOOR where masked )
groupshared float s_RowMin[3][GATE_F_DIM][GATE_TILE];		// RGB floor's least over +- 5 along x, rows [3..28], for the tile's columns
#if STYLES
groupshared uint s_Slot[GATE_CORE_DIM][GATE_CORE_DIM];		// the slot each mask value was drawn with over [7..24]^2
groupshared float s_W[GATE_TILE * GATE_TILE];				// each pixel's light into the shares
groupshared uint s_WSlot[GATE_TILE * GATE_TILE];			// and its slot
#endif
groupshared uint s_Found;

// the frame's value made finite: a NaN or a negative to 0, an infinity to the largest half float ( the first pass
// scrubs again to its ceiling )
float3 GateScrub( float3 v )
{
	return float3( ( asuint( v.r ) <= 0x7F800000u ) ? min( v.r, 65504.0 ) : 0.0,
				   ( asuint( v.g ) <= 0x7F800000u ) ? min( v.g, 65504.0 ) : 0.0,
				   ( asuint( v.b ) <= 0x7F800000u ) ? min( v.b, 65504.0 ) : 0.0 );
}

// a view-relative pixel, held to the view rectangle as the first pass holds its footprint, in the frame's pixels
int3 GatePixel( int2 q )
{
	return int3( g_Gate.rect.xy + clamp( q, int2( 0, 0 ), g_Gate.rect.zw - int2( 1, 1 ) ), 0 );
}

// the slot a mask texel was drawn with: log2( green / red ) where it is within 0.1 of a whole slot; 0 where there is no mask,
// no green, a value that is not finite or a blend of two slots
uint GateSlot( float2 mask )
{
	if( !( mask.x > 0.0 ) || !( mask.y > 0.0 ) )
	{
		return 0u;
	}
	const float l = log2( mask.y / mask.x );
	const float s = round( l );
	return ( abs( l - s ) < 0.1 && s >= 1.0 && s <= ( float )( GATE_SLOTS - 1 ) ) ? ( uint )s : 0u;
}

float GateSlotValue( float4 v, uint slot )
{
	return ( slot == 0u ) ? v.x : ( slot == 1u ) ? v.y : ( slot == 2u ) ? v.z : v.w;
}

[numthreads( GATE_TILE, GATE_TILE, 1 )]
void main( uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID )
{
	const uint tid = gtid.y * GATE_TILE + gtid.x;
	const int2 tileOrigin = int2( gid.xy ) * GATE_TILE;
#if STYLES
	const bool shares = g_Gate.params.y > 0.5;
#endif
	// Wave 5B (M7): if Step 1a's clamped [tileOrigin - 1, tileOrigin + 16] region does not intersect glowRect,
	// no mask texel affecting this tile was drawn -> emit empty flag / share blocks and skip LDS + mask reads
	const int2 maxView = max( g_Gate.rect.zw - int2( 1, 1 ), int2( 0, 0 ) );
	const int2 step1aMin = clamp( tileOrigin - int2( 1, 1 ), int2( 0, 0 ), maxView );
	const int2 step1aMax = clamp( tileOrigin + int2( GATE_TILE, GATE_TILE ), int2( 0, 0 ), maxView );
	if( g_Gate.glowRect.x > g_Gate.glowRect.z || g_Gate.glowRect.y > g_Gate.glowRect.w
		|| step1aMax.x < g_Gate.glowRect.x || step1aMin.x > g_Gate.glowRect.z
		|| step1aMax.y < g_Gate.glowRect.y || step1aMin.y > g_Gate.glowRect.w )
	{
		if( tid == 0u )
		{
			u_Flags[ gid.xy ] = 0u;
		}
#if STYLES
		if( shares && tid < ( GATE_TILE / GATE_BLOCK ) * ( GATE_TILE / GATE_BLOCK ) )
		{
			const int2 block = ( tileOrigin / GATE_BLOCK ) + int2( tid % ( GATE_TILE / GATE_BLOCK ), tid / ( GATE_TILE / GATE_BLOCK ) );
			uint sw, sh;
			u_Share.GetDimensions( sw, sh );
			if( all( uint2( block ) < uint2( sw, sh ) ) )
			{
				u_Share[ uint2( block ) ] = float4( 0.0, 0.0, 0.0, 0.0 );
			}
		}
#endif
		return;
	}
	if( tid == 0u )
	{
		s_Found = 0u;
	}
	GroupMemoryBarrierWithGroupSync();

	// 1a. load the 18x18 core [7..24]^2 and check whether any mask pixel affecting the 16x16 tile is lit
	uint found = 0u;
	for( uint k = tid; k < GATE_CORE_DIM * GATE_CORE_DIM; k += GATE_TILE * GATE_TILE )
	{
		const int rx = ( int )( k % GATE_CORE_DIM ) + 7;
		const int ry = ( int )( k / GATE_CORE_DIM ) + 7;
		const float2 m = t_Mask.Load( GatePixel( tileOrigin + int2( rx, ry ) - GATE_APRON ) ).rg;
		s_Mask[ry - 2][rx - 2] = m.x;
#if STYLES
		s_Slot[ry - 7][rx - 7] = GateSlot( m );
#endif
		found |= ( m.x > 0.0 ) ? 1u : 0u;
	}
	if( found != 0u )
	{
		InterlockedOr( s_Found, 1u );
	}
	GroupMemoryBarrierWithGroupSync();
	if( s_Found == 0u )
	{
		if( tid == 0u )
		{
			u_Flags[ gid.xy ] = 0u;
		}
#if STYLES
		// WP-J27: the tile's blocks hold no light ( the share pass reads every block of the view )
		if( shares && tid < ( GATE_TILE / GATE_BLOCK ) * ( GATE_TILE / GATE_BLOCK ) )
		{
			const int2 block = ( tileOrigin / GATE_BLOCK ) + int2( tid % ( GATE_TILE / GATE_BLOCK ), tid / ( GATE_TILE / GATE_BLOCK ) );
			uint sw, sh;
			u_Share.GetDimensions( sw, sh );
			if( all( uint2( block ) < uint2( sw, sh ) ) )		// review R2-N1: the last tiles' blocks beyond the texture
			{
				u_Share[ uint2( block ) ] = float4( 0.0, 0.0, 0.0, 0.0 );
			}
		}
#endif
		return;
	}
	if( tid == 0u )
	{
		u_Flags[ gid.xy ] = 1u;
	}

	// 1b. remaining mask apron [2..29]^2 \ [7..24]^2 ( 460 texels, .r only ) needed by Step 2's 3x3 widening
	for( uint k = tid; k < 460u; k += GATE_TILE * GATE_TILE )
	{
		int rx, ry;
		if( k < 280u )
		{
			const uint r = k / 28u;
			ry = ( int )( ( r < 5u ) ? ( r + 2u ) : ( r + 20u ) );
			rx = ( int )( k % 28u ) + 2;
		}
		else
		{
			const uint m = k - 280u;
			const uint col = m % 10u;
			ry = ( int )( m / 10u ) + 7;
			rx = ( int )( ( col < 5u ) ? ( col + 2u ) : ( col + 20u ) );
		}
		s_Mask[ry - 2][rx - 2] = t_Mask.Load( GatePixel( tileOrigin + int2( rx, ry ) - GATE_APRON ) ).r;
	}
	GroupMemoryBarrierWithGroupSync();

	// 2. RGB floor F over [3..28]^2 ( 26 x 26 ): skip frame load when widened mask > 0
	for( uint k = tid; k < GATE_F_DIM * GATE_F_DIM; k += GATE_TILE * GATE_TILE )
	{
		const int rx = ( int )( k % GATE_F_DIM ) + 3;
		const int ry = ( int )( k / GATE_F_DIM ) + 3;
		float wide = 0.0;
		[unroll]
		for( int dy = -1; dy <= 1; dy++ )
		{
			[unroll]
			for( int dx = -1; dx <= 1; dx++ )
			{
				wide = max( wide, s_Mask[ry + dy - 2][rx + dx - 2] );
			}
		}
		float3 fVal = float3( GATE_NO_FLOOR, GATE_NO_FLOOR, GATE_NO_FLOOR );
		if( !( wide > 0.0 ) )
		{
			fVal = GateScrub( t_Frame.Load( GatePixel( tileOrigin + int2( rx, ry ) - GATE_APRON ) ).rgb );
		}
		s_F[0][ry - 3][rx - 3] = fVal.r;
		s_F[1][ry - 3][rx - 3] = fVal.g;
		s_F[2][ry - 3][rx - 3] = fVal.b;
	}
	GroupMemoryBarrierWithGroupSync();

	// 3. the least F per RGB channel over +- 5 along x, rows 3 to 28 ( the tile +- 5 ), the tile's sixteen columns
	for( uint k = tid; k < GATE_F_DIM * GATE_TILE; k += GATE_TILE * GATE_TILE )
	{
		const int cx = ( int )( k % GATE_TILE );
		const int ry = ( int )( k / GATE_TILE ) + 3;
		float3 v = float3( GATE_NO_FLOOR, GATE_NO_FLOOR, GATE_NO_FLOOR );
		[unroll]
		for( int dx = -5; dx <= 5; dx++ )
		{
			v.r = min( v.r, s_F[0][ry - 3][cx + 5 + dx] );
			v.g = min( v.g, s_F[1][ry - 3][cx + 5 + dx] );
			v.b = min( v.b, s_F[2][ry - 3][cx + 5 + dx] );
		}
		s_RowMin[0][ry - 3][cx] = v.r;
		s_RowMin[1][ry - 3][cx] = v.g;
		s_RowMin[2][ry - 3][cx] = v.b;
	}
	GroupMemoryBarrierWithGroupSync();

	// 4. this thread's pixel: compute 3x3 wide mask (and slot) first; unmasked pixels fast-out (0,0,0,1)
	const int2 own = int2( gtid.xy );
	const int2 p = tileOrigin + own;
	const bool inside = all( p < g_Gate.rect.zw );
	float weight = 0.0;
	uint slot = 0u;
	if( inside )
	{
		bool isWeapon = false;
		if( g_Gate.weaponDepth.y != 0.0 )
		{
			const float devZ = t_Depth.Load( int3( g_Gate.rect.xy + p, 0 ) );
			isWeapon = ( devZ * g_Gate.weaponDepth.y > g_Gate.weaponDepth.x );
		}
		float wide = 0.0;
		if( isWeapon )
		{
			// F4: do not dilate 3x3 world emitter masks onto weapon silhouette pixels; keep only the pixel's own mask
			wide = s_Mask[own.y + 6][own.x + 6];
#if STYLES
			slot = s_Slot[own.y + 1][own.x + 1];
#endif
		}
		else
		{
			[unroll]
			for( int wy = -1; wy <= 1; wy++ )
			{
				[unroll]
				for( int wx = -1; wx <= 1; wx++ )
				{
					const float mv = s_Mask[own.y + 6 + wy][own.x + 6 + wx];
#if STYLES
					if( mv > wide )
					{
						wide = mv;
						slot = s_Slot[own.y + 1 + wy][own.x + 1 + wx];
					}
#else
					wide = max( wide, mv );
#endif
				}
			}
		}
		if( wide > 0.0 )
		{
			// WP-EMISSIVE (SFX-D3 / P1-2): per-channel RGB floor & exact convex-envelope alpha solution
			float3 floorRGB = float3( GATE_NO_FLOOR, GATE_NO_FLOOR, GATE_NO_FLOOR );
			[unroll]
			for( int dy = -5; dy <= 5; dy++ )
			{
				floorRGB.r = min( floorRGB.r, s_RowMin[0][own.y + 5 + dy][own.x] );
				floorRGB.g = min( floorRGB.g, s_RowMin[1][own.y + 5 + dy][own.x] );
				floorRGB.b = min( floorRGB.b, s_RowMin[2][own.y + 5 + dy][own.x] );
			}
			floorRGB.r = ( floorRGB.r >= GATE_NO_FLOOR ) ? 0.0 : floorRGB.r;
			floorRGB.g = ( floorRGB.g >= GATE_NO_FLOOR ) ? 0.0 : floorRGB.g;
			floorRGB.b = ( floorRGB.b >= GATE_NO_FLOOR ) ? 0.0 : floorRGB.b;

			const float ownMask = s_Mask[own.y + 6][own.x + 6];
			const float3 R = GateScrub( t_Frame.Load( int3( g_Gate.rect.xy + p, 0 ) ).rgb );
			const float targetPeak = min( max( R.r, max( R.g, R.b ) ), g_Gate.params.x * ownMask );
			float3 diff = max( R - floorRGB, 0.0 );
			float pDiff = max( diff.r, max( diff.g, diff.b ) );
			if( ownMask > 0.0 && pDiff < targetPeak )
			{
				const float3 req = max( R - targetPeak, 0.0 ) / max( floorRGB, 1e-6 );
				const float alpha = saturate( max( req.r, max( req.g, req.b ) ) );
				diff = max( R - alpha * floorRGB, 0.0 );
				pDiff = max( diff.r, max( diff.g, diff.b ) );
			}
			const float m = g_Gate.params.x * wide;
			float3 est = ( pDiff <= m ) ? diff : diff * ( m / max( pDiff, 1e-30 ) );

			// WP-J27: the slot's strength, then its boost from the pixel's exposed brightness ( its largest channel times E, the
			// first pass's measure ) against the threshold and the hot level
			est *= GateSlotValue( g_Gate.slotGain, slot );
			const float stops = GateSlotValue( g_Gate.slotBoost, slot );
			float boost = 1.0;
#if STYLES
			const bool measure = true;		// the sums want every pixel's light above the threshold
#else
			const bool measure = stops > 0.0;
#endif
			if( measure )
			{
				float adapted = ( g_Gate.expo.z > 0.0 ) ? g_Gate.expo.y : asfloat( t_Exposure[0] );
				if( !( adapted > 0.0 ) )
				{
					adapted = g_Gate.expo.y;
				}
				const float E = min( g_Gate.expo.x / max( adapted, 0.0001 ), 1.0e9 );
				const float B = max( est.r, max( est.g, est.b ) ) * E;
				const float T = g_Gate.params.w;
				if( stops > 0.0 && B > T )
				{
					float s = saturate( log2( B / T ) / log2( g_Gate.params.z / T ) );
					s = s * s * ( 3.0 - 2.0 * s );
					boost = exp2( stops * s );
				}
				weight = max( 0.0, B - T ) * boost;
			}
			u_Gated[ uint2( g_Gate.rect.xy + p ) ] = float4( est, boost );
		}
		else
		{
			u_Gated[ uint2( g_Gate.rect.xy + p ) ] = float4( 0.0, 0.0, 0.0, 1.0 );
		}
	}

#if STYLES
	// 5. ( WP-J27 ) each block's light by slot: sixteen threads, one a block ( the barrier outside the branch )
	s_W[tid] = weight;
	s_WSlot[tid] = slot;
	GroupMemoryBarrierWithGroupSync();
	if( shares )
	{
		if( tid < ( GATE_TILE / GATE_BLOCK ) * ( GATE_TILE / GATE_BLOCK ) )
		{
			const uint bx = tid % ( GATE_TILE / GATE_BLOCK );
			const uint by = tid / ( GATE_TILE / GATE_BLOCK );
			float4 sum = float4( 0.0, 0.0, 0.0, 0.0 );
			[unroll]
			for( uint y = 0; y < GATE_BLOCK; y++ )
			{
				[unroll]
				for( uint x = 0; x < GATE_BLOCK; x++ )
				{
					const uint i = ( by * GATE_BLOCK + y ) * GATE_TILE + bx * GATE_BLOCK + x;
					const float w = s_W[i];
					const uint sl = s_WSlot[i];
					sum += float4( sl == 0u ? w : 0.0, sl == 1u ? w : 0.0, sl == 2u ? w : 0.0, sl == 3u ? w : 0.0 );
				}
			}
			const uint2 block = uint2( ( tileOrigin / GATE_BLOCK ) + int2( bx, by ) );
			uint sw, sh;
			u_Share.GetDimensions( sw, sh );
			if( all( block < uint2( sw, sh ) ) )		// review R2-N1
			{
				u_Share[ block ] = sum;		// RGBA32F: a block of boosted lamps does not saturate ( review R2-N2 )
			}
		}
	}
#endif
}
