/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2026 Robert Beckebans

This file is part of the Doom 3 BFG Edition GPL Source Code ("Doom 3 BFG Edition Source Code").

Doom 3 BFG Edition Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 BFG Edition Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "Game_local.h"

CLASS_DECLARATION( idEntity, idFxVolume )
EVENT( EV_Activate,		idFxVolume::Event_Activate )
EVENT( EV_PostSpawn,	idFxVolume::Event_PostSpawn )
END_CLASS

idFxVolume::idFxVolume()
{
	R_InitDefaultRenderFxVolume( renderFx );
	fxHandle = -1;
	localBoundsOffset.Zero();
}

idFxVolume::~idFxVolume()
{
	if( fxHandle >= 0 && gameRenderWorld != NULL )
	{
		gameRenderWorld->FreeFxVolumeDef( fxHandle );
	}
	fxHandle = -1;
}

static idVec2 ParsePositiveVec2SpawnArg( const idDict& dict, const char* key )
{
	idVec2 v = dict.GetVec2( key, "1 1" );
	v.x = Max( 0.01f, v.x );
	v.y = Max( 0.01f, v.y );
	return v;
}

void idFxVolume::ParseSpawnArgsToFxVolume()
{
	R_InitDefaultRenderFxVolume( renderFx );
	renderFx.origin = GetPhysics()->GetOrigin();
	renderFx.axis = GetPhysics()->GetAxis();

	idVec3 r;
	if( spawnArgs.GetVector( "fx_radius", "0 0 0", r ) && ( r.x > 0.0f || r.y > 0.0f || r.z > 0.0f ) )
	{
		localBoundsOffset.Zero();
		renderFx.radius.Set( Max( 1.0f, r.x ), Max( 1.0f, r.y ), Max( 1.0f, r.z ) );
	}
	else
	{
		idBounds b = GetPhysics()->GetBounds();
		if( ( b.IsCleared() || b.GetVolume() <= 0.0f ) && renderEntity.hModel != NULL )
		{
			b = renderEntity.hModel->Bounds( &renderEntity );
		}
		if( !b.IsCleared() && b.GetVolume() > 0.0f )
		{
			const idVec3 half = 0.5f * ( b[1] - b[0] );
			localBoundsOffset = 0.5f * ( b[0] + b[1] );
			renderFx.origin += renderFx.axis * localBoundsOffset;
			renderFx.radius.Set( Max( 1.0f, half.x ), Max( 1.0f, half.y ), Max( 1.0f, half.z ) );
		}
		else
		{
			localBoundsOffset.Zero();
			renderFx.radius.Set( 64.0f, 64.0f, 64.0f );
		}
	}

	const char* matName = spawnArgs.GetString( "material", "" );
	if( matName[0] != '\0' )
	{
		renderFx.material = declManager->FindMaterial( matName, false );
		if( renderFx.material == NULL || renderFx.material->GetFxVolumeSpec() == NULL )
		{
			gameLocal.Warning( "fx_volume '%s': material '%s' has no fxSprite/fxBottom/fxTop specification", GetName(), matName );
		}
	}

	idVec3 color;
	if( !spawnArgs.GetVector( "_color", "1 1 1", color ) )
	{
		color.Set( 1.0f, 1.0f, 1.0f );
	}
	renderFx.shaderParms[0] = color.x;
	renderFx.shaderParms[1] = color.y;
	renderFx.shaderParms[2] = color.z;
	renderFx.shaderParms[3] = 1.0f;

	for( int i = 0; i < 8; i++ )
	{
		const idKeyValue* kv = spawnArgs.FindKey( va( "shaderParm%d", i ) );
		if( kv != NULL )
		{
			renderFx.shaderParms[i] = ( float )atof( kv->GetValue().c_str() );
		}
	}

	renderFx.spriteSizeScale = ParsePositiveVec2SpawnArg( spawnArgs, "sprite_size" );
	renderFx.bottomSizeScale = ParsePositiveVec2SpawnArg( spawnArgs, "bottom_size" );
	renderFx.topSizeScale = ParsePositiveVec2SpawnArg( spawnArgs, "top_size" );
	renderFx.opacityScale = Max( 0.0f, spawnArgs.GetFloat( "fx_opacity", "1" ) );

	const char* blendStr = spawnArgs.GetString( "fx_blend", "" );
	if( blendStr[0] != '\0' )
	{
		if( !idStr::Icmp( blendStr, "add" ) )
		{
			renderFx.blendOverride = FX_BLEND_ADD;
		}
		else if( !idStr::Icmp( blendStr, "subtract" ) )
		{
			renderFx.blendOverride = FX_BLEND_SUBTRACT;
		}
		else if( !idStr::Icmp( blendStr, "overlay" ) )
		{
			renderFx.blendOverride = FX_BLEND_OVERLAY;
		}
		else if( !idStr::Icmp( blendStr, "addsub" ) )
		{
			renderFx.blendOverride = FX_BLEND_ADDSUB;
		}
		else if( !idStr::Icmp( blendStr, "alpha" ) )
		{
			renderFx.blendOverride = FX_BLEND_ALPHA;
		}
		else
		{
			gameLocal.Warning( "fx_volume '%s': unknown fx_blend '%s'", GetName(), blendStr );
		}
	}

	if( spawnArgs.FindKey( "fx_top_warps_bottom" ) != NULL )
	{
		renderFx.topWarpsBottomOverride = Max( 0.0f, spawnArgs.GetFloat( "fx_top_warps_bottom", "0" ) );
	}
	if( spawnArgs.FindKey( "fx_depth_feather" ) != NULL )
	{
		renderFx.depthFeatherOverride = Max( 0.0f, spawnArgs.GetFloat( "fx_depth_feather", "16" ) );
	}
	if( spawnArgs.FindKey( "fx_edge_feather" ) != NULL )
	{
		renderFx.edgeFeatherOverride = idMath::ClampFloat( 0.0f, 0.5f, spawnArgs.GetFloat( "fx_edge_feather", "0.1" ) );
	}
	if( spawnArgs.FindKey( "fx_billboard" ) != NULL )
	{
		renderFx.billboardOverride = spawnArgs.GetBool( "fx_billboard", "0" ) ? 1 : 0;
	}

	renderFx.hidden = spawnArgs.GetBool( "start_off", "0" );
	renderFx.startTimeSec = spawnArgs.GetBool( "fx_world_clock", "0" ) ? 0.0f : ( ( float )gameLocal.time * 0.001f );
	idStr::Copynz( renderFx.debugName, GetName(), sizeof( renderFx.debugName ) );
}

