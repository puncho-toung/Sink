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

/*
===============================================================================

TRACK J ( WP-J29 ): light sets ( RenderWorld_lightsets.h says what they are ). The bake's side ( the sets, their reach,
the fit of a set's tiles, the files ), the loader's side and the run time ( the weights, the live atlases, the mix ).

===============================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "RenderWorld_lightsets.h"
#include "RenderWorld_bounce.h"		// TRACK J ( WP-J30 )

#include <sys/DeviceManager.h>
#include <nvrhi/utils.h>
extern DeviceManager* deviceManager;

idCVar r_lightSets( "r_lightSets", "1", CVAR_RENDERER | CVAR_BOOL, "1 = the light sets' bounce added back to the light grid at each set's present strength ( a live copy of each area's atlas that holds sets ); 0 = the baked atlas ( without the sets' bounce ). A map baked without sets draws the same either way" );
idCVar r_lightSetsForceWeight( "r_lightSetsForceWeight", "-1", CVAR_RENDERER | CVAR_FLOAT, "test: 0 or more gives every light set this weight ( 1 = its reference strength, 0 = off ); -1 = each set's own" );
idCVar r_lightSetsTestChange( "r_lightSetsTestChange", "0", CVAR_RENDERER | CVAR_BOOL, "test: every set's weight moves by a thousandth each frame, so every area with sets is mixed every frame ( the mix pass's timing )" );
idCVar r_lightSetsFormat( "r_lightSetsFormat", "1", CVAR_RENDERER | CVAR_INTEGER, "the live atlas's form ( the owner's decision 38: \"half size, about 14 us a frame\" ): 1 = R11G11B10F, 4 bytes a texel, the default ( RGBA16F where the device cannot write it from a shader ); 0 = RGBA16F, 8 bytes a texel, full precision; an area's atlas is made again in the new form at its next view", 0, 1 );
idCVar r_lightSetsShowMix( "r_lightSetsShowMix", "0", CVAR_RENDERER | CVAR_INTEGER, "print each frame's light-set jobs: 1 = each mix ( areas, filled, tiles ); 2 = also the atlas each job's area draws, every frame ( live, baked ), and its weights" );
// ---- the owner's decision 38, its two cost questions ( the third builder ) ----
idCVar r_lightSetsLiveTarget( "r_lightSetsLiveTarget", "0", CVAR_RENDERER | CVAR_BOOL, "the live atlas's texture ( decision 38 ( c ) ): 0 = written by the compute program and sampled only, resting as a shader resource between frames ( the default: as a render target every live atlas changed state twice a frame, which the forward pass paid ); 1 = a render target too ( as built before ); an area's atlas is made again at its next view" );
idCVar r_lightSetsZeroBaked( "r_lightSetsZeroBaked", "1", CVAR_RENDERER | CVAR_BOOL, "1 = an area whose every light set's weight is 0 ( its set lamps off ) draws its baked atlas, which the live copy then equals ( decision 38 ( a ) ); 0 = the live copy still ( the test of that equality, gate 4 )" );

static const int LIGHTSETS_FILE_MAGIC = ( 'L' << 24 ) | ( 'S' << 16 ) | ( 'E' << 8 ) | 'T';
static const int LIGHTSETS_FILE_VERSION = 2;		// 2: the header names the set table's checksum ( J29 review 4 )
static const int LIGHTSETS_FILE_HEADER = 5 * 4;		// magic, version, area, the set table's checksum, terms
static const int LIGHTSETS_FILE_TERM = 4 + 4 + LIGHTSETS_TERMS * 3 * 2;	// probe, set, 27 halfs
static const int LIGHTSETS_GPU_TERM = 7;		// float4 a term on the GPU: 27 coefficients and the slot
static const int LIGHTSETS_TILE = LIGHTGRID_IRRADIANCE_SIZE;
static const int LIGHTSETS_TILE_TEXELS = LIGHTSETS_TILE * LIGHTSETS_TILE;

idVec2 NormalizedOctCoord( int x, int y, const int probeWithBorderSide );	// RenderWorld_envprobes.cpp: the bake's tile layout

// ---- the world's sets ( the files' contents and the run time's state ) ----
struct lightSetRun_t
{
	int								key;
	int								numLights;		// at the bake: the weight's divisor ( a light that went takes its share )
	int								numProbes;
	idVec3							ref;			// the mean of its lights' colours at their reference strength at the bake: the
	// weight's divisor, from the file, so that a light whose material changed since ( a break's mtr_broken, a script's
	// setShader, a save of either ) is weighed against what the bake lit, not against its new material ( J29 review 3 )
	idList<int, TAG_RENDER>			areas;
	idList<lightSetMember_t, TAG_RENDER>	members;	// the bake's lights ( version 7 ); none: a version-6 file, whose sets hold no light
	// run time
	idList<int, TAG_RENDER>			lightDefs;		// the world's lights of this set now ( its members found )
	idVec3							weight;
	int								evalStamp;
	bool							varies;			// a light of it moves its strength on its own ( a time, table or sound material, an emitter's
	// effect ), found at the rebuild: at weight 0 its areas keep their live copy in the half form ( R_LightSetsAddJob )
};

struct lightSetArea_t
{
	int								areaNum;
	idList<lightSetTerm_t, TAG_RENDER>	terms;		// sorted by probe
	idList<int, TAG_RENDER>			sets;			// the sets of the terms, each once; a term's set is an index into this list on the GPU
	int								numTiles;
	// what goes up to the GPU, made once from the terms ( R_LightSetsAreaUpload, the slots looked up there: J29 review 18 c ):
	// uint4 a tile ( its texel x, y in the atlas, its first term, its terms ), LIGHTSETS_GPU_TERM float4 a term ( 27
	// coefficients: red, green, blue, 9 each; then the set's slot as uint bits )
	idList<uint32, TAG_RENDER>		gpuTiles;
	idList<idVec4, TAG_RENDER>		gpuTerms;
	// ---- the back end's alone ( J29 review 1, 2, 11, 14 ): made, written and given back in R_LightSetsExecute, or by
	// R_LightSetsReleaseArea at a point where no frame is in flight ( the world's free, a bake's end, the back end's Shutdown ) ----
	idImage*						live;			// the image object, made and deleted where no frame is in flight ( R_LightSetsAreaUpload,
	// R_LightSetsFree: Neon's fix check 2, no image list touched by the back end ); its texture is the back end's
	idImage*						liveImages[2];	// the objects of the two forms ( RGBA16F, R11G11B10F ): an idImage keeps the format of its first
	// texture ( DeriveOpts derives it only when none is set ), so each form has its own; live is the one whose texture is made
	bool							liveMade;		// live's texture exists ( R_LightSetsMakeLive )
	bool							liveTarget;		// it was made a render target ( r_lightSetsLiveTarget, decision 38 ( c ) )
	nvrhi::BufferHandle				probeBuffer;	// gpuTiles
	nvrhi::BufferHandle				termBuffer;		// gpuTerms
	nvrhi::BufferHandle				weightBuffer;	// float4 a set of the area
	nvrhi::BindingSetHandle			bindings;
	nvrhi::TextureHandle			filledBase;		// the baked atlas the live one was last filled from; NULL: not filled
	idList<idVec4, TAG_RENDER>		gpuApplied;		// the weights the live atlas holds ( while filledBase )
	bool							gpuFailed;		// its objects could not be made: the baked atlas is drawn ( said once )
	// ---- TRACK J ( WP-J30, WP-J31 ): bounce light ----
	// the front end's
	int								bounceSeenFrame;	// the last frame it had points ( 0: none since the bounce was last given back ): it gets a
	// job while its live atlas may still be drawn ( R_LightSetsBounceSeen )
	int								bounceSlot;		// its entry in the world's bounce frame of bounceSlotStamp
	int								bounceSlotStamp;
	// the back end's
	idList<int, TAG_RENDER>			bounceTiles;	// ascending: the probes whose tiles hold bounce ( the next bounce pass gives them back )
	int								bounceStamp;	// the frame whose points they hold
	int								bounceLastFrame;	// the last frame it had points ( a copy the sets do not keep goes back BOUNCE_IDLE_FRAMES after )
	nvrhi::BindingSetHandle			bounceBindings;
	// ---- END TRACK J ----
};

// a candidate pair of a matching pass of R_LightSetsRebuildLights ( Carbon's review of the fixes, 1 and 3 )
struct lightSetPair_t
{
	int								light;			// lightDefs index
	int								member;			// memberRefs index
	int								otherKey;		// 0: the member's set has the light's key; 1: another
	float							distSqr;		// from the member's origin at the bake
};

// how a light is held by its set ( lightSetsWorld_t::heldBy )
static const byte LIGHTSET_HELD_NONE = 0;
static const byte LIGHTSET_HELD_ID = 1;			// found by its identity
static const byte LIGHTSET_HELD_PLACE = 2;		// found by its origin ( a renamed light )

struct lightSetsWorld_t
{
	idList<lightSetRun_t, TAG_RENDER>	sets;
	idList<lightSetArea_t, TAG_RENDER>	areas;		// by area number
	idList<int, TAG_RENDER>				areasWithSets;
	bool								lightsDirty;
	int									evalStamp;
	idList<float, TAG_RENDER>			regs;		// the front end's registers, kept ( J29 review 18 a: not a heap block a frame )
	int									generation;	// R_LightSetsMake's count: a command made for a world's earlier sets is not run on its new ones
	// every set's members in one list ( set, member ), hashed by identity ( R_LightSetsIndexMembers )
	idList<idVec2i, TAG_RENDER>			memberRefs;
	idHashIndex							memberHash;
	bool								warned;		// the load's one warning about sets that found no light ( R_LightSetsRebuildLights )
	// R_LightSetsRebuildLights' result and scratch, kept from one rebuild to the next ( Carbon's review of the fixes, 7: no heap
	// block a rebuild; R_LightSetsLightUpdated asks it whether a light's change can change what a set holds )
	idList<byte, TAG_RENDER>			heldBy;		// by lightDefs index at the last rebuild: LIGHTSET_HELD_*
	idList<bool, TAG_RENDER>			found;		// by memberRefs index: a light holds the member
	idList<lightSetPair_t, TAG_RENDER>	pairs;
	idList<int, TAG_RENDER>				unfoundList;	// memberRefs indices no light holds, for the pass by place ( Neon's read of the fixes 6 )
	int									unfound;	// members no light held at the last rebuild
	// ---- TRACK J ( WP-J30 ): the front end's: this frame's bounce points ( frame memory, valid while bounceStamp is the frame ) ----
	const bounceFrame_t*				bounce;
	int									bounceStamp;
	bool								bounceEver;		// an area took points since the bounce was last given back
	// the back end's word, read by the front end: a live copy holds bounce tiles, or is an area's without sets. While it is true a
	// view sends its command whatever the cvars say, so a give-back the front end sent once and a bake or a screenshot dropped
	// with its frame's command list is sent again ( the second review of WP-J30, Neon 1: the flag the front end cleared when it
	// queued the one give-back left the stale copy drawn, and captured by a probe bake, for ever )
	std::atomic<bool>					bounceHeld { false };
	// ---- END TRACK J ----
};

// the GPU side shared by every world: the back end's alone ( J29 review 12: the front end reads none of it )
static struct lightSetsGpu_t
{
	int								state;			// 0 not tried, 1 ready, -1 failed ( said once )
	nvrhi::ShaderHandle				shaders[4];		// packed * 2 + fill: 0 the mix, 1 the fill ( RGBA16F ); 2, 3 the same into R11G11B10F
	nvrhi::BindingLayoutHandle		layout;
	nvrhi::ComputePipelineHandle	pipelines[4];
	bool							packedOk;		// the device writes R11G11B10F from a shader
	bool							packedTargetOk;	// and renders to it ( r_lightSetsLiveTarget 1 only: Carbon's review of the fixes 9 )
	nvrhi::BufferHandle				dirBuffer;		// float4 a tile texel: its direction, as the bake's job takes it
	bool							dirsUp;			// dirBuffer written
	// ---- TRACK J ( WP-J30 ): the bounce program ( builtin/lighting/bounce_points.cs ) ----
	int								bounceState;	// 0 not tried, 1 ready, -1 failed ( said once )
	nvrhi::ShaderHandle				bounceShaders[2];		// RGBA16F, R11G11B10F
	nvrhi::BindingLayoutHandle		bounceLayout;
	nvrhi::ComputePipelineHandle	bouncePipelines[2];
	nvrhi::BufferHandle				bounceTileBuffer;		// three uint4 a tile
	nvrhi::BufferHandle				bouncePointBuffer;		// three float4 a point
	nvrhi::TimerQueryHandle			bounceTimers[4];		// the bounce passes' GPU time, a ring ( bounceTimes )
	int								bounceTimerNext;
	bool							bounceTimerBusy[4];
	int								bounceTimerFrame[4];	// tr.frameCount at its end: read two frames later ( submitted by then )
	// ---- END TRACK J ----
} lsGpu;

// TRACK J ( WP-J30 ): R_BounceWriteArea's lists, kept from one area to the next ( the back end's alone: no heap block an area a
// frame ), given back at the back end's Shutdown, not by the C++ exit after the allocator is gone ( the second review of WP-J30:
// Neon 8, Carbon 8 )
static struct bounceWriteScratch_t
{
	idList<int, TAG_RENDER>			tiles;
	idList<uint64, TAG_RENDER>		masks;
	idList<uint32, TAG_RENDER>		words;
} bounceWriteScratch;

static int lsGeneration = 0;
// the back end's: what the last light sets command said ( J29 review 13: the atlas a draw binds follows the word the view's
// command carried, not the cvar as it is when the back end runs )
static bool lsLiveLatched = false;

// TRACK J ( WP-J30 ): a live atlas the sets do not keep ( an area without sets, every area under r_lightSets 0 ) is given back this
// many frames after its last bounce point, so a beam that sweeps across an area does not make and free its copy frame by frame
static const int BOUNCE_IDLE_FRAMES = 600;

// the front end's: the area had points recently enough that its live atlas may still be drawn and wants a job each view ( the back
// end gives a copy the sets do not keep back BOUNCE_IDLE_FRAMES after its last point; a few frames' room for the back end's lag )
static bool R_LightSetsBounceSeen( const lightSetArea_t& area )
{
	return area.bounceSeenFrame > 0 && tr.frameCount - area.bounceSeenFrame <= BOUNCE_IDLE_FRAMES + 8;
}

// RenderWorld_lightgrid.cpp ( WP-J28's flag ): the back end drops its binding cache at the next frame ( J29 review 15 )
void R_RaiseLightGridReloadFlag();

// an area's live atlas and buffers given back ( the back end, or no frame in flight ); the binding sets the draws cached with
// the atlas are dropped at the next frame
static void R_LightSetsReleaseArea( idRenderWorldLocal* world, lightSetArea_t& area )
{
	if( area.areaNum >= 0 && area.areaNum < world->NumAreas() )
	{
		world->portalAreas[area.areaNum].lightGrid.liveIrradianceImage = NULL;
	}
	if( area.live != NULL && area.liveMade )
	{
		R_ForgetBoundImage( area.live );
		area.live->PurgeImage();
		R_RaiseLightGridReloadFlag();
	}
	area.liveMade = false;
	area.gpuFailed = false;		// made again at the next view that wants it ( Neon's fix check 10 )
	area.bindings = nullptr;
	area.probeBuffer = nullptr;
	area.termBuffer = nullptr;
	area.weightBuffer = nullptr;
	area.filledBase = nullptr;
	area.gpuApplied.Clear();
	area.bounceTiles.Clear();		// TRACK J ( WP-J30 ): a texture made again is filled whole
	area.bounceStamp = 0;
	area.bounceBindings = nullptr;
}

static void R_LightSetsReleaseWorld( idRenderWorldLocal* world )
{
	if( world == NULL || world->lightSets == NULL )
	{
		return;
	}
	for( int a = 0; a < world->lightSets->areas.Num(); a++ )
	{
		R_LightSetsReleaseArea( world, world->lightSets->areas[a] );
	}
	world->lightSets->bounceHeld.store( false, std::memory_order_release );		// TRACK J ( WP-J30 )
}

// TRACK J ( WP-J30 ): the back end's word on what a give-back would still find ( lightSetsWorld_t::bounceHeld ): a live copy that
// holds bounce tiles, or an area's without sets ( the copies the release loop of R_LightSetsExecute gives back without the bounce )
static void R_LightSetsStoreHeld( idRenderWorldLocal* world )
{
	lightSetsWorld_t* lsw = world->lightSets;
	bool held = false;
	for( int a = 0; a < lsw->areas.Num() && !held; a++ )
	{
		const lightSetArea_t& area = lsw->areas[a];
		held = area.liveMade && ( area.bounceTiles.Num() > 0 || area.sets.Num() == 0 );
	}
	lsw->bounceHeld.store( held, std::memory_order_release );
}

// the back end, each frame ( RenderBackend_NVRHI.cpp CheckCVars; review Opus 8, Neon 5 b ): an area whose baked atlas is
// another texture than the one it was filled from ( a reloadImages, a bake's reload, a vid_restart ) lets go of the old one and
// of its binding set, which holds it; an area not seen since kept the old texture until it was seen again. It fills again at
// its next view. Only those areas ( Neon's third read, bite 14 items 1 and 3: the reload flag alone missed reloadImages, and
// dropped every area's when one live atlas was given back )
void R_LightSetsDropBaseReferences()
{
	for( int i = 0; i < tr.worlds.Num(); i++ )
	{
		idRenderWorldLocal* world = tr.worlds[i];
		lightSetsWorld_t* lsw = ( world != NULL ) ? world->lightSets : NULL;
		if( lsw == NULL )
		{
			continue;
		}
		// TRACK J ( WP-J30 ): every area, an area with a bounce but no sets too ( Neon's design read of WP-J30, 5 )
		for( int j = 0; j < lsw->areas.Num(); j++ )
		{
			lightSetArea_t& area = lsw->areas[j];
			if( !area.filledBase && !area.bindings && !area.bounceBindings )
			{
				continue;
			}
			idImage* base = ( area.areaNum < world->NumAreas() ) ? world->portalAreas[area.areaNum].lightGrid.irradianceImage : NULL;
			if( base == NULL || area.filledBase.Get() != base->GetTextureHandle().Get() )
			{
				// TRACK J ( the third review of WP-J30, Neon 7 ): the copy holds the old atlas and maybe its bounce: the baked one is drawn
				// until the area's next job fills it again ( it stayed bound, its bounce tiles forgotten, while the area was out of view )
				if( area.areaNum >= 0 && area.areaNum < world->NumAreas() )
				{
					world->portalAreas[area.areaNum].lightGrid.liveIrradianceImage = NULL;
				}
				area.bindings = nullptr;
				area.filledBase = nullptr;
				area.bounceBindings = nullptr;		// it holds the old baked atlas too; the next fill writes every tile
				area.bounceTiles.Clear();
			}
		}
	}
}

// idRenderSystemLocal::Shutdown, first: every world's atlases and buffers given back while the worlds are listed and the images
// and the device live ( Neon's fix check 1: Clear() empties tr.worlds before the back end's Shutdown )
void R_LightSetsShutdownWorlds()
{
	for( int i = 0; i < tr.worlds.Num(); i++ )
	{
		R_LightSetsReleaseWorld( tr.worlds[i] );
	}
}

// the back end's Shutdown: every handle given back while the device lives, every world's too ( J29 review 16 ); made again
// at the next use
void R_LightSetsShutdown()
{
	for( int i = 0; i < tr.worlds.Num(); i++ )
	{
		R_LightSetsReleaseWorld( tr.worlds[i] );
	}
	for( int i = 0; i < 4; i++ )
	{
		lsGpu.shaders[i] = nullptr;
		lsGpu.pipelines[i] = nullptr;
	}
	lsGpu.layout = nullptr;
	lsGpu.dirBuffer = nullptr;
	lsGpu.dirsUp = false;
	lsGpu.state = 0;
	lsLiveLatched = false;
	// TRACK J ( WP-J30 )
	for( int i = 0; i < 2; i++ )
	{
		lsGpu.bounceShaders[i] = nullptr;
		lsGpu.bouncePipelines[i] = nullptr;
	}
	for( int i = 0; i < 4; i++ )
	{
		lsGpu.bounceTimers[i] = nullptr;
		lsGpu.bounceTimerBusy[i] = false;
	}
	lsGpu.bounceLayout = nullptr;
	lsGpu.bounceTileBuffer = nullptr;
	lsGpu.bouncePointBuffer = nullptr;
	lsGpu.bounceState = 0;
	bounceWriteScratch.tiles.Clear();
	bounceWriteScratch.masks.Clear();
	bounceWriteScratch.words.Clear();
	R_BounceShutdown();
}

// R_BakeEnd ( Carbon's review of the fixes 5 ): every world's live atlases given back at a bake's end, where no frame is in flight;
// a probe bake made them in the full form whatever the play's form, and an area that drew its baked atlas from then on kept them
void R_LightSetsBakeEnd()
{
	for( int i = 0; i < tr.worlds.Num(); i++ )
	{
		R_LightSetsReleaseWorld( tr.worlds[i] );
	}
}

// TRACK J ( WP-J30 ): bakeEnvironmentProbes, after it dropped the frame's command list and the GPU is idle: every world's live
// atlases given back before the first capture, so no probe takes run-time bounce whatever the frame it dropped held ( the second
// review of WP-J30, Neon 1: a give-back queued in that frame was lost with it ). The captures make the sets' copies again, without
// bounce ( no bounce is cast in a bake )
void R_LightSetsBakeBegin()
{
	for( int i = 0; i < tr.worlds.Num(); i++ )
	{
		R_LightSetsReleaseWorld( tr.worlds[i] );
	}
}

// reloadShaders ( idRenderBackend::ResetPipelineCache, J29 review 16 ): the programs and pipelines found and made again at the
// next use; the layout, and so every area's binding set, stays
void R_LightSetsResetPrograms()
{
	for( int i = 0; i < 4; i++ )
	{
		lsGpu.shaders[i] = nullptr;
		lsGpu.pipelines[i] = nullptr;
	}
	lsGpu.state = 0;
	// TRACK J ( WP-J30 ): the bounce program too; its layout and buffers stay
	for( int i = 0; i < 2; i++ )
	{
		lsGpu.bounceShaders[i] = nullptr;
		lsGpu.bouncePipelines[i] = nullptr;
	}
	lsGpu.bounceState = 0;
}

// the tile texels' directions, as CalculateLightGridPointJob makes them ( NormalizedOctCoord, FromOctahedral )
static void R_LightSetsTileDirs( idVec3 dirs[LIGHTSETS_TILE_TEXELS] )
{
	for( int y = 0; y < LIGHTSETS_TILE; y++ )
	{
		for( int x = 0; x < LIGHTSETS_TILE; x++ )
		{
			idVec2 oct = NormalizedOctCoord( x, y, LIGHTSETS_TILE );
			dirs[y * LIGHTSETS_TILE + x].FromOctahedral( oct );
		}
	}
}

// which atlas LightGrid::GetIrradianceImage gives ( the back end's draws, the debug views, the ray bake ): a light-grid bake
// reads and writes the baked atlases only ( its captures and its bounces ); a probe bake reads the live ones whatever
// r_lightSets says, so that its probes hold the sets' bounce at the bake's moment ( Neon's design read 5 ); else the word
// of the last light sets command
bool R_LightSetsLive()
{
	if( tr.bake != NULL )
	{
		return !tr.bake->lightGridCapture;
	}
	return lsLiveLatched;
}

// the front end's word for a view: the bake's rule, else r_lightSets; no live atlas where the grid is not drawn ( J29 review
// 10 c )
static bool R_LightSetsWanted()
{
	if( tr.bake != NULL )
	{
		return !tr.bake->lightGridCapture;
	}
	return r_lightSets.GetBool() && r_useLightGrid.GetBool();
}

static float R_LightSetsMax3( const idVec3& v )
{
	return Max( v.x, Max( v.y, v.z ) );
}

// a light's colour at its reference strength that a set can be weighed by: finite and not black ( J29 review, Opus 7: an
// infinite or NaN one was written as "inf" / "nan", which the next load's lexer refused )
static bool R_LightSetsUsableReference( const idVec3& ref )
{
	return !IsNAN( ref ) && R_LightSetsMax3( ref ) >= 0.001f;
}

// the colour a light lights with now ( or at its reference strength ): its stages that pass their condition, each channel
// below 0.001 taken as 0 as R_AddSingleLight takes it; the scales after the registers ( r_lightScale, the cull fade ) are
// left out: the baked base does not follow them
static idVec3 R_LightSetsLightColor( const idRenderLightLocal* light, float time, const float* globalParms, bool reference, idList<float, TAG_RENDER>& regs )
{
	const idMaterial* shader = light->lightShader;
	idVec3 sum( 0.0f, 0.0f, 0.0f );
	if( shader == NULL || shader->GetNumStages() <= 0 )
	{
		return sum;
	}
	regs.SetNum( Max( ( int )EXP_REG_NUM_PREDEFINED, shader->GetNumRegisters() ) );
	if( reference )
	{
		shader->EvaluateRegistersReference( regs.Ptr(), light->parms.shaderParms, globalParms, time );
	}
	else
	{
		shader->EvaluateRegisters( regs.Ptr(), light->parms.shaderParms, globalParms, time, light->parms.referenceSound );
	}
	// TRACK J ( WP-J26, Carbon's review of the fixes 4 ): an emitter at emit_texture 1 is snapped in place, stage by stage, as its view
	// light is ( R_AddSingleLight's snap, then R_SnapColorEmitterStages ): a register one stage's colour shares with a later stage's
	// condition ( a bare parm ) then reads as the interaction pass reads it
	const bool snapInPlace = R_LightUsesEmitterPath( light->parms.emitter ) && light->parms.emitter.textureMode == EMT_COLOR;
	for( int s = 0; s < shader->GetNumStages(); s++ )
	{
		const shaderStage_t* stage = shader->GetStage( s );
		if( !regs[stage->conditionRegister] )
		{
			continue;
		}
		for( int c = 0; c < 3; c++ )
		{
			const float v = regs[stage->color.registers[c]];
			sum[c] += ( v < 0.001f ) ? 0.0f : v;
			if( snapInPlace && v < 0.001f )
			{
				regs[stage->color.registers[c]] = 0.0f;
			}
		}
	}
	return sum;
}

/*
===============================================================================

The bake

===============================================================================
*/

