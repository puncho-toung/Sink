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
	idVec4	srcRect;		// xy = viewport origin in source pixels, zw = viewport size in source pixels
	idVec4	srcInvSize;		// xy = 1 / srcTexW, 1 / srcTexH; zw = minU, minV clamp in source UV
	idVec4	srcMaxUV;		// xy = maxU, maxV clamp in source UV; zw = dstW, dstH ( mip dimensions )
	idVec4	pad;			// unused ( 0 )
};
compile_time_assert( sizeof( FrostDownConstants ) == 64 );
