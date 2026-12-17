/*
===========================================================================

The System Options panel's table ( SystemOptionsPanel.cpp includes it once ): the sections, their column, and their
rows in order. A row names its cvar; a cvar this build does not have hides the row. Ranges are the bar's: a typed
value may go to the cvar's own bounds, or stays in the bar's range where the cvar has none.

Written from a survey of the renderer ( 2026-11-26 ): each row's cvar is read where its row says it takes effect.
Left out on purpose: debug, test and comparison cvars; a map's own fog media ( height fog, dust: fog is placed
volumes, the owner's rule of 2026-11-22 ); black and white points ( the owner keeps today's contrast, 2026-11-26 );
cvars this tree never reads ( r_useTrilinearFiltering, r_hdrKey ) or that do nothing ( r_gamma and
r_brightness, a hardware ramp; r_motionBlur, compiled out ). There is no eye adaptation ( WP-J1, the owner's word ).

===========================================================================
*/

static const optionChoice_t choicesFrameRate[] =
{
	{ 60, "60 FPS" },
	{ 120, "120 FPS" },
};

static const optionChoice_t choicesVSync[] =
{
	{ 0, "Off" },
	{ 1, "Adaptive" },
	{ 2, "On" },
};

static const optionChoice_t choicesOverlay[] =
{
	{ 0, "Off" },
	{ 1, "Frame Rate" },
	{ 2, "Frame Timings" },
	{ 3, "Detailed Timings" },
};

// ---- the owner's word ( 2026-11-28 ): anisotropic filtering in the menu. r_textureAnisotropy ( r_maxAnisotropicFiltering in
// C++, renamed in the console so a saved old default of 8 does not apply ) is read where an image's sampler is made and by the
// lit passes' common samplers ( made at 16 before, whatever the cvar said; its default is 16, so the lit picture is the same
// and the images' own samplers go from 8 to 16 ); a change makes both again at the end of the frame ( idRenderBackend::CheckCVars ), so the
// row takes effect at once. 16 is the most a graphics card offers ( Vulkan's and D3D12's limit ) ----
static const optionChoice_t choicesAnisotropy[] =
{
	{ 1, "Off" },
	{ 2, "2x" },
	{ 4, "4x" },
	{ 8, "8x" },
	{ 16, "16x" },
};

// ---- TRACK J ( WP-J32 ): SMAA removed and supersampling built ( the owner's word, plan row 367 ). Off is the value 0, set
// from the console: shown, not offered ( the panel's Left / Right step takes a list in any order ) ----
// ---- TRACK J ( WP-J17 ): the owner's ruling of 2026-11-28: the Method row is Yes ( MSAA + TAA; the default until 2026-12-05, then MSAA, the owner's setting ), MSAA, SSAA,
// TAA; the Samples row ( r_msaa ) for Yes and MSAA, the Supersampling row for SSAA alone ----
static const optionChoice_t choicesAntiAliasing[] =
{
	{ ANTI_ALIASING_MSAA_TAA, "Yes" },
	{ ANTI_ALIASING_MSAA, "MSAA" },
	{ ANTI_ALIASING_SSAA, "SSAA" },
	{ ANTI_ALIASING_TAA, "TAA" },
};
static const optionChoice_t shownAntiAliasing[] =
{
	{ ANTI_ALIASING_NONE, "Off ( console )" },
};
static const int TAA_MODES = V( ANTI_ALIASING_TAA ) | V( ANTI_ALIASING_MSAA_TAA );
static const int SUPERSAMPLE_MODES = V( ANTI_ALIASING_SSAA );
static const int MSAA_MODES = V( ANTI_ALIASING_MSAA_TAA ) | V( ANTI_ALIASING_MSAA );
// the Samples row: r_msaa. A count the graphics card cannot make for the scene's formats is greyed out ( phase B ), and one
// the memory cap r_msaaMaxMB halves at the window's size ( 8x at 3840 x 2160 at the default cap; the reviews of phase B ),
// each with its reason; typed in the console such a count runs as the one it falls to ( the console says so, msaaInfo shows it )
extern const char* R_MsaaCountUnavailable( int samples );
static const optionChoice_t choicesMsaa[] =
{
	{ 2, "2x" },
	{ 4, "4x" },
	{ 8, "8x" },
};
static const optionChoice_t shownMsaa[] =
{
	{ 3, "2x ( console: 3 )" },
	{ 5, "4x ( console: 5 )" },
	{ 6, "4x ( console: 6 )" },
	{ 7, "4x ( console: 7 )" },
};
// ---- END TRACK J ----

// the Supersampling row: r_supersample in quarters an axis ( OPTF_QUARTERS ). The names count pixels ( the owner's
// ruling of plan row 363 ): 2x is 1.5 an axis, 4x is 2. 1.5x ( 1.25 an axis ) is not offered: the package's measure found it
// blurrier than TAA alone; other factors are set from the console and shown by name
static const optionChoice_t choicesSupersample[] =
{
	{ 6, "2x" },
	{ 8, "4x" },
};
static const optionChoice_t shownSupersample[] =
{
	{ 4, "1x ( console )" },
	{ 5, "1.5x ( console )" },
	{ 7, "3x ( console )" },
};
// ---- END TRACK J ----

static const optionChoice_t choicesHistoryTaps[] =
{
	{ 5, "Fast ( 5 taps )" },
	{ 9, "Full ( 9 taps )" },
};

static const optionChoice_t choicesCRT[] =
{
	{ 0, "Off" },
	{ 1, "Mattias" },
	{ 2, "NewPixie" },
	{ 3, "Advanced" },
};

static const optionChoice_t choicesCRTCurvature[] =
{
	{ 0, "Flat" },
	{ 2, "Curved" },
};

static const optionChoice_t choicesRenderMode[] =
{
	{ 0, "Doom 3" },
	{ 1, "2-bit" },
	{ 2, "2-bit Hi" },
	{ 3, "Commodore 64" },
	{ 4, "Commodore 64 Hi" },
	{ 5, "Amstrad CPC 6128" },
	{ 6, "Amstrad CPC 6128 Hi" },
	{ 7, "Sega Genesis" },
	{ 8, "Sega Genesis Hi" },
	{ 9, "Sony PSX" },
};

static const optionChoice_t choicesShadows[] =
{
	{ 0, "On" },
	{ 1, "Off" },
};

static const optionChoice_t choicesShadowSamples[] =
{
	{ 1, "1 ( hard )" },
	{ 4, "4" },
	{ 8, "8" },
	{ 12, "12" },
	{ 16, "16" },
	{ 24, "24" },
	{ 32, "32" },
};

static const optionChoice_t choicesCascades[] =
{
	{ 0, "1" },
	{ 1, "2" },
	{ 2, "3" },
	{ 3, "4" },
	{ 4, "5" },
};

static const optionChoice_t choicesShadowCache[] =
{
	{ 0, "Off" },
	{ 1, "Sun Window" },
	{ 2, "Full" },
};

static const optionChoice_t choicesShadowCacheSize[] =
{
	{ 4096, "4096 ( 64 MiB )" },
	{ 8192, "8192 ( 256 MiB )" },
};

static const optionChoice_t choicesBloodReflections[] =
{
	{ 0, "Static" },
	{ 1, "Dynamic ( SSR )" },
};

// ---- GTAO ( 2026-12-03 ): the Ambient Occlusion section's lists. The occlusion is GTAO ( Passes/GtaoPass.h; the SSAO it
// replaced is removed, the owner's order ). A row that reads By Quality or -1 follows the Quality row ----
static const optionChoice_t choicesGtaoQuality[] =
{
	{ 0, "Low" },
	{ 1, "Medium" },
	{ 2, "High" },
	{ 3, "Ultra" },
};

static const optionChoice_t choicesGtaoResolution[] =
{
	{ -1, "By Quality" },
	{ 0, "Full" },
	{ 1, "Half ( Checkerboard )" },
	{ 2, "Quarter" },
};

static const optionChoice_t choicesGtaoSearch[] =
{
	{ -1, "By Quality" },
	{ 0, "Horizons" },
	{ 1, "Visibility Bitmasks" },
};

