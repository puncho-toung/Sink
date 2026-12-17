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

#include "precompiled.h"
#pragma hdrstop

#include <stddef.h>
#include <memory>

#include "renderer/RenderCommon.h"
#include "sys/DeviceManager.h"

extern DeviceManager* deviceManager;

compile_time_assert( sizeof( drawSurf_t ) <= 128 );
compile_time_assert( offsetof( drawSurf_t, gxBufferHandle ) == 70 );

namespace
{
struct gxBufferSlot_t
{
	bool				active = false;
	bool				pendingRelease = false;
	uint64				releaseFrame = 0;
	gxBufferBinding_t	binding;
};

struct gxBufferRegistryState_t
{
	gxBufferSlot_t		slots[GX_MAX_BUFFER_HANDLES];
	uint64				frameCounter = 0;
};

static idSysMutex				s_gxMutex;
static gxBufferRegistryState_t	s_gxState;

static const int MAX_PRE_VIEW_GPU_SIMS = 16;

struct gxPreViewSimEntry_t
{
	gxPreViewSimCallback_t	fn;
	void*					userData;
};

static gxPreViewSimEntry_t	s_preViewSims[MAX_PRE_VIEW_GPU_SIMS];
static int					s_numPreViewSims = 0;

static bool GxValidateBinding( const gxBufferBinding_t& binding )
{
	if( binding.vertexBuffer.Get() == nullptr || binding.indexBuffer.Get() == nullptr )
	{
		return false;
	}
	if( binding.vertexStride == 0 || binding.vertexStride != sizeof( idDrawVert ) )
	{
		return false;
	}
	const uint32 indexStride = binding.index32Bit ? 4u : 2u;
	if( ( binding.vertexOffset % sizeof( idDrawVert ) ) != 0 || ( binding.indexOffset % indexStride ) != 0 )
	{
		return false;
	}
	if( binding.hasPrevVertexBuffer )
	{
		if( binding.prevVertexBuffer.Get() == nullptr || ( binding.prevVertexOffset % sizeof( idDrawVert ) ) != 0 )
		{
			return false;
		}
	}
	return true;
}

static uint16 GxRegisterBufferIn( gxBufferRegistryState_t& state, const gxBufferBinding_t& binding )
{
	if( !GxValidateBinding( binding ) )
	{
		common->Warning( "R_GxRegisterBuffer: invalid binding (vb=%p, ib=%p, stride=%u, voff=%u, ioff=%u, idx32=%d)",
						 binding.vertexBuffer.Get(), binding.indexBuffer.Get(), binding.vertexStride,
						 binding.vertexOffset, binding.indexOffset, ( int )binding.index32Bit );
		return 0;
	}

	for( int i = 0; i < GX_MAX_BUFFER_HANDLES; i++ )
	{
		if( !state.slots[i].active && !state.slots[i].pendingRelease )
		{
			state.slots[i].active = true;
			state.slots[i].pendingRelease = false;
			state.slots[i].releaseFrame = 0;
			state.slots[i].binding = binding;
			return static_cast<uint16>( i + 1 );
		}
	}

	common->Warning( "R_GxRegisterBuffer: registry full (%d handles)", GX_MAX_BUFFER_HANDLES );
	return 0;
}

static bool GxUpdateBufferIn( gxBufferRegistryState_t& state, uint16 handle, const gxBufferBinding_t& binding )
{
	if( handle == 0 || handle > GX_MAX_BUFFER_HANDLES || !GxValidateBinding( binding ) )
	{
		return false;
	}
	gxBufferSlot_t& slot = state.slots[handle - 1];
	if( !slot.active || slot.pendingRelease )
	{
		return false;
	}
	slot.binding = binding;
	return true;
}

static void GxReleaseBufferIn( gxBufferRegistryState_t& state, uint16 handle )
{
	if( handle == 0 || handle > GX_MAX_BUFFER_HANDLES )
	{
		return;
	}
	gxBufferSlot_t& slot = state.slots[handle - 1];
	if( slot.active && !slot.pendingRelease )
	{
		slot.pendingRelease = true;
		slot.releaseFrame = state.frameCounter;
	}
}

static bool GxGetBufferIn( const gxBufferRegistryState_t& state, uint16 handle, gxBufferBinding_t& outBinding )
{
	if( handle == 0 || handle > GX_MAX_BUFFER_HANDLES )
	{
		return false;
	}
	const gxBufferSlot_t& slot = state.slots[handle - 1];
	if( !slot.active )
	{
		return false;
	}
	outBinding = slot.binding;
	return true;
}

static void GxAdvanceFrameIn( gxBufferRegistryState_t& state )
{
	state.frameCounter++;
	for( int i = 0; i < GX_MAX_BUFFER_HANDLES; i++ )
	{
		gxBufferSlot_t& slot = state.slots[i];
		if( slot.pendingRelease && ( state.frameCounter - slot.releaseFrame ) >= NUM_FRAME_DATA )
		{
			slot = gxBufferSlot_t();
		}
	}
}
} // namespace

