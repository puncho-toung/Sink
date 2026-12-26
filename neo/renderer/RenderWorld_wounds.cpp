/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2016 Robert Beckebans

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
#include <cmath>

static ID_INLINE bool R_IsFiniteVec3( const idVec3& v )
{
	return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
}

/*
===================
WP-RR10 ( RR-D6 ): Sparse Per-Entity Ellipsoid Gore Cutout Pool
===================
*/
static void R_PackWoundEllipsoid( const renderWoundEllipsoid_t& src, idVec4& row0, idVec4& row1, idVec4& row2, idVec4& parms )
{
	if( !R_IsFiniteVec3( src.center ) || !R_IsFiniteVec3( src.radii )
			|| src.radii.x <= 1e-4f || src.radii.y <= 1e-4f || src.radii.z <= 1e-4f )
	{
		row0.Set( 0.0f, 0.0f, 0.0f, 1e6f );
		row1.Set( 0.0f, 0.0f, 0.0f, 0.0f );
		row2.Set( 0.0f, 0.0f, 0.0f, 0.0f );
		parms.Set( 0.0f, 0.0f, 0.0f, 0.06f );
		return;
	}

	idVec3 ax = src.axis[0];
	idVec3 ay = src.axis[1];
	idVec3 az = src.axis[2];
	if( !R_IsFiniteVec3( ax ) || !R_IsFiniteVec3( ay ) || !R_IsFiniteVec3( az )
			|| ax.LengthSqr() < 1e-6f || ay.LengthSqr() < 1e-6f || az.LengthSqr() < 1e-6f )
	{
		ax.Set( 1.0f, 0.0f, 0.0f );
		ay.Set( 0.0f, 1.0f, 0.0f );
		az.Set( 0.0f, 0.0f, 1.0f );
	}
	else
	{
		ax.Normalize();
		ay.Normalize();
		az.Normalize();
	}

	const idVec3 rx = ax * ( 1.0f / Max( src.radii.x, 1e-3f ) );
	const idVec3 ry = ay * ( 1.0f / Max( src.radii.y, 1e-3f ) );
	const idVec3 rz = az * ( 1.0f / Max( src.radii.z, 1e-3f ) );

	row0.Set( rx.x, rx.y, rx.z, -( rx * src.center ) );
	row1.Set( ry.x, ry.y, ry.z, -( ry * src.center ) );
	row2.Set( rz.x, rz.y, rz.z, -( rz * src.center ) );

	const float cullType = ( src.cullType != 0 ) ? 1.0f : 0.0f;
	const float biasDefault = ( src.cullType != 0 ) ? 0.55f : 0.98f;
	const float rawBias = ( std::isfinite( src.cutoutBias ) && src.cutoutBias > 0.0f ) ? src.cutoutBias : biasDefault;
	const float rawRim = std::isfinite( src.rimWidth ) ? src.rimWidth : 0.0f;
	const float rawRough = ( std::isfinite( src.bloodRoughness ) && src.bloodRoughness > 0.0f ) ? src.bloodRoughness : 0.06f;
	// Clamp ranges match wound_cutout.inc.hlsl (WoundEvalSingle):
	//   rimWidth >= 0.0 (capped at 0.75), cutoutBias in [0.02, 0.98], cullType in {0, 1}, bloodRoughness in [0.04, 1.0].
	const float cutoutBias = idMath::ClampFloat( 0.02f, 0.98f, rawBias );
	const float rimWidth = idMath::ClampFloat( 0.0f, 0.75f, rawRim );
	const float bloodRough = idMath::ClampFloat( 0.04f, 1.0f, rawRough );
	parms.Set( rimWidth, cutoutBias, cullType, bloodRough );
}

void idRenderWorldLocal::ResetEntityWounds()
{
	entityWounds.SetNum( 1 );
	entityWounds[0] = R_MakeInactiveWoundRecord();
	entityWoundSlot.Clear();
	freeEntityWoundSlots.Clear();
}

void idRenderWorldLocal::ClearEntityWoundSlot( qhandle_t entityHandle )
{
	if( entityHandle < 0 || entityHandle >= entityWoundSlot.Num() )
	{
		return;
	}
	const int16 slot = entityWoundSlot[entityHandle];
	if( slot > 0 && slot < entityWounds.Num() )
	{
		entityWounds[slot] = R_MakeInactiveWoundRecord();
		freeEntityWoundSlots.Append( ( uint16 )slot );
	}
	entityWoundSlot[entityHandle] = -1;
	if( entityHandle < entityDefs.Num() && entityDefs[entityHandle] != NULL )
	{
		entityDefs[entityHandle]->woundSlot = 0u;
	}
}

