/*
* Copyright (c) 2014-2021, NVIDIA CORPORATION. All rights reserved.
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in
* all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
* FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
* DEALINGS IN THE SOFTWARE.
*/

#pragma pack_matrix(row_major)

#include "vulkan.hlsli"
#include "tonemapping_cb.h"
// ---- TRACK G: the bloom chain's clamped fetch and B-spline, for the BLOOM variant ----
#if defined( BLOOM )
#include "bloom.inc.hlsl"
#endif
// ---- END TRACK G ----

// *INDENT-OFF*
#if SOURCE_ARRAY
Texture2DArray t_Source : register(t0);
#else
Texture2D t_Source : register(t0);
#endif
Buffer<uint> t_Exposure : register(t1);

// ---- TRACK J ( WP-J3 ): in FINISH t2 is a 3D slot ( track K's table ), bound to a 1 x 1 x 1 placeholder and never
// read: the 2D colour-strip hook below is compiled out there ----
#if defined( FINISH ) || defined( LUT )	// TRACK K ( WP-K1 ): in LUT t2 is the map's 32^3 colour table
Texture3D t_ColorLUT : register( t2 );
#else
Texture2D t_ColorLUT : register(t2);
#endif
// ---- END TRACK J ----
SamplerState s_ColorLUTSampler : register(s0);
// ---- TRACK G: the bloom level the mix reads, for the BLOOM variant ----
#if defined( BLOOM )
Texture2D t_Bloom : register( t3 );
#endif
// ---- END TRACK G ----

#if USE_PUSH_CONSTANTS
VK_PUSH_CONSTANT ConstantBuffer<ToneMappingConstants> g_ToneMapping : register( b0 );
#else
cbuffer c_ToneMapping : register( b0 )
{
    ToneMappingConstants g_ToneMapping;
};
#endif
// *INDENT-ON*

float3 ACESFilm( float3 x )
{
	float a = 2.51;
	float b = 0.03;
	float c = 2.43;
	float d = 0.59;
	float e = 0.14;
	return saturate( ( x * ( a * x + b ) ) / ( x * ( c * x + d ) + e ) );
}

float Luminance( float3 color )
{
	return 0.2126 * color.r + 0.7152 * color.g + 0.0722 * color.b;
}

// Exact IEC 61966-2-1 piecewise sRGB encoding (matches texture linearize toe without pow(1/2.2) shadow lift).
float3 TonemapLinearToSRGB( float3 c )
{
	c = saturate( c );
	const float3 lo = c * 12.92;
	const float3 hi = 1.055 * pow( max( c, 1e-10 ), 1.0 / 2.4 ) - 0.055;
	return lerp( lo, hi, step( 0.0031308, c ) );
}

// Troy Sobotka / Benjamin Wrensch analytical 16.5-EV AgX with optional Doom Punchy CDL look.
float3 TonemapAgX( float3 hdr, float gain, bool punchy, float power, float sat )
{
	static const float3x3 AGX_INSET_MAT = float3x3(
		0.842479062253094,  0.0784335999999992, 0.0792237451477643,
		0.0423282422610123, 0.878468636469772,  0.0791661274605434,
		0.0423756549057051, 0.0784336,          0.879142973793104 );
	static const float3x3 AGX_OUTSET_MAT = float3x3(
		 1.19687900512017,   -0.0980208811401368, -0.0990297440797205,
		-0.0528968517574562,  1.15190312990417,   -0.0989611768448433,
		-0.0529716355144438, -0.0980434501171241,  1.15107367264116 );

	const float minEv = -12.47393;
	const float maxEv = 4.026069;
	float3 v = mul( AGX_INSET_MAT, max( hdr * gain, 0.0 ) );
	v = clamp( log2( max( v, 1e-10 ) ), minEv, maxEv );
	const float3 x = ( v - minEv ) * ( 1.0 / ( maxEv - minEv ) );
	const float3 x2 = x * x;
	const float3 x4 = x2 * x2;
	v = saturate( 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232 );

	if( punchy )
	{
		v = pow( max( v, 1e-10 ), power ) * step( 1e-7, v );
		const float luma = Luminance( v );
		v = saturate( luma + sat * ( v - luma ) );
	}

	const float3 outEncoded = saturate( mul( AGX_OUTSET_MAT, v ) );
	const float3 outLinear = pow( max( outEncoded, 1e-10 ), 2.2 ) * step( 1e-7, outEncoded );
	return TonemapLinearToSRGB( outLinear );
}

// Stephen Hill real-time ACES 1.0 (sRGB -> AP1 inset, RRT+ODT rational fit, AP1 -> sRGB outset).
float3 TonemapACES10( float3 hdr, float gain )
{
	static const float3x3 ACES_INPUT_MAT = float3x3(
		0.59719, 0.35458, 0.04823,
		0.07600, 0.90834, 0.01566,
		0.02840, 0.13383, 0.83777 );
	static const float3x3 ACES_OUTPUT_MAT = float3x3(
		 1.60475, -0.53108, -0.07367,
		-0.10208,  1.10813, -0.00605,
		-0.00327, -0.07276,  1.07602 );

	const float3 v = mul( ACES_INPUT_MAT, max( hdr * gain, 0.0 ) );
	const float3 a = v * ( v + 0.0245786 ) - 0.000090537;
	const float3 b = v * ( 0.983729 * v + 0.4329510 ) + 0.238081;
	return TonemapLinearToSRGB( mul( ACES_OUTPUT_MAT, a / b ) );
}

// Uchimura 2017 (Gran Turismo) parametric curve + Frostbite-style highlight desaturation crosstalk.
float TonemapUchimuraScalar( float x )
{
	const float P = 1.0;
	const float a = 1.0;
	const float m = 0.22;
	const float l = 0.4;
	const float c = 1.33;
	const float l0 = ( ( P - m ) * l ) / a;
	const float S0 = m + l0;
	const float S1 = m + a * l0;
	const float C2 = ( a * P ) / ( P - S1 );
	const float CP = -C2 / P;

	const float w0 = 1.0 - smoothstep( 0.0, m, x );
	const float w2 = step( m + l0, x );
	const float w1 = 1.0 - w0 - w2;
	const float T = m * pow( max( x / m, 1e-10 ), c ) * step( 1e-7, x );
	const float L = m + a * ( x - m );
	const float S = P - ( P - S1 ) * exp( CP * ( x - S0 ) );
	return saturate( T * w0 + L * w1 + S * w2 );
}