/*
========================
R_GxRegisterBuffer
========================
*/
uint16 R_GxRegisterBuffer( const gxBufferBinding_t& binding )
{
	idScopedCriticalSection lock( s_gxMutex );
	return GxRegisterBufferIn( s_gxState, binding );
}

/*
========================
R_GxUpdateBuffer
========================
*/
bool R_GxUpdateBuffer( uint16 handle, const gxBufferBinding_t& binding )
{
	idScopedCriticalSection lock( s_gxMutex );
	return GxUpdateBufferIn( s_gxState, handle, binding );
}

/*
========================
R_GxReleaseBuffer
========================
*/
void R_GxReleaseBuffer( uint16 handle )
{
	idScopedCriticalSection lock( s_gxMutex );
	GxReleaseBufferIn( s_gxState, handle );
}

/*
========================
R_GxGetBuffer
========================
*/
bool R_GxGetBuffer( uint16 handle, gxBufferBinding_t& outBinding )
{
	idScopedCriticalSection lock( s_gxMutex );
	return GxGetBufferIn( s_gxState, handle, outBinding );
}

/*
========================
R_GxAdvanceFrame
========================
*/
void R_GxAdvanceFrame()
{
	idScopedCriticalSection lock( s_gxMutex );
	GxAdvanceFrameIn( s_gxState );
}

/*
========================
R_GxResetAll
========================
*/
void R_GxResetAll()
{
	idScopedCriticalSection lock( s_gxMutex );
	for( int i = 0; i < GX_MAX_BUFFER_HANDLES; i++ )
	{
		s_gxState.slots[i] = gxBufferSlot_t();
	}
	memset( s_preViewSims, 0, sizeof( s_preViewSims ) );
	s_numPreViewSims = 0;
	s_gxState.frameCounter = 0;
}

/*
========================
R_RegisterPreViewGpuSim
========================
*/
bool R_RegisterPreViewGpuSim( gxPreViewSimCallback_t fn, void* userData )
{
	if( fn == nullptr )
	{
		return false;
	}
	idScopedCriticalSection lock( s_gxMutex );
	for( int i = 0; i < s_numPreViewSims; i++ )
	{
		if( s_preViewSims[i].fn == fn && s_preViewSims[i].userData == userData )
		{
			return true;
		}
	}
	if( s_numPreViewSims >= MAX_PRE_VIEW_GPU_SIMS )
	{
		common->Warning( "R_RegisterPreViewGpuSim: max callbacks (%d) reached", MAX_PRE_VIEW_GPU_SIMS );
		return false;
	}
	s_preViewSims[s_numPreViewSims].fn = fn;
	s_preViewSims[s_numPreViewSims].userData = userData;
	s_numPreViewSims++;
	return true;
}

