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

#include "Game_local.h"
#include "../renderer/MediaLayers.h"		// the shapes' and noises' numbers

/*
===============================================================================

	Track M ( WP-B1 ): func_mediavolume, a fog placement ( MediaVolumeEntity.h ). Keys:
	"top"				a height of the world: the fog's top ( default the box's top )
	"tail"				units over which the fog thins to 1 / e above its top ( 16; 0: soft over "softness" )
	"softness"			units its top is blurred over ( 12 )
	"distance"			D: the light left after D units of full fog is 1/255 ( 256 ); 0 makes a hole, "no fog in here"
	"albedo"			the share of the light it takes out that it scatters ( 0.9 )
	"element"			an index into the render world's element table ( -1: its own distance and albedo )
	"fog_penumbra"		"a" or "a b": the share of each half extent, from its sides inward, over which it thins ( 0 a hard side )
	"fog_falloff"		linear, smooth or exponential ( the emitter's curves )
	"edge_noise"		units the edge noise lifts its top, tears its underside and moves its sides in ( 0 none )
	"top_noise"		units its top rises and falls ( 4; 0 a flat top ); "top_noise_scale" its widest cell ( 96 ), "top_noise_octaves" ( 3 ),
					"top_noise_drift" units a second along its x ( 0 ). Not read where edge_noise is set
	"edge_scale"		the noise's cell in units ( 48 ); "edge_type" fbm, worley or perlinworley; "edge_octaves" ( 3 )
	"size"				"x y z" without a brush: the box about the origin
	"start_clear"		1: starts cleared
	"trigger_top", "trigger_tail", "trigger_distance", "trigger_clear", "trigger_time": a trigger toggles the top, tail or
						distance to these and back, or clears it and brings it back, over trigger_time seconds ( 2 )
	Script events: setTop( height, seconds ), setTail( units, seconds ), setDistance( units, seconds ), fogClear( seconds ),
	fogShow( seconds ).

===============================================================================
*/

const idEventDef EV_MediaSetTop( "setTop", "ff" );
const idEventDef EV_MediaSetTail( "setTail", "ff" );
const idEventDef EV_MediaSetDistance( "setDistance", "ff" );
const idEventDef EV_MediaFogClear( "fogClear", "f" );
const idEventDef EV_MediaFogShow( "fogShow", "f" );
const idEventDef EV_MediaStir( "stir", "vff" );

CLASS_DECLARATION( idEntity, idMediaVolume )
EVENT( EV_Activate,			idMediaVolume::Event_Activate )
EVENT( EV_MediaSetTop,		idMediaVolume::Event_SetTop )
EVENT( EV_MediaSetTail,		idMediaVolume::Event_SetTail )
EVENT( EV_MediaSetDistance,	idMediaVolume::Event_SetDistance )
EVENT( EV_MediaFogClear,	idMediaVolume::Event_FogClear )
EVENT( EV_MediaFogShow,		idMediaVolume::Event_FogShow )
EVENT( EV_MediaStir,		idMediaVolume::Event_Stir )
END_CLASS

// the value of a ramp at a game time: linear from its start over its duration ( review L-2: time - start, never start + duration,
// which a long ramp overflows )
float idMediaVolume::ramp_t::At( int time ) const
{
	if( duration <= 0 || time - start >= duration )
	{
		return to;
	}
	if( time <= start )
	{
		return from;
	}
	return from + ( to - from ) * ( float )( time - start ) / ( float )duration;
}

/*
================
idMediaVolume::Now

Review L-2: the clock the ramps run on. A ramp's start is the server's game time ( SetRamp runs where the game runs, and the
snapshot carries it ); a client's gameLocal.time is its own frame clock, which starts at 0 when it loads the map, so a client
that joins late would hold a finished ramp at its start for as long as the server had run. A client reads the server's time
( set from the snapshots each frame, idCommonLocal::InterpolateSnapshot, and to the snapshot's own time while one is read ).
================
*/
int idMediaVolume::Now() const
{
	return common->IsClient() ? gameLocal.GetServerGameTimeMs() : gameLocal.time;
}

idMediaVolume::idMediaVolume()
{
	memset( ramps, 0, sizeof( ramps ) );
	memset( &rest, 0, sizeof( rest ) );
	bottom = 0.0f;
	restTop = 0.0f;
	mediaHandle = -1;
	toggled = false;
	animating = false;
	spawnedInPlay = false;
}

/*
================
idMediaVolume::SpawnedInPlay

Review S2-E1: whether this placement was built from anything but the map file's own entity. Every spawn of a map entity from the map
file's dictionary sets BRUSH_ORIGIN_KEY ( idGameLocal::SpawnMapEntities, a client's rebuild of an authored slot in ClientReadSnapshot,
NetInterestRevive ); a console spawn, a script's spawn and a client's spawn from a snapshot do not. The spawn arguments are saved
with the entity, so a load gives the same answer. The slot number was the old test ( entityNumber >= GetMapSpawnCount() ): at
net_mapOrdinals 0 a removed map entity's slot goes back on the free list, and a placement spawned into it was sent without its keys
( the client drew the default 256 x 256 x 64 box )
================
*/
bool idMediaVolume::SpawnedInPlay() const
{
	return spawnArgs.FindKey( BRUSH_ORIGIN_KEY ) == NULL;
}

