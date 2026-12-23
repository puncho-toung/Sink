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

===========================================================================
*/

#ifndef __ANIMCENSUS_H__
#define __ANIMCENSUS_H__

// WP-U0 / WP-AD0: Animation telemetry interface defined in d3xp/anim/Anim_Animator.cpp
// and called from Anim.cpp, Anim_Channel.cpp, and skinCensus.
// Includes nothing; print/reset are harmless when no map is loaded.
void AnimCensus_Print();
void AnimCensus_Reset();
void AnimCensus_RecordInterpBlend( float backlerp );
void AnimCensus_RecordExplicitSingle();
void AnimCensus_RecordDecodeTicks( uint64 ticks );

#endif // !__ANIMCENSUS_H__
