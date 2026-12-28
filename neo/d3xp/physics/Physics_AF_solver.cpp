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
#include "Physics_SJWorld.h"
#include <cmath>

extern idCVar af_ragdollRevamp;
extern idCVar af_ragdollJointDamping;
extern idCVar af_ragdollSettleTime;
extern idCVar af_ragdollMinActiveTime;

#ifdef AF_TIMINGS
int af_lastTimerReset = 0;
static int numArticulatedFigures = 0;
static idTimer timer_total, timer_pc, timer_ac, timer_collision, timer_lcp;
#endif

//===============================================================
//
//	idAFBody
//
//===============================================================

/*
================
idAFBody::idAFBody
================
*/
idAFBody::idAFBody()
{
	Init();
}

/*
================
idAFBody::idAFBody
================
*/
idAFBody::idAFBody( const idStr& name, idClipModel* clipModel, float density )
{

	assert( clipModel );
	assert( clipModel->IsTraceModel() );

	Init();

	this->name = name;
	this->clipModel = NULL;

	SetClipModel( clipModel );
	SetDensity( density );

	current->worldOrigin = clipModel->GetOrigin();
	current->worldAxis = clipModel->GetAxis();
	*next = *current;

}

/*
================
idAFBody::~idAFBody
================
*/
idAFBody::~idAFBody()
{
	delete clipModel;
}

/*
================
idAFBody::Init
================
*/
void idAFBody::Init()
{
	name						= "noname";
	parent						= NULL;
	clipModel					= NULL;
	primaryConstraint			= NULL;
	tree						= NULL;

	linearFriction				= -1.0f;
	angularFriction				= -1.0f;
	contactFriction				= -1.0f;
	bouncyness					= -1.0f;
	clipMask					= 0;

	frictionDir					= vec3_zero;
	contactMotorDir				= vec3_zero;
	contactMotorVelocity		= 0.0f;
	contactMotorForce			= 0.0f;

	mass						= 1.0f;
	invMass						= 1.0f;
	centerOfMass				= vec3_zero;
	inertiaTensor				= mat3_identity;
	inverseInertiaTensor		= mat3_identity;

	current						= &state[0];
	next						= &state[1];
	current->worldOrigin		= vec3_zero;
	current->worldAxis			= mat3_identity;
	current->spatialVelocity	= vec6_zero;
	current->externalForce		= vec6_zero;
	*next						= *current;
	saved						= *current;
	atRestOrigin				= vec3_zero;
	atRestAxis					= mat3_identity;

	s.Zero( 6 );
	totalForce.Zero( 6 );
	auxForce.Zero( 6 );
	acceleration.Zero( 6 );

	response					= NULL;
	responseIndex				= NULL;
	numResponses				= 0;
	maxAuxiliaryIndex			= 0;
	maxSubTreeAuxiliaryIndex	= 0;

	memset( &fl, 0, sizeof( fl ) );

	fl.selfCollision			= true;
	fl.isZero					= true;
}

/*
================
idAFBody::SetClipModel
================
*/
void idAFBody::SetClipModel( idClipModel* clipModel )
{
	if( this->clipModel && this->clipModel != clipModel )
	{
		delete this->clipModel;
	}
	this->clipModel = clipModel;
}

/*
================
idAFBody::SetFriction
================
*/
void idAFBody::SetFriction( float linear, float angular, float contact )
{
	if( linear < 0.0f || linear > 1.0f ||
			angular < 0.0f || angular > 1.0f ||
			contact < 0.0f )
	{
		gameLocal.Warning( "idAFBody::SetFriction: friction out of range, linear = %.1f, angular = %.1f, contact = %.1f", linear, angular, contact );
		return;
	}
	linearFriction = linear;
	angularFriction = angular;
	contactFriction = contact;
}

/*
================
idAFBody::SetBouncyness
================
*/
void idAFBody::SetBouncyness( float bounce )
{
	if( bounce < 0.0f || bounce > 1.0f )
	{
		gameLocal.Warning( "idAFBody::SetBouncyness: bouncyness out of range, bounce = %.1f", bounce );
		return;
	}
	bouncyness = bounce;
}

/*
================
idAFBody::SetDensity
================
*/
void idAFBody::SetDensity( float density, const idMat3& inertiaScale )
{

	// get the body mass properties
	clipModel->GetMassProperties( density, mass, centerOfMass, inertiaTensor );

	// make sure we have a valid mass
	if( mass <= 0.0f || IEEE_FLT_IS_NAN( mass ) )
	{
		gameLocal.Warning( "idAFBody::SetDensity: invalid mass for body '%s'", name.c_str() );
		mass = 1.0f;
		centerOfMass.Zero();
		inertiaTensor.Identity();
	}

	// make sure the center of mass is at the body origin
	if( !centerOfMass.Compare( vec3_origin, CENTER_OF_MASS_EPSILON ) )
	{
		gameLocal.Warning( "idAFBody::SetDentity: center of mass not at origin for body '%s'", name.c_str() );
	}
	centerOfMass.Zero();

	// calculate the inverse mass and inverse inertia tensor
	invMass = 1.0f / mass;
	if( inertiaScale != mat3_identity )
	{
		inertiaTensor *= inertiaScale;
	}
	if( inertiaTensor.IsDiagonal( 1e-3f ) )
	{
		inertiaTensor[0][1] = inertiaTensor[0][2] = 0.0f;
		inertiaTensor[1][0] = inertiaTensor[1][2] = 0.0f;
		inertiaTensor[2][0] = inertiaTensor[2][1] = 0.0f;
		inverseInertiaTensor.Identity();
		inverseInertiaTensor[0][0] = 1.0f / inertiaTensor[0][0];
		inverseInertiaTensor[1][1] = 1.0f / inertiaTensor[1][1];
		inverseInertiaTensor[2][2] = 1.0f / inertiaTensor[2][2];
	}
	else
	{
		inverseInertiaTensor = inertiaTensor.Inverse();
	}
}

/*
================
idAFBody::SetFrictionDirection
================
*/
void idAFBody::SetFrictionDirection( const idVec3& dir )
{
	frictionDir = dir * current->worldAxis.Transpose();
	fl.useFrictionDir = true;
}

/*
================
idAFBody::GetFrictionDirection
================
*/
bool idAFBody::GetFrictionDirection( idVec3& dir ) const
{
	if( fl.useFrictionDir )
	{
		dir = frictionDir * current->worldAxis;
		return true;
	}
	return false;
}

/*
================
idAFBody::SetContactMotorDirection
================
*/
void idAFBody::SetContactMotorDirection( const idVec3& dir )
{
	contactMotorDir = dir * current->worldAxis.Transpose();
	fl.useContactMotorDir = true;
}

/*
================
idAFBody::GetContactMotorDirection
================
*/
bool idAFBody::GetContactMotorDirection( idVec3& dir ) const
{
	if( fl.useContactMotorDir )
	{
		dir = contactMotorDir * current->worldAxis;
		return true;
	}
	return false;
}

/*
================
idAFBody::GetPointVelocity
================
*/
idVec3 idAFBody::GetPointVelocity( const idVec3& point ) const
{
	idVec3 r = point - current->worldOrigin;
	return current->spatialVelocity.SubVec3( 0 ) + current->spatialVelocity.SubVec3( 1 ).Cross( r );
}

/*
================
idAFBody::AddForce
================
*/
void idAFBody::AddForce( const idVec3& point, const idVec3& force )
{
	current->externalForce.SubVec3( 0 ) += force;
	current->externalForce.SubVec3( 1 ) += ( point - current->worldOrigin ).Cross( force );
}

/*
================
idAFBody::InverseWorldSpatialInertiaMultiply

  dst = this->inverseWorldSpatialInertia * v;
================
*/
void idAFBody::InverseWorldSpatialInertiaMultiply( idVecX& dst, const float* v ) const
{
	const float* mPtr = inverseWorldSpatialInertia.ToFloatPtr();
	const float* vPtr = v;
	float* dstPtr = dst.ToFloatPtr();

	if( fl.spatialInertiaSparse )
	{
		dstPtr[0] = mPtr[0 * 6 + 0] * vPtr[0];
		dstPtr[1] = mPtr[1 * 6 + 1] * vPtr[1];
		dstPtr[2] = mPtr[2 * 6 + 2] * vPtr[2];
		dstPtr[3] = mPtr[3 * 6 + 3] * vPtr[3] + mPtr[3 * 6 + 4] * vPtr[4] + mPtr[3 * 6 + 5] * vPtr[5];
		dstPtr[4] = mPtr[4 * 6 + 3] * vPtr[3] + mPtr[4 * 6 + 4] * vPtr[4] + mPtr[4 * 6 + 5] * vPtr[5];
		dstPtr[5] = mPtr[5 * 6 + 3] * vPtr[3] + mPtr[5 * 6 + 4] * vPtr[4] + mPtr[5 * 6 + 5] * vPtr[5];
	}
	else
	{
		gameLocal.Warning( "spatial inertia is not sparse for body %s", name.c_str() );
	}
}

/*
================
idAFBody::Save
================
*/
void idAFBody::Save( idSaveGame* saveFile )
{
	saveFile->WriteFloat( linearFriction );
	saveFile->WriteFloat( angularFriction );
	saveFile->WriteFloat( contactFriction );
	saveFile->WriteFloat( bouncyness );
	saveFile->WriteInt( clipMask );
	saveFile->WriteVec3( frictionDir );
	saveFile->WriteVec3( contactMotorDir );
	saveFile->WriteFloat( contactMotorVelocity );
	saveFile->WriteFloat( contactMotorForce );

	saveFile->WriteFloat( mass );
	saveFile->WriteFloat( invMass );
	saveFile->WriteVec3( centerOfMass );
	saveFile->WriteMat3( inertiaTensor );
	saveFile->WriteMat3( inverseInertiaTensor );

	saveFile->WriteVec3( current->worldOrigin );
	saveFile->WriteMat3( current->worldAxis );
	saveFile->WriteVec6( current->spatialVelocity );
	saveFile->WriteVec6( current->externalForce );
	saveFile->WriteVec3( atRestOrigin );
	saveFile->WriteMat3( atRestAxis );
}

/*
================
idAFBody::Restore
================
*/
void idAFBody::Restore( idRestoreGame* saveFile )
{
	saveFile->ReadFloat( linearFriction );
	saveFile->ReadFloat( angularFriction );
	saveFile->ReadFloat( contactFriction );
	saveFile->ReadFloat( bouncyness );
	saveFile->ReadInt( clipMask );
	saveFile->ReadVec3( frictionDir );
	saveFile->ReadVec3( contactMotorDir );
	saveFile->ReadFloat( contactMotorVelocity );
	saveFile->ReadFloat( contactMotorForce );

	saveFile->ReadFloat( mass );
	saveFile->ReadFloat( invMass );
	saveFile->ReadVec3( centerOfMass );
	saveFile->ReadMat3( inertiaTensor );
	saveFile->ReadMat3( inverseInertiaTensor );

	saveFile->ReadVec3( current->worldOrigin );
	saveFile->ReadMat3( current->worldAxis );
	saveFile->ReadVec6( current->spatialVelocity );
	saveFile->ReadVec6( current->externalForce );
	saveFile->ReadVec3( atRestOrigin );
	saveFile->ReadMat3( atRestAxis );
}



