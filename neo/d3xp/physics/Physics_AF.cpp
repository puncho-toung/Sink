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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "../Game_local.h"
#include "Physics_AF_local.h"
#include <cmath>

CLASS_DECLARATION( idPhysics_Base, idPhysics_AF )
END_CLASS

const float NO_MOVE_TIME					= 1.0f;
const float NO_MOVE_TRANSLATION_TOLERANCE	= 10.0f;
const float NO_MOVE_ROTATION_TOLERANCE		= 10.0f;
const float MIN_MOVE_TIME					= -1.0f;
const float MAX_MOVE_TIME					= -1.0f;
const float IMPULSE_THRESHOLD				= 500.0f;
const float SUSPEND_LINEAR_VELOCITY			= 10.0f;
const float SUSPEND_ANGULAR_VELOCITY		= 15.0f;
const float SUSPEND_LINEAR_ACCELERATION		= 20.0f;
const float SUSPEND_ANGULAR_ACCELERATION	= 30.0f;

idCVar af_ragdollRevamp( "af_ragdollRevamp", "1", CVAR_GAME | CVAR_BOOL, "enable revamped viscous joint damping, dt-normalized drag, and 5s ragdoll settle on idPhysics_AF" );
idCVar af_ragdollJointDamping( "af_ragdollJointDamping", "4.5", CVAR_GAME | CVAR_FLOAT, "viscous relative angular joint damping rate (1/s) for idPhysics_AF" );
idCVar af_ragdollSettleTime( "af_ragdollSettleTime", "5.0", CVAR_GAME | CVAR_FLOAT, "target settle duration in seconds for revamped idPhysics_AF ragdolls" );
idCVar af_ragdollMinActiveTime( "af_ragdollMinActiveTime", "1.5", CVAR_GAME | CVAR_FLOAT, "minimum active time in seconds before velocity-based rest on revamped idPhysics_AF" );

/*
================
DrawTraceModelSilhouette
================
*/
void DrawTraceModelSilhouette( const idVec3& projectionOrigin, const idClipModel* clipModel )
{
	int i, numSilEdges;
	int silEdges[MAX_TRACEMODEL_EDGES];
	idVec3 v1, v2;
	const idTraceModel* trm = clipModel->GetTraceModel();
	const idVec3& origin = clipModel->GetOrigin();
	const idMat3& axis = clipModel->GetAxis();

	numSilEdges = trm->GetProjectionSilhouetteEdges( ( projectionOrigin - origin ) * axis.Transpose(), silEdges );
	for( i = 0; i < numSilEdges; i++ )
	{
		v1 = trm->verts[ trm->edges[ abs( silEdges[i] ) ].v[ INT32_SIGNBITSET( silEdges[i] ) ] ];
		v2 = trm->verts[ trm->edges[ abs( silEdges[i] ) ].v[ INT32_SIGNBITNOTSET( silEdges[i] ) ] ];
		gameRenderWorld->DebugArrow( colorRed, origin + v1 * axis, origin + v2 * axis, 1 );
	}
}

/*
================
idPhysics_AF::DebugDraw
================
*/
void idPhysics_AF::DebugDraw()
{
	int i;
	idAFBody* body, *highlightBody = NULL, *constrainedBody1 = NULL, *constrainedBody2 = NULL;
	idAFConstraint* constraint;
	idVec3 center;
	idMat3 axis;

	if( af_highlightConstraint.GetString()[0] )
	{
		constraint = GetConstraint( af_highlightConstraint.GetString() );
		if( constraint )
		{
			constraint->GetCenter( center );
			axis = gameLocal.GetLocalPlayer()->viewAngles.ToMat3();
			gameRenderWorld->DebugCone( colorYellow, center, ( axis[2] - axis[1] ) * 4.0f, 0.0f, 1.0f, 0 );

			if( af_showConstrainedBodies.GetBool() )
			{
				cvarSystem->SetCVarString( "cm_drawColor", colorCyan.ToString( 0 ) );
				constrainedBody1 = constraint->body1;
				if( constrainedBody1 )
				{
					collisionModelManager->DrawModel( constrainedBody1->clipModel->Handle(), constrainedBody1->clipModel->GetOrigin(),
													  constrainedBody1->clipModel->GetAxis(), vec3_origin, 0.0f );
				}
				cvarSystem->SetCVarString( "cm_drawColor", colorBlue.ToString( 0 ) );
				constrainedBody2 = constraint->body2;
				if( constrainedBody2 )
				{
					collisionModelManager->DrawModel( constrainedBody2->clipModel->Handle(), constrainedBody2->clipModel->GetOrigin(),
													  constrainedBody2->clipModel->GetAxis(), vec3_origin, 0.0f );
				}
				cvarSystem->SetCVarString( "cm_drawColor", colorRed.ToString( 0 ) );
			}
		}
	}

	if( af_highlightBody.GetString()[0] )
	{
		highlightBody = GetBody( af_highlightBody.GetString() );
		if( highlightBody )
		{
			cvarSystem->SetCVarString( "cm_drawColor", colorYellow.ToString( 0 ) );
			collisionModelManager->DrawModel( highlightBody->clipModel->Handle(), highlightBody->clipModel->GetOrigin(),
											  highlightBody->clipModel->GetAxis(), vec3_origin, 0.0f );
			cvarSystem->SetCVarString( "cm_drawColor", colorRed.ToString( 0 ) );
		}
	}

	if( af_showBodies.GetBool() )
	{
		for( i = 0; i < bodies.Num(); i++ )
		{
			body = bodies[i];
			if( body == constrainedBody1 || body == constrainedBody2 )
			{
				continue;
			}
			if( body == highlightBody )
			{
				continue;
			}
			collisionModelManager->DrawModel( body->clipModel->Handle(), body->clipModel->GetOrigin(),
											  body->clipModel->GetAxis(), vec3_origin, 0.0f );
			//DrawTraceModelSilhouette( gameLocal.GetLocalPlayer()->GetEyePosition(), body->clipModel );
		}
	}

	if( af_showBodyNames.GetBool() )
	{
		for( i = 0; i < bodies.Num(); i++ )
		{
			body = bodies[i];
			gameRenderWorld->DrawText( body->GetName().c_str(), body->GetWorldOrigin(), 0.08f, colorCyan, gameLocal.GetLocalPlayer()->viewAngles.ToMat3(), 1 );
		}
	}

	if( af_showMass.GetBool() )
	{
		for( i = 0; i < bodies.Num(); i++ )
		{
			body = bodies[i];
			gameRenderWorld->DrawText( va( "\n%1.2f", 1.0f / body->GetInverseMass() ), body->GetWorldOrigin(), 0.08f, colorCyan, gameLocal.GetLocalPlayer()->viewAngles.ToMat3(), 1 );
		}
	}

	if( af_showTotalMass.GetBool() )
	{
		axis = gameLocal.GetLocalPlayer()->viewAngles.ToMat3();
		gameRenderWorld->DrawText( va( "\n%1.2f", totalMass ), bodies[0]->GetWorldOrigin() + axis[2] * 8.0f, 0.15f, colorCyan, axis, 1 );
	}

	if( af_showInertia.GetBool() )
	{
		for( i = 0; i < bodies.Num(); i++ )
		{
			body = bodies[i];
			idMat3& I = body->inertiaTensor;
			gameRenderWorld->DrawText( va( "\n\n\n( %.1f %.1f %.1f )\n( %.1f %.1f %.1f )\n( %.1f %.1f %.1f )",
										   I[0].x, I[0].y, I[0].z,
										   I[1].x, I[1].y, I[1].z,
										   I[2].x, I[2].y, I[2].z ),
									   body->GetWorldOrigin(), 0.05f, colorCyan, gameLocal.GetLocalPlayer()->viewAngles.ToMat3(), 1 );
		}
	}

	if( af_showVelocity.GetBool() )
	{
		for( i = 0; i < bodies.Num(); i++ )
		{
			DrawVelocity( bodies[i]->clipModel->GetId(), 0.1f, 4.0f );
		}
	}

	if( af_showConstraints.GetBool() )
	{
		for( i = 0; i < primaryConstraints.Num(); i++ )
		{
			constraint = primaryConstraints[i];
			constraint->DebugDraw();
		}
		if( !af_showPrimaryOnly.GetBool() )
		{
			for( i = 0; i < auxiliaryConstraints.Num(); i++ )
			{
				constraint = auxiliaryConstraints[i];
				constraint->DebugDraw();
			}
		}
	}

	if( af_showConstraintNames.GetBool() )
	{
		for( i = 0; i < primaryConstraints.Num(); i++ )
		{
			constraint = primaryConstraints[i];
			constraint->GetCenter( center );
			gameRenderWorld->DrawText( constraint->GetName().c_str(), center, 0.08f, colorCyan, gameLocal.GetLocalPlayer()->viewAngles.ToMat3(), 1 );
		}
		if( !af_showPrimaryOnly.GetBool() )
		{
			for( i = 0; i < auxiliaryConstraints.Num(); i++ )
			{
				constraint = auxiliaryConstraints[i];
				constraint->GetCenter( center );
				gameRenderWorld->DrawText( constraint->GetName().c_str(), center, 0.08f, colorCyan, gameLocal.GetLocalPlayer()->viewAngles.ToMat3(), 1 );
			}
		}
	}

	if( af_showTrees.GetBool() || ( af_showActive.GetBool() && current.atRest < 0 ) )
	{
		for( i = 0; i < trees.Num(); i++ )
		{
			trees[i]->DebugDraw( idStr::ColorForIndex( i + 3 ) );
		}
	}
}