/*
========================
R_UnregisterPreViewGpuSim
========================
*/
void R_UnregisterPreViewGpuSim( gxPreViewSimCallback_t fn, void* userData )
{
	idScopedCriticalSection lock( s_gxMutex );
	for( int i = 0; i < s_numPreViewSims; i++ )
	{
		if( s_preViewSims[i].fn == fn && s_preViewSims[i].userData == userData )
		{
			for( int j = i; j + 1 < s_numPreViewSims; j++ )
			{
				s_preViewSims[j] = s_preViewSims[j + 1];
			}
			s_numPreViewSims--;
			s_preViewSims[s_numPreViewSims].fn = nullptr;
			s_preViewSims[s_numPreViewSims].userData = nullptr;
			return;
		}
	}
}

/*
========================
R_RunPreViewGpuSim
========================
*/
bool R_RunPreViewGpuSim( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( commandList == nullptr )
	{
		return false;
	}

	gxPreViewSimEntry_t localSims[MAX_PRE_VIEW_GPU_SIMS];
	int count = 0;
	{
		idScopedCriticalSection lock( s_gxMutex );
		count = s_numPreViewSims;
		for( int i = 0; i < count; i++ )
		{
			localSims[i] = s_preViewSims[i];
		}
	}

	if( count == 0 )
	{
		return false;
	}

	bool ranAny = false;
	for( int i = 0; i < count; i++ )
	{
		if( localSims[i].fn != nullptr && localSims[i].fn( commandList, viewDef, localSims[i].userData ) )
		{
			ranAny = true;
		}
	}
	return ranAny;
}