//===============================================================
//                                                        M
//  idAFTree                                             MrE
//                                                        E
//===============================================================

/*
================
idAFTree::Factor

  factor matrix for the primary constraints in the tree
================
*/
void idAFTree::Factor() const
{
	int i, j;
	idAFBody* body;
	idAFConstraint* child = NULL;
	idMatX childI;

	childI.SetData( 6, 6, MATX_ALLOCA( 6 * 6 ) );

	// from the leaves up towards the root
	for( i = sortedBodies.Num() - 1; i >= 0; i-- )
	{
		body = sortedBodies[i];

		if( body->children.Num() )
		{

			for( j = 0; j < body->children.Num(); j++ )
			{

				child = body->children[j]->primaryConstraint;

				// child->I = - child->body1->J.Transpose() * child->body1->I * child->body1->J;
				childI.SetSize( child->J1.GetNumRows(), child->J1.GetNumRows() );
				child->body1->J.TransposeMultiply( child->body1->I ).Multiply( childI, child->body1->J );
				childI.Negate();

				child->invI = childI;
				if( !child->invI.InverseFastSelf() )
				{
					gameLocal.Warning( "idAFTree::Factor: couldn't invert %dx%d matrix for constraint '%s'",
									   child->invI.GetNumRows(), child->invI.GetNumColumns(), child->GetName().c_str() );
				}
				child->J = child->invI * child->J;

				body->I -= child->J.TransposeMultiply( childI ) * child->J;
			}

			body->invI = body->I;
			if( !body->invI.InverseFastSelf() && child != NULL )
			{
				gameLocal.Warning( "idAFTree::Factor: couldn't invert %dx%d matrix for body %s",
								   child->invI.GetNumRows(), child->invI.GetNumColumns(), body->GetName().c_str() );
			}
			if( body->primaryConstraint )
			{
				body->J = body->invI * body->J;
			}
		}
		else if( body->primaryConstraint )
		{
			body->J = body->inverseWorldSpatialInertia * body->J;
		}
	}
}

/*
================
idAFTree::Solve

  solve for primary constraints in the tree
================
*/
void idAFTree::Solve( int auxiliaryIndex ) const
{
	int i, j;
	idAFBody* body, *child;
	idAFConstraint* primaryConstraint;

	// from the leaves up towards the root
	for( i = sortedBodies.Num() - 1; i >= 0; i-- )
	{
		body = sortedBodies[i];

		for( j = 0; j < body->children.Num(); j++ )
		{
			child = body->children[j];
			primaryConstraint = child->primaryConstraint;

			if( !child->fl.isZero )
			{
				child->J.TransposeMultiplySub( primaryConstraint->s, child->s );
				primaryConstraint->fl.isZero = false;
			}
			if( !primaryConstraint->fl.isZero )
			{
				primaryConstraint->J.TransposeMultiplySub( body->s, primaryConstraint->s );
				body->fl.isZero = false;
			}
		}
	}

	bool useSymmetry = af_useSymmetry.GetBool();

	// from the root down towards the leaves
	for( i = 0; i < sortedBodies.Num(); i++ )
	{
		body = sortedBodies[i];
		primaryConstraint = body->primaryConstraint;

		if( primaryConstraint )
		{

			if( useSymmetry && body->parent->maxSubTreeAuxiliaryIndex < auxiliaryIndex )
			{
				continue;
			}

			if( !primaryConstraint->fl.isZero )
			{
				primaryConstraint->s = primaryConstraint->invI * primaryConstraint->s;
			}
			primaryConstraint->J.MultiplySub( primaryConstraint->s, primaryConstraint->body2->s );

			primaryConstraint->lm = primaryConstraint->s;

			if( useSymmetry && body->maxSubTreeAuxiliaryIndex < auxiliaryIndex )
			{
				continue;
			}

			if( body->children.Num() )
			{
				if( !body->fl.isZero )
				{
					body->s = body->invI * body->s;
				}
				body->J.MultiplySub( body->s, primaryConstraint->s );
			}
		}
		else if( body->children.Num() )
		{
			body->s = body->invI * body->s;
		}
	}
}

/*
================
idAFTree::Response

  calculate body forces in the tree in response to a constraint force
================
*/
void idAFTree::Response( const idAFConstraint* constraint, int row, int auxiliaryIndex ) const
{
	int i, j;
	idAFBody* body;
	idAFConstraint* child, *primaryConstraint;
	idVecX v;

	// if a single body don't waste time because there aren't any primary constraints
	if( sortedBodies.Num() == 1 )
	{
		body = constraint->body1;
		if( body->tree == this )
		{
			body->GetResponseForce( body->numResponses ) = constraint->J1.SubVec6( row );
			body->responseIndex[body->numResponses++] = auxiliaryIndex;
		}
		else
		{
			body = constraint->body2;
			body->GetResponseForce( body->numResponses ) = constraint->J2.SubVec6( row );
			body->responseIndex[body->numResponses++] = auxiliaryIndex;
		}
		return;
	}

	v.SetData( 6, VECX_ALLOCA( 6 ) );

	// initialize right hand side to zero
	for( i = 0; i < sortedBodies.Num(); i++ )
	{
		body = sortedBodies[i];
		primaryConstraint = body->primaryConstraint;
		if( primaryConstraint )
		{
			primaryConstraint->s.Zero();
			primaryConstraint->fl.isZero = true;
		}
		body->s.Zero();
		body->fl.isZero = true;
		body->GetResponseForce( body->numResponses ).Zero();
	}

	// set right hand side for first constrained body
	body = constraint->body1;
	if( body->tree == this )
	{
		body->InverseWorldSpatialInertiaMultiply( v, constraint->J1[row] );
		primaryConstraint = body->primaryConstraint;
		if( primaryConstraint )
		{
			primaryConstraint->J1.Multiply( primaryConstraint->s, v );
			primaryConstraint->fl.isZero = false;
		}
		for( i = 0; i < body->children.Num(); i++ )
		{
			child = body->children[i]->primaryConstraint;
			child->J2.Multiply( child->s, v );
			child->fl.isZero = false;
		}
		body->GetResponseForce( body->numResponses ) = constraint->J1.SubVec6( row );
	}

	// set right hand side for second constrained body
	body = constraint->body2;
	if( body && body->tree == this )
	{
		body->InverseWorldSpatialInertiaMultiply( v, constraint->J2[row] );
		primaryConstraint = body->primaryConstraint;
		if( primaryConstraint )
		{
			primaryConstraint->J1.MultiplyAdd( primaryConstraint->s, v );
			primaryConstraint->fl.isZero = false;
		}
		for( i = 0; i < body->children.Num(); i++ )
		{
			child = body->children[i]->primaryConstraint;
			child->J2.MultiplyAdd( child->s, v );
			child->fl.isZero = false;
		}
		body->GetResponseForce( body->numResponses ) = constraint->J2.SubVec6( row );
	}


	// solve for primary constraints
	Solve( auxiliaryIndex );

	bool useSymmetry = af_useSymmetry.GetBool();

	// store body forces in response to the constraint force
	idVecX force;
	for( i = 0; i < sortedBodies.Num(); i++ )
	{
		body = sortedBodies[i];

		if( useSymmetry && body->maxAuxiliaryIndex < auxiliaryIndex )
		{
			continue;
		}

		force.SetData( 6, body->response + body->numResponses * 8 );

		// add forces of all primary constraints acting on this body
		primaryConstraint = body->primaryConstraint;
		if( primaryConstraint )
		{
			primaryConstraint->J1.TransposeMultiplyAdd( force, primaryConstraint->lm );
		}
		for( j = 0; j < body->children.Num(); j++ )
		{
			child = body->children[j]->primaryConstraint;
			child->J2.TransposeMultiplyAdd( force, child->lm );
		}

		body->responseIndex[body->numResponses++] = auxiliaryIndex;
	}
}

/*
================
idAFTree::CalculateForces

  calculate forces on the bodies in the tree
================
*/
void idAFTree::CalculateForces( float timeStep ) const
{
	int i, j;
	float invStep;
	idAFBody* body;
	idAFConstraint* child, *c, *primaryConstraint;

	// forces on bodies
	for( i = 0; i < sortedBodies.Num(); i++ )
	{
		body = sortedBodies[i];

		body->totalForce.SubVec6( 0 ) = body->current->externalForce + body->auxForce.SubVec6( 0 );
	}

	// if a single body don't waste time because there aren't any primary constraints
	if( sortedBodies.Num() == 1 )
	{
		return;
	}

	invStep = 1.0f / timeStep;

	// initialize right hand side
	for( i = 0; i < sortedBodies.Num(); i++ )
	{
		body = sortedBodies[i];

		body->InverseWorldSpatialInertiaMultiply( body->acceleration, body->totalForce.ToFloatPtr() );
		body->acceleration.SubVec6( 0 ) += body->current->spatialVelocity * invStep;
		primaryConstraint = body->primaryConstraint;
		if( primaryConstraint )
		{
			// b = ( J * acc + c )
			c = primaryConstraint;
			c->s = c->J1 * c->body1->acceleration + c->J2 * c->body2->acceleration + invStep * ( c->c1 + c->c2 );
			c->fl.isZero = false;
		}
		body->s.Zero();
		body->fl.isZero = true;
	}

	// solve for primary constraints
	Solve();

	// calculate forces on bodies after applying primary constraints
	for( i = 0; i < sortedBodies.Num(); i++ )
	{
		body = sortedBodies[i];

		// add forces of all primary constraints acting on this body
		primaryConstraint = body->primaryConstraint;
		if( primaryConstraint )
		{
			primaryConstraint->J1.TransposeMultiplyAdd( body->totalForce, primaryConstraint->lm );
		}
		for( j = 0; j < body->children.Num(); j++ )
		{
			child = body->children[j]->primaryConstraint;
			child->J2.TransposeMultiplyAdd( body->totalForce, child->lm );
		}
	}
}

/*
================
idAFTree::SetMaxSubTreeAuxiliaryIndex
================
*/
void idAFTree::SetMaxSubTreeAuxiliaryIndex()
{
	int i, j;
	idAFBody* body, *child;

	// from the leaves up towards the root
	for( i = sortedBodies.Num() - 1; i >= 0; i-- )
	{
		body = sortedBodies[i];

		body->maxSubTreeAuxiliaryIndex = body->maxAuxiliaryIndex;
		for( j = 0; j < body->children.Num(); j++ )
		{
			child = body->children[j];
			if( child->maxSubTreeAuxiliaryIndex > body->maxSubTreeAuxiliaryIndex )
			{
				body->maxSubTreeAuxiliaryIndex = child->maxSubTreeAuxiliaryIndex;
			}
		}
	}
}