/*
================
idPhysics_AF::idPhysics_AF
================
*/
idPhysics_AF::idPhysics_AF()
{
	trees.Clear();
	bodies.Clear();
	constraints.Clear();
	primaryConstraints.Clear();
	auxiliaryConstraints.Clear();
	frameConstraints.Clear();
	contacts.Clear();
	collisions.Clear();
	changedAF = true;
	masterBody = NULL;

	lcp = idLCP::AllocSymmetric();

	memset( &current, 0, sizeof( current ) );
	current.atRest = -1;
	current.calmTime = 0.0f;
	current.lastTimeStep = 0.0f;
	saved = current;

	linearFriction = 0.005f;
	angularFriction = 0.005f;
	contactFriction = 0.8f;
	bouncyness = 0.4f;
	totalMass = 0.0f;
	forceTotalMass = -1.0f;

	suspendVelocity.Set( SUSPEND_LINEAR_VELOCITY, SUSPEND_ANGULAR_VELOCITY );
	suspendAcceleration.Set( SUSPEND_LINEAR_ACCELERATION, SUSPEND_ANGULAR_ACCELERATION );
	noMoveTime = NO_MOVE_TIME;
	noMoveTranslation = NO_MOVE_TRANSLATION_TOLERANCE;
	noMoveRotation = NO_MOVE_ROTATION_TOLERANCE;
	minMoveTime = MIN_MOVE_TIME;
	maxMoveTime = MAX_MOVE_TIME;
	impulseThreshold = IMPULSE_THRESHOLD;

	timeScale = 1.0f;
	timeScaleRampStart = 0.0f;
	timeScaleRampEnd = 0.0f;

	jointFrictionScale = 0.0f;
	jointFrictionDent = 0.0f;
	jointFrictionDentStart = 0.0f;
	jointFrictionDentEnd = 0.0f;
	jointFrictionDentScale = 0.0f;

	contactFrictionScale = 0.0f;
	contactFrictionDent = 0.0f;
	contactFrictionDentStart = 0.0f;
	contactFrictionDentEnd = 0.0f;
	contactFrictionDentScale = 0.0f;

	enableCollision = true;
	selfCollision = true;
	comeToRest = true;
	linearTime = true;
	noImpact = false;
	worldConstraintsLocked = false;
	forcePushable = false;
	snapValid = false;
	snapAtRest = false;

#ifdef AF_TIMINGS
	af_lastTimerReset = 0;
#endif
}

/*
================
idPhysics_AF::~idPhysics_AF
================
*/
idPhysics_AF::~idPhysics_AF()
{
	int i;

	trees.DeleteContents( true );

	for( i = 0; i < bodies.Num(); i++ )
	{
		delete bodies[i];
	}

	for( i = 0; i < constraints.Num(); i++ )
	{
		delete constraints[i];
	}

	contactConstraints.SetNum( contactConstraints.NumAllocated() );
	for( i = 0; i < contactConstraints.Num(); i++ )
	{
		delete contactConstraints[i];
	}

	delete lcp;

	if( masterBody )
	{
		delete masterBody;
	}
}

/*
================
idPhysics_AF_SavePState
================
*/
void idPhysics_AF_SavePState( idSaveGame* saveFile, const AFPState_t& state )
{
	saveFile->WriteInt( state.atRest );
	saveFile->WriteFloat( state.noMoveTime );
	saveFile->WriteFloat( state.activateTime );
	saveFile->WriteFloat( state.calmTime );
	saveFile->WriteFloat( state.lastTimeStep );
	saveFile->WriteVec6( state.pushVelocity );
}

/*
================
idPhysics_AF_RestorePState
================
*/
void idPhysics_AF_RestorePState( idRestoreGame* saveFile, AFPState_t& state )
{
	saveFile->ReadInt( state.atRest );
	saveFile->ReadFloat( state.noMoveTime );
	saveFile->ReadFloat( state.activateTime );
	if( saveFile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_RAGDOLL )
	{
		saveFile->ReadFloat( state.calmTime );
	}
	else
	{
		state.calmTime = 0.0f;
	}
	saveFile->ReadFloat( state.lastTimeStep );
	saveFile->ReadVec6( state.pushVelocity );
}

/*
================
idPhysics_AF::Save
================
*/
void idPhysics_AF::Save( idSaveGame* saveFile ) const
{
	int i;

	// the articulated figure structure is handled by the owner

	idPhysics_AF_SavePState( saveFile, current );
	idPhysics_AF_SavePState( saveFile, saved );

	saveFile->WriteInt( bodies.Num() );
	for( i = 0; i < bodies.Num(); i++ )
	{
		bodies[i]->Save( saveFile );
	}
	if( masterBody )
	{
		saveFile->WriteBool( true );
		masterBody->Save( saveFile );
	}
	else
	{
		saveFile->WriteBool( false );
	}

	saveFile->WriteInt( constraints.Num() );
	for( i = 0; i < constraints.Num(); i++ )
	{
		constraints[i]->Save( saveFile );
	}

	saveFile->WriteBool( changedAF );

	saveFile->WriteFloat( linearFriction );
	saveFile->WriteFloat( angularFriction );
	saveFile->WriteFloat( contactFriction );
	saveFile->WriteFloat( bouncyness );
	saveFile->WriteFloat( totalMass );
	saveFile->WriteFloat( forceTotalMass );

	saveFile->WriteVec2( suspendVelocity );
	saveFile->WriteVec2( suspendAcceleration );
	saveFile->WriteFloat( noMoveTime );
	saveFile->WriteFloat( noMoveTranslation );
	saveFile->WriteFloat( noMoveRotation );
	saveFile->WriteFloat( minMoveTime );
	saveFile->WriteFloat( maxMoveTime );
	saveFile->WriteFloat( impulseThreshold );

	saveFile->WriteFloat( timeScale );
	saveFile->WriteFloat( timeScaleRampStart );
	saveFile->WriteFloat( timeScaleRampEnd );

	saveFile->WriteFloat( jointFrictionScale );
	saveFile->WriteFloat( jointFrictionDent );
	saveFile->WriteFloat( jointFrictionDentStart );
	saveFile->WriteFloat( jointFrictionDentEnd );
	saveFile->WriteFloat( jointFrictionDentScale );

	saveFile->WriteFloat( contactFrictionScale );
	saveFile->WriteFloat( contactFrictionDent );
	saveFile->WriteFloat( contactFrictionDentStart );
	saveFile->WriteFloat( contactFrictionDentEnd );
	saveFile->WriteFloat( contactFrictionDentScale );

	saveFile->WriteBool( enableCollision );
	saveFile->WriteBool( selfCollision );
	saveFile->WriteBool( comeToRest );
	saveFile->WriteBool( linearTime );
	saveFile->WriteBool( noImpact );
	saveFile->WriteBool( worldConstraintsLocked );
	saveFile->WriteBool( forcePushable );
}

