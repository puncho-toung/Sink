/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "global_inc.hlsl"
#include "renderParmSet0.inc.hlsl"
#if defined( USE_WOUND_CUTOUT ) && USE_WOUND_CUTOUT
#include "wound_cutout.inc.hlsl"
SamplerState s_WoundMask : register( s6 VK_DESCRIPTOR_SET( 0 ) );
#endif


// *INDENT-OFF*
#if defined( USE_WOUND_CUTOUT ) && USE_WOUND_CUTOUT
struct PS_IN
{
	float4 position : SV_Position;
	float3 woundPos0 : TEXCOORD10;
	float3 woundPos1 : TEXCOORD11;
};
#endif

struct PS_OUT
{
	float4 color : SV_Target0;
};
// *INDENT-ON*

#if defined( USE_WOUND_CUTOUT ) && USE_WOUND_CUTOUT
void main( PS_IN fragment, out PS_OUT result )
{
	float unusedBloodMask;
	float unusedBloodRough;
	const float woundClip = WoundEvalFragment( fragment.woundPos0, fragment.woundPos1, asuint( pc.rpJointOffset.y ), s_WoundMask, unusedBloodMask, unusedBloodRough );
	clip( woundClip );
	result.color = float4( 0.0, 0.0, 0.0, 1.0 );
}
#else
void main( out PS_OUT result )
{
	result.color = float4( 0.0, 0.0, 0.0, 1.0 );
}
#endif
