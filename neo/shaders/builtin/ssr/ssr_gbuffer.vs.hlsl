/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2026 Phillip Melnichenko

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 BFG Edition Source Code.  If not, see <http://www.gnu.org/licenses/>.

===========================================================================
*/

// TRACK K ( WP-K4 ): the vertex stage of the G-buffer's ROUGHNESS program is the forward program's own vertex stage, so
// the pixel stage gets the forward's interpolants bit for bit: the texture coordinates ( with the PSX divide ), the
// vertex frame, the position and the vertex colour, and the roughness it writes is the forward's. Its position is the
// forward's too, which draws with the depth test EQUAL against the same prepass. ShaderMake does not follow includes:
// after a change to forward.vs.hlsl rebuild every blob ( BLOBS=1 ) or touch this file
#include "builtin/lighting/forward.vs.hlsl"