static const optionChoice_t choicesGtaoDenoise[] =
{
	{ -1, "By Quality" },
	{ 0, "None" },
	{ 1, "Spatial" },
	{ 2, "Temporal" },
	{ 3, "Spatial + Temporal" },
};

static const optionChoice_t choicesGtaoKernel[] =
{
	{ -1, "By Quality" },
	{ 0, "3 x 3 Edge-Aware" },
	{ 1, "Surface-Aligned" },
};

static const optionChoice_t choicesGtaoPasses[] =
{
	{ -1, "By Quality" },
	{ 1, "Sharp" },
	{ 2, "Medium" },
	{ 3, "Soft" },
};

static const optionChoice_t choicesGtaoUpscale[] =
{
	{ -1, "By Quality" },
	{ 0, "Bilateral" },
	{ 1, "Lanczos" },
};

static const optionChoice_t choicesGtaoThickness[] =
{
	{ 0, "Uniform" },
	{ 1, "Linear" },
};

static const optionChoice_t choicesGtaoWeapon[] =
{
	{ 0, "Receives and Casts" },
	{ 1, "Casts Only" },
	{ 2, "Receives Only" },
	{ 3, "Excluded" },
};
// ---- GTAO end ----

// TRACK K ( WP-K6 ): the blood stage's strength
static const optionChoice_t choicesBloodTone[] =
{
	{ 1, "By Angle ( Fresnel )" },
	{ 0, "Classic" },
};

static const optionChoice_t choicesFogQuality[] =
{
	{ -1, "Custom" },
	{ 0, "Low" },
	{ 1, "Medium" },
	{ 2, "High" },
};

// greyed-out reasons, shared by many rows
static const char* NEEDS_DOOM3_MODE = "Needs the render mode Doom 3 ( Retro Looks ).";
static const char* NEEDS_TAA = "Needs Yes or TAA.";		// TRACK J ( WP-J32 ): Yes runs TAA too
static const char* NEEDS_SSAA = "Needs SSAA.";		// TRACK J ( WP-J32; WP-J17: SSAA alone )
static const char* NEEDS_MSAA = "Needs Yes or MSAA.";		// TRACK J ( WP-J17 )
static const char* NEEDS_BLOOM = "Needs Bloom on.";
// ---- WP-J21, WP-J24: the bloom's gate and its convolution ----
static const char* NEEDS_FFT = "Needs Fourier Bloom on.";
static const char* NEEDS_EMITTERS = "Needs Bloom From set to Emitters and Fog.";	// WP-J27
static const char* NEEDS_SPIKES = "Needs the Diffraction Spikes shape.";
static const char* NEEDS_GLOW_SHAPE = "Needs the Inverse Square Glow shape.";

static const optionChoice_t choicesBloomSource[] =
{
	{ 1, "Emitters and Fog" },
	{ 0, "Everything Bright" },
};

static const optionChoice_t choicesBloomWeapon[] =
{
	{ -1, "As Bloom From" },
	{ 1, "Glows" },
	{ 0, "No Glow" },
};

static const optionChoice_t choicesBloomQuality[] =
{
	{ 0, "Low" },
	{ 1, "Medium" },
	{ 2, "High" },
};

static const optionChoice_t choicesBloomShape[] =
{
	{ 0, "Diffraction Spikes" },
	{ 1, "Inverse Square Glow" },
};
// ---- END WP-J21, WP-J24 ----
static const char* NEEDS_SHADOWS = "Needs Shadows on.";
static const char* NEEDS_FOG = "Needs Volumetric Fog on.";
// ---- MS ( P1 ) ----
static const optionChoice_t choicesDiffuseModel[] =
{
	{ 0, "Lambert" },
	{ 1, "Oren-Nayar" },
	{ 2, "Minnaert" },
	{ 3, "Chan" },
	{ 4, "Burley" },
};
static const char* NEEDS_OREN_NAYAR = "Needs the Oren-Nayar diffuse model.";
static const char* NEEDS_MINNAERT = "Needs the Minnaert diffuse model.";
static const char* NEEDS_CHAN = "Needs the Chan diffuse model.";
static const char* NEEDS_BURLEY = "Needs the Burley diffuse model.";
static const char* NEEDS_SPECAA = "Needs Highlight Antialiasing on.";		// MS ( T1 strength )
static const char* NEEDS_NORMAL_VARIANCE = "Needs Distant Bump Roughness on.";		// TRACK J ( WP-J12b )
// ---- END MS ----

#ifdef _WIN32
static const char* DisabledNotVulkan()
{
	return idStr::Icmp( cvarSystem->GetCVarString( "r_graphicsAPI" ), "vulkan" ) != 0 ? "Needs Graphics API set to Vulkan." : NULL;
}

static const char* DisabledNotDX12()
{
	return idStr::Icmp( cvarSystem->GetCVarString( "r_graphicsAPI" ), "vulkan" ) == 0 ? "Needs Graphics API set to DirectX 12." : NULL;
}
#endif

static int GtaoQuality()
{
	return idMath::ClampInt( 0, 3, cvarSystem->GetCVarInteger( "r_gtaoQuality" ) );
}

static int GtaoUsedResolution()
{
	const int res = cvarSystem->GetCVarInteger( "r_gtaoResolution" );
	if( res >= 0 )
	{
		return idMath::ClampInt( 0, 2, res );
	}
	const int q = GtaoQuality();
	return ( q == 0 ) ? 2 : ( ( q == 1 ) ? 1 : 0 );
}

static const char* DisabledGtaoBitmask()
{
	const int bm = cvarSystem->GetCVarInteger( "r_gtaoBitmask" );
	const bool on = ( bm >= 0 ) ? ( bm != 0 ) : ( GtaoQuality() == 3 );
	return on ? NULL : "Needs Search at Visibility Bitmasks ( or Quality Ultra ).";
}

static const char* DisabledGtaoQuarter()
{
	return ( GtaoUsedResolution() == 2 ) ? NULL : "Needs Quarter resolution ( or Quality Low ).";
}

static const char* DisabledGtaoSpatialKernel()
{
	const int denoise = cvarSystem->GetCVarInteger( "r_gtaoDenoise" );
	const bool spatial = ( denoise >= 0 ) ? ( ( denoise & 1 ) != 0 ) : true;
	if( !spatial )
	{
		return "Needs spatial denoising.";
	}
	const bool temporal = ( denoise >= 0 ) ? ( ( denoise & 2 ) != 0 ) : true;
	const int rawPasses = cvarSystem->GetCVarInteger( "r_gtaoSpatialPasses" );
	const int passes = ( rawPasses > 0 ) ? idMath::ClampInt( 1, 3, rawPasses ) : ( ( GtaoQuality() == 3 ) ? 2 : 1 );
	if( GtaoUsedResolution() == 1 && temporal && passes < 2 )
	{
		return "Needs Full or Quarter resolution, or Spatial Strength at Medium or Soft.";
	}
	return NULL;
}

static const char* GtaoSpatialPassesUnavailable( const int value )
{
	const int denoise = cvarSystem->GetCVarInteger( "r_gtaoDenoise" );
	const bool spatial = ( denoise >= 0 ) ? ( ( denoise & 1 ) != 0 ) : true;
	const bool temporal = ( denoise >= 0 ) ? ( ( denoise & 2 ) != 0 ) : true;
	if( value == 1 && spatial && !temporal && GtaoUsedResolution() == 1 )
	{
		return "Half resolution without temporal denoising runs at least Medium ( 2 passes ).";
	}
	return NULL;
}

static const char* GtaoAutoCountBox( const int value )
{
	if( value > 0 )
	{
		return PanelText( "%d", value );
	}
	const int q = GtaoQuality();
	const int used = ( q == 3 ) ? 4 : ( ( q == 2 ) ? 3 : 2 );
	return PanelText( "Auto: %d", used );
}