/*
================
idPhysics_AF::Restore
================
*/
void idPhysics_AF::Restore( idRestoreGame* saveFile )
{
	int i, num;
	bool hasMaster;

	// the articulated figure structure should have already been restored

	idPhysics_AF_RestorePState( saveFile, current );
	idPhysics_AF_RestorePState( saveFile, saved );

	saveFile->ReadInt( num );
	assert( num == bodies.Num() );
	for( i = 0; i < bodies.Num(); i++ )
	{
		bodies[i]->Restore( saveFile );
	}
	saveFile->ReadBool( hasMaster );
	if( hasMaster )
	{
		masterBody = new( TAG_PHYSICS_AF ) idAFBody();
		masterBody->Restore( saveFile );
	}

	saveFile->ReadInt( num );
	assert( num == constraints.Num() );
	for( i = 0; i < constraints.Num(); i++ )
	{
		constraints[i]->Restore( saveFile );
	}

	saveFile->ReadBool( changedAF );

	saveFile->ReadFloat( linearFriction );
	saveFile->ReadFloat( angularFriction );
	saveFile->ReadFloat( contactFriction );
	saveFile->ReadFloat( bouncyness );
	saveFile->ReadFloat( totalMass );
	saveFile->ReadFloat( forceTotalMass );

	saveFile->ReadVec2( suspendVelocity );
	saveFile->ReadVec2( suspendAcceleration );
	saveFile->ReadFloat( noMoveTime );
	saveFile->ReadFloat( noMoveTranslation );
	saveFile->ReadFloat( noMoveRotation );
	saveFile->ReadFloat( minMoveTime );
	saveFile->ReadFloat( maxMoveTime );
	saveFile->ReadFloat( impulseThreshold );

	saveFile->ReadFloat( timeScale );
	saveFile->ReadFloat( timeScaleRampStart );
	saveFile->ReadFloat( timeScaleRampEnd );

	saveFile->ReadFloat( jointFrictionScale );
	saveFile->ReadFloat( jointFrictionDent );
	saveFile->ReadFloat( jointFrictionDentStart );
	saveFile->ReadFloat( jointFrictionDentEnd );
	saveFile->ReadFloat( jointFrictionDentScale );

	saveFile->ReadFloat( contactFrictionScale );
	saveFile->ReadFloat( contactFrictionDent );
	saveFile->ReadFloat( contactFrictionDentStart );
	saveFile->ReadFloat( contactFrictionDentEnd );
	saveFile->ReadFloat( contactFrictionDentScale );

	saveFile->ReadBool( enableCollision );
	saveFile->ReadBool( selfCollision );
	saveFile->ReadBool( comeToRest );
	saveFile->ReadBool( linearTime );
	saveFile->ReadBool( noImpact );
	saveFile->ReadBool( worldConstraintsLocked );
	saveFile->ReadBool( forcePushable );

	changedAF = true;

	UpdateClipModels();
}

/*
================
idPhysics_AF::IsClosedLoop
================
*/
bool idPhysics_AF::IsClosedLoop( const idAFBody* body1, const idAFBody* body2 ) const
{
	const idAFBody* b1, *b2;

	for( b1 = body1; b1->parent; b1 = b1->parent )
	{
	}
	for( b2 = body2; b2->parent; b2 = b2->parent )
	{
	}
	return ( b1 == b2 );
}

/*
================
idPhysics_AF::BuildTrees
================
*/
void idPhysics_AF::BuildTrees()
{
	int i;
	float scale;
	idAFBody* b;
	idAFConstraint* c;
	idAFTree* tree;

	primaryConstraints.Clear();
	auxiliaryConstraints.Clear();
	trees.DeleteContents( true );

	totalMass = 0.0f;
	for( i = 0; i < bodies.Num(); i++ )
	{
		b = bodies[i];
		b->parent = NULL;
		b->primaryConstraint = NULL;
		b->constraints.SetNum( 0 );
		b->children.Clear();
		b->tree = NULL;
		totalMass += b->mass;
	}

	if( forceTotalMass > 0.0f )
	{
		scale = forceTotalMass / totalMass;
		for( i = 0; i < bodies.Num(); i++ )
		{
			b = bodies[i];
			b->mass *= scale;
			b->invMass = 1.0f / b->mass;
			b->inertiaTensor *= scale;
			b->inverseInertiaTensor = b->inertiaTensor.Inverse();
		}
		totalMass = forceTotalMass;
	}

	if( af_useLinearTime.GetBool() )
	{

		for( i = 0; i < constraints.Num(); i++ )
		{
			c = constraints[i];

			c->body1->constraints.Append( c );
			if( c->body2 )
			{
				c->body2->constraints.Append( c );
			}

			// only bilateral constraints between two non-world bodies that do not
			// create loops can be used as primary constraints
			if( !c->body1->primaryConstraint && c->fl.allowPrimary && c->body2 != NULL && !IsClosedLoop( c->body1, c->body2 ) )
			{
				c->body1->primaryConstraint = c;
				c->body1->parent = c->body2;
				c->body2->children.Append( c->body1 );
				c->fl.isPrimary = true;
				c->firstIndex = 0;
				primaryConstraints.Append( c );
			}
			else
			{
				c->fl.isPrimary = false;
				auxiliaryConstraints.Append( c );
			}
		}

		// create trees for all parent bodies
		for( i = 0; i < bodies.Num(); i++ )
		{
			if( !bodies[i]->parent )
			{
				tree = new( TAG_PHYSICS_AF ) idAFTree();
				tree->sortedBodies.Clear();
				tree->sortedBodies.Append( bodies[i] );
				bodies[i]->tree = tree;
				trees.Append( tree );
			}
		}

		// add each child body to the appropriate tree
		for( i = 0; i < bodies.Num(); i++ )
		{
			if( bodies[i]->parent )
			{
				for( b = bodies[i]->parent; !b->tree; b = b->parent )
				{
				}
				b->tree->sortedBodies.Append( bodies[i] );
				bodies[i]->tree = b->tree;
			}
		}

		if( trees.Num() > 1 )
		{
			gameLocal.Warning( "Articulated figure has multiple separate tree structures for entity '%s' type '%s'.",
							   self->name.c_str(), self->GetType()->classname );
		}

		// sort bodies in each tree to make sure parents come first
		for( i = 0; i < trees.Num(); i++ )
		{
			trees[i]->SortBodies();
		}

	}
	else
	{

		// create a tree for each body
		for( i = 0; i < bodies.Num(); i++ )
		{
			tree = new( TAG_PHYSICS_AF ) idAFTree();
			tree->sortedBodies.Clear();
			tree->sortedBodies.Append( bodies[i] );
			bodies[i]->tree = tree;
			trees.Append( tree );
		}

		for( i = 0; i < constraints.Num(); i++ )
		{
			c = constraints[i];

			c->body1->constraints.Append( c );
			if( c->body2 )
			{
				c->body2->constraints.Append( c );
			}

			c->fl.isPrimary = false;
			auxiliaryConstraints.Append( c );
		}
	}
}

/*
================
idPhysics_AF::AddBody

  bodies get an id in the order they are added starting at zero
  as such the first body added will get id zero
================
*/
int idPhysics_AF::AddBody( idAFBody* body )
{
	int id = 0;

	if( body->clipModel == NULL )
	{
		gameLocal.Error( "idPhysics_AF::AddBody: body '%s' has no clip model.", body->name.c_str() );
		return 0;
	}

	if( bodies.Find( body ) )
	{
		gameLocal.Error( "idPhysics_AF::AddBody: body '%s' added twice.", body->name.c_str() );
	}

	if( GetBody( body->name ) )
	{
		gameLocal.Error( "idPhysics_AF::AddBody: a body with the name '%s' already exists.", body->name.c_str() );
	}

	id = bodies.Num();
	body->clipModel->SetId( id );
	if( body->linearFriction < 0.0f )
	{
		body->linearFriction = linearFriction;
		body->angularFriction = angularFriction;
		body->contactFriction = contactFriction;
	}
	if( body->bouncyness < 0.0f )
	{
		body->bouncyness = bouncyness;
	}
	if( !body->fl.clipMaskSet )
	{
		body->clipMask = clipMask;
	}

	bodies.Append( body );

	changedAF = true;

	return id;
}

