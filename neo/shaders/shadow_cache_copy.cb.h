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

#ifndef SHADOW_CACHE_COPY_CB_H
#define SHADOW_CACHE_COPY_CB_H

struct ShadowCacheCopyConstants
{
	int2	tileOrigin;		// the rectangle's corner in the target, in texels
	int2	sourceOrigin;	// the cached map's corner in its own texture
	int2	wrap;			// the toroidal wrap ( S4 ); ( 0, 0 ) until then
	int		res;			// the cached map's size, a power of two; 0 = write the clear depth instead of copying
	int		tileRes;		// the rectangle's size in the target; smaller than res when the tile is a reduced copy ( D43 )
};

struct ShadowCacheCopyBatchConstants
{
	float2	invAtlasSize;	// 1.0 / atlas resolution
	uint	baseInstance;	// first entry in StructuredBuffer for this source texture
	uint	pad;
};

#endif // SHADOW_CACHE_COPY_CB_H
