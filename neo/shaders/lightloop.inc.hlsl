// lightloop.inc.hlsl - the forward pass's light loop ( track F; unified under Wave 3 F7 around a single
// LL_EvaluateRecord call site ).
//
// It is the shader half of the light-list core in renderer/tr_frontend_lightlists.cpp and must agree with it bit
// for bit: LL_BinIndex is R_LightListBinIndex, LL_WordMask is R_LightListWordMask, the bin's .x and .y are the
// narrow and wide clustered ranges, and the pool is laid out as R_LightListPack writes it:
//
//   t_LightPool[ 0 ]            0: the record index of the sun, so the list loop can evaluate it on the Z-bin path
//   t_LightPool[ 1 .. 32 ]      the shared all-ones mask ( LLP_ZBIN_ALL: the pool was full )
//   a list-path surface         count words, one ascending record index each, from rpSurfLights.x
//   a Z-bin surface             words-per-surf words from rpSurfLights.x: bit r set when the model job listed record r
//
// The includer provides:
//   LL_SURFACE                                  the per-pixel surface data, everything hoisted out of the loop
//   float3 LL_EvaluateRecord( uint r, LL_SURFACE s )   one record at this pixel; EXACTLY zero where the light does not
//                                               reach ( the two paths then add the same terms in the same order )
//   StructuredBuffer<uint>  t_LightPool         t18
//   StructuredBuffer<uint4> t_LightBins         t19: per bin narrow, wide, fog-only range ( lo | hi << 16 ), 0
//   StructuredBuffer<uint>  t_LightTileBits     t20: tilesX * tilesY * wordsPerTile words, tile-major; bit i = record i
//   ll_tileSize, ll_tilesX, ll_wordsPerTile, ll_numBins ( uint ), ll_binScale ( float ): rpZBinParms, rpZBinScale.x
//   USE_WAVE_OPS                                1: the scalarized fetch ( SM 6.0 ); 0: each lane its own range
//
// Both loops shade exactly the ( light, surface ) pairs the model job listed, in ascending record order: the run is an
// ascending set, the Z-bin words and bits ascend, the sun ( record 0 ) comes first on both paths and the narrow class
// precedes the wide one. So the loops test no flag, no channel mask and no exclusion per candidate, and a surface whose
// path flips shades the same bits. The path is a per-draw constant: every branch on it is uniform. The includer samples
// with explicit gradients or levels only: SampleGrad, SampleLevel, SampleCmpLevelZero ( the Z-bin loop's trip count is
// not uniform, C5 ).

static const uint LLP_LIST = 0;									// lightListPath_t; anything else is the Z-bin loop
static const uint LL_POOL_SUN = 0;								// the pool word that always holds 0, the sun's record index

uint LL_BinIndex( float viewZ )									// R_LightListBinIndex, clamps included
{
	return ( uint )clamp( viewZ * ll_binScale, 0.0f, float( ll_numBins ) - 1.0f );
}

// the bits of word w whose record indices lie in [ lo, hi ]; a full word is a right shift by 31 - ( last - first ),
// never ( 1u << 32 ) - 1, which HLSL reads as 0 ( 03 )
uint LL_WordMask( uint w, uint lo, uint hi )
{
	const int first = max( int( lo ) - int( w * 32 ), 0 );
	const int last = min( int( hi ) - int( w * 32 ), 31 );
	if( first > last )
	{
		return 0;
	}
	return ( 0xFFFFFFFFu >> uint( 31 - ( last - first ) ) ) << uint( first );
}

