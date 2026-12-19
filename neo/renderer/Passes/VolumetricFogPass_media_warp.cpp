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
#include "VolumetricFogPass_local.h"
#include "renderer/VolumetricFog.h"		// the take rule and the reach
#include "renderer/MediaLayers.h"		// TRACK M ( WP-B1 ): the CPU twin, for the probe of the fallback's boxes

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
