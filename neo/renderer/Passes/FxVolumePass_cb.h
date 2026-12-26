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

// WP-SPRITE-FX (Stage 4) + WP-SFX4: C++ volatile constant buffer matching shaders/builtin/post/fx_volume_cb.h (448 bytes)
struct FxVolumeConstants
{
	idVec4	screenRect;				// minNdcX, minNdcY, maxNdcX, maxNdcY
	idVec4	camOrigin;				// xyz = world vieworg, w = zNear
	idVec4	camRight;				// xyz = -viewaxis[1], w = 1 / proj[0][0]
	idVec4	camUp;					// xyz = viewaxis[2], w = 1 / proj[1][1]
	idVec4	camFwd;					// xyz = viewaxis[0], w = projZScale (proj[3][2])
	idVec4	projParms;				// x = projZOffset (proj[2][2]), y = proj[2][0], z = proj[2][1], w = copyUvOffset.x
	idVec4	viewportParms;			// x = vpX, y = vpY, z = 1/vpW, w = 1/vpH
	idVec4	sceneTexParms;			// x = copyUvScale.x, y = copyUvScale.y, z = sceneMinU, w = sceneMinV
	idVec4	sceneClampParms;		// x = sceneMaxU, y = sceneMaxV, z = timeSec, w = startTimeSec

	idVec4	volOrigin;				// xyz = volume world origin, w = opacity
	idVec4	volAxis0;				// xyz = axis[0], w = radius.x
	idVec4	volAxis1;				// xyz = axis[1], w = radius.y
	idVec4	volAxis2;				// xyz = axis[2], w = radius.z
	idVec4	entityColor;			// rgba = shaderParms[0..3]

	idVec4	spriteGrid;				// x = cols, y = rows, z = frameCount, w = fps
	idVec4	spriteAnim;				// x = phase, y = playMode (0..3), z = scrubValue, w = crossFade (0|1)
	idVec4	spriteSizeAndFlags;		// xy = spriteSize, z = texFlags, w = modeFlags
	idVec4	volumeFeather;			// x = depthFeather, y = edgeFeather, z = topWarpsBottom, w = copyUvOffset.y

	idVec4	bottomTypeFeedSize;		// x = type, y = feed, zw = size.xy
	idVec4	bottomScrollDistort;	// xy = scroll.xy, z = distortStrength, w = distortFreq
	idVec4	bottomTonal;			// x = exposure, y = contrast, z = saturation, w = hue
	idVec4	bottomCurve;			// x = lift, y = gamma, z = gain, w = 0

	idVec4	topTypeFeedSize;		// x = type, y = feed, zw = size.xy
	idVec4	topScrollDistort;		// xy = scroll.xy, z = distortStrength, w = distortFreq
	idVec4	topTonal;				// x = exposure, y = contrast, z = saturation, w = hue
	idVec4	topCurve;				// x = lift, y = gamma, z = gain, w = 0

	idVec4	avboitParms;			// xy = (1/sliceBias, 1/(slices*sliceStep)), zw = (vpW/(8*allocGridW), vpH/(8*allocGridH)); x == 0 when off
	idVec4	glowParms;				// x = glowSlot (0 = standard bloom, < 0 = no glow emission), yzw = reserved
};

compile_time_assert( sizeof( FxVolumeConstants ) == 448 );