idMediaVolume::~idMediaVolume()
{
	if( mediaHandle >= 0 && gameRenderWorld != NULL )
	{
		gameRenderWorld->FreeMediaDef( mediaHandle );
	}
	mediaHandle = -1;
}

/*
================
idMediaVolume::ParseKeys

The placement's keys into its rest parms; the box from the brush's bounds or "size", in the entity's frame.
================
*/
void idMediaVolume::ParseKeys()
{
	ReadKeys( keys );
	BuildRest( keys, rest, bottom, restTop );
}

/*
================
idMediaVolume::ReadKeys

Review S2-A1: the keys a mapper or script sets, and the spawn frame, as BuildRest takes them.
================
*/
void idMediaVolume::ReadKeys( mediaKeys_t& k ) const
{
	memset( &k, 0, sizeof( k ) );
	idVec3 size;
	const bool hasSize = spawnArgs.GetVector( "size", "0 0 0", size ) && size.x > 0.0f && size.y > 0.0f && size.z > 0.0f;
	if( hasSize )
	{
		k.local = idBounds( -0.5f * size, 0.5f * size );
	}
	else
	{
		k.local = GetPhysics()->GetBounds();
		if( k.local.IsCleared() || k.local.GetVolume() <= 0.0f )
		{
			k.local = idBounds( idVec3( -128.0f, -128.0f, -32.0f ), idVec3( 128.0f, 128.0f, 32.0f ) );
		}
	}
	k.origin = GetPhysics()->GetOrigin();
	k.axis = GetPhysics()->GetAxis();

	const idStr shape = spawnArgs.GetString( "shape", "box" );
	k.shape = MEDIA_SHAPE_BOX;
	if( shape.Icmp( "ellipsoid" ) == 0 || shape.Icmp( "sphere" ) == 0 )
	{
		k.shape = MEDIA_SHAPE_ELLIPSOID;
	}
	else if( shape.Icmp( "capsule_x" ) == 0 || shape.Icmp( "capx" ) == 0 )
	{
		k.shape = MEDIA_SHAPE_CAPSULE_X;
	}
	else if( shape.Icmp( "capsule_z" ) == 0 || shape.Icmp( "capz" ) == 0 || shape.Icmp( "capsule" ) == 0 )
	{
		k.shape = MEDIA_SHAPE_CAPSULE_Z;
	}
	else if( shape.Icmp( "box" ) != 0 )
	{
		gameLocal.Warning( "func_mediavolume '%s': shape \"%s\" is unknown (box, ellipsoid, capsule_x, capsule_z); using box", GetName(), shape.c_str() );
	}

	const float radius = spawnArgs.GetFloat( "radius", "0" );
	const float halfLen = spawnArgs.GetFloat( "half_length", "0" );
	if( k.shape == MEDIA_SHAPE_CAPSULE_X && ( radius > 0.0f || halfLen > 0.0f ) )
	{
		const float r = ( radius > 0.0f ) ? radius : Max( 0.5f * ( k.local[1].y - k.local[0].y ), 1.0f );
		const float hx = Max( ( halfLen > 0.0f ) ? halfLen : 0.5f * ( k.local[1].x - k.local[0].x ), r );
		k.local = idBounds( idVec3( -hx, -r, -r ), idVec3( hx, r, r ) );
	}
	else if( k.shape == MEDIA_SHAPE_CAPSULE_Z && ( radius > 0.0f || halfLen > 0.0f ) )
	{
		const float r = ( radius > 0.0f ) ? radius : Max( 0.5f * ( k.local[1].x - k.local[0].x ), 1.0f );
		const float hz = Max( ( halfLen > 0.0f ) ? halfLen : 0.5f * ( k.local[1].z - k.local[0].z ), r );
		k.local = idBounds( idVec3( -r, -r, -hz ), idVec3( r, r, hz ) );
	}
	else if( k.shape == MEDIA_SHAPE_ELLIPSOID && radius > 0.0f && !hasSize )
	{
		k.local = idBounds( idVec3( -radius, -radius, -radius ), idVec3( radius, radius, radius ) );
	}

	k.explicitTop = ( spawnArgs.FindKey( "top" ) != NULL );
	k.top = spawnArgs.GetFloat( "top", va( "%f", ( k.origin * k.axis[2] ) + k.local[1].z ) );
	k.placement = spawnArgs.GetBool( "placement", ( k.shape == MEDIA_SHAPE_CAPSULE_X || k.shape == MEDIA_SHAPE_CAPSULE_Z ) ? "0" : "1" );
	k.albedo = spawnArgs.GetFloat( "albedo", "0.9" );
	k.softness = spawnArgs.GetFloat( "softness", "12" );

	const idDeclElement* elemDecl = NULL;
	k.element = -1;
	if( cvarSystem->GetCVarBool( "r_mediaElements" ) )
	{
		const char* elemStr = spawnArgs.GetString( "element", "" );
		if( elemStr[0] != '\0' )
		{
			char* endPtr = NULL;
			const long parsedIdx = strtol( elemStr, &endPtr, 10 );
			if( endPtr != elemStr && *endPtr == '\0' )
			{
				k.element = ( int )parsedIdx;
				if( k.element >= 0 && k.element < MAX_MEDIA_ELEMENTS && k.element < declManager->GetNumDecls( DECL_ELEMENT ) )
				{
					elemDecl = static_cast<const idDeclElement*>( declManager->DeclByIndex( DECL_ELEMENT, k.element, true ) );
				}
			}
			else
			{
				elemDecl = declManager->FindElement( elemStr, false );
				if( elemDecl != NULL )
				{
					const int idx = elemDecl->Index();
					if( idx >= 0 && idx < MAX_MEDIA_ELEMENTS )
					{
						k.element = idx;
					}
					else
					{
						gameLocal.Warning( "func_mediavolume '%s': element '%s' index %d >= %d", GetName(), elemStr, idx, MAX_MEDIA_ELEMENTS );
					}
				}
				else
				{
					gameLocal.Warning( "func_mediavolume '%s': unknown element '%s'", GetName(), elemStr );
				}
			}
		}
	}
	else
	{
		const char* elemStr = spawnArgs.GetString( "element", "" );
		if( elemStr[0] != '\0' )
		{
			char* endPtr = NULL;
			const long parsedIdx = strtol( elemStr, &endPtr, 10 );
			if( endPtr != elemStr && *endPtr == '\0' )
			{
				k.element = ( int )parsedIdx;
			}
		}
	}
	k.highAnchor = spawnArgs.GetBool( "anchor", ( elemDecl != NULL && elemDecl->GetAnchor() > 0.5f ) ? "1" : "0" );

	// the penumbra: one share, or two for the outline's two axes ( as emit_cone takes one or two )
	idVec2 pen( 0.0f, 0.0f );
	const int numPen = sscanf( spawnArgs.GetString( "fog_penumbra", "0.3" ), "%f %f", &pen.x, &pen.y );
	k.penumbra[0] = pen.x;
	k.penumbra[1] = ( numPen >= 2 ) ? pen.y : pen.x;
	const idStr falloff = spawnArgs.GetString( "fog_falloff", "smooth" );
	k.falloff = ( falloff.Icmp( "smooth" ) == 0 ) ? 1 : ( ( falloff.Icmp( "exponential" ) == 0 ) ? 2 : 0 );
	k.edge = spawnArgs.GetFloat( "edge_noise", "0" );
	k.edgeScale = spawnArgs.GetFloat( "edge_scale", "48" );
	const idStr type = spawnArgs.GetString( "edge_type", "fbm" );
	k.edgeType = ( type.Icmp( "worley" ) == 0 || type.Icmp( "2" ) == 0 ) ? MEDIA_NOISE_WORLEY
				 : ( ( type.Icmp( "perlinworley" ) == 0 || type.Icmp( "3" ) == 0 ) ? MEDIA_NOISE_PERLINWORLEY
				 : ( ( type.Icmp( "steerable" ) == 0 || type.Icmp( "6" ) == 0 ) ? MEDIA_NOISE_STEERABLE : MEDIA_NOISE_FBM ) );
	k.edgeOctaves = spawnArgs.GetInt( "edge_octaves", "3" );
	k.outline = spawnArgs.GetFloat( "outline_noise", "40" );
	k.outlineScale = spawnArgs.GetFloat( "outline_scale", "48" );
	k.rimNoise = spawnArgs.GetBool( "rim_noise", "1" );
	k.topNoise = spawnArgs.GetFloat( "top_noise", "4" );
	k.topNoiseScale = spawnArgs.GetFloat( "top_noise_scale", "96" );
	k.topNoiseOctaves = spawnArgs.GetInt( "top_noise_octaves", "3" );
	k.topDrift = spawnArgs.GetFloat( "top_noise_drift", "0" );

	if( elemDecl != NULL )
	{
		if( !spawnArgs.FindKey( "softness" ) && elemDecl->HasSoftness() )
		{
			k.softness = elemDecl->GetSoftness();
		}
		if( !spawnArgs.FindKey( "edge_type" ) && elemDecl->HasEdgeType() )
		{
			k.edgeType = elemDecl->GetEdgeType();
		}
		if( !spawnArgs.FindKey( "edge_scale" ) && elemDecl->HasEdgeScale() )
		{
			k.edgeScale = elemDecl->GetEdgeScale();
		}
		if( !spawnArgs.FindKey( "edge_octaves" ) && elemDecl->HasEdgeOctaves() )
		{
			k.edgeOctaves = elemDecl->GetEdgeOctaves();
		}
		if( !spawnArgs.FindKey( "top_noise" ) && elemDecl->HasTopNoise() )
		{
			k.topNoise = elemDecl->GetTopNoise();
		}
		if( !spawnArgs.FindKey( "top_noise_scale" ) && elemDecl->HasTopNoiseScale() )
		{
			k.topNoiseScale = elemDecl->GetTopNoiseScale();
		}
		if( !spawnArgs.FindKey( "top_noise_octaves" ) && elemDecl->HasTopNoiseOctaves() )
		{
			k.topNoiseOctaves = elemDecl->GetTopNoiseOctaves();
		}
		if( !spawnArgs.FindKey( "top_noise_drift" ) && elemDecl->HasTopNoiseDrift() )
		{
			k.topDrift = elemDecl->GetTopNoiseDrift();
		}
	}
}