void idFxVolume::Spawn()
{
	ParseSpawnArgsToFxVolume();
	GetPhysics()->SetContents( 0 );
	// Keep base entity model/collision hidden without clobbering renderFx.hidden (start_off)
	idEntity::Hide();
	fl.networkSync = true;
	BecomeInactive( TH_PHYSICS | TH_UPDATEVISUALS );
	PostEventMS( &EV_PostSpawn, 0 );
	PresentFxVolume();
}

void idFxVolume::Hide()
{
	idEntity::Hide();
	PreserveLiveOverride();
	renderFx.hidden = true;
	PresentFxVolume();
}

void idFxVolume::Show()
{
	// Keep base entity model/collision hidden; only reveal the FX volume itself
	idEntity::Hide();
	PreserveLiveOverride();
	renderFx.hidden = false;
	if( !spawnArgs.GetBool( "fx_world_clock", "0" ) )
	{
		renderFx.startTimeSec = ( float )gameLocal.time * 0.001f;
	}
	PresentFxVolume();
}

void idFxVolume::Event_PostSpawn()
{
	if( GetBindMaster() != NULL )
	{
		BecomeActive( TH_THINK );
	}
}

void idFxVolume::PostBind()
{
	if( GetBindMaster() != NULL )
	{
		BecomeActive( TH_THINK );
	}
}

void idFxVolume::PreserveLiveOverride()
{
	if( fxHandle < 0 || gameRenderWorld == NULL )
	{
		return;
	}
	const renderFxVolume_t* live = gameRenderWorld->GetRenderFxVolume( fxHandle );
	if( live != NULL && live->hasLiveOverride )
	{
		renderFx.radius = live->radius;
		renderFx.hasLiveOverride = true;
		renderFx.liveOverride = live->liveOverride;
	}
}

void idFxVolume::PresentFxVolume()
{
	if( gameRenderWorld == NULL )
	{
		return;
	}
	if( fxHandle == -1 )
	{
		fxHandle = gameRenderWorld->AddFxVolumeDef( &renderFx );
	}
	else
	{
		gameRenderWorld->UpdateFxVolumeDef( fxHandle, &renderFx );
	}
}

