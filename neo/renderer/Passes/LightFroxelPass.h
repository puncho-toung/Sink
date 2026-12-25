/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Phillip Melnichenko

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

#pragma once

#include <nvrhi/nvrhi.h>
#include "idlib/bv/Bounds.h"

struct viewDef_t;
struct viewLight_t;
struct fogMediaList_t;
class idRenderWorldLocal;

static const int LF_KIND_NONE			= 0;
static const int LF_KIND_SPOT_PROJ		= 1;
static const int LF_KIND_SPOT_EMITTER	= 2;
static const int LF_KIND_POINT			= 3;
static const int LF_KIND_SUN			= 4;

static const uint32 LFR_DIRTY			= ( 1u << 0 );
static const uint32 LFR_TEMPORAL_VALID	= ( 1u << 1 );

static const int LF_MAX_ROWS			= 64;
static const int LF_ATLAS_DIM			= 512;
static const int LF_ATLAS_SLICES		= 32;
static const int LF_CELL_SIZE			= 32;
static const int LF_GRID_CELLS			= LF_ATLAS_DIM / LF_CELL_SIZE;	// 16 x 16 = 256 cells
static const int LF_MAX_WORK_GROUPS		= ( LF_ATLAS_DIM / 8 ) * ( LF_ATLAS_DIM / 8 );	// 4096 groups max

// GPU mirror of rows in shaders/lightfroxel.inc.hlsl (8 x float4 = 128 B)
struct lightFroxelRow_t
{
	idVec4	projX;			// row 0
	idVec4	projY;			// row 1
	idVec4	projQ;			// row 2
	idVec4	originNear;		// row 3: xyz = origin / sun box top corner rel, w = nearZ
	idVec4	rangeWarp;		// row 4: x = farZ / boxDepth, y = invLogDenom / invBoxDepth, z = knee, w = invTileW
	idVec4	atlasRect;		// row 5: xy = tile u0, v0; zw = tile uSpan, vSpan
	idVec4	meta;			// row 6: x = kind, y = flags, z = temporalAlpha, w = tileW
	idVec4	aux;			// row 7: x = uTileStride (point back hemi), y = unused, z = jitterSeed, w = 1/32
};
compile_time_assert( sizeof( lightFroxelRow_t ) == 128 );

struct lightFroxelViewMedia_t
{
	bool		hasAny;
	bool		unbounded;
	idBounds	worldBounds;
};

struct lightFroxelEntry_t
{
	const viewLight_t*	vLight;
	int					uniqueId;
	bool				heroTagged;
};

struct lightFroxelView_t
{
	lightFroxelEntry_t*	entries;
	int					numEntries;
};

struct lightCandidate_t
{
	const viewLight_t*	vLight;
	int					uniqueId;
	int					kind;
	float				score;
};

// Frontend-only snapshot of view V4 media list and eligible lights (zero backend lightDef reads).
void R_LightFroxelPrepareView( viewDef_t* viewDef );
// Thread-safe per-view media summary & frontend eligibility gate (zero function-local static cache).
void R_LightFroxelComputeViewMedia( const viewDef_t* viewDef, lightFroxelViewMedia_t& outMedia, fogMediaList_t* outV4List = NULL );
bool R_LightFroxelEligible( const viewDef_t* viewDef, const viewLight_t* vLight, const lightFroxelViewMedia_t& media );

class LightFroxelPass
{
public:
	explicit LightFroxelPass( nvrhi::IDevice* device );
	~LightFroxelPass();

	void				Render( nvrhi::ICommandList* commandList, const viewDef_t* viewDef );
	void				ReleaseResources();
	void				ReleaseLevelResources();
	void				ResetForLevelLoad();
	void				ResetPipelines();
	void				WarmUpPipelines();

	int					RowForViewLight( const viewLight_t* vLight ) const;
	bool				RenderedForView( const viewDef_t* viewDef ) const { return m_Rendered && m_RenderedView == viewDef; }
	bool				IsActive() const { return m_Rendered && m_ActiveRows > 0 && m_Atlas != nullptr && m_RowsBuffer != nullptr; }

	int					ActiveRows() const { return m_ActiveRows; }
	int					ActiveSlot() const { return 0; }
	int					LastStaticSkips() const { return m_LastStaticSkips; }
	nvrhi::IBuffer*		RowsBuffer() const { return m_RowsBuffer.Get(); }
	nvrhi::ITexture*	AtlasTexture() const { return m_Atlas.Get(); }
	uint64				AtlasBytes() const { return m_Atlas ? ( 1ULL * LF_ATLAS_DIM * LF_ATLAS_DIM * LF_ATLAS_SLICES * 2ULL ) : 0ULL; }