/*
================
idMediaVolume::BuildRest

The placement's keys into its rest parms; the box from the brush's bounds or "size", in the entity's frame. The server and a client
build the same rest from the same keys ( review S2-A1 ).
================
*/
void idMediaVolume::BuildRest( const mediaKeys_t& k, renderMedia_t& rest, float& bottom, float& restTop )
{
	memset( &rest, 0, sizeof( rest ) );
	const idBounds& local = k.local;
	const idVec3& origin = k.origin;
	const idMat3& axis = k.axis;
	const idVec3 centre = local.GetCenter();
	rest.axis = axis;
	rest.origin = origin + centre.x * axis[0] + centre.y * axis[1];		// z is set by the top
	rest.extents.Set( 0.5f * ( local[1].x - local[0].x ), 0.5f * ( local[1].y - local[0].y ), 0.5f * ( local[1].z - local[0].z ) );
	bottom = local[0].z;
	restTop = k.top;

	rest.shape = idMath::ClampInt( MEDIA_SHAPE_BOX, MEDIA_SHAPE_CAPSULE_Z, k.shape );
	rest.albedo = idMath::ClampFloat( 0.0f, 1.0f, k.albedo );
	rest.placement = k.placement ? MEDIA_PLACEMENT_PLACED : MEDIA_PLACEMENT_NONE;
	rest.numLayers = 1;
	renderMediaLayer_t& l = rest.layers[0];
	l.bottom = 0.0f;
	l.top = 1.0f;
	l.density = 1.0f;
	l.softness = Max( 0.0f, k.softness );
	l.element = k.element;
	l.anchor = k.highAnchor ? 1.0f : 0.0f;
	l.edgeOctaves = 3;
	l.edgeGain = 0.5f;
	l.outlineCell = 48.0f;
	for( int s = 0; s < 2; s++ )
	{
		l.slots[s].octaves = 3;
		l.slots[s].gain = 0.5f;
		l.slots[s].strength = 1.0f;
	}
	l.penumbra[0] = k.penumbra[0];
	l.penumbra[1] = k.penumbra[1];
	l.falloff = k.falloff;
	// the edge noise: lifts the top, tears the underside, moves the sides in ( the layer's edge noise and its outline noise )
	const float edge = Max( 0.0f, k.edge );
	const float cell = Max( 1.0f, k.edgeScale );
	l.edgeType = k.edgeType;
	l.edgeOctaves = idMath::ClampInt( 1, 8, k.edgeOctaves );
	l.edgeTop = edge;
	l.edgeBottom = edge;
	l.noiseFreq = 1.0f / cell;
	l.outline = edge;
	l.outlineCell = cell;
	// WP-B1c ( the owner, 2026-12-03: "Sides: ragged outline, soft sides and rim noise"; "Rim: over the dome's height" ): with no
	// edge_noise a placement's outline is ragged by outline_noise ( 40 units, cell outline_scale 48: the look sheet's sides panel ), its
	// edge noise keeps its reach to the outline ( rim_noise 1 ), soft sides by fog_penumbra 0.3 and fog_falloff smooth ( above ); a
	// dome's rim falls over its height
	if( edge <= 0.0f )
	{
		l.outline = Max( 0.0f, k.outline );
		l.outlineCell = Max( 1.0f, k.outlineScale );
	}
	l.rimNoise = k.rimNoise ? 1 : 0;
	l.rimForm = ( k.shape == MEDIA_SHAPE_CAPSULE_Z ) ? 0 : 1;
	// WP-B1b: the top noise ( the unified design's 3.6: the detail octaves a placement carries by default, 96 / 48 / 24 units, up to 4
	// units up and down; the floor stays ). edge_noise, where set, governs the same noise and this is not read
	const float topNoise = Max( 0.0f, k.topNoise );
	if( edge <= 0.0f && topNoise > 0.0f )
	{
		l.topNoise = 1;
		l.edgeTop = 2.0f * topNoise;
		l.edgeBottom = 0.0f;
		l.noiseFreq = 1.0f / Max( 1.0f, k.topNoiseScale );
		l.noiseBias = 0.0f;
		l.edgeType = ( k.edgeType == MEDIA_NOISE_STEERABLE ) ? MEDIA_NOISE_STEERABLE : MEDIA_NOISE_FBM;
		l.edgeOctaves = idMath::ClampInt( 1, 8, k.topNoiseOctaves );
		l.edgeGain = 0.5f;
		l.topDrift = k.topDrift;
	}
}

