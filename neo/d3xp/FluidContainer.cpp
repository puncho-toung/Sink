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

#include <cmath>
#include "Game_local.h"
#include "FluidContainer_local.h"
#include "physics/Physics_SJWorld.h"

namespace
{
const idMaterial*		g_containerLiquidMats[SJ_NUM_LIQUID_ELEMS] = {};

// ---------------------------------------------------------------------------
// Decl & Serialization Helpers
// ---------------------------------------------------------------------------
void EnsureImplicitContainerEntityDef( const char* name, const char* spawnclass, const char* declText )
{
	if( declManager == NULL || name == NULL || declText == NULL )
	{
		return;
	}

	const idDeclEntityDef* existing = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, name, false ) );
	if( existing == NULL )
	{
		const idDecl* decl = declManager->FindDeclWithoutParsing( DECL_ENTITYDEF, name, true );
		if( decl == NULL )
		{
			const int count = declManager->GetNumDecls( DECL_ENTITYDEF );
			if( count > 0 )
			{
				decl = declManager->DeclByIndex( DECL_ENTITYDEF, count - 1, false );
			}
		}
		if( decl != NULL && idStr::Icmp( decl->GetName(), name ) == 0 )
		{
			const_cast<idDecl*>( decl )->SetText( declText );
		}
		existing = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, name, false ) );
	}

	if( existing != NULL && existing->IsImplicit() )
	{
		const char* curSpawnClass = existing->dict.GetString( "spawnclass", "" );
		const bool spawnClassMismatch = ( spawnclass != NULL && spawnclass[0] != '\0' && idStr::Icmp( curSpawnClass, spawnclass ) != 0 );
		if( existing->GetState() == DS_DEFAULTED || spawnClassMismatch )
		{
			idDeclEntityDef* mutableDecl = const_cast<idDeclEntityDef*>( existing );
			mutableDecl->SetText( declText );
			mutableDecl->Invalidate();
			mutableDecl->EnsureNotPurged();
		}
	}
}

const char* GetContainerLiquidMaterialName( sjFluidElement_t elem )
{
	switch( elem )
	{
		case SJ_ELEM_SLIME:	return "_sj_fluid_slime";
		case SJ_ELEM_BLOOD:	return "_sj_fluid_blood";
		case SJ_ELEM_OIL:	return "_sj_fluid_oil";
		case SJ_ELEM_LAVA:	return "_sj_fluid_lava";
		case SJ_ELEM_WATER:
		default:			return "_sj_fluid_water";
	}
}

const idMaterial* GetCachedContainerLiquidMaterial( sjFluidElement_t elem )
{
	const int idx = ( elem >= 0 && elem < SJ_NUM_LIQUID_ELEMS ) ? static_cast<int>( elem ) : static_cast<int>( SJ_ELEM_WATER );
	if( ( g_containerLiquidMats[idx] == NULL || g_containerLiquidMats[idx]->GetState() == DS_DEFAULTED ) && declManager != NULL )
	{
		SJ_FluidInitDecls();
		g_containerLiquidMats[idx] = declManager->FindMaterial( GetContainerLiquidMaterialName( static_cast<sjFluidElement_t>( idx ) ), true );
	}
	return g_containerLiquidMats[idx];
}

} // namespace

void FC_ClearContainerLiquidMaterials()
{
	for( int i = 0; i < SJ_NUM_LIQUID_ELEMS; ++i )
	{
		g_containerLiquidMats[i] = NULL;
	}
}

// ---------------------------------------------------------------------------
// Shared Fluid Mass, Hysteresis, Slosh ODE, Hollow Compound & Splash Helpers
// ---------------------------------------------------------------------------
float FC_ComputeFluidMassLb( sjFluidElement_t elem, int64_t volumeQ )
{
	if( volumeQ <= 0 || elem < 0 || elem >= SJ_NUM_LIQUID_ELEMS )
	{
		return 0.0f;
	}
	const double volumeU3 = double( volumeQ ) / double( SJ_FLUID_Q_PER_U3 );
	const float rhoLbPerU3 = SJ_FluidGetElementSpec( elem ).relDensity * SJ_WATER_LB_PER_U3;
	return float( volumeU3 * double( rhoLbPerU3 ) );
}

bool FC_ShouldUpdateDynamicMass( float totalMassLb, float appliedMassLb, float emptyMassLb, int64_t volumeQ, int64_t capacityQ, bool forceUpdate )
{
	if( forceUpdate )
	{
		return true;
	}
	if( volumeQ == 0 && appliedMassLb > emptyMassLb + 1.0e-3f )
	{
		return true;
	}
	if( volumeQ == capacityQ && idMath::Fabs( totalMassLb - appliedMassLb ) > 1.0e-3f )
	{
		return true;
	}
	return idMath::Fabs( totalMassLb - appliedMassLb ) >= SJ_CONTAINER_MASS_HYSTERESIS_LB;
}

void FC_ComputeHollowPartBoxes( float rimRadiusU, float rimHeightU, float localBottomZ, idBounds outBoxes[SJ_CONTAINER_HOLLOW_PART_COUNT] )
{
	const float r = Max( 2.0f, rimRadiusU );
	const float h = Max( 4.0f, rimHeightU );
	const float t = Min( SJ_CONTAINER_WALL_THICKNESS_U, 0.25f * r );
	const float minX = -r;
	const float maxX = r;
	const float minY = -r;
	const float maxY = r;
	const float botZ = localBottomZ;
	const float topZ = localBottomZ + h;
	const float wallBotZ = botZ + t;

	// Part 0: bottom plate; Parts 1..4: -X, +X, -Y, +Y perimeter walls (non-overlapping).
	outBoxes[0] = idBounds( idVec3( minX, minY, botZ ), idVec3( maxX, maxY, wallBotZ ) );
	outBoxes[1] = idBounds( idVec3( minX, minY, wallBotZ ), idVec3( minX + t, maxY, topZ ) );
	outBoxes[2] = idBounds( idVec3( maxX - t, minY, wallBotZ ), idVec3( maxX, maxY, topZ ) );
	outBoxes[3] = idBounds( idVec3( minX + t, minY, wallBotZ ), idVec3( maxX - t, minY + t, topZ ) );
	outBoxes[4] = idBounds( idVec3( minX + t, maxY - t, wallBotZ ), idVec3( maxX - t, maxY, topZ ) );
}

bool FC_TraceLocalBoxes(
	const idBounds* boxes,
	int boxCount,
	const idVec3& org,
	const idMat3& axis,
	int entityNumber,
	const idVec3& start,
	const idVec3& end,
	int contentMask,
	trace_t& results )
{
	memset( &results, 0, sizeof( results ) );
	results.fraction = 1.0f;
	results.endpos = end;

	if( boxes == NULL || boxCount <= 0 || ( contentMask & ( CONTENTS_SOLID | CONTENTS_MOVEABLECLIP ) ) == 0 )
	{
		return false;
	}

	const idMat3 axisT = axis.Transpose();
	const idVec3 localStart = ( start - org ) * axisT;
	const idVec3 localEnd = ( end - org ) * axisT;
	const idVec3 delta = localEnd - localStart;

	float bestT = 2.0f;
	int bestPart = -1;
	int bestAxis = -1;
	int bestSign = 0;
	bool bestStartSolid = false;

	for( int i = 0; i < boxCount; ++i )
	{
		const idBounds& b = boxes[i];
		if( b.ContainsPoint( localStart ) )
		{
			bestT = 0.0f;
			bestPart = i;
			bestStartSolid = true;
			break;
		}

		float tMin = 0.0f;
		float tMax = 1.0f;
		int hitAxis = -1;
		int hitSign = 0;
		bool missed = false;

		for( int k = 0; k < 3; ++k )
		{
			if( idMath::Fabs( delta[k] ) <= 1.0e-8f )
			{
				if( localStart[k] < b[0][k] || localStart[k] > b[1][k] )
				{
					missed = true;
					break;
				}
			}
			else
			{
				const float invD = 1.0f / delta[k];
				float t1 = ( b[0][k] - localStart[k] ) * invD;
				float t2 = ( b[1][k] - localStart[k] ) * invD;
				int n1 = -1;
				int n2 = 1;
				if( t1 > t2 )
				{
					const float tmpT = t1; t1 = t2; t2 = tmpT;
					const int tmpN = n1; n1 = n2; n2 = tmpN;
				}
				if( t1 > tMin )
				{
					tMin = t1;
					hitAxis = k;
					hitSign = n1;
				}
				if( t2 < tMax )
				{
					tMax = t2;
				}
				if( tMin > tMax )
				{
					missed = true;
					break;
				}
			}
		}

		if( !missed && hitAxis >= 0 && tMin >= 0.0f && tMin <= 1.0f && tMin < bestT )
		{
			bestT = tMin;
			bestPart = i;
			bestAxis = hitAxis;
			bestSign = hitSign;
		}
	}

	if( bestPart < 0 )
	{
		return false;
	}

	results.fraction = bestT;
	results.endpos = start + ( end - start ) * bestT;
	if( bestStartSolid )
	{
		results.fraction = 0.0f;
		results.endpos = start;
		idVec3 dir = end - start;
		if( dir.Normalize() > 1.0e-5f )
		{
			results.c.normal = -dir;
		}
		else
		{
			results.c.normal = axis[2];
		}
	}
	else
	{
		idVec3 localNormal( 0.0f, 0.0f, 0.0f );
		localNormal[bestAxis] = float( bestSign );
		results.c.normal = localNormal * axis;
		results.c.normal.Normalize();
	}
	results.c.point = results.endpos;
	results.c.dist = results.c.point * results.c.normal;
	results.c.entityNum = entityNumber;
	results.c.id = bestPart;
	results.c.contents = CONTENTS_SOLID | CONTENTS_MOVEABLECLIP;
	results.c.type = CONTACT_TRMVERTEX;
	return true;
}

void FC_ComputeHydrostaticEquilibrium( const idMat3& axis, const idVec3& gravity, float& outThetaEqX, float& outThetaEqY )
{
	idVec3 grav = gravity;
	if( !std::isfinite( grav.x ) || !std::isfinite( grav.y ) || !std::isfinite( grav.z ) || grav.LengthSqr() < 1.0f )
	{
		grav.Set( 0.0f, 0.0f, -1066.0f );
	}
	const idVec3 aGravOnlyLocal = ( -grav ) * axis.Transpose();
	const float maxRad = DEG2RAD( SJ_CONTAINER_MAX_SLOSH_DEG );
	const float aZ = aGravOnlyLocal.z;
	if( aZ <= 0.0f )
	{
		const float xyLen = idMath::Sqrt( aGravOnlyLocal.x * aGravOnlyLocal.x + aGravOnlyLocal.y * aGravOnlyLocal.y );
		if( xyLen > 1.0e-4f )
		{
			outThetaEqX = ( -aGravOnlyLocal.x / xyLen ) * maxRad;
			outThetaEqY = ( -aGravOnlyLocal.y / xyLen ) * maxRad;
		}
		else
		{
			outThetaEqX = 0.0f;
			outThetaEqY = 0.0f;
		}
	}
	else
	{
		outThetaEqX = idMath::ClampFloat( -maxRad, maxRad, std::atan2( -aGravOnlyLocal.x, aZ ) );
		outThetaEqY = idMath::ClampFloat( -maxRad, maxRad, std::atan2( -aGravOnlyLocal.y, aZ ) );
		const float rad = idMath::Sqrt( outThetaEqX * outThetaEqX + outThetaEqY * outThetaEqY );
		if( rad > maxRad && rad > 1.0e-6f )
		{
			const float scale = maxRad / rad;
			outThetaEqX *= scale;
			outThetaEqY *= scale;
		}
	}
}

static void ComputeContainerDischargeRates(
	float rimRadiusU,
	float rimHeightU,
	float fillFrac,
	float thetaX,
	float thetaY,
	float axisUpZ,
	float gMag,
	float viscosity,
	float& outOverWeir,
	double& outWeirU3PerSec,
	double& outOrifU3PerSec )
{
	outOverWeir = 0.0f;
	outWeirU3PerSec = 0.0;
	outOrifU3PerSec = 0.0;

	const float wallT = Min( SJ_CONTAINER_WALL_THICKNESS_U, 0.25f * rimRadiusU );
	const float innerR = Max( 1.0f, rimRadiusU - wallT );
	const float hFill = Max( 0.0f, fillFrac * rimHeightU );
	const float radTilt = idMath::Sqrt( thetaX * thetaX + thetaY * thetaY );
	const float sinR = std::sin( radTilt );
	const float cosR = std::cos( radTilt );
	const float viscScale = std::pow( Max( 1.0f, viscosity ), -0.35f );

	// 1. Singularity-free unit-normal Francis weir discharge (zero tan() singularity up to 90 deg).
	const float lipTol = SJ_CONTAINER_LIP_TOLERANCE_U * Max( 0.0f, cosR );
	const float overWeir = ( hFill - rimHeightU ) * cosR + innerR * sinR - lipTol;
	outOverWeir = overWeir;
	if( overWeir > 0.0f )
	{
		const float head = Min( overWeir, innerR + rimHeightU );
		const float cosHalfArc = idMath::ClampFloat( -1.0f, 1.0f, 1.0f - head / innerR );
		const float lWet = 2.0f * innerR * std::acos( cosHalfArc );
		constexpr float kWeirCd = 0.42f;
		outWeirU3PerSec = double( kWeirCd * lWet * idMath::Sqrt( 2.0f * gMag ) * head * idMath::Sqrt( head ) * viscScale );
	}

	// 2. Monotonic full-mouth Torricelli inverted orifice discharge for axis[2].z < 0.05f.
	const float invFrac = idMath::ClampFloat( 0.0f, 1.0f, ( 0.05f - axisUpZ ) / 1.05f );
	if( invFrac > 0.0f && hFill > 0.0f )
	{
		constexpr float kOrifCd = 0.55f;
		const float mouthArea = idMath::PI * innerR * innerR;
		const float vTorr = idMath::Sqrt( 2.0f * gMag * Max( 0.5f, hFill ) );
		outOrifU3PerSec = double( kOrifCd * mouthArea * vTorr * invFrac * viscScale );
	}
}

