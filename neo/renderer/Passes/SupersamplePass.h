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
#ifndef RENDERER_PASSES_SUPERSAMPLEPASS_H_
#define RENDERER_PASSES_SUPERSAMPLEPASS_H_

/*
================================================================================================

WP-J32: supersampling's shrink ( plans/renderer-upgrade/supersample-2026-11-27/00-PROPOSAL.md, 2.3 )

A scaled view draws its scene and runs TAA at the render size; this one compute pass ( supersample_shrink.cs.hlsl, a
16 x 16 tile a group ) then writes the view's place in the window into window-size images, which the tonemap and the
bloom read in place of the scene's:

	the colour		the area-weighted mean of the window pixel's footprint, on TAA's PQ-encoded values, decoded
	the glow mask	the footprint's texel with the largest red, both its channels ( the gate's style slot rides on it )
	the depth		level 0: the one render pixel nearest the window pixel's centre; level 2: the farthest depth of all
					that lies under each of its texels; level 1 is not read

The pass and its images live while the back end's images are at a render size above the window's: the back end makes
the pass in GL_StartFrame and ClearCaches deletes it with every resize. Nothing of it exists at factor 1. The images are
cleared at their first use, every level, so a texel the pass never writes ( beyond a cropped view, the depth's level 1 ) is
zero and in a known state. A view whose bloom wants neither the mask nor the depth runs the colour-only form, which binds
the frame and the colour alone. Where a shader, a pipeline, an image or a binding set could not be made, Shrink says so
and the back end draws the view by its fallback ( idRenderBackend::SupersampleBlitDown ).

================================================================================================
*/

// the push constants, lane for lane those of supersample_shrink.cs.hlsl
struct supersampleShrinkConstants_t
{
	int32_t		srcRect[4];		// the view's viewport in the render-size images: origin, size
	int32_t		dstRect[4];		// the view's place in the window: origin, size
	float		scale[2];		// render pixels a window pixel on each axis: the viewport's size over the place's
	float		pqC;			// TAA's PQ range, r_taaMaxRadiance, and its inverse
	float		invPqC;
	uint32_t	flags;			// SUPERSAMPLE_SHRINK_MASK, SUPERSAMPLE_SHRINK_DEPTH
	uint32_t	pad[3];
};

static const uint32_t SUPERSAMPLE_SHRINK_MASK	= 1;	// shrink the glow mask ( a view under the bloom's gate that wrote one )
static const uint32_t SUPERSAMPLE_SHRINK_DEPTH	= 2;	// write the depth's two levels ( a view the bloom serves, with the Hi-Z )

class SupersampleShrinkPass
{
public:
	SupersampleShrinkPass( nvrhi::IDevice* device, int windowWidth, int windowHeight );

	// false when a shader, the layout, a pipeline or an image could not be made: the back end then draws the view without
	// the shrink
	bool				IsValid() const
	{
		return m_Valid;
	}

	// The view's shrink from frame ( _taaResolved or _currentRenderHDR ), the glow mask and the Hi-Z, all at the render
	// size, into the images below over the view's place in the window ( held inside them ). False where it drew nothing
	bool				Shrink( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::ITexture* frame, nvrhi::ITexture* mask, nvrhi::ITexture* hiZ, uint32_t flags );
	void				ResetForLevelLoad();

	nvrhi::ITexture*	GetColor() const
	{
		return m_Color;
	}
	nvrhi::ITexture*	GetMask() const
	{
		return m_Mask;
	}
	nvrhi::ITexture*	GetDepth() const
	{
		return m_Depth;
	}

private:
	nvrhi::DeviceHandle				m_Device;
	bool							m_Valid;

	// [ form ][ outputs ]: form 0 any factor ( the area-weighted loop ), 1 a render size exactly twice the place's ( 2 x 2
	// of equal weight ); outputs 0 the colour alone, 1 the colour, the mask and the depth
	nvrhi::ShaderHandle				m_Shaders[2][2];
	nvrhi::ComputePipelineHandle	m_Pipelines[2][2];
	nvrhi::BindingLayoutHandle		m_Layouts[2];		// by outputs
	bool							m_Fresh;			// the images are not cleared yet

	// at the window's size
	nvrhi::TextureHandle			m_Color;
	nvrhi::TextureHandle			m_Mask;
	nvrhi::TextureHandle			m_Depth;			// three levels

	// the sets for the inputs they were made for, by outputs: the frame is one of two images, the mask and the Hi-Z one each
	static const int				MAX_SETS = 2;
	nvrhi::BindingSetHandle			m_Sets[2][MAX_SETS];
	nvrhi::ITexture*				m_SetInputs[2][MAX_SETS][3];
	int								m_NextSet[2];
};

#endif // RENDERER_PASSES_SUPERSAMPLEPASS_H_