void idFxVolume::Think()
{
	const idMat3 newAxis = GetPhysics()->GetAxis();
	const idVec3 newOrigin = GetPhysics()->GetOrigin() + newAxis * localBoundsOffset;
	if( newOrigin != renderFx.origin || newAxis != renderFx.axis )
	{
		PreserveLiveOverride();
		renderFx.origin = newOrigin;
		renderFx.axis = newAxis;
		PresentFxVolume();
	}
	if( GetBindMaster() == NULL )
	{
		BecomeInactive( TH_THINK );
	}
}

void idFxVolume::Event_Activate( idEntity* activator )
{
	( void )activator;
	PreserveLiveOverride();
	renderFx.hidden = !renderFx.hidden;
	if( !renderFx.hidden && !spawnArgs.GetBool( "fx_world_clock", "0" ) )
	{
		renderFx.startTimeSec = ( float )gameLocal.time * 0.001f;
	}
	PresentFxVolume();
}

void idFxVolume::Save( idSaveGame* savefile ) const
{
	savefile->WriteVec3( localBoundsOffset );
	savefile->WriteVec3( renderFx.origin );
	savefile->WriteMat3( renderFx.axis );
	savefile->WriteVec3( renderFx.radius );
	savefile->WriteMaterial( renderFx.material );
	for( int i = 0; i < MAX_FX_SHADER_PARMS; i++ )
	{
		savefile->WriteFloat( renderFx.shaderParms[i] );
	}
	savefile->WriteVec2( renderFx.spriteSizeScale );
	savefile->WriteVec2( renderFx.bottomSizeScale );
	savefile->WriteVec2( renderFx.topSizeScale );
	savefile->WriteFloat( renderFx.opacityScale );
	savefile->WriteInt( renderFx.blendOverride );
	savefile->WriteFloat( renderFx.topWarpsBottomOverride );
	savefile->WriteFloat( renderFx.depthFeatherOverride );
	savefile->WriteFloat( renderFx.edgeFeatherOverride );
	savefile->WriteInt( renderFx.billboardOverride );
	savefile->WriteBool( renderFx.hidden );
	savefile->WriteFloat( renderFx.startTimeSec );
}

void idFxVolume::Restore( idRestoreGame* savefile )
{
	R_InitDefaultRenderFxVolume( renderFx );
	savefile->ReadVec3( localBoundsOffset );
	savefile->ReadVec3( renderFx.origin );
	savefile->ReadMat3( renderFx.axis );
	savefile->ReadVec3( renderFx.radius );
	savefile->ReadMaterial( renderFx.material );
	for( int i = 0; i < MAX_FX_SHADER_PARMS; i++ )
	{
		savefile->ReadFloat( renderFx.shaderParms[i] );
	}
	savefile->ReadVec2( renderFx.spriteSizeScale );
	savefile->ReadVec2( renderFx.bottomSizeScale );
	savefile->ReadVec2( renderFx.topSizeScale );
	savefile->ReadFloat( renderFx.opacityScale );
	savefile->ReadInt( renderFx.blendOverride );
	savefile->ReadFloat( renderFx.topWarpsBottomOverride );
	savefile->ReadFloat( renderFx.depthFeatherOverride );
	savefile->ReadFloat( renderFx.edgeFeatherOverride );
	savefile->ReadInt( renderFx.billboardOverride );
	savefile->ReadBool( renderFx.hidden );
	savefile->ReadFloat( renderFx.startTimeSec );
	idStr::Copynz( renderFx.debugName, GetName(), sizeof( renderFx.debugName ) );
	fxHandle = -1;
	PresentFxVolume();
}

void idFxVolume::WriteToSnapshot( idBitMsg& msg ) const
{
	GetPhysics()->WriteToSnapshot( msg );
	WriteBindToSnapshot( msg );

	msg.WriteBool( renderFx.hidden );
	msg.WriteFloat( renderFx.radius.x );
	msg.WriteFloat( renderFx.radius.y );
	msg.WriteFloat( renderFx.radius.z );
	for( int i = 0; i < 8; i++ )
	{
		msg.WriteFloat( renderFx.shaderParms[i] );
	}
	msg.WriteFloat( renderFx.spriteSizeScale.x );
	msg.WriteFloat( renderFx.spriteSizeScale.y );
	msg.WriteFloat( renderFx.bottomSizeScale.x );
	msg.WriteFloat( renderFx.bottomSizeScale.y );
	msg.WriteFloat( renderFx.topSizeScale.x );
	msg.WriteFloat( renderFx.topSizeScale.y );
	msg.WriteFloat( renderFx.opacityScale );
	msg.WriteChar( ( signed char )renderFx.blendOverride );
	msg.WriteFloat( renderFx.topWarpsBottomOverride );
	msg.WriteFloat( renderFx.depthFeatherOverride );
	msg.WriteFloat( renderFx.edgeFeatherOverride );
	msg.WriteChar( ( signed char )renderFx.billboardOverride );
	msg.WriteFloat( renderFx.startTimeSec );
}