/*
================
idAFTree::SortBodies_r
================
*/
void idAFTree::SortBodies_r( idList<idAFBody*>& sortedList, idAFBody* body )
{
	int i;

	for( i = 0; i < body->children.Num(); i++ )
	{
		sortedList.Append( body->children[i] );
	}
	for( i = 0; i < body->children.Num(); i++ )
	{
		SortBodies_r( sortedList, body->children[i] );
	}
}

/*
================
idAFTree::SortBodies

  sort body list to make sure parents come first
================
*/
void idAFTree::SortBodies()
{
	int i;
	idAFBody* body;

	// find the root
	for( i = 0; i < sortedBodies.Num(); i++ )
	{
		if( !sortedBodies[i]->parent )
		{
			break;
		}
	}

	if( i >= sortedBodies.Num() )
	{
		gameLocal.Error( "Articulated figure tree has no root." );
	}

	body = sortedBodies[i];
	sortedBodies.Clear();
	sortedBodies.Append( body );
	SortBodies_r( sortedBodies, body );
}

/*
================
idAFTree::DebugDraw
================
*/
void idAFTree::DebugDraw( const idVec4& color ) const
{
	int i;
	idAFBody* body;

	for( i = 1; i < sortedBodies.Num(); i++ )
	{
		body = sortedBodies[i];
		gameRenderWorld->DebugArrow( color, body->parent->current->worldOrigin, body->current->worldOrigin, 1 );
	}
}


//===============================================================
//                                                        M
//  idPhysics_AF                                         MrE
//                                                        E
//===============================================================

/*
================
idPhysics_AF::EvaluateConstraints
================
*/
void idPhysics_AF::EvaluateConstraints( float timeStep )
{
	int i;
	float invTimeStep;
	idAFBody* body;
	idAFConstraint* c;

	invTimeStep = 1.0f / timeStep;

	// setup the constraint equations for the current position and orientation of the bodies
	for( i = 0; i < primaryConstraints.Num(); i++ )
	{
		c = primaryConstraints[i];
		c->Evaluate( invTimeStep );
		c->J = c->J2;
	}
	for( i = 0; i < auxiliaryConstraints.Num(); i++ )
	{
		auxiliaryConstraints[i]->Evaluate( invTimeStep );
	}

	// add contact constraints to the list with frame constraints
	for( i = 0; i < contactConstraints.Num(); i++ )
	{
		AddFrameConstraint( contactConstraints[i] );
	}

	// setup body primary constraint matrix
	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		if( body->primaryConstraint )
		{
			body->J = body->primaryConstraint->J1.Transpose();
		}
	}
}

/*
================
idPhysics_AF::EvaluateBodies
================
*/
void idPhysics_AF::EvaluateBodies( float timeStep )
{
	int i;
	idAFBody* body;
	idMat3 axis;

	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		// we transpose the axis before using it because idMat3 is column-major
		axis = body->current->worldAxis.Transpose();

		// if the center of mass is at the body point of reference
		if( body->centerOfMass.Compare( vec3_origin, CENTER_OF_MASS_EPSILON ) )
		{

			// spatial inertia in world space
			body->I.Set( body->mass * mat3_identity, mat3_zero,
						 mat3_zero, axis * body->inertiaTensor * axis.Transpose() );

			// inverse spatial inertia in world space
			body->inverseWorldSpatialInertia.Set( body->invMass * mat3_identity, mat3_zero,
												  mat3_zero, axis * body->inverseInertiaTensor * axis.Transpose() );

			body->fl.spatialInertiaSparse = true;
		}
		else
		{
			idMat3 massMoment = body->mass * SkewSymmetric( body->centerOfMass );

			// spatial inertia in world space
			body->I.Set( body->mass * mat3_identity, massMoment,
						 massMoment.Transpose(), axis * body->inertiaTensor * axis.Transpose() );

			// inverse spatial inertia in world space
			body->inverseWorldSpatialInertia = body->I.InverseFast();

			body->fl.spatialInertiaSparse = false;
		}

		// initialize auxiliary constraint force to zero
		body->auxForce.Zero();
	}
}

/*
================
idPhysics_AF::AddFrameConstraints
================
*/
void idPhysics_AF::AddFrameConstraints()
{
	int i;

	// add frame constraints to auxiliary constraints
	for( i = 0; i < frameConstraints.Num(); i++ )
	{
		auxiliaryConstraints.Append( frameConstraints[i] );
	}
}

/*
================
idPhysics_AF::RemoveFrameConstraints
================
*/
void idPhysics_AF::RemoveFrameConstraints()
{
	// remove all the frame constraints from the auxiliary constraints
	auxiliaryConstraints.SetNum( auxiliaryConstraints.Num() - frameConstraints.Num() );
	frameConstraints.SetNum( 0 );
}

/*
================
idPhysics_AF::ApplyFriction
================
*/
void idPhysics_AF::ApplyFriction( float timeStep, float endTimeMSec )
{
	int i;
	float invTimeStep;

	if( af_skipFriction.GetBool() )
	{
		return;
	}

	if( jointFrictionDentStart < MS2SEC( endTimeMSec ) && jointFrictionDentEnd > MS2SEC( endTimeMSec ) )
	{
		float halfTime = ( jointFrictionDentEnd - jointFrictionDentStart ) * 0.5f;
		if( jointFrictionDentStart + halfTime > MS2SEC( endTimeMSec ) )
		{
			jointFrictionDentScale = 1.0f - ( 1.0f - jointFrictionDent ) * ( MS2SEC( endTimeMSec ) - jointFrictionDentStart ) / halfTime;
		}
		else
		{
			jointFrictionDentScale = jointFrictionDent + ( 1.0f - jointFrictionDent ) * ( MS2SEC( endTimeMSec ) - jointFrictionDentStart - halfTime ) / halfTime;
		}
	}
	else
	{
		jointFrictionDentScale = 0.0f;
	}

	if( contactFrictionDentStart < MS2SEC( endTimeMSec ) && contactFrictionDentEnd > MS2SEC( endTimeMSec ) )
	{
		float halfTime = ( contactFrictionDentEnd - contactFrictionDentStart ) * 0.5f;
		if( contactFrictionDentStart + halfTime > MS2SEC( endTimeMSec ) )
		{
			contactFrictionDentScale = 1.0f - ( 1.0f - contactFrictionDent ) * ( MS2SEC( endTimeMSec ) - contactFrictionDentStart ) / halfTime;
		}
		else
		{
			contactFrictionDentScale = contactFrictionDent + ( 1.0f - contactFrictionDent ) * ( MS2SEC( endTimeMSec ) - contactFrictionDentStart - halfTime ) / halfTime;
		}
	}
	else
	{
		contactFrictionDentScale = 0.0f;
	}

	invTimeStep = 1.0f / timeStep;

	for( i = 0; i < primaryConstraints.Num(); i++ )
	{
		primaryConstraints[i]->ApplyFriction( invTimeStep );
	}
	for( i = 0; i < auxiliaryConstraints.Num(); i++ )
	{
		auxiliaryConstraints[i]->ApplyFriction( invTimeStep );
	}
	for( i = 0; i < frameConstraints.Num(); i++ )
	{
		frameConstraints[i]->ApplyFriction( invTimeStep );
	}
}

/*
================
idPhysics_AF::PrimaryFactor
================
*/
void idPhysics_AF::PrimaryFactor()
{
	int i;

	for( i = 0; i < trees.Num(); i++ )
	{
		trees[i]->Factor();
	}
}

/*
================
idPhysics_AF::PrimaryForces
================
*/
void idPhysics_AF::PrimaryForces( float timeStep )
{
	int i;

	for( i = 0; i < trees.Num(); i++ )
	{
		trees[i]->CalculateForces( timeStep );
	}
}