void R_LightSetsCollect( idRenderWorldLocal* world, const renderView_t& view, lightSetBake_t& bake, bool enabled )
{
	bake.sets.Clear();
	bake.baseLights.Clear();
	bake.areaTerms.Clear();

	idHashIndex keyHash;
	int setLights = 0;
	int blackReference = 0;
	idList<float, TAG_RENDER> regs;
	for( int l = 0; l < world->lightDefs.Num(); l++ )
	{
		const idRenderLightLocal* light = world->lightDefs[l];
		if( light == NULL || light->lightShader == NULL )
		{
			continue;
		}
		const int key = light->parms.bounceSet;
		bool setLight = enabled && key != 0 && light->parms.allowLightInViewID == 0 && !light->lightShader->IsFogLight() && !light->lightShader->IsBlendLight();
		// a light black at its reference strength ( "1 - table", a stage whose condition fails at 1 ) cannot be weighed: it stays
		// in the base, baked at the moment as before; so does one whose reference colour is not finite ( review Opus 7: it was
		// written as "inf" or "nan" and the next load stopped )
		idVec3 reference( 0.0f, 0.0f, 0.0f );
		if( setLight )
		{
			reference = R_LightSetsLightColor( light, view.time[0] * 0.001f, view.shaderParms, true, regs );
			if( !R_LightSetsUsableReference( reference ) )
			{
				setLight = false;
				blackReference++;
			}
		}
		if( !setLight )
		{
			bake.baseLights.Append( l );
			continue;
		}
		int s;
		for( s = keyHash.First( key ); s != -1; s = keyHash.Next( s ) )
		{
			if( bake.sets[s].key == key )
			{
				break;
			}
		}
		if( s == -1 )
		{
			s = bake.sets.Num();
			lightSetBakeSet_t& ns = bake.sets.Alloc();
			ns.key = key;
			ns.reach.Clear();
			ns.numProbes = 0;
			ns.refSum.Zero();
			keyHash.Add( key, s );
		}
		lightSetBakeSet_t& set = bake.sets[s];
		set.lights.Append( l );
		lightSetMember_t& member = set.members.Alloc();		// J29 review, Opus 1: the light as the file lists it
		member.id = light->parms.bounceId;
		member.origin = light->parms.origin;
		set.refSum += reference;		// J29 review 3
		setLights++;

		// the reach: the light's bounds grown, its areas and their portal neighbours ( closed or open: a door may open )
		idBounds grown = light->globalLightBounds;
		grown.ExpandSelf( LIGHTSET_REACH_GROWTH );
		set.reach.AddBounds( grown );
		for( const areaReference_t* ref = light->references; ref != NULL; ref = ref->ownerNext )
		{
			if( ref->area == NULL )
			{
				continue;
			}
			set.areas.AddUnique( ref->area->areaNum );
			for( const portal_t* p = ref->area->portals; p != NULL; p = p->next )
			{
				if( p->intoArea >= 0 && p->intoArea < world->NumAreas() )
				{
					set.areas.AddUnique( p->intoArea );
				}
			}
		}
	}
	if( !enabled )
	{
		int keyed = 0;
		for( int l = 0; l < world->lightDefs.Num(); l++ )
		{
			keyed += ( world->lightDefs[l] != NULL && world->lightDefs[l]->parms.bounceSet != 0 ) ? 1 : 0;
		}
		common->Printf( "light sets: none baked ( noLightSets, a light filter, rayBounceBC6H, harmonics or exactSh ); %i keyed lights in the base\n", keyed );
		return;
	}
	for( int s = 0; s < bake.sets.Num(); s++ )
	{
		bake.sets[s].areas.SortWithTemplate( idSort_QuickDefault<int>() );
	}
	common->Printf( "light sets: %i sets of %i lights; %i lights in the base ( %i keyed but black or not finite at their reference strength )\n", bake.sets.Num(), setLights, bake.baseLights.Num(), blackReference );
}

bool R_LightSetsPassBegin( idRenderWorldLocal* world, const lightSetBake_t& bake, int set, lightSetPass_t& pass )
{
	const lightSetBakeSet_t& s = bake.sets[set];
	pass.set = set;
	pass.numProbes = 0;
	pass.numAreas = 0;
	pass.masks.SetNum( world->NumAreas() );
	pass.counts.SetNum( world->NumAreas() );
	pass.terms.SetNum( world->NumAreas() );
	for( int a = 0; a < world->NumAreas(); a++ )
	{
		pass.masks[a].Clear();
		pass.counts[a] = 0;
		pass.terms[a].Clear();
	}
	for( int i = 0; i < s.areas.Num(); i++ )
	{
		const int a = s.areas[i];
		const LightGrid& grid = world->portalAreas[a].lightGrid;
		const int num = grid.lightGridPoints.Num();
		if( num <= 0 )		// ( <= : GCC's bound warning on the memset below )
		{
			continue;
		}
		pass.masks[a].SetNum( num );
		memset( pass.masks[a].Ptr(), 0, num );
		int count = 0;
		for( int p = 0; p < num; p++ )
		{
			const lightGridPoint_t& pt = grid.lightGridPoints[p];
			if( pt.valid && s.reach.ContainsPoint( pt.origin ) )
			{
				pass.masks[a][p] = 1;
				count++;
			}
		}
		pass.counts[a] = count;
		pass.numProbes += count;
		pass.numAreas += ( count > 0 ) ? 1 : 0;
	}
	return pass.numProbes > 0;
}

/*
==================
R_LightSetsTakeTile

The least-squares fit of a probe's tile by the nine quadratic functions of the direction ( the span of the harmonics of
order 2: LIGHTSETS_TERMS a channel, R_LightSetsBasis ), over the tile's 12 x 12 interior texels in the directions the
bake gives them ( the border repeats them ), less the valid floor every bake texel has ( a probe the set does not light
holds nothing ). The mix evaluates it at every texel of the tile, its border's too.
==================
*/
static void R_LightSetsBasis( const idVec3& n, double b[LIGHTSETS_TERMS] )
{
	b[0] = 1.0;
	b[1] = n.x;
	b[2] = n.y;
	b[3] = n.z;
	b[4] = ( double )n.x * n.y;
	b[5] = ( double )n.y * n.z;
	b[6] = ( double )n.x * n.z;
	b[7] = ( double )n.x * n.x - ( double )n.y * n.y;
	b[8] = 3.0 * n.z * n.z - 1.0;
}

void R_LightSetsTakeTile( lightSetPass_t* pass, int area, int probe, const halfFloat_t* tile )
{
	static bool ready = false;
	static idVec3 dirs[LIGHTSETS_TILE_TEXELS];
	static double inverse[LIGHTSETS_TERMS][LIGHTSETS_TERMS];
	const int border = LIGHTGRID_IRRADIANCE_BORDER_SIZE;
	if( !ready )
	{
		R_LightSetsTileDirs( dirs );
		idMatX m;
		m.SetSize( LIGHTSETS_TERMS, LIGHTSETS_TERMS );
		m.Zero();
		for( int y = border; y < LIGHTSETS_TILE - border; y++ )
		{
			for( int x = border; x < LIGHTSETS_TILE - border; x++ )
			{
				double bas[LIGHTSETS_TERMS];
				R_LightSetsBasis( dirs[y * LIGHTSETS_TILE + x], bas );
				for( int r = 0; r < LIGHTSETS_TERMS; r++ )
				{
					for( int c = 0; c < LIGHTSETS_TERMS; c++ )
					{
						m[r][c] += ( float )( bas[r] * bas[c] );
					}
				}
			}
		}
		if( !m.InverseSelf() )
		{
			common->Error( "light sets: the tile's fit has no inverse" );
		}
		for( int r = 0; r < LIGHTSETS_TERMS; r++ )
		{
			for( int c = 0; c < LIGHTSETS_TERMS; c++ )
			{
				inverse[r][c] = m[r][c];
			}
		}
		ready = true;
	}

	double rhs[3][LIGHTSETS_TERMS];
	memset( rhs, 0, sizeof( rhs ) );
	for( int y = border; y < LIGHTSETS_TILE - border; y++ )
	{
		for( int x = border; x < LIGHTSETS_TILE - border; x++ )
		{
			const int t = y * LIGHTSETS_TILE + x;
			double bas[LIGHTSETS_TERMS];
			R_LightSetsBasis( dirs[t], bas );
			for( int ch = 0; ch < 3; ch++ )
			{
				const double v = Max( 0.0f, F16toF32( tile[t * 3 + ch] ) - LIGHTGRID_VALID_FLOOR );
				for( int k = 0; k < LIGHTSETS_TERMS; k++ )
				{
					rhs[ch][k] += v * bas[k];
				}
			}
		}
	}
	lightSetTerm_t term;
	term.probe = probe;
	term.set = pass->set;
	bool stored = false;
	for( int ch = 0; ch < 3; ch++ )
	{
		for( int r = 0; r < LIGHTSETS_TERMS; r++ )
		{
			double x = 0.0;
			for( int k = 0; k < LIGHTSETS_TERMS; k++ )
			{
				x += inverse[r][k] * rhs[ch][k];
			}
			term.sh[ch * LIGHTSETS_TERMS + r] = ( float )x;
			// the file keeps halfs ( F32toF16 saturates at 65504 and flushes what is under 2^-14 to 0, DrawVert.h )
			stored = stored || F32toF16( term.sh[ch * LIGHTSETS_TERMS + r] ) != 0;
		}
	}
	if( !stored )
	{
		return;		// the set sends nothing here that the file can hold ( J29 review 6: a term of zeros on disk was kept )
	}
	pass->terms[area].Append( term );
}

