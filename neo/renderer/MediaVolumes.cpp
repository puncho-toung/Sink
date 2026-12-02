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

/*
===============================================================================

	Track M ( WP-M1b ): the render world's placed fog volumes, the test volumes of r_volumetricMediaTest and a view's
	list of them ( MediaVolume.h ). Nothing here knows how a renderer draws them.

===============================================================================
*/

idCVar r_volumetricMediaVolumes( "r_volumetricMediaVolumes", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "track M: placed fog volumes ( layered height fields ) reach the views; 0 = no volume reaches any view ( the picture as before track M )" );
static idCVar r_volumetricMediaTest( "r_volumetricMediaTest", "", CVAR_RENDERER | CVAR_NEW, "test: placed fog volumes in the view's world, ';' between them: \"kind x y z ex ey ez D [key=value ...]\", kind box, ellipsoid ( sphere ), capx, capz; "
									 "keys bottom top density soft edge=top,bottom freq seed bias rim interior=amount,freq albedo angles=pitch,yaw,roll vel=x,y,z ( units a second of game time ) n=count step=units ( count copies on a square grid in x and y, step apart ); empty = none" );

static int	mediaScatterDefs = 0;		// live defs with an albedo above 0, in every world ( R_MediaVolumesMayScatter )
static int	mediaChangeSerial = 0;		// the last change stamp given ( idRenderMediaLocal::changeCount )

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
		reach = Max( reach, 0.5f * Max( l.edgeTop, l.edgeBottom ) * ( 1.0f + 2.0f * idMath::Fabs( l.noiseBias ) ) + 0.5f * l.softness );
	}
	return reach + 1.0f;
}

static bool R_MediaScatters( const renderMedia_t& m )
{
	return m.albedo > 0.0f && m.distance > 0.0f && m.numLayers > 0;
}

static void R_MediaDeriveBounds( idRenderMediaLocal* def )
{
	const renderMedia_t& m = def->parms;
	def->padding = R_MediaVolumePadding( m );
	const idBounds local( idVec3( -m.extents.x, -m.extents.y, -m.extents.z - def->padding ), idVec3( m.extents.x, m.extents.y, m.extents.z + def->padding ) );
	def->worldBounds.FromTransformedBounds( local, m.origin, m.axis );
}