void idRenderWorldLocal::SetEntityWounds( qhandle_t entityHandle, const renderWoundDesc_t* desc )
{
	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		return;
	}
	idRenderEntityLocal* def = entityDefs[entityHandle];
	if( def == NULL )
	{
		return;
	}

	if( entityWounds.Num() == 0 )
	{
		ResetEntityWounds();
	}

	const bool wantActive = ( desc != NULL && desc->numEllipsoids > 0 );
	if( !wantActive )
	{
		const bool wasWounded = ( def->woundSlot != 0u );
		ClearEntityWoundSlot( entityHandle );
		if( wasWounded )
		{
			SyncEntityCullHot( def );
			R_ShadowCacheNotifyEntity( def, &def->parms, SC_UPDATE );
			def->lastModifiedFrameNum = tr.frameCount;
		}
		return;
	}

	gpuWoundRecord_t rec = R_MakeInactiveWoundRecord();
	if( desc->numEllipsoids >= 1 )
	{
		R_PackWoundEllipsoid( desc->ellipsoids[0], rec.e0Row0, rec.e0Row1, rec.e0Row2, rec.e0Parms );
	}
	if( desc->numEllipsoids >= 2 )
	{
		R_PackWoundEllipsoid( desc->ellipsoids[1], rec.e1Row0, rec.e1Row1, rec.e1Row2, rec.e1Parms );
	}
	if( rec.e0Parms.y <= 0.0f && rec.e1Parms.y <= 0.0f )
	{
		SetEntityWounds( entityHandle, NULL );
		return;
	}

	if( entityHandle >= entityWoundSlot.Num() )
	{
		entityWoundSlot.AssureSize( entityHandle + 1, ( int16 ) - 1 );
	}

	int16 slot = entityWoundSlot[entityHandle];
	if( slot <= 0 || slot >= entityWounds.Num() )
	{
		if( freeEntityWoundSlots.Num() > 0 )
		{
			slot = ( int16 )freeEntityWoundSlots[ freeEntityWoundSlots.Num() - 1 ];
			freeEntityWoundSlots.SetNum( freeEntityWoundSlots.Num() - 1 );
		}
		else
		{
			if( entityWounds.Num() >= 32767 )
			{
				common->Warning( "idRenderWorldLocal::SetEntityWounds: wound pool full (%d)", entityWounds.Num() );
				return;
			}
			slot = ( int16 )entityWounds.Append( rec );
		}
		entityWoundSlot[entityHandle] = slot;
	}

	entityWounds[slot] = rec;
	def->woundSlot = ( uint16 )slot;
	SyncEntityCullHot( def );
	R_ShadowCacheNotifyEntity( def, &def->parms, SC_UPDATE );
	def->lastModifiedFrameNum = tr.frameCount;
}

bool idRenderWorldLocal::HasEntityWounds( qhandle_t entityHandle ) const
{
	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		return false;
	}
	const idRenderEntityLocal* def = entityDefs[entityHandle];
	return ( def != NULL && def->woundSlot != 0u );
}