/*
================
idPhysics_AF::AddConstraint
================
*/
void idPhysics_AF::AddConstraint( idAFConstraint* constraint )
{

	if( constraints.Find( constraint ) )
	{
		gameLocal.Error( "idPhysics_AF::AddConstraint: constraint '%s' added twice.", constraint->name.c_str() );
	}
	if( GetConstraint( constraint->name ) )
	{
		gameLocal.Error( "idPhysics_AF::AddConstraint: a constraint with the name '%s' already exists.", constraint->name.c_str() );
	}
	if( !constraint->body1 )
	{
		gameLocal.Error( "idPhysics_AF::AddConstraint: body1 == NULL on constraint '%s'.", constraint->name.c_str() );
	}
	if( !bodies.Find( constraint->body1 ) )
	{
		gameLocal.Error( "idPhysics_AF::AddConstraint: body1 of constraint '%s' is not part of the articulated figure.", constraint->name.c_str() );
	}
	if( constraint->body2 && !bodies.Find( constraint->body2 ) )
	{
		gameLocal.Error( "idPhysics_AF::AddConstraint: body2 of constraint '%s' is not part of the articulated figure.", constraint->name.c_str() );
	}
	if( constraint->body1 == constraint->body2 )
	{
		gameLocal.Error( "idPhysics_AF::AddConstraint: body1 and body2 of constraint '%s' are the same.", constraint->name.c_str() );
	}

	constraints.Append( constraint );
	constraint->physics = this;

	changedAF = true;
}

/*
================
idPhysics_AF::AddFrameConstraint
================
*/
void idPhysics_AF::AddFrameConstraint( idAFConstraint* constraint )
{
	frameConstraints.Append( constraint );
	constraint->physics = this;
}

/*
================
idPhysics_AF::ForceBodyId
================
*/
void idPhysics_AF::ForceBodyId( idAFBody* body, int newId )
{
	int id;

	id = bodies.FindIndex( body );
	if( id == -1 )
	{
		gameLocal.Error( "ForceBodyId: body '%s' is not part of the articulated figure.\n", body->name.c_str() );
	}
	if( id != newId )
	{
		idAFBody* b = bodies[newId];
		bodies[newId] = bodies[id];
		bodies[id] = b;
		changedAF = true;
	}
}

/*
================
idPhysics_AF::GetBodyId
================
*/
int idPhysics_AF::GetBodyId( idAFBody* body ) const
{
	int id;

	id = bodies.FindIndex( body );
	if( id == -1 && body )
	{
		gameLocal.Error( "GetBodyId: body '%s' is not part of the articulated figure.\n", body->name.c_str() );
	}
	return id;
}

/*
================
idPhysics_AF::GetBodyId
================
*/
int idPhysics_AF::GetBodyId( const char* bodyName ) const
{
	int i;

	for( i = 0; i < bodies.Num(); i++ )
	{
		if( !bodies[i]->name.Icmp( bodyName ) )
		{
			return i;
		}
	}
	gameLocal.Error( "GetBodyId: no body with the name '%s' is not part of the articulated figure.\n", bodyName );
	return 0;
}

/*
================
idPhysics_AF::GetConstraintId
================
*/
int idPhysics_AF::GetConstraintId( idAFConstraint* constraint ) const
{
	int id;

	id = constraints.FindIndex( constraint );
	if( id == -1 && constraint )
	{
		gameLocal.Error( "GetConstraintId: constraint '%s' is not part of the articulated figure.\n", constraint->name.c_str() );
	}
	return id;
}

/*
================
idPhysics_AF::GetConstraintId
================
*/
int idPhysics_AF::GetConstraintId( const char* constraintName ) const
{
	int i;

	for( i = 0; i < constraints.Num(); i++ )
	{
		if( constraints[i]->name.Icmp( constraintName ) == 0 )
		{
			return i;
		}
	}
	gameLocal.Error( "GetConstraintId: no constraint with the name '%s' is not part of the articulated figure.\n", constraintName );
	return 0;
}

/*
================
idPhysics_AF::GetNumBodies
================
*/
int idPhysics_AF::GetNumBodies() const
{
	return bodies.Num();
}

/*
================
idPhysics_AF::GetNumConstraints
================
*/
int idPhysics_AF::GetNumConstraints() const
{
	return constraints.Num();
}

/*
================
idPhysics_AF::GetBody
================
*/
idAFBody* idPhysics_AF::GetBody( const char* bodyName ) const
{
	int i;

	for( i = 0; i < bodies.Num(); i++ )
	{
		if( !bodies[i]->name.Icmp( bodyName ) )
		{
			return bodies[i];
		}
	}

	return NULL;
}

/*
================
idPhysics_AF::GetBody
================
*/
idAFBody* idPhysics_AF::GetBody( const int id ) const
{
	if( id < 0 || id >= bodies.Num() )
	{
		gameLocal.Error( "GetBody: no body with id %d exists\n", id );
		return NULL;
	}
	return bodies[id];
}

/*
================
idPhysics_AF::GetConstraint
================
*/
idAFConstraint* idPhysics_AF::GetConstraint( const char* constraintName ) const
{
	int i;

	for( i = 0; i < constraints.Num(); i++ )
	{
		if( constraints[i]->name.Icmp( constraintName ) == 0 )
		{
			return constraints[i];
		}
	}

	return NULL;
}

/*
================
idPhysics_AF::GetConstraint
================
*/
idAFConstraint* idPhysics_AF::GetConstraint( const int id ) const
{
	if( id < 0 || id >= constraints.Num() )
	{
		gameLocal.Error( "GetConstraint: no constraint with id %d exists\n", id );
		return NULL;
	}
	return constraints[id];
}

/*
================
idPhysics_AF::DeleteBody
================
*/
void idPhysics_AF::DeleteBody( const char* bodyName )
{
	int i;

	// find the body with the given name
	for( i = 0; i < bodies.Num(); i++ )
	{
		if( !bodies[i]->name.Icmp( bodyName ) )
		{
			break;
		}
	}

	if( i >= bodies.Num() )
	{
		gameLocal.Warning( "DeleteBody: no body found in the articulated figure with the name '%s' for entity '%s' type '%s'.",
						   bodyName, self->name.c_str(), self->GetType()->classname );
		return;
	}

	DeleteBody( i );
}

/*
================
idPhysics_AF::DeleteBody
================
*/
void idPhysics_AF::DeleteBody( const int id )
{
	int j;

	if( id < 0 || id > bodies.Num() )
	{
		gameLocal.Error( "DeleteBody: no body with id %d.", id );
		return;
	}

	// remove any constraints attached to this body
	for( j = 0; j < constraints.Num(); j++ )
	{
		if( constraints[j]->body1 == bodies[id] || constraints[j]->body2 == bodies[id] )
		{
			delete constraints[j];
			constraints.RemoveIndex( j );
			j--;
		}
	}

	// remove the body
	delete bodies[id];
	bodies.RemoveIndex( id );

	// set new body ids
	for( j = 0; j < bodies.Num(); j++ )
	{
		bodies[j]->clipModel->SetId( j );
	}

	changedAF = true;
}

/*
================
idPhysics_AF::DeleteConstraint
================
*/
void idPhysics_AF::DeleteConstraint( const char* constraintName )
{
	int i;

	// find the constraint with the given name
	for( i = 0; i < constraints.Num(); i++ )
	{
		if( !constraints[i]->name.Icmp( constraintName ) )
		{
			break;
		}
	}

	if( i >= constraints.Num() )
	{
		gameLocal.Warning( "DeleteConstraint: no constriant found in the articulated figure with the name '%s' for entity '%s' type '%s'.",
						   constraintName, self->name.c_str(), self->GetType()->classname );
		return;
	}

	DeleteConstraint( i );
}

/*
================
idPhysics_AF::DeleteConstraint
================
*/
void idPhysics_AF::DeleteConstraint( const int id )
{

	if( id < 0 || id >= constraints.Num() )
	{
		gameLocal.Error( "DeleteConstraint: no constraint with id %d.", id );
		return;
	}

	// remove the constraint
	delete constraints[id];
	constraints.RemoveIndex( id );

	changedAF = true;
}

