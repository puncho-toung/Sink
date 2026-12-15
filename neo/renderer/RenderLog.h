/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2020 Robert Beckebans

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
#ifndef __RENDERLOG_H__
#define __RENDERLOG_H__

/*
================================================================================================
Contains the RenderLog declaration.
================================================================================================
*/


enum renderLogMainBlock_t
{
	// each block will require to allocate 2 GPU query timestamps
	MRB_GPU_TIME,
	MRB_BEGIN_DRAWING_VIEW,
	MRB_FILL_DEPTH_BUFFER,
	MRB_FILL_HIZ_BUFFER,
	MRB_FILL_GEOMETRY_BUFFER,
	MRB_SSAO_PASS,
	MRB_AMBIENT_PASS,
	MRB_SHADOW_ATLAS_PASS,
	MRB_DRAW_INTERACTIONS,
	MRB_DRAW_SHADER_PASSES,
	MRB_FOG_ALL_LIGHTS,
	MRB_BLOOM,
	MRB_DRAW_SHADER_PASSES_POST,
	MRB_DRAW_DEBUG_TOOLS,
	MRB_CAPTURE_COLORBUFFER,
	MRB_MOTION_VECTORS,
	MRB_TAA,
	MRB_TONE_MAP_PASS,
	MRB_POSTPROCESS,
	MRB_DRAW_GUI,
	MRB_CRT_POSTPROCESS,
	//puncho start - reconcile: keep the texture/emitter phases at 21/22, before X0's six timed blocks.
	MRB_DRAW_INTERACTIONS_TEX,
	MRB_DRAW_INTERACTIONS_EMITTER,
	//puncho end
	// ---- X0: timed blocks (renderer upgrade seams) ----
	MRB_SHADOW_CACHE,
	MRB_FORWARD_PASS,
	MRB_FORWARD_TRANSLUCENT,
	MRB_VOLUMETRICS,
	MRB_VOLUMETRICS_APPLY,
	MRB_DRAW_INTERACTIONS_TRANSLUCENT,
	// ---- END X0 ----
	MRB_SUPERSAMPLE,		// TRACK J ( WP-J32 ): a scaled main view's shrink to the window's size
	// ---- TRACK J ( WP-J17 ): a multisampled main view's depth prepass, its reflection copy, its colour resolve, its seed ----
	MRB_MSAA_DEPTH,
	MRB_MSAA_COPY,
	MRB_MSAA_RESOLVE,
	MRB_MSAA_SEED,
	// ---- END TRACK J ----
	// ---- TRACK T ( WP-T1 ) ----
	MRB_SOFT_PARTICLE_DEPTH,
	// ---- END TRACK T ----
	// ---- TRACK K ( WP-K4 ): the reflections' depth pyramid and colour chain ----
	MRB_SSR_DEPTH,
	MRB_SSR_COLOR,
	// ---- TRACK K end ----
	// ---- TRACK K ( WP-K5 ): the reflections' trace and resolve ----
	MRB_SSR_TRACE,
	MRB_SSR_RESOLVE,
	// ---- TRACK K end ----
	// ---- TRACK L ( WP-L1 ): light froxel media shadow atlas fill ----
	MRB_LIGHT_FROXELS,
	// ---- TRACK L end ----
	MRB_TOTAL,

	MRB_TOTAL_QUERIES = MRB_TOTAL * 2,
};



/*
================================================
idRenderLog

// Performance Events abstraction layer for OpenGL, Vulkan, DX12
// see https://devblogs.nvidia.com/best-practices-gpu-performance-events/
================================================
*/
class idRenderLog
{
private:
	renderLogMainBlock_t mainBlock;

	nvrhi::CommandListHandle		commandList;

	uint64							frameCounter;
	uint32							frameParity;

	// ---- X0: main-block verification (renderer upgrade seams) ----
	// TRACK J ( WP-J17 ): 64 bits, as WP-J17's blocks took the 33rd
	uint64							mainBlocksOpen;		// a bit per block open right now
	uint64							mainBlocksUsed;		// a bit per block opened since the frame began
	uint64							mainBlocksWarned;	// a bit per block already warned about, never cleared
	compile_time_assert( MRB_TOTAL <= 64 );
	// ---- END X0 ----

	idStaticList<nvrhi::TimerQueryHandle, MRB_TOTAL* NUM_FRAME_DATA> timerQueries;
	idStaticList<bool, MRB_TOTAL* NUM_FRAME_DATA> timerUsed;

public:
	idRenderLog();

	void		Init();
	void		Shutdown();

	void		StartFrame( nvrhi::ICommandList* _commandList );
	void		EndFrame();
	void		Close() {}
	int			Active()
	{
		return 0;
	}

	void		OpenBlock( const char* label, const idVec4& color = colorBlack );
	void		CloseBlock();
	void		OpenMainBlock( renderLogMainBlock_t block );
	void		CloseMainBlock( int block = -1 );

	void		Printf( VERIFY_FORMAT_STRING const char* fmt, ... ) {}

	void		FetchGPUTimers( backEndCounters_t& pc );
};

extern idRenderLog renderLog;
//puncho start - RenderBackend.cpp gates debug-marker string composition on this. PC_BeginNamedEvent's
// early-out lives inside the callee, so a caller that composes a name must check the CVar itself.
extern idCVar r_logLevel;
//puncho end

#endif // !__RENDERLOG_H__