// rpSurfLights: x = first, y = count, z = path ( asuint ). Wave 3 ( F7 ): unified state-machine outer loop feeding
// a single LL_EvaluateRecord( r, s ) call site across LLP_LIST, the sun ( record 0 ), narrow, and wide ranges,
// keeping all WaveActive* intrinsics strictly in wave-uniform control flow ( USE_WAVE_OPS 1 and 0 both supported ).
float3 LL_AccumulateLights( uint path, uint first, uint count, uint2 pixel, float viewZ, LL_SURFACE s )
{
	const bool isList = ( path == LLP_LIST );
	uint tileBase = 0u;
	uint2 binXY = uint2( 0x0000FFFFu, 0x0000FFFFu );
	uint phase = 0u;											// 0 = list run ( or sun on Z-bin ), 1 = narrow range, 2 = wide range, 3 = done
	uint listIdx = 0u;
	uint listCount = count;
	if( !isList )
	{
		const uint2 tile = pixel / ll_tileSize;
		tileBase = ( tile.y * ll_tilesX + tile.x ) * ll_wordsPerTile;
		const uint4 bin = t_LightBins[ LL_BinIndex( viewZ ) ];
		binXY = bin.xy;
		listCount = t_LightPool[ first ] & 1u;					// 1 when bit 0 of the surface's mask lists record 0 ( the sun )
		if( listCount == 0u )
		{
			phase = 1u;
		}
	}
	else if( listCount == 0u )
	{
		return float3( 0.0f, 0.0f, 0.0f );
	}

	uint w = 1u;												// next word in [ w, endW ]; w > endW signals "start next range"
	uint endW = 0u;
	uint curW = 0u;
	uint mine = 0u;
	uint wave = 0u;
	float3 lit = float3( 0.0f, 0.0f, 0.0f );

	[loop]
	for( ;; )
	{
		uint r = 0u;
		bool active = false;

		if( phase == 0u )
		{
			r = isList ? t_LightPool[ first + listIdx ] : 0u;
			active = true;
			listIdx++;
			if( listIdx >= listCount )
			{
				phase = isList ? 3u : 1u;
			}
		}
		else
		{
			// Strictly wave-uniform control flow for every WaveActive* under USE_WAVE_OPS 1:
			// phase, w, endW, curW, wave, and surfMask are all wave-uniform.
			while( wave == 0u )
			{
				if( w > endW )
				{
					if( phase >= 3u )
					{
						break;
					}
					const uint rangeBits = ( phase == 1u ) ? binXY.x : binXY.y;
					const uint lo = rangeBits & 0xFFFFu;
					const uint hi = rangeBits >> 16;
#if USE_WAVE_OPS
					const uint waveLo = WaveReadLaneFirst( WaveActiveMin( lo ) );
					const uint waveHi = WaveReadLaneFirst( WaveActiveMax( hi ) );
#else
					const uint waveLo = lo;
					const uint waveHi = hi;
#endif
					phase++;
					if( waveLo <= waveHi )
					{
						w = waveLo / 32u;
						endW = waveHi / 32u;
					}
					continue;
				}
				const uint surfMask = t_LightPool[ first + w ];
				curW = w;
				w++;
				if( surfMask != 0u )
				{
					// phase was incremented on range start: 2 = narrow ( binXY.x ), 3 = wide ( binXY.y )
					const uint rangeBits = ( phase == 2u ) ? binXY.x : binXY.y;
					const uint lo = rangeBits & 0xFFFFu;
					const uint hi = rangeBits >> 16;
					mine = t_LightTileBits[ tileBase + curW ] & LL_WordMask( curW, lo, hi ) & surfMask;
#if USE_WAVE_OPS
					wave = WaveReadLaneFirst( WaveActiveBitOr( mine ) );
#else
					wave = mine;
#endif
				}
				else
				{
					mine = 0u;
				}
			}
			if( wave == 0u )
			{
				break;
			}
			const uint bit = firstbitlow( wave );
			wave &= wave - 1u;
			r = curW * 32u + bit;
			active = ( ( mine & ( 1u << bit ) ) != 0u );
		}

		if( active )
		{
			lit += LL_EvaluateRecord( r, s );
		}
		if( isList && phase >= 3u )
		{
			break;
		}
	}
	return lit;
}

// r_showLightLists 1: the lights this pixel loops ( its own, not the wave's union ). Counted again here from the same
// tables instead of in the loops, so the view costs the loops nothing while it is off.
uint LL_CountLights( uint path, uint first, uint count, uint2 pixel, float viewZ )
{
	if( path == LLP_LIST )
	{
		return count;
	}
	const uint2 tile = pixel / ll_tileSize;
	const uint tileBase = ( tile.y * ll_tilesX + tile.x ) * ll_wordsPerTile;
	const uint4 bin = t_LightBins[ LL_BinIndex( viewZ ) ];
	uint num = t_LightPool[ first ] & 1u;
	for( uint range = 0; range < 2; ++range )
	{
		const uint bits = ( range == 0 ) ? bin.x : bin.y;
		const uint lo = bits & 0xFFFFu;
		const uint hi = bits >> 16;
		for( uint w = lo / 32; w <= hi / 32 && lo <= hi; ++w )
		{
			num += countbits( t_LightTileBits[ tileBase + w ] & LL_WordMask( w, lo, hi ) & t_LightPool[ first + w ] );
		}
	}
	return num;
}
