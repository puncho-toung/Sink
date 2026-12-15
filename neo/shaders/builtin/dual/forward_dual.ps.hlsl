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

// WP-DL0/1 ( Wave 3D ): One-pass Forward+ dual-layer pixel stage wrapping builtin/lighting/forward.ps.hlsl.
// Includes inline SSR tap ( gated by LayerB flag bit 1 ) + LLF_LIGHTFROXEL + LLF_CAUSTIC support.
// ShaderMake does not track #includes across directories: rebuild blobs ( BLOBS=1 ) after changing forward.ps.hlsl.
#define USE_DUAL_LAYER 1
#define USE_SSR 1
#include "builtin/lighting/forward.ps.hlsl"