CONSOLE_COMMAND( testEntityWound, "WP-RR10: apply/clear a sample 2-ellipsoid gore cutout on an entity (usage: testEntityWound [clear | entityIndex])", NULL )
{
	idRenderWorldLocal* world = tr.primaryWorld;
	if( world == NULL )
	{
		common->Printf( "testEntityWound: no active world\n" );
		return;
	}

	if( args.Argc() > 1 && idStr::Icmp( args.Argv( 1 ), "clear" ) == 0 )
	{
		int cleared = 0;
		for( int i = 0; i < world->entityDefs.Num(); i++ )
		{
			if( world->entityDefs[i] != NULL && world->entityDefs[i]->woundSlot != 0u )
			{
				world->SetEntityWounds( i, NULL );
				cleared++;
			}
		}
		common->Printf( "testEntityWound: cleared %d wounded entity(s)\n", cleared );
		return;
	}

	int targetHandle = -1;
	if( args.Argc() > 1 )
	{
		const int req = atoi( args.Argv( 1 ) );
		if( req >= 0 && req < world->entityDefs.Num() && world->entityDefs[req] != NULL )
		{
			targetHandle = req;
		}
		else
		{
			common->Printf( "testEntityWound: invalid entity handle %d (0..%d)\n", req, world->entityDefs.Num() - 1 );
			return;
		}
	}
	else
	{
		int bestDynamic = -1;
		int bestProp = -1;
		int bestWorld = -1;
		float bestDynamicDist = 1e30f;
		float bestPropDist = 1e30f;
		const idVec3 eye = tr.primaryRenderView.vieworg;
		for( int i = 0; i < world->entityDefs.Num(); i++ )
		{
			const idRenderEntityLocal* def = world->entityDefs[i];
			if( def == NULL || def->parms.hModel == NULL || !def->parms.hModel->ModelHasDrawingSurfaces() )
			{
				continue;
			}
			// Prefer visible world-space entities over first-person viewmodels or suppressed player bodies
			if( def->parms.weaponDepthHack || def->parms.suppressSurfaceInViewID != 0 || def->parms.allowSurfaceInViewID != 0 )
			{
				continue;
			}
			const bool isStaticWorld = def->parms.hModel->IsStaticWorldModel();
			const bool isDynamic = ( def->parms.hModel->IsDynamicModel() != DM_STATIC || def->parms.joints != NULL );
			const float distSqr = ( def->globalReferenceBounds.GetCenter() - eye ).LengthSqr();
			if( isDynamic )
			{
				if( bestDynamic == -1 || distSqr < bestDynamicDist )
				{
					bestDynamic = i;
					bestDynamicDist = distSqr;
				}
			}
			else if( !isStaticWorld )
			{
				if( bestProp == -1 || distSqr < bestPropDist )
				{
					bestProp = i;
					bestPropDist = distSqr;
				}
			}
			else if( bestWorld == -1 )
			{
				bestWorld = i;
			}
		}
		targetHandle = ( bestDynamic != -1 ) ? bestDynamic : ( ( bestProp != -1 ) ? bestProp : bestWorld );
	}

	if( targetHandle < 0 )
	{
		common->Printf( "testEntityWound: no drawable entity found\n" );
		return;
	}

	const idRenderEntityLocal* def = world->entityDefs[targetHandle];
	const idBounds& lb = def->localReferenceBounds;
	const idVec3 center = lb.GetCenter();
	const idVec3 extent = ( lb[1] - lb[0] ) * 0.5f;
	const float baseR = idMath::ClampFloat( 6.0f, 36.0f, Max( Max( extent.x, extent.y ), extent.z ) * 0.42f );

	renderWoundDesc_t desc = {};
	desc.numEllipsoids = 2;

	// Ellipsoid 0: organic splatter cutout + wet crimson rim
	desc.ellipsoids[0].center = center + idVec3( 0.0f, 0.0f, extent.z * 0.15f );
	desc.ellipsoids[0].axis = mat3_identity;
	desc.ellipsoids[0].radii.Set( baseR, baseR * 0.85f, baseR * 0.95f );
	desc.ellipsoids[0].cutoutBias = 0.55f;
	desc.ellipsoids[0].rimWidth = 0.24f;
	desc.ellipsoids[0].bloodRoughness = 0.06f;
	desc.ellipsoids[0].cullType = 1;

	// Ellipsoid 1: clean spherical/ellipsoidal cutout + wet crimson rim
	desc.ellipsoids[1].center = center + idVec3( extent.x * 0.35f, extent.y * 0.20f, -extent.z * 0.20f );
	desc.ellipsoids[1].axis = mat3_identity;
	desc.ellipsoids[1].radii.Set( baseR * 0.55f, baseR * 0.55f, baseR * 0.55f );
	desc.ellipsoids[1].cutoutBias = 1.0f;
	desc.ellipsoids[1].rimWidth = 0.22f;
	desc.ellipsoids[1].bloodRoughness = 0.05f;
	desc.ellipsoids[1].cullType = 0;

	world->SetEntityWounds( targetHandle, &desc );
	common->Printf( "testEntityWound: applied 2-ellipsoid wound (slot %u) to entity %d (%s)\n",
					( unsigned )def->woundSlot, targetHandle, def->parms.hModel ? def->parms.hModel->Name() : "<null>" );
}
