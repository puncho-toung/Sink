/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2024-2026 Robert Beckebans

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

#ifndef __BINARY_CONTAINER_TOOLS_H__
#define __BINARY_CONTAINER_TOOLS_H__

/*
===============================================================================

	WP-BC-TOOLS: Universal Binary Container CLI & Console Commands
	Supports:
	  - inspect <path> [--sections] [--by-size] [--hex <fourCC>] [--json] [--os]
	  - verify  <path> [--strict] [--check-source] [--source <path>] [--os]
	  - diff    <lhs> <rhs> [--ignore-meta] [--section <fourCC>] [--os]

	Formats: UBC1 ("UBC1"), .baas v1 ("BAAS"), .sndmesh ("SNDM"), .sndbake ("SNDB")
	Exit codes: 0 = OK/equal, 1 = verify fail/diff mismatch, 2 = usage/IO/error.

	When --os is passed, reads directly via idPositionedFile with ZERO VFS
	calls so rbdmap inspect|verify|diff --os executes pre-ImTui and
	pre-fileSystem->Init().

===============================================================================
*/

bool	BC_IsToolSubcommand( const char* arg );
int		BC_RunToolCLI( int argc, char** argv );

#endif /* !__BINARY_CONTAINER_TOOLS_H__ */
