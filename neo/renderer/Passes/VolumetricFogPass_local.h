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

#ifndef __VOLUMETRICFOGPASS_LOCAL_H__
#define __VOLUMETRICFOGPASS_LOCAL_H__

class DeviceManager;
class idCVar;
class idVec3;
struct viewDef_t;

extern DeviceManager* deviceManager;

// Set by the console command fogProbe, taken by the next fog view (main/backend thread only).
extern bool r_fogProbeRequested;

// coefficients are stored times this, which keeps thin, dim fog out of the half floats' subnormal range
constexpr float FROXEL_STORE_SCALE	= 1024.0f;
// S of the biased logarithmic slices, in units: slices are about linear nearer than S and exponential beyond it
constexpr float FROXEL_SLICE_BIAS	= 16.0f;
// sigma_t * D: the air is 99 percent opaque at the fog distance D, as Doom 3's fog lights are
constexpr float FROXEL_OPACITY_AT_D	= 4.632f;
// The volumes are half floats, whose largest value is 65504: what the pass stores stays below this bound. A fog
// distance above 0 counts as at least FROXEL_MIN_FOG_DISTANCE units ( sigma_t times the store scale is then
// 47,432 ), and the stored in-scatter is cut at the bound
constexpr float FROXEL_STORE_MAX		= 60000.0f;
constexpr float FROXEL_MIN_FOG_DISTANCE	= 0.1f;
// V4: sigma_t * D of the media of the media pass ( the height fog, the dust, the test box; track M's volumes ): 1/255 of the
// light is left after D, the fog lights' rule ( D21, section 6 row 89 ). The global fog keeps V1's FROXEL_OPACITY_AT_D
constexpr float FOG_MEDIA_OPACITY_AT_D	= 5.54f;
// ( V5: FROXEL_FOGLIGHT_RAMP, the fog lights' enter ramp, is in renderer/VolumetricFog.h, which the frontend shares )
// a bound on the froxels of one volume ( 8 bytes each: 32 MiB a volume; V3 has five such volumes, V4 six and two marks of
// 1 byte a froxel ); a grid past it gets
// wider columns
constexpr int FROXEL_MAX_CELLS		= 4 << 20;
// the probe's columns: the view's centre, its first column and row ( a corner ), the middle of its left edge
constexpr int FROXEL_PROBE_COLUMNS	= 3;
// the probe's copy is read this many fog views later: the frame that holds the copy has been handed to the GPU by
// then ( the map itself waits for the GPU )
constexpr int FROXEL_PROBE_WAIT		= 3;
// the engine framebuffer of the sky mask: the mask as colour, the view's depth image as depth
constexpr const char* FROXEL_SKYMASK_TARGET = "_fogSkyMask";

// Cross-TU CVars defined in VolumetricFogPass.cpp
extern idCVar r_volumetricFog;
extern idCVar r_volumetricFogColumnPixels;
extern idCVar r_volumetricFogQuality;
extern idCVar r_volumetricFogSlices;
extern idCVar r_volumetricFogFar;
extern idCVar r_volumetricFogDistance;
extern idCVar r_volumetricFogAlbedo;
extern idCVar r_volumetricFogFurnace;
extern idCVar r_volumetricFogAnisotropy;
extern idCVar r_volumetricFogCull;
extern idCVar r_volumetricFogHistoryWeight;
extern idCVar r_volumetricFogHistoryClipWeight;
extern idCVar r_volumetricFogJitter;
extern idCVar r_volumetricFogSkip;
extern idCVar r_volumetricFogReflectReach;
extern idCVar r_ssrFogSteps;
extern idCVar r_volumetricFogShadows;
extern idCVar r_volumetricFogDebug;
extern idCVar r_volumetricFogTranslucent;
extern idCVar r_volumetricFogMedia;
extern idCVar r_volumetricFogHeightDistance;
extern idCVar r_volumetricFogHeight;
extern idCVar r_volumetricFogHeightFalloff;
extern idCVar r_volumetricFogHeightAlbedo;
extern idCVar r_volumetricFogDustAlbedo;
extern idCVar r_volumetricFogDustScale;
extern idCVar r_volumetricFogDustWind;
extern idCVar r_volumetricFogDustNoise;
extern idCVar r_volumetricFogDustOctaves;
extern idCVar r_volumetricFogDustErode;
extern idCVar r_volumetricFogDustWarp;
extern idCVar r_volumetricFogLights;
extern idCVar r_volumetricFogLightRate;
extern idCVar r_volumetricFogZones;
extern idCVar r_volumetricFogSliceMask;
extern idCVar r_volumetricFogWaveCull;
extern idCVar r_volumetricFogDepthWarp;
extern idCVar r_volumetricFogBounds;

// External CVars defined in other renderer TUs
extern idCVar r_steerableNoise;
extern idCVar r_volumetricFogLightGrid;
extern idCVar r_fieldFog;
extern idCVar r_volumetricMediaVolumes;
extern idCVar r_fieldFogCutHeight;
extern idCVar r_fieldFogTail;
extern idCVar r_fieldFogAlbedo;

// Cross-TU internal helpers defined in VolumetricFogPass.cpp
float FroxelHalton( int index, int base );
bool FroxelTestBox( idVec3& origin, idVec3& halfSize, float& distance, idVec3& velocity );
float FroxelGlobalFogDistance();
float FroxelHeightFogDistance();
float FroxelDustDistance();
bool FroxelHasMediaPass();
bool FroxelMediaScatter();
bool FroxelViewHasFogLight( const viewDef_t* viewDef );
bool FroxelHasMedium( const viewDef_t* viewDef );

#endif // __VOLUMETRICFOGPASS_LOCAL_H__