float3 TonemapUchimuraGT( float3 hdr, float gain )
{
	const float3 c = max( hdr * gain, 0.0 );
	const float peak = max( c.r, max( c.g, c.b ) );
	const float mappedPeak = TonemapUchimuraScalar( peak );
	const float desat = saturate( ( peak - 0.8 ) / ( peak + 3.5 ) ) * 0.75;
	const float3 perChan = float3(
		TonemapUchimuraScalar( c.r ),
		TonemapUchimuraScalar( c.g ),
		TonemapUchimuraScalar( c.b ) );
	return TonemapLinearToSRGB( lerp( perChan, mappedPeak.xxx, desat ) );
}

float3 ConvertToLDR( float3 color )
{
	float srcLuminance = Luminance( color );

	if( srcLuminance <= 0 )
	{
		return 0;
	}

	float adaptedLuminance;
	if( g_ToneMapping.minAdaptedLuminance == g_ToneMapping.maxAdaptedLuminance )
	{
		adaptedLuminance = g_ToneMapping.minAdaptedLuminance;
	}
	else
	{
		adaptedLuminance = asfloat( t_Exposure[0] );
		if( adaptedLuminance <= 0 )
		{
			adaptedLuminance = g_ToneMapping.minAdaptedLuminance;
		}
	}

	float scaledLuminance = g_ToneMapping.exposureScale * srcLuminance / adaptedLuminance;
	float mappedLuminance = ( scaledLuminance * ( 1 + scaledLuminance * g_ToneMapping.whitePointInvSquared ) ) / ( 1 + scaledLuminance );

	return color * ( mappedLuminance / srcLuminance );
}

#if !defined( FINISH ) && !defined( LUT )	// TRACK J ( WP-J3 ): FINISH has no 2D colour strip; TRACK K ( WP-K1 ): nor has LUT
float3 ApplyColorLUT( float3 color )
{
	const float size = g_ToneMapping.colorLUTTextureSize.y;

	color = saturate( color );

	float r = color.r * ( size - 1 ) + 0.5;
	float g = color.g * ( size - 1 ) + 0.5;

	float b = color.b * ( size - 1 );

	float2 uv1 = float2( ( floor( b ) + 0 ) * size + r, g ) * g_ToneMapping.colorLUTTextureSizeInv.xy;
	float2 uv2 = float2( ( floor( b ) + 1 ) * size + r, g ) * g_ToneMapping.colorLUTTextureSizeInv.xy;

	float3 c1 = t_ColorLUT.SampleLevel( s_ColorLUTSampler, uv1, 0 ).rgb;
	float3 c2 = t_ColorLUT.SampleLevel( s_ColorLUTSampler, uv2, 0 ).rgb;

	return lerp( c1, c2, frac( b ) );
}
#endif

// ---- TRACK K ( WP-K1 ): the map's colour table, one trilinear tap of a display colour into the 32^3 texture at t2. The
// index's scale and offset ( 31 / 32 and 0.5 / 32: cell centres ) come in colorLUTTextureSize, the debug strip's switch
// in colorLUTTextureSizeInv.x and the view's corner in the target in viewOrigin; these lanes are free in the LUT programs
// ( the 2D strip hook is compiled out ), so the constants do not grow ----
#if defined( LUT )
float3 LutTap( float3 rgb )
{
	return t_ColorLUT.SampleLevel( s_ColorLUTSampler, saturate( rgb ) * g_ToneMapping.colorLUTTextureSize.x + g_ToneMapping.colorLUTTextureSize.y, 0 ).rgb;
}

// r_lutDebug: true in the view's corner of 1024 x 32 pixels, one a cell of the neutral strip ( red within a square,
// green down, blue square by square ), with cell set to that cell's colour; r_lutDebug 2 ( greyRamp ): the greys 0 to 255
// instead, 4 pixels each across the corner, through the same filtered tap ( review K-a: the editor's grey guard on hardware )
bool LutStripCell( float2 pixel, bool greyRamp, out float3 cell )
{
	const int2 p = int2( pixel ) - int2( g_ToneMapping.viewOrigin );
	cell = float3( 0.0, 0.0, 0.0 );
	if( p.x < 0 || p.y < 0 || p.x >= 1024 || p.y >= 32 )
	{
		return false;
	}
	cell = greyRamp ? ( float( p.x >> 2 ) * ( 1.0 / 255.0 ) ).xxx : float3( p.x & 31, p.y, p.x >> 5 ) * ( 1.0 / 31.0 );
	return true;
}
#endif
// ---- END TRACK K ----

// ---- TRACK J ( WP-J3 ): FINISH, the end of the tonemap after the gamma: today's tone response as measured, exact at
// every 8-bit code and continuous between codes, then a luminance grain, then an 8-bit dither that keeps every mean
// and keeps pure black and white. The grain and the dither are the main view's alone: the C++ sends 0 for both in the
// other views FINISH draws ( TonemapPass::FinishWantedForView ). The design: plans/renderer-upgrade/picture-2026-11-25/
// sections/05-post.md ( "Film grain: faster and better looking" ); the response's curves: the measurement below ----
#if defined( FINISH )
// pcg4d ( Jarzynski and Olano, "Hash Functions for GPU Rendering", JCGT 9.3, 2020 ): four 32-bit words from four
uint4 FinishHash( uint4 v )
{
	v = v * 1664525u + 1013904223u;
	v.x += v.y * v.w;
	v.y += v.z * v.x;
	v.z += v.x * v.y;
	v.w += v.y * v.z;
	v ^= v >> 16u;
	v.x += v.y * v.w;
	v.y += v.z * v.x;
	v.z += v.x * v.y;
	v.w += v.y * v.z;
	return v;
}

// a word's two 16-bit halves as uniform values on ( 0, 1 ), each at the centre of its 1 / 65536 step: each has the
// mean 0.5, so x + y - 1 is a triangular value on ( -1, 1 ) with the mean 0
float2 FinishHalves( uint w )
{
	return ( float2( w & 0xFFFFu, w >> 16u ) + 0.5 ) * ( 1.0 / 65536.0 );
}