/*
================
idPhysics_AF::AuxiliaryForces
================
*/
void idPhysics_AF::AuxiliaryForces( float timeStep )
{
	int i, j, k, l, n, m, s, numAuxConstraints, *index, *boxIndex;
	float* ptr, *j1, *j2, *dstPtr, *forcePtr;
	float invStep, u;
	idAFBody* body;
	idAFConstraint* constraint;
	idVecX tmp;
	idMatX jmk;
	idVecX rhs, w, lm, lo, hi;

	// get the number of one dimensional auxiliary constraints
	for( numAuxConstraints = 0, i = 0; i < auxiliaryConstraints.Num(); i++ )
	{
		numAuxConstraints += auxiliaryConstraints[i]->J1.GetNumRows();
	}

	if( numAuxConstraints == 0 )
	{
		return;
	}

	// allocate memory to store the body response to auxiliary constraint forces
	forcePtr = ( float* ) _alloca16( bodies.Num() * numAuxConstraints * 8 * sizeof( float ) );
	index = ( int* ) _alloca16( bodies.Num() * numAuxConstraints * sizeof( int ) );
	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];
		body->response = forcePtr;
		body->responseIndex = index;
		body->numResponses = 0;
		body->maxAuxiliaryIndex = 0;
		forcePtr += numAuxConstraints * 8;
		index += numAuxConstraints;
	}

	// set on each body the largest index of an auxiliary constraint constraining the body
	if( af_useSymmetry.GetBool() )
	{
		for( k = 0, i = 0; i < auxiliaryConstraints.Num(); i++ )
		{
			constraint = auxiliaryConstraints[i];
			for( j = 0; j < constraint->J1.GetNumRows(); j++, k++ )
			{
				if( k > constraint->body1->maxAuxiliaryIndex )
				{
					constraint->body1->maxAuxiliaryIndex = k;
				}
				if( constraint->body2 && k > constraint->body2->maxAuxiliaryIndex )
				{
					constraint->body2->maxAuxiliaryIndex = k;
				}
			}
		}
		for( i = 0; i < trees.Num(); i++ )
		{
			trees[i]->SetMaxSubTreeAuxiliaryIndex();
		}
	}

	// calculate forces of primary constraints in response to the auxiliary constraint forces
	for( k = 0, i = 0; i < auxiliaryConstraints.Num(); i++ )
	{
		constraint = auxiliaryConstraints[i];

		for( j = 0; j < constraint->J1.GetNumRows(); j++, k++ )
		{

			// calculate body forces in the tree in response to the constraint force
			constraint->body1->tree->Response( constraint, j, k );
			// if there is a second body which is part of a different tree
			if( constraint->body2 && constraint->body2->tree != constraint->body1->tree )
			{
				// calculate body forces in the second tree in response to the constraint force
				constraint->body2->tree->Response( constraint, j, k );
			}
		}
	}

	// NOTE: the rows are 16 byte padded
	jmk.SetData( numAuxConstraints, ( ( numAuxConstraints + 3 ) & ~3 ), MATX_ALLOCA( numAuxConstraints * ( ( numAuxConstraints + 3 ) & ~3 ) ) );
	tmp.SetData( 6, VECX_ALLOCA( 6 ) );

	// create constraint matrix for auxiliary constraints using a mass matrix adjusted for the primary constraints
	for( k = 0, i = 0; i < auxiliaryConstraints.Num(); i++ )
	{
		constraint = auxiliaryConstraints[i];

		for( j = 0; j < constraint->J1.GetNumRows(); j++, k++ )
		{
			constraint->body1->InverseWorldSpatialInertiaMultiply( tmp, constraint->J1[j] );
			j1 = tmp.ToFloatPtr();
			ptr = constraint->body1->response;
			index = constraint->body1->responseIndex;
			dstPtr = jmk[k];
			s = af_useSymmetry.GetBool() ? k + 1 : numAuxConstraints;
			for( l = n = 0, m = index[n]; n < constraint->body1->numResponses && m < s; n++, m = index[n] )
			{
				while( l < m )
				{
					dstPtr[l++] = 0.0f;
				}
				dstPtr[l++] = j1[0] * ptr[0] + j1[1] * ptr[1] + j1[2] * ptr[2] +
							  j1[3] * ptr[3] + j1[4] * ptr[4] + j1[5] * ptr[5];
				ptr += 8;
			}

			while( l < s )
			{
				dstPtr[l++] = 0.0f;
			}

			if( constraint->body2 )
			{
				constraint->body2->InverseWorldSpatialInertiaMultiply( tmp, constraint->J2[j] );
				j2 = tmp.ToFloatPtr();
				ptr = constraint->body2->response;
				index = constraint->body2->responseIndex;
				for( n = 0, m = index[n]; n < constraint->body2->numResponses && m < s; n++, m = index[n] )
				{
					dstPtr[m] += j2[0] * ptr[0] + j2[1] * ptr[1] + j2[2] * ptr[2] +
								 j2[3] * ptr[3] + j2[4] * ptr[4] + j2[5] * ptr[5];
					ptr += 8;
				}
			}
		}
	}

	if( af_useSymmetry.GetBool() )
	{
		n = jmk.GetNumColumns();
		for( i = 0; i < numAuxConstraints; i++ )
		{
			ptr = jmk.ToFloatPtr() + ( i + 1 ) * n + i;
			dstPtr = jmk.ToFloatPtr() + i * n + i + 1;
			for( j = i + 1; j < numAuxConstraints; j++ )
			{
				*dstPtr++ = *ptr;
				ptr += n;
			}
		}
	}

	invStep = 1.0f / timeStep;

	// calculate body acceleration
	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];
		body->InverseWorldSpatialInertiaMultiply( body->acceleration, body->totalForce.ToFloatPtr() );
		body->acceleration.SubVec6( 0 ) += body->current->spatialVelocity * invStep;
	}

	rhs.SetData( numAuxConstraints, VECX_ALLOCA( numAuxConstraints ) );
	lo.SetData( numAuxConstraints, VECX_ALLOCA( numAuxConstraints ) );
	hi.SetData( numAuxConstraints, VECX_ALLOCA( numAuxConstraints ) );
	lm.SetData( numAuxConstraints, VECX_ALLOCA( numAuxConstraints ) );
	boxIndex = ( int* ) _alloca16( numAuxConstraints * sizeof( int ) );

	// set first index for special box constrained variables
	for( k = 0, i = 0; i < auxiliaryConstraints.Num(); i++ )
	{
		auxiliaryConstraints[i]->firstIndex = k;
		k += auxiliaryConstraints[i]->J1.GetNumRows();
	}

	// initialize right hand side and low and high bounds for auxiliary constraints
	for( k = 0, i = 0; i < auxiliaryConstraints.Num(); i++ )
	{
		constraint = auxiliaryConstraints[i];
		n = k;

		for( j = 0; j < constraint->J1.GetNumRows(); j++, k++ )
		{

			j1 = constraint->J1[j];
			ptr = constraint->body1->acceleration.ToFloatPtr();
			rhs[k] = j1[0] * ptr[0] + j1[1] * ptr[1] + j1[2] * ptr[2] + j1[3] * ptr[3] + j1[4] * ptr[4] + j1[5] * ptr[5];
			rhs[k] += constraint->c1[j] * invStep;

			if( constraint->body2 )
			{
				j2 = constraint->J2[j];
				ptr = constraint->body2->acceleration.ToFloatPtr();
				rhs[k] += j2[0] * ptr[0] + j2[1] * ptr[1] + j2[2] * ptr[2] + j2[3] * ptr[3] + j2[4] * ptr[4] + j2[5] * ptr[5];
				rhs[k] += constraint->c2[j] * invStep;
			}

			rhs[k] = -rhs[k];
			lo[k] = constraint->lo[j];
			hi[k] = constraint->hi[j];

			if( constraint->boxIndex[j] >= 0 )
			{
				if( constraint->boxConstraint->fl.isPrimary )
				{
					gameLocal.Error( "cannot reference primary constraints for the box index" );
				}
				boxIndex[k] = constraint->boxConstraint->firstIndex + constraint->boxIndex[j];
			}
			else
			{
				boxIndex[k] = -1;
			}
			jmk[k][k] += constraint->e[j] * invStep;
		}
	}

#ifdef AF_TIMINGS
	timer_lcp.Start();
#endif

	// calculate lagrange multipliers for auxiliary constraints
	if( !lcp->Solve( jmk, lm, rhs, lo, hi, boxIndex ) )
	{
		return;		// bad monkey!
	}

#ifdef AF_TIMINGS
	timer_lcp.Stop();
#endif

	// calculate auxiliary constraint forces
	for( k = 0, i = 0; i < auxiliaryConstraints.Num(); i++ )
	{
		constraint = auxiliaryConstraints[i];

		for( j = 0; j < constraint->J1.GetNumRows(); j++, k++ )
		{
			constraint->lm[j] = u = lm[k];

			j1 = constraint->J1[j];
			ptr = constraint->body1->auxForce.ToFloatPtr();
			ptr[0] += j1[0] * u;
			ptr[1] += j1[1] * u;
			ptr[2] += j1[2] * u;
			ptr[3] += j1[3] * u;
			ptr[4] += j1[4] * u;
			ptr[5] += j1[5] * u;

			if( constraint->body2 )
			{
				j2 = constraint->J2[j];
				ptr = constraint->body2->auxForce.ToFloatPtr();
				ptr[0] += j2[0] * u;
				ptr[1] += j2[1] * u;
				ptr[2] += j2[2] * u;
				ptr[3] += j2[3] * u;
				ptr[4] += j2[4] * u;
				ptr[5] += j2[5] * u;
			}
		}
	}

	// recalculate primary constraint forces in response to auxiliary constraint forces
	PrimaryForces( timeStep );

	// clear pointers pointing to stack space so tools don't get confused
	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];
		body->response = NULL;
		body->responseIndex = NULL;
	}
}

/*
================
idPhysics_AF::VerifyContactConstraints
================
*/
void idPhysics_AF::VerifyContactConstraints()
{
#if 0
	int i;
	float impulseNumerator, impulseDenominator;
	idVec3 r, velocity, normalVelocity, normal, impulse;
	idAFBody* body;

	for( i = 0; i < contactConstraints.Num(); i++ )
	{
		body = contactConstraints[i]->body1;
		const contactInfo_t& contact = contactConstraints[i]->GetContact();

		r = contact.point - body->GetCenterOfMass();

		// calculate velocity at contact point
		velocity = body->GetLinearVelocity() + body->GetAngularVelocity().Cross( r );

		// velocity along normal vector
		normalVelocity = ( velocity * contact.normal ) * contact.normal;

		// if moving towards the surface at the contact point
		if( normalVelocity * contact.normal < 0.0f )
		{
			// calculate impulse
			normal = -normalVelocity;
			impulseNumerator = normal.Normalize();
			impulseDenominator = body->GetInverseMass() + ( ( body->GetInverseWorldInertia() * r.Cross( normal ) ).Cross( r ) * normal );
			impulse = ( impulseNumerator / impulseDenominator ) * normal * 1.0001f;

			// apply impulse
			body->SetLinearVelocity( body->GetLinearVelocity() + impulse );
			body->SetAngularVelocity( body->GetAngularVelocity() + r.Cross( impulse ) );
		}
	}
#else
	int i;
	idAFBody* body;
	idVec3 normal;

	for( i = 0; i < contactConstraints.Num(); i++ )
	{
		body = contactConstraints[i]->body1;
		normal = contactConstraints[i]->GetContact().normal;
		if( normal * body->next->spatialVelocity.SubVec3( 0 ) <= 0.0f )
		{
			body->next->spatialVelocity.SubVec3( 0 ) -= 1.0001f * ( normal * body->next->spatialVelocity.SubVec3( 0 ) ) * normal;
		}
		body = contactConstraints[i]->body2;
		if( !body )
		{
			continue;
		}
		normal = -normal;
		if( normal * body->next->spatialVelocity.SubVec3( 0 ) <= 0.0f )
		{
			body->next->spatialVelocity.SubVec3( 0 ) -= 1.0001f * ( normal * body->next->spatialVelocity.SubVec3( 0 ) ) * normal;
		}
	}
#endif
}

