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

#ifndef __RENDERWORLD_LIGHTSETS_H__
#define __RENDERWORLD_LIGHTSETS_H__

#include <cstdint>

/*
===============================================================================

TRACK J ( WP-J29 ): light sets. The bounce light of the lights that change ( flicker, switch, fade, break ) is baked apart
from the rest, one pass a set at the set's reference strength, and added back at run time times the set's present
strength. Design: plans/renderer-upgrade/bounce-2026-11-27/00-PROPOSAL.md section 3; as built: jkl-2026-12-02/lanes/j/J29/.

Files: the .lightgrid's version 7 holds a lightSets block ( each set's key, light count, probes, reference colour, reach
areas and its lights' identities and origins; version 6, the same without the lights, loads with its sets holding no light
and a warning to re-bake ); each area a set reaches has env/<map>/area<N>_sets.bin ( a header with a checksum of the block's set table, then
for each probe a set reaches: the set and its light's order-2 harmonics, 27 half floats ). A version-5 file has no sets and
loads as before.

Run time: an area with sets gets a live RGBA16F copy of its atlas, rewritten by builtin/lighting/lightsets_mix.cs in a
frame where a set's weight changed; LightGrid::GetIrradianceImage returns it while the views say r_lightSets is 1. The
front end weighs the sets; the back end alone makes, fills, mixes and gives back the GPU objects ( J29 review 11 ).

Not reached by the precompiled header.

===============================================================================
*/

// one set at one probe: the set's irradiance there at its reference strength, in the tile's units ( what the atlas holds ),
// before D5: a channel's E( n ) = sum of sh[ channel * 9 + k ] x basis k of n, the basis 1, x, y, z, xy, yz, xz, x^2 - y^2,
// 3 z^2 - 1 ( the span of the harmonics of order 2; RenderWorld_lightsets.cpp R_LightSetsBasis, lightsets_mix.cs )
static const int LIGHTSETS_TERMS = 9;
struct lightSetTerm_t
{
	int					probe;			// index into the area's lightGridPoints
	int					set;			// index into the world's sets
	float				sh[LIGHTSETS_TERMS * 3];
};

// a light of a set as the bake saw it ( J29 review, Opus 1 ): its identity ( renderLight_t::bounceId ) and its origin. The run
// time takes a light into the set that lists it, by its identity or else by its origin, whatever its key says now
struct lightSetMember_t
{
	int					id;
	idVec3				origin;
};

// Metadata descriptor for lossless UBC1 'BLGR' v2 / 'LSET' v3 import/export
struct lightSetMetaDesc_t
{
	int									key;
	int									numLights;
	int									numProbes;
	idVec3								ref;
	idList<int, TAG_RENDER>				areas;
	idList<lightSetMember_t, TAG_RENDER>	members;

	lightSetMetaDesc_t() : key( 0 ), numLights( 0 ), numProbes( 0 ), ref( 0.0f, 0.0f, 0.0f ) {}
};

// ---- the bake ----
struct lightSetBakeSet_t
{
	int									key;		// renderLight_t::bounceSet
	idList<int, TAG_RENDER>				lights;		// indexes into the world's lightDefs
	idList<lightSetMember_t, TAG_RENDER>	members;	// the same lights' identities, in the same order
	idList<int, TAG_RENDER>				areas;		// the reach: the areas the lights touch and their portal neighbours
	idBounds							reach;		// the lights' bounds grown by LIGHTSET_REACH_GROWTH
	int									numProbes;	// probes baked ( after the pass )
	idVec3								refSum;		// the sum of the lights' colours at their reference strength at the bake ( J29 review 3 )
};

struct lightSetBake_t
{
	idList<lightSetBakeSet_t, TAG_RENDER>	sets;
	idList<int, TAG_RENDER>					baseLights;	// every other light: the base pass's filter
	idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER>	areaTerms;	// by area, after every pass
};

struct lightSetPass_t
{
	int									set;
	idList<idList<byte, TAG_RENDER>, TAG_RENDER>	masks;		// by area, by grid point: in the set's reach
	idList<int, TAG_RENDER>				counts;		// by area: points in reach
	int									numProbes;
	int									numAreas;
	idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER>	terms;	// by area
};

static const float LIGHTSET_REACH_GROWTH = 128.0f;

// the sets of the world's lights ( their bounceSet keys ) and the base's lights; enabled false: no sets ( every light in
// the base, as before ), printed why
void		R_LightSetsCollect( idRenderWorldLocal* world, const renderView_t& view, lightSetBake_t& bake, bool enabled );
// the set's reach in the grids as the base pass left them; false: no probe in reach
bool		R_LightSetsPassBegin( idRenderWorldLocal* world, const lightSetBake_t& bake, int set, lightSetPass_t& pass );
// a probe's tile of the set's last bounce ( LIGHTGRID_IRRADIANCE_SIZE^2 RGB16F, D5 off ) as quadratic harmonics ( 9 a channel )
void		R_LightSetsTakeTile( lightSetPass_t* pass, int area, int probe, const halfFloat_t* tile, float l2Window = 1.0f );
void		R_LightSetsPassEnd( lightSetBake_t& bake, int set, lightSetPass_t& pass );
// the bake's end ( Carbon's review of the fixes 8 ): the world given the sets in memory ( the .lightgrid's block and the run time );
// each area's sets file written as "<name>.tmp" and checked ( false: one was not written in full; staged lists the final names );
// after the renames, the sets files of areas without sets removed
void		R_LightSetsInstall( idRenderWorldLocal* world, const lightSetBake_t& bake );
// the undo point ( Neon's read of the fixes 1 ): the world's sets before the bake taken aside, and either given back ( the new files
// could not be written: the new sets go ) or freed ( the new files are in place )
lightSetsWorld_t*	R_LightSetsDetach( idRenderWorldLocal* world );
void		R_LightSetsCommit( idRenderWorldLocal* world, lightSetsWorld_t* before, bool keepNew );
bool		R_LightSetsWriteStaged( const idRenderWorldLocal* world, const char* baseName, idStrList& staged );
void		R_LightSetsRemoveStale( const idRenderWorldLocal* world, const char* baseName );

