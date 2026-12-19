/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2022 Robert Beckebans
Copyright (C) 2016-2017 Dustin Land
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

#ifndef __RENDERBACKEND_NVRHI_LOCAL_H__
#define __RENDERBACKEND_NVRHI_LOCAL_H__

// NVRHI backend-private shared declarations for RenderBackend_NVRHI*.cpp.
// Never include this header from RenderBackend.h or outside neo/renderer/NVRHI/.
// INVARIANT: ZERO mutable static variables and ZERO non-inline static functions.

class DeviceManager;

extern DeviceManager* deviceManager;
extern idCVar r_drawFlickerBox;

static ID_INLINE void CopyBindingSetDescInPlace( nvrhi::BindingSetDesc& dst, const nvrhi::BindingSetDesc& src, size_t extraSlots = 0 )
{
	const size_t baseCount = src.bindings.size();
	dst.bindings.resize( baseCount + extraSlots );
	for( size_t i = 0; i < baseCount; i++ )
	{
		dst.bindings[i] = src.bindings[i];
	}
	dst.trackLiveness = src.trackLiveness;
}

static ID_INLINE void SetFogBindingSetInPlace( nvrhi::BindingSetDesc& fogSet, nvrhi::IBuffer* froxelFogParms, nvrhi::ITexture* froxelVolume, nvrhi::ISampler* linearClamp )
{
	if( fogSet.bindings.empty() )
	{
		fogSet.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, froxelFogParms ),
			nvrhi::BindingSetItem::Texture_SRV( 15, froxelVolume ),
			nvrhi::BindingSetItem::Sampler( 5, linearClamp )
		};
	}
	else
	{
		fogSet.bindings[0].resourceHandle = froxelFogParms;
		fogSet.bindings[1].resourceHandle = froxelVolume;
		fogSet.bindings[2].resourceHandle = linearClamp;
	}
}

#endif // __RENDERBACKEND_NVRHI_LOCAL_H__