/*
================
idMediaVolume::WriteKeys / ReadKeys

Review S2-A1: the keys of a placement spawned during play, packed for its entity state ( MAX_ENTITY_STATE_SIZE 512 ): 30 floats,
one long and 17 bits ( widened shape 2b, edgeType 3b, placement/explicitTop/highAnchor 3b ), ~127 bytes.
================
*/
void idMediaVolume::WriteKeys( idBitMsg& msg, const mediaKeys_t& k )
{
	for( int i = 0; i < 3; i++ )
	{
		msg.WriteFloat( k.origin[i] );
	}
	for( int i = 0; i < 3; i++ )
	{
		for( int j = 0; j < 3; j++ )
		{
			msg.WriteFloat( k.axis[i][j] );
		}
	}
	for( int i = 0; i < 3; i++ )
	{
		msg.WriteFloat( k.local[0][i] );
		msg.WriteFloat( k.local[1][i] );
	}
	msg.WriteFloat( k.top );
	msg.WriteBits( idMath::ClampInt( 0, 3, k.shape ), 2 );
	msg.WriteFloat( k.albedo );
	msg.WriteFloat( k.softness );
	msg.WriteLong( k.element );
	msg.WriteFloat( k.penumbra[0] );
	msg.WriteFloat( k.penumbra[1] );
	msg.WriteBits( idMath::ClampInt( 0, 3, k.falloff ), 2 );
	msg.WriteFloat( k.edge );
	msg.WriteFloat( k.edgeScale );
	msg.WriteBits( idMath::ClampInt( 0, 7, k.edgeType ), 3 );
	msg.WriteBits( idMath::ClampInt( 1, 8, k.edgeOctaves ) - 1, 3 );
	msg.WriteFloat( k.outline );
	msg.WriteFloat( k.outlineScale );
	msg.WriteBool( k.rimNoise );
	msg.WriteFloat( k.topNoise );
	msg.WriteFloat( k.topNoiseScale );
	msg.WriteBits( idMath::ClampInt( 1, 8, k.topNoiseOctaves ) - 1, 3 );
	msg.WriteFloat( k.topDrift );
	msg.WriteBool( k.placement );
	msg.WriteBool( k.explicitTop );
	msg.WriteBool( k.highAnchor );
}

