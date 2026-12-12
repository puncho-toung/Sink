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

#include "global_inc.hlsl"
#include "builtin/rt/ssr_rt_common.inc.hlsl"

// *INDENT-OFF*
cbuffer c_Rt : register( b2 )
{
	ssrRtConstants_t g_Rt;
};

RWStructuredBuffer<uint> u_IndirectArgs : register( u0 );
RWStructuredBuffer<uint> u_MissCounter  : register( u1 );
// *INDENT-ON*

[numthreads( 1, 1, 1 )]
void main()
{
	const uint count = min( u_MissCounter[0], g_Rt.counts.z );
	const uint groups = ( count + 63u ) / 64u;
	u_IndirectArgs[0] = min( groups, 1024u );
	u_IndirectArgs[1] = ( groups + 1023u ) / 1024u;
	u_IndirectArgs[2] = 1u;
	u_MissCounter[0] = count;
}
