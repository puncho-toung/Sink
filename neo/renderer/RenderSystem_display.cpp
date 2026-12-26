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

#include "RenderCommon.h"
#include "RenderSystem_init_local.h"

#include "sys/DeviceManager.h"

#include "../framework/Common_local.h"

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

/*
=====================
R_ReloadSurface_f

Reload the material displayed by r_showSurfaceInfo
=====================
*/
void R_ReloadSurface_f( const idCmdArgs& args )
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
void R_ListModes_f( const idCmdArgs& args )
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
void R_DecalSelfTest_f( const idCmdArgs& args )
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
	if( glConfig.displayRefreshNumerator > 0 && glConfig.displayRefreshDenominator > 0 )
	{
		const double exactHz = ( double )glConfig.displayRefreshNumerator / ( double )glConfig.displayRefreshDenominator;
		common->Printf( "%.3f (%u/%u, %s)\n", exactHz, glConfig.displayRefreshNumerator, glConfig.displayRefreshDenominator, glConfig.displayIsVRR ? "VRR" : "fixed" );
	}
	else if( glConfig.displayFrequency )
	{
		common->Printf( "%d (%s)\n", glConfig.displayFrequency, glConfig.displayIsVRR ? "VRR" : "fixed" );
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
R_SizeUp_f

Keybinding command
=================
*/
void R_SizeUp_f( const idCmdArgs& args )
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
void R_SizeDown_f( const idCmdArgs& args )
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
=============
R_MakeFullScreenTris
=============
*/
srfTriangles_t* R_MakeFullScreenTris()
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
srfTriangles_t* R_MakeZeroOneCubeTris()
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
void R_MakeZeroOneCubeTrisForMaskedOcclusionCulling()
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

void R_MakeUnitCubeTrisForMaskedOcclusionCulling()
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

srfTriangles_t* R_MakeZeroOneSphereTris()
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
void R_TestDepthConvention()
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
