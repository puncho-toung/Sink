/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2022 Stephen Pridham

This file is part of the Doom 3 GPL Source Code ("Doom 3 Source Code").

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#pragma once

#if defined( USE_SOUND_MIXER )

//puncho - DLE4a (R-DLE-5): the request for one point-entity splice; an update locates the block by its
// name, or by its class and on-disk origin while it is unnamed, and an append writes a new block
struct pointSpliceRequest_t
{
	idStr		classname;		// "speaker"
	idStr		name;			// the entity's name, "" for an unnamed block
	idVec3		diskOrigin;		// the block's original origin on disk (locates an unnamed block, checks a named one)
	bool		append;			// write a new block instead of updating one
	idDict		keys;			// the keys to write; an empty value deletes the key
	//puncho - DLE r3 (AXDLEB-4): an update's touched keys as the loaded level holds them: a key 'before' holds must
	// be in the file's block with that value (as the engine reads it), a key it lacks must be absent there, else the
	// file changed since the load and the update is refused; unchecked unless 'checkBefore'
	bool		checkBefore{ false };
	idDict		before;
};

//puncho - DLE r2 (AXDLEB-5): POINT_SPLICE_UNSUPPORTED is text or a value the splice does not fully understand (a block
// comment, an unquoted entity token, a NUL, an unrepresentable value): it is refused, never rewritten
//puncho - DLE r3 (AXDLEB-4, -5): also an entity key, or a class, name or origin value, with trailing blanks (the
// engine strips them, the scan would not); POINT_SPLICE_REFUSED also a touched key the file no longer holds as loaded
enum pointSpliceStatus_t { POINT_SPLICE_UPDATED, POINT_SPLICE_APPENDED, POINT_SPLICE_NOT_FOUND, POINT_SPLICE_AMBIGUOUS,
                           POINT_SPLICE_REFUSED, POINT_SPLICE_MALFORMED, POINT_SPLICE_UNSUPPORTED };

//puncho - DLE4a (R-DLE-5): 'text' is the map text in, 'out' the text out; on success 'out' is the whole text
// with only that one block changed or added, in the file's own line endings, every other byte unchanged,
// and 'out' is left untouched unless the status is POINT_SPLICE_UPDATED or POINT_SPLICE_APPENDED; DLE r2 (AXDLEB-5,
// -10): 'ordinal' receives the updated block's entity number, or the appended block's (the blocks before it), and a
// refusal says why in 'why', with the line it stopped at
pointSpliceStatus_t SpliceSpeakerPoint( const idStr& text, const pointSpliceRequest_t& req, idStr& out, int& ordinal, idStr& why );

#endif // USE_SOUND_MIXER