/*
================
idPhysics_AF::Evolve
================
*/
void idPhysics_AF::Evolve( float timeStep )
{
	int i;
	float angle;
	idVec3 vec;
	idAFBody* body;
	idVec6 force;
	idRotation rotation;
	float vSqr, maxLinearVelocity, maxAngularVelocity;

	maxLinearVelocity = af_maxLinearVelocity.GetFloat() / timeStep;
	maxAngularVelocity = af_maxAngularVelocity.GetFloat() / timeStep;

	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		// calculate the spatial velocity for the next physics state
		body->InverseWorldSpatialInertiaMultiply( body->acceleration, body->totalForce.ToFloatPtr() );
		body->next->spatialVelocity = body->current->spatialVelocity + timeStep * body->acceleration.SubVec6( 0 );

		if( maxLinearVelocity > 0.0f )
		{
			// cap the linear velocity
			vSqr = body->next->spatialVelocity.SubVec3( 0 ).LengthSqr();
			if( vSqr > Square( maxLinearVelocity ) )
			{
				body->next->spatialVelocity.SubVec3( 0 ) *= idMath::InvSqrt( vSqr ) * maxLinearVelocity;
			}
		}

		if( maxAngularVelocity > 0.0f )
		{
			// cap the angular velocity
			vSqr = body->next->spatialVelocity.SubVec3( 1 ).LengthSqr();
			if( vSqr > Square( maxAngularVelocity ) )
			{
				body->next->spatialVelocity.SubVec3( 1 ) *= idMath::InvSqrt( vSqr ) * maxAngularVelocity;
			}
		}
	}

	// make absolutely sure all contact constraints are satisfied
	const bool revamp = af_ragdollRevamp.GetBool();
	if( !revamp )
	{
		VerifyContactConstraints();
	}

	const bool validRevampStep = ( revamp && timeStep > 0.0f && std::isfinite( timeStep ) );
	const int numBodies = bodies.Num();
	bool stackHasContact[64] = {};
	idTempArray<bool> heapHasContact( ( validRevampStep && numBodies > 64 ) ? static_cast<unsigned int>( numBodies ) : 0u );
	bool* hasContactFlags = ( numBodies > 64 ) ? heapHasContact.Ptr() : stackHasContact;
	if( validRevampStep && numBodies > 0 )
	{
		memset( hasContactFlags, 0, sizeof( bool ) * static_cast<size_t>( numBodies ) );
		auto markBodyContact = [&]( const idAFBody* b )
		{
			if( b == NULL )
			{
				return;
			}
			const idClipModel* cm = b->GetClipModel();
			if( cm != NULL )
			{
				const int cid = cm->GetId();
				if( cid >= 0 && cid < numBodies && bodies[cid] == b )
				{
					hasContactFlags[cid] = true;
					return;
				}
			}
			for( int j = 0; j < numBodies; j++ )
			{
				if( bodies[j] == b )
				{
					hasContactFlags[j] = true;
					return;
				}
			}
		};
		for( int c = 0; c < contactConstraints.Num(); c++ )
		{
			const idAFConstraint_Contact* cc = contactConstraints[c];
			if( cc == NULL )
			{
				continue;
			}
			markBodyContact( cc->body1 );
			markBodyContact( cc->body2 );
		}
	}

	bool hasCachedDecay[2] = { false, false };
	float prevLinFric[2] = { 0.0f, 0.0f };
	float prevAngFric[2] = { 0.0f, 0.0f };
	float cachedLinDecay[2] = { 1.0f, 1.0f };
	float cachedAngDecay[2] = { 1.0f, 1.0f };

	// calculate the position of the bodies for the next physics state
	for( i = 0; i < numBodies; i++ )
	{
		body = bodies[i];

		// translate world origin
		body->next->worldOrigin = body->current->worldOrigin + timeStep * body->next->spatialVelocity.SubVec3( 0 );

		// convert angular velocity to a rotation matrix
		vec = body->next->spatialVelocity.SubVec3( 1 );
		angle = -timeStep * ( float ) RAD2DEG( vec.Normalize() );
		rotation = idRotation( vec3_origin, vec, angle );
		rotation.Normalize180();

		// rotate world axis
		body->next->worldAxis = body->current->worldAxis * rotation.ToMat3();
		body->next->worldAxis.OrthoNormalizeSelf();

		// linear and angular friction
		if( revamp )
		{
			if( validRevampStep )
			{
				const float clampedLin = idMath::ClampFloat( 0.0f, 0.99f, body->linearFriction );
				const float clampedAng = idMath::ClampFloat( 0.0f, 0.99f, body->angularFriction );
				const bool hasContact = hasContactFlags[i];
				const int slot = hasContact ? 1 : 0;

				if( !hasCachedDecay[slot] || clampedLin != prevLinFric[slot] || clampedAng != prevAngFric[slot] )
				{
					float linRate = -60.0f * logf( 1.0f - clampedLin );
					float angRate = -60.0f * logf( 1.0f - clampedAng );
					if( hasContact )
					{
						linRate += 0.6f;
						angRate += 1.8f;
					}
					cachedLinDecay[slot] = expf( -linRate * timeStep );
					cachedAngDecay[slot] = expf( -angRate * timeStep );
					prevLinFric[slot] = clampedLin;
					prevAngFric[slot] = clampedAng;
					hasCachedDecay[slot] = true;
				}

				if( std::isfinite( cachedLinDecay[slot] ) )
				{
					body->next->spatialVelocity.SubVec3( 0 ) *= cachedLinDecay[slot];
				}
				if( std::isfinite( cachedAngDecay[slot] ) )
				{
					body->next->spatialVelocity.SubVec3( 1 ) *= cachedAngDecay[slot];
				}
			}
		}
		else
		{
			body->next->spatialVelocity.SubVec3( 0 ) -= body->linearFriction * body->next->spatialVelocity.SubVec3( 0 );
			body->next->spatialVelocity.SubVec3( 1 ) -= body->angularFriction * body->next->spatialVelocity.SubVec3( 1 );
		}
	}

	// stable dt-normalized viscous relative-angular joint damping
	if( revamp && timeStep > 0.0f && std::isfinite( timeStep ) )
	{
		const float jointDampRate = af_ragdollJointDamping.GetFloat();
		if( std::isfinite( jointDampRate ) && jointDampRate > 0.0f )
		{
			const float alpha = 1.0f - expf( -jointDampRate * timeStep );
			if( std::isfinite( alpha ) && alpha > 0.0f )
			{
				auto isFiniteVec3 = []( const idVec3& v ) -> bool
				{
					return std::isfinite( v.x ) && std::isfinite( v.y ) && std::isfinite( v.z );
				};

				for( i = 0; i < constraints.Num(); i++ )
				{
					const idAFConstraint* c = constraints[i];
					if( c == NULL )
					{
						continue;
					}
					const constraintType_t cType = c->GetType();
					if( cType != CONSTRAINT_BALLANDSOCKETJOINT &&
							cType != CONSTRAINT_UNIVERSALJOINT &&
							cType != CONSTRAINT_HINGE )
					{
						continue;
					}

					idAFBody* b1 = c->body1;
					idAFBody* b2 = c->body2;
					const bool move1 = ( b1 != NULL && b1 != masterBody && b1->invMass > 0.0f );
					const bool move2 = ( b2 != NULL && b2 != masterBody && b2->invMass > 0.0f );
					if( !move1 && !move2 )
					{
						continue;
					}

					const idVec3 w1 = move1 ? b1->next->spatialVelocity.SubVec3( 1 ) : vec3_zero;
					const idVec3 w2 = move2 ? b2->next->spatialVelocity.SubVec3( 1 ) : vec3_zero;
					const idVec3 wRel = w1 - w2;
					if( !isFiniteVec3( wRel ) || wRel.LengthSqr() <= 1e-12f )
					{
						continue;
					}

					if( move1 && !move2 )
					{
						const idVec3 dW1 = -alpha * wRel;
						if( isFiniteVec3( dW1 ) )
						{
							b1->next->spatialVelocity.SubVec3( 1 ) += dW1;
						}
					}
					else if( !move1 && move2 )
					{
						const idVec3 dW2 = alpha * wRel;
						if( isFiniteVec3( dW2 ) )
						{
							b2->next->spatialVelocity.SubVec3( 1 ) += dW2;
						}
					}
					else
					{
						// Equal-and-opposite angular impulse conserving angular momentum.
						const idMat3 invI1 = b1->next->worldAxis.Transpose() * b1->inverseInertiaTensor * b1->next->worldAxis;
						const idMat3 invI2 = b2->next->worldAxis.Transpose() * b2->inverseInertiaTensor * b2->next->worldAxis;
						const idMat3 invK = invI1 + invI2;
						const float traceScale = invK.Trace() * ( 1.0f / 3.0f );

						idVec3 dW1 = vec3_zero;
						idVec3 dW2 = vec3_zero;
						bool solvedTensor = false;

						if( std::isfinite( traceScale ) && traceScale > 1e-12f )
						{
							const float invScale = 1.0f / traceScale;
							const idMat3 normI1 = invI1 * invScale;
							const idMat3 normI2 = invI2 * invScale;
							idMat3 normK = normI1 + normI2;
							if( normK.InverseSelf() )
							{
								const idVec3 jScaled = -( alpha * ( normK * wRel ) );
								const idVec3 candW1 = normI1 * jScaled;
								const idVec3 candW2 = -( normI2 * jScaled );
								if( isFiniteVec3( candW1 ) && isFiniteVec3( candW2 ) )
								{
									dW1 = candW1;
									dW2 = candW2;
									solvedTensor = true;
								}
							}
						}

						if( !solvedTensor )
						{
							float w1Weight = invI1.Trace();
							float w2Weight = invI2.Trace();
							if( !std::isfinite( w1Weight ) || w1Weight <= 1e-12f || !std::isfinite( w2Weight ) || w2Weight <= 1e-12f )
							{
								w1Weight = b1->invMass;
								w2Weight = b2->invMass;
							}
							const float sumWeight = w1Weight + w2Weight;
							if( std::isfinite( sumWeight ) && sumWeight > 1e-12f )
							{
								dW1 = -( alpha * ( w1Weight / sumWeight ) ) * wRel;
								dW2 = ( alpha * ( w2Weight / sumWeight ) ) * wRel;
							}
						}

						if( isFiniteVec3( dW1 ) && isFiniteVec3( dW2 ) )
						{
							b1->next->spatialVelocity.SubVec3( 1 ) += dW1;
							b2->next->spatialVelocity.SubVec3( 1 ) += dW2;
						}
					}
				}
			}
		}
	}
}

/*
================
idPhysics_AF::CollisionImpulse

  apply impulse to the colliding bodies
  the current state of the body should be set to the moment of impact
  this is silly as it doesn't take the AF structure into account
================
*/
bool idPhysics_AF::CollisionImpulse( float timeStep, idAFBody* body, trace_t& collision )
{
	idVec3 r, velocity, impulse;
	idMat3 inverseWorldInertiaTensor;
	float impulseNumerator, impulseDenominator;
	impactInfo_t info;
	idEntity* ent;

	ent = gameLocal.entities[collision.c.entityNum];
	if( ent == self )
	{
		return false;
	}

	// get info from other entity involved
	ent->GetImpactInfo( self, collision.c.id, collision.c.point, &info );
	// collision point relative to the body center of mass
	r = collision.c.point - ( body->current->worldOrigin + body->centerOfMass * body->current->worldAxis );
	// the velocity at the collision point
	velocity = body->current->spatialVelocity.SubVec3( 0 ) + body->current->spatialVelocity.SubVec3( 1 ).Cross( r );
	// subtract velocity of other entity
	velocity -= info.velocity;
	// never stick
	if( velocity * collision.c.normal > 0.0f )
	{
		velocity = collision.c.normal;
	}
	inverseWorldInertiaTensor = body->current->worldAxis.Transpose() * body->inverseInertiaTensor * body->current->worldAxis;
	impulseNumerator = -( 1.0f + body->bouncyness ) * ( velocity * collision.c.normal );
	impulseDenominator = body->invMass + ( ( inverseWorldInertiaTensor * r.Cross( collision.c.normal ) ).Cross( r ) * collision.c.normal );
	if( info.invMass )
	{
		impulseDenominator += info.invMass + ( ( info.invInertiaTensor * info.position.Cross( collision.c.normal ) ).Cross( info.position ) * collision.c.normal );
	}
	impulse = ( impulseNumerator / impulseDenominator ) * collision.c.normal;

	// apply impact to other entity
	SJ_ClaimAFImpact( body->GetClipModel(), ent );
	ent->ApplyImpulse( self, collision.c.id, collision.c.point, -impulse );

	// callback to self to let the entity know about the impact
	return self->Collide( collision, velocity );
}

/*
================
idPhysics_AF::ApplyCollisions
================
*/
bool idPhysics_AF::ApplyCollisions( float timeStep )
{
	int i;

	for( i = 0; i < collisions.Num(); i++ )
	{
		if( CollisionImpulse( timeStep, collisions[i].body, collisions[i].trace ) )
		{
			return true;
		}
	}
	return false;
}

