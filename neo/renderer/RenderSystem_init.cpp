/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2024 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel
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

#include "precompiled.h"
#pragma hdrstop

#include "imgui.h"

#if defined(USE_INTRINSICS_SSE)
	#if MOC_MULTITHREADED
		#include "CullingThreadPool.h"
	#else
		#include "../libs/moc/MaskedOcclusionCulling.h"
	#endif
#endif

#include "RenderCommon.h"

#include "sys/DeviceManager.h"

// RB begin
#if defined(_WIN32)

	// Vista OpenGL wrapper check
	#include "../sys/win32/win_local.h"
#endif
// RB end

// foresthale 2014-03-01: fixed custom screenshot resolution by doing a more direct render path
#define BUGFIXEDSCREENSHOTRESOLUTION 1
#ifdef BUGFIXEDSCREENSHOTRESOLUTION
	#include "../framework/Common_local.h"
#endif


// DeviceContext bypasses RenderSystem to work directly with this
idGuiModel* tr_guiModel;

idCVar r_maxSortedDrawSurfs( "r_maxSortedDrawSurfs", "262144", CVAR_RENDERER | CVAR_INTEGER, "the most ambient draw surfaces a view sorts; the surfaces above it are dropped and counted (the sort key has 18 bits for a surface's position)", 1, MAX_SORTED_DRAW_SURFS );

// functions that are not called every frame
glconfig_t	glConfig;

idCVar r_requestStereoPixelFormat( "r_requestStereoPixelFormat", "1", CVAR_RENDERER, "Ask for a stereo GL pixel format on startup" );
idCVar r_debugContext( "r_debugContext", "0", CVAR_RENDERER, "Enable various levels of context debug." );

#if defined( _WIN32 )
	idCVar r_graphicsAPI( "r_graphicsAPI", "dx12", CVAR_RENDERER | CVAR_INIT | CVAR_ARCHIVE | CVAR_NEW, "Specifies the graphics api to use (dx12, vulkan)" );
#else
	idCVar r_graphicsAPI( "r_graphicsAPI", "vulkan", CVAR_RENDERER | CVAR_ROM | CVAR_STATIC | CVAR_NEW, "Specifies the graphics api to use (vulkan)" );
#endif

idCVar r_useValidationLayers( "r_useValidationLayers", "1", CVAR_INTEGER | CVAR_INIT | CVAR_NEW, "1 is just the NVRHI and 2 will turn on additional DX12, VK validation layers" );