void idMediaVolume::ReadKeys( const idBitMsg& msg, mediaKeys_t& k )
{
	memset( &k, 0, sizeof( k ) );
	for( int i = 0; i < 3; i++ )
	{
		k.origin[i] = msg.ReadFloat();
	}
	for( int i = 0; i < 3; i++ )
	{
		for( int j = 0; j < 3; j++ )
		{
			k.axis[i][j] = msg.ReadFloat();
		}
	}
	for( int i = 0; i < 3; i++ )
	{
		k.local[0][i] = msg.ReadFloat();
		k.local[1][i] = msg.ReadFloat();
	}
	k.top = msg.ReadFloat();
	k.shape = msg.ReadBits( 2 );
	k.albedo = msg.ReadFloat();
	k.softness = msg.ReadFloat();
	k.element = msg.ReadLong();
	k.penumbra[0] = msg.ReadFloat();
	k.penumbra[1] = msg.ReadFloat();
	k.falloff = msg.ReadBits( 2 );
	k.edge = msg.ReadFloat();
	k.edgeScale = msg.ReadFloat();
	k.edgeType = msg.ReadBits( 3 );
	k.edgeOctaves = msg.ReadBits( 3 ) + 1;
	k.outline = msg.ReadFloat();
	k.outlineScale = msg.ReadFloat();
	k.rimNoise = msg.ReadBool();
	k.topNoise = msg.ReadFloat();
	k.topNoiseScale = msg.ReadFloat();
	k.topNoiseOctaves = msg.ReadBits( 3 ) + 1;
	k.topDrift = msg.ReadFloat();
	k.placement = msg.ReadBool();
	k.explicitTop = msg.ReadBool();
	k.highAnchor = msg.ReadBool();
}

