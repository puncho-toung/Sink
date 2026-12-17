/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.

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

===========================================================================
*/
#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "MediaLayers.h"
#include "Passes/VolumetricFogPass_cb.h"		// WP-B1: fogMedium_t, the fallback's boxes
#include <atomic>								// review L-1: the counts the back end reads

/*
===============================================================================

	Track M ( WP-M1b ): the render world's placed fog volumes, the test volumes of r_volumetricMediaTest and a view's
	list of them ( MediaVolume.h ). Nothing here knows how a renderer draws them.

===============================================================================
*/

idCVar r_volumetricMediaVolumes( "r_volumetricMediaVolumes", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "track M: placed fog volumes ( layered height fields ) reach the views; 0 = no volume reaches any view ( the picture as before track M )" );
static idCVar r_volumetricMediaTest( "r_volumetricMediaTest", "", CVAR_RENDERER | CVAR_NEW, "test: placed fog volumes in the view's world, ';' between them: \"kind x y z ex ey ez D [key=value ...]\", kind box, ellipsoid ( sphere ), capx, capz; "
									 "keys bottom top density soft edge=top,bottom freq seed bias rim interior=amount,freq ( M1c: noise=type,octaves,gain,metric slot1=type,op,octaves,metric,freq,gain,strength,bias slot2= rimform=0|1 element=N anchor=0|1 ) albedo angles=pitch,yaw,roll vel=x,y,z ( units a second of game time ) n=count step=units ( count copies on a square grid in x and y, step apart ); empty = none" );

static idCVar r_volumetricMediaTestElements( "r_volumetricMediaTestElements", "", CVAR_RENDERER | CVAR_NEW, "test ( M1c ): the primary world's element table from index 0, ';' between entries: \"D r g b [g]\" ( distance, albedo per channel, phase g ); a test layer takes one with element=N; empty = no element" );

