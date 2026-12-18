/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 2014-2022 Robert Beckebans
Copyright (C) 2022 Stephen Pridham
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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __FRAMEBUFFER_H__
#define __FRAMEBUFFER_H__

static const int MAX_SHADOWMAP_RESOLUTIONS = 5;
static const int MAX_GLOW_BUFFERS = 2;
static const int MAX_HIERARCHICAL_ZBUFFERS = 6; // native resolution + 5 MIP LEVELS

static const int ENVPROBE_CAPTURE_SIZE = 256;
static const int RADIANCE_OCTAHEDRON_SIZE = 256;						//actually a cube now
static const int IRRADIANCE_OCTAHEDRON_SIZE = 30 + 2;					

// RB: shadow resolutions used in 1.3
//static	int shadowMapResolutions[MAX_SHADOWMAP_RESOLUTIONS] = { 2048, 1024, 512, 512, 256 };

// if we use higher resolutions than this than the shadow casting lights don't fit into the 16384^2 atlas anymore
static	int shadowMapResolutions[MAX_SHADOWMAP_RESOLUTIONS] = { 1024, 512, 256, 256, 128 };


class Framebuffer
{
public:

	Framebuffer( const char* name, int width, int height );
	Framebuffer( const char* name, const nvrhi::FramebufferDesc& desc );

	virtual ~Framebuffer();

	static void				Init();
	static void				Shutdown();
	static void				CheckFramebuffers();
	static Framebuffer*		Find( const char* name );
	static void				ResizeFramebuffers( bool reloadImages = true );
	static void				ReloadImages();
	static void				ReleaseSmaaBlend();
	static nvrhi::IFramebuffer* CaptureTargetFBO( idImage* image, int width, int height, bool linearHdr = false );
	static void				ReleaseCaptureTarget( idImage* image, bool purgeImage, bool dropBindings = true );

	void					Bind();
	bool					IsBound();
	static void				Unbind();
	static bool				IsDefaultFramebufferActive();
	static Framebuffer*		GetActiveFramebuffer();

	void					AddColorBuffer( int format, int index, int multiSamples = 0 );
	void					AddDepthBuffer( int format, int multiSamples = 0 );
	void					AddStencilBuffer( int format, int multiSamples = 0 );

	void					AttachImage2D( int target, idImage* image, int index, int mipmapLod = 0 );
	void					AttachImageDepth( int target, idImage* image );
	void					AttachImageDepthLayer( idImage* image, int layer );

	// check for OpenGL errors
	void					Check();
	uint32_t				GetFramebuffer() const
	{
		return frameBuffer;
	}

	int						GetWidth() const
	{
		return width;
	}

	int						GetHeight() const
	{
		return height;
	}

	bool					IsMultiSampled() const
	{
		return msaaSamples;
	}

	void					Resize( int width_, int height_ )
	{
		width = width_;
		height = height_;
	}

	nvrhi::IFramebuffer*	GetApiObject()
	{
		return apiObject;
	}

	const char*				GetName() const
	{
		return fboName.c_str();
	}

#if ID_REVERSED_Z
	nvrhi::Format			GetDepthFormat() const
	{
		return apiObject->getFramebufferInfo().depthFormat;
	}
#endif

	idScreenRect			GetViewPortInfo() const;

private:
	idStr						fboName;

	// FBO object
	uint32_t					frameBuffer;

	uint32_t					colorBuffers[16];
	int							colorFormat;

	uint32_t					depthBuffer;
	int							depthFormat;

	uint32_t					stencilBuffer;
	int							stencilFormat;

	int							width;
	int							height;

	bool						msaaSamples;

	nvrhi::FramebufferHandle	apiObject;

	static idList<Framebuffer*>	framebuffers;
};