void FC_StepContainerSloshODE(
	const sjSloshStepParams_t& params,
	const idVec3& origin,
	const idMat3& axis,
	const idVec3& linVel,
	const idVec3& angVel,
	const idVec3& gravity,
	float dtSec,
	idVec3& prevLinVel,
	idVec3& prevAngVel,
	bool& velHistoryValid,
	float& thetaX,
	float& thetaY,
	float& omegaX,
	float& omegaY,
	int64_t& volumeQ,
	bool& isBurning,
	sjSloshStepOutput_t& out )
{
	out = sjSloshStepOutput_t{};
	if( !std::isfinite( dtSec ) || dtSec <= 0.0f )
	{
		return;
	}
	dtSec = idMath::ClampFloat( 0.0f, 0.05f, dtSec );

	if( volumeQ <= 0 || params.shattered )
	{
		thetaX = 0.0f;
		thetaY = 0.0f;
		omegaX = 0.0f;
		omegaY = 0.0f;
		prevLinVel = linVel;
		prevAngVel = angVel;
		velHistoryValid = true;
		return;
	}

	if( !velHistoryValid )
	{
		prevLinVel = linVel;
		prevAngVel = angVel;
		velHistoryValid = true;
	}

	idVec3 aLinWorld = ( linVel - prevLinVel ) / dtSec;
	idVec3 alphaWorld = ( angVel - prevAngVel ) / dtSec;
	prevLinVel = linVel;
	prevAngVel = angVel;

	if( !std::isfinite( aLinWorld.x ) || !std::isfinite( aLinWorld.y ) || !std::isfinite( aLinWorld.z ) )
	{
		aLinWorld.Zero();
	}
	else
	{
		const float aLen = aLinWorld.Length();
		if( aLen > SJ_CONTAINER_MAX_LIN_ACCEL )
		{
			aLinWorld *= ( SJ_CONTAINER_MAX_LIN_ACCEL / aLen );
		}
	}

	if( !std::isfinite( alphaWorld.x ) || !std::isfinite( alphaWorld.y ) || !std::isfinite( alphaWorld.z ) )
	{
		alphaWorld.Zero();
	}
	else
	{
		const float alphaLen = alphaWorld.Length();
		if( alphaLen > SJ_CONTAINER_MAX_ANG_ACCEL )
		{
			alphaWorld *= ( SJ_CONTAINER_MAX_ANG_ACCEL / alphaLen );
		}
	}

	idVec3 grav = gravity;
	if( !std::isfinite( grav.x ) || !std::isfinite( grav.y ) || !std::isfinite( grav.z ) || grav.LengthSqr() < 1.0f )
	{
		grav.Set( 0.0f, 0.0f, -1066.0f );
	}

	const idMat3 axisT = axis.Transpose();
	const idVec3 aEffWorld = aLinWorld - grav;
	const idVec3 aLocal = aEffWorld * axisT;
	const idVec3 alphaLocal = alphaWorld * axisT;
	const idVec3 omegaLocal = angVel * axisT;

	const float fillFrac = ( params.capacityQ > 0 )
		? idMath::ClampFloat( 0.0f, 1.0f, float( double( volumeQ ) / double( params.capacityQ ) ) )
		: 0.0f;
	const float wallT = Min( SJ_CONTAINER_WALL_THICKNESS_U, 0.25f * params.rimRadiusU );
	const float innerR = Max( 1.5f, params.rimRadiusU - wallT );
	const float hFill = fillFrac * params.rimHeightU;
	const float hEff = Max( 0.35f, hFill );
	const float gMag = Max( 200.0f, grav.Length() );
	const sjFluidElementSpec_t& spec = SJ_FluidGetElementSpec( params.element );

	// NM-3: Shallow-water dispersion natural frequency (increases monotonically with depth h).
	constexpr float kSloshMode1 = 1.70f;
	const float omegaDisp = idMath::Sqrt( ( gMag / innerR ) * kSloshMode1 * std::tanh( kSloshMode1 * hEff / innerR ) );
	const float omega0 = ( params.sloshNaturalFreqHz > 0.0f )
		? ( idMath::TWO_PI * idMath::ClampFloat( 0.5f, 25.0f, params.sloshNaturalFreqHz ) )
		: idMath::ClampFloat( 3.0f, 32.0f, omegaDisp );
	const float kRestore = omega0 * omega0;
	const float invLeff = kRestore / gMag;
	const float zeta = idMath::ClampFloat( 0.08f, 0.95f, params.sloshDampingRatio * idMath::Sqrt( Max( 1.0f, spec.viscosity ) ) );

	// NM-2: Full non-inertial acceleration at Housner modal centroid (Euler + centrifugal) + direct frame rotation.
	constexpr float kBessel1 = 1.8411838f;
	const float zModalLocal = params.localBottomZ + hFill
		- ( innerR / kBessel1 ) * std::tanh( kBessel1 * hFill / ( 2.0f * innerR ) );
	const float comLocalZ = params.hasAppliedComLocalZ
		? params.appliedComLocalZ
		: ( params.localBottomZ + 0.5f * params.rimHeightU );
	const idVec3 rRel( 0.0f, 0.0f, zModalLocal - comLocalZ );

	idVec3 aFluidLocal = aLocal + alphaLocal.Cross( rRel ) + omegaLocal.Cross( omegaLocal.Cross( rRel ) );
	if( !std::isfinite( aFluidLocal.x ) || !std::isfinite( aFluidLocal.y ) || !std::isfinite( aFluidLocal.z ) )
	{
		aFluidLocal = aLocal;
	}
	else
	{
		const float aFluidLen = aFluidLocal.Length();
		if( aFluidLen > SJ_CONTAINER_MAX_LIN_ACCEL )
		{
			aFluidLocal *= ( SJ_CONTAINER_MAX_LIN_ACCEL / aFluidLen );
		}
	}

	const float angDriveX =  alphaLocal.y;
	const float angDriveY = -alphaLocal.x;

	// NM-1: Exact cos(theta) drive projection and aZPos restoring modulation with viscous floor in free-fall.
	const float aZPos = Max( 0.0f, aFluidLocal.z );
	const float omegaInst = idMath::Sqrt( Max( 0.0f, aZPos * invLeff ) );
	const float dampCoeff = 2.0f * zeta * Max( omegaInst, 0.25f * omega0 );

	const float maxRad = DEG2RAD( SJ_CONTAINER_MAX_SLOSH_DEG );
	const float h = dtSec / float( SJ_CONTAINER_MAX_SLOSH_SUBSTEPS );
	const float dYaw = -idMath::ClampFloat( -SJ_CONTAINER_MAX_OMEGA, SJ_CONTAINER_MAX_OMEGA, omegaLocal.z ) * h;
	const bool applyYawPrecession = ( idMath::Fabs( dYaw ) > 1.0e-6f );
	const float cosYaw = applyYawPrecession ? std::cos( dYaw ) : 1.0f;
	const float sinYaw = applyYawPrecession ? std::sin( dYaw ) : 0.0f;

	for( int s = 0; s < SJ_CONTAINER_MAX_SLOSH_SUBSTEPS; ++s )
	{
		if( applyYawPrecession )
		{
			const float tx = thetaX * cosYaw - thetaY * sinYaw;
			const float ty = thetaX * sinYaw + thetaY * cosYaw;
			const float wx = omegaX * cosYaw - omegaY * sinYaw;
			const float wy = omegaX * sinYaw + omegaY * cosYaw;
			thetaX = tx;
			thetaY = ty;
			omegaX = wx;
			omegaY = wy;
		}

		const float cX = std::cos( thetaX );
		const float sX = std::sin( thetaX );
		const float cY = std::cos( thetaY );
		const float sY = std::sin( thetaY );
		const float accX = ( -aFluidLocal.x * cX - aZPos * sX ) * invLeff + angDriveX - dampCoeff * omegaX;
		const float accY = ( -aFluidLocal.y * cY - aZPos * sY ) * invLeff + angDriveY - dampCoeff * omegaY;

		omegaX = idMath::ClampFloat( -SJ_CONTAINER_MAX_OMEGA, SJ_CONTAINER_MAX_OMEGA, omegaX + accX * h );
		omegaY = idMath::ClampFloat( -SJ_CONTAINER_MAX_OMEGA, SJ_CONTAINER_MAX_OMEGA, omegaY + accY * h );

		thetaX += omegaX * h;
		thetaY += omegaY * h;

		const float rad = idMath::Sqrt( thetaX * thetaX + thetaY * thetaY );
		if( rad > maxRad && rad > 1.0e-6f )
		{
			const float nx = thetaX / rad;
			const float ny = thetaY / rad;
			thetaX = nx * maxRad;
			thetaY = ny * maxRad;
			const float radialOmega = omegaX * nx + omegaY * ny;
			if( radialOmega > 0.0f )
			{
				omegaX -= radialOmega * nx;
				omegaY -= radialOmega * ny;
			}
		}
	}

	if( !std::isfinite( thetaX ) || !std::isfinite( thetaY ) || !std::isfinite( omegaX ) || !std::isfinite( omegaY ) )
	{
		thetaX = thetaY = omegaX = omegaY = 0.0f;
	}

	// NM-5: Housner convective lateral shear force + reaction torque bounded by exact slosh-oscillator energy passivity.
	float thetaEqX = 0.0f;
	float thetaEqY = 0.0f;
	FC_ComputeHydrostaticEquilibrium( axis, grav, thetaEqX, thetaEqY );
	const float deltaX = thetaX - thetaEqX;
	const float deltaY = thetaY - thetaEqY;
	const float fluidMassLb = FC_ComputeFluidMassLb( params.element, volumeQ );
	const float sloshMag = idMath::Fabs( deltaX ) + idMath::Fabs( deltaY ) + idMath::Fabs( omegaX ) + idMath::Fabs( omegaY );
	if( !params.atRest && fluidMassLb > 0.0f && sloshMag > 0.03f &&
		( linVel.LengthSqr() > 1.0f || angVel.LengthSqr() > 0.01f ) )
	{
		const float aspect = hFill / Max( 1.0f, innerR );
		const float m1Frac = idMath::ClampFloat( 0.15f, 0.70f, 0.455f * ( 1.0f / Max( 0.35f, aspect ) ) * std::tanh( kBessel1 * aspect ) );
		const float m1Lb = fluidMassLb * m1Frac;
		const float armU = 0.45f * innerR;
		const float kSpring = 0.35f * gMag;
		const float kVisc = 0.20f * omega0 * innerR;

		const float fxTerm = kSpring * std::sin( deltaX ) + kVisc * omegaX;
		const float fyTerm = kSpring * std::sin( deltaY ) + kVisc * omegaY;

		idVec3 forceWorld = idVec3( m1Lb * fxTerm, m1Lb * fyTerm, 0.0f ) * axis;
		idVec3 torqueWorld = idVec3( -m1Lb * armU * fyTerm, m1Lb * armU * fxTerm, 0.0f ) * axis;

		const float maxForce = 0.30f * fluidMassLb * gMag;
		const float fLen = forceWorld.Length();
		if( fLen > maxForce && fLen > 1.0e-4f )
		{
			forceWorld *= ( maxForce / fLen );
		}

		const float maxTorque = 0.30f * fluidMassLb * gMag * armU;
		const float tLen = torqueWorld.Length();
		if( tLen > maxTorque && tLen > 1.0e-4f )
		{
			torqueWorld *= ( maxTorque / tLen );
		}

		const float lEffModal = gMag / Max( 1.0f, kRestore );
		const float omegaSq = omegaX * omegaX + omegaY * omegaY;
		const float deltaRad = Min( maxRad, idMath::Sqrt( deltaX * deltaX + deltaY * deltaY ) );
		const float keSlosh = 0.5f * m1Lb * lEffModal * lEffModal * omegaSq;
		const float peSlosh = m1Lb * gMag * lEffModal * ( 1.0f - std::cos( deltaRad ) );
		const float eSlosh = keSlosh + peSlosh;
		const float maxWorkBudget = Min( 0.25f * eSlosh, 0.50f * keSlosh );

		const float dWForce = Max( 0.0f, ( forceWorld * linVel ) * dtSec );
		const float dWTorque = Max( 0.0f, ( torqueWorld * angVel ) * dtSec );
		const float dWPos = dWForce + dWTorque;
		if( dWPos > maxWorkBudget )
		{
			const float budgetScale = ( maxWorkBudget > 1.0e-5f && dWPos > 1.0e-5f ) ? ( maxWorkBudget / dWPos ) : 0.0f;
			if( dWForce > 0.0f )
			{
				forceWorld *= budgetScale;
			}
			if( dWTorque > 0.0f )
			{
				torqueWorld *= budgetScale;
			}
		}

		const float dWActual = Max( 0.0f, ( forceWorld * linVel + torqueWorld * angVel ) * dtSec );
		if( dWActual > 0.0f && keSlosh > 1.0e-5f )
		{
			const float dampScale = idMath::Sqrt( Max( 0.0f, 1.0f - dWActual / keSlosh ) );
			omegaX *= dampScale;
			omegaY *= dampScale;
		}

		if( forceWorld.LengthSqr() > 1.0f )
		{
			out.reactionForceWorld = forceWorld;
			out.hasForce = true;
		}
		if( torqueWorld.LengthSqr() > 1.0f )
		{
			out.reactionTorqueWorld = torqueWorld;
			out.hasTorque = true;
		}
	}

	// NM-4: Singularity-free Francis weir + monotonic inverted Torricelli orifice discharge.
	if( params.openTop && volumeQ > 0 )
	{
		float overWeir = 0.0f;
		double qWeirU3PerSec = 0.0;
		double qOrifU3PerSec = 0.0;
		ComputeContainerDischargeRates(
			params.rimRadiusU, params.rimHeightU, fillFrac,
			thetaX, thetaY, axis[2].z, gMag, spec.viscosity,
			overWeir, qWeirU3PerSec, qOrifU3PerSec );

		const double qTotalU3PerSec = Max( qWeirU3PerSec, qOrifU3PerSec );
		if( qTotalU3PerSec > 0.0 )
		{
			int64_t spillQ = static_cast<int64_t>( qTotalU3PerSec * double( SJ_FLUID_Q_PER_U3 ) * double( dtSec ) + 0.5 );
			if( spillQ < 1 )
			{
				spillQ = 1;
			}
			if( spillQ > volumeQ )
			{
				spillQ = volumeQ;
			}
			volumeQ -= spillQ;
			if( volumeQ <= 0 )
			{
				volumeQ = 0;
				isBurning = false;
			}

			const float orifBlend = ( qOrifU3PerSec > qWeirU3PerSec && qOrifU3PerSec > 0.0 )
				? idMath::ClampFloat( 0.0f, 1.0f, ( -axis[2].z - 0.1f ) / 0.75f )
				: 0.0f;

			idVec3 outLocal( std::sin( thetaX ), std::sin( thetaY ), 0.0f );
			if( outLocal.Normalize() < 1.0e-4f )
			{
				const idVec3 downLocal = grav * axisT;
				outLocal.Set( downLocal.x, downLocal.y, 0.0f );
				if( outLocal.Normalize() < 1.0e-4f )
				{
					outLocal.Set( 1.0f, 0.0f, 0.0f );
				}
			}

			const float lipR = innerR * ( 1.0f - orifBlend );
			const idVec3 rimLocal( outLocal.x * lipR, outLocal.y * lipR, params.localBottomZ + params.rimHeightU );
			idVec3 outWorld = outLocal * axis;
			outWorld.Normalize();

			const float viscScale = std::pow( Max( 1.0f, spec.viscosity ), -0.35f );
			const float weirSpeed = 45.0f + 60.0f * ( Max( 0.0f, overWeir ) / Max( 1.0f, params.rimHeightU ) );
			const idVec3 weirEjectVel = outWorld * weirSpeed;
			const float torrSpeed = 0.5f * idMath::Sqrt( 2.0f * gMag * Max( 0.5f, hFill ) ) * viscScale;
			const idVec3 mouthEjectVel = axis[2] * torrSpeed;
			const idVec3 ejectVel = weirEjectVel * ( 1.0f - orifBlend ) + mouthEjectVel * orifBlend;

			out.spillQ = spillQ;
			out.spillPos = origin + rimLocal * axis;
			out.spillVel = linVel + ejectVel;
		}
	}
}

