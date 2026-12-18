/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014 Robert Beckebans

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
#include <precompiled.h>
#pragma hdrstop

#include "renderer/RenderCommon.h"
#include "../../framework/Common_local.h"	// the probe prints the GPU time of the fog's two blocks

#include "VolumetricFogPass.h"
#include "VolumetricFogPass_cb.h"
#include "LightFroxelPass.h"
#include "SsrPass.h"
#include "PprPass.h"
#include "renderer/VolumetricFog.h"		// the take rule and the reach
#include "renderer/MediaLayers.h"		// TRACK M ( WP-B1 ): the CPU twin, for the probe of the fallback's boxes
#include "sys/DeviceManager.h"			// WP-R3: deviceManager->GetComputeWaveOpsSupported() for the wave-cull inject
extern DeviceManager* deviceManager;

idCVar r_volumetricFog( "r_volumetricFog", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "froxel fog in the main view: 0 = off ( no fog pass: the engine's picture without it ), 1 = on" );
static idCVar r_volumetricFogColumnPixels( "r_volumetricFogColumnPixels", "12", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the side of a froxel column in pixels; the grid follows the render size, and a grid of too many froxels gets wider columns", 4, 64 );
// V5: the quality levels of WP-V5. -1 takes r_volumetricFogColumnPixels and r_volumetricFogSlices as set
static idCVar r_volumetricFogQuality( "r_volumetricFogQuality", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the fog grid's quality: 0 low ( 16-pixel columns, 48 slices: at 1920 x 1080 0.39 M froxels, 19 MiB of volumes ), 1 medium ( 12, 64: 0.92 M, 44 MiB ), 2 high ( 8, 96: 3.1 M, 148 MiB ); a level takes at most 4 Mi froxels, about 200 MiB, widening its columns past them; -1 takes r_volumetricFogColumnPixels and r_volumetricFogSlices as set", -1, 2 );
static idCVar r_volumetricFogSlices( "r_volumetricFogSlices", "64", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the number of depth slices of the fog volume", 8, 256 );
static idCVar r_volumetricFogFar( "r_volumetricFogFar", "3000", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the far end of the fog volume in units along the view axis; no fog is added beyond it", 64.0f, 65536.0f );
// V6 ( row 158 ): no global fog by default; a map's media and its fog lights make the fog, and a gate or a test that wants the
// global fog names its distance
static idCVar r_volumetricFogDistance( "r_volumetricFogDistance", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the global fog's distance D in units: the air is 99 percent opaque at D ( sigma_t = 4.632 / D ); 0 = no global fog ( the default: the fog comes from a map's media and fog lights ); a distance above 0 counts as at least 0.1", 0.0f, 1000000.0f );
static idCVar r_volumetricFogAlbedo( "r_volumetricFogAlbedo", "0.9", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the global fog's scattering albedo: the share of the light the air takes out of a ray that it scatters and does not absorb", 0.0f, 1.0f );
static idCVar r_volumetricFogFurnace( "r_volumetricFogFurnace", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "test: above 0 the fog is the uniform test medium, lit by this radiance from every direction and by nothing else ( cut where the fog is so thick that the half-float volumes cannot hold the in-scatter )", 0.0f, 1000.0f );
static idCVar r_volumetricFogAnisotropy( "r_volumetricFogAnisotropy", "0.4", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the fog's phase function ( Henyey-Greenstein g ): at 0 a light's fog is as bright from every side, above 0 it is brighter when looking toward the light, below 0 when looking along it", -0.9f, 0.9f );
static idCVar r_volumetricFogCull( "r_volumetricFogCull", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "how the fog's inject finds the lights of a froxel: 2 = the light lists' tile bits and Z-bins, 1 = every light record behind one sphere test per thread group, 0 = every light record ( the reference ); the three give the same fog, except that 2 leaves a light out behind a wall, where the portals clip the light's scissor", 0, 2 );
static idCVar r_volumetricFogHistoryWeight( "r_volumetricFogHistoryWeight", "0.9", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the weight of last frame's fog in this frame's ( the history, reprojected and with each light's change added ); 0 = no history", 0.0f, 0.98f );
static idCVar r_volumetricFogHistoryClipWeight( "r_volumetricFogHistoryClipWeight", "0.4", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the history's weight where it is clipped: near a light that moved, where a caster of a light changed, near a light that is new or whose colour changed much; at most the history's weight", 0.0f, 0.98f );
static idCVar r_volumetricFogJitter( "r_volumetricFogJitter", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the inject's sample of the lights moves inside the froxel from frame to frame, and the history averages the frames ( the media are taken at the centre ); 0 = the froxel's centre" );
static idCVar r_volumetricFogSkip( "r_volumetricFogSkip", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the inject skips the froxels behind the farthest surface of their column and its neighbours: no pixel reads them; 0 = it lights every froxel ( the furnace always does )" );
// the wide reach ( 32 columns each way ) gives a reflection's fog march lit froxels behind an occluder: the ray-traced fill's
// hits and the probe fallback's march both end there. Narrow is about 0.1 ms cheaper at 1080 lines and brings the froxel
// steps back inside those gaps ( measured 2026-12-13 )
static idCVar r_volumetricFogReflectReach( "r_volumetricFogReflectReach", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the froxel skip's reach while reflections read the fog ( r_ssrFogAttenuate ): 1 = wide, 32 columns each way ( the default ); 0 = a column's neighbours only: cheaper, with blocky fog in the reflection of what an object hides" );
static idCVar r_ssrFogSteps( "r_ssrFogSteps", "4", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "steps along a reflected ray segment through the froxel volume (1..4)", 1, 4 );
static idCVar r_volumetricFogShadows( "r_volumetricFogShadows", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the fog's inject looks each light's shadow up in the shadow atlas, one comparison per froxel; 0 = no lookup: a light whose row has a place is taken unshadowed, times its fade" );
static idCVar r_volumetricFogDebug( "r_volumetricFogDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "fog debug view in place of the picture: 1 = the transmittance to each pixel as grey, 2 = the slices as bands over the grid of columns", 0, 2 );
// V5 ( D20, D35 ): the translucent stages and the lit glass after the apply fogged by their own shaders
static idCVar r_volumetricFogTranslucent( "r_volumetricFogTranslucent", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the froxel fog fogs the translucent surfaces drawn after its apply, each at its own depth: 0 draws them unfogged ( V4's picture )" );
// V4: the media ( the base of track M ). The map's worldspawn sets the height fog's cvars from its keys at every spawn and
// restore ( d3xp/WorldSpawn.cpp ), each to its default where the key is absent
static idCVar r_volumetricFogMedia( "r_volumetricFogMedia", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the fog's media pass and its medium per froxel ( V4 ): the height fog, the dust, the fog lights and the test box; 0 = the global fog alone, as V3 drew it" );
idCVar r_volumetricFogHeightDistance( "r_volumetricFogHeightDistance", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the height fog's distance D in units at full density ( sigma_t = 5.54 / D: 1/255 of the light is left after D ); 0 = no height fog. The worldspawn's key fog_height_distance", 0.0f, 1000000.0f );
idCVar r_volumetricFogHeight( "r_volumetricFogHeight", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the height fog's base, a height of the map: the fog is full below it and thins above it. The worldspawn's key fog_height" );
static idCVar r_volumetricFogHeightFalloff( "r_volumetricFogHeightFalloff", "256", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the height in units over which the height fog thins to 1 / e above its base. The worldspawn's key fog_height_falloff", 1.0f, 1000000.0f );
idCVar r_volumetricFogHeightAlbedo( "r_volumetricFogHeightAlbedo", "0.9", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the height fog's scattering albedo. The worldspawn's key fog_height_albedo", 0.0f, 1.0f );
static idCVar r_volumetricFogDustDistance( "r_volumetricFogDustDistance", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the dust's distance D in units where its noise is full ( sigma_t = 5.54 / D ); 0 = no dust. The worldspawn's key fog_dust_distance", 0.0f, 1000000.0f );
static idCVar r_volumetricFogDustAlbedo( "r_volumetricFogDustAlbedo", "0.9", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the dust's scattering albedo. The worldspawn's key fog_dust_albedo", 0.0f, 1.0f );
static idCVar r_volumetricFogDustScale( "r_volumetricFogDustScale", "256", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the size in units of the dust's largest lumps: its noise's base cell, rounded so that a whole number of cells spans 1024 units ( the dust is fixed to the map ). The worldspawn's key fog_dust_scale", 8.0f, 1024.0f );
static idCVar r_volumetricFogDustWind( "r_volumetricFogDustWind", "16 0 0", CVAR_RENDERER | CVAR_NEW, "the dust's drift in map units per second of game time, \"x y z\". The worldspawn's key fog_dust_wind" );
// V4e: what the dust costs scales with its noise's kind and octaves, on every froxel the inject fills. Measured at 1920 x 1080
// on an AMD Radeon 8060S ( RUN v4-2026-11-20, timing v4t2 ): fBm 4 octaves about 400 us of GPU, with the erode about 700,
// Worley 4 octaves about 1,300, Perlin-Worley with the erode about 2,000. The defaults are fBm, 3 octaves, no erode
static idCVar r_volumetricFogDustNoise( "r_volumetricFogDustNoise", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the dust's noise: 1 = fBm ( soft lumps; the cheapest ), 2 = Worley ( round billows; about three times fBm's cost ), 3 = Perlin-Worley ( puffy lumps with soft insides; about four times ), 5 = Rice steerable Perlin ( requires r_steerableNoise 1 ). The worldspawn's key fog_dust_noise", 1, 5 );
static idCVar r_volumetricFogDustOctaves( "r_volumetricFogDustOctaves", "3", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the octaves of the dust's noise, from its size down by halves; each costs as much as the first ( far froxels run fewer ). The worldspawn's key fog_dust_octaves", 1, 8 );
static idCVar r_volumetricFogDustErode( "r_volumetricFogDustErode", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "how much a finer fBm at a quarter of the dust's size eats its thin parts ( noise slot 2's erode, at most 3 octaves ); 0 = none. The worldspawn's key fog_dust_erode", 0.0f, 1.0f );
static idCVar r_volumetricFogDustWarp( "r_volumetricFogDustWarp", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "how far in units a curl field bends the dust's noise ( noise slot 1's warp, the noise in slot 2 and no erode ); 0 = none. The worldspawn's key fog_dust_warp", 0.0f, 1024.0f );
static idCVar r_volumetricFogLights( "r_volumetricFogLights", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Doom 3 fog lights as media in the froxel fog ( V4, D29 ); V5: the fog takes them in place of the fog pass where the translucents fog themselves ( r_volumetricFogTranslucent ) and the light's volume lies inside the fog's reach; the others keep the fog pass ( the HUD's FOGLIGHTS row )" );
static idCVar r_volumetricFogLightRate( "r_volumetricFogLightRate", "2.3", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "a fog light's sigma_t times its fog distance D in the froxel fog: 2.3 fits the picture the fog pass draws ( the sRGB decode of its table ) over the screen and is its centre column's minimax ( 2.72 the centre's least squares ), 4.632 is its table's rate, 5.54 leaves 1/255 at D ( D21 )", 0.1f, 20.0f );
// V6 ( row 182 ): the zones. The pass times its sky mask and each kernel with GPU timer queries of its own; the numbers are
// NUM_FRAME_DATA frames old ( the render log's age ) and leave by fogProbe, the HUD's FOGZONES row and the map rows log
static idCVar r_volumetricFogZones( "r_volumetricFogZones", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "GPU timer queries round the fog's sky mask and each of its kernels, and timers round the frontend's fog work, for fogProbe, the HUD's FOGZONES row and the map rows log; 0 = nothing is timed" );
// V6 ( row 176 ): the band at the fog light's reach ( R_VolumetricFogLightReachBand, tr_frontend_volumetricfog.cpp )
static idCVar r_volumetricFogLightReachBand( "r_volumetricFogLightReachBand", "0.1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "a band of hysteresis at the fog's reach, as a share of it: a fog light the froxel fog did not take is taken only once its volume lies nearer than the reach less the band, and one it took is kept until its volume passes the reach, so a light near the fog's far end does not swap between the fog pass and the fog volume; 0 = the reach alone", 0.0f, 0.5f );
// WP-R3: the slice-occupancy mask and the wave-cull inject. Both default off: with both 0 the picture is byte-for-byte the baseline
static idCVar r_volumetricFogSliceMask( "r_volumetricFogSliceMask", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the resolve and the integrate skip a slice of a column the slice-occupancy mask ( froxel_slice_mask ) marks empty; 0 = every slice is read ( the path before WP-R3 )" );
static idCVar r_volumetricFogWaveCull( "r_volumetricFogWaveCull", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the inject culls a whole wave of froxel threads at once where the device supports compute wave ops ( Vulkan, D3D12 ); 0 = the per-thread path ( the path before WP-R3 )" );
static idCVar r_volumetricFogDepthWarp( "r_volumetricFogDepthWarp", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-R4: guard-sliced 4-cluster piecewise log-depth warp for bounded fog volumes; 0 = uniform log baseline" );
extern idCVar r_steerableNoise;
extern idCVar r_volumetricFogLightGrid;
// ---- TRACK V ( V6 ): the idle view ( bite V6h ). Fog is placed in volumes with bounds, as lights are: a view that holds
// none builds nothing for it ----
static idCVar r_volumetricFogIdle( "r_volumetricFogIdle", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "a view in which no fog light is taken and no other medium is set builds nothing for the froxel fog: no light records of its own, no list of changed shadow casters; 0 = every fog view builds them ( the path before V6h, for a paired timing )" );
// ---- END TRACK V ----
// V8: the fog's cost follows its volumes' bounds. B1: on V4's path a froxel with no medium returns early in the inject and
// the resolve; the pictures are the same either way, so 0 is the other arm of every comparison and the way back
static idCVar r_volumetricFogBounds( "r_volumetricFogBounds", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the fog's cost follows its volumes' bounds ( V8 ): where a view's only media are its fog lights, a froxel with no medium skips the lights, their shadows and the history, which give it nothing, the kernels run only in the box of the fog lights' bounds, and the apply and the fog lookups skip the screen beside it; 0 = every froxel does the whole work and every fragment fetches ( the path before V8: the same picture, for comparison )" );
static idCVar r_volumetricFogTestBox( "r_volumetricFogTestBox", "", CVAR_RENDERER | CVAR_NEW, "test: a box of fog, \"x y z  hx hy hz  D  vx vy vz\" in map units: its centre, its half extents, its distance D ( albedo 1 ) and a velocity per second of game time ( optional ); empty = none" );

// coefficients are stored times this, which keeps thin, dim fog out of the half floats' subnormal range
static const float FROXEL_STORE_SCALE	= 1024.0f;
// S of the biased logarithmic slices, in units: slices are about linear nearer than S and exponential beyond it
static const float FROXEL_SLICE_BIAS	= 16.0f;
// sigma_t * D: the air is 99 percent opaque at the fog distance D, as Doom 3's fog lights are
static const float FROXEL_OPACITY_AT_D	= 4.632f;
// The volumes are half floats, whose largest value is 65504: what the pass stores stays below this bound. A fog
// distance above 0 counts as at least FROXEL_MIN_FOG_DISTANCE units ( sigma_t times the store scale is then
// 47,432 ), and the stored in-scatter is cut at the bound
static const float FROXEL_STORE_MAX		= 60000.0f;
static const float FROXEL_MIN_FOG_DISTANCE	= 0.1f;
// V4: sigma_t * D of the media of the media pass ( the height fog, the dust, the test box; track M's volumes ): 1/255 of the
// light is left after D, the fog lights' rule ( D21, section 6 row 89 ). The global fog keeps V1's FROXEL_OPACITY_AT_D
static const float FOG_MEDIA_OPACITY_AT_D	= 5.54f;
// ( V5: FROXEL_FOGLIGHT_RAMP, the fog lights' enter ramp, is in renderer/VolumetricFog.h, which the frontend shares )
// a bound on the froxels of one volume ( 8 bytes each: 32 MiB a volume; V3 has five such volumes, V4 six and two marks of
// 1 byte a froxel ); a grid past it gets
// wider columns
static const int FROXEL_MAX_CELLS		= 4 << 20;
// the probe's columns: the view's centre, its first column and row ( a corner ), the middle of its left edge
static const int FROXEL_PROBE_COLUMNS	= 3;
// the probe's copy is read this many fog views later: the frame that holds the copy has been handed to the GPU by
// then ( the map itself waits for the GPU )
static const int FROXEL_PROBE_WAIT		= 3;
// the engine framebuffer of the sky mask: the mask as colour, the view's depth image as depth
static const char* const FROXEL_SKYMASK_TARGET = "_fogSkyMask";

// V3: the radical inverse of index in base: the Halton sequence of the jitter ( a base per axis )
static float FroxelHalton( int index, int base )
{
	float result = 0.0f;
	float scale = 1.0f / base;
	for( int i = index; i > 0; i /= base )
	{
		result += ( i % base ) * scale;
		scale /= base;
	}
	return result;
}

// Set by the console command fogProbe, taken by the next fog view. Console commands run on the main thread, where
// the backend runs too, so nothing else touches it
static bool fogProbeRequested = false;

CONSOLE_COMMAND( fogProbe, "prints three columns of the integrated fog volume beside the closed form of the uniform medium, the fogged picture's centre pixel and the GPU time of the fog's two blocks", NULL )
{
	fogProbeRequested = true;
	if( !r_volumetricFog.GetBool() )
	{
		common->Printf( "fogProbe: r_volumetricFog is 0, the probe waits for the first fog view\n" );
	}
}

// V4: the test box ( r_volumetricFogTestBox ): its centre and velocity in map units, its half extents and its distance.
// False where the cvar is empty or does not hold seven numbers, or a size or the distance is not above 0
static bool FroxelTestBox( idVec3& origin, idVec3& halfSize, float& distance, idVec3& velocity )
{
	const char* parms = r_volumetricFogTestBox.GetString();
	if( parms[0] == '\0' )
	{
		return false;
	}
	velocity.Zero();
	const int n = sscanf( parms, "%f %f %f %f %f %f %f %f %f %f", &origin.x, &origin.y, &origin.z, &halfSize.x, &halfSize.y, &halfSize.z, &distance,
						 &velocity.x, &velocity.y, &velocity.z );
	if( n < 10 )
	{
		velocity.Zero();
	}
	return n >= 7 && halfSize.x > 0.0f && halfSize.y > 0.0f && halfSize.z > 0.0f && distance > 0.0f;
}

// ---- TRACK M ( WP-B1 ): the layered-field fog ( r_fieldFog, MediaVolumes.cpp ). Where it holds, V4's height fog, its dust and
// the global fog are its fallbacks and are not drawn ( the owner: "they are fallbacks for turning off the layered height field
// fog" ): the height fog's keys make the map's blanket, a placed volume. Every read of their distances below goes through these;
// at r_fieldFog 0, r_volumetricMediaVolumes 0 or r_volumetricFogMedia 0 they are the cvars, as before ----
extern idCVar r_fieldFog;
extern idCVar r_volumetricMediaVolumes;
extern idCVar r_fieldFogCutHeight;		// review L-19 ( Passes/FroxelMediaLayers.cpp )
bool R_FieldFogLayered()
{
	return r_fieldFog.GetBool() && r_volumetricMediaVolumes.GetBool() && r_volumetricFogMedia.GetBool();
}
static float FroxelGlobalFogDistance()
{
	return R_FieldFogLayered() ? 0.0f : r_volumetricFogDistance.GetFloat();
}
static float FroxelHeightFogDistance()
{
	return R_FieldFogLayered() ? 0.0f : r_volumetricFogHeightDistance.GetFloat();
}
static float FroxelDustDistance()
{
	return R_FieldFogLayered() ? 0.0f : r_volumetricFogDustDistance.GetFloat();
}
// ---- TRACK M end ----

// V4: whether the media pass has a medium besides the global fog: the height fog, the dust or the test box, on V4's path
// ( r_volumetricFogMedia ); and whether one of them scatters light, so that the fog reads the view's records also where
// the global fog scatters nothing
static bool FroxelHasMediaPass()
{
	idVec3 origin, halfSize, velocity;
	float distance;
	return r_volumetricFogMedia.GetBool() && ( FroxelHeightFogDistance() > 0.0f || FroxelDustDistance() > 0.0f
			|| FroxelTestBox( origin, halfSize, distance, velocity ) || R_MediaFallbackDefs() );		// TRACK M ( WP-B1 ): placed volumes drawn as V4's boxes
}

static bool FroxelMediaScatter()
{
	// the test box is asked only whether it is set: this runs on the game thread for each changed entity ( review O2-6 )
	return r_volumetricFogMedia.GetBool() && ( ( FroxelHeightFogDistance() > 0.0f && r_volumetricFogHeightAlbedo.GetFloat() > 0.0f )
			|| ( FroxelDustDistance() > 0.0f && r_volumetricFogDustAlbedo.GetFloat() > 0.0f ) || r_volumetricFogTestBox.GetString()[0] != '\0' )
		   || ( r_volumetricFogMedia.GetBool() && R_MediaVolumesMayScatter() );		// TRACK M ( WP-M1b ): a world's placed volume that scatters ( no view here )
}

/*
========================
R_VolumetricFogTakesFogLights

V4: whether the fog's inject takes the fog lights as media ( r_volumetricFogLights, on V4's path ). The fog pass still
draws them ( D29 ) until V5 swaps it off for them.
========================
*/
bool R_VolumetricFogTakesFogLights()
{
	return r_volumetricFogMedia.GetBool() && r_volumetricFogLights.GetBool();
}

// V5 ( D21, D29 ): the cvars under which the froxel fog takes a fog light in place of the fog pass: the fog on, the fog
// lights taken, the translucents fogging themselves ( the swap is atomic with them ), no furnace. The frontend asks it
// for every fog light's record ( R_VolumetricFogMayTakeFogLight ); the backend goes by the records
bool R_VolumetricFogSwapsFogLights()
{
	return r_volumetricFog.GetBool() && R_VolumetricFogTakesFogLights() && r_volumetricFogTranslucent.GetBool() && r_volumetricFogFurnace.GetFloat() <= 0.0f;
}

// V5: the fog light's rate as the inject reads it ( mediaParms2.y ), for the frontend's portal distance
float R_VolumetricFogLightRate()
{
	return r_volumetricFogLightRate.GetFloat();
}

// V6 ( row 182 ): whether the zones and the frontend's fog timers run, for the frontend
bool R_VolumetricFogZones()
{
	return r_volumetricFogZones.GetBool();
}

// V6 ( row 176 ): r_volumetricFogLightReachBand, for the frontend's reach verdict
float R_VolumetricFogLightReachBand()
{
	return idMath::ClampFloat( 0.0f, 0.5f, r_volumetricFogLightReachBand.GetFloat() );
}

// V8: r_volumetricFogBounds, for the frontend: the list of the view's bounded media is made only with the switch on ( review CN2-1 )
bool R_VolumetricFogBounds()
{
	return r_volumetricFogBounds.GetBool();
}

// V4: whether the global fog or a medium of the media pass scatters light ( the frontend's question, R_VolumetricFogMarkLights )
bool R_VolumetricFogMediaScatter()
{
	return ( FroxelGlobalFogDistance() > 0.0f && r_volumetricFogAlbedo.GetFloat() > 0.0f ) || FroxelMediaScatter();
}

// ---- TRACK V ( V6 ): the idle view ( bite V6h ) ----
// Whether a fog view may be idle: the cvars leave only the fog lights as a medium, so that FroxelHasMedium is
// FroxelViewHasFogLight and the pass does nothing in a view without a fog light it takes. Every other term of
// FroxelHasMedium must fail here: the global fog's distance ( not its albedo: air that only absorbs is drawn too ), the
// media pass ( asked as FroxelMediaScatter asks the test box, by its string: an unreadable box counts as one, which only
// keeps today's path ), the debug views. The frontend asks once a fog view and once a frame for the changed casters
bool R_VolumetricFogMayIdle()
{
	return r_volumetricFogIdle.GetBool() && FroxelGlobalFogDistance() <= 0.0f && r_volumetricFogDebug.GetInteger() == 0
		   && !( r_volumetricFogMedia.GetBool() && ( FroxelHeightFogDistance() > 0.0f || FroxelDustDistance() > 0.0f
				 || r_volumetricFogTestBox.GetString()[0] != '\0' || R_MediaFallbackDefs() ) );		// TRACK M ( WP-B1 ): placed volumes as V4's boxes
}
// ---- END TRACK V ----

// V4: whether the view holds a fog light the inject takes ( record 0, the sun's slot, is never one: review O1-8 ). V5: the
// records carry the frontend's verdict ( RLF_FOG_OFF ), so this is also the question of V4's path ( row 170 a )
static bool FroxelViewHasFogLight( const viewDef_t* viewDef )
{
	if( !R_VolumetricFogTakesFogLights() || viewDef->recordLights == NULL || viewDef->lightListView == NULL )
	{
		return false;
	}
	const int numRecords = Min( viewDef->numRecordLights, MAX_RECORD_LIGHTS );
	for( int r = 1; r < numRecords; r++ )
	{
		if( R_FogCanTakeFogLight( viewDef->recordLights[r] ) )
		{
			return true;
		}
	}
	return false;
}

// Whether a froxel can hold a medium at all: the global fog has a distance, a medium of the media pass exists or the view
// holds a fog light the inject takes ( V4 ), or a debug view wants the pass. In clear air the pass does nothing in a view:
// no sky mask, no kernels, no apply
// TRACK M ( review L-17 ): the media pass's question for one view: the fallback's boxes count only where this view lists one
// ( viewDef_t::mediaFallback, R_MediaVolumesCullView ), not wherever the map holds a placement: with r_fieldFog 0 a placement at
// the far end of the map kept every view's fog passes running over clear air
static bool FroxelHasMediaPassView( const viewDef_t* viewDef )
{
	idVec3 origin, halfSize, velocity;
	float distance;
	return r_volumetricFogMedia.GetBool() && ( FroxelHeightFogDistance() > 0.0f || FroxelDustDistance() > 0.0f
			|| FroxelTestBox( origin, halfSize, distance, velocity ) || viewDef->numMediaFallback > 0 );
}

static bool FroxelHasMedium( const viewDef_t* viewDef )
{
	return FroxelGlobalFogDistance() > 0.0f || FroxelHasMediaPassView( viewDef ) || FroxelViewHasFogLight( viewDef ) || r_volumetricFogDebug.GetInteger() != 0
		   || FroxelMediaLayers::ViewVolumes( viewDef, r_volumetricFogMedia.GetBool() ) > 0;		// TRACK M ( WP-M1b ): the view's placed volumes
}

// ---- TRACK M ( WP-B1 ): whether the view holds placed volumes the froxel fog draws, for the frontend's idle test ----
bool R_VolumetricFogViewHasVolumes( const viewDef_t* viewDef )
{
	return FroxelMediaLayers::ViewVolumes( viewDef, r_volumetricFogMedia.GetBool() ) > 0;
}

bool R_VolumetricFogMediaEnabled()
{
	return r_volumetricFogMedia.GetBool();
}

// ---- TRACK M ( review S2-A4 ): a froxel column's width plus height per unit of depth, as Render sets rayParms.x + rayParms.y ( the
// same column choice ), for the frontend's cull: the layer kernel's vertical footprint is at most depth times this. 1.5 times the
// estimate: where the render size exceeds the viewport the pass's columns may grow past this one's ----
float R_FroxelFootprintPerDepth( const viewDef_t* viewDef )
{
	static const int qualityColumnPixels[3] = { 16, 12, 8 };
	static const int qualitySlices[3] = { 48, 64, 96 };
	const int quality = idMath::ClampInt( -1, 2, r_volumetricFogQuality.GetInteger() );
	const int gridSlices = ( quality >= 0 ) ? qualitySlices[ quality ] : idMath::ClampInt( 8, 256, r_volumetricFogSlices.GetInteger() );
	int columnPixels = ( quality >= 0 ) ? qualityColumnPixels[ quality ] : idMath::ClampInt( 4, 64, r_volumetricFogColumnPixels.GetInteger() );
	const int viewWidth = Max( 1, viewDef->viewport.x2 - viewDef->viewport.x1 + 1 );
	const int viewHeight = Max( 1, viewDef->viewport.y2 - viewDef->viewport.y1 + 1 );
	const int fogQuarters = R_ViewSupersampleQuarters( viewDef );
	const int capWidth = ( fogQuarters > 4 ) ? renderSystem->GetWidth() : viewWidth;
	const int capHeight = ( fogQuarters > 4 ) ? renderSystem->GetHeight() : viewHeight;
	while( columnPixels < 64 && ( ( capWidth + columnPixels - 1 ) / columnPixels ) * ( ( capHeight + columnPixels - 1 ) / columnPixels ) * gridSlices > FROXEL_MAX_CELLS )
	{
		columnPixels += 1;
	}
	if( fogQuarters > 4 )
	{
		columnPixels = ( columnPixels * fogQuarters + 3 ) >> 2;
	}
	const float tanHalfX = 1.0f / viewDef->projectionMatrix[0 * 4 + 0];
	const float tanHalfY = 1.0f / idMath::Fabs( viewDef->projectionMatrix[1 * 4 + 1] );
	return 1.5f * ( 2.0f * columnPixels / viewWidth * tanHalfX + 2.0f * columnPixels / viewHeight * tanHalfY );
}
// ---- TRACK M end ----

/*
========================
R_VolumetricFogRecordReach

How far along the view axis the fog's inject reads a view's light records: the fog's far end; 0 where it reads
none, because the fog is off, the air is clear or scatters nothing ( an albedo of 0; V4: in every medium ), or the furnace is on ( the
uniform test medium, lit by nothing else ). The frontend asks before it builds a view's records for the fog alone and before it keeps a light alive for
the fog ( R_NumberRecordLights ), so both sides go by one rule. They read the cvars a frame apart: the pass copes
with a view that has no records, and records that nobody reads cost one frame's work.
========================
*/
float R_VolumetricFogRecordReach()
{
	const bool globalScatters = FroxelGlobalFogDistance() > 0.0f && r_volumetricFogAlbedo.GetFloat() > 0.0f;		// TRACK M ( WP-B1 )
	if( !r_volumetricFog.GetBool() || !( globalScatters || FroxelMediaScatter() || R_VolumetricFogTakesFogLights() ) || r_volumetricFogFurnace.GetFloat() > 0.0f )
	{
		return 0.0f;
	}
	return idMath::ClampFloat( 64.0f, 65536.0f, r_volumetricFogFar.GetFloat() );
}

VolumetricFogPass::VolumetricFogPass( nvrhi::IDevice* device, CommonRenderPasses* commonPasses )
	: m_Device( device )
	, commonRenderPasses( commonPasses )
	, m_GridWidth( 0 )
	, m_GridHeight( 0 )
	, m_GridSlices( 0 )
	, m_ColumnPixels( 0 )
	, m_ViewGridWidth( 0 )
	, m_ViewGridHeight( 0 )
	, m_SliceStep( 0.0f )
	, m_MediaPlace( false )		// TRACK M ( WP-B1 )
	, m_PrevFallbackStamp( 0 )
	, m_NumMedia( 0 )
	, m_PrevBoxValid( false )
	, m_ResolvedIndex( 0 )
	, m_PrevNumRecords( 0 )
	, m_HistoryValid( false )
	, m_HistoryFrame( 0 )
	, m_HistorySliceStep( 0.0f )
	, m_PrevClusterCount( 0 )
	, m_HistoryMedium( 0.0f )
	, m_JitterIndex( 0 )
	, m_LastLightGridWorld( NULL )
	, m_ApplyColor( NULL )
	, m_RenderedView( NULL )
	, m_RenderedFogLights( false )
	, m_CurrentFogParmsValid( false )
	, m_BoundsOn( false )
	, m_BoundsRect( 0.0f, 0.0f, 0.0f, 0.0f )
	, m_BoundsFirstSlice( 0.0f )
	, m_BoxMin()		// V8 ( B4; review CN4-3 )
	, m_BoxMax()
	, m_FogLightPath( false )
	, m_LayersOn( false )		// TRACK M ( WP-M1b )
	, m_SkyMask( NULL )
	, m_SkyMaskMsaa( NULL )
	, m_SkyMaskView( NULL )
	, m_SkyMaskEmpty( false )
	, m_SkyMaskMsaaEmpty( false )
	, m_SkyMaskMsaaSerial( 0 )
	, m_SkyMaskResolveColor( NULL )
	, m_ProbeWait( 0 )
	, m_ProbeStaged( false )
	, m_ProbeHasPixel( false )
	, m_ProbeLateColor( NULL )
	, m_ProbeLateView( NULL )
	, m_ProbeHasPixelLate( false )
	, m_ProbeSlices( 0 )
	, m_ProbeSliceStep( 0.0f )
	, m_ProbeSigmaT( 0.0f )
	, m_ProbeSource( 0.0f )
	, m_ProbeLit( false )
	, m_ProbeRecords( 0 )
	, m_ProbeTakeable( 0 )
	, m_ProbeCull( 0 )
	, m_ProbeSigmaS( 0.0f )
	, m_ProbeMedia( false )
	, m_ProbeMediaClosed( false )
	, m_ProbeFogLights( false )
	, m_ProbeFurnace( 0.0f )
	, m_ProbeNumMedia( 0 )
	, m_ProbeSkip( false )
	, m_ProbeHistory( false )
	, m_ZoneReadFrame( -1 )
{
	// V6: the zones' timer queries, made with the pass and freed with it ( the handles count their references )
	compile_time_assert( FOG_ZONE_COUNT == sizeof( backEnd.pc.gpuFogZoneMicroSec ) / sizeof( backEnd.pc.gpuFogZoneMicroSec[0] ) );
	compile_time_assert( sizeof( m_LastLightGridArea ) / sizeof( m_LastLightGridArea[0] ) == FOG_MAX_LIGHTGRID_AREAS );
	for( int i = 0; i < FOG_MAX_LIGHTGRID_AREAS; i++ )
	{
		m_LastLightGridArea[i] = -1;
	}
	memset( &m_CurrentFogParms, 0, sizeof( m_CurrentFogParms ) );
	for( int s = 0; s < NUM_FRAME_DATA; s++ )
	{
		for( int z = 0; z < FOG_ZONE_COUNT; z++ )
		{
			m_ZoneQueries[s][z] = device->createTimerQuery();
			m_ZoneUsed[s][z] = false;
		}
		m_ZoneFrame[s] = -1000;		// no frame
	}
	memset( m_ZoneOpen, 0, sizeof( m_ZoneOpen ) );
	memset( m_InjectSetKey, 0, sizeof( m_InjectSetKey ) );
	memset( m_SliceMaskSetKey, 0, sizeof( m_SliceMaskSetKey ) );
	memset( m_HistoryGrid, 0, sizeof( m_HistoryGrid ) );
	m_WarpParms.Zero();
	memset( m_WarpSeg, 0, sizeof( m_WarpSeg ) );
	m_PrevWarpParms.Zero();
	memset( m_PrevWarpSeg, 0, sizeof( m_PrevWarpSeg ) );
	m_ProbeWarpParms.Zero();
	memset( m_ProbeWarpSeg, 0, sizeof( m_ProbeWarpSeg ) );
	memset( m_PrevClusters, 0, sizeof( m_PrevClusters ) );
	memset( m_PrevFogBits, 0, sizeof( m_PrevFogBits ) );
	m_HistoryMVP = renderMatrix_identity;
	m_HistoryOrigin.Zero();
	m_HistoryEye.Zero();

	// V3: last fog view's records, and the indices of the lights that moved: the pass's own, made once
	nvrhi::BufferDesc recordsDesc;
	recordsDesc.byteSize = MAX_RECORD_LIGHTS * sizeof( recordLight_t );
	recordsDesc.structStride = sizeof( recordLight_t );
	recordsDesc.debugName = "Fog/PrevRecords";
	recordsDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	recordsDesc.keepInitialState = true;
	m_PrevRecords = device->createBuffer( recordsDesc );
	nvrhi::BufferDesc movedDesc;
	movedDesc.byteSize = MAX_RECORD_LIGHTS * sizeof( int );
	movedDesc.structStride = sizeof( int );
	movedDesc.debugName = "Fog/MovedRecords";
	movedDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	movedDesc.keepInitialState = true;
	m_MovedRecords = device->createBuffer( movedDesc );
	nvrhi::BufferDesc casterDesc;
	casterDesc.byteSize = MAX_RECORD_LIGHTS * 2 * FOG_CASTER_BOXES * sizeof( idVec4 );
	casterDesc.structStride = sizeof( idVec4 );
	casterDesc.debugName = "Fog/CasterBounds";
	casterDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	casterDesc.keepInitialState = true;
	m_CasterBounds = device->createBuffer( casterDesc );

	// V4: the view's media and the boxes where a medium moved, the pass's own, written in every fog view that has media
	nvrhi::BufferDesc mediaDesc;
	mediaDesc.byteSize = FOG_MEDIA_MAX * sizeof( fogMedium_t );
	mediaDesc.structStride = sizeof( fogMedium_t );
	mediaDesc.debugName = "Fog/MediaList";
	mediaDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	mediaDesc.keepInitialState = true;
	m_MediaList = device->createBuffer( mediaDesc );
	nvrhi::BufferDesc mediaMovedDesc;
	mediaMovedDesc.byteSize = 4 * FOG_MEDIA_MAX * sizeof( idVec4 );
	mediaMovedDesc.structStride = sizeof( idVec4 );
	mediaMovedDesc.debugName = "Fog/MediaMoved";
	mediaMovedDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	mediaMovedDesc.keepInitialState = true;
	m_MediaMoved = device->createBuffer( mediaMovedDesc );
	memset( m_MediaCopy, 0, sizeof( m_MediaCopy ) );
	memset( m_ProbeMedium, 0, sizeof( m_ProbeMedium ) );
	memset( m_ProbeMediaList, 0, sizeof( m_ProbeMediaList ) );
	memset( m_ProbeSample, 0, sizeof( m_ProbeSample ) );

	nvrhi::BufferDesc constantBufferDesc;
	constantBufferDesc.byteSize = sizeof( froxelConstants_t );
	constantBufferDesc.debugName = "FroxelConstants";
	constantBufferDesc.isConstantBuffer = true;
	constantBufferDesc.isVolatile = true;
	constantBufferDesc.maxVersions = c_MaxRenderPassConstantBufferVersions;
	m_ConstantBuffer = device->createBuffer( constantBufferDesc );

	// WP-R3 / H2: 1x1 dummy resources bound when the slice mask or future H2 tables are off, so compute layouts
	// always hold valid bindings without descriptor allocation churn
	nvrhi::TextureDesc dummyMaskDesc;
	dummyMaskDesc.debugName = "Fog/DummySliceMask";
	dummyMaskDesc.dimension = nvrhi::TextureDimension::Texture2D;
	dummyMaskDesc.format = nvrhi::Format::RGBA32_UINT;
	dummyMaskDesc.width = 1;
	dummyMaskDesc.height = 1;
	dummyMaskDesc.depth = 1;
	dummyMaskDesc.mipLevels = 1;
	dummyMaskDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	dummyMaskDesc.keepInitialState = true;
	m_DummySliceMask = device->createTexture( dummyMaskDesc );

	nvrhi::TextureDesc dummy2DDesc;
	dummy2DDesc.debugName = "Fog/DummyTex2D";
	dummy2DDesc.dimension = nvrhi::TextureDimension::Texture2D;
	dummy2DDesc.format = nvrhi::Format::RGBA8_UNORM;
	dummy2DDesc.width = 1;
	dummy2DDesc.height = 1;
	dummy2DDesc.mipLevels = 1;
	dummy2DDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	dummy2DDesc.keepInitialState = true;
	m_DummyTex2D = device->createTexture( dummy2DDesc );

	nvrhi::BufferDesc dummyBufDesc;
	dummyBufDesc.debugName = "Fog/DummyStructBuf";
	dummyBufDesc.byteSize = sizeof( idVec4 );
	dummyBufDesc.structStride = sizeof( idVec4 );
	dummyBufDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	dummyBufDesc.keepInitialState = true;
	m_DummyStructBuf = device->createBuffer( dummyBufDesc );

	nvrhi::TextureDesc dummy3DDesc;
	dummy3DDesc.debugName = "Fog/DummyTex3D";
	dummy3DDesc.dimension = nvrhi::TextureDimension::Texture3D;
	dummy3DDesc.format = nvrhi::Format::R16_FLOAT;
	dummy3DDesc.width = 1;
	dummy3DDesc.height = 1;
	dummy3DDesc.depth = 1;
	dummy3DDesc.mipLevels = 1;
	dummy3DDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	dummy3DDesc.keepInitialState = true;
	m_DummyTex3D = device->createTexture( dummy3DDesc );

	// the kernels are found here, at the pass's first use ( F17 ): a run with the fog off never loads them
	m_Layers.Init( device );		// TRACK M ( WP-M1b ): before the inject, whose span forms it makes
	InitInject();
	InitResolve();
	InitColumns();
	InitMedia();
	InitSliceMask();
	InitKernel( m_Integrate, "builtin/volumetrics/froxel_integrate", true );

	const idList<shaderMacro_t> noMacros;
	const idList<shaderMacro_t> apply2dMacros = { { "USE_MSAA_DEPTH", "0" }, { "USE_MSAA_SKY", "0" } };
	const idList<shaderMacro_t> applyMsaaMacros = { { "USE_MSAA_DEPTH", "1" }, { "USE_MSAA_SKY", "0" } };
	const idList<shaderMacro_t> applyMsaaSkyMacros = { { "USE_MSAA_DEPTH", "1" }, { "USE_MSAA_SKY", "1" } };
	m_ApplyVS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_apply", SHADER_STAGE_VERTEX, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	m_ApplyPS = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_apply", SHADER_STAGE_FRAGMENT, "", apply2dMacros, true, LAYOUT_DRAW_VERT ) );
	m_ApplyPSMsaa = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_apply", SHADER_STAGE_FRAGMENT, "_msaa", applyMsaaMacros, true, LAYOUT_DRAW_VERT ) );
	m_ApplyPSMsaaSky = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_apply", SHADER_STAGE_FRAGMENT, "_msaaSky", applyMsaaSkyMacros, true, LAYOUT_DRAW_VERT ) );

	// the fog set's three items at the registers shaders/froxel_fog.inc.hlsl gives them, the scene depth and the
	// sky mask
	nvrhi::BindingLayoutDesc applyLayoutDesc;
	applyLayoutDesc.visibility = nvrhi::ShaderType::All;
	applyLayoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 15 ),
		nvrhi::BindingLayoutItem::Sampler( 5 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 )
	};
	m_ApplyLayout = device->createBindingLayout( applyLayoutDesc );

	static const char* skyResolveCounts[3] = { "2", "4", "8" };
	for( int c = 0; c < 3; c++ )
	{
		const idList<shaderMacro_t> skyResolveMacros = { { "SAMPLE_COUNT", skyResolveCounts[c] } };
		m_SkyMaskResolvePS[c] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_skymask_resolve", SHADER_STAGE_FRAGMENT, va( "_%s", skyResolveCounts[c] ), skyResolveMacros, true, LAYOUT_DRAW_VERT ) );
	}
	nvrhi::BindingLayoutDesc skyResolveLayoutDesc;
	skyResolveLayoutDesc.visibility = nvrhi::ShaderType::Pixel;
	skyResolveLayoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::Texture_SRV( 0 )
	};
	m_SkyMaskResolveLayout = device->createBindingLayout( skyResolveLayoutDesc );
}

VolumetricFogPass::~VolumetricFogPass()
{
	ReleaseVolume();
}

/*
========================
VolumetricFogPass::ReleaseVolume

Called where the integrated volume is about to die: the grid changed, or the pass goes. Since its last apply the
engine's fog sets name the volume ( backEnd.froxelVolume ), and the engine's binding cache keeps a set, and the
textures the set names, for as long as the cache lives. So the fog set gets the dummy volume back and the cache
starts again. A pass that never applied has handed out nothing and clears nothing.
========================
*/
void VolumetricFogPass::ReleaseVolume()
{
	m_Layers.ReleaseVolumes();		// TRACK M ( WP-M1b )
	if( m_Integrated && backEnd.froxelVolume == m_Integrated )
	{
		backEnd.froxelVolume = backEnd.froxelDummyVolume;
		backEnd.bindingCache.Clear();
	}
	// WP-J21: the bloom forgets the never-glowing integral with it
	if( m_NoGlowIntegrated && backEnd.froxelNoGlowVolume == m_NoGlowIntegrated.Get() )
	{
		backEnd.froxelNoGlowVolume = NULL;
		backEnd.froxelGlowView = false;
	}
	m_SliceMask = nullptr;
	m_SliceMaskSet = nullptr;
	memset( m_SliceMaskSetKey, 0, sizeof( m_SliceMaskSetKey ) );
	m_WarpParms.Zero();
	memset( m_WarpSeg, 0, sizeof( m_WarpSeg ) );
	m_PrevWarpParms.Zero();
	memset( m_PrevWarpSeg, 0, sizeof( m_PrevWarpSeg ) );
	m_PrevClusterCount = 0;
	memset( m_PrevClusters, 0, sizeof( m_PrevClusters ) );
	m_CurrentFogParmsValid = false;
	memset( &m_CurrentFogParms, 0, sizeof( m_CurrentFogParms ) );
	ClearSkyMask();
	for( int i = 0; i < FOG_MAX_LIGHTGRID_AREAS; i++ )
	{
		m_LastLightGridArea[i] = -1;
	}
	m_LastLightGridWorld = NULL;
	if( backEnd.ssrPass != NULL )
	{
		backEnd.ssrPass->ClearFogCache();
	}
	if( backEnd.pprPass != NULL )
	{
		backEnd.pprPass->ClearFogCache();
	}
	if( backEnd.bloomPass != NULL )
	{
		backEnd.bloomPass->ClearFogCache();
	}
	InvalidateInjectSets();
}

/*
========================
VolumetricFogPass::InvalidateInjectSets

WP-L1: drops both ping-pong inject binding-set slots and Track M inject/shadow caches.
========================
*/
void VolumetricFogPass::InvalidateInjectSets()
{
	m_Inject.bindingSet = nullptr;
	m_InjectGlowSet = nullptr;
	for( int s = 0; s < 2; s++ )
	{
		m_InjectSetCache[s] = nullptr;
		m_InjectGlowSetCache[s] = nullptr;
	}
	memset( m_InjectSetKey, 0, sizeof( m_InjectSetKey ) );
	m_Layers.InvalidateInjectSets();
}

/*
========================
VolumetricFogPass::ZonesRead

V6 ( row 182 ): the zones of the frame slot this frame reuses, into backEnd.pc.gpuFogZoneMicroSec. Called at the top of
DrawSkyMask and of Render, and runs once a frame: the sky mask is drawn first, and a read only in Render would wait on
this frame's own sky query, which the GPU has not been handed yet. The slot's queries were made NUM_FRAME_DATA frames
ago, so the GPU has done them and the read does not wait, as the render log's FetchGPUTimers reads its blocks. A slot
last made in an older frame ( frames without a fog view in between ) is read to free its queries and gives 0, as does a
zone that did not run in its frame. backEnd.pc is cleared at every swap, so a frame without a fog view reads 0 too. A query
read is reset ( review CN1-1 asked for it; reviews O1-1, O2-1: not needed on either API, NVRHI's D3D12 command list re-arms
every timer query it used at each submission, d3d12-commandlist.cpp:350; kept, harmless ), and a slot is read only when it
was made in an older frame ( review CN1-3: tr.frameCount has one writer, the swap; should it ever stay or step back inside a
backend frame, the read skips a query of this frame instead of waiting for one the GPU has not been handed )
========================
*/
void VolumetricFogPass::ZonesRead()
{
	const int frame = tr.frameCount;
	if( frame == m_ZoneReadFrame )
	{
		return;
	}
	m_ZoneReadFrame = frame;
	const int slot = frame % ( int )NUM_FRAME_DATA;
	const bool older = m_ZoneFrame[ slot ] < frame;
	const bool current = ( m_ZoneFrame[ slot ] == frame - ( int )NUM_FRAME_DATA );
	for( int z = 0; z < FOG_ZONE_COUNT; z++ )
	{
		uint64 microSec = 0;
		if( m_ZoneUsed[ slot ][ z ] && older )
		{
			const double seconds = m_Device->getTimerQueryTime( m_ZoneQueries[ slot ][ z ] );
			m_Device->resetTimerQuery( m_ZoneQueries[ slot ][ z ] );
			m_ZoneUsed[ slot ][ z ] = false;
			if( current )
			{
				microSec = ( uint64 )( seconds * 1000000.0 );
			}
		}
		backEnd.pc.gpuFogZoneMicroSec[ z ] = microSec;
	}
	if( older )
	{
		m_ZoneFrame[ slot ] = frame;
	}
}

/*
========================
VolumetricFogPass::ZoneBegin, ZoneEnd

V6: a zone's two timestamps on the backend's command list, in this frame's slot ( ZonesRead ran first in the frame ). A
zone whose slot is still taken, by a second fog view in one frame, is not timed: the first pair is, as the render log
times only a block's first pair. The end follows its begin whatever the cvar does in between.
========================
*/
void VolumetricFogPass::ZoneBegin( nvrhi::ICommandList* commandList, fogZone_t zone )
{
	if( !r_volumetricFogZones.GetBool() || !glConfig.timerQueryAvailable )
	{
		return;
	}
	assert( m_ZoneReadFrame == tr.frameCount );
	const int slot = m_ZoneReadFrame % ( int )NUM_FRAME_DATA;
	if( m_ZoneUsed[ slot ][ zone ] || m_ZoneOpen[ zone ] || !m_ZoneQueries[ slot ][ zone ] )		// review O1-10: a query the device could not make
	{
		return;
	}
	commandList->beginTimerQuery( m_ZoneQueries[ slot ][ zone ] );
	backEnd.ResetGraphicsStateCache();
	m_ZoneOpen[ zone ] = true;
}

void VolumetricFogPass::ZoneEnd( nvrhi::ICommandList* commandList, fogZone_t zone )
{
	if( !m_ZoneOpen[ zone ] )
	{
		return;
	}
	const int slot = m_ZoneReadFrame % ( int )NUM_FRAME_DATA;
	commandList->endTimerQuery( m_ZoneQueries[ slot ][ zone ] );
	backEnd.ResetGraphicsStateCache();
	m_ZoneOpen[ zone ] = false;
	m_ZoneUsed[ slot ][ zone ] = true;
}

/*
========================
VolumetricFogPass::InitKernel

One of the two kernels behind the inject ( the resolve, the integrate ): its shader, its layout and its pipeline.
Each reads the constants at b1 and writes one volume at u0; a kernel that reads a volume has it at t0.
========================
*/
void VolumetricFogPass::InitKernel( kernel_t& kernel, const char* shaderName, bool readsVolume )
{
	const idList<shaderMacro_t> noMacros;
	kernel.shader = renderProgManager.GetShader( renderProgManager.FindShader( shaderName, SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Compute;
	layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ) );
	if( readsVolume )
	{
		layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 0 ) );
	}
	layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_UAV( 0 ) );
	layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 2 ) );	// WP-R3: the slice mask ( matches RebuildSliceMaskSets order )
	layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 3 ) );	// V3: columns farthest distance & tight primary reach
	kernel.layout = m_Device->createBindingLayout( layoutDesc );

	nvrhi::ComputePipelineDesc pipelineDesc;
	pipelineDesc.bindingLayouts = { kernel.layout };
	pipelineDesc.CS = kernel.shader;
	kernel.pipeline = m_Device->createComputePipeline( pipelineDesc );
}

/*
========================
VolumetricFogPass::InitResolve

The resolve ( V3 ): this frame's injected volume, the state the inject wrote and last frame's resolved volume, read
through a linear sampler, into this frame's resolved volume. Its sets are made with the volumes ( CheckVolumes ), one
for each turn of the two resolved volumes.
========================
*/
void VolumetricFogPass::InitResolve()
{
	const idList<shaderMacro_t> noMacros;
	m_Resolve.shader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_resolve", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Compute;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 2 ),
		nvrhi::BindingLayoutItem::Sampler( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 3 ),		// V4: last frame's marks
		nvrhi::BindingLayoutItem::Texture_UAV( 1 ),		// V4: this frame's
		nvrhi::BindingLayoutItem::Texture_SRV( 4 ),		// V8 ( B4 ): the columns, for the skip mark outside the box
		nvrhi::BindingLayoutItem::Texture_SRV( 5 )		// Wave 1A: the slice occupancy mask ( dummy when off )
	};
	m_Resolve.layout = m_Device->createBindingLayout( layoutDesc );

	nvrhi::ComputePipelineDesc pipelineDesc;
	pipelineDesc.bindingLayouts = { m_Resolve.layout };
	pipelineDesc.CS = m_Resolve.shader;
	m_Resolve.pipeline = m_Device->createComputePipeline( pipelineDesc );
}

/*
========================
VolumetricFogPass::InitColumns

The columns ( V3 ): the scene's depth as the apply reads it and the sky mask into the farthest surface of each column
of the grid. Its set names the engine's depth and the sky mask, whose objects change from frame to frame, and comes
from the engine's binding cache.
========================
*/
void VolumetricFogPass::InitColumns()
{
	const idList<shaderMacro_t> pass0Macros = { { "PASS", "0" } };
	const idList<shaderMacro_t> pass1Macros = { { "PASS", "1" } };
	const idList<shaderMacro_t> pass2Macros = { { "PASS", "2" } };
	m_ColumnsKernel.shader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_columns", SHADER_STAGE_COMPUTE, "", pass0Macros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle dilateHShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_columns", SHADER_STAGE_COMPUTE, "_dilateH", pass1Macros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle dilateVShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_columns", SHADER_STAGE_COMPUTE, "_dilateV", pass2Macros, true, LAYOUT_DRAW_VERT ) );

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Compute;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 )
	};
	m_ColumnsKernel.layout = m_Device->createBindingLayout( layoutDesc );

	nvrhi::ComputePipelineDesc pipelineDesc;
	pipelineDesc.bindingLayouts = { m_ColumnsKernel.layout };
	pipelineDesc.CS = m_ColumnsKernel.shader;
	m_ColumnsKernel.pipeline = m_Device->createComputePipeline( pipelineDesc );

	nvrhi::BindingLayoutDesc dilateLayoutDesc;
	dilateLayoutDesc.visibility = nvrhi::ShaderType::Compute;
	dilateLayoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 )
	};
	m_ColumnsDilateLayout = m_Device->createBindingLayout( dilateLayoutDesc );

	nvrhi::ComputePipelineDesc dilatePipelineDesc;
	dilatePipelineDesc.bindingLayouts = { m_ColumnsDilateLayout };
	dilatePipelineDesc.CS = dilateHShader;
	m_ColumnsDilateHPipeline = m_Device->createComputePipeline( dilatePipelineDesc );
	dilatePipelineDesc.CS = dilateVShader;
	m_ColumnsDilateVPipeline = m_Device->createComputePipeline( dilatePipelineDesc );
}

/*
========================
VolumetricFogPass::InitMedia

The media pass ( V4 ): the media list at t0 and the columns' farthest surfaces at t1 into the media volume at u0, with
the constants at b1. Its set names the pass's own objects alone and is made with the volumes ( CheckVolumes ).
========================
*/
void VolumetricFogPass::InitMedia()
{
	const idList<shaderMacro_t> noMacros;
	m_MediaKernel.shader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_media", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Compute;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 )
	};
	m_MediaKernel.layout = m_Device->createBindingLayout( layoutDesc );
	nvrhi::ComputePipelineDesc pipelineDesc;
	pipelineDesc.bindingLayouts = { m_MediaKernel.layout };
	pipelineDesc.CS = m_MediaKernel.shader;
	m_MediaKernel.pipeline = m_Device->createComputePipeline( pipelineDesc );
	// ---- TRACK M ( WP-B1 ): the fallback's placed boxes ( r_fieldFog 0 ) in a permutation of their own: the plain media blob stays as it was ----
	nvrhi::ShaderHandle placeShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_media_place", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( placeShader )
	{
		pipelineDesc.CS = placeShader;
		m_MediaPlacePipeline = m_Device->createComputePipeline( pipelineDesc );
	}
	// ---- TRACK M end ----
}

/*
========================
VolumetricFogPass::InitSliceMask

WP-R3: the lazy 128-bit per-column slice-occupancy mask ( froxel_slice_mask.cs.hlsl ).
========================
*/
void VolumetricFogPass::InitSliceMask()
{
	const idList<shaderMacro_t> noMacros;
	m_SliceMaskKernel.shader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_slice_mask", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Compute;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 )
	};
	m_SliceMaskKernel.layout = m_Device->createBindingLayout( layoutDesc );
	if( m_SliceMaskKernel.shader && m_SliceMaskKernel.layout )
	{
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { m_SliceMaskKernel.layout };
		pipelineDesc.CS = m_SliceMaskKernel.shader;
		m_SliceMaskKernel.pipeline = m_Device->createComputePipeline( pipelineDesc );
	}
}

/*
========================
VolumetricFogPass::InitInject

The inject kernel ( V2 ): its shader, its layout and its pipeline. Besides the constants at b1 and the injected
volume at u0 it reads the light lists' tables as the frontend built them and the backend uploaded them for the
view ( R_BuildShadowRows ): the light records at t0, the shadow rows at t1, the Z-bins at t2 and the tile bits at
t3; and the three light images of the forward layouts at t4 to t6, through the black-bordered sampler at s0.
========================
*/
void VolumetricFogPass::InitInject()
{
	// V8 ( B1 ) + WP-R3: two clear-air permutations x two wave-ops permutations
	const idList<shaderMacro_t> plainMacros = { { "FROXEL_CLEAR_AIR", "0" }, { "USE_WAVE_OPS", "0" } };
	const idList<shaderMacro_t> clearAirMacros = { { "FROXEL_CLEAR_AIR", "1" }, { "USE_WAVE_OPS", "0" } };
	const idList<shaderMacro_t> waveMacros = { { "FROXEL_CLEAR_AIR", "0" }, { "USE_WAVE_OPS", "1" } };
	const idList<shaderMacro_t> clearAirWaveMacros = { { "FROXEL_CLEAR_AIR", "1" }, { "USE_WAVE_OPS", "1" } };
	m_Inject.shader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject", SHADER_STAGE_COMPUTE, "", plainMacros, true, LAYOUT_DRAW_VERT ) );
	// FindShader knows a permutation by its name's suffix, not by its macros
	m_InjectClearAirShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject", SHADER_STAGE_COMPUTE, "_clearAir", clearAirMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle injectWaveShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject", SHADER_STAGE_COMPUTE, "_wave", waveMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::ShaderHandle injectClearAirWaveShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject", SHADER_STAGE_COMPUTE, "_clearAir_wave", clearAirWaveMacros, true, LAYOUT_DRAW_VERT ) );

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Compute;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 4 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 5 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 6 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 7 ),
		nvrhi::BindingLayoutItem::Sampler( 0 ),
		nvrhi::BindingLayoutItem::Sampler( 1 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 1 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 8 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 9 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 10 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 11 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 12 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 13 ),			// V4: the media volume
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 14 ),	// V4: the boxes where a medium moved
		nvrhi::BindingLayoutItem::Texture_SRV( 15 ),			// Wave 5A: _shadowCacheAtlas ( or _shadowMapAtlas fallback )
		nvrhi::BindingLayoutItem::Texture_SRV( 16 ),			// WP-R3: the slice occupancy mask ( dummy when off )
		// WP-R3 ( H2 ): future light-froxel compute sockets reserved cleanly with 1x1 dummies
		nvrhi::BindingLayoutItem::Texture_SRV( 25 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 26 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 27 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 28 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 29 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 30 ),
		nvrhi::BindingLayoutItem::Sampler( 2 )
	};
	m_Inject.layout = m_Device->createBindingLayout( layoutDesc );

	nvrhi::ComputePipelineDesc pipelineDesc;
	pipelineDesc.bindingLayouts = { m_Inject.layout };
	pipelineDesc.CS = m_Inject.shader;
	m_Inject.pipeline = m_Device->createComputePipeline( pipelineDesc );
	pipelineDesc.CS = m_InjectClearAirShader;
	m_InjectClearAir = m_Device->createComputePipeline( pipelineDesc );
	if( injectWaveShader )
	{
		pipelineDesc.CS = injectWaveShader;
		m_InjectWave = m_Device->createComputePipeline( pipelineDesc );
	}
	if( injectClearAirWaveShader )
	{
		pipelineDesc.CS = injectClearAirWaveShader;
		m_InjectClearAirWave = m_Device->createComputePipeline( pipelineDesc );
	}
	// ---- TRACK M ( WP-M1b ): the span forms ( froxel_inject_span.cs.hlsl ) on this layout and t17 ----
	{
		nvrhi::ShaderHandle span[2][2];
		span[0][0] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject_span", SHADER_STAGE_COMPUTE, "", plainMacros, true, LAYOUT_DRAW_VERT ) );
		span[1][0] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject_span", SHADER_STAGE_COMPUTE, "_clearAir", clearAirMacros, true, LAYOUT_DRAW_VERT ) );
		span[0][1] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject_span", SHADER_STAGE_COMPUTE, "_wave", waveMacros, true, LAYOUT_DRAW_VERT ) );
		span[1][1] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject_span", SHADER_STAGE_COMPUTE, "_clearAir_wave", clearAirWaveMacros, true, LAYOUT_DRAW_VERT ) );
		nvrhi::IShader* const shaders[2][2] =
		{
			{ span[0][0].Get(), span[0][1].Get() },
			{ span[1][0].Get(), span[1][1].Get() }
		};
		m_Layers.InitInject( layoutDesc, shaders, false );
	}
	// ---- TRACK M end ----

	// ---- WP-J21: the fog's glow, the inject's two USE_GLOW forms ( their layout is the inject's and the never-glowing
	// volume at u2 ) and the integrate's ( the resolved volume and the never-glowing one in, the two integrals out ) ----
	m_GlowDead = true;
	m_NoGlowFresh = false;
	m_GlowRendered = false;
	// ShaderSample: the bloom's FIRST 5 reads the never-glowing volume through a linear sampler, which Vulkan does not
	// promise for R32F ( review R1-9 )
	const nvrhi::FormatSupport glowFormat = nvrhi::FormatSupport::Texture | nvrhi::FormatSupport::ShaderUavStore | nvrhi::FormatSupport::ShaderLoad
											| nvrhi::FormatSupport::ShaderSample;
	if( ( m_Device->queryFormatSupport( nvrhi::Format::R32_FLOAT ) & glowFormat ) == glowFormat )
	{
		const idList<shaderMacro_t> glowMacros = { { "FROXEL_CLEAR_AIR", "0" }, { "USE_GLOW", "1" }, { "USE_WAVE_OPS", "0" } };
		const idList<shaderMacro_t> glowClearAirMacros = { { "FROXEL_CLEAR_AIR", "1" }, { "USE_GLOW", "1" }, { "USE_WAVE_OPS", "0" } };
		const idList<shaderMacro_t> glowWaveMacros = { { "FROXEL_CLEAR_AIR", "0" }, { "USE_GLOW", "1" }, { "USE_WAVE_OPS", "1" } };
		const idList<shaderMacro_t> glowClearAirWaveMacros = { { "FROXEL_CLEAR_AIR", "1" }, { "USE_GLOW", "1" }, { "USE_WAVE_OPS", "1" } };
		m_InjectGlowShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject", SHADER_STAGE_COMPUTE, "_glow", glowMacros, true, LAYOUT_DRAW_VERT ) );
		m_InjectGlowClearAirShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject", SHADER_STAGE_COMPUTE, "_clearAir_glow", glowClearAirMacros, true, LAYOUT_DRAW_VERT ) );
		nvrhi::ShaderHandle glowWaveShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject", SHADER_STAGE_COMPUTE, "_glow_wave", glowWaveMacros, true, LAYOUT_DRAW_VERT ) );
		nvrhi::ShaderHandle glowClearAirWaveShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject", SHADER_STAGE_COMPUTE, "_clearAir_glow_wave", glowClearAirWaveMacros, true, LAYOUT_DRAW_VERT ) );
		layoutDesc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_UAV( 2 ) );
		m_InjectGlowLayout = m_Device->createBindingLayout( layoutDesc );
		if( m_InjectGlowLayout && m_InjectGlowShader && m_InjectGlowClearAirShader )
		{
			pipelineDesc.bindingLayouts = { m_InjectGlowLayout };
			pipelineDesc.CS = m_InjectGlowShader;
			m_InjectGlow = m_Device->createComputePipeline( pipelineDesc );
			pipelineDesc.CS = m_InjectGlowClearAirShader;
			m_InjectGlowClearAir = m_Device->createComputePipeline( pipelineDesc );
			if( glowWaveShader )
			{
				pipelineDesc.CS = glowWaveShader;
				m_InjectGlowWave = m_Device->createComputePipeline( pipelineDesc );
			}
			if( glowClearAirWaveShader )
			{
				pipelineDesc.CS = glowClearAirWaveShader;
				m_InjectGlowClearAirWave = m_Device->createComputePipeline( pipelineDesc );
			}
		}
		// ---- TRACK M ( WP-M1b ): the span forms' glow twins ----
		{
			nvrhi::ShaderHandle span[2][2];
			span[0][0] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject_span", SHADER_STAGE_COMPUTE, "_glow", glowMacros, true, LAYOUT_DRAW_VERT ) );
			span[1][0] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject_span", SHADER_STAGE_COMPUTE, "_clearAir_glow", glowClearAirMacros, true, LAYOUT_DRAW_VERT ) );
			span[0][1] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject_span", SHADER_STAGE_COMPUTE, "_glow_wave", glowWaveMacros, true, LAYOUT_DRAW_VERT ) );
			span[1][1] = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject_span", SHADER_STAGE_COMPUTE, "_clearAir_glow_wave", glowClearAirWaveMacros, true, LAYOUT_DRAW_VERT ) );
			nvrhi::IShader* const shaders[2][2] =
			{
				{ span[0][0].Get(), span[0][1].Get() },
				{ span[1][0].Get(), span[1][1].Get() }
			};
			m_Layers.InitInject( layoutDesc, shaders, true );
		}
		// ---- TRACK M end ----
		const idList<shaderMacro_t> integrateGlowMacros;
		m_IntegrateGlow.shader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_integrate_glow", SHADER_STAGE_COMPUTE, "", integrateGlowMacros, true, LAYOUT_DRAW_VERT ) );
		nvrhi::BindingLayoutDesc integrateDesc;
		integrateDesc.visibility = nvrhi::ShaderType::Compute;
		integrateDesc.bindings =
		{
			nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
			nvrhi::BindingLayoutItem::Texture_UAV( 1 ),
			nvrhi::BindingLayoutItem::Texture_SRV( 2 ),		// WP-R3: the slice occupancy mask ( dummy when off )
			nvrhi::BindingLayoutItem::Texture_SRV( 3 )		// V3: columns farthest distance & tight primary reach
		};
		m_IntegrateGlow.layout = m_Device->createBindingLayout( integrateDesc );
		if( m_IntegrateGlow.layout && m_IntegrateGlow.shader )
		{
			nvrhi::ComputePipelineDesc integratePipelineDesc;
			integratePipelineDesc.bindingLayouts = { m_IntegrateGlow.layout };
			integratePipelineDesc.CS = m_IntegrateGlow.shader;
			m_IntegrateGlow.pipeline = m_Device->createComputePipeline( integratePipelineDesc );
		}
		m_GlowDead = !m_InjectGlow || !m_InjectGlowClearAir || !m_IntegrateGlow.pipeline;
	}
	if( m_GlowDead )
	{
		common->Warning( "VolumetricFogPass: the fog's glow could not be made: under the bloom's gate the fog gives no glow" );
	}
	// ---- END WP-J21 ----
}

/*
========================
VolumetricFogPass::CheckInjectSet

The inject's binding set. Besides the pass's own constants, volumes and buffers it names nine objects of the engine:
the light lists' four tables ( the backend makes the tile bits again when a view needs more words ), the three light
images ( for an image that has not loaded yet the white image stands in, and once it has loaded it is another
texture ), the shadow atlas ( made again when r_shadowMapAtlasSize changes ) and the list of vanished lights
( V3 ). So the set is made again when one of the nine is another object than the set was made for; CheckVolumes drops
it with the old volumes. A map load, a resize and vid_restart delete the pass with the backend's caches ( ClearCaches ),
and the next pass makes its own set; reloadImages keeps the pass, and the key catches the images it makes again. While
the set lives it holds its nine objects, so none of their addresses can be another object's. Returns false while one of
them does not exist: the view then gets no fog.
========================
*/
/*
========================
VolumetricFogPass::SliceMaskTexture
========================
*/
nvrhi::ITexture* VolumetricFogPass::SliceMaskTexture() const
{
	return m_SliceMask ? m_SliceMask.Get() : m_DummySliceMask.Get();
}

/*
========================
VolumetricFogPass::RebuildSliceMaskSets

WP-R3: (re)build resolve, integrate and integrateGlow binding sets naming the current m_Resolved pair and SliceMaskTexture().
========================
*/
void VolumetricFogPass::RebuildSliceMaskSets()
{
	for( int i = 0; i < 2; i++ )
	{
		if( !m_Injected || !m_State || !m_Resolved[0] || !m_Resolved[1] || !m_Integrated || !m_Columns || !m_Mark[0] || !m_Mark[1] )
		{
			m_ResolveSets[i] = nullptr;
			m_IntegrateSets[i] = nullptr;
			m_IntegrateGlowSets[i] = nullptr;
			continue;
		}
		nvrhi::BindingSetDesc resolveDesc;
		resolveDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 0, m_Injected ),
			nvrhi::BindingSetItem::Texture_SRV( 1, m_State ),
			nvrhi::BindingSetItem::Texture_SRV( 2, m_Resolved[ 1 - i ] ),
			nvrhi::BindingSetItem::Sampler( 0, commonRenderPasses->m_LinearClampSampler ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Resolved[ i ] ),
			nvrhi::BindingSetItem::Texture_SRV( 3, m_Mark[ 1 - i ] ),
			nvrhi::BindingSetItem::Texture_UAV( 1, m_Mark[ i ] ),
			nvrhi::BindingSetItem::Texture_SRV( 4, m_Columns ),		// V8 ( B4 )
			nvrhi::BindingSetItem::Texture_SRV( 5, SliceMaskTexture() )	// WP-R3: the slice mask, or the dummy when off
		};
		m_ResolveSets[i] = m_Device->createBindingSet( resolveDesc, m_Resolve.layout );

		nvrhi::BindingSetDesc integrateDesc;
		integrateDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 0, m_Resolved[ i ] ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Integrated ),
			nvrhi::BindingSetItem::Texture_SRV( 2, SliceMaskTexture() ),	// WP-R3: the slice mask, or the dummy when off
			nvrhi::BindingSetItem::Texture_SRV( 3, m_Columns )				// V3: columns tight primary reach (.b)
		};
		m_IntegrateSets[i] = m_Device->createBindingSet( integrateDesc, m_Integrate.layout );

		// WP-J21: the integrate's glow form reads the never-glowing volume beside the resolved one ( plus t2 mask )
		if( m_NoGlow && m_IntegrateGlow.layout )
		{
			nvrhi::BindingSetDesc integrateGlowDesc;
			integrateGlowDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
				nvrhi::BindingSetItem::Texture_SRV( 0, m_Resolved[ i ] ),
				nvrhi::BindingSetItem::Texture_UAV( 0, m_Integrated ),
				nvrhi::BindingSetItem::Texture_SRV( 1, m_NoGlow ),
				nvrhi::BindingSetItem::Texture_UAV( 1, m_NoGlowIntegrated ),
				nvrhi::BindingSetItem::Texture_SRV( 2, SliceMaskTexture() ),
				nvrhi::BindingSetItem::Texture_SRV( 3, m_Columns )
			};
			m_IntegrateGlowSets[i] = m_Device->createBindingSet( integrateGlowDesc, m_IntegrateGlow.layout );
		}
		else
		{
			m_IntegrateGlowSets[i] = nullptr;
		}
	}
}

/*
========================
VolumetricFogPass::CheckSliceMask

WP-R3: lazy allocation / release of the 128-bit per-column slice occupancy mask ( zero bytes when off or > 128 slices ).
========================
*/
bool VolumetricFogPass::CheckSliceMask( int gridWidth, int gridHeight, bool wantMask, bool allowKeep )
{
	if( !allowKeep )
	{
		if( m_SliceMask != nullptr )
		{
			m_SliceMask = nullptr;
			m_SliceMaskSet = nullptr;
			memset( m_SliceMaskSetKey, 0, sizeof( m_SliceMaskSetKey ) );
			InvalidateInjectSets();
			if( m_Integrated != nullptr )
			{
				RebuildSliceMaskSets();
			}
		}
		return false;
	}
	if( !wantMask )
	{
		// Keep an already-allocated mask bound (gated off via r3Parms.x = 0) so clearAir / debug flips do not churn the texture or rebuild binding sets
		return false;
	}
	if( !m_SliceMask || ( int )m_SliceMask->getDesc().width != gridWidth || ( int )m_SliceMask->getDesc().height != gridHeight )
	{
		nvrhi::TextureDesc maskDesc;
		maskDesc.dimension = nvrhi::TextureDimension::Texture2D;
		maskDesc.width = gridWidth;
		maskDesc.height = gridHeight;
		maskDesc.mipLevels = 1;
		maskDesc.format = nvrhi::Format::RGBA32_UINT;
		maskDesc.isUAV = true;
		maskDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		maskDesc.keepInitialState = true;
		maskDesc.debugName = "Fog/SliceMask";
		m_SliceMask = m_Device->createTexture( maskDesc );
		m_SliceMaskSet = nullptr;
		memset( m_SliceMaskSetKey, 0, sizeof( m_SliceMaskSetKey ) );
		InvalidateInjectSets();
		if( m_Integrated != nullptr )
		{
			RebuildSliceMaskSets();
		}
	}
	return m_SliceMask != nullptr;
}

bool VolumetricFogPass::CheckInjectSet( nvrhi::ITexture* const lgTex[4], nvrhi::IBuffer* lfRowsBuf, nvrhi::ITexture* lfAtlasTex, int lfSlot )
{
	if( !m_DummySliceMask || !m_DummyTex2D || !m_DummyStructBuf || !m_DummyTex3D )
	{
		return false;
	}
	const int slot = ( lfSlot != 0 ) ? 1 : 0;
	nvrhi::IBuffer* resolvedRows = ( lfRowsBuf != NULL ) ? lfRowsBuf : m_DummyStructBuf.Get();
	nvrhi::ITexture* resolvedAtlas = ( lfAtlasTex != NULL ) ? lfAtlasTex : m_DummyTex3D.Get();
	nvrhi::ITexture* shadowAtlas = ( nvrhi::ITexture* )globalImages->shadowAtlasImage->GetTextureID();
	nvrhi::ITexture* shadowCacheAtlas = R_ShadowCacheAtlasTexture();
	nvrhi::ITexture* lg0 = ( lgTex != NULL && lgTex[0] != NULL ) ? lgTex[0] : m_DummyTex2D.Get();
	nvrhi::ITexture* lg1 = ( lgTex != NULL && lgTex[1] != NULL ) ? lgTex[1] : m_DummyTex2D.Get();
	nvrhi::ITexture* lg2 = ( lgTex != NULL && lgTex[2] != NULL ) ? lgTex[2] : m_DummyTex2D.Get();
	nvrhi::ITexture* lg3 = ( lgTex != NULL && lgTex[3] != NULL ) ? lgTex[3] : m_DummyTex2D.Get();
	nvrhi::IResource* key[17] =
	{
		backEnd.recordLightsBuffer.Get(), backEnd.shadowRowsBuffer.Get(), backEnd.zBinsBuffer.Get(), backEnd.tileBitsBuffer.Get(),
		R_ForwardDefaultLightImage( 0 ), R_ForwardDefaultLightImage( 1 ), R_ForwardDefaultLightImage( 2 ), shadowAtlas,
		backEnd.vanishedPrevBuffer.Get(), shadowCacheAtlas, SliceMaskTexture(),		// WP-R3: the mask, so the set rebinds t16 when it is first made
		lg0, lg1, lg2, lg3,
		resolvedRows, resolvedAtlas
	};
	for( int i = 0; i < 17; i++ )
	{
		if( key[i] == NULL )
		{
			return false;
		}
	}
	if( m_InjectSetCache[slot] && memcmp( key, m_InjectSetKey[slot], sizeof( key ) ) == 0 )
	{
		m_Inject.bindingSet = m_InjectSetCache[slot];
		m_InjectGlowSet = m_InjectGlowSetCache[slot];
		return true;
	}

	nvrhi::BindingSetDesc injectDesc;
	injectDesc.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
		nvrhi::BindingSetItem::Texture_UAV( 0, m_Injected ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, backEnd.recordLightsBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, backEnd.shadowRowsBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, backEnd.zBinsBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, backEnd.tileBitsBuffer ),
		nvrhi::BindingSetItem::Texture_SRV( 4, R_ForwardDefaultLightImage( 0 ) ),
		nvrhi::BindingSetItem::Texture_SRV( 5, R_ForwardDefaultLightImage( 1 ) ),
		nvrhi::BindingSetItem::Texture_SRV( 6, R_ForwardDefaultLightImage( 2 ) ),
		nvrhi::BindingSetItem::Texture_SRV( 7, shadowAtlas ),
		nvrhi::BindingSetItem::Sampler( 0, commonRenderPasses->m_LinearBorderSampler ),
		nvrhi::BindingSetItem::Sampler( 1, commonRenderPasses->m_LinearClampCompareSampler ),
		nvrhi::BindingSetItem::Texture_UAV( 1, m_State ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 8, m_PrevRecords ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 9, backEnd.vanishedPrevBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 10, m_MovedRecords ),
		nvrhi::BindingSetItem::Texture_SRV( 11, m_Columns ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 12, m_CasterBounds ),
		nvrhi::BindingSetItem::Texture_SRV( 13, m_Media ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 14, m_MediaMoved ),
		nvrhi::BindingSetItem::Texture_SRV( 15, shadowCacheAtlas ),
		nvrhi::BindingSetItem::Texture_SRV( 16, SliceMaskTexture() ),	// WP-R3: the slice mask, or the dummy when off
		nvrhi::BindingSetItem::Texture_SRV( 25, lg0 ),
		nvrhi::BindingSetItem::Texture_SRV( 26, lg1 ),
		nvrhi::BindingSetItem::Texture_SRV( 27, lg2 ),
		nvrhi::BindingSetItem::Texture_SRV( 28, lg3 ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 29, resolvedRows ),
		nvrhi::BindingSetItem::Texture_SRV( 30, resolvedAtlas ),
		nvrhi::BindingSetItem::Sampler( 2, commonRenderPasses->m_LinearClampSampler )
	};
	m_InjectSetCache[slot] = m_Device->createBindingSet( injectDesc, m_Inject.layout );
	m_Inject.bindingSet = m_InjectSetCache[slot];
	memcpy( m_InjectSetKey[slot], key, sizeof( key ) );
	// ---- TRACK M ( WP-M1b ): the span forms' sets follow the inject's ----
	m_Layers.MakeInjectSets( slot, injectDesc, m_Media, !m_GlowDead && m_NoGlow, nvrhi::BindingSetItem::Texture_UAV( 2, m_NoGlow ) );
	// ---- TRACK M end ----
	// WP-J21: the glow forms' set, the same and the never-glowing volume
	m_InjectGlowSetCache[slot] = nullptr;
	if( !m_GlowDead && m_NoGlow )
	{
		injectDesc.bindings.push_back( nvrhi::BindingSetItem::Texture_UAV( 2, m_NoGlow ) );
		m_InjectGlowSetCache[slot] = m_Device->createBindingSet( injectDesc, m_InjectGlowLayout );
	}
	m_InjectGlowSet = m_InjectGlowSetCache[slot];
	return m_Inject.bindingSet != nullptr;
}

/*
========================
VolumetricFogPass::CheckVolumes

Makes the three volumes and the binding sets of the resolve and the integrate for a grid ( the inject's set is
CheckInjectSet's, which finds none after this and makes it ), when the pass has none or the grid changed
( the render size's grid: a grid cvar changed ). In every frame the kernels write every froxel the lookup's
filter can fetch ( Render: the view's grid and one column and row more ), so a new volume is not cleared.
Returns false when there is no grid to fill or the volumes could not be made: the view then stays unfogged, and
the same grid is not tried again.
========================
*/
bool VolumetricFogPass::CheckVolumes( int gridWidth, int gridHeight, int gridSlices )
{
	if( gridWidth < 1 || gridHeight < 1 || gridSlices < 1 )
	{
		return false;
	}
	if( gridWidth == m_GridWidth && gridHeight == m_GridHeight && gridSlices == m_GridSlices )
	{
		return m_Integrated != nullptr;		// this grid's volumes exist, or the device could not make them
	}
	// the grid changed: the old volumes go, and the fog set binds the dummy until this view's apply
	ReleaseVolume();

	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture3D;
	desc.width = gridWidth;
	desc.height = gridHeight;
	desc.depth = gridSlices;
	desc.mipLevels = 1;
	desc.format = nvrhi::Format::RGBA16_FLOAT;
	desc.isUAV = true;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;

	desc.debugName = "Fog/Injected";
	m_Injected = m_Device->createTexture( desc );
	desc.debugName = "Fog/Resolved0";
	m_Resolved[0] = m_Device->createTexture( desc );
	desc.debugName = "Fog/Resolved1";
	m_Resolved[1] = m_Device->createTexture( desc );
	desc.debugName = "Fog/State";
	m_State = m_Device->createTexture( desc );
	desc.debugName = "Fog/Integrated";
	m_Integrated = m_Device->createTexture( desc );
	// V4: the media pass's sum ( 8 bytes a froxel, like the others ), and the skip's two marks, one byte a froxel each ( row 93 ):
	// R8_UNORM's linear filtering is required on every device, R32_FLOAT's is not ( review O2-9 ), and the validation layer
	// accepts the storage ( RUN v4-2026-11-20, the break x_v4r8; consultant CN1-1 had read the feature table wrong )
	desc.debugName = "Fog/Media";
	m_Media = m_Device->createTexture( desc );
	desc.format = nvrhi::Format::R8_UNORM;
	desc.debugName = "Fog/Mark0";
	m_Mark[0] = m_Device->createTexture( desc );
	desc.debugName = "Fog/Mark1";
	m_Mark[1] = m_Device->createTexture( desc );
	m_HistoryValid = false;					// the new volumes hold no fog yet
	m_PrevWarpParms.Zero();
	memset( m_PrevWarpSeg, 0, sizeof( m_PrevWarpSeg ) );
	m_PrevClusterCount = 0;
	// V3: the columns' farthest surfaces (.r), wide reflection reach (.g), and tight primary reach (.b)
	nvrhi::TextureDesc columnsDesc;
	columnsDesc.dimension = nvrhi::TextureDimension::Texture2D;
	columnsDesc.width = gridWidth;
	columnsDesc.height = gridHeight;
	columnsDesc.format = nvrhi::Format::RGBA32_FLOAT;
	columnsDesc.isUAV = true;
	columnsDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	columnsDesc.keepInitialState = true;
	columnsDesc.debugName = "Fog/Columns";
	m_Columns = m_Device->createTexture( columnsDesc );
	columnsDesc.debugName = "Fog/ColumnsTmp";
	m_ColumnsTmp = m_Device->createTexture( columnsDesc );
	if( !m_Injected || !m_Resolved[0] || !m_Resolved[1] || !m_State || !m_Integrated || !m_Columns || !m_ColumnsTmp || !m_Media || !m_Mark[0] || !m_Mark[1] )
	{
		// The device could not make a volume ( out of memory ): no fog. The kernels' sets let the old volumes go, and
		// the grid is kept, so that it is not tried again in every view
		m_Injected = nullptr;
		m_Resolved[0] = nullptr;
		m_Resolved[1] = nullptr;
		m_State = nullptr;
		m_Integrated = nullptr;
		m_Columns = nullptr;
		m_ColumnsTmp = nullptr;
		m_Media = nullptr;
		m_Mark[0] = nullptr;
		m_Mark[1] = nullptr;
		m_MediaKernel.bindingSet = nullptr;
		InvalidateInjectSets();
		for( int i = 0; i < 2; i++ )
		{
			m_ResolveSets[i] = nullptr;
			m_IntegrateSets[i] = nullptr;
		}
		m_GridWidth = gridWidth;
		m_GridHeight = gridHeight;
		m_GridSlices = gridSlices;
		idLib::Warning( "VolumetricFogPass: the device could not make the fog's volumes of %d x %d x %d froxels, no fog until the grid changes", gridWidth, gridHeight, gridSlices );
		return false;
	}

	InvalidateInjectSets();			// it named the old injected volume

	// ---- WP-J21: the fog's glow volumes and the integrate's glow sets; without them the fog gives no glow, and has its fog ----
	m_NoGlow = nullptr;
	m_NoGlowIntegrated = nullptr;
	m_InjectGlowSet = nullptr;
	m_IntegrateGlowSets[0] = nullptr;
	m_IntegrateGlowSets[1] = nullptr;
	if( !m_GlowDead )
	{
		nvrhi::TextureDesc glowDesc = m_Integrated->getDesc();
		glowDesc.format = nvrhi::Format::R32_FLOAT;
		glowDesc.isUAV = true;
		glowDesc.isRenderTarget = false;
		glowDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		glowDesc.keepInitialState = true;
		glowDesc.debugName = "Fog/NoGlow";
		m_NoGlow = m_Device->createTexture( glowDesc );
		glowDesc.debugName = "Fog/NoGlowIntegrated";
		m_NoGlowIntegrated = m_Device->createTexture( glowDesc );
		if( m_NoGlow && m_NoGlowIntegrated )
		{
			m_NoGlowFresh = true;
		}
		else
		{
			m_NoGlow = nullptr;
			m_NoGlowIntegrated = nullptr;
		}
	}
	// ---- END WP-J21 ----

	// V3: a set of each kernel for each turn of the two resolved volumes: in turn i the resolve writes m_Resolved[ i ]
	// from the other one, and the integrate reads m_Resolved[ i ] ( WP-R3: shared with CheckSliceMask )
	RebuildSliceMaskSets();

	// V4: the media pass's set: the media list, the columns and the media volume, all the pass's own
	nvrhi::BindingSetDesc mediaSetDesc;
	mediaSetDesc.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 0, m_MediaList ),
		nvrhi::BindingSetItem::Texture_SRV( 1, m_Columns ),
		nvrhi::BindingSetItem::Texture_UAV( 0, m_Media )
	};
	m_MediaKernel.bindingSet = m_Device->createBindingSet( mediaSetDesc, m_MediaKernel.layout );
	m_ProbeWait = 0;						// a probe under way was of the old volume

	m_GridWidth = gridWidth;
	m_GridHeight = gridHeight;
	m_GridSlices = gridSlices;
	return true;
}

/*
========================
VolumetricFogPass::DrawSkyMask

Marks the pixels of the fog view that show a sky surface ( a material of sort SS_PORTAL_SKY: it writes depth, so by
its depth the sky would stand as near as the brush that carries it ). The apply fogs a marked pixel as infinitely
far ( D52 ). Called right behind the depth prepass: the sky surfaces are drawn once more with the engine's colour
program, depth test EQUAL and no depth write, into a mask that shares the view's depth image, so a mark stands
exactly where the prepass left a sky surface visible. It opens no main block; the caller resets the graphics
state cache behind it.
========================
*/
void VolumetricFogPass::ClearSkyMask()
{
	m_SkyMask = NULL;
	m_SkyMaskMsaa = NULL;
	m_SkyMaskView = NULL;
}

bool VolumetricFogPass::ResolveSkyMaskFromMsaa( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::ITexture* mask, nvrhi::ITexture* maskMsaa, int sampleCount )
{
	if( mask == NULL || maskMsaa == NULL || !m_ApplyVS || !m_SkyMaskResolveLayout )
	{
		return false;
	}
	const int c = ( sampleCount >= 8 ) ? 2 : ( sampleCount >= 4 ) ? 1 : 0;
	if( !m_SkyMaskResolvePS[c] )
	{
		return false;
	}
	if( !m_SkyMaskResolveTarget || m_SkyMaskResolveColor != mask )
	{
		m_SkyMaskResolveTarget = m_Device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( mask ) );
		m_SkyMaskResolveColor = mask;
		for( int i = 0; i < 3; i++ )
		{
			m_SkyMaskResolvePipelines[i] = nullptr;
		}
	}
	if( !m_SkyMaskResolveTarget )
	{
		return false;
	}
	if( !m_SkyMaskResolvePipelines[c] )
	{
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.bindingLayouts = { m_SkyMaskResolveLayout };
		psoDesc.VS = m_ApplyVS;
		psoDesc.PS = m_SkyMaskResolvePS[c];
		psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.rasterState.enableScissor();
		psoDesc.renderState.depthStencilState.depthTestEnable = false;
		psoDesc.renderState.depthStencilState.depthWriteEnable = false;
		psoDesc.renderState.depthStencilState.stencilEnable = false;
		m_SkyMaskResolvePipelines[c] = m_Device->createGraphicsPipeline( psoDesc, m_SkyMaskResolveTarget );
	}
	if( !m_SkyMaskResolvePipelines[c] )
	{
		return false;
	}

	nvrhi::BindingSetDesc setDesc;
	setDesc.bindings =
	{
		nvrhi::BindingSetItem::Texture_SRV( 0, maskMsaa )
	};
	nvrhi::BindingSetHandle bindingSet = backEnd.bindingCache.GetOrCreateBindingSet( setDesc, m_SkyMaskResolveLayout );
	if( !bindingSet )
	{
		return false;
	}

	const nvrhi::TextureDesc& maskDesc = mask->getDesc();
	const bool fullView = ( viewDef->viewport.x1 == 0 && viewDef->viewport.y1 == 0
							&& ( viewDef->viewport.x2 + 1 ) == ( int )maskDesc.width
							&& ( viewDef->viewport.y2 + 1 ) == ( int )maskDesc.height );
	if( !fullView && !m_SkyMaskEmpty )
	{
		commandList->clearTextureFloat( mask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_SkyMaskEmpty = true;
	}

	const nvrhi::Viewport viewport( ( float )viewDef->viewport.x1, ( float )( viewDef->viewport.x2 + 1 ),
									( float )viewDef->viewport.y1, ( float )( viewDef->viewport.y2 + 1 ), 0.0f, 1.0f );
	nvrhi::GraphicsState state;
	state.indexBuffer = {};
	state.pipeline = m_SkyMaskResolvePipelines[c];
	state.framebuffer = m_SkyMaskResolveTarget;
	state.bindings = { bindingSet };
	state.viewport.addViewport( viewport );
	state.viewport.addScissorRect( nvrhi::Rect( viewport ) );
	commandList->setGraphicsState( state );

	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 3;
	commandList->draw( args );
	backEnd.ResetGraphicsStateCache();
	if( backEnd.concurrencyStats )
	{
		backEnd.pc.passDraws[backEnd.currentPass]++;
	}
	m_SkyMaskEmpty = false;
	return true;
}

void VolumetricFogPass::DrawSkyMask( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, bool msaaDepthResolved )
{
	ZonesRead();				// V6: once a frame, before any zone of the frame begins
	ClearSkyMask();

	if( !FroxelHasMedium( viewDef ) )
	{
		return;					// clear air: the pass does nothing in this view
	}

	nvrhi::ITexture* depth = globalImages->currentDepthImage->GetTextureHandle().Get();
	if( depth == NULL )
	{
		return;
	}

	// The target is an engine framebuffer, because the engine's draw path keys its pipelines by one. The engine
	// deletes every framebuffer on a resize, behind ClearCaches, so no pointer to it is kept past this call; a pass
	// made later ( a map load, the cvar ) finds and takes over the one an earlier pass made
	const nvrhi::TextureDesc& depthDesc = depth->getDesc();
	Framebuffer* target = Framebuffer::Find( FROXEL_SKYMASK_TARGET );
	if( target == NULL )
	{
		nvrhi::TextureDesc desc;
		desc.width = depthDesc.width;
		desc.height = depthDesc.height;
		desc.format = nvrhi::Format::R8_UNORM;
		desc.isRenderTarget = true;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.debugName = "Fog/SkyMask";
		nvrhi::TextureHandle mask = m_Device->createTexture( desc );

		target = new Framebuffer( FROXEL_SKYMASK_TARGET, nvrhi::FramebufferDesc().addColorAttachment( mask ).setDepthAttachment( depth ) );
		m_SkyMaskEmpty = false;				// a new texture holds anything
	}
	const nvrhi::FramebufferDesc& targetDesc = target->GetApiObject()->getDesc();
	if( targetDesc.depthAttachment.texture != depth )
	{
		// Made for another depth image: no mask, and the apply then leaves the view unfogged. The engine re-makes
		// the depth image only where it deletes every framebuffer too ( Framebuffer::ResizeFramebuffers ), so this
		// is the fault of a later change: say so, once
		static bool warned = false;
		if( !warned )
		{
			warned = true;
			idLib::Warning( "VolumetricFogPass: the framebuffer %s belongs to another depth image, the view gets no fog", FROXEL_SKYMASK_TARGET );
		}
		return;
	}
	nvrhi::ITexture* mask = targetDesc.colorAttachments[0].texture;

	ZoneBegin( commandList, FOG_ZONE_SKY );		// V6: the clear and the draws

	int firstSkySurf = -1;
	for( int i = 0; i < viewDef->numDrawSurfs; i++ )
	{
		const drawSurf_t* surf = viewDef->drawSurfs[i];
		const idMaterial* material = surf->material;
		if( material != NULL && material->GetSort() == SS_PORTAL_SKY && material->Coverage() != MC_TRANSLUCENT )
		{
			firstSkySurf = i;
			break;
		}
	}

	Framebuffer* previous = backEnd.currentFrameBuffer;
	auto emitSkySurfs = [&]( Framebuffer* fb, int startIdx, bool& emptyFlag ) -> bool
	{
		bool drawn = false;
		for( int i = startIdx; i < viewDef->numDrawSurfs; i++ )
		{
			const drawSurf_t* surf = viewDef->drawSurfs[i];
			const idMaterial* material = surf->material;
			if( material == NULL || material->GetSort() != SS_PORTAL_SKY || material->Coverage() == MC_TRANSLUCENT )
			{
				continue;			// not a sky surface, or one that left no depth
			}
			if( !drawn )
			{
				fb->Bind();
				backEnd.GL_State( GLS_DEPTHMASK | GLS_DEPTHFUNC_EQUAL );
				backEnd.GL_Color( 1.0f, 1.0f, 1.0f, 1.0f );
				backEnd.currentSpace = NULL;
				drawn = true;
				emptyFlag = false;
			}
			if( surf->space != backEnd.currentSpace )
			{
				RB_SetMVP( surf->space->mvp );
				backEnd.currentSpace = surf->space;
			}
			if( surf->jointCache )
			{
				renderProgManager.BindShader_ColorSkinned();
			}
			else
			{
				renderProgManager.BindShader_Color();
			}
			backEnd.DrawElementsWithCounters( surf );
		}
		return drawn;
	};

	nvrhi::ITexture* msaaDepth = globalFramebuffers.msaaDepth;
	const bool sampleRateOk = ( deviceManager != NULL && deviceManager->GetSampleRateShadingSupported() );
	const bool msaaDepthValid = ( msaaDepth != NULL && sampleRateOk
								  && msaaDepth->getDesc().sampleCount > 1
								  && msaaDepth->getDesc().width == depthDesc.width
								  && msaaDepth->getDesc().height == depthDesc.height );

	auto getOrCreateMsaaTarget = [&]() -> Framebuffer*
	{
		const nvrhi::TextureDesc& msaaDepthDesc = msaaDepth->getDesc();
		idStr msaaName = va( "_fogSkyMaskMsaa_%d", m_SkyMaskMsaaSerial );
		Framebuffer* targetMsaa = Framebuffer::Find( msaaName.c_str() );
		if( targetMsaa != NULL && targetMsaa->GetApiObject()->getDesc().depthAttachment.texture != msaaDepth )
		{
			m_SkyMaskMsaaSerial++;
			msaaName = va( "_fogSkyMaskMsaa_%d", m_SkyMaskMsaaSerial );
			targetMsaa = Framebuffer::Find( msaaName.c_str() );
			m_SkyMaskMsaaEmpty = false;
		}
		if( targetMsaa == NULL )
		{
			nvrhi::TextureDesc desc;
			desc.width = msaaDepthDesc.width;
			desc.height = msaaDepthDesc.height;
			desc.sampleCount = msaaDepthDesc.sampleCount;
			desc.format = nvrhi::Format::R8_UNORM;
			desc.isRenderTarget = true;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			desc.debugName = "Fog/SkyMaskMsaa";
			nvrhi::TextureHandle maskMsaaTex = m_Device->createTexture( desc );
			if( maskMsaaTex )
			{
				targetMsaa = new Framebuffer( msaaName.c_str(), nvrhi::FramebufferDesc().addColorAttachment( maskMsaaTex ).setDepthAttachment( msaaDepth ) );
				m_SkyMaskMsaaEmpty = false;
			}
		}
		return targetMsaa;
	};

	bool restoreNeeded = false;
	if( firstSkySurf < 0 )
	{
		if( !m_SkyMaskEmpty )
		{
			commandList->clearTextureFloat( mask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
			m_SkyMaskEmpty = true;
		}
	}
	else
	{
		Framebuffer* targetMsaa = msaaDepthValid ? getOrCreateMsaaTarget() : NULL;
		if( msaaDepthResolved && targetMsaa != NULL )
		{
			// Track B.1a: _currentDepth was resolved from _msaaDepth (conservative min, not pixel-center EQUAL),
			// so draw _fogSkyMaskMsaa against exact _msaaDepth first and resolve 1x _fogSkyMask from it.
			nvrhi::ITexture* maskMsaa = targetMsaa->GetApiObject()->getDesc().colorAttachments[0].texture;
			if( !m_SkyMaskMsaaEmpty )
			{
				commandList->clearTextureFloat( maskMsaa, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
				m_SkyMaskMsaaEmpty = true;
			}
			if( emitSkySurfs( targetMsaa, firstSkySurf, m_SkyMaskMsaaEmpty ) )
			{
				m_SkyMaskMsaa = maskMsaa;
				restoreNeeded = true;
			}
			if( !ResolveSkyMaskFromMsaa( commandList, viewDef, mask, maskMsaa, msaaDepth->getDesc().sampleCount ) )
			{
				static bool s_warnedSkyResolve = false;
				if( !s_warnedSkyResolve )
				{
					s_warnedSkyResolve = true;
					idLib::Warning( "VolumetricFogPass: MSAA sky mask resolve unavailable; leaving 1x sky mask empty under resolved depth" );
				}
				if( !m_SkyMaskEmpty )
				{
					commandList->clearTextureFloat( mask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
					m_SkyMaskEmpty = true;
				}
			}
		}
		else
		{
			// cleared only when it holds marks, or when this pass does not know what it holds ( a mask taken over )
			if( !m_SkyMaskEmpty )
			{
				commandList->clearTextureFloat( mask, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
				m_SkyMaskEmpty = true;
			}
			const bool bound = emitSkySurfs( target, firstSkySurf, m_SkyMaskEmpty );
			restoreNeeded = bound;
			if( bound && targetMsaa != NULL )
			{
				nvrhi::ITexture* maskMsaa = targetMsaa->GetApiObject()->getDesc().colorAttachments[0].texture;
				if( !m_SkyMaskMsaaEmpty )
				{
					commandList->clearTextureFloat( maskMsaa, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
					m_SkyMaskMsaaEmpty = true;
				}
				if( emitSkySurfs( targetMsaa, firstSkySurf, m_SkyMaskMsaaEmpty ) )
				{
					m_SkyMaskMsaa = maskMsaa;
					restoreNeeded = true;
				}
			}
		}
	}

	if( restoreNeeded && previous != NULL )
	{
		previous->Bind();
	}
	ZoneEnd( commandList, FOG_ZONE_SKY );

	m_SkyMask = mask;
	m_SkyMaskView = viewDef;
}

/*
========================
VolumetricFogPass::Render

The three kernels of the fog view, in the backend's MRB_VOLUMETRICS block. The medium is the same everywhere
( the global fog ); the inject lights it with the view's ambient light and its light records ( V2 ), or with the
furnace radiance alone; the resolve copies.
========================
*/
void VolumetricFogPass::Render( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	RunIdleBookkeeping( viewDef );

	if( !FroxelHasMedium( viewDef ) || m_SkyMaskView != viewDef || m_SkyMask == NULL )
	{
		return;
	}

	// The global fog: sigma_t from its distance, sigma_s from the albedo, the in-scatter per unit from the furnace.
	// What goes into the half-float volumes stays finite ( FROXEL_STORE_MAX ): a distance above 0 counts as at least
	// FROXEL_MIN_FOG_DISTANCE, and the in-scatter of a furnace too bright for the store is cut
	const float fogDistance = FroxelGlobalFogDistance();		// TRACK M ( WP-B1 ): 0 where the layered-field fog holds
	const float sigmaT = ( fogDistance > 0.0f ) ? FROXEL_OPACITY_AT_D / Max( fogDistance, FROXEL_MIN_FOG_DISTANCE ) : 0.0f;
	const float sigmaS = sigmaT * idMath::ClampFloat( 0.0f, 1.0f, r_volumetricFogAlbedo.GetFloat() );
	const float source = Min( sigmaS * Max( 0.0f, r_volumetricFogFurnace.GetFloat() ), FROXEL_STORE_MAX / FROXEL_STORE_SCALE );

	// V2: the fog is lit by the view's ambient light and its light records, unless the furnace is on: a furnace
	// radiance above 0 means the uniform test medium lit by nothing else, whose closed form the probe prints. The
	// records are the frontend's, built for this view while r_volumetricFog is on ( R_NumberRecordLights ) and
	// uploaded by the backend right before this pass ( R_BuildShadowRows ). A view that was built before the cvar
	// went up has none, and its fog is lit by the ambient alone; air that scatters nothing ( an albedo of 0, or a
	// debug view in clear air ) reads none
	const bool furnace = r_volumetricFogFurnace.GetFloat() > 0.0f;
	const lightListView_t* llv = viewDef->lightListView;
	// V4: the fog lights are taken as media on V4's path ( r_volumetricFogLights ), never under the furnace. V5: only where the
	// view holds a fog light the frontend's verdict left on ( row 170 a: a view without one runs V3's path and pays nothing )
	const bool takeFogLights = !furnace && FroxelViewHasFogLight( viewDef );
	// V4: the lights only where something scatters them ( review O1-2 ): the global fog, a medium of the media pass, a fog light
	// with an albedo above 0
	const bool takeLights = sigmaS > 0.0f || FroxelMediaScatter() || ( takeFogLights && viewDef->recordLights != NULL
							  && R_FogLightsScatter( viewDef->recordLights, Min( viewDef->numRecordLights, MAX_RECORD_LIGHTS ) ) );
	const int numRecords = ( !furnace && ( sigmaS > 0.0f || FroxelMediaScatter() || takeFogLights ) && llv != NULL && viewDef->recordLights != NULL ) ? viewDef->numRecordLights : 0;
	const int cullMode = idMath::ClampInt( 0, 2, r_volumetricFogCull.GetInteger() );
	const float anisotropy = idMath::ClampFloat( -0.9f, 0.9f, r_volumetricFogAnisotropy.GetFloat() );

	// The volumes are sized by the render size, which is the sky mask's, not by the view: a view that changes its
	// size ( the engine's dynamic resolution ) fills a part of them and nothing is made again. A grid of more than
	// FROXEL_MAX_CELLS froxels gets wider columns
	const nvrhi::TextureDesc& renderDesc = m_SkyMask->getDesc();
	// V5: a quality level sets both; -1 the two cvars
	static const int qualityColumnPixels[3] = { 16, 12, 8 };
	static const int qualitySlices[3] = { 48, 64, 96 };
	const int quality = idMath::ClampInt( -1, 2, r_volumetricFogQuality.GetInteger() );
	const int gridSlices = ( quality >= 0 ) ? qualitySlices[ quality ] : idMath::ClampInt( 8, 256, r_volumetricFogSlices.GetInteger() );
	const int wantedColumnPixels = ( quality >= 0 ) ? qualityColumnPixels[ quality ] : idMath::ClampInt( 4, 64, r_volumetricFogColumnPixels.GetInteger() );
	int columnPixels = wantedColumnPixels;
	// ---- TRACK J ( WP-J32 ): in a scaled view the columns keep their size on the screen: chosen, cap and all, for the
	// window's size ( the images' size at factor 1 ), then times the view's factor, rounded up so the grid is never more
	// columns than the window's; 12 window pixels are 18 render pixels at 1.5 and the grid is factor 1's ( 2.5 ) ----
	const int fogQuarters = R_ViewSupersampleQuarters( viewDef );
	const int capWidth = ( fogQuarters > 4 ) ? renderSystem->GetWidth() : ( int )renderDesc.width;
	const int capHeight = ( fogQuarters > 4 ) ? renderSystem->GetHeight() : ( int )renderDesc.height;
	// ---- END TRACK J ----
	while( columnPixels < 64 && ( ( capWidth + columnPixels - 1 ) / columnPixels ) * ( ( capHeight + columnPixels - 1 ) / columnPixels ) * gridSlices > FROXEL_MAX_CELLS )
	{
		columnPixels += 1;		// V5e ( review O2-3 ): a pixel at a time: a finer level never has fewer froxels than a lower one ( F1-4 )
	}
	if( columnPixels != wantedColumnPixels )
	{
		static bool warned = false;
		if( !warned )
		{
			warned = true;
			idLib::Warning( "VolumetricFogPass: %s %d with %d slices is more than %d froxels at this render size, the columns are %d pixels", ( quality >= 0 ) ? "r_volumetricFogQuality's columns" : "r_volumetricFogColumnPixels", wantedColumnPixels, gridSlices, FROXEL_MAX_CELLS, columnPixels );
		}
	}
	// ---- TRACK J ( WP-J32 ): the window's columns times the factor ----
	if( fogQuarters > 4 )
	{
		columnPixels = ( columnPixels * fogQuarters + 3 ) >> 2;
	}
	// ---- END TRACK J ----
	if( !CheckVolumes( ( ( int )renderDesc.width + columnPixels - 1 ) / columnPixels, ( ( int )renderDesc.height + columnPixels - 1 ) / columnPixels, gridSlices ) )
	{
		m_Layers.BillowMapRequestNotRun( "the fog's volumes could not be made" );		// lane L B2 ( the fix review, Carbon 4 )
		return;
	}
	m_ColumnPixels = columnPixels;
	const float farEnd = idMath::ClampFloat( 64.0f, 65536.0f, r_volumetricFogFar.GetFloat() );
	m_SliceStep = idMath::Log( 1.0f + farEnd / FROXEL_SLICE_BIAS ) / gridSlices;

	// the view's grid: the part of the volumes this view's kernels fill and its lookup reads
	const int viewWidth = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	const int viewHeight = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;
	const int gridWidth = Min( ( viewWidth + columnPixels - 1 ) / columnPixels, m_GridWidth );
	const int gridHeight = Min( ( viewHeight + columnPixels - 1 ) / columnPixels, m_GridHeight );
	m_ViewGridWidth = gridWidth;
	m_ViewGridHeight = gridHeight;
	R_SupersampleNoteFog( viewDef, columnPixels, gridWidth, gridHeight, gridSlices );		// TRACK J ( WP-J32 ): supersampleInfo
	// The kernels fill one column and one row more, where the volumes have them: at the view's last column and row
	// the lookup's filter also fetches the next froxel, at weight 0, and a froxel that nothing wrote may hold anything
	const int fillWidth = Min( gridWidth + 1, m_GridWidth );
	const int fillHeight = Min( gridHeight + 1, m_GridHeight );

	// the tangents of the view's half angles; these two elements of the projection carry no jitter
	const float tanHalfX = 1.0f / viewDef->projectionMatrix[0 * 4 + 0];
	const float tanHalfY = 1.0f / idMath::Fabs( viewDef->projectionMatrix[1 * 4 + 1] );

	froxelConstants_t constants;
	memset( &constants, 0, sizeof( constants ) );
	constants.gridSize.Set( ( float )fillWidth, ( float )fillHeight, ( float )gridSlices, ( float )numRecords );
	constants.sliceParms.Set( FROXEL_SLICE_BIAS, m_SliceStep, 1.0f / FROXEL_STORE_SCALE, 0.0f );
	// a column's centre in the view's -1..1, times the tangent: how far the ray moves sideways per unit forward
	constants.rayParms.Set( 2.0f * columnPixels / viewWidth * tanHalfX, 2.0f * columnPixels / viewHeight * tanHalfY, tanHalfX, tanHalfY );
	constants.medium.Set( source * FROXEL_STORE_SCALE, source * FROXEL_STORE_SCALE, source * FROXEL_STORE_SCALE, sigmaT * FROXEL_STORE_SCALE );

	// The inject's lanes ( V2 ). The view frame, in the frame of the light records ( relative to the view's render
	// origin ): a froxel's sample is the eye + depth * ( forward + x * right - y * up ). id's view axis is forward,
	// left, up. The integers travel as float values, each far below 2^24
	const idVec3 eye = R_RelativeEye( viewDef );
	const idMat3& axis = viewDef->renderView.viewaxis;
	constants.viewOrigin.Set( eye.x, eye.y, eye.z, sigmaS * FROXEL_STORE_SCALE );
	constants.viewForward.Set( axis[0].x, axis[0].y, axis[0].z, anisotropy );
	constants.viewRight.Set( -axis[1].x, -axis[1].y, -axis[1].z, ( float )cullMode );
	constants.viewUp.Set( axis[2].x, axis[2].y, axis[2].z, FROXEL_STORE_MAX );
	// The shadows ( V3 ): the legacy pass's two depth bias scales ( a parallel light's, every other light's ), and a
	// parallel light's cascades: the frontend gives every parallel light the same count of rows, the view's splits
	float parallelRows = 0.0f;
	for( int r = 0; r < numRecords; r++ )
	{
		if( ( viewDef->recordLights[r].flags & RLF_PARALLEL ) != 0 && llv->rowsOfRecord[r] > 0 )
		{
			parallelRows = ( float )llv->rowsOfRecord[r];
			break;
		}
	}
	constants.shadowParms.Set( r_shadowMapSunDepthBiasScale.GetFloat(), r_shadowMapRegularDepthBiasScale.GetFloat(), parallelRows, r_volumetricFogShadows.GetBool() ? 1.0f : 0.0f );
	int numTakeable = 0;
	if( numRecords > 0 )
	{
		const lightListTables_t& t = llv->tables;
		constants.tileParms.Set( ( float )t.parms.tileSize, ( float )t.tilesX, ( float )t.tilesY, ( float )t.wordsPerTile );
		constants.binParms.Set( t.binScale, ( float )t.parms.numBins, ( float )columnPixels, t.parms.zNear );
		// The take mask: a bit per record whose light the fog can take at all ( R_FogCanTakeRecord,
		// renderer/VolumetricFog.h: not a fog light ( V4: a fog light where the inject takes them, R_FogCanTakeFogLight ),
		// not one switched off for the fog or of another spectrum, and
		// ambient, flagged, or with shadow rows ). The kernel reads no record without a bit. Whether a light WITH
		// rows is taken is the row's to say, per sample ( FroxelRecordLight )
		compile_time_assert( sizeof( constants.takeMask ) * 8 >= MAX_RECORD_LIGHTS );
		const int maskRecords = Min( numRecords, MAX_RECORD_LIGHTS );
		for( int r = 0; r < maskRecords; r++ )
		{
			const recordLight_t& rec = viewDef->recordLights[r];
			// V4: a fog light in the sun's slot ( record 0: the world's sun is its largest parallel light, a fog light too ) gets
			// no bit: the inject's sun path would add it as a light ( review QR3-1 )
			if( ( takeLights && R_FogCanTakeRecord( rec, rec.shadowRow >= 0 ) ) || ( takeFogLights && r > 0 && R_FogCanTakeFogLight( rec ) ) )
			{
				constants.takeMask[r >> 5] |= 1u << ( r & 31 );
				numTakeable++;
			}
		}
	}
	// The ambient light: the view's blended SH holds the radiance around the view ( viewDef_t::shIrradiance; the
	// surfaces' ambient is its cosine convolution over pi, times r_lightScale and r_forceAmbient: the ambient pass's
	// diffuse modifier and its rpAmbientColor ). The air scatters toward the camera the radiance from every direction
	// weighted by the phase function, which is a convolution too: band l of the SH times g^l. Scaled as the
	// surfaces' ambient is, so that fog in shadow matches a wall in shadow. An SH of two bands rings under a sharp
	// kernel: past a g of about 0.55 a probe with one bright side would give a dark ring and a bright lobe behind it
	// that no wall shows, so the ambient's bands take a g of at most 0.5 either way
	if( !furnace )
	{
		const float ambientScale = r_lightScale.GetFloat() * r_forceAmbient.GetFloat();
		const float ambientG = idMath::ClampFloat( -0.5f, 0.5f, anisotropy );
		for( int i = 0; i < 9; i++ )
		{
			const float band = ( i == 0 ) ? 1.0f : ( ( i < 4 ) ? ambientG : ambientG * ambientG );
			const idVec4& sh = viewDef->shIrradiance[i];
			constants.ambient[i].Set( sh.x * ambientScale * band, sh.y * ambientScale * band, sh.z * ambientScale * band, 0.0f );
		}
	}
	// V3: the history. It holds last frame's fog where it was made for this view's grid by the last fog view, in the
	// frame right before ( the light lists' frame stamps: lightListView_t::prevFrame names the fog-eligible view before
	// this one ), with no camera cut since ( H10 ). Its view state is the engine's ( H10: the main view's unjittered MVP
	// and render origin of last frame, which the backend replaces after this pass ), not the pass's own, and it must be
	// the history's view's: a main view drawn without the fog's records ( clear air, r_volumetricFogDistance 0, with the
	// forward lists off ) replaces it and leaves the frame stamps as they were
	const float historyWeight = idMath::ClampFloat( 0.0f, 0.98f, r_volumetricFogHistoryWeight.GetFloat() );
	// V4: a flip of r_volumetricFogMedia cuts the history too: the two paths mark the skipped froxels in two ways
	// ( review O2-2: only where the view has a medium besides the global fog, or takes fog lights: a map with the global fog
	// alone runs V3's path and pays nothing for the marks; V5: the fog lights' term follows the view's records, held from the
	// first view that takes a fog light to the next camera cut, below )
	// V5f ( review F1-2 ): the fog lights hold V4's path from the first view that takes one to the next camera cut, so a fog light
	// coming into view or leaving it does not cut the view's history; V4 ran this path on every view with r_volumetricFogLights 1
	if( backEnd.viewHistoryCut || !R_VolumetricFogTakesFogLights() )
	{
		m_FogLightPath = false;
	}
	m_FogLightPath = m_FogLightPath || takeFogLights;
	// ---- TRACK M ( WP-M1b ): placed volumes hold V4's path from the first view that has one to the next camera cut ( their
	// moved boxes reach the inject after the last one left ) ----
	const bool volumePath = r_volumetricFogMedia.GetBool() && ( m_Layers.Held( backEnd.viewHistoryCut ) || FroxelMediaLayers::ViewVolumes( viewDef, true ) > 0 );
	// ---- TRACK M end ----
	const bool mediaPath = r_volumetricFogMedia.GetBool() && ( FroxelHasMediaPass() || m_FogLightPath || volumePath );
	const int historyGrid[9] = { gridWidth, gridHeight, columnPixels, gridSlices, furnace ? 1 : 0, viewWidth, viewHeight, mediaPath ? 1 : 0, r_volumetricFogDepthWarp.GetBool() ? 1 : 0 };
	const int historyEye = ( viewDef->renderView.viewEyeBuffer == 1 ) ? 1 : 0;
	const bool historyValid = m_HistoryValid && historyWeight > 0.0f && !backEnd.viewHistoryCut && llv != NULL && llv->prevFrame != 0
							  && llv->prevFrame == m_HistoryFrame && memcmp( historyGrid, m_HistoryGrid, sizeof( historyGrid ) ) == 0 && m_SliceStep == m_HistorySliceStep
							  && memcmp( &backEnd.prevMVP[ historyEye ], &m_HistoryMVP, sizeof( m_HistoryMVP ) ) == 0
							  && memcmp( &backEnd.prevRenderOrigin[ historyEye ], &m_HistoryOrigin, sizeof( m_HistoryOrigin ) ) == 0;
	// the jitter: one offset in the froxel a frame, for every froxel, Halton 2, 3 and 5 over 8 fog views, less each
	// axis's mean over the 8, so the history's sample lies at the froxel's centre on average. 8: no longer than the
	// history's window at its weight of 0.9 ( tools/harness/temporal_harness.py runs this sequence )
	idVec3 jitter( 0.0f, 0.0f, 0.0f );
	if( r_volumetricFogJitter.GetBool() && historyValid )			// without a history nothing averages it
	{
		idVec3 mean( 0.0f, 0.0f, 0.0f );
		for( int k = 1; k <= 8; k++ )
		{
			mean += idVec3( FroxelHalton( k, 2 ), FroxelHalton( k, 3 ), FroxelHalton( k, 5 ) );
		}
		mean *= 1.0f / 8.0f;
		const int n = m_JitterIndex % 8 + 1;
		jitter.Set( FroxelHalton( n, 2 ) - mean.x, FroxelHalton( n, 3 ) - mean.y, FroxelHalton( n, 5 ) - mean.z );
	}
	m_JitterIndex++;
	// what the fog takes of each record, and which of its rows have a place in the atlas ( the rows track F made for this
	// view ): a record whose share of its light jumps with no flag of the light's ( the fog takes it or leaves it, a row
	// gains or loses its place ) is clipped in its last volume, as a light that moved. For every record of the view,
	// those the inject reads this frame or not
	static byte fogBits[ MAX_RECORD_LIGHTS ];
	int numRows = 0;
	const shadowRow_t* rows = R_LightListShadowRows( viewDef, numRows );
	const int bitRecords = ( llv != NULL && viewDef->recordLights != NULL ) ? Min( viewDef->numRecordLights, MAX_RECORD_LIGHTS ) : 0;
	for( int r = 0; r < bitRecords; r++ )
	{
		byte bits = ( ( constants.takeMask[r >> 5] & ( 1u << ( r & 31 ) ) ) != 0 ) ? 0x80 : 0;
		const int first = viewDef->recordLights[r].shadowRow;
		const int count = Min( ( int )llv->rowsOfRecord[r], 6 );
		for( int s = 0; s < count; s++ )
		{
			if( first >= 0 && first + s < numRows )
			{
				const float z = rows[first + s].atlasRect.z;
				if( z >= 0.0f || z < -2.5f || z > -0.75f )
				{
					bits |= ( byte )( 1 << s );
				}
			}
		}
		fogBits[r] = bits;
	}
	// the lights that moved, and those whose share jumped, by their index in last frame's records: the inject clips the
	// history in their last volume
	int numMoved = 0;
	if( historyValid )
	{
		static int moved[ MAX_RECORD_LIGHTS ];
		for( int r = 0; r < numRecords; r++ )
		{
			const recordLight_t& rec = viewDef->recordLights[r];
			const int prev = ( int )rec.ids.z;
			const bool jumped = r < bitRecords && prev >= 0 && prev < MAX_RECORD_LIGHTS && fogBits[r] != m_PrevFogBits[prev];
			if( ( ( rec.flags & RLF_MOVED_THIS_FRAME ) != 0 || jumped ) && prev >= 0 && prev < m_PrevNumRecords )
			{
				moved[ numMoved++ ] = prev;
			}
		}
		if( numMoved > 0 )
		{
			commandList->writeBuffer( m_MovedRecords, moved, numMoved * sizeof( int ) );
		}
	}
	// where a caster that changed shadows, by record ( RLF_FOG_CASTERMOVED ), in the relative frame
	// ( froxelView_t::casterBoxes ): the inject clips the history there
	if( historyValid && numRecords > 0 && viewDef->froxelView != NULL && viewDef->froxelView->casterBoxes != NULL )
	{
		commandList->writeBuffer( m_CasterBounds, viewDef->froxelView->casterBoxes, Min( numRecords, MAX_RECORD_LIGHTS ) * 2 * FOG_CASTER_BOXES * sizeof( idVec4 ) );
	}
	constants.sliceParms.w = historyValid ? m_HistoryMedium : 0.0f;
	// one texel of the shadow atlas ( it is square ): the share keeps a lookup one texel inside its row's tile
	nvrhi::ITexture* atlas = ( nvrhi::ITexture* )globalImages->shadowAtlasImage->GetTextureID();
	constants.ambient[0].w = ( atlas != NULL ) ? 1.0f / ( float )atlas->getDesc().width : 0.0f;
	nvrhi::ITexture* cacheAtlas = R_ShadowCacheAtlasTexture();
	constants.ambient[1].w = ( cacheAtlas != NULL ) ? 1.0f / ( float )cacheAtlas->getDesc().width : constants.ambient[0].w;
	const idVec3d originDelta = viewDef->renderOrigin - backEnd.prevRenderOrigin[ historyEye ];
	constants.jitter.Set( jitter.x, jitter.y, jitter.z, historyValid ? 1.0f : 0.0f );
	constants.historyParms.Set( historyWeight, Min( historyWeight, idMath::ClampFloat( 0.0f, 0.98f, r_volumetricFogHistoryClipWeight.GetFloat() ) ), 0.25f,
								( historyValid && llv->vanishedPrev != NULL ) ? ( float )Min( llv->numVanishedPrev, MAX_RECORD_LIGHTS ) : 0.0f );
	// a screen UV to the volume UV of this view's grid ( the grid is the history's when it is valid ): the view's width
	// over the column side over the volume's columns, and so for the rows
	constants.historyGrid.Set( ( float )viewWidth / ( float )( columnPixels * m_GridWidth ), ( float )viewHeight / ( float )( columnPixels * m_GridHeight ),
							   1.0f / ( float )gridSlices, ( float )m_PrevNumRecords );
	constants.prevOrigin.Set( ( float )originDelta.x, ( float )originDelta.y, ( float )originDelta.z, ( float )numMoved );
	const idVec3 prevEyeInCur = m_HistoryEye - originDelta.ToVec3();
	const bool eyeMoved = historyValid && ( constants.viewOrigin.ToVec3() - prevEyeInCur ).LengthSqr() > 1e-6f;
	constants.prevViewOrigin.Set( prevEyeInCur.x, prevEyeInCur.y, prevEyeInCur.z, eyeMoved ? 1.0f : 0.0f );
	for( int i = 0; i < 4; i++ )
	{
		constants.prevMVP[i].Set( backEnd.prevMVP[ historyEye ][i][0], backEnd.prevMVP[ historyEye ][i][1], backEnd.prevMVP[ historyEye ][i][2], backEnd.prevMVP[ historyEye ][i][3] );
	}
	// V3: the skip of the froxels no pixel's lookup reaches. The columns read the depth the apply reads; under the
	// furnace every slice is filled ( its closed form is printed for every slice )
	// the depth the apply reads ( R_UseHiZ: the pyramid's mip 0, else the depth image ); no skip without it
	nvrhi::ITexture* columnsDepth = R_UseHiZ() ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get() : globalImages->currentDepthImage->GetTextureHandle().Get();
	const bool ssrActive = backEnd.ssrView && ( backEnd.ssrPass == NULL || !backEnd.ssrPass->Sleeping() );
	const bool reflectionsReadFog = r_ssrFogAttenuate.GetBool() && ( ssrActive || backEnd.pprOpaqueView || backEnd.pprTranslucentView );
	const bool skip = r_volumetricFogSkip.GetBool() && !furnace && columnsDepth != NULL;
	const bool wideReach = reflectionsReadFog && r_volumetricFogReflectReach.GetBool();
	constants.skipParms.Set( skip ? ( wideReach ? 2.0f : 1.0f ) : 0.0f, ( float )columnPixels, ( float )viewWidth, ( float )viewHeight );
	constants.pixelParms.Set( viewDef->projectionMatrix[3 * 4 + 2], viewDef->projectionMatrix[2 * 4 + 2], ( float )viewDef->viewport.x1, ( float )viewDef->viewport.y1 );
	// V4: the media. On V4's path the view's media besides the global fog go into the media list, and the media pass sums
	// them with the global fog into the media volume, which the inject reads; where the view has none the pass is not
	// issued and the inject reads the constant as V3 did. The resolve takes the history's medium per froxel on V4's path
	// whatever the view holds
	int numMovedBoxes = 0;
	m_NumMedia = mediaPath ? BuildMedia( commandList, viewDef, numMovedBoxes ) : 0;
	// ---- TRACK M ( WP-M1b ): the view's placed volumes, and the boxes where one came, went or moved, after V4's ----
	m_LayersOn = mediaPath && m_Layers.Begin( commandList, viewDef, m_MediaMoved, numMovedBoxes, FOG_MEDIA_MAX, backEnd.viewHistoryCut, m_Media );
	if( !mediaPath )
	{
		m_Layers.Reset();
	}
	// ---- TRACK M end ----
	constants.mediaParms.Set( ( m_NumMedia > 0 ) ? 1.0f : 0.0f, furnace ? r_volumetricFogFurnace.GetFloat() : 0.0f, mediaPath ? 1.0f : 0.0f, ( float )m_NumMedia );
	constants.mediaParms2.Set( ( float )numMovedBoxes, r_volumetricFogLightRate.GetFloat() * FROXEL_STORE_SCALE, 1.0f / FROXEL_FOGLIGHT_RAMP, takeFogLights ? 1.0f : 0.0f );
	if( m_LayersOn )
	{
		constants.mediaParms.x = 1.0f;		// TRACK M ( WP-M1b ): the inject reads the media volume the layer kernel wrote
	}
	// V8 ( B1 ): clear air returns early where the view's media are its fog lights alone ( no global fog, no medium of the media
	// pass, no furnace ), on V4's path, where a froxel with no medium resolves to clear air whatever its lights and history say.
	// The inject then runs its permutation with the early return ( FROXEL_CLEAR_AIR 1 ), the resolve its return; everywhere else
	// the inject runs the code before V8 ( the return's mere presence slowed its lights' loop: 14 us of lights200p under the global
	// fog ), and the resolve's and the integrate's tests of the switch and the box are uniform and pass ( review O2-12 )
	const bool clearAir = r_volumetricFogBounds.GetBool() && mediaPath && !furnace && sigmaT <= 0.0f && m_NumMedia == 0;
	constants.boundsParms.Set( clearAir ? 1.0f : 0.0f, m_LayersOn ? 1.0f : 0.0f, m_LayersOn ? FroxelMediaLayers::SpanRule() : 0.0f, m_LayersOn ? m_Layers.ShadowVolumes() : 0.0f );		// TRACK M ( WP-M1b ): y = the span forms read the span volume; M1c: z = the share above which a fog light takes its own pass ( 0 none )
	// V8 ( B0 ): the box of the view's bounded media, where B1's clear air holds ( the fog lights the only medium, V4's path: clear air
	// resolves to clear air whatever the history holds ) and no debug view reads the volume
	m_BoundsOn = clearAir && r_volumetricFogDebug.GetInteger() == 0;
	// WP-R4: compute piecewise log-depth warp before BoundsBox so BoundsBox and all GPU kernels use the same slice mapping
	const bool allowDepthWarp = r_volumetricFogDepthWarp.GetBool() && clearAir && !( m_LayersOn && viewDef->mediaView != NULL && viewDef->mediaView->blanket >= 0 ) && gridSlices >= 16;
	BuildDepthWarp( viewDef, constants, allowDepthWarp, farEnd, gridSlices, historyValid );
	BoundsBox( viewDef, constants, viewWidth, viewHeight, fillWidth, fillHeight );
	// V8 ( B4 ): the kernels follow the box where the view is bounded ( boxMin.w ); an empty box where no fog light is taken
	if( m_BoundsOn )
	{
		constants.boxMin.Set( ( float )m_BoxMin[0], ( float )m_BoxMin[1], ( float )m_BoxMin[2], 1.0f );
		constants.boxMax.Set( ( float )m_BoxMax[0], ( float )m_BoxMax[1], ( float )m_BoxMax[2], 0.0f );
	}
	// TRACK M ( review L-19 ): r_fieldFogCutHeight for the self-shadow inject, in a lane nothing read: 0 off, else 1 + the blanket's
	// index ( 128 none ), whose fog is taken away at every height
	if( m_LayersOn && r_fieldFogCutHeight.GetBool() && m_Layers.View() != NULL )
	{
		constants.boxMax.w = 1.0f + ( float )( ( m_Layers.View()->blanket >= 0 ) ? m_Layers.View()->blanket : 127 );
	}
	// WP-R3: r3Parms.x turns on the slice-occupancy mask in resolve, integrate and inject ( lazy allocated only when on and <= 128 slices );
	// keep an already-allocated mask bound while the cvar and grid allow it, and build/verify m_SliceMaskSet BEFORE writing constants.r3Parms
	const bool sliceMaskAllowed = r_volumetricFogSliceMask.GetBool() && gridSlices <= 128 && m_SliceMaskKernel.pipeline != nullptr;
	const bool wantSliceMask = sliceMaskAllowed && clearAir && r_volumetricFogDebug.GetInteger() == 0;
	bool sliceMaskActive = CheckSliceMask( m_GridWidth, m_GridHeight, wantSliceMask, sliceMaskAllowed );
	if( sliceMaskActive )
	{
		nvrhi::IResource* maskKey[4] = { m_Media.Get(), m_Columns.Get(), backEnd.recordLightsBuffer.Get(), m_SliceMask.Get() };
		if( !m_SliceMaskSet || memcmp( maskKey, m_SliceMaskSetKey, sizeof( maskKey ) ) != 0 )
		{
			nvrhi::BindingSetDesc maskDesc;
			maskDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
				nvrhi::BindingSetItem::Texture_SRV( 0, m_Media ),
				nvrhi::BindingSetItem::Texture_SRV( 1, m_Columns ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, backEnd.recordLightsBuffer ),
				nvrhi::BindingSetItem::Texture_UAV( 0, m_SliceMask )
			};
			m_SliceMaskSet = m_Device->createBindingSet( maskDesc, m_SliceMaskKernel.layout );
			memcpy( m_SliceMaskSetKey, maskKey, sizeof( maskKey ) );
		}
		if( !m_SliceMaskSet )
		{
			sliceMaskActive = CheckSliceMask( m_GridWidth, m_GridHeight, false, false );
		}
	}
	// WP-R5: bind up to 4 visible portal-area LightGrids at t25..t28 from the frontend snapshot ( dummies when disabled or idle );
	// preserve slot indices across frames so mere score-order flips do not rebuild inject / glow / Track M binding sets
	nvrhi::ITexture* lgTex[4] = { m_DummyTex2D.Get(), m_DummyTex2D.Get(), m_DummyTex2D.Get(), m_DummyTex2D.Get() };
	if( m_LastLightGridWorld != viewDef->renderWorld )
	{
		for( int i = 0; i < FOG_MAX_LIGHTGRID_AREAS; i++ )
		{
			m_LastLightGridArea[i] = -1;
		}
		m_LastLightGridWorld = viewDef->renderWorld;
	}
	if( r_volumetricFogLightGrid.GetBool() && !furnace && viewDef->froxelView != NULL )
	{
		const froxelView_t* fv = viewDef->froxelView;
		const idRenderWorldLocal* liveWorld = ( R_LightSetsLive() && viewDef->renderWorld != NULL ) ? viewDef->renderWorld : NULL;
		const int candidateCount = Min( fv->numLightGridAreas, FOG_MAX_LIGHTGRID_AREAS );
		struct lgValidArea_t
		{
			const froxelLightGridArea_t*	src;
			nvrhi::ITexture*				tex;
			idVec2i							res;
		};
		lgValidArea_t valid[ FOG_MAX_LIGHTGRID_AREAS ];
		int validAreas = 0;
		for( int i = 0; i < candidateCount; i++ )
		{
			const froxelLightGridArea_t& src = fv->lightGridData[i];
			if( src.gridBounds[0] <= 0 || src.gridBounds[1] <= 0 || src.gridBounds[2] <= 0 )
			{
				continue;
			}
			// liveIrradianceImage is backend-owned (written on this thread by R_LightSetsExecute); all static grid data comes from the frontend snapshot
			idImage* img = src.bakedImage;
			if( liveWorld != NULL && src.areaNum >= 0 && src.areaNum < liveWorld->numPortalAreas )
			{
				idImage* liveImg = liveWorld->portalAreas[ src.areaNum ].lightGrid.liveIrradianceImage;
				if( liveImg != NULL && !liveImg->IsDefaulted() )
				{
					img = liveImg;
				}
			}
			if( img == NULL || img->IsDefaulted() )
			{
				continue;
			}
			if( !img->IsLoaded() )
			{
				img->ActuallyLoadImage( true, commandList );
			}
			if( img->IsDefaulted() )
			{
				continue;
			}
			nvrhi::ITexture* tex = ( nvrhi::ITexture* )img->GetTextureID();
			if( tex == NULL || tex->getDesc().dimension != nvrhi::TextureDimension::Texture2D )
			{
				continue;
			}
			const idVec2i res = img->GetUploadResolution();
			const int tileSize = ( int )src.tileParms.y;
			if( res.x <= 0 || res.y <= 0 || tileSize <= 0
					|| ( int64 )res.x < ( int64 )src.gridBounds[0] * src.gridBounds[2] * tileSize
					|| ( int64 )res.y < ( int64 )src.gridBounds[1] * tileSize )
			{
				continue;
			}
			valid[ validAreas ].src = &src;
			valid[ validAreas ].tex = tex;
			valid[ validAreas ].res = res;
			validAreas++;
		}
		if( validAreas > 0 )
		{
			int slotUsed[ FOG_MAX_LIGHTGRID_AREAS ] = { 0, 0, 0, 0 };
			int assignedSlot[ FOG_MAX_LIGHTGRID_AREAS ] = { -1, -1, -1, -1 };
			for( int i = 0; i < validAreas; i++ )
			{
				for( int s = 0; s < validAreas; s++ )
				{
					if( !slotUsed[s] && m_LastLightGridArea[s] == valid[i].src->areaNum )
					{
						slotUsed[s] = 1;
						assignedSlot[i] = s;
						break;
					}
				}
			}
			int nextFree = 0;
			for( int i = 0; i < validAreas; i++ )
			{
				if( assignedSlot[i] < 0 )
				{
					while( nextFree < validAreas && slotUsed[ nextFree ] )
					{
						nextFree++;
					}
					slotUsed[ nextFree ] = 1;
					assignedSlot[i] = nextFree;
				}
			}
			for( int s = 0; s < FOG_MAX_LIGHTGRID_AREAS; s++ )
			{
				m_LastLightGridArea[s] = -1;
			}
			for( int i = 0; i < validAreas; i++ )
			{
				const int slot = assignedSlot[i];
				const froxelLightGridArea_t& src = *valid[i].src;
				const idVec2i res = valid[i].res;
				m_LastLightGridArea[ slot ] = src.areaNum;
				lgTex[ slot ] = valid[i].tex;
				constants.lgOrigin[ slot ] = src.origin;
				constants.lgInvSize[ slot ] = src.invSize;
				constants.lgBounds[ slot ].Set( ( float )src.gridBounds[0], ( float )src.gridBounds[1], ( float )src.gridBounds[2], 0.0f );
				constants.lgAtlas[ slot ].Set( 1.0f / ( float )res.x, 1.0f / ( float )res.y, src.tileParms.z, src.tileParms.w );
				constants.lgAabbMin[ slot ] = src.aabbMin;
				constants.lgAabbMax[ slot ] = src.aabbMax;
			}
			constants.lgParms.Set( ( float )validAreas, r_lightScale.GetFloat() * r_forceAmbient.GetFloat(), 0.0001f, 0.0f );
		}
	}
	const bool lfActive = ( backEnd.lightFroxelPass != NULL && backEnd.lightFroxelPass->RenderedForView( viewDef ) && backEnd.lightFroxelPass->IsActive() );
	const int lfSlot = lfActive ? backEnd.lightFroxelPass->ActiveSlot() : 0;
	nvrhi::IBuffer* lfRows = lfActive ? backEnd.lightFroxelPass->RowsBuffer() : NULL;
	nvrhi::ITexture* lfAtlas = lfActive ? backEnd.lightFroxelPass->AtlasTexture() : NULL;
	if( !CheckInjectSet( lgTex, lfRows, lfAtlas, lfSlot ) )
	{
		m_Layers.BillowMapRequestNotRun( "the fog's inject binding set could not be made" );
		return;
	}
	const bool waveCullActive = r_volumetricFogWaveCull.GetBool() && deviceManager != NULL && deviceManager->GetComputeWaveOpsSupported();
	constants.r3Parms.Set( sliceMaskActive ? 1.0f : 0.0f, waveCullActive ? 1.0f : 0.0f, lfActive ? 1.0f : 0.0f, 0.0f );
	commandList->writeBuffer( m_ConstantBuffer, &constants, sizeof( constants ) );

	const int groupsX = ( fillWidth + 7 ) / 8;
	const int groupsY = ( fillHeight + 7 ) / 8;
	nvrhi::ComputeState state;
	if( skip )
	{
		// V3: per-column farthest depth followed by separable H+V dilation to precompute reach slice in .g
		OPTICK_GPU_EVENT( "Fog_Columns" );
		nvrhi::BindingSetDesc columnsDesc;
		columnsDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 0, columnsDepth ),
			nvrhi::BindingSetItem::Texture_SRV( 1, m_SkyMask ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Columns )
		};
		ZoneBegin( commandList, FOG_ZONE_COLUMNS );
		state.pipeline = m_ColumnsKernel.pipeline;
		state.bindings = { backEnd.bindingCache.GetOrCreateBindingSet( columnsDesc, m_ColumnsKernel.layout ) };
		commandList->setComputeState( state );
		commandList->dispatch( fillWidth, fillHeight, 1 );

		nvrhi::BindingSetDesc dilateHDesc;
		dilateHDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 0, m_Columns ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_ColumnsTmp )
		};
		state.pipeline = m_ColumnsDilateHPipeline;
		state.bindings = { backEnd.bindingCache.GetOrCreateBindingSet( dilateHDesc, m_ColumnsDilateLayout ) };
		commandList->setComputeState( state );
		commandList->dispatch( ( fillWidth + 63 ) / 64, fillHeight, 1 );

		nvrhi::BindingSetDesc dilateVDesc;
		dilateVDesc.bindings =
		{
			nvrhi::BindingSetItem::ConstantBuffer( 1, m_ConstantBuffer ),
			nvrhi::BindingSetItem::Texture_SRV( 0, m_ColumnsTmp ),
			nvrhi::BindingSetItem::Texture_UAV( 0, m_Columns )
		};
		state.pipeline = m_ColumnsDilateVPipeline;
		state.bindings = { backEnd.bindingCache.GetOrCreateBindingSet( dilateVDesc, m_ColumnsDilateLayout ) };
		commandList->setComputeState( state );
		commandList->dispatch( fillWidth, ( fillHeight + 63 ) / 64, 1 );
		ZoneEnd( commandList, FOG_ZONE_COLUMNS );
	}
	if( m_NumMedia > 0 || m_LayersOn )		// TRACK M ( WP-M1b ): or the view's placed volumes
	{
		// V4: the media pass, before the inject that reads its volume; the same froxels as the inject
		OPTICK_GPU_EVENT( "Fog_Media" );
		ZoneBegin( commandList, FOG_ZONE_MEDIA );
		if( m_NumMedia > 0 )
		{
			state.pipeline = ( m_MediaPlace && m_MediaPlacePipeline ) ? m_MediaPlacePipeline.Get() : m_MediaKernel.pipeline.Get();		// TRACK M ( WP-B1 )
			state.bindings = { m_MediaKernel.bindingSet };
			commandList->setComputeState( state );
			commandList->dispatch( groupsX, groupsY, gridSlices );
		}
		// ---- TRACK M ( WP-M1b ): the layers' exact means, added to the plain pass's sum where it ran; over V8's box where
		// the inject runs over it ( its first column and row rounded down to 8, as the inject's ) ----
		if( m_LayersOn )
		{
			m_Layers.BuildBillowMap( commandList );		// lane L B2: the map of the mist's top, where the billows run and it is stale ( before the inject )
			if( !m_BoundsOn )
			{
				m_Layers.Dispatch( commandList, m_ConstantBuffer, m_Columns, m_Media, m_NumMedia > 0, groupsX, groupsY, gridSlices, 0, 0, 0, skip ? columnsDepth : NULL, m_SkyMask );
			}
			else if( m_BoxMin[0] <= m_BoxMax[0] && m_BoxMin[1] <= m_BoxMax[1] && m_BoxMin[2] <= m_BoxMax[2] )
			{
				const int ox = m_BoxMin[0] & ~7;
				const int oy = m_BoxMin[1] & ~7;
				m_Layers.Dispatch( commandList, m_ConstantBuffer, m_Columns, m_Media, m_NumMedia > 0, ( m_BoxMax[0] - ox ) / 8 + 1, ( m_BoxMax[1] - oy ) / 8 + 1,
								   m_BoxMax[2] - m_BoxMin[2] + 1, ox, oy, m_BoxMin[2], skip ? columnsDepth : NULL, m_SkyMask );		// WP-B1b: the depth and sky mask
			}
		}
		// ---- TRACK M end ----
		ZoneEnd( commandList, FOG_ZONE_MEDIA );
	}
	// WP-R3: build the 128-bit per-column slice occupancy mask once per column before inject/resolve/integrate read it
	if( sliceMaskActive )
	{
		OPTICK_GPU_EVENT( "Fog_SliceMask" );
		state.pipeline = m_SliceMaskKernel.pipeline;
		state.bindings = { m_SliceMaskSet };
		commandList->setComputeState( state );
		commandList->dispatch( groupsX, groupsY, 1 );
	}
	// WP-J21: the glow forms, in a view under the bloom's gate with the fog's glow on and every part of them there
	const bool glow = !m_GlowDead && m_InjectGlowSet && m_IntegrateGlowSets[ 1 - m_ResolvedIndex ] && BloomPass::FogGlowWantedForView( viewDef );
	m_GlowRendered = glow;
	if( glow && m_NoGlowFresh )
	{
		// a new volume holds whatever the allocation held, and the integrate reads every froxel the inject may skip
		commandList->clearTextureFloat( m_NoGlow, nvrhi::AllSubresources, nvrhi::Color( 0.0f ) );
		m_NoGlowFresh = false;
	}
	{
		OPTICK_GPU_EVENT( "Fog_Inject" );
		if( glow )
		{
			nvrhi::IComputePipeline* basePipe = clearAir ? m_InjectGlowClearAir.Get() : m_InjectGlow.Get();
			nvrhi::IComputePipeline* wavePipe = clearAir ? m_InjectGlowClearAirWave.Get() : m_InjectGlowWave.Get();
			state.pipeline = ( waveCullActive && wavePipe != NULL ) ? wavePipe : basePipe;		// WP-J21 + WP-R3
			state.bindings = { m_InjectGlowSet };
		}
		else
		{
			nvrhi::IComputePipeline* basePipe = clearAir ? m_InjectClearAir.Get() : m_Inject.pipeline.Get();
			nvrhi::IComputePipeline* wavePipe = clearAir ? m_InjectClearAirWave.Get() : m_InjectWave.Get();
			state.pipeline = ( waveCullActive && wavePipe != NULL ) ? wavePipe : basePipe;		// V8 ( B1 ) + WP-R3
			state.bindings = { m_Inject.bindingSet };
		}
		// ---- TRACK M ( WP-M1b ): the span forms, from the first view with placed volumes to the next camera cut ----
		if( m_Layers.SpanForms() )
		{
			nvrhi::IBindingSet* spanSet = m_Layers.InjectSet( lfSlot, glow );
			nvrhi::IComputePipeline* spanPipeline = m_Layers.InjectPipeline( clearAir, glow, waveCullActive );
			if( spanSet != NULL && spanPipeline != NULL )
			{
				state.pipeline = spanPipeline;
				state.bindings = { spanSet };
			}
		}
		// ---- TRACK M end ----
		ZoneBegin( commandList, FOG_ZONE_INJECT );
		commandList->setComputeState( state );
		assert( !m_BoundsOn || clearAir );		// the box's dispatch is the clear-air permutation's ( review O2-13 )
		if( !m_BoundsOn )
		{
			commandList->dispatch( groupsX, groupsY, gridSlices );
		}
		else if( m_BoxMin[0] <= m_BoxMax[0] && m_BoxMin[1] <= m_BoxMax[1] && m_BoxMin[2] <= m_BoxMax[2] )
		{
			// V8 ( B4 ): the box's thread groups alone, its first column and row rounded down to a multiple of 8 ( the kernel adds
			// the same origin to its ids: boxMin ); the groups' margin beyond the box ( up to 7 columns and rows ) is written as the
			// whole work writes it ( review CN4-4 ); an empty box dispatches nothing
			commandList->dispatch( ( m_BoxMax[0] - ( m_BoxMin[0] & ~7 ) ) / 8 + 1, ( m_BoxMax[1] - ( m_BoxMin[1] & ~7 ) ) / 8 + 1, m_BoxMax[2] - m_BoxMin[2] + 1 );
		}
		ZoneEnd( commandList, FOG_ZONE_INJECT );
	}
	// V3: this view's records are last frame's for the next fog view ( after the inject, which read the old ones )
	const int allRecords = ( llv != NULL && viewDef->recordLights != NULL ) ? Min( viewDef->numRecordLights, MAX_RECORD_LIGHTS ) : 0;
	if( allRecords > 0 )
	{
		commandList->copyBuffer( m_PrevRecords, 0, backEnd.recordLightsBuffer, 0, allRecords * sizeof( recordLight_t ) );
	}
	// the resolved volumes take turns: this frame's is the one last frame's was not
	m_ResolvedIndex = 1 - m_ResolvedIndex;
	{
		OPTICK_GPU_EVENT( "Fog_Resolve" );
		state.pipeline = m_Resolve.pipeline;
		state.bindings = { m_ResolveSets[ m_ResolvedIndex ] };
		ZoneBegin( commandList, FOG_ZONE_RESOLVE );
		commandList->setComputeState( state );
		commandList->dispatch( groupsX, groupsY, gridSlices );
		ZoneEnd( commandList, FOG_ZONE_RESOLVE );
	}
	{
		// one thread per column: it walks the slices from the camera outward
		OPTICK_GPU_EVENT( "Fog_Integrate" );
		state.pipeline = glow ? m_IntegrateGlow.pipeline : m_Integrate.pipeline;		// WP-J21
		state.bindings = { glow ? m_IntegrateGlowSets[ m_ResolvedIndex ] : m_IntegrateSets[ m_ResolvedIndex ] };
		ZoneBegin( commandList, FOG_ZONE_INTEGRATE );
		commandList->setComputeState( state );
		commandList->dispatch( groupsX, groupsY, 1 );
		ZoneEnd( commandList, FOG_ZONE_INTEGRATE );
	}
	// what the next fog view's history is made of
	m_HistoryValid = true;
	m_HistoryFrame = ( llv != NULL ) ? llv->viewFrame : 0;
	memcpy( m_HistoryGrid, historyGrid, sizeof( m_HistoryGrid ) );
	m_HistorySliceStep = m_SliceStep;
	m_PrevWarpParms = m_WarpParms;
	memcpy( m_PrevWarpSeg, m_WarpSeg, sizeof( m_PrevWarpSeg ) );
	m_HistoryMVP = viewDef->worldSpace.unjitteredMVP;
	m_HistoryOrigin = viewDef->renderOrigin;
	m_HistoryEye = constants.viewOrigin.ToVec3();
	m_HistoryMedium = constants.medium.w;
	memcpy( m_PrevFogBits, fogBits, bitRecords );
	m_PrevNumRecords = allRecords;

	// the probe: the console command asks for one, and it starts when none is under way
	if( fogProbeRequested && m_ProbeWait == 0 )
	{
		fogProbeRequested = false;
		m_ProbeSlices = gridSlices;
		m_ProbeColumn[0][0] = gridWidth / 2;
		m_ProbeColumn[0][1] = gridHeight / 2;
		m_ProbeColumn[1][0] = 0;
		m_ProbeColumn[1][1] = 0;
		m_ProbeColumn[2][0] = 0;
		m_ProbeColumn[2][1] = gridHeight / 2;
		m_ProbeRayParms = constants.rayParms;
		m_ProbeSliceStep = m_SliceStep;
		m_ProbeWarpParms = m_WarpParms;
		memcpy( m_ProbeWarpSeg, m_WarpSeg, sizeof( m_ProbeWarpSeg ) );
		m_ProbeSigmaT = sigmaT;
		m_ProbeSource = source;
		m_ProbeLit = !furnace;
		m_ProbeRecords = numRecords;
		m_ProbeTakeable = numTakeable;
		m_ProbeCull = cullMode;
		m_ProbeSigmaS = sigmaS;
		m_ProbeRenderOrigin = viewDef->renderOrigin;
		m_ProbeHistory = historyValid;
		ProbeMedia( constants );
		ProbeCopy( commandList );
		m_ProbeWait = FROXEL_PROBE_WAIT;
	}

	m_RenderedView = viewDef;
	m_RenderedFogLights = takeFogLights;		// V5: the apply tells the backend, whose FogAllLights then skips the fog pass for them
	BuildFogParms( viewDef, m_CurrentFogParms );
	m_CurrentFogParmsValid = true;
	// Populate pre-Apply parms ( fogParms.x = 0 ) so opaque ForwardPass ( USE_SSR ) can march reflected probe fog without fogging primary surfaces early
	froxelFogParms_t preApplyParms = m_CurrentFogParms;
	preApplyParms.fogParms.x = 0.0f;
	commandList->writeBuffer( backEnd.froxelFogParms, &preApplyParms, sizeof( preApplyParms ) );
	backEnd.ResetGraphicsStateCache();
}

/*
========================
R_VolumetricFogMediaList, VolumetricFogPass::BuildMedia

( TRACK L, bite S: the list's fill below is R_VolumetricFogMediaList, a free function; BuildMedia, after it, calls it and
keeps the moved boxes and the upload. )
V4: the view's media besides the global fog, into the media list ( fogMedium_t, at most FOG_MEDIA_MAX ): the height fog,
the dust and the test box, each with sigma_s and sigma_t at full density times the store scale. A place of the map goes into the
view's relative frame on the CPU in double, so a medium fixed to the map keeps its place far from the origin. Also the
boxes where a medium moved, came or went since the last fog view ( m_MediaMoved: its last and its present bounds, in this
view's relative frame; an empty box where it had or has none ), where the inject clips the history in the froxels inside
one of the two and not the other. Returns the media in the list.
========================
*/
static void FroxelMediumClear( fogMedium_t& m, float sigmaT, float albedo )
{
	memset( &m, 0, sizeof( m ) );
	const float t = sigmaT * FROXEL_STORE_SCALE;
	const float s = t * idMath::ClampFloat( 0.0f, 1.0f, albedo );
	m.sigma.Set( s, s, s, t );
	// the identity frame: the medium's coordinates are the relative frame's
	m.frame[0].Set( 1.0f, 0.0f, 0.0f, 0.0f );
	m.frame[1].Set( 0.0f, 1.0f, 0.0f, 0.0f );
	m.frame[2].Set( 0.0f, 0.0f, 1.0f, 0.0f );
}

// ---- TRACK L ( bite S ): the media list seam ( the director's approval of 2026-12-02 ): the fill of the list, moved out of
// BuildMedia unchanged so that a second caller can make the same list before the volumetrics block, with or without the fog
// pass. A pure function of the view and the cvars: it fills list ( fogMediaList_t, VolumetricFogPass.h ) with the height
// fog, the dust and the test box and their count; whether the view takes media at all ( r_volumetricFogMedia, the media
// path ) is the caller's. The test box's bounds in map units, set only where boxValid, are the fog pass's own moved-box state
// ( BuildMedia ). The body is BuildMedia's as it was, through the names it had ----
void R_VolumetricFogMediaList( const viewDef_t* viewDef, fogMediaList_t& list )
{
	fogMedium_t* out = list.media;
	bool& boxValid = list.boxValid;
	idVec3d& boxMins = list.boxMins;
	idVec3d& boxMaxs = list.boxMaxs;
	int count = 0;

	// the height fog: full below its base, thinning to 1 / e every falloff above it
	const float heightDistance = FroxelHeightFogDistance();		// TRACK M ( WP-B1 ): 0 where the layered-field fog holds ( the blanket draws it )
	if( heightDistance > 0.0f )
	{
		fogMedium_t& m = out[ count++ ];
		FroxelMediumClear( m, FOG_MEDIA_OPACITY_AT_D / Max( heightDistance, FROXEL_MIN_FOG_DISTANCE ), r_volumetricFogHeightAlbedo.GetFloat() );
		const double base = ( double )r_volumetricFogHeight.GetFloat() - viewDef->renderOrigin.z;
		m.shape.Set( ( float )FOG_SHAPE_HEIGHT, ( float )base, 1.0f / Max( r_volumetricFogHeightFalloff.GetFloat(), 1.0f ), 0.0f );
	}

	// V4c: the dust, an unbounded medium of noise ( section 6 row 85 ) fixed to the map and drifting with its wind. Its noise reads
	// the relative frame's point plus an offset: the render origin's place in the map less the wind's drift, wrapped to
	// 1024 units in double. Every octave's cell divides 1024 and the lattice repeats every 1024 units, so the field is the
	// map's own wherever the view is
	const float dustDistance = FroxelDustDistance();		// TRACK M ( WP-B1 ): 0 where the layered-field fog holds
	if( dustDistance > 0.0f )
	{
		fogMedium_t& m = out[ count++ ];
		FroxelMediumClear( m, FOG_MEDIA_OPACITY_AT_D / Max( dustDistance, FROXEL_MIN_FOG_DISTANCE ), r_volumetricFogDustAlbedo.GetFloat() );
		// the base cell: 1024 over a whole number of cells, at least 8 units
		const int cells = idMath::ClampInt( 1, 128, idMath::Ftoi( 1024.0f / Max( r_volumetricFogDustScale.GetFloat(), 8.0f ) + 0.5f ) );
		const float frequency = ( float )cells / 1024.0f;
		idVec3 wind( 0.0f, 0.0f, 0.0f );
		sscanf( r_volumetricFogDustWind.GetString(), "%f %f %f", &wind.x, &wind.y, &wind.z );
		const double seconds = viewDef->renderView.time[0] * 0.001;
		const double origin[3] = { viewDef->renderOrigin.x, viewDef->renderOrigin.y, viewDef->renderOrigin.z };
		float offset[3];
		for( int i = 0; i < 3; i++ )
		{
			double wrapped = fmod( origin[i] - ( double )wind[i] * seconds, 1024.0 );
			if( wrapped < 0.0 )
			{
				wrapped += 1024.0;
			}
			offset[i] = ( float )wrapped;
		}
		// the slots, three lanes each: type, op, octaves, metric; frequency, gain, strength, bias; jitter, tile. With a warp,
		// slot 1 bends the points slot 2's noise reads; else slot 1 is the noise and slot 2 erodes it with a finer fBm
		const float warp = r_volumetricFogDustWarp.GetFloat();
		const float erode = r_volumetricFogDustErode.GetFloat();
		int noiseType = idMath::ClampInt( FOG_NOISE_FBM, FOG_NOISE_STEERABLE, r_volumetricFogDustNoise.GetInteger() );
		if( noiseType == FOG_NOISE_CURL || ( noiseType == FOG_NOISE_STEERABLE && !r_steerableNoise.GetBool() ) )
		{
			noiseType = FOG_NOISE_FBM;
		}
		const float noise = ( float )noiseType;
		int slots = 0;
		if( warp > 0.0f )
		{
			m.slot[0].Set( ( float )FOG_NOISE_CURL, ( float )FOG_OP_WARP, 2.0f, 0.0f );
			m.slot[1].Set( frequency, 0.5f, warp, 0.0f );
			m.slot[2].Set( 1.0f, ( float )cells, 0.0f, 0.0f );
			slots = 1;
		}
		const int octaves = idMath::ClampInt( 1, 8, r_volumetricFogDustOctaves.GetInteger() );
		float steerX = 0.0f, steerY = 0.0f, steerAlpha = 0.0f;
		if( noiseType == FOG_NOISE_STEERABLE )
		{
			idVec3 steerDir = wind;
			if( steerDir.Normalize() < 1e-4f )
			{
				steerDir.Set( 1.0f, 0.0f, 0.0f );
			}
			else if( steerDir.z < 0.0f )
			{
				steerDir = -steerDir;
			}
			steerX = steerDir.x;
			steerY = steerDir.y;
			steerAlpha = 2.0f;
		}
		m.slot[ 3 * slots ].Set( noise, ( float )FOG_OP_MULTIPLY, ( float )octaves, steerAlpha );
		m.slot[ 3 * slots + 1 ].Set( frequency, 0.5f, 1.0f, 0.0f );
		m.slot[ 3 * slots + 2 ].Set( 1.0f, ( float )cells, steerX, steerY );
		slots++;
		if( slots < 2 && erode > 0.0f )
		{
			m.slot[3].Set( ( float )FOG_NOISE_FBM, ( float )FOG_OP_ERODE, ( float )Min( octaves, 3 ), 0.0f );
			m.slot[4].Set( frequency * 4.0f, 0.5f, erode, 0.0f );
			m.slot[5].Set( 1.0f, ( float )( cells * 4 ), 0.0f, 0.0f );
			slots++;
		}
		m.noiseOffset.Set( offset[0], offset[1], offset[2], ( float )slots );
	}

	// the test box: world-aligned, its centre moving with the view's game time
	idVec3 boxOrigin, boxHalf, boxVelocity;
	float boxDistance = 0.0f;
	const bool boxNow = FroxelTestBox( boxOrigin, boxHalf, boxDistance, boxVelocity );
	boxValid = boxNow;
	if( boxNow )
	{
		const double seconds = viewDef->renderView.time[0] * 0.001;
		const idVec3d centre( boxOrigin.x + boxVelocity.x * seconds, boxOrigin.y + boxVelocity.y * seconds, boxOrigin.z + boxVelocity.z * seconds );
		boxMins = centre - idVec3d( boxHalf );
		boxMaxs = centre + idVec3d( boxHalf );
		const idVec3 relative = ( centre - viewDef->renderOrigin ).ToVec3();
		fogMedium_t& m = out[ count++ ];
		FroxelMediumClear( m, FOG_MEDIA_OPACITY_AT_D / Max( boxDistance, FROXEL_MIN_FOG_DISTANCE ), 1.0f );
		m.sphere.Set( relative.x, relative.y, relative.z, 1.0f / boxHalf.LengthSqr() );
		m.shape.Set( ( float )FOG_SHAPE_BOX, boxHalf.x, boxHalf.y, boxHalf.z );
		for( int i = 0; i < 3; i++ )
		{
			m.frame[i].w = -relative[i];
		}
	}
	// ---- TRACK M ( WP-B1 ): with r_fieldFog 0 the placed volumes are V4's boxes, extended ( the owner: "the plain box with noise
	// options for the edges, penumbra type controls like with light emitters" ); their stamps' sum tells BuildMedia one changed ----
	// review L-1: the boxes were listed on the front end ( R_MediaVolumesCullView, viewDef_t::mediaFallback ): this runs on the
	// back end, while the game thread may free or change a def, so it reads the view's copy alone. The store scale is a power of
	// two: the same bits as when the list multiplied by it
	list.fallbackStamp = 0;
	if( !R_FieldFogLayered() && r_volumetricMediaVolumes.GetBool() && viewDef->mediaFallback != NULL )
	{
		const int num = Min( viewDef->numMediaFallback, FOG_MEDIA_MAX - count );
		for( int i = 0; i < num; i++ )
		{
			out[count] = viewDef->mediaFallback[i];
			out[count].sigma *= FROXEL_STORE_SCALE;
			list.fallbackStamp = ( int )( ( unsigned int )list.fallbackStamp * 31u + ( unsigned int )viewDef->mediaFallbackStamps[i] );		// review S2-A11: an ordered hash ( a sum cancels )
			count++;
		}
	}
	// ---- TRACK M end ----
	list.count = count;
}
// ---- END TRACK L ----

int VolumetricFogPass::BuildMedia( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, int& numMovedBoxes )
{
	numMovedBoxes = 0;
	// ---- TRACK L ( bite S ) ----
	fogMediaList_t localList;
	const fogMediaList_t* srcList = viewDef->fogMediaList;
	if( srcList == NULL )
	{
		R_VolumetricFogMediaList( viewDef, localList );
		srcList = &localList;
	}
	const fogMediaList_t& list = *srcList;
	const int count = list.count;
	memcpy( m_MediaCopy, list.media, count * sizeof( fogMedium_t ) );
	const bool boxNow = list.boxValid;
	const idVec3d& boxMins = list.boxMins;
	const idVec3d& boxMaxs = list.boxMaxs;
	// ---- END TRACK L ----
	// ---- TRACK M ( WP-B1 ): the fallback's placed boxes take the media pass's placement permutation; one that changed cuts the
	// whole view's history for a frame ( a box pair over everything: the fallback keeps no moved box of its own ) ----
	m_MediaPlace = false;
	for( int i = 0; i < count; i++ )
	{
		m_MediaPlace = m_MediaPlace || ( int )list.media[i].shape.x == FOG_SHAPE_PLACEMENT;
	}
	const bool fallbackMoved = list.fallbackStamp != m_PrevFallbackStamp;
	m_PrevFallbackStamp = list.fallbackStamp;
	// ---- TRACK M end ----

	// the box moved, came or went: its last and its present bounds in this view's relative frame, an empty box ( min above
	// max ) where it had or has none
	const bool boxMoved = ( boxNow != m_PrevBoxValid ) || ( boxNow && ( !( boxMins - m_PrevBoxMins ).IsZero() || !( boxMaxs - m_PrevBoxMaxs ).IsZero() ) );
	if( boxMoved )
	{
		idVec4 boxes[4];
		for( int i = 0; i < 4; i++ )
		{
			const float side = ( i & 1 ) ? -idMath::INFINITUM : idMath::INFINITUM;
			boxes[i].Set( side, side, side, 0.0f );
		}
		if( m_PrevBoxValid )
		{
			const idVec3 mins = ( m_PrevBoxMins - viewDef->renderOrigin ).ToVec3();
			const idVec3 maxs = ( m_PrevBoxMaxs - viewDef->renderOrigin ).ToVec3();
			boxes[0].Set( mins.x, mins.y, mins.z, 0.0f );
			boxes[1].Set( maxs.x, maxs.y, maxs.z, 0.0f );
		}
		if( boxNow )
		{
			const idVec3 mins = ( boxMins - viewDef->renderOrigin ).ToVec3();
			const idVec3 maxs = ( boxMaxs - viewDef->renderOrigin ).ToVec3();
			boxes[2].Set( mins.x, mins.y, mins.z, 0.0f );
			boxes[3].Set( maxs.x, maxs.y, maxs.z, 0.0f );
		}
		commandList->writeBuffer( m_MediaMoved, boxes, sizeof( boxes ) );
		numMovedBoxes = 1;
	}
	// ---- TRACK M ( WP-B1 ) ----
	if( fallbackMoved )
	{
		// the last box everything, the present one empty: inside one and not the other everywhere ( Neon's review: two equal boxes cut nothing )
		const idVec4 all[4] = { idVec4( -1e30f, -1e30f, -1e30f, 0.0f ), idVec4( 1e30f, 1e30f, 1e30f, 0.0f ), idVec4( idMath::INFINITUM, idMath::INFINITUM, idMath::INFINITUM, 0.0f ), idVec4( -idMath::INFINITUM, -idMath::INFINITUM, -idMath::INFINITUM, 0.0f ) };
		commandList->writeBuffer( m_MediaMoved, all, sizeof( all ), numMovedBoxes * sizeof( all ) );
		numMovedBoxes++;
	}
	// ---- TRACK M end ----
	m_PrevBoxValid = boxNow;
	m_PrevBoxMins = boxMins;
	m_PrevBoxMaxs = boxMaxs;

	if( count > 0 )
	{
		commandList->writeBuffer( m_MediaList, m_MediaCopy, count * sizeof( fogMedium_t ) );
	}
	return count;
}

/*
========================
VolumetricFogPass::ProbeMedia

V4: at the start of a probe whose view ran the media pass, the medium of each slice of the probe's three columns as the
media pass finds it at the froxel's centre ( V4g, review F1-1 ), worked out on the CPU from
the media list: the global fog's constant plus each medium's density times its sigma, without the group test, which only
leaves out media of density 0, and without the skip ( a froxel the inject skips holds the global fog alone: the closed form
is not checked then ). A medium with noise slots has no closed form here, nor has a view that takes fog lights ( the inject
adds them; V4g, review F1-11 ): the probe then prints the media volume alone.
The list and its count are kept for the read, which comes some fog views later.
========================
*/
void VolumetricFogPass::ProbeMedia( const froxelConstants_t& constants )
{
	m_ProbeMedia = m_NumMedia > 0 || m_LayersOn;		// TRACK M ( WP-M1b ): or the layer kernel wrote the media volume
	// TRACK M ( WP-B1 ): V8's box and the blanket's screen box, for the idle and doorway gates
	common->Printf( "fogprobe: V8's box %s: columns %d..%d rows %d..%d slices %d..%d of a %d x %d x %d grid", m_BoundsOn ? "on" : "off", m_BoxMin[0], m_BoxMax[0], m_BoxMin[1], m_BoxMax[1],
					m_BoxMin[2], m_BoxMax[2], m_GridWidth, m_GridHeight, m_GridSlices );
	if( m_LayersOn && m_Layers.View() != NULL && m_Layers.View()->blanket >= 0 )
	{
		const int* r = m_Layers.View()->blanketRect;
		common->Printf( "; the blanket's screen box x %d..%d y %d..%d ( pixels, y from the bottom; %d pixels a column )", r[0], r[2], r[1], r[3], m_ColumnPixels );
	}
	common->Printf( "\n" );
	if( m_LayersOn && m_BoundsOn )
	{
		common->Printf( "fogprobe: placed volumes with V8's box on: the probed froxels outside the box hold old values; read the probe with r_volumetricFogBounds 0\n" );
	}
	m_ProbeFurnace = constants.mediaParms.y;
	m_ProbeMediaClosed = true;
	m_ProbeFogLights = constants.mediaParms2.w > 0.0f;		// V5: also where the view has no other medium ( V4g's note )
	m_ProbeSkip = constants.skipParms.x > 0.0f;
	m_ProbeNumMedia = m_NumMedia;
	memcpy( m_ProbeMediaList, m_MediaCopy, m_NumMedia * sizeof( fogMedium_t ) );
	if( !m_ProbeMedia )
	{
		return;
	}
	for( int i = 0; i < m_NumMedia; i++ )
	{
		if( m_ProbeMediaList[i].noiseOffset.w > 0.5f )
		{
			m_ProbeMediaClosed = false;
		}
	}
	if( constants.mediaParms2.w > 0.0f )
	{
		m_ProbeMediaClosed = false;		// V4g: the fog lights the inject takes are not in the media list ( review F1-11 )
	}
	const idVec3 eye( constants.viewOrigin.x, constants.viewOrigin.y, constants.viewOrigin.z );
	const idVec3 forward( constants.viewForward.x, constants.viewForward.y, constants.viewForward.z );
	const idVec3 right( constants.viewRight.x, constants.viewRight.y, constants.viewRight.z );
	const idVec3 up( constants.viewUp.x, constants.viewUp.y, constants.viewUp.z );
	const int slices = Min( m_ProbeSlices, 256 );
	// ---- TRACK M ( WP-M1b ): the placed volumes' exact means of the probe's froxels, by the CPU twin ----
	m_Layers.ProbeColumns( constants, FROXEL_SLICE_BIAS, m_SliceStep, m_ProbeColumn, FROXEL_PROBE_COLUMNS, slices );
	// ---- TRACK M end ----
	for( int c = 0; c < FROXEL_PROBE_COLUMNS; c++ )
	{
		const float lateralX = ( m_ProbeColumn[c][0] + 0.5f ) * constants.rayParms.x - constants.rayParms.z;
		const float lateralY = ( m_ProbeColumn[c][1] + 0.5f ) * constants.rayParms.y - constants.rayParms.w;
		const idVec3 ray = forward + lateralX * right - lateralY * up;
		for( int k = 0; k < slices; k++ )
		{
			const float viewDepth = ( float )FroxelCpuSliceFar( ( double )k - 0.5, FROXEL_SLICE_BIAS, m_SliceStep, constants.warpParms, constants.warpSeg );
			const idVec3 p = eye + viewDepth * ray;
			idVec4 medium( constants.viewOrigin.w, constants.viewOrigin.w, constants.viewOrigin.w, constants.medium.w );
			for( int i = 0; i < m_ProbeNumMedia; i++ )
			{
				const fogMedium_t& m = m_ProbeMediaList[i];
				const idVec3 q( m.frame[0].ToVec3() * p + m.frame[0].w, m.frame[1].ToVec3() * p + m.frame[1].w, m.frame[2].ToVec3() * p + m.frame[2].w );
				float density = 1.0f;
				if( ( int )m.shape.x == FOG_SHAPE_HEIGHT )
				{
					density = idMath::Exp( -Max( q.z - m.shape.y, 0.0f ) * m.shape.z );
				}
				else if( ( int )m.shape.x == FOG_SHAPE_BOX )
				{
					density = ( idMath::Fabs( q.x ) <= m.shape.y && idMath::Fabs( q.y ) <= m.shape.z && idMath::Fabs( q.z ) <= m.shape.w ) ? 1.0f : 0.0f;
				}
				else if( ( int )m.shape.x == FOG_SHAPE_PLACEMENT )
				{
					// TRACK M ( WP-B1 ): a fallback box: the layered form's density at the point by the same keys ( the CPU twin ), which the
					// GPU's box must read at rest
					mediaLayerCore_t layer;
					R_MediaFallbackToCore( m, layer );
					const double qd[3] = { q.x, q.y, q.z };
					density = ( float )R_MediaLayerDensityAt( layer, qd );
				}
				medium += m.sigma * density;
			}
			medium += m_Layers.ProbeMedium( c, k ) * FROXEL_STORE_SCALE;		// TRACK M ( WP-M1b )
			// the media pass's store bound: a sum past it is scaled down whole ( review QR2-2 )
			const float largest = Max( medium.w, Max( medium.x, Max( medium.y, medium.z ) ) );
			medium *= Min( 1.0f, constants.viewUp.w / Max( largest, 1e-20f ) );
			// per unit, as the integrate reads it
			m_ProbeMedium[c][k] = medium * ( 1.0f / FROXEL_STORE_SCALE );
			if( c == 0 )
			{
				m_ProbeSample[k] = p;
			}
		}
	}
}

/*
========================
VolumetricFogPass::ProbeReadMedia

V4: ProbeRead's columns where the probe's view ran the media pass. The closed form is worked out slab by slab from the
medium ProbeMedia found at each slice's sample, as the integrate does it ( a slab of constant medium: transmittance
exp( -tau ), in-scatter sigma_s * L / sigma_t * ( 1 - exp( -tau ) ) times the transmittance in front of it ), in double;
under the furnace L is its radiance, and a lit fog has no closed form for its in-scatter. Beside it the media volume's
sigma_t against the CPU's, the media pass's own check.
========================
*/
void VolumetricFogPass::ProbeReadMedia( const byte* data, size_t rowPitch )
{
	const double step = m_ProbeSliceStep;
	size_t mediaPitch = 0;
	const byte* media = ( const byte* )m_Device->mapStagingTexture( m_ProbeMediaStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &mediaPitch );
	common->Printf( "fogprobe: %d slices, far end %.1f, the media pass ran with %d media%s%s%s\n", m_ProbeSlices, FroxelCpuSliceFar( ( double )m_ProbeSlices - 1.0, FROXEL_SLICE_BIAS, step, m_ProbeWarpParms, m_ProbeWarpSeg ), m_ProbeNumMedia,
					m_ProbeMediaClosed ? "" : " ( noise or fog lights: no closed form, the media volume is printed )", m_ProbeLit ? " ( lit: the in-scatter has no closed form )" : "",
					m_ProbeSkip ? " ( the skip was on: the slices past a column's reach are not checked )" : "" );
	const bool closed = m_ProbeMediaClosed && !m_ProbeSkip;
	const int slices = Min( m_ProbeSlices, 256 );
	// V4c: a medium with noise has no closed form here: its lanes and the centre column's samples are printed, so that a
	// reference of the noise can be checked against the media volume's centre column offline. The samples and the render
	// origin are printed for every media probe, so that the media can be checked from their places in the map, apart from
	// the media list this pass built ( review QR4 )
	common->Printf( "fogprobe: render origin %.4f %.4f %.4f\n", m_ProbeRenderOrigin.x, m_ProbeRenderOrigin.y, m_ProbeRenderOrigin.z );
	{
		for( int i = 0; i < m_ProbeNumMedia; i++ )
		{
			const fogMedium_t& m = m_ProbeMediaList[i];
			common->Printf( "fogprobe: medium %d sigma %.6g %.6g shape %g %.6g %.6g %.6g noise offset %.6f %.6f %.6f slots %g\n", i, m.sigma.x, m.sigma.w,
							m.shape.x, m.shape.y, m.shape.z, m.shape.w, m.noiseOffset.x, m.noiseOffset.y, m.noiseOffset.z, m.noiseOffset.w );
			for( int s = 0; s < 6; s++ )
			{
				common->Printf( "fogprobe: medium %d slot lane %d %.9g %.9g %.9g %.9g\n", i, s, m.slot[s].x, m.slot[s].y, m.slot[s].z, m.slot[s].w );
			}
		}
		for( int k = 0; k < slices; k++ )
		{
			common->Printf( "fogprobe: sample %d %.5f %.5f %.5f width %.6f\n", k, m_ProbeSample[k].x, m_ProbeSample[k].y, m_ProbeSample[k].z,
							( float )( FroxelCpuSliceFar( ( double )k - 0.5, FROXEL_SLICE_BIAS, step, m_ProbeWarpParms, m_ProbeWarpSeg ) * Max( m_ProbeRayParms.x, m_ProbeRayParms.y ) ) );
		}
	}
	for( int c = 0; c < FROXEL_PROBE_COLUMNS; c++ )
	{
		const halfFloat_t* row = ( const halfFloat_t* )( data + c * rowPitch );
		const halfFloat_t* mediaRow = ( media != NULL ) ? ( const halfFloat_t* )( media + c * mediaPitch ) : NULL;
		const double lateralX = ( m_ProbeColumn[c][0] + 0.5 ) * m_ProbeRayParms.x - m_ProbeRayParms.z;
		const double lateralY = ( m_ProbeColumn[c][1] + 0.5 ) * m_ProbeRayParms.y - m_ProbeRayParms.w;
		const double rayLength = sqrt( 1.0 + lateralX * lateralX + lateralY * lateralY );
		double transmittance = 1.0;
		double inScatter = 0.0;
		double nearFace = 0.0;
		double maxErrorT = 0.0;
		double maxErrorS = 0.0;
		double maxErrorMedium = 0.0;
		for( int k = 0; k < slices; k++ )
		{
			const double farFace = FroxelCpuSliceFar( ( double )k, FROXEL_SLICE_BIAS, step, m_ProbeWarpParms, m_ProbeWarpSeg );
			const double slab = ( farFace - nearFace ) * rayLength;
			nearFace = farFace;
			const double sigmaT = Max( m_ProbeMedium[c][k].w, 0.0f );
			const double sigmaS = m_ProbeMedium[c][k].x;
			const double tau = sigmaT * slab;
			const double slabT = exp( -tau );
			const double weight = ( tau > 1e-6 ) ? ( 1.0 - slabT ) / sigmaT : slab;
			inScatter += transmittance * sigmaS * m_ProbeFurnace * weight;
			transmittance *= slabT;
			const double gotS = F16toF32( row[k * 4 + 0] );
			const double gotT = F16toF32( row[k * 4 + 3] );
			const double gotMedium = ( mediaRow != NULL ) ? F16toF32( mediaRow[k * 4 + 3] ) / FROXEL_STORE_SCALE : 0.0;
			if( closed )
			{
				maxErrorT = Max( maxErrorT, fabs( gotT - transmittance ) );
				maxErrorS = Max( maxErrorS, fabs( gotS - inScatter ) );
				maxErrorMedium = Max( maxErrorMedium, fabs( gotMedium - sigmaT ) / Max( sigmaT, 1e-6 ) );
			}
			// every slice of the centre column, so that tools/media_ref.py sees every sample ( a box between the printed slices
			// was not checked at all )
			if( k < 2 || ( ( k + 1 ) & k ) == 0 || k == slices - 1 || c == 0 )
			{
				common->Printf( "fogprobe:   column %d,%d slice %2d far %8.2f  sigma_t %.6f ( CPU %.6f )  T %.5f ( closed form %.5f )  in-scatter %.5f ( %.5f )\n",
								m_ProbeColumn[c][0], m_ProbeColumn[c][1], k, farFace, gotMedium, sigmaT, gotT, transmittance, gotS, m_ProbeLit ? 0.0 : inScatter );
			}
		}
		if( closed )
		{
			common->Printf( "fogprobe: column %d,%d ray length %.5f: largest error of T %.6f, of the in-scatter %.6f%s, of sigma_t %.5f of itself\n",
							m_ProbeColumn[c][0], m_ProbeColumn[c][1], rayLength, maxErrorT, maxErrorS, m_ProbeLit ? " ( lit: not a check )" : "", maxErrorMedium );
		}
	}
	if( media != NULL )
	{
		m_Device->unmapStagingTexture( m_ProbeMediaStaging );
	}
}

/*
========================
VolumetricFogPass::ProbeCopy

Copies the probe's columns out of the integrated volume into a strip: a row per column, a texel per slice. The
strip is a 3D texture of depth 1, so that every copy is between textures of one kind ( 3D to 3D ) and the staging
texture, of depth 1 too, is mapped as one block by both APIs. ProbeStage, behind the apply of the same view,
sends the strip to its staging texture.
========================
*/
void VolumetricFogPass::ProbeCopy( nvrhi::ICommandList* commandList )
{
	if( !m_ProbeStrip || ( int )m_ProbeStrip->getDesc().width != m_ProbeSlices )
	{
		nvrhi::TextureDesc desc;
		desc.dimension = nvrhi::TextureDimension::Texture3D;
		desc.width = m_ProbeSlices;
		desc.height = FROXEL_PROBE_COLUMNS;
		desc.depth = 1;
		desc.format = nvrhi::Format::RGBA16_FLOAT;
		desc.initialState = nvrhi::ResourceStates::CopyDest;
		desc.keepInitialState = true;
		desc.debugName = "Fog/ProbeStrip";
		m_ProbeStrip = m_Device->createTexture( desc );

		nvrhi::TextureDesc stagingDesc;
		stagingDesc.dimension = nvrhi::TextureDimension::Texture3D;
		stagingDesc.width = m_ProbeSlices;
		stagingDesc.height = FROXEL_PROBE_COLUMNS;
		stagingDesc.depth = 1;
		stagingDesc.format = nvrhi::Format::RGBA16_FLOAT;
		stagingDesc.debugName = "Fog/ProbeStaging";
		m_ProbeStaging = m_Device->createStagingTexture( stagingDesc, nvrhi::CpuAccessMode::Read );
	}
	if( !m_ProbePixel )
	{
		nvrhi::TextureDesc desc;
		desc.width = 1;
		desc.height = 1;
		desc.format = nvrhi::Format::RGBA16_FLOAT;
		desc.initialState = nvrhi::ResourceStates::CopyDest;
		desc.keepInitialState = true;
		desc.debugName = "Fog/ProbePixel";
		m_ProbePixel = m_Device->createTexture( desc );

		nvrhi::TextureDesc stagingDesc;
		stagingDesc.width = 1;
		stagingDesc.height = 1;
		stagingDesc.format = nvrhi::Format::RGBA16_FLOAT;
		stagingDesc.debugName = "Fog/ProbePixelStaging";
		m_ProbePixelStaging = m_Device->createStagingTexture( stagingDesc, nvrhi::CpuAccessMode::Read );

		// V5: the pixel behind the translucents
		desc.debugName = "Fog/ProbePixelLate";
		m_ProbePixelLate = m_Device->createTexture( desc );
		stagingDesc.debugName = "Fog/ProbePixelLateStaging";
		m_ProbePixelLateStaging = m_Device->createStagingTexture( stagingDesc, nvrhi::CpuAccessMode::Read );
	}

	for( int c = 0; c < FROXEL_PROBE_COLUMNS; c++ )
	{
		for( int k = 0; k < m_ProbeSlices; k++ )
		{
			commandList->copyTexture( m_ProbeStrip, nvrhi::TextureSlice().setOrigin( k, c, 0 ).setSize( 1, 1, 1 ),
									  m_Integrated, nvrhi::TextureSlice().setOrigin( m_ProbeColumn[c][0], m_ProbeColumn[c][1], k ).setSize( 1, 1, 1 ) );
		}
	}
	// V4: the media volume's same three columns, where the media pass ran
	if( m_ProbeMedia )
	{
		if( !m_ProbeMediaStrip || ( int )m_ProbeMediaStrip->getDesc().width != m_ProbeSlices )
		{
			nvrhi::TextureDesc desc = m_ProbeStrip->getDesc();
			desc.debugName = "Fog/ProbeMediaStrip";
			m_ProbeMediaStrip = m_Device->createTexture( desc );
			nvrhi::TextureDesc stagingDesc;
			stagingDesc.dimension = nvrhi::TextureDimension::Texture3D;
			stagingDesc.width = m_ProbeSlices;
			stagingDesc.height = FROXEL_PROBE_COLUMNS;
			stagingDesc.depth = 1;
			stagingDesc.format = nvrhi::Format::RGBA16_FLOAT;
			stagingDesc.debugName = "Fog/ProbeMediaStaging";
			m_ProbeMediaStaging = m_Device->createStagingTexture( stagingDesc, nvrhi::CpuAccessMode::Read );
		}
		for( int c = 0; c < FROXEL_PROBE_COLUMNS; c++ )
		{
			for( int k = 0; k < m_ProbeSlices; k++ )
			{
				commandList->copyTexture( m_ProbeMediaStrip, nvrhi::TextureSlice().setOrigin( k, c, 0 ).setSize( 1, 1, 1 ),
										  m_Media, nvrhi::TextureSlice().setOrigin( m_ProbeColumn[c][0], m_ProbeColumn[c][1], k ).setSize( 1, 1, 1 ) );
			}
		}
	}
	m_ProbeStaged = false;
	m_ProbeHasPixel = false;
	m_ProbeHasPixelLate = false;
	m_ProbeLateColor = NULL;
	m_ProbeLateView = NULL;
}

/*
========================
VolumetricFogPass::ProbeStage

The probe's second half, behind the apply of the view the probe started in: the centre pixel of the view's
colour target as the apply left it ( under r_volumetricFogDebug 1 that is the transmittance to the pixel ) goes
through a texture of one pixel into a staging texture of its own, and the strip into its staging texture.
========================
*/
void VolumetricFogPass::ProbeStage( nvrhi::ICommandList* commandList, nvrhi::ITexture* color, const viewDef_t* viewDef )
{
	// TRACK J ( WP-J17 ): a multisampled colour is not copied a pixel at a time; the probe reads its strips alone there
	if( color->getDesc().format == nvrhi::Format::RGBA16_FLOAT && color->getDesc().sampleCount == 1 )
	{
		const int centreX = ( viewDef->viewport.x1 + viewDef->viewport.x2 + 1 ) / 2;
		const int centreY = ( viewDef->viewport.y1 + viewDef->viewport.y2 + 1 ) / 2;
		commandList->copyTexture( m_ProbePixel, nvrhi::TextureSlice(),
								  color, nvrhi::TextureSlice().setOrigin( centreX, centreY, 0 ).setSize( 1, 1, 1 ) );
		commandList->copyTexture( m_ProbePixelStaging, nvrhi::TextureSlice(), m_ProbePixel, nvrhi::TextureSlice() );
		m_ProbeHasPixel = true;
		m_ProbeLateColor = color;			// V5: ProbeStageTranslucent reads it again behind the translucents
		m_ProbeLateView = viewDef;
	}
	commandList->copyTexture( m_ProbeStaging, nvrhi::TextureSlice(), m_ProbeStrip, nvrhi::TextureSlice() );
	if( m_ProbeMedia )
	{
		commandList->copyTexture( m_ProbeMediaStaging, nvrhi::TextureSlice(), m_ProbeMediaStrip, nvrhi::TextureSlice() );
	}
	m_ProbeStaged = true;
}

/*
========================
VolumetricFogPass::ProbeRead

Prints the probe: per column the transmittance and the in-scatter of some slices, and how far every slice is
from the closed form of a uniform medium along the column's ray, worked out here in double precision:
T = exp( -sigma_t * far * | dir | ) and in-scatter = sigma_s * L / sigma_t * ( 1 - T ). With the furnace radiance
L and albedo 1 the in-scatter must be L * ( 1 - T ): the fog furnace. A fog that is lit ( V2: no furnace ) has no
closed form for its in-scatter: its three channels are printed as they are, for every slice of the centre column.
Then the picture's centre pixel as the apply left it, and the GPU time of the fog's two blocks as the engine last
measured them.
========================
*/
void VolumetricFogPass::ProbeRead()
{
	if( !m_ProbeStaged )
	{
		common->Printf( "fogprobe: the probe's view had no apply, nothing was read\n" );
		return;
	}

	size_t rowPitch = 0;
	const byte* data = ( const byte* )m_Device->mapStagingTexture( m_ProbeStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );
	if( data == NULL )
	{
		common->Printf( "fogprobe: the read-back failed\n" );
		return;
	}
	// whether the probe's view read the history or cut it ( a camera cut, another grid, a flip of r_volumetricFogMedia: the
	// gate's check of the cut, which the probe's values cannot show in a still view )
	common->Printf( "fogprobe: the history was %s\n", m_ProbeHistory ? "read" : "cut" );

	const double step = m_ProbeSliceStep;
	if( m_ProbeMedia )
	{
		// V4: the media pass ran: the closed form is worked out slab by slab from the medium the CPU finds at each slice's
		// sample ( ProbeMedia ), and the media volume is printed beside it
		ProbeReadMedia( data, rowPitch );
	}
	else
	{
		common->Printf( "fogprobe: %d slices, far end %.1f, sigma_t %.6g, sigma_s * L %.6g\n", m_ProbeSlices,
						FroxelCpuSliceFar( ( double )m_ProbeSlices - 1.0, FROXEL_SLICE_BIAS, step, m_ProbeWarpParms, m_ProbeWarpSeg ), m_ProbeSigmaT, m_ProbeSource );
		if( m_ProbeFogLights )
		{
			common->Printf( "fogprobe: the view took fog lights: the closed forms of the slices below are the global fog's alone ( V5, consultant CN3-5 )\n" );
		}
		if( m_ProbeLit )
		{
			common->Printf( "fogprobe: lit by the ambient light and %d light records, %d of which the fog can take ( r_volumetricFogCull %d ), sigma_s %.6g; the in-scatter has no closed form\n", m_ProbeRecords, m_ProbeTakeable, m_ProbeCull, m_ProbeSigmaS );
		}
		for( int c = 0; c < FROXEL_PROBE_COLUMNS; c++ )
		{
			const halfFloat_t* row = ( const halfFloat_t* )( data + c * rowPitch );
			const double lateralX = ( m_ProbeColumn[c][0] + 0.5 ) * m_ProbeRayParms.x - m_ProbeRayParms.z;
			const double lateralY = ( m_ProbeColumn[c][1] + 0.5 ) * m_ProbeRayParms.y - m_ProbeRayParms.w;
			const double rayLength = sqrt( 1.0 + lateralX * lateralX + lateralY * lateralY );

			double maxErrorT = 0.0;
			double maxErrorS = 0.0;
			for( int k = 0; k < m_ProbeSlices; k++ )
			{
				const double farFace = FroxelCpuSliceFar( ( double )k, FROXEL_SLICE_BIAS, step, m_ProbeWarpParms, m_ProbeWarpSeg );
				const double length = farFace * rayLength;
				const double wantT = exp( -m_ProbeSigmaT * length );
				const double wantS = ( m_ProbeSigmaT > 0.0f ) ? m_ProbeSource / m_ProbeSigmaT * ( 1.0 - wantT ) : m_ProbeSource * length;
				const double gotS = F16toF32( row[k * 4 + 0] );
				const double gotT = F16toF32( row[k * 4 + 3] );
				maxErrorT = Max( maxErrorT, fabs( gotT - wantT ) );
				maxErrorS = Max( maxErrorS, fabs( gotS - wantS ) );
				if( m_ProbeLit )
				{
					if( c == 0 || k < 2 || ( ( k + 1 ) & k ) == 0 || k == m_ProbeSlices - 1 )
					{
						common->Printf( "fogprobe:   column %d,%d slice %2d far %8.2f  T %.5f ( closed form %.5f )  lit in-scatter %.6f %.6f %.6f\n",
										m_ProbeColumn[c][0], m_ProbeColumn[c][1], k, farFace, gotT, wantT, gotS, F16toF32( row[k * 4 + 1] ), F16toF32( row[k * 4 + 2] ) );
					}
				}
				else if( k < 2 || ( ( k + 1 ) & k ) == 0 || k == m_ProbeSlices - 1 )
				{
					common->Printf( "fogprobe:   column %d,%d slice %2d far %8.2f  T %.5f ( closed form %.5f )  in-scatter %.5f ( %.5f )\n",
									m_ProbeColumn[c][0], m_ProbeColumn[c][1], k, farFace, gotT, wantT, gotS, wantS );
				}
			}
			if( m_ProbeFogLights )
			{
				// V5: the closed forms above are the global fog's alone; the fog lights the inject took are not in them
				common->Printf( "fogprobe: column %d,%d ray length %.5f: the view took fog lights, which the closed form leaves out: no error is judged\n",
								m_ProbeColumn[c][0], m_ProbeColumn[c][1], rayLength );
			}
			else if( m_ProbeLit )
			{
				common->Printf( "fogprobe: column %d,%d ray length %.5f: largest error of T %.6f\n",
								m_ProbeColumn[c][0], m_ProbeColumn[c][1], rayLength, maxErrorT );
			}
			else
			{
				common->Printf( "fogprobe: column %d,%d ray length %.5f: largest error of T %.6f, of the in-scatter %.6f\n",
								m_ProbeColumn[c][0], m_ProbeColumn[c][1], rayLength, maxErrorT, maxErrorS );
			}
		}
	}
	m_Device->unmapStagingTexture( m_ProbeStaging );

	if( m_ProbeHasPixel )
	{
		const halfFloat_t* pixel = ( const halfFloat_t* )m_Device->mapStagingTexture( m_ProbePixelStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );
		if( pixel != NULL )
		{
			common->Printf( "fogprobe: the picture's centre pixel behind the apply: %.5f %.5f %.5f\n", F16toF32( pixel[0] ), F16toF32( pixel[1] ), F16toF32( pixel[2] ) );
			m_Device->unmapStagingTexture( m_ProbePixelStaging );
		}
	}
	if( m_ProbeHasPixelLate )
	{
		const halfFloat_t* pixel = ( const halfFloat_t* )m_Device->mapStagingTexture( m_ProbePixelLateStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );
		if( pixel != NULL )
		{
			common->Printf( "fogprobe: the picture's centre pixel behind the translucents: %.5f %.5f %.5f ( r_volumetricFogTranslucent %d )\n", F16toF32( pixel[0] ), F16toF32( pixel[1] ), F16toF32( pixel[2] ), r_volumetricFogTranslucent.GetInteger() );
			m_Device->unmapStagingTexture( m_ProbePixelLateStaging );
		}
	}

	// the GPU time of the fog's two blocks as the engine last measured them ( the HUD's "Volumetrics" and "Fog apply" )
	common->Printf( "fogprobe: GPU microseconds: Volumetrics %d, Fog apply %d\n", ( int )commonLocal.GetRendererGpuVolumetricsMicroseconds(), ( int )commonLocal.GetRendererGpuVolumetricsApplyMicroseconds() );
	// V6 ( row 182 ): the zones of the same frame, and the block less its five kernels ( the records' copy, the probe's copies,
	// the gaps ); both NUM_FRAME_DATA frames old, so a cvar flipped on shows zeros for the first frames ( review CN1-5 )
	if( r_volumetricFogZones.GetBool() )
	{
		const uint64* zone = commonLocal.GetRendererGpuFogZoneMicroseconds();
		const int kernels = ( int )( zone[ FOG_ZONE_COLUMNS ] + zone[ FOG_ZONE_MEDIA ] + zone[ FOG_ZONE_INJECT ] + zone[ FOG_ZONE_RESOLVE ] + zone[ FOG_ZONE_INTEGRATE ] );
		const int block = ( int )commonLocal.GetRendererGpuVolumetricsMicroseconds();
		common->Printf( "fogprobe: GPU zones: sky %d, columns %d, media %d, inject %d, resolve %d, integrate %d; kernels %d of Volumetrics %d, other %d\n",
						( int )zone[ FOG_ZONE_SKY ], ( int )zone[ FOG_ZONE_COLUMNS ], ( int )zone[ FOG_ZONE_MEDIA ], ( int )zone[ FOG_ZONE_INJECT ], ( int )zone[ FOG_ZONE_RESOLVE ],
						( int )zone[ FOG_ZONE_INTEGRATE ], kernels, block, block - kernels );
	}
}

/*
========================
VolumetricFogPass::BuildDepthWarp

WP-R4: group the view's bounded fog volumes into at most 4 quantized/hysteretic depth clusters separated by zero-density
guard slices, so active depth bands receive higher slice resolution while keeping uniform log fallback on blanket/full-range views.
========================
*/
static double FroxelWarpIntervalLogGap( float hiA, float loB, double bias )
{
	return log( ( Max( ( double )loB, ( double )hiA ) + bias ) / ( ( double )hiA + bias ) );
}

void VolumetricFogPass::BuildDepthWarp( const viewDef_t* viewDef, froxelConstants_t& constants, bool allowWarp, float farEnd, int gridSlices, bool historyValid )
{
	m_WarpParms.Zero();
	memset( m_WarpSeg, 0, sizeof( m_WarpSeg ) );
	constants.warpParms.Zero();
	memset( constants.warpSeg, 0, sizeof( constants.warpSeg ) );
	if( historyValid )
	{
		constants.prevWarpParms = m_PrevWarpParms;
		memcpy( constants.prevWarpSeg, m_PrevWarpSeg, sizeof( constants.prevWarpSeg ) );
	}
	else
	{
		constants.prevWarpParms.Zero();
		memset( constants.prevWarpSeg, 0, sizeof( constants.prevWarpSeg ) );
		m_PrevClusterCount = 0;
	}
	if( !allowWarp || farEnd <= FROXEL_SLICE_BIAS || gridSlices < 16 )
	{
		m_PrevClusterCount = 0;
		return;
	}
	const froxelView_t* fv = viewDef->froxelView;
	const int numBounds = ( fv != NULL && fv->fogBounds != NULL ) ? fv->numFogBounds : 0;
	// Match BoundsBox completeness: all fog lights in takeMask must appear in fv->fogBounds
	{
		const int maskRecords = Min( Min( ( int )constants.gridSize.w, viewDef->numRecordLights ), MAX_RECORD_LIGHTS );
		int entry = 0;
		for( int r = 1; r < maskRecords; r++ )
		{
			if( ( constants.takeMask[r >> 5] & ( 1u << ( r & 31 ) ) ) == 0 || ( viewDef->recordLights[r].flags & RLF_FOGLIGHT ) == 0 )
			{
				continue;
			}
			while( entry < numBounds && ( int )fv->fogBounds[2 * entry].w < r )
			{
				entry++;
			}
			if( !( entry < numBounds && ( int )fv->fogBounds[2 * entry].w == r ) )
			{
				m_PrevClusterCount = 0;
				return;
			}
		}
	}
	const idVec3 eye( constants.viewOrigin.x, constants.viewOrigin.y, constants.viewOrigin.z );
	const idVec3 forward( constants.viewForward.x, constants.viewForward.y, constants.viewForward.z );
	float intervals[256][2];
	int numIntervals = 0;
	bool intervalOverflow = false;
	auto addDepthBox = [&]( const idVec3& lo, const idVec3& hi )
	{
		float dMin = idMath::INFINITUM;
		float dMax = -idMath::INFINITUM;
		for( int c = 0; c < 8; c++ )
		{
			const idVec3 v( ( c & 1 ) ? hi.x : lo.x, ( c & 2 ) ? hi.y : lo.y, ( c & 4 ) ? hi.z : lo.z );
			const float d = ( v - eye ) * forward;
			dMin = Min( dMin, d );
			dMax = Max( dMax, d );
		}
		const float dLo = Max( 0.0f, dMin );
		const float dHi = Min( farEnd, dMax );
		if( dHi <= dLo + 0.01f )
		{
			return;
		}
		const float qLo = Max( 0.0f, idMath::Floor( dLo / 16.0f ) * 16.0f );
		const float qHi = Min( farEnd, idMath::Ceil( dHi / 16.0f ) * 16.0f );
		if( qHi > qLo + 0.01f )
		{
			if( numIntervals < 256 )
			{
				intervals[ numIntervals ][0] = qLo;
				intervals[ numIntervals ][1] = qHi;
				numIntervals++;
			}
			else
			{
				intervalOverflow = true;
			}
		}
	};
	for( int i = 0; i < numBounds && !intervalOverflow; i++ )
	{
		addDepthBox( fv->fogBounds[2 * i].ToVec3(), fv->fogBounds[2 * i + 1].ToVec3() );
	}
	if( !intervalOverflow && m_LayersOn && viewDef->mediaView != NULL )
	{
		const idVec3d& o = viewDef->renderOrigin;
		for( int v = 0; v < viewDef->mediaView->numVolumes && !intervalOverflow; v++ )
		{
			if( v == viewDef->mediaView->blanket )
			{
				m_PrevClusterCount = 0;
				return;
			}
			const int* sr = ( viewDef->mediaView->screenRects != NULL ) ? &viewDef->mediaView->screenRects[4 * v] : NULL;
			const idBounds& b = viewDef->mediaView->worldBounds[v];
			const idVec3 lo( ( float )( b[0].x - o.x ), ( float )( b[0].y - o.y ), ( float )( b[0].z - o.z ) );
			const idVec3 hi( ( float )( b[1].x - o.x ), ( float )( b[1].y - o.y ), ( float )( b[1].z - o.z ) );
			float boxFar = 0.0f;
			for( int c = 0; c < 8; c++ )
			{
				boxFar = Max( boxFar, ( idVec3( ( c & 1 ) ? hi.x : lo.x, ( c & 2 ) ? hi.y : lo.y, ( c & 4 ) ? hi.z : lo.z ) - eye ) * forward );
			}
			const float pad = Min( boxFar * Max( constants.rayParms.x, constants.rayParms.y ), 0.5f * FroxelMediaLayers::MAX_FOOTPRINT ) + 0.01f;
			const idVec3 pLo = lo - idVec3( pad, pad, pad );
			const idVec3 pHi = hi + idVec3( pad, pad, pad );
			// Only intersect against portal screenRect when sr holds a valid rect (sr[0] <= sr[2]); {1,1,0,0} means unclipped placement
			if( sr != NULL && sr[0] <= sr[2] && m_ColumnPixels > 0 && constants.rayParms.x > 0.0f && constants.rayParms.y > 0.0f && constants.skipParms.w > 0.0f )
			{
				const idVec3 right( constants.viewRight.x, constants.viewRight.y, constants.viewRight.z );
				const idVec3 up( constants.viewUp.x, constants.viewUp.y, constants.viewUp.z );
				const float clipDepth = 0.5f * FROXEL_SLICE_BIAS * ( idMath::Exp( 0.5f * m_SliceStep ) - 1.0f );
				idVec3 corner[8];
				float cornerD[8];
				for( int c = 0; c < 8; c++ )
				{
					corner[c] = idVec3( ( c & 1 ) ? pHi.x : pLo.x, ( c & 2 ) ? pHi.y : pLo.y, ( c & 4 ) ? pHi.z : pLo.z ) - eye;
					cornerD[c] = corner[c] * forward;
				}
				float cMin = idMath::INFINITUM, cMax = -idMath::INFINITUM, rMin = idMath::INFINITUM, rMax = -idMath::INFINITUM;
				for( int c = 0; c < 8; c++ )
				{
					if( cornerD[c] >= clipDepth )
					{
						cMin = Min( cMin, ( ( corner[c] * right ) / cornerD[c] + constants.rayParms.z ) / constants.rayParms.x );
						cMax = Max( cMax, ( ( corner[c] * right ) / cornerD[c] + constants.rayParms.z ) / constants.rayParms.x );
						rMin = Min( rMin, ( -( corner[c] * up ) / cornerD[c] + constants.rayParms.w ) / constants.rayParms.y );
						rMax = Max( rMax, ( -( corner[c] * up ) / cornerD[c] + constants.rayParms.w ) / constants.rayParms.y );
					}
					for( int axis = 1; axis < 8; axis <<= 1 )
					{
						const int d = c | axis;
						if( d != c && ( cornerD[c] >= clipDepth ) != ( cornerD[d] >= clipDepth ) )
						{
							const float t = ( clipDepth - cornerD[c] ) / ( cornerD[d] - cornerD[c] );
							const idVec3 e = corner[c] + t * ( corner[d] - corner[c] );
							cMin = Min( cMin, ( ( e * right ) / clipDepth + constants.rayParms.z ) / constants.rayParms.x );
							cMax = Max( cMax, ( ( e * right ) / clipDepth + constants.rayParms.z ) / constants.rayParms.x );
							rMin = Min( rMin, ( -( e * up ) / clipDepth + constants.rayParms.w ) / constants.rayParms.y );
							rMax = Max( rMax, ( -( e * up ) / clipDepth + constants.rayParms.w ) / constants.rayParms.y );
						}
					}
				}
				const float side = ( float )m_ColumnPixels;
				const float viewHeightF = constants.skipParms.w;
				cMin = Max( cMin, sr[0] / side );
				cMax = Min( cMax, ( sr[2] + 1 ) / side );
				rMin = Max( rMin, ( viewHeightF - 1.0f - sr[3] ) / side );
				rMax = Min( rMax, ( viewHeightF - sr[1] ) / side );
				if( cMin > cMax || rMin > rMax )
				{
					continue;
				}
			}
			addDepthBox( pLo, pHi );
		}
	}
	if( numIntervals == 0 || intervalOverflow )
	{
		m_PrevClusterCount = 0;
		return;
	}
	for( int i = 1; i < numIntervals; i++ )
	{
		const float lo = intervals[i][0];
		const float hi = intervals[i][1];
		int j = i - 1;
		while( j >= 0 && ( intervals[j][0] > lo || ( intervals[j][0] == lo && intervals[j][1] > hi ) ) )
		{
			intervals[j + 1][0] = intervals[j][0];
			intervals[j + 1][1] = intervals[j][1];
			j--;
		}
		intervals[j + 1][0] = lo;
		intervals[j + 1][1] = hi;
	}
	float clusters[256][2];
	int numClusters = 0;
	for( int i = 0; i < numIntervals; i++ )
	{
		if( numClusters > 0 && intervals[i][0] <= clusters[ numClusters - 1 ][1] + 32.0f )
		{
			clusters[ numClusters - 1 ][1] = Max( clusters[ numClusters - 1 ][1], intervals[i][1] );
		}
		else
		{
			clusters[ numClusters ][0] = intervals[i][0];
			clusters[ numClusters ][1] = intervals[i][1];
			numClusters++;
		}
	}
	const double bias = ( double )FROXEL_SLICE_BIAS;
	while( numClusters > 4 )
	{
		int best = 0;
		double bestGap = 1e30;
		for( int i = 0; i < numClusters - 1; i++ )
		{
			const double gap = FroxelWarpIntervalLogGap( clusters[i][1], clusters[i + 1][0], bias );
			if( gap < bestGap )
			{
				bestGap = gap;
				best = i;
			}
		}
		clusters[ best ][1] = Max( clusters[ best ][1], clusters[ best + 1 ][1] );
		for( int i = best + 1; i < numClusters - 1; i++ )
		{
			clusters[i][0] = clusters[i + 1][0];
			clusters[i][1] = clusters[i + 1][1];
		}
		numClusters--;
	}
	const double totalLog = log( 1.0 + ( double )farEnd / bias );
	double activeLog = 0.0;
	for( int c = 0; c < numClusters; c++ )
	{
		activeLog += log( ( ( double )clusters[c][1] + bias ) / ( ( double )clusters[c][0] + bias ) );
	}
	if( activeLog >= 0.85 * totalLog || activeLog <= 1e-6 )
	{
		m_PrevClusterCount = 0;
		return;
	}
	if( historyValid && m_PrevClusterCount == numClusters )
	{
		bool keepPrev = true;
		for( int c = 0; c < numClusters; c++ )
		{
			const double curW = Max( log( ( ( double )clusters[c][1] + bias ) / ( ( double )clusters[c][0] + bias ) ), 1e-6 );
			const double prevW = Max( log( ( ( double )m_PrevClusters[c][1] + bias ) / ( ( double )m_PrevClusters[c][0] + bias ) ), 1e-6 );
			if( clusters[c][0] < m_PrevClusters[c][0] || clusters[c][1] > m_PrevClusters[c][1] || prevW > 1.25 * curW )
			{
				keepPrev = false;
				break;
			}
		}
		if( keepPrev )
		{
			for( int c = 0; c < numClusters; c++ )
			{
				clusters[c][0] = m_PrevClusters[c][0];
				clusters[c][1] = m_PrevClusters[c][1];
			}
		}
	}
	struct warpBuildSeg_t
	{
		float	lo;
		float	hi;
		bool	isCluster;
		double	logW;
		int		slices;
	};
	warpBuildSeg_t segs[9];
	int numSegs = 0;
	float pos = 0.0f;
	for( int c = 0; c < numClusters; c++ )
	{
		if( clusters[c][0] > pos + 0.01f )
		{
			segs[ numSegs ].lo = pos;
			segs[ numSegs ].hi = clusters[c][0];
			segs[ numSegs ].isCluster = false;
			segs[ numSegs ].logW = 0.0;
			segs[ numSegs ].slices = ( pos > 0.01f && gridSlices >= 32 ) ? 2 : 1;
			numSegs++;
		}
		const double w = Max( log( ( ( double )clusters[c][1] + bias ) / ( ( double )clusters[c][0] + bias ) ), 1e-6 );
		segs[ numSegs ].lo = clusters[c][0];
		segs[ numSegs ].hi = clusters[c][1];
		segs[ numSegs ].isCluster = true;
		segs[ numSegs ].logW = w;
		segs[ numSegs ].slices = 2;
		numSegs++;
		pos = clusters[c][1];
	}
	if( farEnd > pos + 0.01f )
	{
		segs[ numSegs ].lo = pos;
		segs[ numSegs ].hi = farEnd;
		segs[ numSegs ].isCluster = false;
		segs[ numSegs ].logW = 0.0;
		segs[ numSegs ].slices = 1;
		numSegs++;
	}
	if( numSegs <= 1 )
	{
		m_PrevClusterCount = 0;
		return;
	}
	int usedSlices = 0;
	double sumClusterLog = 0.0;
	for( int s = 0; s < numSegs; s++ )
	{
		usedSlices += segs[s].slices;
		if( segs[s].isCluster )
		{
			sumClusterLog += segs[s].logW;
		}
	}
	if( usedSlices > gridSlices || sumClusterLog <= 1e-6 )
	{
		m_PrevClusterCount = 0;
		return;
	}
	m_PrevClusterCount = numClusters;
	for( int c = 0; c < numClusters; c++ )
	{
		m_PrevClusters[c][0] = clusters[c][0];
		m_PrevClusters[c][1] = clusters[c][1];
	}
	const int remSlices = gridSlices - usedSlices;
	double remFrac[9] = {};
	int clusterSegIdx[4] = {};
	int numClusterSegs = 0;
	int extraUsed = 0;
	for( int s = 0; s < numSegs; s++ )
	{
		if( segs[s].isCluster )
		{
			const double exact = ( double )remSlices * ( segs[s].logW / sumClusterLog );
			const int whole = ( int )floor( exact );
			segs[s].slices += whole;
			extraUsed += whole;
			remFrac[ numClusterSegs ] = exact - ( double )whole;
			clusterSegIdx[ numClusterSegs ] = s;
			numClusterSegs++;
		}
	}
	int leftover = remSlices - extraUsed;
	while( leftover > 0 && numClusterSegs > 0 )
	{
		int best = 0;
		for( int i = 1; i < numClusterSegs; i++ )
		{
			if( remFrac[i] > remFrac[ best ] )
			{
				best = i;
			}
		}
		segs[ clusterSegIdx[ best ] ].slices++;
		remFrac[ best ] = -1.0;
		leftover--;
	}
	int uCur = 0;
	for( int s = 0; s < numSegs; s++ )
	{
		const double dStart = ( double )segs[s].lo;
		const double dEnd = ( double )segs[s].hi;
		const double stepL = Max( 1e-6, ( log( dEnd + bias ) - log( dStart + bias ) ) / ( double )segs[s].slices );
		m_WarpSeg[s].Set( ( float )uCur, ( float )dStart, ( float )stepL, ( float )( 1.0 / stepL ) );
		uCur += segs[s].slices;
	}
	m_WarpParms.Set( ( float )numSegs, FROXEL_SLICE_BIAS, m_SliceStep, ( float )numClusters );
	constants.warpParms = m_WarpParms;
	memcpy( constants.warpSeg, m_WarpSeg, sizeof( constants.warpSeg ) );
}

/*
========================
VolumetricFogPass::BoundsBox

V8 ( B0, B2, B4; CF1 sections 1 and 5 ): where the view's bounded media can be seen, for the fog set's lookup and the apply's
scissor ( B2 ) and the kernels' box ( B4 ). Called by Render once the kernels' constants are set, with m_BoundsOn saying whether
the view may be bounded at all. The froxels that can hold a medium are those whose centre lies in a listed box
( froxelView_t::fogBounds: the fog lights the frontend left to the froxel fog; the inject takes a fog light's medium at the
froxel's centre ); every other froxel resolves to clear air, so a clear column integrates to exactly ( 0, 0, 0, 1 ), and so do
the slices in front of the nearest box. A listed box is cut by a plane across the view in front of every froxel's centre
( V8f, review O2-8: before, a corner less than a unit in front of the eye left the view unbounded ); its part beyond the plane
is a convex solid in front of the eye, whose columns, rows and slices are those of its vertices: the box's corners beyond the
plane and the points where its twelve edges cross it ( the kernels' own ray, inverted, and the slice along the view axis ).
The rectangle in the fog view's screen UV holds the columns and rows the vertices' rays reach and two more each side; the
first slice is the nearest vertex's less one. Every fog light the inject takes must have its entry
( its record's index ), or nothing is bounded: the frontend and the pass read the cvars a frame apart, and the take mask may
hold fewer records than the frontend's list
========================
*/
void VolumetricFogPass::BoundsBox( const viewDef_t* viewDef, const froxelConstants_t& constants, int viewWidth, int viewHeight, int fillWidth, int fillHeight )
{
	const froxelView_t* fv = viewDef->froxelView;
	const int numBounds = ( fv != NULL && fv->fogBounds != NULL ) ? fv->numFogBounds : 0;
	if( m_BoundsOn )
	{
		// every fog light the inject takes ( its bit in the take mask ) has its entry; the entries are in ascending records
		const int maskRecords = Min( Min( ( int )constants.gridSize.w, viewDef->numRecordLights ), MAX_RECORD_LIGHTS );
		int entry = 0;
		for( int r = 1; r < maskRecords && m_BoundsOn; r++ )
		{
			if( ( constants.takeMask[r >> 5] & ( 1u << ( r & 31 ) ) ) == 0 || ( viewDef->recordLights[r].flags & RLF_FOGLIGHT ) == 0 )
			{
				continue;
			}
			while( entry < numBounds && ( int )fv->fogBounds[2 * entry].w < r )
			{
				entry++;
			}
			m_BoundsOn = ( entry < numBounds && ( int )fv->fogBounds[2 * entry].w == r );
		}
	}
	if( !m_BoundsOn )
	{
		return;
	}
	const idVec3 eye( constants.viewOrigin.x, constants.viewOrigin.y, constants.viewOrigin.z );
	const idVec3 forward( constants.viewForward.x, constants.viewForward.y, constants.viewForward.z );
	const idVec3 right( constants.viewRight.x, constants.viewRight.y, constants.viewRight.z );
	const idVec3 up( constants.viewUp.x, constants.viewUp.y, constants.viewUp.z );
	if( !( constants.rayParms.x > 0.0f && constants.rayParms.y > 0.0f ) )
	{
		m_BoundsOn = false;				// a degenerate projection ( review QR3-b ): no column can be found
		return;
	}
	// V8f ( review O2-8 ): the plane that cuts the boxes, at half the first slice's centre: every froxel's centre ( FroxelCentre,
	// where the inject takes a fog light's medium ) lies beyond it
	const float clipDepth = 0.5f * ( float )FroxelCpuSliceFar( -0.5, FROXEL_SLICE_BIAS, m_SliceStep, constants.warpParms, constants.warpSeg );
	float columnMin = idMath::INFINITUM, columnMax = -idMath::INFINITUM;
	float rowMin = idMath::INFINITUM, rowMax = -idMath::INFINITUM;
	float nearest = idMath::INFINITUM;
	float farthest = 0.0f;		// V8 ( B4 )
	int numPoints = 0;
	// ---- TRACK M ( WP-M1b ): one listed box's vertices beyond a plane across the view, as a lambda, for the fog lights' boxes and
	// the placed volumes' ( the loop's body before track M, unchanged but for its arguments ) ----
	auto addBox = [&]( const idVec3 & lo, const idVec3 & hi, const float clipDepth )
	{
		idVec3 corner[8];
		float cornerDepth[8];
		for( int c = 0; c < 8; c++ )
		{
			corner[c] = idVec3( ( c & 1 ) ? hi.x : lo.x, ( c & 2 ) ? hi.y : lo.y, ( c & 4 ) ? hi.z : lo.z ) - eye;
			cornerDepth[c] = corner[c] * forward;
		}
		// the vertices of the box's part beyond the plane: its corners there and its edges' crossings ( at most 8 + 12 )
		idVec3 point[20];
		float pointDepth[20];
		int n = 0;
		for( int c = 0; c < 8; c++ )
		{
			if( cornerDepth[c] >= clipDepth )
			{
				point[n] = corner[c];
				pointDepth[n] = cornerDepth[c];
				n++;
			}
			for( int axis = 1; axis < 8; axis <<= 1 )
			{
				const int d = c | axis;
				if( d != c && ( cornerDepth[c] >= clipDepth ) != ( cornerDepth[d] >= clipDepth ) )
				{
					const float t = ( clipDepth - cornerDepth[c] ) / ( cornerDepth[d] - cornerDepth[c] );
					point[n] = corner[c] + t * ( corner[d] - corner[c] );
					pointDepth[n] = clipDepth;
					n++;
				}
			}
		}
		for( int p = 0; p < n; p++ )
		{
			const idVec3& v = point[p];
			const float depth = pointDepth[p];
			// the kernels' ray: lateral = ( column + 0.5 ) * rayParms.xy - rayParms.zw, ray = forward + lateral.x right - lateral.y up
			const float column = ( ( v * right ) / depth + constants.rayParms.z ) / constants.rayParms.x;
			const float row = ( -( v * up ) / depth + constants.rayParms.w ) / constants.rayParms.y;
			columnMin = Min( columnMin, column );
			columnMax = Max( columnMax, column );
			rowMin = Min( rowMin, row );
			rowMax = Max( rowMax, row );
			nearest = Min( nearest, depth );
			farthest = Max( farthest, depth );
		}
		numPoints += n;
	};
	for( int i = 0; i < numBounds; i++ )
	{
		addBox( fv->fogBounds[2 * i].ToVec3(), fv->fogBounds[2 * i + 1].ToVec3(), clipDepth );
	}
	// the placed volumes' padded bounds: their layers are summed over each slice from its near face, so the plane is at the eye
	// ( proposal 13, B6: a near clip at 0, a hundredth of a unit )
	if( m_LayersOn && viewDef->mediaView != NULL )
	{
		const idVec3d& o = viewDef->renderOrigin;
		for( int v = 0; v < viewDef->mediaView->numVolumes; v++ )
		{
			// TRACK M ( WP-B1 ): the blanket's box is its screen box from the portal areas ( the visible areas whose floor lies under its
			// top and tail's end; through one doorway, the doorway ), over every depth; its world box is the map
			if( v == viewDef->mediaView->blanket && m_ColumnPixels > 0 )
			{
				const int* r = viewDef->mediaView->blanketRect;
				const float side = ( float )m_ColumnPixels;
				columnMin = Min( columnMin, r[0] / side );
				columnMax = Max( columnMax, ( r[2] + 1 ) / side );
				rowMin = Min( rowMin, ( viewHeight - 1 - r[3] ) / side );		// the scissor counts y from the bottom, the grid's rows from the top
				rowMax = Max( rowMax, ( viewHeight - r[1] ) / side );
				nearest = Min( nearest, clipDepth );
				farthest = Max( farthest, 1e9f );		// past the grid's last slice
				numPoints += 2;
				continue;
			}
			const idBounds& b = viewDef->mediaView->worldBounds[v];
			idVec3 lo( ( float )( b[0].x - o.x ), ( float )( b[0].y - o.y ), ( float )( b[0].z - o.z ) );
			idVec3 hi( ( float )( b[1].x - o.x ), ( float )( b[1].y - o.y ), ( float )( b[1].z - o.z ) );
			// grown by half the widest footprint the kernel widens a layer's softness by at the box's far corner
			float farDepth = 0.0f;
			for( int c = 0; c < 8; c++ )
			{
				farDepth = Max( farDepth, ( idVec3( ( c & 1 ) ? hi.x : lo.x, ( c & 2 ) ? hi.y : lo.y, ( c & 4 ) ? hi.z : lo.z ) - eye ) * forward );
			}
			const float pad = Min( farDepth * Max( constants.rayParms.x, constants.rayParms.y ), 0.5f * FroxelMediaLayers::MAX_FOOTPRINT ) + 0.01f;
			// TRACK M ( WP-B1 ): a placement's box is cut by its screen box from the portal areas ( through one doorway, the doorway )
			const int* sr = ( viewDef->mediaView->screenRects != NULL ) ? &viewDef->mediaView->screenRects[4 * v] : NULL;
			if( sr != NULL && sr[0] <= sr[2] && m_ColumnPixels > 0 )
			{
				const float keep[4] = { columnMin, columnMax, rowMin, rowMax };
				const float keepDepth[2] = { nearest, farthest };
				const int keepPoints = numPoints;
				columnMin = rowMin = idMath::INFINITUM;
				columnMax = rowMax = -idMath::INFINITUM;
				addBox( lo - idVec3( pad, pad, pad ), hi + idVec3( pad, pad, pad ), 0.01f );
				const float side = ( float )m_ColumnPixels;
				columnMin = Max( columnMin, sr[0] / side );
				columnMax = Min( columnMax, ( sr[2] + 1 ) / side );
				rowMin = Max( rowMin, ( viewHeight - 1 - sr[3] ) / side );
				rowMax = Min( rowMax, ( viewHeight - sr[1] ) / side );
				if( columnMin > columnMax || rowMin > rowMax )
				{
					columnMin = keep[0];
					columnMax = keep[1];
					rowMin = keep[2];
					rowMax = keep[3];
					nearest = keepDepth[0];		// nothing of it in its screen box: as if it were not listed ( Neon's review )
					farthest = keepDepth[1];
					numPoints = keepPoints;
				}
				else
				{
					columnMin = Min( columnMin, keep[0] );
					columnMax = Max( columnMax, keep[1] );
					rowMin = Min( rowMin, keep[2] );
					rowMax = Max( rowMax, keep[3] );
				}
				continue;
			}
			addBox( lo - idVec3( pad, pad, pad ), hi + idVec3( pad, pad, pad ), 0.01f );
		}
	}
	// ---- TRACK M end ----
	if( numPoints == 0 )
	{
		// no fog light taken ( a view the pass runs for another reason ), or every one nearer than the plane: no froxel holds a
		// medium, the rectangle is empty
		m_BoundsRect.Set( 2.0f, 2.0f, -1.0f, -1.0f );
		m_BoundsFirstSlice = 0.0f;
		m_BoxMin[0] = m_BoxMin[1] = m_BoxMin[2] = 1;		// V8 ( B4 ): an empty box
		m_BoxMax[0] = m_BoxMax[1] = m_BoxMax[2] = 0;
		return;
	}
	// a vertex near the plane may lie far beside the view: its column and row are held a few past the fill region, so that the
	// conversions below stay in range ( review O1-5, O2-9; a bound within the region, or beyond it, is where it was )
	columnMin = idMath::ClampFloat( -8.0f, fillWidth + 8.0f, columnMin );
	columnMax = idMath::ClampFloat( -8.0f, fillWidth + 8.0f, columnMax );
	rowMin = idMath::ClampFloat( -8.0f, fillHeight + 8.0f, rowMin );
	rowMax = idMath::ClampFloat( -8.0f, fillHeight + 8.0f, rowMax );
	// the columns whose centres ( column + 0.5 ) the vertices' rays can reach, less two and more two. A pixel left of the
	// rectangle reads columns up to c0 and one right of it from c1 on ( the lookup's linear filter between two columns,
	// review CN2-4 ); floor and ceil already keep that footprint off every column a medium's centre can be in, so the two are
	// margin ( review O1-4; the list's entries round apart from the records' planes, O1-6 )
	const float c0 = idMath::Floor( columnMin - 0.5f ) - 2.0f;
	const float c1 = idMath::Ceil( columnMax - 0.5f ) + 2.0f;
	const float r0 = idMath::Floor( rowMin - 0.5f ) - 2.0f;
	const float r1 = idMath::Ceil( rowMax - 0.5f ) + 2.0f;
	const float columnPixels = ( float )m_ColumnPixels;
	m_BoundsRect.Set( ( c0 + 0.5f ) * columnPixels / viewWidth, ( r0 + 0.5f ) * columnPixels / viewHeight,
					  ( c1 + 0.5f ) * columnPixels / viewWidth, ( r1 + 0.5f ) * columnPixels / viewHeight );
	// the slice of the nearest vertex ( FroxelSliceOf ); a froxel whose centre is in a box lies in that slice or beyond
	const float first = idMath::Floor( ( float )FroxelCpuSliceOf( nearest, FROXEL_SLICE_BIAS, m_SliceStep, constants.warpParms, constants.warpSeg ) );
	m_BoundsFirstSlice = Max( 0.0f, first - 1.0f );

	// V8 ( B4 ): the box in froxels: the columns, rows and slices whose centres can lie in a listed box, padded by one, so that
	// every froxel that holds a medium has its six neighbours ( the resolve's clip ) inside it; clipped to the fill region
	const float last = idMath::Ceil( ( float )FroxelCpuSliceOf( farthest, FROXEL_SLICE_BIAS, m_SliceStep, constants.warpParms, constants.warpSeg ) );
	const int boxLo[3] = { ( int )idMath::Floor( columnMin - 0.5f ) - 1, ( int )idMath::Floor( rowMin - 0.5f ) - 1, ( int )first - 1 };
	const int boxHi[3] = { ( int )idMath::Ceil( columnMax - 0.5f ) + 1, ( int )idMath::Ceil( rowMax - 0.5f ) + 1, ( int )last + 1 };
	const int boxEnd[3] = { fillWidth - 1, fillHeight - 1, m_GridSlices - 1 };
	for( int a = 0; a < 3; a++ )
	{
		m_BoxMin[a] = Max( 0, boxLo[a] );
		m_BoxMax[a] = Min( boxEnd[a], boxHi[a] );
	}
}

/*
========================
VolumetricFogPass::Apply

Fogs the opaque picture of the fog view, in the backend's MRB_VOLUMETRICS_APPLY block: one triangle over the
view, picture = in-scatter + picture * transmittance by blending, so the picture is not read. It writes the fog
set's real constants ( D66 ) and hands the integrated volume to the backend's fog set ( D27 ); the caller resets
the graphics state cache behind it.
========================
*/
bool VolumetricFogPass::HasMedium( const viewDef_t* viewDef ) const
{
	return FroxelHasMedium( viewDef );
}

bool VolumetricFogPass::CanApply( const viewDef_t* viewDef ) const
{
	return m_RenderedView == viewDef && m_SkyMaskView == viewDef && m_SkyMask != NULL;
}

void VolumetricFogPass::BuildFogParms( const viewDef_t* viewDef, froxelFogParms_t& out ) const
{
	const int viewWidth = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	const int viewHeight = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;

	out.volumeParms.Set( ( float )viewWidth / ( m_GridWidth * m_ColumnPixels ), ( float )viewHeight / ( m_GridHeight * m_ColumnPixels ), ( float )m_GridSlices, 1.0f / m_GridSlices );
	out.depthParms.Set( FROXEL_SLICE_BIAS, m_SliceStep, viewDef->projectionMatrix[3 * 4 + 2], viewDef->projectionMatrix[2 * 4 + 2] );
	out.fogParms.Set( 1.0f, ( float )r_volumetricFogDebug.GetInteger(), ( float )viewDef->viewport.x1, ( float )viewDef->viewport.y1 );
	out.reserved.Set( 1.0f / viewWidth, 1.0f / viewHeight, ( m_ViewGridWidth - 0.5f ) / m_GridWidth, ( m_ViewGridHeight - 0.5f ) / m_GridHeight );
	// V8 ( B2 ): where the view's bounded media can be seen ( BoundsBox ); zeros test nothing
	if( m_BoundsOn )
	{
		out.boundsRect = m_BoundsRect;
		out.boundsParms.Set( 1.0f, m_BoundsFirstSlice, 0.0f, 0.0f );
	}
	else
	{
		out.boundsRect.Zero();
		out.boundsParms.Zero();
	}
	out.boundsParms.z = 1.0f / FROXEL_STORE_SCALE;
	out.boundsParms.w = r_ssrFogAttenuate.GetBool() ? 1.0f : 0.0f;
	out.warpParms = m_WarpParms;
	out.warpParms.w = ( float )idMath::ClampInt( 1, 4, r_ssrFogSteps.GetInteger() );
	memcpy( out.warpSeg, m_WarpSeg, sizeof( out.warpSeg ) );
	const idRenderMatrix& mvp = viewDef->worldSpace.mvp;
	for( int r = 0; r < 4; r++ )
	{
		out.clipFromWorld[r].Set( mvp[r][0], mvp[r][1], mvp[r][2], mvp[r][3] );
	}
	FillRtFogFallback( viewDef, out.reflFog0, out.reflFog1 );
	out.reflFog0.y -= ( float )viewDef->renderOrigin.z;
	if( out.reflFog1.w > 0.0f )
	{
		out.reflFog1.w = idMath::ClampFloat( 64.0f, 65536.0f, r_volumetricFogFar.GetFloat() );
	}
}

bool VolumetricFogPass::GetCurrentFogParms( const viewDef_t* viewDef, froxelFogParms_t& out ) const
{
	if( !m_CurrentFogParmsValid || !CanApply( viewDef ) || !m_Integrated || !m_Resolved[ m_ResolvedIndex ] )
	{
		memset( &out, 0, sizeof( out ) );
		return false;
	}
	out = m_CurrentFogParms;
	return true;
}

void VolumetricFogPass::RunIdleBookkeeping( const viewDef_t* viewDef )
{
	ZonesRead();				// V6: once a frame ( DrawSkyMask's call came first where the view has a sky mask )
	m_RenderedView = NULL;
	m_CurrentFogParmsValid = false;

	// a probe's copy is read some fog views after it was made
	if( m_ProbeWait > 0 && --m_ProbeWait == 0 )
	{
		ProbeRead();
	}
	m_Layers.BillowMapRead();		// lane L B2 ( the review ): fogBillowMap's read, counted in fog views, before the early returns
	if( !FroxelHasMedium( viewDef ) )
	{
		ClearSkyMask();
		if( fogProbeRequested )
		{
			fogProbeRequested = false;
			common->Printf( "fogprobe: the air is clear ( no global fog, no medium, no fog light taken ), there is nothing to read\n" );
		}
		m_Layers.Reset();		// TRACK M ( review L-9 ): no stale volumes or held span forms when the fog wakes up later
	}
	else if( m_SkyMaskView != viewDef || m_SkyMask == NULL )
	{
		m_Layers.BillowMapRequestNotRun( "the view has no sky mask" );		// lane L B2 ( the fix review, Carbon 4 )
	}
}

void VolumetricFogPass::Apply( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( m_RenderedView != viewDef || m_SkyMaskView != viewDef || m_SkyMask == NULL )
	{
		return;					// Render() did not fill the volumes for this view, or the view has no sky mask
	}
	nvrhi::ITexture* skyMask2d = m_SkyMask;
	nvrhi::ITexture* skyMaskMsaa = m_SkyMaskMsaa;
	// Keep m_SkyMask and m_SkyMaskView for post-apply CaptureReflectionHistory of this exact viewDef;
	// RenderBackend clears both via ClearSkyMask() immediately after reflection capture (and CanApply() is already false via m_RenderedView = NULL)
	m_RenderedView = NULL;
	m_SkyMaskMsaa = NULL;
	m_CurrentFogParmsValid = false;

	Framebuffer* active = Framebuffer::GetActiveFramebuffer();
	if( active == NULL )
	{
		return;
	}
	const nvrhi::FramebufferDesc& activeDesc = active->GetApiObject()->getDesc();
	if( activeDesc.colorAttachments.empty() || !activeDesc.colorAttachments[0].valid() )
	{
		return;
	}
	nvrhi::ITexture* color = activeDesc.colorAttachments[0].texture;
	const nvrhi::TextureDesc& colorDesc = color->getDesc();

	// Under MSAA with sampleRateShading, sample per-sample msaaDepth (and msaa sky mask when present) so silhouette edges
	// do not bleed foreground/background fog across samples. Otherwise read single-sampled mip 0 Hi-Z / currentDepth.
	nvrhi::ITexture* msaaDepth = globalFramebuffers.msaaDepth;
	const bool sampleRateOk = ( deviceManager != NULL && deviceManager->GetSampleRateShadingSupported() );
	const bool canUseMsaaDepth = ( colorDesc.sampleCount > 1 ) && sampleRateOk && ( msaaDepth != NULL )
		&& ( msaaDepth->getDesc().sampleCount == colorDesc.sampleCount )
		&& ( msaaDepth->getDesc().width == colorDesc.width )
		&& ( msaaDepth->getDesc().height == colorDesc.height )
		&& m_ApplyPSMsaa;
	const bool canUseMsaaSky = canUseMsaaDepth && ( skyMaskMsaa != NULL )
		&& ( skyMaskMsaa->getDesc().sampleCount == colorDesc.sampleCount )
		&& ( skyMaskMsaa->getDesc().width == colorDesc.width )
		&& ( skyMaskMsaa->getDesc().height == colorDesc.height )
		&& m_ApplyPSMsaaSky;
	const int variant = canUseMsaaSky ? 2 : ( canUseMsaaDepth ? 1 : 0 );

	nvrhi::ITexture* depth = ( variant > 0 ) ? msaaDepth
		: ( R_UseHiZ() ? globalImages->hierarchicalZbufferImage->GetTextureHandle().Get() : globalImages->currentDepthImage->GetTextureHandle().Get() );
	nvrhi::ITexture* skyMask = ( variant == 2 ) ? skyMaskMsaa : skyMask2d;
	if( depth == NULL )
	{
		return;
	}

	if( !m_ApplyTarget || m_ApplyColor != color )
	{
		m_ApplyTarget = m_Device->createFramebuffer( nvrhi::FramebufferDesc().addColorAttachment( color ) );
		m_ApplyColor = color;
		for( int i = 0; i < 3; i++ )
		{
			m_ApplyPipelines[i] = nullptr;	// a pipeline is made for a framebuffer's formats
		}
	}
	if( !m_ApplyPipelines[ variant ] )
	{
		nvrhi::GraphicsPipelineDesc psoDesc;
		psoDesc.bindingLayouts = { m_ApplyLayout };
		psoDesc.VS = m_ApplyVS;
		psoDesc.PS = ( variant == 2 ) ? m_ApplyPSMsaaSky : ( ( variant == 1 ) ? m_ApplyPSMsaa : m_ApplyPS );
		psoDesc.primType = nvrhi::PrimitiveType::TriangleList;
		psoDesc.renderState.rasterState.setCullNone();
		psoDesc.renderState.depthStencilState.depthTestEnable = false;
		psoDesc.renderState.depthStencilState.depthWriteEnable = false;
		psoDesc.renderState.depthStencilState.stencilEnable = false;
		// source * ONE + destination * SRC_ALPHA: the shader returns the in-scatter and the transmittance. The
		// target's own alpha stays
		psoDesc.renderState.blendState.targets[0].blendEnable = true;
		psoDesc.renderState.blendState.targets[0].srcBlend = nvrhi::BlendFactor::One;
		psoDesc.renderState.blendState.targets[0].destBlend = nvrhi::BlendFactor::SrcAlpha;
		psoDesc.renderState.blendState.targets[0].srcBlendAlpha = nvrhi::BlendFactor::Zero;
		psoDesc.renderState.blendState.targets[0].destBlendAlpha = nvrhi::BlendFactor::One;
		m_ApplyPipelines[ variant ] = m_Device->createGraphicsPipeline( psoDesc, m_ApplyTarget );
	}
	if( !m_ApplyPipelines[ variant ] )
	{
		return;
	}

	const int viewWidth = viewDef->viewport.x2 - viewDef->viewport.x1 + 1;
	const int viewHeight = viewDef->viewport.y2 - viewDef->viewport.y1 + 1;

	froxelFogParms_t parms;
	BuildFogParms( viewDef, parms );
	commandList->writeBuffer( backEnd.froxelFogParms, &parms, sizeof( parms ) );

	// ---- TRACK J ( WP-J32 ): a scaled view's bloom runs after its shrink, in the view's place in the window, and turns its
	// pixel into a place in the fog by a second buffer: the same parms with that place's first pixel and size, so a window
	// pixel finds the screen UV its render pixels have here. Made at the first scaled view with fog, written in each ----
	if( R_ViewIsScaled( viewDef ) )
	{
		if( !backEnd.froxelFogParmsWindow )
		{
			nvrhi::BufferDesc windowParmsDesc = backEnd.froxelFogParms->getDesc();
			windowParmsDesc.debugName = "FroxelFogParmsWindow";
			// the made buffer's desc carries the write access the device gave the volatile buffer; a new volatile buffer
			// must ask for none ( NVRHI's Sys_Error otherwise, phase B's fog run at 1.5 )
			windowParmsDesc.cpuAccess = nvrhi::CpuAccessMode::None;
			backEnd.froxelFogParmsWindow = m_Device->createBuffer( windowParmsDesc );
		}
		if( backEnd.froxelFogParmsWindow )
		{
			const idScreenRect& windowRect = viewDef->windowRect;
			froxelFogParms_t windowParms = parms;
			windowParms.fogParms.z = ( float )windowRect.x1;
			windowParms.fogParms.w = ( float )windowRect.y1;
			windowParms.reserved.x = 1.0f / ( windowRect.x2 - windowRect.x1 + 1 );
			windowParms.reserved.y = 1.0f / ( windowRect.y2 - windowRect.y1 + 1 );
			commandList->writeBuffer( backEnd.froxelFogParmsWindow, &windowParms, sizeof( windowParms ) );
			backEnd.froxelFogParmsWindowWritten = true;
		}
	}
	// ---- END TRACK J ----

	// from here on the engine's fog set binds this view's volume in place of the dummy
	backEnd.froxelVolume = m_Integrated;
	// WP-J21: and the bloom's level-1 pass reads the never-glowing integral where this view's Render made it
	backEnd.froxelGlowView = m_GlowRendered;
	backEnd.froxelNoGlowVolume = m_GlowRendered ? m_NoGlowIntegrated.Get() : NULL;
	// V5: and the translucent draws after the apply fog themselves at their own depth ( D20, D83 ), until the end of
	// the view's translucent shader passes
	// ( review O1-3: also where the inject took fog lights, which the frontend did only with the cvar on: the fog pass skips
	// them, so the swap stays whole when the cvar changes between the frontend's frame and this one )
	backEnd.froxelFogTranslucent = r_volumetricFogTranslucent.GetBool() || m_RenderedFogLights;
	// V5 ( D21 ): the fog lights its inject took are drawn: FogAllLights leaves them to it
	backEnd.froxelFogLightsTaken = m_RenderedFogLights;

	// the set comes from the engine's cache, which ReleaseVolume() clears where the volume dies
	nvrhi::BindingSetDesc bindingSetDesc;
	bindingSetDesc.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 1, backEnd.froxelFogParms ),
		nvrhi::BindingSetItem::Texture_SRV( 15, m_Integrated ),
		nvrhi::BindingSetItem::Sampler( 5, commonRenderPasses->m_LinearClampSampler ),
		nvrhi::BindingSetItem::Texture_SRV( 0, depth ),
		nvrhi::BindingSetItem::Texture_SRV( 1, skyMask )
	};
	nvrhi::BindingSetHandle bindingSet = backEnd.bindingCache.GetOrCreateBindingSet( bindingSetDesc, m_ApplyLayout );

	const nvrhi::Viewport viewport( ( float )viewDef->viewport.x1, ( float )( viewDef->viewport.x2 + 1 ), ( float )viewDef->viewport.y1, ( float )( viewDef->viewport.y2 + 1 ), 0.0f, 1.0f );
	nvrhi::GraphicsState state;
	state.indexBuffer = {};					// the fork leaves this one member uninitialized
	state.pipeline = m_ApplyPipelines[ variant ];
	state.framebuffer = m_ApplyTarget;
	state.bindings = { bindingSet };
	state.viewport.addViewport( viewport );
	// V8 ( B2 ): outside the rectangle the apply would add nothing and keep the picture ( the lookup returns ( 0, 0, 0, 1 ) there ):
	// the pixels whose centres lie in it, a pixel more each side; an empty rectangle keeps one pixel, which adds nothing
	nvrhi::Rect scissor( viewport );
	if( m_BoundsOn )
	{
		const int x0 = Max( 0, ( int )idMath::Floor( m_BoundsRect.x * viewWidth - 0.5f ) - 1 );
		const int x1 = Min( viewWidth - 1, ( int )idMath::Ceil( m_BoundsRect.z * viewWidth - 0.5f ) + 1 );
		const int y0 = Max( 0, ( int )idMath::Floor( m_BoundsRect.y * viewHeight - 0.5f ) - 1 );
		const int y1 = Min( viewHeight - 1, ( int )idMath::Ceil( m_BoundsRect.w * viewHeight - 0.5f ) + 1 );
		scissor = ( x0 <= x1 && y0 <= y1 ) ? nvrhi::Rect( viewDef->viewport.x1 + x0, viewDef->viewport.x1 + x1 + 1, viewDef->viewport.y1 + y0, viewDef->viewport.y1 + y1 + 1 )
				  : nvrhi::Rect( viewDef->viewport.x1, viewDef->viewport.x1 + 1, viewDef->viewport.y1, viewDef->viewport.y1 + 1 );
	}
	state.viewport.addScissorRect( scissor );
	commandList->setGraphicsState( state );

	nvrhi::DrawArguments args;
	args.instanceCount = 1;
	args.vertexCount = 3;
	commandList->draw( args );
	backEnd.ResetGraphicsStateCache();
	// a direct NVRHI draw goes past DrawElementsWithCounters
	if( backEnd.concurrencyStats )
	{
		backEnd.pc.passDraws[backEnd.currentPass]++;
	}

	// a probe that this view's Render() started reads the picture behind the apply
	if( m_ProbeWait == FROXEL_PROBE_WAIT )
	{
		ProbeStage( commandList, color, viewDef );
	}
}

