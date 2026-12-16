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

// TRACK K ( WP-K5 ): the SSR twin of builtin/lighting/forward.ps.hlsl's _ext rows, for materials with the keyword "ssr" in a view that traces
// reflections ( RenderBackend.cpp, DrawSingleInteraction ). The base's own source with USE_SSR 1: its TRACK K block reads the
// resolved reflection at t26 ( ssr_tap.inc.hlsl ) and writes the bounded composite in place of the probe term. A file of its
// own, so every existing blob file stays as it is. ShaderMake does not follow includes: after a change to the base or to
// ssr_tap.inc.hlsl rebuild every blob ( BLOBS=1 ) or touch this file
// Wave 5A: include-stamp for direct shadow-cache sampling (t24) and symmetric R2-08 tile clamp.
// Wave 1B: include-stamp for WP-R1 / WP-R2 updates in base shaders.
// Wave 3A: include-stamp for WP-R6 bent-normal GTAO updates in base shaders.
// Wave 3B: include-stamp for WP-R7 3D cone EnvBRDF LUT & scale-separated specAO in base shaders.
// Phase 3 S3: include-stamp for forward.ps.hlsl material reuse ( item 9 ).
#define USE_SSR 1
#include "builtin/lighting/forward.ps.hlsl"