// ---------------------------------------------------------------------------
// Implicit EntityDef Registration
// ---------------------------------------------------------------------------

void SJ_ContainerRegisterImplicitEntityDefs()
{
	static const char* const funcFluidContainerText =
		"entityDef func_fluid_container\n"
		"{\n"
		"\t\"spawnclass\"\t\t\t\"idFluidContainer\"\n"
		"\t\"element\"\t\t\t\"water\"\n"
		"\t\"capacity_gal\"\t\t\t\"4.0\"\n"
		"\t\"initial_fill_pct\"\t\t\"0.75\"\n"
		"\t\"empty_mass\"\t\t\t\"5.0\"\n"
		"\t\"rim_radius\"\t\t\t\"8.0\"\n"
		"\t\"rim_height\"\t\t\t\"14.0\"\n"
		"\t\"open_top\"\t\t\t\"1\"\n"
		"\t\"hollow_compound\"\t\t\"1\"\n"
		"\t\"breakable\"\t\t\t\"0\"\n"
		"\t\"glass_health\"\t\t\t\"15\"\n"
		"\t\"impact_shatter_speed\"\t\"260.0\"\n"
		"\t\"bouncyness\"\t\t\t\"0.05\"\n"
		"\t\"friction\"\t\t\t\"0.6\"\n"
		"}\n";

	static const char* const moveableFluidContainerText =
		"entityDef moveable_fluid_container\n"
		"{\n"
		"\t\"inherit\"\t\t\t\"func_fluid_container\"\n"
		"}\n";

	static const char* const moveableAcidFlaskText =
		"entityDef moveable_acid_flask\n"
		"{\n"
		"\t\"inherit\"\t\t\t\t\"func_fluid_container\"\n"
		"\t\"element\"\t\t\t\t\"slime\"\n"
		"\t\"capacity_gal\"\t\t\t\"1.0\"\n"
		"\t\"initial_fill_pct\"\t\t\"0.9\"\n"
		"\t\"empty_mass\"\t\t\t\"2.0\"\n"
		"\t\"rim_radius\"\t\t\t\"4.5\"\n"
		"\t\"rim_height\"\t\t\t\"9.0\"\n"
		"\t\"open_top\"\t\t\t\t\"0\"\n"
		"\t\"hollow_compound\"\t\t\"0\"\n"
		"\t\"breakable\"\t\t\t\t\"1\"\n"
		"\t\"glass_health\"\t\t\t\"8\"\n"
		"\t\"health\"\t\t\t\t\"8\"\n"
		"\t\"impact_shatter_speed\"\t\"200.0\"\n"
		"}\n";

	static const char* const funcFluidScaleText =
		"entityDef func_fluid_scale\n"
		"{\n"
		"\t\"spawnclass\"\t\t\t\"idFuncFluidScale\"\n"
		"\t\"min_fill_pct\"\t\t\t\"0.75\"\n"
		"\t\"min_volume_q\"\t\t\t\"0\"\n"
		"\t\"min_weight_lb\"\t\t\t\"0\"\n"
		"\t\"element\"\t\t\t\t\"\"\n"
		"}\n";

	static const char* const infoFluidGoalText =
		"entityDef info_fluid_goal\n"
		"{\n"
		"\t\"spawnclass\"\t\t\t\"idInfoFluidGoal\"\n"
		"\t\"goal_radius\"\t\t\t\"48.0\"\n"
		"\t\"target_gal\"\t\t\t\"2.0\"\n"
		"\t\"accept_containers\"\t\"1\"\n"
		"\t\"accept_world_grid\"\t\"1\"\n"
		"}\n";

	EnsureImplicitContainerEntityDef( "func_fluid_container", "idFluidContainer", funcFluidContainerText );
	EnsureImplicitContainerEntityDef( "moveable_fluid_container", "idFluidContainer", moveableFluidContainerText );
	EnsureImplicitContainerEntityDef( "moveable_acid_flask", "idFluidContainer", moveableAcidFlaskText );
	EnsureImplicitContainerEntityDef( "func_fluid_scale", "idFuncFluidScale", funcFluidScaleText );
	EnsureImplicitContainerEntityDef( "info_fluid_goal", "idInfoFluidGoal", infoFluidGoalText );
}

// ---------------------------------------------------------------------------
// Script Events & idFluidContainer
// ---------------------------------------------------------------------------

const idEventDef EV_Container_GetVolume( "getContainerVolume", NULL, 'f' );
const idEventDef EV_Container_GetFillFraction( "getContainerFillFraction", NULL, 'f' );
const idEventDef EV_Container_GetElement( "getContainerElement", NULL, 's' );
const idEventDef EV_Container_SetVolume( "setContainerVolume", "f" );

CLASS_DECLARATION( idMoveable, idFluidContainer )
	EVENT( EV_Container_GetVolume,			idFluidContainer::Event_GetContainerVolume )
	EVENT( EV_Container_GetFillFraction,	idFluidContainer::Event_GetContainerFillFraction )
	EVENT( EV_Container_GetElement,			idFluidContainer::Event_GetContainerElement )
	EVENT( EV_Container_SetVolume,			idFluidContainer::Event_SetContainerVolume )
END_CLASS

idFluidContainer::idFluidContainer() :
	element( SJ_ELEM_WATER ),
	volumeQ( 0 ),
	capacityQ( 4 * SJ_FLUID_Q_PER_GALLON ),
	spawnElement( SJ_ELEM_WATER ),
	spawnVolumeQ( 0 ),
	spawnBurning( false ),
	emptyMassLb( 5.0f ),
	appliedMassLb( 5.0f ),
	appliedComLocal( vec3_zero ),
	rimRadiusU( 8.0f ),
	rimHeightU( 14.0f ),
	localBottomZ( 0.0f ),
	openTop( true ),
	hollowCompound( true ),
	breakableGlass( false ),
	glassHealth( 15 ),
	impactShatterSpeed( 260.0f ),
	isBurning( false ),
	shattered( false ),
	thetaX( 0.0f ),
	thetaY( 0.0f ),
	omegaX( 0.0f ),
	omegaY( 0.0f ),
	sloshNaturalFreqHz( 0.0f ),
	sloshDampingRatio( 0.18f ),
	prevLinVel( vec3_zero ),
	prevAngVel( vec3_zero ),
	lastSloshTimeMs( 0 ),
	velHistoryValid( false ),
	liquidModelDefHandle( -1 ),
	liquidRenderModel( NULL ),
	lastVisualVolumeQ( -1 ),
	lastVisualElem( SJ_ELEM_NONE ),
	lastVisualThetaX( 0.0f ),
	lastVisualThetaY( 0.0f ),
	lastVisualBurning( false ),
	lastVisualOrigin( vec3_zero ),
	lastVisualAxis( mat3_identity ),
	lastThinkFrame( -1 ),
	nextAtRestProbeTimeMs( 0 ),
	lastDipProbeTimeMs( -1 )
{
	memset( &liquidRenderEntity, 0, sizeof( liquidRenderEntity ) );
}

idFluidContainer::~idFluidContainer()
{
	FC_UnregisterLiveContainer( this );
	FreeLiquidModelDef();
}

void idFluidContainer::ParseGeometrySpawnArgs()
{
	rimRadiusU = Max( 2.0f, spawnArgs.GetFloat( "rim_radius", "8.0" ) );
	rimHeightU = Max( 4.0f, spawnArgs.GetFloat( "rim_height", "14.0" ) );
	openTop = spawnArgs.GetBool( "open_top", "1" );
	hollowCompound = spawnArgs.GetBool( "hollow_compound", "1" );
	if( spawnArgs.FindKey( "local_bottom_z" ) != NULL )
	{
		localBottomZ = spawnArgs.GetFloat( "local_bottom_z", "0" );
	}
	else if( physicsObj.GetClipModel() != NULL && !physicsObj.GetBounds().IsCleared() )
	{
		localBottomZ = physicsObj.GetBounds()[0].z;
	}
	else
	{
		localBottomZ = 0.0f;
	}
}

void idFluidContainer::MakeShatteredInert()
{
	shattered = true;
	fl.takedamage = false;
	volumeQ = 0;
	isBurning = false;
	FC_UnregisterLiveContainer( this );
	FreeLiquidModelDef();
	if( !IsHidden() )
	{
		Hide();
	}
	physicsObj.SetLinearVelocity( vec3_origin );
	physicsObj.SetAngularVelocity( vec3_origin );
	physicsObj.DisableImpact();
	physicsObj.PutToRest();
	physicsObj.SetContents( 0 );
	physicsObj.DisableClip();
	physicsObj.UnlinkClip();
	SJ_EntityClipsChanged( this, true );
	BecomeInactive( TH_THINK | TH_PHYSICS | TH_UPDATEVISUALS );
}