// RB: disabled 16x MSAA
// ---- TRACK J ( WP-J32 ): SMAA removed ( the owner's word, plan row 367 ); the owner's list: 1 SSAA, 2 TAA. A config saved
// with 2 keeps TAA, one saved with SMAA ( 1 ) runs SSAA ----
// ---- TRACK J ( WP-J17 ): the owner's ruling of 2026-11-28: 3 "Yes" is MSAA + TAA ( until now SSAA + TAA ), the default until 2026-12-05, at
// r_msaa 4 ( the owner's "4x (over the bound)" ); 4 is MSAA alone. A config saved with 3 now runs MSAA + TAA ----
// the owner's defaults of 2026-12-05 ( his graphics settings as the defaults ): MSAA alone ( 4 ), always v-sync ( 2 ), borderless
// full screen ( -2 ); with r_bloomGlow 0.35 and the shading set's r_specularAA 1, r_normalContrastScale 0,
// r_horizonBendStrength 0, r_horizonBendOffset 0 ( the _def rows hold them )
idCVar r_antiAliasing( "r_antiAliasing", "4", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NEW, " 0 = None\n 1 = SSAA ( supersampling alone, r_supersample )\n 2 = TAA\n 3 = Yes ( MSAA + TAA, r_msaa )\n 4 = MSAA ( alone, r_msaa; the default )", 0, ANTI_ALIASING_MSAA );
idCVar r_supersample( "r_supersample", "1.5", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT | CVAR_NEW, "supersampling's factor an axis, 1 to 2 in quarters ( the System Options panel's 2x is 1.5, its 4x 2 ): the scene is drawn at this times the window's size and shrunk before the tonemap. Acts at r_antiAliasing 1 only", 1.0f, 2.0f );
idCVar r_supersampleMaxPixels( "r_supersampleMaxPixels", "34000000", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "developer: the most render pixels supersampling draws; the factor is lowered a quarter at a time until the render size fits it and 16384 ( or the device's largest texture ) a side", 1, 1 << 28 );
idCVar r_msaa( "r_msaa", "4", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NEW, "MSAA's samples a pixel: 2, 4 or 8 ( the System Options panel's Samples ); 3 counts as 2, 5 to 7 as 4. Acts at r_antiAliasing 3 ( Yes: MSAA + TAA ) and 4 ( MSAA alone ); a count the graphics card cannot make falls back to its largest, said once on the console", 2, 8 );
idCVar r_msaaAlphaToCoverage( "r_msaaAlphaToCoverage", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "developer, WP-J17: under MSAA the depth prepass draws alpha-tested surfaces ( grates, foliage ) with alpha to coverage; 0 cuts them by the alpha test alone, as without MSAA" );
idCVar r_msaaDepthResolve( "r_msaaDepthResolve", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "Track B.1a: replace the single-sampled Pass-2 depth prepass under MSAA with a depth resolve from _msaaDepth when G-buffer and motion vectors are not needed: 0 = always run Pass-2 FillDepthBufferFast, 1 = resolve _currentDepth from _msaaDepth (default)", 0, 2 );
idCVar r_msaaDepthResolveDebug( "r_msaaDepthResolveDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "developer, Track B.1a: MSAA depth resolve diagnostics (0 = off, 1 = log mode/fallback transitions, 2 = periodic status)", 0, 2 );
// ---- END TRACK J ----
// RB end
idCVar r_vidMode( "r_vidMode", "0", CVAR_ARCHIVE | CVAR_RENDERER | CVAR_INTEGER, "fullscreen video mode number" );
idCVar r_displayRefresh( "r_displayRefresh", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NOCHEAT, "optional display refresh rate option for vid mode", 0.0f, 240.0f );
// SRS - redefined mode -2 to be borderless fullscreen, implemented borderless modes -2 and -1 for Windows and linux/macOS (SDL)
// DG: add mode -2 for SDL, also defaulting to windowed mode, as that causes less trouble on linux
idCVar r_fullscreen( "r_fullscreen", "-2", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "-2 = borderless fullscreen, -1 = borderless window, 0 = windowed, 1 = full screen on monitor 1, 2 = full screen on monitor 2, etc" );
// DG end
idCVar r_customWidth( "r_customWidth", "1280", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "custom screen width. set r_vidMode to -1 to activate" );
idCVar r_customHeight( "r_customHeight", "720", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "custom screen height. set r_vidMode to -1 to activate" );
idCVar r_windowX( "r_windowX", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "Non-fullscreen parameter" );
idCVar r_windowY( "r_windowY", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "Non-fullscreen parameter" );
idCVar r_windowWidth( "r_windowWidth", "1280", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "Non-fullscreen parameter" );
idCVar r_windowHeight( "r_windowHeight", "720", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "Non-fullscreen parameter" );

idCVar r_useViewBypass( "r_useViewBypass", "1", CVAR_RENDERER | CVAR_INTEGER, "bypass a frame of latency to the view" );
idCVar r_useLightPortalFlow( "r_useLightPortalFlow", "1", CVAR_RENDERER | CVAR_BOOL, "use a more precise area reference determination" );
idCVar r_singleTriangle( "r_singleTriangle", "0", CVAR_RENDERER | CVAR_BOOL, "only draw a single triangle per primitive" );
idCVar r_checkBounds( "r_checkBounds", "0", CVAR_RENDERER | CVAR_BOOL, "compare all surface bounds with precalculated ones" );

idCVar r_useNodeCommonChildren( "r_useNodeCommonChildren", "1", CVAR_RENDERER | CVAR_BOOL, "stop pushing reference bounds early when possible" );
idCVar r_useShadowSurfaceScissor( "r_useShadowSurfaceScissor", "1", CVAR_RENDERER | CVAR_BOOL, "scissor shadows by the scissor rect of the interaction surfaces" );

// the System Options panel's Texture Filtering row ( the owner's word, 2026-11-28 ). Its console name is new: saved configs and
// profiles hold r_maxAnisotropicFiltering 8, the old default, which reached only the images' own samplers while the lit passes
// ran at 16; under the old name they would turn the lit passes down to 8. The C++ name stays, so no header changes
idCVar r_maxAnisotropicFiltering( "r_textureAnisotropy", "16", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "anisotropic filtering of textures, 1 ( off ) to 16: the images' own samplers and the lit passes' common ones" );
idCVar r_useTrilinearFiltering( "r_useTrilinearFiltering", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "Extra quality filtering" );
// RB: not used anymore
idCVar r_mocOccluderMinPixels( "r_mocOccluderMinPixels", "0", CVAR_RENDERER | CVAR_FLOAT, "skip occluder surfaces smaller than this projected diameter" );
idCVar r_mocOccluderMaxDist( "r_mocOccluderMaxDist", "0", CVAR_RENDERER | CVAR_FLOAT, "skip occluder surfaces beyond this distance" );
idCVar r_mocTriangleBudget( "r_mocTriangleBudget", "32768", CVAR_RENDERER | CVAR_INTEGER, "maximum occluder triangles submitted per view; zero unlimited" );
idCVar r_mocFixes( "r_mocFixes", "7", CVAR_RENDERER | CVAR_INTEGER, "MOC fixes: 1 spot depth, 2 whole tiles, 4 near-plane proxies, 8 culled-light log" );
idCVar r_lightGatherGrid( "r_lightGatherGrid", "0", CVAR_RENDERER | CVAR_INTEGER, "minimum area refs for spatial light gather; zero off" );
idCVar r_lightGatherCell( "r_lightGatherCell", "1024", CVAR_RENDERER | CVAR_FLOAT, "minimum light-gather XY cell extent" );
idCVar r_lightGatherCompare( "r_lightGatherCompare", "0", CVAR_RENDERER | CVAR_BOOL, "count refs the spatial gather drops that the plain walk would pass at its table or light bounds test" );
idCVar r_modelLod( "r_modelLod", "1", CVAR_RENDERER | CVAR_BOOL, "discover model LOD siblings at next map load" );	//puncho - R7.3: was 0
idCVar r_modelLodPixels( "r_modelLodPixels", "256 128 64", CVAR_RENDERER | 0, "LOD projected diameter thresholds" );
idCVar r_modelLodScale( "r_modelLodScale", "1", CVAR_RENDERER | CVAR_FLOAT, "scale model LOD thresholds" );
idCVar r_showModelLod( "r_showModelLod", "0", CVAR_RENDERER | CVAR_BOOL, "label selected frontend model LOD" );
idCVar r_viewDistance( "r_viewDistance", "65536", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "full-detail radius before the outer visibility fade band", 1024.0f, 65536.0f );	//puncho - R7.2: was 8192 with a range of 1024 to 8192
idCVar r_distanceCull( "r_distanceCull", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "enable distance and projected-size culling" );	//puncho - R7.2: was 0
idCVar r_cullDistanceScale( "r_cullDistanceScale", "1", CVAR_RENDERER | CVAR_FLOAT, "scale authored visibility distances" );
idCVar r_cullPixelsScale( "r_cullPixelsScale", "1", CVAR_RENDERER | CVAR_FLOAT, "scale authored minimum projected sizes" );
idCVar r_cullFadeFraction( "r_cullFadeFraction", "0.15", CVAR_RENDERER | CVAR_FLOAT, "fraction of light visibility range faded" );
idCVar r_showDistanceCull( "r_showDistanceCull", "0", CVAR_RENDERER | CVAR_INTEGER, "1: print the cull counters each frame, 2: also draw culled entity bounds" );
idCVar r_showOpenStats( "r_showOpenStats", "0", CVAR_RENDERER | CVAR_BOOL, "collect open-space projected-size census" );
idCVar r_lodBias( "r_lodBias", "0.5", CVAR_RENDERER | CVAR_ARCHIVE, "UNUSED: image lod bias" );
// RB end

idCVar r_useStateCaching( "r_useStateCaching", "1", CVAR_RENDERER | CVAR_BOOL, "avoid redundant state changes in GL_*() calls" );

idCVar r_znear( "r_znear", "3", CVAR_RENDERER | CVAR_FLOAT, "near Z clip plane distance", 0.001f, 200.0f );
idCVar r_cameraRelative( "r_cameraRelative", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "1: build the view and every per-view matrix relative to the eye (the subtraction is done in double); 0: today's absolute matrices" );
// reports the compile-time switch only: set/+set can override a ROM cvar, so nothing may test it ( test ID_REVERSED_Z )
idCVar r_reversedZ( "r_reversedZ", ID_REVERSED_Z ? "1" : "0", CVAR_RENDERER | CVAR_ROM | CVAR_NEW, "reports whether this build uses reversed-Z (compile-time)" );

idCVar r_swapInterval( "r_swapInterval", "2", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "0 = tear, 1 = swap-tear where available, 2 = always v-sync" );

idCVar r_gamma( "r_gamma", "1.0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "changes gamma tables", 0.5f, 3.0f );
idCVar r_brightness( "r_brightness", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT, "changes gamma tables", 0.5f, 2.0f );

idCVar r_skipStaticInteractions( "r_skipStaticInteractions", "0", CVAR_RENDERER | CVAR_BOOL, "skip interactions created at level load" );
idCVar r_skipDynamicInteractions( "r_skipDynamicInteractions", "0", CVAR_RENDERER | CVAR_BOOL, "skip interactions created after level load" );
idCVar r_skipSuppress( "r_skipSuppress", "0", CVAR_RENDERER | CVAR_BOOL, "ignore the per-view suppressions" );
idCVar r_skipPostProcess( "r_skipPostProcess", "0", CVAR_RENDERER | CVAR_BOOL, "skip all post-process renderings except bloom" );
idCVar r_skipInteractions( "r_skipInteractions", "0", CVAR_RENDERER | CVAR_BOOL, "skip all light/surface interaction drawing" );
idCVar r_skipDynamicTextures( "r_skipDynamicTextures", "0", CVAR_RENDERER | CVAR_BOOL, "don't dynamically create textures" );
idCVar r_skipCopyTexture( "r_skipCopyTexture", "0", CVAR_RENDERER | CVAR_BOOL, "do all rendering, but don't actually copyTexSubImage2D" );
idCVar r_skipBackEnd( "r_skipBackEnd", "0", CVAR_RENDERER | CVAR_BOOL, "don't draw anything" );
idCVar r_skipRender( "r_skipRender", "0", CVAR_RENDERER | CVAR_BOOL, "skip 3D rendering, but pass 2D" );
idCVar r_skipTranslucent( "r_skipTranslucent", "0", CVAR_RENDERER | CVAR_BOOL, "skip the translucent interaction rendering" );
idCVar r_skipAmbient( "r_skipAmbient", "0", CVAR_RENDERER | CVAR_BOOL, "bypasses all non-interaction drawing" );
idCVar r_skipNewAmbient( "r_skipNewAmbient", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE, "bypasses all vertex/fragment program ambient drawing" );
idCVar r_skipBlendLights( "r_skipBlendLights", "0", CVAR_RENDERER | CVAR_BOOL, "skip all blend lights" );
idCVar r_skipFogLights( "r_skipFogLights", "0", CVAR_RENDERER | CVAR_BOOL, "skip the fog pass ( FogAllLights ): with r_volumetricFog 1 the fog lights the froxel fog takes stay in it" );
idCVar r_skipDeforms( "r_skipDeforms", "0", CVAR_RENDERER | CVAR_BOOL, "leave all deform materials in their original state" );
idCVar r_skipFrontEnd( "r_skipFrontEnd", "0", CVAR_RENDERER | CVAR_BOOL, "bypasses all front end work, but 2D gui rendering still draws" );
idCVar r_skipUpdates( "r_skipUpdates", "0", CVAR_RENDERER | CVAR_BOOL, "1 = don't accept any entity or light updates, making everything static" );
idCVar r_skipDecals( "r_skipDecals", "0", CVAR_RENDERER | CVAR_BOOL, "skip decal surfaces" );
idCVar r_skipOverlays( "r_skipOverlays", "0", CVAR_RENDERER | CVAR_BOOL, "skip overlay surfaces" );
idCVar r_skipSpecular( "r_skipSpecular", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_CHEAT | CVAR_ARCHIVE, "use black for specular1" );
idCVar r_skipBump( "r_skipBump", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE, "uses a flat surface instead of the bump map" );
idCVar r_skipDiffuse( "r_skipDiffuse", "0", CVAR_RENDERER | CVAR_INTEGER, "use black for diffuse" );
idCVar r_skipSubviews( "r_skipSubviews", "0", CVAR_RENDERER | CVAR_INTEGER, "1 = don't render any gui elements on surfaces" );
idCVar r_skipGuiShaders( "r_skipGuiShaders", "0", CVAR_RENDERER | CVAR_INTEGER, "1 = skip all gui elements on surfaces, 2 = skip drawing but still handle events, 3 = draw but skip events", 0, 3, idCmdSystem::ArgCompletion_Integer<0, 3> );
idCVar r_skipParticles( "r_skipParticles", "0", CVAR_RENDERER | CVAR_INTEGER, "1 = skip all particle systems", 0, 1, idCmdSystem::ArgCompletion_Integer<0, 1> );
idCVar r_skipShadows( "r_skipShadows", "0", CVAR_RENDERER | CVAR_BOOL  | CVAR_ARCHIVE, "disable shadows" );

idCVar r_useLightPortalCulling( "r_useLightPortalCulling", "1", CVAR_RENDERER | CVAR_INTEGER, "0 = none, 1 = cull frustum corners to plane, 2 = exact clip the frustum faces", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
idCVar r_useLightAreaCulling( "r_useLightAreaCulling", "1", CVAR_RENDERER | CVAR_BOOL, "0 = off, 1 = on" );
idCVar r_useLightScissors( "r_useLightScissors", "3", CVAR_RENDERER | CVAR_INTEGER, "0 = no scissor, 1 = non-clipped scissor, 2 = near-clipped scissor, 3 = fully-clipped scissor", 0, 3, idCmdSystem::ArgCompletion_Integer<0, 3> );
idCVar r_useEntityPortalCulling( "r_useEntityPortalCulling", "1", CVAR_RENDERER | CVAR_INTEGER, "0 = none, 1 = cull frustum corners to plane, 2 = exact clip the frustum faces", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
idCVar r_clear( "r_clear", "2", CVAR_RENDERER | CVAR_NOCHEAT, "force screen clear every frame, 1 = purple, 2 = black, 'r g b' = custom" );

idCVar r_offsetFactor( "r_offsetfactor", "0", CVAR_RENDERER | CVAR_FLOAT, "polygon offset parameter" );
// RB: offset factor was 0, and units were -600 which caused some very ugly polygon offsets on Android so I reverted the values to the same as in Q3A
#if defined(__ANDROID__)
	idCVar r_offsetUnits( "r_offsetunits", "-2", CVAR_RENDERER | CVAR_FLOAT, "polygon offset parameter" );
#else
	idCVar r_offsetUnits( "r_offsetunits", "-600", CVAR_RENDERER | CVAR_FLOAT, "polygon offset parameter" );
#endif
// RB end
#if ID_REVERSED_Z
// the bias magnitude on reversed ( D32S8 ) attachments, where the backend flips its sign before the
// pipeline key is built; a float depth bias is relative to the depth's exponent, so it needs its own tuning
#if defined(__ANDROID__)
	idCVar r_offsetUnitsReversed( "r_offsetUnitsReversed", "2", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "polygon offset magnitude on reversed-Z depth buffers (r_offsetunits keeps the forward value)" );
#else
	idCVar r_offsetUnitsReversed( "r_offsetUnitsReversed", "600", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "polygon offset magnitude on reversed-Z depth buffers (r_offsetunits keeps the forward value)" );
#endif
#endif

idCVar r_subviewOnly( "r_subviewOnly", "0", CVAR_RENDERER | CVAR_BOOL, "1 = don't render main view, allowing subviews to be debugged" );
idCVar r_testGamma( "r_testGamma", "0", CVAR_RENDERER | CVAR_FLOAT, "if > 0 draw a grid pattern to test gamma levels", 0, 195 );
idCVar r_testGammaBias( "r_testGammaBias", "0", CVAR_RENDERER | CVAR_FLOAT, "if > 0 draw a grid pattern to test gamma levels" );
idCVar r_lightScale( "r_lightScale", "3", CVAR_ARCHIVE | CVAR_RENDERER | CVAR_FLOAT, "all light intensities are multiplied by this", 0, 100 );
idCVar r_flareSize( "r_flareSize", "1", CVAR_RENDERER | CVAR_FLOAT, "scale the flare deforms from the material def" );

idCVar r_useScissor( "r_useScissor", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NOCHEAT, "scissor clip as portals and lights are processed" );
idCVar r_useLightDepthBounds( "r_useLightDepthBounds", "1", CVAR_RENDERER | CVAR_BOOL, "use depth bounds test on lights to reduce both shadow and interaction fill" );
idCVar r_useShadowDepthBounds( "r_useShadowDepthBounds", "1", CVAR_RENDERER | CVAR_BOOL, "use depth bounds test on individual shadow volumes to reduce shadow fill" );

idCVar r_screenFraction( "r_screenFraction", "100", CVAR_RENDERER | CVAR_INTEGER, "for testing fill rate, the resolution of the entire screen can be changed" );
idCVar r_usePortals( "r_usePortals", "1", CVAR_RENDERER | CVAR_BOOL, " 1 = use portals to perform area culling, otherwise draw everything" );
idCVar r_singleLight( "r_singleLight", "-1", CVAR_RENDERER | CVAR_INTEGER, "suppress all but one light" );
idCVar r_singleEntity( "r_singleEntity", "-1", CVAR_RENDERER | CVAR_INTEGER, "suppress all but one entity" );
idCVar r_singleEnvprobe( "r_singleEnvprobe", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "suppress all but one environment probe" );
idCVar r_singleSurface( "r_singleSurface", "-1", CVAR_RENDERER | CVAR_INTEGER, "suppress all but one surface on each entity" );
idCVar r_singleArea( "r_singleArea", "0", CVAR_RENDERER | CVAR_BOOL, "only draw the portal area the view is actually in" );
idCVar r_orderIndexes( "r_orderIndexes", "1", CVAR_RENDERER | CVAR_BOOL, "perform index reorganization to optimize vertex use" );
idCVar r_lightAllBackFaces( "r_lightAllBackFaces", "1", CVAR_RENDERER | CVAR_BOOL, "light all the back faces, even when they would be shadowed" );

// visual debugging info
idCVar r_showPortals( "r_showPortals", "0", CVAR_RENDERER | CVAR_BOOL, "draw portal outlines in color based on passed / not passed" );
idCVar r_showUnsmoothedTangents( "r_showUnsmoothedTangents", "0", CVAR_RENDERER | CVAR_BOOL, "if 1, put all nvidia register combiner programming in display lists" );
idCVar r_showSilhouette( "r_showSilhouette", "0", CVAR_RENDERER | CVAR_BOOL, "highlight edges that are casting shadow planes" );
idCVar r_showVertexColor( "r_showVertexColor", "0", CVAR_RENDERER | CVAR_BOOL, "draws all triangles with the solid vertex color" );
idCVar r_showUpdates( "r_showUpdates", "0", CVAR_RENDERER | CVAR_BOOL, "report entity and light updates and ref counts" );
idCVar r_showDynamic( "r_showDynamic", "0", CVAR_RENDERER | CVAR_BOOL, "report stats on dynamic surface generation" );
idCVar r_showTrace( "r_showTrace", "0", CVAR_RENDERER | CVAR_INTEGER, "show the intersection of an eye trace with the world", idCmdSystem::ArgCompletion_Integer<0, 2> );
idCVar r_showIntensity( "r_showIntensity", "0", CVAR_RENDERER | CVAR_BOOL, "draw the screen colors based on intensity, red = 0, green = 128, blue = 255" );
idCVar r_showLights( "r_showLights", "0", CVAR_RENDERER | CVAR_INTEGER, "1 = just print volumes numbers, highlighting ones covering the view, 2 = also draw planes of each volume, 3 = also draw edges of each volume", 0, 3, idCmdSystem::ArgCompletion_Integer<0, 3> );
idCVar r_showShadows( "r_showShadows", "0", CVAR_RENDERER | CVAR_INTEGER, "1 = visualize the stencil shadow volumes, 2 = draw filled in", 0, 3, idCmdSystem::ArgCompletion_Integer<0, 3> );
idCVar r_showLightScissors( "r_showLightScissors", "0", CVAR_RENDERER | CVAR_BOOL, "show light scissor rectangles" );
idCVar r_showLightCount( "r_showLightCount", "0", CVAR_RENDERER | CVAR_INTEGER, "1 = colors surfaces based on light count, 2 = also count everything through walls, 3 = also print overdraw", 0, 3, idCmdSystem::ArgCompletion_Integer<0, 3> );
idCVar r_showViewEntitys( "r_showViewEntitys", "0", CVAR_RENDERER | CVAR_INTEGER, "1 = displays the bounding boxes of all view models, 2 = print index numbers" );
idCVar r_showTris( "r_showTris", "0", CVAR_RENDERER | CVAR_INTEGER, "enables wireframe rendering of the world, 1 = only draw visible ones, 2 = draw all front facing, 3 = draw all, 4 = draw with alpha", 0, 4, idCmdSystem::ArgCompletion_Integer<0, 4> );
idCVar r_showSurfaceInfo( "r_showSurfaceInfo", "0", CVAR_RENDERER | CVAR_BOOL, "show surface material name under crosshair" );
idCVar r_showNormals( "r_showNormals", "0", CVAR_RENDERER | CVAR_FLOAT, "draws wireframe normals" );
idCVar r_showMemory( "r_showMemory", "0", CVAR_RENDERER | CVAR_BOOL, "print frame memory utilization" );
idCVar r_showCull( "r_showCull", "0", CVAR_RENDERER | CVAR_BOOL, "report sphere and box culling stats" );
idCVar r_showAddModel( "r_showAddModel", "0", CVAR_RENDERER | CVAR_BOOL, "report stats from tr_addModel" );
idCVar r_showDepth( "r_showDepth", "0", CVAR_RENDERER | CVAR_INTEGER, "0 off, 1 main depth as linear distance, 2 ambient occlusion's input ( the main depth ), 3 Hi-Z mip 0, 4 probe capture", 0, 4, idCmdSystem::ArgCompletion_Integer<0, 4> );
idCVar r_showSurfaces( "r_showSurfaces", "0", CVAR_RENDERER | CVAR_BOOL, "report surface/light/shadow counts" );
idCVar r_showPrimitives( "r_showPrimitives", "0", CVAR_RENDERER | CVAR_INTEGER, "report drawsurf/index/vertex counts" );
idCVar r_showEdges( "r_showEdges", "0", CVAR_RENDERER | CVAR_BOOL, "draw the sil edges" );
idCVar r_showTexturePolarity( "r_showTexturePolarity", "0", CVAR_RENDERER | CVAR_BOOL, "shade triangles by texture area polarity" );
idCVar r_showTangentSpace( "r_showTangentSpace", "0", CVAR_RENDERER | CVAR_INTEGER, "shade triangles by tangent space, 1 = use 1st tangent vector, 2 = use 2nd tangent vector, 3 = use normal vector", 0, 3, idCmdSystem::ArgCompletion_Integer<0, 3> );
idCVar r_showDominantTri( "r_showDominantTri", "0", CVAR_RENDERER | CVAR_BOOL, "draw lines from vertexes to center of dominant triangles" );
idCVar r_showTextureVectors( "r_showTextureVectors", "0", CVAR_RENDERER | CVAR_FLOAT, " if > 0 draw each triangles texture (tangent) vectors" );
idCVar r_showOverDraw( "r_showOverDraw", "0", CVAR_RENDERER | CVAR_INTEGER, "1 = geometry overdraw, 2 = light interaction overdraw, 3 = geometry and light interaction overdraw", 0, 3, idCmdSystem::ArgCompletion_Integer<0, 3> );
// RB begin
idCVar r_showShadowMaps( "r_showShadowMaps", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "" );
idCVar r_showShadowMapLODs( "r_showShadowMapLODs", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "" );
// RB end

idCVar r_useEntityCallbacks( "r_useEntityCallbacks", "1", CVAR_RENDERER | CVAR_BOOL, "if 0, issue the callback immediately at update time, rather than defering" );

idCVar r_showSkel( "r_showSkel", "0", CVAR_RENDERER | CVAR_INTEGER, "draw the skeleton when model animates, 1 = draw model with skeleton, 2 = draw skeleton only", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
idCVar r_jointNameScale( "r_jointNameScale", "0.02", CVAR_RENDERER | CVAR_FLOAT, "size of joint names when r_showskel is set to 1" );
idCVar r_jointNameOffset( "r_jointNameOffset", "0.5", CVAR_RENDERER | CVAR_FLOAT, "offset of joint names when r_showskel is set to 1" );

idCVar r_debugLineDepthTest( "r_debugLineDepthTest", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "perform depth test on debug lines" );
idCVar r_debugLineWidth( "r_debugLineWidth", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL, "width of debug lines" );
idCVar r_debugArrowStep( "r_debugArrowStep", "120", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER, "step size of arrow cone line rotation in degrees", 0, 120 );
idCVar r_debugPolygonFilled( "r_debugPolygonFilled", "1", CVAR_RENDERER | CVAR_BOOL, "draw a filled polygon" );

idCVar r_materialOverride( "r_materialOverride", "", CVAR_RENDERER, "overrides all materials", idCmdSystem::ArgCompletion_Decl<DECL_MATERIAL> );

idCVar r_debugRenderToTexture( "r_debugRenderToTexture", "0", CVAR_RENDERER | CVAR_INTEGER, "" );

idCVar stereoRender_enable( "stereoRender_enable", "0", CVAR_INTEGER | CVAR_ARCHIVE, "1 = side-by-side compressed, 2 = top and bottom compressed, 3 = side-by-side, 4 = 720 frame packed, 5 = interlaced, 6 = OpenGL quad buffer" );
idCVar stereoRender_swapEyes( "stereoRender_swapEyes", "0", CVAR_BOOL | CVAR_ARCHIVE, "reverse eye adjustments" );
idCVar stereoRender_deGhost( "stereoRender_deGhost", "0.05", CVAR_FLOAT | CVAR_ARCHIVE, "subtract from opposite eye to reduce ghosting" );

idCVar r_useVirtualScreenResolution( "r_useVirtualScreenResolution", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "do 2D rendering at 640x480 and stretch to the current resolution" );

//puncho start - light profiling and emitter parameters, declared once in RenderCommon.h for the
// frontend, the backend and Console.cpp.
idCVar r_profileLights( "r_profileLights", "1", CVAR_RENDERER | CVAR_INTEGER, "per-light profiler events: 0 = off, 1 = emitters only, 2 = all lights; requires an OPTICK=ON build", 0, 2 );
idCVar r_showEmitters( "r_showEmitters", "0", CVAR_RENDERER | CVAR_INTEGER, "emitter debug view: 0 = off, 1 = falloff t, 2 = spot mask, 3 = pattern RGB, 4 = red where the volume is drawn but the light is zero", 0, 4 );
idCVar r_emitterEarlyOut( "r_emitterEarlyOut", "1", CVAR_RENDERER | CVAR_BOOL, "emitter pixels outside the lit shape return black before the shadow taps" );
idCVar r_emitterTightSpotBounds( "r_emitterTightSpotBounds", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "intersect spot-emitter world bounds and screen scissor with the tight cone-sphere OBB" );
//puncho end

// RB: shadow mapping parameters
idCVar r_useShadowAtlas( "r_useShadowAtlas", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "" );
idCVar r_shadowMapAtlasSize( "r_shadowMapAtlasSize", "8192", CVAR_RENDERER | CVAR_INTEGER | CVAR_ROM | CVAR_NEW, "size of the shadowmap atlas" );
idCVar r_shadowMapFrustumFOV( "r_shadowMapFrustumFOV", "92", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "oversize FOV for point light side matching" );
idCVar r_shadowMapSingleSide( "r_shadowMapSingleSide", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "only draw a single side (0-5) of point lights" );
idCVar r_shadowMapImageSize( "r_shadowMapImageSize", "1024", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "", 128, 2048 );
idCVar r_shadowMapJitterScale( "r_shadowMapJitterScale", "2.5", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "scale factor for jitter offset" );
//idCVar r_shadowMapBiasScale( "r_shadowMapBiasScale", "0.0001", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "scale factor for jitter bias" );
idCVar r_shadowMapRandomizeJitter( "r_shadowMapRandomizeJitter", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "randomly offset jitter texture each draw" );
//puncho - concurrency D14: off keeps today's bake output, where a face with nothing to draw keeps the previous face's depth
idCVar r_bakeClearEmptyFaceDepth( "r_bakeClearEmptyFaceDepth", "1", CVAR_RENDERER | CVAR_BOOL, "1 = an environment-probe face with nothing to draw clears its depth, as a view that draws does" );
idCVar r_shadowMapSamples( "r_shadowMapSamples", "16", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "1, 4, 12 or 16", 1, 64 );
idCVar r_dynamicShadowMaxSize( "r_dynamicShadowMaxSize", "256", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NEW, "maximum shadow map resolution for dynamic projectile and bounce lights (0 = uncapped)", 0, 1024 );
idCVar r_dynamicShadowSamples( "r_dynamicShadowSamples", "8", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NEW, "Vogel PCF shadow samples for dynamic projectile and bounce lights (0 = use r_shadowMapSamples)", 0, 64 );
idCVar r_shadowMapSplits( "r_shadowMapSplits", "3", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "number of splits for cascaded shadow mapping with parallel lights", 0, 4 );
idCVar r_shadowMapSplitWeight( "r_shadowMapSplitWeight", "0.9", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );
idCVar r_shadowMapSplitFar( "r_shadowMapSplitFar", "10000", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "far distance of the last sun shadow cascade in world units; beyond it surfaces are lit without a shadow lookup", 1000.0f, 1000000.0f );
idCVar r_shadowMapLodScale( "r_shadowMapLodScale", "1.4", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );
idCVar r_shadowMapLodBias( "r_shadowMapLodBias", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "" );
idCVar r_shadowMapPolygonFactor( "r_shadowMapPolygonFactor", "2", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "polygonOffset factor for drawing shadow buffer" );
idCVar r_dxShadowMapPolygonOffset( "r_dxShadowMapPolygonOffset", "0.1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "polygonOffset units for drawing shadow buffer" );
idCVar r_vkShadowMapPolygonOffset( "r_vkShadowMapPolygonOffset", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "polygonOffset units for drawing shadow buffer" );
idCVar r_shadowMapOccluderFacing( "r_shadowMapOccluderFacing", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "0 = front faces, 1 = back faces, 2 = twosided" );
idCVar r_shadowMapRegularDepthBiasScale( "r_shadowMapRegularDepthBiasScale", "0.999", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "shadowmap bias to fight shadow acne for point and spot lights" );
idCVar r_shadowMapSunDepthBiasScale( "r_shadowMapSunDepthBiasScale", "0.999", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "shadowmap bias to fight shadow acne for cascaded shadow mapping with parallel lights" );
idCVar r_shadowFaceFrustumCull( "r_shadowFaceFrustumCull", "1", CVAR_RENDERER | CVAR_BOOL, "cull empty and camera-frustum-outside cube faces of uncached omni shadow lights" );
idCVar r_shadowCacheTransientBypass( "r_shadowCacheTransientBypass", "1", CVAR_RENDERER | CVAR_BOOL, "keep transient dynamic lights out of the shadow cache and prioritize evicting them first" );

// RB: HDR parameters
idCVar r_hdrKey( "r_hdrKey", "0.015", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "magic exposure key that works well with Doom 3 maps" );
idCVar r_hdrDebug( "r_hdrDebug", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "show scene luminance as heat map" );

idCVar r_ldrContrastThreshold( "r_ldrContrastThreshold", "1.1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );
idCVar r_ldrContrastOffset( "r_ldrContrastOffset", "3", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );

idCVar r_useFilmicPostFX( "r_useFilmicPostFX", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "1: the tonemap ends in the film finish: today's tone response ( r_filmicResponse ) in every view that is not a subview, and in the main view the grain and the dither too ( r_filmGrain, r_outputDither ); 0: the plain tonemap, no finish and no filmic pass ( the identity gates' switch ). The retro render modes draw their own pass either way" );
// ---- WP-J3: the film finish's three parts, in the tonemap draw ( the FINISH programs ) while r_useFilmicPostFX is 1; the grain and the dither in the main view only ----
idCVar r_filmGrain( "r_filmGrain", "0.03", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT | CVAR_NEW, "the film grain's strength: a fine luminance grain, new every game tic, strongest in the mid-tones and none at pure black or white; 0 is none", 0.0f, 0.1f );
idCVar r_filmicResponse( "r_filmicResponse", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NEW, "the tone response at the picture's end: 1 today's response by light ( a dark tone sends the light the old 16-level dither sent ), 2 today's response by code ( the old dither's mean code ), 0 the true values ( for colour work )", 0, 2 );
idCVar r_outputDither( "r_outputDither", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "an 8-bit dither at the tonemap's write: no banding, every tone's mean kept, pure black and white exact" );
// ---- END WP-J3 ----

idCVar r_forceAmbient( "r_forceAmbient", "0.5", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT | CVAR_NEW, "render additional ambient pass to make the game less dark", 0.0f, 1.0f );

idCVar r_useSSAO( "r_useSSAO", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "use ambient occlusion to darken creases, corners and contacts in the ambient light ( GTAO since 2026-12-03; the name is kept for saved configs )" );
idCVar r_decalNormals( "r_decalNormals", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "stamp decalNormals materials into _currentNormals between AmbientPass and DrawGtao / SSR ( WP-DEC1 )" );
idCVar r_decalNormalsStrength( "r_decalNormalsStrength", "1.0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT | CVAR_NEW, "global normal/roughness stamp strength multiplier for decalNormals decals ( WP-DEC1 )" );
idCVar r_coneSpecularAO( "r_coneSpecularAO", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "use 32x32x8 3D cone BRDF LUT and scale-separated specular AO ( WP-R7 )" );
idCVar r_ssrFogAttenuate( "r_ssrFogAttenuate", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "attenuate SSR reflection rays by volumetric fog transmittance ( WP-R7 )" );
idCVar r_ppr( "r_ppr", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "opt-in pixel-projected planar reflections on ppr-tagged planar surfaces ( WP-PPR0..2 )" );
idCVar r_pprMaxPlanes( "r_pprMaxPlanes", "8", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "maximum clustered planar PPR reflectors per view ( WP-PPR0 )", 1, 8 );
idCVar r_pprPlanarEpsilon( "r_pprPlanarEpsilon", "0.25", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "maximum vertex-to-plane deviation in world units for automatic PPR planarity validation ( WP-PPR0 )", 0.01f, 8.0f );
idCVar r_pprDebug( "r_pprDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "PPR debug overlay: 1 = plane scissors & mask, 2 = intermediate offsets, 3 = resolved RGB, 4 = resolved coverage ( WP-PPR1 )", 0, 4 );
idCVar r_dualLayerPbr( "r_dualLayerPbr", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "enable one-pass Forward+ dual-layer height-blended PBR materials ( WP-DL0 )" );
idCVar r_decalBrushBlend( "r_decalBrushBlend", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "enable compile-time func_decal dual-layer brush blending from .bproc v6 ( WP-DL1 )" );
idCVar r_slotMode( "r_slotMode", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "WP-SLOT: _rmaod alpha slot mode (0 = off, 1 = lean offset/curvature/caustics, 2 = full including POM + self-shadow). One of three material slots: slot (RMAOD.a), diffuseSlot (BaseColor.a) and specSlot (RMAO.g); the latter two follow r_materialSlots", 0, 2 );
idCVar r_materialSlots( "r_materialSlots", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "Material slot controls: diffuseSlot (tint/wear/retro in BaseColor.a), specSlot (metallic/sheen/sss/clearcoat in RMAO.g), slot (offset/pom/curvature/caustics/sss in RMAOD.a). 0 = diffuseSlot and specSlot lobes off ( a blanket metallic keyword and a repurposed RMAO.g still resolve metalness ); slot follows r_slotMode" );	// WP-BC7-SLOTS ( Stage 2 )
idCVar r_pomMaxSteps( "r_pomMaxSteps", "16", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "WP-SLOT: upper cap on POM view-ray steps (4..32)", 4, 32 );
idCVar r_pomShadow( "r_pomShadow", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "WP-SLOT: enable POM per-light self-shadowing when r_slotMode == 2" );
idCVar r_caustics( "r_caustics", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "WP-J16: analytical water/glass caustics inside opaque Forward+" );
idCVar r_causticsScale( "r_causticsScale", "1.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "WP-J16: analytical caustics amplitude multiplier (0..4)", 0.0f, 4.0f );
idCVar r_causticsLights( "r_causticsLights", "4", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "WP-J16: max caustic-casting shadowed lights per view (1..8)", 1, 8 );
idCVar r_causticsDebug( "r_causticsDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-J16: 0=off, 1=visualize caustic factor, 2=water plane mask, 3=force fade=1 (energy mean check)", 0, 3 );
idCVar r_sss( "r_sss", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "WP-SSS0/1: 0=off, 1=shadow-atlas subsurface & slot sss", 0, 1 );
idCVar r_transmission( "r_transmission", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "WP-J14: 0=off, 1=four-class backlit thin transmission (skin/leaf/thin/glass)", 0, 1 );
idCVar r_sssDebug( "r_sssDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-SSS: 0=off, 1=isolated SSS/transmission term, 2=chord thickness / shadowThin, 3=slot sss wrap/mask", 0, 3 );
idCVar r_transmissionDebug( "r_transmissionDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-J14: 0=off, 1=isolated transmission term only", 0, 1 );
idCVar r_refract( "r_refract", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "WP-J15: 0=skip refract stages (0-parity), 1=enable Snell refraction / liquids / frosted glass" );
idCVar r_refractFrost( "r_refractFrost", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "WP-J15: frost cone multiplier (0=clear, 1=material frost)", 0.0f, 2.0f );
idCVar r_refractDispersion( "r_refractDispersion", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "WP-J15: chromatic dispersion multiplier (0=off)", 0.0f, 2.0f );
idCVar r_refractDebug( "r_refractDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-J15/J25: 0=off, 1=UV displacement, 2=depth guard rejects, 3=frost mip/sigma, 4=hero mirror mask/Fresnel", 0, 4 );
idCVar r_glassPbr( "r_glassPbr", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "Enable unified Source-caliber + 3D volumetric PBR glass shader" );
idCVar r_glassEnvBoost( "r_glassEnvBoost", "1.45", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "Environment reflection gain on unified glass", 0.0f, 4.0f );
idCVar r_glassEnvContrast( "r_glassEnvContrast", "0.55", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "Source-style highlight contrast shaping on probe reflections", 0.0f, 2.0f );
idCVar r_glassSpecBoost( "r_glassSpecBoost", "1.50", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "Direct Forward+ GGX specular highlight scale on glass", 0.0f, 4.0f );
idCVar r_glassDustStrength( "r_glassDustStrength", "0.18", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "Smudge/dust film visibility and backlit scatter strength", 0.0f, 2.0f );
idCVar r_glassWaveAmp( "r_glassWaveAmp", "0.014", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "Float-glass roller-wave normal amplitude for reflection smoothness", 0.0f, 0.1f );
idCVar r_glassRefractScale( "r_glassRefractScale", "1.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "Snell refraction displacement multiplier on unified glass (0 = flat/no distortion, 1 = authored)", 0.0f, 4.0f );
idCVar r_glassVolumeStrength( "r_glassVolumeStrength", "1.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE | CVAR_NEW, "3D volumetric glass thickness absorption and backlit transmission strength", 0.0f, 4.0f );
idCVar r_glassDebug( "r_glassDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Unified glass debug: 0=off, 1=slab Fresnel, 2=reflection, 3=direct+volume scatter, 4=roughness/smudge, 5=3D volume factor", 0, 5 );
idCVar r_heroMirrors( "r_heroMirrors", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "WP-J25: opt-in hero planar mirror subview for refract surfaces with mirrorRenderMap" );
idCVar r_mirrorMaxRes( "r_mirrorMaxRes", "1024", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "WP-J25: max per-axis resolution of _mirrorRender0", 64, 2048 );
idCVar r_particleOIT( "r_particleOIT", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "Wave 4D: adaptive voxel-based order-independent transparency for particle quads (0 = off / sorted quads, 1 = AVBOIT OIT, 2 = AVBOIT + heatHaze transmittance)", 0, 2 );
idCVar r_particleOITDebug( "r_particleOITDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "Wave 4D: AVBOIT debug view (0 = off, 1 = voxel transmittance, 2 = voxel slice occupancy, 3 = isolated OIT alpha radiance, 4 = pixel coverage & MSAA edge mask)", 0, 4 );
idCVar r_particleOITHalfRes( "r_particleOITHalfRes", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "AVBOIT Pass 3 resolution: 1 = half-res with full-res bilateral + MSAA SV_Coverage composite (default); 0 = full-res" );
idCVar r_fractalQuality( "r_fractalQuality", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "GX6: procedural fractal material quality (0 = Off, 1 = Low 128x128 5-mip, 2 = Full 256x256 5-mip)", 0, 2 );
idCVar r_clothQuality( "r_clothQuality", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE | CVAR_NEW, "GX1: GPU cloth simulation quality (0 = Off/rest, 1 = Low 2 panels/6 substeps, 2 = Full 4 panels/12 substeps)", 0, 2 );
idCVar r_ssaoDebug( "r_ssaoDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "1 = the ambient occlusion term drawn in red under the lights ( aoDump writes the term itself to a file )" );
idCVar r_useHierarchicalDepthBuffer( "r_useHierarchicalDepthBuffer", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "" );

idCVar r_pbrDebug( "r_pbrDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "show PBR specular coverage (green = authored _rmao/_rmaod, red = _defaultRmao fallback)" );
idCVar r_showViewEnvprobes( "r_showViewEnvprobes", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "1 = displays the bounding boxes of all view environment probes, 2 = show irradiance" );
idCVar r_showLightGrid( "r_showLightGrid", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "show Quake 3 style light grid points" );

idCVar r_useLightGrid( "r_useLightGrid", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "" );
// ---- TRACK J ( WP-J8 ) ----
idCVar r_probeNormalize( "r_probeNormalize", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "D2: scale probe specular reflections down by local light-grid irradiance over the view probes' SH irradiance (never brightens); 0 = off" );
idCVar r_ambientMultiBounce( "r_ambientMultiBounce", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "D3: colour ambient occlusion by surface albedo ( 0 = off, 1 = Jimenez fit clamped below scalar AO, 2 = Stewart-Langer physical multi-bounce AO )", 0, 2 );
// ---- END TRACK J ----
// ---- TRACK J ( WP-J35 ) ----
idCVar r_probeReflectionDim( "r_probeReflectionDim", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-J35: dim each probe reflection on a light-grid surface by the grid's light there over the three probes' light for the same normal, per pixel ( never brightens; with r_probeNormalize 1 it keeps D2's ratio too ); 0 = off ( D2 as built ), 2 = debug view of the unclamped ratio ( blue: no data )", 0, 2 );
// ---- END TRACK J ----
// ---- WP-R1 / WP-R2 ( Wave 1B ) ----
idCVar r_probeSpecularCullThreshold( "r_probeSpecularCullThreshold", "0.0005", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-R1: weight-space heuristic to early-cull envprobe depth march and cubemap fetches when max weight <= threshold ( 0 = off )", 0.0f, 0.1f );
idCVar r_probeRoughMarchCap( "r_probeRoughMarchCap", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-R1: smoothly reduce ParallaxCorrectAndOcclude march steps down to 2 on rough surfaces" );
idCVar r_shHemisphereOcclusion( "r_shHemisphereOcclusion", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-R2: project non-lightgrid L2 SH ambient onto geometric normal hemisphere (Roughton HLSH Gram) with free self-bounce (adds albedo-tinted bounce on strongly bumped surfaces)" );
idCVar r_lightGridConeSteer( "r_lightGridConeSteer", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-R2: steer lightgrid octahedral lookup normal by AO visibility toward geometric normal and clamp above geometric horizon" );
// ---- END WP-R1 / WP-R2 ----
// ---- WP-G2 ( Track G-Core ) ----
idCVar r_staticModelBlocks( "r_staticModelBlocks", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-G2: upload multi-surface static prop models in shared static blocks for RB_JoinTouching; read at level load" );
idCVar r_sortModelSurfaces( "r_sortModelSurfaces", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-G2: sort opaque surfaces of a static prop model together at the entity's depth so block chunks stay contiguous" );
idCVar r_shadowModelLodBias( "r_shadowModelLodBias", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-G2: LOD level bias for shadow casting on non-bake views when model has coarser LOD siblings", 0, 3 );
// ---- END WP-G2 ----
// ---- WP-E1 ( Wave 2C ) ----
idCVar r_emissiveScale( "r_emissiveScale", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-E1: global multiplier for baked emissive surfaces (0 disables emissive scaling)", 0.0f, 100.0f );
idCVar r_bakeEmissiveScale( "r_bakeEmissiveScale", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-E1: extra multiplier for baked emissive surfaces during light-grid and envprobe bakes", 0.0f, 100.0f );
// ---- END WP-E1 ----
// ---- MS ( S1 ) ----
idCVar r_diffuseModel( "r_diffuseModel", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "direct diffuse BRDF: 0 = Lambert, 1 = Oren-Nayar, 2 = Minnaert, 3 = Chan, 4 = Burley", 0, 4 );
idCVar r_diffuseOrenNayarScale( "r_diffuseOrenNayarScale", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "Oren-Nayar roughness scale ( 0 = Lambert, 1 = standard, up to 2 )", 0.0f, 2.0f );
idCVar r_diffuseMinnaertK( "r_diffuseMinnaertK", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "Minnaert limb-darkening exponent ( 1 = Lambert, 1 .. 2 )", 1.0f, 2.0f );
idCVar r_diffuseChanRetro( "r_diffuseChanRetro", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "Chan diffuse retro-reflection weight ( 0 .. 1; 1 = paper )", 0.0f, 1.0f );
idCVar r_diffuseBurleyRenorm( "r_diffuseBurleyRenorm", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Burley diffuse: 0 = Disney 2012, 1 = Frostbite energy-renormalised" );
// ---- END MS ----
// ---- MS ( S-b2 BUMP ) ----
idCVar r_normalContrastScale( "r_normalContrastScale", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "scales view-dependent bump contrast distance from 1 ( 0 = flat 1, the default since 2026-12-05; 1 = the contrast before, 2 = doubled )", 0.0f, 2.0f );
// ---- END MS ----
// ---- MS ( S-b2 BEND ) ----
idCVar r_horizonBendStrength( "r_horizonBendStrength", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "horizon-bent normal strength on shadow-mapped lights ( 0 = off, the default since 2026-12-05; 2.5 = the bend before )", 0.0f, 5.0f );
idCVar r_horizonBendOffset( "r_horizonBendOffset", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "horizon-bent normal N.L threshold on shadow-mapped lights ( 0 by default since 2026-12-05, with the strength 0; 0.15 = the bend before )", 0.0f, 0.5f );
// ---- END MS ----
// ---- MS ( S2 ) ----
idCVar r_lightFacingGate( "r_lightFacingGate", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "S2: fade direct diffuse and specular out within 7 deg past geometric terminator ( N_geo.L < 0 )" );
// ---- END MS ----
// ---- MS ( S3 ) ----
idCVar r_diffuseSpecularShare( "r_diffuseSpecularShare", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "S3: direct PBR diffuse yields to highlight by ( 1 - F ) for Lambert, Oren-Nayar and Minnaert" );
// ---- END MS ----
// ---- MS ( T1 ) ----
idCVar r_specularAA( "r_specularAA", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "T1: isotropic shading-normal specular antialiasing ( Tokuyoshi NDF filter; on by default since 2026-12-05 )" );
idCVar r_specularAAStrength( "r_specularAAStrength", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "T1's strength: scales the filter's screen-space variance ( 1 = Tokuyoshi's 1 / 2pi ); higher calms bumpy highlights' sparkle further, spreading fine glints into a sheen of about the same average brightness", 0.25f, 2.0f );
// ---- END MS ----
// ---- MS ( A2 ) ----
idCVar r_anisotropicSpecular( "r_anisotropicSpecular", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "A2: anisotropic GGX highlights and bent probe reflections for materials with the anisotropy keyword" );
// ---- END MS ----
// ---- MS ( S-b1 EXT ) ----
idCVar r_shadingExtForce( "r_shadingExtForce", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "developer, MS: force the USE_SHADING_EXT lit shader set even when every shading cvar is at its today value" );
// ---- END MS ----

idCVar r_exposure( "r_exposure", "0.5", CVAR_ARCHIVE | CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "HDR exposure or LDR brightness [-4.0 .. 4.0]", -4.0f, 4.0f );

idCVar r_useSSR( "r_useSSR", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "" );
idCVar r_ssrJitter( "r_ssrJitter", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );
idCVar r_ssrMaxDistance( "r_ssrMaxDistance", "100", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "In meters" );
idCVar r_ssrMaxSteps( "r_ssrMaxSteps", "100", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );
idCVar r_ssrStride( "r_ssrStride", "12", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );
idCVar r_ssrZThickness( "r_ssrZThickness", "2", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );

idCVar r_useTemporalAA( "r_useTemporalAA", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "only disable for debugging" );
idCVar r_taaJitter( "r_taaJitter", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "0: None, 1: MSAA, 2: Halton, 3: R2 Sequence, 4: White Noise" );
idCVar r_taaEnableHistoryClamping( "r_taaEnableHistoryClamping", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "" );
idCVar r_taaClampingFactor( "r_taaClampingFactor", "1.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );
idCVar r_taaNewFrameWeight( "r_taaNewFrameWeight", "0.1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );
idCVar r_taaMaxRadiance( "r_taaMaxRadiance", "10000", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );
idCVar r_taaMotionVectors( "r_taaMotionVectors", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "" );
idCVar r_objectMotionVectors( "r_objectMotionVectors", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "Emit per-object motion vectors for moving rigid surfaces" );
// ---- TAA REPAIR: 0, 0.1, 9 and 0 give the resolve of before, bit for bit ----
idCVar r_taaClampCenter( "r_taaClampCenter", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the history clamp's box takes in the pixel's own colour; 0 = the box of before" );
idCVar r_taaMotionFrameWeight( "r_taaMotionFrameWeight", "0.25", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the new frame's weight where the history is read half way between two of its pixels ( a camera in motion ); higher = sharper in motion and less steady; at or below r_taaNewFrameWeight it changes nothing", 0.0f, 1.0f );
idCVar r_taaHistoryTaps( "r_taaHistoryTaps", "5", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "bilinear taps of the history read: 9, or 5 ( the four corner taps left out )", 5, 9 );
idCVar r_taaSharpen( "r_taaSharpen", "0.15", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "TAA's slight sharpening of what is shown ( never of the history ): the share by which a pixel is pushed from the mean of its nine, held within what the nine span; 0 = none", 0.0f, 2.0f );
// ---- END TAA REPAIR ----

idCVar r_useCRTPostFX( "r_useCRTPostFX", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NEW, "RetroArch CRT shader: 1 = Matthias CRT, 1 = New Pixie, 2 = Zfast", 0, 3 );
idCVar r_crtCurvature( "r_crtCurvature", "2", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "rounded borders" );
idCVar r_crtVignette( "r_crtVignette", "0.8", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "fading into the borders" );

idCVar r_retroDitherScale( "r_retroDitherScale", "0.3", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );

idCVar r_renderMode( "r_renderMode", "0", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NEW, "0 = Doom, 1 = CGA, 2 = CGA Highres, 3 = Commodore 64, 4 = Commodore 64 Highres, 5 = Amstrad CPC 6128, 6 = Amstrad CPC 6128 Highres, 7 = Sega Genesis, 8 = Sega Genesis Highres, 9 = Sony PSX", 0, 9 );

idCVar r_psxVertexJitter( "r_psxVertexJitter", "0.5", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "", 0.0f, 0.75f );
idCVar r_psxAffineTextures( "r_psxAffineTextures", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "" );

idCVar r_useMaskedOcclusionCulling( "r_useMaskedOcclusionCulling", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NOCHEAT | CVAR_NEW, "SIMD optimized software culling by Intel" );
// RB end

const char* fileExten[4] = { "tga", "png", "jpg", "exr" };
const char* envDirection[6] = { "_px", "_nx", "_py", "_ny", "_pz", "_nz" };
const char* skyDirection[6] = { "_forward", "_back", "_left", "_right", "_up", "_down" };

DeviceManager* deviceManager = NULL;


bool R_UsePixelatedLook()
{
	return ( r_renderMode.GetInteger() == RENDERMODE_PSX ) || image_pixelLook.GetBool();
}

bool R_UseTemporalAA()
{
	if( !r_useTemporalAA.GetBool() )
	{
		return false;
	}

	if( r_renderMode.GetInteger() != RENDERMODE_DOOM )
	{
		return false;
	}

	switch( r_antiAliasing.GetInteger() )
	{
		case ANTI_ALIASING_TAA:
		// ---- TRACK J ( WP-J17 ): Yes ( MSAA + TAA ) runs TAA as 2 does, on the resolved picture; SSAA ( 1 ) and MSAA alone
		// ( 4 ) run none ----
		case ANTI_ALIASING_MSAA_TAA:
		// ---- END TRACK J ----
			return true;

		default:
			return false;
	}
}

// ---- TRACK J ( WP-J32 ): supersampling ( supersample-2026-11-27/00-PROPOSAL.md, 2.1, 2.8 and 2.10 ) ----

// the factor r_supersample asks for, in quarters of a pixel an axis, held to 1 ... 2
static int R_SupersampleAskedQuarters()
{
	const float factor = r_supersample.GetFloat();
	if( !( factor > 1.0f ) )		// a NaN too
	{
		return 4;
	}
	return idMath::ClampInt( 4, 8, idMath::Ftoi( factor * 4.0f + 0.5f ) );
}

bool R_UseSupersampling()
{
	// the retro modes read the normals and the depth at the LDR picture's pixel: they are never scaled
	if( r_renderMode.GetInteger() != RENDERMODE_DOOM )
	{
		return false;
	}
	// TRACK J ( WP-J17 ): SSAA alone only; Yes is MSAA + TAA now, and MSAA and supersampling never run together
	return r_antiAliasing.GetInteger() == ANTI_ALIASING_SSAA && R_SupersampleAskedQuarters() > 4;
}

// ---- TRACK J ( WP-J17 ): MSAA's count. What the cvars ask for: 1 outside methods 3 and 4 or the Doom 3 render mode ( the
// retro modes read the depth and the normals at the LDR picture's pixel, as for supersampling ), else r_msaa held to 2, 4 or
// 8 and lowered to the largest count the device makes for all of the scene's formats ( DeviceManager::GetMsaaSampleMask ),
// then, phase B ( the Fable review's 6 ), halved while the multisampled targets at the window's size would pass r_msaaMaxMB:
// 20 bytes a sample ( RGBA16F colour 8, D32S8 depth counted at 8, RG16F glow mask 4 ); at 1920 x 1080, 4x is 166 MB and
// 8x 332; at 3840 x 2160 8x would be 1327 MB, over the default's 1024, and runs as 4x. The halving takes only counts the device
// makes and stops at the least of them ( the reviews of phase B, Fable 6 and Neon 5 ): the two MSAA methods always draw
// multisampled, and a cap below the least count's size, which only a developer sets, is said on the console ----
idCVar r_msaaMaxMB( "r_msaaMaxMB", "1024", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "developer: the most memory MSAA's multisampled targets may take at the window's size, in MB ( 10^6 bytes ); the count is halved until they fit, to the least count the graphics card makes, said once on the console", 64, 65536 );

// the targets' megabytes at the window's size for a count ( 20 bytes a sample )
static int R_MsaaTargetMB( const int samples )
{
	return ( int )( ( int64 )Max( tr.GetWidth(), 1 ) * ( int64 )Max( tr.GetHeight(), 1 ) * samples * 20 / 1000000 );
}

// the count r_msaa at a value runs as, on this device at the window's size: held to 2, 4 or 8, lowered to the largest count
// the device makes ( deviceFallback: the held count where it lowered it, else 0 ), then halved for r_msaaMaxMB to counts the
// device makes, not below the least of them ( memoryFallback: the device's count where the cap halved it, else 0 )
static int R_MsaaCountFor( const int asked, int* deviceFallback, int* memoryFallback )
{
	const int wanted = ( asked >= 8 ) ? 8 : ( asked >= 4 ) ? 4 : 2;
	const uint32_t supported = ( deviceManager != NULL ) ? deviceManager->GetMsaaSampleMask() : 1u;
	int samples = wanted;
	while( samples > 1 && ( supported & samples ) == 0 )
	{
		samples >>= 1;
	}
	if( deviceFallback != NULL )
	{
		*deviceFallback = ( samples != wanted ) ? wanted : 0;
	}
	const int made = samples;
	int least = made;		// the least count above 1 the device makes
	for( int s = 2; s < made; s <<= 1 )
	{
		if( ( supported & s ) != 0 )
		{
			least = s;
			break;
		}
	}
	const int64 pixels = ( int64 )Max( tr.GetWidth(), 1 ) * ( int64 )Max( tr.GetHeight(), 1 );
	const int64 maxBytes = ( int64 )r_msaaMaxMB.GetInteger() * 1000000;
	while( samples > least && pixels * samples * 20 > maxBytes )
	{
		do
		{
			samples >>= 1;
		}
		while( samples > least && ( supported & samples ) == 0 );
	}
	if( memoryFallback != NULL )
	{
		*memoryFallback = ( samples != made ) ? made : 0;
	}
	return samples;
}

static int R_MsaaAskedSamples( int* deviceFallback = NULL, int* memoryFallback = NULL )
{
	if( r_renderMode.GetInteger() != RENDERMODE_DOOM )
	{
		return 1;
	}
	const int method = r_antiAliasing.GetInteger();
	if( method != ANTI_ALIASING_MSAA_TAA && method != ANTI_ALIASING_MSAA )
	{
		return 1;
	}
	return R_MsaaCountFor( r_msaa.GetInteger(), deviceFallback, memoryFallback );
}

// the console line, once each time the count in use or the method changes
static void R_MsaaPrintInUse( const int samples, const int deviceFallback, const int memoryFallback )
{
	static int lastSamples = 1;
	static int lastFallback = 0;
	static int lastMemory = 0;
	static bool lastTaa = false;
	static bool lastOver = false;
	const bool taa = ( samples > 1 ) && R_UseTemporalAA();
	// the cap halved the count to the least the device makes and that still passes it: said again when that changes, also
	// where the count stays ( a cap lowered below the least count's size )
	const bool stillOver = memoryFallback > 0
						   && ( int64 )Max( tr.GetWidth(), 1 ) * ( int64 )Max( tr.GetHeight(), 1 ) * samples * 20 > ( int64 )r_msaaMaxMB.GetInteger() * 1000000;
	if( samples == lastSamples && deviceFallback == lastFallback && memoryFallback == lastMemory && taa == lastTaa && stillOver == lastOver )
	{
		return;
	}
	if( deviceFallback > 0 )
	{
		// the device's count is the one the memory cap halved where it did ( the Neon review of phase B, 6 )
		const int made = ( memoryFallback > 0 ) ? memoryFallback : samples;
		common->Printf( "MSAA: r_msaa %d asks %d samples; the graphics card makes at most %d for the scene's formats: %d in use\n",
						r_msaa.GetInteger(), deviceFallback, Max( made, 1 ), Max( samples, 1 ) );
	}
	if( memoryFallback > 0 )
	{
		common->Printf( "MSAA: %d samples at %d x %d would take %d MB, over r_msaaMaxMB %d: %d in use%s\n", memoryFallback, tr.GetWidth(), tr.GetHeight(),
						R_MsaaTargetMB( memoryFallback ), r_msaaMaxMB.GetInteger(), Max( samples, 1 ),
						stillOver ? va( ", the least the graphics card makes, at %d MB over the cap too", R_MsaaTargetMB( samples ) ) : "" );
	}
	if( samples > 1 )
	{
		common->Printf( "MSAA: %dx, %s\n", samples, taa ? "with TAA ( Yes )" : "alone" );
	}
	else if( lastSamples > 1 )
	{
		common->Printf( "MSAA: off\n" );
	}
	lastSamples = samples;
	lastFallback = deviceFallback;
	lastMemory = memoryFallback;
	lastTaa = taa;
	lastOver = stillOver;
}

// the frame's count, decided with its supersampling ( R_SupersampleFrameDecide at the swap, again at the frame's first
// RenderScene ) and written into the frame's first command, which carries it to the back end
static void R_MsaaFrameDecide()
{
	int deviceFallback = 0;
	int memoryFallback = 0;
	tr.msaaSamples = R_MsaaAskedSamples( &deviceFallback, &memoryFallback );
	if( tr.superSampleFrameHead != NULL )
	{
		tr.superSampleFrameHead->msaaSamples = tr.msaaSamples;
	}
	R_MsaaPrintInUse( tr.msaaSamples, deviceFallback, memoryFallback );
}

int R_MsaaFrameInUse()
{
	return tr.msaaSamples;
}

// the back end's: the count its multisampled targets are made for ( the frame's first command's ), and the count they were
// made with ( Framebuffer::ResizeFramebuffers ). -1 until the first read, which takes what a frame would decide now
static int msaaHeldSamples = -1;
static int msaaMadeSamples = 0;

int R_MsaaHeldSamples()
{
	if( msaaHeldSamples < 0 )
	{
		msaaHeldSamples = R_MsaaAskedSamples();
	}
	return msaaHeldSamples;
}

bool R_MsaaSetHeld( const int samples )
{
	R_MsaaHeldSamples();
	if( samples == msaaHeldSamples )
	{
		return false;
	}
	msaaHeldSamples = samples;
	return true;
}

void R_MsaaTargetsMade( const int samples )
{
	msaaMadeSamples = samples;
}

bool R_MsaaTargetsStale()
{
	return R_MsaaHeldSamples() != msaaMadeSamples;
}

void R_MsaaResetHeld()
{
	msaaHeldSamples = -1;
	msaaMadeSamples = 0;
}
// ---- END TRACK J ----

static int R_SupersampleMaxSide()
{
	return ( glConfig.maxTextureSize2D > 0 ) ? Min( 16384, glConfig.maxTextureSize2D ) : 16384;
}

int R_SupersampleCapQuarters( const int windowWidth, const int windowHeight, const int quarters )
{
	const int maxSide = R_SupersampleMaxSide();
	const int64 maxPixels = Max( r_supersampleMaxPixels.GetInteger(), 1 );
	int capped = quarters;
	while( capped > 4 )
	{
		const int width = R_SupersampleScale( windowWidth, capped );
		const int height = R_SupersampleScale( windowHeight, capped );
		if( width <= maxSide && height <= maxSide && ( int64 )width * ( int64 )height <= maxPixels )
		{
			break;
		}
		capped--;
	}
	return capped;
}

// what the cvars ask for a window of this size: the factor asked, the factor in use after the cap, and whether TAA's
// images take it ( Yes; SSAA alone keeps them at the window's size, since nothing reads them ). TRACK J ( WP-J17 ): since
// "Yes" is MSAA + TAA, supersampling acts at r_antiAliasing 1 alone, where R_UseTemporalAA is false, so taa is never true
// and WP-J32's TAA at the render size ( superSampleTaa, R_SupersampleTaaFits' scaled case ) is unreachable; kept, marked,
// for the final review to remove with WP-J32's gates ( the Fable review's 10 )
static void R_SupersampleDecide( const int width, const int height, int& asked, int& quarters, bool& taa )
{
	asked = R_UseSupersampling() ? R_SupersampleAskedQuarters() : 4;
	quarters = ( width > 0 && height > 0 ) ? R_SupersampleCapQuarters( width, height, asked ) : 4;
	taa = ( quarters > 4 ) && R_UseTemporalAA();
}

// the console line, once each time the factor, the method or the cap's verdict changes ( not when the window's size does
// alone: a dragged window would print every frame )
static void R_SupersamplePrintInUse( const int width, const int height, const int asked, const int quarters, const bool taa )
{
	static int lastAsked = 4;
	static int lastQuarters = 4;
	static bool lastTaa = false;
	if( asked == lastAsked && quarters == lastQuarters && taa == lastTaa )
	{
		return;
	}
	if( asked > quarters )
	{
		common->Printf( "Supersampling: r_supersample %g would draw %d x %d for the window's %d x %d, over the cap ( %d a side, %d pixels: r_supersampleMaxPixels ): %g in use\n",
						asked * 0.25f, R_SupersampleScale( width, asked ), R_SupersampleScale( height, asked ), width, height,
						R_SupersampleMaxSide(), r_supersampleMaxPixels.GetInteger(), quarters * 0.25f );
	}
	if( quarters > 4 )
	{
		const float factor = quarters * 0.25f;
		common->Printf( "Supersampling: %g an axis ( %g times the pixels ), %d x %d for the window's %d x %d, %s\n",
						factor, factor * factor, R_SupersampleScale( width, quarters ), R_SupersampleScale( height, quarters ), width, height,
						taa ? "with TAA ( Yes )" : "alone ( SSAA )" );
	}
	else if( lastQuarters > 4 )
	{
		common->Printf( "Supersampling: off\n" );
	}
	lastAsked = asked;
	lastQuarters = quarters;
	lastTaa = taa;
}

// tr's decision into the frame's first command, where there is one
static void R_SupersampleWriteFrameHead()
{
	setBufferCommand_t* head = tr.superSampleFrameHead;
	if( head == NULL )
	{
		return;
	}
	head->superSampleQuarters = tr.superSampleQuarters;
	head->superSampleTaa = tr.superSampleTaa;
	head->superSampleWindow[0] = tr.superSampleWindow[0];
	head->superSampleWindow[1] = tr.superSampleWindow[1];
}

void R_SupersampleFrameDecide()
{
	const int width = tr.GetWidth();
	const int height = tr.GetHeight();
	int asked;
	R_SupersampleDecide( width, height, asked, tr.superSampleQuarters, tr.superSampleTaa );
	tr.superSampleWindow[0] = width;
	tr.superSampleWindow[1] = height;
	R_SupersampleWriteFrameHead();
	R_SupersamplePrintInUse( width, height, asked, tr.superSampleQuarters, tr.superSampleTaa );
	R_MsaaFrameDecide();		// TRACK J ( WP-J17 )
}

void R_SupersampleFrameRefresh()
{
	// once a frame, at its first RenderScene: every view of the frame is then scaled by the same value
	if( tr.superSampleRefreshFrame == tr.frameCount )
	{
		return;
	}
	tr.superSampleRefreshFrame = tr.frameCount;

	R_MsaaFrameDecide();		// TRACK J ( WP-J17 ): MSAA's count too, as the frame's views will draw with it

	const int width = tr.GetWidth();
	const int height = tr.GetHeight();
	int asked, quarters;
	bool taa;
	R_SupersampleDecide( width, height, asked, quarters, taa );
	if( quarters == tr.superSampleQuarters && taa == tr.superSampleTaa && width == tr.superSampleWindow[0] && height == tr.superSampleWindow[1] )
	{
		return;
	}
	tr.superSampleQuarters = quarters;
	tr.superSampleTaa = taa;
	tr.superSampleWindow[0] = width;
	tr.superSampleWindow[1] = height;
	R_SupersampleWriteFrameHead();
	R_SupersamplePrintInUse( width, height, asked, quarters, taa );
}

void R_SupersampleFrameInUse( int& quarters, bool& taa )
{
	quarters = tr.superSampleQuarters;
	taa = tr.superSampleTaa;
}

// the back end's: what its images are made for, and the window size that factor was capped for. -1 until the first read,
// which is the images' first generation ( start-up, or after Framebuffer::Shutdown ): it takes what a frame would decide
// now, so the first frame finds its images made
static int ssHeldQuarters = -1;
static bool ssHeldTaa = false;
static int ssHeldWindow[2] = { 0, 0 };
static bool ssHeldMade = false;		// ResizeFramebuffers made the images for what is held

static void R_SupersampleHeldInit()
{
	if( ssHeldQuarters < 0 )
	{
		int asked;
		ssHeldWindow[0] = tr.GetWidth();
		ssHeldWindow[1] = tr.GetHeight();
		R_SupersampleDecide( ssHeldWindow[0], ssHeldWindow[1], asked, ssHeldQuarters, ssHeldTaa );
	}
}

void R_SupersampleHeld( int& quarters, bool& taa )
{
	R_SupersampleHeldInit();
	quarters = ssHeldQuarters;
	taa = ssHeldTaa;
}

bool R_SupersampleSetHeld( const int quarters, const bool taa, const int windowWidth, const int windowHeight )
{
	R_SupersampleHeldInit();
	// the window's size matters only to a render size above the window's: at factor 1 every image follows the window
	const bool sizeMatters = ( quarters > 4 ) && ( windowWidth != ssHeldWindow[0] || windowHeight != ssHeldWindow[1] );
	if( quarters == ssHeldQuarters && taa == ssHeldTaa && !sizeMatters )
	{
		return false;
	}
	ssHeldQuarters = quarters;
	ssHeldTaa = taa;
	ssHeldWindow[0] = windowWidth;
	ssHeldWindow[1] = windowHeight;
	ssHeldMade = false;
	return true;
}

void R_SupersampleResetHeld()
{
	ssHeldQuarters = -1;
	ssHeldTaa = false;
	ssHeldMade = false;
}

void R_SupersampleImagesMade()
{
	ssHeldMade = true;
}

bool R_SupersampleImagesStale()
{
	return !ssHeldMade;
}

void R_SupersampleImageSize( const bool taaImage, int& width, int& height )
{
	int quarters;
	bool taa;
	R_SupersampleHeld( quarters, taa );
	if( quarters <= 4 || ( taaImage && !taa ) )
	{
		width = renderSystem->GetWidth();
		height = renderSystem->GetHeight();
		return;
	}
	// the render size of the frame the images are for: its views are scaled from the same window size by the same factor
	width = R_SupersampleScale( ssHeldWindow[0], quarters );
	height = R_SupersampleScale( ssHeldWindow[1], quarters );
}

bool R_SupersampleViewTaa( const viewDef_t* viewDef )
{
	if( !R_ViewIsScaled( viewDef ) )
	{
		return R_UseTemporalAA();
	}
	int quarters;
	bool taa;
	R_SupersampleHeld( quarters, taa );
	return taa;
}

bool R_SupersampleTaaFits( const viewDef_t* viewDef )
{
	if( !R_ViewIsScaled( viewDef ) )
	{
		return true;
	}
	int quarters;
	bool taa;
	R_SupersampleHeld( quarters, taa );
	return taa;
}

float R_SupersampleSharpenScale( const float factor )
{
	// The package's measured first step ( ja-2026-11-28/j32-step0/STATUS.md, table 2 ): the TAA sharpening at which the
	// shrunk still picture keeps factor 1's detail at r_taaSharpen 0.15 without more swing is 1.9 times at 1.5 an axis
	// ( mc_underground; alphalabs2 needed 2.7 with 14 % more swing ) and none at 2 ( the 2 x 2 shrink keeps more than factor
	// 1's detail already ). Straight lines between, from 1 at factor 1. A look value, the director's reading of the
	// measure: the owner may change it
	static const float table[3][2] =
	{
		{ 1.0f, 1.0f },
		{ 1.5f, 1.9f },
		{ 2.0f, 1.0f },
	};
	if( !( factor > table[0][0] ) )
	{
		return 1.0f;
	}
	for( int i = 1; i < 3; i++ )
	{
		if( factor <= table[i][0] )
		{
			const float t = ( factor - table[i - 1][0] ) / ( table[i][0] - table[i - 1][0] );
			return table[i - 1][1] + t * ( table[i][1] - table[i - 1][1] );
		}
	}
	return table[2][1];
}
// ---- END TRACK J ----

// ---- TRACK J ( WP-J32 ): what the last main view kept on the screen ( 00-PROPOSAL.md, 2.5 ), for the kept sizes' gate:
// each note is the last main view's ( no subview, no capture ) that reached it, with the view's own sizes and frame. The
// front end writes the tiles' and the culler's on its thread, the back end the fog's on its own, each into the notes being
// written; the frame's swap, when neither runs, copies them to the notes supersampleInfo prints ( R_SupersampleLatchNotes ).
// A few integer stores a view ----
struct supersampleNoteView_t
{
	int		frame;		// tr.frameCount when noted; 0 never
	int		quarters;
	int		viewport[2];
	int		window[2];
};
struct supersampleNotes_t
{
	supersampleNoteView_t	tilesView;
	int						tileSize;
	int						tiles[2];
	supersampleNoteView_t	cullerView;
	int						culler[2];
	supersampleNoteView_t	fogView;
	int						fogColumnPixels;
	int						fogGrid[3];
};
static supersampleNotes_t ssNotes;		// being written
static supersampleNotes_t ssNotesShown;	// as of the last swap

void R_SupersampleLatchNotes()
{
	ssNotesShown = ssNotes;
}

static bool R_SupersampleNoteView( const viewDef_t* viewDef, supersampleNoteView_t& view )
{
	if( viewDef == NULL || viewDef->isSubview || ( viewDef->renderView.rdflags & RDF_IRRADIANCE ) )
	{
		return false;
	}
	const idScreenRect& windowRect = R_ViewWindowRect( viewDef );
	view.frame = tr.frameCount;
	view.quarters = R_ViewSupersampleQuarters( viewDef );
	view.viewport[0] = viewDef->viewport.GetWidth();
	view.viewport[1] = viewDef->viewport.GetHeight();
	view.window[0] = windowRect.GetWidth();
	view.window[1] = windowRect.GetHeight();
	return true;
}

void R_SupersampleNoteTiles( const viewDef_t* viewDef, const int tileSize, const int tilesX, const int tilesY )
{
	if( R_SupersampleNoteView( viewDef, ssNotes.tilesView ) )
	{
		ssNotes.tileSize = tileSize;
		ssNotes.tiles[0] = tilesX;
		ssNotes.tiles[1] = tilesY;
	}
}

void R_SupersampleNoteCuller( const viewDef_t* viewDef, const int width, const int height )
{
	if( R_SupersampleNoteView( viewDef, ssNotes.cullerView ) )
	{
		ssNotes.culler[0] = width;
		ssNotes.culler[1] = height;
	}
}

void R_SupersampleNoteFog( const viewDef_t* viewDef, const int columnPixels, const int gridWidth, const int gridHeight, const int slices )
{
	if( R_SupersampleNoteView( viewDef, ssNotes.fogView ) )
	{
		ssNotes.fogColumnPixels = columnPixels;
		ssNotes.fogGrid[0] = gridWidth;
		ssNotes.fogGrid[1] = gridHeight;
		ssNotes.fogGrid[2] = slices;
	}
}

static void R_SupersamplePrintNoteView( const char* what, const supersampleNoteView_t& view )
{
	common->Printf( "supersampleInfo: %s view frame %d factor %g viewport %d %d window %d %d\n", what, view.frame, view.quarters * 0.25f,
					view.viewport[0], view.viewport[1], view.window[0], view.window[1] );
}

CONSOLE_COMMAND( supersampleInfo, "prints supersampling's sizes: the factor the images are made for, and what the last main view kept on the screen ( the light-list tiles, the occlusion culler's buffer, the fog's grid, the reflection's stride ) and the first copies of the screen made and skipped above factor 1", NULL )
{
	// the console runs on the main thread between frames: the back end's held values are its own thread's, the notes the
	// copy the last swap made
	int heldQuarters;
	bool heldTaa;
	R_SupersampleHeld( heldQuarters, heldTaa );
	heldQuarters = Max( heldQuarters, 4 );
	int imageWidth, imageHeight;
	R_SupersampleImageSize( false, imageWidth, imageHeight );
	common->Printf( "supersampleInfo: frame factor %g taa images %d images %d %d window %d %d r_antiAliasing %d r_supersample %g\n", heldQuarters * 0.25f,
					heldTaa ? 1 : 0, imageWidth, imageHeight, tr.GetWidth(), tr.GetHeight(), r_antiAliasing.GetInteger(), r_supersample.GetFloat() );

	const supersampleNotes_t& notes = ssNotesShown;
	R_SupersamplePrintNoteView( "tiles", notes.tilesView );
	common->Printf( "supersampleInfo: tiles size %d count %d %d\n", notes.tileSize, notes.tiles[0], notes.tiles[1] );
	R_SupersamplePrintNoteView( "culler", notes.cullerView );
	common->Printf( "supersampleInfo: culler buffer %d %d\n", notes.culler[0], notes.culler[1] );
	R_SupersamplePrintNoteView( "fog", notes.fogView );
	common->Printf( "supersampleInfo: fog columns %d grid %d %d %d\n", notes.fogColumnPixels, notes.fogGrid[0], notes.fogGrid[1], notes.fogGrid[2] );
	// the stride the reflection's march takes in a view of the images' factor ( RenderBackend.cpp, PrepareStageTexturing )
	common->Printf( "supersampleInfo: reflection stride %g render pixels ( %g window pixels )\n", r_ssrStride.GetFloat() * heldQuarters * 0.25f, r_ssrStride.GetFloat() );

	int lastFrame[2];
	int64 total[2];
	R_SupersampleFirstCopies( lastFrame, total );
	common->Printf( "supersampleInfo: first copies last frame made %d skipped %d total made %lld skipped %lld\n", lastFrame[0], lastFrame[1],
					( long long )total[0], ( long long )total[1] );
}
// ---- END TRACK J ----

// ---- TRACK J ( WP-J17 ): what MSAA's targets were made with, read from the textures themselves, and what the device makes ----
CONSOLE_COMMAND( msaaInfo, "MSAA: the count the frame asks for, the count the multisampled targets were made with ( size, format, read from the textures ), the counts the graphics card makes, and the count the last main view drew with", NULL )
{
	const uint32_t mask = ( deviceManager != NULL ) ? deviceManager->GetMsaaSampleMask() : 1u;
	common->Printf( "msaaInfo: r_antiAliasing %d r_msaa %d frame %d held %d made %d device %s%s%s lastMainView %d seeded %d depthResolve %d (cvar %d)\n", r_antiAliasing.GetInteger(), r_msaa.GetInteger(),
					R_MsaaFrameInUse(), R_MsaaHeldSamples(), Max( globalFramebuffers.msaaSamples, 1 ), ( mask & 2 ) ? "2" : "-", ( mask & 4 ) ? "4" : "-", ( mask & 8 ) ? "8" : "-",
					backEnd.msaaLastSamples, backEnd.msaaLastSeeded ? 1 : 0, backEnd.msaaLastDepthResolved ? 1 : 0, r_msaaDepthResolve.GetInteger() );
	nvrhi::ITexture* textures[3] = { globalFramebuffers.msaaColor, globalFramebuffers.msaaDepth, globalFramebuffers.msaaGlowMask };
	const char* names[3] = { "color", "depth", "glow" };
	for( int i = 0; i < 3; i++ )
	{
		if( textures[i] == NULL )
		{
			common->Printf( "msaaInfo: %s none\n", names[i] );
			continue;
		}
		const nvrhi::TextureDesc& desc = textures[i]->getDesc();
		common->Printf( "msaaInfo: %s %d x %d samples %d format %s\n", names[i], desc.width, desc.height, desc.sampleCount, nvrhi::getFormatInfo( desc.format ).name );
	}
}
// ---- END TRACK J ----

bool R_UseHiZ()
{
	// TODO check for driver problems here
#if defined(__linux__) || defined(__APPLE__)
	if( glConfig.vendor == VENDOR_INTEL && glConfig.gpuType == GPU_TYPE_OTHER )
	{
		// SRS - Disable HiZ to work-around Linux/macOS driver issues on Intel iGPUs
		return false;
	}
#endif
	return r_useHierarchicalDepthBuffer.GetBool();
}

// TRACK J ( WP-J17 ): the count the last main view drew with ( 1: single-sampled ), for the console's label. The scene's own
// images ( _currentDepth, _currentRenderHDR, _currentNormals ) are always single-sampled; R_GetMSAASamples, which had no
// caller left, is gone ( the Fable review's 10 )
int R_MsaaLastDrawnSamples()
{
	return Max( backEnd.msaaLastSamples, 1 );
}

// TRACK J ( WP-J17 ): whether the graphics card makes this count for every format of the scene's multisampled images
// ( DeviceManager::GetMsaaSampleMask ): the System Options panel greys out a count it does not
bool R_MsaaDeviceMakes( int samples )
{
	const uint32_t mask = ( deviceManager != NULL ) ? deviceManager->GetMsaaSampleMask() : 1u;
	uint32_t count = 1;		// the power of two at or below the count, as r_msaa's 3 counts as 2
	while( count * 2 <= ( uint32_t )Max( samples, 1 ) && count < 8 )
	{
		count *= 2;
	}
	return ( mask & count ) != 0;
}

// TRACK J ( WP-J17 ): why the System Options panel greys out a count of its Samples row, NULL where r_msaa at that value runs
// at it: the graphics card does not make it ( R_MsaaDeviceMakes ), or r_msaaMaxMB halves it at the window's size, as 8x at
// 3840 x 2160 at the default cap ( the reviews of phase B, Fable 6 and Neon 5 )
const char* R_MsaaCountUnavailable( int samples )
{
	if( !R_MsaaDeviceMakes( samples ) )
	{
		return "This graphics card cannot make this count for the scene's images.";
	}
	int memoryFallback = 0;
	const int runs = R_MsaaCountFor( samples, NULL, &memoryFallback );
	if( memoryFallback > 0 )
	{
		return va( "At %d x %d this count's images would take %d MB, over the memory cap r_msaaMaxMB ( %d MB ): it would run as %dx.",
				   tr.GetWidth(), tr.GetHeight(), R_MsaaTargetMB( memoryFallback ), r_msaaMaxMB.GetInteger(), runs );
	}
	return NULL;
}

// read once, at the start: vid_restart says so when one of them changed
static const char* const s_StartupOnlyRendererCvarNames[] =
{
	"r_graphicsAPI",
	"r_useValidationLayers",
	"r_rayTracing",
	"r_bakeRayTracing",
	"r_renderParmVersions",
	"r_forwardWaveOps",
	"r_vmaAllocateBufferMemory",
	"r_vkUploadBufferSizeMB",
	"r_vkPreferFastSync",
	"r_dxMaxFrameLatency",
	"r_shadowCacheSize",
	"com_engineHz"
};
static const int NUM_STARTUP_ONLY_RENDERER_CVARS = sizeof( s_StartupOnlyRendererCvarNames ) / sizeof( s_StartupOnlyRendererCvarNames[0] );
static idStr s_StartupOnlyRendererCvarValues[NUM_STARTUP_ONLY_RENDERER_CVARS];
static bool s_StartupOnlyRendererCvarsLatched = false;

static void R_LatchStartupOnlyRendererCvars()
{
	for( int i = 0; i < NUM_STARTUP_ONLY_RENDERER_CVARS; i++ )
	{
		const idCVar* cv = cvarSystem->Find( s_StartupOnlyRendererCvarNames[i] );
		s_StartupOnlyRendererCvarValues[i] = ( cv != NULL ) ? cv->GetString() : "";
	}
	s_StartupOnlyRendererCvarsLatched = true;
}

/*
=============================
R_SetNewMode

r_fullScreen -2		borderless fullscreen on current monitor at desktop resolution
r_fullScreen -1		borderless window at exact desktop coordinates
r_fullScreen 0		bordered window at exact desktop coordinates
r_fullScreen 1		fullscreen on monitor 1 at r_vidMode
r_fullScreen 2		fullscreen on monitor 2 at r_vidMode
...

r_vidMode -1		use r_customWidth / r_customHeight, even if they don't appear on the mode list
r_vidMode 0			use first mode returned by EnumDisplaySettings()
r_vidMode 1			use second mode returned by EnumDisplaySettings()
...

r_displayRefresh 0	don't specify refresh
r_displayRefresh 70	specify 70 hz, etc
=============================
*/
void R_SetNewMode( const bool fullInit )
{
	// try up to three different configurations

	for( int i = 0 ; i < 3; i++ )
	{
		if( i == 0 /*&& vr_enable.GetInteger() != STEREO3D_QUAD_BUFFER*/ )
		{
			continue;		// don't even try for a stereo mode
		}

		glimpParms_t	parms;

		if( r_fullscreen.GetInteger() <= 0 )
		{
			// use explicit position / size for window
			parms.x = r_windowX.GetInteger();
			parms.y = r_windowY.GetInteger();
			parms.width = r_windowWidth.GetInteger();
			parms.height = r_windowHeight.GetInteger();
			// may still be -1 or -2 to force a borderless window
			parms.fullScreen = r_fullscreen.GetInteger();
			parms.displayHz = 0;		// ignored
		}
		else
		{
			// get the mode list for this monitor
			idList<vidMode_t> modeList;
			if( !R_GetModeListForDisplay( r_fullscreen.GetInteger() - 1, modeList ) )
			{
				idLib::Printf( "Going to safe mode because display not found.\n" );
				goto safeMode;
			}

			if( modeList.Num() < 1 )
			{
				idLib::Printf( "Going to safe mode because mode list failed.\n" );
				goto safeMode;
			}

			parms.x = 0;		// ignored
			parms.y = 0;		// ignored
			parms.fullScreen = r_fullscreen.GetInteger();

			// set the parameters we are trying
			if( r_vidMode.GetInteger() < 0 )
			{
				// try forcing a specific mode, even if it isn't on the list
				parms.width = r_customWidth.GetInteger();
				parms.height = r_customHeight.GetInteger();
				parms.displayHz = r_displayRefresh.GetInteger();
			}
			else
			{
				if( r_vidMode.GetInteger() >= modeList.Num() )
				{
					idLib::Printf( "r_vidMode reset from %i to 0.\n", r_vidMode.GetInteger() );
					r_vidMode.SetInteger( 0 );
				}

				parms.width = modeList[ r_vidMode.GetInteger() ].width;
				parms.height = modeList[ r_vidMode.GetInteger() ].height;
				parms.displayHz = modeList[ r_vidMode.GetInteger() ].displayHz;
			}
		}

		// TRACK J ( WP-J17 ): the dead MSAA modes' switch is gone; multiSamples was 1 in every live mode, and nothing but two
		// compares reads it. MSAA draws the scene into targets of its own and resolves them ( Framebuffer::ResizeFramebuffers )
		parms.multiSamples = 1;

		if( fullInit )
		{
			// create the context as well as setting up the window

#if defined( VULKAN_USE_PLATFORM_SDL )
			if( VKimp_Init( parms ) )
#else
			if( GLimp_Init( parms ) )
#endif
			{
				ImGuiHook::Init( renderSystem->GetWidth(), renderSystem->GetHeight() );
				R_LatchStartupOnlyRendererCvars();
				break;
			}
		}
		else
		{
			// just rebuild the window

#if defined( VULKAN_USE_PLATFORM_SDL )
			if( VKimp_SetScreenParms( parms ) )
#else
			if( GLimp_SetScreenParms( parms ) )
#endif
			{
				Framebuffer::ResizeFramebuffers();
				ImGuiHook::NotifyDisplaySizeChanged( renderSystem->GetWidth(), renderSystem->GetHeight() );
				break;
			}
		}

		if( i == 2 )
		{
			common->FatalError( "Unable to initialize renderer" );
		}

		if( i == 0 )
		{
			// same settings, no stereo
			continue;
		}

safeMode:
		// if we failed, set everything back to "safe mode"
		// and try again

		// SRS - get the first display with a non-zero mode list, or fail if not found
		int safeDisplay = 0;
		idList<vidMode_t> safeList;
		for( ; ; safeDisplay++ )
		{
			if( !R_GetModeListForDisplay( safeDisplay, safeList ) )
			{
				common->FatalError( "Unable to find a valid display for renderer" );
			}
			else if( safeList.Num() > 0 )
			{
				break;
			}
		}
		// SRS end

		r_vidMode.SetInteger( 0 );
		r_fullscreen.SetInteger( safeDisplay + 1 );
		r_displayRefresh.SetInteger( 0 );
		r_antiAliasing.SetInteger( 0 );
	}
}


/*
=====================
R_ReloadSurface_f

Reload the material displayed by r_showSurfaceInfo
=====================
*/
static void R_ReloadSurface_f( const idCmdArgs& args )
{
	modelTrace_t mt;
	idVec3 start, end;

	if( !tr.primaryView )
	{
		return;
	}

	// start far enough away that we don't hit the player model
	start = tr.primaryView->renderView.vieworg + tr.primaryView->renderView.viewaxis[0] * 16;
	end = start + tr.primaryView->renderView.viewaxis[0] * 1000.0f;
	if( !tr.primaryWorld->Trace( mt, start, end, 0.0f, false ) )
	{
		return;
	}

	common->Printf( "Reloading %s\n", mt.material->GetName() );

	commonLocal.WaitGameThread();

	// reload the decl
	mt.material->base->Reload();

	nvrhi::CommandListHandle commandList = deviceManager->GetDevice()->createCommandList();
	commandList->open();

	// reload any images used by the decl
	mt.material->ReloadImages( false, commandList );
	globalImages->LoadDeferredImages( commandList );
#if !defined( DMAP )
	backEnd.DropBindingSets();
	backEnd.SsrRtInvalidateImages();
#endif

	commandList->close();
	deviceManager->GetDevice()->executeCommandList( commandList );
}

/*
==============
R_ListModes_f
==============
*/
static void R_ListModes_f( const idCmdArgs& args )
{
	for( int displayNum = 0 ; ; displayNum++ )
	{
		idList<vidMode_t> modeList;
		if( !R_GetModeListForDisplay( displayNum, modeList ) )
		{
			break;
		}
		for( int i = 0; i < modeList.Num() ; i++ )
		{
			common->Printf( "Monitor %i, mode %3i: %4i x %4i @ %ihz\n", displayNum + 1, i, modeList[i].width, modeList[i].height, modeList[i].displayHz );
		}
	}
}

/*
=============
R_TestImage_f

Display the given image centered on the screen.
testimage <number>
testimage <filename>
=============
*/
void R_TestImage_f( const idCmdArgs& args )
{
	int imageNum;

	if( tr.testVideo )
	{
		delete tr.testVideo;
		tr.testVideo = NULL;
	}
	tr.testImage = NULL;

	if( args.Argc() != 2 )
	{
		return;
	}

	if( idStr::IsNumeric( args.Argv( 1 ) ) )
	{
		imageNum = atoi( args.Argv( 1 ) );
		if( imageNum >= 0 && imageNum < globalImages->images.Num() )
		{
			tr.testImage = globalImages->images[imageNum];
		}
	}
	else
	{
		tr.testImage = globalImages->ImageFromFile( args.Argv( 1 ), TF_DEFAULT, TR_REPEAT, TD_DEFAULT );
	}
}

/*
=============
R_TestVideo_f

Plays the cinematic file in a testImage
=============
*/
void R_TestVideo_f( const idCmdArgs& args )
{
	if( tr.testVideo )
	{
		delete tr.testVideo;
		tr.testVideo = NULL;
	}
	tr.testImage = NULL;

	if( args.Argc() < 2 )
	{
		return;
	}

	tr.testImage = globalImages->ImageFromFile( "_scratch", TF_DEFAULT, TR_REPEAT, TD_DEFAULT );
	tr.testVideo = idCinematic::Alloc();
	// SRS - make sure we have a valid bink, ffmpeg, or RoQ video file, otherwise delete testVideo and return
	// SRS - no need to call ImageForTime() here, playback is handled within idRenderBackend::DBG_TestImage()
	if( !tr.testVideo->InitFromFile( args.Argv( 1 ), true, NULL ) )
	{
		delete tr.testVideo;
		tr.testVideo = NULL;
		tr.testImage = NULL;
		return;
	}

	// try to play the matching wav file
	idStr	wavString = args.Argv( ( args.Argc() == 2 ) ? 1 : 2 );
	wavString.StripFileExtension();
	wavString = wavString + ".wav";
	common->SW()->PlayShaderDirectly( wavString.c_str() );
}

/*
=============
R_DecalSelfTest_f

Prints the decal projection maths on fixed input; two runs must print the same.
=============
*/
static void R_DecalSelfTest_f( const idCmdArgs& args )
{
	idRenderModelDecal::SelfTest();
}

static int R_QsortSurfaceAreas( const void* a, const void* b )
{
	const idMaterial*	ea, *eb;
	int	ac, bc;

	ea = *( idMaterial** )a;
	if( !ea->EverReferenced() )
	{
		ac = 0;
	}
	else
	{
		ac = ea->GetSurfaceArea();
	}
	eb = *( idMaterial** )b;
	if( !eb->EverReferenced() )
	{
		bc = 0;
	}
	else
	{
		bc = eb->GetSurfaceArea();
	}

	if( ac < bc )
	{
		return -1;
	}
	if( ac > bc )
	{
		return 1;
	}

	return idStr::Icmp( ea->GetName(), eb->GetName() );
}


/*
===================
R_ReportSurfaceAreas_f

Prints a list of the materials sorted by surface area
===================
*/
#pragma warning( disable: 6385 ) // This is simply to get pass a false defect for /analyze -- if you can figure out a better way, please let Shawn know...
void R_ReportSurfaceAreas_f( const idCmdArgs& args )
{
	unsigned int		i;
	idMaterial**	list;

	const unsigned int count = declManager->GetNumDecls( DECL_MATERIAL );
	if( count == 0 )
	{
		return;
	}

	list = ( idMaterial** )_alloca( count * sizeof( *list ) );

	for( i = 0 ; i < count ; i++ )
	{
		list[i] = ( idMaterial* )declManager->DeclByIndex( DECL_MATERIAL, i, false );
	}

	qsort( list, count, sizeof( list[0] ), R_QsortSurfaceAreas );

	// skip over ones with 0 area
	for( i = 0 ; i < count ; i++ )
	{
		if( list[i]->GetSurfaceArea() > 0 )
		{
			break;
		}
	}

	for( ; i < count ; i++ )
	{
		// report size in "editor blocks"
		int	blocks = list[i]->GetSurfaceArea() / 4096.0;
		common->Printf( "%7i %s\n", blocks, list[i]->GetName() );
	}
}
#pragma warning( default: 6385 )


/*
==============================================================================

						SCREEN SHOTS

==============================================================================
*/

bool R_ReadPixelsRGB8( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, const char* fullname )
{
	nvrhi::TextureDesc desc = texture->getDesc();
	nvrhi::TextureHandle tempTexture;
	nvrhi::FramebufferHandle tempFramebuffer;

	nvrhi::CommandListHandle commandList = device->createCommandList();
	commandList->open();

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->beginTrackingTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
	}

	switch( desc.format )
	{
		case nvrhi::Format::RGBA8_UNORM:
		case nvrhi::Format::SRGBA8_UNORM:
			tempTexture = texture;
			break;
		default:
			desc.format = nvrhi::Format::SRGBA8_UNORM;
			desc.isRenderTarget = true;
			desc.initialState = nvrhi::ResourceStates::RenderTarget;
			desc.keepInitialState = true;

			tempTexture = device->createTexture( desc );
			tempFramebuffer = device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( tempTexture ) );

			pPasses->BlitTexture( commandList, tempFramebuffer, texture );
	}

	nvrhi::StagingTextureHandle stagingTexture = device->createStagingTexture( desc, nvrhi::CpuAccessMode::Read );
	commandList->copyTexture( stagingTexture, nvrhi::TextureSlice(), tempTexture, nvrhi::TextureSlice() );

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->setTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
		commandList->commitBarriers();
	}

	commandList->close();
	device->executeCommandList( commandList );

	size_t rowPitch = 0;
	void* pData = device->mapStagingTexture( stagingTexture, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );

	if( !pData )
	{
		return false;
	}

	uint32_t* newData = nullptr;

	if( rowPitch != desc.width * 4 )
	{
		newData = new uint32_t[desc.width * desc.height];

		for( uint32_t row = 0; row < desc.height; row++ )
		{
			memcpy( newData + row * desc.width, static_cast<char*>( pData ) + row * rowPitch, desc.width * sizeof( uint32_t ) );
		}

		pData = newData;
	}

	byte* data = static_cast<byte*>( pData );

#if 0
	// fill with red for debugging
	for( int i = 0; i < ( desc.width * desc.height ); i++ )
	{
		data[ i * 4 + 0 ] = 255;
		data[ i * 4 + 1 ] = 0;
		data[ i * 4 + 2 ] = 0;
	}
#endif

	// fix alpha
	for( uint32_t i = 0; i < ( desc.width * desc.height ); i++ )
	{
		data[ i * 4 + 3 ] = 0xff;
	}

	// SRS - Save screen shots to fs_savepath on macOS (i.e. don't save into an app bundle's basepath)
#if defined(__APPLE__)
	R_WritePNG( fullname, static_cast<byte*>( pData ), 4, desc.width, desc.height, "fs_savepath" );
#else
	R_WritePNG( fullname, static_cast<byte*>( pData ), 4, desc.width, desc.height, "fs_basepath" );
#endif

	if( newData )
	{
		delete[] newData;
		newData = nullptr;
	}

	device->unmapStagingTexture( stagingTexture );

	return true;
}

//puncho start - concurrency TB0/RA2-06: the readback's tail is chosen once, by its caller. R_MapConvertFilterRGB16F is
// today's tail and reads neither the bake nor the clock; R_MapConvertFilterRGB16FInBake adds the bake's timers and half
// table. The bodies below take the tail as a function, so an ordinary readback makes no test for a bake
typedef bool ( *readbackTail_t )( nvrhi::IDevice* device, nvrhi::IStagingTexture* stagingTexture, const nvrhi::TextureDesc& desc,
								  int picWidth, int picHeight, byte** pic, bakeContext_t* bake, uint64 waitStart );

static bool R_MapConvertFilterRGB16F( nvrhi::IDevice* device, nvrhi::IStagingTexture* stagingTexture,
									  const nvrhi::TextureDesc& desc, int picWidth, int picHeight, byte** pic, bakeContext_t*, uint64 );
static bool R_MapConvertFilterRGB16FInBake( nvrhi::IDevice* device, nvrhi::IStagingTexture* stagingTexture,
		const nvrhi::TextureDesc& desc, int picWidth, int picHeight, byte** pic, bakeContext_t* bake, uint64 waitStart );
//puncho end

static bool R_ReadPixelsRGB16FWith( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, byte** pic, int picWidth, int picHeight,
									readbackTail_t tail, bakeContext_t* bake, uint64 waitStart )
{
	nvrhi::TextureDesc desc = texture->getDesc();
	nvrhi::TextureHandle tempTexture;
	nvrhi::FramebufferHandle tempFramebuffer;

#if 0
	if( desc.width != picWidth || desc.height != picHeight )
	{
		return false;
	}
#endif

	nvrhi::CommandListHandle commandList = device->createCommandList();
	commandList->open();

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->beginTrackingTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
	}

	switch( desc.format )
	{
		case nvrhi::Format::RGBA16_FLOAT:
			tempTexture = texture;
			break;
		default:
			desc.format = nvrhi::Format::RGBA16_FLOAT;
			desc.isRenderTarget = true;
			desc.initialState = nvrhi::ResourceStates::RenderTarget;
			desc.keepInitialState = true;

			tempTexture = device->createTexture( desc );
			tempFramebuffer = device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( tempTexture ) );

			pPasses->BlitTexture( commandList, tempFramebuffer, texture );
	}

	nvrhi::StagingTextureHandle stagingTexture = device->createStagingTexture( desc, nvrhi::CpuAccessMode::Read );
	commandList->copyTexture( stagingTexture, nvrhi::TextureSlice(), tempTexture, nvrhi::TextureSlice() );

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->setTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
		commandList->commitBarriers();
	}

	commandList->close();
	device->executeCommandList( commandList );

	//puncho - concurrency TB0: the tail is R_MapConvertFilterRGB16F's, token for token; one copy keeps D13 in one place
	return tail( device, stagingTexture, desc, picWidth, picHeight, pic, bake, waitStart );
}

bool R_ReadPixelsRGB16F( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, byte** pic, int picWidth, int picHeight )
{
	return R_ReadPixelsRGB16FWith( device, pPasses, texture, textureState, pic, picWidth, picHeight, R_MapConvertFilterRGB16F, NULL, 0 );
}

//puncho - concurrency TB0: a bake's readback; its wait stage starts here
bool R_ReadPixelsRGB16FInBake( nvrhi::IDevice* device, CommonRenderPasses* pPasses, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, byte** pic, int picWidth, int picHeight, bakeContext_t* bake )
{
	const uint64 waitStart = Sys_Microseconds();
	return R_ReadPixelsRGB16FWith( device, pPasses, texture, textureState, pic, picWidth, picHeight, R_MapConvertFilterRGB16FInBake, bake, waitStart );
}

//puncho - concurrency D17 (GA-05): a half with all five exponent bits set is infinity or NaN; such a pixel becomes
// black, every other pixel stays as read. The test is on the bits, since F16toF32 turns both into finite values
static int R_BlackenNonFiniteRGB16F(uint16_t* rgb, uint32_t numPixels)
{
	int blackened = 0;

	for (uint32_t i = 0; i < numPixels; i++)
	{
		uint16_t* p = rgb + i * 3;

		if ((p[0] & 0x7C00) == 0x7C00 || (p[1] & 0x7C00) == 0x7C00 || (p[2] & 0x7C00) == 0x7C00)
		{
			p[0] = 0;
			p[1] = 0;
			p[2] = 0;
			blackened++;
		}
	}

	return blackened;
}

// shared tail of R_ReadPixelsRGB16F: today's code, D13 aside
static bool R_MapConvertFilterRGB16F(nvrhi::IDevice* device, nvrhi::IStagingTexture* stagingTexture,
	const nvrhi::TextureDesc& desc, int picWidth, int picHeight, byte** pic, bakeContext_t*, uint64)
{
	size_t rowPitch = 0;
	void* pData = device->mapStagingTexture(stagingTexture, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);

	if (!pData)
	{
		return false;
	}

	uint16_t* newData = nullptr;

	if (rowPitch != desc.width * 8)
	{
		//puncho - concurrency D13: four values a pixel, so a row is desc.width * 4 of them ( it allocated two and
		// stepped one; not taken at today's 256-wide RGBA16F rows )
		newData = new uint16_t[desc.width * desc.height * 4];

		for (uint32_t row = 0; row < desc.height; row++)
		{
			memcpy(newData + row * desc.width * 4, static_cast<char*>(pData) + row * rowPitch, desc.width * sizeof(uint16_t) * 4);
		}

		pData = newData;
	}

	int pix = picWidth * picHeight;
	const int bufferSize = pix * 3 * 2;

	void* floatRGB16F = R_StaticAlloc(bufferSize);
	*pic = (byte*)floatRGB16F;

	// copy from RGBA16F to RGB16F
	uint16_t* data = static_cast<uint16_t*>(pData);
	uint16_t* outData = static_cast<uint16_t*>(floatRGB16F);

	for (uint32_t i = 0; i < (desc.width * desc.height); i++)
	{
		outData[i * 3 + 0] = data[i * 4 + 0];
		outData[i * 3 + 1] = data[i * 4 + 1];
		outData[i * 3 + 2] = data[i * 4 + 2];
	}

	//puncho - concurrency D17 (GA-05): bright pixels are kept; only non-finite values are set to black, pixel by
	// pixel. The depth target passes through here too and is finite
	const int nonFinite = R_BlackenNonFiniteRGB16F(outData, desc.width * desc.height);

	if (newData)
	{
		delete[] newData;
		newData = nullptr;
	}

	device->unmapStagingTexture(stagingTexture);

	return (nonFinite == 0);
}

//puncho - concurrency TB0/TB1a: the same tail inside a bake ( bake is never NULL ): the wait stage runs from waitStart to
// the end of the map ( waitStart 0: the map is not timed as a wait ), the convert stage from there to the end, and the
// scan's count of non-finite pixels goes to bake->nonFinitePixels ( D17 )
static bool R_MapConvertFilterRGB16FInBake(nvrhi::IDevice* device, nvrhi::IStagingTexture* stagingTexture,
	const nvrhi::TextureDesc& desc, int picWidth, int picHeight, byte** pic, bakeContext_t* bake, uint64 waitStart)
{
	size_t rowPitch = 0;
	void* pData = device->mapStagingTexture(stagingTexture, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);

	if (!pData)
	{
		return false;
	}

	const uint64 convertStart = ( waitStart != 0 ) ? R_BakeStage(bake, BAKE_STAGE_READBACK_WAIT, waitStart) : Sys_Microseconds();

	uint16_t* newData = nullptr;

	if (rowPitch != desc.width * 8)
	{
		//puncho - concurrency D13: four values a pixel, so a row is desc.width * 4 of them ( it allocated two and
		// stepped one; not taken at today's 256-wide RGBA16F rows )
		newData = new uint16_t[desc.width * desc.height * 4];

		for (uint32_t row = 0; row < desc.height; row++)
		{
			memcpy(newData + row * desc.width * 4, static_cast<char*>(pData) + row * rowPitch, desc.width * sizeof(uint16_t) * 4);
		}

		pData = newData;
	}

	int pix = picWidth * picHeight;
	const int bufferSize = pix * 3 * 2;

	void* floatRGB16F = R_StaticAlloc(bufferSize);
	*pic = (byte*)floatRGB16F;

	// copy from RGBA16F to RGB16F
	uint16_t* data = static_cast<uint16_t*>(pData);
	uint16_t* outData = static_cast<uint16_t*>(floatRGB16F);

	for (uint32_t i = 0; i < (desc.width * desc.height); i++)
	{
		outData[i * 3 + 0] = data[i * 4 + 0];
		outData[i * 3 + 1] = data[i * 4 + 1];
		outData[i * 3 + 2] = data[i * 4 + 2];
	}

	//puncho - concurrency D17 (GA-05): bright pixels are kept; only non-finite values are set to black, pixel by
	// pixel. The depth target passes through here too and is finite
	const int nonFinite = R_BlackenNonFiniteRGB16F(outData, desc.width * desc.height);
	bake->nonFinitePixels += nonFinite;

	if (newData)
	{
		delete[] newData;
		newData = nullptr;
	}

	device->unmapStagingTexture(stagingTexture);

	R_BakeStage(bake, BAKE_STAGE_READBACK_CONVERT, convertStart);	//puncho - concurrency TB0

	return (nonFinite == 0);
}

//reads the envprobe COLOUR and DEPTH targets with one command list,
//puncho - concurrency RA2-06: the tail, the bake and the wait's start come from the entry point ( see readbackTail_t )
static bool R_ReadProbeColorAndDepthRGB16FWith(nvrhi::IDevice* device, CommonRenderPasses* pPasses,
	nvrhi::ITexture* colorTexture, nvrhi::ITexture* depthTexture,
	byte** colorPic, byte** depthPic, int picWidth, int picHeight,
	readbackTail_t tail, bakeContext_t* bake, uint64 waitStart)
{
	*colorPic = NULL;
	*depthPic = NULL;

	nvrhi::CommandListHandle commandList = device->createCommandList();
	commandList->open();

	//colour source (envprobeHDRImage: RGBA16F render target -> direct copy path)
	nvrhi::TextureDesc colorDesc = colorTexture->getDesc();
	nvrhi::TextureHandle colorTemp;
	nvrhi::FramebufferHandle colorFramebuffer;

	commandList->beginTrackingTextureState(colorTexture, nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::RenderTarget);

	switch (colorDesc.format)
	{
	case nvrhi::Format::RGBA16_FLOAT:
		colorTemp = colorTexture;
		break;
	default:
		colorDesc.format = nvrhi::Format::RGBA16_FLOAT;
		colorDesc.isRenderTarget = true;
		colorDesc.initialState = nvrhi::ResourceStates::RenderTarget;
		colorDesc.keepInitialState = true;

		colorTemp = device->createTexture(colorDesc);
		colorFramebuffer = device->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(colorTemp));

		pPasses->BlitTexture(commandList, colorFramebuffer, colorTexture);
	}

	nvrhi::StagingTextureHandle colorStaging = device->createStagingTexture(colorDesc, nvrhi::CpuAccessMode::Read);
	commandList->copyTexture(colorStaging, nvrhi::TextureSlice(), colorTemp, nvrhi::TextureSlice());

	commandList->setTextureState(colorTexture, nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::RenderTarget);
	commandList->commitBarriers();

	//depth source (envprobeDepthImage: depth format -> blit to RGBA16F, then copy) 
	nvrhi::TextureDesc depthDesc = depthTexture->getDesc();

	commandList->beginTrackingTextureState(depthTexture, nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::DepthWrite);

	depthDesc.format = nvrhi::Format::RGBA16_FLOAT;
	depthDesc.isRenderTarget = true;
	depthDesc.initialState = nvrhi::ResourceStates::RenderTarget;
	depthDesc.keepInitialState = true;

	nvrhi::TextureHandle depthTemp = device->createTexture(depthDesc);
	nvrhi::FramebufferHandle depthFramebuffer = device->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(depthTemp));

	pPasses->BlitTexture(commandList, depthFramebuffer, depthTexture);

	nvrhi::StagingTextureHandle depthStaging = device->createStagingTexture(depthDesc, nvrhi::CpuAccessMode::Read);
	commandList->copyTexture(depthStaging, nvrhi::TextureSlice(), depthTemp, nvrhi::TextureSlice());

	commandList->setTextureState(depthTexture, nvrhi::TextureSubresourceSet(0, 1, 0, 1), nvrhi::ResourceStates::DepthWrite);
	commandList->commitBarriers();

	commandList->close();
	device->executeCommandList(commandList);

	bool colorOK = tail(device, colorStaging, colorDesc, picWidth, picHeight, colorPic, bake, waitStart);	// waits for the GPU
	bool depthOK = tail(device, depthStaging, depthDesc, picWidth, picHeight, depthPic, bake, 0);			// returns immediately
	(void)colorOK;																								// colour corruption is already zeroed in-buffer

	return depthOK;
}

bool R_ReadProbeColorAndDepthRGB16F(nvrhi::IDevice* device, CommonRenderPasses* pPasses,
	nvrhi::ITexture* colorTexture, nvrhi::ITexture* depthTexture,
	byte** colorPic, byte** depthPic, int picWidth, int picHeight)
{
	return R_ReadProbeColorAndDepthRGB16FWith(device, pPasses, colorTexture, depthTexture, colorPic, depthPic, picWidth, picHeight, R_MapConvertFilterRGB16F, NULL, 0);
}

//puncho - concurrency TB0: a bake's readback; its wait stage starts here
bool R_ReadProbeColorAndDepthRGB16FInBake(nvrhi::IDevice* device, CommonRenderPasses* pPasses,
	nvrhi::ITexture* colorTexture, nvrhi::ITexture* depthTexture,
	byte** colorPic, byte** depthPic, int picWidth, int picHeight, bakeContext_t* bake)
{
	const uint64 waitStart = Sys_Microseconds();
	return R_ReadProbeColorAndDepthRGB16FWith(device, pPasses, colorTexture, depthTexture, colorPic, depthPic, picWidth, picHeight, R_MapConvertFilterRGB16FInBake, bake, waitStart);
}

/*
==================
R_BakeBegin, R_BakeRestoreCaptureSwitches, R_BakeStage, R_BakeEnd

//puncho - concurrency TB0/TB1a: the context of one bake command ( bakeLightGrids, bakeEnvironmentProbes ), on the
bake's thread. A file-scope instance, not the command's stack, so that a bake an error ended leaves tr.bake pointing
at live memory. R_BakeEnd is its one cleanup ( RA2-01, RA2-02, RA2-04 ): the command calls it when it ends,
R_BakeEndAfterError when an error unwound the command, idRenderSystemLocal::Shutdown before the device goes, and
R_BakeBegin before a new bake if anything of an old one is still there.
==================
*/
static const char* bakeStageNames[BAKE_STAGE_COUNT] =
{
	"setup",
	"frontend",
	"closeout",
	"backend",
	"readback_wait",
	"readback_convert",
	"progress",
	"job_wait",
	"assemble_write",
	"reload",
	// ---- TRACK J ( WP-J34 ) ----
	"gpu_upload",
	"gpu_blur",
	"gpu_readback",
	"encode_jobs",
	"second_drawing",
	// ---- END TRACK J ----
};

// ---- TRACK J ( WP-J34 ): RenderWorld_envprobes.cpp: the GPU blur's objects, the encode jobs, the second drawing's faces ----
void R_EnvprobeBakeRelease( bool print );
// ---- END TRACK J ----

static bakeContext_t bakeContext;

// ---- TRACK J ( bake prep, the owner's ruling 12 of 2026-12-03: "Sound-driven lights: bake them at a fixed level" ): the
// level every `sound` expression takes in a bake's captures and rays ( Material.cpp, materialBakeSoundLevel ); a player's
// view keeps the sound system's amplitude. THE LEVEL IS NOT RULED: the default is lane J's proposal ( lanes/j/prep/NOTES.md ).
// Step 5: the screen passes counted in a bake's capture views ( RenderBackend.cpp ), printed by R_BakeEnd ----
idCVar r_bakeSoundLevel( "r_bakeSoundLevel", "0.5", CVAR_RENDERER | CVAR_FLOAT, "the level ( 0 to 1 ) every sound-driven light and surface takes in a bake's captures and rays; a player's view is not touched ( 0 = black, as rig bakes with no sound were )", 0.0f, 1.0f );
extern float materialBakeSoundLevel;
void R_BakeScreenPasses( bool print );		// RenderBackend.cpp: prints the counts ( print ), then clears them

float R_BakeSoundLevel()
{
	const float level = r_bakeSoundLevel.GetFloat();
	return ( level >= 0.0f ) ? Min( level, 1.0f ) : 0.0f;		// a NaN is 0 ( Neon's review, a note )
}
// ---- END TRACK J ----

// TB3a: one staging texture for each cube face, made by the first copy of a bake from the capture target's own
// description ( as R_ReadPixelsRGB16F makes one a call ) and released by R_BakeEnd; handles, so not in bakeContext_t
static nvrhi::StagingTextureHandle	bakeFaceStaging[6];
static nvrhi::TextureDesc			bakeFaceDesc;
static nvrhi::EventQueryHandle		bakeFaceQuery;		// RA2-05: set after the sixth face's copy

bakeContext_t* R_BakeBegin( bool exactHalf )
{
	if( tr.bake != NULL )
	{
		R_BakeEnd( false );
	}

	bakeContext_t* bake = &bakeContext;
	memset( bake, 0, sizeof( *bake ) );
	bake->startMicroSec = Sys_Microseconds();

	extern idCVar r_useParallelAddModels;
	extern idCVar r_useParallelAddShadows;
	extern idCVar r_useParallelAddLights;

	bake->oldJitter = r_shadowMapRandomizeJitter.GetInteger();
	bake->oldScissor = r_useScissor.GetInteger();
	bake->oldAddModels = r_useParallelAddModels.GetInteger();
	bake->oldAddShadows = r_useParallelAddShadows.GetInteger();
	bake->oldAddLights = r_useParallelAddLights.GetInteger();
	bake->oldSwapInterval = r_swapInterval.GetInteger();
	bake->oldTakingEnvprobe = tr.takingEnvprobe;
	// ---- TRACK J ( WP-J28 ) ----
	bake->bounceGain = 1.0f;
	// ---- END TRACK J ----

	// RB3-01: the context is published before anything is changed or allocated, so that from here on an error finds
	// every saved value and every allocation in it ( R_BakeEndAfterError, or the next R_BakeBegin )
	tr.bake = bake;

	// ---- TRACK J ( bake prep, ruling 12 ): sound-driven lights and surfaces at the bake's fixed level until R_BakeEnd;
	// step 5's counts from 0 ----
	materialBakeSoundLevel = R_BakeSoundLevel();
	R_BakeScreenPasses( false );
	// ---- END TRACK J ----

	// RB3-04: r_clear is a string of any length ( 'r g b' ), kept whole in storage the context owns
	const char* clearString = r_clear.GetString();
	const size_t clearBytes = strlen( clearString ) + 1;
	bake->oldClear = ( char* )Mem_Alloc( clearBytes, TAG_RENDER );
	if( bake->oldClear == NULL )
	{
		common->Error( "R_BakeBegin: out of memory for r_clear" );
	}
	memcpy( bake->oldClear, clearString, clearBytes );

	// the owner's decision ( concurrency plan, decision 2 ): a bake's shadows take no random jitter
	r_shadowMapRandomizeJitter.SetBool( false );

	if( !exactHalf )
	{
		// every pattern from F16toF32 itself, so each entry is the value the conversion it replaces returns
		bake->halfToFloat = ( float* )Mem_Alloc( 65536 * sizeof( float ), TAG_RENDER );
		if( bake->halfToFloat == NULL )
		{
			common->Error( "R_BakeBegin: out of memory for the half table" );
		}
		for( int h = 0; h < 65536; h++ )
		{
			bake->halfToFloat[h] = F16toF32( ( halfFloat_t )h );
		}
	}

	return bake;
}

// the capture's switches as they were before the bake ( it used to set them to true )
void R_BakeRestoreCaptureSwitches( const bakeContext_t* bake )
{
	extern idCVar r_useParallelAddModels;
	extern idCVar r_useParallelAddShadows;
	extern idCVar r_useParallelAddLights;

	r_useScissor.SetInteger( bake->oldScissor );
	r_useParallelAddModels.SetInteger( bake->oldAddModels );
	r_useParallelAddShadows.SetInteger( bake->oldAddShadows );
	r_useParallelAddLights.SetInteger( bake->oldAddLights );
}

uint64 R_BakeStage( bakeContext_t* bake, bakeStage_t stage, uint64 since )
{
	const uint64 now = Sys_Microseconds();
	bake->stats.us[stage] += now - since;
	return now;
}

// the copy half of R_ReadPixelsRGB16F's RGBA16F path, the same calls, into the bake's staging texture for this face
void R_CopyCaptureFaceRGB16F( nvrhi::IDevice* device, nvrhi::ITexture* texture, nvrhi::ResourceStates textureState, int face )
{
	assert( tr.bake != NULL && face >= 0 && face < 6 );
	assert( texture->getDesc().format == nvrhi::Format::RGBA16_FLOAT );

	const uint64 waitStart = Sys_Microseconds();

	if( !bakeFaceStaging[face] )
	{
		bakeFaceDesc = texture->getDesc();
		bakeFaceStaging[face] = device->createStagingTexture( bakeFaceDesc, nvrhi::CpuAccessMode::Read );
	}

	nvrhi::CommandListHandle commandList = device->createCommandList();
	commandList->open();

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->beginTrackingTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
	}

	commandList->copyTexture( bakeFaceStaging[face], nvrhi::TextureSlice(), texture, nvrhi::TextureSlice() );

	if( textureState != nvrhi::ResourceStates::Unknown )
	{
		commandList->setTextureState( texture, nvrhi::TextureSubresourceSet( 0, 1, 0, 1 ), textureState );
		commandList->commitBarriers();
	}

	commandList->close();
	device->executeCommandList( commandList );

	// RA2-05: the queue runs the six copies in order, so this query is reached when all six are done
	if( face == 5 )
	{
		if( !bakeFaceQuery )
		{
			bakeFaceQuery = device->createEventQuery();
		}
		device->resetEventQuery( bakeFaceQuery );
		device->setEventQuery( bakeFaceQuery, nvrhi::CommandQueue::Graphics );
	}

	R_BakeStage( tr.bake, BAKE_STAGE_READBACK_WAIT, waitStart );
}

// the map half: one wait for the six copies ( RA2-05 ), then R_ReadPixelsRGB16F's own tail for each face in order;
// each map's own wait finds its copy done
void R_MapCaptureFacesRGB16F( nvrhi::IDevice* device, byte* pics[6], int picWidth, int picHeight )
{
	bakeContext_t* bake = tr.bake;
	assert( bake != NULL );

	const uint64 waitStart = Sys_Microseconds();
	if( bakeFaceQuery )
	{
		device->waitEventQuery( bakeFaceQuery );
	}
	R_BakeStage( bake, BAKE_STAGE_READBACK_WAIT, waitStart );

	for( int face = 0; face < 6; face++ )
	{
		pics[face] = NULL;
		if( bakeFaceStaging[face] )
		{
			R_MapConvertFilterRGB16FInBake( device, bakeFaceStaging[face], bakeFaceDesc, picWidth, picHeight, &pics[face], bake, 0 );
		}
	}
}

// ---- TRACK J ( WP-J33 ): RenderWorld_lightgrid_rays.h ----
void R_RayBakeRelease( bool print );
// ---- END TRACK J ----

void R_BakeEnd( bool printStages )
{
	bakeContext_t* bake = tr.bake;
	if( bake == NULL )
	{
		return;
	}

	// RA2-01: quiet both lists before anything they read is freed. A submitted list is waited for; a list with jobs
	// added and never submitted ( an error between AddJob and Submit ) is submitted first, because Wait returns at once
	// from a list that was never submitted and leaves its jobs in it. Those jobs then run against the faces, outputs and
	// tables that are all still alive here, and Wait empties the list. Submitting an empty list and waiting is a no-op
	idParallelJobList* bakeLists[2] = { tr.envprobeJobList, tr.envprobeJobList2 };
	for( int i = 0; i < 2; i++ )
	{
		if( bakeLists[i] == NULL )
		{
			continue;
		}
		if( !bakeLists[i]->IsSubmitted() )
		{
			bakeLists[i]->Submit( NULL, JOBLIST_PARALLELISM_MAX_CORES );
		}
		//puncho - L-D1 (E-R4-4; Opus reviewer A of the R4.3 follow-up): R_BakeEnd runs from Frame's catch and at shutdown, where an
		// error a job kept must not be raised: Wait would raise it
		bakeLists[i]->WaitAndDropError();
	}

	// RA2-01: every job, face and output a bake left; empty after a bake that ended normally
	R_FreeLightGridJobs();
	R_FreeEnvprobeJobs();
	// ---- TRACK J ( WP-J34 ): on every way out of a bake; printed after an error too ----
	R_EnvprobeBakeRelease( true );
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J29, Carbon's review of the fixes 5 ): every live light-set atlas given back ( a probe bake made them in the
	// full form ); the next view makes them in the play's form ----
	{
		// the GPU done with every list first: a probe bake's last frames, or a list an error left, may still sample them
		// ( Neon's read of the fixes 2; a bake's end is rare, the wait costs nothing that matters )
		if( deviceManager != NULL && deviceManager->GetDevice() != NULL )
		{
			deviceManager->GetDevice()->waitForIdle();
		}
		extern void R_LightSetsBakeEnd();
		R_LightSetsBakeEnd();
	}
	// ---- END TRACK J ----
	for( int j = 0; j < 6; j++ )
	{
		if( bake->probeFaces[j] != NULL )
		{
			Mem_Free( bake->probeFaces[j] );
		}
		if( bake->probeDepth[j] != NULL )
		{
			R_StaticFree( bake->probeDepth[j] );
		}
	}
	for( int i = 0; i < 6 * 16; i++ )
	{
		if( bake->finalMips[i] != NULL )
		{
			R_StaticFree( bake->finalMips[i] );	// RB3-03
		}
	}

	// RA2-04: every setting the bake changed; R_BakeBegin saved them all before it changed one ( RB3-01 )
	R_BakeRestoreCaptureSwitches( bake );
	r_shadowMapRandomizeJitter.SetInteger( bake->oldJitter );
	r_swapInterval.SetInteger( bake->oldSwapInterval );
	if( bake->oldClear != NULL )
	{
		r_clear.SetString( bake->oldClear );	// RB3-04: the whole string
		Mem_Free( bake->oldClear );
	}
	tr.takingEnvprobe = bake->oldTakingEnvprobe;
	// ---- TRACK J ( bake prep, ruling 12 ): the sound system's amplitude again; step 5's counts, printed with the stages ----
	materialBakeSoundLevel = -1.0f;
	R_BakeScreenPasses( printStages );
	// ---- END TRACK J ----

	if( printStages )
	{
		// "other" is the command's time no stage holds; with it the lines add up to "total"
		const uint64 total = Sys_Microseconds() - bake->startMicroSec;
		uint64 staged = 0;
		for( int i = 0; i < BAKE_STAGE_COUNT; i++ )
		{
			common->Printf( "bake phase %s %.1f\n", bakeStageNames[i], bake->stats.us[i] * 0.001 );
			staged += bake->stats.us[i];
		}
		common->Printf( "bake phase other %.1f\n", ( total > staged ) ? ( total - staged ) * 0.001 : 0.0 );
		common->Printf( "bake phase total %.1f\n", total * 0.001 );
		common->Printf( "bake nonfinite pixels %d\n", bake->nonFinitePixels );	//puncho - concurrency D17 (GA-05)
	}

	if( bake->halfToFloat != NULL )
	{
		Mem_Free( bake->halfToFloat );
	}
	if( bake->ggxH != NULL )
	{
		Mem_Free( bake->ggxH );
	}
	if( bake->shTable != NULL )
	{
		Mem_Free( bake->shTable );
	}
	// ---- TRACK J ( WP-J7 ) ----
	if( bake->cosineTable != NULL )
	{
		if( bake->cosineTable->samples != NULL )
		{
			Mem_Free( bake->cosineTable->samples );
			bake->cosineTable->samples = NULL;
		}
		Mem_Free( bake->cosineTable );
		bake->cosineTable = NULL;
	}
	// ---- END TRACK J ----
	for( int face = 0; face < 6; face++ )
	{
		bakeFaceStaging[face] = nullptr;	// TB3a; NVRHI keeps it until the GPU is done with it
	}
	bakeFaceQuery = nullptr;
	// ---- TRACK J ( WP-J33 ): the ray source's scene, programs and buffers, on every way out of a bake ----
	R_RayBakeRelease( true );		// printed after an error too: what an aborted bake gave back
	// ---- END TRACK J ----
	memset( bake, 0, sizeof( *bake ) );

	tr.bake = NULL;
}

// RA2-04: idCommonLocal::Frame's catch, after an error unwound a command; nothing to do unless a bake was running
void R_BakeEndAfterError()
{
	materialBakeSoundLevel = -1.0f;		// TRACK J ( bake prep, Neon's review A2 ): whatever unwound, the sound system's amplitude again
	if( tr.bake != NULL )
	{
		common->Warning( "a bake was ended by an error; its settings are restored and what it held is freed" );
		R_BakeEnd( false );
	}
}
//puncho end

/*
==================
TakeScreenshot

Move to tr_imagefiles.c...

If ref == NULL, common->UpdateScreen will be used
==================
*/
void idRenderSystemLocal::TakeScreenshot( int widthIgnored, int heightIgnored, const char* fileName, renderView_t* ref )
{
	takingScreenshot = true;

	// make sure the game / draw thread has completed
	commonLocal.WaitGameThread();

	// discard anything currently on the list
	tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	// SRS - Update finishSyncTime so frame-over-frame timers display correctly for screenshots
	commonLocal.frameTiming.finishSyncTime = Sys_Microseconds();

	if( ref )
	{
		// ref is only used by envShot, Event_camShot, etc to grab screenshots of things in the world,
		// so this omits the hud and other effects
		tr.primaryWorld->RenderScene( ref );
	}
	else
	{
		// build all the draw commands without running a new game tic
		commonLocal.Draw();
	}
	// this should exit right after vsync, with the GPU idle and ready to draw
	const emptyCommand_t* cmd = tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	// get the GPU busy with new commands
	tr.RenderCommandBuffers( cmd );

	// discard anything currently on the list (this triggers SwapBuffers)
	tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	R_ReadPixelsRGB8( deviceManager->GetDevice(), &backEnd.GetCommonPasses(), globalImages->ldrImage->GetTextureHandle() , nvrhi::ResourceStates::RenderTarget, fileName );

	// discard anything currently on the list
	tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	takingScreenshot = false;
}

// RB: TODO FINISH or REMOVE
byte* idRenderSystemLocal::CaptureRenderToBuffer( int width, int height, renderView_t* ref )
{
	byte*		buffer;

	takingScreenshot = true;

	int pix = width * height;
	//const int bufferSize = pix * 3 * 2;

	// HDR only for now
	//if( exten == EXR )
	{
		buffer = ( byte* )R_StaticAlloc( pix * 3 * 2 );
	}
	//else if( exten == PNG )
	//{
	//	buffer = ( byte* )R_StaticAlloc( pix * 3 );
	//}

	//R_ReadTiledPixels( width, height, buffer, ref );

	takingScreenshot = false;

	return buffer;
}

/*
==================
R_ScreenshotFilename

Returns a filename with digits appended
if we have saved a previous screenshot, don't scan
from the beginning, because recording demo avis can involve
thousands of shots
==================
*/
void R_ScreenshotFilename( int& lastNumber, const char* base, idStr& fileName )
{
	bool restrict = cvarSystem->GetCVarBool( "fs_restrict" );
	cvarSystem->SetCVarBool( "fs_restrict", false );

	lastNumber++;
	if( lastNumber > 99999 )
	{
		lastNumber = 99999;
	}
	for( ; lastNumber < 99999 ; lastNumber++ )
	{

		// RB: added date to screenshot name
#if 0
		int	frac = lastNumber;
		int	a, b, c, d, e;

		a = frac / 10000;
		frac -= a * 10000;
		b = frac / 1000;
		frac -= b * 1000;
		c = frac / 100;
		frac -= c * 100;
		d = frac / 10;
		frac -= d * 10;
		e = frac;

		sprintf( fileName, "%s%i%i%i%i%i.png", base, a, b, c, d, e );
#else
		time_t aclock;
		time( &aclock );
		struct tm* t = localtime( &aclock );

		sprintf( fileName, "%s%s-%04d%02d%02d-%02d%02d%02d-%03d.png", base, "rbdoom-3-bfg",
				 1900 + t->tm_year, 1 + t->tm_mon, t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec, lastNumber );
#endif
		// RB end
		if( lastNumber == 99999 )
		{
			break;
		}
		int len = fileSystem->ReadFile( fileName, NULL, NULL );
		if( len <= 0 )
		{
			break;
		}
		// check again...
	}
	cvarSystem->SetCVarBool( "fs_restrict", restrict );
}

/*
==================
R_BlendedScreenShot

screenshot
screenshot [filename]
screenshot [width] [height]
==================
*/
void R_ScreenShot_f( const idCmdArgs& args )
{
	static int lastNumber = 0;
	idStr checkname;

	int width = renderSystem->GetWidth();
	int height = renderSystem->GetHeight();
	int	blends = 0;

	switch( args.Argc() )
	{
		case 1:
			width = renderSystem->GetWidth();
			height = renderSystem->GetHeight();
			blends = 1;
			R_ScreenshotFilename( lastNumber, "screenshots/", checkname );
			break;

		case 2:
			width = renderSystem->GetWidth();
			height = renderSystem->GetHeight();
			blends = 1;
			checkname = args.Argv( 1 );
			break;

		case 3:
			width = atoi( args.Argv( 1 ) );
			height = atoi( args.Argv( 2 ) );
			common->Printf( "screenshot: custom dimensions (%d x %d) are not supported; use 'screenshot' or 'screenshot <filename>' to capture at the window resolution (%d x %d).\n",
							width, height, renderSystem->GetWidth(), renderSystem->GetHeight() );
			return;

		default:
			common->Printf( "usage: screenshot\n       screenshot <filename>\n       screenshot <width> <height>" );
			return;
	}

	// put the console away
	console->Close();

	tr.TakeScreenshot( width, height, checkname, NULL );

	common->Printf( "Wrote %s\n", checkname.c_str() );
}

// ---- TRACK J ( WP-J35 ): screenshotHDR <file.exr> : the main view's scene colour in linear HDR, before TAA, the supersample
// shrink, the bloom and the tone pass ( the copy in RenderBackend.cpp, R_HDRShotCopy ), as a half-float RGB EXR at the render
// size, under fs_basepath. The same frame's tonemapped picture is written beside it as <file>.ldr.png ( TakeScreenshot's
// flow draws the frame ). Non-finite pixels are written black and counted ( the readback's rule ) ----
void R_HDRShotRequest( bool want );
nvrhi::ITexture* R_HDRShotTexture();

static void R_ScreenShotHDR_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "usage: screenshotHDR <file.exr>\n" );
		return;
	}
	idStr name = args.Argv( 1 );
	name.DefaultFileExtension( ".exr" );
	idStr ldrName = name;
	ldrName.StripFileExtension();
	ldrName += ".ldr.png";

	if( !tr.IsInitialized() || deviceManager == NULL )
	{
		common->Printf( "screenshotHDR: the renderer is not running\n" );
		return;
	}

	// every way out of this command, an error's unwinding included ( common->Error throws ), releases the request, the copy's
	// texture and the read-back picture ( review stages 1 and 2 )
	struct hdrShotScope_t
	{
		byte* pic = NULL;
		~hdrShotScope_t()
		{
			R_HDRShotRequest( false );
			if( pic != NULL )
			{
				R_StaticFree( pic );
			}
		}
	} scope;

	console->Close();
	R_HDRShotRequest( true );
	tr.TakeScreenshot( renderSystem->GetWidth(), renderSystem->GetHeight(), ldrName, NULL );

	nvrhi::ITexture* shot = R_HDRShotTexture();
	if( shot == NULL )
	{
		common->Warning( "screenshotHDR: no main 3D view drew in the frame: no EXR written ( %s may be )", ldrName.c_str() );
		return;
	}
	const nvrhi::TextureDesc& desc = shot->getDesc();
	byte*& pic = scope.pic;
	const bool finite = R_ReadPixelsRGB16F( deviceManager->GetDevice(), &backEnd.GetCommonPasses(), shot, nvrhi::ResourceStates::Unknown, &pic, desc.width, desc.height );
	const int width = desc.width, height = desc.height;
	R_HDRShotRequest( false );		// the texture is not needed for the write ( the scope releases it too )
	if( pic != NULL )
	{
		R_WriteEXR( name, pic, 3, width, height, "fs_basepath" );
		R_StaticFree( pic );
		pic = NULL;
		common->Printf( "screenshotHDR: wrote %s ( %d x %d )%s\n", name.c_str(), width, height, finite ? "" : ", NON-FINITE pixels written black" );
	}
	else
	{
		common->Warning( "screenshotHDR: the readback failed: nothing written" );
	}
}
// ---- END TRACK J ----



/*
==================
R_EnvShot_f

envshot <basename>

Saves out env/<basename>_ft.tga, etc

RB: This is outdated and probably a relict from Rage. It could be updated to dump panorama images for tools like Blender or Substance Painter
==================
*/
void R_EnvShot_f( const idCmdArgs& args )
{
	idStr		fullname;
	const char*	baseName;
	int			i;
	idMat3		axis[6], oldAxis;
	renderView_t	ref;
	viewDef_t	primary;
	int			blends;
	const char*  extension;
	int			size;
	int         res_w, res_h, old_fov_x, old_fov_y;

	res_w = renderSystem->GetWidth();
	res_h = renderSystem->GetHeight();

	if( args.Argc() != 2 && args.Argc() != 3 && args.Argc() != 4 )
	{
		common->Printf( "USAGE: envshot <basename> [size] [blends]\n" );
		return;
	}
	baseName = args.Argv( 1 );

	blends = 1;
	if( args.Argc() == 4 )
	{
		size = atoi( args.Argv( 2 ) );
		blends = atoi( args.Argv( 3 ) );
	}
	else if( args.Argc() == 3 )
	{
		size = atoi( args.Argv( 2 ) );
		blends = 1;
	}
	else
	{
		size = 256;
		blends = 1;
	}

	if( !tr.primaryView )
	{
		common->Printf( "No primary view.\n" );
		return;
	}

	primary = *tr.primaryView;

	memset( &axis, 0, sizeof( axis ) );

	// +X
	axis[0][0][0] = 1;
	axis[0][1][2] = 1;
	axis[0][2][1] = 1;

	// -X
	axis[1][0][0] = -1;
	axis[1][1][2] = -1;
	axis[1][2][1] = 1;

	// +Y
	axis[2][0][1] = 1;
	axis[2][1][0] = -1;
	axis[2][2][2] = -1;

	// -Y
	axis[3][0][1] = -1;
	axis[3][1][0] = -1;
	axis[3][2][2] = 1;

	// +Z
	axis[4][0][2] = 1;
	axis[4][1][0] = -1;
	axis[4][2][1] = 1;

	// -Z
	axis[5][0][2] = -1;
	axis[5][1][0] = 1;
	axis[5][2][1] = 1;

	// let's get the game window to a "size" resolution
	if( ( res_w != size ) || ( res_h != size ) )
	{
		cvarSystem->SetCVarInteger( "r_windowWidth", size );
		cvarSystem->SetCVarInteger( "r_windowHeight", size );
		R_SetNewMode( false ); // the same as "vid_restart"
	} // FIXME that's a hack!!

	// so we return to that axis and fov after the fact.
	oldAxis = primary.renderView.viewaxis;
	old_fov_x = primary.renderView.fov_x;
	old_fov_y = primary.renderView.fov_y;

	for( i = 0 ; i < 6 ; i++ )
	{
		ref = primary.renderView;
		ref.rdflags &= ~RDF_MAINVIEW;	// a capture face is never the main view: it must not store previous-frame state

		extension = envDirection[ i ];

		ref.fov_x = ref.fov_y = 90;
		ref.viewaxis = axis[i];
		fullname.Format( "env/%s%s", baseName, extension );

		tr.TakeScreenshot( size, size, fullname, &ref );
	}

	// restore the original resolution, axis and fov
	ref.viewaxis = oldAxis;
	ref.fov_x = old_fov_x;
	ref.fov_y = old_fov_y;
	cvarSystem->SetCVarInteger( "r_windowWidth", res_w );
	cvarSystem->SetCVarInteger( "r_windowHeight", res_h );
	R_SetNewMode( false ); // the same as "vid_restart"

	common->Printf( "Wrote a env set with the name %s\n", baseName );
}

//============================================================================

void R_TransformCubemap( const char* orgDirection[6], const char* orgDir, const char* destDirection[6], const char* destDir, const char* baseName )
{
	idStr fullname;
	int			i;
	bool        errorInOriginalImages = false;
	byte*		buffers[6];
	int			width = 0, height = 0;

	for( i = 0 ; i < 6 ; i++ )
	{
		// read every image images
		fullname.Format( "%s/%s%s.tga", orgDir, baseName, orgDirection[i] );
		common->Printf( "loading %s\n", fullname.c_str() );
		const bool captureToImage = false;
		common->UpdateScreen( captureToImage );
		R_LoadImage( fullname, &buffers[i], &width, &height, NULL, true, NULL );

		//check if the buffer is troublesome
		if( !buffers[i] )
		{
			common->Printf( "failed.\n" );
			errorInOriginalImages = true;
		}
		else if( width != height )
		{
			common->Printf( "wrong size pal!\n\n\nget your shit together and set the size according to your images!\n\n\ninept programmers are inept!\n" );
			errorInOriginalImages = true; // yeah, but don't just choke on a joke!
		}
		else
		{
			errorInOriginalImages = false;
		}

		if( errorInOriginalImages )
		{
			errorInOriginalImages = false;
			for( i-- ; i >= 0 ; i-- )
			{
				Mem_Free( buffers[i] ); // clean up every buffer from this stage down
			}

			return;
		}

		// apply rotations and flips
		R_ApplyCubeMapTransforms( i, buffers[i], width );

		//save the images with the appropiate skybox naming convention
		fullname.Format( "%s/%s/%s%s.tga", destDir, baseName, baseName, destDirection[i] );
		common->Printf( "writing %s\n", fullname.c_str() );
		common->UpdateScreen( false );
		R_WriteTGA( fullname, buffers[i], width, width, false, "fs_basepath" );
	}

	for( i = 0 ; i < 6 ; i++ )
	{
		if( buffers[i] )
		{
			Mem_Free( buffers[i] );
		}
	}
}

/*
==================
R_TransformEnvToSkybox_f

R_TransformEnvToSkybox_f <basename>

transforms env textures (of the type px, py, pz, nx, ny, nz)
to skybox textures ( forward, back, left, right, up, down)
==================
*/
void R_TransformEnvToSkybox_f( const idCmdArgs& args )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "USAGE: envToSky <basename>\n" );
		return;
	}

	R_TransformCubemap( envDirection, "env", skyDirection, "skybox", args.Argv( 1 ) );
}

/*
==================
R_TransformSkyboxToEnv_f

R_TransformSkyboxToEnv_f <basename>

transforms skybox textures ( forward, back, left, right, up, down)
to env textures (of the type px, py, pz, nx, ny, nz)
==================
*/

void R_TransformSkyboxToEnv_f( const idCmdArgs& args )
{

	if( args.Argc() != 2 )
	{
		common->Printf( "USAGE: skyToEnv <basename>\n" );
		return;
	}

	R_TransformCubemap( skyDirection, "skybox", envDirection, "env", args.Argv( 1 ) );
}

//============================================================================


/*
===============
R_SetColorMappings
===============
*/
void R_SetColorMappings()
{
	float b = r_brightness.GetFloat();
	float invg = 1.0f / r_gamma.GetFloat();

	float j = 0.0f;
	for( int i = 0; i < 256; i++, j += b )
	{
		int inf = idMath::Ftoi( 0xffff * pow( j / 255.0f, invg ) + 0.5f );
		tr.gammaTable[i] = idMath::ClampInt( 0, 0xFFFF, inf );
	}
// SRS - Generalized Vulkan SDL platform
#if defined( VULKAN_USE_PLATFORM_SDL )
	VKimp_SetGamma( tr.gammaTable, tr.gammaTable, tr.gammaTable );
#else
	GLimp_SetGamma( tr.gammaTable, tr.gammaTable, tr.gammaTable );
#endif
}

/*
================
GfxInfo_f
================
*/
void GfxInfo_f( const idCmdArgs& args )
{
	common->Printf( "CPU: %s\n", Sys_GetProcessorString() );

	const char* fsstrings[] =
	{
		"windowed",
		"fullscreen"
	};

	common->Printf( "Graphics API: %s\n", deviceManager->GetDevice()->getGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 ? "DirectX 12 " : "Vulkan" );
	common->Printf( "Render Device: %s\n", deviceManager->GetRendererString() );

	// print all the display adapters, monitors, and video modes
	//void DumpAllDisplayDevices();
	//DumpAllDisplayDevices();

	//common->Printf( "\nPIXELFORMAT: color(%d-bits) Z(%d-bit) stencil(%d-bits)\n", glConfig.colorBits, glConfig.depthBits, glConfig.stencilBits );
	common->Printf( "MODE: %d, %d x %d %s hz:", r_vidMode.GetInteger(), renderSystem->GetWidth(), renderSystem->GetHeight(), fsstrings[r_fullscreen.GetBool()] );
	if( glConfig.displayFrequency )
	{
		common->Printf( "%d\n", glConfig.displayFrequency );
	}
	else
	{
		common->Printf( "N/A\n" );
	}

	common->Printf( "-------\n" );

	if( r_swapInterval.GetInteger() )
	{
		common->Printf( "Forcing swapInterval %i\n", r_swapInterval.GetInteger() );
	}
	else
	{
		common->Printf( "swapInterval not forced\n" );
	}

	//idLib::Printf( "%i multisamples\n", glConfig.multisamples );

	common->Printf( "%5.1f cm screen width (%4.1f\" diagonal)\n",
					glConfig.physicalScreenWidthInCentimeters, glConfig.physicalScreenWidthInCentimeters / 2.54f
					* sqrt( ( float )( 16 * 16 + 9 * 9 ) ) / 16.0f );
	extern idCVar r_forceScreenWidthCentimeters;
	if( r_forceScreenWidthCentimeters.GetFloat() )
	{
		common->Printf( "screen size manually forced to %5.1f cm width (%4.1f\" diagonal)\n",
						renderSystem->GetPhysicalScreenWidthInCentimeters(), renderSystem->GetPhysicalScreenWidthInCentimeters() / 2.54f
						* sqrt( ( float )( 16 * 16 + 9 * 9 ) ) / 16.0f );
	}
}

/*
=================
R_VidRestart_f
=================
*/
void R_VidRestart_f( const idCmdArgs& args )
{
	// if OpenGL isn't started, do nothing
	if( !tr.IsInitialized() )
	{
		return;
	}

	if( s_StartupOnlyRendererCvarsLatched )
	{
		idStr changed;
		for( int i = 0; i < NUM_STARTUP_ONLY_RENDERER_CVARS; i++ )
		{
			const idCVar* cv = cvarSystem->Find( s_StartupOnlyRendererCvarNames[i] );
			if( cv != NULL && idStr::Icmp( cv->GetString(), s_StartupOnlyRendererCvarValues[i].c_str() ) != 0 )
			{
				if( !changed.IsEmpty() )
				{
					changed += ", ";
				}
				changed += s_StartupOnlyRendererCvarNames[i];
			}
		}
		if( !changed.IsEmpty() )
		{
			common->Printf( "vid_restart: %s changed since startup; vid_restart only resets the window and framebuffers -- restart the game to apply startup settings.\n", changed.c_str() );
		}
	}

	// set the mode without re-initializing the context
	R_SetNewMode( false );
}

/*
=================
R_InitMaterials
=================
*/
void R_InitMaterials()
{
	tr.defaultMaterial = declManager->FindMaterial( "_default", false );
	if( !tr.defaultMaterial )
	{
		common->FatalError( "_default material not found" );
	}
	tr.defaultPointLight = declManager->FindMaterial( "lights/defaultPointLight" );
	tr.defaultProjectedLight = declManager->FindMaterial( "lights/defaultProjectedLight" );
	tr.whiteMaterial = declManager->FindMaterial( "_white", false );
	tr.charSetMaterial = declManager->FindMaterial( "textures/bigchars" );

	// RB: create implicit material
	tr.imgGuiMaterial = declManager->FindMaterial( "_imguiFont", true );

	ImGuiIO& io = ImGui::GetIO();
	io.Fonts->TexID = ( void* )( intptr_t )tr.imgGuiMaterial;
}


/*
=================
R_SizeUp_f

Keybinding command
=================
*/
static void R_SizeUp_f( const idCmdArgs& args )
{
	if( r_screenFraction.GetInteger() + 10 > 100 )
	{
		r_screenFraction.SetInteger( 100 );
	}
	else
	{
		r_screenFraction.SetInteger( r_screenFraction.GetInteger() + 10 );
	}
}


/*
=================
R_SizeDown_f

Keybinding command
=================
*/
static void R_SizeDown_f( const idCmdArgs& args )
{
	if( r_screenFraction.GetInteger() - 10 < 10 )
	{
		r_screenFraction.SetInteger( 10 );
	}
	else
	{
		r_screenFraction.SetInteger( r_screenFraction.GetInteger() - 10 );
	}
}


/*
===============
TouchGui_f

  this is called from the main thread
===============
*/
void R_TouchGui_f( const idCmdArgs& args )
{
	const char*	gui = args.Argv( 1 );

	if( !gui[0] )
	{
		common->Printf( "USAGE: touchGui <guiName>\n" );
		return;
	}

	common->Printf( "touchGui %s\n", gui );
	const bool captureToImage = false;
	common->UpdateScreen( captureToImage );
	uiManager->Touch( gui );
}



/*
=================
R_InitCommands
=================
*/
void R_InitCommands()
{
	cmdSystem->AddCommand( "sizeUp", R_SizeUp_f, CMD_FL_RENDERER, "makes the rendered view larger" );
	cmdSystem->AddCommand( "sizeDown", R_SizeDown_f, CMD_FL_RENDERER, "makes the rendered view smaller" );
	cmdSystem->AddCommand( "reloadGuis", R_ReloadGuis_f, CMD_FL_RENDERER, "reloads guis" );
	cmdSystem->AddCommand( "listGuis", R_ListGuis_f, CMD_FL_RENDERER, "lists guis" );
	cmdSystem->AddCommand( "touchGui", R_TouchGui_f, CMD_FL_RENDERER, "touches a gui" );
	cmdSystem->AddCommand( "screenshot", R_ScreenShot_f, CMD_FL_RENDERER, "takes a screenshot" );
	cmdSystem->AddCommand( "screenshotHDR", R_ScreenShotHDR_f, CMD_FL_RENDERER, "TRACK J ( WP-J35 ): the scene's linear HDR colour before TAA, bloom and the tone pass, as EXR" );	// TRACK J ( WP-J35 )
	cmdSystem->AddCommand( "envshot", R_EnvShot_f, CMD_FL_RENDERER, "takes an environment shot" );
	cmdSystem->AddCommand( "envToSky", R_TransformEnvToSkybox_f, CMD_FL_RENDERER | CMD_FL_CHEAT, "transforms environment textures to sky box textures" );
	cmdSystem->AddCommand( "skyToEnv", R_TransformSkyboxToEnv_f, CMD_FL_RENDERER | CMD_FL_CHEAT, "transforms sky box textures to environment textures" );
	cmdSystem->AddCommand( "gfxInfo", GfxInfo_f, CMD_FL_RENDERER, "show graphics info" );
	cmdSystem->AddCommand( "modulateLights", R_ModulateLights_f, CMD_FL_RENDERER | CMD_FL_CHEAT, "modifies shader parms on all lights" );
	cmdSystem->AddCommand( "testImage", R_TestImage_f, CMD_FL_RENDERER | CMD_FL_CHEAT, "displays the given image centered on screen", idCmdSystem::ArgCompletion_ImageName );
	cmdSystem->AddCommand( "testVideo", R_TestVideo_f, CMD_FL_RENDERER | CMD_FL_CHEAT, "displays the given cinematic", idCmdSystem::ArgCompletion_VideoName );
	cmdSystem->AddCommand( "decalSelfTest", R_DecalSelfTest_f, CMD_FL_RENDERER | CMD_FL_CHEAT, "prints the decal projection maths on fixed input" );
	cmdSystem->AddCommand( "reportSurfaceAreas", R_ReportSurfaceAreas_f, CMD_FL_RENDERER, "lists all used materials sorted by surface area" );
	cmdSystem->AddCommand( "showInteractionMemory", R_ShowInteractionMemory_f, CMD_FL_RENDERER, "shows memory used by interactions" );
	cmdSystem->AddCommand( "vid_restart", R_VidRestart_f, CMD_FL_RENDERER, "restarts renderSystem" );
	cmdSystem->AddCommand( "checkOpenAreas", R_CheckOpenAreas_f, CMD_FL_RENDERER, "report open-area budgets and advisory extents" );
	cmdSystem->AddCommand( "listRenderEntityDefs", R_ListRenderEntityDefs_f, CMD_FL_RENDERER, "lists the entity defs" );
	cmdSystem->AddCommand( "listRenderDefCounts", R_ListRenderDefCounts_f, CMD_FL_RENDERER, "prints how many entity, light and probe defs are alive, the lists' lengths and their caps" );
	cmdSystem->AddCommand( "listRenderLightDefs", R_ListRenderLightDefs_f, CMD_FL_RENDERER, "lists the light defs" );
	cmdSystem->AddCommand( "listEmissivePanels", R_ListEmissivePanels_f, CMD_FL_RENDERER, "lists the world's baked emissive panels, their dials and surfaces" );
	cmdSystem->AddCommand( "listModes", R_ListModes_f, CMD_FL_RENDERER, "lists all video modes" );
	cmdSystem->AddCommand( "reloadSurface", R_ReloadSurface_f, CMD_FL_RENDERER, "reloads the decl and images for selected surface" );
	cmdSystem->AddCommand( "fxVolumeSet", R_FxVolumeSet_f, CMD_FL_RENDERER, "inspects or overrides live WP-SPRITE-FX 3D FX volumes" );
	cmdSystem->AddCommand( "editFxVolumes", ImGuiTools::Cmd_EditFxVolumes_f, CMD_FL_RENDERER | CMD_FL_TOOL, "toggles the in-game ImGui FX Volume live-tweaker" );
	R_LightListInitCommands();		// F1: the light lists' commands
}

/*
===============
idRenderSystemLocal::Clear
===============
*/
void idRenderSystemLocal::Clear()
{
	drawSurfClampWarned = false;
	registered = false;
	frameCount = 0;
	levelReadyFrame = 0;
	viewCount = 0;
	frameShaderTime = 0.0f;
	ambientLightVector.Zero();
	worlds.Clear();
	primaryWorld = NULL;
	memset( &primaryRenderView, 0, sizeof( primaryRenderView ) );
	primaryView = NULL;
	defaultMaterial = NULL;
	testImage = NULL;
	ambientCubeImage = NULL;
	viewDef = NULL;
	memset( &pc, 0, sizeof( pc ) );
	memset( &identitySpace, 0, sizeof( identitySpace ) );
	memset( renderCrops, 0, sizeof( renderCrops ) );
	currentRenderCrop = 0;
	currentColorNativeBytesOrder = 0xFFFFFFFF;
	currentGLState = 0;
	guiRecursionLevel = 0;
	guiModel = NULL;
	memset( gammaTable, 0, sizeof( gammaTable ) );
	memset( &cubeAxis, 0, sizeof( cubeAxis ) ); // RB
	takingScreenshot = false;
	takingEnvprobe = false;
	invalidateViewHistory = false;
	// ---- TRACK J ( WP-J32 ): no supersampling until the first frame decides ----
	superSampleQuarters = 4;
	superSampleTaa = false;
	superSampleWindow[0] = 0;
	superSampleWindow[1] = 0;
	superSampleRefreshFrame = -1;
	superSampleFrameHead = NULL;
	// ---- END TRACK J ----
	msaaSamples = 1;		// TRACK J ( WP-J17 ): no MSAA until the first frame decides

	if( unitSquareTriangles != NULL )
	{
		Mem_Free( unitSquareTriangles->verts );
		Mem_Free( unitSquareTriangles->indexes );
		Mem_Free( unitSquareTriangles );
		unitSquareTriangles = NULL;
	}

	if( zeroOneCubeTriangles != NULL )
	{
		Mem_Free( zeroOneCubeTriangles->verts );
		Mem_Free( zeroOneCubeTriangles->indexes );
		Mem_Free( zeroOneCubeTriangles );
		zeroOneCubeTriangles = NULL;
	}

	if( zeroOneSphereTriangles != NULL )
	{
		Mem_Free( zeroOneSphereTriangles->verts );
		Mem_Free( zeroOneSphereTriangles->indexes );
		Mem_Free( zeroOneSphereTriangles );
		zeroOneSphereTriangles = NULL;
	}

	if( testImageTriangles != NULL )
	{
		Mem_Free( testImageTriangles->verts );
		Mem_Free( testImageTriangles->indexes );
		Mem_Free( testImageTriangles );
		testImageTriangles = NULL;
	}

	frontEndJobList = NULL;

	// RB
	envprobeJobList = NULL;
	envprobeJobList2 = NULL;	//puncho - concurrency TB2
	envprobeJobs.Clear();
	lightGridJobs.Clear();
	bake = NULL;	//puncho - concurrency TB0: at construction; Shutdown has already ended any bake ( R_BakeEnd ) before this

#if defined(USE_INTRINSICS_SSE)
	// destroy occlusion culling object and free hierarchical z-buffer
	if( maskedOcclusionCulling != NULL )
	{
#if MOC_MULTITHREADED
		delete maskedOcclusionThreaded;
		maskedOcclusionThreaded = NULL;
#endif
		MaskedOcclusionCulling::Destroy( maskedOcclusionCulling );

		maskedOcclusionCulling = NULL;
	}
#endif
}

/*
=============
R_MakeFullScreenTris
=============
*/
static srfTriangles_t* R_MakeFullScreenTris()
{
	// copy verts and indexes
	srfTriangles_t* tri = ( srfTriangles_t* )Mem_ClearedAlloc( sizeof( *tri ), TAG_RENDER_TOOLS );

	tri->numIndexes = 6;
	tri->numVerts = 4;

	int indexSize = tri->numIndexes * sizeof( tri->indexes[0] );
	int allocatedIndexBytes = ALIGN( indexSize, 16 );
	tri->indexes = ( triIndex_t* )Mem_Alloc( allocatedIndexBytes, TAG_RENDER_TOOLS );

	int vertexSize = tri->numVerts * sizeof( tri->verts[0] );
	int allocatedVertexBytes =  ALIGN( vertexSize, 16 );
	tri->verts = ( idDrawVert* )Mem_ClearedAlloc( allocatedVertexBytes, TAG_RENDER_TOOLS );

	idDrawVert* verts = tri->verts;

	triIndex_t tempIndexes[6] = { 3, 0, 2, 2, 0, 1 };
	memcpy( tri->indexes, tempIndexes, indexSize );

	verts[0].xyz[0] = -1.0f;
	verts[0].xyz[1] = 1.0f;
	verts[0].SetTexCoord( 0.0f, 1.0f );

	verts[1].xyz[0] = 1.0f;
	verts[1].xyz[1] = 1.0f;
	verts[1].SetTexCoord( 1.0f, 1.0f );

	verts[2].xyz[0] = 1.0f;
	verts[2].xyz[1] = -1.0f;
	verts[2].SetTexCoord( 1.0f, 0.0f );

	verts[3].xyz[0] = -1.0f;
	verts[3].xyz[1] = -1.0f;
	verts[3].SetTexCoord( 0.0f, 0.0f );

	for( int i = 0 ; i < 4 ; i++ )
	{
		verts[i].SetColor( 0xffffffff );
	}


	return tri;
}

/*
=============
R_MakeZeroOneCubeTris
=============
*/
static srfTriangles_t* R_MakeZeroOneCubeTris()
{
	srfTriangles_t* tri = ( srfTriangles_t* )Mem_ClearedAlloc( sizeof( *tri ), TAG_RENDER_TOOLS );

	tri->numVerts = 8;
	tri->numIndexes = 36;

	const int indexSize = tri->numIndexes * sizeof( tri->indexes[0] );
	const int allocatedIndexBytes = ALIGN( indexSize, 16 );
	tri->indexes = ( triIndex_t* )Mem_Alloc( allocatedIndexBytes, TAG_RENDER_TOOLS );

	const int vertexSize = tri->numVerts * sizeof( tri->verts[0] );
	const int allocatedVertexBytes =  ALIGN( vertexSize, 16 );
	tri->verts = ( idDrawVert* )Mem_ClearedAlloc( allocatedVertexBytes, TAG_RENDER_TOOLS );

	idDrawVert* verts = tri->verts;

	const float low = 0.0f;
	const float high = 1.0f;

	idVec3 center( 0.0f );
	idVec3 mx( low, 0.0f, 0.0f );
	idVec3 px( high, 0.0f, 0.0f );
	idVec3 my( 0.0f,  low, 0.0f );
	idVec3 py( 0.0f, high, 0.0f );
	idVec3 mz( 0.0f, 0.0f,  low );
	idVec3 pz( 0.0f, 0.0f, high );

	verts[0].xyz = center + mx + my + mz;
	verts[1].xyz = center + px + my + mz;
	verts[2].xyz = center + px + py + mz;
	verts[3].xyz = center + mx + py + mz;
	verts[4].xyz = center + mx + my + pz;
	verts[5].xyz = center + px + my + pz;
	verts[6].xyz = center + px + py + pz;
	verts[7].xyz = center + mx + py + pz;

	// bottom
	tri->indexes[ 0 * 3 + 0] = 2;
	tri->indexes[ 0 * 3 + 1] = 3;
	tri->indexes[ 0 * 3 + 2] = 0;
	tri->indexes[ 1 * 3 + 0] = 1;
	tri->indexes[ 1 * 3 + 1] = 2;
	tri->indexes[ 1 * 3 + 2] = 0;
	// back
	tri->indexes[ 2 * 3 + 0] = 5;
	tri->indexes[ 2 * 3 + 1] = 1;
	tri->indexes[ 2 * 3 + 2] = 0;
	tri->indexes[ 3 * 3 + 0] = 4;
	tri->indexes[ 3 * 3 + 1] = 5;
	tri->indexes[ 3 * 3 + 2] = 0;
	// left
	tri->indexes[ 4 * 3 + 0] = 7;
	tri->indexes[ 4 * 3 + 1] = 4;
	tri->indexes[ 4 * 3 + 2] = 0;
	tri->indexes[ 5 * 3 + 0] = 3;
	tri->indexes[ 5 * 3 + 1] = 7;
	tri->indexes[ 5 * 3 + 2] = 0;
	// right
	tri->indexes[ 6 * 3 + 0] = 1;
	tri->indexes[ 6 * 3 + 1] = 5;
	tri->indexes[ 6 * 3 + 2] = 6;
	tri->indexes[ 7 * 3 + 0] = 2;
	tri->indexes[ 7 * 3 + 1] = 1;
	tri->indexes[ 7 * 3 + 2] = 6;
	// front
	tri->indexes[ 8 * 3 + 0] = 3;
	tri->indexes[ 8 * 3 + 1] = 2;
	tri->indexes[ 8 * 3 + 2] = 6;
	tri->indexes[ 9 * 3 + 0] = 7;
	tri->indexes[ 9 * 3 + 1] = 3;
	tri->indexes[ 9 * 3 + 2] = 6;
	// top
	tri->indexes[10 * 3 + 0] = 4;
	tri->indexes[10 * 3 + 1] = 7;
	tri->indexes[10 * 3 + 2] = 6;
	tri->indexes[11 * 3 + 0] = 5;
	tri->indexes[11 * 3 + 1] = 4;
	tri->indexes[11 * 3 + 2] = 6;

	for( int i = 0 ; i < 4 ; i++ )
	{
		verts[i].SetColor( 0xffffffff );
	}

	return tri;
}

// RB begin
#if defined(USE_INTRINSICS_SSE)
static void R_MakeZeroOneCubeTrisForMaskedOcclusionCulling()
{
	const float low = 0.0f;
	const float high = 1.0f;

	idVec3 center( 0.0f );
	idVec3 mx( low, 0.0f, 0.0f );
	idVec3 px( high, 0.0f, 0.0f );
	idVec3 my( 0.0f,  low, 0.0f );
	idVec3 py( 0.0f, high, 0.0f );
	idVec3 mz( 0.0f, 0.0f,  low );
	idVec3 pz( 0.0f, 0.0f, high );

	idVec4* verts = tr.maskedZeroOneCubeVerts;

	verts[0].ToVec3() = center + mx + my + mz;
	verts[1].ToVec3() = center + px + my + mz;
	verts[2].ToVec3() = center + px + py + mz;
	verts[3].ToVec3() = center + mx + py + mz;
	verts[4].ToVec3() = center + mx + my + pz;
	verts[5].ToVec3() = center + px + my + pz;
	verts[6].ToVec3() = center + px + py + pz;
	verts[7].ToVec3() = center + mx + py + pz;

	verts[0].w = 1;
	verts[1].w = 1;
	verts[2].w = 1;
	verts[3].w = 1;
	verts[4].w = 1;
	verts[5].w = 1;
	verts[6].w = 1;
	verts[7].w = 1;

	unsigned int* indexes = tr.maskedZeroOneCubeIndexes;

	// bottom
	indexes[ 0 * 3 + 0] = 2;
	indexes[ 0 * 3 + 1] = 3;
	indexes[ 0 * 3 + 2] = 0;
	indexes[ 1 * 3 + 0] = 1;
	indexes[ 1 * 3 + 1] = 2;
	indexes[ 1 * 3 + 2] = 0;
	// back
	indexes[ 2 * 3 + 0] = 5;
	indexes[ 2 * 3 + 1] = 1;
	indexes[ 2 * 3 + 2] = 0;
	indexes[ 3 * 3 + 0] = 4;
	indexes[ 3 * 3 + 1] = 5;
	indexes[ 3 * 3 + 2] = 0;
	// left
	indexes[ 4 * 3 + 0] = 7;
	indexes[ 4 * 3 + 1] = 4;
	indexes[ 4 * 3 + 2] = 0;
	indexes[ 5 * 3 + 0] = 3;
	indexes[ 5 * 3 + 1] = 7;
	indexes[ 5 * 3 + 2] = 0;
	// right
	indexes[ 6 * 3 + 0] = 1;
	indexes[ 6 * 3 + 1] = 5;
	indexes[ 6 * 3 + 2] = 6;
	indexes[ 7 * 3 + 0] = 2;
	indexes[ 7 * 3 + 1] = 1;
	indexes[ 7 * 3 + 2] = 6;
	// front
	indexes[ 8 * 3 + 0] = 3;
	indexes[ 8 * 3 + 1] = 2;
	indexes[ 8 * 3 + 2] = 6;
	indexes[ 9 * 3 + 0] = 7;
	indexes[ 9 * 3 + 1] = 3;
	indexes[ 9 * 3 + 2] = 6;
	// top
	indexes[10 * 3 + 0] = 4;
	indexes[10 * 3 + 1] = 7;
	indexes[10 * 3 + 2] = 6;
	indexes[11 * 3 + 0] = 5;
	indexes[11 * 3 + 1] = 4;
	indexes[11 * 3 + 2] = 6;
}

static void R_MakeUnitCubeTrisForMaskedOcclusionCulling()
{
	const float low = -1.0f;
	const float high = 1.0f;

	idVec3 center( 0.0f );
	idVec3 mx( low, 0.0f, 0.0f );
	idVec3 px( high, 0.0f, 0.0f );
	idVec3 my( 0.0f,  low, 0.0f );
	idVec3 py( 0.0f, high, 0.0f );
	idVec3 mz( 0.0f, 0.0f,  low );
	idVec3 pz( 0.0f, 0.0f, high );

	idVec4* verts = tr.maskedUnitCubeVerts;

	verts[0].ToVec3() = center + mx + my + mz;
	verts[1].ToVec3() = center + px + my + mz;
	verts[2].ToVec3() = center + px + py + mz;
	verts[3].ToVec3() = center + mx + py + mz;
	verts[4].ToVec3() = center + mx + my + pz;
	verts[5].ToVec3() = center + px + my + pz;
	verts[6].ToVec3() = center + px + py + pz;
	verts[7].ToVec3() = center + mx + py + pz;

	verts[0].w = 1;
	verts[1].w = 1;
	verts[2].w = 1;
	verts[3].w = 1;
	verts[4].w = 1;
	verts[5].w = 1;
	verts[6].w = 1;
	verts[7].w = 1;
}
#endif

static srfTriangles_t* R_MakeZeroOneSphereTris()
{
	srfTriangles_t* tri = ( srfTriangles_t* )Mem_ClearedAlloc( sizeof( *tri ), TAG_RENDER_TOOLS );

	const float radius = 1.0f;
	const int rings = 20.0f;
	const int sectors = 20.0f;

	tri->numVerts = ( rings * sectors );
	tri->numIndexes = ( ( rings - 1 ) * sectors ) * 6;

	const int indexSize = tri->numIndexes * sizeof( tri->indexes[0] );
	const int allocatedIndexBytes = ALIGN( indexSize, 16 );
	tri->indexes = ( triIndex_t* )Mem_Alloc( allocatedIndexBytes, TAG_RENDER_TOOLS );

	const int vertexSize = tri->numVerts * sizeof( tri->verts[0] );
	const int allocatedVertexBytes =  ALIGN( vertexSize, 16 );
	tri->verts = ( idDrawVert* )Mem_ClearedAlloc( allocatedVertexBytes, TAG_RENDER_TOOLS );

	idDrawVert* verts = tri->verts;

	float const R = 1.0f / ( float )( rings - 1 );
	float const S = 1.0f / ( float )( sectors - 1 );

	int numTris = 0;
	int numVerts = 0;
	for( int r = 0; r < rings; ++r )
	{
		for( int s = 0; s < sectors; ++s )
		{
			const float y = sin( -idMath::HALF_PI +  idMath::PI * r * R );
			const float x = cos( 2 * idMath::PI * s * S ) * sin( idMath::PI * r * R );
			const float z = sin( 2 * idMath::PI * s * S ) * sin( idMath::PI * r * R );

			verts[ numVerts ].SetTexCoord( s * S, r * R );
			verts[ numVerts ].xyz = idVec3( x, y, z ) * radius;
			verts[ numVerts ].SetNormal( x, y, z );
			verts[ numVerts ].SetColor( 0xffffffff );
			numVerts++;

			if( r < ( rings - 1 ) )
			{
				int curRow = r * sectors;
				int nextRow = ( r + 1 ) * sectors;
				int nextS = ( s + 1 ) % sectors;

				tri->indexes[( numTris * 3 ) + 2] = ( curRow + s );
				tri->indexes[( numTris * 3 ) + 1] = ( nextRow + s );
				tri->indexes[( numTris * 3 ) + 0] = ( nextRow + nextS );

				numTris += 1;

				tri->indexes[( numTris * 3 ) + 2] = ( curRow + s );
				tri->indexes[( numTris * 3 ) + 1] = ( nextRow + nextS );
				tri->indexes[( numTris * 3 ) + 0] = ( curRow + nextS );

				numTris += 1;
			}
		}
	}

	return tri;
}
// RB end

/*
================
R_MakeTestImageTriangles

Initializes the Test Image Triangles
================
*/
srfTriangles_t* R_MakeTestImageTriangles()
{
	srfTriangles_t* tri = ( srfTriangles_t* )Mem_ClearedAlloc( sizeof( *tri ), TAG_RENDER_TOOLS );

	tri->numIndexes = 6;
	tri->numVerts = 4;

	int indexSize = tri->numIndexes * sizeof( tri->indexes[0] );
	int allocatedIndexBytes = ALIGN( indexSize, 16 );
	tri->indexes = ( triIndex_t* )Mem_Alloc( allocatedIndexBytes, TAG_RENDER_TOOLS );

	int vertexSize = tri->numVerts * sizeof( tri->verts[0] );
	int allocatedVertexBytes =  ALIGN( vertexSize, 16 );
	tri->verts = ( idDrawVert* )Mem_ClearedAlloc( allocatedVertexBytes, TAG_RENDER_TOOLS );

	ALIGNTYPE16 triIndex_t tempIndexes[6] = { 3, 0, 2, 2, 0, 1 };
	memcpy( tri->indexes, tempIndexes, indexSize );

	idDrawVert* tempVerts = tri->verts;
	tempVerts[0].xyz[0] = 0.0f;
	tempVerts[0].xyz[1] = 0.0f;
	tempVerts[0].xyz[2] = 0;
	tempVerts[0].SetTexCoord( 0.0, 0.0f );

	tempVerts[1].xyz[0] = 1.0f;
	tempVerts[1].xyz[1] = 0.0f;
	tempVerts[1].xyz[2] = 0;
	tempVerts[1].SetTexCoord( 1.0f, 0.0f );

	tempVerts[2].xyz[0] = 1.0f;
	tempVerts[2].xyz[1] = 1.0f;
	tempVerts[2].xyz[2] = 0;
	tempVerts[2].SetTexCoord( 1.0f, 1.0f );

	tempVerts[3].xyz[0] = 0.0f;
	tempVerts[3].xyz[1] = 1.0f;
	tempVerts[3].xyz[2] = 0;
	tempVerts[3].SetTexCoord( 0.0f, 1.0f );

	for( int i = 0; i < 4; i++ )
	{
		tempVerts[i].SetColor( 0xFFFFFFFF );
	}
	return tri;
}

#if ID_REVERSED_Z
/*
===============
R_DepthIs
===============
*/
static bool R_DepthIs( const float depth, const float expected )
{
	return idMath::Fabs( depth - expected ) <= expected * 0.001f;
}

/*
===============
R_NdcZAtDistance

Clip-space z over w of the eye-space point ( 0, 0, -d, 1 ) under a row-major projection: rows 2
and 3 of the matrix times the point. The x and y columns drop out because the point is on the
view axis.
===============
*/
static float R_NdcZAtDistance( const idRenderMatrix& m, const float d )
{
	return ( m[2][2] * ( -d ) + m[2][3] ) / ( m[3][2] * ( -d ) + m[3][3] );
}

/*
===============
R_TestDepthConvention

Startup self-test of the reversed-Z conversion, compiled into every reversed build and gated by
ID_REVERSED_Z alone ( r_reversedZ is ROM, but set / +set can still change it ). In eye space
( looking down -Z, MVP = the infinite reversed projection, zNear 3 ) it pushes boxes at d = 2n and
d = 1e5 through the idRenderMatrix helpers on whichever path this build compiled ( SSE or generic ),
including the extruded and the infinite-shadow depth bounds, checks that depth falls with distance
and the near, behind-the-eye and shadow near-clip-centre inside sentinels, checks that
R_SetupProjectionMatrix ( the projection of every 3D view, near plane r_znear ) and the weapon and
model depth hacks keep ndc z = zNear / distance or its hacked form, and clips with the oblique
portal projection. It prints exactly one line, which the verify sheet greps.
===============
*/
static void R_TestDepthConvention()
{
	const float zNear = 3.0f;
	const float depthNear = zNear / ( 2.0f * zNear );	// d = 2n
	const float depthFar = zNear / 1e5f;				// d = 1e5
	const char* failed = NULL;

	idRenderMatrix proj;
	idRenderMatrix::CreateProjectionMatrixFov( 90.0f, 90.0f, zNear, 0.0f, 0.0f, 0.0f, proj );
	if( proj[2][2] != 0.0f || proj[2][3] != zNear || proj[3][2] != -1.0f )
	{
		failed = "CreateProjectionMatrix";
	}

	// eye-space boxes: around d = 2n, around d = 1e5, spanning both, crossing the eye plane ( d from
	// -10 to 10 ), and around the near plane ( d from 2 to 4 ) wider than the frustum there
	const idBounds nearBox( idVec3( -0.1f, -0.1f, -2.0f * zNear - 0.001f ), idVec3( 0.1f, 0.1f, -2.0f * zNear + 0.001f ) );
	const idBounds farBox( idVec3( -1.0f, -1.0f, -1e5f - 1.0f ), idVec3( 1.0f, 1.0f, -1e5f + 1.0f ) );
	const idBounds spanBox( idVec3( -1.0f, -1.0f, -1e5f ), idVec3( 1.0f, 1.0f, -2.0f * zNear ) );
	const idBounds crossingBox( idVec3( -1.0f, -1.0f, -10.0f ), idVec3( 1.0f, 1.0f, 10.0f ) );
	const idBounds nearPlaneBox( idVec3( -100.0f, -100.0f, -4.0f ), idVec3( 100.0f, 100.0f, -2.0f ) );

	idBounds projected;
	float minDepth = 0.0f;
	float maxDepth = 0.0f;

	// ProjectedBounds: the near side of a box crossing W = 0 is max Z in window space only
	idRenderMatrix::ProjectedBounds( projected, proj, nearBox );
	const float boundsNear = projected[1][2];
	idRenderMatrix::ProjectedBounds( projected, proj, farBox );
	const float boundsFar = projected[1][2];
	if( failed == NULL && ( !R_DepthIs( boundsNear, depthNear ) || !R_DepthIs( boundsFar, depthFar ) || boundsNear <= boundsFar ) )
	{
		failed = "ProjectedBounds";
	}
	idRenderMatrix::ProjectedBounds( projected, proj, crossingBox );
	if( failed == NULL && ( projected[1][2] != 1.0f || !R_DepthIs( projected[0][2], zNear / 10.0f ) ) )
	{
		failed = "ProjectedBounds window-space sentinel";
	}
	idRenderMatrix::ProjectedBounds( projected, proj, crossingBox, false );
	if( failed == NULL && projected[0][2] > -1e29f )
	{
		failed = "ProjectedBounds world-space sentinel";
	}

	// ProjectedNearClippedBounds: the near clip is at Z = W
	idRenderMatrix::ProjectedNearClippedBounds( projected, proj, spanBox );
	if( failed == NULL && ( !R_DepthIs( projected[1][2], depthNear ) || !R_DepthIs( projected[0][2], depthFar ) ) )
	{
		failed = "ProjectedNearClippedBounds";
	}
	idRenderMatrix::ProjectedNearClippedBounds( projected, proj, crossingBox );
	if( failed == NULL && ( !R_DepthIs( projected[1][2], 1.0f ) || !R_DepthIs( projected[0][2], zNear / 10.0f ) ) )
	{
		failed = "ProjectedNearClippedBounds near clip";
	}

	// ProjectedFullyClippedBounds: the clipped faces of nearPlaneBox only reach d = 4, so its max Z of 1
	// can only come from LocalNearClipCenterFromMVP finding the near-plane centre inside the box
	idRenderMatrix::ProjectedFullyClippedBounds( projected, proj, spanBox );
	if( failed == NULL && ( !R_DepthIs( projected[1][2], depthNear ) || !R_DepthIs( projected[0][2], depthFar ) ) )
	{
		failed = "ProjectedFullyClippedBounds";
	}
	idRenderMatrix::ProjectedFullyClippedBounds( projected, proj, nearPlaneBox );
	if( failed == NULL && ( projected[1][2] != 1.0f || !R_DepthIs( projected[0][2], zNear / 4.0f ) ) )
	{
		failed = "LocalNearClipCenterFromMVP";
	}

	// DepthBoundsForBounds and the draw-sort key built from it ( R_SortDrawSurfs )
	idRenderMatrix::DepthBoundsForBounds( minDepth, maxDepth, proj, spanBox );
	if( failed == NULL && ( !R_DepthIs( maxDepth, depthNear ) || !R_DepthIs( minDepth, depthFar ) ) )
	{
		failed = "DepthBoundsForBounds";
	}
	idRenderMatrix::DepthBoundsForBounds( minDepth, maxDepth, proj, nearBox );
	const uint64 keyNear = idMath::Ftoui16( ( 1.0f - maxDepth ) * 0xFFFF );
	idRenderMatrix::DepthBoundsForBounds( minDepth, maxDepth, proj, farBox );
	const uint64 keyFar = idMath::Ftoui16( ( 1.0f - maxDepth ) * 0xFFFF );
	if( failed == NULL && keyNear >= keyFar )
	{
		failed = "draw-sort key order";
	}
	idRenderMatrix::DepthBoundsForBounds( minDepth, maxDepth, proj, crossingBox );
	if( failed == NULL && ( maxDepth != 1.0f || !R_DepthIs( minDepth, zNear / 10.0f ) ) )
	{
		failed = "DepthBoundsForBounds sentinel";
	}

	// DepthBoundsForExtrudedBounds: nearBox extruded straight away from the eye to the plane
	// z = -1e5: the extruded corners land on that plane, so the volume spans d = 2n to d = 1e5 and
	// the bounds are the two reference depths, max nearer than min
	const idVec3 extrudeAway( 0.0f, 0.0f, -1.0f );
	const idPlane extrudeClip( 0.0f, 0.0f, 1.0f, 1e5f );
	idRenderMatrix::DepthBoundsForExtrudedBounds( minDepth, maxDepth, proj, nearBox, extrudeAway, extrudeClip );
	if( failed == NULL && ( !R_DepthIs( maxDepth, depthNear ) || !R_DepthIs( minDepth, depthFar ) || maxDepth <= minDepth ) )
	{
		failed = "DepthBoundsForExtrudedBounds";
	}
	// the sentinel: crossingBox crosses the eye plane, so its unextruded corners report the
	// behind-eye depth and clamp the max to the near plane exactly, as the DepthBoundsForBounds
	// sentinel above; the extruded corners still land on z = -1e5, so the min is depthFar
	idRenderMatrix::DepthBoundsForExtrudedBounds( minDepth, maxDepth, proj, crossingBox, extrudeAway, extrudeClip );
	if( failed == NULL && ( maxDepth != 1.0f || !R_DepthIs( minDepth, depthFar ) ) )
	{
		failed = "DepthBoundsForExtrudedBounds sentinel";
	}

	// DepthBoundsForShadowBounds: the infinite shadow of nearBox cast away from a light on the view
	// axis between the eye and the box: the volume starts at the box and runs to infinity inside the
	// frustum, so the max is depthNear; the corners projected to infinity have clip z = 0 exactly;
	// the strict clipper rejects them, but the silhouette edges clipped at z = 0 land exactly
	// on them, so the min is 0 exactly, and the check compares it exactly
	const idVec3 shadowLight( 0.0f, 0.0f, -1.0f );
	idRenderMatrix::DepthBoundsForShadowBounds( minDepth, maxDepth, proj, nearBox, shadowLight );
	if( failed == NULL && ( !R_DepthIs( maxDepth, depthNear ) || minDepth != 0.0f ) )
	{
		failed = "DepthBoundsForShadowBounds";
	}
	// the same light with farBox as the occluder: the shadow starts at d = 1e5, so the max is depthFar
	idRenderMatrix::DepthBoundsForShadowBounds( minDepth, maxDepth, proj, farBox, shadowLight );
	if( failed == NULL && !R_DepthIs( maxDepth, depthFar ) )
	{
		failed = "DepthBoundsForShadowBounds far";
	}
	// the sentinel: a box around the view axis between the eye and the near plane with the light
	// behind the eye, so the line from the light to the near clip centre ( 0, 0, -zNear ) crosses
	// the box and the inside test sets the max to the near plane exactly. The box must be wide:
	// the light sits 1 unit behind the eye and the box front 3 units from the light, so at the
	// near plane the shadow is 4 / 3 wider than the box, half-width 400 / 3 against the frustum's
	// 3. The frustum then lies entirely inside the shadow volume and no face of it meets the
	// frustum: the front face is nearer than the near plane, its far projection sits exactly on
	// the far plane ( clip z = 0 ), and the silhouette quads cross the near plane at +/-400 / 3,
	// outside the side planes. No clipped point survives at all, so the max of 1 can only come from
	// the inside test. The min is deliberately not checked: with no clipped point the helper leaves
	// it at its initial value ( 1 after the clamp ) although the frustum lies wholly inside the
	// shadow and the true far bound is the far plane, 0. This is a limitation of the helper with a
	// far plane exactly at infinity: its far cap lies exactly on the far clip plane, which the
	// side test rejects, and nothing tests whether the frustum lies wholly inside the shadow; the
	// helper has no caller. A half-width 1 box would not prove it: its shadow
	// ( half-width 4 / 3 at the near plane, inside the frustum's 3 ) lets the silhouette quads
	// cross the near plane inside the frustum, and those clipped points alone give the max of 1
	const idBounds shadowSentinelBox( idVec3( -100.0f, -100.0f, -2.5f ), idVec3( 100.0f, 100.0f, -2.0f ) );
	const idVec3 shadowBackLight( 0.0f, 0.0f, 1.0f );
	idRenderMatrix::DepthBoundsForShadowBounds( minDepth, maxDepth, proj, shadowSentinelBox, shadowBackLight );
	if( failed == NULL && maxDepth != 1.0f )
	{
		failed = "DepthBoundsForShadowBounds sentinel";
	}

	// R_SetupProjectionMatrix: the projection of every real 3D view, which nothing above touches.
	// A zeroed viewDef_t tolerates memset ( the light editor zeroes one the same way before this
	// same call ), so cramZNear, flipProjection, rdflags and isObliqueProjection are all off, and
	// doJitter false takes the no-jitter branch ( the backend's pixel offset is never read ) and
	// skips the oblique rewrite, which needs doJitter too. What is left is the plain infinite
	// reversed projection of r_znear, written into a column-major float[16]: [ col * 4 + row ].
	viewDef_t view;
	memset( &view, 0, sizeof( view ) );
	view.renderView.fov_x = 90.0f;
	view.renderView.fov_y = 90.0f;
	view.viewport.x1 = 0;
	view.viewport.x2 = 639;
	view.viewport.y1 = 0;
	view.viewport.y2 = 479;
	R_SetupProjectionMatrix( &view, false );

	// not the local zNear: with cramZNear off the function clipped at the cvar itself
	const float cvarZNear = r_znear.GetFloat();
	const float* viewPM = view.unjitteredProjectionMatrix;
	const float viewNearD = 2.0f * cvarZNear;
	// the z and w rows at ( 0, 0, -d, 1 ): z = zNear, w = d, so ndc z = zNear / d at any distance;
	// the four zero elements on the x and y columns keep x and y out of clip z and w, so the depth
	// holds off the view axis too
	const float viewNearZ = viewPM[2 * 4 + 2] * ( -viewNearD ) + viewPM[3 * 4 + 2];
	const float viewNearW = viewPM[2 * 4 + 3] * ( -viewNearD ) + viewPM[3 * 4 + 3];
	const float viewFarZ = viewPM[2 * 4 + 2] * ( -1e5f ) + viewPM[3 * 4 + 2];
	const float viewFarW = viewPM[2 * 4 + 3] * ( -1e5f ) + viewPM[3 * 4 + 3];
	if( failed == NULL && ( viewPM[2 * 4 + 2] != 0.0f || viewPM[3 * 4 + 2] != cvarZNear || viewPM[2 * 4 + 3] != -1.0f || viewPM[3 * 4 + 3] != 0.0f
		|| viewPM[0 * 4 + 2] != 0.0f || viewPM[1 * 4 + 2] != 0.0f || viewPM[0 * 4 + 3] != 0.0f || viewPM[1 * 4 + 3] != 0.0f
		|| !R_DepthIs( viewNearZ / viewNearW, cvarZNear / viewNearD ) || !R_DepthIs( viewFarZ / viewFarW, cvarZNear / 1e5f ) ) )
	{
		failed = "R_SetupProjectionMatrix";
	}

	// ApplyDepthHack: the weapon hack squeezes z 75% of the way toward the near plane, so every
	// ndc z becomes 0.25 * ndc + 0.75: nearer than the plain one, never past 1, still ordered
	idRenderMatrix hackProj = proj;
	idRenderMatrix::ApplyDepthHack( hackProj );
	const float plainNear = R_NdcZAtDistance( proj, 2.0f * zNear );
	const float plainFar = R_NdcZAtDistance( proj, 1e5f );
	const float hackNear = R_NdcZAtDistance( hackProj, 2.0f * zNear );
	const float hackFar = R_NdcZAtDistance( hackProj, 1e5f );
	if( failed == NULL && ( !R_DepthIs( hackNear, 0.25f * plainNear + 0.75f ) || !R_DepthIs( hackFar, 0.25f * plainFar + 0.75f )
		|| !DEPTH_CONVENTION_NEARER( hackNear, plainNear ) || !DEPTH_CONVENTION_NEARER( hackFar, plainFar )
		|| hackNear > 1.0f || hackFar > 1.0f || !DEPTH_CONVENTION_NEARER( hackNear, hackFar ) ) )
	{
		failed = "ApplyDepthHack";
	}

	// ApplyModelDepthHack: adding value to the z translation lifts ndc z by exactly value / d
	idRenderMatrix modelProj = proj;
	const float modelValue = 0.5f;
	const float modelD = 100.0f;
	idRenderMatrix::ApplyModelDepthHack( modelProj, modelValue );
	const float modelPlain = R_NdcZAtDistance( proj, modelD );
	const float modelHacked = R_NdcZAtDistance( modelProj, modelD );
	if( failed == NULL && ( !R_DepthIs( modelHacked, modelPlain + modelValue / modelD ) || !DEPTH_CONVENTION_NEARER( modelHacked, modelPlain ) ) )
	{
		failed = "ApplyModelDepthHack";
	}

	// the oblique portal projection: a camera-space plane tilted 37 degrees, 12.5 units ahead on the
	// view axis. A point 1 unit before it must fail the near clip ( z > w ), one 1 unit beyond it pass
	float oblique[16];
	memset( oblique, 0, sizeof( oblique ) );
	oblique[0 * 4 + 0] = 1.0f;
	oblique[1 * 4 + 1] = 1.0f;
	oblique[2 * 4 + 3] = -1.0f;
	oblique[3 * 4 + 2] = zNear;
	R_ObliqueNearPlane( oblique, idVec4( 0.6f, 0.0f, -0.8f, -10.0f ) );
	const idVec4 before( -0.6f, 0.0f, -11.7f, 1.0f );
	const idVec4 beyond( 0.6f, 0.0f, -13.3f, 1.0f );
	const float beforeZ = oblique[2] * before.x + oblique[6] * before.y + oblique[10] * before.z + oblique[14] * before.w;
	const float beforeW = oblique[3] * before.x + oblique[7] * before.y + oblique[11] * before.z + oblique[15] * before.w;
	const float beyondZ = oblique[2] * beyond.x + oblique[6] * beyond.y + oblique[10] * beyond.z + oblique[14] * beyond.w;
	const float beyondW = oblique[3] * beyond.x + oblique[7] * beyond.y + oblique[11] * beyond.z + oblique[15] * beyond.w;
	if( failed == NULL && ( beforeZ <= beforeW || beyondZ < 0.0f || beyondZ > beyondW ) )
	{
		failed = "R_ObliqueNearPlane";
	}

	if( failed == NULL )
	{
		common->Printf( "reversed-Z self-test: PASS\n" );
	}
	else
	{
		common->Printf( "reversed-Z self-test: FAIL %s\n", failed );
	}
}
#endif

/*
===============
idRenderSystemLocal::Init
===============
*/
void idRenderSystemLocal::Init()
{
	common->Printf( "------- Initializing renderSystem --------\n" );

	// clear all our internal state
	viewCount = 1;		// so cleared structures never match viewCount
	// we used to memset tr, but now that it is a class, we can't, so
	// there may be other state we need to reset

	ambientLightVector[0] = 0.5f;
	ambientLightVector[1] = 0.5f - 0.385f;
	ambientLightVector[2] = 0.8925f;
	ambientLightVector[3] = 1.0f;

	R_InitCommands();

	// allocate the frame data, which may be more if smp is enabled
	R_InitFrameData();

	guiModel = new( TAG_RENDER ) idGuiModel;
	guiModel->Clear();
	tr_guiModel = guiModel;	// for DeviceContext fast path

	globalImages->Init();

	// RB begin
	Framebuffer::Init();
	// RB end

	idCinematic::InitCinematic();

	// build brightness translation tables
	R_SetColorMappings();

	R_InitMaterials();

	renderModelManager->Init();

	// set the identity space ( both frames, the local view origin stays zero )
	identitySpace.modelMatrixAbs[0 * 4 + 0] = 1.0f;
	identitySpace.modelMatrixAbs[1 * 4 + 1] = 1.0f;
	identitySpace.modelMatrixAbs[2 * 4 + 2] = 1.0f;
	identitySpace.modelMatrixRel[0 * 4 + 0] = 1.0f;
	identitySpace.modelMatrixRel[1 * 4 + 1] = 1.0f;
	identitySpace.modelMatrixRel[2 * 4 + 2] = 1.0f;

	// set cubemap axis for cubemap sampling tools

	// +X
	cubeAxis[0][0][0] = 1;
	cubeAxis[0][1][2] = 1;
	cubeAxis[0][2][1] = 1;

	// -X
	cubeAxis[1][0][0] = -1;
	cubeAxis[1][1][2] = -1;
	cubeAxis[1][2][1] = 1;

	// +Y
	cubeAxis[2][0][1] = 1;
	cubeAxis[2][1][0] = -1;
	cubeAxis[2][2][2] = -1;

	// -Y
	cubeAxis[3][0][1] = -1;
	cubeAxis[3][1][0] = -1;
	cubeAxis[3][2][2] = 1;

	// +Z
	cubeAxis[4][0][2] = 1;
	cubeAxis[4][1][0] = -1;
	cubeAxis[4][2][1] = 1;

	// -Z
	cubeAxis[5][0][2] = -1;
	cubeAxis[5][1][0] = 1;
	cubeAxis[5][2][1] = 1;

	// make sure the tr.unitSquareTriangles data is current in the vertex / index cache
	if( unitSquareTriangles == NULL )
	{
		unitSquareTriangles = R_MakeFullScreenTris();
	}

	// make sure the tr.zeroOneCubeTriangles data is current in the vertex / index cache
	if( zeroOneCubeTriangles == NULL )
	{
		zeroOneCubeTriangles = R_MakeZeroOneCubeTris();
		R_DeriveTangents( zeroOneCubeTriangles ); // RB: we need normals for debugging reflections
	}

	// RB make sure the tr.zeroOneSphereTriangles data is current in the vertex / index cache
	if( zeroOneSphereTriangles == NULL )
	{
		zeroOneSphereTriangles = R_MakeZeroOneSphereTris();
		//R_DeriveTangents( zeroOneSphereTriangles );
	}

	// make sure the tr.testImageTriangles data is current in the vertex / index cache
	if( testImageTriangles == NULL )
	{
		testImageTriangles = R_MakeTestImageTriangles();
	}

	frontEndJobList = parallelJobManager->AllocJobList( JOBLIST_RENDERER_FRONTEND, JOBLIST_PRIORITY_MEDIUM, 2048, 0, NULL );
	envprobeJobList = parallelJobManager->AllocJobList( JOBLIST_UTILITY, JOBLIST_PRIORITY_MEDIUM, ENVPROBE_JOBLIST_MAX_JOBS, 0, NULL ); // RB //puncho - concurrency D18: the bakes submit in chunks of this
	envprobeJobList2 = parallelJobManager->AllocJobList( JOBLIST_UTILITY, JOBLIST_PRIORITY_MEDIUM, ENVPROBE_JOBLIST_MAX_JOBS, 0, NULL ); //puncho - concurrency TB2

	if( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		// avoid GL_BlockingSwapBuffers
		omitSwapBuffers = true;
	}

#if defined(USE_INTRINSICS_SSE)
	// Flush denorms to zero to avoid performance issues with small values
	_mm_setcsr( _mm_getcsr() | 0x8040 );

	maskedOcclusionCulling = MaskedOcclusionCulling::Create();
	{
		const char* mocIsa = "unknown";
		switch( maskedOcclusionCulling->GetImplementation() )
		{
			case MaskedOcclusionCulling::SSE2:
				mocIsa = "SSE2";
				break;
			case MaskedOcclusionCulling::SSE41:
				mocIsa = "SSE41";
				break;
			case MaskedOcclusionCulling::AVX2:
				mocIsa = "AVX2";
				break;
			case MaskedOcclusionCulling::AVX512:
				mocIsa = "AVX512";
				break;
		}
		common->Printf( "MaskedOcclusionCulling: using %s\n", mocIsa );
	}

#if MOC_MULTITHREADED
	maskedOcclusionThreaded = new CullingThreadpool( 2, 10, 6, 128 );
	maskedOcclusionThreaded->SetBuffer( maskedOcclusionCulling );
	maskedOcclusionThreaded->WakeThreads();
#endif

	R_MakeZeroOneCubeTrisForMaskedOcclusionCulling();
	R_MakeUnitCubeTrisForMaskedOcclusionCulling();
#endif

	// make sure the command buffers are ready to accept the first screen update
	SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

#if ID_REVERSED_Z
	R_TestDepthConvention();
#endif

	common->Printf( "renderSystem initialized.\n" );
	common->Printf( "--------------------------------------\n" );
}

/*
===============
idRenderSystemLocal::Shutdown
===============
*/
void idRenderSystemLocal::Shutdown()
{
	common->Printf( "idRenderSystem::Shutdown()\n" );

	//puncho - reconcile: end the bake before purging capture/cache images or freeing frame data.
	// The one cleanup drains both job lists and releases its staging textures while the device is alive.
	R_BakeEnd( false );

	// ---- TRACK J ( WP-J29, Neon's fix check 1 ): every world's light-set atlases and buffers given back while the worlds are
	// still listed and the images and the device live ( Clear() below empties the list before the back end's Shutdown ) ----
	extern void R_LightSetsShutdownWorlds();
	if( deviceManager != NULL && deviceManager->GetDevice() != NULL )
	{
		deviceManager->GetDevice()->waitForIdle();		// as at a bake's end ( Neon's read of the fixes 2 )
	}
	R_LightSetsShutdownWorlds();
	// ---- END TRACK J ----

	fonts.DeleteContents();

	if( IsInitialized() )
	{
		globalImages->PurgeAllImages();
	}

	renderModelManager->Shutdown();

	// SRS - if testVideo is currently playing, make sure cinematic is deleted before ShutdownCinematic()
	if( tr.testVideo )
	{
		delete tr.testVideo;
		tr.testVideo = NULL;
	}

	idCinematic::ShutdownCinematic();

	globalImages->Shutdown();

	// RB begin
	Framebuffer::Shutdown();
	// RB end

	// free frame memory
	R_ShutdownFrameData();

	UnbindBufferObjects();

	// SRS - wait for device idle before freeing any resources the GPU may be using, otherwise get errors on shutdown
	deviceManager->GetDevice()->waitForIdle();

	// free the vertex cache, which should have nothing allocated now
	vertexCache.Shutdown();

	RB_ShutdownDebugTools();

	delete guiModel;

	parallelJobManager->FreeJobList( envprobeJobList );
	parallelJobManager->FreeJobList( envprobeJobList2 );	//puncho - concurrency TB2
	parallelJobManager->FreeJobList( frontEndJobList );

	Clear();

	commandList.Reset();

	ShutdownOpenGL();

	bInitialized = false;
}

/*
========================
idRenderSystemLocal::ResetGuiModels
========================
*/
void idRenderSystemLocal::ResetGuiModels()
{
	delete guiModel;
	guiModel = new( TAG_RENDER ) idGuiModel;
	guiModel->Clear();
	guiModel->BeginFrame();
	tr_guiModel = guiModel;	// for DeviceContext fast path
}

/*
========================
idRenderSystemLocal::ListMapLightGrids
========================
*/
void idRenderSystemLocal::ListMapLightGrids() const
{
	if( primaryWorld == NULL )
	{
		return;
	}
	int areas[10];
	int bytes[10];
	int count = 0;
	for( int area = 0; area < primaryWorld->numPortalAreas; area++ )
	{
		const idImage* image = primaryWorld->portalAreas[area].lightGrid.irradianceImage;
		const int size = image != NULL ? image->StorageSize() : 0;
		int slot = 0;
		while( slot < count && bytes[slot] >= size )
		{
			slot++;
		}
		if( slot == 10 )
		{
			continue;
		}
		if( count < 10 )
		{
			count++;
		}
		for( int i = count - 1; i > slot; i-- )
		{
			areas[i] = areas[i - 1];
			bytes[i] = bytes[i - 1];
		}
		areas[slot] = area;
		bytes[slot] = size;
	}
	for( int i = 0; i < count; i++ )
	{
		common->Printf( "MAP lightgrid area %d: %d KB\n", areas[i], bytes[i] / 1024 );
	}
}

/*
========================
idRenderSystemLocal::GetMapStats
========================
*/
void idRenderSystemLocal::GetMapStats( renderMapStats_t& stats ) const
{
	memset( &stats, 0, sizeof( stats ) );
	//puncho - static index (2R R3.1): the static sets are counted in 16-byte units; bytes through the accessors
	stats.staticVertexBytes = vertexCache.StaticUsedBytes( CACHE_VERTEX );
	stats.staticIndexBytes = vertexCache.StaticUsedBytes( CACHE_INDEX );
	stats.staticVertexCapacity = vertexCache.StaticSizeBytes( CACHE_VERTEX );
	stats.staticIndexCapacity = vertexCache.StaticSizeBytes( CACHE_INDEX );
	//puncho - static index (2R R3.3): the sets' caps; a set's capacity grows up to its cap
	stats.staticVertexCap = ( uint64 )vertexCache.StaticCapBytes( CACHE_VERTEX );
	stats.staticIndexCap = ( uint64 )vertexCache.StaticCapBytes( CACHE_INDEX );
	stats.imageBytes = R_GetImageLoadBytes();
	if( frameData != NULL )
	{
		stats.frameBytes = frameData->frameMemoryAllocated.GetValue();
		stats.frameHighWater = frameData->highWaterAllocated;
	}
	if( primaryWorld == NULL )
	{
		return;
	}
	stats.entityDefs = primaryWorld->entityDefs.Num();
	stats.lightDefs = primaryWorld->lightDefs.Num();
	stats.envprobeDefs = primaryWorld->envprobeDefs.Num();
	stats.interactionWidth = primaryWorld->interactionTableWidth;
	stats.interactionHeight = primaryWorld->interactionTableHeight;
	stats.interactionBytes = primaryWorld->InteractionIndexBytes();
	stats.entityCapacity = MAX_RENDER_ENTITY_DEFS;
	stats.lightCapacity = MAX_RENDER_LIGHT_DEFS;
	stats.probeCapacity = MAX_RENDER_ENVPROBE_DEFS;
	stats.interactionMode = primaryWorld->interactionIndexSparse ? 1 : 0;
	stats.interactionEntries = primaryWorld->interactionIndexEntries;
	stats.interactionCapacity = primaryWorld->interactionIndexSparse ? primaryWorld->interactionIndexCapacity : primaryWorld->interactionTableWidth * primaryWorld->interactionTableHeight;
	stats.interactionMaxProbe = primaryWorld->interactionMaxProbe;
	stats.interactionMismatches = primaryWorld->interactionMismatches.GetValue();
	stats.interactionLateInserts = primaryWorld->interactionLateInserts;
	stats.interactionGenerateMS = primaryWorld->interactionGenerateMS;
	stats.areas = primaryWorld->numPortalAreas;
	stats.portals = primaryWorld->numInterAreaPortals;
	for( int i = 0; i < stats.areas; i++ )
	{
		const idImage* image = primaryWorld->portalAreas[i].lightGrid.irradianceImage;
		if( image != NULL )
		{
			stats.lightGridBytes += image->StorageSize();
		}
	}
}

/*
========================
idRenderSystemLocal::GetMapBytes

listMap's MAP bytes row. Console commands run at the top of a frame, after the last frame's
WaitForThread and before this frame's backend, so no thread loads an image while the list is walked.
========================
*/
void idRenderSystemLocal::GetMapBytes( renderMapBytes_t& bytes ) const
{
	memset( &bytes, 0, sizeof( bytes ) );
	for( int i = 0; i < globalImages->images.Num(); i++ )
	{
		const idImage* image = globalImages->images[i];
		if( !image->IsLoaded() )
		{
			continue;
		}
		// StorageSize counts one face/sample. FMT_R8F counts at 4 bits there, though NVRHI allocates R8_UNORM.
		uint64 size = ( uint64 )image->StorageSize();
		if( image->GetOpts().textureType == DTT_CUBIC )
		{
			size *= 6;
		}
		else if( image->GetOpts().textureType == DTT_2D_MULTISAMPLE )
		{
			size *= image->GetOpts().samples;
		}
		// ActuallyLoadImage's span kinds, tested in its order
		const char* name = image->GetName();
		if( idStr::FindText( name, "_lightgrid_", false ) != -1 )
		{
			bytes.gridImageBytes += size;
			bytes.gridImages++;
		}
		else if( idStr::FindText( name, "_envprobe_", false ) != -1 )
		{
			bytes.probeImageBytes += size;
			bytes.probeImages++;
		}
		else if( image->IsGenerated() )
		{
			bytes.generatedImageBytes += size;
			bytes.generatedImages++;
		}
		else
		{
			bytes.materialImageBytes += size;
			bytes.materialImages++;
		}
	}
}

/*
========================
idRenderSystemLocal::BeginLevelLoad
========================
*/
void idRenderSystemLocal::BeginLevelLoad()
{
	parallelJobManager->ResetJobListOverrunWarnings();	//puncho - C1a: every list is idle here; each warns once a map again
	drawSurfClampWarned = false;
	backEnd.shadowAtlasFailedHighWater = 0;
	// clear binding sets for previous level images and light data #676
	backEnd.ClearCaches( true );

	globalImages->BeginLevelLoad();
	renderModelManager->BeginLevelLoad();

	// Re-Initialize the Default Materials if needed.
	R_InitMaterials();
}

/*
========================
idRenderSystemLocal::LoadLevelImages
========================
*/
void idRenderSystemLocal::LoadLevelImages()
{
	globalImages->LoadLevelImages( false );

	deviceManager->GetDevice()->waitForIdle();
	deviceManager->GetDevice()->runGarbageCollection();
}

/*
========================
idRenderSystemLocal::Preload
========================
*/
void idRenderSystemLocal::Preload( const idPreloadManifest& manifest, const char* mapName )
{
	globalImages->Preload( manifest, true );
	uiManager->Preload( mapName );
	renderModelManager->Preload( manifest );
}

/*
========================
idRenderSystemLocal::EndLevelLoad
========================
*/
void idRenderSystemLocal::EndLevelLoad()
{
	renderModelManager->EndLevelLoad();
	globalImages->EndLevelLoad();
	backEnd.WarmUpPipelines();
	levelReadyFrame = frameCount;
}

/*
========================
idRenderSystemLocal::BeginAutomaticBackgroundSwaps
========================
*/
void idRenderSystemLocal::BeginAutomaticBackgroundSwaps( autoRenderIconType_t icon )
{
}

/*
========================
idRenderSystemLocal::EndAutomaticBackgroundSwaps
========================
*/
void idRenderSystemLocal::EndAutomaticBackgroundSwaps()
{
}

/*
========================
idRenderSystemLocal::AreAutomaticBackgroundSwapsRunning
========================
*/
bool idRenderSystemLocal::AreAutomaticBackgroundSwapsRunning( autoRenderIconType_t* icon ) const
{
	return false;
}

/*
============
idRenderSystemLocal::RegisterFont
============
*/
idFont* idRenderSystemLocal::RegisterFont( const char* fontName )
{

	idStrStatic< MAX_OSPATH > baseFontName = fontName;
	baseFontName.Replace( "fonts/", "" );
	for( int i = 0; i < fonts.Num(); i++ )
	{
		if( idStr::Icmp( fonts[i]->GetName(), baseFontName ) == 0 )
		{
			fonts[i]->Touch();
			return fonts[i];
		}
	}
	idFont* newFont = new( TAG_FONT ) idFont( baseFontName );
	fonts.Append( newFont );
	return newFont;
}

/*
========================
idRenderSystemLocal::ResetFonts
========================
*/
void idRenderSystemLocal::ResetFonts()
{
	fonts.DeleteContents( true );
}
/*
========================
idRenderSystemLocal::InitOpenGL
========================
*/
void idRenderSystemLocal::InitBackend()
{
	// if OpenGL isn't started, start it now
	if( !IsInitialized() )
	{
		backEnd.Init();

		if( !commandList )
		{
			commandList = deviceManager->GetDevice()->createCommandList();
		}

		commandList->open();

		// Reloading images here causes the rendertargets to get deleted
		globalImages->ReloadImages( true, commandList );

		commandList->close();
		deviceManager->GetDevice()->executeCommandList( commandList );
	}
}

/*
========================
idRenderSystemLocal::ShutdownOpenGL
========================
*/
void idRenderSystemLocal::ShutdownOpenGL()
{
	// free the context and close the window
	R_ShutdownFrameData();

	backEnd.Shutdown();
}

/*
========================
idRenderSystemLocal::IsOpenGLRunning
========================
*/
bool idRenderSystemLocal::IsOpenGLRunning() const
{
	return IsInitialized();
}

/*
========================
idRenderSystemLocal::IsFullScreen
========================
*/
bool idRenderSystemLocal::IsFullScreen() const
{
	return glConfig.isFullscreen != 0;
}

/*
========================
idRenderSystemLocal::GetWidth
========================
*/
int idRenderSystemLocal::GetWidth() const
{
	// do something similar in case the VR API requires it
	/*
	if( glConfig.stereo3Dmode == STEREO3D_SIDE_BY_SIDE || glConfig.stereo3Dmode == STEREO3D_SIDE_BY_SIDE_COMPRESSED )
	{
		return glConfig.nativeScreenWidth >> 1;
	}
	*/

	return glConfig.nativeScreenWidth;
}

/*
========================
idRenderSystemLocal::GetHeight
========================
*/
int idRenderSystemLocal::GetHeight() const
{
	// do something similar in case the VR API requires it
	/*
	if( glConfig.stereo3Dmode == STEREO3D_HDMI_720 )
	{
		return 720;
	}
	extern idCVar stereoRender_warp;
	if( glConfig.stereo3Dmode == STEREO3D_SIDE_BY_SIDE && stereoRender_warp.GetBool() )
	{
		// for the Rift, render a square aspect view that will be symetric for the optics
		return glConfig.nativeScreenWidth >> 1;
	}
	*/

	return glConfig.nativeScreenHeight;
}


// RB: return swap chain width
int idRenderSystemLocal::GetNativeWidth() const
{
	return glConfig.nativeScreenWidth;
}

// RB: return swap chain height
int idRenderSystemLocal::GetNativeHeight() const
{
	return glConfig.nativeScreenHeight;
}
// RB end

/*
========================
idRenderSystemLocal::GetVirtualWidth
========================
*/
int idRenderSystemLocal::GetVirtualWidth() const
{
// jmarshall - never strech
	//if( r_useVirtualScreenResolution.GetBool() )
	//{
	//	return SCREEN_WIDTH;
	//}
// jmarshall end
	return glConfig.nativeScreenWidth / 2;
}

/*
========================
idRenderSystemLocal::GetVirtualHeight
========================
*/
int idRenderSystemLocal::GetVirtualHeight() const
{
// jmarshall - never strech
	//if( r_useVirtualScreenResolution.GetBool() )
	//{
	//	return SCREEN_HEIGHT;
	//}
// jmarshall end
	return glConfig.nativeScreenHeight / 2;
}

/*
========================
idRenderSystemLocal::GetPixelAspect
========================
*/
float idRenderSystemLocal::GetPixelAspect() const
{
	/*
	switch( glConfig.stereo3Dmode )
	{
		case STEREO3D_SIDE_BY_SIDE_COMPRESSED:
			return glConfig.pixelAspect * 2.0f;
		case STEREO3D_TOP_AND_BOTTOM_COMPRESSED:
		case STEREO3D_INTERLACED:
			return glConfig.pixelAspect * 0.5f;
		default:
			return glConfig.pixelAspect;
	}
	*/

	return glConfig.pixelAspect;
}

/*
========================
idRenderSystemLocal::GetPhysicalScreenWidthInCentimeters

This is used to calculate stereoscopic screen offset for a given interocular distance.
========================
*/
idCVar	r_forceScreenWidthCentimeters( "r_forceScreenWidthCentimeters", "0", CVAR_RENDERER | CVAR_ARCHIVE, "Override screen width returned by hardware" );
float idRenderSystemLocal::GetPhysicalScreenWidthInCentimeters() const
{
	if( r_forceScreenWidthCentimeters.GetFloat() > 0 )
	{
		return r_forceScreenWidthCentimeters.GetFloat();
	}
	return glConfig.physicalScreenWidthInCentimeters;
}