/*
========================
gxSocketTest
========================
*/
CONSOLE_COMMAND( gxSocketTest, "self-test H6 gxBufferHandle R32_UINT registry & R_RunPreViewGpuSim callback", NULL )
{
	const bool sizeOk = ( sizeof( drawSurf_t ) <= 128 );
	const bool offsetOk = ( offsetof( drawSurf_t, gxBufferHandle ) == 70 );
	common->Printf( "gxSocketTest: sizeof(drawSurf_t)=%u (<=128: %s), offsetof(gxBufferHandle)=%u (==70: %s)\n",
					( unsigned )sizeof( drawSurf_t ), sizeOk ? "OK" : "FAIL",
					( unsigned )offsetof( drawSurf_t, gxBufferHandle ), offsetOk ? "OK" : "FAIL" );

	if( deviceManager == nullptr || deviceManager->GetDevice() == nullptr )
	{
		common->Warning( "gxSocketTest: FAIL (no NVRHI device)" );
		return;
	}

	const bool fragAtomics = deviceManager->GetFragmentStoresAndAtomicsSupported();
	const bool indepBlend = deviceManager->GetIndependentBlendSupported();
	common->Printf( "gxSocketTest: fragmentStoresAndAtomics=%d, independentBlend=%d\n",
					( int )fragAtomics, ( int )indepBlend );

	nvrhi::IDevice* dev = deviceManager->GetDevice();

	nvrhi::BufferDesc vbDesc;
	vbDesc.byteSize = 3 * sizeof( idDrawVert );
	vbDesc.isVertexBuffer = true;
	vbDesc.debugName = "gxSocketTest_VB";
	nvrhi::BufferHandle testVB = dev->createBuffer( vbDesc );

	nvrhi::BufferDesc ibDesc;
	ibDesc.byteSize = 3 * sizeof( uint32 );
	ibDesc.isIndexBuffer = true;
	ibDesc.debugName = "gxSocketTest_IB_R32";
	nvrhi::BufferHandle testIB = dev->createBuffer( ibDesc );

	if( !testVB || !testIB )
	{
		common->Warning( "gxSocketTest: FAIL (failed to create temporary VB/IB)" );
		return;
	}

	gxBufferBinding_t badVtxOff = {};
	badVtxOff.vertexBuffer = testVB;
	badVtxOff.indexBuffer = testIB;
	badVtxOff.vertexOffset = 4;
	badVtxOff.indexOffset = 0;
	badVtxOff.numVerts = 3;
	badVtxOff.numIndexes = 3;
	badVtxOff.vertexStride = sizeof( idDrawVert );
	badVtxOff.index32Bit = true;

	gxBufferBinding_t badIdxOff = badVtxOff;
	badIdxOff.vertexOffset = 0;
	badIdxOff.indexOffset = 2;

	// Exercise the registry against an isolated instance so live handles and frameCounter are never disturbed
	std::unique_ptr<gxBufferRegistryState_t> testState( new gxBufferRegistryState_t() );
	const bool alignRejectOk = ( GxRegisterBufferIn( *testState, badVtxOff ) == 0 ) && ( GxRegisterBufferIn( *testState, badIdxOff ) == 0 );

	gxBufferBinding_t binding = badVtxOff;
	binding.vertexOffset = 0;
	binding.indexOffset = 0;

	const uint16 handle = GxRegisterBufferIn( *testState, binding );
	gxBufferBinding_t zeroGot = {};
	gxBufferBinding_t got = {};
	const bool regOk = ( handle != 0 ) && !GxGetBufferIn( *testState, 0, zeroGot ) && GxGetBufferIn( *testState, handle, got ) &&
					   ( got.vertexBuffer.Get() == testVB.Get() ) && ( got.indexBuffer.Get() == testIB.Get() ) &&
					   ( got.vertexStride == sizeof( idDrawVert ) ) && got.index32Bit;

	struct testSimState_t
	{
		bool called;
	};
	testSimState_t simState = { false };
	auto testCallback = []( nvrhi::ICommandList* /*cmdList*/, const viewDef_t* /*vd*/, void* userData ) -> bool
	{
		testSimState_t* s = static_cast<testSimState_t*>( userData );
		s->called = true;
		return true;
	};

	nvrhi::CommandListHandle testCmd = dev->createCommandList();
	bool hadOtherSims = false;
	{
		idScopedCriticalSection lock( s_gxMutex );
		hadOtherSims = ( s_numPreViewSims > 0 );
	}
	const bool simRegOk = R_RegisterPreViewGpuSim( testCallback, &simState )
						  && R_RegisterPreViewGpuSim( testCallback, &simState );
	bool simRanOk = false;
	if( testCmd != nullptr )
	{
		testCmd->open();
		if( hadOtherSims )
		{
			simRanOk = testCallback( testCmd.Get(), NULL, &simState ) && simState.called;
		}
		else
		{
			simRanOk = R_RunPreViewGpuSim( testCmd.Get(), NULL ) && simState.called;
		}
		testCmd->close();
		dev->executeCommandList( testCmd );
		dev->waitForIdle();
		testCmd.Reset();
	}
	R_UnregisterPreViewGpuSim( testCallback, &simState );

	GxReleaseBufferIn( *testState, handle );
	gxBufferBinding_t afterRelease = {};
	const bool stillLiveOk = GxGetBufferIn( *testState, handle, afterRelease ) && !GxUpdateBufferIn( *testState, handle, binding );
	for( uint32 f = 0; f < NUM_FRAME_DATA; f++ )
	{
		GxAdvanceFrameIn( *testState );
	}
	const bool reclaimedOk = !GxGetBufferIn( *testState, handle, afterRelease );

	testState.reset();
	badVtxOff = gxBufferBinding_t();
	badIdxOff = gxBufferBinding_t();
	binding = gxBufferBinding_t();
	zeroGot = gxBufferBinding_t();
	got = gxBufferBinding_t();
	afterRelease = gxBufferBinding_t();
	testVB.Reset();
	testIB.Reset();
	dev->waitForIdle();
	dev->runGarbageCollection();

	const bool allPass = sizeOk && offsetOk && alignRejectOk && regOk && simRegOk && simRanOk && stillLiveOk && reclaimedOk;
	common->Printf( "gxSocketTest: %s\n", allPass ? "PASS" : "FAIL" );
}