/*
================
idPhysics_AF::GetBodyContactConstraints
================
*/
int idPhysics_AF::GetBodyContactConstraints( const int id, idAFConstraint_Contact* contacts[], int maxContacts ) const
{
	int i, numContacts;
	idAFBody* body;
	idAFConstraint_Contact* contact;

	if( id < 0 || id >= bodies.Num() || maxContacts <= 0 )
	{
		return 0;
	}

	numContacts = 0;
	body = bodies[id];
	for( i = 0; i < contactConstraints.Num(); i++ )
	{
		contact = contactConstraints[i];
		if( contact->body1 == body || contact->body2 == body )
		{
			contacts[numContacts++] = contact;
			if( numContacts >= maxContacts )
			{
				return numContacts;
			}
		}
	}
	return numContacts;
}

/*
================
idPhysics_AF::SetDefaultFriction
================
*/
void idPhysics_AF::SetDefaultFriction( float linear, float angular, float contact )
{
	if(	linear < 0.0f || linear > 1.0f ||
			angular < 0.0f || angular > 1.0f ||
			contact < 0.0f || contact > 1.0f )
	{
		return;
	}
	linearFriction = linear;
	angularFriction = angular;
	contactFriction = contact;
}

/*
================
idPhysics_AF::GetImpactInfo
================
*/
void idPhysics_AF::GetImpactInfo( const int id, const idVec3& point, impactInfo_t* info ) const
{
	if( id < 0 || id >= bodies.Num() )
	{
		memset( info, 0, sizeof( *info ) );
		return;
	}
	info->invMass = 1.0f / bodies[id]->mass;
	info->invInertiaTensor = bodies[id]->current->worldAxis.Transpose() * bodies[id]->inverseInertiaTensor * bodies[id]->current->worldAxis;
	info->position = point - bodies[id]->current->worldOrigin;
	info->velocity = bodies[id]->current->spatialVelocity.SubVec3( 0 ) + bodies[id]->current->spatialVelocity.SubVec3( 1 ).Cross( info->position );
}

/*
================
idPhysics_AF::ApplyImpulse
================
*/
void idPhysics_AF::ApplyImpulse( const int id, const idVec3& point, const idVec3& impulse )
{
	if( id < 0 || id >= bodies.Num() )
	{
		return;
	}
	if( noImpact || impulse.LengthSqr() < Square( impulseThreshold ) )
	{
		return;
	}
	const float maxImpulse =  100000.0f;
	const float maxRotation = 100000.0f;
	idMat3 invWorldInertiaTensor = bodies[id]->current->worldAxis.Transpose() * bodies[id]->inverseInertiaTensor * bodies[id]->current->worldAxis;
	bodies[id]->current->spatialVelocity.SubVec3( 0 ) += bodies[id]->invMass * impulse.Truncate( maxImpulse );
	bodies[id]->current->spatialVelocity.SubVec3( 1 ) += invWorldInertiaTensor * ( point - bodies[id]->current->worldOrigin ).Cross( impulse ).Truncate( maxRotation );
	Activate();
}

/*
================
idPhysics_AF::EnsureTreesBuilt
================
*/
void idPhysics_AF::EnsureTreesBuilt()
{
	if( changedAF || ( linearTime != af_useLinearTime.GetBool() ) )
	{
		BuildTrees();
		changedAF = false;
		linearTime = af_useLinearTime.GetBool();
	}
}

/*
================
idPhysics_AF::ApplyDistributedWeaponImpulse
================
*/
void idPhysics_AF::ApplyDistributedWeaponImpulse( const int hitBodyId, const idVec3& point, const idVec3& dir, const float mag, const float spread, const float maxBodyDeltaV, const float maxBodyDeltaW )
{
	auto isFiniteVec3 = []( const idVec3& v ) -> bool
	{
		return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
	};
	if( noImpact || bodies.Num() <= 0 || !isFiniteVec3( point ) || !isFiniteVec3( dir ) || !std::isfinite( mag ) || mag <= 1.0e-5f )
	{
		return;
	}
	idVec3 unitDir = dir;
	const float unitLen = unitDir.Normalize();
	if( !std::isfinite( unitLen ) || unitLen <= 1.0e-5f )
	{
		return;
	}

	// Ensure trees and forceTotalMass-scaled body masses/inertias are built before reading mass/inertia (fixes freshly-started ragdolls).
	EnsureTreesBuilt();

	float movableMass = 0.0f;
	for( int i = 0; i < bodies.Num(); i++ )
	{
		const idAFBody* b = bodies[i];
		if( b != NULL && b != masterBody && b->invMass > 0.0f && std::isfinite( b->mass ) && b->mass > 0.0f )
		{
			movableMass += b->mass;
		}
	}
	if( !std::isfinite( movableMass ) || movableMass <= 1.0e-5f )
	{
		return;
	}

	const float s = idMath::ClampFloat( 0.0f, 1.0f, std::isfinite( spread ) ? spread : 0.5f );
	const bool hasLinCap = std::isfinite( maxBodyDeltaV ) && maxBodyDeltaV > 0.0f;
	const bool hasAngCap = std::isfinite( maxBodyDeltaW ) && maxBodyDeltaW > 0.0f;
	const float totalMag = hasLinCap ? Min( mag, maxBodyDeltaV * movableMass ) : mag;
	const float wholeSpeed = ( totalMag * s ) / movableMass;
	const float localMag = totalMag * ( 1.0f - s );

	const float maxImpulse = 100000.0f;
	const float maxRotation = 100000.0f;
	bool appliedAny = false;

	if( std::isfinite( wholeSpeed ) && wholeSpeed > 1.0e-5f )
	{
		for( int i = 0; i < bodies.Num(); i++ )
		{
			idAFBody* body = bodies[i];
			if( body == NULL || body == masterBody || body->invMass <= 0.0f )
			{
				continue;
			}
			float addSpeed = wholeSpeed;
			if( hasLinCap )
			{
				const idVec3 curVel = body->current->spatialVelocity.SubVec3( 0 );
				const float curProj = isFiniteVec3( curVel ) ? Max( 0.0f, curVel * unitDir ) : 0.0f;
				const float headroom = Max( 0.0f, maxBodyDeltaV - curProj );
				addSpeed = Min( addSpeed, headroom );
			}
			if( std::isfinite( addSpeed ) && addSpeed > 1.0e-5f )
			{
				body->current->spatialVelocity.SubVec3( 0 ) += unitDir * addSpeed;
				appliedAny = true;
			}
		}
	}

	if( std::isfinite( localMag ) && localMag > 1.0e-5f )
	{
		const int bodyIdx = ( hitBodyId >= 0 && hitBodyId < bodies.Num() ) ? hitBodyId : 0;
		idAFBody* body = bodies[bodyIdx];
		if( body != NULL && body != masterBody && body->invMass > 0.0f )
		{
			const float bodyMass = 1.0f / body->invMass;
			float clampedMag = localMag;
			if( hasLinCap )
			{
				const idVec3 curVel = body->current->spatialVelocity.SubVec3( 0 );
				const float curProj = isFiniteVec3( curVel ) ? Max( 0.0f, curVel * unitDir ) : 0.0f;
				const float remainingDeltaV = Max( 0.0f, maxBodyDeltaV - curProj );
				clampedMag = Min( clampedMag, remainingDeltaV * bodyMass );
			}
			if( std::isfinite( clampedMag ) && clampedMag > 1.0e-5f )
			{
				const idVec3 clampedLocal = unitDir * clampedMag;
				const idMat3 invWorldInertiaTensor = body->current->worldAxis.Transpose() * body->inverseInertiaTensor * body->current->worldAxis;
				idVec3 torque = ( point - body->current->worldOrigin ).Cross( clampedLocal );
				if( hasAngCap )
				{
					const idVec3 deltaW = invWorldInertiaTensor * torque;
					const float angSpeed = deltaW.Length();
					if( std::isfinite( angSpeed ) && angSpeed > 1.0e-5f )
					{
						const idVec3 angDir = deltaW * ( 1.0f / angSpeed );
						const idVec3 curAngVel = body->current->spatialVelocity.SubVec3( 1 );
						const float curAngProj = isFiniteVec3( curAngVel ) ? Max( 0.0f, curAngVel * angDir ) : 0.0f;
						const float angHeadroom = Max( 0.0f, maxBodyDeltaW - curAngProj );
						if( angSpeed > angHeadroom )
						{
							torque *= ( angHeadroom / angSpeed );
						}
					}
					else if( !std::isfinite( angSpeed ) || !isFiniteVec3( torque ) )
					{
						torque.Zero();
					}
				}
				if( !isFiniteVec3( torque ) || !std::isfinite( torque.Length() ) )
				{
					torque.Zero();
				}
				body->current->spatialVelocity.SubVec3( 0 ) += body->invMass * clampedLocal.Truncate( maxImpulse );
				body->current->spatialVelocity.SubVec3( 1 ) += invWorldInertiaTensor * torque.Truncate( maxRotation );
				appliedAny = true;
			}
		}
	}

	if( appliedAny )
	{
		Activate();
	}
}