void R_LightSetsPassEnd( lightSetBake_t& bake, int set, lightSetPass_t& pass )
{
	if( bake.areaTerms.Num() < pass.terms.Num() )
	{
		bake.areaTerms.SetNum( pass.terms.Num() );
	}
	int kept = 0;
	for( int a = 0; a < pass.terms.Num(); a++ )
	{
		for( int t = 0; t < pass.terms[a].Num(); t++ )
		{
			bake.areaTerms[a].Append( pass.terms[a][t] );
			kept++;
		}
	}
	bake.sets[set].numProbes = kept;
	common->Printf( "light set %i: %i of %i probes lit\n", set + 1, kept, pass.numProbes );
}

class idSort_LightSetTerm : public idSort_Quick< lightSetTerm_t, idSort_LightSetTerm >
{
public:
	int Compare( const lightSetTerm_t& a, const lightSetTerm_t& b ) const
	{
		if( a.probe != b.probe )
		{
			return a.probe - b.probe;
		}
		return a.set - b.set;
	}
};

static void R_LightSetsFileName( idStr& name, const char* baseName, int area )
{
	name.Format( "env/%s/area%i_sets.bin", baseName, area );
	// lower-cased as the atlases are ( review Opus 2: the file system folds the case of a file's name, never of a folder's, so a
	// map loaded under another case found its atlases and not its sets files )
	R_BakeImageName( name );
}

// the checksum of the set table a sets file was written for ( each set's key and light count, in order ): a sets file of
// another bake ( other sets, or the same in another order ) is refused at the load ( J29 review 4 )
static unsigned int R_LightSetsTableCRC( const idList<lightSetRun_t, TAG_RENDER>& sets )
{
	unsigned int crc;
	CRC32_InitChecksum( crc );
	const int num = sets.Num();
	CRC32_UpdateChecksum( crc, &num, sizeof( num ) );
	for( int s = 0; s < sets.Num(); s++ )
	{
		CRC32_UpdateChecksum( crc, &sets[s].key, sizeof( sets[s].key ) );
		CRC32_UpdateChecksum( crc, &sets[s].numLights, sizeof( sets[s].numLights ) );
	}
	CRC32_FinishChecksum( crc );
	return crc;
}

static lightSetsWorld_t* R_LightSetsMake( idRenderWorldLocal* world )
{
	R_LightSetsFree( world );
	lightSetsWorld_t* lsw = new( TAG_RENDER ) lightSetsWorld_t;
	lsw->areas.SetNum( world->NumAreas() );
	for( int a = 0; a < world->NumAreas(); a++ )
	{
		lightSetArea_t& area = lsw->areas[a];
		area.areaNum = a;
		area.numTiles = 0;
		area.live = NULL;
		area.liveImages[0] = NULL;
		area.liveImages[1] = NULL;
		area.liveMade = false;
		area.liveTarget = false;
		area.gpuFailed = false;
		// TRACK J ( WP-J30 )
		area.bounceSeenFrame = 0;
		area.bounceSlot = -1;
		area.bounceSlotStamp = -1;
		area.bounceStamp = 0;
		area.bounceLastFrame = 0;
	}
	lsw->bounce = NULL;		// TRACK J ( WP-J30 )
	lsw->bounceStamp = -1;
	lsw->bounceEver = false;
	lsw->bounceHeld.store( false, std::memory_order_release );
	lsw->lightsDirty = true;
	lsw->evalStamp = 0;
	lsw->generation = ++lsGeneration;
	lsw->warned = false;
	lsw->unfound = 0;
	world->lightSets = lsw;
	return lsw;
}

// every set's members in one list, hashed by identity ( J29 review, Opus 1 )
static void R_LightSetsIndexMembers( lightSetsWorld_t* lsw )
{
	lsw->memberRefs.Clear();
	lsw->memberHash.Clear();
	for( int s = 0; s < lsw->sets.Num(); s++ )
	{
		for( int m = 0; m < lsw->sets[s].members.Num(); m++ )
		{
			lsw->memberHash.Add( lsw->sets[s].members[m].id, lsw->memberRefs.Append( idVec2i( s, m ) ) );
		}
	}
	lsw->lightsDirty = true;
}

bool R_LightSetsIsMember( const idRenderWorldLocal* world, int id )
{
	const lightSetsWorld_t* lsw = ( world != NULL ) ? world->lightSets : NULL;
	if( lsw == NULL || id == 0 )
	{
		return false;
	}
	for( int i = lsw->memberHash.First( id ); i != -1; i = lsw->memberHash.Next( i ) )
	{
		const idVec2i& ref = lsw->memberRefs[i];
		if( lsw->sets[ref.x].members[ref.y].id == id )
		{
			return true;
		}
	}
	return false;
}

// what goes up to the GPU, once: each tile's place in the atlas ( the bake's assembly: x by i and k, y by j ), each term's
// coefficients and its set's slot in the area's list
static void R_LightSetsAreaUpload( idRenderWorldLocal* world, lightSetsWorld_t* lsw )
{
	for( int a = 0; a < lsw->areas.Num(); a++ )
	{
		lightSetArea_t& area = lsw->areas[a];
		area.gpuTiles.Clear();
		area.gpuTerms.Clear();
		if( area.terms.Num() == 0 )
		{
			continue;
		}
		for( int f = 0; f < 2; f++ )
		{
			if( area.liveImages[f] == NULL )
			{
				// a standalone image, as the portal sky's ( Framebuffer_NVRHI.cpp ): never loaded from a file, not in the image
				// manager's list ( reloadImages leaves it alone ); its texture made and given back by the back end
				area.liveImages[f] = new idImage( va( "_lightSetsLive%i%s", area.areaNum, f ? "_packed" : "" ) );
				area.liveImages[f]->DeferredPurgeImage();
			}
		}
		const LightGrid& g = world->portalAreas[a].lightGrid;
		const int gridStep1 = g.lightGridBounds[0];
		const int gridStep2 = g.lightGridBounds[0] * g.lightGridBounds[1];
		area.gpuTiles.SetNum( area.numTiles * 4 );
		area.gpuTerms.SetNum( area.terms.Num() * LIGHTSETS_GPU_TERM );
		int tile = -1;
		int lastProbe = -1;
		for( int t = 0; t < area.terms.Num(); t++ )
		{
			const lightSetTerm_t& term = area.terms[t];
			if( term.probe != lastProbe )
			{
				tile++;
				lastProbe = term.probe;
				const int i = term.probe % gridStep1;
				const int jj = ( term.probe / gridStep1 ) % g.lightGridBounds[1];
				const int k = term.probe / gridStep2;
				area.gpuTiles[tile * 4 + 0] = ( uint32 )( ( i + k * gridStep1 ) * LIGHTSETS_TILE );
				area.gpuTiles[tile * 4 + 1] = ( uint32 )( jj * LIGHTSETS_TILE );
				area.gpuTiles[tile * 4 + 2] = ( uint32 )t;
				area.gpuTiles[tile * 4 + 3] = 0;
			}
			area.gpuTiles[tile * 4 + 3]++;
			float packed[LIGHTSETS_GPU_TERM * 4];
			memset( packed, 0, sizeof( packed ) );
			for( int k = 0; k < LIGHTSETS_TERMS * 3; k++ )
			{
				packed[k] = term.sh[k];
			}
			const uint32 slotU = ( uint32 )area.sets.FindIndex( term.set );
			memcpy( &packed[LIGHTSETS_TERMS * 3], &slotU, sizeof( slotU ) );
			for( int q = 0; q < LIGHTSETS_GPU_TERM; q++ )
			{
				area.gpuTerms[t * LIGHTSETS_GPU_TERM + q].Set( packed[q * 4 + 0], packed[q * 4 + 1], packed[q * 4 + 2], packed[q * 4 + 3] );
			}
		}
	}
}

// the areas' sets, each set once, and the tile count
static void R_LightSetsAreaIndex( lightSetsWorld_t* lsw )
{
	lsw->areasWithSets.Clear();
	for( int a = 0; a < lsw->areas.Num(); a++ )
	{
		lightSetArea_t& area = lsw->areas[a];
		area.sets.Clear();
		area.numTiles = 0;
		if( area.terms.Num() == 0 )
		{
			continue;
		}
		area.terms.SortWithTemplate( idSort_LightSetTerm() );
		int lastProbe = -1;
		for( int t = 0; t < area.terms.Num(); t++ )
		{
			area.sets.AddUnique( area.terms[t].set );
			if( area.terms[t].probe != lastProbe )
			{
				area.numTiles++;
				lastProbe = area.terms[t].probe;
			}
		}
		lsw->areasWithSets.Append( a );
	}
}

// the bake's sets made the world's, in memory ( the .lightgrid's block and the run time read them ); none: the world's go
void R_LightSetsInstall( idRenderWorldLocal* world, const lightSetBake_t& bake )
{
	if( bake.sets.Num() == 0 )
	{
		R_LightSetsFree( world );
		R_LightSetsEnsureWorld( world );		// TRACK J ( WP-J30 ): the bounce's record again ( the review of WP-J30, Neon 5 )
		return;
	}
	lightSetsWorld_t* lsw = R_LightSetsMake( world );
	lsw->sets.SetNum( bake.sets.Num() );
	for( int s = 0; s < bake.sets.Num(); s++ )
	{
		lightSetRun_t& run = lsw->sets[s];
		run.key = bake.sets[s].key;
		run.numLights = bake.sets[s].lights.Num();
		run.numProbes = bake.sets[s].numProbes;
		run.ref = bake.sets[s].refSum * ( 1.0f / Max( 1, run.numLights ) );		// J29 review 3
		run.areas = bake.sets[s].areas;
		run.members = bake.sets[s].members;		// J29 review, Opus 1
		run.weight.Zero();
		run.evalStamp = -1;
	}
	R_LightSetsIndexMembers( lsw );
	for( int a = 0; a < bake.areaTerms.Num() && a < lsw->areas.Num(); a++ )
	{
		lsw->areas[a].terms = bake.areaTerms[a];
	}
	R_LightSetsAreaIndex( lsw );
	// the run time reads the halves the files hold, not the bake's floats
	for( int a = 0; a < lsw->areas.Num(); a++ )
	{
		for( int t = 0; t < lsw->areas[a].terms.Num(); t++ )
		{
			for( int k = 0; k < LIGHTSETS_TERMS * 3; k++ )
			{
				lsw->areas[a].terms[t].sh[k] = F16toF32( F32toF16( lsw->areas[a].terms[t].sh[k] ) );
			}
		}
	}
	R_LightSetsAreaUpload( world, lsw );
}

lightSetsWorld_t* R_LightSetsDetach( idRenderWorldLocal* world )
{
	lightSetsWorld_t* before = world->lightSets;
	world->lightSets = NULL;		// R_LightSetsInstall's R_LightSetsMake then frees nothing
	return before;
}

void R_LightSetsCommit( idRenderWorldLocal* world, lightSetsWorld_t* before, bool keepNew )
{
	lightSetsWorld_t* fresh = world->lightSets;
	world->lightSets = keepNew ? before : fresh;
	R_LightSetsFree( world );		// the one that goes, its live atlases given back with it
	world->lightSets = keepNew ? fresh : before;
	if( world->lightSets != NULL )
	{
		world->lightSets->lightsDirty = true;
	}
	R_LightSetsEnsureWorld( world );		// TRACK J ( WP-J30 ): a bounce lights any area with a grid, sets or none
}

// one sets file an area with sets, each under "<name>.tmp" ( its name appended to staged ), every byte written and drained
// ( Carbon's review of the fixes 8: the bake renames its files into place only when every write succeeded ); false: one was
// not. The temporary files written are in staged either way, for the caller to remove
bool R_LightSetsWriteStaged( const idRenderWorldLocal* world, const char* baseName, idStrList& staged )
{
	const lightSetsWorld_t* lsw = world->lightSets;
	if( lsw == NULL )
	{
		return true;
	}
	const unsigned int tableCRC = R_LightSetsTableCRC( lsw->sets );
	for( int a = 0; a < lsw->areas.Num(); a++ )
	{
		const lightSetArea_t& area = lsw->areas[a];
		if( area.terms.Num() == 0 )
		{
			continue;
		}
		idStr name;
		R_LightSetsFileName( name, baseName, a );
		staged.Append( name );
		idFile* fp = fileSystem->OpenFileWrite( va( "%s.tmp", name.c_str() ), "fs_basepath" );
		if( fp == NULL )
		{
			common->Warning( "light sets: could not open %s.tmp", name.c_str() );
			return false;
		}
		fp->WriteBig( LIGHTSETS_FILE_MAGIC );
		fp->WriteBig( LIGHTSETS_FILE_VERSION );
		fp->WriteBig( a );
		fp->WriteBig( tableCRC );
		fp->WriteBig( area.terms.Num() );
		for( int t = 0; t < area.terms.Num(); t++ )
		{
			const lightSetTerm_t& term = area.terms[t];
			fp->WriteBig( term.probe );
			fp->WriteBig( term.set );
			for( int k = 0; k < LIGHTSETS_TERMS * 3; k++ )
			{
				const halfFloat_t h = F32toF16( term.sh[k] );
				fp->WriteBig( h );
			}
		}
		// the length counts the bytes each write took; FlushChecked drains them ( off Windows ) and asks for a write error
		const bool whole = ( int64 )fp->Length() == LIGHTSETS_FILE_HEADER + ( int64 )area.terms.Num() * LIGHTSETS_FILE_TERM && fp->FlushChecked();
		fileSystem->CloseFile( fp );
		if( !whole )
		{
			common->Warning( "light sets: %s.tmp was not written in full", name.c_str() );
			return false;
		}
	}
	return true;
}

// after the staged files are in place: the sets file of an area with no sets now ( an older bake's ) removed
void R_LightSetsRemoveStale( const idRenderWorldLocal* world, const char* baseName )
{
	const lightSetsWorld_t* lsw = world->lightSets;
	int removed = 0;
	for( int a = 0; a < world->NumAreas(); a++ )
	{
		if( lsw != NULL && a < lsw->areas.Num() && lsw->areas[a].terms.Num() > 0 )
		{
			continue;
		}
		idStr name;
		R_LightSetsFileName( name, baseName, a );
		if( fileSystem->GetTimestamp( name.c_str() ) != FILE_NOT_FOUND_TIMESTAMP )
		{
			fileSystem->RemoveFile( name.c_str() );
			removed++;
		}
	}
	common->Printf( "light sets: %i sets, %i older sets files removed\n", ( lsw != NULL ) ? lsw->sets.Num() : 0, removed );
}

/*
===============================================================================

The files

===============================================================================
*/

bool R_LightSetsWorldHasSets( const idRenderWorldLocal* world )
{
	return world->lightSets != NULL && world->lightSets->sets.Num() > 0;
}

void R_LightSetsWriteBlock( idFile* fp, const idRenderWorldLocal* world )
{
	if( !R_LightSetsWorldHasSets( world ) )
	{
		return;
	}
	const lightSetsWorld_t* lsw = world->lightSets;
	fp->WriteFloatString( "lightSets { /* numSets = */ %i\n", lsw->sets.Num() );
	for( int s = 0; s < lsw->sets.Num(); s++ )
	{
		const lightSetRun_t& set = lsw->sets[s];
		fp->WriteFloatString( "\t/* key = */ %u /* lights = */ %i /* probes = */ %i /* ref = */ %.9g %.9g %.9g /* areas = */ %i", ( unsigned int )set.key, set.numLights, set.numProbes,
							  set.ref.x, set.ref.y, set.ref.z, set.areas.Num() );
		for( int i = 0; i < set.areas.Num(); i++ )
		{
			fp->WriteFloatString( " %i", set.areas[i] );
		}
		// J29 review, Opus 1: the set's lights, each its identity and its origin ( version 7 )
		fp->WriteFloatString( " /* members = */ %i", set.members.Num() );
		for( int m = 0; m < set.members.Num(); m++ )
		{
			fp->WriteFloatString( " %u %.9g %.9g %.9g", ( unsigned int )set.members[m].id, set.members[m].origin.x, set.members[m].origin.y, set.members[m].origin.z );
		}
		fp->WriteFloatString( "\n" );
	}
	fp->WriteFloatString( "}\n\n" );
}

static void R_LightSetsWriteBinarySets( idFile* out, const lightSetsWorld_t* lsw )
{
	out->WriteString( "lightSets" );
	out->WriteBig( lsw->sets.Num() );
	for( int s = 0; s < lsw->sets.Num(); s++ )
	{
		const lightSetRun_t& set = lsw->sets[s];
		out->WriteBig( set.key );
		out->WriteBig( set.numLights );
		out->WriteBig( set.numProbes );
		out->WriteBig( set.ref.x );
		out->WriteBig( set.ref.y );
		out->WriteBig( set.ref.z );
		out->WriteBig( set.areas.Num() );
		for( int i = 0; i < set.areas.Num(); i++ )
		{
			out->WriteBig( set.areas[i] );
		}
		// the cache of either version holds the members ( a version-6 file's none ): its magic is version 7's ( Opus 1 )
		out->WriteBig( set.members.Num() );
		for( int m = 0; m < set.members.Num(); m++ )
		{
			out->WriteBig( set.members[m].id );
			out->WriteBig( set.members[m].origin.x );
			out->WriteBig( set.members[m].origin.y );
			out->WriteBig( set.members[m].origin.z );
		}
	}
}