static int FogUsedColumnPixels( const int wanted )
{
	const int width = ( renderSystem != NULL ) ? Max( 1, renderSystem->GetWidth() ) : 1920;
	const int height = ( renderSystem != NULL ) ? Max( 1, renderSystem->GetHeight() ) : 1080;
	const int slices = idMath::ClampInt( 8, 256, cvarSystem->GetCVarInteger( "r_volumetricFogSlices" ) );
	int col = idMath::ClampInt( 4, 64, wanted );
	while( col < 64 && ( int64 )( ( width + col - 1 ) / col ) * ( ( height + col - 1 ) / col ) * slices > ( 4 << 20 ) )
	{
		col++;
	}
	return col;
}

static const char* FogColumnBox( const int value )
{
	const int used = FogUsedColumnPixels( value );
	return ( used != value ) ? PanelText( "%d \xE2\x86\x92 %d", value, used ) : PanelText( "%d", value );
}

static const char* FogColumnNote()
{
	const int wanted = cvarSystem->GetCVarInteger( "r_volumetricFogColumnPixels" );
	const int used = FogUsedColumnPixels( wanted );
	return ( used != wanted ) ? PanelText( "Runs as %d px at this resolution and slice count ( 4M-froxel cap ).", used ) : NULL;
}

static const char* TaaMotionWeightNote()
{
	const float newWeight = cvarSystem->GetCVarFloat( "r_taaNewFrameWeight" );
	const float motionWeight = cvarSystem->GetCVarFloat( "r_taaMotionFrameWeight" );
	return ( motionWeight < newWeight - 1e-4f ) ? PanelText( "Runs as %.2f ( at least the new frame's weight, 1 - TAA Strength ).", newWeight ) : NULL;
}