/*
================
idPhysics_AF::AddForce
================
*/
void idPhysics_AF::AddForce( const int id, const idVec3& point, const idVec3& force )
{
	if( noImpact )
	{
		return;
	}
	if( id < 0 || id >= bodies.Num() )
	{
		return;
	}
	bodies[id]->current->externalForce.SubVec3( 0 ) += force;
	bodies[id]->current->externalForce.SubVec3( 1 ) += ( point - bodies[id]->current->worldOrigin ).Cross( force );
	Activate();
}

/*
================
idPhysics_AF::IsAtRest
================
*/
bool idPhysics_AF::IsAtRest() const
{
	return current.atRest >= 0;
}

/*
================
idPhysics_AF::GetRestStartTime
================
*/
int idPhysics_AF::GetRestStartTime() const
{
	return current.atRest;
}

/*
================
idPhysics_AF::IsPushable
================
*/
bool idPhysics_AF::IsPushable() const
{
	return ( !noImpact && ( masterBody == NULL || forcePushable ) );
}

/*
================
idPhysics_AF::SaveState
================
*/
void idPhysics_AF::SaveState()
{
	int i;

	saved = current;

	for( i = 0; i < bodies.Num(); i++ )
	{
		memcpy( &bodies[i]->saved, bodies[i]->current, sizeof( AFBodyPState_t ) );
	}
}

/*
================
idPhysics_AF::RestoreState
================
*/
void idPhysics_AF::RestoreState()
{
	int i;

	current = saved;

	for( i = 0; i < bodies.Num(); i++ )
	{
		*( bodies[i]->current ) = bodies[i]->saved;
	}

	EvaluateContacts();
}

/*
================
idPhysics_AF::SetOrigin
================
*/
void idPhysics_AF::SetOrigin( const idVec3& newOrigin, int id )
{
	current.noMoveTime = 0.0f;
	current.calmTime = 0.0f;
	if( masterBody )
	{
		Translate( masterBody->current->worldOrigin + masterBody->current->worldAxis * newOrigin - bodies[0]->current->worldOrigin );
	}
	else
	{
		Translate( newOrigin - bodies[0]->current->worldOrigin );
	}
}

/*
================
idPhysics_AF::SetAxis
================
*/
void idPhysics_AF::SetAxis( const idMat3& newAxis, int id )
{
	idMat3 axis;
	idRotation rotation;

	current.noMoveTime = 0.0f;
	current.calmTime = 0.0f;
	if( masterBody )
	{
		axis = bodies[0]->current->worldAxis.Transpose() * ( newAxis * masterBody->current->worldAxis );
	}
	else
	{
		axis = bodies[0]->current->worldAxis.Transpose() * newAxis;
	}
	rotation = axis.ToRotation();
	rotation.SetOrigin( bodies[0]->current->worldOrigin );

	Rotate( rotation );
}

/*
================
idPhysics_AF::Translate
================
*/
void idPhysics_AF::Translate( const idVec3& translation, int id )
{
	int i;
	idAFBody* body;

	if( !worldConstraintsLocked )
	{
		// translate constraints attached to the world
		for( i = 0; i < constraints.Num(); i++ )
		{
			constraints[i]->Translate( translation );
		}
	}

	// translate all the bodies
	for( i = 0; i < bodies.Num(); i++ )
	{

		body = bodies[i];
		body->current->worldOrigin += translation;
	}

	current.noMoveTime = 0.0f;
	current.calmTime = 0.0f;
	Activate();

	UpdateClipModels();
}

/*
================
idPhysics_AF::Rotate
================
*/
void idPhysics_AF::Rotate( const idRotation& rotation, int id )
{
	int i;
	idAFBody* body;

	if( !worldConstraintsLocked )
	{
		// rotate constraints attached to the world
		for( i = 0; i < constraints.Num(); i++ )
		{
			constraints[i]->Rotate( rotation );
		}
	}

	// rotate all the bodies
	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		body->current->worldOrigin *= rotation;
		body->current->worldAxis *= rotation.ToMat3();
	}

	current.noMoveTime = 0.0f;
	current.calmTime = 0.0f;
	Activate();

	UpdateClipModels();
}

/*
================
idPhysics_AF::GetOrigin
================
*/
const idVec3& idPhysics_AF::GetOrigin( int id ) const
{
	if( id < 0 || id >= bodies.Num() )
	{
		return vec3_origin;
	}
	else
	{
		return bodies[id]->current->worldOrigin;
	}
}

/*
================
idPhysics_AF::GetAxis
================
*/
const idMat3& idPhysics_AF::GetAxis( int id ) const
{
	if( id < 0 || id >= bodies.Num() )
	{
		return mat3_identity;
	}
	else
	{
		return bodies[id]->current->worldAxis;
	}
}

/*
================
idPhysics_AF::SetLinearVelocity
================
*/
void idPhysics_AF::SetLinearVelocity( const idVec3& newLinearVelocity, int id )
{
	if( id < 0 || id >= bodies.Num() )
	{
		return;
	}
	bodies[id]->current->spatialVelocity.SubVec3( 0 ) = newLinearVelocity;
	Activate();
}

/*
================
idPhysics_AF::SetAngularVelocity
================
*/
void idPhysics_AF::SetAngularVelocity( const idVec3& newAngularVelocity, int id )
{
	if( id < 0 || id >= bodies.Num() )
	{
		return;
	}
	bodies[id]->current->spatialVelocity.SubVec3( 1 ) = newAngularVelocity;
	Activate();
}

/*
================
idPhysics_AF::GetLinearVelocity
================
*/
const idVec3& idPhysics_AF::GetLinearVelocity( int id ) const
{
	if( id < 0 || id >= bodies.Num() )
	{
		return vec3_origin;
	}
	else
	{
		return bodies[id]->current->spatialVelocity.SubVec3( 0 );
	}
}

/*
================
idPhysics_AF::GetAngularVelocity
================
*/
const idVec3& idPhysics_AF::GetAngularVelocity( int id ) const
{
	if( id < 0 || id >= bodies.Num() )
	{
		return vec3_origin;
	}
	else
	{
		return bodies[id]->current->spatialVelocity.SubVec3( 1 );
	}
}

/*
================
idPhysics_AF::ClipTranslation
================
*/
void idPhysics_AF::ClipTranslation( trace_t& results, const idVec3& translation, const idClipModel* model ) const
{
	int i;
	idAFBody* body;
	trace_t bodyResults;

	results.fraction = 1.0f;

	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		if( body->clipModel->IsTraceModel() )
		{
			if( model )
			{
				gameLocal.clip.TranslationModel( bodyResults, body->current->worldOrigin, body->current->worldOrigin + translation,
												 body->clipModel, body->current->worldAxis, body->clipMask,
												 model->Handle(), model->GetOrigin(), model->GetAxis() );
			}
			else
			{
				gameLocal.clip.Translation( bodyResults, body->current->worldOrigin, body->current->worldOrigin + translation,
											body->clipModel, body->current->worldAxis, body->clipMask, self );
			}
			if( bodyResults.fraction < results.fraction )
			{
				results = bodyResults;
			}
		}
	}

	results.endpos = bodies[0]->current->worldOrigin + results.fraction * translation;
	results.endAxis = bodies[0]->current->worldAxis;
}