// Today's response: the filmic pass of before ( postprocess.ps.hlsl's DitheringPass ) read the 8-bit code the tonemap
// stored and wrote floor( 16 c + n ) / 15 with n from its blue-noise tile, a 16-level speckle. These curves are that
// pass as MEASURED on 2026-11-28, not the design's formula ( whose ideal triangular noise misses today's pass by up to
// 0.13 code in the mean code and 0.37 in the light ): the WP-J1 build, with a scratch patch filling the frame with one
// code, drew each code 0 ... 255 through the pass, and the stored field was averaged over whole noise tiles in two
// placements ( plans/renderer-upgrade/ja-2026-11-28/j3-measured-response.csv,
// tools/j3_measure.sh, logs/measure2-052345.txt ). Form 1, by light: the value that sends the field's mean light,
// ( mean of ( code / 255 )^2.2 )^( 1 / 2.2 ). Form 2, by code: the field's mean stored code. One entry a code ( x the
// value, y the step to the next code's ), read once a channel from the chosen form's table and interpolated linearly at
// 255 c: today's pass exactly at every integer code and continuous between codes, so a smooth gradient stays smooth
// for the dither; 0 stays 0 and 1 stays 1. Printed from the CSV by plans/renderer-upgrade/ja-2026-11-28/tools/
// j3_response_table.py ( --check compares them with this file )
static const float2 FINISH_BY_LIGHT[256] =
{
	float2( 0.0, 0.00536110206 ), float2( 0.00536110206, 0.00198549032 ), float2( 0.00734659238, 0.00379552925 ), float2( 0.0111421216, 0.00265376456 ),
	float2( 0.0137958862, 0.00340663455 ), float2( 0.0172025207, 0.00274241343 ), float2( 0.0199449342, 0.00321202353 ), float2( 0.0231569577, 0.00274981558 ),
	float2( 0.0259067733, 0.00308920629 ), float2( 0.0289959796, 0.00273717567 ), float2( 0.0317331553, 0.00300188363 ), float2( 0.0347350389, 0.00271879137 ),
	float2( 0.0374538302, 0.00293514132 ), float2( 0.0403889716, 0.00269909203 ), float2( 0.0430880636, 0.00288163871 ), float2( 0.0459697023, 0.00267963484 ),
	float2( 0.0486493371, 0.00309389457 ), float2( 0.0517432317, 0.00288638473 ), float2( 0.0546296164, 0.00344447047 ), float2( 0.0580740869, 0.0032151863 ),
	float2( 0.0612892732, 0.00366207212 ), float2( 0.0649513453, 0.00342962891 ), float2( 0.0683809742, 0.00379575044 ), float2( 0.0721767247, 0.00383306295 ),
	float2( 0.0760097876, 0.00361406058 ), float2( 0.0796238482, 0.00389748067 ), float2( 0.0835213289, 0.00369057059 ), float2( 0.0872118995, 0.00393529236 ),
	float2( 0.0911471918, 0.00394207984 ), float2( 0.0950892717, 0.00375509262 ), float2( 0.0988443643, 0.00395734608 ), float2( 0.10280171, 0.0038498491 ),
	float2( 0.106651559, 0.00398795307 ), float2( 0.110639513, 0.00382249057 ), float2( 0.114462003, 0.00403454155 ), float2( 0.118496545, 0.00404851139 ),
	float2( 0.122545056, 0.0038940385 ), float2( 0.126439095, 0.00407515466 ), float2( 0.130514249, 0.00392790139 ), float2( 0.134442151, 0.00409261882 ),
	float2( 0.138534769, 0.00409610569 ), float2( 0.142630875, 0.00395961106 ), float2( 0.146590486, 0.00410439074 ), float2( 0.150694877, 0.00410467386 ),
	float2( 0.154799551, 0.00397804379 ), float2( 0.158777595, 0.00410702825 ), float2( 0.162884623, 0.00410525501 ), float2( 0.166989878, 0.00412495434 ),
	float2( 0.171114832, 0.00410962105 ), float2( 0.175224453, 0.00399707258 ), float2( 0.179221526, 0.00412394106 ), float2( 0.183345467, 0.00412796438 ),
	float2( 0.187473431, 0.00413121283 ), float2( 0.191604644, 0.00402700901 ), float2( 0.195631653, 0.00413832068 ), float2( 0.199769974, 0.00413958728 ),
	float2( 0.203909561, 0.00404112041 ), float2( 0.207950681, 0.00414296985 ), float2( 0.212093651, 0.00414280593 ), float2( 0.216236457, 0.00414228439 ),
	float2( 0.220378742, 0.00405088067 ), float2( 0.224429622, 0.00414229929 ), float2( 0.228571922, 0.00414085388 ), float2( 0.232712775, 0.00422535837 ),
	float2( 0.236938134, 0.00414055586 ), float2( 0.24107869, 0.00414325297 ), float2( 0.245221943, 0.00406090915 ), float2( 0.249282852, 0.00414906442 ),
	float2( 0.253431916, 0.00415048003 ), float2( 0.257582396, 0.00415158272 ), float2( 0.261733979, 0.00407403708 ), float2( 0.265808016, 0.00415432453 ),
	float2( 0.269962341, 0.00415453315 ), float2( 0.274116874, 0.00415450335 ), float2( 0.278271377, 0.00415423512 ), float2( 0.282425612, 0.00408217311 ),
	float2( 0.286507785, 0.00415435433 ), float2( 0.29066214, 0.00415351987 ), float2( 0.29481566, 0.00415250659 ), float2( 0.298968166, 0.00427481532 ),
	float2( 0.303242981, 0.00415113568 ), float2( 0.307394117, 0.0041526854 ), float2( 0.311546803, 0.00415399671 ), float2( 0.315700799, 0.00408941507 ),
	float2( 0.319790214, 0.00415691733 ), float2( 0.323947132, 0.00415754318 ), float2( 0.328104675, 0.00415796041 ), float2( 0.332262635, 0.00415825844 ),
	float2( 0.336420894, 0.00415834785 ), float2( 0.340579242, 0.00409829617 ), float2( 0.344677538, 0.00415897369 ), float2( 0.348836511, 0.00415861607 ),
	float2( 0.352995127, 0.00415813923 ), float2( 0.357153267, 0.00415754318 ), float2( 0.36131081, 0.00415688753 ), float2( 0.365467697, 0.00430369377 ),
	float2( 0.369771391, 0.0041552484 ), float2( 0.37392664, 0.00415629148 ), float2( 0.378082931, 0.00415715575 ), float2( 0.382240087, 0.00415787101 ),
	float2( 0.386397958, 0.00415843725 ), float2( 0.390556395, 0.00410598516 ), float2( 0.39466238, 0.00415983796 ), float2( 0.398822218, 0.00416004658 ),
	float2( 0.402982265, 0.00416010618 ), float2( 0.407142371, 0.00416007638 ), float2( 0.411302447, 0.00415992737 ), float2( 0.415462375, 0.00415968895 ),
	float2( 0.419622064, 0.00415936112 ), float2( 0.423781425, 0.00415897369 ), float2( 0.427940398, 0.00415849686 ), float2( 0.432098895, 0.00432243943 ),
	float2( 0.436421335, 0.00415688753 ), float2( 0.440578222, 0.00415763259 ), float2( 0.444735855, 0.00415825844 ), float2( 0.448894113, 0.00415882468 ),
	float2( 0.453052938, 0.00415921211 ), float2( 0.45721215, 0.00415956974 ), float2( 0.46137172, 0.00415980816 ), float2( 0.465531528, 0.00415995717 ),
	float2( 0.469691485, 0.00416004658 ), float2( 0.473851532, 0.00416001678 ), float2( 0.478011549, 0.00415995717 ), float2( 0.482171506, 0.00415977836 ),
	float2( 0.486331284, 0.00415956974 ), float2( 0.490490854, 0.00415930152 ), float2( 0.494650155, 0.00415894389 ), float2( 0.498809099, 0.00433552265 ),
	float2( 0.503144622, 0.00415742397 ), float2( 0.507302046, 0.00415802002 ), float2( 0.511460066, 0.00415849686 ), float2( 0.515618563, 0.00415897369 ),
	float2( 0.519777536, 0.00415927172 ), float2( 0.523936808, 0.00415951014 ), float2( 0.528096318, 0.00415974855 ), float2( 0.532256067, 0.00415986776 ),
	float2( 0.536415935, 0.00415998697 ), float2( 0.540575922, 0.00415998697 ), float2( 0.544735909, 0.00415992737 ), float2( 0.548895836, 0.00415980816 ),
	float2( 0.553055644, 0.00415962934 ), float2( 0.557215273, 0.0041962266 ), float2( 0.5614115, 0.00415885448 ), float2( 0.565570354, 0.0043451786 ),
	float2( 0.569915533, 0.00415748358 ), float2( 0.574073017, 0.00415790081 ), float2( 0.578230917, 0.00415837765 ), float2( 0.582389295, 0.00415867567 ),
	float2( 0.586547971, 0.00419437885 ), float2( 0.59074235, 0.00415891409 ), float2( 0.594901264, 0.00415915251 ), float2( 0.599060416, 0.00415921211 ),
	float2( 0.603219628, 0.00415933132 ), float2( 0.60737896, 0.00415933132 ), float2( 0.611538291, 0.00415933132 ), float2( 0.615697622, 0.00415927172 ),
	float2( 0.619856894, 0.00415921211 ), float2( 0.624016106, 0.0041590333 ), float2( 0.628175139, 0.00419139862 ), float2( 0.632366538, 0.00435250998 ),
	float2( 0.636719048, 0.00415730476 ), float2( 0.640876353, 0.00415766239 ), float2( 0.645034015, 0.00419026613 ), float2( 0.649224281, 0.00415807962 ),
	float2( 0.653382361, 0.00415831804 ), float2( 0.657540679, 0.00415855646 ), float2( 0.661699235, 0.00415867567 ), float2( 0.665857911, 0.00415885448 ),
	float2( 0.670016766, 0.00418972969 ), float2( 0.674206495, 0.00415867567 ), float2( 0.678365171, 0.00415873528 ), float2( 0.682523906, 0.00415867567 ),
	float2( 0.686682582, 0.00415861607 ), float2( 0.690841198, 0.00415855646 ), float2( 0.694999754, 0.00418788195 ), float2( 0.699187636, 0.00435835123 ),
	float2( 0.703545988, 0.00415694714 ), float2( 0.707702935, 0.00418674946 ), float2( 0.711889684, 0.00415742397 ), float2( 0.716047108, 0.00415766239 ),
	float2( 0.720204771, 0.00415790081 ), float2( 0.724362671, 0.00415807962 ), float2( 0.728520751, 0.00418663025 ), float2( 0.732707381, 0.00415813923 ),
	float2( 0.73686552, 0.00415825844 ), float2( 0.741023779, 0.00415831804 ), float2( 0.745182097, 0.0041859746 ), float2( 0.749368072, 0.00415807962 ),
	float2( 0.753526151, 0.00415807962 ), float2( 0.757684231, 0.00415802002 ), float2( 0.761842251, 0.00418490171 ), float2( 0.766027153, 0.00436300039 ),
	float2( 0.770390153, 0.00418370962 ), float2( 0.774573863, 0.00415670872 ), float2( 0.778730571, 0.00415700674 ), float2( 0.782887578, 0.00415724516 ),
	float2( 0.787044823, 0.00418382883 ), float2( 0.791228652, 0.00415742397 ), float2( 0.795386076, 0.00415760279 ), float2( 0.799543679, 0.004157722 ),
	float2( 0.803701401, 0.0041834712 ), float2( 0.807884872, 0.004157722 ), float2( 0.812042594, 0.004157722 ), float2( 0.816200316, 0.00418299437 ),
	float2( 0.82038331, 0.00415754318 ), float2( 0.824540854, 0.00415748358 ), float2( 0.828698337, 0.00418227911 ), float2( 0.832880616, 0.00436687469 ),
	float2( 0.837247491, 0.00418114662 ), float2( 0.841428638, 0.00415635109 ), float2( 0.845584989, 0.00415658951 ), float2( 0.849741578, 0.00418126583 ),
	float2( 0.853922844, 0.00415688753 ), float2( 0.858079731, 0.00415700674 ), float2( 0.862236738, 0.00418120623 ), float2( 0.866417944, 0.00415706635 ),
	float2( 0.870575011, 0.00415724516 ), float2( 0.874732256, 0.0041809082 ), float2( 0.878913164, 0.00415712595 ), float2( 0.88307029, 0.00415718555 ),
	float2( 0.887227476, 0.00418043137 ), float2( 0.891407907, 0.00415706635 ), float2( 0.895564973, 0.00417995453 ), float2( 0.899744928, 0.00437009335 ),
	float2( 0.904115021, 0.00417894125 ), float2( 0.908293962, 0.00415599346 ), float2( 0.912449956, 0.00417900085 ), float2( 0.916628957, 0.00415629148 ),
	float2( 0.920785248, 0.00415641069 ), float2( 0.924941659, 0.00417906046 ), float2( 0.929120719, 0.00415658951 ), float2( 0.933277309, 0.00417894125 ),
	float2( 0.93745625, 0.00415664911 ), float2( 0.941612899, 0.00415676832 ), float2( 0.945769668, 0.00417858362 ), float2( 0.949948251, 0.00415670872 ),
	float2( 0.95410496, 0.0041783452 ), float2( 0.958283305, 0.00415658951 ), float2( 0.962439895, 0.00417792797 ), float2( 0.966617823, 0.00437289476 ),
	float2( 0.970990717, 0.00361841917 ), float2( 0.974609137, 0.00360238552 ), float2( 0.978211522, 0.00307518244 ), float2( 0.981286705, 0.00306361914 ),
	float2( 0.984350324, 0.00254428387 ), float2( 0.986894608, 0.00253647566 ), float2( 0.989431083, 0.00202351809 ), float2( 0.991454601, 0.0020186305 ),
	float2( 0.993473232, 0.00151073933 ), float2( 0.994983971, 0.00150799751 ), float2( 0.996491969, 0.00100380182 ), float2( 0.99749577, 0.00100260973 ),
	float2( 0.99849838, 0.00050085783 ), float2( 0.998999238, 0.000500500202 ), float2( 0.999499738, 0.000500261784 ), float2( 1.0, 0.0 )
};
static const float2 FINISH_BY_CODE[256] =
{
	float2( 0.0, 0.000260415691 ), float2( 0.000260415691, 0.000260415691 ), float2( 0.000520831381, 0.000781250943 ), float2( 0.00130208232, 0.000781251118 ),
	float2( 0.00208333344, 0.00130208232 ), float2( 0.00338541577, 0.00130208209 ), float2( 0.00468749786, 0.00182291772 ), float2( 0.00651041558, 0.00182291819 ),
	float2( 0.00833333377, 0.0023437487 ), float2( 0.0106770825, 0.0023437487 ), float2( 0.0130208312, 0.00286458526 ), float2( 0.0158854164, 0.00286458433 ),
	float2( 0.0187500007, 0.0033854153 ), float2( 0.022135416, 0.0033854153 ), float2( 0.0255208313, 0.00390625186 ), float2( 0.0294270832, 0.00390625186 ),
	float2( 0.0333333351, 0.00416666642 ), float2( 0.0375000015, 0.00416666642 ), float2( 0.0416666679, 0.00416666642 ), float2( 0.0458333343, 0.00416666642 ),
	float2( 0.0500000007, 0.00416666642 ), float2( 0.0541666672, 0.00416666642 ), float2( 0.0583333336, 0.00416666642 ), float2( 0.0625, 0.00416667014 ),
	float2( 0.0666666701, 0.00416666269 ), float2( 0.0708333328, 0.00416667014 ), float2( 0.075000003, 0.00416666269 ), float2( 0.0791666657, 0.00416667014 ),
	float2( 0.0833333358, 0.00416666269 ), float2( 0.0874999985, 0.00416667014 ), float2( 0.0916666687, 0.00416666269 ), float2( 0.0958333313, 0.00442708284 ),
	float2( 0.100260414, 0.00416667014 ), float2( 0.104427084, 0.00416666269 ), float2( 0.108593747, 0.00416667014 ), float2( 0.112760417, 0.00416666269 ),
	float2( 0.11692708, 0.00416667014 ), float2( 0.12109375, 0.00416666269 ), float2( 0.125260413, 0.00416666269 ), float2( 0.129427075, 0.00416667759 ),
	float2( 0.133593753, 0.00416666269 ), float2( 0.137760416, 0.00416666269 ), float2( 0.141927078, 0.00416667759 ), float2( 0.146093756, 0.00416666269 ),
	float2( 0.150260419, 0.00416666269 ), float2( 0.154427081, 0.00416666269 ), float2( 0.158593744, 0.00416667759 ), float2( 0.162760422, 0.00442707539 ),
	float2( 0.167187497, 0.00416666269 ), float2( 0.17135416, 0.00416667759 ), float2( 0.175520837, 0.00416666269 ), float2( 0.1796875, 0.00416666269 ),
	float2( 0.183854163, 0.00416666269 ), float2( 0.188020825, 0.00416667759 ), float2( 0.192187503, 0.00416666269 ), float2( 0.196354166, 0.00416666269 ),
	float2( 0.200520828, 0.00416666269 ), float2( 0.204687491, 0.00416667759 ), float2( 0.208854169, 0.00416666269 ), float2( 0.213020831, 0.00416666269 ),
	float2( 0.217187494, 0.00416667759 ), float2( 0.221354172, 0.00416666269 ), float2( 0.225520834, 0.00416666269 ), float2( 0.229687497, 0.00442709029 ),
	float2( 0.234114587, 0.00416666269 ), float2( 0.23828125, 0.00416666269 ), float2( 0.242447913, 0.00416667759 ), float2( 0.24661459, 0.00416664779 ),
	float2( 0.250781238, 0.0041666925 ), float2( 0.254947931, 0.00416666269 ), float2( 0.259114593, 0.00416666269 ), float2( 0.263281256, 0.00416666269 ),
	float2( 0.267447919, 0.00416666269 ), float2( 0.271614581, 0.00416666269 ), float2( 0.275781244, 0.00416666269 ), float2( 0.279947907, 0.00416666269 ),
	float2( 0.284114569, 0.0041666925 ), float2( 0.288281262, 0.00416666269 ), float2( 0.292447925, 0.00416666269 ), float2( 0.296614587, 0.00442707539 ),
	float2( 0.301041663, 0.00416666269 ), float2( 0.305208325, 0.00416666269 ), float2( 0.309374988, 0.0041666925 ), float2( 0.313541681, 0.00416666269 ),
	float2( 0.317708343, 0.00416666269 ), float2( 0.321875006, 0.00416666269 ), float2( 0.326041669, 0.00416666269 ), float2( 0.330208331, 0.00416666269 ),
	float2( 0.334374994, 0.00416666269 ), float2( 0.338541657, 0.00416666269 ), float2( 0.342708319, 0.0041666925 ), float2( 0.346875012, 0.00416666269 ),
	float2( 0.351041675, 0.00416666269 ), float2( 0.355208337, 0.00416666269 ), float2( 0.359375, 0.00416666269 ), float2( 0.363541663, 0.00442707539 ),
	float2( 0.367968738, 0.0041666925 ), float2( 0.372135431, 0.00416666269 ), float2( 0.376302093, 0.00416666269 ), float2( 0.380468756, 0.00416666269 ),
	float2( 0.384635419, 0.00416666269 ), float2( 0.388802081, 0.00416666269 ), float2( 0.392968744, 0.00416666269 ), float2( 0.397135407, 0.00416666269 ),
	float2( 0.401302069, 0.0041666925 ), float2( 0.405468762, 0.00416666269 ), float2( 0.409635425, 0.00416666269 ), float2( 0.413802087, 0.00416666269 ),
	float2( 0.41796875, 0.00416666269 ), float2( 0.422135413, 0.00416666269 ), float2( 0.426302075, 0.00416666269 ), float2( 0.430468738, 0.00442710519 ),
	float2( 0.434895843, 0.00416666269 ), float2( 0.439062506, 0.00416666269 ), float2( 0.443229169, 0.00416666269 ), float2( 0.447395831, 0.00416666269 ),
	float2( 0.451562494, 0.00416666269 ), float2( 0.455729157, 0.0041666925 ), float2( 0.459895849, 0.00416666269 ), float2( 0.464062512, 0.00416666269 ),
	float2( 0.468229175, 0.00416666269 ), float2( 0.472395837, 0.00416666269 ), float2( 0.4765625, 0.00416666269 ), float2( 0.480729163, 0.00416666269 ),
	float2( 0.484895825, 0.00416666269 ), float2( 0.489062488, 0.0041666925 ), float2( 0.493229181, 0.00416666269 ), float2( 0.497395843, 0.00442704558 ),
	float2( 0.501822889, 0.0041667223 ), float2( 0.505989611, 0.00416666269 ), float2( 0.510156274, 0.00416666269 ), float2( 0.514322937, 0.00416666269 ),
	float2( 0.518489599, 0.00416666269 ), float2( 0.522656262, 0.00416666269 ), float2( 0.526822925, 0.00416666269 ), float2( 0.530989587, 0.00416666269 ),
	float2( 0.53515625, 0.00416666269 ), float2( 0.539322913, 0.00416666269 ), float2( 0.543489575, 0.00416666269 ), float2( 0.547656238, 0.00416666269 ),
	float2( 0.551822901, 0.00416666269 ), float2( 0.555989563, 0.00416666269 ), float2( 0.560156226, 0.00416666269 ), float2( 0.564322889, 0.00442713499 ),
	float2( 0.568750024, 0.00416666269 ), float2( 0.572916687, 0.00416666269 ), float2( 0.577083349, 0.00416666269 ), float2( 0.581250012, 0.00416666269 ),
	float2( 0.585416675, 0.00416666269 ), float2( 0.589583337, 0.00416666269 ), float2( 0.59375, 0.00416666269 ), float2( 0.597916663, 0.00416666269 ),
	float2( 0.602083325, 0.00416666269 ), float2( 0.606249988, 0.00416666269 ), float2( 0.610416651, 0.00416666269 ), float2( 0.614583313, 0.00416666269 ),
	float2( 0.618749976, 0.00416666269 ), float2( 0.622916639, 0.0041667223 ), float2( 0.627083361, 0.00416666269 ), float2( 0.631250024, 0.00442707539 ),
	float2( 0.635677099, 0.00416666269 ), float2( 0.639843762, 0.00416666269 ), float2( 0.644010425, 0.00416666269 ), float2( 0.648177087, 0.00416666269 ),
	float2( 0.65234375, 0.00416666269 ), float2( 0.656510413, 0.00416666269 ), float2( 0.660677075, 0.00416666269 ), float2( 0.664843738, 0.00416666269 ),
	float2( 0.669010401, 0.00416666269 ), float2( 0.673177063, 0.00416666269 ), float2( 0.677343726, 0.00416666269 ), float2( 0.681510389, 0.0041667223 ),
	float2( 0.685677111, 0.00416666269 ), float2( 0.689843774, 0.00416666269 ), float2( 0.694010437, 0.00416666269 ), float2( 0.698177099, 0.00442707539 ),
	float2( 0.702604175, 0.00416666269 ), float2( 0.706770837, 0.00416666269 ), float2( 0.7109375, 0.00416666269 ), float2( 0.715104163, 0.00416666269 ),
	float2( 0.719270825, 0.00416666269 ), float2( 0.723437488, 0.00416666269 ), float2( 0.727604151, 0.00416666269 ), float2( 0.731770813, 0.00416666269 ),
	float2( 0.735937476, 0.00416666269 ), float2( 0.740104139, 0.0041667223 ), float2( 0.744270861, 0.00416666269 ), float2( 0.748437524, 0.00416666269 ),
	float2( 0.752604187, 0.00416666269 ), float2( 0.756770849, 0.00416666269 ), float2( 0.760937512, 0.00416666269 ), float2( 0.765104175, 0.00442707539 ),
	float2( 0.76953125, 0.00416666269 ), float2( 0.773697913, 0.00416666269 ), float2( 0.777864575, 0.00416666269 ), float2( 0.782031238, 0.00416666269 ),
	float2( 0.786197901, 0.00416666269 ), float2( 0.790364563, 0.00416666269 ), float2( 0.794531226, 0.00416666269 ), float2( 0.798697889, 0.0041667223 ),
	float2( 0.802864611, 0.00416666269 ), float2( 0.807031274, 0.00416666269 ), float2( 0.811197937, 0.00416666269 ), float2( 0.815364599, 0.00416666269 ),
	float2( 0.819531262, 0.00416666269 ), float2( 0.823697925, 0.00416666269 ), float2( 0.827864587, 0.00416666269 ), float2( 0.83203125, 0.00442707539 ),
	float2( 0.836458325, 0.00416666269 ), float2( 0.840624988, 0.00416666269 ), float2( 0.844791651, 0.00416666269 ), float2( 0.848958313, 0.00416666269 ),
	float2( 0.853124976, 0.00416666269 ), float2( 0.857291639, 0.0041667223 ), float2( 0.861458361, 0.00416666269 ), float2( 0.865625024, 0.00416666269 ),
	float2( 0.869791687, 0.00416666269 ), float2( 0.873958349, 0.00416666269 ), float2( 0.878125012, 0.00416666269 ), float2( 0.882291675, 0.00416666269 ),
	float2( 0.886458337, 0.00416666269 ), float2( 0.890625, 0.00416666269 ), float2( 0.894791663, 0.00416666269 ), float2( 0.898958325, 0.00442707539 ),
	float2( 0.903385401, 0.00416666269 ), float2( 0.907552063, 0.00416666269 ), float2( 0.911718726, 0.00416666269 ), float2( 0.915885389, 0.0041667223 ),
	float2( 0.920052111, 0.00416666269 ), float2( 0.924218774, 0.00416666269 ), float2( 0.928385437, 0.00416666269 ), float2( 0.932552099, 0.00416666269 ),
	float2( 0.936718762, 0.00416666269 ), float2( 0.940885425, 0.00416666269 ), float2( 0.945052087, 0.00416666269 ), float2( 0.94921875, 0.00416666269 ),
	float2( 0.953385413, 0.00416666269 ), float2( 0.957552075, 0.00416666269 ), float2( 0.961718738, 0.00416666269 ), float2( 0.965885401, 0.00442707539 ),
	float2( 0.970312476, 0.00364583731 ), float2( 0.973958313, 0.00364583731 ), float2( 0.977604151, 0.00312501192 ), float2( 0.980729163, 0.00312501192 ),
	float2( 0.983854175, 0.00260418653 ), float2( 0.986458361, 0.00260412693 ), float2( 0.989062488, 0.00208336115 ), float2( 0.991145849, 0.00208330154 ),
	float2( 0.993229151, 0.00156253576 ), float2( 0.994791687, 0.00156247616 ), float2( 0.996354163, 0.00104165077 ), float2( 0.997395813, 0.00104171038 ),
	float2( 0.998437524, 0.000520825386 ), float2( 0.998958349, 0.000520825386 ), float2( 0.999479175, 0.000520825386 ), float2( 1.0, 0.0 )
};

