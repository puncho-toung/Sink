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

#include "TraceSkinCache.h"
#include "imgui.h"

#if defined(USE_INTRINSICS_SSE)
	#if MOC_MULTITHREADED
		#include "CullingThreadPool.h"
	#else
		#include "../libs/moc/MaskedOcclusionCulling.h"
	#endif
#endif

#include "RenderCommon.h"
#include "RenderSystem_init_local.h"

#include "sys/DeviceManager.h"

// RB begin
#if defined(_WIN32)

	// Vista OpenGL wrapper check
	#include "../sys/win32/win_local.h"
#endif
// RB end

// DeviceContext bypasses RenderSystem to work directly with this
idGuiModel* tr_guiModel;

idCVar r_maxSortedDrawSurfs( "r_maxSortedDrawSurfs", "262144", CVAR_RENDERER | CVAR_INTEGER, "the most ambient draw surfaces a view sorts; the surfaces above it are dropped and counted (the sort key has 18 bits for a surface's position)", 1, MAX_SORTED_DRAW_SURFS );

// functions that are not called every frame
glconfig_t	glConfig;

idCVar r_requestStereoPixelFormat( "r_requestStereoPixelFormat", "1", CVAR_RENDERER, "Ask for a stereo GL pixel format on startup" );
idCVar r_debugContext( "r_debugContext", "0", CVAR_RENDERER, "Enable various levels of context debug." );