/*
================
idMediaVolume::CheckSnapshotSize

Review S2-A1, the one-machine gate ( "developer 1" ): a placement spawned during play writes its whole entity state as the server
would, header included, into a buffer of MAX_ENTITY_STATE_SIZE, prints the size, and reads its keys back to the same rest.
================
*/
void idMediaVolume::CheckSnapshotSize() const
{
	byte buffer[ MAX_ENTITY_STATE_SIZE ];
	idBitMsg msg;
	msg.InitWrite( buffer, sizeof( buffer ) );
	msg.WriteBits( 0, 32 - GENTITYNUM_BITS );		// the header Game_network.cpp writes before the class data ( the widest def number )
	msg.WriteBits( GetType()->typeNum, idClass::GetTypeNumBits() );
	msg.WriteBits( 0, 32 );		// the entity def ( at most 32 bits )
	msg.WriteBits( 0, 32 );		// the predicted key
	msg.WriteBool( true );
	const int header = msg.GetNumBitsWritten();
	WriteToSnapshot( msg );
	const int bits = msg.GetNumBitsWritten();
	idBitMsg rd;
	rd.InitRead( buffer, msg.GetSize() );
	rd.SetReadBit( 0 );
	rd.ReadBits( 32 - GENTITYNUM_BITS );
	rd.ReadBits( idClass::GetTypeNumBits() );
	rd.ReadBits( 32 );
	rd.ReadBits( 32 );
	rd.ReadBool();
	for( int i = 0; i < CH_COUNT * 4; i++ )
	{
		rd.ReadLong();
	}
	bool same = false;
	if( rd.ReadBool() )
	{
		mediaKeys_t k;
		ReadKeys( rd, k );
		renderMedia_t r;
		float b, t;
		BuildRest( k, r, b, t );
		same = memcmp( &r, &rest, sizeof( r ) ) == 0 && b == bottom && t == restTop;
	}
	gameLocal.Printf( "func_mediavolume '%s': entity state %d bits ( %d bytes; class data %d bits ) of %d bytes; rebuilt rest %s; slot %d ( the map's below %d ), spawned in play %d\n", GetName(),
					  bits, ( bits + 7 ) >> 3, bits - header, MAX_ENTITY_STATE_SIZE, same ? "identical" : "DIFFERS", entityNumber, gameLocal.GetMapSpawnCount(), spawnedInPlay ? 1 : 0 );		// review S2-E1: the slot
}

/*
================
idMediaVolume::Spawn
================
*/
void idMediaVolume::Spawn()
{
	fl.networkSync = true;
	GetPhysics()->SetContents( 0 );		// fog: nothing collides with it
	Hide();								// its brush is the editor's handle, never drawn
	ParseKeys();
	spawnedInPlay = SpawnedInPlay();		// review S2-E1
	const int now = Now();
	ramps[CH_TOP].from = ramps[CH_TOP].to = restTop;
	ramps[CH_TAIL].from = ramps[CH_TAIL].to = Max( 0.0f, spawnArgs.GetFloat( "tail", "16" ) );
	ramps[CH_DISTANCE].from = ramps[CH_DISTANCE].to = Max( 0.0f, spawnArgs.GetFloat( "distance", "256" ) );
	ramps[CH_SHOW].from = ramps[CH_SHOW].to = spawnArgs.GetBool( "start_clear" ) ? 0.0f : 1.0f;
	for( int i = 0; i < CH_COUNT; i++ )
	{
		ramps[i].start = now;
		ramps[i].duration = 0;
	}
	PresentMedia( now );
	if( !common->IsClient() && gameLocal.GameState() == GAMESTATE_ACTIVE && spawnedInPlay && cvarSystem->GetCVarBool( "developer" ) )		// review S2-E1
	{
		CheckSnapshotSize();		// review S2-A1: the one-machine gate of a placement spawned during play
	}
}

