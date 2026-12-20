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

#ifndef __AAS_VIS_H__
#define __AAS_VIS_H__

#if !defined( ID_RETAIL )

/*
===============================================================================

	Phase 2C K5.3: the AAS visualizer in the game ( plans/map-graph/phase2c/stages/2C-7/aasvis/00-SPEC.md )

	aasVis_mode above 0 draws the AAS that aas_test names around the player: coloured floor outlines, the boxes of
	the areas without floor, reaches as arrows, labels, the problem markers and a status line. The analysis is the
	core's ( aas/AasVis.h ), run over the file as loaded ( or, with aasVis_live 1, with the doors and obstacles of
	now ) under the travel flags of the walking monsters or of a chosen monster. Single player, and the host of a
	multiplayer game with net_allowCheats 1; the drawing is local, nothing goes over the network. All of it lives on
	the idAASLocal it shows, allocated when it is first drawn and freed with aasVis_mode 0.

===============================================================================
*/

#include "../../aas/AASFile_vis.h"
#include "AI_tacticalNgram.h"

class idAASLocal;
class idAASFile;

const idVec4&	AASVis_PaletteColor( int color );	// one of the view's colours ( AAS_vis.cpp )
void			AASVis_MapShutdown();				// idGameLocal::MapShutdown: every view goes ( AAS_vis_model.cpp )
void			AASVis_FrameEnd();					// idGameLocal::RunDebugInfo: a view its AAS did not draw this frame goes ( AAS_vis.cpp )

typedef struct aasVisLine_s
{
	idVec3					start;
	idVec3					end;
	int						color;					// into the palette
	int						priority;				// a shared floor edge takes the colour of the side with the higher
} aasVisLine_t;

typedef struct aasVisLabel_s
{
	idVec3					origin;
	char					text[48];
} aasVisLabel_t;

typedef struct aasVisCandidate_s
{
	float					dist;
	int						areaNum;
} aasVisCandidate_t;

class idAASVis
{
public:
							idAASVis( idAASLocal* aas );
							~idAASVis();

	bool					Analyze();				// the whole file, once on enable and on a refresh; false: printed why
	void					Frame( const idVec3& origin );
	void					Command( const idCmdArgs& args );
	size_t					Bytes() const;			// what the view holds, for the cost rows
	static void				View( const idCmdArgs& args );	// aasVis view: a pose, no view needed

private:
	idAASLocal* 			aas;
	idAASFile* 				file;
	idStr					typeName;
	bool					ready;

	// the core's view of the file
	aasvis::Data			data;
	aasvis::Prepared		prepared;
	aasvis::Result			result;
	unsigned int			mask;					// the travel flags the classes and problems are for
	idStr					maskSource;				// "walk", "all", a monster's name ...
	std::vector<int32_t>	mainComps;
	aasvis::Components		comps;
	std::vector<int8_t>		cls;					// per area under mask: 3 main, 2 trap, 1 entry only, 0 island, -1 none
	int						anchorArea;				// 0 = the player starts ( else the largest component )
	int						liveHash;				// the disabled areas when last analyzed ( aasVis_live 1 )
	int						analyzeMs;
	int						lastNgramRefreshTime;	// WP-AD6 (C1): last gameLocal.time mode 8 refreshed colors
	uint32					lastNgramRev;			// WP-AD6 (C1): tacticalNgram updateRev at last color refresh
	std::vector<uint32>		ngramClusterScores;		// WP-AD6 (C1): member scratch to avoid per-refresh allocs
	std::vector<aiNgramPrediction_t> ngramCellPreds;	// WP-AD6 (C1): member scratch for open-terrain cell lookup

	// the areas without floor: their boxes from the compiler's overlay when there is one
	idList<idBounds>		areaBounds;				// per area; cleared = none
	bool					haveBoxes;

	// the grid of area bounds ( aasVis_cell )
	idVec2					gridMin;
	int						gridCell;
	int						gridSize[2];
	idList<int>				cellFirst;
	idList<int>				cellAreas;
	idList<int>				bigAreas;				// over 64 cells

	// one reselection
	idList<int>				areaStamp;
	idList<int>				edgeStamp;
	idList<int>				edgeLine;
	int						stamp;
	idList<byte>			areaColor;				// per area for the mode, 255 = not drawn
	idList<byte>			areaPriority;
	idList<byte>			problemMark;			// per area: 1 + the level of a problem about it ( mode 7 )
	idList<aasVisCandidate_t>	candidates;
	idList<aasVisLine_t>	lines;
	idList<aasVisLabel_t>	labels;
	idVec3					selectOrigin;
	int						selectTime;
	bool					selectValid;
	float					reachedRadius;			// the distance the line budget stopped at
	int						selectedAreas;
	int						reselectMs;
	int						reselectMaxMs;
	int						reselectCount;

	// commands
	int						problemCursor;
	bool					routeSet[2];
	idVec3					routePos[2];
	int						routeArea[2];
	idList<idVec3>			routeLine;				// the last route's points, or the gap between the two floods
	idStr					routeText;
	bool					haveGap;
	idVec3					gapPos[2];

	// the comparison with another type ( mode 6 )
	idStr					otherName;
	std::vector<int8_t>		otherClass;				// per area of this file: 2 stands there in the other's main set, 1 stands elsewhere, 0 cannot stand

	// the fills ( K5.6, AAS_vis_model.cpp )
	renderEntity_t			fillEntity;				// hModel: the view's own model, NULL without fills
	qhandle_t				fillHandle;
	idList<byte>			areaInFill;
	int						fillAreas;
	int						fillVerts;
	int						fillMs;
	int						fillCutAreas;			// the farther areas aasVis_fillMaxVerts left out; 0 = none
	float					fillKeptDist;			// with a cut: the distance of the farthest area kept
	bool					fillValid;				// false: rebuild at the next reselection
	idVec3					fillOrigin;

private:
	void					BuildBoxes();
	void					BuildGrid();
	void					Classify();
	void					ColorAreas();
	void					CompareOther();
	bool					Wanted( int areaNum ) const;
	void					Reselect( const idVec3& origin );
	bool					AddLine( const idVec3& start, const idVec3& end, int color, int priority );	// false: aasVis_maxLines reached
	void					AddArrow( const idVec3& start, const idVec3& end, int color );
	void					EmitArea( int areaNum, int color, int priority );
	void					EmitReaches( int areaNum, int level );
	void					MakeLabel( int areaNum, aasVisLabel_t& label ) const;
	void					DrawStatus( const idVec3& eye, const idMat3& axis ) const;
	int						LiveHash() const;
	idVec3					AreaPoint( int areaNum ) const;
	unsigned int			MaskFromCvar( idStr& source ) const;

	void					CmdRoute( const idCmdArgs& args );
	void					CmdArea( const idCmdArgs& args );
	void					CmdTypes( const idCmdArgs& args );
	void					CmdProblems( const idCmdArgs& args );
	void					CmdGoto( const idVec3& point, const char* what, float distance = 128.0f );	// distance: up and back
	void					CmdDump( const idCmdArgs& args );
	void					CmdPts( const idCmdArgs& args );
	void					CmdMonster( const idCmdArgs& args );
	void					CmdAnchor( const idCmdArgs& args );

	void					FreeFill();
	void					UpdateFill( const idVec3& origin );
};

#endif /* !ID_RETAIL */

#endif /* !__AAS_VIS_H__ */