/*
========================
BuildTable
========================
*/
static void BuildTable()
{
	if( rows.Num() > 0 )
	{
		return;
	}

	//
	// left column
	//

	AddSection( "Display", 0 );
	Special( "Display Mode", "r_fullscreen", "r_vidMode", SPECIAL_DISPLAY_MODE, 0, 0, 0 ).Flags( OPTF_NO_REVERT ).Summary( "" )
	.Desc( "A window, the borderless fullscreen, or an exclusive fullscreen mode of a monitor. An exclusive mode asks to be kept, and goes back by itself after twenty seconds." );
#ifdef _WIN32
	Special( "Graphics API", "r_graphicsAPI", NULL, SPECIAL_RENDER_API, 0, 0, 0 ).Flags( OPTF_RESTART )
	.Desc( "The graphics API the engine starts with." );
#endif
	Choice( "Vertical Sync", "r_swapInterval", choicesVSync ).Summary( "VSync" )
	.Desc( "Off: the lowest latency, and the picture may tear. Adaptive: waits for the screen, and tears when a frame is late ( DirectX 12 has no such mode: it waits for the screen as On does, and never tears ). On: always waits for the screen." );
	Toggle( "Tear-Free Without VSync", "r_vkPreferFastSync" ).Flags( OPTF_RESTART | OPTF_ADVANCED ).Parent( "r_swapInterval", V( 0 ), "Needs Vertical Sync off." )
#ifdef _WIN32
	.Disabled( DisabledNotVulkan )
#endif
	.Desc( "With Vertical Sync off, Vulkan shows the newest finished frame without tearing ( mailbox ) instead of at once with tearing." );
	Choice( "Frame Rate", "com_engineHz", choicesFrameRate ).Flags( OPTF_RESTART )
	.Desc( "How many times a second the game runs and draws. Match the screen: 120 on a 60 Hz screen judders." );
#ifdef _WIN32
	SliderInt( "Max Frame Latency", "r_dxMaxFrameLatency", 0, 3, 1, "%d frames" ).Flags( OPTF_RESTART | OPTF_ADVANCED ).Disabled( DisabledNotDX12 )
	.Desc( "How many frames the CPU may queue ahead on DirectX 12. 1 gives the lowest input latency; 0 leaves it to the driver." );
#endif
	Choice( "Performance Overlay", "com_showFPS", choicesOverlay )
	.Desc( "The frame rate, or the frame, light and memory timings, over the game." );

	AddSection( "Brightness & Ambient", 0 );
	Special( "Brightness", "r_exposure", "r_lightScale", SPECIAL_BRIGHTNESS, 0.0f, 100.0f, 1.0f ).Summary( "Brightness" )
	.Desc( "Brightens the whole picture: the exposure and the lights move together. The bloom's threshold is in exposed units, so a brighter picture also glows more." );
	Slider( "Ambient Light", "r_forceAmbient", 0.0f, 1.0f, 0.01f, "%.2f" ).Summary( "Ambient" )
	.Desc( "An even fill light, so that unlit corners are not pure black; the reflections' ambient rides on it. 0 is classic Doom 3 darkness." );

	AddSection( "Anti-Aliasing", 0 );
	// ---- TRACK J ( WP-J32 ): Off is shown by name; the factor's value is in the header only where its row acts
	// ( OPTF_SUMMARY_LIVE ); every row takes effect at once ( the targets are made again at the head of the next frame ) ----
	// ---- TRACK J ( WP-J17 ): the owner's four methods, Yes ( MSAA + TAA ), MSAA, SSAA, TAA; Samples acts for Yes and MSAA,
	// Supersampling for SSAA ----
	Choice( "Method", "r_antiAliasing", choicesAntiAliasing ).Shown( shownAntiAliasing ).Summary( "" ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Smooths jagged edges. Yes: MSAA and TAA together, the crisp edges of MSAA with TAA's steadiness in motion. MSAA: several samples at every edge, resolved within the frame: nothing carried between frames, no blur; it smooths the edges of geometry, not the shimmer inside surfaces. SSAA: supersampling alone, the whole scene drawn at more pixels and averaged down. TAA: averages jittered frames over time, the cheapest. Off is set from the console ( r_antiAliasing 0 )." );
	Choice( "Samples", "r_msaa", choicesMsaa ).Shown( shownMsaa ).Flags( OPTF_SUMMARY_LIVE ).Summary( "" ).Parent( "r_antiAliasing", MSAA_MODES, NEEDS_MSAA ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Available( R_MsaaCountUnavailable )
	.Desc( "MSAA's samples a pixel: more give smoother edges and thin lines at more cost to the graphics card. 4x is the default; 8x costs about twice 4x. A count the card cannot make, or one whose images would pass the memory cap at this window's size, is greyed out, with the reason under the pointer." );
	Choice( "Supersampling", "r_supersample", choicesSupersample ).Shown( shownSupersample ).Flags( OPTF_QUARTERS | OPTF_SUMMARY_LIVE ).Summary( "" ).Parent( "r_antiAliasing", SUPERSAMPLE_MODES, NEEDS_SSAA ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Draws the scene at more pixels than the window and averages them down: 2x is 1.5 times the width and the height, 4x twice. The cost is the graphics card's: 2x costs about as much as everything else in the frame, 4x more." );
	// ---- END TRACK J ----
	Choice( "Texture Filtering", "r_textureAnisotropy", choicesAnisotropy )
	.Desc( "Anisotropic filtering: floors and walls seen at a shallow angle stay sharp into the distance instead of blurring. 16x is the default; lower is softer in the distance and a little cheaper for the graphics card. It works on textures, which MSAA does not touch, and takes effect at once." );
	// ---- MS ( P1, lane M ): moved here from Lighting & Shading with the highlight rows ( the owner, 2026-12-01 ) ----
	Toggle( "Sharper Texture Mips", "image_mipFilter" ).Flags( OPTF_MAP_RELOAD )
	.Desc( "Builds the smaller copies of textures that have a source picture with correct colour, no darkening with distance, chains down to 1 x 1, fences and leaves that keep their holes and wires, and a crisper filter. Shipped textures without a source keep their shipped copies. Takes effect for textures loaded afterwards; the console's reloadImages applies it now." );
	// ---- END MS ----
	// ---- MS ( P1 ): the highlight rows, moved here from Lighting & Shading ( the owner, 2026-12-01: "under the AA tab instead
	// of being lumped with the shading models" ) ----
	Toggle( "Highlight Antialiasing", "r_specularAA" )
	.Desc( "Widens specular roughness where the shading normal turns steeply across a pixel, reducing highlight shimmer on bumpy surfaces; acts on highlights only ( texture colour shimmer is untouched ) and is best judged in MSAA mode while moving." );
	// ---- MS ( T1 strength, 2026-11-30 ) ----
	Slider( "Highlight Antialiasing Strength", "r_specularAAStrength", 0.25f, 2.0f, 0.05f, "%.2f" ).Parent( "r_specularAA", V( 1 ), NEEDS_SPECAA ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How much Highlight Antialiasing widens a highlight for a given turn of the bump across a pixel: 1 is the standard filter; higher calms the sparkle of bumpy surfaces further and spreads their finest glints into a broader sheen ( their average brightness stays about the same ), lower keeps more glint and more sparkle. The widening stays capped, so even at 2 bumpy surfaces keep a highlight." );
	// ---- END MS ----
	// ---- TRACK J ( WP-J12 ) ----
	Toggle( "Distant Bump Roughness", "image_normalVariance" ).Flags( OPTF_MAP_RELOAD )
	.Desc( "Bakes the bumpiness that the smaller copies of a normal map lose into the normal map itself ( your own textures carry it inside, written when the texture is converted; shipped textures get a side file beside each one, made the first time it loads ) and widens distant bumpy highlights by it, so far surfaces stop sparkling or reading as polished. Works together with Highlight Antialiasing under one shared limit. Textures that already carry it switch at once; the others take it at the next map load, or now with the console's reloadImages." );
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J12b ): back as an option, off by default ( 2026-12-01 ) ----
	Toggle( "Stretched Distant Highlights", "r_normalVarianceAniso" ).Parent( "image_normalVariance", V( 1 ), NEEDS_NORMAL_VARIANCE )
	.Desc( "Shapes the same distant widening by the direction of the bumps, so ridged, grooved or brushed metal keeps a long highlight across its ridges at a distance instead of a round blur. It costs about a tenth of a millisecond a frame at the default resolution, because the default shaders then give way to the option shaders." );
	// ---- END TRACK J ----
	Toggle( "Anisotropic Highlights", "r_anisotropicSpecular" )
	.Desc( "Stretches highlights and probe reflections across the grain on brushed metal, hair and other materials with the anisotropy keyword." );
	// ---- END MS ----
	Slider( "TAA Strength", "r_taaNewFrameWeight", 0.5f, 0.96f, 0.01f, "%.2f" ).Flags( OPTF_INVERT ).Summary( "Strength" ).Parent( "r_antiAliasing", TAA_MODES, NEEDS_TAA ).Parent( "r_useTemporalAA", V( 1 ), "Off while r_useTemporalAA is 0: set it to 1 in the console." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How much of the past frames a pixel keeps: stronger is smoother and steadier, weaker is sharper in motion and shimmers more. It is 1 less the new frame's weight." );
	Slider( "TAA Sharpening", "r_taaSharpen", 0.0f, 0.5f, 0.01f, "%.2f" ).Summary( "Sharpen" ).Parent( "r_antiAliasing", TAA_MODES, NEEDS_TAA ).Parent( "r_useTemporalAA", V( 1 ), "Off while r_useTemporalAA is 0: set it to 1 in the console." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "A slight sharpening of what is shown, never of the history. 0.15 measured best; above about 0.35 it adds contrast the scene does not have." );
	Slider( "Sharpness in Motion", "r_taaMotionFrameWeight", 0.0f, 0.6f, 0.01f, "%.2f" ).Flags( OPTF_ADVANCED ).Note( TaaMotionWeightNote ).Parent( "r_antiAliasing", TAA_MODES, NEEDS_TAA ).Parent( "r_useTemporalAA", V( 1 ), "Off while r_useTemporalAA is 0: set it to 1 in the console." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Takes more of the new frame where a moving camera reads the history between its pixels: higher is sharper while turning and less steady. Below the new frame's weight it does nothing." );
	Slider( "Ghosting Clamp", "r_taaClampingFactor", 0.5f, 2.0f, 0.05f, "%.2f" ).Flags( OPTF_ADVANCED ).Parent( "r_antiAliasing", TAA_MODES, NEEDS_TAA ).Parent( "r_useTemporalAA", V( 1 ), "Off while r_useTemporalAA is 0: set it to 1 in the console." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How far the history may stray from the current frame: lower cuts ghost trails and flickers more, higher is steadier and smears moving things." );
	Toggle( "Keep Thin Detail", "r_taaClampCenter" ).Flags( OPTF_ADVANCED ).Parent( "r_antiAliasing", TAA_MODES, NEEDS_TAA ).Parent( "r_useTemporalAA", V( 1 ), "Off while r_useTemporalAA is 0: set it to 1 in the console." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "One-pixel lines, lights and fine texels keep their history instead of being pulled toward their neighbours: thin detail stays bright and steady." );
	Choice( "History Filter", "r_taaHistoryTaps", choicesHistoryTaps ).Flags( OPTF_ADVANCED ).Parent( "r_antiAliasing", TAA_MODES, NEEDS_TAA ).Parent( "r_useTemporalAA", V( 1 ), "Off while r_useTemporalAA is 0: set it to 1 in the console." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "The taps of the history read: 5 leaves out four corner taps that add almost nothing; 9 is the full filter of before the repair." );

	AddSection( "Bloom", 0 );
	Toggle( "Bloom", "r_bloom" ).Summary( "" ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Bright lamps and emitters glow. Off is the crisp picture with no glow at all." );
	Choice( "Bloom From", "r_bloomSource", choicesBloomSource ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Emitters and Fog: only what gives light glows ( lamps, screens, fire, flashes, and fog a light lights ), by the same threshold and strength. Everything Bright: anything above the threshold glows, lit walls and highlights included." );
	Slider( "Strength", "r_bloomGlow", 0.0f, 1.0f, 0.01f, "%.2f" ).Summary( "Strength" ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How bright the glow is; 0 draws none. 0.35, the owner's setting, is the default." );
	Slider( "Tail", "r_bloomGlowTail", 0.25f, 1.0f, 0.01f, "%.2f" ).Summary( "Tail" ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How far the glow reaches: low is a tight glow, 1 a wide halo. The owner's setting is 0.34. Under Fourier Bloom: the shaped glow's share of the bloom ( a third at 0.34 ); Spike Length or Glow Radius sets its reach." );
	Toggle( "Fourier Bloom", "r_bloomFFT" ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "The glow's tail is one convolution with a shaped kernel by a fast Fourier transform: diffraction spikes or an inverse-square glow. Off is the chain of half-size blurs." );
	Choice( "Quality", "r_bloomFFTQuality", choicesBloomQuality ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "The convolution's field: Low is the fastest and softest, High the sharpest spikes, for screenshots ( about a tenth of a millisecond more than Medium ).");
	Choice( "Shape", "r_bloomFFTShape", choicesBloomShape ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Diffraction Spikes: the starburst a camera's aperture makes round a bright light. Inverse Square Glow: a soft round glow that falls off with distance." );
	Slider( "Hot Boost", "r_bloomHotBoost", 0.0f, 8.0f, 0.1f, "%.1f stops" ).Parent( "r_bloomSource", V( 1 ), NEEDS_EMITTERS ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Makes an emitter's hottest pixels this many stops brighter for the shaped glow alone, so its spikes or glow reach further; the light itself and its tight core do not change, and the HDR Whitepoint still holds. The same near and far. 0 is off; 3 by default. A light can have its own in the light editor's Bloom tab." );
	Slider( "Hot Level", "r_bloomHotLevel", 1.0f, 64.0f, 0.1f, "%.1f" ).Flags( OPTF_LOG | OPTF_ADVANCED ).Parent( "r_bloomSource", V( 1 ), NEEDS_EMITTERS ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How bright a pixel must be, in exposed units, to take the whole Hot Boost; from the threshold up to here the boost rises smoothly ( retail lamps are 2 to 3 )." );
	Slider( "Padding", "r_bloomFFTPadding", 0.0f, 0.5f, 0.01f, "%.2f" ).Flags( OPTF_ADVANCED ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "The black margin round the picture the glow spreads into, which is how far it can reach: more reaches further with coarser spikes; 0 leaves the shaped glow its centre alone." );
	Slider( "Exposure Bias", "r_bloomExposureBias", -5.0f, 5.0f, 0.1f, "%+.1f stops" ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How bright the light that may glow is, before the threshold ( the picture itself does not change ): higher lets the faint parts of emitters glow too, lower only the brightest." );
	Slider( "HDR Whitepoint", "r_bloomCeiling", 1.0f, 4096.0f, 1.0f, "%.0f" ).Flags( OPTF_LOG | OPTF_ADVANCED ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "The brightest value that enters the glow; brighter light is held to it. 256 keeps every lamp whole; at or under the threshold nothing glows." );
	SliderInt( "Spikes", "r_bloomSpikes", 1, 7, 1, "%d" ).Parent( "r_bloomFFTShape", V( 0 ), NEEDS_SPIKES ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "The arms through each light: 3 gives six rays, as a six-bladed aperture does." );
	Slider( "Spike Rotation", "r_bloomSpikeRotation", 0.0f, 1.0f, 0.01f, "%.2f" ).Parent( "r_bloomFFTShape", V( 0 ), NEEDS_SPIKES ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Turns the star; 0 and 1 are the same." );
	Slider( "Spike Length", "r_bloomSpikeRadius", 0.0f, 1.0f, 0.01f, "%.2f" ).Parent( "r_bloomFFTShape", V( 0 ), NEEDS_SPIKES ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How far the arms reach: 0 short and tight to the light, 1 across the whole reach." );
	Slider( "Spike Blur", "r_bloomSpikeBlur", 0.0f, 1.0f, 0.01f, "%.2f" ).Parent( "r_bloomFFTShape", V( 0 ), NEEDS_SPIKES ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Softens the arms' edges." );
	Slider( "Spike Spread", "r_bloomSpikeSpread", 0.0f, 1.0f, 0.01f, "%.2f" ).Parent( "r_bloomFFTShape", V( 0 ), NEEDS_SPIKES ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Fans each arm out along its length: 0 thin lines." );
	Slider( "Spike Ratio", "r_bloomSpikeRatio", -1.0f, 1.0f, 0.01f, "%+.2f" ).Parent( "r_bloomFFTShape", V( 0 ), NEEDS_SPIKES ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Stretches the star across ( above 0 ) or up and down ( below 0 )." );
	Slider( "Spike Ringing", "r_bloomSpikeRinging", 0.0f, 1.0f, 0.01f, "%.2f" ).Parent( "r_bloomFFTShape", V( 0 ), NEEDS_SPIKES ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "The bright and dark bands along each arm." );
	Slider( "Spectral Shift", "r_bloomSpikeShift", 0.0f, 1.0f, 0.01f, "%.2f" ).Parent( "r_bloomFFTShape", V( 0 ), NEEDS_SPIKES ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "A rainbow along the arms: each colour's spikes a little longer or shorter, as light of each wavelength bends. The picture itself is not shifted." );
	Slider( "Glow Radius", "r_bloomGlowRadius", 0.0f, 1.0f, 0.01f, "%.2f" ).Parent( "r_bloomFFTShape", V( 1 ), NEEDS_GLOW_SHAPE ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How far the glow spreads round each light, as a share of the reach." );
	Slider( "Glare", "r_bloomGlare", 0.0f, 1.0f, 0.01f, "%.2f" ).Parent( "r_bloomFFTShape", V( 1 ), NEEDS_GLOW_SHAPE ).Parent( "r_bloomFFT", V( 1 ), NEEDS_FFT ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "A tight bright core within the glow round each light." );
	Slider( "Knee", "r_bloomFireflyKnee", 16.0f, 1024.0f, 16.0f, "%.0f" ).Flags( OPTF_LOG ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Caps what a lone very bright pixel adds to the glow ( about a third of this ): lower stops sparkles and specks from blooming, too low dims real lamps." );
	Slider( "Threshold", "r_bloomThreshold", 0.5f, 8.0f, 0.1f, "%.2f" ).Flags( OPTF_LOG ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How bright a pixel must be to glow, in exposed units ( a lit wall is about 1, a lamp 2 to 8 ): lower makes more of the scene glow." );
	Slider( "Threshold Softness", "r_bloomThresholdKnee", 0.0f, 1.0f, 0.05f, "%.2f" ).Flags( OPTF_ADVANCED ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "A soft ramp round the threshold, as a share of it; 0 is a hard edge where surfaces pop into the glow." );
	Toggle( "Distance Tail", "r_bloomTailDistance" ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_useHierarchicalDepthBuffer", V( 1 ), "Off while r_useHierarchicalDepthBuffer is 0: set it to 1 in the console." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Far lamps get a smaller halo than near ones, as a glow in the air would; off gives every lamp the same tail." );
	Choice( "Weapon Glow", "r_bloomViewWeapon", choicesBloomWeapon ).Flags( OPTF_ADVANCED ).Parent( "r_bloom", V( 1 ), NEEDS_BLOOM ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "As Bloom From: under Emitters and Fog the weapon's own lights and its muzzle flash glow and its lit metal does not; under Everything Bright it gives no glow. Glows: like the world, a halo against the dark. No Glow: none at all." );

	AddSection( "Post Effects", 0 );
	// ---- TRACK J ( WP-J3 ): the grain's bar in place of the Filmic Finish toggle; r_useFilmicPostFX leaves the panel
	// ( the gates' switch, the console's ), and its 0 greys the bar out ----
	Slider( "Film Grain", "r_filmGrain", 0.0f, 0.1f, 0.001f, "%.3f" ).Summary( "Grain" ).Parent( "r_useFilmicPostFX", V( 1 ), "Off while r_useFilmicPostFX is 0: set it to 1 in the console." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "A fine grain over the picture, as on film, new every moment: strongest in the mid-tones, none in pure black or white, and colours keep their hue. 0 is none; 0.03 by default." );
	// ---- END TRACK J ----
	Choice( "CRT Filter", "r_useCRTPostFX", choicesCRT ).Summary( "CRT" )
	.Desc( "Draws the picture as an old CRT screen: scanlines, glow and colour bleed, in three styles." );
	Choice( "CRT Curvature", "r_crtCurvature", choicesCRTCurvature ).Parent( "r_useCRTPostFX", V( 1 ) | V( 2 ), "Needs the Mattias or NewPixie CRT filter." )
	.Desc( "Bends the picture like the glass of a tube, or keeps it flat." );
	Slider( "CRT Vignette", "r_crtVignette", 0.0f, 1.0f, 0.05f, "%.2f" ).Parent( "r_useCRTPostFX", V( 2 ), "Needs the NewPixie CRT filter." )
	.Desc( "How much the CRT picture darkens toward its borders." );

	AddSection( "Retro Looks", 0 );
	Choice( "Render Mode", "r_renderMode", choicesRenderMode ).Summary( "" )
	.Desc( "The palettes and resolutions of old machines. Any mode but Doom 3 turns anti-aliasing, screen reflections, bloom and film grain off." );	// WP-J3: the grain's name
	Slider( "Retro Dither", "r_retroDitherScale", 0.0f, 1.0f, 0.05f, "%.2f" ).Parent( "r_renderMode", V( 1 ) | V( 2 ) | V( 3 ) | V( 4 ) | V( 5 ) | V( 6 ) | V( 7 ) | V( 8 ), "Needs a retro palette mode." )
	.Desc( "How strongly the retro palette is dithered: higher hides colour banding with a coarser pattern." );
	Slider( "PSX Vertex Wobble", "r_psxVertexJitter", 0.0f, 0.75f, 0.05f, "%.2f" ).Parent( "r_renderMode", V( 9 ), "Needs the Sony PSX mode." )
	.Desc( "Snaps vertices to a coarse grid, so geometry wobbles as on the PlayStation." );
	Toggle( "PSX Affine Textures", "r_psxAffineTextures" ).Parent( "r_renderMode", V( 9 ), "Needs the Sony PSX mode." )
	.Desc( "Textures warp across large polygons, without perspective correction, as on the PlayStation." );
	Toggle( "Pixelated Textures", "image_pixelLook" ).Parent( "r_renderMode", V( 0 ) | V( 1 ) | V( 2 ) | V( 3 ) | V( 4 ) | V( 5 ) | V( 6 ) | V( 7 ) | V( 8 ), "Always on in the Sony PSX mode." )
	.Desc( "Turns off texture smoothing on most surfaces, for the 90s software renderer's look." );

	//
	// right column
	//

	// ---- MS ( P1 ) ----
	AddSection( "Lighting & Shading", 1 );
	Choice( "Diffuse Model", "r_diffuseModel", choicesDiffuseModel ).Summary( "" )
	.Desc( "How direct lights shade matte surfaces ( ambient stays Lambert; see Brightness & Ambient, Shadows, Ambient Occlusion, Reflections and Volumetric Fog for the rest of the pipeline ). Lambert is classic Doom 3. Oren-Nayar flattens rough stone and cloth and lifts edges lit from the camera's side. Minnaert darkens lit edges. Chan and Burley add rough retro-reflection ( brighter at edges facing a camera-side light ) and darken smooth grazing surfaces." );
	Slider( "Rough Surface Flattening", "r_diffuseOrenNayarScale", 0.0f, 2.0f, 0.05f, "%.2f" ).Parent( "r_diffuseModel", V( 1 ), NEEDS_OREN_NAYAR ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How strongly roughness flattens diffuse shading under Oren-Nayar: 0 equals Lambert, 1 is standard, 2 doubles the roughness weight." );
	Slider( "Edge Darkening ( k )", "r_diffuseMinnaertK", 1.0f, 2.0f, 0.05f, "%.2f" ).Parent( "r_diffuseModel", V( 2 ), NEEDS_MINNAERT ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Darkens the edges of lit shapes under Minnaert: 1 equals Lambert, higher deepens the limb darkening." );
	Slider( "Retro-Reflection", "r_diffuseChanRetro", 0.0f, 1.0f, 0.05f, "%.2f" ).Parent( "r_diffuseModel", V( 3 ), NEEDS_CHAN ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Strength of the rough retro-reflection term in the Chan diffuse model: 1 is the paper's full term, 0 turns it off." );
	Toggle( "Energy-Normalised", "r_diffuseBurleyRenorm" ).Parent( "r_diffuseModel", V( 4 ), NEEDS_BURLEY ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Switches Burley from Disney's 2012 form to Frostbite's energy-renormalised form, which is about 30 percent darker on fully rough surfaces." );
	// ---- MS ( P1 ) ----
	Toggle( "Unlit Side Stays Dark", "r_lightFacingGate" )
	.Desc( "Fades direct light out within 7 degrees past a surface's back-facing edge so bumps on the unlit side do not catch lights behind them." );
	Toggle( "Diffuse Yields to Highlights", "r_diffuseSpecularShare" ).Parent( "r_diffuseModel", V( 0 ) | V( 1 ) | V( 2 ), "Not used with Chan or Burley." )
	.Desc( "On PBR surfaces, direct diffuse gives up the Fresnel share taken by the specular highlight, matching the ambient path ( skipped for Chan, Burley and nospecular lights )." );
	// ---- END MS ----
	// ---- TRACK J ( WP-J9 ) ----
	Slider( "Microshadows", "r_aoMicroShadows", 0.0f, 1.0f, 0.05f, "%.2f" )
	.Desc( "On a material with an occlusion map ( an _rmao image ), a light that grazes the surface is cut inside the map's crevices; a light shining straight into them is not. 0 turns it off, 1 is the full term. Materials without such a map do not change." );
	// ---- END TRACK J ----
	Toggle( "Light Grid Ambient", "r_useLightGrid" )
	.Desc( "Uses the baked 3D light grid for local indirect lighting instead of room-wide environment probes alone." );
	// ---- MS ( P1 ) ----
	Slider( "Doom 3 Metal Blend", "r_legacyMetalRamp", 0.0f, 0.3f, 0.01f, "%.2f" )
	.Desc( "Softens the Doom 3 specular-map metal threshold into a smooth ramp of this half-width so surfaces do not flip sharply across mips; 0.3, the widest, is the default; 0 is the old hard step." );
	// ---- END MS ----
	Slider( "View-Dependent Bump Contrast", "r_normalContrastScale", 0.0f, 2.0f, 0.05f, "%.2f" )
	.Desc( "Scales how much bump contrast changes from head-on to grazing ( not a plain bump strength ): 0, the default, removes the view dependence ( a flat 1 ); 1 is the old contrast, 2 doubles it ( flatter head-on, stronger at grazing )." );
	Slider( "Horizon Bend Strength", "r_horizonBendStrength", 0.0f, 5.0f, 0.1f, "%.1f" )
	.Desc( "Bends steep bump normals toward the surface normal near a light's horizon to soften premature self-shadowing; acts on lights with a shadow map only. 0, the default, turns it off; 2.5 is the old bend." );
	Slider( "Horizon Bend Offset", "r_horizonBendOffset", 0.0f, 0.5f, 0.01f, "%.2f" ).ParentPositive( "r_horizonBendStrength", "Needs Horizon Bend Strength above 0." )
	.Desc( "How far above the light's horizon the normal bend begins on shadow-mapped lights: higher starts bending earlier; 0 by default ( the bend is off ), 0.15 with the old bend." );
	// ---- END MS ----

	AddSection( "Shadows", 1 );
	Choice( "Shadows", "r_skipShadows", choicesShadows ).Summary( "" )
	.Desc( "Shadow-mapped shadows from every light. Off is much cheaper and looks flat." );
	Choice( "Filter Samples", "r_shadowMapSamples", choicesShadowSamples ).Summary( "Samples" ).Parent( "r_skipShadows", V( 0 ), NEEDS_SHADOWS )
	.Desc( "Taps that soften each shadow's edge: more is smoother and less noisy, and costs in step with the taps for every lit pixel of a shadowed light." );
	Slider( "Softness", "r_shadowMapJitterScale", 0.5f, 6.0f, 0.1f, "%.1f" ).Parent( "r_skipShadows", V( 0 ), NEEDS_SHADOWS )
	.Desc( "The radius of the filter in shadow texels: higher gives softer, wider penumbras." );
	Toggle( "Animated Noise", "r_shadowMapRandomizeJitter" ).Flags( OPTF_ADVANCED ).Parent( "r_skipShadows", V( 0 ), NEEDS_SHADOWS ).Parent( "r_antiAliasing", TAA_MODES, NEEDS_TAA ).Parent( "r_useTemporalAA", V( 1 ), "Off while r_useTemporalAA is 0: set it to 1 in the console." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Turns the filter's noise every frame so that TAA averages it smooth; off keeps one fixed pattern, steadier without TAA." );
	Slider( "Detail", "r_shadowMapLodScale", 0.5f, 4.0f, 0.1f, "%.1f" ).Parent( "r_skipShadows", V( 0 ), NEEDS_SHADOWS )
	.Desc( "Higher keeps sharper shadow maps for lights that are small or far on screen; lower drops them to coarser maps sooner. Bigger maps cost atlas space and draw time." );
	SliderInt( "Detail Bias", "r_shadowMapLodBias", -1, 2, 1, "%+d" ).Flags( OPTF_ADVANCED ).Parent( "r_skipShadows", V( 0 ), NEEDS_SHADOWS )
	.Desc( "Each step up halves every light's shadow resolution, and far lights pushed past the smallest size lose their shadow; -1 raises them one step." );
	Choice( "Sun Cascades", "r_shadowMapSplits", choicesCascades ).Parent( "r_skipShadows", V( 0 ), NEEDS_SHADOWS )
	.Desc( "How many shadow maps the sun's range is split into: more keeps sun shadows sharp further away. Each is one more 1024 x 1024 map drawn." );
	Slider( "Sun Distance", "r_shadowMapSplitFar", 2000.0f, 50000.0f, 500.0f, "%.0f" ).Flags( OPTF_LOG ).Parent( "r_skipShadows", V( 0 ), NEEDS_SHADOWS )
	.Desc( "How far sun shadows reach, in units; beyond it the sun casts none. Longer spreads the cascades' texels thinner." );
	Slider( "Cascade Spread", "r_shadowMapSplitWeight", 0.0f, 1.0f, 0.05f, "%.2f" ).Flags( OPTF_ADVANCED ).Parent( "r_skipShadows", V( 0 ), NEEDS_SHADOWS ).Parent( "r_shadowMapSplits", V( 1 ) | V( 2 ) | V( 3 ) | V( 4 ), "Needs two cascades or more." )
	.Desc( "1 packs the cascades near you ( sharp close, coarse far ); 0 spaces them evenly over the sun's distance." );
	Choice( "Shadow Caching", "r_shadowCache", choicesShadowCache ).Parent( "r_skipShadows", V( 0 ), NEEDS_SHADOWS )
	.Desc( "Reuses the shadow maps of things that do not move instead of drawing them again each frame: the same picture for less GPU time. Full takes its atlas's memory when first chosen." );
	Choice( "Cache Size", "r_shadowCacheSize", choicesShadowCacheSize ).Flags( OPTF_RESTART | OPTF_ADVANCED ).Parent( "r_skipShadows", V( 0 ), NEEDS_SHADOWS ).Parent( "r_shadowCache", V( 2 ), "Needs Shadow Caching at Full." )
	.Desc( "Room for cached shadow maps of lights: the larger atlas keeps more and draws less, at four times the memory." );

	AddSection( "Ambient Occlusion", 1 );
	Toggle( "Ambient Occlusion", "r_useSSAO" ).Summary( "" )
	.Desc( "Darkens creases, corners and the places where things touch, in the ambient light." );
	// ---- GTAO ( 2026-12-03 ): quality first ( low to ultra ), then the look, then each lane of the quality for those who want it ----
	Choice( "Quality", "r_gtaoQuality", choicesGtaoQuality ).Summary( "" ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "Low searches a quarter of the pixels and upscales: the fastest. Medium searches every second pixel, the other half the next frame. High searches every pixel with more samples. Ultra adds visibility bitmasks and a surface-aligned filter: the truest and by far the dearest." );
	Slider( "Radius", "r_gtaoRadius", 0.1f, 3.0f, 0.05f, "%.2f m" ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "How far round a point occluders are looked for: larger darkens broader areas, smaller only tight creases." );
	Slider( "Intensity", "r_gtaoIntensity", 0.0f, 2.0f, 0.05f, "%.2f" ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "How much of the computed darkening is applied." );
	Slider( "Contrast", "r_gtaoPower", 0.5f, 5.0f, 0.1f, "%.1f" ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "Higher deepens the occluded places; lower leaves a softer grey." );
	Choice( "Resolution", "r_gtaoResolution", choicesGtaoResolution ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "How many pixels are searched: Half is a checkerboard filled from its neighbours in the same frame, Quarter is upscaled. Halves and quarters the search's cost." );
	SliderInt( "Slices", "r_gtaoSlices", -1, 9, 1, "%d" ).Flags( OPTF_ADVANCED | OPTF_SKIP_ZERO ).BoxText( GtaoAutoCountBox ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "Directions searched through each pixel; -1 or 0 follows Quality. More gives a smoother, steadier result for the same radius." );
	SliderInt( "Steps", "r_gtaoSteps", -1, 16, 1, "%d" ).Flags( OPTF_ADVANCED | OPTF_SKIP_ZERO ).BoxText( GtaoAutoCountBox ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "Depth samples along each side of a slice; -1 or 0 follows Quality. More finds small occluders inside the radius." );
	Choice( "Search", "r_gtaoBitmask", choicesGtaoSearch ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "Horizons treats everything behind a depth sample as solid. Visibility Bitmasks gives each sample a thickness, so light passes behind rails, bars and pipes and they stop casting halos; it wants more steps." );
	Slider( "Thickness", "r_gtaoThickness", 0.02f, 2.0f, 0.01f, "%.2f m" ).Flags( OPTF_LOG | OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." ).Disabled( DisabledGtaoBitmask )
	.Desc( "Visibility Bitmasks: how thick each visible surface is taken to be." );
	Choice( "Thickness Grows", "r_gtaoThicknessMode", choicesGtaoThickness ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." ).Disabled( DisabledGtaoBitmask )
	.Desc( "Uniform: the same thickness everywhere. Linear: the thickness set holds at 5 m and grows with the distance from the eye." );
	Toggle( "Falloff", "r_gtaoFalloff" ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "An occluder counts less as it nears the radius. Off keeps more contrast in crevices ( meant for Visibility Bitmasks )." );
	Choice( "Denoising", "r_gtaoDenoise", choicesGtaoDenoise ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "Spatial smooths within the frame and stops at depth edges. Temporal averages over the frames: it follows the camera, drops what was hidden, and cuts trails behind moving things." );
	Choice( "Spatial Filter", "r_gtaoSpatialKernel", choicesGtaoKernel ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." ).Disabled( DisabledGtaoSpatialKernel )
	.Desc( "Surface-Aligned squeezes the filter to each surface's lean, so slanted floors keep their detail; it costs more." );
	Choice( "Spatial Strength", "r_gtaoSpatialPasses", choicesGtaoPasses ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." ).Parent( "r_gtaoDenoise", V( -1 ) | V( 1 ) | V( 3 ), "Needs spatial denoising." ).Available( GtaoSpatialPassesUnavailable )
	.Desc( "Passes of the spatial filter: one, two or three." );
	Choice( "Upscaler", "r_gtaoUpscale", choicesGtaoUpscale ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." ).Disabled( DisabledGtaoQuarter )
	.Desc( "Quarter resolution's way back: Lanczos follows the occlusion's edges with twelve depth-weighted taps, Bilateral blends the four nearest." );
	Slider( "Least Radius on Screen", "r_gtaoMinRadiusPixels", 0.0f, 64.0f, 1.0f, "%.0f px" ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "The search never shrinks under this many pixels, so distant surfaces keep some occlusion; 0 lets it shrink away." );
	Slider( "Fade Start", "r_gtaoFadeStart", 0.0f, 200.0f, 1.0f, "%.0f m" ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." ).ParentPositive( "r_gtaoFadeEnd", "Needs Fade End above 0." )
	.Desc( "Where the occlusion begins to fade out with distance." );
	Slider( "Fade End", "r_gtaoFadeEnd", 0.0f, 400.0f, 1.0f, "%.0f m" ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "Where it is gone, and no longer computed; 0 is no fade." );
	Toggle( "Dithering", "r_gtaoDither" ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "Breaks up banding in smooth gradients of the occlusion." );
	Choice( "View Weapon", "r_gtaoWeapon", choicesGtaoWeapon ).Flags( OPTF_ADVANCED ).Parent( "r_useSSAO", V( 1 ), "Needs Ambient Occlusion on." )
	.Desc( "Whether your weapon and hands take occlusion and cast it on the world. A material does the same for its surfaces with the keywords aoNoReceive and aoNoCast." );
	// ---- GTAO end ----

	AddSection( "Reflections", 1 );
	// ---- TRACK K ( WP-K6 ): "Blood Reflections" ( r_useSSR ) renamed Screen Reflections and moved onto r_ssr, which runs
	// track K's reflections ( materials with the keyword ssr ) and gives the blood stage its colour; r_useSSR stays as the
	// blood stage's own trace, under it ----
	Choice( "Screen Reflections", "r_ssr", choicesBloodReflections ).Summary( "" ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Surfaces whose material asks for it, and pools of blood, reflect what is on screen; Static shows the baked reflection probes only." );
	Toggle( "Blood Screen Trace", "r_useSSR" ).Parent( "r_ssr", V( 1 ), "Needs Dynamic reflections." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Pools of blood trace their own reflection on the screen; off, they show the baked probe only." );
	Choice( "Blood Strength", "r_ssrBloodTone", choicesBloodTone )
	.Desc( "How strongly blood reflects. By Angle: as any wet non-metal, faint seen from above and strong at a low angle. Classic: the old darkened curve, which cuts off bright lights." );
	Slider( "Reach", "r_ssrMaxDistance", 10.0f, 200.0f, 5.0f, "%.0f m" ).Parent( "r_ssr", V( 1 ), "Needs Dynamic reflections." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "How far a reflection ray travels: longer finds distant things and costs more for every reflecting pixel." );
	Slider( "Step Size", "r_ssrStride", 1.0f, 32.0f, 1.0f, "%.0f px" ).Parent( "r_ssr", V( 1 ), "Needs Dynamic reflections." ).Parent( "r_useSSR", V( 1 ), "Needs Blood Screen Trace on." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Blood's rays, pixels a step: smaller finds thin contacts and reaches less far; larger reaches further and misses detail." );
	Slider( "Thickness", "r_ssrZThickness", 0.5f, 16.0f, 0.5f, "%.1f" ).Flags( OPTF_LOG ).Parent( "r_ssr", V( 1 ), "Needs Dynamic reflections." ).Parent( "r_useSSR", V( 1 ), "Needs Blood Screen Trace on." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Blood's rays: how thick things are taken to be behind their front: higher fills holes in reflections and may reflect what should be hidden." );
	Slider( "Dither", "r_ssrJitter", 0.0f, 1.0f, 0.05f, "%.2f" ).Flags( OPTF_ADVANCED ).Parent( "r_ssr", V( 1 ), "Needs Dynamic reflections." ).Parent( "r_useSSR", V( 1 ), "Needs Blood Screen Trace on." ).Parent( "r_renderMode", V( 0 ), NEEDS_DOOM3_MODE )
	.Desc( "Blood's rays start at a random offset that changes every frame: trades the step bands for fine noise, which TAA smooths." );
	// ---- TRACK K end ----

	AddSection( "Volumetric Fog", 1 );
	Toggle( "Volumetric Fog", "r_volumetricFog" ).Summary( "" )
	.Desc( "Fog lights and fog volumes become lit, shadowed fog in which light shafts show; off draws them with the classic flat fog pass. A view with no fog volume in it costs nothing." );
	Choice( "Quality", "r_volumetricFogQuality", choicesFogQuality ).Summary( "Quality" ).Parent( "r_volumetricFog", V( 1 ), NEEDS_FOG )
	.Desc( "The fog grid's resolution: higher gives finer shafts and edges. At 1920 x 1080: Low 19 MiB, Medium 44, High 148. Custom takes the column and slice sizes below ( as set, Medium )." );
	SliderInt( "Column Size", "r_volumetricFogColumnPixels", 4, 32, 1, "%d px" ).Flags( OPTF_ADVANCED ).BoxText( FogColumnBox ).Note( FogColumnNote ).Parent( "r_volumetricFog", V( 1 ), NEEDS_FOG ).Parent( "r_volumetricFogQuality", V( -1 ), "Needs Quality Custom." )
	.Desc( "Screen pixels a fog column: smaller is sharper fog, and costs memory in step with the inverse square." );
	SliderInt( "Depth Slices", "r_volumetricFogSlices", 16, 192, 8, "%d" ).Flags( OPTF_ADVANCED ).Parent( "r_volumetricFog", V( 1 ), NEEDS_FOG ).Parent( "r_volumetricFogQuality", V( -1 ), "Needs Quality Custom." )
	.Desc( "Depth layers of the fog grid: more keeps fog edges and shafts crisp in depth." );
	Slider( "Range", "r_volumetricFogFar", 512.0f, 16384.0f, 256.0f, "%.0f" ).Flags( OPTF_LOG ).Parent( "r_volumetricFog", V( 1 ), NEEDS_FOG )
	.Desc( "How far the fog grid reaches, in units; there is no volumetric fog beyond it. Longer spreads the same slices thinner." );
	Slider( "Glow Direction", "r_volumetricFogAnisotropy", -0.9f, 0.9f, 0.05f, "%.2f" ).Parent( "r_volumetricFog", V( 1 ), NEEDS_FOG )
	.Desc( "Above 0, lit fog is brighter looking toward the light ( strong shafts and halos ); 0 is the same from every side; below 0, brighter looking away." );
	// ---- TRACK J ( WP-J23 ): the albedo of the fog lights without a fog_albedo key ----
	Slider( "Fog Light Scatter", "r_volumetricFogLightAlbedo", 0.0f, 1.0f, 0.05f, "%.2f" ).Parent( "r_volumetricFog", V( 1 ), NEEDS_FOG )
	.Desc( "How much of a fog light's fog scatters the light of the lamps inside it and the ambient light, on top of its own colour: 0 draws it as the classic fog pass does ( colour only ). A light's own fog_albedo key wins." );
	// ---- TRACK J end ----
	Slider( "Smoothing", "r_volumetricFogHistoryWeight", 0.0f, 0.95f, 0.05f, "%.2f" ).Parent( "r_volumetricFog", V( 1 ), NEEDS_FOG )
	.Desc( "The share of last frame's fog kept: higher is smooth and steady, lower follows moving lights faster and is noisier." );
	Toggle( "Fog Shadows", "r_volumetricFogShadows" ).Parent( "r_volumetricFog", V( 1 ), NEEDS_FOG )
	.Desc( "Things cast shadows into the fog, which is what makes light shafts; off lights the fog as if nothing blocked the lights." );
	Toggle( "Fog on Glass", "r_volumetricFogTranslucent" ).Parent( "r_volumetricFog", V( 1 ), NEEDS_FOG )
	.Desc( "Glass, particles and other see-through surfaces are fogged at their own depth; off draws them unfogged in front of the fog." );
	Toggle( "Jitter", "r_volumetricFogJitter" ).Flags( OPTF_ADVANCED ).Parent( "r_volumetricFog", V( 1 ), NEEDS_FOG )
	.Desc( "Moves the fog's light samples inside each cell from frame to frame, so that the smoothing averages away the grid's blocks." );

	AddSection( "View Distance", 1 );
	//puncho - renderer join v0001.3w: R7.2's range ( r_viewDistance 1024 to 65536, default 65536 with the distance cull on ) and
	// its rule, as the SWF screen's view distance has it ( MenuScreen_Shell_SystemOptions.cpp ); was 1024 to 8192 in steps of 128
	Special( "View Distance", "r_viewDistance", "r_distanceCull", SPECIAL_VIEW_DISTANCE, 1024.0f, 65536.0f, 512.0f ).Summary( "" )
	.Desc( "Radius of full detail, 1024 to 65536 units. Beyond it lights fade out and objects vanish 15 percent farther." );
	Slider( "Fade Width", "r_cullFadeFraction", 0.05f, 0.5f, 0.01f, "%.2f" ).Parent( "r_distanceCull", V( 1 ), "Needs distance culling on ( r_distanceCull 1 )." )
	.Desc( "The width of the band past the view distance over which things fade out, as a share of the distance: wider hides the pop." );

	AddSection( "Audio", 1 );
	Special( "Volume", "s_volume_dB", NULL, SPECIAL_VOLUME, 0.0f, 100.0f, 1.0f ).Flags( OPTF_NO_VIEW ).Summary( "Volume" )
	.Desc( "The game's master volume." );
	Slider( "Subwoofer Level", "s_subFraction", 0.0f, 1.0f, 0.05f, "%.2f" ).Flags( OPTF_NO_VIEW )
	.Desc( "The share of each sound sent to the subwoofer ( LFE ) channel; it matters only on 5.1 or 7.1 output." );
#if defined( USE_SOUND_MIXER )
	Toggle( "Headphones", "s_roomHeadphones" ).Flags( OPTF_NO_VIEW )
	.Desc( "Places the echoes and reverb of a room around your head, for headphones; off mixes them for two speakers. It matters only on stereo output." );
#endif

	states.SetNum( rows.Num() );
	for( int i = 0; i < states.Num(); i++ )
	{
		states[i].cvar = NULL;
		states[i].cvar2 = NULL;
		states[i].saved = false;
		states[i].openSaved = false;
		states[i].boxDirty = false;
		states[i].editText[0] = '\0';
	}
}