void idFluidContainer::SpawnContainer()
{
	idEntity::Spawn();
	ParseGeometrySpawnArgs();
	const char* clipName = spawnArgs.GetString( "clipmodel", "" );
	const char* modelName = spawnArgs.GetString( "model", "" );
	const bool hasClip = ( clipName != NULL && clipName[0] != '\0' );
	const bool hasModel = ( modelName != NULL && modelName[0] != '\0' );
	if( hasClip || hasModel )
	{
		if( spawnArgs.FindKey( "local_bottom_z" ) == NULL && collisionModelManager != NULL )
		{
			const char* trmName = hasClip ? clipName : modelName;
			idTraceModel trm;
			if( collisionModelManager->TrmFromModel( ScaledCollisionModelName( trmName ).c_str(), trm ) && !trm.bounds.IsCleared() )
			{
				localBottomZ = trm.bounds[0].z;
			}
		}
		idMoveable::Spawn();
	}
	Spawn();
}

void idFluidContainer::Spawn()
{
	const bool prevOpenTop = openTop;
	const bool prevHollow = hollowCompound;
	const float prevRimRadius = rimRadiusU;
	const float prevRimHeight = rimHeightU;
	const float prevBottomZ = localBottomZ;

	ParseGeometrySpawnArgs();
	SJ_ContainerRegisterImplicitEntityDefs();

	element = SJ_FluidFindElementByName( spawnArgs.GetString( "element", "water" ) );
	if( element == SJ_ELEM_NONE )
	{
		element = SJ_ELEM_WATER;
	}

	if( spawnArgs.FindKey( "capacity_q" ) != NULL )
	{
		capacityQ = static_cast<int64_t>( spawnArgs.GetFloat( "capacity_q", "14784" ) + 0.5f );
	}
	else
	{
		const float capGal = Max( 0.01f, spawnArgs.GetFloat( "capacity_gal", "4.0" ) );
		capacityQ = static_cast<int64_t>( capGal * float( SJ_FLUID_Q_PER_GALLON ) + 0.5f );
	}
	capacityQ = Max<int64_t>( 64, capacityQ );

	if( spawnArgs.FindKey( "initial_volume_q" ) != NULL )
	{
		const int64_t initQ = static_cast<int64_t>( spawnArgs.GetFloat( "initial_volume_q", "0" ) + 0.5f );
		volumeQ = Min<int64_t>( capacityQ, Max<int64_t>( 0, initQ ) );
	}
	else
	{
		const float pct = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "initial_fill_pct", "0.75" ) );
		volumeQ = Min<int64_t>( capacityQ, Max<int64_t>( 0, static_cast<int64_t>( pct * float( capacityQ ) + 0.5f ) ) );
	}

	emptyMassLb = Max( SJ_CONTAINER_MIN_MASS_LB, spawnArgs.GetFloat( "empty_mass", "5.0" ) );
	breakableGlass = spawnArgs.GetBool( "breakable", "0" );
	glassHealth = Max( 1, spawnArgs.GetInt( "glass_health", "15" ) );
	impactShatterSpeed = Max( 20.0f, spawnArgs.GetFloat( "impact_shatter_speed", "260.0" ) );
	isBurning = spawnArgs.GetBool( "start_burning", "0" ) && ( element == SJ_ELEM_OIL || element == SJ_ELEM_LAVA ) && ( volumeQ > 0 );
	const float rawSloshFreq = spawnArgs.GetFloat( "slosh_freq", "0" );
	sloshNaturalFreqHz = ( rawSloshFreq > 0.0f ) ? idMath::ClampFloat( 0.5f, 25.0f, rawSloshFreq ) : 0.0f;
	sloshDampingRatio = idMath::ClampFloat( 0.05f, 0.95f, spawnArgs.GetFloat( "slosh_damping", "0.18" ) );

	// Support procedural containers spawned without a "model"/"clipmodel" key.
	const bool hadMoveableClip = ( physicsObj.GetClipModel() != NULL && GetPhysics() == &physicsObj );
	if( !hadMoveableClip )
	{
		const float densityVal = idMath::ClampFloat( 0.001f, 1000.0f, spawnArgs.GetFloat( "density", "0.5" ) );
		const float frictionVal = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "friction", "0.6" ) );
		const float bounceVal = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "bouncyness", "0.05" ) );

		MOVEABLE_SCHEMA( SCHEMA_SPAWN, ( *this ) )

		nextCollideFxTime = 0;
		attacker = NULL;
		canDamage = spawnArgs.GetBool( "damageWhenActive" ) ? false : true;
		nextDamageTime = 0;
		nextSoundTime = 0;

		const idBounds fallbackBox( idVec3( -rimRadiusU, -rimRadiusU, localBottomZ ), idVec3( rimRadiusU, rimRadiusU, localBottomZ + rimHeightU ) );
		const idTraceModel fallbackTrm( fallbackBox );

		physicsObj.SetSelf( this );
		physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( fallbackTrm ), densityVal );
		physicsObj.GetClipModel()->SetMaterial( GetRenderModelMaterial() );
		physicsObj.SetOrigin( GetPhysics()->GetOrigin() );
		physicsObj.SetAxis( GetPhysics()->GetAxis() );
		physicsObj.SetBouncyness( bounceVal );
		physicsObj.SetFriction( 0.6f, 0.6f, frictionVal );
		physicsObj.SetGravity( gameLocal.GetGravity() );
		physicsObj.SetContents( CONTENTS_SOLID );
		physicsObj.SetClipMask( MASK_SOLID | CONTENTS_BODY | CONTENTS_CORPSE | CONTENTS_MOVEABLECLIP );
		SetPhysics( &physicsObj );

		if( spawnArgs.GetBool( "nodrop" ) )
		{
			physicsObj.PutToRest();
		}
		else
		{
			physicsObj.DropToFloor();
		}

		if( spawnArgs.GetBool( "noimpact" ) || spawnArgs.GetBool( "notPushable" ) )
		{
			physicsObj.DisableImpact();
		}

		if( spawnArgs.GetBool( "nonsolid" ) )
		{
			BecomeNonSolid();
		}

		const char* ownerName = spawnArgs.GetString( "owner", "" );
		if( ownerName != NULL && ownerName[0] != '\0' && physicsObj.GetClipModel() != NULL )
		{
			idEntity* ownerEnt = gameLocal.FindEntity( ownerName );
			if( ownerEnt != NULL )
			{
				physicsObj.GetClipModel()->SetOwner( ownerEnt );
			}
		}
	}

	if( hadMoveableClip && physicsObj.GetClipModel() != NULL )
	{
		bool geomChanged = ( prevOpenTop != openTop ) ||
			( prevHollow != hollowCompound ) ||
			( idMath::Fabs( prevRimRadius - rimRadiusU ) > 1.0e-3f ) ||
			( idMath::Fabs( prevRimHeight - rimHeightU ) > 1.0e-3f ) ||
			( idMath::Fabs( prevBottomZ - localBottomZ ) > 1.0e-3f );

		if( spawnArgs.FindKey( "local_bottom_z" ) == NULL && !physicsObj.GetBounds().IsCleared() )
		{
			const float derivedBottomZ = physicsObj.GetBounds()[0].z;
			if( idMath::Fabs( derivedBottomZ - localBottomZ ) > 1.0e-3f )
			{
				localBottomZ = derivedBottomZ;
				geomChanged = true;
			}
		}

		if( geomChanged )
		{
			idClipModel* cm = physicsObj.GetClipModel();
			SJ_InvalidateClipGeometry( cm );
			cm->Unlink();
			cm->Link( gameLocal.clip, this, 0, physicsObj.GetOrigin(), physicsObj.GetAxis() );
			const float densityVal = idMath::ClampFloat( 0.001f, 1000.0f, spawnArgs.GetFloat( "density", "0.5" ) );
			physicsObj.SetClipModel( cm, densityVal, 0, false );
			SJ_PrepareRigid( physicsObj );
		}
	}

	shattered = false;
	thetaX = 0.0f;
	thetaY = 0.0f;
	omegaX = 0.0f;
	omegaY = 0.0f;
	prevLinVel.Zero();
	prevAngVel.Zero();
	lastSloshTimeMs = gameLocal.time;
	velHistoryValid = false;
	lastVisualVolumeQ = -1;
	lastVisualOrigin = vec3_zero;
	lastVisualAxis = mat3_identity;
	lastThinkFrame = -1;
	nextAtRestProbeTimeMs = 0;
	lastDipProbeTimeMs = -1;
	nextAtRestProbeTimeMs = 0;
	lastDipProbeTimeMs = -1;

	fl.networkSync = true;
	fl.takedamage = breakableGlass;
	if( breakableGlass )
	{
		health = glassHealth;
		if( spawnArgs.FindKey( "health" ) == NULL )
		{
			spawnArgs.SetInt( "health", glassHealth );
		}
	}

	spawnElement = element;
	spawnVolumeQ = volumeQ;
	spawnBurning = isBurning;

	FC_RegisterLiveContainer( this );
	SyncDynamicMassAndCOM( true );
	BecomeActive( TH_THINK | TH_PHYSICS );
}

void idFluidContainer::Save( idSaveGame* savefile ) const
{
	savefile->WriteInt( static_cast<int>( element ) );
	FC_WriteInt64Save( savefile, volumeQ );
	FC_WriteInt64Save( savefile, capacityQ );
	savefile->WriteFloat( emptyMassLb );
	savefile->WriteFloat( appliedMassLb );
	savefile->WriteVec3( appliedComLocal );
	savefile->WriteFloat( rimRadiusU );
	savefile->WriteFloat( rimHeightU );
	savefile->WriteFloat( localBottomZ );
	savefile->WriteBool( openTop );
	savefile->WriteBool( hollowCompound );
	savefile->WriteBool( breakableGlass );
	savefile->WriteInt( glassHealth );
	savefile->WriteFloat( impactShatterSpeed );
	savefile->WriteBool( isBurning );
	savefile->WriteBool( shattered );

	savefile->WriteFloat( thetaX );
	savefile->WriteFloat( thetaY );
	savefile->WriteFloat( omegaX );
	savefile->WriteFloat( omegaY );
	savefile->WriteFloat( sloshNaturalFreqHz );
	savefile->WriteFloat( sloshDampingRatio );
	savefile->WriteVec3( prevLinVel );
	savefile->WriteVec3( prevAngVel );
	savefile->WriteInt( lastSloshTimeMs );
	savefile->WriteBool( velHistoryValid );
	savefile->WriteInt( static_cast<int>( spawnElement ) );
	FC_WriteInt64Save( savefile, spawnVolumeQ );
	savefile->WriteBool( spawnBurning );
}

void idFluidContainer::Restore( idRestoreGame* savefile )
{
	FreeLiquidModelDef();
	memset( &liquidRenderEntity, 0, sizeof( liquidRenderEntity ) );
	lastVisualVolumeQ = -1;
	lastVisualElem = SJ_ELEM_NONE;
	lastVisualThetaX = 0.0f;
	lastVisualThetaY = 0.0f;
	lastVisualBurning = false;

	int elemInt = 0;
	savefile->ReadInt( elemInt );
	element = ( elemInt >= 0 && elemInt < SJ_NUM_LIQUID_ELEMS ) ? static_cast<sjFluidElement_t>( elemInt ) : SJ_ELEM_WATER;
	FC_ReadInt64Restore( savefile, volumeQ );
	FC_ReadInt64Restore( savefile, capacityQ );
	savefile->ReadFloat( emptyMassLb );
	savefile->ReadFloat( appliedMassLb );
	savefile->ReadVec3( appliedComLocal );
	savefile->ReadFloat( rimRadiusU );
	savefile->ReadFloat( rimHeightU );
	savefile->ReadFloat( localBottomZ );
	savefile->ReadBool( openTop );
	savefile->ReadBool( hollowCompound );
	savefile->ReadBool( breakableGlass );
	savefile->ReadInt( glassHealth );
	savefile->ReadFloat( impactShatterSpeed );
	savefile->ReadBool( isBurning );
	savefile->ReadBool( shattered );

	savefile->ReadFloat( thetaX );
	savefile->ReadFloat( thetaY );
	savefile->ReadFloat( omegaX );
	savefile->ReadFloat( omegaY );
	savefile->ReadFloat( sloshNaturalFreqHz );
	savefile->ReadFloat( sloshDampingRatio );
	savefile->ReadVec3( prevLinVel );
	savefile->ReadVec3( prevAngVel );
	savefile->ReadInt( lastSloshTimeMs );
	savefile->ReadBool( velHistoryValid );
	if( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 )
	{
		int spawnElemInt = 0;
		savefile->ReadInt( spawnElemInt );
		spawnElement = ( spawnElemInt >= 0 && spawnElemInt < SJ_NUM_LIQUID_ELEMS ) ? static_cast<sjFluidElement_t>( spawnElemInt ) : element;
		FC_ReadInt64Restore( savefile, spawnVolumeQ );
		savefile->ReadBool( spawnBurning );
	}
	else
	{
		spawnElement = element;
		spawnVolumeQ = volumeQ;
		spawnBurning = isBurning;
	}

	lastVisualOrigin = vec3_zero;
	lastVisualAxis = mat3_identity;
	lastThinkFrame = -1;
	nextAtRestProbeTimeMs = 0;
	lastDipProbeTimeMs = -1;

	if( shattered )
	{
		MakeShatteredInert();
	}
	else
	{
		FC_RegisterLiveContainer( this );
		if( !IsHidden() && volumeQ > 0 )
		{
			UpdateLiquidSurfaceVisual( true );
		}
		BecomeActive( TH_THINK );
	}
}