// ---- the files ----
void		R_LightSetsContainerFileName( idStr& name, const char* baseName );
bool		R_LightSetsWorldHasSets( const idRenderWorldLocal* world );
unsigned int	R_LightSetsGetTableCRC( const idRenderWorldLocal* world );
bool		R_LightSetsExportMeta( const idRenderWorldLocal* world, idList<lightSetMetaDesc_t>& outSets, bool& outWithMembers );
bool		R_LightSetsImportMeta( idRenderWorldLocal* world, const idList<lightSetMetaDesc_t>& inSets );
bool		R_LightSetsExportAreaTerms( const idRenderWorldLocal* world, idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER>& outAreaTerms );
bool		R_LightSetsInstallAreaTerms( idRenderWorldLocal* world, const idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER>& inAreaTerms );
bool		R_LightSetsLoadLegacyAreaTerms( const idRenderWorldLocal* world, idList<idList<lightSetTerm_t, TAG_RENDER>, TAG_RENDER>& outAreaTerms, int& outFiles, int& outTerms );
bool		R_LightSetsExportGpuChecksums( const idRenderWorldLocal* world, uint32_t& outAreasCRC, uint32_t& outTilesCRC, uint32_t& outTermsCRC );
void		R_LightSetsWriteBlock( idFile* fp, const idRenderWorldLocal* world );
// withMembers: a version-7 block ( and its cache ) lists each set's lights; a version-6 one does not, and its sets hold no light
// ( Carbon's review of the fixes 2 )
void		R_LightSetsParseBlock( idLexer* src, idFile* cacheOut, idRenderWorldLocal* world, bool withMembers );
bool		R_LightSetsReadBinary( idFile* file, idRenderWorldLocal* world, bool withMembers );
// after the atlases: every area's sets file ( the areas the sets reach )
void		R_LightSetsLoadTerms( idRenderWorldLocal* world );
void		R_LightSetsFree( idRenderWorldLocal* world );
// a light with this identity is listed in one of the world's sets
bool		R_LightSetsIsMember( const idRenderWorldLocal* world, int id );
// RenderWorld.cpp: a light def made or changed, a light def about to go; the sets' lists are rebuilt at the next view when the
// change can change what a set holds ( Carbon's review of the fixes, 7; Neon's read of them, 4 and 6 )
struct lightSetsLightWas_t		// a light def's values before UpdateLightDef copies the new ones
{
	int					bounceSet;
	int					bounceId;
	int					allowLightInViewID;
	const idMaterial*	shader;
	idVec3				origin;
	bool				effect;			// an emitter effect was on ( it moves the light's colour each tic: lightSetRun_t::varies )
};
void		R_LightSetsLightUpdated( idRenderWorldLocal* world, const idRenderLightLocal* light, bool created, const lightSetsLightWas_t& was );
void		R_LightSetsLightFreed( idRenderWorldLocal* world, const idRenderLightLocal* light );

// ---- the run time ----
struct lightSetsJob_t
{
	int					areaNum;
	int					numWeights;
	const idVec4*		weights;		// frame memory, one a set of the area ( its sets' order )
	bool				baked;			// every weight is 0 and r_lightSetsZeroBaked: the area may draw its baked atlas ( R_LightSetsExecute decides )
	bool				varies;			// a set of the area moves on its own: at weight 0 a half-form copy stays drawn ( it is not the baked atlas )
};

struct lightSetsCommand_t
{
	renderCommand_t		commandId;
	renderCommand_t* 	next;
	idRenderWorldLocal*	world;			// every job's area is this world's
	int					generation;		// the world's sets the command was made for
	bool				live;			// the view draws the live atlases ( r_lightSets, a bake's rule ); false: the baked ones
	int					format;			// r_lightSetsFormat as the view read it ( Neon's fix check 9 )
	bool				target;			// r_lightSetsLiveTarget as the view read it ( decision 38 ( c ) )
	int					stamp;			// the front end's: the view's weighing stamp ( R_LightSetsEmit adds the areas its surfaces draw from )
	int					numJobs;
	lightSetsJob_t*		jobs;
	byte*				marks;			// the front end's: one byte an area, 1 = it has its job ( review Opus 6: no walk of the jobs ); NULL on the back end
};

// in R_RenderView right after the area flood: the weights of the sets that reach an area this view sees ( frame memory );
// NULL: the world has no sets. R_LightSetsEmit sends it just before the view's own draw command
lightSetsCommand_t*	R_LightSetsUpdateView( viewDef_t* viewDef );
void		R_LightSetsEmit( const lightSetsCommand_t* prepared );

// the back end, on its command list: the live atlases of one command's areas made, filled and mixed where needed; true: it
// set compute state
bool		R_LightSetsExecute( const lightSetsCommand_t* cmd, nvrhi::ICommandList* commandList );

#endif /* !__RENDERWORLD_LIGHTSETS_H__ */