#if defined( _WIN32 )
	idCVar r_graphicsAPI( "r_graphicsAPI", "vulkan", CVAR_RENDERER | CVAR_INIT | CVAR_ARCHIVE | CVAR_NEW, "Specifies the graphics api to use (vulkan, dx12)" );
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
idCVar r_windSway( "r_windSway", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-RR9: enable GPU procedural vertex wind sway for windSway and windTarp materials" );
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
idCVar r_skinProfile( "r_skinProfile", "0", CVAR_RENDERER | CVAR_INTEGER, "skinning telemetry: 0 = off, 1 = frontend/backend/RT counters and timers, 2 = also per-entity FNV-1a repeat-pose audit", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
idCVar r_frontendCensus( "r_frontendCensus", "0", CVAR_RENDERER | CVAR_BOOL, "WP-AD0: zero-alloc thread-safe frontend cull/light/model-job telemetry (logged once/sec)" );
idCVar r_areaEntityPack( "r_areaEntityPack", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD2: use 64 B cullHot rows, forward areaEntities[], contactedLights side table, and two-lane model batching" );
idCVar r_areaEntityVerify( "r_areaEntityVerify", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD2: verify packed area entity walks and contactedLights against stock lists (disabled in ID_RETAIL)" );
idCVar r_modelJobBatchSize( "r_modelJobBatchSize", "16", CVAR_RENDERER | CVAR_INTEGER | CVAR_NOCHEAT, "WP-AD2: small static entity count per parallel R_AddModelBatch job (1 disables batching)", 1, 256 );
idCVar r_poseBatchSort( "r_poseBatchSort", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NOCHEAT, "WP-AD2 B2.3: group and sort animator entity callbacks by poseSortKey in parallel R_RunPoseBatchJob" );
idCVar r_frontendPoseCache( "r_frontendPoseCache", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NOCHEAT, "WP-F1: enable poseVersion keepCachedPose, LOD pose caching, shared-rig joint reuse, and SsrRtPass pose-hash skip" );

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
// ---- WP-RR1: Direct PBR, glass GGX, 1x physical IBL/SSR calibration, probe contact floor & runtime PBR status ----
idCVar r_ssrWeightFix( "r_ssrWeightFix", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-RR1: evaluate SSR/RT taps and specular IBL in physical 1x HDR space before min(W, 0.9)" );
idCVar r_iblSpecularScale( "r_iblSpecularScale", "1.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-RR1: specular IBL multiplier under r_ssrWeightFix 1 (1.0 = physical 1x parity with probes & SSR; 3.0 = legacy comparison)", 0.0f, 10.0f );
idCVar r_specularScale( "r_specularScale", "1.25", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "Global PBR texture specular intensity multiplier across direct, SSR, and IBL paths", 0.0f, 4.0f );
idCVar r_roughnessScale( "r_roughnessScale", "0.88", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "Global PBR texture roughness multiplier (< 1.0 = smoother/glossier specular response)", 0.1f, 2.0f );
idCVar r_probeContactFloor( "r_probeContactFloor", "0.65", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-RR1: minimum probe parallax occlusion floor near walls (0.65 = soft short-range contact ramp; 0.0 = legacy full-box ramp)", 0.0f, 1.0f );
idCVar r_pbrStatusOverrides( "r_pbrStatusOverrides", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-RR1: enable per-entity ephemeral runtime PBR status overrides (wetness, blood, char, frost) in rpJointOffset.z" );
// ---- END WP-RR1 ----
// ---- WP-RR10: Dual-Phase FLOWMAP + Floating/Submerged Sludge & Dual Object-Space Ellipsoid Gore Cutouts ----
idCVar r_flowMap( "r_flowMap", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "WP-RR10: enable dual-phase flowmap advection and floating/submerged sludge on flowMap materials" );
idCVar r_woundCutouts( "r_woundCutouts", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "WP-RR10: enable dual bind-pose ellipsoid gore cutouts and wet-blood PBR rims" );
// ---- END WP-RR10 ----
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
idCVar r_particleEmissiveScale( "r_particleEmissiveScale", "2.0", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE, "HDR emissive multiplier for self-lit/additive particle quads (.prt / smoke trails, excludes FxVolumes)", 0.0f, 16.0f );
idCVar r_projectileEmissiveScale( "r_projectileEmissiveScale", "2.5", CVAR_RENDERER | CVAR_FLOAT | CVAR_ARCHIVE, "HDR emissive multiplier for self-lit/additive projectile visuals (bolts, fireballs, beams, explosions)", 0.0f, 16.0f );
// ---- END WP-E1 ----
// ---- WP-EMISSIVE-LIGHTS ( SFX-D13 ): Tier-1 zero-entity-slot shadow-casting emissive proxy lights ----
idCVar r_emissiveLights( "r_emissiveLights", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-EMISSIVE-LIGHTS: Tier-1 emissive proxy lights (0 = off, 1 = auto on proxy-baked/unbaked maps, 2 = force on)", 0, 2 );
idCVar r_emissiveLightMinArea( "r_emissiveLightMinArea", "64", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-EMISSIVE-LIGHTS: minimum coplanar cluster area (sq u) to spawn a proxy light", 1.0f, 65536.0f );
idCVar r_emissiveLightMaxClusterSpan( "r_emissiveLightMaxClusterSpan", "192", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-EMISSIVE-LIGHTS: maximum spatial span (u) of a proxy cluster before subdividing", 16.0f, 4096.0f );
idCVar r_emissiveLightCone( "r_emissiveLightCone", "138", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-EMISSIVE-LIGHTS: proxy spot cone full angle in degrees", 30.0f, 170.0f );
idCVar r_emissiveLightShadowSoftness( "r_emissiveLightShadowSoftness", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-EMISSIVE-LIGHTS: explicit proxy shadowSoftness (1.0 = crisp 256^2 PCF, 0 softness halvings)", 0.4f, 4.0f );
idCVar r_emissiveLightSpecular( "r_emissiveLightSpecular", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-EMISSIVE-LIGHTS: proxy direct specular (0 = diffuse-only, rectangular specular from SSR/envprobes; 1 = opt-in area specular)" );
idCVar r_emissiveLightMaxDist( "r_emissiveLightMaxDist", "1024", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "WP-EMISSIVE-LIGHTS: proxy maxVisDist culling/fade distance (u)", 64.0f, 16384.0f );
idCVar r_emissiveLightsVolumetric( "r_emissiveLightsVolumetric", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-EMISSIVE-LIGHTS: proxy volumetric fog injection (0 = never, 1 = auto)" );
// ---- END WP-EMISSIVE-LIGHTS ----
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

idCVar r_exposure( "r_exposure", "1.0", CVAR_ARCHIVE | CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "HDR exposure or LDR brightness [-4.0 .. 4.0]", -4.0f, 4.0f );
idCVar r_tonemapCurve( "r_tonemapCurve", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_INTEGER | CVAR_NEW, "tonemapping curve: 0 = Legacy (Reinhard+ACES+Finish), 1 = AgX Doom Punchy (default), 2 = Stock AgX Base, 3 = Stock ACES 1.0 (RRT+ODT), 4 = Uchimura GT + Crosstalk", 0, 4 );
idCVar r_tonemapAgxPower( "r_tonemapAgxPower", "1.3", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT | CVAR_NEW, "AgX Doom Punchy shadow/contrast CDL power (r_tonemapCurve 1)", 0.8f, 2.0f );
idCVar r_tonemapAgxSat( "r_tonemapAgxSat", "1.30", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_FLOAT | CVAR_NEW, "AgX Doom Punchy saturation CDL factor (r_tonemapCurve 1)", 0.5f, 2.0f );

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


DeviceManager* deviceManager = NULL;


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
				// Always reset base render crop immediately so the first frame after resize
				// cannot compute negative scissor/viewport offsets when height grows.
				tr.currentRenderCrop = 0;
				tr.renderCrops[0].x1 = 0;
				tr.renderCrops[0].y1 = 0;
				tr.renderCrops[0].x2 = Max( 0, renderSystem->GetWidth() - 1 );
				tr.renderCrops[0].y2 = Max( 0, renderSystem->GetHeight() - 1 );

				const bool isHeadless = ( deviceManager != nullptr && deviceManager->IsHeadless() );
				if( !isHeadless )
				{
					Framebuffer::ResizeFramebuffers();
					ImGuiHook::NotifyDisplaySizeChanged( renderSystem->GetWidth(), renderSystem->GetHeight() );
				}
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
		// Never attempt display enumeration or fullscreen safe-mode fallback in headless / render-bridge mode
		if( ( common != nullptr && common->IsRenderBridge() ) || ( deviceManager != nullptr && deviceManager->IsHeadless() ) )
		{
			break;
		}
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

extern void R_LightGridVerify_f( const idCmdArgs& args );
extern void R_LightGridTranscode_f( const idCmdArgs& args );
extern void R_LightSetsPack_f( const idCmdArgs& args );
extern void R_LightSetsVerify_f( const idCmdArgs& args );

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
	cmdSystem->AddCommand( "procVerifyBinary", R_ProcVerifyBinary_f, CMD_FL_RENDERER, "verifies UBC1 BPRC v2 round-trip, zero-copy slab invariants, O(1) NODE seek, cook-recipe invalidation, and malformed-buffer fuzz rejection" );
	cmdSystem->AddCommand( "procDumpText", R_ProcDumpText_f, CMD_FL_RENDERER, "dumps a UBC1 BPRC v2 file summary/text representation: procDumpText <inPath> [outPath]" );
	cmdSystem->AddCommand( "lightGridVerify", R_LightGridVerify_f, CMD_FL_RENDERER, "verifies UBC1 BLGR v2 round-trip parity and malformed-buffer fuzz rejection" );
	cmdSystem->AddCommand( "lightGridTranscode", R_LightGridTranscode_f, CMD_FL_RENDERER, "losslessly transcodes loaded light grid to UBC1 BLGR v2: lightGridTranscode [outPath]" );
	cmdSystem->AddCommand( "lightSetsPack", R_LightSetsPack_f, CMD_FL_RENDERER, "losslessly packs loaded light sets to UBC1 LSET v3: lightSetsPack [outPath]" );
	cmdSystem->AddCommand( "lightSetsVerify", R_LightSetsVerify_f, CMD_FL_RENDERER, "verifies UBC1 LSET v3 parity (vs loaded/legacy area*_sets.bin) and malformed-buffer fuzz rejection: lightSetsVerify [lsetPath]" );
	cmdSystem->AddCommand( "listModes", R_ListModes_f, CMD_FL_RENDERER, "lists all video modes" );
	cmdSystem->AddCommand( "reloadSurface", R_ReloadSurface_f, CMD_FL_RENDERER, "reloads the decl and images for selected surface" );
	cmdSystem->AddCommand( "fxVolumeSet", R_FxVolumeSet_f, CMD_FL_RENDERER, "inspects or overrides live WP-SPRITE-FX 3D FX volumes" );
	cmdSystem->AddCommand( "editFxVolumes", ImGuiTools::Cmd_EditFxVolumes_f, CMD_FL_RENDERER | CMD_FL_TOOL, "toggles the in-game ImGui FX Volume live-tweaker" );
	cmdSystem->AddCommand( "skinCensus", R_SkinCensus_f, CMD_FL_RENDERER, "prints skinning and animation telemetry census: skinCensus [reset|N]" );
	cmdSystem->AddCommand( "traceSkinCacheStats", R_TraceSkinCacheStats_f, CMD_FL_RENDERER, "prints or resets WP-CQ3 traceSkinCache_t statistics: traceSkinCacheStats [reset]" );
	cmdSystem->AddCommand( "frontendCensus", R_FrontendCensus_f, CMD_FL_RENDERER, "prints or resets WP-AD0 frontend cull/light/model census: frontendCensus [reset]" );
	cmdSystem->AddCommand( "testWorldSplats", R_TestWorldSplats_f, CMD_FL_RENDERER | CMD_FL_CHEAT, "WP-RR11: project N organic world-atlas splats onto nearby surfaces: testWorldSplats <count> [type 0..7]" );
	cmdSystem->AddCommand( "clearWorldSplats", R_ClearWorldSplats_f, CMD_FL_RENDERER | CMD_FL_CHEAT, "WP-RR11: clear all world-atlas splats" );
	cmdSystem->AddCommand( "worldSplatInfo", R_WorldSplatInfo_f, CMD_FL_RENDERER, "WP-RR11: print world-atlas splat tile, page, upload, and RLE telemetry" );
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
	extern void R_WorldSplatsShutdownWorlds();
	if( deviceManager != NULL && deviceManager->GetDevice() != NULL )
	{
		deviceManager->GetDevice()->waitForIdle();		// as at a bake's end ( Neon's read of the fixes 2 )
	}
	R_LightSetsShutdownWorlds();
	R_WorldSplatsShutdownWorlds();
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
	// WP-SFX5 (F2 P1-14): refresh active AA/MSAA/supersample config & framebuffers before warming pipelines
	R_SupersampleFrameDecide();
	R_SupersampleSetHeld( tr.superSampleQuarters, tr.superSampleTaa, tr.superSampleWindow[0], tr.superSampleWindow[1] );
	R_MsaaSetHeld( tr.msaaSamples );
	if( R_SupersampleImagesStale() || R_MsaaTargetsStale() )
	{
		if( deviceManager != NULL && deviceManager->GetDevice() != NULL )
		{
			deviceManager->GetDevice()->waitForIdle();
		}
		Framebuffer::ResizeFramebuffers();
	}
	backEnd.CheckCVars();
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
