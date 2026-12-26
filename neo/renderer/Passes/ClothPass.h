/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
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
#include "../ClothBridge.h"

struct viewDef_t;

class ClothPass
{
public:
	static const int MAX_SLOTS			= GX_CLOTH_MAX_SLOTS;		// 4 panels at Full
	static const int MAX_VERTS_PER_SIDE	= GX_CLOTH_MAX_GRID_VERTS;	// 256
	static const int MAX_VERTS_PER_SLOT	= MAX_VERTS_PER_SIDE * 2;	// front + back
	static const int MAX_TRIS_PER_SIDE	= 256 * 2;					// safe ceiling across any (c,r) with c*r<=256
	static const int MAX_IDX_PER_SIDE	= MAX_TRIS_PER_SIDE * 3;	// 1536 R32_UINT indices
	static const int MAX_IDX_PER_SLOT	= MAX_IDX_PER_SIDE * 2;		// front + back

	explicit ClothPass( nvrhi::IDevice* device, bool publishLive = true );
	~ClothPass();

	void		BeginFrame();
	bool		PreViewUpdate( nvrhi::ICommandList* commandList, const viewDef_t* viewDef );
	void		ReleaseGpuResources();
	void		ResetForLevelLoad();

	// Helpers shared with gxClothTest
	bool		DispatchDirectForTest( int slotIdx,
									   int cols,
									   int rows,
									   bool hasBackSide,
									   const gxClothRestVertDesc_t* restVerts,
									   const idVec3& rootLocal,
									   float envelopeR,
									   float bendCompliance,
									   const idVec3& gravityLocal,
									   const idVec3& windLocal,
									   float dt,
									   float previousH,
									   int substeps,
									   bool resetToRest,
									   bool frozen,
									   const gxClothCapsule_t* capsulesLocal,
									   const gxClothCapsule_t* prevCapsulesLocal,
									   int numCapsules,
									   idDrawVert* outFrontVerts,
									   idDrawVert* outBackVerts );

private:
	struct slotRuntime_t
	{
		int					boundPanelId;
		int					uploadedCols;
		int					uploadedRows;
		int					lastSimFrame;
		int					lastSimTimeMs;
		int					lastWriteBank;
		int					lastWriteFrame;
		uint32				lastVertOffsetFront;
		uint32				lastVertOffsetBack;
		uint32				lastNumVerts;
		float				previousH;
		idVec3				lastOrigin;
		idMat3				lastAxis;
		idVec3				lastRootWorld;
		gxClothCapsule_t	prevCapsulesWorld[GX_CLOTH_MAX_CAPSULES];
		int					numPrevCapsules;
		bool				indexUploaded;
		bool				restUploaded;
		bool				hasValidState;
		uint16				handleFront;
		uint16				handleBack;
	};

	static bool	PreViewCallbackThunk( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, void* userData );
	bool		EnsurePipeline();
	bool		EnsureGpuBuffers();
	void		UnregisterSlotHandles();
	void		UploadSlotIndices( nvrhi::ICommandList* commandList, int slotIdx, int cols, int rows );
	void		UploadSlotRestVerts( nvrhi::ICommandList* commandList, int slotIdx, const gxClothRestVertDesc_t* verts, int vertCount );

	nvrhi::IDevice*					m_Device;
	bool							m_PublishLive;
	int								m_ShaderIdx;
	bool							m_WarnedUnavailable;
	bool							m_CallbackRegistered;
	int								m_LastDispatchedFrame;
	int								m_IdleFrames;

	nvrhi::ShaderHandle				m_CachedShader;
	nvrhi::BindingLayoutHandle		m_BindingLayout;
	nvrhi::ComputePipelineHandle	m_Pso;

	nvrhi::BufferHandle				m_PatchBuffer;
	nvrhi::BufferHandle				m_RestBuffer;
	nvrhi::BufferHandle				m_StateBuffer;
	nvrhi::BufferHandle				m_ClothIndexBuffer;
	nvrhi::BufferHandle				m_ClothVertBank[NUM_FRAME_DATA];
	nvrhi::BindingSetHandle			m_BindingSets[NUM_FRAME_DATA];

	slotRuntime_t					m_Slots[MAX_SLOTS];
};