void idFxVolume::ReadFromSnapshot( const idBitMsg& msg )
{
	GetPhysics()->ReadFromSnapshot( msg );
	ReadBindFromSnapshot( msg );

	const idMat3 newAxis = GetPhysics()->GetAxis();
	const idVec3 newOrigin = GetPhysics()->GetOrigin() + newAxis * localBoundsOffset;
	const bool newHidden = msg.ReadBool();
	idVec3 newRadius;
	newRadius.x = msg.ReadFloat();
	newRadius.y = msg.ReadFloat();
	newRadius.z = msg.ReadFloat();
	float newShaderParms[8];
	for( int i = 0; i < 8; i++ )
	{
		newShaderParms[i] = msg.ReadFloat();
	}
	idVec2 newSpriteSizeScale;
	newSpriteSizeScale.x = msg.ReadFloat();
	newSpriteSizeScale.y = msg.ReadFloat();
	idVec2 newBottomSizeScale;
	newBottomSizeScale.x = msg.ReadFloat();
	newBottomSizeScale.y = msg.ReadFloat();
	idVec2 newTopSizeScale;
	newTopSizeScale.x = msg.ReadFloat();
	newTopSizeScale.y = msg.ReadFloat();
	const float newOpacityScale = msg.ReadFloat();
	const int newBlendOverride = msg.ReadChar();
	const float newTopWarpsBottomOverride = msg.ReadFloat();
	const float newDepthFeatherOverride = msg.ReadFloat();
	const float newEdgeFeatherOverride = msg.ReadFloat();
	const int newBillboardOverride = msg.ReadChar();
	const float newStartTimeSec = msg.ReadFloat();

	bool changed = ( fxHandle == -1 ) ||
				   ( newOrigin != renderFx.origin ) ||
				   ( newAxis != renderFx.axis ) ||
				   ( newHidden != renderFx.hidden ) ||
				   ( newRadius != renderFx.radius ) ||
				   ( newSpriteSizeScale != renderFx.spriteSizeScale ) ||
				   ( newBottomSizeScale != renderFx.bottomSizeScale ) ||
				   ( newTopSizeScale != renderFx.topSizeScale ) ||
				   ( newOpacityScale != renderFx.opacityScale ) ||
				   ( newBlendOverride != renderFx.blendOverride ) ||
				   ( newTopWarpsBottomOverride != renderFx.topWarpsBottomOverride ) ||
				   ( newDepthFeatherOverride != renderFx.depthFeatherOverride ) ||
				   ( newEdgeFeatherOverride != renderFx.edgeFeatherOverride ) ||
				   ( newBillboardOverride != renderFx.billboardOverride ) ||
				   ( newStartTimeSec != renderFx.startTimeSec );
	for( int i = 0; !changed && i < 8; i++ )
	{
		if( newShaderParms[i] != renderFx.shaderParms[i] )
		{
			changed = true;
		}
	}

	if( !changed )
	{
		return;
	}

	PreserveLiveOverride();
	renderFx.axis = newAxis;
	renderFx.origin = newOrigin;
	renderFx.hidden = newHidden;
	renderFx.radius = newRadius;
	for( int i = 0; i < 8; i++ )
	{
		renderFx.shaderParms[i] = newShaderParms[i];
	}
	renderFx.spriteSizeScale = newSpriteSizeScale;
	renderFx.bottomSizeScale = newBottomSizeScale;
	renderFx.topSizeScale = newTopSizeScale;
	renderFx.opacityScale = newOpacityScale;
	renderFx.blendOverride = newBlendOverride;
	renderFx.topWarpsBottomOverride = newTopWarpsBottomOverride;
	renderFx.depthFeatherOverride = newDepthFeatherOverride;
	renderFx.edgeFeatherOverride = newEdgeFeatherOverride;
	renderFx.billboardOverride = newBillboardOverride;
	renderFx.startTimeSec = newStartTimeSec;

	PresentFxVolume();
}