struct globalFramebuffers_t
{
	idList<Framebuffer*>		swapFramebuffers;
	Framebuffer*				shadowAtlasFBO;
	Framebuffer*				shadowFBO[MAX_SHADOWMAP_RESOLUTIONS][6];
	Framebuffer*				hdrFBO;
	Framebuffer*				hdrDepthFBO;	// depth-only single-sampled _currentDepth target
	Framebuffer*				hdrGlowFBO;		// WP-J21: _hdr with the glow mask as a second target; NULL without independent blend ( the gate is then off )
	Framebuffer*				ldrFBO;
	Framebuffer*				postProcFBO; // HDR16 used by 3D effects like heatHaze
	Framebuffer*				taaMotionVectorsFBO;
	Framebuffer*				taaMotionVectorsDepthFBO;
	Framebuffer*				taaResolvedFBO;
	Framebuffer*				envprobeFBO;
	Framebuffer*				glowFBO[MAX_GLOW_BUFFERS];	// unused
	Framebuffer*				transparencyFBO;			// unused
	Framebuffer*				gtaoMaskFBO;				// GTAO ( 2026-12-03 ): _gtaoMask against the prepass depth
	Framebuffer*				csDepthFBO[MAX_HIERARCHICAL_ZBUFFERS];
	Framebuffer*				geometryBufferFBO;
	// ---- TRACK J ( WP-J32 ): SMAA's input and edges framebuffers removed ( plan row 367 ); _smaaBlend is lazy-allocated
	// on first use by retro / CRT post-FX passes ( 0 B at default settings ) ----
	Framebuffer*				smaaBlendFBO;
	idImage*					smaaBlendImage;
	// ---- END TRACK J ----
	Framebuffer*				guiRenderTargetFBO;
	Framebuffer*				accumFBO;
	// ---- TRACK J ( WP-J32 ): above factor 1 only, the scene's copy at the render size and its framebuffer: a scaled view's
	// two copies of the screen go into it, and _currentRender binds it while the back end's flag says so
	// ( idRenderBackend::SetCurrentImage ). Not an image of the image manager's list; NULL at factor 1 ----
	Framebuffer*				sceneCopyFBO;
	idImage*					sceneCopyImage;
	// ---- END TRACK J ----
	// ---- TRACK K ( review K-b, stage 2, 4 ): the portal sky's capture, an image of its own so that nothing writing
	// _currentRender between the capture and the sky's draw ( a subview's post-process copy, r_supersampleCopyAlways ) can
	// overwrite it ( R_PortalSkyCopy ). Not an image of the image manager's list; NULL until a portal sky is captured ----
	Framebuffer*				portalSkyFBO;
	idImage*					portalSkyImage;
	// ---- TRACK K end ----
	// ---- TRACK J ( WP-J17 ): MSAA, made only while the frame asks for it ( r_antiAliasing 3 or 4, R_MsaaHeldSamples above
	// 1; never above factor 1 ). The main view draws its prepass, lit passes, stages, translucents, particles, fog apply and
	// fog lights into multisampled twins of _currentRenderHDR, _currentDepth and _glowMask ( their formats at their size;
	// Framebuffer_NVRHI.cpp holds them ) and resolves the colour and the glow mask into those single-sampled images before
	// the post process; _currentDepth and _currentNormals come from a single-sampled prepass and G-buffer pass of their own
	// ( phase B ). NULL and 0 at a count of 1 ----
	Framebuffer*				msaaFBO;			// colour + depth
	Framebuffer*				msaaDepthFBO;		// depth-only multisampled prepass target ( _msaaDepth )
	Framebuffer*				msaaGlowFBO;		// colour + glow mask + depth, where _hdrGlow exists
	Framebuffer*				msaaColorFBO;		// colour alone: the seed's blit target ( an in-place subview's picture )
	Framebuffer*				msaaResolveFBO[2];	// the colour resolve's targets: _currentRenderHDR, + _glowMask ( 1 )
	nvrhi::ITexture*			msaaColor;
	nvrhi::ITexture*			msaaDepth;
	nvrhi::ITexture*			msaaGlowMask;
	int							msaaSamples;		// the count they were made with; 0 or 1: none
	// ---- END TRACK J ----
};

extern globalFramebuffers_t globalFramebuffers;

#if ID_REVERSED_Z
/*
================
R_IsReversedDepth

The depth convention is keyed to the depth attachment's format, never to the switch alone:
every D32S8 attachment ( _hdr, _ldr, _gbuffer on _currentDepth, _envprobeRender, _guiEdit ) is
reversed, the D32 shadow maps ( _shadowMap*, _shadowAtlas ) keep forward-Z because their
comparison samplers are hard-coded to LESS in NVRHI. Only the reversed build has this key: the
forward build can also get D32S8 ( Vulkan without D24S8 ) and stays forward there.
================
*/
ID_INLINE bool R_IsReversedDepth( const Framebuffer* framebuffer )
{
	return framebuffer->GetDepthFormat() == nvrhi::Format::D32S8;
}
#endif

#endif // __FRAMEBUFFER_H__