/*
================
idPhysics_AF::ClipRotation
================
*/
void idPhysics_AF::ClipRotation( trace_t& results, const idRotation& rotation, const idClipModel* model ) const
{
	int i;
	idAFBody* body;
	trace_t bodyResults;
	idRotation partialRotation;

	results.fraction = 1.0f;

	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		if( body->clipModel->IsTraceModel() )
		{
			if( model )
			{
				gameLocal.clip.RotationModel( bodyResults, body->current->worldOrigin, rotation,
											  body->clipModel, body->current->worldAxis, body->clipMask,
											  model->Handle(), model->GetOrigin(), model->GetAxis() );
			}
			else
			{
				gameLocal.clip.Rotation( bodyResults, body->current->worldOrigin, rotation,
										 body->clipModel, body->current->worldAxis, body->clipMask, self );
			}
			if( bodyResults.fraction < results.fraction )
			{
				results = bodyResults;
			}
		}
	}

	partialRotation = rotation * results.fraction;
	results.endpos = bodies[0]->current->worldOrigin * partialRotation;
	results.endAxis = bodies[0]->current->worldAxis * partialRotation.ToMat3();
}

/*
================
idPhysics_AF::ClipContents
================
*/
int idPhysics_AF::ClipContents( const idClipModel* model ) const
{
	int i, contents;
	idAFBody* body;

	contents = 0;

	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		if( body->clipModel->IsTraceModel() )
		{
			if( model )
			{
				contents |= gameLocal.clip.ContentsModel( body->current->worldOrigin,
							body->clipModel, body->current->worldAxis, -1,
							model->Handle(), model->GetOrigin(), model->GetAxis() );
			}
			else
			{
				contents |= gameLocal.clip.Contents( body->current->worldOrigin,
													 body->clipModel, body->current->worldAxis, -1, NULL );
			}
		}
	}

	return contents;
}

/*
================
idPhysics_AF::DisableClip
================
*/
void idPhysics_AF::DisableClip()
{
	int i;

	for( i = 0; i < bodies.Num(); i++ )
	{
		bodies[i]->clipModel->Disable();
	}
}

/*
================
idPhysics_AF::EnableClip
================
*/
void idPhysics_AF::EnableClip()
{
	int i;

	for( i = 0; i < bodies.Num(); i++ )
	{
		bodies[i]->clipModel->Enable();
	}
}

/*
================
idPhysics_AF::UnlinkClip
================
*/
void idPhysics_AF::UnlinkClip()
{
	int i;

	for( i = 0; i < bodies.Num(); i++ )
	{
		bodies[i]->clipModel->Unlink();
	}
}

/*
================
idPhysics_AF::LinkClip
================
*/
void idPhysics_AF::LinkClip()
{
	UpdateClipModels();
}

/*
================
idPhysics_AF::SetPushed
================
*/
void idPhysics_AF::SetPushed( int deltaTime )
{
	idAFBody* body;
	idRotation rotation;

	if( bodies.Num() )
	{
		body = bodies[0];
		rotation = ( body->saved.worldAxis.Transpose() * body->current->worldAxis ).ToRotation();

		// velocity with which the af is pushed
		current.pushVelocity.SubVec3( 0 ) += ( body->current->worldOrigin - body->saved.worldOrigin ) / ( deltaTime * idMath::M_MS2SEC );
		current.pushVelocity.SubVec3( 1 ) += rotation.GetVec() * -DEG2RAD( rotation.GetAngle() ) / ( deltaTime * idMath::M_MS2SEC );
	}
}

/*
================
idPhysics_AF::GetPushedLinearVelocity
================
*/
const idVec3& idPhysics_AF::GetPushedLinearVelocity( const int id ) const
{
	return current.pushVelocity.SubVec3( 0 );
}

/*
================
idPhysics_AF::GetPushedAngularVelocity
================
*/
const idVec3& idPhysics_AF::GetPushedAngularVelocity( const int id ) const
{
	return current.pushVelocity.SubVec3( 1 );
}

/*
================
idPhysics_AF::SetMaster

   the binding is orientated based on the constraints being used
================
*/
void idPhysics_AF::SetMaster( idEntity* master, const bool orientated )
{
	int i;
	idVec3 masterOrigin;
	idMat3 masterAxis;
	idRotation rotation;

	if( master )
	{
		self->GetMasterPosition( masterOrigin, masterAxis );
		if( !masterBody )
		{
			masterBody = new( TAG_PHYSICS_AF ) idAFBody();
			// translate and rotate all the constraints with body2 == NULL from world space to master space
			rotation = masterAxis.Transpose().ToRotation();
			for( i = 0; i < constraints.Num(); i++ )
			{
				if( constraints[i]->GetBody2() == NULL )
				{
					constraints[i]->Translate( -masterOrigin );
					constraints[i]->Rotate( rotation );
				}
			}
			Activate();
		}
		masterBody->current->worldOrigin = masterOrigin;
		masterBody->current->worldAxis = masterAxis;
	}
	else
	{
		if( masterBody )
		{
			// translate and rotate all the constraints with body2 == NULL from master space to world space
			rotation = masterBody->current->worldAxis.ToRotation();
			for( i = 0; i < constraints.Num(); i++ )
			{
				if( constraints[i]->GetBody2() == NULL )
				{
					constraints[i]->Rotate( rotation );
					constraints[i]->Translate( masterBody->current->worldOrigin );
				}
			}
			delete masterBody;
			masterBody = NULL;
			Activate();
		}
	}
}


static_assert( 128 + 9 + 144 + ( idPhysics_AF::AF_SNAP_MAX_BODIES - 1 ) * 96 <= MAX_ENTITY_STATE_SIZE * 8,
			   "32-body compact AF snapshot must fit inside MAX_ENTITY_STATE_SIZE" );

/*
================
idPhysics_AF::ResetSnapshotInterpolation
================
*/
void idPhysics_AF::ResetSnapshotInterpolation()
{
	snapPrevOrigins.SetNum( 0 );
	snapPrevQuats.SetNum( 0 );
	snapNextOrigins.SetNum( 0 );
	snapNextQuats.SetNum( 0 );
	snapValid = false;
	snapAtRest = false;
}

/*
================
idPhysics_AF::Interpolate
================
*/
bool idPhysics_AF::Interpolate( const float fraction )
{
	if( !snapValid || bodies.Num() <= 0 )
	{
		return false;
	}
	const int count = Min( bodies.Num(), Min( snapPrevOrigins.Num(), snapNextOrigins.Num() ) );
	if( count <= 0 )
	{
		return false;
	}

	const float f = idMath::ClampFloat( 0.0f, 1.0f, fraction );
	const bool useLatest = snapAtRest || ( self != NULL && self->GetInterpolationBehavior() == idEntity::USE_LATEST_SNAP_ONLY );
	bool changed = false;

	for( int i = 0; i < count; ++i )
	{
		idAFBody* body = bodies[i];
		if( body == NULL )
		{
			continue;
		}
		idVec3 targetOrigin;
		idMat3 targetAxis;
		if( useLatest )
		{
			targetOrigin = snapNextOrigins[i];
			targetAxis = snapNextQuats[i].ToMat3();
		}
		else
		{
			targetOrigin = Lerp( snapPrevOrigins[i], snapNextOrigins[i], f );
			idQuat q;
			q.Slerp( snapPrevQuats[i], snapNextQuats[i], f );
			q.Normalize();
			targetAxis = q.ToMat3();
		}

		if( !body->current->worldOrigin.Compare( targetOrigin, 1.0e-4f ) ||
			!body->current->worldAxis.Compare( targetAxis, 1.0e-4f ) )
		{
			body->current->worldOrigin = targetOrigin;
			body->current->worldAxis = targetAxis;
			if( body->clipModel != NULL )
			{
				body->clipModel->SetPosition( targetOrigin, targetAxis );
			}
			changed = true;
		}
	}

	return changed;
}