static idCVar r_volumetricMediaTestClock( "r_volumetricMediaTestClock", "-1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "test ( M1c ): the time in ms that moves the test volumes ( vel= ); -1 = the view's game time" );
static idCVar r_volumetricMediaNoisyMax( "r_volumetricMediaNoisyMax", "16", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "track M: the nearest this many volumes with noise draw it; the rest draw their mean look without billows ( the noise's budget )", 0, MAX_MEDIA_VIEW_VOLUMES );

extern idCVar r_volumetricMediaDebug;		// M1c ( Passes/FroxelMediaLayers.cpp )

// WP-B1 ( the unified design's 3.6 ): fog placements, the map's blanket, the fallbacks
idCVar r_fieldFog( "r_fieldFog", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE | CVAR_NEW, "the layered height field fog: placed fog volumes and the map's blanket ( worldspawn's fog_height keys ) as layers; 0 = its fallbacks: the analytic height fog, the dust and the global fog as before, and each placed volume as a plain box with its penumbra, tail and edge noise" );
idCVar r_fieldFogTail( "r_fieldFogTail", "16", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the blanket's tail: units above its top over which it thins to 1 / e ( 0 = a top that reads as a layer, soft over r_fieldFogSoftness ). The worldspawn's key fog_height_falloff where the map sets it", 0.0f, 4096.0f );
// the owner, 2026-12-03 ( decision 26 ): "Map-wide mist's brightness: 0.3". The blanket's own albedo: V4's height fog ( r_fieldFog 0 ) keeps
// r_volumetricFogHeightAlbedo and its 0.9
idCVar r_fieldFogAlbedo( "r_fieldFogAlbedo", "0.3", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the blanket's brightness: the share of the light it takes out that it scatters. The worldspawn's key fog_height_albedo where the map sets it ( r_volumetricFogHeightAlbedo, the same key, is the fallback's )", 0.0f, 1.0f );
idCVar r_fieldFogSoftness( "r_fieldFogSoftness", "12", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the blanket's softness: units its top is blurred over where it has no tail. The worldspawn's key fog_height_softness", 0.0f, 256.0f );
// WP-B1b: the blanket's top noise ( worldspawn fog_height_noise, fog_height_noise_scale, fog_height_noise_octaves, fog_height_noise_drift )
idCVar r_fieldFogNoise( "r_fieldFogNoise", "4", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the blanket's top noise: units its top rises and falls ( 0 = a flat top ). The worldspawn's key fog_height_noise", 0.0f, 256.0f );
idCVar r_fieldFogNoiseScale( "r_fieldFogNoiseScale", "96", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the blanket's top noise: its widest cell in units ( each further octave half as wide ). The worldspawn's key fog_height_noise_scale", 1.0f, 65536.0f );
idCVar r_fieldFogNoiseOctaves( "r_fieldFogNoiseOctaves", "3", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "the blanket's top noise: its octaves ( 3: cells of 96, 48 and 24 units ). The worldspawn's key fog_height_noise_octaves", 1, 8 );
idCVar r_fieldFogNoiseDrift( "r_fieldFogNoiseDrift", "0", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the blanket's top noise: its drift in units a second along the world's x ( 0 = still ). The worldspawn's key fog_height_noise_drift", -1024.0f, 1024.0f );
idCVar r_steerableNoise( "r_steerableNoise", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-R5b: enable Rice steerable anisotropic Perlin noise (MEDIA_NOISE_STEERABLE=6, FOG_NOISE_STEERABLE=5) and t8 swirl eddies; 0 = isotropic fBm baseline" );
static idCVar r_steerableSwirlTest( "r_steerableSwirlTest", "", CVAR_RENDERER | CVAR_NEW, "WP-R5b test: ';' separated Rankine swirl eddies \"x y z R strength [ax ay az]\"; empty = none" );
idCVar r_mediaElements( "r_mediaElements", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-M1d: populate render world elements from element decls (base/decls/*.decl); 0 = baseline manual table only" );
idCVar r_mediaStir( "r_mediaStir", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "WP-M2: enable interactive media field events (AddFieldEvent) and 64x64 RG16F stir tiles (t9); 0 = off (0 B / 0 us)" );
idCVar r_mediaStirMaxTiles( "r_mediaStirMaxTiles", "32", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "WP-M2: maximum active 64x64 RG16F stir tiles (0..32)", 0, MAX_MEDIA_STIR_TILES );
extern idCVar r_volumetricFogHeightDistance;	// Passes/VolumetricFogPass.cpp: the height fog's keys make the blanket
extern idCVar r_volumetricFogHeight;
extern idCVar r_volumetricFogHeightAlbedo;
extern idCVar r_volumetricFog;					// review L-9 ( Passes/VolumetricFogPass.cpp )


// review L-1: both counts are written on the game thread ( Add / Update / FreeMediaDef ) and read by the back end on the main thread
// ( FroxelMediaScatter, FroxelHasMediaPass ): atomic, so that the back end never reads a def
static const float MEDIA_MIN_DISTANCE = 0.1f;		// review L-4: the shortest D a volume or an element takes ( V4's FROXEL_MIN_FOG_DISTANCE )

static std::atomic<int>	mediaScatterDefs( 0 );		// live defs with an albedo above 0, in every world ( R_MediaVolumesMayScatter )
static std::atomic<int>	mediaFallbackDefs( 0 );		// live defs the fallback draws as V4's boxes, in every world ( R_MediaFallbackDefs )
static int	mediaChangeSerial = 0;		// the last change stamp given ( idRenderMediaLocal::changeCount )
static std::atomic<int> mediaStirClearSerial( 0 );

int R_MediaStirClearSerial()
{
	return mediaStirClearSerial.load( std::memory_order_acquire );
}

/*
====================
R_MediaSyncElements ( WP-M1d )

Syncs declManager element declarations into world->mediaElements[0..15] when r_mediaElements is 1,
and clears decl-populated slots back to 0 when disabled ( preserving r_volumetricMediaTestElements ).
====================
*/
static void R_MediaSyncElements( idRenderWorldLocal* world )
{
	if( world == NULL || r_volumetricMediaTestElements.GetString()[0] != '\0' )
	{
		return;
	}
	if( !r_mediaElements.GetBool() )
	{
		if( world->mediaElementDeclSerial != 0 )
		{
			const renderMediaElement_t empty = {};
			for( int i = 0; i < MAX_MEDIA_ELEMENTS; i++ )
			{
				world->SetMediaElement( i, empty );
			}
			world->mediaElementDeclSerial = 0;
		}
		return;
	}
	const int rev = idDeclElement::GetRevision();
	if( world->mediaElementDeclSerial == rev )
	{
		return;
	}
	static int lastWarnedCount = 0;
	const int numDecls = declManager->GetNumDecls( DECL_ELEMENT );
	if( numDecls > MAX_MEDIA_ELEMENTS && lastWarnedCount != numDecls )
	{
		lastWarnedCount = numDecls;
		common->Warning( "r_mediaElements: %d element decls exceed MAX_MEDIA_ELEMENTS (%d); slots >= %d ignored", numDecls, MAX_MEDIA_ELEMENTS, MAX_MEDIA_ELEMENTS );
	}
	const int count = Min( numDecls, MAX_MEDIA_ELEMENTS );
	for( int i = 0; i < count; i++ )
	{
		const idDeclElement* el = static_cast<const idDeclElement*>( declManager->DeclByIndex( DECL_ELEMENT, i, true ) );
		renderMediaElement_t dst = {};
		if( el != NULL )
		{
			dst.distance = el->GetDistance();
			dst.albedo = el->GetAlbedo();
			dst.phaseG = el->GetPhaseG();
		}
		world->SetMediaElement( i, dst );
	}
	const renderMediaElement_t empty = {};
	for( int i = count; i < MAX_MEDIA_ELEMENTS; i++ )
	{
		world->SetMediaElement( i, empty );
	}
	world->mediaElementDeclSerial = idDeclElement::GetRevision();
}

/*
====================
idRenderWorldLocal::AddFieldEvent ( WP-M2 )
====================
*/
static bool R_Vec3Finite( const idVec3& v )
{
	return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
}

void idRenderWorldLocal::AddFieldEvent( const renderFieldEvent_t& ev )
{
	if( !r_mediaStir.GetBool() || r_mediaStirMaxTiles.GetInteger() <= 0 || ( ev.eventFlags & 1 ) != 0 )
	{
		return;
	}
	if( !std::isfinite( ev.radius ) || !( ev.radius > 0.0f ) || !std::isfinite( ev.strength ) || !( fabsf( ev.strength ) > 1e-6f ) || !R_Vec3Finite( ev.origin ) )
	{
		return;
	}
	renderFieldEvent_t clean = ev;
	clean.radius = idMath::ClampFloat( 1.0f, 1024.0f, ev.radius );
	clean.strength = idMath::ClampFloat( -64.0f, 64.0f, ev.strength );
	if( !R_Vec3Finite( clean.velocity ) || clean.velocity.LengthSqr() < 1e-12f )
	{
		clean.velocity.Set( 0.0f, 0.0f, 1.0f );
	}
	if( pendingFieldEvents.Num() < MAX_MEDIA_STIR_EVENTS )
	{
		pendingFieldEvents.Append( clean );
	}
	if( clean.type == FIELD_EVENT_STIR )
	{
		idVec3 axis = clean.velocity;
		if( axis.Normalize() < 1e-4f )
		{
			axis.Set( 0.0f, 0.0f, 1.0f );
		}
		// Merge into nearby active vortex if close, else append within 16-eddy cap
		for( int i = 0; i < dynamicEddies.Num(); i++ )
		{
			mediaDynamicEddy_t& d = dynamicEddies[i];
			if( ( d.worldOrigin - clean.origin ).LengthSqr() < 1024.0f && fabsf( d.radius - clean.radius ) < 32.0f )
			{
				d.worldOrigin = clean.origin;
				d.axis = axis;
				d.radius = Max( d.radius, clean.radius );
				d.strength = idMath::ClampFloat( -16.0f, 16.0f, d.strength + clean.strength );
				return;
			}
		}
		if( dynamicEddies.Num() < MAX_MEDIA_SWIRL_EDDIES )
		{
			mediaDynamicEddy_t d;
			d.worldOrigin = clean.origin;
			d.axis = axis;
			d.radius = clean.radius;
			d.strength = idMath::ClampFloat( -16.0f, 16.0f, clean.strength );
			d.decayRate = 0.9f;
			dynamicEddies.Append( d );
		}
	}
}

/*
====================
R_MediaVolumePadding

How far a volume's fog can reach above its shape's top and below its bottom: the edge noise's displacement and half
the softness ( the core's own clip, media_layers.inc.hlsl; a renderer that widens the softness by its footprint pads
this by half the footprint itself ).
====================
*/
static float R_MediaVolumePadding( const renderMedia_t& m )
{
	float reach = 0.0f;
	for( int i = 0; i < m.numLayers; i++ )
	{
		const renderMediaLayer_t& l = m.layers[i];
		reach = Max( reach, 0.5f * Max( l.edgeTop, l.edgeBottom ) * ( 1.0f + 2.0f * idMath::Fabs( l.noiseBias ) ) + 0.5f * l.softness
					 + ( ( m.shape == MEDIA_SHAPE_BOX ) ? 5.54f * l.tail : 0.0f ) );		// the look bite: a box's tail, to 1/255
	}
	return reach + 1.0f;
}

// WP-B1: the layer's look keys as the CPU twin takes them ( the GPU's look0 lanes; the outline noise stays the GPU's )
void R_MediaGpuLookToCore( const idVec4& look0, const idVec4& look1, mediaLayerCore_t& out )
{
	out.penumbra[0] = look0.x;
	out.penumbra[1] = look0.y;
	out.falloff = look0.z;
	out.tail = look0.w;
}

// M1c: a volume with a layer of the world's element table ( it needs no distance of its own )
static bool R_MediaUsesWorldElements( const renderMedia_t& m )
{
	for( int i = 0; i < m.numLayers; i++ )
	{
		if( m.layers[i].element >= 0 )
		{
			return true;
		}
	}
	return false;
}

// review L-9: a volume with a layer of density above 0 ( a placement cleared by start_clear or fogClear holds none: no fog, no work )
static bool R_MediaHasDensity( const renderMedia_t& m )
{
	for( int i = 0; i < m.numLayers; i++ )
	{
		if( m.layers[i].density > 0.0f )
		{
			return true;
		}
	}
	return false;
}

static bool R_MediaIsSteerableOrStandard( const int t )
{
	return ( t >= MEDIA_NOISE_FBM && t <= MEDIA_NOISE_CURL ) || t == MEDIA_NOISE_STEERABLE;
}

static bool R_MediaIsEdgeNoise( const int t )
{
	return ( t >= MEDIA_NOISE_FBM && t <= MEDIA_NOISE_PERLINWORLEY ) || t == MEDIA_NOISE_STEERABLE;
}

// M1c: a volume whose layers have noise ( the budget's count )
static bool R_MediaHasNoise( const renderMedia_t& m )
{
	if( ( m.placement != MEDIA_PLACEMENT_NONE && m.distance <= 0.0f && !R_MediaUsesWorldElements( m ) ) || !R_MediaHasDensity( m ) )
	{
		return false;		// WP-B1b: a hole draws no noise ( Neon's review: it took a slot of the budget ); review L-9: nor a cleared volume
	}
	for( int i = 0; i < m.numLayers; i++ )
	{
		const renderMediaLayer_t& l = m.layers[i];
		if( ( l.edgeTop + l.edgeBottom > 0.0f && R_MediaIsEdgeNoise( l.edgeType ) ) || l.outline > 0.0f
				|| R_MediaIsSteerableOrStandard( l.slots[0].type ) || R_MediaIsSteerableOrStandard( l.slots[1].type ) )
		{
			return true;
		}
	}
	return false;
}

static bool R_MediaScatters( const renderMedia_t& m )
{
	// M1c: a layer of the world's element table may scatter whatever the volume's own albedo ( the table can change )
	for( int i = 0; i < m.numLayers; i++ )
	{
		if( m.layers[i].element >= 0 && m.layers[i].density > 0.0f )		// review L-9
		{
			return true;
		}
	}
	return m.albedo > 0.0f && m.distance > 0.0f && R_MediaHasDensity( m );		// review L-9 ( it implies a layer )
}

// review L-1: a def that r_fieldFog 0 draws as one of V4's boxes ( R_MediaFallbackList's test, counted for R_MediaFallbackDefs )
static bool R_MediaFallbackCounts( const renderMedia_t& m )
{
	return m.numLayers > 0 && m.placement != MEDIA_PLACEMENT_BLANKET && ( m.distance > 0.0f || R_MediaUsesWorldElements( m ) ) && R_MediaHasDensity( m );		// review S2-A7: a cleared one is no box
}

/*
====================
idRenderWorldLocal::SetMediaElement ( M1c )
====================
*/
void idRenderWorldLocal::SetMediaElement( int index, const renderMediaElement_t& element )
{
	if( index < 0 || index >= MAX_MEDIA_ELEMENTS )
	{
		return;
	}
	renderMediaElement_t e = element;
	e.distance = ( e.distance > 0.0f ) ? Max( e.distance, MEDIA_MIN_DISTANCE ) : 0.0f;		// review L-4: no infinite sigma_t; NaN = empty
	for( int i = 0; i < 3; i++ )
	{
		e.albedo[i] = idMath::ClampFloat( 0.0f, 1.0f, e.albedo[i] );
	}
	e.phaseG = idMath::ClampFloat( -0.99f, 0.99f, e.phaseG );
	if( memcmp( &e, &mediaElements[index], sizeof( e ) ) != 0 )
	{
		mediaElements[index] = e;
		mediaElementStamp++;
	}
}

static void R_MediaDeriveBounds( idRenderMediaLocal* def )
{
	const renderMedia_t& m = def->parms;
	def->padding = R_MediaVolumePadding( m );
	// WP-B1: the blanket is padded above only ( its bottom lies under the map's lowest floor )
	const float below = ( m.placement == MEDIA_PLACEMENT_BLANKET ) ? 0.0f : def->padding;
	const idBounds local( idVec3( -m.extents.x, -m.extents.y, -m.extents.z - below ), idVec3( m.extents.x, m.extents.y, m.extents.z + def->padding ) );
	def->worldBounds.FromTransformedBounds( local, m.origin, m.axis );
}

// review S2-A12: idMath::ClampFloat passes NaN ( a map key "nan" ); this gives the low end
static float R_MediaClamp( const float lo, const float hi, const float v )
{
	return ( v >= lo ) ? ( ( v <= hi ) ? v : hi ) : lo;
}

static void R_MediaSanitize( renderMedia_t& m )
{
	// review L-4: 5.54 / D overflows float below D = 1.6e-38 ( a script's setDistance ), and inf * 0 is NaN in the kernels; V4's floor
	// ( FROXEL_MIN_FOG_DISTANCE ). 0 ( a hole ) and NaN give 0
	m.distance = ( m.distance > 0.0f ) ? Max( m.distance, MEDIA_MIN_DISTANCE ) : 0.0f;
	m.numLayers = idMath::ClampInt( 0, MAX_MEDIA_LAYERS, m.numLayers );
	m.placement = idMath::ClampInt( MEDIA_PLACEMENT_NONE, MEDIA_PLACEMENT_BLANKET, m.placement );		// WP-B1
	m.albedo = R_MediaClamp( 0.0f, 1.0f, m.albedo );		// sigma_s never above sigma_t
	for( int i = 0; i < m.numLayers; i++ )
	{
		// a layer only takes light out ( no negative density ) and stays inside its shape
		renderMediaLayer_t& l = m.layers[i];
		l.bottom = R_MediaClamp( 0.0f, 1.0f, l.bottom );
		l.top = R_MediaClamp( l.bottom, 1.0f, l.top );
		l.density = R_MediaClamp( 0.0f, 64.0f, l.density );		// review S2-B12: the test key's density= is unbounded above
		// lane L S1 ( the S1 review's finding 9 ): lengths bounded above as the tail is ( 4096 units ): a key of "1e39" parses to infinity,
		// and the kernels' inf * 0 ( an amount times a share of 0 ) is NaN; NaN gives 0
		l.softness = R_MediaClamp( 0.0f, 4096.0f, l.softness );
		l.edgeTop = R_MediaClamp( 0.0f, 4096.0f, l.edgeTop );
		l.edgeBottom = R_MediaClamp( 0.0f, 4096.0f, l.edgeBottom );
		l.rim = R_MediaClamp( 0.0f, 4096.0f, l.rim );
		l.interior = R_MediaClamp( 0.0f, 1.0f, l.interior );
		l.noiseBias = R_MediaClamp( -0.5f, 0.5f, l.noiseBias );
		l.element = idMath::ClampInt( -1, MAX_MEDIA_ELEMENTS - 1, l.element );
		l.edgeType = idMath::ClampInt( MEDIA_NOISE_NONE, MEDIA_NOISE_STEERABLE, l.edgeType );
		l.edgeOctaves = idMath::ClampInt( 1, 8, l.edgeOctaves );
		l.edgeGain = R_MediaClamp( 0.0f, 1.0f, l.edgeGain );
		l.edgeMetric = ( l.edgeType == MEDIA_NOISE_STEERABLE ) ? idMath::ClampInt( 0, 65535, l.edgeMetric ) : idMath::ClampInt( 0, 1, l.edgeMetric );
		l.noiseFreq = Max( l.noiseFreq, 0.0f );
		l.rimForm = idMath::ClampInt( 0, 1, l.rimForm );
		for( int s = 0; s < 2; s++ )
		{
			renderMediaSlot_t& slot = l.slots[s];
			slot.type = idMath::ClampInt( MEDIA_NOISE_NONE, MEDIA_NOISE_STEERABLE, slot.type );
			slot.op = idMath::ClampInt( MEDIA_OP_MULTIPLY, MEDIA_OP_REMAP, slot.op );
			slot.octaves = idMath::ClampInt( 1, 8, slot.octaves );
			slot.metric = ( slot.type == MEDIA_NOISE_STEERABLE ) ? idMath::ClampInt( 0, 65535, slot.metric ) : idMath::ClampInt( 0, 1, slot.metric );
			slot.frequency = Max( slot.frequency, 0.0f );
			slot.gain = R_MediaClamp( 0.0f, 1.0f, slot.gain );
			slot.strength = R_MediaClamp( -64.0f, 64.0f, slot.strength );
			slot.bias = R_MediaClamp( -1.0f, 1.0f, slot.bias );
		}
		l.anchor = ( l.anchor >= 0.5f ) ? 1.0f : 0.0f;
		// the look bite
		l.penumbra[0] = R_MediaClamp( 0.0f, 1.0f, l.penumbra[0] );
		l.penumbra[1] = R_MediaClamp( 0.0f, 1.0f, l.penumbra[1] );
		l.falloff = idMath::ClampInt( 0, 2, l.falloff );
		l.tail = ( l.tail > 1e-3f ) ? Min( l.tail, 4096.0f ) : 0.0f;		// no sub-millimetre tail ( Neon's review: 1 / tail )
		l.outline = R_MediaClamp( 0.0f, 4096.0f, l.outline );		// lane L S1 ( finding 9 ): func_mediavolume's edge_noise sets it with the edge amounts
		l.outlineCell = Max( l.outlineCell, 1.0f );
		l.rimNoise = idMath::ClampInt( 0, 1, l.rimNoise );
		l.topNoise = ( m.placement != MEDIA_PLACEMENT_NONE && l.topNoise != 0 && l.edgeTop > 0.0f ) ? 1 : 0;		// WP-B1b: a placement's alone
		l.topDrift = R_MediaClamp( -1024.0f, 1024.0f, l.topDrift );
	}
	m.extents.x = Max( m.extents.x, 0.01f );
	m.extents.y = Max( m.extents.y, 0.01f );
	m.extents.z = Max( m.extents.z, 0.01f );
	// review L-21: a non-finite or absurd place, frame or size ( a script's setTop( 1e39 ) parses to infinity ) would put 0 * inf = NaN
	// in the GPU frame: such a volume keeps no layer ( no fog, not listed ). The test also fails for NaN
	bool finite = true;
	for( int i = 0; i < 3; i++ )
	{
		finite = finite && idMath::Fabs( m.origin[i] ) < 1e9f && m.extents[i] < 1e9f;
		for( int j = 0; j < 3; j++ )
		{
			finite = finite && idMath::Fabs( m.axis[i][j] ) <= 2.0f;
		}
	}
	if( !finite )
	{
		m.numLayers = 0;
	}
	else
	{
		// lane L S1 ( the S1 review's finding 8 ): the kernels take the frame's rows as unit axes at right angles ( MediaVolumeFrame, the
		// self-shadow's winner cull ). A mapper's "rotation" with a scaled or skewed row ( rows up to 2 pass the test above ) made every
		// kernel draw the volume squashed or stretched along that row ( by 1 / its length ) inside bounds the CPU grew by its length, and the
		// winner cull skip winners whose outline the lamp's segment meets ( their hole then kept the blanket's shadow: darker ). Such a frame
		// is made orthonormal: its up row's direction kept, the first row put at right angles to it, the second their cross product; the
		// volume keeps its extents ( the brush or "size" ). A frame orthonormal to 1e-4 keeps its bits ( a rotation in float, angles= )
		bool orthonormal = true;
		for( int i = 0; i < 3; i++ )
		{
			for( int j = i; j < 3; j++ )
			{
				orthonormal = orthonormal && idMath::Fabs( ( m.axis[i] * m.axis[j] ) - ( ( i == j ) ? 1.0f : 0.0f ) ) <= 1e-4f;
			}
		}
		if( !orthonormal )
		{
			idVec3 z = m.axis[2];
			if( z.LengthSqr() < 1e-12f )
			{
				z.Set( 0.0f, 0.0f, 1.0f );		// no up row: the world's
			}
			z.Normalize();
			idVec3 x = m.axis[0] - ( m.axis[0] * z ) * z;
			if( x.LengthSqr() < 1e-12f )
			{
				idVec3 y;
				z.NormalVectors( x, y );		// the first row along the up row, or none: any at right angles
			}
			x.Normalize();
			m.axis[0] = x;
			m.axis[1] = z.Cross( x );
			m.axis[2] = z;
		}
	}
	if( m.shape == MEDIA_SHAPE_CAPSULE_X )
	{
		m.extents.z = m.extents.y;							// radius ey ( = ez ), ex at least the radius
		m.extents.x = Max( m.extents.x, m.extents.y );
	}
	else if( m.shape == MEDIA_SHAPE_CAPSULE_Z )
	{
		m.extents.y = m.extents.x;							// radius ex ( = ey ), ez at least the radius
		m.extents.z = Max( m.extents.z, m.extents.x );
	}
	else if( m.shape != MEDIA_SHAPE_ELLIPSOID )
	{
		m.shape = MEDIA_SHAPE_BOX;
	}
}

/*
====================
idRenderWorldLocal::AddMediaDef / UpdateMediaDef / FreeMediaDef / GetRenderMedia
====================
*/
qhandle_t idRenderWorldLocal::AddMediaDef( const renderMedia_t* media )
{
	int handle = mediaDefs.FindNull();
	if( handle == -1 )
	{
		handle = mediaDefs.Append( NULL );
	}
	idRenderMediaLocal* def = new( TAG_RENDER ) idRenderMediaLocal;
	memset( def, 0, sizeof( *def ) );
	def->world = this;
	def->index = handle;
	mediaDefs[handle] = def;
	UpdateMediaDef( handle, media );
	return handle;
}

void idRenderWorldLocal::UpdateMediaDef( qhandle_t handle, const renderMedia_t* media )
{
	if( handle < 0 || handle >= mediaDefs.Num() || mediaDefs[handle] == NULL || media == NULL )
	{
		common->Warning( "idRenderWorld::UpdateMediaDef: invalid handle %i", handle );
		return;
	}
	idRenderMediaLocal* def = mediaDefs[handle];
	renderMedia_t parms = *media;
	R_MediaSanitize( parms );
	const bool scattered = R_MediaScatters( def->parms ) && def->changeCount > 0;
	const bool counted = R_MediaFallbackCounts( def->parms ) && def->changeCount > 0;		// review L-1
	if( def->changeCount > 0 && memcmp( &parms, &def->parms, sizeof( parms ) ) == 0 )
	{
		return;
	}
	def->parms = parms;
	def->changeCount = mediaChangeSerial = ( mediaChangeSerial >= INT_MAX ) ? 1 : mediaChangeSerial + 1;		// unique across defs: a def made again in a freed slot is another volume. Review S2-A13: never 0 or below ( counted, above, reads > 0 )
	R_MediaDeriveBounds( def );
	// the count read without a view moves only when this def's answer changes ( never down and up again )
	const bool scatters = R_MediaScatters( def->parms );
	if( scatters != scattered )
	{
		mediaScatterDefs += scatters ? 1 : -1;
	}
	const bool counts = R_MediaFallbackCounts( def->parms );		// review L-1
	if( counts != counted )
	{
		mediaFallbackDefs += counts ? 1 : -1;
	}
}

void idRenderWorldLocal::FreeMediaDef( qhandle_t handle )
{
	if( handle < 0 || handle >= mediaDefs.Num() || mediaDefs[handle] == NULL )
	{
		common->Warning( "idRenderWorld::FreeMediaDef: invalid handle %i", handle );
		return;
	}
	if( R_MediaScatters( mediaDefs[handle]->parms ) && mediaDefs[handle]->changeCount > 0 )
	{
		mediaScatterDefs--;
	}
	if( R_MediaFallbackCounts( mediaDefs[handle]->parms ) && mediaDefs[handle]->changeCount > 0 )		// review L-1
	{
		mediaFallbackDefs--;
	}
	delete mediaDefs[handle];
	mediaDefs[handle] = NULL;
}

const renderMedia_t* idRenderWorldLocal::GetRenderMedia( qhandle_t handle ) const
{
	if( handle < 0 || handle >= mediaDefs.Num() || mediaDefs[handle] == NULL )
	{
		return NULL;
	}
	return &mediaDefs[handle]->parms;
}

/*
====================
R_MediaVolumesMayScatter

Whether some world holds a placed volume that scatters light, with the switch on: the fog's question without a view
( which lights it keeps alive, whether it reads records ). A volume out of sight only costs a frame's records.
====================
*/
bool R_MediaVolumesMayScatter()
{
	return r_volumetricMediaVolumes.GetBool() && mediaScatterDefs.load( std::memory_order_relaxed ) > 0;
}

/*
===============================================================================

	The test volumes ( r_volumetricMediaTest ): render-world defs of the view's world, remade when the cvar changes,
	moved by their velocity with the view's game time.

===============================================================================
*/

struct mediaTestVolume_t
{
	qhandle_t		handle;
	renderMedia_t	parms;
	idVec3			velocity;
};

static idList<mediaTestVolume_t>	mediaTests;
static idRenderWorldLocal*			mediaTestWorld = NULL;

static bool R_MediaParseFloats( const char* value, float* out, int count )
{
	idStr v( value );
	v.Replace( ",", " " );
	float tmp[3] = { 0.0f, 0.0f, 0.0f };
	const int n = sscanf( v.c_str(), "%f %f %f", &tmp[0], &tmp[1], &tmp[2] );
	for( int i = 0; i < count; i++ )
	{
		out[i] = tmp[i];
	}
	return n == count;
}

// M1c: up to max numbers, ',' between them; returns how many were read ( the rest of out keeps its defaults )
// WP-B1b ( the unified design's 3.6: "a placement's kind carries two slow octaves of detail by default ( 24 and 96 units long, 4 high ),
// each faded where a slice is too deep to follow it" ): the layer's edge noise as its top noise. fBm of cell `cell` and `octaves`
// octaves ( lacunarity 2: 96, 48, 24 by default ), the top moved up and down by up to `amount` units, the floor not at all; the field
// kernel holds the octaves its step rule cuts over each piece ( the look bite's third way ). 0: no top noise
static void R_MediaTopNoise( renderMediaLayer_t& l, float amount, float cell, int octaves, float drift )
{
	if( amount <= 0.0f )
	{
		l.topNoise = 0;
		l.topDrift = 0.0f;
		l.edgeTop = 0.0f;
		return;
	}
	l.topNoise = 1;
	l.edgeTop = 2.0f * amount;
	l.edgeBottom = 0.0f;
	l.noiseFreq = 1.0f / Max( cell, 1.0f );
	l.noiseBias = 0.0f;
	{
		// Always encode steerable parms cleanly; R_MediaLayerSlotsToGpu downgrades to FBM when r_steerableNoise == 0
		const int angle8 = ( drift < 0.0f ) ? 128 : 0;
		l.edgeType = MEDIA_NOISE_STEERABLE;
		l.edgeMetric = ( 64 << 8 ) | angle8;
	}
	l.edgeOctaves = idMath::ClampInt( 1, 8, octaves );
	l.edgeGain = 0.5f;
	l.topDrift = drift;
}

static int R_MediaParseN( const char* value, float* out, const int max )
{
	idStr v( value );
	v.Replace( ",", " " );
	const char* p = v.c_str();
	int n = 0;
	while( n < max )
	{
		char* end = NULL;
		const float x = strtof( p, &end );
		if( end == p )
		{
			break;
		}
		out[n++] = x;
		p = end;
	}
	return n;
}

static void R_MediaParseTest( const char* text, idList<mediaTestVolume_t>& out )
{
	idStrList entries;
	idStr all( text );
	int start = 0;
	for( int i = 0; i <= all.Length(); i++ )
	{
		if( i == all.Length() || all[i] == ';' )
		{
			idStr e = all.Mid( start, i - start );
			e.StripLeading( ' ' );
			e.StripTrailing( ' ' );
			if( e.Length() > 0 )
			{
				entries.Append( e );
			}
			start = i + 1;
		}
	}
	for( int e = 0; e < entries.Num(); e++ )
	{
		char kind[32];
		renderMedia_t m;
		memset( &m, 0, sizeof( m ) );
		m.axis.Identity();
		int used = 0;
		if( sscanf( entries[e].c_str(), "%31s %f %f %f %f %f %f %f%n", kind, &m.origin.x, &m.origin.y, &m.origin.z, &m.extents.x, &m.extents.y, &m.extents.z, &m.distance, &used ) < 8 )
		{
			common->Warning( "r_volumetricMediaTest: \"%s\" is not \"kind x y z ex ey ez D [key=value ...]\"", entries[e].c_str() );
			continue;
		}
		const idStr k( kind );
		m.shape = ( k.Icmp( "ellipsoid" ) == 0 || k.Icmp( "sphere" ) == 0 ) ? MEDIA_SHAPE_ELLIPSOID : ( k.Icmp( "capx" ) == 0 ) ? MEDIA_SHAPE_CAPSULE_X :
				  ( k.Icmp( "capz" ) == 0 ) ? MEDIA_SHAPE_CAPSULE_Z : MEDIA_SHAPE_BOX;
		m.albedo = 0.9f;
		m.numLayers = 1;
		renderMediaLayer_t& l = m.layers[0];
		l.bottom = 0.0f;
		l.top = 1.0f;
		l.density = 1.0f;
		l.softness = 8.0f;
		l.noiseFreq = 0.02f;
		l.element = -1;
		// M1c: the edge noise is V4's fBm in 2D, three octaves; the rim over the dome's height
		l.edgeType = MEDIA_NOISE_FBM;
		l.edgeOctaves = 3;
		l.edgeGain = 0.5f;
		l.rimForm = 1;		// WP-B1c ( the owner: "Rim: over the dome's height" ); rimform=0 the plan inset
		l.outlineCell = 48.0f;
		for( int s = 0; s < 2; s++ )
		{
			l.slots[s].octaves = 3;
			l.slots[s].gain = 0.5f;
			l.slots[s].strength = 1.0f;
		}
		idVec3 velocity( 0.0f, 0.0f, 0.0f );
		int count = 1;
		float step = 0.0f;
		idStrList keys;
		{
			const idStr rest( entries[e].c_str() + used );
			idStr word;
			for( int i = 0; i <= rest.Length(); i++ )
			{
				if( i == rest.Length() || rest[i] == ' ' || rest[i] == '\t' )
				{
					if( word.Length() > 0 )
					{
						keys.Append( word );
					}
					word.Clear();
				}
				else
				{
					word.Append( rest[i] );
				}
			}
		}
		for( int i = 0; i < keys.Num(); i++ )
		{
			const int eq = keys[i].Find( '=' );
			if( eq <= 0 )
			{
				continue;
			}
			const idStr key = keys[i].Left( eq );
			const char* value = keys[i].c_str() + eq + 1;
			float f[3] = { 0.0f, 0.0f, 0.0f };
			float g[8] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f, 0.0f };
			if( key.Icmp( "bottom" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.bottom = f[0]; }
			else if( key.Icmp( "top" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.top = f[0]; }
			else if( key.Icmp( "density" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.density = f[0]; }
			else if( key.Icmp( "soft" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.softness = Max( f[0], 0.0f ); }
			else if( key.Icmp( "edge" ) == 0 && R_MediaParseFloats( value, f, 2 ) ) { l.edgeTop = Max( f[0], 0.0f ); l.edgeBottom = Max( f[1], 0.0f ); }
			else if( key.Icmp( "freq" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.noiseFreq = f[0]; }
			else if( key.Icmp( "seed" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.noiseSeed = f[0]; }
			else if( key.Icmp( "bias" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.noiseBias = f[0]; }
			else if( key.Icmp( "rim" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.rim = Max( f[0], 0.0f ); }
			else if( key.Icmp( "interior" ) == 0 && R_MediaParseFloats( value, f, 2 ) )
			{
				// M1c: patches of thinner fog: slot 1, fBm taking amount x n off the density ( v = 1 - amount n, the stand-in's form;
				// an erode or a remap of v = 1 is 1 everywhere: Neon's review )
				l.slots[0].type = MEDIA_NOISE_FBM;
				l.slots[0].op = MEDIA_OP_ADD;
				l.slots[0].strength = -f[0];
				l.slots[0].frequency = f[1];
			}
			else if( key.Icmp( "noise" ) == 0 && R_MediaParseN( value, g, 4 ) >= 1 )
			{
				l.edgeType = ( int )g[0];
				l.edgeOctaves = ( g[1] > 0.0f ) ? ( int )g[1] : l.edgeOctaves;
				l.edgeGain = ( g[2] > 0.0f ) ? g[2] : l.edgeGain;
				l.edgeMetric = ( int )g[3];
			}
			else if( ( key.Icmp( "slot1" ) == 0 || key.Icmp( "slot2" ) == 0 ) && R_MediaParseN( value, g, 8 ) >= 5 )
			{
				renderMediaSlot_t& slot = l.slots[key.Icmp( "slot1" ) == 0 ? 0 : 1];
				slot.type = ( int )g[0];
				slot.op = ( int )g[1];
				slot.octaves = ( int )g[2];
				slot.metric = ( int )g[3];
				slot.frequency = g[4];
				slot.gain = g[5];
				slot.strength = g[6];
				slot.bias = g[7];
			}
			else if( key.Icmp( "rimform" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.rimForm = ( int )f[0]; }
			// the look bite: the placement's sides, its tail, the edge noise to the outline ( the unified design's 3.6 )
			else if( key.Icmp( "penumbra" ) == 0 && R_MediaParseN( value, g, 2 ) >= 1 ) { l.penumbra[0] = g[0]; l.penumbra[1] = ( R_MediaParseN( value, f, 2 ) == 2 ) ? f[1] : g[0]; }
			else if( key.Icmp( "falloff" ) == 0 )
			{
				const idStr v( value );
				l.falloff = ( v.Icmp( "smooth" ) == 0 || v.Icmp( "1" ) == 0 ) ? 1 : ( ( v.Icmp( "exponential" ) == 0 || v.Icmp( "2" ) == 0 ) ? 2 : 0 );
			}
			else if( key.Icmp( "tail" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.tail = f[0]; }
			else if( key.Icmp( "outline" ) == 0 && R_MediaParseN( value, g, 2 ) >= 1 ) { l.outline = g[0]; l.outlineCell = ( R_MediaParseN( value, f, 2 ) == 2 ) ? f[1] : l.outlineCell; }
			else if( key.Icmp( "rimnoise" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.rimNoise = ( int )f[0]; }
			else if( key.Icmp( "topnoise" ) == 0 && R_MediaParseN( value, g, 4 ) >= 1 )
			{
				// WP-B1b: a placement's top noise: amount ( units up and down ), cell, octaves, drift ( units a second along x )
				const int n = R_MediaParseN( value, g, 4 );
				R_MediaTopNoise( l, g[0], ( n >= 2 ) ? g[1] : 96.0f, ( n >= 3 ) ? ( int )g[2] : 3, ( n >= 4 ) ? g[3] : 0.0f );
			}
			else if( key.Icmp( "place" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { m.placement = ( f[0] > 0.5f ) ? MEDIA_PLACEMENT_PLACED : MEDIA_PLACEMENT_NONE; }		// WP-B1
			else if( key.Icmp( "element" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.element = ( int )f[0]; }
			else if( key.Icmp( "anchor" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.anchor = f[0]; }
			else if( key.Icmp( "albedo" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { m.albedo = idMath::ClampFloat( 0.0f, 1.0f, f[0] ); }
			else if( key.Icmp( "vel" ) == 0 && R_MediaParseFloats( value, f, 3 ) ) { velocity.Set( f[0], f[1], f[2] ); }
			else if( key.Icmp( "angles" ) == 0 && R_MediaParseFloats( value, f, 3 ) ) { m.axis = idAngles( f[0], f[1], f[2] ).ToMat3(); }
			else if( key.Icmp( "n" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { count = idMath::ClampInt( 1, 1024, ( int )f[0] ); }
			else if( key.Icmp( "step" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { step = f[0]; }
			else
			{
				common->Warning( "r_volumetricMediaTest: unknown or bad key \"%s\"", keys[i].c_str() );
			}
		}
		if( m.distance <= 0.0f && m.placement != MEDIA_PLACEMENT_PLACED )		// WP-B1: a placement of distance 0 is a hole
		{
			continue;
		}
		const int side = idMath::Ftoi( ceilf( idMath::Sqrt( ( float )count ) ) );
		for( int i = 0; i < count; i++ )
		{
			mediaTestVolume_t& t = out.Alloc();
			t.handle = -1;
			t.parms = m;
			t.parms.origin.x += step * ( i % side );
			t.parms.origin.y += step * ( i / side );
			t.velocity = velocity;
		}
	}
}

static void R_MediaTestFree()
{
	if( mediaTestWorld != NULL )
	{
		for( int i = 0; i < mediaTests.Num(); i++ )
		{
			if( mediaTests[i].handle >= 0 )
			{
				mediaTestWorld->FreeMediaDef( mediaTests[i].handle );
			}
		}
	}
	mediaTests.Clear();
	mediaTestWorld = NULL;
}

/*
===============================================================================

	WP-B1: the map's blanket ( the unified design's 3.6 ): the placement whose outline is the map, made from the height fog's
	keys ( worldspawn's fog_height*, through their cvars ) as a render-world def of the primary world, while the layered-field
	fog holds. Its top is fog_height, its distance fog_height_distance, its albedo fog_height_albedo, its tail r_fieldFogTail
	( fog_height_falloff where the map sets it ), its softness r_fieldFogSoftness. A box 2 x MEDIA_BLANKET_HALF across, its
	bottom 64 units under the map's lowest area floor ( "its bottom is whatever lies under it": the surface solve and the floors
	take it from there ).

===============================================================================
*/

// review L-16: the froxel fog widens a layer's softness by up to its largest footprint ( FroxelMediaLayers::MAX_FOOTPRINT, 64 ),
// so its fog reaches up to half of it past the padded bounds; the cull and the idle rules take that much more. Review S2-A4: the
// widening is the vertical softness's alone, sqrt( s^2 + fp^2 ) for s, and the padding holds 0.5 s already: a placement's cull pads
// 0.5 ( sqrt( s^2 + fp^2 ) - s ) along its frame's z, fp its farthest depth's footprint ( R_MediaFootprintPad ); the blanket's top
// keeps the whole 32
static const float	MEDIA_CULL_PAD = 32.0f;
static const float	MEDIA_MAX_FOOTPRINT = 64.0f;	// FroxelMediaLayers::MAX_FOOTPRINT
float R_FroxelFootprintPerDepth( const viewDef_t* viewDef );		// Passes/VolumetricFogPass.cpp

static idVec3 R_MediaFootprintPad( const idRenderMediaLocal* def, const idVec3& eye, const idVec3& forward, const float perDepth )
{
	float s = idMath::INFINITUM;
	for( int i = 0; i < def->parms.numLayers; i++ )
	{
		s = Min( s, def->parms.layers[i].softness );
	}
	s = ( def->parms.numLayers > 0 ) ? Max( s, 0.0f ) : 0.0f;
	const idBounds& b = def->worldBounds;
	float dFar = 0.0f;
	for( int i = 0; i < 8; i++ )
	{
		const idVec3 corner( b[i & 1].x, b[( i >> 1 ) & 1].y, b[( i >> 2 ) & 1].z );
		dFar = Max( dFar, ( corner - eye ) * forward );
	}
	const float fp = Min( MEDIA_MAX_FOOTPRINT, dFar * perDepth );
	const float pad = Min( MEDIA_CULL_PAD, 0.5f * ( idMath::Sqrt( s * s + fp * fp ) - s ) );
	const idVec3& z = def->parms.axis[2];
	return idVec3( idMath::Fabs( z.x ) * pad, idMath::Fabs( z.y ) * pad, idMath::Fabs( z.z ) * pad );
}
static const float	MEDIA_BLANKET_HALF = 262144.0f;	// half its plan extent: past any fog's far end from any eye ( its GPU frame is recentred on the eye )
static qhandle_t			mediaBlanket = -1;
static idRenderWorldLocal*	mediaBlanketWorld = NULL;

static void R_MediaBlanketFree()
{
	if( mediaBlanketWorld != NULL && mediaBlanket >= 0 )
	{
		mediaBlanketWorld->FreeMediaDef( mediaBlanket );
	}
	mediaBlanket = -1;
	mediaBlanketWorld = NULL;
}

static void R_MediaBlanketUpdate( idRenderWorldLocal* world )
{
	const float distance = r_volumetricFogHeightDistance.GetFloat();
	if( !R_FieldFogLayered() || distance <= 0.0f )
	{
		R_MediaBlanketFree();
		return;
	}
	if( mediaBlanketWorld != world )
	{
		R_MediaBlanketFree();
	}
	float floor = idMath::INFINITUM;
	for( int i = 0; i < world->numPortalAreas; i++ )
	{
		const idBounds& b = world->portalAreas[i].globalBounds;
		if( b[0].z <= b[1].z )
		{
			floor = Min( floor, b[0].z );
		}
	}
	const float top = r_volumetricFogHeight.GetFloat();
	const float bottom = Min( ( floor < idMath::INFINITUM ) ? floor - 64.0f : top - 4096.0f, top - 1.0f );
	renderMedia_t m;
	memset( &m, 0, sizeof( m ) );
	m.axis.Identity();
	m.origin.Set( 0.0f, 0.0f, 0.5f * ( top + bottom ) );
	m.extents.Set( MEDIA_BLANKET_HALF, MEDIA_BLANKET_HALF, 0.5f * ( top - bottom ) );
	m.shape = MEDIA_SHAPE_BOX;
	m.distance = distance;
	m.albedo = r_fieldFogAlbedo.GetFloat();		// decision 26
	m.numLayers = 1;
	m.placement = MEDIA_PLACEMENT_BLANKET;
	renderMediaLayer_t& l = m.layers[0];
	l.bottom = 0.0f;
	l.top = 1.0f;
	l.density = 1.0f;
	l.softness = r_fieldFogSoftness.GetFloat();
	l.tail = r_fieldFogTail.GetFloat();
	l.element = -1;
	l.edgeType = MEDIA_NOISE_NONE;
	l.edgeOctaves = 1;
	l.outlineCell = 48.0f;
	for( int s = 0; s < 2; s++ )
	{
		l.slots[s].octaves = 1;
	}
	R_MediaTopNoise( l, r_fieldFogNoise.GetFloat(), r_fieldFogNoiseScale.GetFloat(), r_fieldFogNoiseOctaves.GetInteger(), r_fieldFogNoiseDrift.GetFloat() );		// WP-B1b
	if( mediaBlanket < 0 )
	{
		mediaBlanket = world->AddMediaDef( &m );
		mediaBlanketWorld = world;
	}
	else
	{
		world->UpdateMediaDef( mediaBlanket, &m );		// no change: no new stamp
	}
}

// idRenderWorldLocal::FreeDefs: the world's defs are gone, the test volumes with them
void R_MediaVolumesWorldFreed( idRenderWorldLocal* world )
{
	if( world == mediaTestWorld )
	{
		mediaTests.Clear();
		mediaTestWorld = NULL;
		r_volumetricMediaTest.SetModified();		// made again in the next view of a world
	}
	if( world == mediaBlanketWorld )		// WP-B1
	{
		mediaBlanket = -1;
		mediaBlanketWorld = NULL;
	}
}

// WP-B1: with r_fieldFog 0 ( the layered form off, the volumes switch on ), whether a world holds a placed volume: the fog's
// predicates without a view ( the fallback's boxes are V4's media ). Review L-1: the back end asks this ( FroxelHasMedium ) while
// the game thread adds, changes and frees defs: it reads a count, never the world's list
bool R_MediaFallbackDefs()
{
	return !R_FieldFogLayered() && r_volumetricMediaVolumes.GetBool() && mediaFallbackDefs.load( std::memory_order_relaxed ) > 0;
}

static void R_MediaTestUpdate( idRenderWorldLocal* world, int gameTimeMs )
{
	static idRenderWorldLocal* elementsWorld = NULL;
	if( r_volumetricMediaTestElements.IsModified() || ( elementsWorld != world && r_volumetricMediaTestElements.GetString()[0] != '\0' ) )
	{
		elementsWorld = world;
		world->mediaElementDeclSerial = 0;		// force R_MediaSyncElements to restore decl elements once test cvar is cleared
		// M1c: the test's element table, index 0 up; the rest emptied
		r_volumetricMediaTestElements.ClearModified();
		idStr all( r_volumetricMediaTestElements.GetString() );
		int index = 0;
		int start = 0;
		for( int i = 0; i <= all.Length() && index < MAX_MEDIA_ELEMENTS; i++ )
		{
			if( i == all.Length() || all[i] == ';' )
			{
				renderMediaElement_t e;
				memset( &e, 0, sizeof( e ) );
				const idStr entry = all.Mid( start, i - start );
				if( sscanf( entry.c_str(), "%f %f %f %f %f", &e.distance, &e.albedo.x, &e.albedo.y, &e.albedo.z, &e.phaseG ) >= 4 )
				{
					world->SetMediaElement( index++, e );
				}
				start = i + 1;
			}
		}
		renderMediaElement_t empty;
		memset( &empty, 0, sizeof( empty ) );
		for( ; index < MAX_MEDIA_ELEMENTS; index++ )
		{
			world->SetMediaElement( index, empty );
		}
	}
	if( r_volumetricMediaTest.IsModified() || ( mediaTestWorld != world && r_volumetricMediaTest.GetString()[0] != '\0' ) )
	{
		r_volumetricMediaTest.ClearModified();
		R_MediaTestFree();
		R_MediaParseTest( r_volumetricMediaTest.GetString(), mediaTests );
		mediaTestWorld = world;
		for( int i = 0; i < mediaTests.Num(); i++ )
		{
			mediaTests[i].handle = world->AddMediaDef( &mediaTests[i].parms );
		}
	}
	if( mediaTestWorld != world )
	{
		return;
	}
	// M1c: a clock of the test's own ( r_volumetricMediaTestClock, ms ), so that a gate moves a volume at a steady speed frame
	// by frame and places a fresh one exactly where it got to
	const float seconds = ( ( r_volumetricMediaTestClock.GetInteger() >= 0 ) ? r_volumetricMediaTestClock.GetInteger() : gameTimeMs ) * 0.001f;
	for( int i = 0; i < mediaTests.Num(); i++ )
	{
		const mediaTestVolume_t& t = mediaTests[i];
		if( t.handle >= 0 && t.velocity.LengthSqr() > 0.0f )
		{
			renderMedia_t moved = t.parms;
			moved.origin += t.velocity * seconds;
			world->UpdateMediaDef( t.handle, &moved );
		}
	}
}

/*
====================
R_MediaLayerSlotsToGpu ( M1c )

A layer's noise slots in the GPU's lanes. quiet: the volume is past the view's budget of noisy volumes
( r_volumetricMediaNoisyMax ): its slots are off and their value at the widest cut is baked into the density ( the edge
noise's middle, 0.5, moves nothing but its bias; a density slot's n is its middle plus its bias, through its op ), so the
volume keeps its mean look without its billows ( Neon's read of M1c: zeroing them alone would pop the density ).
====================
*/
static void R_MediaLayerSlotsToGpu( const renderMediaLayer_t& l, const bool quiet, const bool eddiesActive, mediaGpuLayer_t& g )
{
	const bool steerOn = r_steerableNoise.GetBool();
	int edgeType = quiet ? MEDIA_NOISE_NONE : l.edgeType;
	int edgeMetric = l.edgeMetric;
	if( !quiet )
	{
		if( edgeType == MEDIA_NOISE_STEERABLE && !steerOn )
		{
			edgeType = MEDIA_NOISE_FBM;
			edgeMetric = 0;
		}
		else if( edgeType == MEDIA_NOISE_FBM && steerOn && eddiesActive )
		{
			edgeType = MEDIA_NOISE_STEERABLE;
			edgeMetric = 256;		// alpha = 1.0: isotropic away from eddies, steered inside them
		}
	}
	g.noise3.Set( ( float )edgeType, ( float )l.edgeOctaves, l.edgeGain, ( float )edgeMetric );
	idVec4* kinds[2] = { &g.noise1, &g.noise2 };
	idVec4* shapes[2] = { &g.shape1, &g.shape2 };
	float baked = 1.0f;
	for( int s = 0; s < 2; s++ )
	{
		const renderMediaSlot_t& slot = l.slots[s];
		const bool active = R_MediaIsEdgeNoise( slot.type );
		if( quiet && active )
		{
			// the slot's value at the widest cut: fBm's, steerable's and Worley's middles 0.5; Perlin-Worley's remap of them 2/3 ( Neon )
			const float mid = ( slot.type == MEDIA_NOISE_PERLINWORLEY ) ? ( 2.0f / 3.0f ) : 0.5f;
			const float n = idMath::ClampFloat( 0.0f, 1.0f, mid + slot.bias );
			if( slot.op == MEDIA_OP_ADD )
			{
				baked = idMath::ClampFloat( 0.0f, 1.0f, baked + n * slot.strength );
			}
			else if( slot.op == MEDIA_OP_ERODE )
			{
				baked = idMath::ClampFloat( 0.0f, 1.0f, ( baked - n * slot.strength ) / Max( 1.0f - n * slot.strength, 1e-3f ) );
			}
			else if( slot.op == MEDIA_OP_REMAP )
			{
				baked = idMath::ClampFloat( 0.0f, 1.0f, ( baked - n ) / Max( 1.0f - n, 1e-3f ) );
			}
			else
			{
				baked *= n;
			}
		}
		int type = quiet && slot.type != MEDIA_NOISE_TEST ? MEDIA_NOISE_NONE : slot.type;
		int metric = slot.metric;
		if( type == MEDIA_NOISE_STEERABLE && !steerOn )
		{
			type = MEDIA_NOISE_FBM;
			metric = 0;
		}
		else if( type == MEDIA_NOISE_FBM && steerOn && eddiesActive )
		{
			type = MEDIA_NOISE_STEERABLE;
			metric = 256;
		}
		kinds[s]->Set( ( float )type, ( float )slot.op, ( float )slot.octaves, ( float )metric );
		shapes[s]->Set( slot.frequency, slot.gain, slot.strength, slot.bias );
	}
	g.span.z *= baked;
}

/*
====================
R_MediaPlacementSeen, R_MediaBlanketRect ( WP-B1 )

The idle rules of the unified design's 3.6: each portal area's floor is the bottom of its bounds ( found at load ). A placement
is seen where a visible area of this view ( the portal flow's viewCount ) meets its plan box and has its floor under the top of
its padded bounds ( its top, its tail's end ): from a storey above a knee-deep mist none does, though the frustum dips under the
top through the floor, and the view is idle. The blanket's screen box is the union of those areas' portal rectangles ( through
one doorway, the doorway ); not cut by the top's horizon line ( a refinement left for later ). A view outside the world takes
every placement and the whole view.
====================
*/
static bool R_MediaPlacementSeen( const viewDef_t* viewDef, const idRenderMediaLocal* def, const idVec3& pad, int rect[4] )
{
	rect[0] = 1;
	rect[1] = 1;
	rect[2] = 0;
	rect[3] = 0;
	const idRenderWorldLocal* world = viewDef->renderWorld;
	if( viewDef->areaNum < 0 || world->numPortalAreas <= 0 || world->areaScreenRect == NULL )
	{
		return true;
	}
	// review L-16; S2-A4: the floor test takes the frame's z pad. The plan keeps patch 16's 32: this box also cuts the placement's work
	// on the screen ( the fog pass's screenRects ), at portal-area precision, while the lookup's filter reads a froxel column past the
	// fog's edge ( without it a spawned ellipsoid lost 1/255 on 1,076 pixels at an area's edge, S2/spawn.spec s_keys )
	const idVec3 plan( Max( pad.x, MEDIA_CULL_PAD ), Max( pad.y, MEDIA_CULL_PAD ), pad.z );
	const idBounds p( def->worldBounds[0] - plan, def->worldBounds[1] + plan );
	idScreenRect r;
	r.Clear();
	for( int i = 0; i < world->numPortalAreas; i++ )
	{
		const portalArea_t& area = world->portalAreas[i];
		const idBounds& b = area.globalBounds;
		if( area.viewCount != tr.viewCount || b[0].z > b[1].z || b[0].z >= p[1].z )
		{
			continue;
		}
		if( b[0].x < p[1].x && b[1].x > p[0].x && b[0].y < p[1].y && b[1].y > p[0].y )
		{
			r.Union( world->areaScreenRect[i] );
		}
	}
	if( r.IsEmpty() )
	{
		return false;
	}
	rect[0] = r.x1;
	rect[1] = r.y1;
	rect[2] = r.x2;
	rect[3] = r.y2;
	return true;
}

static bool R_MediaBlanketRect( const viewDef_t* viewDef, const idRenderMediaLocal* def, int rect[4] )
{
	const idRenderWorldLocal* world = viewDef->renderWorld;
	if( viewDef->areaNum < 0 || world->numPortalAreas <= 0 || world->areaScreenRect == NULL )
	{
		rect[0] = viewDef->scissor.x1;
		rect[1] = viewDef->scissor.y1;
		rect[2] = viewDef->scissor.x2;
		rect[3] = viewDef->scissor.y2;
		return true;
	}
	const float top = def->worldBounds[1].z + MEDIA_CULL_PAD;		// review L-16
	idScreenRect r;
	r.Clear();
	for( int i = 0; i < world->numPortalAreas; i++ )
	{
		const portalArea_t& area = world->portalAreas[i];
		const idBounds& b = area.globalBounds;
		if( area.viewCount != tr.viewCount || b[0].z > b[1].z || b[0].z >= top )
		{
			continue;
		}
		r.Union( world->areaScreenRect[i] );
	}
	if( r.IsEmpty() )
	{
		return false;
	}
	rect[0] = r.x1;
	rect[1] = r.y1;
	rect[2] = r.x2;
	rect[3] = r.y2;
	return true;
}

/*
====================
R_MediaFallbackList ( WP-B1 )

r_fieldFog 0 ( the layered form off ): every live placed volume of the view's world whose padded bounds meet the frustum, as one of
V4's media of shape FOG_SHAPE_PLACEMENT ( froxel_media_place.cs.hlsl ): its first layer's keys, the same as the layered form reads,
worked at each froxel's centre ( the owner: "the plain box with noise options for the edges, penumbra type controls like with light
emitters" ). An ellipsoid takes the emitter's round falloff in its box, a capsule its box. stampSum: the sum of their change stamps
( a changed one cuts the view's history for a frame: the fallback keeps no moved box of its own ). Returns how many were written.
Review L-1: called on the front end ( R_MediaVolumesCullView ), into frame memory on the view; sigma unscaled ( the back end
multiplies by its store scale, a power of two: the same bits ), stamps[ k ] the stamp entry k adds to the sum.
====================
*/
int R_MediaFallbackList( const viewDef_t* viewDef, fogMedium_t* out, int room, int* stamps )
{
	if( viewDef == NULL || viewDef->renderWorld == NULL || room <= 0 )
	{
		return 0;
	}
	const idRenderWorldLocal* world = viewDef->renderWorld;
	int count = 0;
	for( int i = 0; i < world->mediaDefs.Num() && count < room; i++ )
	{
		const idRenderMediaLocal* def = world->mediaDefs[i];
		if( def == NULL || def->parms.numLayers <= 0 || def->parms.placement == MEDIA_PLACEMENT_BLANKET || def->parms.distance <= 0.0f || !R_MediaHasDensity( def->parms ) )		// review S2-A7
		{
			continue;
		}
		if( idRenderMatrix::CullBoundsToMVP( viewDef->worldCullUnjitteredMVP, def->worldBounds ) )
		{
			continue;
		}
		const renderMedia_t& m = def->parms;
		const renderMediaLayer_t& l = m.layers[0];
		stamps[count] = def->changeCount * 31 + i;
		fogMedium_t& f = out[count++];
		memset( &f, 0, sizeof( f ) );
		const float sigmaT = MEDIA_OPACITY_AT_D / m.distance * l.density;
		f.sigma.Set( m.albedo * sigmaT, m.albedo * sigmaT, m.albedo * sigmaT, sigmaT );
		const idVec3 o( ( float )( ( double )m.origin.x - viewDef->renderOrigin.x ), ( float )( ( double )m.origin.y - viewDef->renderOrigin.y ),
						( float )( ( double )m.origin.z - viewDef->renderOrigin.z ) );
		for( int k = 0; k < 3; k++ )
		{
			f.frame[k].Set( m.axis[k].x, m.axis[k].y, m.axis[k].z, -( m.axis[k] * o ) );
		}
		const idVec3 padded( m.extents.x, m.extents.y, m.extents.z + def->padding );
		f.sphere.Set( o.x, o.y, o.z, 1.0f / padded.LengthSqr() );
		f.shape.Set( ( float )FOG_SHAPE_PLACEMENT, m.extents.x, m.extents.y, m.extents.z );
		const bool round = m.shape == MEDIA_SHAPE_ELLIPSOID;
		f.slot[0].Set( l.penumbra[0], l.penumbra[1], ( float )l.falloff, ( m.shape == MEDIA_SHAPE_BOX ) ? l.tail : 0.0f );
		const float edgeTop = ( l.topNoise != 0 ) ? 0.0f : l.edgeTop;		// WP-B1b: the top noise is the layered form's alone
		f.slot[1].Set( l.softness, edgeTop, 0.0f, round ? 1.0f : 0.0f );
		f.slot[2].Set( l.bottom, l.top, 0.0f, 0.0f );
		// the edge noise in V4's slot 2: its kind and cell ( V4's 3D noise, the same amount and scale )
		// review L-10: where the top noise took the edge noise's keys ( edgeTop 0 here ), the slot is the outline noise alone, at the
		// outline's cell ( outline_scale ), not the top noise's ( top_noise_scale ): a default placement shaved its sides at 96 units
		const float freq = ( edgeTop > 0.0f ) ? l.noiseFreq : 1.0f / l.outlineCell;
		const bool noisy = ( edgeTop > 0.0f || l.outline > 0.0f ) && R_MediaIsEdgeNoise( l.edgeType ) && freq > 0.0f;
		if( noisy )
		{
			const int cells = idMath::ClampInt( 1, 1024, idMath::Ftoi( 1024.0f * freq + 0.5f ) );
			const bool steerOn = r_steerableNoise.GetBool() && ( l.edgeType == MEDIA_NOISE_STEERABLE );
			const int ftype = steerOn ? ( int )FOG_NOISE_STEERABLE : ( ( l.edgeType == MEDIA_NOISE_STEERABLE ) ? ( int )FOG_NOISE_FBM : l.edgeType );
			float fmetric = ( l.edgeType == MEDIA_NOISE_STEERABLE ) ? 0.0f : ( float )l.edgeMetric;
			float dirX = 0.0f, dirY = 0.0f;
			if( steerOn )
			{
				const uint32 pm = ( uint32 )Max( l.edgeMetric, 0 );
				const float theta = ( float )( pm & 255u ) * ( 6.28318530718f / 256.0f );
				const uint32 code = ( pm >> 8u ) & 255u;
				fmetric = ( code == 0u ) ? 2.0f : ( 1.0f + 3.0f * ( ( float )( code - 1u ) / 254.0f ) );
				dirX = cosf( theta );
				dirY = sinf( theta );
			}
			f.slot[3].Set( ( float )ftype, 0.0f, ( float )l.edgeOctaves, fmetric );
			f.slot[4].Set( ( float )cells / 1024.0f, l.edgeGain, 1.0f, l.noiseBias );
			f.slot[5].Set( 1.0f, ( float )cells, dirX, dirY );
		}
		f.noiseOffset.Set( 0.0f, 0.0f, 0.0f, noisy ? 1.0f : 0.0f );
		f.slot[1].z = noisy ? l.outline : 0.0f;		// no noise: no outline shave ( Neon's review: the middle of an absent noise moved it by half )
	}
	return count;
}

/*
====================
R_MediaFallbackToCore ( WP-B1 )

A fallback box's lanes as the CPU twin's layer, for fogProbe: the layered form's density at the probe's points by the same keys.
====================
*/
void R_MediaFallbackToCore( const fogMedium_t& f, mediaLayerCore_t& L )
{
	memset( &L, 0, sizeof( L ) );
	L.shape = ( f.slot[1].w > 0.5f ) ? MEDIA_SHAPE_ELLIPSOID : MEDIA_SHAPE_BOX;
	L.extents[0] = f.shape.y;
	L.extents[1] = f.shape.z;
	L.extents[2] = f.shape.w;
	L.layerBottom = f.slot[2].x;
	L.layerTop = f.slot[2].y;
	L.density = 1.0;
	L.softness = f.slot[1].x;
	L.element = -1;
	L.penumbra[0] = f.slot[0].x;
	L.penumbra[1] = f.slot[0].y;
	L.falloff = f.slot[0].z;
	L.tail = f.slot[0].w;
}

/*
====================
R_MediaVolumesCullView

The view's list of placed volumes ( viewDef_t::mediaView ): every live def whose padded bounds meet the view's
frustum, the nearest MAX_MEDIA_VIEW_VOLUMES by distance from the eye, each in the view's relative frame ( a relative
point is a map point less renderOrigin ) with its layers. Called by R_RenderView before the light lists, so that the
fog's predicates know the view has volumes. Nothing with r_volumetricMediaVolumes 0.
====================
*/
void R_MediaVolumesCullView( viewDef_t* viewDef )
{
	viewDef->mediaView = NULL;
	viewDef->mediaFallback = NULL;		// review L-1
	viewDef->mediaFallbackStamps = NULL;
	viewDef->numMediaFallback = 0;
	if( !r_volumetricMediaVolumes.GetBool() && viewDef->renderWorld != NULL && viewDef->isMainView && viewDef->renderWorld == tr.primaryWorld )
	{
		R_MediaBlanketUpdate( viewDef->renderWorld );		// WP-B1: frees it ( Neon's review: else it outlived the switch )
	}
	if( !r_volumetricMediaVolumes.GetBool() || viewDef->renderWorld == NULL )
	{
		if( viewDef->renderWorld != NULL && !viewDef->isSubview )
		{
			viewDef->renderWorld->pendingFieldEvents.Clear();
			viewDef->renderWorld->dynamicEddies.Clear();
		}
		return;
	}
	// review L-9: with the froxel fog off nothing reads the list ( the owner's rule: no fog work where no fog is drawn ); the blanket
	// and the test volumes are made when it comes on ( their cvars stay modified )
	idRenderWorldLocal* world = viewDef->renderWorld;
	if( !r_volumetricFog.GetBool() )
	{
		if( !viewDef->isSubview )
		{
			world->pendingFieldEvents.Clear();
			world->dynamicEddies.Clear();
		}
		return;
	}
	// the test volumes live in the main view's world alone ( never a GUI's or a subview's own )
	if( viewDef->isMainView && world == tr.primaryWorld )
	{
		R_MediaTestUpdate( world, viewDef->renderView.time[0] );
		R_MediaBlanketUpdate( world );		// WP-B1
	}
	// review S2-A10: only the views the froxel fog runs in read a list ( mirrors, cameras, GUI worlds and captures never draw it )
	if( !R_LightListFogEligible( viewDef ) )
	{
		if( viewDef->isMainView || ( !viewDef->isSubview && world != tr.primaryWorld ) )
		{
			world->pendingFieldEvents.Clear();
		}
		return;
	}
	float stirDt = 0.0f;
	if( !viewDef->isSubview )
	{
		const int nowMs = viewDef->renderView.time[0];
		if( world->lastStirTimeMs >= 0 && nowMs > world->lastStirTimeMs )
		{
			stirDt = Min( 0.05f, 0.001f * ( float )( nowMs - world->lastStirTimeMs ) );
		}
		world->lastStirTimeMs = nowMs;
		if( !r_mediaStir.GetBool() || r_mediaStirMaxTiles.GetInteger() <= 0 )
		{
			world->pendingFieldEvents.Clear();
			world->dynamicEddies.Clear();
		}
	}
	if( !R_FieldFogLayered() )
	{
		if( !viewDef->isSubview )
		{
			world->pendingFieldEvents.Clear();
			world->dynamicEddies.Clear();
		}
		// WP-B1: r_fieldFog 0: no volume is a layer; the fallback lists them as V4's boxes. Review L-1: listed here, on the game
		// thread, into the view's frame memory; the back end copies them ( R_VolumetricFogMediaList ) and never walks the defs
		const int room = Min( world->mediaDefs.Num(), FOG_MEDIA_MAX );
		if( room > 0 && mediaFallbackDefs.load( std::memory_order_relaxed ) > 0 )
		{
			fogMedium_t* boxes = ( fogMedium_t* )R_FrameAlloc( room * sizeof( fogMedium_t ), FRAME_ALLOC_UNKNOWN );
			int* stamps = ( int* )R_FrameAlloc( room * sizeof( int ), FRAME_ALLOC_UNKNOWN );
			const int num = R_MediaFallbackList( viewDef, boxes, room, stamps );
			if( num > 0 )
			{
				viewDef->mediaFallback = boxes;
				viewDef->mediaFallbackStamps = stamps;
				viewDef->numMediaFallback = num;
			}
		}
		return;
	}
	const int numDefs = world->mediaDefs.Num();
	if( numDefs == 0 )
	{
		if( !viewDef->isSubview )
		{
			world->pendingFieldEvents.Clear();
			world->dynamicEddies.Clear();
		}
		return;
	}
	R_MediaSyncElements( world );
	struct candidate_t
	{
		float	distance;
		int		index;
		bool	framed;		// review S2-A5: listed only as a winner outside the frustum: quiet, and ranked after every volume in view
	};
	candidate_t* cand = ( candidate_t* )R_FrameAlloc( numDefs * sizeof( candidate_t ), FRAME_ALLOC_UNKNOWN );
	int numCand = 0;
	const idVec3 eye = viewDef->renderView.vieworg;
	const idVec3 forward = viewDef->renderView.viewaxis[0];
	const float perDepth = R_FroxelFootprintPerDepth( viewDef );		// review S2-A4
	// WP-B1: the blanket's def, listed last and outside the 64. Review S2-A6: found and given its screen box before the placements,
	// whose prism cull stands for the blanket's tail above them only where this view lists the blanket
	int blanket = -1;
	for( int i = 0; i < numDefs; i++ )
	{
		const idRenderMediaLocal* def = world->mediaDefs[i];
		if( def != NULL && def->parms.numLayers > 0 && def->parms.placement == MEDIA_PLACEMENT_BLANKET && ( def->parms.distance > 0.0f || R_MediaUsesWorldElements( def->parms ) ) )
		{
			blanket = i;
		}
	}
	// WP-B1: the blanket's screen box from the visible areas whose floor lies under its top and its tail's end; none: not listed
	int blanketRect[4] = { 1, 1, 0, 0 };
	if( blanket >= 0 && !R_MediaBlanketRect( viewDef, world->mediaDefs[blanket], blanketRect ) )
	{
		blanket = -1;
	}
	int* defRects = ( int* )R_FrameAlloc( 4 * numDefs * sizeof( int ), FRAME_ALLOC_UNKNOWN );		// WP-B1: each placement's screen box, by def
	int* framed = ( int* )R_FrameAlloc( numDefs * sizeof( int ), FRAME_ALLOC_UNKNOWN );			// review L-6: placements seen but outside the frustum
	idVec3* framedPad = ( idVec3* )R_FrameAlloc( numDefs * sizeof( idVec3 ), FRAME_ALLOC_UNKNOWN );
	int numFramed = 0;
	for( int i = 0; i < numDefs; i++ )
	{
		const idRenderMediaLocal* def = world->mediaDefs[i];
		// WP-B1: a placement of distance 0 is a hole ( "no fog in here" ): listed, so that it wins over the blanket inside its outline
		if( def == NULL || def->parms.numLayers <= 0 || ( def->parms.distance <= 0.0f && !R_MediaUsesWorldElements( def->parms ) && def->parms.placement != MEDIA_PLACEMENT_PLACED ) )
		{
			continue;
		}
		if( def->parms.placement == MEDIA_PLACEMENT_BLANKET )
		{
			continue;
		}
		defRects[4 * i] = 1;
		defRects[4 * i + 1] = 1;
		defRects[4 * i + 2] = 0;
		defRects[4 * i + 3] = 0;
		const bool placed = def->parms.placement == MEDIA_PLACEMENT_PLACED;
		// review L-16, S2-A4: the footprint's widening, along the frame's z and as far as it reaches at the bounds' farthest depth
		const idVec3 pad = placed ? R_MediaFootprintPad( def, eye, forward, perDepth ) : idVec3( MEDIA_CULL_PAD, MEDIA_CULL_PAD, MEDIA_CULL_PAD );
		// WP-B1: a placement is culled by its plan prism where the blanket is listed ( it cuts the blanket's tail above it, which may be
		// in view where its box is not: Neon's read ). Review S2-A10: the frustum first, the portal areas only for what passes
		idBounds cullBounds( def->worldBounds[0] - pad, def->worldBounds[1] + pad );
		if( placed && blanket >= 0 )
		{
			cullBounds[0].z = -MEDIA_BLANKET_HALF;
			cullBounds[1].z = MEDIA_BLANKET_HALF;
		}
		if( idRenderMatrix::CullBoundsToMVP( viewDef->worldCullUnjitteredMVP, cullBounds ) )
		{
			if( placed )
			{
				framedPad[numFramed] = pad;
				framed[numFramed++] = i;		// review L-6: it may still cut a listed placement's fog in view
			}
			continue;
		}
		if( placed && !R_MediaPlacementSeen( viewDef, def, pad, &defRects[4 * i] ) )
		{
			continue;		// WP-B1: no visible area under its top and tail ( a storey above it )
		}
		const idVec3 nearest( idMath::ClampFloat( def->worldBounds[0].x, def->worldBounds[1].x, eye.x ), idMath::ClampFloat( def->worldBounds[0].y, def->worldBounds[1].y, eye.y ),
							  idMath::ClampFloat( def->worldBounds[0].z, def->worldBounds[1].z, eye.z ) );
		cand[numCand].distance = ( nearest - eye ).LengthSqr();
		cand[numCand].index = i;
		cand[numCand].framed = false;
		numCand++;
	}
	// review L-6: the innermost rule cuts a loser at every height inside a winner's outline, so a winner whose own box is outside the
	// frustum still cuts the fog of a listed placement above or below it ( a low inner mist under a tall outer smoke, the eye looking
	// up: culled, it let the outer smoke back into its column, which popped as the eye looked down ). Such a placement is listed where
	// it wins over a listed one ( the mask's rule below ) and a visible area lies under its top; with the blanket its prism did this
	// already. A listed outer placement holds fog in view, so the view was not idle anyway
	const int numListed = numCand;
	for( int f = 0; f < numFramed; f++ )
	{
		const int i = framed[f];
		const idRenderMediaLocal* def = world->mediaDefs[i];
		const idBounds& bc = def->worldBounds;
		const float area = def->parms.extents.x * def->parms.extents.y;
		for( int c = 0; c < numListed; c++ )
		{
			const idRenderMediaLocal* loser = world->mediaDefs[cand[c].index];
			if( loser->parms.placement != MEDIA_PLACEMENT_PLACED )
			{
				continue;
			}
			const idBounds& bl = loser->worldBounds;
			if( bc[0].x >= bl[1].x || bc[1].x <= bl[0].x || bc[0].y >= bl[1].y || bc[1].y <= bl[0].y )
			{
				continue;		// the plan boxes do not overlap
			}
			const float lArea = loser->parms.extents.x * loser->parms.extents.y;
			if( area < lArea || ( area == lArea && i > cand[c].index ) )
			{
				if( R_MediaPlacementSeen( viewDef, def, framedPad[f], &defRects[4 * i] ) )
				{
					const idVec3 nearest( idMath::ClampFloat( bc[0].x, bc[1].x, eye.x ), idMath::ClampFloat( bc[0].y, bc[1].y, eye.y ), idMath::ClampFloat( bc[0].z, bc[1].z, eye.z ) );
					cand[numCand].distance = ( nearest - eye ).LengthSqr();
					cand[numCand].index = i;
					cand[numCand].framed = true;
					numCand++;
				}
				break;
			}
		}
	}
	if( numCand > numListed )
	{
		// the defs' order, as the cull below keeps it among equals
		std::sort( cand, cand + numCand, []( const candidate_t& a, const candidate_t& b )
		{
			return a.index < b.index;
		} );
	}
	if( numCand == 0 && blanket < 0 )
	{
		if( !viewDef->isSubview )
		{
			world->pendingFieldEvents.Clear();
			if( stirDt > 0.0f )
			{
				for( int i = world->dynamicEddies.Num() - 1; i >= 0; i-- )
				{
					idRenderWorldLocal::mediaDynamicEddy_t& d = world->dynamicEddies[i];
					d.strength *= expf( -d.decayRate * stirDt );
					if( fabsf( d.strength ) < 0.02f )
					{
						world->dynamicEddies.RemoveIndex( i );
					}
				}
			}
		}
		return;
	}
	if( numCand > MAX_MEDIA_VIEW_VOLUMES )
	{
		// review S2-A5: a winner outside the frustum after every volume in view, whatever its distance
		std::sort( cand, cand + numCand, []( const candidate_t& a, const candidate_t& b )
		{
			if( a.framed != b.framed )
			{
				return b.framed;
			}
			return a.distance < b.distance || ( a.distance == b.distance && a.index < b.index );
		} );
		numCand = MAX_MEDIA_VIEW_VOLUMES;
		// back in the defs' order, so that a view's list does not reorder as the eye moves among equals
		std::sort( cand, cand + numCand, []( const candidate_t& a, const candidate_t& b )
		{
			return a.index < b.index;
		} );
	}
	if( blanket >= 0 )
	{
		cand[numCand].distance = 0.0f;
		cand[numCand].index = blanket;
		cand[numCand].framed = false;
		numCand++;		// the last, past the 64: the noise budget below counts it ( one slot where it has top noise ), the GPU buffers hold one more
	}
	int numLayers = 0;
	for( int c = 0; c < numCand; c++ )
	{
		numLayers += world->mediaDefs[cand[c].index]->parms.numLayers;
	}
	mediaView_t* mv = ( mediaView_t* )R_ClearedFrameAlloc( sizeof( mediaView_t ), FRAME_ALLOC_UNKNOWN );
	mv->volumes = ( mediaGpuVolume_t* )R_FrameAlloc( numCand * sizeof( mediaGpuVolume_t ), FRAME_ALLOC_UNKNOWN );
	mv->layers = ( mediaGpuLayer_t* )R_FrameAlloc( numLayers * sizeof( mediaGpuLayer_t ), FRAME_ALLOC_UNKNOWN );
	mv->ids = ( int* )R_FrameAlloc( numCand * sizeof( int ), FRAME_ALLOC_UNKNOWN );
	mv->stamps = ( int* )R_FrameAlloc( numCand * sizeof( int ), FRAME_ALLOC_UNKNOWN );
	mv->worldBounds = ( idBounds* )R_FrameAlloc( numCand * sizeof( idBounds ), FRAME_ALLOC_UNKNOWN );
	// M1c: the element table: the world's, then each volume's own ( its layers of element -1 )
	mv->numElements = MAX_MEDIA_ELEMENTS + numCand;
	mv->elements = ( mediaGpuElement_t* )R_FrameAlloc( mv->numElements * sizeof( mediaGpuElement_t ), FRAME_ALLOC_UNKNOWN );
	for( int i = 0; i < MAX_MEDIA_ELEMENTS; i++ )
	{
		const renderMediaElement_t& e = world->mediaElements[i];
		const float sigmaT = ( e.distance > 0.0f ) ? MEDIA_OPACITY_AT_D / e.distance : 0.0f;
		mv->elements[i].sigma.Set( e.albedo.x * sigmaT, e.albedo.y * sigmaT, e.albedo.z * sigmaT, sigmaT );
		mv->elements[i].phase.Set( e.phaseG, 0.0f, 0.0f, 0.0f );
	}
	// M1c: the budget of noisy volumes: past the nearest r_volumetricMediaNoisyMax ( by the box's nearest point, then the
	// def's order, so equals keep their rank ) a volume draws without noise
	bool* quiet = ( bool* )R_ClearedFrameAlloc( numCand * sizeof( bool ), FRAME_ALLOC_UNKNOWN );
	{
		candidate_t* noisy = ( candidate_t* )R_FrameAlloc( numCand * sizeof( candidate_t ), FRAME_ALLOC_UNKNOWN );
		int numNoisy = 0;
		for( int c = 0; c < numCand; c++ )
		{
			if( cand[c].framed )
			{
				quiet[c] = true;		// review S2-A5: its noise is never seen ( it only cuts, by its mean box ); it takes no place in the budget
				continue;
			}
			if( R_MediaHasNoise( world->mediaDefs[cand[c].index]->parms ) )
			{
				noisy[numNoisy].distance = cand[c].distance;
				noisy[numNoisy].index = c;
				numNoisy++;
			}
		}
		const int noisyMax = idMath::ClampInt( 0, MAX_MEDIA_VIEW_VOLUMES, r_volumetricMediaNoisyMax.GetInteger() );
		if( numNoisy > noisyMax )
		{
			std::sort( noisy, noisy + numNoisy, [&]( const candidate_t& a, const candidate_t& b )
			{
				return a.distance < b.distance || ( a.distance == b.distance && cand[a.index].index < cand[b.index].index );
			} );
			for( int i = noisyMax; i < numNoisy; i++ )
			{
				quiet[noisy[i].index] = true;
			}
		}
	}
	int layer = 0;
	idVec4* lookLanes = ( idVec4* )R_FrameAlloc( 2 * numLayers * sizeof( idVec4 ), FRAME_ALLOC_UNKNOWN );		// the look bite
	bool anyLook = false;
	// WP-R5b / H2 & WP-M2: gather Rankine swirl eddies ( r_steerableSwirlTest + active decaying STIR eddies )
	swirlEddy_t parsed[MAX_MEDIA_SWIRL_EDDIES];
	swirlEddy_t parsedWorld[MAX_MEDIA_SWIRL_EDDIES];
	swirlEddy_t* eddyOut = NULL;
	swirlEddy_t* eddyWorldOut = NULL;
	int numEddies = 0;
	int numStaticEddies = 0;
	uint32 staticEddyHash = 0;
	if( r_steerableNoise.GetBool() && r_steerableSwirlTest.GetString()[0] != '\0' )
	{
		idStr all( r_steerableSwirlTest.GetString() );
		int start = 0;
		for( int i = 0; i <= all.Length() && numEddies < MAX_MEDIA_SWIRL_EDDIES; i++ )
		{
			if( i == all.Length() || all[i] == ';' )
			{
				idStr tok = all.Mid( start, i - start );
				tok.StripLeading( ' ' );
				tok.StripTrailing( ' ' );
				if( tok.Length() > 0 )
				{
					double ex = 0.0, ey = 0.0, ez = 0.0;
					float R = 0.0f, str = 0.0f, ax = 0.0f, ay = 0.0f, az = 1.0f;
					const int nf = sscanf( tok.c_str(), "%lf %lf %lf %f %f %f %f %f", &ex, &ey, &ez, &R, &str, &ax, &ay, &az );
					if( nf >= 5 && R > 0.0f )
					{
						idVec3 axis( ax, ay, az );
						if( axis.Normalize() < 1e-6f )
						{
							axis.Set( 0.0f, 0.0f, 1.0f );
						}
						const float useR = Max( R, 1.0f );
						parsed[numEddies].centerRadius.Set( ( float )( ex - viewDef->renderOrigin.x ), ( float )( ey - viewDef->renderOrigin.y ),
															( float )( ez - viewDef->renderOrigin.z ), useR );
						parsed[numEddies].axisStrength.Set( axis.x, axis.y, axis.z, str );
						parsedWorld[numEddies].centerRadius.Set( ( float )ex, ( float )ey, ( float )ez, useR );
						parsedWorld[numEddies].axisStrength.Set( axis.x, axis.y, axis.z, str );
						const double worldVals[8] = { ex, ey, ez, ( double )useR, ( double )str, ( double )axis.x, ( double )axis.y, ( double )axis.z };
						staticEddyHash ^= idStr::Hash( ( const char* )worldVals, sizeof( worldVals ) );
						staticEddyHash = ( staticEddyHash << 5 ) | ( staticEddyHash >> 27 );
						numEddies++;
					}
				}
				start = i + 1;
			}
		}
		numStaticEddies = numEddies;
	}
	// WP-M2: advance/prune decaying dynamic STIR eddies and drain queued field events on main non-subview views
	if( r_mediaStir.GetBool() && !viewDef->isSubview )
	{
		if( stirDt > 0.0f )
		{
			for( int i = world->dynamicEddies.Num() - 1; i >= 0; i-- )
			{
				idRenderWorldLocal::mediaDynamicEddy_t& d = world->dynamicEddies[i];
				d.strength *= expf( -d.decayRate * stirDt );
				if( fabsf( d.strength ) < 0.02f )
				{
					world->dynamicEddies.RemoveIndex( i );
				}
			}
		}
		if( world->pendingFieldEvents.Num() > 0 )
		{
			const float maxRangeSq = 1024.0f * 1024.0f;
			renderFieldEvent_t* evOut = ( renderFieldEvent_t* )R_FrameAlloc( world->pendingFieldEvents.Num() * sizeof( renderFieldEvent_t ), FRAME_ALLOC_UNKNOWN );
			int nEv = 0;
			for( int i = 0; i < world->pendingFieldEvents.Num(); i++ )
			{
				const renderFieldEvent_t& ev = world->pendingFieldEvents[i];
				if( ( ev.origin - eye ).LengthSqr() <= maxRangeSq )
				{
					evOut[nEv++] = ev;
				}
			}
			mv->fieldEvents = ( nEv > 0 ) ? evOut : NULL;
			mv->numFieldEvents = nEv;
			world->pendingFieldEvents.Clear();
		}
	}
	if( r_mediaStir.GetBool() && r_steerableNoise.GetBool() && world->dynamicEddies.Num() > 0 )
	{
		for( int i = 0; i < world->dynamicEddies.Num() && numEddies < MAX_MEDIA_SWIRL_EDDIES; i++ )
		{
			const idRenderWorldLocal::mediaDynamicEddy_t& d = world->dynamicEddies[i];
			parsed[numEddies].centerRadius.Set( ( float )( ( double )d.worldOrigin.x - viewDef->renderOrigin.x ),
												( float )( ( double )d.worldOrigin.y - viewDef->renderOrigin.y ),
												( float )( ( double )d.worldOrigin.z - viewDef->renderOrigin.z ), d.radius );
			parsed[numEddies].axisStrength.Set( d.axis.x, d.axis.y, d.axis.z, d.strength );
			parsedWorld[numEddies].centerRadius.Set( d.worldOrigin.x, d.worldOrigin.y, d.worldOrigin.z, d.radius );
			parsedWorld[numEddies].axisStrength.Set( d.axis.x, d.axis.y, d.axis.z, d.strength );
			// Dynamic eddies are kept out of staticEddyHash so decaying stirs do not discard map-wide fog history;
			// FroxelMediaLayers::Begin emits localized reach boxes for [numStaticSwirlEddies .. numSwirlEddies).
			numEddies++;
		}
	}
	if( numEddies > 0 )
	{
		eddyOut = ( swirlEddy_t* )R_FrameAlloc( numEddies * sizeof( swirlEddy_t ), FRAME_ALLOC_UNKNOWN );
		memcpy( eddyOut, parsed, numEddies * sizeof( swirlEddy_t ) );
		eddyWorldOut = ( swirlEddy_t* )R_FrameAlloc( numEddies * sizeof( swirlEddy_t ), FRAME_ALLOC_UNKNOWN );
		memcpy( eddyWorldOut, parsedWorld, numEddies * sizeof( swirlEddy_t ) );
	}
	mv->swirlEddies = eddyOut;
	mv->swirlEddiesWorld = eddyWorldOut;
	mv->numSwirlEddies = numEddies;
	mv->numStaticSwirlEddies = numStaticEddies;
	mv->stirDt = stirDt;
	mv->stirViewTimeMs = viewDef->renderView.time[0];
	for( int c = 0; c < numCand; c++ )
	{
		const idRenderMediaLocal* def = world->mediaDefs[cand[c].index];
		const renderMedia_t& m = def->parms;
		mediaGpuVolume_t& v = mv->volumes[c];
		// the volume's origin in the relative frame, subtracted in double and rounded once
		idVec3 o( ( float )( ( double )m.origin.x - viewDef->renderOrigin.x ), ( float )( ( double )m.origin.y - viewDef->renderOrigin.y ),
				  ( float )( ( double )m.origin.z - viewDef->renderOrigin.z ) );
		if( m.placement == MEDIA_PLACEMENT_BLANKET )
		{
			o.x = 0.0f;		// WP-B1: recentred in plan on the render origin every view ( a plane: the same fog ), so its frame keeps float's precision
			o.y = 0.0f;
		}
		for( int i = 0; i < 3; i++ )
		{
			v.frame[i].Set( m.axis[i].x, m.axis[i].y, m.axis[i].z, -( m.axis[i] * o ) );
		}
		const idVec3 padded( m.extents.x, m.extents.y, m.extents.z + def->padding );
		v.sphere.Set( o.x, o.y, o.z, padded.Length() );
		const float sigmaT = ( m.distance > 0.0f ) ? MEDIA_OPACITY_AT_D / m.distance : 0.0f;
		v.info.Set( ( float )layer, ( float )m.numLayers, 0.0f, 0.0f );
		mv->elements[MAX_MEDIA_ELEMENTS + c].sigma.Set( m.albedo * sigmaT, m.albedo * sigmaT, m.albedo * sigmaT, sigmaT );
		// review S2 ( B5, B9 ): the height a winner cuts a placement's fog to ( r_fieldFogCutHeight ), the kernels' old MediaVolumeCutTop over
		// every layer, not the first: its ceiling, and the reach the media kernel pads a layer by ( the edge noise, half the softness, a
		// box's tail to 1/255 ). Once a volume here, not once a winner a froxel ( a lamp ) on the GPU
		float cutTop = -idMath::INFINITUM;
		for( int i = 0; i < m.numLayers; i++ )
		{
			const renderMediaLayer_t& l = m.layers[i];
			const bool box = m.shape == MEDIA_SHAPE_BOX;
			const float hi = m.extents.z * ( 2.0f * l.top - 1.0f );
			cutTop = Max( cutTop, ( box ? hi : Max( hi, 0.0f ) ) + 0.5f * Max( l.edgeTop, l.edgeBottom ) * ( 1.0f + 2.0f * idMath::Fabs( l.noiseBias ) ) + 0.5f * l.softness + ( box ? 5.54f * l.tail : 0.0f ) );
		}
		v.cut.Set( cutTop, 0.0f, 0.0f, 0.0f );
		mv->elements[MAX_MEDIA_ELEMENTS + c].phase.Set( 0.0f, 0.0f, 0.0f, 0.0f );
		for( int i = 0; i < m.numLayers; i++ )
		{
			const renderMediaLayer_t& l = m.layers[i];
			mediaGpuLayer_t& g = mv->layers[layer++];
			g.shape.Set( ( float )m.shape, m.extents.x, m.extents.y, m.extents.z );
			g.span.Set( l.bottom, l.top, l.density, l.softness );
			g.edge.Set( l.edgeTop, l.edgeBottom, l.noiseFreq, l.noiseSeed );
			g.edge2.Set( l.noiseBias, l.rim, l.interior, l.interiorFreq );
			const int element = ( l.element < 0 ) ? MAX_MEDIA_ELEMENTS + c : l.element;
			// WP-B1b: info.w the top noise's drift, units along the volume's x ( 0 at rest: a still camera stays steady )
			g.info.Set( ( float )element, l.anchor, ( float )l.rimForm, ( l.topNoise != 0 ) ? ( float )( ( double )l.topDrift * 0.001 * ( double )viewDef->renderView.time[0] ) : 0.0f );
			R_MediaLayerSlotsToGpu( l, quiet[c], numEddies > 0, g );
			// the look bite: the look keys in their own lanes ( the M1c kernel's layer keeps its stride )
			lookLanes[2 * ( layer - 1 )].Set( l.penumbra[0], l.penumbra[1], ( float )l.falloff, l.tail );
			lookLanes[2 * ( layer - 1 ) + 1].Set( quiet[c] ? 0.0f : l.outline, 1.0f / l.outlineCell, ( float )l.rimNoise, ( l.topNoise != 0 && !quiet[c] ) ? 1.0f : 0.0f );		// WP-B1b: w the top noise ( its cut octaves held )		// the noisy budget quiets the outline noise too
			anyLook = anyLook || l.penumbra[0] > 0.0f || l.penumbra[1] > 0.0f || l.tail > 0.0f || l.outline > 0.0f || l.rimNoise != 0;
			mv->scatters = mv->scatters || ( mv->elements[element].sigma.x + mv->elements[element].sigma.y + mv->elements[element].sigma.z ) > 0.0f;
		}
		if( r_volumetricMediaDebug.GetInteger() == 1 )
		{
			// M1c debug 1: the shape's box ( green ) and the padded bounds ( yellow )
			world->DebugBox( colorGreen, idBox( m.origin, m.extents, m.axis ) );
			world->DebugBounds( colorYellow, def->worldBounds );
		}
		mv->ids[c] = def->index;
		const uint32 stamp = ( uint32 )def->changeCount
							 + 7919u * ( uint32 )world->mediaElementStamp
							 + ( quiet[c] ? 104729u : 0u )
							 + ( r_steerableNoise.GetBool() ? 209717u : 0u )
							 + 13007u * ( uint32 )numStaticEddies
							 + staticEddyHash * 2654435761u;
		mv->stamps[c] = ( int )stamp;
		mv->worldBounds[c] = def->worldBounds;
	}
	mv->numVolumes = numCand;
	mv->numLayers = numLayers;
	mv->look = anyLook;
	mv->layerLook = lookLanes;
	mv->blanketPlan.Set( ( float )viewDef->renderOrigin.x, ( float )viewDef->renderOrigin.y );		// WP-B1b: the blanket's frame is recentred here
	// WP-B1: the innermost rule. Among the listed placements ( and the blanket ), one whose plan box overlaps another's and whose plan
	// area is smaller ( the same: the later def ) wins there: the loser holds no fog inside the winner's outline. A mask of winners a
	// volume, in its info.zw as bits ( the field kernel reads them; the older kernels read info.xy alone ). The blanket wins nothing
	mv->field = false;
	mv->blanket = -1;
	mv->screenRects = ( int* )R_FrameAlloc( 4 * numCand * sizeof( int ), FRAME_ALLOC_UNKNOWN );
	for( int c = 0; c < numCand; c++ )
	{
		const bool placed = world->mediaDefs[cand[c].index]->parms.placement == MEDIA_PLACEMENT_PLACED;
		for( int i = 0; i < 4; i++ )
		{
			mv->screenRects[4 * c + i] = placed ? defRects[4 * cand[c].index + i] : ( ( i < 2 ) ? 1 : 0 );
		}
	}
	mv->blanketRect[0] = 1;
	mv->blanketRect[1] = 1;
	mv->blanketRect[2] = 0;
	mv->blanketRect[3] = 0;
	for( int c = 0; c < numCand; c++ )
	{
		const renderMedia_t& m = world->mediaDefs[cand[c].index]->parms;
		if( m.placement == MEDIA_PLACEMENT_NONE )
		{
			continue;
		}
		mv->field = true;
		if( m.placement == MEDIA_PLACEMENT_BLANKET )
		{
			mv->blanket = c;
			for( int i = 0; i < 4; i++ )
			{
				mv->blanketRect[i] = blanketRect[i];
			}
		}
		uint32 mask[2] = { 0u, 0u };
		const float area = ( m.placement == MEDIA_PLACEMENT_BLANKET ) ? idMath::INFINITUM : m.extents.x * m.extents.y;
		const idBounds& bc = mv->worldBounds[c];
		for( int u = 0; u < Min( numCand, MAX_MEDIA_VIEW_VOLUMES ); u++ )
		{
			const renderMedia_t& w = world->mediaDefs[cand[u].index]->parms;
			if( u == c || w.placement != MEDIA_PLACEMENT_PLACED )
			{
				continue;
			}
			const idBounds& bu = mv->worldBounds[u];
			if( bu[0].x >= bc[1].x || bu[1].x <= bc[0].x || bu[0].y >= bc[1].y || bu[1].y <= bc[0].y )
			{
				continue;		// the plan boxes do not overlap
			}
			const float wArea = w.extents.x * w.extents.y;
			if( wArea < area || ( wArea == area && cand[u].index > cand[c].index ) )
			{
				mask[u >> 5] |= 1u << ( u & 31 );
			}
		}
		memcpy( &mv->volumes[c].info.z, &mask[0], sizeof( uint32 ) );
		memcpy( &mv->volumes[c].info.w, &mask[1], sizeof( uint32 ) );
	}
	// WP-B1: holes alone ( no fog anywhere in the list ) draw nothing: the view stays idle ( Neon's review )
	bool anyFog = false;
	for( int c = 0; c < numCand && !anyFog; c++ )
	{
		const renderMedia_t& m = world->mediaDefs[cand[c].index]->parms;
		anyFog = R_MediaHasDensity( m ) && ( mv->elements[MAX_MEDIA_ELEMENTS + c].sigma.w > 0.0f || R_MediaUsesWorldElements( m ) );		// review L-9: a cleared one is none
	}
	if( !anyFog )
	{
		return;
	}
	viewDef->mediaView = mv;
}

/*
====================
R_MediaGpuLayerToCore

A view's layer as the CPU twin takes it ( the fog's probe, the gates ).
====================
*/
void R_MediaGpuLayerToCore( const mediaGpuLayer_t& g, mediaLayerCore_t& out )
{
	out.shape = ( int )g.shape.x;
	out.extents[0] = g.shape.y;
	out.extents[1] = g.shape.z;
	out.extents[2] = g.shape.w;
	out.layerBottom = g.span.x;
	out.layerTop = g.span.y;
	out.density = g.span.z;
	out.softness = g.span.w;
	out.edgeTop = g.edge.x;
	out.edgeBottom = g.edge.y;
	out.noiseFreq = g.edge.z;
	out.noiseSeed = g.edge.w;
	out.noiseBias = g.edge2.x;
	out.rim = g.edge2.y;
	out.interior = g.edge2.z;
	out.interiorFreq = g.edge2.w;
	out.element = ( int )g.info.x;
	out.anchor = g.info.y;
	out.rimForm = g.info.z;
	for( int i = 0; i < 4; i++ )
	{
		out.noise3[i] = g.noise3[i];
		out.noise1[i] = g.noise1[i];
		out.shape1[i] = g.shape1[i];
		out.noise2[i] = g.noise2[i];
		out.shape2[i] = g.shape2[i];
	}
}

/*
====================
mediaDefs ( WP-B1 )

Lists the primary world's placed volumes as the render world holds them now, with the game time of the last primary view: the
gates read a placement's top at a game time ( a trigger's ramp, before and after a save and load ).
====================
*/
CONSOLE_COMMAND( mediaDefs, "track M ( WP-B1 ): lists the primary world's placed fog volumes: kind, top, tail, distance, density share, and the game time of the last primary view", NULL )
{
	const idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL )
	{
		common->Printf( "mediaDefs: no primary world\n" );
		return;
	}
	common->Printf( "mediaDefs: game time %d ms, r_fieldFog %d\n", tr.primaryRenderView.time[0], r_fieldFog.GetInteger() );
	for( int i = 0; i < world->mediaDefs.Num(); i++ )
	{
		const idRenderMediaLocal* def = world->mediaDefs[i];
		if( def == NULL )
		{
			continue;
		}
		const renderMedia_t& m = def->parms;
		const float top = m.origin.z + m.extents.z * ( m.numLayers > 0 ? 2.0f * m.layers[0].top - 1.0f : 1.0f );
		common->Printf( "mediaDefs: %d placement %d shape %d top %.4f tail %.4f distance %.4f density %.4f origin %s extents %s stamp %d\n", i, m.placement, m.shape, top,
						m.numLayers > 0 ? m.layers[0].tail : 0.0f, m.distance, m.numLayers > 0 ? m.layers[0].density : 0.0f, m.origin.ToString( 2 ), m.extents.ToString( 2 ), def->changeCount );
	}
}

/*
====================
mediaStirTest / mediaStirClear ( WP-M2 )
====================
*/
CONSOLE_COMMAND( mediaStirTest, "WP-M2: inject a field event: mediaStirTest <wake|blast|carve|push|add|stir> <x> <y> <z> <radius> <strength> [vx vy vz]", NULL )
{
	idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL || args.Argc() < 7 )
	{
		common->Printf( "usage: mediaStirTest <wake|blast|carve|push|add|stir> <x> <y> <z> <radius> <strength> [vx vy vz]\n" );
		return;
	}
	const char* kindStr = args.Argv( 1 );
	fieldEventType_t type = FIELD_EVENT_BLAST;
	if( idStr::Icmp( kindStr, "wake" ) == 0 )			type = FIELD_EVENT_WAKE;
	else if( idStr::Icmp( kindStr, "blast" ) == 0 )		type = FIELD_EVENT_BLAST;
	else if( idStr::Icmp( kindStr, "carve" ) == 0 )		type = FIELD_EVENT_CARVE;
	else if( idStr::Icmp( kindStr, "push" ) == 0 )		type = FIELD_EVENT_PUSH;
	else if( idStr::Icmp( kindStr, "add" ) == 0 )		type = FIELD_EVENT_ADD;
	else if( idStr::Icmp( kindStr, "stir" ) == 0 )		type = FIELD_EVENT_STIR;
	else
	{
		common->Printf( "mediaStirTest: unknown event type '%s'\n", kindStr );
		return;
	}
	renderFieldEvent_t ev = {};
	ev.type = type;
	ev.origin.Set( ( float )atof( args.Argv( 2 ) ), ( float )atof( args.Argv( 3 ) ), ( float )atof( args.Argv( 4 ) ) );
	ev.radius = ( float )atof( args.Argv( 5 ) );
	ev.strength = ( float )atof( args.Argv( 6 ) );
	if( args.Argc() >= 10 )
	{
		ev.velocity.Set( ( float )atof( args.Argv( 7 ) ), ( float )atof( args.Argv( 8 ) ), ( float )atof( args.Argv( 9 ) ) );
	}
	else
	{
		ev.velocity.Set( 0.0f, 0.0f, 1.0f );
	}
	ev.element = -1;
	world->AddFieldEvent( ev );
	common->Printf( "mediaStirTest: queued %s at (%.1f %.1f %.1f) R=%.1f strength=%.2f (r_mediaStir=%d)\n",
					kindStr, ev.origin.x, ev.origin.y, ev.origin.z, ev.radius, ev.strength, r_mediaStir.GetInteger() );
}

CONSOLE_COMMAND( mediaStirClear, "WP-M2: clear pending field events, dynamic eddies, and active GPU stir tiles", NULL )
{
	if( tr.primaryWorld != NULL )
	{
		tr.primaryWorld->pendingFieldEvents.Clear();
		tr.primaryWorld->dynamicEddies.Clear();
	}
	mediaStirClearSerial.fetch_add( 1, std::memory_order_release );
	common->Printf( "mediaStirClear: cleared\n" );
}