/*
================
idPhysics_AF::SetupCollisionForBody
================
*/
idEntity* idPhysics_AF::SetupCollisionForBody( idAFBody* body ) const
{
	int i;
	idAFBody* b;
	idEntity* passEntity;

	passEntity = NULL;

	if( !selfCollision || !body->fl.selfCollision || af_skipSelfCollision.GetBool() )
	{

		// disable all bodies
		for( i = 0; i < bodies.Num(); i++ )
		{
			bodies[i]->clipModel->Disable();
		}

		// don't collide with world collision model if attached to the world
		for( i = 0; i < body->constraints.Num(); i++ )
		{
			if( !body->constraints[i]->fl.noCollision )
			{
				continue;
			}
			// if this constraint attaches the body to the world
			if( body->constraints[i]->body2 == NULL )
			{
				// don't collide with the world collision model
				passEntity = gameLocal.world;
			}
		}

	}
	else
	{

		// enable all bodies that have self collision
		for( i = 0; i < bodies.Num(); i++ )
		{
			if( bodies[i]->fl.selfCollision )
			{
				bodies[i]->clipModel->Enable();
			}
			else
			{
				bodies[i]->clipModel->Disable();
			}
		}

		// don't let the body collide with itself
		body->clipModel->Disable();

		// disable any bodies attached with constraints
		for( i = 0; i < body->constraints.Num(); i++ )
		{
			if( !body->constraints[i]->fl.noCollision )
			{
				continue;
			}
			// if this constraint attaches the body to the world
			if( body->constraints[i]->body2 == NULL )
			{
				// don't collide with the world collision model
				passEntity = gameLocal.world;
			}
			else
			{
				if( body->constraints[i]->body1 == body )
				{
					b = body->constraints[i]->body2;
				}
				else if( body->constraints[i]->body2 == body )
				{
					b = body->constraints[i]->body1;
				}
				else
				{
					continue;
				}
				// don't collide with this body
				b->clipModel->Disable();
			}
		}
	}

	return passEntity;
}

/*
================
idPhysics_AF::CheckForCollisions

  check for collisions between the current and next state
  if there is a collision the next state is set to the state at the moment of impact
  assumes all bodies are linked for collision detection and relinks all bodies after moving them
================
*/
void idPhysics_AF::CheckForCollisions( float timeStep )
{
//	#define TEST_COLLISION_DETECTION
	int i, index;
	idAFBody* body;
	idMat3 axis;
	idRotation rotation;
	trace_t collision;
	idEntity* passEntity;

	// clear list with collisions
	collisions.SetNum( 0 );

	if( !enableCollision )
	{
		return;
	}

	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		if( body->clipMask != 0 )
		{

			passEntity = SetupCollisionForBody( body );

#ifdef TEST_COLLISION_DETECTION
			bool startsolid = false;
			if( gameLocal.clip.Contents( body->current->worldOrigin, body->clipModel,
										 body->current->worldAxis, body->clipMask, passEntity ) )
			{
				startsolid = true;
			}
#endif

			TransposeMultiply( body->current->worldAxis, body->next->worldAxis, axis );
			rotation = axis.ToRotation();
			rotation.SetOrigin( body->current->worldOrigin );

			// if there was a collision
			if( gameLocal.clip.Motion( collision, body->current->worldOrigin, body->next->worldOrigin, rotation,
									   body->clipModel, body->current->worldAxis, body->clipMask, passEntity ) )
			{

				// set the next state to the state at the moment of impact
				body->next->worldOrigin = collision.endpos;
				body->next->worldAxis = collision.endAxis;

				// add collision to the list
				index = collisions.Num();
				collisions.SetNum( index + 1 );
				collisions[index].trace = collision;
				collisions[index].body = body;
			}

#ifdef TEST_COLLISION_DETECTION
			if( gameLocal.clip.Contents( body->next->worldOrigin, body->clipModel,
										 body->next->worldAxis, body->clipMask, passEntity ) )
			{
				if( !startsolid )
				{
					int bah = 1;
				}
			}
#endif
		}

		body->clipModel->Link( gameLocal.clip, self, body->clipModel->GetId(), body->next->worldOrigin, body->next->worldAxis );
	}
}

/*
================
idPhysics_AF::EvaluateContacts
================
*/
bool idPhysics_AF::EvaluateContacts()
{
	int i, j, k, numContacts, numBodyContacts;
	idAFBody* body;
	contactInfo_t contactInfo[10];
	idEntity* passEntity;
	idVecX dir( 6, VECX_ALLOCA( 6 ) );

	// evaluate bodies
	EvaluateBodies( current.lastTimeStep );

	// remove all existing contacts
	ClearContacts();

	contactBodies.SetNum( 0 );

	if( !enableCollision )
	{
		return false;
	}

	// find all the contacts
	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		if( body->clipMask == 0 )
		{
			continue;
		}

		passEntity = SetupCollisionForBody( body );

		body->InverseWorldSpatialInertiaMultiply( dir, body->current->externalForce.ToFloatPtr() );
		dir.SubVec6( 0 ) = body->current->spatialVelocity + current.lastTimeStep * dir.SubVec6( 0 );
		dir.SubVec3( 0 ).Normalize();
		dir.SubVec3( 1 ).Normalize();

		numContacts = gameLocal.clip.Contacts( contactInfo, 10, body->current->worldOrigin, dir.SubVec6( 0 ), 2.0f, //CONTACT_EPSILON,
											   body->clipModel, body->current->worldAxis, body->clipMask, passEntity );

#if 1
		// merge nearby contacts between the same bodies
		// and assure there are at most three planar contacts between any pair of bodies
		for( j = 0; j < numContacts; j++ )
		{

			numBodyContacts = 0;
			for( k = 0; k < contacts.Num(); k++ )
			{
				if( contacts[k].entityNum == contactInfo[j].entityNum )
				{
					if( ( contacts[k].entityNum != ENTITYNUM_WORLD && contacts[k].id == i && contactInfo[j].id == contactBodies[k] ) ||
							( contactBodies[k] == i && contacts[k].id == contactInfo[j].id ) )
					{

						if( ( contacts[k].point - contactInfo[j].point ).LengthSqr() < Square( 2.0f ) )
						{
							break;
						}
						if( idMath::Fabs( contacts[k].normal * contactInfo[j].normal ) > 0.9f )
						{
							numBodyContacts++;
						}
					}
				}
			}

			if( k >= contacts.Num() && numBodyContacts < 3 )
			{
				contacts.Append( contactInfo[j] );
				contactBodies.Append( i );
			}
		}

#else

		for( j = 0; j < numContacts; j++ )
		{
			contacts.Append( contactInfo[j] );
			contactBodies.Append( i );
		}
#endif

	}

	AddContactEntitiesForContacts();

	return ( contacts.Num() != 0 );
}

/*
================
idPhysics_AF::SetupContactConstraints
================
*/
void idPhysics_AF::SetupContactConstraints()
{
	int i;

	// make sure enough contact constraints are allocated
	contactConstraints.AssureSizeAlloc( contacts.Num(), idListNewElement<idAFConstraint_Contact> );
	contactConstraints.SetNum( contacts.Num() );

	// setup contact constraints
	for( i = 0; i < contacts.Num(); i++ )
	{
		// add contact constraint
		contactConstraints[i]->physics = this;
		if( contacts[i].entityNum == self->entityNumber )
		{
			contactConstraints[i]->Setup( bodies[contactBodies[i]], bodies[ contacts[i].id ], contacts[i] );
		}
		else
		{
			contactConstraints[i]->Setup( bodies[contactBodies[i]], NULL, contacts[i] );
		}
	}
}

/*
================
idPhysics_AF::ApplyContactForces
================
*/
void idPhysics_AF::ApplyContactForces()
{
#if 0
	int i;
	idEntity* ent;
	idVec3 force;

	for( i = 0; i < contactConstraints.Num(); i++ )
	{
		if( contactConstraints[i]->body2 != NULL )
		{
			continue;
		}
		const contactInfo_t& contact = contactConstraints[i]->GetContact();
		ent = gameLocal.entities[contact.entityNum];
		if( !ent )
		{
			continue;
		}
		force.Zero();
		ent->AddForce( self, contact.id, contact.point, force );
	}
#endif
}

/*
================
idPhysics_AF::ClearExternalForce
================
*/
void idPhysics_AF::ClearExternalForce()
{
	int i;
	idAFBody* body;

	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		// clear external force
		body->current->externalForce.Zero();
		body->next->externalForce.Zero();
	}
}

/*
================
idPhysics_AF::AddGravity
================
*/
void idPhysics_AF::AddGravity()
{
	int i;
	idAFBody* body;

	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];
		// add gravitational force
		body->current->externalForce.SubVec3( 0 ) += body->mass * gravityVector;
	}
}

/*
================
idPhysics_AF::SwapStates
================
*/
void idPhysics_AF::SwapStates()
{
	int i;
	idAFBody* body;
	AFBodyPState_t* swap;

	for( i = 0; i < bodies.Num(); i++ )
	{

		body = bodies[i];

		// swap the current and next state for next simulation step
		swap = body->current;
		body->current = body->next;
		body->next = swap;
	}
}

/*
================
idPhysics_AF::UpdateClipModels
================
*/
void idPhysics_AF::UpdateClipModels()
{
	int i;
	idAFBody* body;

	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];
		body->clipModel->Link( gameLocal.clip, self, body->clipModel->GetId(), body->current->worldOrigin, body->current->worldAxis );
	}
}

/*
================
idPhysics_AF::SetSuspendSpeed
================
*/
void idPhysics_AF::SetSuspendSpeed( const idVec2& velocity, const idVec2& acceleration )
{
	this->suspendVelocity = velocity;
	this->suspendAcceleration = acceleration;
}

/*
================
idPhysics_AF::SetSuspendTime
================
*/
void idPhysics_AF::SetSuspendTime( const float minTime, const float maxTime )
{
	this->minMoveTime = minTime;
	this->maxMoveTime = maxTime;
}

/*
================
idPhysics_AF::SetSuspendTolerance
================
*/
void idPhysics_AF::SetSuspendTolerance( const float noMoveTime, const float noMoveTranslation, const float noMoveRotation )
{
	this->noMoveTime = noMoveTime;
	this->noMoveTranslation = noMoveTranslation;
	this->noMoveRotation = noMoveRotation;
}

/*
================
idPhysics_AF::SetTimeScaleRamp
================
*/
void idPhysics_AF::SetTimeScaleRamp( const float start, const float end )
{
	timeScaleRampStart = start;
	timeScaleRampEnd = end;
}

/*
================
idPhysics_AF::SetJointFrictionDent
================
*/
void idPhysics_AF::SetJointFrictionDent( const float dent, const float start, const float end )
{
	jointFrictionDent = dent;
	jointFrictionDentStart = start;
	jointFrictionDentEnd = end;
}

