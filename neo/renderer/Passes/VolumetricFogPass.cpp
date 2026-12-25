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

#include "VolumetricFogPass.h"
#include "VolumetricFogPass_cb.h"
#include "VolumetricFogPass_local.h"
#include "LightFroxelPass.h"
#include "SsrPass.h"
#include "PprPass.h"
#include "renderer/VolumetricFog.h"		// the take rule and the reach
#include "renderer/MediaLayers.h"		// TRACK M ( WP-B1 ): the CPU twin, for the probe of the fallback's boxes
#include "sys/DeviceManager.h"			// WP-R3: deviceManager->GetComputeWaveOpsSupported() for the wave-cull inject

idCVar r_volumetricFog( "r_volumetricFog", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "froxel fog in the main view: 0 = off ( no fog pass: the engine's picture without it ), 1 = on" );
idCVar r_volumetricFogColumnPixels( "r_volumetricFogColumnPixels", "12", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the side of a froxel column in pixels; the grid follows the render size, and a grid of too many froxels gets wider columns", 4, 64 );
// V5: the quality levels of WP-V5. -1 takes r_volumetricFogColumnPixels and r_volumetricFogSlices as set
idCVar r_volumetricFogQuality( "r_volumetricFogQuality", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the fog grid's quality: 0 low ( 16-pixel columns, 48 slices: at 1920 x 1080 0.39 M froxels, 19 MiB of volumes ), 1 medium ( 12, 64: 0.92 M, 44 MiB ), 2 high ( 8, 96: 3.1 M, 148 MiB ); a level takes at most 4 Mi froxels, about 200 MiB, widening its columns past them; -1 takes r_volumetricFogColumnPixels and r_volumetricFogSlices as set", -1, 2 );
idCVar r_volumetricFogSlices( "r_volumetricFogSlices", "64", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the number of depth slices of the fog volume", 8, 256 );
idCVar r_volumetricFogFar( "r_volumetricFogFar", "3000", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the far end of the fog volume in units along the view axis; no fog is added beyond it", 64.0f, 65536.0f );
// V6 ( row 158 ): no global fog by default; a map's media and its fog lights make the fog, and a gate or a test that wants the
// global fog names its distance
idCVar r_volumetricFogDistance( "r_volumetricFogDistance", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the global fog's distance D in units: the air is 99 percent opaque at D ( sigma_t = 4.632 / D ); 0 = no global fog ( the default: the fog comes from a map's media and fog lights ); a distance above 0 counts as at least 0.1", 0.0f, 1000000.0f );
idCVar r_volumetricFogAlbedo( "r_volumetricFogAlbedo", "0.9", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the global fog's scattering albedo: the share of the light the air takes out of a ray that it scatters and does not absorb", 0.0f, 1.0f );
idCVar r_volumetricFogFurnace( "r_volumetricFogFurnace", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "test: above 0 the fog is the uniform test medium, lit by this radiance from every direction and by nothing else ( cut where the fog is so thick that the half-float volumes cannot hold the in-scatter )", 0.0f, 1000.0f );
idCVar r_volumetricFogAnisotropy( "r_volumetricFogAnisotropy", "0.4", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the fog's phase function ( Henyey-Greenstein g ): at 0 a light's fog is as bright from every side, above 0 it is brighter when looking toward the light, below 0 when looking along it", -0.9f, 0.9f );
idCVar r_volumetricFogCull( "r_volumetricFogCull", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "how the fog's inject finds the lights of a froxel: 2 = the light lists' tile bits and Z-bins, 1 = every light record behind one sphere test per thread group, 0 = every light record ( the reference ); the three give the same fog, except that 2 leaves a light out behind a wall, where the portals clip the light's scissor", 0, 2 );
idCVar r_volumetricFogHistoryWeight( "r_volumetricFogHistoryWeight", "0.9", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the weight of last frame's fog in this frame's ( the history, reprojected and with each light's change added ); 0 = no history", 0.0f, 0.98f );
idCVar r_volumetricFogHistoryClipWeight( "r_volumetricFogHistoryClipWeight", "0.4", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the history's weight where it is clipped: near a light that moved, where a caster of a light changed, near a light that is new or whose colour changed much; at most the history's weight", 0.0f, 0.98f );
idCVar r_volumetricFogJitter( "r_volumetricFogJitter", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the inject's sample of the lights moves inside the froxel from frame to frame, and the history averages the frames ( the media are taken at the centre ); 0 = the froxel's centre" );
idCVar r_volumetricFogSkip( "r_volumetricFogSkip", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the inject skips the froxels behind the farthest surface of their column and its neighbours: no pixel reads them; 0 = it lights every froxel ( the furnace always does )" );
// the wide reach ( 32 columns each way ) gives a reflection's fog march lit froxels behind an occluder: the ray-traced fill's
// hits and the probe fallback's march both end there. Narrow is about 0.1 ms cheaper at 1080 lines and brings the froxel
// steps back inside those gaps ( measured 2026-12-13 )
idCVar r_volumetricFogReflectReach( "r_volumetricFogReflectReach", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the froxel skip's reach while reflections read the fog ( r_ssrFogAttenuate ): 1 = wide, 32 columns each way ( the default ); 0 = a column's neighbours only: cheaper, with blocky fog in the reflection of what an object hides" );
idCVar r_ssrFogSteps( "r_ssrFogSteps", "4", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "steps along a reflected ray segment through the froxel volume (1..4)", 1, 4 );
idCVar r_volumetricFogShadows( "r_volumetricFogShadows", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the fog's inject looks each light's shadow up in the shadow atlas, one comparison per froxel; 0 = no lookup: a light whose row has a place is taken unshadowed, times its fade" );
idCVar r_volumetricFogDebug( "r_volumetricFogDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "fog debug view in place of the picture: 1 = the transmittance to each pixel as grey, 2 = the slices as bands over the grid of columns", 0, 2 );
// V5 ( D20, D35 ): the translucent stages and the lit glass after the apply fogged by their own shaders
idCVar r_volumetricFogTranslucent( "r_volumetricFogTranslucent", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the froxel fog fogs the translucent surfaces drawn after its apply, each at its own depth: 0 draws them unfogged ( V4's picture )" );
// V4: the media ( the base of track M ). The map's worldspawn sets the height fog's cvars from its keys at every spawn and
// restore ( d3xp/WorldSpawn.cpp ), each to its default where the key is absent
idCVar r_volumetricFogMedia( "r_volumetricFogMedia", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the fog's media pass and its medium per froxel ( V4 ): the height fog, the dust, the fog lights and the test box; 0 = the global fog alone, as V3 drew it" );
idCVar r_volumetricFogHeightDistance( "r_volumetricFogHeightDistance", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the height fog's distance D in units at full density ( sigma_t = 5.54 / D: 1/255 of the light is left after D ); 0 = no height fog. The worldspawn's key fog_height_distance", 0.0f, 1000000.0f );
idCVar r_volumetricFogHeight( "r_volumetricFogHeight", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the height fog's base, a height of the map: the fog is full below it and thins above it. The worldspawn's key fog_height" );
idCVar r_volumetricFogHeightFalloff( "r_volumetricFogHeightFalloff", "256", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the height in units over which the height fog thins to 1 / e above its base. The worldspawn's key fog_height_falloff", 1.0f, 1000000.0f );
idCVar r_volumetricFogHeightAlbedo( "r_volumetricFogHeightAlbedo", "0.9", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the height fog's scattering albedo. The worldspawn's key fog_height_albedo", 0.0f, 1.0f );
static idCVar r_volumetricFogDustDistance( "r_volumetricFogDustDistance", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the dust's distance D in units where its noise is full ( sigma_t = 5.54 / D ); 0 = no dust. The worldspawn's key fog_dust_distance", 0.0f, 1000000.0f );
idCVar r_volumetricFogDustAlbedo( "r_volumetricFogDustAlbedo", "0.9", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the dust's scattering albedo. The worldspawn's key fog_dust_albedo", 0.0f, 1.0f );
idCVar r_volumetricFogDustScale( "r_volumetricFogDustScale", "256", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the size in units of the dust's largest lumps: its noise's base cell, rounded so that a whole number of cells spans 1024 units ( the dust is fixed to the map ). The worldspawn's key fog_dust_scale", 8.0f, 1024.0f );
idCVar r_volumetricFogDustWind( "r_volumetricFogDustWind", "16 0 0", CVAR_RENDERER | CVAR_NEW, "the dust's drift in map units per second of game time, \"x y z\". The worldspawn's key fog_dust_wind" );
// V4e: what the dust costs scales with its noise's kind and octaves, on every froxel the inject fills. Measured at 1920 x 1080
// on an AMD Radeon 8060S ( RUN v4-2026-11-20, timing v4t2 ): fBm 4 octaves about 400 us of GPU, with the erode about 700,
// Worley 4 octaves about 1,300, Perlin-Worley with the erode about 2,000. The defaults are fBm, 3 octaves, no erode
idCVar r_volumetricFogDustNoise( "r_volumetricFogDustNoise", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the dust's noise: 1 = fBm ( soft lumps; the cheapest ), 2 = Worley ( round billows; about three times fBm's cost ), 3 = Perlin-Worley ( puffy lumps with soft insides; about four times ), 5 = Rice steerable Perlin ( requires r_steerableNoise 1 ). The worldspawn's key fog_dust_noise", 1, 5 );
idCVar r_volumetricFogDustOctaves( "r_volumetricFogDustOctaves", "3", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the octaves of the dust's noise, from its size down by halves; each costs as much as the first ( far froxels run fewer ). The worldspawn's key fog_dust_octaves", 1, 8 );
idCVar r_volumetricFogDustErode( "r_volumetricFogDustErode", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "how much a finer fBm at a quarter of the dust's size eats its thin parts ( noise slot 2's erode, at most 3 octaves ); 0 = none. The worldspawn's key fog_dust_erode", 0.0f, 1.0f );
idCVar r_volumetricFogDustWarp( "r_volumetricFogDustWarp", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "how far in units a curl field bends the dust's noise ( noise slot 1's warp, the noise in slot 2 and no erode ); 0 = none. The worldspawn's key fog_dust_warp", 0.0f, 1024.0f );
idCVar r_volumetricFogLights( "r_volumetricFogLights", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "Doom 3 fog lights as media in the froxel fog ( V4, D29 ); V5: the fog takes them in place of the fog pass where the translucents fog themselves ( r_volumetricFogTranslucent ) and the light's volume lies inside the fog's reach; the others keep the fog pass ( the HUD's FOGLIGHTS row )" );
idCVar r_volumetricFogLightRate( "r_volumetricFogLightRate", "2.3", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "a fog light's sigma_t times its fog distance D in the froxel fog: 2.3 fits the picture the fog pass draws ( the sRGB decode of its table ) over the screen and is its centre column's minimax ( 2.72 the centre's least squares ), 4.632 is its table's rate, 5.54 leaves 1/255 at D ( D21 )", 0.1f, 20.0f );
// V6 ( row 182 ): the zones. The pass times its sky mask and each kernel with GPU timer queries of its own; the numbers are
// NUM_FRAME_DATA frames old ( the render log's age ) and leave by fogProbe, the HUD's FOGZONES row and the map rows log
idCVar r_volumetricFogZones( "r_volumetricFogZones", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "GPU timer queries round the fog's sky mask and each of its kernels, and timers round the frontend's fog work, for fogProbe, the HUD's FOGZONES row and the map rows log; 0 = nothing is timed" );
// V6 ( row 176 ): the band at the fog light's reach ( R_VolumetricFogLightReachBand, tr_frontend_volumetricfog.cpp )
static idCVar r_volumetricFogLightReachBand( "r_volumetricFogLightReachBand", "0.1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "a band of hysteresis at the fog's reach, as a share of it: a fog light the froxel fog did not take is taken only once its volume lies nearer than the reach less the band, and one it took is kept until its volume passes the reach, so a light near the fog's far end does not swap between the fog pass and the fog volume; 0 = the reach alone", 0.0f, 0.5f );
// WP-R3: the slice-occupancy mask and the wave-cull inject. Both default off: with both 0 the picture is byte-for-byte the baseline
idCVar r_volumetricFogSliceMask( "r_volumetricFogSliceMask", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the resolve and the integrate skip a slice of a column the slice-occupancy mask ( froxel_slice_mask ) marks empty; 0 = every slice is read ( the path before WP-R3 )" );
idCVar r_volumetricFogWaveCull( "r_volumetricFogWaveCull", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the inject culls a whole wave of froxel threads at once where the device supports compute wave ops ( Vulkan, D3D12 ); 0 = the per-thread path ( the path before WP-R3 )" );
idCVar r_volumetricFogDepthWarp( "r_volumetricFogDepthWarp", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-R4: guard-sliced 4-cluster piecewise log-depth warp for bounded fog volumes; 0 = uniform log baseline" );
// ---- TRACK V ( V6 ): the idle view ( bite V6h ). Fog is placed in volumes with bounds, as lights are: a view that holds
// none builds nothing for it ----
static idCVar r_volumetricFogIdle( "r_volumetricFogIdle", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "a view in which no fog light is taken and no other medium is set builds nothing for the froxel fog: no light records of its own, no list of changed shadow casters; 0 = every fog view builds them ( the path before V6h, for a paired timing )" );
// ---- END TRACK V ----
// V8: the fog's cost follows its volumes' bounds. B1: on V4's path a froxel with no medium returns early in the inject and
// the resolve; the pictures are the same either way, so 0 is the other arm of every comparison and the way back
idCVar r_volumetricFogBounds( "r_volumetricFogBounds", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "the fog's cost follows its volumes' bounds ( V8 ): where a view's only media are its fog lights, a froxel with no medium skips the lights, their shadows and the history, which give it nothing, the kernels run only in the box of the fog lights' bounds, and the apply and the fog lookups skip the screen beside it; 0 = every froxel does the whole work and every fragment fetches ( the path before V8: the same picture, for comparison )" );
static idCVar r_volumetricFogTestBox( "r_volumetricFogTestBox", "", CVAR_RENDERER | CVAR_NEW, "test: a box of fog, \"x y z  hx hy hz  D  vx vy vz\" in map units: its centre, its half extents, its distance D ( albedo 1 ) and a velocity per second of game time ( optional ); empty = none" );

// V3: the radical inverse of index in base: the Halton sequence of the jitter ( a base per axis )
float FroxelHalton( int index, int base )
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
bool r_fogProbeRequested = false;

CONSOLE_COMMAND( fogProbe, "prints three columns of the integrated fog volume beside the closed form of the uniform medium, the fogged picture's centre pixel and the GPU time of the fog's two blocks", NULL )
{
	r_fogProbeRequested = true;
	if( !r_volumetricFog.GetBool() )
	{
		common->Printf( "fogProbe: r_volumetricFog is 0, the probe waits for the first fog view\n" );
	}
}

// V4: the test box ( r_volumetricFogTestBox ): its centre and velocity in map units, its half extents and its distance.
// False where the cvar is empty or does not hold seven numbers, or a size or the distance is not above 0
bool FroxelTestBox( idVec3& origin, idVec3& halfSize, float& distance, idVec3& velocity )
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
bool R_FieldFogLayered()
{
	return r_fieldFog.GetBool() && r_volumetricMediaVolumes.GetBool() && r_volumetricFogMedia.GetBool();
}
float FroxelGlobalFogDistance()
{
	return R_FieldFogLayered() ? 0.0f : r_volumetricFogDistance.GetFloat();
}
float FroxelHeightFogDistance()
{
	return R_FieldFogLayered() ? 0.0f : r_volumetricFogHeightDistance.GetFloat();
}
float FroxelDustDistance()
{
	return R_FieldFogLayered() ? 0.0f : r_volumetricFogDustDistance.GetFloat();
}
// ---- TRACK M end ----

// V4: whether the media pass has a medium besides the global fog: the height fog, the dust or the test box, on V4's path
// ( r_volumetricFogMedia ); and whether one of them scatters light, so that the fog reads the view's records also where
// the global fog scatters nothing
bool FroxelHasMediaPass()
{
	idVec3 origin, halfSize, velocity;
	float distance;
	return r_volumetricFogMedia.GetBool() && ( FroxelHeightFogDistance() > 0.0f || FroxelDustDistance() > 0.0f
			|| FroxelTestBox( origin, halfSize, distance, velocity ) || R_MediaFallbackDefs() );		// TRACK M ( WP-B1 ): placed volumes drawn as V4's boxes
}

bool FroxelMediaScatter()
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
bool FroxelViewHasFogLight( const viewDef_t* viewDef )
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

bool FroxelHasMedium( const viewDef_t* viewDef )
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
	ClearSkyMask();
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
	nvrhi::ITexture* oldIntegrated = m_Integrated.Get();
	nvrhi::ITexture* oldResolved0 = m_Resolved[0].Get();
	nvrhi::ITexture* oldResolved1 = m_Resolved[1].Get();
	nvrhi::ITexture* oldColumns = m_Columns.Get();
	nvrhi::ITexture* oldColumnsTmp = m_ColumnsTmp.Get();
	nvrhi::ITexture* oldNoGlowIntegrated = m_NoGlowIntegrated.Get();
	bool resetState = false;
	if( m_Integrated && backEnd.froxelVolume == m_Integrated )
	{
		backEnd.froxelVolume = backEnd.froxelDummyVolume;
		resetState = true;
	}
	if( oldIntegrated != nullptr )
	{
		if( backEnd.bindingCache.EraseReferencing( oldIntegrated ) > 0 )
		{
			resetState = true;
		}
	}
	if( oldResolved0 != nullptr )
	{
		if( backEnd.bindingCache.EraseReferencing( oldResolved0 ) > 0 )
		{
			resetState = true;
		}
	}
	if( oldResolved1 != nullptr )
	{
		if( backEnd.bindingCache.EraseReferencing( oldResolved1 ) > 0 )
		{
			resetState = true;
		}
	}
	if( oldColumns != nullptr )
	{
		if( backEnd.bindingCache.EraseReferencing( oldColumns ) > 0 )
		{
			resetState = true;
		}
	}
	if( oldColumnsTmp != nullptr )
	{
		if( backEnd.bindingCache.EraseReferencing( oldColumnsTmp ) > 0 )
		{
			resetState = true;
		}
	}
	if( oldNoGlowIntegrated != nullptr )
	{
		if( backEnd.bindingCache.EraseReferencing( oldNoGlowIntegrated ) > 0 )
		{
			resetState = true;
		}
	}
	if( resetState )
	{
		backEnd.ResetGraphicsStateCache();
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
	// OB-10: Do NOT call ClearSkyMask() here — CheckVolumes() invokes ReleaseVolume() mid-Render()
	// right after DrawSkyMask() populated m_SkyMask for the current view; clearing it here made
	// Fog_Columns bind a NULL Texture_SRV(1) on the first fogged view or any grid resize.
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
	kernel.pipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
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
	m_Resolve.pipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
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
	m_ColumnsKernel.pipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );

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
	m_ColumnsDilateHPipeline = R_CreateComputePipelineTimed( m_Device, dilatePipelineDesc );
	dilatePipelineDesc.CS = dilateVShader;
	m_ColumnsDilateVPipeline = R_CreateComputePipelineTimed( m_Device, dilatePipelineDesc );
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
	m_MediaKernel.pipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
	// ---- TRACK M ( WP-B1 ): the fallback's placed boxes ( r_fieldFog 0 ) in a permutation of their own: the plain media blob stays as it was ----
	nvrhi::ShaderHandle placeShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_media_place", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( placeShader )
	{
		pipelineDesc.CS = placeShader;
		m_MediaPlacePipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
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
		m_SliceMaskKernel.pipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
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
	m_Inject.pipeline = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
	pipelineDesc.CS = m_InjectClearAirShader;
	m_InjectClearAir = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
	if( injectWaveShader )
	{
		pipelineDesc.CS = injectWaveShader;
		m_InjectWave = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
	}
	if( injectClearAirWaveShader )
	{
		pipelineDesc.CS = injectClearAirWaveShader;
		m_InjectClearAirWave = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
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
			m_InjectGlow = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
			pipelineDesc.CS = m_InjectGlowClearAirShader;
			m_InjectGlowClearAir = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
			if( glowWaveShader )
			{
				pipelineDesc.CS = glowWaveShader;
				m_InjectGlowWave = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
			}
			if( glowClearAirWaveShader )
			{
				pipelineDesc.CS = glowClearAirWaveShader;
				m_InjectGlowClearAirWave = R_CreateComputePipelineTimed( m_Device, pipelineDesc );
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
			m_IntegrateGlow.pipeline = R_CreateComputePipelineTimed( m_Device, integratePipelineDesc );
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