static void R_MediaSanitize( renderMedia_t& m )
{
	m.numLayers = idMath::ClampInt( 0, MAX_MEDIA_LAYERS, m.numLayers );
	m.albedo = idMath::ClampFloat( 0.0f, 1.0f, m.albedo );		// sigma_s never above sigma_t
	for( int i = 0; i < m.numLayers; i++ )
	{
		// a layer only takes light out ( no negative density ) and stays inside its shape
		renderMediaLayer_t& l = m.layers[i];
		l.bottom = idMath::ClampFloat( 0.0f, 1.0f, l.bottom );
		l.top = idMath::ClampFloat( l.bottom, 1.0f, l.top );
		l.density = Max( l.density, 0.0f );
		l.softness = Max( l.softness, 0.0f );
		l.edgeTop = Max( l.edgeTop, 0.0f );
		l.edgeBottom = Max( l.edgeBottom, 0.0f );
		l.rim = Max( l.rim, 0.0f );
		l.interior = idMath::ClampFloat( 0.0f, 1.0f, l.interior );
		l.noiseBias = idMath::ClampFloat( -0.5f, 0.5f, l.noiseBias );
	}
	m.extents.x = Max( m.extents.x, 0.01f );
	m.extents.y = Max( m.extents.y, 0.01f );
	m.extents.z = Max( m.extents.z, 0.01f );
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
	if( def->changeCount > 0 && memcmp( &parms, &def->parms, sizeof( parms ) ) == 0 )
	{
		return;
	}
	def->parms = parms;
	def->changeCount = ++mediaChangeSerial;		// unique across defs: a def made again in a freed slot is another volume
	R_MediaDeriveBounds( def );
	// the count read without a view moves only when this def's answer changes ( never down and up again )
	const bool scatters = R_MediaScatters( def->parms );
	if( scatters != scattered )
	{
		mediaScatterDefs += scatters ? 1 : -1;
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
	return r_volumetricMediaVolumes.GetBool() && mediaScatterDefs > 0;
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
			if( key.Icmp( "bottom" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.bottom = f[0]; }
			else if( key.Icmp( "top" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.top = f[0]; }
			else if( key.Icmp( "density" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.density = f[0]; }
			else if( key.Icmp( "soft" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.softness = Max( f[0], 0.0f ); }
			else if( key.Icmp( "edge" ) == 0 && R_MediaParseFloats( value, f, 2 ) ) { l.edgeTop = Max( f[0], 0.0f ); l.edgeBottom = Max( f[1], 0.0f ); }
			else if( key.Icmp( "freq" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.noiseFreq = f[0]; }
			else if( key.Icmp( "seed" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.noiseSeed = f[0]; }
			else if( key.Icmp( "bias" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.noiseBias = f[0]; }
			else if( key.Icmp( "rim" ) == 0 && R_MediaParseFloats( value, f, 1 ) ) { l.rim = Max( f[0], 0.0f ); }
			else if( key.Icmp( "interior" ) == 0 && R_MediaParseFloats( value, f, 2 ) ) { l.interior = f[0]; l.interiorFreq = f[1]; }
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
		if( m.distance <= 0.0f )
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

// idRenderWorldLocal::FreeDefs: the world's defs are gone, the test volumes with them
void R_MediaVolumesWorldFreed( idRenderWorldLocal* world )
{
	if( world == mediaTestWorld )
	{
		mediaTests.Clear();
		mediaTestWorld = NULL;
		r_volumetricMediaTest.SetModified();		// made again in the next view of a world
	}
}

static void R_MediaTestUpdate( idRenderWorldLocal* world, int gameTimeMs )
{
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
	const float seconds = gameTimeMs * 0.001f;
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
	if( !r_volumetricMediaVolumes.GetBool() || viewDef->renderWorld == NULL )
	{
		return;
	}
	idRenderWorldLocal* world = viewDef->renderWorld;
	// the test volumes live in the main view's world alone ( never a GUI's or a subview's own )
	if( viewDef->isMainView && world == tr.primaryWorld )
	{
		R_MediaTestUpdate( world, viewDef->renderView.time[0] );
	}
	const int numDefs = world->mediaDefs.Num();
	if( numDefs == 0 )
	{
		return;
	}
	struct candidate_t
	{
		float	distance;
		int		index;
	};
	candidate_t* cand = ( candidate_t* )R_FrameAlloc( numDefs * sizeof( candidate_t ), FRAME_ALLOC_UNKNOWN );
	int numCand = 0;
	const idVec3 eye = viewDef->renderView.vieworg;
	for( int i = 0; i < numDefs; i++ )
	{
		const idRenderMediaLocal* def = world->mediaDefs[i];
		if( def == NULL || def->parms.numLayers <= 0 || def->parms.distance <= 0.0f )
		{
			continue;
		}
		if( idRenderMatrix::CullBoundsToMVP( viewDef->worldCullUnjitteredMVP, def->worldBounds ) )
		{
			continue;
		}
		const idVec3 nearest( idMath::ClampFloat( def->worldBounds[0].x, def->worldBounds[1].x, eye.x ), idMath::ClampFloat( def->worldBounds[0].y, def->worldBounds[1].y, eye.y ),
							  idMath::ClampFloat( def->worldBounds[0].z, def->worldBounds[1].z, eye.z ) );
		cand[numCand].distance = ( nearest - eye ).LengthSqr();
		cand[numCand].index = i;
		numCand++;
	}
	if( numCand == 0 )
	{
		return;
	}
	if( numCand > MAX_MEDIA_VIEW_VOLUMES )
	{
		std::sort( cand, cand + numCand, []( const candidate_t& a, const candidate_t& b )
		{
			return a.distance < b.distance || ( a.distance == b.distance && a.index < b.index );
		} );
		numCand = MAX_MEDIA_VIEW_VOLUMES;
		// back in the defs' order, so that a view's list does not reorder as the eye moves among equals
		std::sort( cand, cand + numCand, []( const candidate_t& a, const candidate_t& b )
		{
			return a.index < b.index;
		} );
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
	int layer = 0;
	for( int c = 0; c < numCand; c++ )
	{
		const idRenderMediaLocal* def = world->mediaDefs[cand[c].index];
		const renderMedia_t& m = def->parms;
		mediaGpuVolume_t& v = mv->volumes[c];
		// the volume's origin in the relative frame, subtracted in double and rounded once
		const idVec3 o( ( float )( ( double )m.origin.x - viewDef->renderOrigin.x ), ( float )( ( double )m.origin.y - viewDef->renderOrigin.y ),
						( float )( ( double )m.origin.z - viewDef->renderOrigin.z ) );
		for( int i = 0; i < 3; i++ )
		{
			v.frame[i].Set( m.axis[i].x, m.axis[i].y, m.axis[i].z, -( m.axis[i] * o ) );
		}
		const idVec3 padded( m.extents.x, m.extents.y, m.extents.z + def->padding );
		v.sphere.Set( o.x, o.y, o.z, padded.Length() );
		const float sigmaT = MEDIA_OPACITY_AT_D / m.distance;
		v.sigma.Set( m.albedo * sigmaT, m.albedo * sigmaT, m.albedo * sigmaT, sigmaT );
		v.info.Set( ( float )layer, ( float )m.numLayers, 0.0f, 0.0f );
		mv->scatters = mv->scatters || m.albedo > 0.0f;
		for( int i = 0; i < m.numLayers; i++ )
		{
			const renderMediaLayer_t& l = m.layers[i];
			mediaGpuLayer_t& g = mv->layers[layer++];
			g.shape.Set( ( float )m.shape, m.extents.x, m.extents.y, m.extents.z );
			g.span.Set( l.bottom, l.top, l.density, l.softness );
			g.edge.Set( l.edgeTop, l.edgeBottom, l.noiseFreq, l.noiseSeed );
			g.edge2.Set( l.noiseBias, l.rim, l.interior, l.interiorFreq );
			g.info.Set( 0.0f, 0.0f, 0.0f, 0.0f );
		}
		mv->ids[c] = def->index;
		mv->stamps[c] = def->changeCount;
		mv->worldBounds[c] = def->worldBounds;
	}
	mv->numVolumes = numCand;
	mv->numLayers = numLayers;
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
}
