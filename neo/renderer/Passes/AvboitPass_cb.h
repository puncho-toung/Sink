/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

===========================================================================
*/

#pragma once

static const int AVBOIT_SLICES = 64;

// Constant buffer b0 for Pass 1 (1/8 splat), Pass 2 (integrate), Pass 3 (1x alpha accum), and Pass 4b (additive).
struct AvboitViewCB
{
	int32_t		viewOriginSize[4];	// xy = viewport origin ( x1, y1 ), zw = viewport size ( vpW, vpH )
	uint32_t	gridParms[4];		// x = viewGridW, y = viewGridH, z = AVBOIT_SLICES, w = hasTransmittance ( 0 / 1 )
	idVec4		sliceParms;			// x = sliceBias, y = 1 / sliceBias, z = 1 / sliceStep, w = 1 / slices
	idVec4		depthParms;			// xy = projZTerms ( depthZ, depthW ), zw = ( vpW / ( 8 * allocGridW ), vpH / ( 8 * allocGridH ) )
	idVec4		uvClampMax;			// xy = ( ( viewGridW - 0.5 ) / allocGridW, ( viewGridH - 0.5 ) / allocGridH ), zw = ( 0.5 / allocGridW, 0.5 / allocGridH )
	idVec4		splatScaleOffset;	// xy = clipXY scale, zw = clipXY offset ( Pass 1 1/8 viewport alignment )
	idVec4		softViewParms;		// x = depthZ, y = depthW, z = nearStart, w = invNearLength ( 0 = off )
	idVec4		psxDistortions;		// view PSX distortions
	idVec4		projMatrixW;		// projectionMatrix row 3 ( psxVertexJitter )
	uint32_t	msaaParms[4];		// x = sampleCount, y = debugMode, z = hasAccumGlow, w = allocGridW
	idVec4		accumScaleOffset;	// xy = clipXY scale, zw = clipXY offset ( Pass 3 half-res viewport alignment )
	idVec4		accumToView;		// xy = (2,2) half-res or (1,1) full-res, zw = (isHalfRes ? 1 : 0, 0)
};
compile_time_assert( sizeof( AvboitViewCB ) == 192 );

// StructuredBuffer<AvboitDrawData> element (t0) uploaded once per view; indexed via push constant drawIndex.
struct AvboitDrawData
{
	idVec4	mvp[4];
	idVec4	texMatrixS;
	idVec4	texMatrixT;
	idVec4	vertexColorModulate;
	idVec4	vertexColorAdd;
	idVec4	color;
	idVec4	localViewOrigin;
	idVec4	alphaTestParms;			// x = alphaTest threshold
	idVec4	softStageParms;			// x = 0, y = invSoftDistance ( 0 = off ), z = softBlendRule, w = 0
	idVec4	miscParms;				// x = fogKind ( -1, 0, 1, 2 ), y = premulOrSrcAlphaMul ( 0 / 1 ), z = isAdditive ( 0 / 1 ), w = glowSlot ( -1 = no glow )
};
compile_time_assert( sizeof( AvboitDrawData ) == 208 );

// Push constants b2 for Pass 1 / Pass 3 / Pass 4b.
struct AvboitPushCB
{
	uint32_t	drawIndex;
	uint32_t	passMode;			// 0 = 1/8 splat, 1 = 1x accum/additive
	uint32_t	pad0;
	uint32_t	pad1;
};
compile_time_assert( sizeof( AvboitPushCB ) == 16 );

// Push constants b0 for Pass 4 (avboit_composite).
struct AvboitCompositeCB
{
	int32_t		viewOrigin[2];
	int32_t		sampleCount;
	int32_t		debugMode;
	float		uvScale[2];
	float		hasAccumGlow;
	float		hasTransmittance;
	float		invViewSize[2];
	uint32_t	viewGridSize[2];
	float		uvClampMin[2];
	float		uvClampMax[2];
	uint32_t	accumSize[2];
	uint32_t	isHalfRes;
	uint32_t	pad0;
};
compile_time_assert( sizeof( AvboitCompositeCB ) == 80 );

// Push constants b0 for Pass 0 (avboit_msaa_depth).
struct AvboitMsaaDepthCB
{
	int32_t		viewOrigin[2];
	int32_t		viewMax[2];
	uint32_t	sampleCount;
	uint32_t	isHalfRes;
	uint32_t	pad[2];
};
compile_time_assert( sizeof( AvboitMsaaDepthCB ) == 32 );
