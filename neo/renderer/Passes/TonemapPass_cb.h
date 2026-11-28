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

#pragma once

struct ToneMappingConstants
{
	idVec2i viewOrigin;
	idVec2i viewSize;

	float logLuminanceScale;
	float logLuminanceBias;
	float histogramLowPercentile;
	float histogramHighPercentile;

	float eyeAdaptationSpeedUp;
	float eyeAdaptationSpeedDown;
	float minAdaptedLuminance;
	float maxAdaptedLuminance;

	float frameTime;
	float exposureScale;
	float whitePointInvSquared;
	uint sourceSlice;

	idVec2 colorLUTTextureSize;
	idVec2 colorLUTTextureSizeInv;
};

// ---- TRACK G: what the tonemap draw's bloom variant sends: the 80 bytes above, then the bloom mix, the
// rectangle it reads and the scale that maps screen pixels to the level's texels. The shader's
// ToneMappingConstants under #if defined( BLOOM ) ( shaders/builtin/post/tonemapping_cb.h ) has the same 128
// bytes: the base ends on a 16-byte boundary, so the three float4s sit at offsets 80, 96 and 112 on both sides,
// where the shader packs float4s on 16-byte boundaries. 128 is Vulkan's guaranteed push-constant size and under
// D3D12's 240 ----
struct ToneMappingBloomConstants
{
	ToneMappingConstants base;
	idVec4 bloomMix;
	idVec4 bloomRect;
	idVec4 bloomScale;
};
compile_time_assert( sizeof( ToneMappingConstants ) == 80 );
compile_time_assert( sizeof( ToneMappingBloomConstants ) == 128 );
// ---- END TRACK G ----

// ---- TRACK J ( WP-J3 ): what the FINISH variants send: the plain or the bloom constants, then FINISH's 16 bytes, the
// shader's four scalars under #if defined( FINISH ) at offset 80 or 128 ( shaders/builtin/post/tonemapping_cb.h ). 96
// bytes without the bloom, 144 with it: the 144 go by a volatile constant buffer where the device takes fewer push
// constants ( TonemapPass::InitFinish ) ----
struct ToneMappingFinish
{
	float grain;		// r_filmGrain in the main view, 0 in the others
	uint32_t seed;		// the view's game time in milliseconds
	uint32_t dither;		// r_outputDither in the main view ( 0 or 1 ), 0 in the others
	uint32_t response;	// r_filmicResponse, 0 ... 2
};

struct ToneMappingFinishConstants
{
	ToneMappingConstants base;
	ToneMappingFinish finish;
};

struct ToneMappingBloomFinishConstants
{
	ToneMappingBloomConstants bloom;
	ToneMappingFinish finish;
};
compile_time_assert( sizeof( ToneMappingFinish ) == 16 );
compile_time_assert( sizeof( ToneMappingFinishConstants ) == 96 );
compile_time_assert( sizeof( ToneMappingBloomFinishConstants ) == 144 );
// ---- END TRACK J ----