float3 FinishResponse( float3 c, uint form )
{
	const float3 x = 255.0 * saturate( c );
	const int3 i = clamp( int3( x ), 0, 254 );		// at 255 the last step: entry 254 at t = 1 is 1 exactly
	const float3 t = x - float3( i );
	float2 r, g, b;
	[branch]
	if( form == 2 )		// a branch on the constant: the default form reads one table, not both
	{
		r = FINISH_BY_CODE[i.x];
		g = FINISH_BY_CODE[i.y];
		b = FINISH_BY_CODE[i.z];
	}
	else
	{
		r = FINISH_BY_LIGHT[i.x];
		g = FINISH_BY_LIGHT[i.y];
		b = FINISH_BY_LIGHT[i.z];
	}
	return float3( r.x + t.x * r.y, g.x + t.y * g.y, b.x + t.z * b.y );
}

// one channel's 8-bit dither, v in display codes: inside codes 1 ... 254 the triangular value, whose error has a mean
// and a spread independent of the signal; within one code of black or white the uniform value less 0.5, exact in the
// mean too and unable to leave 0 ... 255, so black stays 0 and white 255. Rounded here, so the stored code is the same on
// every device ( the min catches the one sum at white that rounds up to 256 )
float FinishDither( float v, float2 h )
{
	const float e = ( v >= 1.0 && v <= 254.0 ) ? ( h.x + h.y - 1.0 ) : ( h.x - 0.5 );
	return min( floor( v + 0.5 + e ), 255.0 ) * ( 1.0 / 255.0 );
}

