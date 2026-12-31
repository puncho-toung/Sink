#ifndef SJ_RIGIDS_LOCAL_H
#define SJ_RIGIDS_LOCAL_H

#include "SJ_Colliders.h"
#include <algorithm>
#include <cmath>

namespace sj_rigids_detail
{
using namespace JPH;

constexpr float inertiaScale = SJ_KG * SJ_METERS * SJ_METERS;

inline Vec3 Load( const float v[3] )
{
	return Vec3( v[0], v[1], v[2] );
}

inline bool Bounded( const float v[3], float limit )
{
	return v &&
		std::isfinite( v[0] ) && std::isfinite( v[1] ) && std::isfinite( v[2] ) &&
		std::abs( v[0] ) <= limit && std::abs( v[1] ) <= limit && std::abs( v[2] ) <= limit;
}

// Jolt interprets an almost-zero SI tensor as a request for its fallback
// sphere. Diagonalize small tensors in units of their largest moment, then
// undo that scale on the inverse before assigning the new body an ID.
inline float InertiaUnit( const sjRigidInput_t& r )
{
	const float largest = std::max( { r.inertia[0][0], r.inertia[1][1], r.inertia[2][2] } ) * inertiaScale;
	return largest < 1.0e-5f ? largest : 1.0f;
}

inline MassProperties Properties( const sjRigidInput_t& r )
{
	MassProperties m;
	m.mMass = r.mass * SJ_KG;
	m.mInertia = Mat44::sIdentity();
	const float scale = 0.5f * inertiaScale / InertiaUnit( r );
	for ( int i = 0; i < 3; ++i )
		for ( int j = 0; j < 3; ++j )
			m.mInertia( i, j ) = ( r.inertia[i][j] + r.inertia[j][i] ) * scale;
	return m;
}

inline bool ValidMass( const sjRigidInput_t& r )
{
	if ( !( r.mass >= 1.0e-6f && r.mass <= 1.0e10f ) || !Bounded( r.center, 65504.0f / SJ_METERS ) ) return false;
	for ( int i = 0; i < 3; ++i )
	{
		if ( !( r.inertia[i][i] > 0.0f ) || !Bounded( r.inertia[i], 1.0e18f ) ) return false;
		for ( int j = i + 1; j < 3; ++j )
			if ( std::abs( r.inertia[i][j] - r.inertia[j][i] ) >
				1.0e-5f * std::max( 1.0f, std::abs( r.inertia[i][j] ) ) ) return false;
	}
	if ( !( InertiaUnit( r ) > 0.0f ) ) return false;
	const auto m = Properties( r );
	const auto& t = m.mInertia;
	const double a = t( 0, 0 ), b = t( 0, 1 ), c = t( 0, 2 ), d = t( 1, 1 ), e = t( 1, 2 ), f = t( 2, 2 );
	if ( a * d <= b * b || a * ( d * f - e * e ) + b * ( c * e - b * f ) + c * ( b * e - c * d ) <= 0 ) return false;
	Mat44 rotation;
	Vec3 diagonal;
	return m.DecomposePrincipalMomentsOfInertia( rotation, diagonal )
		&& diagonal.ReduceMin() * InertiaUnit( r ) > 1.0e-12f;
}

inline void SeedFluidSlotFromProbe( sjFluidQueryFn_t fluidQueryFn, void* fluidQueryUser, const Body& body,
	float& lastSurfaceZ, float lastVel[3], float& floatEquilTimer, bool& hadFluidLastStep )
{
	const AABox bounds = body.GetWorldSpaceBounds();
	const float boundsMinDoom[3]{ bounds.mMin.GetX() / SJ_METERS, bounds.mMin.GetY() / SJ_METERS, bounds.mMin.GetZ() / SJ_METERS };
	const float boundsMaxDoom[3]{ bounds.mMax.GetX() / SJ_METERS, bounds.mMax.GetY() / SJ_METERS, bounds.mMax.GetZ() / SJ_METERS };

	sjFluidProbe_t probe{};
	fluidQueryFn( boundsMinDoom, boundsMaxDoom, probe, fluidQueryUser );

	const bool nowInFluid = probe.hasFluid && probe.surfaceZ > boundsMinDoom[2] + 0.1f;
	hadFluidLastStep = nowInFluid;
	floatEquilTimer = 0.0f;
	if ( nowInFluid )
	{
		lastSurfaceZ = probe.surfaceZ;
		lastVel[0] = probe.velocity[0];
		lastVel[1] = probe.velocity[1];
		lastVel[2] = probe.velocity[2];
	}
	else
	{
		lastSurfaceZ = -1.0e30f;
		lastVel[0] = lastVel[1] = lastVel[2] = 0.0f;
	}
}
} // namespace sj_rigids_detail

#endif