void R_LightSetsParseBlock( idLexer* src, idFile* cacheOut, idRenderWorldLocal* world, bool withMembers )
{
	src->ExpectTokenString( "{" );
	// one block of at least one set: the bake writes no other ( J29 review 4: a block of none made a cache whose magic said
	// there were none and whose entries held one; a second block replaced the first and wrote a second entry )
	if( world->lightSets != NULL )
	{
		src->Error( "lightSets: a second lightSets block" );
		return;
	}
	const int numSets = src->ParseInt();
	if( numSets <= 0 || numSets > MAX_RENDER_LIGHT_DEFS )
	{
		src->Error( "lightSets: bad set count %i", numSets );
		return;
	}
	lightSetsWorld_t* lsw = R_LightSetsMake( world );
	lsw->sets.SetNum( numSets );
	for( int s = 0; s < numSets; s++ )
	{
		lightSetRun_t& set = lsw->sets[s];
		idToken token;
		src->ExpectTokenType( TT_NUMBER, TT_INTEGER, &token );
		set.key = ( int )token.GetUnsignedLongValue();
		set.numLights = src->ParseInt();
		set.numProbes = src->ParseInt();
		set.ref.x = src->ParseFloat();
		set.ref.y = src->ParseFloat();
		set.ref.z = src->ParseFloat();
		const int numAreas = src->ParseInt();
		if( numAreas < 0 || numAreas > world->NumAreas() )
		{
			src->Error( "lightSets: set %i has a bad area count %i", s, numAreas );
			return;
		}
		set.areas.SetNum( numAreas );
		for( int i = 0; i < numAreas; i++ )
		{
			set.areas[i] = src->ParseInt();
			if( set.areas[i] < 0 || set.areas[i] >= world->NumAreas() )
			{
				src->Error( "lightSets: set %i names a bad area %i", s, set.areas[i] );
				return;
			}
		}
		if( withMembers )		// J29 review, Opus 1
		{
			const int numMembers = src->ParseInt();
			if( numMembers < 0 || numMembers > MAX_RENDER_LIGHT_DEFS )
			{
				src->Error( "lightSets: set %i has a bad light count %i", s, numMembers );
				return;
			}
			set.members.SetNum( numMembers );
			for( int m = 0; m < numMembers; m++ )
			{
				src->ExpectTokenType( TT_NUMBER, TT_INTEGER, &token );
				set.members[m].id = ( int )token.GetUnsignedLongValue();
				set.members[m].origin.x = src->ParseFloat();
				set.members[m].origin.y = src->ParseFloat();
				set.members[m].origin.z = src->ParseFloat();
			}
		}
		set.weight.Zero();
		set.evalStamp = -1;
	}
	src->ExpectTokenString( "}" );
	R_LightSetsIndexMembers( lsw );
	if( cacheOut != NULL )
	{
		R_LightSetsWriteBinarySets( cacheOut, lsw );
	}
}

void R_LightSetsReadBinary( idFile* file, idRenderWorldLocal* world, bool withMembers )
{
	int numSets = 0;
	file->ReadBig( numSets );
	if( world->lightSets != NULL )
	{
		idLib::Error( "ReadBinaryLightSets: a second lightSets entry" );
		return;
	}
	if( numSets <= 0 || numSets > MAX_RENDER_LIGHT_DEFS )
	{
		idLib::Error( "ReadBinaryLightSets: bad set count %i", numSets );
		return;
	}
	lightSetsWorld_t* lsw = R_LightSetsMake( world );
	lsw->sets.SetNum( numSets );
	for( int s = 0; s < numSets; s++ )
	{
		lightSetRun_t& set = lsw->sets[s];
		int numAreas = 0;
		file->ReadBig( set.key );
		file->ReadBig( set.numLights );
		file->ReadBig( set.numProbes );
		file->ReadBig( set.ref.x );
		file->ReadBig( set.ref.y );
		file->ReadBig( set.ref.z );
		file->ReadBig( numAreas );
		if( numAreas < 0 || numAreas > world->NumAreas() )
		{
			idLib::Error( "ReadBinaryLightSets: set %i has a bad area count %i", s, numAreas );
			return;
		}
		set.areas.SetNum( numAreas );
		for( int i = 0; i < numAreas; i++ )
		{
			file->ReadBig( set.areas[i] );
			// as the text's parse ( J29 review 4: R_LightSetsLoadTerms indexes by it )
			if( set.areas[i] < 0 || set.areas[i] >= world->NumAreas() )
			{
				idLib::Error( "ReadBinaryLightSets: set %i names a bad area %i", s, set.areas[i] );
				return;
			}
		}
		if( withMembers )		// J29 review, Opus 1
		{
			int numMembers = 0;
			file->ReadBig( numMembers );
			if( numMembers < 0 || numMembers > MAX_RENDER_LIGHT_DEFS )
			{
				idLib::Error( "ReadBinaryLightSets: set %i has a bad light count %i", s, numMembers );
				return;
			}
			set.members.SetNum( numMembers );
			for( int m = 0; m < numMembers; m++ )
			{
				file->ReadBig( set.members[m].id );
				file->ReadBig( set.members[m].origin.x );
				file->ReadBig( set.members[m].origin.y );
				file->ReadBig( set.members[m].origin.z );
			}
		}
		set.weight.Zero();
		set.evalStamp = -1;
	}
	R_LightSetsIndexMembers( lsw );
}

void R_LightSetsLoadTerms( idRenderWorldLocal* world )
{
	lightSetsWorld_t* lsw = world->lightSets;
	if( lsw == NULL || lsw->sets.Num() == 0 )
	{
		return;
	}
	idStrStatic< MAX_OSPATH > baseName = world->mapName;
	baseName.StripFileExtension();
	idList<bool, TAG_RENDER> wanted;
	wanted.SetNum( world->NumAreas() );
	memset( wanted.Ptr(), 0, wanted.Num() * sizeof( bool ) );
	for( int s = 0; s < lsw->sets.Num(); s++ )
	{
		for( int i = 0; i < lsw->sets[s].areas.Num(); i++ )
		{
			wanted[lsw->sets[s].areas[i]] = true;
		}
	}
	int files = 0;
	int terms = 0;
	const unsigned int tableCRC = R_LightSetsTableCRC( lsw->sets );
	for( int a = 0; a < world->NumAreas(); a++ )
	{
		lsw->areas[a].terms.Clear();
		if( !wanted[a] )
		{
			continue;
		}
		idStr name;
		R_LightSetsFileName( name, baseName.c_str(), a );
		idFileLocal file( fileSystem->OpenFileRead( name.c_str() ) );
		if( file == NULL )
		{
			continue;		// a set that lights no probe of this area
		}
		int magic = 0, version = 0, areaNum = -1, num = 0;
		unsigned int fileCRC = 0;
		file->ReadBig( magic );
		file->ReadBig( version );
		file->ReadBig( areaNum );
		file->ReadBig( fileCRC );
		file->ReadBig( num );
		const int numPoints = world->portalAreas[a].lightGrid.lightGridPoints.Num();
		const int* gridBounds = world->portalAreas[a].lightGrid.lightGridBounds;
		// J29 review 4: the sizes in 64 bits, the file's length exact ( a short file left terms of zeros ), and the set table
		// the file was written for the one the .lightgrid holds ( a sets file of another bake would fit other sets )
		if( magic != LIGHTSETS_FILE_MAGIC || version != LIGHTSETS_FILE_VERSION || areaNum != a || num < 0 || ( int64 )num > ( int64 )numPoints * lsw->sets.Num() ||
				( int64 )file->Length() != LIGHTSETS_FILE_HEADER + ( int64 )num * LIGHTSETS_FILE_TERM ||
				gridBounds[0] <= 0 || gridBounds[1] <= 0 || gridBounds[2] <= 0 ||		// Neon's third read: a malformed grid's bounds
				( int64 )gridBounds[0] * gridBounds[1] * gridBounds[2] != numPoints )		// review Qwen B1: a probe placed by the grid's bounds
		{
			common->Warning( "%s is not a light sets file of area %i ( or is cut short ); its sets are left out", name.c_str(), a );
			continue;
		}
		if( fileCRC != tableCRC )
		{
			common->Warning( "%s was written for other light sets than %s.lightgrid holds ( a sets file of another bake ); its sets are left out", name.c_str(), baseName.c_str() );
			continue;
		}
		lsw->areas[a].terms.SetNum( num );
		bool bad = false;
		for( int t = 0; t < num; t++ )
		{
			lightSetTerm_t& term = lsw->areas[a].terms[t];
			file->ReadBig( term.probe );
			file->ReadBig( term.set );
			for( int k = 0; k < LIGHTSETS_TERMS * 3; k++ )
			{
				halfFloat_t h = 0;
				file->ReadBig( h );
				term.sh[k] = F16toF32( h );
				bad = bad || ( h & 0x7C00 ) == 0x7C00;		// an infinity or a NaN ( Neon's read of the fixes 9 )
			}
			bad = bad || term.probe < 0 || term.probe >= numPoints || term.set < 0 || term.set >= lsw->sets.Num();
		}
		if( bad )
		{
			common->Warning( "%s names a probe or a set that is not there, or holds a value that is not finite; its sets are left out", name.c_str() );
			lsw->areas[a].terms.Clear();
			continue;
		}
		files++;
		terms += num;
	}
	R_LightSetsAreaIndex( lsw );
	R_LightSetsAreaUpload( world, lsw );
	common->Printf( "light sets: %i sets, %i areas, %i probe terms ( %i files )\n", lsw->sets.Num(), lsw->areasWithSets.Num(), terms, files );
}

// the world's free, its light grid set up again, a bake's new sets: points where no frame is in flight
void R_LightSetsFree( idRenderWorldLocal* world )
{
	R_BounceForgetLattices( world );		// TRACK J ( WP-J30 ): no packed lattice of a freed world kept ( the second review of WP-J30, Neon 15 )
	lightSetsWorld_t* lsw = world->lightSets;
	if( lsw == NULL )
	{
		return;
	}
	R_LightSetsReleaseWorld( world );
	for( int a = 0; a < lsw->areas.Num(); a++ )
	{
		delete lsw->areas[a].liveImages[0];
		delete lsw->areas[a].liveImages[1];
		lsw->areas[a].liveImages[0] = NULL;
		lsw->areas[a].liveImages[1] = NULL;
		lsw->areas[a].live = NULL;
	}
	delete lsw;
	world->lightSets = NULL;
}

/*
===============================================================================

The run time

===============================================================================
*/

/*
==================
R_LightSetsRebuildLights

Each set's lights now ( J29 review, Opus 1 ): a set takes the lights the bake listed, found by their identity
( renderLight_t::bounceId, the entity's name ) or else, for a light whose name changed, by its origin; whatever its key,
colour or name says now, a light stays in the set whose bounce the bake gave it. Each pass is global ( Carbon's review of
the fixes, 1 and 3 ): every candidate pair of a light and a member is listed, and the pairs are taken in this order: a pair
whose set has the light's own key before any other, then the nearest, so no light takes a member because it comes first in
lightDefs ( the identity pass too: two lights of one identity are a hash's collision, and its own key is the stronger sign ). A
version-6 file lists no lights: its sets hold none, and the area draws its baked atlas until the grid is baked again ( the
review's finding 2: its key matching is gone; version 6 was made only by this package's first builds ). The first rebuild
after a load warns once when a set misses a light, a light took a missing light's member with another key, or a light that
changes is in no set: the grid was baked before those lights were edited.
==================
*/
// a light that can carry a set's bounce: one the bake would bake ( R_LightSetsCollect's filter, the key aside ); a set's light
// edited into a fog or blend light, or one kept to a view, is no longer taken into its set ( Neon's third read, bite 12 item 2 )
static bool R_LightSetsCanCarry( const idRenderLightLocal* light )
{
	return light->parms.allowLightInViewID == 0 && light->lightShader != NULL && !light->lightShader->IsFogLight() && !light->lightShader->IsBlendLight();
}

static bool R_LightSetsKeyedForSet( const idRenderLightLocal* light )
{
	return light->parms.bounceSet != 0 && R_LightSetsCanCarry( light );
}

class idSort_LightSetPair : public idSort_Quick< lightSetPair_t, idSort_LightSetPair >
{
public:
	int Compare( const lightSetPair_t& a, const lightSetPair_t& b ) const
	{
		if( a.otherKey != b.otherKey )
		{
			return a.otherKey - b.otherKey;
		}
		if( a.distSqr != b.distSqr )
		{
			return ( a.distSqr < b.distSqr ) ? -1 : 1;
		}
		if( a.light != b.light )
		{
			return a.light - b.light;
		}
		return a.member - b.member;
	}
};

static void R_LightSetsAddPair( lightSetsWorld_t* lsw, int l, const idRenderLightLocal* light, int member, float distSqr )
{
	lightSetPair_t& pair = lsw->pairs.Alloc();
	pair.light = l;
	pair.member = member;
	pair.otherKey = ( lsw->sets[lsw->memberRefs[member].x].key == light->parms.bounceSet ) ? 0 : 1;
	pair.distSqr = ( distSqr >= 0.0f && distSqr < idMath::INFINITUM ) ? distSqr : idMath::INFINITUM;		// a NaN origin sorts last ( Neon 5: the sort needs an order )
}

// the listed pairs taken in their order, each light and each member once; returns how many were of another key
static int R_LightSetsTakePairs( lightSetsWorld_t* lsw, byte how )
{
	lsw->pairs.SortWithTemplate( idSort_LightSetPair() );
	int otherKey = 0;
	for( int p = 0; p < lsw->pairs.Num(); p++ )
	{
		const lightSetPair_t& pair = lsw->pairs[p];
		if( lsw->heldBy[pair.light] != LIGHTSET_HELD_NONE || lsw->found[pair.member] )
		{
			continue;
		}
		lsw->heldBy[pair.light] = how;
		lsw->found[pair.member] = true;
		lsw->unfound--;
		lsw->sets[lsw->memberRefs[pair.member].x].lightDefs.Append( pair.light );
		otherKey += pair.otherKey;
	}
	lsw->pairs.SetNum( 0 );		// the storage kept for the next pass
	return otherKey;
}

static void R_LightSetsRebuildLights( idRenderWorldLocal* world, lightSetsWorld_t* lsw, const renderView_t& view )
{
	for( int s = 0; s < lsw->sets.Num(); s++ )
	{
		lsw->sets[s].lightDefs.SetNum( 0 );
	}
	// ( loops, not memsets: an empty list has no storage, Neon's third read )
	lsw->heldBy.SetNum( world->lightDefs.Num() );
	for( int l = 0; l < lsw->heldBy.Num(); l++ )
	{
		lsw->heldBy[l] = LIGHTSET_HELD_NONE;
	}
	lsw->found.SetNum( lsw->memberRefs.Num() );
	for( int i = 0; i < lsw->found.Num(); i++ )
	{
		lsw->found[i] = false;
	}
	lsw->unfound = lsw->found.Num();
	lsw->pairs.SetNum( 0 );

	// by identity; two lights or two members of one identity ( a hash's collision ) pair by key, then by the nearest
	for( int l = 0; l < world->lightDefs.Num(); l++ )
	{
		const idRenderLightLocal* light = world->lightDefs[l];
		if( light == NULL || light->parms.bounceId == 0 || !R_LightSetsCanCarry( light ) )
		{
			continue;
		}
		for( int i = lsw->memberHash.First( light->parms.bounceId ); i != -1; i = lsw->memberHash.Next( i ) )
		{
			const lightSetMember_t& member = lsw->sets[lsw->memberRefs[i].x].members[lsw->memberRefs[i].y];
			if( member.id == light->parms.bounceId )
			{
				R_LightSetsAddPair( lsw, l, light, i, ( member.origin - light->parms.origin ).LengthSqr() );
			}
		}
	}
	R_LightSetsTakePairs( lsw, LIGHTSET_HELD_ID );

	// by place: a keyed light no set holds, within a unit of a member no light holds, and not black at its reference
	// strength ( a "1 - table" partner at a cross-fade's spot is the base's: it never takes its partner's member ). A light of
	// another key may take a member ( a renamed "bounce_set 1" or switched light: its key is a hash of its name ), and each
	// such take is counted in the load's warning: a deleted light replaced by a new one at its spot is never silent
	int otherKey = 0;
	if( lsw->unfound > 0 )
	{
		lsw->unfoundList.SetNum( 0 );		// the members no light holds, once ( Neon's read of the fixes 6: not every member a light )
		for( int i = 0; i < lsw->found.Num(); i++ )
		{
			if( !lsw->found[i] )
			{
				lsw->unfoundList.Append( i );
			}
		}
		for( int l = 0; l < world->lightDefs.Num(); l++ )
		{
			const idRenderLightLocal* light = world->lightDefs[l];
			if( light == NULL || lsw->heldBy[l] != LIGHTSET_HELD_NONE || !R_LightSetsKeyedForSet( light ) )
			{
				continue;
			}
			const int firstPair = lsw->pairs.Num();
			for( int u = 0; u < lsw->unfoundList.Num(); u++ )
			{
				const int i = lsw->unfoundList[u];
				const float distSqr = ( lsw->sets[lsw->memberRefs[i].x].members[lsw->memberRefs[i].y].origin - light->parms.origin ).LengthSqr();
				if( distSqr < 1.0f )
				{
					R_LightSetsAddPair( lsw, l, light, i, distSqr );
				}
			}
			if( lsw->pairs.Num() > firstPair && !R_LightSetsUsableReference( R_LightSetsLightColor( light, view.time[0] * 0.001f, view.shaderParms, true, lsw->regs ) ) )
			{
				lsw->pairs.SetNum( firstPair );
			}
		}
		otherKey = R_LightSetsTakePairs( lsw, LIGHTSET_HELD_PLACE );
	}

	for( int s = 0; s < lsw->sets.Num(); s++ )
	{
		lightSetRun_t& set = lsw->sets[s];
		set.varies = false;
		for( int i = 0; i < set.lightDefs.Num(); i++ )
		{
			const idRenderLightLocal* light = world->lightDefs[set.lightDefs[i]];
			set.varies = set.varies || ( light->lightShader != NULL && light->lightShader->LightStrengthVaries() != 0 ) || ( light->parms.emitter.enabled && light->parms.emitter.effect != 0 );
		}
	}

	// the load's one warning: a set none of whose lights is there, a member taken by a light of another key, and lights that
	// change but are in no set ( keyed, not black at their reference strength: those the bake keeps in the base )
	if( !lsw->warned )
	{
		lsw->warned = true;
		int emptySets = 0;
		for( int s = 0; s < lsw->sets.Num(); s++ )
		{
			emptySets += ( lsw->sets[s].lightDefs.Num() == 0 ) ? 1 : 0;
		}
		int loose = 0;
		for( int l = 0; l < world->lightDefs.Num(); l++ )
		{
			const idRenderLightLocal* light = world->lightDefs[l];
			if( light == NULL || lsw->heldBy[l] != LIGHTSET_HELD_NONE || !R_LightSetsKeyedForSet( light ) )
			{
				continue;
			}
			const idVec3 ref = R_LightSetsLightColor( light, view.time[0] * 0.001f, view.shaderParms, true, lsw->regs );
			loose += R_LightSetsUsableReference( ref ) ? 1 : 0;
		}
		if( lsw->memberRefs.Num() == 0 )
		{
			common->Warning( "light sets: the light grid is version 6 and lists no set's lights: its %i sets are left out ( the baked atlas without their bounce is drawn ); re-bake the grid", lsw->sets.Num() );
		}
		else if( emptySets > 0 || lsw->unfound > 0 || otherKey > 0 || loose > 0 )		// a lamp missing from a set of two dims it ( Neon 3 )
		{
			common->Warning( "light sets: %i of %i sets found none of their lights, %i of the sets' %i lights are missing, %i lights took a missing light's set at its place with another key, and %i lights that change are in no set: the light grid was baked before these lights were edited ( or a light is hidden ); re-bake the grid",
							 emptySets, lsw->sets.Num(), lsw->unfound, lsw->memberRefs.Num(), otherKey, loose );
		}
	}
	lsw->lightsDirty = false;
}