void idFluidContainer::Think()
{
	if( lastThinkFrame == gameLocal.framenum )
	{
		return;
	}
	lastThinkFrame = gameLocal.framenum;

	if( shattered )
	{
		MakeShatteredInert();
		return;
	}

	idMoveable::Think();

	if( shattered )
	{
		MakeShatteredInert();
		return;
	}

	int dtMs = gameLocal.time - lastSloshTimeMs;
	lastSloshTimeMs = gameLocal.time;
	if( dtMs <= 0 || dtMs > 100 )
	{
		const int frameDt = gameLocal.time - gameLocal.previousTime;
		dtMs = ( frameDt > 0 ) ? frameDt : 0;
	}

	bool canSleep = false;
	if( dtMs > 0 )
	{
		const float dtSec = idMath::ClampFloat( 0.0f, 0.05f, float( dtMs ) * 0.001f );
		const bool bodyAtRest = physicsObj.IsAtRest();

		idVec3 grav = gameLocal.GetGravity();
		if( !std::isfinite( grav.x ) || !std::isfinite( grav.y ) || !std::isfinite( grav.z ) || grav.LengthSqr() < 1.0f )
		{
			grav.Set( 0.0f, 0.0f, -1066.0f );
		}
		const float gMag = Max( 200.0f, grav.Length() );

		float thetaEqX = 0.0f;
		float thetaEqY = 0.0f;
		FC_ComputeHydrostaticEquilibrium( physicsObj.GetAxis(), grav, thetaEqX, thetaEqY );

		bool willOverflow = false;
		if( openTop && volumeQ > 0 )
		{
			float overWeir = 0.0f;
			double qWeir = 0.0;
			double qOrif = 0.0;
			ComputeContainerDischargeRates(
				rimRadiusU, rimHeightU, GetFillFraction(),
				thetaEqX, thetaEqY, physicsObj.GetAxis()[2].z, gMag,
				SJ_FluidGetElementSpec( element ).viscosity,
				overWeir, qWeir, qOrif );
			willOverflow = ( Max( qWeir, qOrif ) > 0.0 );
		}

		const bool sloshSettled = ( volumeQ == 0 ) ||
			( !willOverflow &&
			  idMath::Fabs( thetaX - thetaEqX ) < 2.0e-3f &&
			  idMath::Fabs( thetaY - thetaEqY ) < 2.0e-3f &&
			  idMath::Fabs( omegaX ) < 2.0e-3f &&
			  idMath::Fabs( omegaY ) < 2.0e-3f );

		if( bodyAtRest && sloshSettled )
		{
			if( volumeQ == 0 )
			{
				thetaX = 0.0f;
				thetaY = 0.0f;
			}
			else
			{
				thetaX = thetaEqX;
				thetaY = thetaEqY;
			}
			omegaX = 0.0f;
			omegaY = 0.0f;
			prevLinVel = vec3_zero;
			prevAngVel = vec3_zero;
			velHistoryValid = true;
		}
		else
		{
			StepSloshAndSpill( dtSec );
			SyncDynamicMassAndCOM( false );
		}

		const bool anyFluidWet = SJ_FluidHasAnyActiveOrWetState();
		if( bodyAtRest && sloshSettled && !isBurning )
		{
			if( anyFluidWet && openTop && volumeQ < capacityQ && gameLocal.time >= nextAtRestProbeTimeMs )
			{
				const float probeDtSec = ( lastDipProbeTimeMs >= 0 && gameLocal.time > lastDipProbeTimeMs )
					? idMath::ClampFloat( dtSec, 0.25f, float( gameLocal.time - lastDipProbeTimeMs ) * 0.001f )
					: dtSec;
				lastDipProbeTimeMs = gameLocal.time;
				const int64_t prevVolQ = volumeQ;
				StepDippingAndRefill( probeDtSec );
				nextAtRestProbeTimeMs = ( volumeQ != prevVolQ ) ? 0 : ( gameLocal.time + 250 );
			}
		}
		else
		{
			nextAtRestProbeTimeMs = 0;
			lastDipProbeTimeMs = gameLocal.time;
			StepDippingAndRefill( dtSec );
		}

		canSleep = bodyAtRest && sloshSettled && !isBurning &&
			( !openTop || volumeQ >= capacityQ || !anyFluidWet );
	}

	if( canSleep )
	{
		BecomeInactive( TH_THINK );
	}
	else
	{
		BecomeActive( TH_THINK );
	}

	const bool hasLiquidVisual = ( liquidModelDefHandle != -1 || liquidRenderModel != NULL );
	if( !IsHidden() &&
		( ( volumeQ == 0 && hasLiquidVisual ) ||
		  ( volumeQ > 0 &&
			( volumeQ != lastVisualVolumeQ ||
			  element != lastVisualElem ||
			  isBurning != lastVisualBurning ||
			  idMath::Fabs( thetaX - lastVisualThetaX ) > 2.5e-3f ||
			  idMath::Fabs( thetaY - lastVisualThetaY ) > 2.5e-3f ) ) ) )
	{
		BecomeActive( TH_UPDATEVISUALS );
	}
}

void idFluidContainer::Present()
{
	idMoveable::Present();
	UpdateLiquidSurfaceVisual( false );
}

void idFluidContainer::Hide()
{
	idMoveable::Hide();
	FreeLiquidModelDef();
}

void idFluidContainer::Show()
{
	if( shattered )
	{
		return;
	}
	idMoveable::Show();
	UpdateLiquidSurfaceVisual( true );
	BecomeActive( TH_THINK );
}

void idFluidContainer::FreeModelDef()
{
	FreeLiquidModelDef();
	idMoveable::FreeModelDef();
}

void idFluidContainer::WriteRecord( idRecordOut& rec, const recordFrame_t& frame ) const
{
	idMoveable::WriteRecord( rec, frame );
	rec.BeginSection( RECORD_SECTION_FLUID_CONTAINER, RECORD_VERSION_FLUID_CONTAINER );
	FLUID_CONTAINER_RECORD_SCHEMA( SCHEMA_RECORD_DIFF, ( *this ) )
	FLUID_CONTAINER_RECORD_SCHEMA( SCHEMA_RECORD_WRITE, ( *this ) )
	rec.EndSection();
}

recordApply_t idFluidContainer::ApplyRecord( idRecordIn& rec, const recordFrame_t& frame )
{
	const recordApply_t res = idMoveable::ApplyRecord( rec, frame );
	if( res != RECORD_APPLIED )
	{
		return res;
	}
	if( rec.BeginSection( RECORD_SECTION_FLUID_CONTAINER ) )
	{
		FLUID_CONTAINER_RECORD_SCHEMA( SCHEMA_RECORD_READ, ( *this ) )
		rec.EndSection();
		if( !rec.good )
		{
			return RECORD_INVALID;
		}
	}
	if( shattered || ( breakableGlass && IsHidden() && health <= 0 ) )
	{
		shattered = true;
		MakeShatteredInert();
	}
	return RECORD_APPLIED;
}

bool idFluidContainer::CheckRecordSection( idRecordIn& rec )
{
	FLUID_CONTAINER_RECORD_SCHEMA( SCHEMA_RECORD_CHECK, idFluidContainer )
	return rec.good;
}

bool idFluidContainer::RecordFluidStateChanged( const idRecordOut& rec ) const
{
	return rec.IsCreated() || shattered || isBurning != spawnBurning || volumeQ != spawnVolumeQ || element != spawnElement;
}

void idFluidContainer::WriteRecordFluidState( idRecordOut& rec ) const
{
	rec.Write64( static_cast<uint64>( Max<int64_t>( 0, volumeQ ) ) );
	const byte rawElem = ( element >= 0 && element < SJ_NUM_LIQUID_ELEMS ) ? static_cast<byte>( element ) : 255;
	rec.WriteByte( rawElem );
	const byte flags = static_cast<byte>( ( isBurning ? 1 : 0 ) | ( shattered ? 2 : 0 ) );
	rec.WriteByte( flags );
}

bool idFluidContainer::ApplyRecordFluidState( idRecordIn& rec )
{
	uint64 rawVol = 0;
	byte rawElem = 255;
	byte flags = 0;
	if( !rec.Read64( rawVol ) || !rec.ReadByte( rawElem ) || !rec.ReadByte( flags ) )
	{
		return false;
	}
	if( ( rawElem != 255 && rawElem >= SJ_NUM_LIQUID_ELEMS ) ||
		( flags & ~3 ) != 0 ||
		static_cast<int64_t>( rawVol ) < 0 ||
		( rawElem == 255 && rawVol > 0 ) ||
		( ( flags & 2 ) != 0 && ( rawVol > 0 || ( flags & 1 ) != 0 ) ) )
	{
		return false;
	}
	element = ( rawElem == 255 ) ? SJ_ELEM_NONE : static_cast<sjFluidElement_t>( rawElem );
	volumeQ = ( capacityQ > 0 ) ? idMath::ClampInt( 0, int( Min<int64_t>( capacityQ, INT32_MAX ) ), int( Min<int64_t>( static_cast<int64_t>( rawVol ), INT32_MAX ) ) ) : 0;
	if( capacityQ > INT32_MAX )
	{
		volumeQ = Min<int64_t>( capacityQ, static_cast<int64_t>( rawVol ) );
	}
	if( element == SJ_ELEM_NONE )
	{
		volumeQ = 0;
	}
	isBurning = ( ( flags & 1 ) != 0 ) && ( volumeQ > 0 ) && ( element == SJ_ELEM_OIL || element == SJ_ELEM_LAVA );
	shattered = ( flags & 2 ) != 0;
	if( shattered )
	{
		health = 0;
		volumeQ = 0;
		isBurning = false;
		MakeShatteredInert();
	}
	else
	{
		SyncDynamicMassAndCOM( true );
		UpdateLiquidSurfaceVisual( true );
	}
	return true;
}

bool idFluidContainer::CheckRecordFluidState( idRecordIn& rec )
{
	uint64 rawVol = 0;
	byte rawElem = 255;
	byte flags = 0;
	if( !rec.Read64( rawVol ) || !rec.ReadByte( rawElem ) || !rec.ReadByte( flags ) )
	{
		return false;
	}
	return ( rawElem == 255 || rawElem < SJ_NUM_LIQUID_ELEMS ) &&
		( flags & ~3 ) == 0 &&
		static_cast<int64_t>( rawVol ) >= 0 &&
		!( rawElem == 255 && rawVol > 0 ) &&
		!( ( flags & 2 ) != 0 && ( rawVol > 0 || ( flags & 1 ) != 0 ) );
}

void idFluidContainer::Damage( idEntity* inflictor, idEntity* attackerEnt, const idVec3& dir, const char* damageDefName, const float damageScale, const int location )
{
	if( shattered )
	{
		return;
	}
	idMoveable::Damage( inflictor, attackerEnt, dir, damageDefName, damageScale, location );

	if( !shattered && volumeQ > 0 && element == SJ_ELEM_OIL && !isBurning && damageDefName != NULL )
	{
		idStr lowerDef( damageDefName );
		lowerDef.ToLower();
		bool isFireDamage =
			( lowerDef.Find( "fire" ) >= 0 ) ||
			( lowerDef.Find( "flame" ) >= 0 ) ||
			( lowerDef.Find( "plasma" ) >= 0 ) ||
			( lowerDef.Find( "burn" ) >= 0 ) ||
			( lowerDef.Find( "explosion" ) >= 0 ) ||
			( lowerDef.Find( "rocket" ) >= 0 );
		if( !isFireDamage )
		{
			const idDict* damageDict = gameLocal.FindEntityDefDict( damageDefName, false );
			if( damageDict != NULL && ( damageDict->GetBool( "burn" ) || damageDict->GetFloat( "burn_time" ) > 0.0f ) )
			{
				isFireDamage = true;
			}
		}
		if( isFireDamage )
		{
			IgniteContents();
		}
	}

	if( breakableGlass && !shattered && health <= 0 )
	{
		idVec3 safeDir = dir;
		if( safeDir.Normalize() <= 1.0e-4f )
		{
			safeDir.Set( 0.0f, 0.0f, 1.0f );
		}
		ShatterContainer( GetPhysics()->GetOrigin(), safeDir, attackerEnt );
	}
	else if( !shattered )
	{
		BecomeActive( TH_THINK );
	}
}

void idFluidContainer::Killed( idEntity* inflictor, idEntity* attackerEnt, int damage, const idVec3& dir, int location )
{
	if( breakableGlass )
	{
		if( shattered )
		{
			return;
		}
		if( unbindOnDeath )
		{
			Unbind();
		}
		if( renderEntity.gui[0] )
		{
			renderEntity.gui[0] = NULL;
		}
		fl.takedamage = false;
		idVec3 safeDir = dir;
		if( safeDir.Normalize() <= 1.0e-4f )
		{
			safeDir.Set( 0.0f, 0.0f, 1.0f );
		}
		ShatterContainer( GetPhysics()->GetOrigin(), safeDir, attackerEnt );
		return;
	}

	idMoveable::Killed( inflictor, attackerEnt, damage, dir, location );
}