/*
========================
VolumetricFogPass::ProbeStageTranslucent

V5: the probe's centre pixel once more, behind the view's translucent shader passes, which fog themselves at their
own depth; the backend calls it at the end of those passes in every view, and it copies only in the view whose
apply staged the probe. ProbeRead prints both pixels.
========================
*/
bool VolumetricFogPass::ProbeStageTranslucent( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( m_ProbeLateView != viewDef || m_ProbeLateColor == NULL )
	{
		return false;
	}
	const int centreX = ( viewDef->viewport.x1 + viewDef->viewport.x2 + 1 ) / 2;
	const int centreY = ( viewDef->viewport.y1 + viewDef->viewport.y2 + 1 ) / 2;
	commandList->copyTexture( m_ProbePixelLate, nvrhi::TextureSlice(),
							  m_ProbeLateColor, nvrhi::TextureSlice().setOrigin( centreX, centreY, 0 ).setSize( 1, 1, 1 ) );
	commandList->copyTexture( m_ProbePixelLateStaging, nvrhi::TextureSlice(), m_ProbePixelLate, nvrhi::TextureSlice() );
	m_ProbeHasPixelLate = true;
	m_ProbeLateColor = NULL;
	m_ProbeLateView = NULL;
	return true;
}

// The volumetric fog pass's debug-tools overlay; X0 lands it as a no-op and track V fills the body.
void VolumetricFogPass::DebugTools( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
}

