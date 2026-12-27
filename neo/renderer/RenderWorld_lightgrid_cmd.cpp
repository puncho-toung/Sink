/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2025 Robert Beckebans
Copyright (C) 2022 Stephen Pridham

This file is part of the Doom 3 GPL Source Code (?Doom 3 Source Code?).

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "CmdlineProgressbar.h"
#include "../framework/Common_local.h" // commonLocal.WaitGameThread();

#include <sys/DeviceManager.h>
// ---- TRACK J ( WP-J33 ) ----
#include "RenderWorld_lightgrid_rays.h"
// ---- END TRACK J ----
#include "RenderWorld_lightsets.h"	// TRACK J ( WP-J29 )
#include "RenderWorld_lightgrid_local.h"
#include "../framework/BinaryContainer.h"
#include "../framework/FileSystem_smfpack.h"

// ---- TRACK J ( WP-J28 ) ----
// the rest of a bake switch after its name must be a number; anything else is refused with a warning
static bool R_BakeSwitchNumber( const idStr& rest, const char* name )
{
	int dots = 0;
	bool hasDigit = false;
	for( int k = 0; k < rest.Length(); k++ )
	{
		if( idStr::CharIsNumeric( rest[k] ) )
		{
			hasDigit = true;
		}
		else if( rest[k] == '.' && dots == 0 )
		{
			dots++;
		}
		else
		{
			hasDigit = false;
			break;
		}
	}
	if( hasDigit )
	{
		return true;
	}
	idLib::Warning( "bakeLightGrids: '%s%s' is not %s<number>; the switch is ignored", name, rest.c_str(), name );
	return false;
}
// ---- END TRACK J ----