/*
================
idMediaVolume::PresentMedia

The placement at the game's time into its render-world def ( UpdateMediaDef: a changed one takes a new stamp, so the fog's
moved boxes follow it as they follow any volume ).
================
*/
void idMediaVolume::PresentMedia( const int now )
{
	if( gameRenderWorld == NULL )
	{
		return;
	}
	renderMedia_t m = rest;
	const float top = ramps[CH_TOP].At( now );
	const float originAxisZ = rest.origin * rest.axis[2];
	const bool topChanged = keys.explicitTop || ramps[CH_TOP].Moving( now ) || ramps[CH_TOP].to != restTop;
	if( m.shape == MEDIA_SHAPE_CAPSULE_X )
	{
		m.extents.z = rest.extents.y;
		m.extents.x = Max( rest.extents.x, rest.extents.y );
		if( topChanged )
		{
			const float localTop = Max( top - originAxisZ, bottom + 1.0f );
			m.origin += ( localTop - m.extents.z ) * rest.axis[2];
		}
		else
		{
			m.origin += ( bottom + m.extents.z ) * rest.axis[2];
		}
	}
	else if( m.shape == MEDIA_SHAPE_CAPSULE_Z )
	{
		m.extents.y = rest.extents.x;
		if( topChanged )
		{
			const float localTop = Max( top - originAxisZ, bottom + 1.0f );
			const float ez = Max( 0.5f * ( localTop - bottom ), m.extents.x );
			m.extents.z = ez;
			m.origin += ( bottom + ez ) * rest.axis[2];
		}
		else
		{
			m.extents.z = Max( rest.extents.z, m.extents.x );
			m.origin += ( bottom + m.extents.z ) * rest.axis[2];
		}
	}
	else if( topChanged )
	{
		// review S2-A2: the top over the spawn frame rest holds ( projected on rest.axis[2] ), not the live physics origin
		const float localTop = Max( top - originAxisZ, bottom + 1.0f );
		const float ez = 0.5f * ( localTop - bottom );
		m.extents.z = ez;
		m.origin += ( bottom + ez ) * rest.axis[2];
	}
	else
	{
		m.origin += ( bottom + rest.extents.z ) * rest.axis[2];
	}
	m.distance = Max( 0.0f, ramps[CH_DISTANCE].At( now ) );
	m.layers[0].tail = Max( 0.0f, ramps[CH_TAIL].At( now ) );
	m.layers[0].density = idMath::ClampFloat( 0.0f, 1.0f, ramps[CH_SHOW].At( now ) );
	if( mediaHandle < 0 )
	{
		mediaHandle = gameRenderWorld->AddMediaDef( &m );
	}
	else
	{
		gameRenderWorld->UpdateMediaDef( mediaHandle, &m );
	}
}

void idMediaVolume::SetRamp( int channel, float to, float seconds )
{
	const int now = Now();
	ramp_t& r = ramps[channel];
	r.from = r.At( now );
	r.to = to;
	r.start = now;
	// review L-2: a day at most ( SEC2MS of a larger or a NaN count does not fit an int )
	r.duration = ( seconds > 0.0f ) ? ( int )SEC2MS( Min( seconds, 86400.0f ) ) : 0;
	animating = true;
	BecomeActive( TH_THINK );
	PresentMedia( now );
}

/*
================
idMediaVolume::Think
================
*/
void idMediaVolume::Think()
{
	ThinkAt( Now() );
}

void idMediaVolume::ThinkAt( const int now )
{
	if( animating )
	{
		PresentMedia( now );
		bool moving = false;
		for( int i = 0; i < CH_COUNT; i++ )
		{
			moving = moving || ramps[i].Moving( now );
		}
		if( !moving )
		{
			animating = false;
			BecomeInactive( TH_THINK );
		}
	}
}

// a client presents its ramps while one moves ( the snapshot carries the same ramp every frame ), on the server's clock as the
// client sees it: curTime, the interpolated server time ( review L-2 )
void idMediaVolume::ClientThink( const int curTime, const float fraction, const bool predict )
{
	ThinkAt( curTime );
}

/*
================
idMediaVolume::Save / Restore

The ramps and the trigger's toggle; the rest comes again from the spawn arguments ( saved by idEntity ).
================
*/
void idMediaVolume::Save( idSaveGame* savefile ) const
{
	for( int i = 0; i < CH_COUNT; i++ )
	{
		savefile->WriteFloat( ramps[i].from );
		savefile->WriteFloat( ramps[i].to );
		savefile->WriteInt( ramps[i].start );
		savefile->WriteInt( ramps[i].duration );
	}
	savefile->WriteBool( toggled );
}

void idMediaVolume::Restore( idRestoreGame* savefile )
{
	for( int i = 0; i < CH_COUNT; i++ )
	{
		savefile->ReadFloat( ramps[i].from );
		savefile->ReadFloat( ramps[i].to );
		savefile->ReadInt( ramps[i].start );
		savefile->ReadInt( ramps[i].duration );
	}
	savefile->ReadBool( toggled );
	animating = false;
	for( int i = 0; i < CH_COUNT; i++ )
	{
		animating = animating || ramps[i].Moving( Now() );
	}
	if( animating )
	{
		BecomeActive( TH_THINK );
	}
	else
	{
		BecomeInactive( TH_THINK );		// idEntity::Restore put back the flags of a ramp that has ended ( Neon's review )
	}
	mediaHandle = -1;
	ParseKeys();
	spawnedInPlay = SpawnedInPlay();		// review S2-E1: from the saved spawn arguments, as at the spawn ( no field of its own in the save )
	PresentMedia( Now() );
}

