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

#ifndef __PHYSICS_AF_LOCAL_H__
#define __PHYSICS_AF_LOCAL_H__

inline constexpr float ERROR_REDUCTION					= 0.5f;
inline constexpr float ERROR_REDUCTION_MAX				= 256.0f;
inline constexpr float LIMIT_ERROR_REDUCTION			= 0.3f;
inline constexpr float LCP_EPSILON						= 1e-7f;
inline constexpr float LIMIT_LCP_EPSILON				= 1e-4f;
inline constexpr float CONTACT_LCP_EPSILON				= 1e-6f;
inline constexpr float CENTER_OF_MASS_EPSILON			= 1e-4f;

#define AF_TIMINGS

#ifdef AF_TIMINGS
extern int af_lastTimerReset;
#endif

#endif // !__PHYSICS_AF_LOCAL_H__