// the three steps, each a branch on its constant. The noise is one hash of the pixel and the game time: word x, y and z
// the dither of red, green and blue, word w the grain
float3 FinishPicture( float3 rgb, float2 pixel )
{
	if( g_ToneMapping.finishResponse != 0 )
	{
		rgb = FinishResponse( rgb, g_ToneMapping.finishResponse );
	}
	// ---- TRACK K ( WP-K1 ): the table after the response, so it is indexed by the values a screenshot holds, and before
	// the grain and the dither ----
#if defined( LUT )
	rgb = LutTap( rgb );
#endif
	// ---- END TRACK K ----

	const float g = g_ToneMapping.finishGrain;
	if( g > 0.0 || g_ToneMapping.finishDither != 0 )
	{
		const uint4 h = FinishHash( uint4( uint2( pixel ), g_ToneMapping.finishSeed, 0u ) );

		// the grain, on luminance: every channel scaled by one factor, so hue and chromaticity stay; the change of
		// luminance is g n 4 Y ( 1 - Y ) where nothing limits it ( none at black and white ), and the largest channel's
		// headroom ( 1 - m ) / m bounds it, so no channel clips and the mean stays ( a pixel with a channel at 1 gets none )
		if( g > 0.0 )
		{
			const float2 hw = FinishHalves( h.w );
			const float n = hw.x + hw.y - 1.0;
			const float Y = Luminance( rgb );
			const float m = max( rgb.r, max( rgb.g, rgb.b ) );
			const float a = min( 4.0 * g * ( 1.0 - Y ), ( 1.0 - m ) / max( m, 1e-4 ) );
			rgb *= 1.0 + a * n;
		}

		if( g_ToneMapping.finishDither != 0 )
		{
			rgb = 255.0 * rgb;
			rgb.r = FinishDither( rgb.r, FinishHalves( h.x ) );
			rgb.g = FinishDither( rgb.g, FinishHalves( h.y ) );
			rgb.b = FinishDither( rgb.b, FinishHalves( h.z ) );
		}
	}
	return rgb;
}
#endif
// ---- END TRACK J ----


