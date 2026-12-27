/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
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

#ifndef __FILESYSTEM_SMFPACK_H__
#define __FILESYSTEM_SMFPACK_H__

/*
===============================================================================

	Automatic .smf packing for map bake outputs.
	Does NOT expose any smfpack headers (SmfPackIO/Ingest/Writer/Verify stay
	confined strictly to FileSystem_smfpack.cpp).

===============================================================================
*/

enum smfBakePackMask_t
{
	SMF_BAKE_LIGHTGRID = BIT( 0 ),
	SMF_BAKE_ENVPROBES = BIT( 1 ),
	SMF_BAKE_ACOUSTICS = BIT( 2 ),
	SMF_BAKE_MAP_GEOM  = BIT( 3 ),
	SMF_BAKE_ALL       = SMF_BAKE_LIGHTGRID | SMF_BAKE_ENVPROBES | SMF_BAKE_ACOUSTICS | SMF_BAKE_MAP_GEOM
};

bool FS_PackMapBakeToSmf( const char* mapName, uint32 bakeMask, bool forceWhenDisabled = false );

#endif /* !__FILESYSTEM_SMFPACK_H__ */
