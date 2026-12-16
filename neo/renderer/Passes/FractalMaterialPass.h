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

class idImage;
class idMaterial;
class MipMapGenPass;
struct viewDef_t;
struct fractalDecl_t;

// GX6: 16-byte exact lookup key covering every texel-determining variable.
// side == 0 is the invalid / unloaded sentinel.
struct fractalKey_t
{
	int16	c[2];
	int16	center[2];
	uint16	halfSpan;
	uint16	side;
	byte	mode;
	byte	palette;
	byte	limit;
	byte	zero;
};
static_assert( sizeof( fractalKey_t ) == 16, "fractalKey_t must be 16 bytes" );

struct fractalConstants_t
{
	int32	cx;
	int32	cy;
	int32	centerX;
	int32	centerY;
	uint32	halfSpan;
	uint32	side;
	uint32	limit;
	uint32	flags;		// mode + 2 * palette
};
static_assert( sizeof( fractalConstants_t ) == 32, "fractalConstants_t must be 32 bytes" );

class FractalMaterialPass
{
public:
	static const int MAX_SLOTS = 2;
	static const int MAX_SURFACE_INSPECT = 8192;
	static const int NUM_MIPS = 5;

	explicit FractalMaterialPass( nvrhi::IDevice* device, const char* slotNamePrefix = "_fractalSlot" );
	~FractalMaterialPass();

	void		BeginFrame();
	bool		PreViewUpdate( nvrhi::ICommandList* commandList, const viewDef_t* viewDef );
	void		CommitSubmitted();
	void		DiscardPending();
	void		ReleaseImages();

	idImage*	GetImageForMaterial( const idMaterial* material ) const;

	// Helpers shared with gxFractalTest
	static fractalKey_t	DeriveKey( const fractalDecl_t& decl, int timeMs, int quality );
	bool				DispatchDirectForTest( const fractalKey_t& key, int slotIdx, nvrhi::TextureHandle& outTex );

private:
	struct fractalSlot_t
	{
		fractalKey_t			committedKey;
		fractalKey_t			pendingKey;
		idImage*				image;
		nvrhi::ITexture*		cachedTex;
		nvrhi::BindingSetHandle	writeSet;
		MipMapGenPass*			mipGen;
		int						allocSide;
		uint64					lastUsedSerial;
		bool					usedThisList;
		bool					dirtyThisList;
	};

	bool	EnsurePipeline();
	bool	EnsureSlotResources( int slotIdx, int side );
	void	DestroySlotResources( int slotIdx );
	bool	DispatchKeyToSlot( nvrhi::ICommandList* commandList, const fractalKey_t& key, int slotIdx );

	nvrhi::DeviceHandle			m_Device;
	const char*					m_SlotNamePrefix;
	int							m_ShaderIdx;
	nvrhi::ShaderHandle			m_CachedShader;
	nvrhi::ShaderHandle			m_CachedMipShader;
	nvrhi::BindingLayoutHandle	m_BindingLayout;
	nvrhi::BufferHandle			m_ConstantBuffer;
	nvrhi::ComputePipelineHandle m_Pso;
	bool						m_WarnedUnavailable;

	fractalSlot_t				m_Slots[MAX_SLOTS];
	uint64						m_UseSerial;

	// Per-command-list state
	bool						m_ListTimeLatched;
	int							m_ListTimeMs;
	int							m_ListQuality;
	int							m_ListDispatches;
	bool						m_HasPending;
};