extern idCVar r_fieldFogTail;
extern idCVar r_fieldFogAlbedo;

void VolumetricFogPass::FillRtFogFallback( const viewDef_t* viewDef, idVec4& outFallback0, idVec4& outFallback1 )
{
	outFallback0.Zero();
	outFallback1.Zero();
	if( viewDef == NULL || !r_volumetricFog.GetBool() || !r_ssrFogAttenuate.GetBool() || r_volumetricFogFurnace.GetFloat() > 0.0f )
	{
		return;
	}
	const bool layered = R_FieldFogLayered();
	const float heightDist = r_volumetricFogHeightDistance.GetFloat();
	const float heightSigmaT = ( r_volumetricFogMedia.GetBool() && heightDist > 0.0f )
							   ? ( FOG_MEDIA_OPACITY_AT_D / Max( heightDist, FROXEL_MIN_FOG_DISTANCE ) ) : 0.0f;
	const float heightTopWorldZ = r_volumetricFogHeight.GetFloat();
	const float heightFalloff = layered ? r_fieldFogTail.GetFloat() : r_volumetricFogHeightFalloff.GetFloat();
	const float invHeightFalloff = ( heightFalloff > 1e-3f ) ? ( 1.0f / heightFalloff ) : 1000.0f;
	const float heightAlbedo = layered ? idMath::ClampFloat( 0.0f, 1.0f, r_fieldFogAlbedo.GetFloat() )
										: idMath::ClampFloat( 0.0f, 1.0f, r_volumetricFogHeightAlbedo.GetFloat() );

	const float globalDist = FroxelGlobalFogDistance();
	const float globalSigmaT = ( globalDist > 0.0f ) ? ( FROXEL_OPACITY_AT_D / Max( globalDist, FROXEL_MIN_FOG_DISTANCE ) ) : 0.0f;
	const float globalAlbedo = idMath::ClampFloat( 0.0f, 1.0f, r_volumetricFogAlbedo.GetFloat() );

	const float totalSigmaT = heightSigmaT + globalSigmaT;
	if( totalSigmaT <= 1e-7f )
	{
		return;
	}
	const float effAlbedo = ( heightSigmaT * heightAlbedo + globalSigmaT * globalAlbedo ) / totalSigmaT;
	const float ambientScale = r_lightScale.GetFloat() * r_forceAmbient.GetFloat() * 0.2820948f;
	const idVec4& sh0 = viewDef->shIrradiance[0];
	const float sx = Max( sh0.x * ambientScale, 0.0f ) * effAlbedo;
	const float sy = Max( sh0.y * ambientScale, 0.0f ) * effAlbedo;
	const float sz = Max( sh0.z * ambientScale, 0.0f ) * effAlbedo;

	outFallback0.Set( heightSigmaT, heightTopWorldZ, invHeightFalloff, globalSigmaT );
	outFallback1.Set( sx, sy, sz, 1.0f );
}