bool idFluidContainer::Collide( const trace_t& collision, const idVec3& velocity )
{
	const bool handled = idMoveable::Collide( collision, velocity );
	if( breakableGlass && !shattered )
	{
		const float normalSpeed = idMath::Fabs( velocity * collision.c.normal );
		if( normalSpeed >= impactShatterSpeed )
		{
			ShatterContainer( collision.c.point, collision.c.normal, NULL );
		}
	}
	if( !shattered )
	{
		BecomeActive( TH_THINK );
	}
	return handled;
}

void idFluidContainer::ApplyImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& impulse )
{
	idMoveable::ApplyImpulse( ent, id, point, impulse );
	if( !shattered )
	{
		BecomeActive( TH_THINK );
	}
}

void idFluidContainer::WriteToSnapshot( idBitMsg& msg ) const
{
	idMoveable::WriteToSnapshot( msg );
	msg.WriteLong( static_cast<int32>( element ) );
	const uint64_t uCap = static_cast<uint64_t>( capacityQ );
	msg.WriteLong( static_cast<int32>( uCap & 0xFFFFFFFFull ) );
	msg.WriteLong( static_cast<int32>( ( uCap >> 32 ) & 0xFFFFFFFFull ) );
	const uint64_t uVol = static_cast<uint64_t>( volumeQ );
	msg.WriteLong( static_cast<int32>( uVol & 0xFFFFFFFFull ) );
	msg.WriteLong( static_cast<int32>( ( uVol >> 32 ) & 0xFFFFFFFFull ) );
	msg.WriteFloat( rimRadiusU );
	msg.WriteFloat( rimHeightU );
	msg.WriteFloat( localBottomZ );
	msg.WriteFloat( thetaX );
	msg.WriteFloat( thetaY );
	msg.WriteBits( openTop ? 1 : 0, 1 );
	msg.WriteBits( isBurning ? 1 : 0, 1 );
	msg.WriteBits( shattered ? 1 : 0, 1 );
}

void idFluidContainer::ReadFromSnapshot( const idBitMsg& msg )
{
	idMoveable::ReadFromSnapshot( msg );
	const int32 elemInt = msg.ReadLong();
	const uint32_t capLo = static_cast<uint32_t>( msg.ReadLong() );
	const uint32_t capHi = static_cast<uint32_t>( msg.ReadLong() );
	const uint64_t uCap = static_cast<uint64_t>( capLo ) | ( static_cast<uint64_t>( capHi ) << 32 );
	const uint32_t volLo = static_cast<uint32_t>( msg.ReadLong() );
	const uint32_t volHi = static_cast<uint32_t>( msg.ReadLong() );
	const uint64_t uVol = static_cast<uint64_t>( volLo ) | ( static_cast<uint64_t>( volHi ) << 32 );

	const float rawRimRadius = msg.ReadFloat();
	const float rawRimHeight = msg.ReadFloat();
	const float rawLocalBottomZ = msg.ReadFloat();
	const float rawThetaX = msg.ReadFloat();
	const float rawThetaY = msg.ReadFloat();

	const bool newOpenTop = ( msg.ReadBits( 1 ) != 0 );
	const bool newBurning = ( msg.ReadBits( 1 ) != 0 );
	const bool wasShattered = shattered;
	const bool newShattered = ( msg.ReadBits( 1 ) != 0 );

	element = ( elemInt >= 0 && elemInt < SJ_NUM_LIQUID_ELEMS ) ? static_cast<sjFluidElement_t>( elemInt ) : SJ_ELEM_WATER;
	const int64_t signedCap = static_cast<int64_t>( uCap );
	capacityQ = ( signedCap >= 64 ) ? signedCap : 64;
	const int64_t signedVol = static_cast<int64_t>( uVol );
	volumeQ = Min<int64_t>( capacityQ, Max<int64_t>( 0, signedVol ) );

	rimRadiusU = std::isfinite( rawRimRadius ) ? Max( 2.0f, rawRimRadius ) : 8.0f;
	rimHeightU = std::isfinite( rawRimHeight ) ? Max( 4.0f, rawRimHeight ) : 14.0f;
	localBottomZ = std::isfinite( rawLocalBottomZ ) ? idMath::ClampFloat( -4096.0f, 4096.0f, rawLocalBottomZ ) : 0.0f;
	const float maxSloshRad = DEG2RAD( SJ_CONTAINER_MAX_SLOSH_DEG );
	thetaX = std::isfinite( rawThetaX ) ? idMath::ClampFloat( -maxSloshRad, maxSloshRad, rawThetaX ) : 0.0f;
	thetaY = std::isfinite( rawThetaY ) ? idMath::ClampFloat( -maxSloshRad, maxSloshRad, rawThetaY ) : 0.0f;

	openTop = newOpenTop;
	shattered = newShattered;
	isBurning = ( !shattered && volumeQ > 0 ) && newBurning && ( element == SJ_ELEM_OIL || element == SJ_ELEM_LAVA );

	if( shattered )
	{
		volumeQ = 0;
		isBurning = false;
		FC_UnregisterLiveContainer( this );
		FreeLiquidModelDef();
		if( !IsHidden() )
		{
			Hide();
		}
		physicsObj.SetContents( 0 );
		physicsObj.UnlinkClip();
	}
	else
	{
		FC_RegisterLiveContainer( this );
		if( wasShattered && IsHidden() )
		{
			Show();
			physicsObj.SetContents( CONTENTS_SOLID );
			physicsObj.LinkClip();
		}
		SyncDynamicMassAndCOM( true, true );
		if( msg.HasChanged() )
		{
			UpdateVisuals();
			UpdateLiquidSurfaceVisual( false );
		}
	}
}

void idFluidContainer::GetHollowPartBoxesLocal( idBounds outBoxes[SJ_CONTAINER_HOLLOW_PART_COUNT] ) const
{
	FC_ComputeHollowPartBoxes( rimRadiusU, rimHeightU, localBottomZ, outBoxes );
}

bool idFluidContainer::BuildCompoundParts( unsigned mapGeneration, idList<sjCompoundPart_t>& outParts, const char*& outError ) const
{
	outParts.SetNum( 0 );
	outError = NULL;

	if( !UsesHollowCompound() )
	{
		outError = "container does not use hollow compound";
		return false;
	}
	if( mapGeneration == 0u )
	{
		outError = "invalid map generation";
		return false;
	}

	idBounds boxes[SJ_CONTAINER_HOLLOW_PART_COUNT];
	GetHollowPartBoxesLocal( boxes );

	outParts.SetNum( SJ_CONTAINER_HOLLOW_PART_COUNT );
	for( int p = 0; p < SJ_CONTAINER_HOLLOW_PART_COUNT; ++p )
	{
		const idTraceModel trm( boxes[p] );

		sjTraceInput_t in = {};
		in.type = trm.type;
		in.convex = trm.isConvex;
		in.numVertices = trm.numVerts;
		in.numEdges = trm.numEdges;
		in.numFaces = trm.numPolys;
		if( in.numVertices < 3 || in.numVertices > 32 || in.numEdges < 3 || in.numEdges > 32 ||
			in.numFaces < 1 || in.numFaces > 16 )
		{
			outError = "compound child trace model limits";
			return false;
		}
		for( int i = 0; i < in.numVertices; ++i )
		{
			in.vertices[i] = { trm.verts[i].x, trm.verts[i].y, trm.verts[i].z };
		}
		for( int i = 1; i <= in.numEdges; ++i )
		{
			in.edges[i][0] = trm.edges[i].v[0];
			in.edges[i][1] = trm.edges[i].v[1];
		}
		for( int i = 0; i < in.numFaces; ++i )
		{
			const traceModelPoly_t& poly = trm.polys[i];
			sjTraceFace_t& face = in.faces[i];
			if( poly.numEdges < 3 || poly.numEdges > 16 )
			{
				outError = "compound child face edge limits";
				return false;
			}
			face.numEdges = poly.numEdges;
			face.dist = poly.dist;
			for( int k = 0; k < 3; ++k )
			{
				face.normal[k] = poly.normal[k];
			}
			for( int j = 0; j < poly.numEdges; ++j )
			{
				face.edges[j] = poly.edges[j];
			}
		}

		sjShapeRef_t childShape = {};
		if( !SJ_TraceCollider( mapGeneration, in, childShape, outError ) )
		{
			return false;
		}

		sjCompoundPart_t& part = outParts[p];
		part = sjCompoundPart_t{};
		part.shape = childShape;
		part.origin[0] = 0.0f;
		part.origin[1] = 0.0f;
		part.origin[2] = 0.0f;
		part.axis[0][0] = 1.0f; part.axis[0][1] = 0.0f; part.axis[0][2] = 0.0f;
		part.axis[1][0] = 0.0f; part.axis[1][1] = 1.0f; part.axis[1][2] = 0.0f;
		part.axis[2][0] = 0.0f; part.axis[2][1] = 0.0f; part.axis[2][2] = 1.0f;
		part.partId = static_cast<unsigned>( p );
		part.contents = 0u;
		part.material = -1;
	}

	return true;
}

bool idFluidContainer::TraceCompoundParts( trace_t& results, const idVec3& start, const idVec3& end, int contentMask ) const
{
	if( shattered || IsHidden() )
	{
		memset( &results, 0, sizeof( results ) );
		results.fraction = 1.0f;
		results.endpos = end;
		return false;
	}

	if( UsesHollowCompound() )
	{
		idBounds boxes[SJ_CONTAINER_HOLLOW_PART_COUNT];
		GetHollowPartBoxesLocal( boxes );
		return FC_TraceLocalBoxes(
			boxes, SJ_CONTAINER_HOLLOW_PART_COUNT,
			GetPhysics()->GetOrigin(), GetPhysics()->GetAxis(), entityNumber,
			start, end, contentMask, results );
	}

	idBounds singleBox;
	if( physicsObj.GetClipModel() != NULL && !physicsObj.GetBounds().IsCleared() )
	{
		singleBox = physicsObj.GetBounds();
	}
	else
	{
		singleBox = idBounds( idVec3( -rimRadiusU, -rimRadiusU, localBottomZ ), idVec3( rimRadiusU, rimRadiusU, localBottomZ + rimHeightU ) );
	}
	return FC_TraceLocalBoxes(
		&singleBox, 1,
		GetPhysics()->GetOrigin(), GetPhysics()->GetAxis(), entityNumber,
		start, end, contentMask, results );
}

float idFluidContainer::GetFluidMassLb() const
{
	return FC_ComputeFluidMassLb( element, volumeQ );
}

float idFluidContainer::GetTotalMassLb() const
{
	return Max( SJ_CONTAINER_MIN_MASS_LB, emptyMassLb + GetFluidMassLb() );
}

void idFluidContainer::SetFluidContents( sjFluidElement_t newElem, int64_t newVolumeQ, bool burning )
{
	if( newElem >= 0 && newElem < SJ_NUM_LIQUID_ELEMS )
	{
		element = newElem;
	}
	volumeQ = Min<int64_t>( capacityQ, Max<int64_t>( 0, newVolumeQ ) );
	isBurning = ( volumeQ > 0 ) && ( burning || element == SJ_ELEM_LAVA ) && ( element == SJ_ELEM_OIL || element == SJ_ELEM_LAVA );
	if( volumeQ == 0 )
	{
		thetaX = 0.0f;
		thetaY = 0.0f;
		omegaX = 0.0f;
		omegaY = 0.0f;
	}
	SyncDynamicMassAndCOM( false );
	if( !shattered )
	{
		BecomeActive( TH_THINK );
	}
}

int64_t idFluidContainer::AddFluidVolume( sjFluidElement_t incomingElem, int64_t addQ, bool incomingBurning )
{
	if( shattered || addQ <= 0 || incomingElem < 0 || incomingElem >= SJ_NUM_LIQUID_ELEMS )
	{
		return 0;
	}

	if( volumeQ == 0 )
	{
		element = incomingElem;
	}
	else if( element != incomingElem )
	{
		if( element == SJ_ELEM_WATER && incomingElem == SJ_ELEM_BLOOD )
		{
			element = SJ_ELEM_BLOOD;
		}
		else if( !( element == SJ_ELEM_BLOOD && incomingElem == SJ_ELEM_WATER ) )
		{
			return 0;
		}
	}

	int64_t maxAcceptCapQ = capacityQ;
	if( openTop )
	{
		const float cosUp = physicsObj.GetAxis()[2].z;
		if( cosUp <= 0.25f )
		{
			maxAcceptCapQ = 0;
		}
		else
		{
			const float tanStaticTilt = idMath::Sqrt( Max( 0.0f, 1.0f - cosUp * cosUp ) ) / cosUp;
			const float maxHoldFrac = idMath::ClampFloat( 0.0f, 1.0f, ( rimHeightU - rimRadiusU * tanStaticTilt ) / Max( 1.0f, rimHeightU ) );
			maxAcceptCapQ = static_cast<int64_t>( double( capacityQ ) * double( maxHoldFrac ) );
		}
	}

	const int64_t spaceQ = Max<int64_t>( 0, maxAcceptCapQ - volumeQ );
	const int64_t acceptedQ = Min( spaceQ, addQ );
	if( acceptedQ > 0 )
	{
		volumeQ += acceptedQ;
		if( incomingBurning && ( element == SJ_ELEM_OIL || element == SJ_ELEM_LAVA ) )
		{
			isBurning = true;
		}
		SyncDynamicMassAndCOM( false );
		BecomeActive( TH_THINK );
	}
	return acceptedQ;
}

