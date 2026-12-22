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

// WP-J15 ( Wave 4C ): push constants for builtin/post/frost_down.ps.hlsl ( 64 bytes, 16-byte aligned ).
struct FrostDownConstants
{
	idVec4	srcRect;		// xy = scissor/clamp origin in source pixels, zw = scissor/clamp size in source pixels
	idVec4	srcInvSize;		// FIRST=0: xy = 1/srcTexW, 1/srcTexH, zw = minU, minV; FIRST=1: xy = fullVpOrigin, zw = invFullVpSize
	idVec4	srcMaxUV;		// FIRST=0: xy = maxU, maxV; FIRST=1: xy = obliqueTerms (P[2]/P[0], P[6]/P[5]); zw = dstW, dstH
	idVec4	pad;			// FIRST=1: x = depthValid (0/1), y = weaponDepthThresh, z = projZScale, w = projZOffset
};
compile_time_assert( sizeof( FrostDownConstants ) == 64 );