void main(
	in float4 pos : SV_Position,
	in float2 uv : UV,
	out float4 o_rgba : SV_Target )
{
#if SOURCE_ARRAY
	float4 HdrColor = t_Source[uint3( pos.xy, g_ToneMapping.sourceSlice )];
#else
	float4 HdrColor = t_Source[pos.xy];
#endif
	// ---- TRACK G: the bloom chain mixed into the HDR frame before the exposure. The frame's
	// weight and the bloom's are bloomMix.x and bloomMix.y; the screen pixel centre P reads the level at
	// ( P - viewOrigin ) * bloomScale.x, that scale being 0.5 / 2^level, and the fetch's 1 / the level's
	// TEXTURE size is bloomScale.zw: the texture may be larger than the rectangle it holds a view of ( the
	// view can be smaller than the frame ), so the size comes in with the constants instead of being read
	// off the texture. The level's rectangle is bloomRect.zw at the origin ( 0, 0 ) of its own texture, and
	// bloomRect.zw is only the clamp's bound. bloomMix.z, the level, is not read by this shader: the
	// C++ binds the level's texture and has folded 2^level into bloomScale.x. With bloomMix.w, one
	// bilinear tap replaces the B-spline
#if defined( BLOOM )
	const float2 bloomT = ( pos.xy - g_ToneMapping.bloomRect.xy ) * g_ToneMapping.bloomScale.x;
	// a real branch, not a ?: - before HLSL 2021 a ternary evaluates both of its sides, and after it a compiler may
	// still fetch both and select: the point of the switch is to leave one of the two fetch groups out
	float3 bloom;
	if( g_ToneMapping.bloomMix.w != 0.0 )
	{
		bloom = BloomFetch( t_Bloom, s_ColorLUTSampler, bloomT, float2( 0.0, 0.0 ), g_ToneMapping.bloomRect.zw, g_ToneMapping.bloomScale.zw );
	}
	else
	{
		[branch]
		if( g_ToneMapping.bloomScale.x == 0.5 )
		{
			bloom = BloomBSplineHalf( t_Bloom, s_ColorLUTSampler, bloomT, float2( 0.0, 0.0 ), g_ToneMapping.bloomRect.zw, g_ToneMapping.bloomScale.zw );
		}
		else
		{
			bloom = BloomBSpline( t_Bloom, s_ColorLUTSampler, bloomT, float2( 0.0, 0.0 ), g_ToneMapping.bloomRect.zw, g_ToneMapping.bloomScale.zw );
		}
	}
	HdrColor.rgb = HdrColor.rgb * g_ToneMapping.bloomMix.x + bloom * g_ToneMapping.bloomMix.y;
#endif
	// ---- END TRACK G ----
	const int curveMode = int( g_ToneMapping.eyeAdaptationSpeedUp + 0.5 );
	o_rgba.a = HdrColor.a;

	[branch]
	if( curveMode == 0 )
	{
		o_rgba.rgb = ConvertToLDR( HdrColor.rgb );

#if defined( FINISH ) || defined( LUT )
		// TRACK J ( WP-J3 ): no colour strip in FINISH; the curve as without a strip ( TRACK K ( WP-K1 ): nor in LUT )
		o_rgba.rgb = ACESFilm( o_rgba.rgb );
#else
		if( g_ToneMapping.colorLUTTextureSize.x > 0 )
		{
			o_rgba.rgb = ApplyColorLUT( o_rgba.rgb );
		}
		else
		{
			// Tonemapping curve is applied after exposure.
			o_rgba.rgb = ACESFilm( o_rgba.rgb );
		}
#endif

		// Gamma correction since we are not rendering to an sRGB render target.
		const float hdrGamma = 2.2;
		float gamma = 1.0 / hdrGamma;
		o_rgba.r = pow( o_rgba.r, gamma );
		o_rgba.g = pow( o_rgba.g, gamma );
		o_rgba.b = pow( o_rgba.b, gamma );
	}
	else if( curveMode == 1 )
	{
		const float agxPower = max( g_ToneMapping.eyeAdaptationSpeedDown, 0.1 );
		const float agxSat = max( g_ToneMapping.frameTime, 0.0 );
		o_rgba.rgb = TonemapAgX( HdrColor.rgb, g_ToneMapping.exposureScale, true, agxPower, agxSat );
	}
	else if( curveMode == 2 )
	{
		o_rgba.rgb = TonemapAgX( HdrColor.rgb, g_ToneMapping.exposureScale * 0.70710678, false, 1.0, 1.0 );
	}
	else if( curveMode == 3 )
	{
		o_rgba.rgb = TonemapACES10( HdrColor.rgb, g_ToneMapping.exposureScale * 0.70710678 );
	}
	else
	{
		o_rgba.rgb = TonemapUchimuraGT( HdrColor.rgb, g_ToneMapping.exposureScale * 0.70710678 );
	}

	// ---- TRACK K ( WP-K1 ): r_lutDebug's strip: the neutral cell read through the table and written as it is, without the
	// response, the grain and the dither, so the corner holds the active table exactly ( lutProbe reads it back ) ----
#if defined( LUT )
	[branch]
	if( g_ToneMapping.colorLUTTextureSizeInv.x != 0.0 )		// a branch on the constant: no strip test without r_lutDebug
	{
		float3 lutCell;
		if( LutStripCell( pos.xy, g_ToneMapping.colorLUTTextureSizeInv.x > 1.5, lutCell ) )
		{
			o_rgba.rgb = LutTap( lutCell );
			return;
		}
	}
#endif
	// ---- END TRACK K ----

	// ---- TRACK J ( WP-J3 ): FINISH after the gamma ( TRACK K ( WP-K1 ): the table is read inside it, after the response ) ----
#if defined( FINISH )
	o_rgba.rgb = FinishPicture( o_rgba.rgb, pos.xy );
#endif
	// ---- END TRACK J ----
	// ---- TRACK K ( WP-K1 ): without FINISH the table is the last step ----
#if defined( LUT ) && !defined( FINISH )
	o_rgba.rgb = LutTap( o_rgba.rgb );
#endif
	// ---- END TRACK K ----
}