/*
================
idMediaVolume::WriteToSnapshot / ReadFromSnapshot

The ramps, as a mover sends its move: every machine works the same value at the same game time.
================
*/
void idMediaVolume::WriteToSnapshot( idBitMsg& msg ) const
{
	for( int i = 0; i < CH_COUNT; i++ )
	{
		msg.WriteFloat( ramps[i].from );
		msg.WriteFloat( ramps[i].to );
		msg.WriteLong( ramps[i].start );
		msg.WriteLong( ramps[i].duration );
	}
	// review L-15: a placement spawned during play ( a script's spawn ) reaches a client with its entityDef's keys alone, not the
	// spawn's ( Game_network.cpp, ClientReadSnapshot ): its keys and spawn frame go with it ( review S2-A1: packed, 126 bytes; the
	// whole renderMedia_t was 788, over the 512-byte entity state ). A map's placement parses the same keys on every machine and sends
	// nothing more. Review S2-E1: told by what it is ( spawnedInPlay ), not by its slot, which a removed map entity can have left
	const bool dynamic = spawnedInPlay;
	msg.WriteBool( dynamic );
	if( dynamic )
	{
		WriteKeys( msg, keys );
	}
	assert( msg.GetRemainingWriteBits() >= 0 );		// review S2-A1
}

void idMediaVolume::ReadFromSnapshot( const idBitMsg& msg )
{
	bool changed = false;
	for( int i = 0; i < CH_COUNT; i++ )
	{
		ramp_t r;
		r.from = msg.ReadFloat();
		r.to = msg.ReadFloat();
		r.start = msg.ReadLong();
		r.duration = msg.ReadLong();
		changed = changed || memcmp( &r, &ramps[i], sizeof( r ) ) != 0;
		ramps[i] = r;
	}
	if( msg.ReadBool() )		// review L-15: a placement spawned during play: the server's keys and spawn frame ( review S2-A1 )
	{
		mediaKeys_t k;
		ReadKeys( msg, k );
		renderMedia_t r;
		float b, t;
		BuildRest( k, r, b, t );
		if( memcmp( &r, &rest, sizeof( r ) ) != 0 || b != bottom || t != restTop )
		{
			keys = k;
			rest = r;
			bottom = b;
			restTop = t;
			changed = true;
		}
	}
	if( changed )
	{
		// review S2-A9: ClientThink presents it, on the clock it works every frame ( the interpolated server time ); a present here,
		// at the snapshot's time, then one at the earlier interpolated time stepped the top back and forth
		animating = true;
		BecomeActive( TH_THINK );
	}
}

/*
================
idMediaVolume::Event_Activate

A trigger toggles each of the keyed changes and back, over trigger_time seconds.
================
*/
void idMediaVolume::Event_Activate( idEntity* activator )
{
	const float seconds = spawnArgs.GetFloat( "trigger_time", "2" );
	toggled = !toggled;
	float v;
	if( spawnArgs.GetFloat( "trigger_top", "0", v ) )
	{
		SetRamp( CH_TOP, toggled ? v : restTop, seconds );
	}
	if( spawnArgs.GetFloat( "trigger_tail", "0", v ) )
	{
		SetRamp( CH_TAIL, toggled ? Max( 0.0f, v ) : Max( 0.0f, spawnArgs.GetFloat( "tail", "16" ) ), seconds );
	}
	if( spawnArgs.GetFloat( "trigger_distance", "0", v ) )
	{
		SetRamp( CH_DISTANCE, toggled ? Max( 0.0f, v ) : Max( 0.0f, spawnArgs.GetFloat( "distance", "256" ) ), seconds );
	}
	if( spawnArgs.GetBool( "trigger_clear" ) )
	{
		const float shown = spawnArgs.GetBool( "start_clear" ) ? 0.0f : 1.0f;
		SetRamp( CH_SHOW, toggled ? 1.0f - shown : shown, seconds );
	}
}

void idMediaVolume::Event_SetTop( float height, float seconds )
{
	SetRamp( CH_TOP, height, seconds );
}

void idMediaVolume::Event_SetTail( float tail, float seconds )
{
	SetRamp( CH_TAIL, Max( 0.0f, tail ), seconds );
}

void idMediaVolume::Event_SetDistance( float distance, float seconds )
{
	SetRamp( CH_DISTANCE, Max( 0.0f, distance ), seconds );
}

void idMediaVolume::Event_FogClear( float seconds )
{
	SetRamp( CH_SHOW, 0.0f, seconds );
}

void idMediaVolume::Event_FogShow( float seconds )
{
	SetRamp( CH_SHOW, 1.0f, seconds );
}

void idMediaVolume::Event_Stir( const idVec3& origin, float radius, float strength )
{
	if( gameRenderWorld != NULL )
	{
		renderFieldEvent_t ev = {};
		ev.type = FIELD_EVENT_STIR;
		ev.origin = origin;
		ev.velocity = rest.axis[2];
		ev.radius = Max( 1.0f, radius );
		ev.strength = strength;
		ev.element = keys.element;
		ev.eventFlags = rest.eventFlags;
		gameRenderWorld->AddFieldEvent( ev );
	}
}
