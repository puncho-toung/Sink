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
#ifndef __COLORLUT_H__
#define __COLORLUT_H__

/*
================================

idColorLut ( track K of the renderer upgrade, WP-K1 )

One colour LUT a map. The worldspawn's keys "lut" ( a strip under base/luts/, no extension ) and "lut_strength"
( 0 ... 1 ) set r_lutName and r_lutStrength at every spawn and restore ( R_ColorLutMapKeys ); a name typed in the
console holds until the next map is spawned or restored. The strip is read, resampled to 32 x 32 x 32, mixed with
the neutral table by the strength and packed to R10G10B10A2 on the CPU, only when the name, the strength or the
keys change. The tonemap pass ( Passes/TonemapPass.cpp ) owns the 3D texture, uploads the packed table when Serial()
differs from the one it holds, and reads it with one tap after the ACES curve and the gamma in the main view only.

A strip is n * n wide and n high ( n = 16, 32 or 64 ), 8-bit PNG or TGA: square b ( left to right ) is the blue step
b, inside it red runs left to right and green top to bottom.

Everything here runs on the main thread, where the backend and the console run, except R_ColorLutMapKeys, which only
sets cvars and bumps a counter.
================================
*/

const int COLOR_LUT_SIZE			= 32;
const int COLOR_LUT_TEXELS			= COLOR_LUT_SIZE * COLOR_LUT_SIZE * COLOR_LUT_SIZE;
const int COLOR_LUT_STRIP_WIDTH		= COLOR_LUT_SIZE * COLOR_LUT_SIZE;	// the debug strip: one pixel a cell
const int COLOR_LUT_STRIP_HEIGHT	= COLOR_LUT_SIZE;

struct viewDef_t;

struct colorLutStrip_t
{
	idStr			name;
	bool			valid;		// false: the file was missing or misshapen ( warned once, at the load that failed )
	float*			rgb;		// COLOR_LUT_TEXELS * 3, 0 ... 1, red fastest, then green, then blue; NULL when !valid
};

class idColorLut
{
public:
					idColorLut();

	void			Shutdown();

	// once a frame at the still point ( idRenderBackend::CheckCVars ): latches the switches and rebuilds the packed table
	// when the cvars or the keys changed
	void			Update();

	// the table is built and the view is graded: r_lut 1, a strip that loaded, a strength above 0, the main view
	bool			WantedForView( const viewDef_t* viewDef ) const;

	// changes whenever the packed table's contents are rebuilt; the tonemap pass uploads when it differs from its own
	int				Serial() const
	{
		return serial;
	}
	const uint32*	Table() const
	{
		return table;
	}
	int				DebugStrip() const;		// r_lutDebug as latched: 0, 1 the neutral strip, 2 the grey ramp
	void			NoteUpload();

	// console and game
	void			RequestReload();
	void			List();
	void			ProbeCommand( const char* compareName );

	// the probe's readback ( TonemapPass ): true once after lutProbe while the strip is drawn; latches what the copy
	// made now is compared with, so a name typed before the readback does not change the comparison
	bool			TakeProbeRequest();
	// rgba8 is the strip's COLOR_LUT_STRIP_WIDTH x COLOR_LUT_STRIP_HEIGHT pixels as the tonemap wrote them
	void			ProbeCompare( const byte* rgba8, size_t rowPitch );

private:
	const colorLutStrip_t*	FindStrip( const char* name );
	void			BuildTable( const colorLutStrip_t* strip, const float strength, uint32* out ) const;
	uint32			Checksum( const uint32* packed ) const;
	void			ClearCache();

	idList<colorLutStrip_t*>	cache;
	uint32*			table;				// COLOR_LUT_TEXELS packed R10G10B10A2 ( red in the low bits ), Mem_Alloc'd
	int				serial;
	bool			active;				// the table holds a strip at a strength above 0
	idStr			builtName;
	float			builtStrength;
	int				builtReload;		// reloadRequests when the table was built
	bool			built;				// the three above describe the table
	interlockedInt_t	reloadRequests;	// bumped by the keys ( game thread ) and reloadLuts; the next Update rebuilds and empties the cache
	int				uploads;
	bool			probeRequested;
	bool			latchedOn;			// r_lut and r_lutDebug as Update found them: what the frame's draws read
	int				latchedDebug;		// 0, 1 or 2
	int				probeMode;			// latchedDebug when the pending copy was made: what ProbeCompare compares
	idStr			probeName;			// the strip the readback is compared with, the active one when empty
	idStr			probeCompare;		// what the pending copy is compared with, taken when the copy is made:
	float			probeStrength;		// the compared strip's name and the strength the strip was drawn at
};

extern idColorLut colorLut;

// game ( d3xp/WorldSpawn.cpp ), at every spawn and restore of the worldspawn: "lut" and "lut_strength" to r_lutName and
// r_lutStrength, each the cvar's default where the key is absent
void R_ColorLutMapKeys( const idDict& worldspawnArgs );

#endif // !__COLORLUT_H__