/*
================
idPhysics_AF::WriteCompactSnapshot

  Bit-symmetric <= 512 B active-AF snapshot wire codec shared by idPhysics_AF and idPhysics_SJRagdoll:
  - Header: atRest (1 bit), bodyCount (8 bits, clamped [0, 32] and remaining-bit guarded)
  - Body 0: worldOrigin (3 * 32 = 96 bits) + quantized idCQuat (3 * 16 = 48 bits) = 144 bits
  - Bodies 1..N-1: relative offset from body 0 in 1/16 u (3 * 16 = 48 bits, +-2047.9 u) + quantized idCQuat (48 bits) = 96 bits
  Worst-case 32 bodies = 9 + 144 + 31 * 96 = 3,129 bits (392 B).
================
*/
void idPhysics_AF::WriteCompactSnapshot( idBitMsg& msg, bool atRest, const idVec3* origins, const idMat3* axes, int numBodies )
{
	const int rawCount = idMath::ClampInt( 0, AF_SNAP_MAX_BODIES, numBodies );
	// Reserve 16 bits for subclass trailing flags (e.g. idAFEntity_Gibbable::gibbed).
	const int availBits = Max( 0, msg.GetRemainingWriteBits() - 16 - 9 );
	const int maxFit = ( availBits >= 144 ) ? ( 1 + ( availBits - 144 ) / 96 ) : 0;
	const int bodyCount = Min( rawCount, maxFit );

	msg.WriteBool( atRest );
	msg.WriteByte( static_cast<uint8>( bodyCount ) );

	if( bodyCount <= 0 || origins == NULL || axes == NULL )
	{
		return;
	}

	auto writeQuantizedCQuat = [&msg]( const idMat3& axis )
	{
		idCQuat cq = axis.ToCQuat();
		if( !std::isfinite( cq.x ) || !std::isfinite( cq.y ) || !std::isfinite( cq.z ) )
		{
			cq.Set( 0.0f, 0.0f, 0.0f );
		}
		for( int k = 0; k < 3; ++k )
		{
			const float clamped = idMath::ClampFloat( -1.0f, 1.0f, cq[k] );
			const int q = idMath::ClampInt( -32767, 32767, idMath::Ftoi( std::floor( clamped * 32767.0f + 0.5f ) ) );
			msg.WriteShort( static_cast<int16>( q ) );
		}
	};

	idVec3 rootOrigin = origins[0];
	if( !std::isfinite( rootOrigin.x ) || !std::isfinite( rootOrigin.y ) || !std::isfinite( rootOrigin.z ) )
	{
		rootOrigin.Zero();
	}
	msg.WriteFloat( rootOrigin.x );
	msg.WriteFloat( rootOrigin.y );
	msg.WriteFloat( rootOrigin.z );
	writeQuantizedCQuat( axes[0] );

	for( int i = 1; i < bodyCount; ++i )
	{
		idVec3 org = origins[i];
		if( !std::isfinite( org.x ) || !std::isfinite( org.y ) || !std::isfinite( org.z ) )
		{
			org = rootOrigin;
		}
		const idVec3 delta = org - rootOrigin;
		for( int k = 0; k < 3; ++k )
		{
			const float scaled = idMath::ClampFloat( -32767.0f, 32767.0f, delta[k] * 16.0f );
			const int q = idMath::ClampInt( -32767, 32767, idMath::Ftoi( std::floor( scaled + 0.5f ) ) );
			msg.WriteShort( static_cast<int16>( q ) );
		}
		writeQuantizedCQuat( axes[i] );
	}
}

/*
================
idPhysics_AF::ReadCompactSnapshot
================
*/
int idPhysics_AF::ReadCompactSnapshot( const idBitMsg& msg, bool& outAtRest, idVec3* outOrigins, idQuat* outQuats, int maxBodies )
{
	outAtRest = msg.ReadBool();
	const int count = msg.ReadByte();
	if( count <= 0 )
	{
		return 0;
	}

	auto readQuantizedCQuat = [&msg]() -> idQuat
	{
		const float x = idMath::ClampFloat( -1.0f, 1.0f, float( msg.ReadShort() ) / 32767.0f );
		const float y = idMath::ClampFloat( -1.0f, 1.0f, float( msg.ReadShort() ) / 32767.0f );
		const float z = idMath::ClampFloat( -1.0f, 1.0f, float( msg.ReadShort() ) / 32767.0f );
		const float wSq = Max( 0.0f, 1.0f - ( x * x + y * y + z * z ) );
		idQuat q( x, y, z, idMath::Sqrt( wSq ) );
		q.Normalize();
		return q;
	};

	idVec3 rootOrigin;
	rootOrigin.x = msg.ReadFloat();
	rootOrigin.y = msg.ReadFloat();
	rootOrigin.z = msg.ReadFloat();
	if( !std::isfinite( rootOrigin.x ) || !std::isfinite( rootOrigin.y ) || !std::isfinite( rootOrigin.z ) )
	{
		rootOrigin.Zero();
	}
	const idQuat rootQuat = readQuantizedCQuat();
	if( maxBodies > 0 && outOrigins != NULL && outQuats != NULL )
	{
		outOrigins[0] = rootOrigin;
		outQuats[0] = rootQuat;
	}

	for( int i = 1; i < count; ++i )
	{
		const float dx = float( msg.ReadShort() ) * ( 1.0f / 16.0f );
		const float dy = float( msg.ReadShort() ) * ( 1.0f / 16.0f );
		const float dz = float( msg.ReadShort() ) * ( 1.0f / 16.0f );
		const idQuat q = readQuantizedCQuat();
		if( i < maxBodies && outOrigins != NULL && outQuats != NULL )
		{
			outOrigins[i] = rootOrigin + idVec3( dx, dy, dz );
			outQuats[i] = q;
		}
	}

	return count;
}

/*
================
idPhysics_AF::WriteToSnapshot
================
*/
void idPhysics_AF::WriteToSnapshot( idBitMsg& msg ) const
{
	idVec3 bodyOrigins[AF_SNAP_MAX_BODIES];
	idMat3 bodyAxes[AF_SNAP_MAX_BODIES];
	const int count = Min( bodies.Num(), AF_SNAP_MAX_BODIES );
	for( int i = 0; i < count; ++i )
	{
		const AFBodyPState_t* state = bodies[i]->current;
		bodyOrigins[i] = state->worldOrigin;
		bodyAxes[i] = state->worldAxis;
	}
	WriteCompactSnapshot( msg, current.atRest >= 0, bodyOrigins, bodyAxes, count );
}

/*
================
idPhysics_AF::ReadFromSnapshot
================
*/
void idPhysics_AF::ReadFromSnapshot( const idBitMsg& msg )
{
	bool newAtRest = false;
	idVec3 decodedOrigins[AF_SNAP_MAX_BODIES];
	idQuat decodedQuats[AF_SNAP_MAX_BODIES];
	const int num = ReadCompactSnapshot( msg, newAtRest, decodedOrigins, decodedQuats, AF_SNAP_MAX_BODIES );

	// Always consume all bits for cursor symmetry before checking unchanged early-out.
	if( snapValid && !msg.HasChanged() )
	{
		return;
	}

	current.atRest = newAtRest ? gameLocal.time : -1;
	current.noMoveTime = 0.0f;
	current.pushVelocity.Zero();
	snapAtRest = newAtRest;

	const int copyCount = Min( num, Min( bodies.Num(), AF_SNAP_MAX_BODIES ) );
	if( copyCount <= 0 )
	{
		return;
	}

	bool snapDirect = !snapValid || snapNextOrigins.Num() != copyCount;
	if( !snapDirect && ( decodedOrigins[0] - snapNextOrigins[0] ).LengthSqr() > ( 256.0f * 256.0f ) )
	{
		snapDirect = true;
	}

	snapPrevOrigins.SetNum( copyCount );
	snapPrevQuats.SetNum( copyCount );
	snapNextOrigins.SetNum( copyCount );
	snapNextQuats.SetNum( copyCount );

	const bool applyNow = snapDirect || snapAtRest || !common->IsClient();

	for( int i = 0; i < copyCount; ++i )
	{
		if( snapDirect )
		{
			snapPrevOrigins[i] = decodedOrigins[i];
			snapPrevQuats[i] = decodedQuats[i];
		}
		else
		{
			snapPrevOrigins[i] = snapNextOrigins[i];
			snapPrevQuats[i] = snapNextQuats[i];
		}
		snapNextOrigins[i] = decodedOrigins[i];
		snapNextQuats[i] = decodedQuats[i];

		if( applyNow )
		{
			AFBodyPState_t* state = bodies[i]->current;
			state->worldOrigin = decodedOrigins[i];
			state->worldAxis = decodedQuats[i].ToMat3();
			state->spatialVelocity.Zero();
			if( bodies[i]->clipModel != NULL )
			{
				bodies[i]->clipModel->SetPosition( state->worldOrigin, state->worldAxis );
			}
		}
	}
	snapValid = true;
}