void idFluidContainer::IgniteContents()
{
	if( !shattered && volumeQ > 0 && ( element == SJ_ELEM_OIL || element == SJ_ELEM_LAVA ) )
	{
		isBurning = true;
		BecomeActive( TH_THINK );
	}
}

void idFluidContainer::ShatterContainer( const idVec3& impactPos, const idVec3& impactNormal, idEntity* attackerEnt )
{
	if( shattered )
	{
		return;
	}

	const idVec3 injectPos = ( impactPos != vec3_zero ) ? impactPos : physicsObj.GetOrigin();
	const int64_t remainingQ = volumeQ;
	const sjFluidElement_t spilledElem = element;
	const bool wasBurning = isBurning || ( element == SJ_ELEM_LAVA );

	health = 0;
	MakeShatteredInert();

	if( gameLocal.GameState() == GAMESTATE_ACTIVE )
	{
		if( remainingQ > 0 )
		{
			const int64_t injectedQ = FC_InjectFluidWithFallback( injectPos, impactNormal, spilledElem, remainingQ, vec3_origin );
			if( injectedQ < remainingQ )
			{
				idVec3 safeNormal = impactNormal;
				if( safeNormal.Normalize() <= 1.0e-4f )
				{
					safeNormal.Set( 0.0f, 0.0f, 1.0f );
				}
				FC_SpawnOrCoalesceSpillParcel( spilledElem, remainingQ - injectedQ, injectPos + safeNormal * 4.0f, vec3_origin, wasBurning, this );
			}
		}

		if( wasBurning )
		{
			SJ_FluidTriggerStimulus( injectPos, 36.0f, SJ_STIM_FIRE );
		}

		FC_SpawnGlassShards( injectPos, impactNormal );

		const idBounds splashBounds(
			injectPos - idVec3( SJ_CONTAINER_SPLASH_RADIUS_U, SJ_CONTAINER_SPLASH_RADIUS_U, SJ_CONTAINER_SPLASH_RADIUS_U ),
			injectPos + idVec3( SJ_CONTAINER_SPLASH_RADIUS_U, SJ_CONTAINER_SPLASH_RADIUS_U, SJ_CONTAINER_SPLASH_RADIUS_U ) );
		const float radSqr = SJ_CONTAINER_SPLASH_RADIUS_U * SJ_CONTAINER_SPLASH_RADIUS_U;
		idList< idEntityPtr<idEntity> > victims;
		{
			idEntity* entList[256];
			const int count = gameLocal.clip.EntitiesTouchingBounds( splashBounds, CONTENTS_BODY, entList, 256 );
			for( int i = 0; i < count; ++i )
			{
				idEntity* hitEnt = entList[i];
				if( hitEnt == NULL || hitEnt == this || !hitEnt->IsType( idActor::Type ) )
				{
					continue;
				}
				const idVec3 delta = hitEnt->GetPhysics()->GetOrigin() - injectPos;
				if( delta.LengthSqr() > radSqr )
				{
					continue;
				}
				idEntityPtr<idEntity> ptr;
				ptr = hitEnt;
				victims.Append( ptr );
			}
		}

		for( int i = 0; i < victims.Num(); ++i )
		{
			idEntity* hitEnt = victims[i].GetEntity();
			if( hitEnt == NULL || hitEnt == this )
			{
				continue;
			}
			const idVec3 delta = hitEnt->GetPhysics()->GetOrigin() - injectPos;
			FC_ApplyFluidSplashHazardToActor( hitEnt, spilledElem, wasBurning, Max<int64_t>( remainingQ, SJ_FLUID_Q_PER_GALLON / 4 ), delta, this, attackerEnt );
		}
	}

	if( gameRenderWorld != NULL )
	{
		gameRenderWorld->AddFieldEvent( FIELD_EVENT_BLAST, injectPos, 36.0f, 1.0f );
	}
	SJ_FluidNotifyWorldScorchOrWet( injectPos, impactNormal, 36.0f, wasBurning, 1.0f );
	ActivateTargets( ( attackerEnt != NULL ) ? attackerEnt : this );

	if( !spawnArgs.GetBool( "keep_shattered_entity", "0" ) )
	{
		PostEventMS( &EV_Remove, 0 );
	}
}

void idFluidContainer::SyncDynamicMassAndCOM( bool forceUpdate, bool fromSnapshot )
{
	const float fluidLb = GetFluidMassLb();
	const float totalLb = Max( SJ_CONTAINER_MIN_MASS_LB, emptyMassLb + fluidLb );
	const float fillFrac = GetFillFraction();

	// NM-5 / FS3-12 / FS2-23: Keep hydrostatic COM vertical-only so sloshing never triggers mid-frame SetShape wipes.
	const idVec3 fluidComLocal( 0.0f, 0.0f, localBottomZ + 0.5f * fillFrac * rimHeightU );

	const idVec3 emptyComLocal = ( physicsObj.GetClipModel() != NULL && !physicsObj.GetBounds().IsCleared() )
		? physicsObj.GetBounds().GetCenter()
		: idVec3( 0.0f, 0.0f, localBottomZ + 0.5f * rimHeightU );

	const float blend = ( totalLb > 1.0e-4f ) ? ( fluidLb / totalLb ) : 0.0f;
	const idVec3 targetComLocal = emptyComLocal + ( fluidComLocal - emptyComLocal ) * blend;

	const bool massDirty = FC_ShouldUpdateDynamicMass( totalLb, appliedMassLb, emptyMassLb, volumeQ, capacityQ, forceUpdate || fromSnapshot );
	const bool comDirty = forceUpdate || fromSnapshot ||
		( !physicsObj.IsAtRest() && ( targetComLocal - appliedComLocal ).LengthSqr() >= ( SJ_CONTAINER_COM_HYSTERESIS_U * SJ_CONTAINER_COM_HYSTERESIS_U ) );

	if( massDirty || comDirty )
	{
		const float newMass = massDirty ? totalLb : appliedMassLb;
		const idVec3 newCom = targetComLocal;

		if( fromSnapshot )
		{
			physicsObj.SyncMassPropertiesOnly( newMass, newCom );
		}
		else
		{
			if( velHistoryValid )
			{
				const idVec3 comShiftWorld = ( newCom - appliedComLocal ) * physicsObj.GetAxis();
				prevLinVel += physicsObj.GetAngularVelocity().Cross( comShiftWorld );
			}
			physicsObj.SetMassAndCenterOfMass( newMass, newCom, false );
		}
		if( forceUpdate || fromSnapshot || massDirty )
		{
			appliedMassLb = newMass;
		}
		appliedComLocal = newCom;
	}
}

void idFluidContainer::StepSloshAndSpill( float dtSec )
{
	if( !std::isfinite( dtSec ) || dtSec <= 0.0f )
	{
		return;
	}

	sjSloshStepParams_t params = {};
	params.element = element;
	params.capacityQ = capacityQ;
	params.rimRadiusU = rimRadiusU;
	params.rimHeightU = rimHeightU;
	params.localBottomZ = localBottomZ;
	params.appliedComLocalZ = appliedComLocal.z;
	params.hasAppliedComLocalZ = true;
	params.sloshNaturalFreqHz = sloshNaturalFreqHz;
	params.sloshDampingRatio = sloshDampingRatio;
	params.openTop = openTop;
	params.shattered = shattered;
	params.atRest = physicsObj.IsAtRest();

	sjSloshStepOutput_t out;
	FC_StepContainerSloshODE(
		params,
		physicsObj.GetOrigin(),
		physicsObj.GetAxis(),
		physicsObj.GetLinearVelocity(),
		physicsObj.GetAngularVelocity(),
		gameLocal.GetGravity(),
		dtSec,
		prevLinVel,
		prevAngVel,
		velHistoryValid,
		thetaX,
		thetaY,
		omegaX,
		omegaY,
		volumeQ,
		isBurning,
		out );

	if( !physicsObj.IsAtRest() )
	{
		if( out.hasForce )
		{
			const idVec3 comWorld = physicsObj.GetOrigin() + physicsObj.GetCenterOfMass() * physicsObj.GetAxis();
			physicsObj.AddForce( 0, comWorld, out.reactionForceWorld );
		}
		if( out.hasTorque )
		{
			physicsObj.AddPassiveTorque( out.reactionTorqueWorld );
		}
	}

	if( out.spillQ > 0 )
	{
		FC_SpawnOrCoalesceSpillParcel( element, out.spillQ, out.spillPos, out.spillVel, isBurning, this );
	}
}

void idFluidContainer::StepDippingAndRefill( float dtSec )
{
	if( !openTop || shattered || volumeQ >= capacityQ || !std::isfinite( dtSec ) || dtSec <= 0.0f ||
		gameLocal.GameState() != GAMESTATE_ACTIVE || !SJ_FluidHasAnyActiveOrWetState() )
	{
		return;
	}

	const idMat3& axis = physicsObj.GetAxis();
	if( axis[2].z <= 0.25f )
	{
		return;
	}

	const float cosUp = idMath::ClampFloat( 0.25f, 1.0f, axis[2].z );
	const float tanStaticTilt = idMath::Sqrt( Max( 0.0f, 1.0f - cosUp * cosUp ) ) / cosUp;
	const float maxHoldFrac = idMath::ClampFloat( 0.0f, 1.0f, ( rimHeightU - rimRadiusU * tanStaticTilt ) / Max( 1.0f, rimHeightU ) );
	const int64_t maxHoldQ = static_cast<int64_t>( double( capacityQ ) * double( maxHoldFrac ) );
	if( volumeQ >= maxHoldQ )
	{
		return;
	}

	const idVec3 rimCenterWorld = physicsObj.GetOrigin() + idVec3( 0.0f, 0.0f, localBottomZ + rimHeightU ) * axis;
	const float wallT = Min( SJ_CONTAINER_WALL_THICKNESS_U, 0.25f * rimRadiusU );
	const float innerR = Max( 1.0f, rimRadiusU - wallT );
	// NM-4: Sample at the lowest point on the inner circular rim (collapses to rimCenterWorld when upright).
	idVec3 rimDownDir = idVec3( 0.0f, 0.0f, -1.0f ) - axis[2] * ( -axis[2].z );
	const float rimSlopeLen = rimDownDir.Normalize();
	const idVec3 rimWorld = ( rimSlopeLen > 1.0e-3f )
		? ( rimCenterWorld + rimDownDir * innerR )
		: rimCenterWorld;

	sjFluidSample_t sample;
	if( !SJ_FluidSamplePoint( rimWorld, sample ) || !sample.hasSpan || sample.totalLiquidDepth <= 0.5f || sample.surfaceZ <= rimWorld.z )
	{
		return;
	}

	int elemMask = 0;
	if( volumeQ == 0 )
	{
		elemMask = ( sample.topElement >= SJ_ELEM_WATER && sample.topElement < SJ_NUM_LIQUID_ELEMS )
			? ( 1 << static_cast<int>( sample.topElement ) )
			: 0;
	}
	else if( element == SJ_ELEM_WATER && sample.topElement == SJ_ELEM_BLOOD )
	{
		elemMask = ( 1 << SJ_ELEM_WATER ) | ( 1 << SJ_ELEM_BLOOD );
	}
	else
	{
		elemMask = ( 1 << static_cast<int>( element ) );
	}

	if( elemMask == 0 )
	{
		return;
	}

	const int64_t wantQ = Min<int64_t>(
		maxHoldQ - volumeQ,
		Max<int64_t>( 64, static_cast<int64_t>( double( capacityQ ) * 1.75 * double( dtSec ) ) ) );
	if( wantQ <= 0 )
	{
		return;
	}
	const idBounds drainBounds( rimWorld - idVec3( 24.0f, 24.0f, 24.0f ), rimWorld + idVec3( 24.0f, 24.0f, 24.0f ) );
	const sjFluidElement_t targetDrainElem = ( volumeQ == 0 ) ? sample.topElement : element;
	const uint32_t targetBodyId = ( targetDrainElem >= 0 && targetDrainElem < SJ_NUM_LIQUID_ELEMS && sample.layerBodyId[targetDrainElem] != 0u )
		? sample.layerBodyId[targetDrainElem]
		: sample.bodyId;

	sjFluidElement_t drainedElem = element;
	const int64_t drainedQ = SJ_FluidDrainVolume( drainBounds, elemMask, wantQ, &drainedElem, targetBodyId, rimWorld.z, true );
	if( drainedQ > 0 )
	{
		if( volumeQ == 0 )
		{
			element = drainedElem;
		}
		else if( element == SJ_ELEM_WATER && drainedElem == SJ_ELEM_BLOOD )
		{
			element = SJ_ELEM_BLOOD;
		}
		volumeQ = Min<int64_t>( maxHoldQ, volumeQ + drainedQ );
		if( sample.isBurning && ( element == SJ_ELEM_OIL || element == SJ_ELEM_LAVA ) )
		{
			isBurning = true;
		}
		SyncDynamicMassAndCOM( false );
	}
}