/*
==================
R_LightSetsLightUpdated, R_LightSetsLightFreed

RenderWorld.cpp's UpdateLightDef and FreeLightDef ( Carbon's review of the fixes, 7 ): the sets' lists are rebuilt only when
the change can change what a set holds, read from the last rebuild ( heldBy, unfound ). A set light found by its identity
that moves every tic ( bound to a mover, moved by a script ) or a colour update rebuilds nothing.
==================
*/
void R_LightSetsLightUpdated( idRenderWorldLocal* world, const idRenderLightLocal* light, bool created, const lightSetsLightWas_t& was )
{
	lightSetsWorld_t* lsw = ( world != NULL ) ? world->lightSets : NULL;
	if( lsw == NULL || lsw->lightsDirty )
	{
		return;
	}
	const renderLight_t& p = light->parms;
	const byte held = ( light->index >= 0 && light->index < lsw->heldBy.Num() ) ? lsw->heldBy[light->index] : LIGHTSET_HELD_NONE;
	// what each test reads is named, not the engine's reshape flag: a light with no material fails its material test on every
	// update, a colour change included ( Neon's read of the fixes 6 )
	const bool keyed = p.bounceSet != 0;
	const bool mayTake = keyed && lsw->unfound > 0;		// a keyed light that may take a member no light holds
	bool dirty;
	if( created )
	{
		dirty = R_LightSetsIsMember( world, p.bounceId ) || mayTake;
	}
	else if( p.bounceSet != was.bounceSet || p.bounceId != was.bounceId || p.allowLightInViewID != was.allowLightInViewID )
	{
		// its key, identity or view: only a light a set holds, a keyed one or a listed identity
		dirty = held != LIGHTSET_HELD_NONE || keyed || was.bounceSet != 0 || R_LightSetsIsMember( world, p.bounceId );
	}
	else
	{
		const bool shaderChanged = p.shader != was.shader;
		const bool moved = p.origin != was.origin;
		const bool effectChanged = ( p.emitter.enabled && p.emitter.effect != 0 ) != was.effect;
		// a held light: by its material ( a fog or blend light now, or a reference colour that changed ) and its emitter effect
		// ( the set's varies ); one held by its place also by moving. A light no set holds: a listed identity whose material can
		// carry a set again ( Neon 4.1 ), a keyed one that moved or changed its material while a member is unfound
		dirty = ( held != LIGHTSET_HELD_NONE && ( shaderChanged || effectChanged ) ) || ( held == LIGHTSET_HELD_PLACE && moved ) ||
				( held == LIGHTSET_HELD_NONE && ( ( shaderChanged && R_LightSetsIsMember( world, p.bounceId ) ) || ( mayTake && ( moved || shaderChanged ) ) ) );
	}
	lsw->lightsDirty = dirty;
}

void R_LightSetsLightFreed( idRenderWorldLocal* world, const idRenderLightLocal* light )
{
	lightSetsWorld_t* lsw = ( world != NULL ) ? world->lightSets : NULL;
	if( lsw != NULL && light->index >= 0 && light->index < lsw->heldBy.Num() && lsw->heldBy[light->index] != LIGHTSET_HELD_NONE )
	{
		lsw->lightsDirty = true;		// its set lets it go ( and its slot may be given to a new light )
	}
}

/*
==================
R_LightSetsWeight

The set's strength now against the bake's: per channel the sum of its lights' colours now over the bake's reference colour
( the file's, J29 review 3 ), divided by the count of lights the set had at the bake or has now, whichever is more ( a
light that went takes its share; a light spawned since with the same key cannot raise the set above its lights' own
strength, J29 review 7 ). The test cvars are left out in a bake ( J29 review 10 b ).
==================
*/
// a weight the mix can take: 0 to the half's largest, a NaN as 0 ( NaN keys: the GPU would spread a NaN over the tile )
static void R_LightSetsFiniteWeight( idVec3& w )
{
	for( int c = 0; c < 3; c++ )
	{
		w[c] = ( w[c] > 0.0f ) ? Min( w[c], 65504.0f ) : 0.0f;
	}
}

static void R_LightSetsWeight( idRenderWorldLocal* world, lightSetRun_t& set, const renderView_t& view, idList<float, TAG_RENDER>& regs )
{
	idVec3 sum( 0.0f, 0.0f, 0.0f );
	for( int i = 0; i < set.lightDefs.Num(); i++ )
	{
		const idRenderLightLocal* light = world->lightDefs[set.lightDefs[i]];
		if( light == NULL )
		{
			continue;
		}
		const idVec3 now = R_LightSetsLightColor( light, view.time[0] * 0.001f, view.shaderParms, false, regs );
		for( int c = 0; c < 3; c++ )
		{
			sum[c] += ( now[c] > 0.0f ) ? now[c] : 0.0f;		// a NaN colour ( a NaN key ) adds nothing
		}
	}
	const float lights = ( float )Max( 1, Max( set.numLights, set.lightDefs.Num() ) );
	for( int c = 0; c < 3; c++ )
	{
		set.weight[c] = ( set.ref[c] > 1e-6f ) ? sum[c] / ( lights * set.ref[c] ) : 0.0f;
	}
	if( tr.bake != NULL )
	{
		R_LightSetsFiniteWeight( set.weight );
		return;
	}
	if( r_lightSetsForceWeight.GetFloat() >= 0.0f )
	{
		set.weight.Set( r_lightSetsForceWeight.GetFloat(), r_lightSetsForceWeight.GetFloat(), r_lightSetsForceWeight.GetFloat() );
	}
	if( r_lightSetsTestChange.GetBool() )
	{
		set.weight *= ( tr.frameCount & 1 ) ? 1.001f : 1.0f;
	}
	R_LightSetsFiniteWeight( set.weight );
}

// the GPU side: the program, its layout and the directions ( the back end )
static bool R_LightSetsGpuReady()
{
	if( lsGpu.state != 0 )
	{
		return lsGpu.state > 0;
	}
	lsGpu.state = -1;
	nvrhi::IDevice* device = deviceManager->GetDevice();
	// the packed test form only where the device writes and samples R11G11B10F from a shader, and its programs alone may fail
	// ( Neon's fix check 3: a device without it keeps RGBA16F )
	const nvrhi::FormatSupport needPacked = nvrhi::FormatSupport::Texture | nvrhi::FormatSupport::ShaderSample | nvrhi::FormatSupport::ShaderUavStore;
	const nvrhi::FormatSupport packedSupport = device->queryFormatSupport( nvrhi::Format::R11G11B10_FLOAT );
	lsGpu.packedOk = ( packedSupport & needPacked ) == needPacked;
	lsGpu.packedTargetOk = ( packedSupport & nvrhi::FormatSupport::RenderTarget ) == nvrhi::FormatSupport::RenderTarget;
	for( int i = 0; i < 4; i++ )
	{
		const int fill = i & 1;
		const int packed = i >> 1;
		if( packed && !lsGpu.packedOk )
		{
			continue;
		}
		const idList<shaderMacro_t> macros = { { "LIGHTSETS_FILL", fill ? "1" : "0" }, { "LIGHTSETS_PACKED", packed ? "1" : "0" } };
		lsGpu.shaders[i] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/lighting/lightsets_mix", SHADER_STAGE_COMPUTE, va( "%s%s", fill ? "_fill" : "", packed ? "_packed" : "" ), macros, true, LAYOUT_DRAW_VERT ) );
		if( !lsGpu.shaders[i] && packed )
		{
			lsGpu.packedOk = false;		// the RGBA16F form alone
			continue;
		}
		if( !lsGpu.shaders[i] )
		{
			common->Warning( "light sets: the mix program is missing; the baked light grid is drawn" );
			return false;
		}
	}
	if( !lsGpu.layout )
	{
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 4 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )
		};
		lsGpu.layout = device->createBindingLayout( layoutDesc );
		if( !lsGpu.layout )
		{
			common->Warning( "light sets: no binding layout; the baked light grid is drawn" );
			return false;
		}
	}
	for( int i = 0; i < 4; i++ )
	{
		if( ( i >> 1 ) && !lsGpu.packedOk )
		{
			lsGpu.pipelines[i] = nullptr;
			continue;
		}
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { lsGpu.layout };
		pipelineDesc.CS = lsGpu.shaders[i];
		lsGpu.pipelines[i] = device->createComputePipeline( pipelineDesc );
		if( !lsGpu.pipelines[i] && ( i >> 1 ) )
		{
			lsGpu.packedOk = false;
			continue;
		}
		if( !lsGpu.pipelines[i] )
		{
			common->Warning( "light sets: no pipeline; the baked light grid is drawn" );
			return false;
		}
	}
	if( !lsGpu.dirBuffer )
	{
		nvrhi::BufferDesc dirDesc;
		dirDesc.byteSize = LIGHTSETS_TILE_TEXELS * sizeof( idVec4 );
		dirDesc.structStride = sizeof( idVec4 );
		dirDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		dirDesc.keepInitialState = true;
		dirDesc.debugName = "LightSets Dirs";
		lsGpu.dirBuffer = device->createBuffer( dirDesc );
		lsGpu.dirsUp = false;
		if( !lsGpu.dirBuffer )
		{
			common->Warning( "light sets: no direction buffer; the baked light grid is drawn" );
			return false;
		}
	}
	lsGpu.state = 1;
	return true;
}

static nvrhi::BufferHandle R_LightSetsBuffer( int bytes, int stride, const char* name )
{
	nvrhi::BufferDesc desc;
	desc.byteSize = Max( bytes, stride );
	desc.structStride = stride;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	desc.debugName = name;
	return deviceManager->GetDevice()->createBuffer( desc );
}

// the area's live atlas and buffers, on the back end ( J29 review 11 ), made into locals and kept only when every one of
// them exists ( review 1 ); the tiles and terms go up at once
static bool R_LightSetsMakeLive( lightSetArea_t& area, const idVec2i& res, textureUsage_t usage, bool target, nvrhi::ICommandList* commandList )
{
	// the area's image object ( R_LightSetsAreaUpload ) gets its texture, a UAV sampled only, resting as a shader resource
	// between frames ( Image_NVRHI.cpp; decision 38 ( c ) ); at r_lightSetsLiveTarget 1 a render target too, as built before
	// ( idImage keeps such a one as a render target between frames: two state changes a frame the forward pass paid )
	idImage* live = area.liveImages[( usage == TD_R11G11B10F ) ? 1 : 0];
	area.live = live;
	if( live == NULL )
	{
		return false;
	}
	live->GenerateImage( NULL, res.x, res.y, TF_LINEAR, TR_CLAMP, usage, nullptr, target, true );
	area.liveTarget = target;
	nvrhi::BufferHandle probeBuffer = R_LightSetsBuffer( area.numTiles * 16, 16, "LightSets Tiles" );
	nvrhi::BufferHandle termBuffer = R_LightSetsBuffer( area.terms.Num() * LIGHTSETS_GPU_TERM * 16, 16, "LightSets Terms" );
	nvrhi::BufferHandle weightBuffer = R_LightSetsBuffer( area.sets.Num() * 16, 16, "LightSets Weights" );
	if( !live->GetTextureHandle() || !probeBuffer || !termBuffer || !weightBuffer )
	{
		live->PurgeImage();
		return false;
	}
	// TRACK J ( WP-J30 ): an area with a bounce and no sets has no tiles and no terms: no zero-size write ( Neon's design read 4 )
	if( area.numTiles > 0 )
	{
		commandList->writeBuffer( probeBuffer, area.gpuTiles.Ptr(), area.numTiles * 16 );
	}
	if( area.terms.Num() > 0 )
	{
		commandList->writeBuffer( termBuffer, area.gpuTerms.Ptr(), area.terms.Num() * LIGHTSETS_GPU_TERM * 16 );
	}
	area.liveMade = true;
	area.probeBuffer = probeBuffer;
	area.termBuffer = termBuffer;
	area.weightBuffer = weightBuffer;
	area.bindings = nullptr;
	area.filledBase = nullptr;
	area.gpuApplied.Clear();
	return true;
}

static void R_LightSetsAddJob( idRenderWorldLocal* world, lightSetsWorld_t* lsw, lightSetArea_t& area, const renderView_t& view, lightSetsCommand_t* cmd );

/*
==================
R_LightSetsUpdateView

The front end, in R_RenderView right after the area flood ( a subview's flood changes the screen rects ): the weights of the
sets that reach an area this view sees, one job an area, every view ( the back end decides what to mix: J29 review 2, 14 );
the command is sent by R_LightSetsEmit just before the view's own draw command, after its subviews' ( review 9 ). The front
end makes, reads and writes no GPU object ( review 11, 12, 13 ). NULL: the world has no sets.
==================
*/
lightSetsCommand_t* R_LightSetsUpdateView( viewDef_t* viewDef )
{
	// TRACK J ( WP-J30 ): the front end, serial, before this view's cast: no cast holds an image copy a later upload replaced
	idImage::FreeRetiredBounceCopies();
	if( viewDef == NULL || viewDef->renderWorld == NULL )
	{
		return NULL;
	}
	idRenderWorldLocal* world = static_cast<idRenderWorldLocal*>( viewDef->renderWorld );
	lightSetsWorld_t* lsw = world->lightSets;
	// a view that draws no ambient reads no light grid ( a noBounce probe capture ): no command, the back end keeps what it has
	// ( Carbon's review of the fixes 5 )
	if( lsw == NULL || ( viewDef->renderView.rdflags & RDF_NOAMBIENT ) != 0 )
	{
		return NULL;
	}
	// TRACK J ( WP-J30 ): a world without sets gets a command while the bounce is wanted, and while a give-back is owed: the front
	// end sent points since the last one, or the back end still holds a copy one would give back ( a give-back sent in a frame
	// whose command list a bake or a screenshot dropped is sent again: the second review of WP-J30, Neon 1 )
	const bool bounceLive = R_BounceWanted( viewDef );
	const bool bounceHeld = lsw->bounceHeld.load( std::memory_order_acquire );
	if( lsw->areasWithSets.Num() == 0 && !bounceLive && !lsw->bounceEver && !bounceHeld )
	{
		return NULL;
	}
	lightSetsCommand_t* cmd = ( lightSetsCommand_t* )R_FrameAlloc( sizeof( *cmd ), FRAME_ALLOC_DRAW_COMMAND );
	cmd->commandId = RC_LIGHT_SETS;
	cmd->next = NULL;
	cmd->world = world;
	cmd->generation = lsw->generation;
	// ---- TRACK J ( WP-J30 ): the sets' word and the bounce's apart; the main view casts this frame's points first ----
	cmd->setsLive = R_LightSetsWanted();
	cmd->bounceLive = bounceLive;
	cmd->live = cmd->setsLive || bounceLive;
	cmd->bounce = NULL;
	cmd->frame = tr.frameCount;
	cmd->maxJobs = bounceLive ? lsw->areas.Num() : lsw->areasWithSets.Num();
	if( !bounceLive && lsw->bounceEver )
	{
		lsw->bounceEver = false;		// the back end gives back every area that holds bounce ( !bounceLive )
		for( int a = 0; a < lsw->areas.Num(); a++ )
		{
			lsw->areas[a].bounceSeenFrame = 0;
		}
	}
	if( bounceLive && viewDef->isMainView )
	{
		const bounceFrame_t* frame = R_BounceCastView( viewDef );
		if( frame != NULL )
		{
			lsw->bounce = frame;
			lsw->bounceStamp = frame->stamp;
			for( int i = 0; i < frame->numAreas; i++ )
			{
				const int a = frame->areas[i].areaNum;
				if( a >= 0 && a < lsw->areas.Num() )
				{
					lsw->areas[a].bounceSlot = i;
					lsw->areas[a].bounceSlotStamp = frame->stamp;
					// seen whether or not this view draws it: the back end counts its idle frames from every frame with points it
					// is sent, so an area out of view keeps its job as long as its copy may be drawn ( the second review of WP-J30:
					// Neon 4, Qwen B new 1: a copy kept alive by points sent out of view was drawn stale with no job to clear it )
					if( frame->areas[i].numProbes > 0 )
					{
						lsw->areas[a].bounceSeenFrame = frame->stamp;
						lsw->bounceEver = true;
					}
				}
			}
		}
	}
	if( bounceLive && lsw->bounce != NULL && lsw->bounceStamp == tr.frameCount )
	{
		cmd->bounce = lsw->bounce;		// this frame's: every view after the cast writes the same points
	}
	// ---- END TRACK J ----
	// a probe bake ( the only bake that draws the live atlases ) takes the full-precision form, whatever the play's default:
	// its probes keep the sets' bounce as exact as the baked atlas ( a Qwen scout's point, 2026-12-04 )
	cmd->format = ( tr.bake != NULL ) ? 0 : r_lightSetsFormat.GetInteger();
	cmd->target = r_lightSetsLiveTarget.GetBool();
	cmd->stamp = 0;
	cmd->numJobs = 0;
	cmd->jobs = NULL;
	cmd->marks = NULL;
	if( !cmd->live )
	{
		return cmd;		// the back end gives the live atlases back and draws the baked ones ( review 10 a )
	}
	cmd->marks = ( byte* )R_FrameAlloc( lsw->areas.Num(), FRAME_ALLOC_DRAW_COMMAND );
	memset( cmd->marks, 0, lsw->areas.Num() );
	const renderView_t& view = viewDef->renderView;
	if( lsw->lightsDirty )
	{
		R_LightSetsRebuildLights( world, lsw, view );
	}
	const int stamp = ++lsw->evalStamp;
	cmd->stamp = stamp;
	cmd->jobs = ( lightSetsJob_t* )R_FrameAlloc( Max( 1, cmd->maxJobs ) * sizeof( lightSetsJob_t ), FRAME_ALLOC_DRAW_COMMAND );
	for( int i = 0; i < lsw->areasWithSets.Num(); i++ )
	{
		lightSetArea_t& area = lsw->areas[lsw->areasWithSets[i]];
		if( world->GetAreaScreenRect( area.areaNum ).IsEmpty() )
		{
			continue;		// not in this view's flood ( R_LightSetsEmit adds an area its surfaces still draw from )
		}
		R_LightSetsAddJob( world, lsw, area, view, cmd );
	}
	// ---- TRACK J ( WP-J30 ): the flood's areas with this frame's points, or with bounce from before ( a restore may be owed ) ----
	if( bounceLive )
	{
		for( int a = 0; a < lsw->areas.Num(); a++ )
		{
			lightSetArea_t& area = lsw->areas[a];
			const bool points = cmd->bounce != NULL && area.bounceSlotStamp == lsw->bounceStamp;
			if( ( points || R_LightSetsBounceSeen( area ) ) && cmd->marks[a] == 0 && !world->GetAreaScreenRect( a ).IsEmpty() )
			{
				R_LightSetsAddJob( world, lsw, area, view, cmd );
			}
		}
	}
	// ---- END TRACK J ----
	return cmd;
}