CONSOLE_COMMAND_SHIP( bakeLightGrids, "Bake irradiance/vis light grid data", NULL )
{
	idStr			baseName;
	idStr			filename;
	renderView_t	ref;
	int				captureSize;

	int limit = MAX_AREA_LIGHTGRID_POINTS;
	// ---- TRACK J ( WP-J28 ) ----
	int bounces = idMath::ClampInt( 1, 8, r_lightGridBounces.GetInteger() );
	float bounceGain = 1.0f;
	// ---- END TRACK J ----
	idVec3 gridSize = r_defaultLightGridSize;
	// ---- TRACK J ( WP-J7 ) ----
	float dirGain = Max( 1.0f, r_lightGridDirGain.GetFloat() );
	// ---- END TRACK J ----
	// ---- WP-R2 ( Wave 1B ) ----
	float lightSetWindow = 1.0f;		// lightSetWindow[num]: the L2 band window of the light sets' fitted tiles ( 1.0: the fit as is )
	// ---- END WP-R2 ----

	bool useThreads = true;
	int numThreads = JOBLIST_PARALLELISM_MAX_CORES;

	//puncho - concurrency TB1: each switch runs today's code in place of one of the bake's tables
	bool exactHalf = false;
	bool exactSh = false;
	// ---- TRACK J ( WP-J7 ) ----
	bool useHarmonics = false;		// -harmonics: today's L4 harmonic tile instead of the direct cosine sum
	// ---- END TRACK J ----
	bool noPreviewBlit = false;		// TB3a, opt-in: do not show each capture on the screen
	bool fastReadback = false;		// TB3a, opt-in: read a probe's six faces with one wait
	bool exactStream = false;		// TB2: capture the whole area, then run its jobs, as today
	// ---- TRACK J ( WP-J33 ) ----
	bool useRays = false;			// rays: the faces by ray queries ( RenderWorld_lightgrid_rays.cpp ); capture: today's source
	bool explicitMode = false;		// true when rays or capture was passed explicitly
	int rayFace = 64;				// rayFace<s>: the ray faces' size ( 32, 64, 128, 256 )
	int raySub = 0;					// raySub<k>: sub-rays a texel side for bounce 0; 0 = 256 rays a face side ( part G, the director's ruling on gate 5: 4 at the default rayFace64; was 2 )
	bool rayInfo = false;			// rayInfo: the scene's counts and sizes and the timed trial; no bake
	int rayCompare = 0;				// rayCompare<n>: the first n probes of each area by both sources; no bake
	bool rayBounceBC6H = false;		// part D: a later bounce reads the BC6H atlases, as a capture does ( gate 3a )
	bool rayNoShortcut = false;		// part D: a later bounce traces and shades in full, the bounce term added ( gate 3b's reference )
	bool rayValid = false;			// part D: a probe whose rays hit back faces more than a quarter of the time is marked invalid
	int rayBatch = 0;				// part D: rayBatch<n>, at most n probes a GPU batch ( gate 6 )
	idList<int, TAG_RENDER> rayLights;	// part D: rayLight<n>, the light filter ( the world's light def n; repeatable ): those lights alone
	bool rayNoFilter = false;		// part E: the filter surfaces ( stain decals ) left out, as part D's scene
	bool rayNoSky = false;			// part F: the sky stages ( sky box, wobble sky ) left out, as part E's scene
	bool noLightSets = false;		// TRACK J ( WP-J29 ): every light in the one base bake, as before ( a ray bake bakes the light sets apart by default )
	idList<idVec2i, TAG_RENDER> rayCompareAt;	// part F: rayCompareAt<area>_<point> ( repeatable ): rayCompare of those probes only
	bool raySeeClosedPortals = false;	// part G: the rays see past closed areaportals ( before part G ); default: black as the capture
	bool raySeeWorldBackFaces = false;	// review stage 2: the rays pass a world surface's back face ( before ); default: black as the capture
	bool rayWorldBackAll = false;		// review stage 2: a world back face is black in the probe's own area too ( the first form )
	bool rayNearZero = false;		// part G: the rays start at the probe ( before part G ); default: at the capture's near plane
	bool rayCpuProject = false;		// diagnostic A/B switch: force legacy CPU cosine-sum face readback & jobs
	// ---- END TRACK J ----

	bool helpRequested = false;
	idStr option;

	for( int i = 1; i < args.Argc(); i++ )
	{
		option = args.Argv( i );
		option.StripLeading( '-' );

		if( option.IcmpPrefix( "limit" ) == 0 )
		{
			// ---- TRACK J ( WP-J28 ) ----
			// IcmpPrefix ignores case and StripLeading does not: cut the prefix by length; a switch whose rest is not a
			// number ( `limits3` ) is refused with a warning instead of reading 0
			option = option.Right( option.Length() - 5 );
			if( R_BakeSwitchNumber( option, "limit" ) )
			// ---- END TRACK J ----
			{
				limit = atoi( option );
				limit = Max( 1000, limit );
			}
		}
		// ---- TRACK J ( WP-J28 ) ----
		else if( option.IcmpPrefix( "bounceGain" ) == 0 )
		{
			option = option.Right( option.Length() - 10 );		// the prefix ignores case; StripLeading did not
			if( R_BakeSwitchNumber( option, "bounceGain" ) )
			{
				bounceGain = Max( 0.0f, ( float )atof( option ) );
			}
		}
		// ---- END TRACK J ----
		else if( option.IcmpPrefix( "bounce" ) == 0 )
		{
			// ---- TRACK J ( WP-J28 ) ----
			option = option.Right( option.Length() - 6 );		// the prefix ignores case; StripLeading did not
			if( R_BakeSwitchNumber( option, "bounce" ) )		// `bounces3` would read 0 and bake one bounce
			{
				bounces = idMath::ClampInt( 1, 8, atoi( option ) );
			}
			// ---- END TRACK J ----
		}
		// ---- TRACK J ( WP-J7 ) ----
		else if( option.IcmpPrefix( "dirGain" ) == 0 )
		{
			option = option.Right( option.Length() - 7 );		// the prefix ignores case; StripLeading did not
			if( R_BakeSwitchNumber( option, "dirGain" ) )
			{
				dirGain = Max( 1.0f, ( float )atof( option ) );
			}
		}
		// ---- END TRACK J ----
		// ---- WP-R2 ( Wave 1B ) ----
		else if( option.IcmpPrefix( "lightSetWindow" ) == 0 )
		{
			option = option.Right( option.Length() - 14 );		// the prefix ignores case; StripLeading did not
			if( R_BakeSwitchNumber( option, "lightSetWindow" ) )
			{
				lightSetWindow = idMath::ClampFloat( 0.0f, 1.0f, ( float )atof( option ) );
			}
		}
		// ---- END WP-R2 ----
		else if( option.IcmpPrefix( "grid" ) == 0 )
		{
			if( ( i + 5 ) < args.Argc() )
			{
				// skip res
				i++;

				// skip (
				i++;

				gridSize[0] = atoi( args.Argv( i++ ) );
				gridSize[1] = atoi( args.Argv( i++ ) );
				gridSize[2] = atoi( args.Argv( i++ ) );

				// ---- TRACK J ( WP-J28 ) ----
				// i now points at ')'; the for-loop's i++ advances to the next switch.
				continue;
				// ---- END TRACK J ----
			}
		}
		else if( option.IcmpPrefix( "mt" ) == 0 )
		{
			// ---- TRACK J ( WP-J28 ) ----
			// IcmpPrefix ignores case and StripLeading does not: cut the prefix by length
			option = option.Right( option.Length() - 2 );
			// ---- END TRACK J ----
			int threads = atoi( option );
			if( threads > 0 )
			{
				int maxCores = parallelJobManager->GetLogicalCpuCores();
				numThreads = idMath::ClampInt( 1, maxCores, threads );
			}
		}
		else if( option.Icmp( "exactHalf" ) == 0 )
		{
			exactHalf = true;
		}
		else if( option.Icmp( "exactSh" ) == 0 )
		{
			exactSh = true;
		}
		// ---- TRACK J ( WP-J7 ) ----
		else if( option.Icmp( "harmonics" ) == 0 )
		{
			useHarmonics = true;
		}
		// ---- END TRACK J ----
		else if( option.Icmp( "noPreviewBlit" ) == 0 )
		{
			noPreviewBlit = true;
		}
		else if( option.Icmp( "fastReadback" ) == 0 )
		{
			fastReadback = true;
		}
		else if( option.Icmp( "exactStream" ) == 0 )
		{
			exactStream = true;
		}
		// ---- TRACK J ( WP-J33 ) ----
		else if( option.Icmp( "rays" ) == 0 )
		{
			useRays = true;
			explicitMode = true;
		}
		else if( option.Icmp( "capture" ) == 0 )
		{
			useRays = false;
			explicitMode = true;
		}
		else if( option.Icmp( "rayInfo" ) == 0 )
		{
			rayInfo = true;
		}
		else if( option.IcmpPrefix( "rayFace" ) == 0 )
		{
			option = option.Right( option.Length() - 7 );
			if( R_BakeSwitchNumber( option, "rayFace" ) )
			{
				rayFace = atoi( option );
			}
		}
		else if( option.IcmpPrefix( "raySub" ) == 0 )
		{
			option = option.Right( option.Length() - 6 );
			if( R_BakeSwitchNumber( option, "raySub" ) )
			{
				raySub = idMath::ClampInt( 1, 8, atoi( option ) );
			}
		}
		else if( option.IcmpPrefix( "rayCompareAt" ) == 0 )
		{
			// part F: rayCompareAt<area>_<point>, the probe of that index in that area's grid ( gate 4's tables name them so )
			option = option.Right( option.Length() - 12 );
			const int sep = option.Find( '_' );
			idStr areaPart = ( sep > 0 ) ? option.Left( sep ) : idStr( "" );
			idStr pointPart = ( sep > 0 ) ? option.Right( option.Length() - sep - 1 ) : idStr( "" );
			if( sep > 0 && R_BakeSwitchNumber( areaPart, "rayCompareAt" ) && R_BakeSwitchNumber( pointPart, "rayCompareAt" ) )
			{
				rayCompareAt.Append( idVec2i( atoi( areaPart ), atoi( pointPart ) ) );
				rayCompare = Max( rayCompare, 1 );
			}
			else
			{
				idLib::Warning( "bakeLightGrids: rayCompareAt takes <area>_<point>, e.g. rayCompareAt1_2316" );
				helpRequested = true;		// Neon F5: a mistyped compare does not fall through into a bake
			}
		}
		else if( option.IcmpPrefix( "rayCompare" ) == 0 )
		{
			option = option.Right( option.Length() - 10 );
			if( R_BakeSwitchNumber( option, "rayCompare" ) )
			{
				rayCompare = Max( 1, atoi( option ) );
			}
		}
		else if( option.Icmp( "rayBounceBC6H" ) == 0 )
		{
			rayBounceBC6H = true;
		}
		else if( option.Icmp( "rayNoShortcut" ) == 0 )
		{
			rayNoShortcut = true;
		}
		else if( option.Icmp( "rayNoFilter" ) == 0 )
		{
			rayNoFilter = true;		// part E
		}
		else if( option.Icmp( "rayNoSky" ) == 0 )
		{
			rayNoSky = true;		// part F
		}
		else if( option.Icmp( "noLightSets" ) == 0 )
		{
			noLightSets = true;		// TRACK J ( WP-J29 )
		}
		else if( option.Icmp( "raySeeClosedPortals" ) == 0 )
		{
			raySeeClosedPortals = true;		// part G
		}
		else if( option.Icmp( "raySeeWorldBackFaces" ) == 0 )
		{
			raySeeWorldBackFaces = true;	// review stage 2
		}
		else if( option.Icmp( "rayWorldBackAll" ) == 0 )
		{
			rayWorldBackAll = true;		// review stage 2: the first form
		}
		else if( option.Icmp( "rayNearZero" ) == 0 )
		{
			rayNearZero = true;		// part G
		}
		else if( option.Icmp( "rayValid" ) == 0 )
		{
			rayValid = true;
		}
		else if( option.Icmp( "rayCpuProject" ) == 0 )
		{
			rayCpuProject = true;
		}
		else if( option.IcmpPrefix( "rayBatch" ) == 0 )
		{
			option = option.Right( option.Length() - 8 );
			if( R_BakeSwitchNumber( option, "rayBatch" ) )
			{
				rayBatch = Max( 1, atoi( option ) );
			}
		}
		else if( option.IcmpPrefix( "rayLight" ) == 0 )
		{
			option = option.Right( option.Length() - 8 );
			if( R_BakeSwitchNumber( option, "rayLight" ) )
			{
				rayLights.AddUnique( Max( 0, atoi( option ) ) );
			}
		}
		// ---- END TRACK J ----
		else if( option.Icmp( "h" ) == 0 || option.Icmp( "help" ) == 0 )
		{
			helpRequested = true;
			break;
		}
	}

	// ---- TRACK J ( WP-J33 ) part G: 256 rays a face side unless raySub was given ( Neon G2: rayFace256 alone stays within a batch ) ----
	if( raySub <= 0 )
	{
		raySub = Max( 1, 256 / Max( 1, rayFace ) );
	}
	// ---- END TRACK J ----

	if( helpRequested )
	{
		idLib::Printf( "USAGE: bakeLightGrids [<switches>...]\n\n" );
		idLib::Printf( "<Switches>\n" );
		idLib::Printf( " limit[num] : max probes per BSP area (default %i)\n", MAX_AREA_LIGHTGRID_POINTS );
		// ---- TRACK J ( WP-J28 ) ----
		idLib::Printf( " bounce[num] : number of bounces (default r_lightGridBounces = %i)\n", r_lightGridBounces.GetInteger() );
		idLib::Printf( " bounceGain[num] : diffuse bounce return multiplier for bounces 2+ (default 1.0)\n" );
		// ---- END TRACK J ----
		// ---- TRACK J ( WP-J7 ) ----
		idLib::Printf( " dirGain[num] : one-sided L1 directional darkening on last bounce (default r_lightGridDirGain = %.2f, >= 1)\n", r_lightGridDirGain.GetFloat() );
		// ---- END TRACK J ----
		idLib::Printf( " grid( xdim ydim zdim ) : light grid size steps into each direction (default 64 64 128)\n" );
		idLib::Printf( " mt[num] : number of threads used for baking (default max logical cores)\n" );
		idLib::Printf( " exactHalf : convert half floats with F16toF32 instead of the bake's table\n" );
		idLib::Printf( " exactSh : project each probe with today's per-sample loop instead of the bake's SH table\n" );
		idLib::Printf( "           ( today's whole loop, so its radiance is converted with F16toF32 whatever exactHalf says )\n" );
		// ---- TRACK J ( WP-J7 ) ----
		idLib::Printf( " harmonics : make each tile from the probe's L4 harmonics, as bakes before WP-J7 did ( default: the direct cosine sum of the six faces )\n" );
		// ---- END TRACK J ----
		idLib::Printf( " noPreviewBlit : do not show each captured face on the screen ( refused on Vulkan )\n" );
		idLib::Printf( " fastReadback : read a probe's six captured faces with one wait instead of one wait a face\n" );
		idLib::Printf( " exactStream : capture a whole area before running its jobs instead of batches of %i probes\n", LIGHTGRID_STREAM_BATCH );
		// ---- TRACK J ( WP-J33 ) ----
		idLib::Printf( " rays : fill the probes' faces by ray queries ( default when Vulkan ray queries are available; enabled via r_rayTracing / r_bakeRayTracing ): every light kind, fog and blend lights, the materials' lit and unlit stages; later bounces by the shortcut ( bounce 0's tile kept, the bounce term traced alone )\n" );
		idLib::Printf( " rayBounceBC6H : a later bounce reads the BC6H atlases a capture reads ( default: the bake's own atlases at full precision )\n" );
		idLib::Printf( " rayNoShortcut : a later bounce is traced and shaded in full ( shadow rays again ), not by the shortcut\n" );
		idLib::Printf( " rayNoFilter : the filter surfaces ( stain decals: unlit stages that only multiply what lies below ) are not drawn\n" );
		idLib::Printf( " rayNoSky : the sky stages ( sky box, wobble sky ) are not drawn ( the sky surfaces stay black, as before part F )\n" );
		idLib::Printf( " raySeeClosedPortals : the rays see past closed areaportals ( shut doors ); by default a closed portal is black, as a capture draws nothing behind it\n" );
		idLib::Printf( " raySeeWorldBackFaces : the rays pass the back face of a world surface ( the map's brushes and patches ) to what lies beyond; by default it is black, as a capture culls it and draws nothing its portal flood did not reach; only a back face of another area than the probe's own\n" );
		idLib::Printf( " rayWorldBackAll : a world back face is black in the probe's own area too\n" );
		idLib::Printf( " rayNearZero : a bake's rays start at the probe; by default they start where the capture's near plane is ( r_znear along the face's axis; rayCompare and rayInfo keep their own start )\n" );
		idLib::Printf( " rayValid : a probe whose rays hit back faces more than a quarter of the time ( inside a prop or a wall ) is marked invalid; the census is printed either way\n" );
		idLib::Printf( " rayCpuProject : force legacy CPU cosine-sum face readback and worker jobs instead of GPU cosine-sum tile projection\n" );
		idLib::Printf( " rayBatch[num] : at most num probes a GPU batch ( default: as many as fit, up to 128 )\n" );
		idLib::Printf( " rayLight[num] : the light filter: only the world's light def num ( repeatable ), the lights alone ( no unlit stage, additive surface or fog colour adds ); blend and fog lights always\n" );
		idLib::Printf( " capture : the faces by six engine renders a probe ( explicit opt-in when Vulkan ray queries are available; fallback otherwise )\n" );
		idLib::Printf( " noLightSets : with rays, every light in the base bake as before; by default the light sets ( lights that change: bounce_set, d3xp/Light.cpp ) are left out of it and baked apart, each alone at its reference strength, into area<N>_sets.bin ( WP-J29 )\n" );
		// ---- WP-R2 ( Wave 1B ) ----
		idLib::Printf( " lightSetWindow[num] : L2 band windowing factor 0 .. 1 for baked light sets ( default 1.0, recommended 0.8 )\n" );
		// ---- END WP-R2 ----
		idLib::Printf( " rayFace[32|64|128|256] : the ray faces' size ( default 64 )\n" );
		idLib::Printf( " raySub[num] : sub-rays a texel side for the first bounce ( default: 256 rays a face side, so 4 at the default rayFace64, 1 at rayFace256: what gate 5 needs )\n" );
		idLib::Printf( " rayInfo : the ray scene's counts, sizes and build time and a timed trial of 1,000 probes; bakes nothing\n" );
		idLib::Printf( " rayCompare[num] : the first num probes of each area by both sources at 256: distances, face colours and tiles compared ( EXRs of failures under fs_savepath raycompare/ ); bakes nothing\n" );
		idLib::Printf( " rayCompareAt[area]_[point] : rayCompare of that probe only ( its index in the area's grid, as gate 4's tables name it ); repeatable\n" );
		// ---- END TRACK J ----
		return;
	}

	if( !tr.primaryWorld )
	{
		idLib::Printf( "No primary world loaded.\n" );
		return;
	}

	if( !tr.primaryView )
	{
		idLib::Printf( "No primary view.\n" );
		return;
	}

	//puncho start - concurrency TB0/TB1: no return below this; R_BakeEnd at the end restores every switch the bake
	// changes and frees the tables. stageTime is the end of the last timed stage ( R_BakeStage )
	//puncho - concurrency RA2-03: a capture that is not shown can present a Vulkan swapchain image that never reached the
	// present layout, so the switch is refused there
	if( noPreviewBlit && deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		common->Printf( "noPreviewBlit is refused on Vulkan; the preview blits run\n" );
		noPreviewBlit = false;
	}

	// ---- TRACK J ( WP-J33 ) ----
	if( !explicitMode && !rayInfo && rayCompare <= 0 && R_RayBakeAvailable( false ) )
	{
		useRays = true;
		common->Printf( "bakeLightGrids: defaulting to Vulkan ray queries (pass 'capture' for raster cubemaps)\n" );
	}
	// rayInfo and rayCompare trace too; each refusal comes before the bake starts, so nothing needs undoing
	const bool traces = useRays || rayInfo || rayCompare > 0;
	if( traces )
	{
		if( !R_LightGridFaceSizeValid( rayFace ) )
		{
			common->Printf( "bakeLightGrids: rayFace%i refused: 32, 64, 128 or 256\n", rayFace );
			return;
		}
		if( exactSh && rayFace != ENVPROBE_CAPTURE_SIZE )
		{
			common->Printf( "bakeLightGrids: exactSh with rays needs rayFace256 ( its loop is the capture's size )\n" );
			return;
		}
		if( !R_RayBakeAvailable( true ) )
		{
			return;
		}
		const int badTexels = R_LightGridRayTexelCheck( rayFace );
		common->Printf( "rays: rayFace%i raySub%i; ray directions the job's cube lookup places elsewhere: %i of %i\n", rayFace, raySub, badTexels, 6 * rayFace * rayFace );
		if( useRays && !rayInfo && rayCompare == 0 )
		{
			common->Printf( "rays: %i bounces%s%s%s; %sreflection-cube stages and translucent surfaces other than additive and filter ones are not drawn ( RB-2 )\n", bounces,
							bounces > 1 ? ( rayNoShortcut ? ", later ones traced and shaded in full ( rayNoShortcut )" : ", later ones by the shortcut" ) : "",
							bounces > 1 ? ( rayBounceBC6H ? ", reading the BC6H atlases ( rayBounceBC6H )" : ", reading the bake's own atlases" ) : "",
							rayValid ? "; rayValid" : "", rayNoSky ? "sky stages ( rayNoSky ), " : "" );
		}
	}
	// ---- END TRACK J ----

	// ---- TRACK J ( WP-J34 review r2, stage 2, 1 ): the bake's inputs on record ( RenderWorld_envprobes.cpp ); after
	// WP-J33's refusals of a switch, as the probe bake prints it after its own switch refusals ----
	// the integration with WP-J33 ( 2026-12-03 ): the switches a ray bake rests on, as parsed ( raySub as in force: 256 rays
	// a face side when it was not given ); r_bakeRayTracing is in the line's cvars
	// ---- WP-EMISSIVE-LIGHTS (P0-1, P1-2): wait for the game thread before lifting the legacy-.lightgrid proxy gate
	// for the duration of bakeLightGrids so mode 1 ("auto") bakes emissive proxies into the new .lightgrid and stamps
	// emissiveProxyLights 1, and ensure any pending emissive proxy rebuild or activation takes effect immediately on
	// the main thread before R_LightSetsCollect / R_BakeMoment / R_RayBakeBuildScene or raster capture begins ----
	commonLocal.WaitGameThread();
	struct scopedEmissiveProxyBakeOverride_t
	{
		idRenderWorldLocal* world;
		explicit scopedEmissiveProxyBakeOverride_t( idRenderWorldLocal* w ) : world( w )
		{
			if( world != NULL )
			{
				world->emissiveProxyBakeOverride = true;
			}
		}
		~scopedEmissiveProxyBakeOverride_t()
		{
			if( world != NULL && tr.worlds.FindIndex( world ) >= 0 )
			{
				world->emissiveProxyBakeOverride = false;
				world->emissiveProxyLastUpdateFrame = -1;
				world->emissiveProxyCachedActive = !world->AreEmissiveProxiesActive();
			}
		}
	} emissiveProxyBakeScope( tr.primaryWorld );
	tr.primaryWorld->FlushPendingEmissiveProxyWork( true );
	if( tr.primaryView != NULL )
	{
		tr.primaryWorld->UpdateEmissiveProxyLights( NULL, &tr.primaryView->renderView );
	}

	// ---- TRACK J ( WP-J29 ): the light sets of a ray bake ( RenderWorld_lightsets.cpp ) ----
	lightSetBake_t setBake;
	if( useRays && !rayInfo && rayCompare == 0 )
	{
		R_LightSetsCollect( tr.primaryWorld, tr.primaryView->renderView, setBake, !noLightSets && rayLights.Num() == 0 && !rayBounceBC6H && !useHarmonics && !exactSh );
	}
	// ---- END TRACK J ----
	idStr bakeSwitches;
	bakeSwitches.Format( "source %s bounces %i rayFace %i raySub %i raysPerFaceSide %i rayInfo %i rayCompare %i rayCompareAt %i rayBounceBC6H %i rayNoShortcut %i rayValid %i rayBatch %i rayNoFilter %i rayNoSky %i raySeeClosedPortals %i raySeeWorldBackFaces %i rayWorldBackAll %i rayNearZero %i rayLights",
						 useRays ? "rays" : "capture", bounces, rayFace, raySub, rayFace * raySub, rayInfo ? 1 : 0, rayCompare, rayCompareAt.Num(),
						 rayBounceBC6H ? 1 : 0, rayNoShortcut ? 1 : 0, rayValid ? 1 : 0, rayBatch, rayNoFilter ? 1 : 0, rayNoSky ? 1 : 0,
						 raySeeClosedPortals ? 1 : 0, raySeeWorldBackFaces ? 1 : 0, rayWorldBackAll ? 1 : 0, rayNearZero ? 1 : 0 );
	if( rayLights.Num() == 0 )
	{
		bakeSwitches += " all";
	}
	for( int i = 0; i < rayLights.Num(); i++ )
	{
		bakeSwitches += va( " %i", rayLights[i] );
	}
	bakeSwitches += va( " lightSets %i", setBake.sets.Num() );		// TRACK J ( WP-J29 )
	bakeSwitches += va( " lightSetWindow %.3f", lightSetWindow );	// WP-R2 ( Wave 1B )
	bakeSwitches += va( " rayCpuProject %i", rayCpuProject ? 1 : 0 );
	extern void R_BakePrintSettings( const char* bakeName, const renderView_t& view, const char* switches );
	R_BakePrintSettings( "bakeLightGrids", tr.primaryView->renderView, bakeSwitches.c_str() );
	// ---- END TRACK J ----
	bakeContext_t* bake = R_BakeBegin( exactHalf );
	// ---- TRACK J ( WP-J28 ) ----
	bake->bounceGain = bounceGain;
	bake->lightGridCapture = true;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J7 ) ----
	// the owner's choice: -harmonics keeps today's SH tile; the default makes the tile straight from the faces
	bake->useHarmonics = useHarmonics;
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J33 ): the capture's faces; the ray bake sets its rayFace here ----
	bake->lightGridFaceSize = ( useRays && rayCompare == 0 ) ? rayFace : ENVPROBE_CAPTURE_SIZE;	// rayCompare's faces are the capture's 256 ( Neon, part C review 9 )
	// ---- END TRACK J ----
	if( useHarmonics && !exactSh )
	{
		//puncho - concurrency RB3-01: recorded in the context before it is filled; a failed allocation is the engine's
		// recoverable error, after which R_BakeEndAfterError gives back what the bake already holds
		bake->shTable = ( lightGridShSample_t* )Mem_Alloc( LIGHTGRID_SH_TABLE_SAMPLES * sizeof( lightGridShSample_t ), TAG_RENDER );
		if( bake->shTable == NULL )
		{
			common->Error( "bakeLightGrids: out of memory for the SH table" );
		}
		bake->shTableNum = R_BuildLightGridShTable( bake->shTable, bake->lightGridFaceSize );	// TRACK J ( WP-J33 ): faceSize
	}
	// ---- TRACK J ( WP-J7 ) ----
	if( !useHarmonics && !exactSh )
	{
		//puncho - concurrency RB3-01: recorded in the context before it is filled; a failed allocation is the engine's
		// recoverable error, after which R_BakeEndAfterError gives back what the bake already holds
		bake->cosineTable = ( lightGridCosineTable_t* )Mem_Alloc( sizeof( lightGridCosineTable_t ), TAG_RENDER );
		if( bake->cosineTable == NULL )
		{
			common->Error( "bakeLightGrids: out of memory for the cosine table" );
		}
		memset( bake->cosineTable, 0, sizeof( lightGridCosineTable_t ) );
		bake->cosineTable->samples = ( lightGridCosineSample_t* )Mem_Alloc( LIGHTGRID_SH_TABLE_SAMPLES * sizeof( lightGridCosineSample_t ), TAG_RENDER );
		if( bake->cosineTable->samples == NULL )
		{
			common->Error( "bakeLightGrids: out of memory for the cosine sample table" );
		}
		bake->cosineTable->numSamples = R_BuildLightGridCosineTable( bake->cosineTable, bake->lightGridFaceSize );	// TRACK J ( WP-J33 ): faceSize
	}
	// ---- END TRACK J ----
	uint64 stageTime = bake->startMicroSec;

	// TB3a: a probe's six faces read back with one wait; the copy path is R_ReadPixelsRGB16F's RGBA16F one, so any
	// other capture format keeps today's readback
	const bool sixFaceReadback = fastReadback &&globalImages->envprobeHDRImage->GetTextureHandle()->getDesc().format == nvrhi::Format::RGBA16_FLOAT;

	// TB2: batches on two alternating lists while the capture continues; needs the job lists ( useThreads )
	const bool streamJobs = !exactStream && useThreads;
	//puncho end

	int sysWidth = renderSystem->GetWidth();
	int sysHeight = renderSystem->GetHeight();

	baseName = tr.primaryWorld->mapName;
	baseName.StripFileExtension();

	captureSize = ENVPROBE_CAPTURE_SIZE;

	idLib::Printf( "Using limit = %i\n", limit );
	idLib::Printf( "Using bounces = %i\n", bounces );
	// ---- TRACK J ( WP-J28 ) ----
	idLib::Printf( "Using bounceGain = %.3f\n", bounceGain );
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J7 ) ----
	if( useHarmonics )
	{
		idLib::Printf( "Using tiles = harmonics\n" );
	}
	else
	{
		idLib::Printf( "Using tiles = direct cosine sum\n" );
	}
	idLib::Printf( "Using dirGain = %.3f\n", dirGain );
	{
		// part E: the world the bake sees ( a retail map's lights move and flicker with game time: two bakes compare only
		// in the same world ): the game time and a hash of every light def's origin, axis, colour parms and shader
		uint32 hash = 2166136261u;
		int numLights = 0;
		for( int i = 0; i < tr.primaryWorld->lightDefs.Num(); i++ )
		{
			const idRenderLightLocal* ldef = tr.primaryWorld->lightDefs[i];
			if( ldef == NULL || ldef->parms.allowLightInViewID != 0 )		// the bake's rule ( R_RayBakeGather )
			{
				continue;
			}
			numLights++;
			// Neon's review: every float of the light's placement and shape and all its parms, the slot, the shader by name
			float words[3 + 9 + 3 + 3 + 3 * 5 + MAX_ENTITY_SHADER_PARMS + 1];
			int w = 0;
			for( int k = 0; k < 3; k++ )
			{
				words[w++] = ldef->parms.origin[k];
				words[w++] = ldef->parms.axis[k].x;
				words[w++] = ldef->parms.axis[k].y;
				words[w++] = ldef->parms.axis[k].z;
				words[w++] = ldef->parms.lightRadius[k];
				words[w++] = ldef->parms.lightCenter[k];
				words[w++] = ldef->parms.target[k];
				words[w++] = ldef->parms.right[k];
				words[w++] = ldef->parms.up[k];
				words[w++] = ldef->parms.start[k];
				words[w++] = ldef->parms.end[k];
			}
			for( int k = 0; k < MAX_ENTITY_SHADER_PARMS; k++ )
			{
				words[w++] = ldef->parms.shaderParms[k];
			}
			words[w++] = ( float )( i + ( ldef->parms.pointLight ? 1 << 20 : 0 ) + ( ldef->parms.parallel ? 1 << 21 : 0 ) + ( ldef->parms.noShadows ? 1 << 22 : 0 ) );
			for( int k = 0; k < w; k++ )
			{
				const float v = ( words[k] == 0.0f ) ? 0.0f : words[k];		// -0 as 0
				const byte* bytes = ( const byte* )&v;
				for( int b = 0; b < 4; b++ )
				{
					hash = ( hash ^ bytes[b] ) * 16777619u;
				}
			}
			const idMaterial* lightShader = ldef->lightShader;
			for( const char* c = ( lightShader != NULL ) ? lightShader->GetName() : ""; ; c++ )
			{
				hash = ( hash ^ ( byte )*c ) * 16777619u;		// the name with its end: an address differs from run to run
				if( *c == '\0' )
				{
					break;
				}
			}
			// TRACK J ( WP-J26 ): an emitter at emit_texture 1 draws its material through the curve, at 2 as a texture light; hashed only
			// where it is not 0, so every hash printed before the key keeps its value ( the emitter block itself is not in this hash )
			if( ldef->parms.emitter.enabled && ldef->parms.emitter.textureMode != EMT_OWN )
			{
				hash = ( hash ^ ( byte )( 0x40 + ldef->parms.emitter.textureMode ) ) * 16777619u;
			}
		}
		idLib::Printf( "bake world: game time %i ms ( group 1: %i ), %i light defs, lights hash %08x\n", tr.primaryView->renderView.time[0], tr.primaryView->renderView.time[1], numLights, hash );
	}
	// ---- END TRACK J ----
	idLib::Printf( "Preferred lightGridSize (%i %i %i)\n", ( int )gridSize[0], ( int )gridSize[1], ( int )gridSize[2] );

	const viewDef_t primary = *tr.primaryView;

	// Offline authoring data only; runtime consumes the existing light-grid cell size.
	idList<idVec3, TAG_RENDER> areaGridSizes;
	idList<int, TAG_RENDER> areaGridLimits;
	idList<int, TAG_RENDER> areaHintEntities;
	areaGridSizes.SetNum( tr.primaryWorld->NumAreas() );
	areaGridLimits.SetNum( tr.primaryWorld->NumAreas() );
	areaHintEntities.SetNum( tr.primaryWorld->NumAreas() );
	for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
	{
		areaGridSizes[a] = gridSize;
		areaGridLimits[a] = limit;
		areaHintEntities[a] = -1;
	}
	idMapFile hintMap;
	idStr hintName = baseName;
	hintName.SetFileExtension( "map" );
	if( hintMap.Parse( hintName ) )
	{
		for( int e = 0; e < hintMap.GetNumEntities(); e++ )
		{
			const idDict& args = hintMap.GetEntity( e )->epairs;
			if( idStr::Cmp( args.GetString( "classname" ), "info_lightgrid_hint" ) != 0 )
			{
				continue;
			}
			const int area = tr.primaryWorld->PointInArea( args.GetVector( "origin" ) );
			const idVec3 size = args.GetVector( "gridSize", "0 0 0" );
			if( area < 0 || size.x <= 0.0f || size.y <= 0.0f || size.z <= 0.0f )
			{
				common->Warning( "light-grid hint entity %d has invalid area/gridSize", e );
				continue;
			}
			if( areaHintEntities[area] >= 0 )
			{
				common->Warning( "light-grid hint entity %d ignored: area %d already uses entity %d", e, area, areaHintEntities[area] );
				continue;
			}
			//puncho start - light-grid hints (P2 review): a cell under 16 units drives the grid counts of an open area
			// toward overflow, and a limit below 100 was silently the default and had no ceiling; clamp both to what
			// SetupLightGrid and the atlas can take, and say so. No limit key keeps the bake's own limit
			const idVec3 cellSize( Max( 16.0f, size.x ), Max( 16.0f, size.y ), Max( 16.0f, size.z ) );
			const idKeyValue* limitKey = args.FindKey( "limit" );
			const int hintLimit = limitKey != NULL ? atoi( limitKey->GetValue() ) : limit;
			const int cellLimit = limitKey != NULL ? idMath::ClampInt( 100, MAX_AREA_LIGHTGRID_POINTS, hintLimit ) : limit;
			if( cellSize != size || cellLimit != hintLimit )
			{
				common->Warning( "light-grid hint entity %d clamped to gridSize >= 16 and limit %d to %d", e, 100, MAX_AREA_LIGHTGRID_POINTS );
			}
			areaHintEntities[area] = e;
			areaGridSizes[area] = cellSize;
			areaGridLimits[area] = cellLimit;
			common->Printf( "light-grid hint entity %d area %d grid %.0f %.0f %.0f limit %d\n", e, area, cellSize.x, cellSize.y, cellSize.z, areaGridLimits[area] );
			//puncho end
		}
	}

	int totalProcessedAreas = 0;
	int totalProcessedProbes = 0;
	int	totalStart = Sys_Milliseconds();
	const bool useRayGpuTiles = useRays && !rayInfo && rayCompare == 0 && !useHarmonics && !exactSh && !rayCpuProject;

	// Carbon Minor 5: run SetupLightGrid once per area (not bounces times); print once when useRayGpuTiles skips per-bounce SetupLightGrid
	for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
	{
		portalArea_t* area = &tr.primaryWorld->portalAreas[a];

		area->lightGrid.SetupLightGrid( area->globalBounds, tr.primaryWorld->mapName, tr.primaryWorld, areaGridSizes[a], a, tr.primaryWorld->NumAreas(), areaGridLimits[a], useRayGpuTiles );

		//puncho - light-grid hints (P2 review): with r_lightGridAtlasEdgeRule on SetupLightGrid has already coarsened
		// the grid to fit, so only the rule's off position reaches this; drop the points so the file stores no
		// unbaked probes for the area, and the loaders skip its oversized bounds
		if( LightGridAtlasTooLarge( area->lightGrid.lightGridBounds, LIGHTGRID_IRRADIANCE_SIZE ) )
		{
			idLib::Warning( "light grid area %i refused: atlas exceeds %i (lg_refused 1)", a, MAX_LIGHTGRID_ATLAS_EDGE );
			area->lightGrid.lightGridPoints.Clear();
			continue;
		}

		int numGridPoints = area->lightGrid.CountValidGridPoints();
		if( numGridPoints == 0 )
		{
			continue;
		}

		totalProcessedAreas++;
		totalProcessedProbes += numGridPoints;
	}

	stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );	//puncho - concurrency TB0

	// ---- TRACK J ( WP-J33 ): the ray scene; rayInfo and rayCompare end here, having written nothing ----
	rayBakeTraceParms_t rayParms;
	memset( &rayParms, 0, sizeof( rayParms ) );
	rayBakeTimes_t rayTimes;
	memset( &rayTimes, 0, sizeof( rayTimes ) );
	// part D: the bounce-0 store's place of each area's first probe, and the probes rayValid marked invalid ( reapplied after
	// every SetupLightGrid of a later bounce, which validates the points again )
	idList<int, TAG_RENDER> areaStoreFirst;
	idList<int, TAG_RENDER> areaStoreCount;
	idList<idList<int, TAG_RENDER>, TAG_RENDER> rayInvalid;
	rayCensus_t census;
	memset( &census, 0, sizeof( census ) );
	float* bounce0Store = NULL;
	if( traces )
	{
		rayBakeLightFilter_t filter;
		filter.lightDefs = &rayLights;
		filter.lightsOnly = true;
		filter.reference = false;		// TRACK J ( WP-J29 )
		filter.quiet = false;
		// TRACK J ( WP-J29 ): with light sets the base pass leaves the sets' lights out, and only them ( unlit stages, sky and
		// additive surfaces as without a filter )
		if( setBake.sets.Num() > 0 )
		{
			filter.lightDefs = &setBake.baseLights;
			filter.lightsOnly = false;
			filter.quiet = true;
		}
		const bool preloadAllLightImages = ( setBake.sets.Num() > 0 );
		if( !R_RayBakeBuildScene( tr.primaryWorld, primary.renderView, rayInfo || rayCompare > 0, ( rayLights.Num() > 0 || setBake.sets.Num() > 0 ) ? &filter : NULL, !rayNoFilter, !rayNoSky, !raySeeClosedPortals, raySeeWorldBackFaces ? 0 : rayWorldBackAll ? 2 : 1, preloadAllLightImages ) )
		{
			R_BakeEnd( true );		// releases whatever the scene made
			return;
		}
		stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );
		if( rayInfo || rayCompare > 0 )
		{
			if( rayInfo )
			{
				R_LightGridRayInfo( rayFace, raySub, bounces );
			}
			if( rayCompare > 0 )
			{
				R_LightGridRayCompare( rayCompare, primary, bake, rayCompareAt );
			}
			// the measuring modes set every area's grid up as a bake would: the map's own grid back from its file
			tr.primaryWorld->SetupLightGrid();
			R_BakeEnd( true );
			return;
		}
		rayParms.faceSize = rayFace;
		rayParms.sub = raySub;
		rayParms.shade = RAYBAKE_SHADE_FULL;
		rayParms.cullBackFaces = true;
		// part G: from the capture's near plane ( r_znear, a quarter of it for a cramZNear view, as rayCompare ) along the face's
		// axis, so a ray starts r_znear / cos from the probe ( RB_RayTMin ); rayNearZero: at the probe
		rayParms.nearPlane = rayNearZero ? 0.0f : ( ( primary.renderView.cramZNear ) ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat() );
		rayParms.batchProbes = rayBatch;
		rayParms.bounceGain = bounceGain;

		// part D: one block for the bake, probes x LIGHTGRID_BOUNCE0_FLOATS, indexed by an area's first probe plus the probe's
		// place in the area's ( i, j, k ) order; freed by R_RayBakeRelease ( R_BakeEnd )
		areaStoreFirst.SetNum( tr.primaryWorld->NumAreas() );
		areaStoreCount.SetNum( tr.primaryWorld->NumAreas() );
		rayInvalid.SetNum( tr.primaryWorld->NumAreas() );
		for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
		{
			areaStoreFirst[a] = -1;
			areaStoreCount[a] = 0;
		}
		if( useRayGpuTiles )
		{
			// Carbon Minor 5: global back-face census once across all areas before GPU bounce-0 allocation
			const uint64 censusStart = Sys_Microseconds();
			idList<idVec3, TAG_RENDER> censusOrigins;
			idList<int, TAG_RENDER> censusAreas;
			idList<int, TAG_RENDER> censusIndexes;
			censusOrigins.Resize( Max( 1, totalProcessedProbes ) );
			censusAreas.Resize( Max( 1, totalProcessedProbes ) );
			censusIndexes.Resize( Max( 1, totalProcessedProbes ) );
			for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
			{
				const LightGrid& lg = tr.primaryWorld->portalAreas[a].lightGrid;
				if( lg.lightGridPoints.Num() == 0 )
				{
					continue;
				}
				const int gs0 = 1;
				const int gs1 = lg.lightGridBounds[0];
				const int gs2 = lg.lightGridBounds[0] * lg.lightGridBounds[1];
				for( int i = 0; i < lg.lightGridBounds[0]; i++ )
				{
					for( int j = 0; j < lg.lightGridBounds[1]; j++ )
					{
						for( int k = 0; k < lg.lightGridBounds[2]; k++ )
						{
							const int index = i * gs0 + j * gs1 + k * gs2;
							if( lg.lightGridPoints[index].valid )
							{
								censusOrigins.Append( lg.lightGridPoints[index].origin );
								censusAreas.Append( a );
								censusIndexes.Append( index );
							}
						}
					}
				}
			}
			if( censusOrigins.Num() > 0 )
			{
				idList<int, TAG_RENDER> back, hits;
				back.SetNum( censusOrigins.Num() );
				hits.SetNum( censusOrigins.Num() );
				if( !R_RayBakeCensus( censusOrigins.Ptr(), censusOrigins.Num(), back.Ptr(), hits.Ptr(), NULL, NULL ) )
				{
					common->Error( "bakeLightGrids rays: the census failed" );
				}
				int curArea = -1;
				int overInArea = 0;
				for( int p = 0; p < censusOrigins.Num(); p++ )
				{
					const int a = censusAreas[p];
					if( a != curArea )
					{
						if( overInArea > 16 )
						{
							common->Printf( "rays: census area %i: %i more probes over a quarter\n", curArea, overInArea - 16 );
						}
						curArea = a;
						overInArea = 0;
					}
					R_LightGridRayCensusAdd( census, back[p] );
					if( back[p] / ( float )RAYBAKE_CENSUS_RAYS <= RAYBAKE_BACK_FACE_SHARE )
					{
						continue;
					}
					if( overInArea++ < 16 )
					{
						const idVec3& o = censusOrigins[p];
						common->Printf( "rays: census area %i: probe %i at ( %.1f %.1f %.1f ): %.1f %% of its rays on back faces, %.1f %% hit%s\n", a, censusIndexes[p], o.x, o.y, o.z,
										100.0f * back[p] / RAYBAKE_CENSUS_RAYS, 100.0f * hits[p] / RAYBAKE_CENSUS_RAYS, rayValid ? ": marked invalid" : "" );
					}
					if( rayValid )
					{
						tr.primaryWorld->portalAreas[a].lightGrid.lightGridPoints[censusIndexes[p]].valid = 0;
						rayInvalid[a].Append( censusIndexes[p] );
						census.marked++;
					}
				}
				if( overInArea > 16 )
				{
					common->Printf( "rays: census area %i: %i more probes over a quarter\n", curArea, overInArea - 16 );
				}
				if( rayValid && census.marked > 0 )
				{
					totalProcessedAreas = 0;
					totalProcessedProbes = 0;
					for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
					{
						const int validCount = tr.primaryWorld->portalAreas[a].lightGrid.CountValidGridPoints();
						if( validCount > 0 )
						{
							totalProcessedAreas++;
							totalProcessedProbes += validCount;
						}
					}
				}
			}
			census.ms += ( Sys_Microseconds() - censusStart ) * 0.001;
			stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );

			idVec3 tileDirs[LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE];
			for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
			{
				for( int x = 0; x < LIGHTGRID_IRRADIANCE_SIZE; x++ )
				{
					const idVec2 octCoord = NormalizedOctCoord( x, y, LIGHTGRID_IRRADIANCE_SIZE );
					tileDirs[y * LIGHTGRID_IRRADIANCE_SIZE + x].FromOctahedral( octCoord );
				}
			}
			if( !R_RayBakeSetupCosineProject( bake->cosineTable, rayFace, tileDirs ) )
			{
				R_BakeEnd( true );
				return;
			}
			if( bounces > 1 && !rayNoShortcut && totalProcessedProbes > 0 )
			{
				if( !R_RayBakeAllocGpuBounce0( totalProcessedProbes ) )
				{
					R_BakeEnd( true );
					return;
				}
				common->Printf( "rays: GPU bounce-0 store: %i probes x %i floats = %.1f MB\n", totalProcessedProbes, LIGHTGRID_BOUNCE0_FLOATS,
								totalProcessedProbes * ( double )LIGHTGRID_BOUNCE0_FLOATS * sizeof( float ) / ( 1024.0 * 1024.0 ) );
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );
		}
		else if( bounces > 1 && !rayNoShortcut && totalProcessedProbes > 0 )
		{
			bounce0Store = R_RayBakeBounce0Store( ( int64 )totalProcessedProbes * LIGHTGRID_BOUNCE0_FLOATS );
			if( bounce0Store == NULL )
			{
				common->Printf( "bakeLightGrids rays: no memory for the bounce-0 store ( %i probes )\n", totalProcessedProbes );
				R_BakeEnd( true );
				return;
			}
			common->Printf( "rays: the bounce-0 store: %i probes x %i floats = %.1f MB\n", totalProcessedProbes, LIGHTGRID_BOUNCE0_FLOATS,
							totalProcessedProbes * ( double )LIGHTGRID_BOUNCE0_FLOATS * sizeof( float ) / ( 1024.0 * 1024.0 ) );
		}
	}
	// ---- END TRACK J ----

	// turn vsync off for faster capturing of the probes
	r_swapInterval.SetInteger( 0 );	//puncho - concurrency RA2-04: R_BakeBegin saved it, R_BakeEnd restores it

	// turn off clear in between views so we keep the progress bar visible
	r_clear.SetInteger( 0 );	//puncho - concurrency RA2-04: R_BakeBegin saved it, R_BakeEnd restores it

	idLib::Printf( "----------------------------------\n" );
	idLib::Printf( "Processing %i light probes in %i areas for %i bounces\n", totalProcessedProbes, totalProcessedAreas, bounces );
	//common->Printf( "ETA %5.1f minutes\n\n", ( totalEnd - totalStart ) / ( 1000.0f * 60 ) );

	// ---- TRACK J ( WP-J28 ) ----
	idList<idList<halfFloat_t>, TAG_RENDER> prevBounceAtlases;
	idList<idList<halfFloat_t>, TAG_RENDER> baseFloorAtlases;
	if( bounces > 1 )
	{
		prevBounceAtlases.SetNum( tr.primaryWorld->NumAreas() );
	}
	// ---- END TRACK J ----
	// ---- TRACK J ( WP-J29 ): the bounces of one pass: the base ( setPass NULL, as before ) or one light set's ----
	int storeCapacity = totalProcessedProbes;
	// review Opus 3: the base pass's last atlases by area, held while sets are baked ( written with the sets files )
	idList<idList<halfFloat_t, TAG_RENDER>, TAG_RENDER> heldAtlases;
	idStrList heldNames;
	idList<idVec2i, TAG_RENDER> heldSizes;
	heldAtlases.SetNum( tr.primaryWorld->NumAreas() );
	heldNames.SetNum( tr.primaryWorld->NumAreas() );
	heldSizes.SetNum( tr.primaryWorld->NumAreas() );
	int rayProgressLastMs = Sys_Milliseconds();
	if( useRayGpuTiles )
	{
		// Carbon Minor 8: pause game thread & flush swapchain once before ray baking; keep tr.takingEnvprobe = false
		commonLocal.WaitGameThread();
		tr.primaryWorld->FlushPendingEmissiveProxyWork( true );
		r_useScissor.SetBool( false );
		extern idCVar r_useParallelAddModels;
		extern idCVar r_useParallelAddShadows;
		extern idCVar r_useParallelAddLights;
		r_useParallelAddModels.SetBool( false );
		r_useParallelAddShadows.SetBool( false );
		r_useParallelAddLights.SetBool( false );
		tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
		stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );
	}
	auto runBounces = [&]( lightSetPass_t* setPass )
	{
	if( setPass != NULL )
	{
		for( int a = 0; a < prevBounceAtlases.Num(); a++ )
		{
			prevBounceAtlases[a].Clear();
		}
	}
	// ---- END TRACK J ----
	for( int bounce = 0; bounce < bounces; bounce++ )
	{
		// ---- TRACK J ( WP-J7 ) ----
		// D5 is the last bounce's only: an earlier bounce has not seen the room yet
		bake->activeDirGain = ( bounce == bounces - 1 ) ? dirGain : 1.0f;
		// ---- END TRACK J ----
		// TRACK J ( WP-J29 ): a light set's tile is kept before D5 ( D5 is not linear: sets would not add up, J33 gate 10 )
		if( setPass != NULL )
		{
			bake->activeDirGain = 1.0f;
		}
		int rayTestBatches = 0;		// TRACK J ( WP-J33 ) part F: r_bakeRayTestFail's count of this bounce's batches
		// ---- TRACK J ( WP-J33 ): a later bounce by rays reads the bounce before's atlases; bounce 0 at raySub, later ones at 1 ----
		if( useRays )
		{
			if( bounce > 0 )
			{
				if( !R_RayBakeBounceSetup( tr.primaryWorld, prevBounceAtlases, rayBounceBC6H, setPass != NULL ) )
				{
					common->Error( "bakeLightGrids rays: the bounce could not be set up" );
				}
				rayParms.sub = 1;
				rayParms.shade = rayNoShortcut ? RAYBAKE_SHADE_FULL : RAYBAKE_SHADE_BOUNCE;
				rayParms.addBounce = rayNoShortcut;
			}
			else
			{
				rayParms.sub = raySub;
				rayParms.shade = RAYBAKE_SHADE_FULL;
				rayParms.addBounce = false;
			}
		}
		// ---- END TRACK J ----

		// Pillar 2 + Pillar 3 fast path: cross-area GPU cosine-sum tile projection & chunked trace
		if( useRayGpuTiles )
		{
			struct gpuProbeRef_t
			{
				int area;
				int gridIndex;
				int coordX;
				int coordY;
				int coordZ;
			};
			idList<idVec3, TAG_RENDER> passOrigins;
			idList<gpuProbeRef_t, TAG_RENDER> passRefs;
			idList<int, TAG_RENDER> areaFirstRef;
			idList<int, TAG_RENDER> areaCountRef;
			const int numAreas = tr.primaryWorld->NumAreas();
			areaFirstRef.SetNum( numAreas );
			areaCountRef.SetNum( numAreas );
			int activeAreas = 0;
			for( int a = 0; a < numAreas; a++ )
			{
				areaFirstRef[a] = passRefs.Num();
				areaCountRef[a] = 0;
				if( setPass != NULL && ( a >= setPass->counts.Num() || setPass->counts[a] == 0 ) )
				{
					continue;
				}
				const LightGrid& lg = tr.primaryWorld->portalAreas[a].lightGrid;
				if( lg.lightGridPoints.Num() == 0 )
				{
					continue;
				}
				const byte* mask = ( setPass != NULL ) ? setPass->masks[a].Ptr() : NULL;
				const int gs0 = 1;
				const int gs1 = lg.lightGridBounds[0];
				const int gs2 = lg.lightGridBounds[0] * lg.lightGridBounds[1];
				for( int i = 0; i < lg.lightGridBounds[0]; i++ )
				{
					for( int j = 0; j < lg.lightGridBounds[1]; j++ )
					{
						for( int k = 0; k < lg.lightGridBounds[2]; k++ )
						{
							const int idx = i * gs0 + j * gs1 + k * gs2;
							if( !lg.lightGridPoints[idx].valid )
							{
								continue;
							}
							if( mask != NULL && !mask[idx] )
							{
								continue;
							}
							passOrigins.Append( lg.lightGridPoints[idx].origin );
							gpuProbeRef_t refEntry;
							refEntry.area = a;
							refEntry.gridIndex = idx;
							refEntry.coordX = i;
							refEntry.coordY = j;
							refEntry.coordZ = k;
							passRefs.Append( refEntry );
							areaCountRef[a]++;
						}
					}
				}
				if( areaCountRef[a] > 0 )
				{
					activeAreas++;
				}
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );

			if( passOrigins.Num() > 0 )
			{
				const int tileHalfs = LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE * 3;
				idList<halfFloat_t, TAG_RENDER> passTiles;
				passTiles.SetNum( passOrigins.Num() * tileHalfs );

				const int bounce0Mode = ( bounces > 1 && !rayNoShortcut )
											? ( ( bounce == 0 ) ? LIGHTGRID_BOUNCE0_STORE : LIGHTGRID_BOUNCE0_ADD )
											: LIGHTGRID_BOUNCE0_NONE;

				CommandlineProgressBar progressBar( passOrigins.Num(), sysWidth, sysHeight );
				if( setPass == NULL )
				{
					idLib::Printf( "Shooting %i grid probes across %i areas (bounce %i of %i)...\n", passOrigins.Num(), activeAreas, bounce + 1, bounces );
					progressBar.Start( false );
				}
				struct gpuProgressCtx_t
				{
					CommandlineProgressBar*	bar;
					int*					lastMs;
					bool					quiet;
				};
				gpuProgressCtx_t progressCtx;
				progressCtx.bar = ( setPass == NULL ) ? &progressBar : NULL;
				progressCtx.lastMs = &rayProgressLastMs;
				progressCtx.quiet = ( setPass != NULL );
				auto progressCb = []( int doneDelta, void* user )
				{
					gpuProgressCtx_t* ctx = ( gpuProgressCtx_t* )user;
					if( !ctx->quiet && ctx->bar != NULL )
					{
						ctx->bar->IncrementBatch( doneDelta, false );
					}
					const int nowMs = Sys_Milliseconds();
					if( ctx->lastMs != NULL && ( nowMs - *ctx->lastMs ) >= 1000 )
					{
						common->UpdateScreen( false );
						tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
						*ctx->lastMs = Sys_Milliseconds();
					}
				};

				const int bounceStartMs = Sys_Milliseconds();
				const bool ok = R_RayBakeTraceTiles( passOrigins.Ptr(), passOrigins.Num(), rayParms, bounce0Mode, 0, bake->activeDirGain,
													 passTiles.Ptr(), &bake->nonFinitePixels, &rayTimes, &rayTestBatches, bounce + 1, progressCb, &progressCtx );
				stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );
				if( !ok )
				{
					common->Error( "bakeLightGrids rays: the trace failed" );
				}
				if( setPass == NULL )
				{
					common->Printf( "traced and projected bounce %i (%i probes across %i areas) in %5.2f seconds\n", bounce + 1, passOrigins.Num(), activeAreas, ( Sys_Milliseconds() - bounceStartMs ) * 0.001f );
				}

				if( setPass != NULL )
				{
					if( bounce == bounces - 1 )
					{
						// Pillar 3: feed flat GPU tiles directly into R_LightSetsTakeTile (no irradianceAtlas alloc/scatter)
						for( int p = 0; p < passRefs.Num(); p++ )
						{
							R_LightSetsTakeTile( setPass, passRefs[p].area, passRefs[p].gridIndex, passTiles.Ptr() + ( size_t )p * tileHalfs, lightSetWindow );
						}
						for( int a = 0; a < prevBounceAtlases.Num(); a++ )
						{
							prevBounceAtlases[a].Clear();
						}
					}
					else
					{
						// Carbon Minor 7: scatter active set tiles in-place over prebuilt baseFloorAtlases[a]
						for( int a = 0; a < numAreas; a++ )
						{
							const int cnt = areaCountRef[a];
							if( cnt == 0 )
							{
								continue;
							}
							const LightGrid& lg = tr.primaryWorld->portalAreas[a].lightGrid;
							const int atlasWidth = lg.lightGridBounds[0] * lg.lightGridBounds[2] * LIGHTGRID_IRRADIANCE_SIZE;
							const int gs0 = 1;
							const int gs1 = lg.lightGridBounds[0];
							if( bounce == 0 )
							{
								prevBounceAtlases[a] = baseFloorAtlases[a];
							}
							halfFloat_t* dstAtlas = prevBounceAtlases[a].Ptr();
							const int firstRef = areaFirstRef[a];
							for( int idx = 0; idx < cnt; idx++ )
							{
								const gpuProbeRef_t& r = passRefs[firstRef + idx];
								const halfFloat_t* srcTile = passTiles.Ptr() + ( size_t )( firstRef + idx ) * tileHalfs;
								const int tileX = ( r.coordX * gs0 + r.coordZ * gs1 ) * LIGHTGRID_IRRADIANCE_SIZE;
								const int tileY = r.coordY * LIGHTGRID_IRRADIANCE_SIZE;
								for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
								{
									memcpy( dstAtlas + ( ( tileY + y ) * atlasWidth + tileX ) * 3,
											srcTile + ( y * LIGHTGRID_IRRADIANCE_SIZE ) * 3,
											LIGHTGRID_IRRADIANCE_SIZE * 3 * sizeof( halfFloat_t ) );
								}
							}
						}
					}
					stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );
				}
				else
				{
					// Base pass: assemble per-area atlases, report mean abs change, store prevBounceAtlases or write/hold EXR
					for( int a = 0; a < numAreas; a++ )
					{
						const int cnt = areaCountRef[a];
						if( cnt == 0 )
						{
							continue;
						}
						portalArea_t* area = &tr.primaryWorld->portalAreas[a];
						const LightGrid& lg = area->lightGrid;
						const int gs0 = 1;
						const int gs1 = lg.lightGridBounds[0];
						const int gs2 = lg.lightGridBounds[0] * lg.lightGridBounds[1];
						const int atlasWidth = lg.lightGridBounds[0] * lg.lightGridBounds[2] * LIGHTGRID_IRRADIANCE_SIZE;
						const int atlasHeight = lg.lightGridBounds[1] * LIGHTGRID_IRRADIANCE_SIZE;
						const int totalHalfs = atlasWidth * atlasHeight * 3;

						idTempArray<halfFloat_t> irradianceAtlas( totalHalfs );
						memset( irradianceAtlas.Ptr(), 0, ( size_t )totalHalfs * sizeof( halfFloat_t ) );

						const int firstRef = areaFirstRef[a];
						for( int idx = 0; idx < cnt; idx++ )
						{
							const gpuProbeRef_t& r = passRefs[firstRef + idx];
							const halfFloat_t* srcTile = passTiles.Ptr() + ( size_t )( firstRef + idx ) * tileHalfs;
							const int tileX = ( r.coordX * gs0 + r.coordZ * gs1 ) * LIGHTGRID_IRRADIANCE_SIZE;
							const int tileY = r.coordY * LIGHTGRID_IRRADIANCE_SIZE;
							for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
							{
								memcpy( irradianceAtlas.Ptr() + ( ( tileY + y ) * atlasWidth + tileX ) * 3,
										srcTile + ( y * LIGHTGRID_IRRADIANCE_SIZE ) * 3,
										LIGHTGRID_IRRADIANCE_SIZE * 3 * sizeof( halfFloat_t ) );
							}
						}

						if( bounces > 1 )
						{
							if( bounce > 0 && prevBounceAtlases[a].Num() == totalHalfs )
							{
								const halfFloat_t* prev = prevBounceAtlases[a].Ptr();
								const float* halfToFloat = bake->halfToFloat;
								const int border = lg.imageBorderSize;
								const int innerEnd = LIGHTGRID_IRRADIANCE_SIZE - border;
								double sumAbsDiff = 0.0;
								int64 channelCount = 0;

								for( int i = 0; i < lg.lightGridBounds[0]; i++ )
								{
									for( int j = 0; j < lg.lightGridBounds[1]; j++ )
									{
										for( int k = 0; k < lg.lightGridBounds[2]; k++ )
										{
											const lightGridPoint_t& pt = lg.lightGridPoints[i * gs0 + j * gs1 + k * gs2];
											if( !pt.valid )
											{
												continue;
											}
											const int tileX = ( i * gs0 + k * gs1 ) * LIGHTGRID_IRRADIANCE_SIZE;
											const int tileY = j * LIGHTGRID_IRRADIANCE_SIZE;
											for( int x = border; x < innerEnd; x++ )
											{
												for( int y = border; y < innerEnd; y++ )
												{
													const int base = ( ( tileY + y ) * atlasWidth + ( tileX + x ) ) * 3;
													for( int c = 0; c < 3; c++ )
													{
														const float curV = ( halfToFloat != NULL ) ? halfToFloat[irradianceAtlas[base + c]] : F16toF32( irradianceAtlas[base + c] );
														const float prvV = ( halfToFloat != NULL ) ? halfToFloat[prev[base + c]] : F16toF32( prev[base + c] );
														sumAbsDiff += idMath::Fabs( curV - prvV );
														channelCount++;
													}
												}
											}
										}
									}
								}
								common->Printf( "bounce %i area %i: mean abs change %.6f (%lld interior channels)%s\n",
												bounce + 1, a, ( channelCount > 0 ) ? ( sumAbsDiff / ( double )channelCount ) : 0.0, ( long long )channelCount,
												( bounce == bounces - 1 && dirGain > 1.0f ) ? va( " ( includes D5 at dirGain %.2f )", dirGain ) : "" );
							}

							if( bounce + 1 < bounces )
							{
								prevBounceAtlases[a].SetNum( totalHalfs );
								memcpy( prevBounceAtlases[a].Ptr(), irradianceAtlas.Ptr(), ( size_t )totalHalfs * sizeof( halfFloat_t ) );
							}
							else
							{
								prevBounceAtlases[a].Clear();
							}
						}

						filename.Format( "env/%s/area%i_lightgrid_amb.exr", baseName.c_str(), a );
						R_BakeImageName( filename );
						const bool rayIntermediate = ( !rayBounceBC6H && bounce + 1 < bounces );
						if( !rayIntermediate && setBake.sets.Num() > 0 )
						{
							heldAtlases[a].SetNum( totalHalfs );
							memcpy( heldAtlases[a].Ptr(), irradianceAtlas.Ptr(), ( size_t )totalHalfs * sizeof( halfFloat_t ) );
							heldNames[a] = filename;
							heldSizes[a].Set( atlasWidth, atlasHeight );
						}
						else if( !rayIntermediate )
						{
							R_WriteEXR( filename.c_str(), irradianceAtlas.Ptr(), 3, atlasWidth, atlasHeight, "fs_basepath" );
						}

						if( !rayIntermediate && setBake.sets.Num() == 0 && lg.irradianceImage != NULL )
						{
							idStr cacheName = lg.irradianceImage->GetName();
							idImage::GetGeneratedName( cacheName, TD_HDR_LIGHTPROBE, CF_2D );
							idStr cacheFile;
							idBinaryImage::GetGeneratedFileName( cacheFile, cacheName.c_str() );
							fileSystem->RemoveFile( cacheFile.c_str() );
						}
					}
					stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );

					if( !( !rayBounceBC6H && bounce + 1 < bounces ) && setBake.sets.Num() == 0 )
					{
						tr.primaryWorld->LoadLightGridImages( true );
					}
					stageTime = R_BakeStage( bake, BAKE_STAGE_RELOAD, stageTime );
				}
			}
			continue;
		}
		for( int a = 0; a < tr.primaryWorld->NumAreas(); a++ )
		{
			portalArea_t* area = &tr.primaryWorld->portalAreas[a];

			// ---- TRACK J ( WP-J29, review Opus 4 ): a light set's pass skips an area out of its reach first, and sets up no grid:
			// its masks index the points the base pass's last sweep left, which every sweep gives again ( 489 sweeps of the
			// whole map on mc_underground's sets, each printing four lines an area ) ----
			if( setPass != NULL && ( a >= setPass->counts.Num() || setPass->counts[a] == 0 ) )
			{
				continue;
			}
			if( setPass == NULL )
			{
			// ---- END TRACK J ----
			area->lightGrid.SetupLightGrid( area->globalBounds, tr.primaryWorld->mapName, tr.primaryWorld, areaGridSizes[a], a, tr.primaryWorld->NumAreas(), areaGridLimits[a], true );
			// ---- TRACK J ( WP-J33 ): rayValid's marks hold every bounce ( SetupLightGrid validates the points again ) ----
			if( useRays )
			{
				for( int m = 0; m < rayInvalid[a].Num(); m++ )
				{
					if( rayInvalid[a][m] < area->lightGrid.lightGridPoints.Num() )
					{
						area->lightGrid.lightGridPoints[rayInvalid[a][m]].valid = 0;
					}
				}
			}
			// ---- END TRACK J ----
			}	// TRACK J ( WP-J29 ): no setup in a set's pass

			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );	//puncho - concurrency TB0

			//puncho - light-grid hints (P2 review): with r_lightGridAtlasEdgeRule on SetupLightGrid has already coarsened
			// the grid to fit, so only the rule's off position reaches this; drop the points so the file stores no
			// unbaked probes for the area, and the loaders skip its oversized bounds
			if( LightGridAtlasTooLarge( area->lightGrid.lightGridBounds, LIGHTGRID_IRRADIANCE_SIZE ) )
			{
				idLib::Warning( "light grid area %i refused: atlas exceeds %i (lg_refused 1)", a, MAX_LIGHTGRID_ATLAS_EDGE );
				area->lightGrid.lightGridPoints.Clear();
				continue;
			}

			int numGridPoints = area->lightGrid.CountValidGridPoints();
			if( numGridPoints == 0 )
			{
				continue;
			}
			// ---- TRACK J ( WP-J29 ): a light set's pass: the area's points in the set's reach, none: the area is skipped ----
			if( setPass != NULL )
			{
				numGridPoints = ( a < setPass->counts.Num() ) ? setPass->counts[a] : 0;
				if( numGridPoints == 0 )
				{
					continue;
				}
			}
			// ---- END TRACK J ----

			idLib::Printf( "Shooting %i grid probes in area %i...\n", numGridPoints, a );

			CommandlineProgressBar progressBar( numGridPoints, sysWidth, sysHeight );
			if( useRays )
			{
				const int progressNowMs = Sys_Milliseconds();
				const bool progressUpdate = ( progressNowMs - rayProgressLastMs ) >= 500;
				progressBar.Start( progressUpdate );
				if( progressUpdate )
				{
					rayProgressLastMs = Sys_Milliseconds();
				}
			}
			else
			{
				progressBar.Start( true );
			}

			stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );	//puncho - concurrency TB0

			int	start = Sys_Milliseconds();

			int gridStep[3];

			gridStep[0] = 1;
			gridStep[1] = area->lightGrid.lightGridBounds[0];
			gridStep[2] = area->lightGrid.lightGridBounds[0] * area->lightGrid.lightGridBounds[1];

			int gridCoord[3];

			//--------------------------------------------
			// CAPTURE SCENE LIGHTING TO CUBEMAPS
			//--------------------------------------------

			// make sure the game / draw thread has completed
			commonLocal.WaitGameThread();
			tr.primaryWorld->FlushPendingEmissiveProxyWork( true );

			// disable scissor, so we don't need to adjust all those rects
			r_useScissor.SetBool( false );

			// RB: this really sucks but prevents a crash I couldn't track down
			extern idCVar r_useParallelAddModels;
			extern idCVar r_useParallelAddShadows;
			extern idCVar r_useParallelAddLights;

			r_useParallelAddModels.SetBool( false );
			r_useParallelAddShadows.SetBool( false );
			r_useParallelAddLights.SetBool( false );

			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );	//puncho - concurrency TB0

			// discard anything currently on the list (this triggers SwapBuffers)
			tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

			stageTime = R_BakeStage( bake, BAKE_STAGE_CLOSEOUT, stageTime );	//puncho - concurrency TB0

			tr.takingEnvprobe = true;

			//puncho - concurrency TB2: both lists idle; tr.lightGridJobs is empty at an area's start
			lightGridStream_t lgStream;
			lgStream.lists[0] = tr.envprobeJobList;
			lgStream.lists[1] = tr.envprobeJobList2;
			lgStream.first[0] = lgStream.first[1] = -1;
			lgStream.last[0] = lgStream.last[1] = 0;
			lgStream.current = 0;
			lgStream.batchFirst = tr.lightGridJobs.Num();

			// ---- TRACK J ( WP-J33 ): the same jobs in the same order, their faces by rays ----
			if( useRays )
			{
				rayAreaBounce_t ab;
				ab.bounce = bounce;
				ab.store = bounce0Store;
				ab.areaFirst = &areaStoreFirst[a];
				ab.areaCount = &areaStoreCount[a];
				ab.storeNext = &census.storeNext;
				ab.storeCapacity = storeCapacity;		// TRACK J ( WP-J29 ): the pass's probes
				ab.rayValid = rayValid;
				ab.invalid = &rayInvalid[a];
				ab.census = &census;
				ab.areaNum = a;
				ab.testBatches = &rayTestBatches;
				ab.probeMask = ( setPass != NULL ) ? setPass->masks[a].Ptr() : NULL;		// TRACK J ( WP-J29 )
				ab.progressLastMs = &rayProgressLastMs;
				R_LightGridRayArea( area, gridStep, lgStream, bake, streamJobs, numThreads, rayParms, progressBar, rayTimes, stageTime, ab );
			}
			else
			// ---- END TRACK J ----
			for( int i = 0; i < area->lightGrid.lightGridBounds[0]; i += 1 )
			{
				for( int j = 0; j < area->lightGrid.lightGridBounds[1]; j += 1 )
				{
					for( int k = 0; k < area->lightGrid.lightGridBounds[2]; k += 1 )
					{
						gridCoord[0] = i;
						gridCoord[1] = j;
						gridCoord[2] = k;

						lightGridPoint_t* gridPoint = &area->lightGrid.lightGridPoints[ gridCoord[0] * gridStep[0] + gridCoord[1] * gridStep[1] + gridCoord[2] * gridStep[2] ];
						if( !gridPoint->valid )
						{
							//progressBar.Increment();
							continue;
						}

						calcLightGridPointParms_t* jobParms = new calcLightGridPointParms_t;
						//puncho - concurrency RA2-01: zeroed and listed before its faces are read back, so that
						// R_FreeLightGridJobs finds whatever an error leaves in it ( the parms are plain data )
						memset( jobParms, 0, sizeof( *jobParms ) );
						tr.lightGridJobs.Append( jobParms );
						jobParms->gridCoord[0] = i;
						jobParms->gridCoord[1] = j;
						jobParms->gridCoord[2] = k;

						for( int side = 0; side < 6; side++ )
						{
							ref = primary.renderView;

							ref.rdflags = RDF_IRRADIANCE;
							if( bounce == 0 )
							{
								ref.rdflags |= RDF_NOAMBIENT;
							}

							//puncho - concurrency TB3a: the capture is not shown; the backend skips its preview blits
							if( noPreviewBlit )
							{
								ref.rdflags |= RDF_BAKE_NODISPLAY;
							}

							ref.fov_x = ref.fov_y = 90;

							ref.vieworg = gridPoint->origin;
							ref.viewaxis = tr.cubeAxis[ side ];

							// discard anything currently on the list
							//tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

							// build commands to render the scene
							tr.primaryWorld->RenderScene( &ref );

							stageTime = R_BakeStage( bake, BAKE_STAGE_FRONTEND, stageTime );	//puncho - concurrency TB0

							// finish off these commands
							const emptyCommand_t* cmd = tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

							stageTime = R_BakeStage( bake, BAKE_STAGE_CLOSEOUT, stageTime );	//puncho - concurrency TB0

							// issue the commands to the GPU
							tr.RenderCommandBuffers( cmd );

							stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );	//puncho - concurrency TB0

							// discard anything currently on the list (this triggers SwapBuffers)
							tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

							stageTime = R_BakeStage( bake, BAKE_STAGE_CLOSEOUT, stageTime );	//puncho - concurrency TB0

							// make sure that all frames have finished rendering
							//deviceManager->GetDevice()->waitForIdle();

							byte* floatRGB16F = NULL;
#if 0
							// this probe fails in game/admin.map
							if( a == 5 && tr.lightGridJobs.Num() == 17 && side == 4 )
							{
								idLib::Printf( "debugging shitty capture\n" );
							}
#endif
							//puncho start - concurrency TB3a: the face is copied now and read with the probe's other five
							// after the last, into the same buffers in the same order ( R_MapCaptureFacesRGB16F )
							if( sixFaceReadback )
							{
								R_CopyCaptureFaceRGB16F( deviceManager->GetDevice(), globalImages->envprobeHDRImage->GetTextureHandle(), nvrhi::ResourceStates::RenderTarget, side );
							}
							else	// the default: today's readback, one wait a face ( timed by the bake: RA2-06 )
							//puncho end
							//bool validCapture =
							R_ReadPixelsRGB16FInBake( deviceManager->GetDevice(), &backEnd.GetCommonPasses(), globalImages->envprobeHDRImage->GetTextureHandle() , nvrhi::ResourceStates::RenderTarget, &floatRGB16F, captureSize, captureSize, bake );

							stageTime = Sys_Microseconds();	//puncho - concurrency TB0: the readback timed its own wait and convert

							// release all in-flight references to the render targets
							//deviceManager->GetDevice()->runGarbageCollection();
#if 0
							if( !validCapture )
							{
								idStr testName;
								testName.Format( "env/test/area%i_envprobe_%i_side_%i.exr", a, tr.lightGridJobs.Num(), side );
								R_WriteEXR( testName, floatRGB16F, 3, captureSize, captureSize, "fs_basepath" );
							}
#endif

							jobParms->radiance[ side ] = floatRGB16F;
						}

						//puncho start - concurrency TB3a: the six faces' maps and conversions, timed inside as readback
						if( sixFaceReadback )
						{
							R_MapCaptureFacesRGB16F( deviceManager->GetDevice(), jobParms->radiance, captureSize, captureSize );
							stageTime = Sys_Microseconds();
						}
						//puncho end

						//puncho start - concurrency TB2: a full batch goes to its list, and the other list's batch is
						// waited for and its faces freed before the capture goes on
						if( streamJobs && tr.lightGridJobs.Num() - lgStream.batchFirst >= LIGHTGRID_STREAM_BATCH )
						{
							R_LightGridStreamSubmit( lgStream, bake, numThreads );
							stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );
						}
						//puncho end

						tr.takingEnvprobe = false;
						progressBar.Increment( true );
						tr.takingEnvprobe = true;

						stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );	//puncho - concurrency TB0
					}
				}
			}

			int	end = Sys_Milliseconds();

			tr.takingEnvprobe = false;

			//puncho - concurrency D15: back to what they were before the bake, not to true
			R_BakeRestoreCaptureSwitches( bake );

			common->Printf( "captured light grid radiance for area %i in %5.1f seconds\n\n", a, ( end - start ) * 0.001f );

			//--------------------------------------------
			// GENERATE IRRADIANCE
			//--------------------------------------------

			if( !useThreads )
			{
				progressBar.Reset( tr.lightGridJobs.Num() );
				progressBar.Start();
			}

			start = Sys_Milliseconds();

			//puncho start - concurrency TB2: the last, partial batch, then both lists retired, the older batch first;
			// after this every job of the area has run and every face is freed, and the loops below only assemble
			if( streamJobs )
			{
				R_LightGridStreamSubmit( lgStream, bake, numThreads );
				R_LightGridStreamRetire( lgStream, lgStream.current ^ 1 );
				R_LightGridStreamRetire( lgStream, lgStream.current );
			}
			//puncho end

			for( int j = streamJobs ? tr.lightGridJobs.Num() : 0; j < tr.lightGridJobs.Num(); j++ )	//puncho - TB2: streamed jobs are prepared
			{
				calcLightGridPointParms_t* jobParms = tr.lightGridJobs[ j ];

				R_PrepareLightGridJob( jobParms, bake );	//puncho - concurrency TB1/TB2

				if( !useThreads )
				{
					CalculateLightGridPointJob( jobParms );
					progressBar.Increment( true );
				}
			}

			stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );	//puncho - concurrency TB0

			if( useThreads && !streamJobs )	//puncho - concurrency TB2: bakeLightGrids -exactStream, today's path
			{
				idLib::Printf( "Processing probes on all available cores... Please wait.\n" );
				common->UpdateScreen( false );
				common->UpdateScreen( false );

				stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );	//puncho - concurrency TB0

				//puncho start - concurrency D18: the list reserves ENVPROBE_JOBLIST_MAX_JOBS jobs, so an area with more
				// probes goes in chunks of at most that many, each submitted and waited for; the jobs are independent
				// and keep their order, so the output is the same
				for( int first = 0; first < tr.lightGridJobs.Num(); first += ENVPROBE_JOBLIST_MAX_JOBS )
				{
					const int last = Min( first + ENVPROBE_JOBLIST_MAX_JOBS, tr.lightGridJobs.Num() );
					for( int j = first; j < last; j++ )
					{
						tr.envprobeJobList->AddJob( ( jobRun_t )CalculateLightGridPointJob, tr.lightGridJobs[ j ] );
					}

					//tr.envprobeJobList->Submit();
					tr.envprobeJobList->Submit( NULL, numThreads );
					tr.envprobeJobList->Wait();
				}
				//puncho end
			}

			stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );	//puncho - concurrency TB0

			int atlasWidth = area->lightGrid.lightGridBounds[0] * area->lightGrid.lightGridBounds[2] * LIGHTGRID_IRRADIANCE_SIZE;
			int atlasHeight = area->lightGrid.lightGridBounds[1] * LIGHTGRID_IRRADIANCE_SIZE;

			idTempArray<halfFloat_t> irradianceAtlas( atlasWidth * atlasHeight * 3 );

			// fill everything with solid black
			for( int i = 0; i < ( atlasWidth * atlasHeight ); i++ )
			{
				irradianceAtlas[i * 3 + 0] = F32toF16( 0.0f );
				irradianceAtlas[i * 3 + 1] = F32toF16( 0.0f );
				irradianceAtlas[i * 3 + 2] = F32toF16( 0.0f );
			}
			// ---- TRACK J ( WP-J29 ): in a light set's pass a valid probe outside the reach holds the valid floor, not black: the
			// next bounce's grid read ( lightgrid_bounce.cs ) takes a black corner for a wall and gives its share to the lit
			// corners, which would carry the set's light outward ( Neon's design read 1 ) ----
			if( setPass != NULL )
			{
				const halfFloat_t floorHalf = F32toF16( LIGHTGRID_VALID_FLOOR );
				for( int p = 0; p < area->lightGrid.lightGridPoints.Num(); p++ )
				{
					if( !area->lightGrid.lightGridPoints[p].valid || setPass->masks[a][p] )
					{
						continue;
					}
					const int pi = p % gridStep[1];
					const int pj = ( p / gridStep[1] ) % area->lightGrid.lightGridBounds[1];
					const int pk = p / gridStep[2];
					for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
					{
						for( int x = 0; x < LIGHTGRID_IRRADIANCE_SIZE; x++ )
						{
							const int xx = x + ( pi * gridStep[0] + pk * gridStep[1] ) * LIGHTGRID_IRRADIANCE_SIZE;
							const int yy = y + pj * LIGHTGRID_IRRADIANCE_SIZE;
							for( int c = 0; c < 3; c++ )
							{
								irradianceAtlas[( yy * atlasWidth + xx ) * 3 + c] = floorHalf;
							}
						}
					}
				}
			}
			// ---- END TRACK J ----

			for( int j = 0; j < tr.lightGridJobs.Num(); j++ )
			{
				calcLightGridPointParms_t* job = tr.lightGridJobs[ j ];

				// TRACK J ( WP-J29 ): a light set's last bounce: the probe's tile ( before D5 ) as order-2 harmonics, 9 a channel
				if( setPass != NULL && bounce == bounces - 1 )
				{
					R_LightSetsTakeTile( setPass, a, job->gridCoord[0] * gridStep[0] + job->gridCoord[1] * gridStep[1] + job->gridCoord[2] * gridStep[2], job->outBuffer, lightSetWindow );
				}

				for( int x = 0; x < LIGHTGRID_IRRADIANCE_SIZE; x++ )
				{
					for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
					{
						int xx = x + ( job->gridCoord[0] * gridStep[0] + job->gridCoord[2] * gridStep[1] ) * LIGHTGRID_IRRADIANCE_SIZE;
						int yy = y + job->gridCoord[1] * LIGHTGRID_IRRADIANCE_SIZE;

						irradianceAtlas[( yy * atlasWidth + xx ) * 3 + 0] = job->outBuffer[( y * LIGHTGRID_IRRADIANCE_SIZE + x ) * 3 + 0];
						irradianceAtlas[( yy * atlasWidth + xx ) * 3 + 1] = job->outBuffer[( y * LIGHTGRID_IRRADIANCE_SIZE + x ) * 3 + 1];
						irradianceAtlas[( yy * atlasWidth + xx ) * 3 + 2] = job->outBuffer[( y * LIGHTGRID_IRRADIANCE_SIZE + x ) * 3 + 2];
					}
				}

				// backup SH L4 data
#if STORE_LIGHTGRID_SHDATA
				lightGridPoint_t* gridPoint = &area->lightGrid.lightGridPoints[ job->gridCoord[0] * gridStep[0] + job->gridCoord[1] * gridStep[1] + job->gridCoord[2] * gridStep[2] ];
				for( int i = 0; i < shSize( 4 ); i++ )
				{
					gridPoint->shRadiance[i] = job->shRadiance[i];
				}
#endif

				for( int i = 0; i < 6; i++ )
				{
					if( job->radiance[i] )
					{
						Mem_Free( job->radiance[i] );
					}
				}

				Mem_Free( job->outBuffer );

				delete job;
				tr.lightGridJobs[ j ] = NULL;	//puncho - concurrency RA2-01: R_FreeLightGridJobs skips it if an error follows
			}

			// ---- TRACK J ( WP-J28 ) ----
			if( bounces > 1 )
			{
				const int totalHalfs = atlasWidth * atlasHeight * 3;
				if( bounce > 0 && prevBounceAtlases[a].Num() == totalHalfs )
				{
					const halfFloat_t* prev = prevBounceAtlases[a].Ptr();
					const float* halfToFloat = bake->halfToFloat;
					const int border = area->lightGrid.imageBorderSize;
					const int innerEnd = LIGHTGRID_IRRADIANCE_SIZE - border;
					double sumAbsDiff = 0.0;
					int64 channelCount = 0;

					for( int i = 0; i < area->lightGrid.lightGridBounds[0]; i++ )
					{
						for( int j = 0; j < area->lightGrid.lightGridBounds[1]; j++ )
						{
							for( int k = 0; k < area->lightGrid.lightGridBounds[2]; k++ )
							{
								const lightGridPoint_t& pt = area->lightGrid.lightGridPoints[i * gridStep[0] + j * gridStep[1] + k * gridStep[2]];
								if( !pt.valid )
								{
									continue;
								}
								const int tileX = ( i * gridStep[0] + k * gridStep[1] ) * LIGHTGRID_IRRADIANCE_SIZE;
								const int tileY = j * LIGHTGRID_IRRADIANCE_SIZE;
								for( int x = border; x < innerEnd; x++ )
								{
									for( int y = border; y < innerEnd; y++ )
									{
										const int base = ( ( tileY + y ) * atlasWidth + ( tileX + x ) ) * 3;
										for( int c = 0; c < 3; c++ )
										{
											const float curV = ( halfToFloat != NULL ) ? halfToFloat[irradianceAtlas[base + c]] : F16toF32( irradianceAtlas[base + c] );
											const float prvV = ( halfToFloat != NULL ) ? halfToFloat[prev[base + c]] : F16toF32( prev[base + c] );
											sumAbsDiff += idMath::Fabs( curV - prvV );
											channelCount++;
										}
									}
								}
							}
						}
					}

					common->Printf( "bounce %i area %i: mean abs change %.6f (%lld interior channels)%s\n",
									bounce + 1, a, ( channelCount > 0 ) ? ( sumAbsDiff / ( double )channelCount ) : 0.0, ( long long )channelCount,
									( bounce == bounces - 1 && dirGain > 1.0f ) ? va( " ( includes D5 at dirGain %.2f )", dirGain ) : "" );
				}

				if( bounce + 1 < bounces )
				{
					prevBounceAtlases[a].SetNum( totalHalfs );
					memcpy( prevBounceAtlases[a].Ptr(), irradianceAtlas.Ptr(), totalHalfs * sizeof( halfFloat_t ) );
				}
				else
				{
					prevBounceAtlases[a].Clear();
				}
			}
			// ---- END TRACK J ----
			filename.Format( "env/%s/area%i_lightgrid_amb.exr", baseName.c_str(), a );
			R_BakeImageName( filename );

			// TRACK J ( WP-J33, review stage 1, Neon N7 ): a ray bake's later bounce reads the bounce before from memory
			// ( prevBounceAtlases ), not from the file or the loaded atlas, so its intermediate bounces write no file and
			// reload nothing ( rayBounceBC6H reads the loaded atlas: it keeps both ); the last bounce writes as before
			const bool rayIntermediate = ( useRays && !rayBounceBC6H && bounce + 1 < bounces ) || setPass != NULL;	// TRACK J ( WP-J29 ): a set's pass writes no atlas
			// ---- TRACK J ( WP-J29, review Opus 3 ): with light sets the base's last atlases are held and written after the last
			// set pass, with the sets files and the .lightgrid: a stop in a set pass leaves the bake before whole ----
			if( !rayIntermediate && setBake.sets.Num() > 0 )
			{
				heldAtlases[a].SetNum( atlasWidth * atlasHeight * 3 );
				memcpy( heldAtlases[a].Ptr(), irradianceAtlas.Ptr(), heldAtlases[a].Num() * sizeof( halfFloat_t ) );
				heldNames[a] = filename;
				heldSizes[a].Set( atlasWidth, atlasHeight );
			}
			else if( !rayIntermediate )		// ---- END TRACK J ----
			{
				R_WriteEXR( filename.c_str(), irradianceAtlas.Ptr(), 3, atlasWidth, atlasHeight, "fs_basepath" );
			}

			// ---- TRACK J ( WP-J28 ) ----
			// the image cache takes a cached atlas whose recorded source time equals the new file's to the second, so the
			// next bounce of a small map ( a bounce in a second or two ) reloaded the atlas the bounce before had read and
			// bounce 3 repeated bounce 2. The cached copy goes, so the reload below reads this bounce's file
			if( !rayIntermediate && setBake.sets.Num() == 0 && area->lightGrid.irradianceImage != NULL )	// TRACK J ( WP-J29 ): held ones at the write
			{
				idStr cacheName = area->lightGrid.irradianceImage->GetName();
				idImage::GetGeneratedName( cacheName, TD_HDR_LIGHTPROBE, CF_2D );
				idStr cacheFile;
				idBinaryImage::GetGeneratedFileName( cacheFile, cacheName.c_str() );
				fileSystem->RemoveFile( cacheFile.c_str() );
			}
			// ---- END TRACK J ----

			tr.lightGridJobs.Clear();

			stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );	//puncho - concurrency TB0

			end = Sys_Milliseconds();

			common->Printf( "computed light grid irradiance for area %i in %5.1f seconds\n\n", a, ( end - start ) * 0.001f );
		}

		// ---- TRACK J ( WP-J28 ) ----
		// the atlases were just written: reload every one of them, not only the ones that are not loaded yet
		// ( WP-J33 review stage 1, Neon N7: not after a ray bake's intermediate bounce, which wrote none )
		if( !( useRays && !rayBounceBC6H && bounce + 1 < bounces ) && setPass == NULL && setBake.sets.Num() == 0 )	// TRACK J ( WP-J29 ): nor reloads any; with sets after them ( Opus 3 )
		{
			tr.primaryWorld->LoadLightGridImages( true );
		}
		// ---- END TRACK J ----

		stageTime = R_BakeStage( bake, BAKE_STAGE_RELOAD, stageTime );	//puncho - concurrency TB0
	}
	};	// TRACK J ( WP-J29 ): runBounces
	runBounces( NULL );

	// ---- TRACK J ( WP-J29 ): each light set alone, by rays, at its reference strength, within its reach ----
	bool bakeWriteOk = false;
	if( setBake.sets.Num() > 0 )
	{
		// Carbon Minor 7: prebuild per-area base floor atlases once (0 on invalid, floorHalf on valid)
		if( useRayGpuTiles && bounces > 1 )
		{
			const int numAreas = tr.primaryWorld->NumAreas();
			baseFloorAtlases.SetNum( numAreas );
			const halfFloat_t floorHalf = F32toF16( LIGHTGRID_VALID_FLOOR );
			for( int a = 0; a < numAreas; a++ )
			{
				const LightGrid& lg = tr.primaryWorld->portalAreas[a].lightGrid;
				if( lg.lightGridPoints.Num() == 0 )
				{
					continue;
				}
				const int atlasWidth = lg.lightGridBounds[0] * lg.lightGridBounds[2] * LIGHTGRID_IRRADIANCE_SIZE;
				const int atlasHeight = lg.lightGridBounds[1] * LIGHTGRID_IRRADIANCE_SIZE;
				const int gs0 = 1;
				const int gs1 = lg.lightGridBounds[0];
				const int gs2 = lg.lightGridBounds[0] * lg.lightGridBounds[1];
				baseFloorAtlases[a].SetNum( atlasWidth * atlasHeight * 3 );
				memset( baseFloorAtlases[a].Ptr(), 0, ( size_t )baseFloorAtlases[a].Num() * sizeof( halfFloat_t ) );
				halfFloat_t* dst = baseFloorAtlases[a].Ptr();
				for( int p = 0; p < lg.lightGridPoints.Num(); p++ )
				{
					if( !lg.lightGridPoints[p].valid )
					{
						continue;
					}
					const int pi = p % gs1;
					const int pj = ( p / gs1 ) % lg.lightGridBounds[1];
					const int pk = p / gs2;
					const int tileX = ( pi * gs0 + pk * gs1 ) * LIGHTGRID_IRRADIANCE_SIZE;
					const int tileY = pj * LIGHTGRID_IRRADIANCE_SIZE;
					for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
					{
						halfFloat_t* row = dst + ( ( tileY + y ) * atlasWidth + tileX ) * 3;
						for( int k = 0; k < LIGHTGRID_IRRADIANCE_SIZE * 3; k++ )
						{
							row[k] = floorHalf;
						}
					}
				}
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );
		}

		const int setStart = Sys_Milliseconds();
		int filterReused = 0;
		int filterRebuilt = 0;
		for( int s = 0; s < setBake.sets.Num(); s++ )
		{
			lightSetPass_t pass;
			if( !R_LightSetsPassBegin( tr.primaryWorld, setBake, s, pass ) )
			{
				continue;		// no probe in its reach
			}
			rayBakeLightFilter_t setFilter;
			setFilter.lightDefs = &setBake.sets[s].lights;
			setFilter.lightsOnly = true;
			setFilter.reference = true;
			setFilter.quiet = true;
			// Pillar 1: fast light-filter update reusing BLAS/TLAS/materials/texture table; fallback passes preloadAllLightImages=true
			if( R_RayBakeSetLightFilter( tr.primaryWorld, primary.renderView, &setFilter ) )
			{
				filterReused++;
			}
			else
			{
				filterRebuilt++;
				if( !R_RayBakeBuildScene( tr.primaryWorld, primary.renderView, false, &setFilter, !rayNoFilter, !rayNoSky, !raySeeClosedPortals, raySeeWorldBackFaces ? 0 : rayWorldBackAll ? 2 : 1, true ) )
				{
					common->Error( "bakeLightGrids rays: light set %i's scene could not be built", s );
				}
				if( useRayGpuTiles )
				{
					idVec3 tileDirs[LIGHTGRID_IRRADIANCE_SIZE * LIGHTGRID_IRRADIANCE_SIZE];
					for( int y = 0; y < LIGHTGRID_IRRADIANCE_SIZE; y++ )
					{
						for( int x = 0; x < LIGHTGRID_IRRADIANCE_SIZE; x++ )
						{
							tileDirs[y * LIGHTGRID_IRRADIANCE_SIZE + x].FromOctahedral( NormalizedOctCoord( x, y, LIGHTGRID_IRRADIANCE_SIZE ) );
						}
					}
					if( !R_RayBakeSetupCosineProject( bake->cosineTable, rayFace, tileDirs ) )
					{
						common->Error( "bakeLightGrids rays: cosine projection setup failed after scene rebuild on light set %i", s );
					}
				}
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );
			for( int a = 0; a < areaStoreFirst.Num(); a++ )
			{
				areaStoreFirst[a] = -1;
				areaStoreCount[a] = 0;
			}
			census.storeNext = 0;
			storeCapacity = pass.numProbes;
			bounce0Store = NULL;
			if( bounces > 1 && !rayNoShortcut )
			{
				if( useRayGpuTiles )
				{
					if( !R_RayBakeAllocGpuBounce0( pass.numProbes ) )
					{
						common->Error( "bakeLightGrids rays: no GPU memory for light set %i's bounce-0 store ( %i probes )", s, pass.numProbes );
					}
				}
				else
				{
					bounce0Store = R_RayBakeBounce0Store( ( int64 )pass.numProbes * LIGHTGRID_BOUNCE0_FLOATS );
					if( bounce0Store == NULL )
					{
						common->Error( "bakeLightGrids rays: no memory for light set %i's bounce-0 store ( %i probes )", s, pass.numProbes );
					}
				}
			}
			if( !useRayGpuTiles )
			{
				const idRenderLightLocal* first = tr.primaryWorld->lightDefs[setBake.sets[s].lights[0]];
				common->Printf( "light set %i of %i ( key %08x, %i lights, the first #%i %s at ( %.0f %.0f %.0f ) ): %i probes in %i areas\n", s + 1, setBake.sets.Num(), ( unsigned int )setBake.sets[s].key,
								setBake.sets[s].lights.Num(), setBake.sets[s].lights[0], first->lightShader->GetName(), first->parms.origin.x, first->parms.origin.y, first->parms.origin.z, pass.numProbes, pass.numAreas );
			}
			else if( ( s % 10 ) == 0 || s + 1 == setBake.sets.Num() )
			{
				common->Printf( "light sets: baking %i / %i (%.1fs elapsed)...\n", s + 1, setBake.sets.Num(), ( Sys_Milliseconds() - setStart ) * 0.001f );
			}
			runBounces( &pass );
			R_LightSetsPassEnd( setBake, s, pass );

			if( useRayGpuTiles )
			{
				const int nowMs = Sys_Milliseconds();
				if( ( nowMs - rayProgressLastMs ) >= 1000 )
				{
					common->UpdateScreen( false );
					tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );
					rayProgressLastMs = Sys_Milliseconds();
				}
			}
		}
		baseFloorAtlases.Clear();
		R_RayBakeBounce0Store( 0 );
		bounce0Store = NULL;		// review Qwen A4: the store just freed
		common->Printf( "light sets: %i sets baked in %5.1f seconds (scene reused %i, rebuilt %i)\n", setBake.sets.Num(), ( Sys_Milliseconds() - setStart ) * 0.001f, filterReused, filterRebuilt );
		// review Opus 3: the files together after the last set pass. Carbon's review of the fixes 8, Neon's read of them 1: each
		// under a temporary name first, every write checked ( an atlas's encode error reported, not raised ), then renamed into
		// place, the .lightgrid last and only when every other file was; the world takes the new sets only then ( the sets before
		// are kept aside: the files and the .lightgrid's block are written from the new ones )
		lightSetsWorld_t* setsBefore = R_LightSetsDetach( tr.primaryWorld );
		R_LightSetsInstall( tr.primaryWorld, setBake );
		idStrList staged;		// final names, each written as "<name>.tmp"; the .lightgrid as gridStaged
		bool written = R_LightSetsWriteStaged( tr.primaryWorld, baseName.c_str(), staged );
		r_writeEXRReport = true;
		for( int a = 0; a < heldAtlases.Num() && written; a++ )
		{
			if( heldAtlases[a].Num() == 0 )
			{
				continue;
			}
			staged.Append( heldNames[a] );
			R_WriteEXR( va( "%s.tmp", heldNames[a].c_str() ), heldAtlases[a].Ptr(), 3, heldSizes[a].x, heldSizes[a].y, "fs_basepath" );
			written = r_writeEXROk;
			heldAtlases[a].Clear();
		}
		r_writeEXRReport = false;
		const idStr gridStaged = va( "%s_lightsetstmp", baseName.c_str() );		// WriteLightGridsToFile sets the extension
		const idStr gridStagedFile = va( "%s.%s", gridStaged.c_str(), LGRID_FILE_EXT );
		if( written )
		{
			tr.primaryWorld->WriteLightGridsToFile( gridStaged.c_str() );
			written = r_lightGridWriteOk;
		}
		int renamed = 0;		// staged's files renamed into place, in order; none after the first that fails
		while( written && renamed < staged.Num() && fileSystem->RenameFile( va( "%s.tmp", staged[renamed].c_str() ), staged[renamed].c_str(), "fs_basepath" ) )
		{
			renamed++;
		}
		const bool gridRenamed = written && renamed == staged.Num() && fileSystem->RenameFile( gridStagedFile.c_str(), va( "%s.%s", baseName.c_str(), LGRID_FILE_EXT ), "fs_basepath" );
		auto removeWriteLayerFile = []( const char* relPath, bool bothPaths )
		{
			if( relPath == NULL || relPath[ 0 ] == '\0' )
			{
				return;
			}
			const char* rawBase = fileSystem->RelativePathToOSPath( relPath, "fs_basepath" );
			const idStr baseOs = ( rawBase != NULL ) ? rawBase : "";
			if( !baseOs.IsEmpty() )
			{
				FS_RemoveExplicitOSFile( baseOs.c_str() );
			}
			if( bothPaths )
			{
				const char* rawSave = fileSystem->RelativePathToOSPath( relPath, "fs_savepath" );
				const idStr saveOs = ( rawSave != NULL ) ? rawSave : "";
				if( !saveOs.IsEmpty() && idStr::IcmpPath( baseOs.c_str(), saveOs.c_str() ) != 0 )
				{
					FS_RemoveExplicitOSFile( saveOs.c_str() );
				}
			}
		};
		if( !gridRenamed )
		{
			for( int i = renamed; i < staged.Num(); i++ )
			{
				removeWriteLayerFile( va( "%s.tmp", staged[i].c_str() ), false );
			}
			removeWriteLayerFile( gridStagedFile.c_str(), false );
		}
		// caches a new file makes stale: the atlases' image caches ( WP-J28's reason, above )
		for( int a = 0; a < heldNames.Num(); a++ )
		{
			const idImage* image = tr.primaryWorld->portalAreas[a].lightGrid.irradianceImage;
			if( heldNames[a].Length() > 0 && image != NULL )
			{
				idStr cacheName = image->GetName();
				idImage::GetGeneratedName( cacheName, TD_HDR_LIGHTPROBE, CF_2D );
				idStr cacheFile;
				idBinaryImage::GetGeneratedFileName( cacheFile, cacheName.c_str() );
				removeWriteLayerFile( cacheFile.c_str(), true );
			}
		}
		if( !gridRenamed )
		{
			R_LightSetsCommit( tr.primaryWorld, setsBefore, false );
			if( !written )
			{
				common->Error( "bakeLightGrids: a file of the bake with light sets could not be written in full; the files before are kept, and none of this bake's is ( load the map again )" );
			}
			common->Error( "bakeLightGrids: %i of this bake's %i files were renamed into place before one could not be ( the warning above names it ); the .lightgrid is the one before: bake again", renamed, staged.Num() + 1 );
		}
		// Delete stale generated/<map>.blightgrid only AFTER the new .lightgrid has committed in place
		idStrStatic< MAX_OSPATH > gridCache = baseName.c_str();
		gridCache.Insert( "generated/", 0 );
		gridCache.SetFileExtension( LGRID_BINARYFILE_EXT );
		removeWriteLayerFile( gridCache.c_str(), true );
		R_LightSetsCommit( tr.primaryWorld, setsBefore, true );
		R_LightSetsRemoveStale( tr.primaryWorld, baseName.c_str() );
		tr.primaryWorld->LoadLightGridImages( true );
		bakeWriteOk = gridRenamed;
	}
	else
	{
		// none: the world's sets go; stale files are removed AFTER WriteLightGridsToFile succeeds below
		R_LightSetsInstall( tr.primaryWorld, setBake );
	}
	if( useRayGpuTiles )
	{
		R_BakeRestoreCaptureSwitches( bake );
	}
	// ---- END TRACK J ----

	int totalEnd = Sys_Milliseconds();

	// everything went ok so let's save the configurations to disc
	// so we can load the texture atlases with the correct subdivisions next time
	if( setBake.sets.Num() == 0 )		// TRACK J ( WP-J29 ): with sets, written and renamed into place above ( Carbon's review of the fixes 8 )
	{
		filename.Format( "%s.lightgrid", baseName.c_str() );
		tr.primaryWorld->WriteLightGridsToFile( filename );
		bakeWriteOk = r_lightGridWriteOk;
		if( r_lightGridWriteOk )
		{
			R_LightSetsRemoveStale( tr.primaryWorld, baseName.c_str() );
		}
	}

	stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );	//puncho - concurrency TB0

	idLib::Printf( "----------------------------------\n" );
	idLib::Printf( "Processed %i light probes in %i areas\n", totalProcessedProbes, totalProcessedAreas );
	common->Printf( "Baked light grid irradiance in %5.1f minutes\n\n", ( totalEnd - totalStart ) / ( 1000.0f * 60 ) );
	// ---- TRACK J ( WP-J33 ) ----
	if( useRays )
	{
		R_RayBakePrintTimes( "bake", rayTimes, rayFace, raySub );
		R_LightGridRayCensusPrint( "bake", census, rayValid );
	}
	// ---- END TRACK J ----

	//puncho - concurrency TB0/RA2-04: restores every setting the bake changed ( vsync and clear among them ), prints
	// "bake phase" lines, frees the tables
	R_BakeEnd( true );

	if( bakeWriteOk )
	{
		FS_PackMapBakeToSmf( baseName.c_str(), SMF_BAKE_LIGHTGRID );
	}
}