void idFluidContainer::FreeLiquidModelDef()
{
	if( liquidModelDefHandle >= 0 && gameRenderWorld != NULL )
	{
		gameRenderWorld->FreeEntityDef( liquidModelDefHandle );
	}
	liquidModelDefHandle = -1;

	if( liquidRenderModel != NULL && renderModelManager != NULL )
	{
		renderModelManager->FreeModel( liquidRenderModel );
	}
	liquidRenderModel = NULL;
	lastVisualVolumeQ = -1;
	lastVisualOrigin.Zero();
	lastVisualAxis.Identity();
}

void idFluidContainer::UpdateLiquidSurfaceVisual( bool forceRebuild )
{
	if( gameRenderWorld == NULL || renderModelManager == NULL || IsHidden() || shattered || volumeQ <= 0 )
	{
		FreeLiquidModelDef();
		return;
	}

	const bool geomDirty = forceRebuild ||
		liquidRenderModel == NULL ||
		lastVisualVolumeQ != volumeQ ||
		lastVisualElem != element ||
		lastVisualBurning != isBurning ||
		idMath::Fabs( lastVisualThetaX - thetaX ) > 2.5e-3f ||
		idMath::Fabs( lastVisualThetaY - thetaY ) > 2.5e-3f;

	const idVec3 curOrigin = GetPhysics()->GetOrigin();
	const idMat3 curAxis = GetPhysics()->GetAxis();
	if( !geomDirty &&
		liquidModelDefHandle != -1 &&
		curOrigin.Compare( lastVisualOrigin, 1.0e-3f ) &&
		curAxis.Compare( lastVisualAxis, 1.0e-5f ) )
	{
		return;
	}

	const idMaterial* mat = GetCachedContainerLiquidMaterial( element );
	if( mat == NULL )
	{
		FreeLiquidModelDef();
		return;
	}

	idBounds discBounds;
	discBounds.Clear();
	if( geomDirty )
	{
		constexpr int kSides = 12;
		constexpr float kContainerFluidInvUvScale = 1.0f / 128.0f; // world-scale UVs (1.0 UV = 128u) matching FluidVisuals
		const float safeRimRadius = ( std::isfinite( rimRadiusU ) && rimRadiusU > 2.0f ) ? rimRadiusU : 2.0f;
		const float safeRimHeight = ( std::isfinite( rimHeightU ) && rimHeightU > 1.0f ) ? rimHeightU : 1.0f;
		const float safeBotZ = std::isfinite( localBottomZ ) ? localBottomZ : 0.0f;
		const float wallT = Min( SJ_CONTAINER_WALL_THICKNESS_U, 0.25f * safeRimRadius );
		const float radius = Max( 1.0f, safeRimRadius - wallT - 0.15f );
		const float minZ = safeBotZ + 0.25f;
		const float maxZ = Max( minZ + 0.1f, safeBotZ + safeRimHeight - 0.1f );
		const float fillFrac = idMath::ClampFloat( 0.0f, 1.0f, GetFillFraction() );
		const float fillZ = safeBotZ + fillFrac * safeRimHeight;
		const float safeThetaX = std::isfinite( thetaX ) ? idMath::ClampFloat( -1.25f, 1.25f, thetaX ) : 0.0f;
		const float safeThetaY = std::isfinite( thetaY ) ? idMath::ClampFloat( -1.25f, 1.25f, thetaY ) : 0.0f;
		const float tanX = std::tan( safeThetaX );
		const float tanY = std::tan( safeThetaY );

		idVec3 surfNormal( -tanX, -tanY, 1.0f );
		if( !std::isfinite( surfNormal.x ) || !std::isfinite( surfNormal.y ) || !std::isfinite( surfNormal.z ) ||
			surfNormal.Normalize() <= 1.0e-6f )
		{
			surfNormal.Set( 0.0f, 0.0f, 1.0f );
		}

		const int numVerts = kSides + 1;
		const int numIndexes = kSides * 3;

		static float kCosRing[kSides];
		static float kSinRing[kSides];
		static bool kRingInit = false;
		if( !kRingInit )
		{
			for( int i = 0; i < kSides; ++i )
			{
				const float ang = idMath::TWO_PI * ( float( i ) / float( kSides ) );
				kCosRing[i] = std::cos( ang );
				kSinRing[i] = std::sin( ang );
			}
			kRingInit = true;
		}

		const float uvRad = Max( 1.0e-3f, radius * kContainerFluidInvUvScale );

		idVec3 discTang( 1.0f, 0.0f, 0.0f );
		discTang -= surfNormal * ( surfNormal * discTang );
		if( discTang.Normalize() <= 1.0e-4f )
		{
			discTang.Set( 0.0f, 1.0f, 0.0f );
			discTang -= surfNormal * ( surfNormal * discTang );
			if( discTang.Normalize() <= 1.0e-6f )
			{
				discTang.Set( 0.0f, 1.0f, 0.0f );
			}
		}
		idVec3 discBitang = surfNormal.Cross( discTang );
		if( discBitang.Normalize() <= 1.0e-6f )
		{
			discBitang.Set( 0.0f, 1.0f, 0.0f );
		}

		idBounds expectedDiscBounds;
		expectedDiscBounds.Clear();
		const float centerZ = idMath::ClampFloat( minZ, maxZ, fillZ );
		expectedDiscBounds.AddPoint( idVec3( 0.0f, 0.0f, centerZ ) );
		for( int i = 0; i < kSides; ++i )
		{
			const float ca = kCosRing[i];
			const float sa = kSinRing[i];
			const float zClipped = idMath::ClampFloat( minZ, maxZ, fillZ + radius * ( ca * tanX + sa * tanY ) );
			expectedDiscBounds.AddPoint( idVec3( radius * ca, radius * sa, zClipped ) );
		}

		auto fillDiscVerts = [&]( idDrawVert* verts, bool backSide )
		{
			const idVec3 vertNormal = backSide ? -surfNormal : surfNormal;

			idDrawVert& centerVert = verts[0];
			centerVert.Clear();
			centerVert.xyz.Set( 0.0f, 0.0f, centerZ );
			centerVert.SetTexCoord( 0.0f, 0.0f );
			centerVert.SetNormal( vertNormal );
			centerVert.SetTangent( discTang );
			centerVert.SetBiTangent( discBitang );
			centerVert.color[0] = 255;
			centerVert.color[1] = 255;
			centerVert.color[2] = 255;
			centerVert.color[3] = 255;

			for( int i = 0; i < kSides; ++i )
			{
				const float ca = kCosRing[i];
				const float sa = kSinRing[i];
				const float zClipped = idMath::ClampFloat( minZ, maxZ, fillZ + radius * ( ca * tanX + sa * tanY ) );

				idDrawVert& dv = verts[i + 1];
				dv.Clear();
				dv.xyz.Set( radius * ca, radius * sa, zClipped );
				dv.SetTexCoord( uvRad * ca, uvRad * sa );
				dv.SetNormal( vertNormal );
				dv.SetTangent( discTang );
				dv.SetBiTangent( discBitang );
				dv.color[0] = 255;
				dv.color[1] = 255;
				dv.color[2] = 255;
				dv.color[3] = 255;
			}
		};

		// NP-6: Update the 13-vert / 36-index liquid disc srfTriangles_t in place when topology,
		// surface count, bounds containment, and material are unchanged.
		bool reusedInPlace = false;
		if( !forceRebuild && liquidRenderModel != NULL && lastVisualElem == element )
		{
			const int numSurfs = liquidRenderModel->NumSurfaces();
			const int expectedSurfs = mat->ShouldCreateBackSides() ? 2 : 1;
			if( numSurfs == expectedSurfs )
			{
				const idBounds modelBounds = liquidRenderModel->Bounds();
				bool canReuse = !modelBounds.IsCleared() &&
					modelBounds.ContainsPoint( expectedDiscBounds[0] ) &&
					modelBounds.ContainsPoint( expectedDiscBounds[1] );
				for( int sIdx = 0; sIdx < numSurfs && canReuse; ++sIdx )
				{
					const modelSurface_t* ms = liquidRenderModel->Surface( sIdx );
					if( ms == NULL || ms->shader != mat || ms->geometry == NULL ||
						ms->geometry->numVerts != numVerts || ms->geometry->numIndexes != numIndexes ||
						ms->geometry->verts == NULL )
					{
						canReuse = false;
						break;
					}
				}
				if( canReuse )
				{
					for( int sIdx = 0; sIdx < numSurfs; ++sIdx )
					{
						srfTriangles_t* tris = liquidRenderModel->Surface( sIdx )->geometry;
						fillDiscVerts( tris->verts, sIdx != 0 );
						SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );
						discBounds.AddBounds( tris->bounds );
					}
					liquidRenderModel->FreeVertexCache();
					reusedInPlace = true;
				}
			}
		}

		if( !reusedInPlace )
		{
			if( liquidRenderModel == NULL )
			{
				liquidRenderModel = renderModelManager->AllocModel();
			}
			liquidRenderModel->InitEmpty( va( "_sj_container_liquid_%d", entityNumber ) );

			srfTriangles_t* tris = liquidRenderModel->AllocSurfaceTriangles( numVerts, numIndexes );
			fillDiscVerts( tris->verts, false );

			// CW front-face winding so (c - a) x (b - a) aligns with +surfNormal.
			for( int i = 0; i < kSides; ++i )
			{
				const int nextIdx = ( i + 1 ) % kSides;
				tris->indexes[i * 3 + 0] = 0;
				tris->indexes[i * 3 + 1] = static_cast<triIndex_t>( nextIdx + 1 );
				tris->indexes[i * 3 + 2] = static_cast<triIndex_t>( i + 1 );
			}

			tris->numVerts = numVerts;
			tris->numIndexes = numIndexes;
			tris->tangentsCalculated = true;
			SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );

			modelSurface_t surf = {};
			surf.id = 0;
			surf.shader = mat;
			surf.geometry = tris;
			liquidRenderModel->AddSurface( surf );
			liquidRenderModel->FinishSurfaces( false );
			discBounds = liquidRenderModel->Bounds();
		}

		lastVisualVolumeQ = volumeQ;
		lastVisualElem = element;
		lastVisualThetaX = thetaX;
		lastVisualThetaY = thetaY;
		lastVisualBurning = isBurning;
	}
	else if( liquidRenderModel != NULL )
	{
		if( liquidRenderModel->NumSurfaces() > 0 && liquidRenderModel->Surface( 0 )->geometry != NULL )
		{
			discBounds = liquidRenderModel->Surface( 0 )->geometry->bounds;
		}
		else
		{
			discBounds = liquidRenderModel->Bounds();
		}
	}

	memset( &liquidRenderEntity, 0, sizeof( liquidRenderEntity ) );
	liquidRenderEntity.hModel = liquidRenderModel;
	liquidRenderEntity.origin = curOrigin;
	liquidRenderEntity.axis = curAxis;
	liquidRenderEntity.bounds = discBounds.IsCleared() ? liquidRenderModel->Bounds() : discBounds;
	if( !liquidRenderEntity.bounds.IsCleared() && ( liquidRenderEntity.bounds[1].z - liquidRenderEntity.bounds[0].z ) < 0.25f )
	{
		liquidRenderEntity.bounds[0].z -= 0.125f;
		liquidRenderEntity.bounds[1].z += 0.125f;
	}
	liquidRenderEntity.noShadow = true;
	liquidRenderEntity.entityFlags = RE_FLAG_NO_STATIC_SHADOW_CACHE;
	liquidRenderEntity.shaderParms[SHADERPARM_RED] = 1.0f;
	liquidRenderEntity.shaderParms[SHADERPARM_GREEN] = 1.0f;
	liquidRenderEntity.shaderParms[SHADERPARM_BLUE] = 1.0f;
	liquidRenderEntity.shaderParms[SHADERPARM_ALPHA] = 1.0f;

	if( liquidModelDefHandle < 0 )
	{
		liquidRenderEntity.forceUpdate = 0;
		liquidModelDefHandle = gameRenderWorld->AddEntityDef( &liquidRenderEntity );
	}
	else
	{
		liquidRenderEntity.forceUpdate = geomDirty ? 1 : 0;
		gameRenderWorld->UpdateEntityDef( liquidModelDefHandle, &liquidRenderEntity );
		liquidRenderEntity.forceUpdate = 0;
	}
	lastVisualOrigin = curOrigin;
	lastVisualAxis = curAxis;
}

void idFluidContainer::Event_GetContainerVolume()
{
	idThread::ReturnFloat( float( volumeQ ) );
}

void idFluidContainer::Event_GetContainerFillFraction()
{
	idThread::ReturnFloat( GetFillFraction() );
}

void idFluidContainer::Event_GetContainerElement()
{
	idThread::ReturnString( SJ_FluidGetElementSpec( element ).name );
}

void idFluidContainer::Event_SetContainerVolume( float newVolQ )
{
	if( !std::isfinite( newVolQ ) )
	{
		newVolQ = 0.0f;
	}
	double clamped = double( newVolQ );
	if( clamped < 0.0 )
	{
		clamped = 0.0;
	}
	else if( clamped > double( capacityQ ) )
	{
		clamped = double( capacityQ );
	}
	const int64_t clampedQ = Min<int64_t>( capacityQ, Max<int64_t>( 0, static_cast<int64_t>( clamped + 0.5 ) ) );
	SetFluidContents( element, clampedQ, isBurning );
}