/*
================
idPhysics_AF::GetJointFrictionScale
================
*/
float idPhysics_AF::GetJointFrictionScale() const
{
	if( jointFrictionDentScale > 0.0f )
	{
		return jointFrictionDentScale;
	}
	else if( jointFrictionScale > 0.0f )
	{
		return jointFrictionScale;
	}
	else if( af_jointFrictionScale.GetFloat() > 0.0f )
	{
		return af_jointFrictionScale.GetFloat();
	}
	return 1.0f;
}

/*
================
idPhysics_AF::SetContactFrictionDent
================
*/
void idPhysics_AF::SetContactFrictionDent( const float dent, const float start, const float end )
{
	contactFrictionDent = dent;
	contactFrictionDentStart = start;
	contactFrictionDentEnd = end;
}

/*
================
idPhysics_AF::GetContactFrictionScale
================
*/
float idPhysics_AF::GetContactFrictionScale() const
{
	if( contactFrictionDentScale > 0.0f )
	{
		return contactFrictionDentScale;
	}
	else if( contactFrictionScale > 0.0f )
	{
		return contactFrictionScale;
	}
	else if( af_contactFrictionScale.GetFloat() > 0.0f )
	{
		return af_contactFrictionScale.GetFloat();
	}
	return 1.0f;
}

/*
================
idPhysics_AF::TestIfAtRest
================
*/
bool idPhysics_AF::TestIfAtRest( float timeStep )
{
	int i;
	float translationSqr, maxTranslationSqr, rotation, maxRotation;
	idAFBody* body;

	if( current.atRest >= 0 )
	{
		return true;
	}

	current.activateTime += timeStep;

	if( af_ragdollRevamp.GetBool() )
	{
		// respect maxMoveTime ceiling first if configured
		if( maxMoveTime > 0.0f && current.activateTime > maxMoveTime )
		{
			return true;
		}

		// check external contact support across all non-master bodies
		bool anyContact = false;
		for( i = 0; i < contactConstraints.Num(); i++ )
		{
			const idAFConstraint_Contact* cc = contactConstraints[i];
			if( cc != NULL && cc->body2 == NULL && cc->body1 != NULL && cc->body1 != masterBody )
			{
				anyContact = true;
				break;
			}
		}

		// check world/master-anchored support for hanging or bound articulated figures
		bool anyAnchor = ( masterBody != NULL );
		if( !anyAnchor )
		{
			for( i = 0; i < constraints.Num(); i++ )
			{
				const idAFConstraint* c = constraints[i];
				if( c != NULL && ( c->GetBody2() == NULL || ( masterBody != NULL && ( c->GetBody1() == masterBody || c->GetBody2() == masterBody ) ) ) )
				{
					anyAnchor = true;
					break;
				}
			}
		}
		const bool anySupport = anyContact || anyAnchor;

		// check low kinetic energy across all non-master bodies
		bool allLowEnergy = true;
		const float lowLinVelSqr = Square( 14.0f );
		const float lowAngVelSqr = Square( 1.2f );
		for( i = 0; i < bodies.Num(); i++ )
		{
			body = bodies[i];
			if( body == masterBody )
			{
				continue;
			}
			const float linSqr = body->current->spatialVelocity.SubVec3( 0 ).LengthSqr();
			const float angSqr = body->current->spatialVelocity.SubVec3( 1 ).LengthSqr();
			if( !( linSqr < lowLinVelSqr ) || !( angSqr < lowAngVelSqr ) )
			{
				allLowEnergy = false;
				break;
			}
		}

		// require low acceleration when resting without ground contact (e.g. hanging pendulums)
		bool allLowAccel = true;
		if( !anyContact )
		{
			const float maxLinAccSqr = Square( suspendAcceleration[0] );
			const float maxAngAccSqr = Square( suspendAcceleration[1] );
			for( i = 0; i < bodies.Num(); i++ )
			{
				body = bodies[i];
				if( body == masterBody )
				{
					continue;
				}
				const float linAccSqr = body->acceleration.SubVec3( 0 ).LengthSqr();
				const float angAccSqr = body->acceleration.SubVec3( 1 ).LengthSqr();
				if( !( linAccSqr <= maxLinAccSqr ) || !( angAccSqr <= maxAngAccSqr ) )
				{
					allLowAccel = false;
					break;
				}
			}
		}

		// track displacement continuously over 1.0 s windows reusing atRestOrigin/atRestAxis + current.noMoveTime
		// (checking every tick prevents 1.0 s periodic swings from aliasing across the window)
		bool lowDisplacement = false;
		const float windowSec = 1.0f;
		if( current.noMoveTime <= 0.0f )
		{
			for( i = 0; i < bodies.Num(); i++ )
			{
				body = bodies[i];
				if( body == masterBody )
				{
					continue;
				}
				body->atRestOrigin = body->current->worldOrigin;
				body->atRestAxis = body->current->worldAxis;
			}
			current.noMoveTime = timeStep;
		}
		else
		{
			bool exceeded = false;
			for( i = 0; i < bodies.Num(); i++ )
			{
				body = bodies[i];
				if( body == masterBody )
				{
					continue;
				}
				translationSqr = ( body->current->worldOrigin - body->atRestOrigin ).LengthSqr();
				rotation = idMath::Fabs( ( body->atRestAxis.Transpose() * body->current->worldAxis ).ToRotation().GetAngle() );
				if( !( translationSqr < Square( 2.5f ) ) || !( rotation < 4.0f ) )
				{
					exceeded = true;
					break;
				}
			}

			if( exceeded )
			{
				for( i = 0; i < bodies.Num(); i++ )
				{
					body = bodies[i];
					if( body == masterBody )
					{
						continue;
					}
					body->atRestOrigin = body->current->worldOrigin;
					body->atRestAxis = body->current->worldAxis;
				}
				current.noMoveTime = 0.0f;
			}
			else
			{
				current.noMoveTime += timeStep;
				if( current.noMoveTime >= windowSec )
				{
					lowDisplacement = true;
					current.noMoveTime = windowSec;
				}
			}
		}

		if( anySupport && allLowEnergy && ( anyContact || allLowAccel ) )
		{
			current.calmTime += timeStep;
		}
		else
		{
			current.calmTime = Max( 0.0f, current.calmTime - 2.0f * timeStep );
		}

		// smooth progressive exponential settle brake once calm >= 1.5 s
		if( current.calmTime >= 1.5f && timeStep > 0.0f && std::isfinite( timeStep ) )
		{
			const float factor = expf( -timeStep / 0.85f );
			if( std::isfinite( factor ) )
			{
				for( i = 0; i < bodies.Num(); i++ )
				{
					body = bodies[i];
					if( body == masterBody )
					{
						continue;
					}
					body->current->spatialVelocity.SubVec3( 0 ) *= factor;
					body->current->spatialVelocity.SubVec3( 1 ) *= factor;
				}
			}
		}

		// never suspend before minActive has elapsed
		const float minActive = Max( minMoveTime, af_ragdollMinActiveTime.GetFloat() );
		if( current.activateTime < minActive )
		{
			return false;
		}

		const float settleTime = Max( 2.0f, af_ragdollSettleTime.GetFloat() );
		if( current.calmTime >= Max( 1.5f, settleTime - 1.5f ) )
		{
			return true;
		}

		if( anySupport && ( anyContact || ( allLowEnergy && allLowAccel ) ) && current.activateTime >= settleTime + 0.2f && lowDisplacement )
		{
			return true;
		}

		return false;
	}

	// if the simulation should never be suspended before a certaint amount of time passed
	if( minMoveTime > 0.0f && current.activateTime < minMoveTime )
	{
		return false;
	}

	// if the simulation should always be suspended after a certain amount time passed
	if( maxMoveTime > 0.0f && current.activateTime > maxMoveTime )
	{
		return true;
	}

	// test if all bodies hardly moved over a period of time
	if( current.noMoveTime == 0.0f )
	{
		for( i = 0; i < bodies.Num(); i++ )
		{
			body = bodies[i];
			body->atRestOrigin = body->current->worldOrigin;
			body->atRestAxis = body->current->worldAxis;
		}
		current.noMoveTime += timeStep;
	}
	else if( current.noMoveTime > noMoveTime )
	{
		current.noMoveTime = 0.0f;
		maxTranslationSqr = 0.0f;
		maxRotation = 0.0f;
		for( i = 0; i < bodies.Num(); i++ )
		{
			body = bodies[i];

			translationSqr = ( body->current->worldOrigin - body->atRestOrigin ).LengthSqr();
			if( translationSqr > maxTranslationSqr )
			{
				maxTranslationSqr = translationSqr;
			}
			rotation = ( body->atRestAxis.Transpose() * body->current->worldAxis ).ToRotation().GetAngle();
			if( rotation > maxRotation )
			{
				maxRotation = rotation;
			}
		}

		if( maxTranslationSqr < Square( noMoveTranslation ) && maxRotation < noMoveRotation )
		{
			// hardly moved over a period of time so the articulated figure may come to rest
			return true;
		}
	}
	else
	{
		current.noMoveTime += timeStep;
	}

	// test if the velocity or acceleration of any body is still too large to come to rest
	for( i = 0; i < bodies.Num(); i++ )
	{
		body = bodies[i];

		if( body->current->spatialVelocity.SubVec3( 0 ).LengthSqr() > Square( suspendVelocity[0] ) )
		{
			return false;
		}
		if( body->current->spatialVelocity.SubVec3( 1 ).LengthSqr() > Square( suspendVelocity[1] ) )
		{
			return false;
		}
		if( body->acceleration.SubVec3( 0 ).LengthSqr() > Square( suspendAcceleration[0] ) )
		{
			return false;
		}
		if( body->acceleration.SubVec3( 1 ).LengthSqr() > Square( suspendAcceleration[1] ) )
		{
			return false;
		}
	}

	// all bodies have a velocity and acceleration small enough to come to rest
	return true;
}

/*
================
idPhysics_AF::Rest
================
*/
void idPhysics_AF::Rest()
{
	int i;

	current.atRest = gameLocal.time;
	current.calmTime = 0.0f;

	for( i = 0; i < bodies.Num(); i++ )
	{
		bodies[i]->current->spatialVelocity.Zero();
		bodies[i]->current->externalForce.Zero();
	}

	self->BecomeInactive( TH_PHYSICS );
}

/*
================
idPhysics_AF::Activate
================
*/
void idPhysics_AF::Activate()
{
	// if the articulated figure was at rest
	if( current.atRest >= 0 )
	{
		// normally gravity is added at the end of a simulation frame
		// if the figure was at rest add gravity here so it is applied this simulation frame
		AddGravity();
		// reset the active time for the max move time
		current.activateTime = 0.0f;
		current.noMoveTime = 0.0f;
		current.calmTime = 0.0f;
	}
	current.atRest = -1;
	self->BecomeActive( TH_PHYSICS );
}

/*
================
idPhysics_AF::PutToRest

  put to rest untill something collides with this physics object
================
*/
void idPhysics_AF::PutToRest()
{
	Rest();
}