	static bool			ProbeRequested();

private:
	struct tileSlot_t
	{
		bool			used;
		int				uniqueId;
		int				lastUsedFrame;
		int				kind;
		int				cellX;
		int				cellY;
		int				cellsW;
		int				cellsH;
		idVec3d			lastWorldOrigin;
		idVec3			lastLightCenter;
		float			lastRange;
		int64			lastSunGrid[3];
		float			lastSunHalfRange;
		uint64			lastMediaHash;
		uint64			lastGeomHash;
		int				convergedFrames;
	};

	struct rowMapping_t
	{
		const viewLight_t*	vLight;
		int					row1Based;
		int					slotIdx;
		int					atlasX;
		int					atlasY;
		int					tileW;
	};

	struct probeRowInfo_t
	{
		int				row1Based;
		int				kind;
		int				tileX;
		int				tileY;
		int				tileW;
	};

	static const int	MAX_PROBE_ROWS = 16;
	static const int	PROBE_SAMPLES_PER_ROW = 3;	// center, inner mid, outer corner

	bool				EnsurePipeline();
	bool				EnsureResources( nvrhi::ICommandList* commandList );
	void				ClearGridCells();
	void				MarkGridCells( int cx, int cy, int cw, int ch, bool occupied );
	bool				CellsFree( int cx, int cy, int cw, int ch ) const;
	int					AllocateTileSlot( int uniqueId, int kind, int cellsW, int cellsH, int frame );
	void				StageProbe( nvrhi::ICommandList* commandList, const lightFroxelRow_t* rows, int numRows );
	void				PollProbe();

	nvrhi::IDevice*					m_Device;
	nvrhi::ShaderHandle				m_FillShader;
	nvrhi::BindingLayoutHandle		m_FillLayout;
	nvrhi::ComputePipelineHandle	m_FillPipeline;
	int								m_FillShaderIndex;
	bool							m_WarnedUnsupported;

	nvrhi::TextureHandle			m_Atlas;			// Lazy 512x512x32 R16F single in-place UAV atlas (16.00 MiB active, 0 B idle)
	nvrhi::BufferHandle				m_RowsBuffer;		// Lazy 64 x 128 B lightFroxelRow_t
	nvrhi::BufferHandle				m_FillExtraBuffer;	// Lazy 64 x 64 B ray reconstruction params
	nvrhi::BufferHandle				m_TileWorkBuffer;	// Lazy uint4[4096] tile group dispatch list
	nvrhi::BufferHandle				m_V4MediaBuffer;	// Lazy fogMedium_t[64] V4 media copy
	nvrhi::BufferHandle				m_ConstantBuffer;	// Lazy lightFroxelFillCB_t

	// 1-element dummy Track M fallbacks when VolumetricFogPass is disabled (r_volumetricFog 0)
	nvrhi::BufferHandle				m_DummyVolBuf;
	nvrhi::BufferHandle				m_DummyLayerBuf;
	nvrhi::BufferHandle				m_DummyElemBuf;
	nvrhi::BufferHandle				m_DummyLookBuf;
	nvrhi::BufferHandle				m_DummySwirlBuf;
	nvrhi::TextureHandle			m_DummyStirTex;
	nvrhi::BufferHandle				m_DummyStirMetaBuf;

	nvrhi::BindingSetHandle			m_FillSet;
	nvrhi::IResource*				m_FillSetKey[9];

	tileSlot_t						m_Tiles[LF_MAX_ROWS];
	bool							m_GridUsed[LF_GRID_CELLS][LF_GRID_CELLS];
	rowMapping_t					m_RowMappings[LF_MAX_ROWS];
	lightFroxelRow_t				m_LastUploadedRows[LF_MAX_ROWS];
	int								m_UploadedRowCount;
	bool							m_RowsUploaded;
	idList<lightCandidate_t>		m_Candidates;
	int								m_ActiveRows;
	int								m_LastTileSize;
	int								m_IdleFrames;
	int								m_LastStaticSkips;
	uint64							m_LastGlobalMediaHash;
	int								m_LastViewTimeMs;
	bool							m_HasLastViewTime;
	bool							m_Rendered;
	const viewDef_t*				m_RenderedView;
	const idRenderWorldLocal*		m_LastWorld;

	// Deferred NUM_FRAME_DATA staging readback for lightFroxelProbe
	nvrhi::TextureHandle			m_ProbeStrip;
	nvrhi::StagingTextureHandle		m_ProbeStaging;
	int								m_ProbeWait;
	bool							m_ProbeStaged;
	int								m_ProbeNumRows;
	int								m_ProbeStaticSkips;
	uint64							m_ProbeAtlasBytes;
	probeRowInfo_t					m_ProbeRows[MAX_PROBE_ROWS];
};
