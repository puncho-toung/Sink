/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

===========================================================================
*/

#ifndef __TOOLS_IMGUI_FXVOLUMEEDITOR_H__
#define __TOOLS_IMGUI_FXVOLUMEEDITOR_H__

struct fxLayerSpec_t;

namespace ImGuiTools
{

// WP-SPRITE-FX (Stage 4): In-engine ImGui live-tweaker for placed 3D FX volumes.
class FxVolumeEditor
{
public:
	static FxVolumeEditor&	Instance();

	bool					IsShown() const;
	void					ShowIt( bool show );
	void					Close();
	void					Draw();

private:
	FxVolumeEditor();

	bool					DrawLayerControls( const char* label, fxLayerSpec_t& layer );

	int						selectedHandle;
};

} // namespace ImGuiTools

#endif /* !__TOOLS_IMGUI_FXVOLUMEEDITOR_H__ */
