/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2022 Stephen Pridham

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
#ifndef RENDERER_PIPELINECACHE_H_
#define RENDERER_PIPELINECACHE_H_

struct PipelineKey
{
	uint64 state;
	int program;
	int depthBias;
	float slopeBias;

	Framebuffer* framebuffer;
	uint8 preSkinned = 0;
};

inline bool operator==( const PipelineKey& lhs, const PipelineKey& rhs )
{
	return lhs.state == rhs.state &&
		   lhs.program == rhs.program &&
		   lhs.framebuffer == rhs.framebuffer &&
		   lhs.depthBias == rhs.depthBias &&
		   lhs.slopeBias == rhs.slopeBias &&
		   lhs.preSkinned == rhs.preSkinned;
}

template<>
struct std::hash<PipelineKey>
{
	std::size_t operator()( const PipelineKey& key ) const noexcept
	{
		std::size_t h = 0;
		nvrhi::hash_combine( h, key.state );
		nvrhi::hash_combine( h, key.program );
		nvrhi::hash_combine( h, key.framebuffer );
		nvrhi::hash_combine( h, key.depthBias );
		nvrhi::hash_combine( h, key.slopeBias );
		nvrhi::hash_combine( h, key.preSkinned );
		return h;
	}
};

//puncho
extern idCVar r_usePipelineMemo;

// With developer 1 a pipeline or an image whose making held up a frame of play is named: true where more than 2 ms went by since
// the start and the level's first frames, whose hitch the load hides, are over
bool R_SlowCreate( uint64 startMicroSec, float& milliseconds );

/*
================
PipelineCache

A pipeline is made by the first draw that needs it, on the main thread, and the driver may take tens of milliseconds over it.
The list of what was drawn with ( generated/pipelines_<api>.txt under the save path ) lets a level load make them before play.
It is a cache: a line that names nothing this run has is passed over, one not drawn with in ten runs is dropped, and a file
of another build is not read, as the state bits are this build's
================
*/
class PipelineCache
{
public:

	PipelineCache();

	void Init( nvrhi::DeviceHandle deviceHandle );
	void Shutdown();

	void Clear();

	void WarmUp();							// at the end of a level load
	void WriteList( bool endOfRun );

	//puncho - keep the disabled path to one test followed by the original lookup.
	ID_INLINE nvrhi::GraphicsPipelineHandle GetOrCreatePipeline( const PipelineKey& key )
	{
		if( r_usePipelineMemo.GetBool() )
		{
			return GetOrCreatePipelineWithMemo( key );
		}
		return FindOrCreatePipeline( key );
	}

private:

	//puncho - the cache owns the pipeline; the memo must not add another reference.
	nvrhi::GraphicsPipelineHandle FindOrCreatePipeline( const PipelineKey& key );
	nvrhi::GraphicsPipelineHandle GetOrCreatePipelineWithMemo( const PipelineKey& key );
	PipelineKey					memoKey;
	nvrhi::IGraphicsPipeline*	memoPipeline;
	bool						memoValid;

	void GetRenderState( uint64 stateBits, PipelineKey key, nvrhi::RenderState& renderState );
	nvrhi::DepthStencilState::StencilOpDesc GetStencilOpState( uint64 stateBits );

	struct pipelineEntry_t
	{
		PipelineKey						key;
		nvrhi::GraphicsPipelineHandle	pipeline;
		bool							drawn;		// false while only WarmUp asked for it
	};

	// a key by names that hold in another run
	struct pipelineRecord_t
	{
		uint64							state;
		int								depthBias;
		float							slopeBias;
		idStr							framebuffer;
		idStr							program;
		int								runsUnused;
		uint8							preSkinned;
		bool							drawn;		// in this run
	};

	nvrhi::GraphicsPipelineHandle MakePipeline( const PipelineKey& key );
	void NoteDrawn( const PipelineKey& key );
	void ReadList();
	idStr ListName() const;

	nvrhi::DeviceHandle												device;
	idHashIndex														pipelineHash;
	idList<pipelineEntry_t>											pipelines;
	idList<pipelineRecord_t>										records;
	bool															listRead;
};


#endif