// the job of one area: its sets' weights now ( each set weighed once a view )
static void R_LightSetsAddJob( idRenderWorldLocal* world, lightSetsWorld_t* lsw, lightSetArea_t& area, const renderView_t& view, lightSetsCommand_t* cmd )
{
	// once an area a view, within the list's room ( a subview's weighing between a view's two calls changes no job of it ); the
	// command's byte an area says which have theirs ( review Opus 6 )
	if( cmd->numJobs >= cmd->maxJobs || cmd->marks[area.areaNum] != 0 )		// TRACK J ( WP-J30 ): the room for bounce areas too
	{
		return;
	}
	cmd->marks[area.areaNum] = 1;
	{
		idList<float, TAG_RENDER>& regs = lsw->regs;
		const int stamp = cmd->stamp;
		idVec4* weights = ( idVec4* )R_FrameAlloc( Max( 1, area.sets.Num() ) * sizeof( idVec4 ), FRAME_ALLOC_DRAW_COMMAND );
		bool anyLight = false;
		bool anyVaries = false;
		for( int k = 0; k < area.sets.Num(); k++ )
		{
			lightSetRun_t& set = lsw->sets[area.sets[k]];
			if( !cmd->setsLive )
			{
				weights[k].Set( 0.0f, 0.0f, 0.0f, 0.0f );		// TRACK J ( WP-J30 ): r_lightSets 0 with the bounce on: the sets count 0
				continue;
			}
			if( set.evalStamp != stamp )
			{
				R_LightSetsWeight( world, set, view, regs );
				set.evalStamp = stamp;
			}
			weights[k].Set( set.weight.x, set.weight.y, set.weight.z, 0.0f );
			anyLight = anyLight || set.weight.x != 0.0f || set.weight.y != 0.0f || set.weight.z != 0.0f;
			anyVaries = anyVaries || set.varies;
		}
		lightSetsJob_t& job = cmd->jobs[cmd->numJobs++];
		job.areaNum = area.areaNum;
		job.numWeights = area.sets.Num();
		job.weights = weights;
		// decision 38 ( a ): every set of the area at 0: the baked atlas is drawn. In the full form the live copy equals it byte for
		// byte ( gate 4 ); the half form rounds every texel of the area, so there the baked one is drawn only where no set of the
		// area moves on its own: a flicker crossing 0 flipped the whole area between the two forms ( Carbon's review of the fixes 4 )
		job.baked = !anyLight && r_lightSetsZeroBaked.GetBool();
		job.varies = anyVaries;		// R_LightSetsExecute decides with the form it really made ( Neon's read of the fixes 8 )
		// ---- TRACK J ( WP-J30 ): this frame's points of the area ----
		job.bounceIndex = ( cmd->bounce != NULL && area.bounceSlotStamp == lsw->bounceStamp ) ? area.bounceSlot : -1;
		if( job.bounceIndex >= 0 )
		{
			area.bounceSeenFrame = tr.frameCount;
			lsw->bounceEver = true;
		}
		// ---- END TRACK J ----
	}
}

void R_LightSetsEmit( const lightSetsCommand_t* prepared )
{
	if( prepared == NULL )
	{
		return;
	}
	// Neon's fix check 6: an area out of the view's flood whose light grid a drawn surface still reads ( an entity across a
	// portal: tr_frontend_addmodels.cpp takes the area of its centre ) gets its job too, so it is not drawn from stale weights
	lightSetsCommand_t* p = const_cast<lightSetsCommand_t*>( prepared );
	idRenderWorldLocal* world = p->world;
	lightSetsWorld_t* lsw = world->lightSets;
	if( p->live && lsw != NULL && lsw->generation == p->generation && tr.viewDef != NULL && p->jobs != NULL && p->marks != NULL )
	{
		const portalArea_t* last = NULL;
		for( int i = 0; i < tr.viewDef->numDrawSurfs && p->numJobs < p->maxJobs; i++ )		// ( every area with sets has its job: Carbon's review of the fixes 9; TRACK J ( WP-J30 ): the bounce's areas too )
		{
			const portalArea_t* a = tr.viewDef->drawSurfs[i]->area;
			if( a == NULL || a == last )
			{
				continue;
			}
			last = a;
			// TRACK J ( WP-J30 ): an area with bounce too, this frame's points included ( an area seen first by this view's draws:
			// the review of WP-J30, Neon 15 )
			if( a->areaNum >= 0 && a->areaNum < lsw->areas.Num() && p->marks[a->areaNum] == 0 &&
					( lsw->areas[a->areaNum].terms.Num() > 0 || ( p->bounceLive && ( R_LightSetsBounceSeen( lsw->areas[a->areaNum] ) ||
							( p->bounce != NULL && lsw->areas[a->areaNum].bounceSlotStamp == lsw->bounceStamp ) ) ) ) )
			{
				R_LightSetsAddJob( world, lsw, lsw->areas[a->areaNum], tr.viewDef->renderView, p );
			}
		}
	}
	lightSetsCommand_t* cmd = ( lightSetsCommand_t* )R_GetCommandBuffer( sizeof( *cmd ) );
	cmd->commandId = RC_LIGHT_SETS;
	cmd->world = p->world;
	cmd->generation = p->generation;
	cmd->live = p->live;
	cmd->format = p->format;
	cmd->target = p->target;
	cmd->stamp = p->stamp;
	cmd->numJobs = p->numJobs;
	cmd->jobs = p->jobs;
	cmd->marks = NULL;		// the front end's alone
	// TRACK J ( WP-J30 )
	cmd->setsLive = p->setsLive;
	cmd->bounceLive = p->bounceLive;
	cmd->bounce = p->bounce;
	cmd->maxJobs = p->maxJobs;
	cmd->frame = p->frame;
}


/*
===============================================================================

TRACK J ( WP-J30, WP-J31 ): bounce light from moving lights, in the same live atlases ( RenderWorld_bounce.cpp makes the
points; bounce_points.cs writes them ). Per area of a command, after the fill and the mix: the tiles this frame's points reach,
merged with the tiles that held bounce after the area's last bounce pass ( they go back to the mixed value ), each written whole
from the baked atlas, the area's set terms at the weights its weight buffer holds ( the ones the mix wrote ) and the points. Nothing
is read back from the live atlas: the bounce never adds onto itself.

===============================================================================
*/

extern idCVar r_bounceReach;		// RenderWorld_bounce.cpp
static const int BOUNCE_MAX_TILES = 32768;		// a command's tiles at most ( the tile buffer's room: 1.5 MB )

struct bounceConstants_t
{
	uint32		firstTile;
	uint32		firstPoint;
	uint32		numPoints;
	float		reach;
	float		minDistance;
	float		pad[3];
};

// the GPU times of the last bounce passes, microseconds ( bounceTimes reads them; the back end's, the main thread's )
static const int BOUNCE_GPU_FRAMES = 1024;
static struct bounceGpuTimes_t
{
	int			us[BOUNCE_GPU_FRAMES];
	int			count;
} bounceGpuTimes;

void R_BounceGpuTimes( int& count, const int*& us )
{
	count = Min( bounceGpuTimes.count, BOUNCE_GPU_FRAMES );
	us = bounceGpuTimes.us;
}

void R_BounceGpuTimesReset()
{
	bounceGpuTimes.count = 0;
}

// the bounce program, its layout, its two buffers and its timers; false: no bounce drawn ( said once )
static bool R_BounceGpuReady()
{
	if( lsGpu.bounceState != 0 )
	{
		return lsGpu.bounceState > 0;
	}
	lsGpu.bounceState = -1;
	nvrhi::IDevice* device = deviceManager->GetDevice();
	for( int packed = 0; packed < 2; packed++ )
	{
		if( packed && !lsGpu.packedOk )
		{
			continue;
		}
		const idList<shaderMacro_t> macros = { { "BOUNCE_PACKED", packed ? "1" : "0" } };
		lsGpu.bounceShaders[packed] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/lighting/bounce_points", SHADER_STAGE_COMPUTE, packed ? "_packed" : "", macros, true, LAYOUT_DRAW_VERT ) );
		if( !lsGpu.bounceShaders[packed] && packed )
		{
			// the half form's program alone missing: the live atlases in the full form, as the mix's own missing half form does ( the
			// second review of WP-J30, Qwen B 2: no bounce light was drawn at all )
			common->Warning( "bounce light: the half form's bounce program is missing; the live atlases are made in the full form" );
			lsGpu.packedOk = false;
			continue;
		}
		if( !lsGpu.bounceShaders[packed] )
		{
			common->Warning( "bounce light: the bounce program is missing; no bounce light is drawn" );
			return false;
		}
	}
	if( !lsGpu.bounceLayout )
	{
		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings =
		{
			nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( bounceConstants_t ) ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 4 ),
			nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 5 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 )
		};
		lsGpu.bounceLayout = device->createBindingLayout( layoutDesc );
		if( !lsGpu.bounceLayout )
		{
			common->Warning( "bounce light: no binding layout; no bounce light is drawn" );
			return false;
		}
	}
	for( int packed = 0; packed < 2; packed++ )
	{
		lsGpu.bouncePipelines[packed] = nullptr;
		if( !lsGpu.bounceShaders[packed] )
		{
			continue;
		}
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { lsGpu.bounceLayout };
		pipelineDesc.CS = lsGpu.bounceShaders[packed];
		lsGpu.bouncePipelines[packed] = device->createComputePipeline( pipelineDesc );
		if( !lsGpu.bouncePipelines[packed] )
		{
			common->Warning( "bounce light: no pipeline; no bounce light is drawn" );
			return false;
		}
	}
	if( !lsGpu.bounceTileBuffer || !lsGpu.bouncePointBuffer )
	{
		lsGpu.bounceTileBuffer = R_LightSetsBuffer( BOUNCE_MAX_TILES * 48, 16, "Bounce Tiles" );
		lsGpu.bouncePointBuffer = R_LightSetsBuffer( BOUNCE_MAX_POINTS * ( int )sizeof( bouncePoint_t ), 16, "Bounce Points" );
		if( !lsGpu.bounceTileBuffer || !lsGpu.bouncePointBuffer )
		{
			common->Warning( "bounce light: no buffers; no bounce light is drawn" );
			return false;
		}
	}
	for( int i = 0; i < 4; i++ )
	{
		if( !lsGpu.bounceTimers[i] )
		{
			lsGpu.bounceTimers[i] = device->createTimerQuery();
			lsGpu.bounceTimerBusy[i] = false;
		}
	}
	lsGpu.bounceState = 1;
	return true;
}