/*
================
idPhysics_AF::EnableImpact
================
*/
void idPhysics_AF::EnableImpact()
{
	noImpact = false;
}

/*
================
idPhysics_AF::DisableImpact
================
*/
void idPhysics_AF::DisableImpact()
{
	noImpact = true;
}

/*
================
idPhysics_AF::AddPushVelocity
================
*/
void idPhysics_AF::AddPushVelocity( const idVec6& pushVelocity )
{
	int i;

	if( pushVelocity != vec6_origin )
	{
		for( i = 0; i < bodies.Num(); i++ )
		{
			bodies[i]->current->spatialVelocity += pushVelocity;
		}
	}
}

/*
================
idPhysics_AF::SetClipModel
================
*/
void idPhysics_AF::SetClipModel( idClipModel* model, float density, int id, bool freeOld )
{
}

/*
================
idPhysics_AF::GetClipModel
================
*/
idClipModel* idPhysics_AF::GetClipModel( int id ) const
{
	if( id >= 0 && id < bodies.Num() )
	{
		return bodies[id]->GetClipModel();
	}
	return NULL;
}

/*
================
idPhysics_AF::GetNumClipModels
================
*/
int idPhysics_AF::GetNumClipModels() const
{
	return bodies.Num();
}

/*
================
idPhysics_AF::SetMass
================
*/
void idPhysics_AF::SetMass( float mass, int id )
{
	if( id >= 0 && id < bodies.Num() )
	{
	}
	else
	{
		forceTotalMass = mass;
	}
	SetChanged();
}

/*
================
idPhysics_AF::GetMass
================
*/
float idPhysics_AF::GetMass( int id ) const
{
	if( id >= 0 && id < bodies.Num() )
	{
		return bodies[id]->mass;
	}
	return totalMass;
}

/*
================
idPhysics_AF::SetContents
================
*/
void idPhysics_AF::SetContents( int contents, int id )
{
	int i;

	if( id >= 0 && id < bodies.Num() )
	{
		bodies[id]->GetClipModel()->SetContents( contents );
	}
	else
	{
		for( i = 0; i < bodies.Num(); i++ )
		{
			bodies[i]->GetClipModel()->SetContents( contents );
		}
	}
}

/*
================
idPhysics_AF::GetContents
================
*/
int idPhysics_AF::GetContents( int id ) const
{
	int i, contents;

	if( id >= 0 && id < bodies.Num() )
	{
		return bodies[id]->GetClipModel()->GetContents();
	}
	else
	{
		contents = 0;
		for( i = 0; i < bodies.Num(); i++ )
		{
			contents |= bodies[i]->GetClipModel()->GetContents();
		}
		return contents;
	}
}

/*
================
idPhysics_AF::GetBounds
================
*/
const idBounds& idPhysics_AF::GetBounds( int id ) const
{
	int i;
	static idBounds relBounds;

	if( id >= 0 && id < bodies.Num() )
	{
		return bodies[id]->GetClipModel()->GetBounds();
	}
	else if( !bodies.Num() )
	{
		relBounds.Zero();
		return relBounds;
	}
	else
	{
		relBounds = bodies[0]->GetClipModel()->GetBounds();
		for( i = 1; i < bodies.Num(); i++ )
		{
			idBounds bounds;
			idVec3 origin = ( bodies[i]->GetWorldOrigin() - bodies[0]->GetWorldOrigin() ) * bodies[0]->GetWorldAxis().Transpose();
			idMat3 axis = bodies[i]->GetWorldAxis() * bodies[0]->GetWorldAxis().Transpose();
			bounds.FromTransformedBounds( bodies[i]->GetClipModel()->GetBounds(), origin, axis );
			relBounds += bounds;
		}
		return relBounds;
	}
}

/*
================
idPhysics_AF::GetAbsBounds
================
*/
const idBounds& idPhysics_AF::GetAbsBounds( int id ) const
{
	int i;
	static idBounds absBounds;

	if( id >= 0 && id < bodies.Num() )
	{
		return bodies[id]->GetClipModel()->GetAbsBounds();
	}
	else if( !bodies.Num() )
	{
		absBounds.Zero();
		return absBounds;
	}
	else
	{
		absBounds = bodies[0]->GetClipModel()->GetAbsBounds();
		for( i = 1; i < bodies.Num(); i++ )
		{
			absBounds += bodies[i]->GetClipModel()->GetAbsBounds();
		}
		return absBounds;
	}
}

/*
================
idPhysics_AF::Evaluate
================
*/
bool idPhysics_AF::Evaluate( int timeStepMSec, int endTimeMSec )
{
	float timeStep;

	if( timeScaleRampStart < MS2SEC( endTimeMSec ) && timeScaleRampEnd > MS2SEC( endTimeMSec ) )
	{
		timeStep = MS2SEC( timeStepMSec ) * ( MS2SEC( endTimeMSec ) - timeScaleRampStart ) / ( timeScaleRampEnd - timeScaleRampStart );
	}
	else if( af_timeScale.GetFloat() != 1.0f )
	{
		timeStep = MS2SEC( timeStepMSec ) * af_timeScale.GetFloat();
	}
	else
	{
		timeStep = MS2SEC( timeStepMSec ) * timeScale;
	}
	current.lastTimeStep = timeStep;


	// if the articulated figure changed
	EnsureTreesBuilt();

	// get the new master position
	if( masterBody )
	{
		idVec3 masterOrigin;
		idMat3 masterAxis;
		self->GetMasterPosition( masterOrigin, masterAxis );
		if( current.atRest >= 0 && ( masterBody->current->worldOrigin != masterOrigin || masterBody->current->worldAxis != masterAxis ) )
		{
			Activate();
		}
		masterBody->current->worldOrigin = masterOrigin;
		masterBody->current->worldAxis = masterAxis;
	}

	// if the simulation is suspended because the figure is at rest
	if( current.atRest >= 0 || timeStep <= 0.0f )
	{
		DebugDraw();
		return false;
	}

	gameLocal.aiStats.ragdollsActive++;	//puncho - ai-combat (plans/ai-combat/00-PLAN.md §2.4): an articulated figure simulated this tic (the corpses after a fight)

	// move the af velocity into the frame of a pusher
	AddPushVelocity( -current.pushVelocity );

#ifdef AF_TIMINGS
	timer_total.Start();
#endif

#ifdef AF_TIMINGS
	timer_collision.Start();
#endif

	// evaluate contacts
	EvaluateContacts();

	// setup contact constraints
	SetupContactConstraints();

#ifdef AF_TIMINGS
	timer_collision.Stop();
#endif

	// evaluate constraint equations
	EvaluateConstraints( timeStep );

	// apply friction
	ApplyFriction( timeStep, endTimeMSec );

	// add frame constraints
	AddFrameConstraints();

#ifdef AF_TIMINGS
	int i, numPrimary = 0, numAuxiliary = 0;
	for( i = 0; i < primaryConstraints.Num(); i++ )
	{
		numPrimary += primaryConstraints[i]->J1.GetNumRows();
	}
	for( i = 0; i < auxiliaryConstraints.Num(); i++ )
	{
		numAuxiliary += auxiliaryConstraints[i]->J1.GetNumRows();
	}
	timer_pc.Start();
#endif

	// factor matrices for primary constraints
	PrimaryFactor();

	// calculate forces on bodies after applying primary constraints
	PrimaryForces( timeStep );

#ifdef AF_TIMINGS
	timer_pc.Stop();
	timer_ac.Start();
#endif

	// calculate and apply auxiliary constraint forces
	AuxiliaryForces( timeStep );

#ifdef AF_TIMINGS
	timer_ac.Stop();
#endif

	// evolve current state to next state
	Evolve( timeStep );

	// debug graphics
	DebugDraw();

	// clear external forces on all bodies
	ClearExternalForce();

	// apply contact force to other entities
	ApplyContactForces();

	// remove all frame constraints
	RemoveFrameConstraints();

#ifdef AF_TIMINGS
	timer_collision.Start();
#endif

	// check for collisions between current and next state
	CheckForCollisions( timeStep );

#ifdef AF_TIMINGS
	timer_collision.Stop();
#endif

	// swap the current and next state
	SwapStates();

	// make sure all clip models are disabled in case they were enabled for self collision
	if( selfCollision && !af_skipSelfCollision.GetBool() )
	{
		DisableClip();
	}

	// apply collision impulses
	if( ApplyCollisions( timeStep ) )
	{
		current.atRest = gameLocal.time;
		comeToRest = true;
	}

	// test if the simulation can be suspended because the whole figure is at rest
	if( comeToRest && TestIfAtRest( timeStep ) )
	{
		Rest();
	}
	else
	{
		ActivateContactEntities();
	}

	// add gravitational force
	AddGravity();

	// move the af velocity back into the world frame
	AddPushVelocity( current.pushVelocity );
	current.pushVelocity.Zero();

	if( IsOutsideWorld() )
	{
		gameLocal.Warning( "articulated figure moved outside world bounds for entity '%s' type '%s' at (%s)",
						   self->name.c_str(), self->GetType()->classname, bodies[0]->current->worldOrigin.ToString( 0 ) );
		Rest();
	}

#ifdef AF_TIMINGS
	timer_total.Stop();

	if( af_showTimings.GetInteger() == 1 )
	{
		gameLocal.Printf( "%12s: t %1.4f pc %2d, %1.4f ac %2d %1.4f lcp %1.4f cd %1.4f\n",
						  self->name.c_str(),
						  timer_total.Milliseconds(),
						  numPrimary, timer_pc.Milliseconds(),
						  numAuxiliary, timer_ac.Milliseconds() - timer_lcp.Milliseconds(),
						  timer_lcp.Milliseconds(), timer_collision.Milliseconds() );
	}
	else if( af_showTimings.GetInteger() == 2 )
	{
		numArticulatedFigures++;
		if( endTimeMSec > af_lastTimerReset )
		{
			gameLocal.Printf( "af %d: t %1.4f pc %2d, %1.4f ac %2d %1.4f lcp %1.4f cd %1.4f\n",
							  numArticulatedFigures,
							  timer_total.Milliseconds(),
							  numPrimary, timer_pc.Milliseconds(),
							  numAuxiliary, timer_ac.Milliseconds() - timer_lcp.Milliseconds(),
							  timer_lcp.Milliseconds(), timer_collision.Milliseconds() );
		}
	}

	if( endTimeMSec > af_lastTimerReset )
	{
		af_lastTimerReset = endTimeMSec;
		numArticulatedFigures = 0;
		timer_total.Clear();
		timer_pc.Clear();
		timer_ac.Clear();
		timer_collision.Clear();
		timer_lcp.Clear();
	}
#endif

	return true;
}

/*
================
idPhysics_AF::UpdateTime
================
*/
void idPhysics_AF::UpdateTime( int endTimeMSec )
{
}

/*
================
idPhysics_AF::GetTime
================
*/
int idPhysics_AF::GetTime() const
{
	return gameLocal.time;
}