// the first term and the term count of a probe in an area's terms ( sorted by probe )
static void R_BounceProbeTerms( const lightSetArea_t& area, int probe, int& first, int& count )
{
	int lo = 0;
	int hi = area.terms.Num();
	while( lo < hi )
	{
		const int mid = ( lo + hi ) >> 1;
		if( area.terms[mid].probe < probe )
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	first = lo;
	while( lo < area.terms.Num() && area.terms[lo].probe == probe )
	{
		lo++;
	}
	count = lo - first;
}

/*
==================
R_BounceWriteArea

One area's bounce pass ( the live atlas made, filled and mixed for this command ): the tiles this frame's points reach and the
tiles that held bounce, ascending, each written whole by bounce_points.cs. wroteLive: the fill or the mix wrote the atlas in this
command ( a UAV barrier first: NVRHI places none between two dispatches that write one UAV, Neon's design read 7 ). Skipped when
this frame's points are in the atlas already ( an earlier view of the frame wrote them ) and nothing rewrote it. 1: a dispatch;
0: nothing to write; -1: the pass could not run ( no program, the command's tile room full, a probe outside the grid )
==================
*/
static int R_BounceWriteArea( idRenderWorldLocal* world, lightSetArea_t& area, idImage* base, const lightSetsCommand_t* cmd, const lightSetsJob_t& job,
							  nvrhi::ICommandList* commandList, bool wroteLive, int& tileCursor, bool& pointsUp, bool& timing )
{
	const bounceFrame_t* frame = cmd->bounce;
	const bounceArea_t* ba = ( frame != NULL && job.bounceIndex >= 0 && job.bounceIndex < frame->numAreas ) ? &frame->areas[job.bounceIndex] : NULL;
	if( ba != NULL && ba->numProbes == 0 )
	{
		ba = NULL;
	}
	if( ba == NULL && area.bounceTiles.Num() == 0 )
	{
		return 0;
	}
	if( ba != NULL && !wroteLive && area.bounceStamp == frame->stamp )
	{
		return 0;
	}
	if( !R_BounceGpuReady() )
	{
		return -1;
	}
	const int pipelineIndex = ( area.live->GetUsage() == TD_R11G11B10F ) ? 1 : 0;
	if( !lsGpu.bouncePipelines[pipelineIndex] )
	{
		return -1;		// the half form's program missing: the next command makes the copy in the full form ( R_BounceGpuReady )
	}
	// the merge: the points' probes with their masks, the old bounce tiles with none
	idList<int, TAG_RENDER>& tiles = bounceWriteScratch.tiles;
	idList<uint64, TAG_RENDER>& masks = bounceWriteScratch.masks;
	tiles.SetNum( 0 );
	masks.SetNum( 0 );
	const int numNow = ( ba != NULL ) ? ba->numProbes : 0;
	int i = 0;
	int j = 0;
	while( i < numNow || j < area.bounceTiles.Num() )
	{
		if( j >= area.bounceTiles.Num() || ( i < numNow && ba->probes[i] <= area.bounceTiles[j] ) )
		{
			if( j < area.bounceTiles.Num() && ba->probes[i] == area.bounceTiles[j] )
			{
				j++;
			}
			tiles.Append( ba->probes[i] );
			masks.Append( ba->masks[i] );
			i++;
		}
		else
		{
			tiles.Append( area.bounceTiles[j++] );
			masks.Append( 0 );
		}
	}
	if( tileCursor + tiles.Num() > BOUNCE_MAX_TILES )
	{
		// said once ( it was said every frame: the second review of WP-J30, Qwen B 3 )
		static bool warned = false;
		if( !warned )
		{
			common->Warning( "bounce light: more than %i tiles in one command; an area's bounce is left out ( area %i, said once )", BOUNCE_MAX_TILES, area.areaNum );
			warned = true;
		}
		return -1;		// its tiles keep what they hold, bounceTiles unchanged: given back at a later pass, drawn baked till then
	}
	const LightGrid& grid = world->portalAreas[area.areaNum].lightGrid;
	const int b0 = grid.lightGridBounds[0];
	const int b1 = grid.lightGridBounds[1];
	const int b2 = grid.lightGridBounds[2];
	// every probe within the grid as it stands ( a bake that set the grid up again in place under a command made before it: the
	// second review of WP-J30, Qwen A 2 ), within the lattice, and its tile within the live atlas: nothing is written outside it ( the
	// third review, Neon 2: a grid whose list outran its lattice, or a lattice of no planes, placed a tile past the atlas )
	const idVec2i liveRes = area.live->GetUploadResolution();
	if( b0 <= 0 || b1 <= 0 || b2 <= 0 )
	{
		return -1;
	}
	for( int t = 0; t < tiles.Num(); t++ )
	{
		const int probe = tiles[t];
		if( probe < 0 || probe >= grid.lightGridPoints.Num() || ( int64 )probe >= ( int64 )b0 * b1 * b2 )
		{
			return -1;
		}
		const int64 x = ( int64 )( probe % b0 + ( probe / ( b0 * b1 ) ) * b0 ) * LIGHTSETS_TILE;
		const int64 y = ( int64 )( ( probe / b0 ) % b1 ) * LIGHTSETS_TILE;
		if( x + LIGHTSETS_TILE > liveRes.x || y + LIGHTSETS_TILE > liveRes.y )
		{
			return -1;
		}
	}
	idList<uint32, TAG_RENDER>& words = bounceWriteScratch.words;		// kept ( no heap block an area a frame: the review of WP-J30, Neon 17 )
	words.SetNum( tiles.Num() * 12 );
	for( int t = 0; t < tiles.Num(); t++ )
	{
		const int probe = tiles[t];
		int first = 0;
		int count = 0;
		R_BounceProbeTerms( area, probe, first, count );
		const idVec3& o = grid.lightGridPoints[probe].origin;
		uint32* w = &words[t * 12];
		w[0] = ( uint32 )( ( probe % b0 + ( probe / ( b0 * b1 ) ) * b0 ) * LIGHTSETS_TILE );		// R_LightSetsAreaUpload's place
		w[1] = ( uint32 )( ( ( probe / b0 ) % b1 ) * LIGHTSETS_TILE );
		w[2] = ( uint32 )first;
		w[3] = ( uint32 )count;
		memcpy( &w[4], &o.x, 4 );
		memcpy( &w[5], &o.y, 4 );
		memcpy( &w[6], &o.z, 4 );
		w[7] = 0;
		w[8] = ( uint32 )( masks[t] & 0xffffffffu );
		w[9] = ( uint32 )( masks[t] >> 32 );
		w[10] = 0;
		w[11] = 0;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	if( !area.bounceBindings )
	{
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings =
		{
			nvrhi::BindingSetItem::PushConstants( 0, sizeof( bounceConstants_t ) ),
			nvrhi::BindingSetItem::Texture_SRV( 0, base->GetTextureHandle() ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, lsGpu.bounceTileBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, area.termBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, area.weightBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 4, lsGpu.dirBuffer ),
			nvrhi::BindingSetItem::StructuredBuffer_SRV( 5, lsGpu.bouncePointBuffer ),
			nvrhi::BindingSetItem::Texture_UAV( 0, area.live->GetTextureHandle() )
		};
		area.bounceBindings = device->createBindingSet( setDesc, lsGpu.bounceLayout );
		if( !area.bounceBindings )
		{
			common->Warning( "bounce light: area %i's binding set could not be made; its bounce is left out", area.areaNum );
			return -1;
		}
	}
	if( !timing )
	{
		// the frame's bounce passes timed together ( the first command's first pass to the last ): a free timer of the ring
		for( int k = 0; k < 4 && !timing; k++ )
		{
			const int q = ( lsGpu.bounceTimerNext + k ) & 3;
			if( lsGpu.bounceTimers[q] && !lsGpu.bounceTimerBusy[q] )
			{
				commandList->beginTimerQuery( lsGpu.bounceTimers[q] );
				lsGpu.bounceTimerBusy[q] = true;
				lsGpu.bounceTimerNext = q;
				timing = true;
			}
		}
	}
	if( !pointsUp && frame != NULL && frame->numPoints > 0 )
	{
		commandList->writeBuffer( lsGpu.bouncePointBuffer, frame->points, Min( frame->numPoints, BOUNCE_MAX_POINTS ) * sizeof( bouncePoint_t ) );
		pointsUp = true;
	}
	commandList->writeBuffer( lsGpu.bounceTileBuffer, words.Ptr(), tiles.Num() * 48, tileCursor * 48 );
	if( wroteLive )
	{
		nvrhi::utils::TextureUavBarrier( commandList, area.live->GetTextureHandle() );
	}
	nvrhi::ComputeState state;
	state.pipeline = lsGpu.bouncePipelines[pipelineIndex];
	state.bindings = { area.bounceBindings };
	commandList->setComputeState( state );
	bounceConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );
	constants.firstTile = ( uint32 )tileCursor;
	constants.firstPoint = ( ba != NULL ) ? ( uint32 )ba->firstPoint : 0;
	constants.numPoints = ( ba != NULL ) ? ( uint32 )ba->numPoints : 0;
	constants.reach = ( frame != NULL ) ? frame->reach : r_bounceReach.GetFloat();		// the gather's ( no point: unused )
	constants.minDistance = BOUNCE_MIN_DISTANCE;		// the design's floor ( the second review of WP-J30, Qwen A 1: the constant was unread )
	commandList->setPushConstants( &constants, sizeof( constants ) );
	commandList->dispatch( tiles.Num(), 1, 1 );
	tileCursor += tiles.Num();
	// what the atlas holds now
	area.bounceTiles.SetNum( numNow );
	for( int k = 0; k < numNow; k++ )
	{
		area.bounceTiles[k] = ba->probes[k];
	}
	area.bounceStamp = ( ba != NULL ) ? frame->stamp : 0;
	if( ba != NULL )
	{
		area.bounceLastFrame = frame->stamp;
	}
	if( r_lightSetsShowMix.GetBool() )
	{
		common->Printf( "bounce light: area %i, %i tiles ( %i reached now ), %i points\n", area.areaNum, tiles.Num(), numNow, ( ba != NULL ) ? ba->numPoints : 0 );
	}
	return 1;
}

// the GPU timers that have finished, into the ring ( the back end, each command with bounce work; frame: the command's, not
// tr.frameCount, which the front end moves on: the review of WP-J30, Carbon 11 )
static void R_BounceGpuCollect( int frame )
{
	nvrhi::IDevice* device = deviceManager->GetDevice();
	for( int q = 0; q < 4; q++ )
	{
		// only a timer ended two frames ago or more: its command list was submitted ( validation level 2: an unsubmitted query read )
		if( lsGpu.bounceTimerBusy[q] && lsGpu.bounceTimers[q] && frame - lsGpu.bounceTimerFrame[q] >= 2 && device->pollTimerQuery( lsGpu.bounceTimers[q] ) )
		{
			const float seconds = device->getTimerQueryTime( lsGpu.bounceTimers[q] );
			bounceGpuTimes.us[bounceGpuTimes.count % BOUNCE_GPU_FRAMES] = idMath::Ftoi( seconds * 1000000.0f );
			bounceGpuTimes.count++;
			device->resetTimerQuery( lsGpu.bounceTimers[q] );
			lsGpu.bounceTimerBusy[q] = false;
		}
	}
}

/*
==================
R_LightSetsEnsureWorld
==================
*/
void R_LightSetsEnsureWorld( idRenderWorldLocal* world )
{
	if( world == NULL )
	{
		return;
	}
	R_BounceForgetLattices( world );		// the grid was loaded or baked: its probes may have moved in place ( the review of WP-J30, Neon 10 ); this world's only ( the second review, Carbon 9 )
	lightSetsWorld_t* lsw = world->lightSets;
	if( lsw == NULL )
	{
		lsw = R_LightSetsMake( world );
	}
	for( int a = 0; a < lsw->areas.Num() && a < world->NumAreas(); a++ )
	{
		lightSetArea_t& area = lsw->areas[a];
		if( world->portalAreas[a].lightGrid.lightGridPoints.Num() == 0 )
		{
			continue;
		}
		for( int f = 0; f < 2; f++ )
		{
			if( area.liveImages[f] == NULL )
			{
				area.liveImages[f] = new idImage( va( "_lightSetsLive%i%s", area.areaNum, f ? "_packed" : "" ) );		// as R_LightSetsAreaUpload's
				area.liveImages[f]->DeferredPurgeImage();
			}
		}
	}
}

/*
==================
R_LightSetsExecute

The back end, on its command list, before the view that sent the command draws. Keeps the word the view gave ( live or
baked ); for each area the view sees: makes the live atlas at its first use, fills it again from the baked atlas whenever
that is another texture than it was filled from ( a reloadImages, a bake's reload, a vid_restart: review 14; a size that
changed makes it again ), and mixes it when a weight differs from what it holds. true: it recorded anything ( the graphics
state cache is reset after it ).
==================
*/
bool R_LightSetsExecute( const lightSetsCommand_t* cmd, nvrhi::ICommandList* commandList )
{
	idRenderWorldLocal* world = cmd->world;
	lightSetsWorld_t* lsw = ( world != NULL ) ? world->lightSets : NULL;
	if( lsw == NULL || lsw->generation != cmd->generation )
	{
		return false;		// the world's sets went or were made again since the view
	}
	lsLiveLatched = cmd->live;
	if( !cmd->live )
	{
		R_LightSetsReleaseWorld( world );
		return false;
	}
	if( !R_LightSetsGpuReady() )
	{
		// no program ( a failed reloadShaders ): the baked atlases, not the live ones as they were ( Neon's fix check 7 )
		lsLiveLatched = false;
		R_LightSetsReleaseWorld( world );
		return false;
	}
	// ---- TRACK J ( WP-J30 ): what the view's words give back, over every area, not only the view's ( Neon's design read 6 ).
	// Without the bounce ( r_bounceLights 0, the grid off, a bake's view ) every area that holds bounce and every copy of an area
	// without sets. With it, a copy the sets do not keep ( an area without sets; any area under r_lightSets 0 ) BOUNCE_IDLE_FRAMES
	// after its last point, whatever its tiles hold: such an area without points draws its baked atlas ( below ), so its tiles are
	// never given back by a bounce pass ( the review of WP-J30: Neon 2, Carbon 3: the copy was kept for ever, and under
	// r_lightSetsZeroBaked 0 freed and made again each frame ). The idle frames are counted by any command, one made before the cast
	// ( a portal sky's ) or without a cast ( a camera view ) too: its frame is the front end's ( the second review of WP-J30, Neon 7 );
	// a set area's copy under r_lightSets 0 that never held bounce goes back at once ( Neon 7, Carbon 3: it was kept up to 600 frames
	// with nothing in it to draw; one that held bounce waits its idle frames, or a pass that could not run once made and freed it frame by
	// frame: the third review, Neon 6 ). The front end stamps the same areas seen at its cast ( bounceSeenFrame ), so an area this
	// keeps gets its job while it is drawn ----
	if( cmd->bounce != NULL )
	{
		for( int i = 0; i < cmd->bounce->numAreas; i++ )
		{
			const bounceArea_t& ba = cmd->bounce->areas[i];
			if( ba.numProbes > 0 && ba.areaNum >= 0 && ba.areaNum < lsw->areas.Num() )
			{
				lsw->areas[ba.areaNum].bounceLastFrame = cmd->bounce->stamp;
			}
		}
	}
	for( int a = 0; a < lsw->areas.Num(); a++ )
	{
		lightSetArea_t& area = lsw->areas[a];
		if( !area.liveMade )
		{
			continue;
		}
		const bool kept = area.sets.Num() > 0 && cmd->setsLive;		// the sets keep it ( J29's rules )
		if( ( !cmd->bounceLive && ( area.bounceTiles.Num() > 0 || area.sets.Num() == 0 ) ) ||
				( cmd->bounceLive && !kept && ( ( area.sets.Num() > 0 && area.bounceTiles.Num() == 0 && area.bounceLastFrame == 0 ) || cmd->frame - area.bounceLastFrame > BOUNCE_IDLE_FRAMES ) ) )
		{
			R_LightSetsReleaseArea( world, area );
		}
	}
	R_LightSetsStoreHeld( world );
	// ---- END TRACK J ----
	if( cmd->numJobs == 0 )
	{
		return false;
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	bool touched = false;		// anything recorded on the command list
	if( !lsGpu.dirsUp )
	{
		idVec3 dirs[LIGHTSETS_TILE_TEXELS];
		R_LightSetsTileDirs( dirs );
		idVec4 d4[LIGHTSETS_TILE_TEXELS];
		for( int t = 0; t < LIGHTSETS_TILE_TEXELS; t++ )
		{
			d4[t].Set( dirs[t].x, dirs[t].y, dirs[t].z, 0.0f );
		}
		commandList->writeBuffer( lsGpu.dirBuffer, d4, sizeof( d4 ) );
		lsGpu.dirsUp = true;
		touched = true;
	}
	bool marked = false;
	int bounceTileCursor = 0;		// TRACK J ( WP-J30 ): the command's tiles so far in the tile buffer
	bool bouncePointsUp = false;	// the frame's points written into the point buffer by this command
	bool bounceTiming = false;		// a GPU timer runs round this command's bounce passes
	for( int j = 0; j < cmd->numJobs; j++ )
	{
		const lightSetsJob_t& job = cmd->jobs[j];
		bool wroteLive = false;		// TRACK J ( WP-J30 ): the fill or the mix wrote the live atlas in this job
		lightSetArea_t& area = lsw->areas[job.areaNum];
		LightGrid& grid = world->portalAreas[area.areaNum].lightGrid;
		grid.liveIrradianceImage = NULL;		// the baked atlas until this job is done
		// the view's word ( Neon's fix check 9 ); the half form needs no render target unless the live atlas is one ( Carbon's
		// review of the fixes 9 )
		const textureUsage_t usage = ( cmd->format == 1 && lsGpu.packedOk && ( !cmd->target || lsGpu.packedTargetOk ) ) ? TD_R11G11B10F : TD_RGBA16F;
		if( area.liveMade && ( area.live->GetUsage() != usage || area.liveTarget != cmd->target ) )
		{
			// another form, given back here even when the job draws the baked atlas: a probe bake's full form, or a test form,
			// was kept by an area that drew baked from then on ( Carbon's review of the fixes 5 )
			R_LightSetsReleaseArea( world, area );
		}
		// every weight 0: the baked atlas in the full form, which its copy equals; in the half form only where no set varies
		// ( the form made here: a device without the half form draws baked as the full form does, Neon's read of the fixes 8 )
		// TRACK J ( WP-J30 ): an area with this frame's points is drawn live ( its copy holds them ). Without them, an area without
		// sets and any area under r_lightSets 0 draw the baked atlas whatever r_lightSetsZeroBaked says ( it tests the sets' copy, and
		// these have none to keep: the review of WP-J30, Neon 2 ). A baked area keeps its bounce tiles until it is next drawn live,
		// when a bounce pass gives them back after the mix ( Neon's design read 3 ), or until its copy is given back
		// ( a bounce program that failed to load: no points drawn, so no copy made for them: the third review of WP-J30, Neon 6 )
		const bool hasPoints = lsGpu.bounceState >= 0 && cmd->bounce != NULL && job.bounceIndex >= 0 && job.bounceIndex < cmd->bounce->numAreas && cmd->bounce->areas[job.bounceIndex].numProbes > 0;
		// a command made before this frame's cast ( a portal sky's ) draws the copy that holds last frame's bounce as it stands, as
		// J29's views drawn earlier see last frame's weights ( the second review of WP-J30, Carbon 3: such a view drew the area baked,
		// without the bounce the main view drew a frame earlier )
		const bool priorBounce = cmd->bounce == NULL && cmd->bounceLive && area.liveMade && area.live != NULL && area.live->GetUsage() == usage &&
								 area.bounceTiles.Num() > 0 && area.bounceStamp == cmd->frame - 1;
		const bool drawBaked = !hasPoints && !priorBounce && ( area.sets.Num() == 0 || !cmd->setsLive || ( job.baked && ( usage == TD_RGBA16F || !job.varies ) ) );
		if( area.gpuFailed || job.numWeights != area.sets.Num() || drawBaked )		// baked: decision 38 ( a ), every weight 0
		{
			if( r_lightSetsShowMix.GetInteger() >= 2 )
			{
				common->Printf( "light sets: frame %i area %i draws baked%s; weight %g %g %g\n", cmd->frame, area.areaNum, drawBaked ? "" : " ( failed )", job.numWeights > 0 ? job.weights[0].x : 0.0f,
								job.numWeights > 0 ? job.weights[0].y : 0.0f, job.numWeights > 0 ? job.weights[0].z : 0.0f );
			}
			continue;		// a live atlas keeps what it holds ( gpuApplied says what )
		}
		idImage* base = grid.irradianceImage;
		if( base == NULL || base->IsDefaulted() || !base->GetTextureHandle() )
		{
			continue;
		}
		const idVec2i res = base->GetUploadResolution();
		if( res.x <= 0 || res.y <= 0 || ( res.x % LIGHTSETS_TILE ) != 0 || ( res.y % LIGHTSETS_TILE ) != 0 ||
				( int64 )res.x < ( int64 )grid.lightGridBounds[0] * grid.lightGridBounds[2] * LIGHTSETS_TILE || ( int64 )res.y < ( int64 )grid.lightGridBounds[1] * LIGHTSETS_TILE ||	// review Opus 12: every tile inside
			grid.lightGridBounds[0] <= 0 || grid.lightGridBounds[1] <= 0 || grid.lightGridBounds[2] <= 0 )		// TRACK J ( the third review of WP-J30, Neon 2 ): a lattice with no planes passed the size test
		{
			common->Warning( "light sets: area %i's atlas is %i x %i, not whole tiles; its baked atlas is drawn", area.areaNum, res.x, res.y );
			area.gpuFailed = true;
			continue;
		}
		if( area.liveMade && ( area.live->GetUploadResolution().x != res.x || area.live->GetUploadResolution().y != res.y ) )
		{
			R_LightSetsReleaseArea( world, area );		// the baked atlas was loaded again at another size
		}
		touched = touched || !area.liveMade;
		if( !area.liveMade && !R_LightSetsMakeLive( area, res, usage, cmd->target, commandList ) )
		{
			common->Warning( "light sets: area %i's live atlas could not be made; its baked atlas is drawn", area.areaNum );
			R_LightSetsReleaseArea( world, area );
			area.gpuFailed = true;
			continue;
		}
		const bool fill = area.filledBase.Get() != base->GetTextureHandle().Get();
		if( fill || !area.bindings )
		{
			nvrhi::BindingSetDesc setDesc;
			setDesc.bindings =
			{
				nvrhi::BindingSetItem::Texture_SRV( 0, base->GetTextureHandle() ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, area.probeBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, area.termBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, area.weightBuffer ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 4, lsGpu.dirBuffer ),
				nvrhi::BindingSetItem::Texture_UAV( 0, area.live->GetTextureHandle() )
			};
			area.bindings = device->createBindingSet( setDesc, lsGpu.layout );
			if( !area.bindings )
			{
				common->Warning( "light sets: area %i's binding set could not be made; its baked atlas is drawn", area.areaNum );
				R_LightSetsReleaseArea( world, area );		// Neon's fix check 10: nothing kept unfilled
				area.gpuFailed = true;
				continue;
			}
		}
		bool changed = fill || area.gpuApplied.Num() != job.numWeights;
		for( int k = 0; k < job.numWeights && !changed; k++ )
		{
			changed = job.weights[k] != area.gpuApplied[k];
		}
		if( changed )
		{
			if( !marked )
			{
				commandList->beginMarker( "LightSets" );
				marked = true;
			}
			if( job.numWeights > 0 )		// TRACK J ( WP-J30 ): an area without sets has none ( no zero-size write )
			{
				commandList->writeBuffer( area.weightBuffer, job.weights, job.numWeights * sizeof( idVec4 ) );
			}
			nvrhi::ComputeState state;
			state.bindings = { area.bindings };
			const int packedIndex = ( area.live->GetUsage() == TD_R11G11B10F ) ? 2 : 0;
			if( fill )
			{
				state.pipeline = lsGpu.pipelines[packedIndex + 1];
				commandList->setComputeState( state );
				commandList->dispatch( res.x / LIGHTSETS_TILE, res.y / LIGHTSETS_TILE, 1 );
				wroteLive = true;		// TRACK J ( WP-J30 )
				area.bounceTiles.Clear();		// the fill wrote every tile from the baked atlas
				area.bounceStamp = 0;
				area.bounceBindings = nullptr;	// it may hold the baked atlas it was filled from before
			}
			// TRACK J ( WP-J30 ): a copy just filled for the bounce under r_lightSets 0 holds the mix of weights 0 already ( the second
			// review of WP-J30, Neon 14: the mix ran over every tile for nothing )
			if( area.numTiles > 0 && ( cmd->setsLive || !fill ) )
			{
				// the mix writes over texels the fill wrote, with the same binding set, and NVRHI places no barrier when only the
				// pipeline changes: a UAV barrier orders the two writes, as the ray bake's passes do ( J29 review, Qwen D-n1;
				// setComputeState commits it )
				if( fill )
				{
					nvrhi::utils::TextureUavBarrier( commandList, area.live->GetTextureHandle() );
				}
				state.pipeline = lsGpu.pipelines[packedIndex];
				commandList->setComputeState( state );
				commandList->dispatch( area.numTiles, 1, 1 );
				wroteLive = true;		// TRACK J ( WP-J30 )
			}
			area.gpuApplied.SetNum( job.numWeights );
			for( int k = 0; k < job.numWeights; k++ )
			{
				area.gpuApplied[k] = job.weights[k];
			}
			area.filledBase = base->GetTextureHandle();
			if( r_lightSetsShowMix.GetBool() )
			{
				common->Printf( "light sets: area %i %s%i tiles, %i sets\n", area.areaNum, fill ? "filled, " : "", area.numTiles, job.numWeights );
			}
		}
		// ---- TRACK J ( WP-J30 ): the bounce pass. A command made after this frame's cast writes its points and gives back the tiles
		// they left. One made before it ( a portal sky's ) leaves last frame's bounce as it is when nothing rewrote the atlas, as J29's
		// views drawn earlier see last frame's weights; tiles from an older frame, or under a fill or a mix this command made, go back
		// to the mixed value ( the review of WP-J30: Neon 6, Carbon 3: they were drawn stale, or torn against the new weights ) ----
		if( cmd->bounce != NULL || ( area.bounceTiles.Num() > 0 && ( wroteLive || area.bounceStamp != cmd->frame - 1 ) ) )
		{
			const int wrote = R_BounceWriteArea( world, area, base, cmd, job, commandList, wroteLive, bounceTileCursor, bouncePointsUp, bounceTiming );
			if( wrote > 0 )
			{
				touched = true;
			}
			else if( wrote < 0 && area.bounceTiles.Num() > 0 )
			{
				// the pass could not run ( the command's tile room full, no program ): its tiles hold bounce of another frame, so the
				// baked atlas is drawn this view, and they go back at a later pass ( the second review of WP-J30, Qwen B 3: they were drawn )
				if( r_lightSetsShowMix.GetInteger() >= 2 )
				{
					common->Printf( "light sets: frame %i area %i draws baked ( bounce left out )\n", cmd->frame, area.areaNum );
				}
				continue;
			}
		}
		// ---- END TRACK J ----
		grid.liveIrradianceImage = area.live;
		if( r_lightSetsShowMix.GetInteger() >= 2 )
		{
			common->Printf( "light sets: frame %i area %i draws live ( %s ); weight %g %g %g\n", cmd->frame, area.areaNum, ( area.live->GetUsage() == TD_R11G11B10F ) ? "half" : "full",
							job.numWeights > 0 ? job.weights[0].x : 0.0f, job.numWeights > 0 ? job.weights[0].y : 0.0f, job.numWeights > 0 ? job.weights[0].z : 0.0f );
		}
	}
	if( marked )
	{
		commandList->endMarker();
	}
	// ---- TRACK J ( WP-J30 ): the bounce passes' timer ----
	if( bounceTiming )
	{
		commandList->endTimerQuery( lsGpu.bounceTimers[lsGpu.bounceTimerNext] );
		lsGpu.bounceTimerFrame[lsGpu.bounceTimerNext] = cmd->frame;
		lsGpu.bounceTimerNext = ( lsGpu.bounceTimerNext + 1 ) & 3;
	}
	if( lsGpu.bounceState > 0 )
	{
		R_BounceGpuCollect( cmd->frame );
	}
	R_LightSetsStoreHeld( world );		// the jobs made copies and wrote bounce
	// ---- END TRACK J ----
	return touched || marked;
}

// TRACK J ( WP-J30 ): every live atlas, an area's without sets too, and the bounce tiles they hold ( the back end's state, read
// between frames ): the live-atlas count of the review fixes' walk
static void R_LightSetsPrintLive( const lightSetsWorld_t* lsw )
{
	int withSets = 0;
	int withoutSets = 0;
	int tiles = 0;
	int64 bytes = 0;
	for( int a = 0; a < lsw->areas.Num(); a++ )
	{
		const lightSetArea_t& area = lsw->areas[a];
		if( !area.liveMade )
		{
			continue;
		}
		( area.sets.Num() > 0 ? withSets : withoutSets )++;
		tiles += area.bounceTiles.Num();
		const idVec2i res = area.live->GetUploadResolution();
		bytes += ( int64 )res.x * res.y * ( ( area.live->GetUsage() == TD_R11G11B10F ) ? 4 : 8 );
	}
	common->Printf( "live atlases: %i ( %i of areas with sets, %i of areas without ), %.2f MB; bounce tiles held %i; frame %i\n", withSets + withoutSets,
					withSets, withoutSets, bytes / ( 1024.0 * 1024.0 ), tiles, tr.frameCount );
}

/*
==================
listLightSets
==================
*/
CONSOLE_COMMAND( listLightSets, "lists the light sets of the map: each set's key, its lights now, its probes and areas, its weight now", NULL )
{
	idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL || world->lightSets == NULL || world->lightSets->sets.Num() == 0 )
	{
		common->Printf( "no light sets: the map's light grid was baked without them ( or has none )\n" );
		if( world != NULL && world->lightSets != NULL )
		{
			R_LightSetsPrintLive( world->lightSets );		// TRACK J ( WP-J30 ): the bounce's ( the review of WP-J30, Neon 18 )
		}
		return;
	}
	lightSetsWorld_t* lsw = world->lightSets;
	renderView_t view;
	memset( &view, 0, sizeof( view ) );
	if( tr.primaryView != NULL )
	{
		view = tr.primaryView->renderView;
	}
	if( lsw->lightsDirty )
	{
		R_LightSetsRebuildLights( world, lsw, view );
	}
	idList<float, TAG_RENDER> regs;
	// the world's keyed lights that no set holds ( a key the bake did not see, or black at its reference )
	{
		int keyed = 0, held = 0, shown = 0;
		for( int l = 0; l < world->lightDefs.Num(); l++ )
		{
			const idRenderLightLocal* light = world->lightDefs[l];
			if( light == NULL || light->parms.bounceSet == 0 )
			{
				continue;
			}
			keyed++;
			bool found = false;
			for( int s = 0; s < lsw->sets.Num() && !found; s++ )
			{
				found = lsw->sets[s].lightDefs.FindIndex( l ) >= 0;
			}
			held += found ? 1 : 0;
			if( !found && shown++ < 16 )
			{
				common->Printf( "keyed light #%i %s ( %.0f %.0f %.0f ) key %08x is in no set\n", l, light->lightShader ? light->lightShader->GetName() : "?",
								light->parms.origin.x, light->parms.origin.y, light->parms.origin.z, ( unsigned int )light->parms.bounceSet );
			}
		}
		common->Printf( "%i keyed lights now, %i of them in a set\n", keyed, held );
	}
	int live = 0;
	int liveFull = 0;
	int64 liveBytes = 0;
	for( int a = 0; a < lsw->areas.Num(); a++ )
	{
		if( lsw->areas[a].liveMade && lsw->areas[a].sets.Num() > 0 )		// TRACK J ( WP-J30 ): the bounce's apart, below
		{
			live++;
			const bool half = lsw->areas[a].live->GetUsage() == TD_R11G11B10F;
			liveFull += half ? 0 : 1;
			const idVec2i res = lsw->areas[a].live->GetUploadResolution();
			liveBytes += ( int64 )res.x * res.y * ( half ? 4 : 8 );
		}
	}
	common->Printf( "%i light sets; r_lightSets %i; %i of %i areas with sets have a live atlas, %i of them in the full form ( %.2f MB )\n", lsw->sets.Num(), r_lightSets.GetInteger(), live,
					lsw->areasWithSets.Num(), liveFull, liveBytes / ( 1024.0 * 1024.0 ) );
	R_LightSetsPrintLive( lsw );		// TRACK J ( WP-J30 )
	// the item 3 ( c ) question: the areas a set reaches whose lights' colour moves with time ( a flicker, a pulse, a sound ):
	// those would draw their live atlas every frame even if the baked atlas held the sets at their steady strength
	{
		idList<bool, TAG_RENDER> moving;
		moving.SetNum( lsw->sets.Num() );
		int movingSets = 0;
		for( int s = 0; s < lsw->sets.Num(); s++ )
		{
			moving[s] = lsw->sets[s].varies;		// the rebuild's ( Neon's read of the fixes 9 )
			movingSets += moving[s] ? 1 : 0;
		}
		int movingAreas = 0;
		int64 movingTexels = 0, allTexels = 0;
		for( int i = 0; i < lsw->areasWithSets.Num(); i++ )
		{
			const lightSetArea_t& area = lsw->areas[lsw->areasWithSets[i]];
			bool m = false;
			for( int k = 0; k < area.sets.Num() && !m; k++ )
			{
				m = moving[area.sets[k]];
			}
			const idImage* base = world->portalAreas[area.areaNum].lightGrid.irradianceImage;
			const int64 texels = ( base != NULL ) ? ( int64 )base->GetUploadResolution().x * base->GetUploadResolution().y : 0;
			allTexels += texels;
			movingAreas += m ? 1 : 0;
			movingTexels += m ? texels : 0;
		}
		common->Printf( "moving sets ( a light whose colour follows time, a table or a sound ): %i of %i; areas a moving set reaches: %i of %i with sets ( %.1f of %.1f M atlas texels )\n",
						movingSets, lsw->sets.Num(), movingAreas, lsw->areasWithSets.Num(), movingTexels / 1e6, allTexels / 1e6 );
	}
	for( int s = 0; s < lsw->sets.Num(); s++ )
	{
		lightSetRun_t set = lsw->sets[s];		// a copy: the front end's weights are left alone
		R_LightSetsWeight( world, set, view, regs );
		common->Printf( "set %i: key %08x, %i probes, ref %.3f %.3f %.3f, areas", s, ( unsigned int )set.key, set.numProbes, set.ref.x, set.ref.y, set.ref.z );
		for( int i = 0; i < set.areas.Num(); i++ )
		{
			common->Printf( " %i", set.areas[i] );
		}
		common->Printf( "; weight now %.3f %.3f %.3f; lights %i of %i baked:", set.weight.x, set.weight.y, set.weight.z, set.lightDefs.Num(), set.numLights );
		for( int i = 0; i < set.lightDefs.Num(); i++ )
		{
			const idRenderLightLocal* light = world->lightDefs[set.lightDefs[i]];
			const bool byPlace = set.lightDefs[i] < lsw->heldBy.Num() && lsw->heldBy[set.lightDefs[i]] == LIGHTSET_HELD_PLACE;
			common->Printf( " #%i %s ( %.0f %.0f %.0f )%s", set.lightDefs[i], light->lightShader ? light->lightShader->GetName() : "?", light->parms.origin.x, light->parms.origin.y, light->parms.origin.z, byPlace ? " by place" : "" );
		}
		common->Printf( "\n" );
	}
}

/*
==================
lightSetsDump

A test: area N's live atlas read back ( a staging copy on a command list of its own, the device waited for ) and written as
lightsets/<map>/area<N>_live.exr under fs_savepath, RGB halves as the GPU holds them; with the area's tile and term counts
==================
*/
CONSOLE_COMMAND( lightSetsDump, "test: writes area N's live light-grid atlas as lightsets/<map>/area<N>_live.exr under fs_savepath", NULL )
{
	idRenderWorldLocal* world = tr.primaryWorld;
	const int a = atoi( args.Argv( 1 ) );
	if( world == NULL || world->lightSets == NULL || a < 0 || a >= world->lightSets->areas.Num() )
	{
		common->Printf( "lightSetsDump <area>: no light sets or no such area\n" );
		return;
	}
	lightSetArea_t& area = world->lightSets->areas[a];
	if( !area.liveMade || !area.live->GetTextureHandle() || !area.filledBase )
	{
		common->Printf( "lightSetsDump: area %i has no filled live atlas\n", a );
		return;
	}
	if( a < world->NumAreas() && world->portalAreas[a].lightGrid.liveIrradianceImage == NULL )
	{
		// Neon's third read, bite 15: every weight 0 ( r_lightSetsZeroBaked ) or not in the last view: the baked atlas is drawn
		common->Printf( "lightSetsDump: area %i draws its baked atlas now; the live atlas written holds its last mix\n", a );
	}
	nvrhi::IDevice* device = deviceManager->GetDevice();
	nvrhi::TextureHandle tex = area.live->GetTextureHandle();
	nvrhi::TextureDesc desc = tex->getDesc();
	nvrhi::TextureDesc sdesc;
	sdesc.width = desc.width;
	sdesc.height = desc.height;
	sdesc.format = desc.format;
	sdesc.debugName = "LightSets Dump";
	nvrhi::StagingTextureHandle staging = device->createStagingTexture( sdesc, nvrhi::CpuAccessMode::Read );
	nvrhi::CommandListHandle cl = device->createCommandList();
	if( !staging || !cl )		// review Qwen D2
	{
		common->Printf( "lightSetsDump: no staging texture or command list\n" );
		return;
	}
	cl->open();
	cl->copyTexture( staging, nvrhi::TextureSlice(), tex, nvrhi::TextureSlice() );
	cl->close();
	device->executeCommandList( cl );
	device->waitForIdle();
	size_t rowPitch = 0;
	const byte* data = ( const byte* )device->mapStagingTexture( staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );
	if( data == NULL )
	{
		common->Printf( "lightSetsDump: the read back failed\n" );
		return;
	}
	// the atlas's own format ( J29 review 17 ): RGBA16F halfs as they are; R11G11B10F's 11- and 10-bit floats have the half's
	// exponent and bias, so their bits shifted up are the halfs
	idTempArray<halfFloat_t> rgb( desc.width * desc.height * 3 );
	const bool packed = desc.format == nvrhi::Format::R11G11B10_FLOAT;
	if( !packed && desc.format != nvrhi::Format::RGBA16_FLOAT )
	{
		device->unmapStagingTexture( staging );
		common->Printf( "lightSetsDump: the live atlas's format is neither RGBA16F nor R11G11B10F\n" );
		return;
	}
	for( uint32 y = 0; y < desc.height; y++ )
	{
		const halfFloat_t* row = ( const halfFloat_t* )( data + y * rowPitch );
		const uint32* row32 = ( const uint32* )( data + y * rowPitch );
		for( uint32 x = 0; x < desc.width; x++ )
		{
			halfFloat_t* out = &rgb[( y * desc.width + x ) * 3];
			if( packed )
			{
				const uint32 v = row32[x];
				out[0] = ( halfFloat_t )( ( v & 0x7ff ) << 4 );
				out[1] = ( halfFloat_t )( ( ( v >> 11 ) & 0x7ff ) << 4 );
				out[2] = ( halfFloat_t )( ( ( v >> 22 ) & 0x3ff ) << 5 );
			}
			else
			{
				out[0] = row[x * 4 + 0];
				out[1] = row[x * 4 + 1];
				out[2] = row[x * 4 + 2];
			}
		}
	}
	device->unmapStagingTexture( staging );
	idStrStatic< MAX_OSPATH > baseName = world->mapName;
	baseName.StripFileExtension();
	idStr name;
	name.Format( "lightsets/%s/area%i_live%s.exr", baseName.c_str(), a, args.Argc() > 2 ? va( "_%s", args.Argv( 2 ) ) : "" );
	R_WriteEXR( name.c_str(), rgb.Ptr(), 3, desc.width, desc.height, "fs_savepath" );
	common->Printf( "lightSetsDump: area %i ( %i x %i, %i tiles, %i terms, %i sets, filled %i ) written to %s\n", a, desc.width, desc.height, area.numTiles, area.terms.Num(),
					area.sets.Num(), area.filledBase ? 1 : 0, name.c_str() );
}
