#include "SJ_Colliders.h"

#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Skeleton/Skeleton.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

using namespace JPH;

namespace
{
constexpr float kMaxCoordDoom = 65504.0f / SJ_METERS;
constexpr float kMaxVelDoom = 1.0e8f;
constexpr float kMinHalfExtentSI = 0.01f;

bool IsFinite3( const float v[3] )
{
	return std::isfinite( v[0] ) && std::isfinite( v[1] ) && std::isfinite( v[2] );
}

bool Bounded3( const float v[3], float limit )
{
	return IsFinite3( v ) &&
		std::abs( v[0] ) <= limit &&
		std::abs( v[1] ) <= limit &&
		std::abs( v[2] ) <= limit;
}

Vec3 LoadVec3( const float v[3] )
{
	return Vec3( v[0], v[1], v[2] );
}

void StoreVec3( float out[3], Vec3Arg v )
{
	out[0] = v.GetX();
	out[1] = v.GetY();
	out[2] = v.GetZ();
}

bool LoadAxisQuat( const float axis[3][3], Quat& outQuat )
{
	if ( !IsFinite3( axis[0] ) || !IsFinite3( axis[1] ) || !IsFinite3( axis[2] ) )
	{
		return false;
	}
	Vec3 x = LoadVec3( axis[0] );
	Vec3 y = LoadVec3( axis[1] );
	Vec3 z = LoadVec3( axis[2] );
	const float xLen = x.Length();
	const float yLen = y.Length();
	const float zLen = z.Length();
	if ( !( xLen > 0.9f && xLen < 1.1f && yLen > 0.9f && yLen < 1.1f && zLen > 0.9f && zLen < 1.1f ) )
	{
		return false;
	}
	x /= xLen;
	y = y - x * y.Dot( x );
	const float yOrthoLen = y.Length();
	if ( !( yOrthoLen > 0.9f ) )
	{
		return false;
	}
	y /= yOrthoLen;
	const Vec3 zExpected = x.Cross( y );
	if ( zExpected.Dot( z / zLen ) < 0.9f )
	{
		return false;
	}
	z = zExpected.Normalized();
	outQuat = Mat44( Vec4( x, 0.0f ), Vec4( y, 0.0f ), Vec4( z, 0.0f ), Vec4( 0.0f, 0.0f, 0.0f, 1.0f ) ).GetQuaternion().Normalized();
	return outQuat.IsNormalized();
}

bool ValidatePartPose( const sjRagdollPartPose_t& pose, RVec3& outPosSI, Quat& outRot )
{
	if ( !Bounded3( pose.origin, kMaxCoordDoom ) ||
		 !Bounded3( pose.linear, kMaxVelDoom ) ||
		 !Bounded3( pose.angular, kMaxVelDoom ) )
	{
		return false;
	}
	if ( !LoadAxisQuat( pose.axis, outRot ) )
	{
		return false;
	}
	outPosSI = RVec3( LoadVec3( pose.origin ) * SJ_METERS );
	return true;
}

bool ValidAxisPair( const float rawTwist[3], const float rawPlane[3] )
{
	if ( !IsFinite3( rawTwist ) || !IsFinite3( rawPlane ) )
	{
		return false;
	}
	const Vec3 t = LoadVec3( rawTwist );
	const float tLen = t.Length();
	if ( !( tLen > 1.0e-5f && std::isfinite( tLen ) ) )
	{
		return false;
	}
	const Vec3 tUnit = t / tLen;
	const Vec3 p = LoadVec3( rawPlane );
	const Vec3 pOrtho = p - tUnit * p.Dot( tUnit );
	const float pLen = pOrtho.Length();
	return pLen > 1.0e-5f && std::isfinite( pLen );
}

void OrthonormalizeAxes( const float rawTwist[3], const float rawPlane[3], Vec3& outTwist, Vec3& outPlane )
{
	Vec3 twist = IsFinite3( rawTwist ) ? LoadVec3( rawTwist ) : Vec3::sAxisX();
	const float twistLen = twist.Length();
	twist = twistLen > 1.0e-6f ? ( twist / twistLen ) : Vec3::sAxisX();

	Vec3 plane = IsFinite3( rawPlane ) ? LoadVec3( rawPlane ) : Vec3::sAxisY();
	plane = plane - twist * plane.Dot( twist );
	const float planeLen = plane.Length();
	plane = planeLen > 1.0e-6f ? ( plane / planeLen ) : twist.GetNormalizedPerpendicular();

	outTwist = twist;
	outPlane = plane;
}

RefConst<Shape> CreateFallbackBoxShape( const float halfExtents[3] )
{
	const float hx = std::isfinite( halfExtents[0] ) ? std::max( kMinHalfExtentSI, halfExtents[0] * SJ_METERS ) : kMinHalfExtentSI;
	const float hy = std::isfinite( halfExtents[1] ) ? std::max( kMinHalfExtentSI, halfExtents[1] * SJ_METERS ) : kMinHalfExtentSI;
	const float hz = std::isfinite( halfExtents[2] ) ? std::max( kMinHalfExtentSI, halfExtents[2] * SJ_METERS ) : kMinHalfExtentSI;
	const Vec3 he( hx, hy, hz );
	const float convRadius = std::min( SJ_RADIUS, he.ReduceMin() * 0.5f );
	BoxShapeSettings settings( he, convRadius );
	Shape::ShapeResult result = settings.Create();
	if ( result.HasError() )
	{
		return nullptr;
	}
	return result.Get();
}

Ref<TwoBodyConstraintSettings> BuildJointConstraintSettings( const sjRagdollJointDef_t& jdef, float& outDamp, float& outStiff )
{
	const RVec3 anchorSI = RVec3( LoadVec3( jdef.anchor ) * SJ_METERS );
	Vec3 twist = Vec3::sAxisX();
	Vec3 plane = Vec3::sAxisY();
	OrthonormalizeAxes( jdef.twistAxis, jdef.planeAxis, twist, plane );
	Vec3 twist2 = twist;
	Vec3 plane2 = plane;
	if ( jdef.useSeparateChildAxes )
	{
		OrthonormalizeAxes( jdef.twistAxis2, jdef.planeAxis2, twist2, plane2 );
	}

	outDamp = ( std::isfinite( jdef.viscousDamping ) && jdef.viscousDamping >= 0.0f ) ? jdef.viscousDamping : 5.0f;
	outStiff = ( std::isfinite( jdef.toneStiffness ) && jdef.toneStiffness >= 0.0f ) ? jdef.toneStiffness : 0.0f;

	switch ( jdef.type )
	{
		case SJ_JOINT_SWINGTWIST:
		{
			Ref<SwingTwistConstraintSettings> st = new SwingTwistConstraintSettings();
			st->mSpace = EConstraintSpace::WorldSpace;
			st->mPosition1 = anchorSI;
			st->mPosition2 = anchorSI;
			st->mTwistAxis1 = twist;
			st->mTwistAxis2 = twist2;
			st->mPlaneAxis1 = plane;
			st->mPlaneAxis2 = plane2;
			st->mSwingType = jdef.pyramidSwing ? ESwingType::Pyramid : ESwingType::Cone;

			const float normalCone = std::clamp( std::isfinite( jdef.normalHalfConeRad ) ? jdef.normalHalfConeRad : 0.785398f, 0.0f, JPH_PI );
			const float planeCone = std::clamp( std::isfinite( jdef.planeHalfConeRad ) ? jdef.planeHalfConeRad : 0.785398f, 0.0f, JPH_PI );
			float twistMin = std::clamp( std::isfinite( jdef.twistMinRad ) ? jdef.twistMinRad : -0.436332f, -JPH_PI, JPH_PI );
			float twistMax = std::clamp( std::isfinite( jdef.twistMaxRad ) ? jdef.twistMaxRad : 0.436332f, -JPH_PI, JPH_PI );
			if ( twistMin > twistMax )
			{
				std::swap( twistMin, twistMax );
			}
			st->mNormalHalfConeAngle = normalCone;
			st->mPlaneHalfConeAngle = planeCone;
			st->mTwistMinAngle = twistMin;
			st->mTwistMaxAngle = twistMax;
			st->mMaxFrictionTorque = 0.0f;
			st->mSwingMotorSettings = MotorSettings( ESpringMode::MassNormalizedStiffnessAndDamping, outStiff, outDamp );
			st->mTwistMotorSettings = MotorSettings( ESpringMode::MassNormalizedStiffnessAndDamping, outStiff, outDamp );
			return st.GetPtr();
		}

		case SJ_JOINT_HINGE:
		{
			Ref<HingeConstraintSettings> h = new HingeConstraintSettings();
			h->mSpace = EConstraintSpace::WorldSpace;
			h->mPoint1 = anchorSI;
			h->mPoint2 = anchorSI;
			h->mHingeAxis1 = twist;
			h->mHingeAxis2 = twist2;
			h->mNormalAxis1 = plane;
			h->mNormalAxis2 = plane2;

			float rawMin = std::isfinite( jdef.twistMinRad ) ? jdef.twistMinRad : -JPH_PI;
			float rawMax = std::isfinite( jdef.twistMaxRad ) ? jdef.twistMaxRad : JPH_PI;
			if ( rawMin > rawMax )
			{
				std::swap( rawMin, rawMax );
			}
			float limMin = std::clamp( rawMin, -JPH_PI, 0.0f );
			float limMax = std::clamp( rawMax, 0.0f, JPH_PI );
			if ( limMin == limMax )
			{
				limMin = -0.01f;
				limMax = 0.01f;
			}
			h->mLimitsMin = limMin;
			h->mLimitsMax = limMax;
			h->mLimitsSpringSettings = SpringSettings( ESpringMode::FrequencyAndDamping, 12.0f, 0.90f );
			h->mMaxFrictionTorque = 0.0f;
			h->mMotorSettings = MotorSettings( ESpringMode::MassNormalizedStiffnessAndDamping, outStiff, outDamp );
			return h.GetPtr();
		}

		case SJ_JOINT_FIXED:
		default:
		{
			Ref<FixedConstraintSettings> fx = new FixedConstraintSettings();
			fx->mSpace = EConstraintSpace::WorldSpace;
			fx->mAutoDetectPoint = false;
			fx->mPoint1 = anchorSI;
			fx->mPoint2 = anchorSI;
			fx->mAxisX1 = twist;
			fx->mAxisX2 = twist2;
			fx->mAxisY1 = plane;
			fx->mAxisY2 = plane2;
			outDamp = 0.0f;
			outStiff = 0.0f;
			return fx.GetPtr();
		}
	}
}
} // anonymous namespace

bool idSJRagdollManager::RegisterDef( const idSJColliders& owner, unsigned map, const sjRagdollDef_t& def, unsigned& outDefIndex, const char*& error )
{
	outDefIndex = 0;
	error = "invalid ragdoll definition";

	if ( def.defHash != 0 )
	{
		const auto it = defHashMap.find( def.defHash );
		if ( it != defHashMap.end() )
		{
			outDefIndex = it->second;
			error = nullptr;
			return true;
		}
	}

	if ( def.numParts < 1u || def.numParts > SJ_RAGDOLL_MAX_PARTS )
	{
		error = "invalid ragdoll part count";
		return false;
	}
	if ( def.numJoints > SJ_RAGDOLL_MAX_JOINTS )
	{
		error = "invalid ragdoll joint count";
		return false;
	}
	if ( !std::isfinite( def.friction ) || def.friction < 0.0f ||
		 !std::isfinite( def.restitution ) || def.restitution < 0.0f ||
		 !std::isfinite( def.linearDamping ) || def.linearDamping < 0.0f ||
		 !std::isfinite( def.angularDamping ) || def.angularDamping < 0.0f )
	{
		error = "invalid ragdoll material parameters";
		return false;
	}

	Quat bindQuats[SJ_RAGDOLL_MAX_PARTS];
	Vec3 bindOriginsSI[SJ_RAGDOLL_MAX_PARTS];
	for ( unsigned i = 0; i < def.numParts; ++i )
	{
		const sjRagdollPartDef_t& pdef = def.parts[i];
		if ( !std::isfinite( pdef.mass ) || !( pdef.mass >= 1.0e-3f && pdef.mass <= 1.0e8f ) )
		{
			error = "invalid ragdoll part mass";
			return false;
		}
		if ( !Bounded3( pdef.bindOrigin, kMaxCoordDoom ) || !Bounded3( pdef.centerOfMass, kMaxCoordDoom ) )
		{
			error = "invalid ragdoll part coordinates";
			return false;
		}
		if ( !LoadAxisQuat( pdef.bindAxis, bindQuats[i] ) )
		{
			error = "invalid ragdoll part bind axis";
			return false;
		}
		if ( pdef.parentIdx < -1 || pdef.parentIdx >= int( def.numParts ) || pdef.parentIdx == int( i ) )
		{
			error = "invalid ragdoll part parent index";
			return false;
		}
		bindOriginsSI[i] = LoadVec3( pdef.bindOrigin ) * SJ_METERS;
	}

	for ( unsigned k = 0; k < def.numJoints; ++k )
	{
		const sjRagdollJointDef_t& jdef = def.joints[k];
		if ( jdef.parentIdx < 0 || jdef.parentIdx >= int( def.numParts ) ||
			 jdef.childIdx < 0 || jdef.childIdx >= int( def.numParts ) ||
			 jdef.parentIdx == jdef.childIdx )
		{
			error = "invalid ragdoll joint part index";
			return false;
		}
		if ( jdef.type != SJ_JOINT_FIXED && jdef.type != SJ_JOINT_HINGE && jdef.type != SJ_JOINT_SWINGTWIST )
		{
			error = "invalid ragdoll joint type";
			return false;
		}
		if ( !Bounded3( jdef.anchor, kMaxCoordDoom ) || !IsFinite3( jdef.twistAxis ) || !IsFinite3( jdef.planeAxis ) )
		{
			error = "invalid ragdoll joint transform";
			return false;
		}
		if ( jdef.useSeparateChildAxes &&
			 ( !ValidAxisPair( jdef.twistAxis, jdef.planeAxis ) || !ValidAxisPair( jdef.twistAxis2, jdef.planeAxis2 ) ) )
		{
			error = "invalid ragdoll joint separate child axes";
			return false;
		}
	}

	// Build a deterministic topological ordering so parentJointIndex < jointIndex for Jolt Skeleton.
	def_t entry{};
	entry.defHash = def.defHash;
	entry.numParts = def.numParts;
	entry.selfCollision = def.selfCollision;
	if ( def.numParts <= 1u )
	{
		entry.singleIsland = true;
	}
	else
	{
		bool visited[SJ_RAGDOLL_MAX_PARTS]{};
		unsigned queue[SJ_RAGDOLL_MAX_PARTS]{};
		unsigned qHead = 0, qTail = 0;
		visited[0] = true;
		queue[qTail++] = 0u;
		while ( qHead < qTail )
		{
			const unsigned cur = queue[qHead++];
			for ( unsigned k = 0; k < def.numJoints; ++k )
			{
				const unsigned a = unsigned( def.joints[k].parentIdx );
				const unsigned b = unsigned( def.joints[k].childIdx );
				if ( a == cur && !visited[b] )
				{
					visited[b] = true;
					queue[qTail++] = b;
				}
				else if ( b == cur && !visited[a] )
				{
					visited[a] = true;
					queue[qTail++] = a;
				}
			}
		}
		entry.singleIsland = ( qTail == def.numParts );
	}
	bool placed[SJ_RAGDOLL_MAX_PARTS]{};
	unsigned topoCount = 0;
	while ( topoCount < def.numParts )
	{
		bool progressed = false;
		for ( unsigned i = 0; i < def.numParts; ++i )
		{
			if ( placed[i] ) continue;
			const int parent = def.parts[i].parentIdx;
			if ( parent < 0 || placed[unsigned( parent )] )
			{
				entry.partToJolt[i] = topoCount;
				entry.joltToPart[topoCount] = i;
				placed[i] = true;
				++topoCount;
				progressed = true;
			}
		}
		if ( !progressed )
		{
			error = "cyclic ragdoll part hierarchy";
			return false;
		}
	}

	Ref<Skeleton> skeleton = new Skeleton();
	for ( unsigned j = 0; j < def.numParts; ++j )
	{
		const unsigned callerIdx = entry.joltToPart[j];
		const int callerParent = def.parts[callerIdx].parentIdx;
		const int joltParent = callerParent >= 0 ? int( entry.partToJolt[unsigned( callerParent )] ) : -1;
		const std::string jointName = "part_" + std::to_string( callerIdx );
		skeleton->AddJoint( jointName, joltParent );
	}
	if ( !skeleton->AreJointsCorrectlyOrdered() )
	{
		error = "ragdoll skeleton ordering invariant";
		return false;
	}

	Ref<RagdollSettings> settings = new RagdollSettings();
	settings->mSkeleton = skeleton;
	settings->mParts.resize( def.numParts );

	Mat44 bindMats[SJ_RAGDOLL_MAX_PARTS];
	for ( unsigned j = 0; j < def.numParts; ++j )
	{
		const unsigned callerIdx = entry.joltToPart[j];
		const sjRagdollPartDef_t& pdef = def.parts[callerIdx];
		RefConst<Shape> shape;

		if ( pdef.shapeType == SJ_RSHAPE_CAPSULE )
		{
			const float hh = std::isfinite( pdef.halfHeight ) ? std::max( kMinHalfExtentSI, pdef.halfHeight * SJ_METERS ) : kMinHalfExtentSI;
			const float rad = std::isfinite( pdef.radius ) ? std::max( kMinHalfExtentSI, pdef.radius * SJ_METERS ) : kMinHalfExtentSI;
			CapsuleShapeSettings capSettings( hh, rad );
			Shape::ShapeResult capRes = capSettings.Create();
			if ( capRes.HasError() )
			{
				error = "failed to build ragdoll capsule shape";
				return false;
			}
			// Doom TRM_BONE capsules extend along part-local Z; Jolt CapsuleShape extends along local Y.
			RotatedTranslatedShapeSettings rotCapSettings( Vec3::sZero(), Quat::sRotation( Vec3::sAxisX(), 0.5f * JPH_PI ), capRes.Get() );
			Shape::ShapeResult rotCapRes = rotCapSettings.Create();
			if ( rotCapRes.HasError() )
			{
				error = "failed to rotate ragdoll capsule shape";
				return false;
			}
			shape = rotCapRes.Get();
		}
		else if ( pdef.shapeType == SJ_RSHAPE_TRACE )
		{
			const Shape* traceShape = owner.FindTraceShape( map, pdef.traceShape );
			shape = traceShape ? RefConst<Shape>( traceShape ) : CreateFallbackBoxShape( pdef.halfExtents );
		}
		else
		{
			shape = CreateFallbackBoxShape( pdef.halfExtents );
		}

		if ( !shape )
		{
			error = "failed to build ragdoll part shape";
			return false;
		}

		const Vec3 desiredComSI = LoadVec3( pdef.centerOfMass ) * SJ_METERS;
		const Vec3 comOffset = desiredComSI - shape->GetCenterOfMass();
		if ( !comOffset.IsNearZero( 1.0e-12f ) )
		{
			shape = new OffsetCenterOfMassShape( shape.GetPtr(), comOffset );
		}

		RagdollSettings::Part& part = settings->mParts[j];
		part.SetShape( shape );
		part.mPosition = RVec3( bindOriginsSI[callerIdx] );
		part.mRotation = bindQuats[callerIdx];
		part.mMotionType = EMotionType::Dynamic;
		part.mObjectLayer = SJ_MOVING;
		SJ_ApplyBodySettings( part );
		part.mMotionQuality = pdef.linearCast ? EMotionQuality::LinearCast : EMotionQuality::Discrete;
		part.mApplyGyroscopicForce = true;
		part.mLinearDamping = def.linearDamping;
		part.mAngularDamping = def.angularDamping;
		part.mFriction = def.friction;
		part.mRestitution = std::clamp( def.restitution, 0.0f, 1.0f );
		part.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
		part.mMassPropertiesOverride.mMass = pdef.mass * SJ_KG;

		bindMats[j] = Mat44::sRotationTranslation( bindQuats[callerIdx], bindOriginsSI[callerIdx] );
	}

	// Attach joints to mParts[joltChild].mToParent when matching skeleton parent, otherwise mAdditionalConstraints.
	struct jointCapInput_t
	{
		unsigned joltChild = 0;
		Vec3 anchorSI = Vec3::sZero();
		float explicitToneCapNm = 0.0f;
		float explicitPassiveCapNm = 0.0f;
	};
	jointMotorMeta_t partMeta[SJ_RAGDOLL_MAX_PARTS]{};
	jointCapInput_t partCapInput[SJ_RAGDOLL_MAX_PARTS]{};
	bool hasPartConstraint[SJ_RAGDOLL_MAX_PARTS]{};
	std::vector<jointMotorMeta_t> additionalMeta;
	std::vector<jointCapInput_t> additionalCapInput;
	additionalMeta.reserve( def.numJoints );
	additionalCapInput.reserve( def.numJoints );

	for ( unsigned k = 0; k < def.numJoints; ++k )
	{
		const sjRagdollJointDef_t& jdef = def.joints[k];
		const unsigned joltParent = entry.partToJolt[unsigned( jdef.parentIdx )];
		const unsigned joltChild = entry.partToJolt[unsigned( jdef.childIdx )];

		float damp = 0.0f;
		float stiff = 0.0f;
		Ref<TwoBodyConstraintSettings> cSettings = BuildJointConstraintSettings( jdef, damp, stiff );
		if ( !cSettings )
		{
			error = "failed to build ragdoll joint settings";
			return false;
		}
		const jointMotorMeta_t meta{ jdef.type, damp, stiff, 0.0f, 0.0f };
		const jointCapInput_t capIn{ joltChild, LoadVec3( jdef.anchor ) * SJ_METERS, jdef.toneTorqueCapNm, jdef.passiveTorqueCapNm };

		if ( skeleton->GetJoint( int( joltChild ) ).mParentJointIndex == int( joltParent ) && !hasPartConstraint[joltChild] )
		{
			settings->mParts[joltChild].mToParent = cSettings;
			partMeta[joltChild] = meta;
			partCapInput[joltChild] = capIn;
			hasPartConstraint[joltChild] = true;
		}
		else
		{
			settings->mAdditionalConstraints.emplace_back( int( joltParent ), int( joltChild ), cSettings.GetPtr() );
			additionalMeta.push_back( meta );
			additionalCapInput.push_back( capIn );
		}
	}

	// Build constraintMeta in exact JPH::Ragdoll::mConstraints order (mParts[0..N-1].mToParent, then mAdditionalConstraints).
	std::vector<jointCapInput_t> capInputs;
	entry.constraintMeta.reserve( def.numJoints );
	capInputs.reserve( def.numJoints );
	for ( unsigned j = 0; j < def.numParts; ++j )
	{
		if ( hasPartConstraint[j] )
		{
			entry.constraintMeta.push_back( partMeta[j] );
			capInputs.push_back( partCapInput[j] );
		}
	}
	for ( size_t idx = 0; idx < additionalMeta.size(); ++idx )
	{
		entry.constraintMeta.push_back( additionalMeta[idx] );
		capInputs.push_back( additionalCapInput[idx] );
	}

	if ( !settings->Stabilize() )
	{
		error = "ragdoll stabilization failed";
		return false;
	}

	// Derive biological per-joint torque caps AFTER Stabilize() using stabilized child masses and lever arms.
	for ( size_t k = 0; k < entry.constraintMeta.size(); ++k )
	{
		jointMotorMeta_t& meta = entry.constraintMeta[k];
		const jointCapInput_t& capIn = capInputs[k];
		const RagdollSettings::Part& childPart = settings->mParts[capIn.joltChild];
		const float childMassKg = std::max( 0.05f, childPart.mMassPropertiesOverride.mMass );
		const Vec3 childShapeCom = childPart.GetShape() ? childPart.GetShape()->GetCenterOfMass() : Vec3::sZero();
		const Vec3 childBindComSI = Vec3( childPart.mPosition ) + childPart.mRotation * childShapeCom;
		const float limbLenM = std::clamp( ( childBindComSI - capIn.anchorSI ).Length(), 0.12f, 0.65f );
		const float rawToneCap = 1.8f * childMassKg * 9.81f * limbLenM;
		const float rawPassiveCap = 0.35f * childMassKg * 9.81f * limbLenM;
		const float maxToneAuto = ( childMassKg <= 50.0f ) ? 110.0f : ( 2.5f * childMassKg * 9.81f * limbLenM );
		const float maxPassiveAuto = ( childMassKg <= 50.0f ) ? 22.0f : ( 0.50f * childMassKg * 9.81f * limbLenM );
		meta.toneTorqueCapNm = ( std::isfinite( capIn.explicitToneCapNm ) && capIn.explicitToneCapNm > 0.0f )
			? capIn.explicitToneCapNm
			: std::clamp( rawToneCap, 18.0f, maxToneAuto );
		meta.passiveTorqueCapNm = ( std::isfinite( capIn.explicitPassiveCapNm ) && capIn.explicitPassiveCapNm > 0.0f )
			? capIn.explicitPassiveCapNm
			: std::clamp( rawPassiveCap, 4.0f, maxPassiveAuto );
	}
	settings->CalculateConstraintPriorities();
	settings->CalculateBodyIndexToConstraintIndex();
	settings->CalculateConstraintIndexToBodyIdxPair();

	if ( def.selfCollision )
	{
		settings->DisableParentChildCollisions( bindMats, 0.005f );
		bool anyNoSelfCollide = false;
		for ( unsigned j = 0; j < def.numParts; ++j )
		{
			if ( !def.parts[entry.joltToPart[j]].selfCollide )
			{
				anyNoSelfCollide = true;
				break;
			}
		}
		if ( anyNoSelfCollide )
		{
			const auto* existing = static_cast<const GroupFilterTable*>( settings->mParts[0].mCollisionGroup.GetGroupFilter() );
			Ref<GroupFilterTable> table = existing ? new GroupFilterTable( *existing ) : new GroupFilterTable( def.numParts );
			for ( unsigned j = 0; j < def.numParts; ++j )
			{
				if ( !def.parts[entry.joltToPart[j]].selfCollide )
				{
					for ( unsigned k = 0; k < def.numParts; ++k )
					{
						if ( k != j )
						{
							table->DisableCollision( j, k );
						}
					}
				}
			}
			for ( unsigned j = 0; j < def.numParts; ++j )
			{
				settings->mParts[j].mCollisionGroup.SetSubGroupID( j );
				settings->mParts[j].mCollisionGroup.SetGroupFilter( table );
			}
		}
	}
	else
	{
		Ref<GroupFilterTable> table = new GroupFilterTable( def.numParts );
		for ( unsigned j = 0; j < def.numParts; ++j )
		{
			for ( unsigned k = j + 1; k < def.numParts; ++k )
			{
				table->DisableCollision( j, k );
			}
		}
		for ( unsigned j = 0; j < def.numParts; ++j )
		{
			settings->mParts[j].mCollisionGroup.SetSubGroupID( j );
			settings->mParts[j].mCollisionGroup.SetGroupFilter( table );
		}
	}

	entry.settings = settings;
	const unsigned defIdx = unsigned( defs.size() );
	defs.push_back( std::move( entry ) );
	if ( def.defHash != 0 )
	{
		defHashMap.emplace( def.defHash, defIdx );
	}
	outDefIndex = defIdx;
	error = nullptr;
	return true;
}

bool idSJRagdollManager::Create( PhysicsSystem& physics, const sjRagdollCreate_t& create, unsigned& outHandle, const char*& error )
{
	outHandle = 0;
	error = "invalid ragdoll creation arguments";

	if ( create.defIndex >= defs.size() )
	{
		error = "invalid ragdoll defIndex";
		return false;
	}
	const def_t& def = defs[create.defIndex];
	if ( physics.GetNumBodies() + def.numParts > physics.GetMaxBodies() )
	{
		error = "ragdoll body capacity";
		return false;
	}

	RVec3 initPosSI[SJ_RAGDOLL_MAX_PARTS];
	Quat initRot[SJ_RAGDOLL_MAX_PARTS];
	if ( create.initialPoses != nullptr )
	{
		if ( create.numParts != def.numParts )
		{
			error = "ragdoll initialPoses part count mismatch";
			return false;
		}
		for ( unsigned i = 0; i < def.numParts; ++i )
		{
			if ( !ValidatePartPose( create.initialPoses[i], initPosSI[i], initRot[i] ) )
			{
				error = "invalid ragdoll initial pose";
				return false;
			}
		}
	}

	++nextGroupID;
	if ( nextGroupID == CollisionGroup::cInvalidGroup )
	{
		++nextGroupID;
	}
	const CollisionGroup::GroupID groupID = nextGroupID;

	Ref<Ragdoll> ragdoll = def.settings->CreateRagdoll( groupID, 0, &physics );
	if ( !ragdoll )
	{
		error = "failed to create Jolt ragdoll";
		return false;
	}

	unsigned slotIdx = 0;
	if ( !freeSlots.empty() )
	{
		slotIdx = freeSlots.back();
		freeSlots.pop_back();
	}
	else
	{
		slotIdx = unsigned( instances.size() );
		instances.emplace_back();
		filterTable.emplace_back();
	}

	++nextHandle;
	if ( nextHandle == 0 )
	{
		nextHandle = 1;
	}
	const unsigned handle = nextHandle;

	auto& bodies = physics.GetBodyInterfaceNoLock();
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	const float initActive = ( std::isfinite( create.initialActiveTime ) && create.initialActiveTime > 0.0f )
		? create.initialActiveTime
		: 0.0f;

	// Tag every part body, assign ragdoll sleep profile, and apply initial transforms before broadphase insertion.
	for ( unsigned j = 0; j < def.numParts; ++j )
	{
		const unsigned callerIdx = def.joltToPart[j];
		const BodyID id = ragdoll->GetBodyID( int( j ) );
		Body* body = locks.TryGetBody( id );
		if ( body )
		{
			const std::uint64_t tag = SJ_USERDATA_RAGDOLL_BIT | ( std::uint64_t( slotIdx + 1 ) << 16 ) | std::uint64_t( callerIdx );
			body->SetUserData( tag );
			MotionProperties* mp = body->GetMotionProperties();
			mp->mSJ.mSleepProfile = 1;
			mp->mSJ.mActiveTime = initActive;
		}
		if ( create.initialPoses != nullptr )
		{
			bodies.SetPositionAndRotation( id, initPosSI[callerIdx], initRot[callerIdx], EActivation::DontActivate );
		}
	}

	ragdoll->AddToPhysicsSystem( create.startSleeping ? EActivation::DontActivate : EActivation::Activate, false );

	// Ensure mSleepProfile = 1 and apply initial velocities after activation (sleeping bodies must keep zero velocity).
	for ( unsigned j = 0; j < def.numParts; ++j )
	{
		const unsigned callerIdx = def.joltToPart[j];
		const BodyID id = ragdoll->GetBodyID( int( j ) );
		Body* body = locks.TryGetBody( id );
		if ( !body ) continue;
		MotionProperties* mp = body->GetMotionProperties();
		mp->mSJ.mSleepProfile = 1;
		mp->mSJ.mActiveTime = initActive;
		if ( !create.startSleeping && create.initialPoses != nullptr )
		{
			body->SetLinearVelocityClamped( LoadVec3( create.initialPoses[callerIdx].linear ) * SJ_METERS );
			body->SetAngularVelocityClamped( LoadVec3( create.initialPoses[callerIdx].angular ) );
		}
		else if ( create.startSleeping )
		{
			body->SetLinearVelocity( Vec3::sZero() );
			body->SetAngularVelocity( Vec3::sZero() );
		}
	}

	const float dampScale = ( std::isfinite( create.jointDampingScale ) && create.jointDampingScale >= 0.0f ) ? create.jointDampingScale : 1.0f;
	const float toneDur = ( std::isfinite( create.toneDurationSec ) && create.toneDurationSec > 0.0f ) ? create.toneDurationSec : 0.0f;
	const bool toneActive = ( toneDur > 0.0f && !create.startSleeping && initActive < toneDur );
	const float initU = toneActive ? std::clamp( initActive / toneDur, 0.0f, 1.0f ) : 1.0f;
	const float initFrac = toneActive ? ( ( 1.0f - initU ) * ( 1.0f - initU ) ) : 0.0f;

	const size_t numConstraints = ragdoll->GetConstraintCount();
	for ( size_t k = 0; k < numConstraints; ++k )
	{
		TwoBodyConstraint* c = ragdoll->GetConstraint( int( k ) );
		ownedConstraints.insert( c );
		if ( k >= def.constraintMeta.size() ) continue;
		const jointMotorMeta_t& meta = def.constraintMeta[k];
		const float damp = meta.viscousDamping * dampScale;
		const float stiff = toneActive ? ( meta.toneStiffness * initFrac ) : 0.0f;
		const float torqueCap = meta.passiveTorqueCapNm + ( toneActive ? ( meta.toneTorqueCapNm * initFrac ) : 0.0f );
		const bool enableMotor = ( stiff > 0.0f || damp > 0.0f );

		if ( c->GetSubType() == EConstraintSubType::SwingTwist )
		{
			auto* st = static_cast<SwingTwistConstraint*>( c );
			st->SetMaxFrictionTorque( 0.0f );
			st->GetSwingMotorSettings().mSpringSettings = SpringSettings( ESpringMode::MassNormalizedStiffnessAndDamping, stiff, damp );
			st->GetTwistMotorSettings().mSpringSettings = SpringSettings( ESpringMode::MassNormalizedStiffnessAndDamping, stiff, damp );
			st->GetSwingMotorSettings().SetTorqueLimit( torqueCap );
			st->GetTwistMotorSettings().SetTorqueLimit( 0.7f * torqueCap );
			st->SetTargetAngularVelocityCS( Vec3::sZero() );
			st->SetTargetOrientationCS( st->GetRotationInConstraintSpace() );
			st->SetSwingMotorState( enableMotor ? EMotorState::PositionAndVelocity : EMotorState::Off );
			st->SetTwistMotorState( enableMotor ? EMotorState::PositionAndVelocity : EMotorState::Off );
		}
		else if ( c->GetSubType() == EConstraintSubType::Hinge )
		{
			auto* h = static_cast<HingeConstraint*>( c );
			h->SetMaxFrictionTorque( 0.0f );
			h->GetMotorSettings().mSpringSettings = SpringSettings( ESpringMode::MassNormalizedStiffnessAndDamping, stiff, damp );
			h->GetMotorSettings().SetTorqueLimit( torqueCap );
			h->SetTargetAngularVelocity( 0.0f );
			h->SetTargetAngle( h->GetCurrentAngle() );
			h->SetMotorState( enableMotor ? EMotorState::PositionAndVelocity : EMotorState::Off );
		}
	}

	instance_t& inst = instances[slotIdx];
	inst.alive = true;
	inst.handle = handle;
	inst.defIndex = create.defIndex;
	inst.numParts = def.numParts;
	inst.entityTag = create.entityTag;
	inst.clipMask = create.clipMask;
	inst.contents = create.contents;
	inst.toneDurationSec = toneDur;
	inst.toneElapsed = initActive;
	inst.toneActive = toneActive;
	inst.jointDampingScale = dampScale;
	inst.impactEnabled = true;
	inst.hasPublishedOnce = false;
	inst.wasPublishedSleeping = false;
	inst.activeAtStepStart = !create.startSleeping;
	inst.held = false;
	inst.wasActiveBeforeHold = false;
	inst.pendingMoved = false;
	inst.lastActiveTime = initActive;
	inst.lastFluidSurfaceZ = -1.0e30f;
	inst.lastFluidVel[0] = inst.lastFluidVel[1] = inst.lastFluidVel[2] = 0.0f;
	inst.hadFluidLastStep = false;
	inst.ragdoll = ragdoll;
	inst.pendingImpact = {};
	inst.pendingImpactScore = 0.0f;
	for ( unsigned i = 0; i < def.numParts; ++i )
	{
		inst.cachedPoses[i] = {};
		inst.prevOrigins[i] = Vec3::sZero();
		inst.prevQuats[i] = Quat::sIdentity();
		inst.savedLinear[i] = Vec3::sZero();
		inst.savedAngular[i] = Vec3::sZero();
		inst.savedSJ[i] = {};
		inst.savedSJ[i].mSleepProfile = 1;
		inst.savedSJ[i].mActiveTime = initActive;
	}

	ragdollFilter_t& f = filterTable[slotIdx];
	f.entityTag = inst.entityTag;
	f.clipMask = inst.clipMask;
	f.contents = inst.contents;
	f.generation = handle;
	f.alive = true;
	f.selfCollide = def.selfCollision;
	f.impactEnabled = inst.impactEnabled;
	f.activeAtStepStart = inst.activeAtStepStart;

	handleToSlot.emplace( handle, slotIdx );
	++liveCount;
	if ( !create.startSleeping )
	{
		anyKnownActive = true;
	}
	if ( toneActive )
	{
		anyToneActive = true;
	}
	publishedDirty = true;
	allPublishedStablyAsleep = false;
	outHandle = handle;
	error = nullptr;
	return true;
}

idSJRagdollManager::instance_t* idSJRagdollManager::FindByHandle( unsigned handle )
{
	if ( handle == 0 ) return nullptr;
	const auto it = handleToSlot.find( handle );
	if ( it == handleToSlot.end() || it->second >= instances.size() ) return nullptr;
	instance_t& inst = instances[it->second];
	return ( inst.alive && inst.handle == handle ) ? &inst : nullptr;
}

const idSJRagdollManager::instance_t* idSJRagdollManager::FindByBody( const Body& body ) const
{
	const std::uint64_t tag = body.GetUserData();
	if ( ( tag & SJ_USERDATA_RAGDOLL_BIT ) == 0 ) return nullptr;
	const std::uint64_t slotPlus1 = ( tag & ~SJ_USERDATA_RAGDOLL_BIT ) >> 16;
	if ( slotPlus1 == 0 || slotPlus1 > instances.size() ) return nullptr;
	const instance_t& inst = instances[size_t( slotPlus1 - 1 )];
	return inst.alive ? &inst : nullptr;
}

idSJRagdollManager::instance_t* idSJRagdollManager::FindByBodyMutable( const Body& body )
{
	const std::uint64_t tag = body.GetUserData();
	if ( ( tag & SJ_USERDATA_RAGDOLL_BIT ) == 0 ) return nullptr;
	const std::uint64_t slotPlus1 = ( tag & ~SJ_USERDATA_RAGDOLL_BIT ) >> 16;
	if ( slotPlus1 == 0 || slotPlus1 > instances.size() ) return nullptr;
	instance_t& inst = instances[size_t( slotPlus1 - 1 )];
	return inst.alive ? &inst : nullptr;
}

void idSJRagdollManager::SyncFilterActive( unsigned slotIdx, bool active )
{
	if ( slotIdx < filterTable.size() )
	{
		filterTable[slotIdx].activeAtStepStart = active;
	}
}

bool idSJRagdollManager::IsInstanceActive( const BodyLockInterfaceNoLock& locks, const instance_t& inst ) const
{
	if ( !inst.alive || !inst.ragdoll || inst.held ) return false;
	const size_t bodyCount = inst.ragdoll->GetBodyCount();
	for ( size_t j = 0; j < bodyCount; ++j )
	{
		const Body* b = locks.TryGetBody( inst.ragdoll->GetBodyID( int( j ) ) );
		if ( b && b->IsActive() ) return true;
	}
	return false;
}

void idSJRagdollManager::ResetPartSleepState( PhysicsSystem& physics, const instance_t& inst ) const
{
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	const size_t bodyCount = inst.ragdoll->GetBodyCount();
	for ( size_t j = 0; j < bodyCount; ++j )
	{
		Body* body = locks.TryGetBody( inst.ragdoll->GetBodyID( int( j ) ) );
		if ( !body || !body->IsDynamic() ) continue;
		MotionProperties* mp = body->GetMotionProperties();
		mp->mSJ.mBrakeTime = 0.0f;
		mp->mSJ.mLongTime = 0.0f;
		mp->mSJ.mActiveTime = 0.0f;
		mp->mSJ.mSleepProfile = 1;
		body->ResetSleepTimer();
	}
}

void idSJRagdollManager::WakeNeighborsForRagdoll( PhysicsSystem& physics, idSJColliders& owner, const instance_t& inst )
{
	if ( !inst.ragdoll || inst.contents == 0u ) return;
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	const Vec3 expand = Vec3::sReplicate( physics.GetPhysicsSettings().mSpeculativeContactDistance );

	struct collector_t final : CollideShapeBodyCollector
	{
		explicit collector_t( std::vector<BodyID>& v ) : ids( v ) {}
		void AddHit( const BodyID& id ) override { ids.push_back( id ); }
		std::vector<BodyID>& ids;
	};
	owner.neighbors.clear();
	collector_t collector( owner.neighbors );
	const SpecifiedBroadPhaseLayerFilter movingFilter{ BroadPhaseLayer( SJ_MOVING ) };
	const size_t bodyCount = inst.ragdoll->GetBodyCount();
	for ( size_t j = 0; j < bodyCount; ++j )
	{
		const Body* partBody = locks.TryGetBody( inst.ragdoll->GetBodyID( int( j ) ) );
		if ( !partBody ) continue;
		AABox bounds = partBody->GetWorldSpaceBounds();
		bounds.ExpandBy( expand );
		physics.GetBroadPhaseQuery().CollideAABox( bounds, collector, movingFilter );
	}
	if ( owner.neighbors.empty() ) return;

	std::sort( owner.neighbors.begin(), owner.neighbors.end() );
	owner.neighbors.erase( std::unique( owner.neighbors.begin(), owner.neighbors.end() ), owner.neighbors.end() );

	for ( const BodyID id : owner.neighbors )
	{
		const Body* body = locks.TryGetBody( id );
		if ( !body || body->IsActive() ) continue;

		if ( ( body->GetUserData() & SJ_USERDATA_RAGDOLL_BIT ) != 0 )
		{
			const instance_t* otherInst = FindByBody( *body );
			if ( !otherInst || otherInst == &inst ) continue;
			if ( inst.entityTag != 0 && otherInst->entityTag == inst.entityTag ) continue;
			WakeByBody( physics, *body, inst.contents, unsigned( inst.entityTag ), 0u );
			continue;
		}

		const idSJColliders::slot_t* n = owner.Find( *body );
		if ( !n || n->edit.motion != SJ_RIGID ) continue;
		if ( inst.entityTag != 0 && ( n->edit.spawn == inst.entityTag || n->edit.owner == inst.entityTag ) ) continue;
		if ( ( n->rigid.mask & inst.contents ) == 0u ) continue;
		if ( body->IsDynamic() )
		{
			physics.GetBodyInterfaceNoLock().ActivateBody( id );
			owner.MarkSleepCandidate( n->edit.slot );
		}
		else if ( n->rigid.sleeping )
		{
			owner.slots[n->edit.slot].wakeOnRelease = true;
		}
	}
}

void idSJRagdollManager::Destroy( PhysicsSystem& physics, idSJColliders& owner, unsigned handle )
{
	if ( handle == 0 ) return;
	const auto it = handleToSlot.find( handle );
	if ( it == handleToSlot.end() ) return;
	const unsigned slotIdx = it->second;
	handleToSlot.erase( it );
	if ( slotIdx >= instances.size() ) return;

	instance_t& inst = instances[slotIdx];
	if ( !inst.alive ) return;

	if ( inst.ragdoll )
	{
		WakeNeighborsForRagdoll( physics, owner, inst );
		const size_t numConstraints = inst.ragdoll->GetConstraintCount();
		for ( size_t k = 0; k < numConstraints; ++k )
		{
			ownedConstraints.erase( inst.ragdoll->GetConstraint( int( k ) ) );
		}
		inst.ragdoll->RemoveFromPhysicsSystem( false );
		inst.ragdoll = nullptr;
	}

	if ( inst.held && heldCount > 0 ) --heldCount;
	inst.alive = false;
	inst.handle = 0;
	inst.numParts = 0;
	inst.activeAtStepStart = false;
	inst.wasPublishedSleeping = false;
	inst.held = false;
	inst.wasActiveBeforeHold = false;
	inst.pendingMoved = false;
	inst.lastFluidSurfaceZ = -1.0e30f;
	inst.lastFluidVel[0] = inst.lastFluidVel[1] = inst.lastFluidVel[2] = 0.0f;
	inst.hadFluidLastStep = false;
	inst.pendingImpact = {};
	inst.pendingImpactScore = 0.0f;
	if ( slotIdx < filterTable.size() )
	{
		filterTable[slotIdx].alive = false;
		filterTable[slotIdx].activeAtStepStart = false;
	}
	freeSlots.push_back( slotIdx );
	if ( liveCount > 0 ) --liveCount;
	if ( liveCount == 0 )
	{
		anyKnownActive = false;
		anyToneActive = false;
		heldCount = 0;
	}
	publishedDirty = true;
	allPublishedStablyAsleep = false;
}

bool idSJRagdollManager::SetPose( PhysicsSystem& physics, idSJColliders& owner, unsigned handle, const sjRagdollPartPose_t* poses, unsigned numParts, bool wake )
{
	instance_t* inst = FindByHandle( handle );
	if ( !inst || !inst->ragdoll || !poses || numParts != inst->numParts )
	{
		return false;
	}
	const def_t& def = defs[inst->defIndex];
	RVec3 posSI[SJ_RAGDOLL_MAX_PARTS];
	Quat rot[SJ_RAGDOLL_MAX_PARTS];
	for ( unsigned i = 0; i < numParts; ++i )
	{
		if ( !ValidatePartPose( poses[i], posSI[i], rot[i] ) )
		{
			return false;
		}
	}

	WakeNeighborsForRagdoll( physics, owner, *inst );

	auto& bodies = physics.GetBodyInterfaceNoLock();
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	for ( unsigned j = 0; j < numParts; ++j )
	{
		const unsigned callerIdx = def.joltToPart[j];
		const BodyID id = inst->ragdoll->GetBodyID( int( j ) );
		bodies.SetPositionAndRotation( id, posSI[callerIdx], rot[callerIdx], EActivation::DontActivate );
	}
	inst->ragdoll->ResetWarmStart();

	if ( !wake || inst->held )
	{
		WakeNeighborsForRagdoll( physics, owner, *inst );
	}

	if ( inst->held )
	{
		if ( wake )
		{
			inst->wasActiveBeforeHold = true;
		}
		for ( unsigned j = 0; j < numParts; ++j )
		{
			const unsigned callerIdx = def.joltToPart[j];
			if ( inst->wasActiveBeforeHold )
			{
				inst->savedLinear[j] = LoadVec3( poses[callerIdx].linear ) * SJ_METERS;
				inst->savedAngular[j] = LoadVec3( poses[callerIdx].angular );
			}
			else
			{
				inst->savedLinear[j] = Vec3::sZero();
				inst->savedAngular[j] = Vec3::sZero();
			}
			inst->savedSJ[j] = {};
			inst->savedSJ[j].mSleepProfile = 1;
		}
		inst->activeAtStepStart = false;
	}
	else
	{
		if ( wake )
		{
			inst->ragdoll->Activate( false );
			ResetPartSleepState( physics, *inst );
		}

		for ( unsigned j = 0; j < numParts; ++j )
		{
			const unsigned callerIdx = def.joltToPart[j];
			Body* body = locks.TryGetBody( inst->ragdoll->GetBodyID( int( j ) ) );
			if ( !body || !body->IsDynamic() ) continue;
			if ( body->IsActive() )
			{
				body->SetLinearVelocityClamped( LoadVec3( poses[callerIdx].linear ) * SJ_METERS );
				body->SetAngularVelocityClamped( LoadVec3( poses[callerIdx].angular ) );
			}
			else
			{
				body->SetLinearVelocity( Vec3::sZero() );
				body->SetAngularVelocity( Vec3::sZero() );
			}
		}
		inst->activeAtStepStart = IsInstanceActive( locks, *inst );
	}

	if ( inst->toneActive )
	{
		const size_t numConstraints = inst->ragdoll->GetConstraintCount();
		for ( size_t k = 0; k < numConstraints; ++k )
		{
			TwoBodyConstraint* c = inst->ragdoll->GetConstraint( int( k ) );
			if ( c->GetSubType() == EConstraintSubType::SwingTwist )
			{
				auto* st = static_cast<SwingTwistConstraint*>( c );
				st->SetTargetOrientationCS( st->GetRotationInConstraintSpace() );
			}
			else if ( c->GetSubType() == EConstraintSubType::Hinge )
			{
				auto* h = static_cast<HingeConstraint*>( c );
				h->SetTargetAngle( h->GetCurrentAngle() );
			}
		}
	}

	const unsigned slotIdx = unsigned( inst - instances.data() );
	SyncFilterActive( slotIdx, inst->activeAtStepStart );
	if ( inst->activeAtStepStart )
	{
		anyKnownActive = true;
	}
	inst->wasPublishedSleeping = false;
	publishedDirty = true;
	allPublishedStablyAsleep = false;
	return true;
}

bool idSJRagdollManager::QueueImpulse( PhysicsSystem& physics, unsigned handle, const sjRagdollImpulse_t& impulse )
{
	instance_t* inst = FindByHandle( handle );
	if ( !inst || !inst->alive || !inst->ragdoll || !inst->impactEnabled )
	{
		return false;
	}
	if ( !Bounded3( impulse.point, kMaxCoordDoom ) ||
		 !IsFinite3( impulse.dir ) ||
		 !std::isfinite( impulse.mag ) || !( impulse.mag > 1.0e-5f ) ||
		 !std::isfinite( impulse.spread ) ||
		 !std::isfinite( impulse.maxDeltaV ) || impulse.maxDeltaV < 0.0f ||
		 !std::isfinite( impulse.maxDeltaW ) || impulse.maxDeltaW < 0.0f )
	{
		return false;
	}
	Vec3 unitDir = LoadVec3( impulse.dir );
	const float dirLen = unitDir.Length();
	if ( !( dirLen > 1.0e-5f && std::isfinite( dirLen ) ) )
	{
		return false;
	}
	unitDir /= dirLen;

	const def_t& def = defs[inst->defIndex];
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	const size_t bodyCount = inst->ragdoll->GetBodyCount();

	float movableMassKg = 0.0f;
	for ( size_t j = 0; j < bodyCount; ++j )
	{
		const Body* b = locks.TryGetBody( inst->ragdoll->GetBodyID( int( j ) ) );
		if ( !b || b->IsStatic() ) continue;
		if ( !inst->held && !b->IsDynamic() ) continue;
		const float invM = inst->held ? b->GetMotionProperties()->GetInverseMassUnchecked() : b->GetMotionProperties()->GetInverseMass();
		if ( invM > 0.0f && std::isfinite( invM ) )
		{
			movableMassKg += 1.0f / invM;
		}
	}
	if ( !( movableMassKg > 1.0e-5f && std::isfinite( movableMassKg ) ) )
	{
		return false;
	}

	const float spread = std::clamp( impulse.spread, 0.0f, 1.0f );
	const bool hasLinCap = impulse.maxDeltaV > 0.0f;
	const bool hasAngCap = impulse.maxDeltaW > 0.0f;
	const float maxDeltaVSI = hasLinCap ? ( impulse.maxDeltaV * SJ_METERS ) : 0.0f;
	const float magSI = impulse.mag * ( SJ_KG * SJ_METERS );
	const float totalMagSI = hasLinCap ? std::min( magSI, maxDeltaVSI * movableMassKg ) : magSI;
	const float wholeSpeedSI = ( totalMagSI * spread ) / movableMassKg;
	const float localMagSI = totalMagSI * ( 1.0f - spread );

	auto clampVec = []( Vec3Arg v, float maxLen ) -> Vec3
	{
		const float lenSq = v.LengthSq();
		if ( lenSq > maxLen * maxLen && lenSq > 0.0f )
		{
			return v * ( maxLen / std::sqrt( lenSq ) );
		}
		return v;
	};

	if ( !inst->held )
	{
		inst->ragdoll->Activate( false );
		ResetPartSleepState( physics, *inst );
	}
	else
	{
		inst->wasActiveBeforeHold = true;
		for ( size_t j = 0; j < bodyCount; ++j )
		{
			inst->savedSJ[j] = {};
			inst->savedSJ[j].mSleepProfile = 1;
		}
	}

	if ( std::isfinite( wholeSpeedSI ) && wholeSpeedSI > 1.0e-5f )
	{
		for ( size_t j = 0; j < bodyCount; ++j )
		{
			Body* b = locks.TryGetBody( inst->ragdoll->GetBodyID( int( j ) ) );
			if ( !b || b->IsStatic() ) continue;
			if ( !inst->held && !b->IsDynamic() ) continue;
			const Vec3 curLin = inst->held ? inst->savedLinear[j] : b->GetLinearVelocity();
			float addSpeed = wholeSpeedSI;
			if ( hasLinCap )
			{
				const float curProj = std::max( 0.0f, curLin.Dot( unitDir ) );
				const float headroom = std::max( 0.0f, maxDeltaVSI - curProj );
				addSpeed = std::min( addSpeed, headroom );
			}
			if ( std::isfinite( addSpeed ) && addSpeed > 1.0e-5f )
			{
				if ( inst->held )
				{
					inst->savedLinear[j] = clampVec( curLin + unitDir * addSpeed, b->GetMotionProperties()->GetMaxLinearVelocity() );
				}
				else
				{
					b->SetLinearVelocityClamped( curLin + unitDir * addSpeed );
				}
			}
		}
	}

	if ( std::isfinite( localMagSI ) && localMagSI > 1.0e-5f )
	{
		const unsigned joltHitIdx = ( impulse.hitPartIdx >= 0 && unsigned( impulse.hitPartIdx ) < def.numParts )
			? def.partToJolt[unsigned( impulse.hitPartIdx )]
			: 0u;
		Body* hitBody = locks.TryGetBody( inst->ragdoll->GetBodyID( int( joltHitIdx ) ) );
		if ( hitBody && !hitBody->IsStatic() && ( inst->held || hitBody->IsDynamic() ) )
		{
			MotionProperties* mp = hitBody->GetMotionProperties();
			const float invM = inst->held ? mp->GetInverseMassUnchecked() : mp->GetInverseMass();
			if ( invM > 0.0f && std::isfinite( invM ) )
			{
				const float bodyMassKg = 1.0f / invM;
				const Vec3 curLin = inst->held ? inst->savedLinear[joltHitIdx] : hitBody->GetLinearVelocity();
				const Vec3 curAng = inst->held ? inst->savedAngular[joltHitIdx] : hitBody->GetAngularVelocity();
				float clampedMagSI = localMagSI;
				if ( hasLinCap )
				{
					const float curProj = std::max( 0.0f, curLin.Dot( unitDir ) );
					const float remDeltaV = std::max( 0.0f, maxDeltaVSI - curProj );
					clampedMagSI = std::min( clampedMagSI, remDeltaV * bodyMassKg );
				}
				if ( std::isfinite( clampedMagSI ) && clampedMagSI > 1.0e-5f )
				{
					const Vec3 localImpSI = unitDir * clampedMagSI;
					if ( inst->held )
					{
						inst->savedLinear[joltHitIdx] = clampVec( curLin + localImpSI * invM, mp->GetMaxLinearVelocity() );
					}
					else
					{
						hitBody->SetLinearVelocityClamped( curLin + localImpSI * invM );
					}

					const RVec3 pointSI = RVec3( LoadVec3( impulse.point ) * SJ_METERS );
					const Vec3 lever = Vec3( pointSI - hitBody->GetCenterOfMassPosition() );
					const Vec3 angImpSI = lever.Cross( localImpSI );
					Vec3 deltaW = Vec3::sZero();
					if ( inst->held )
					{
						const Mat44 bodyRot = Mat44::sRotation( hitBody->GetRotation() );
						deltaW = bodyRot.Multiply3x3( mp->GetLocalSpaceInverseInertiaUnchecked().Multiply3x3( bodyRot.Multiply3x3Transposed( angImpSI ) ) );
					}
					else
					{
						deltaW = mp->MultiplyWorldSpaceInverseInertiaByVector( hitBody->GetRotation(), angImpSI );
					}
					if ( hasAngCap )
					{
						const float angSpeed = deltaW.Length();
						if ( std::isfinite( angSpeed ) && angSpeed > 1.0e-5f )
						{
							const Vec3 angDir = deltaW / angSpeed;
							const float curAngProj = std::max( 0.0f, curAng.Dot( angDir ) );
							const float angHeadroom = std::max( 0.0f, impulse.maxDeltaW - curAngProj );
							if ( angSpeed > angHeadroom )
							{
								deltaW *= ( angHeadroom / angSpeed );
							}
						}
						else if ( !std::isfinite( angSpeed ) )
						{
							deltaW = Vec3::sZero();
						}
					}
					if ( !deltaW.IsNaN() )
					{
						if ( inst->held )
						{
							inst->savedAngular[joltHitIdx] = clampVec( curAng + deltaW, mp->GetMaxAngularVelocity() );
						}
						else
						{
							hitBody->SetAngularVelocityClamped( curAng + deltaW );
						}
					}
				}
			}
		}
	}

	if ( !inst->held )
	{
		inst->activeAtStepStart = true;
		SyncFilterActive( unsigned( inst - instances.data() ), true );
		anyKnownActive = true;
	}
	inst->wasPublishedSleeping = false;
	publishedDirty = true;
	allPublishedStablyAsleep = false;
	return true;
}

bool idSJRagdollManager::Wake( PhysicsSystem& physics, unsigned handle )
{
	instance_t* inst = FindByHandle( handle );
	if ( !inst || !inst->ragdoll )
	{
		return false;
	}
	if ( inst->held )
	{
		if ( !inst->wasActiveBeforeHold )
		{
			inst->wasActiveBeforeHold = true;
			for ( unsigned j = 0; j < inst->numParts; ++j )
			{
				inst->savedSJ[j] = {};
				inst->savedSJ[j].mSleepProfile = 1;
			}
			inst->wasPublishedSleeping = false;
			publishedDirty = true;
			allPublishedStablyAsleep = false;
		}
		return true;
	}
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	const size_t bodyCount = inst->ragdoll->GetBodyCount();
	bool allDynamicActive = true;
	for ( size_t j = 0; j < bodyCount; ++j )
	{
		const Body* b = locks.TryGetBody( inst->ragdoll->GetBodyID( int( j ) ) );
		if ( b && b->IsDynamic() && !b->IsActive() )
		{
			allDynamicActive = false;
			break;
		}
	}
	if ( allDynamicActive && inst->activeAtStepStart )
	{
		anyKnownActive = true;
		return true;
	}
	inst->ragdoll->Activate( false );
	ResetPartSleepState( physics, *inst );
	inst->activeAtStepStart = true;
	SyncFilterActive( unsigned( inst - instances.data() ), true );
	anyKnownActive = true;
	inst->wasPublishedSleeping = false;
	publishedDirty = true;
	allPublishedStablyAsleep = false;
	return true;
}

bool idSJRagdollManager::PutToRest( PhysicsSystem& physics, unsigned handle )
{
	instance_t* inst = FindByHandle( handle );
	if ( !inst || !inst->ragdoll )
	{
		return false;
	}
	if ( inst->toneActive )
	{
		const def_t& def = defs[inst->defIndex];
		inst->toneActive = false;
		const size_t numConstraints = inst->ragdoll->GetConstraintCount();
		for ( size_t k = 0; k < numConstraints; ++k )
		{
			const float passiveCap = ( k < def.constraintMeta.size() ) ? def.constraintMeta[k].passiveTorqueCapNm : 22.0f;
			TwoBodyConstraint* c = inst->ragdoll->GetConstraint( int( k ) );
			if ( c->GetSubType() == EConstraintSubType::SwingTwist )
			{
				auto* st = static_cast<SwingTwistConstraint*>( c );
				st->GetSwingMotorSettings().mSpringSettings.mStiffness = 0.0f;
				st->GetTwistMotorSettings().mSpringSettings.mStiffness = 0.0f;
				st->GetSwingMotorSettings().SetTorqueLimit( passiveCap );
				st->GetTwistMotorSettings().SetTorqueLimit( 0.7f * passiveCap );
				if ( st->GetSwingMotorSettings().mSpringSettings.mDamping <= 0.0f )
				{
					st->SetSwingMotorState( EMotorState::Off );
				}
				if ( st->GetTwistMotorSettings().mSpringSettings.mDamping <= 0.0f )
				{
					st->SetTwistMotorState( EMotorState::Off );
				}
			}
			else if ( c->GetSubType() == EConstraintSubType::Hinge )
			{
				auto* h = static_cast<HingeConstraint*>( c );
				h->GetMotorSettings().mSpringSettings.mStiffness = 0.0f;
				h->GetMotorSettings().SetTorqueLimit( passiveCap );
				if ( h->GetMotorSettings().mSpringSettings.mDamping <= 0.0f )
				{
					h->SetMotorState( EMotorState::Off );
				}
			}
		}
	}

	inst->wasActiveBeforeHold = false;
	auto& bodies = physics.GetBodyInterfaceNoLock();
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	const size_t bodyCount = inst->ragdoll->GetBodyCount();
	for ( size_t j = 0; j < bodyCount; ++j )
	{
		inst->savedLinear[j] = Vec3::sZero();
		inst->savedAngular[j] = Vec3::sZero();
		inst->savedSJ[j] = {};
		inst->savedSJ[j].mSleepProfile = 1;
		const BodyID id = inst->ragdoll->GetBodyID( int( j ) );
		Body* body = locks.TryGetBody( id );
		if ( !body ) continue;
		bodies.DeactivateBody( id );
		body->SetLinearVelocity( Vec3::sZero() );
		body->SetAngularVelocity( Vec3::sZero() );
		if ( body->IsDynamic() )
		{
			body->ResetForce();
			body->ResetTorque();
		}
	}
	inst->activeAtStepStart = false;
	SyncFilterActive( unsigned( inst - instances.data() ), false );
	inst->wasPublishedSleeping = false;
	publishedDirty = true;
	allPublishedStablyAsleep = false;
	return true;
}

bool idSJRagdollManager::SetImpactEnabled( unsigned handle, bool enabled )
{
	instance_t* inst = FindByHandle( handle );
	if ( !inst )
	{
		return false;
	}
	inst->impactEnabled = enabled;
	const unsigned slotIdx = unsigned( inst - instances.data() );
	if ( slotIdx < filterTable.size() )
	{
		filterTable[slotIdx].impactEnabled = enabled;
	}
	return true;
}

bool idSJRagdollManager::SetMasks( PhysicsSystem& physics, idSJColliders& owner, unsigned handle, unsigned clipMask, unsigned contents )
{
	instance_t* inst = FindByHandle( handle );
	if ( !inst || !inst->ragdoll )
	{
		return false;
	}
	if ( inst->clipMask == clipMask && inst->contents == contents )
	{
		return true;
	}
	const bool clearedBits = ( inst->contents & ~contents ) != 0u || ( inst->clipMask & ~clipMask ) != 0u;
	const bool addedBits = ( ~inst->contents & contents ) != 0u || ( ~inst->clipMask & clipMask ) != 0u;
	if ( clearedBits )
	{
		WakeNeighborsForRagdoll( physics, owner, *inst );
	}
	inst->clipMask = clipMask;
	inst->contents = contents;
	const unsigned slotIdx = unsigned( inst - instances.data() );
	if ( slotIdx < filterTable.size() )
	{
		filterTable[slotIdx].clipMask = clipMask;
		filterTable[slotIdx].contents = contents;
	}
	auto& bodies = physics.GetBodyInterfaceNoLock();
	const size_t bodyCount = inst->ragdoll->GetBodyCount();
	for ( size_t j = 0; j < bodyCount; ++j )
	{
		bodies.InvalidateContactCache( inst->ragdoll->GetBodyID( int( j ) ) );
	}
	if ( addedBits )
	{
		WakeNeighborsForRagdoll( physics, owner, *inst );
	}
	return true;
}

bool idSJRagdollManager::SetVelocity( PhysicsSystem& physics, unsigned handle, int partIdx,
	const float linear[3], const float angular[3], bool setLinear, bool setAngular )
{
	instance_t* inst = FindByHandle( handle );
	if ( !inst || !inst->ragdoll )
	{
		return false;
	}
	if ( partIdx >= int( inst->numParts ) )
	{
		return false;
	}
	if ( !setLinear && !setAngular )
	{
		return true;
	}
	if ( setLinear && ( !linear || !Bounded3( linear, kMaxVelDoom ) ) )
	{
		return false;
	}
	if ( setAngular && ( !angular || !Bounded3( angular, kMaxVelDoom ) ) )
	{
		return false;
	}

	const def_t& def = defs[inst->defIndex];
	const Vec3 linSI = setLinear ? ( LoadVec3( linear ) * SJ_METERS ) : Vec3::sZero();
	const Vec3 angRad = setAngular ? LoadVec3( angular ) : Vec3::sZero();
	const unsigned startPart = ( partIdx < 0 ) ? 0u : unsigned( partIdx );
	const unsigned endPart = ( partIdx < 0 ) ? inst->numParts : ( unsigned( partIdx ) + 1u );

	if ( inst->held )
	{
		for ( unsigned callerIdx = startPart; callerIdx < endPart; ++callerIdx )
		{
			const unsigned joltIdx = def.partToJolt[callerIdx];
			if ( setLinear ) inst->savedLinear[joltIdx] = linSI;
			if ( setAngular ) inst->savedAngular[joltIdx] = angRad;
			inst->savedSJ[joltIdx] = {};
			inst->savedSJ[joltIdx].mSleepProfile = 1;
		}
		inst->wasActiveBeforeHold = true;
		inst->wasPublishedSleeping = false;
		publishedDirty = true;
		allPublishedStablyAsleep = false;
		return true;
	}

	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	inst->ragdoll->Activate( false );
	ResetPartSleepState( physics, *inst );

	for ( unsigned callerIdx = startPart; callerIdx < endPart; ++callerIdx )
	{
		const unsigned joltIdx = def.partToJolt[callerIdx];
		Body* body = locks.TryGetBody( inst->ragdoll->GetBodyID( int( joltIdx ) ) );
		if ( !body || !body->IsDynamic() ) continue;
		if ( setLinear )
		{
			body->SetLinearVelocityClamped( linSI );
		}
		if ( setAngular )
		{
			body->SetAngularVelocityClamped( angRad );
		}
	}

	inst->activeAtStepStart = true;
	SyncFilterActive( unsigned( inst - instances.data() ), true );
	anyKnownActive = true;
	inst->wasPublishedSleeping = false;
	publishedDirty = true;
	allPublishedStablyAsleep = false;
	return true;
}

bool idSJRagdollManager::SetGravityFactor( PhysicsSystem& physics, unsigned handle, float gravityFactor )
{
	instance_t* inst = FindByHandle( handle );
	if ( !inst || !inst->ragdoll || !std::isfinite( gravityFactor ) )
	{
		return false;
	}
	const float clamped = std::clamp( gravityFactor, 0.0f, 10.0f );
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	const size_t bodyCount = inst->ragdoll->GetBodyCount();
	for ( size_t j = 0; j < bodyCount; ++j )
	{
		Body* body = locks.TryGetBody( inst->ragdoll->GetBodyID( int( j ) ) );
		if ( !body || body->IsStatic() ) continue;
		body->GetMotionProperties()->SetGravityFactor( clamped );
	}
	return true;
}

bool idSJRagdollManager::SetHeld( PhysicsSystem& physics, unsigned handle, bool held )
{
	instance_t* inst = FindByHandle( handle );
	if ( !inst || !inst->ragdoll )
	{
		return false;
	}
	if ( inst->held == held )
	{
		return true;
	}

	auto& bodies = physics.GetBodyInterfaceNoLock();
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	const size_t bodyCount = inst->ragdoll->GetBodyCount();

	if ( held )
	{
		inst->wasActiveBeforeHold = IsInstanceActive( locks, *inst );
		for ( size_t j = 0; j < bodyCount; ++j )
		{
			const BodyID id = inst->ragdoll->GetBodyID( int( j ) );
			Body* body = locks.TryGetBody( id );
			if ( !body )
			{
				inst->savedLinear[j] = Vec3::sZero();
				inst->savedAngular[j] = Vec3::sZero();
				inst->savedSJ[j] = {};
				inst->savedSJ[j].mSleepProfile = 1;
				continue;
			}
			inst->savedLinear[j] = body->GetLinearVelocity();
			inst->savedAngular[j] = body->GetAngularVelocity();
			if ( !body->IsStatic() )
			{
				inst->savedSJ[j] = body->GetMotionProperties()->mSJ;
			}
			else
			{
				inst->savedSJ[j] = {};
				inst->savedSJ[j].mSleepProfile = 1;
			}
			if ( body->IsDynamic() )
			{
				bodies.DeactivateBody( id );
				body->SetLinearVelocity( Vec3::sZero() );
				body->SetAngularVelocity( Vec3::sZero() );
				bodies.SetMotionTypePreserveSJ( id, EMotionType::Kinematic, EActivation::DontActivate );
			}
		}
		inst->held = true;
		++heldCount;
		inst->activeAtStepStart = false;
		SyncFilterActive( unsigned( inst - instances.data() ), false );
		inst->wasPublishedSleeping = false;
		publishedDirty = true;
		allPublishedStablyAsleep = false;
	}
	else
	{
		inst->held = false;
		if ( heldCount > 0 ) --heldCount;
		for ( size_t j = 0; j < bodyCount; ++j )
		{
			const BodyID id = inst->ragdoll->GetBodyID( int( j ) );
			Body* body = locks.TryGetBody( id );
			if ( !body ) continue;
			if ( body->IsKinematic() )
			{
				bodies.SetMotionTypePreserveSJ( id, EMotionType::Dynamic, EActivation::DontActivate );
			}
		}
		const bool resumeActive = inst->wasActiveBeforeHold;
		inst->wasActiveBeforeHold = false;
		if ( resumeActive )
		{
			inst->ragdoll->Activate( false );
			for ( size_t j = 0; j < bodyCount; ++j )
			{
				Body* body = locks.TryGetBody( inst->ragdoll->GetBodyID( int( j ) ) );
				if ( !body || !body->IsDynamic() ) continue;
				body->SetLinearVelocityClamped( inst->savedLinear[j] );
				body->SetAngularVelocityClamped( inst->savedAngular[j] );
				MotionProperties* mp = body->GetMotionProperties();
				mp->mSJ = inst->savedSJ[j];
				mp->mSJ.mSleepProfile = 1;
			}
			inst->activeAtStepStart = true;
			anyKnownActive = true;
		}
		else
		{
			for ( size_t j = 0; j < bodyCount; ++j )
			{
				Body* body = locks.TryGetBody( inst->ragdoll->GetBodyID( int( j ) ) );
				if ( !body || !body->IsDynamic() ) continue;
				body->SetLinearVelocity( Vec3::sZero() );
				body->SetAngularVelocity( Vec3::sZero() );
				MotionProperties* mp = body->GetMotionProperties();
				mp->mSJ = inst->savedSJ[j];
				mp->mSJ.mSleepProfile = 1;
			}
			inst->activeAtStepStart = false;
		}
		SyncFilterActive( unsigned( inst - instances.data() ), inst->activeAtStepStart );
		inst->wasPublishedSleeping = false;
		publishedDirty = true;
		allPublishedStablyAsleep = false;
	}
	return true;
}

bool idSJRagdollManager::GetDefPartMasses( unsigned defIndex, float* outMassesLb, unsigned maxParts, unsigned& outCount ) const
{
	outCount = 0;
	if ( defIndex >= defs.size() )
	{
		return false;
	}
	const def_t& def = defs[defIndex];
	outCount = def.numParts;
	if ( !def.settings || def.settings->mParts.size() < def.numParts || !outMassesLb || maxParts < def.numParts )
	{
		return false;
	}
	for ( unsigned callerIdx = 0; callerIdx < def.numParts; ++callerIdx )
	{
		const unsigned joltIdx = def.partToJolt[callerIdx];
		const float massKg = def.settings->mParts[joltIdx].mMassPropertiesOverride.mMass;
		outMassesLb[callerIdx] = ( std::isfinite( massKg ) && massKg > 0.0f ) ? ( massKg / SJ_KG ) : 0.0f;
	}
	return true;
}

bool idSJRagdollManager::SetPartMass( PhysicsSystem& physics, unsigned handle, int partIdx, float massLb )
{
	if ( !std::isfinite( massLb ) || !( massLb >= 1.0e-3f && massLb <= 1.0e8f ) )
	{
		return false;
	}
	instance_t* inst = FindByHandle( handle );
	if ( !inst || !inst->ragdoll || partIdx < 0 || unsigned( partIdx ) >= inst->numParts )
	{
		return false;
	}
	const def_t& def = defs[inst->defIndex];
	const unsigned joltIdx = def.partToJolt[unsigned( partIdx )];
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	Body* body = locks.TryGetBody( inst->ragdoll->GetBodyID( int( joltIdx ) ) );
	if ( !body || body->IsStatic() )
	{
		return false;
	}
	MotionProperties* mp = body->GetMotionProperties();
	if ( !mp )
	{
		return false;
	}
	const float massKg = massLb * SJ_KG;
	if ( mp->GetInverseMassUnchecked() > 0.0f )
	{
		mp->ScaleToMass( massKg );
	}
	else
	{
		MassProperties shapeMp = body->GetShape()->GetMassProperties();
		shapeMp.ScaleToMass( massKg );
		mp->SetMassProperties( mp->GetAllowedDOFs(), shapeMp );
	}
	return true;
}

void idSJRagdollManager::ApplyFluidBuoyancy( PhysicsSystem& physics, sjFluidQueryFn_t fluidQueryFn, void* fluidQueryUser, Vec3Arg defaultGravitySI, float dt )
{
	(void)defaultGravitySI;
	if ( fluidQueryFn == nullptr || liveCount == 0 || !( dt > 0.0f ) ) return;
	if ( !anyKnownActive && physics.GetNumActiveBodies( EBodyType::RigidBody ) == 0 ) return;

	const Vec3 worldGravSI = physics.GetGravity();
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	for ( instance_t& inst : instances )
	{
		if ( !inst.alive || !inst.ragdoll || inst.held ) continue;

		AABox unionBounds;
		bool anyActivePart = false;
		const size_t bodyCount = inst.ragdoll->GetBodyCount();
		for ( size_t j = 0; j < bodyCount; ++j )
		{
			const Body* b = locks.TryGetBody( inst.ragdoll->GetBodyID( int( j ) ) );
			if ( !b || !b->IsDynamic() || !b->IsActive() ) continue;
			unionBounds.Encapsulate( b->GetWorldSpaceBounds() );
			anyActivePart = true;
		}
		if ( !anyActivePart ) continue;

		const float boundsMinDoom[3]{
			unionBounds.mMin.GetX() / SJ_METERS,
			unionBounds.mMin.GetY() / SJ_METERS,
			unionBounds.mMin.GetZ() / SJ_METERS
		};
		const float boundsMaxDoom[3]{
			unionBounds.mMax.GetX() / SJ_METERS,
			unionBounds.mMax.GetY() / SJ_METERS,
			unionBounds.mMax.GetZ() / SJ_METERS
		};

		sjFluidProbe_t probe{};
		fluidQueryFn( boundsMinDoom, boundsMaxDoom, probe, fluidQueryUser );
		const float wf = std::clamp( std::isfinite( probe.wetFraction ) ? probe.wetFraction : 1.0f, 0.0f, 1.0f );
		if ( !probe.hasFluid || !std::isfinite( probe.surfaceZ ) || !( probe.relDensity > 0.0f ) || !( wf > 1.0e-5f ) )
		{
			inst.hadFluidLastStep = false;
			inst.lastFluidSurfaceZ = -1.0e30f;
			inst.lastFluidVel[0] = inst.lastFluidVel[1] = inst.lastFluidVel[2] = 0.0f;
			continue;
		}

		inst.hadFluidLastStep = true;
		inst.lastFluidSurfaceZ = probe.surfaceZ;
		inst.lastFluidVel[0] = probe.velocity[0];
		inst.lastFluidVel[1] = probe.velocity[1];
		inst.lastFluidVel[2] = probe.velocity[2];

		const float surfaceZ_SI = probe.surfaceZ * SJ_METERS;
		const float rhoSI = 1000.0f * std::max( 0.05f, probe.relDensity );
		const Vec3 vFluidSI( probe.velocity[0] * SJ_METERS, probe.velocity[1] * SJ_METERS, probe.velocity[2] * SJ_METERS );
		const float linDrag = std::max( 0.0f, probe.linearDrag );
		const float angDrag = std::max( 0.0f, probe.angularDrag );

		for ( size_t j = 0; j < bodyCount; ++j )
		{
			Body* body = locks.TryGetBody( inst.ragdoll->GetBodyID( int( j ) ) );
			if ( !body || !body->IsDynamic() || !body->IsActive() ) continue;

			const AABox partBounds = body->GetWorldSpaceBounds();
			if ( partBounds.mMin.GetZ() >= surfaceZ_SI ) continue;

			MotionProperties* mp = body->GetMotionProperties();
			const float invMass = mp ? mp->GetInverseMass() : 0.0f;
			if ( !( invMass > 0.0f ) ) continue;

			float totalVolSI = 0.0f;
			float submergedVolSI = 0.0f;
			Vec3 relCobSI = Vec3::sZero();
			body->GetSubmergedVolume( RVec3( 0.0f, 0.0f, surfaceZ_SI ), Vec3( 0.0f, 0.0f, 1.0f ), totalVolSI, submergedVolSI, relCobSI );
			if ( totalVolSI <= 1.0e-8f )
			{
				const Vec3 sizeSI = partBounds.GetSize();
				totalVolSI = std::max( 1.0e-8f, sizeSI.GetX() * sizeSI.GetY() * sizeSI.GetZ() );
				const float subHeightSI = std::clamp( surfaceZ_SI - partBounds.mMin.GetZ(), 0.0f, sizeSI.GetZ() );
				const float frac = sizeSI.GetZ() > 1.0e-6f ? ( subHeightSI / sizeSI.GetZ() ) : 0.0f;
				submergedVolSI = totalVolSI * frac;
				const Vec3 cobWorldSI( partBounds.GetCenter().GetX(), partBounds.GetCenter().GetY(), partBounds.mMin.GetZ() + 0.5f * subHeightSI );
				relCobSI = cobWorldSI - Vec3( body->GetCenterOfMassPosition() );
			}

			submergedVolSI *= wf;
			if ( !( submergedVolSI > 1.0e-8f ) || !( totalVolSI > 1.0e-8f ) ) continue;

			const float gFactor = mp->GetGravityFactor();
			const Vec3 gravSI = ( gFactor > 0.0f ) ? ( worldGravSI * gFactor ) : Vec3::sZero();
			const float bodyMassKg = 1.0f / invMass;
			const float dispMassKg = rhoSI * submergedVolSI;
			const float addedMassKg = 0.65f * dispMassKg;
			const float subFrac = std::clamp( submergedVolSI / std::max( totalVolSI, 1.0e-6f ), 0.0f, 1.0f );

			// 1. Exponentially stable water drag & river current drift.
			const Vec3 vPointSI = body->GetPointVelocityCOM( relCobSI );
			const Vec3 vRelSI = vFluidSI - vPointSI;
			const float vRelLen = vRelSI.Length();
			const float massRatio = std::min( 6.0f, std::max( 1.0f, dispMassKg * invMass ) );
			const float rateLin = linDrag * subFrac * std::sqrt( massRatio ) * ( 2.5f + 2.0f * vRelLen );
			const float alpha = 1.0f - std::exp( -std::min( 35.0f, rateLin ) * dt );
			Vec3 deltaV = vRelSI * alpha;

			float rateVert = rateLin;
			if ( subFrac > 0.02f && subFrac < 0.98f )
			{
				const float surfaceHeave = 4.0f * subFrac * ( 1.0f - subFrac );
				rateVert = std::max( rateVert, linDrag * std::sqrt( massRatio ) *
					( 2.0f * subFrac + 5.0f * surfaceHeave + 2.5f * subFrac * std::abs( vRelSI.GetZ() ) ) );
			}
			const float alphaVert = 1.0f - std::exp( -std::min( 50.0f, rateVert ) * dt );
			deltaV.SetZ( vRelSI.GetZ() * std::min( 0.60f, alphaVert ) );

			body->SetLinearVelocityClamped( body->GetLinearVelocity() + deltaV );
			const float angDecay = std::exp( -angDrag * subFrac * 4.5f * dt );
			body->SetAngularVelocityClamped( body->GetAngularVelocity() * angDecay );

			// 2. Clamped limb buoyancy + NM-6 righting torque (bounded to preserve joint solver stability).
			const float rawEffBuoyMassKg = bodyMassKg * ( dispMassKg + addedMassKg ) / ( bodyMassKg + addedMassKg );
			const float effBuoyMassKg = std::min( rawEffBuoyMassKg, 2.2f * bodyMassKg );
			const Vec3 jBuoyLinear = -gravSI * ( effBuoyMassKg * dt );
			body->AddImpulse( jBuoyLinear );

			const float rotAddedScale = bodyMassKg / ( bodyMassKg + 0.35f * dispMassKg );
			const Vec3 jArchimedesSI = -gravSI * ( std::min( dispMassKg, 2.2f * bodyMassKg ) * dt );
			Vec3 tauImpulse = relCobSI.Cross( jArchimedesSI ) * rotAddedScale;
			const Vec3 dOmegaBuoy = mp->MultiplyWorldSpaceInverseInertiaByVector( body->GetRotation(), tauImpulse );
			const float maxBuoyOmegaKick = std::min( 0.8f, 15.0f * dt );
			const float dOmegaBuoyLen = dOmegaBuoy.Length();
			if ( dOmegaBuoyLen > maxBuoyOmegaKick && dOmegaBuoyLen > 0.0f )
			{
				tauImpulse *= ( maxBuoyOmegaKick / dOmegaBuoyLen );
			}
			body->AddAngularImpulse( tauImpulse );
		}
	}
}

void idSJRagdollManager::WakeSleepingInFluid( PhysicsSystem& physics, sjFluidQueryFn_t fluidQueryFn, void* fluidQueryUser )
{
	if ( fluidQueryFn == nullptr || liveCount == 0 ) return;
	const auto& locks = physics.GetBodyLockInterfaceNoLock();

	for ( unsigned slotIdx = 0; slotIdx < instances.size(); ++slotIdx )
	{
		instance_t& inst = instances[slotIdx];
		if ( !inst.alive || !inst.ragdoll || inst.held ) continue;
		if ( IsInstanceActive( locks, inst ) ) continue;

		AABox unionBounds;
		bool anyDynamic = false;
		const size_t bodyCount = inst.ragdoll->GetBodyCount();
		for ( size_t j = 0; j < bodyCount; ++j )
		{
			const Body* b = locks.TryGetBody( inst.ragdoll->GetBodyID( int( j ) ) );
			if ( !b || !b->IsDynamic() ) continue;
			unionBounds.Encapsulate( b->GetWorldSpaceBounds() );
			anyDynamic = true;
		}
		if ( !anyDynamic ) continue;

		const float boundsMinDoom[3]{
			unionBounds.mMin.GetX() / SJ_METERS,
			unionBounds.mMin.GetY() / SJ_METERS,
			unionBounds.mMin.GetZ() / SJ_METERS
		};
		const float boundsMaxDoom[3]{
			unionBounds.mMax.GetX() / SJ_METERS,
			unionBounds.mMax.GetY() / SJ_METERS,
			unionBounds.mMax.GetZ() / SJ_METERS
		};

		sjFluidProbe_t probe{};
		fluidQueryFn( boundsMinDoom, boundsMaxDoom, probe, fluidQueryUser );
		const float wf = std::clamp( std::isfinite( probe.wetFraction ) ? probe.wetFraction : 1.0f, 0.0f, 1.0f );
		const bool nowInFluid = probe.hasFluid && std::isfinite( probe.surfaceZ ) && probe.relDensity > 0.0f &&
			wf > 1.0e-4f && probe.surfaceZ > boundsMinDoom[2] + 0.1f;

		const bool stateChanged = ( nowInFluid != inst.hadFluidLastStep );
		const bool surfaceChanged = nowInFluid && ( std::fabs( probe.surfaceZ - inst.lastFluidSurfaceZ ) > 0.25f );
		const float dvx = probe.velocity[0] - inst.lastFluidVel[0];
		const float dvy = probe.velocity[1] - inst.lastFluidVel[1];
		const float dvz = probe.velocity[2] - inst.lastFluidVel[2];
		const float vSq = probe.velocity[0] * probe.velocity[0] + probe.velocity[1] * probe.velocity[1] + probe.velocity[2] * probe.velocity[2];
		const bool velChanged = nowInFluid && ( vSq > ( 2.0f * 2.0f ) || ( dvx * dvx + dvy * dvy + dvz * dvz ) > ( 2.0f * 2.0f ) );

		if ( !stateChanged && !surfaceChanged && !velChanged ) continue;

		inst.hadFluidLastStep = nowInFluid;
		if ( nowInFluid )
		{
			inst.lastFluidSurfaceZ = probe.surfaceZ;
			inst.lastFluidVel[0] = probe.velocity[0];
			inst.lastFluidVel[1] = probe.velocity[1];
			inst.lastFluidVel[2] = probe.velocity[2];
		}
		else
		{
			inst.lastFluidSurfaceZ = -1.0e30f;
			inst.lastFluidVel[0] = inst.lastFluidVel[1] = inst.lastFluidVel[2] = 0.0f;
		}

		inst.ragdoll->Activate( false );
		ResetPartSleepState( physics, inst );
		inst.activeAtStepStart = true;
		SyncFilterActive( slotIdx, true );
		anyKnownActive = true;
		inst.wasPublishedSleeping = false;
		publishedDirty = true;
		allPublishedStablyAsleep = false;
	}
}

void idSJRagdollManager::SeedFluidSleepState( const PhysicsSystem& physics, sjFluidQueryFn_t fluidQueryFn, void* fluidQueryUser )
{
	if ( fluidQueryFn == nullptr || liveCount == 0 ) return;
	const auto& locks = physics.GetBodyLockInterfaceNoLock();

	for ( instance_t& inst : instances )
	{
		if ( !inst.alive || !inst.ragdoll || inst.held ) continue;
		if ( IsInstanceActive( locks, inst ) ) continue;

		AABox unionBounds;
		bool anyDynamic = false;
		const size_t bodyCount = inst.ragdoll->GetBodyCount();
		for ( size_t j = 0; j < bodyCount; ++j )
		{
			const Body* b = locks.TryGetBody( inst.ragdoll->GetBodyID( int( j ) ) );
			if ( !b || !b->IsDynamic() ) continue;
			unionBounds.Encapsulate( b->GetWorldSpaceBounds() );
			anyDynamic = true;
		}
		if ( !anyDynamic ) continue;

		const float boundsMinDoom[3]{
			unionBounds.mMin.GetX() / SJ_METERS,
			unionBounds.mMin.GetY() / SJ_METERS,
			unionBounds.mMin.GetZ() / SJ_METERS
		};
		const float boundsMaxDoom[3]{
			unionBounds.mMax.GetX() / SJ_METERS,
			unionBounds.mMax.GetY() / SJ_METERS,
			unionBounds.mMax.GetZ() / SJ_METERS
		};

		sjFluidProbe_t probe{};
		fluidQueryFn( boundsMinDoom, boundsMaxDoom, probe, fluidQueryUser );
		const float wf = std::clamp( std::isfinite( probe.wetFraction ) ? probe.wetFraction : 1.0f, 0.0f, 1.0f );
		const bool nowInFluid = probe.hasFluid && std::isfinite( probe.surfaceZ ) && probe.relDensity > 0.0f &&
			wf > 1.0e-4f && probe.surfaceZ > boundsMinDoom[2] + 0.1f;

		inst.hadFluidLastStep = nowInFluid;
		if ( nowInFluid )
		{
			inst.lastFluidSurfaceZ = probe.surfaceZ;
			inst.lastFluidVel[0] = probe.velocity[0];
			inst.lastFluidVel[1] = probe.velocity[1];
			inst.lastFluidVel[2] = probe.velocity[2];
		}
		else
		{
			inst.lastFluidSurfaceZ = -1.0e30f;
			inst.lastFluidVel[0] = inst.lastFluidVel[1] = inst.lastFluidVel[2] = 0.0f;
		}
	}
}

void idSJRagdollManager::PreStep( PhysicsSystem& physics, float dt )
{
	if ( liveCount == 0 || ( !anyKnownActive && !anyToneActive ) ) return;
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	bool foundActive = false;
	bool foundTone = false;

	for ( unsigned slotIdx = 0; slotIdx < instances.size(); ++slotIdx )
	{
		instance_t& inst = instances[slotIdx];
		if ( !inst.alive || !inst.ragdoll ) continue;
		if ( inst.held )
		{
			inst.activeAtStepStart = false;
			SyncFilterActive( slotIdx, false );
			continue;
		}

		// Snapshot activity on the owner thread so collision workers never read non-atomic Body::IsActive().
		inst.activeAtStepStart = IsInstanceActive( locks, inst );
		SyncFilterActive( slotIdx, inst.activeAtStepStart );
		if ( inst.activeAtStepStart )
		{
			foundActive = true;
		}
		if ( defs[inst.defIndex].singleIsland && inst.activeAtStepStart )
		{
			const size_t bodyCount = inst.ragdoll->GetBodyCount();
			for ( size_t j = 0; j < bodyCount; ++j )
			{
				const Body* b = locks.TryGetBody( inst.ragdoll->GetBodyID( int( j ) ) );
				if ( b && b->IsDynamic() && !b->IsActive() )
				{
					inst.ragdoll->Activate( false );
					break;
				}
			}
		}

		// Quadratic (1 - u)^2 death muscle-tone decay with biological torque caps, keeping passive viscous damping.
		if ( inst.toneActive )
		{
			const def_t& def = defs[inst.defIndex];
			inst.toneElapsed += dt;
			const float u = inst.toneDurationSec > 0.0f
				? std::clamp( inst.toneElapsed / inst.toneDurationSec, 0.0f, 1.0f )
				: 1.0f;
			const float frac = ( 1.0f - u ) * ( 1.0f - u );
			const size_t numConstraints = inst.ragdoll->GetConstraintCount();
			for ( size_t k = 0; k < numConstraints && k < def.constraintMeta.size(); ++k )
			{
				const jointMotorMeta_t& meta = def.constraintMeta[k];
				const float stiff = meta.toneStiffness * frac;
				const float damp = meta.viscousDamping * inst.jointDampingScale;
				const float torqueCap = meta.passiveTorqueCapNm + meta.toneTorqueCapNm * frac;
				const bool keepMotor = ( stiff > 0.0f || damp > 0.0f );
				TwoBodyConstraint* c = inst.ragdoll->GetConstraint( int( k ) );
				if ( c->GetSubType() == EConstraintSubType::SwingTwist )
				{
					auto* st = static_cast<SwingTwistConstraint*>( c );
					st->GetSwingMotorSettings().mSpringSettings.mStiffness = stiff;
					st->GetSwingMotorSettings().mSpringSettings.mDamping = damp;
					st->GetTwistMotorSettings().mSpringSettings.mStiffness = stiff;
					st->GetTwistMotorSettings().mSpringSettings.mDamping = damp;
					st->GetSwingMotorSettings().SetTorqueLimit( torqueCap );
					st->GetTwistMotorSettings().SetTorqueLimit( 0.7f * torqueCap );
					if ( !keepMotor )
					{
						st->SetSwingMotorState( EMotorState::Off );
						st->SetTwistMotorState( EMotorState::Off );
					}
				}
				else if ( c->GetSubType() == EConstraintSubType::Hinge )
				{
					auto* h = static_cast<HingeConstraint*>( c );
					h->GetMotorSettings().mSpringSettings.mStiffness = stiff;
					h->GetMotorSettings().mSpringSettings.mDamping = damp;
					h->GetMotorSettings().SetTorqueLimit( torqueCap );
					if ( !keepMotor )
					{
						h->SetMotorState( EMotorState::Off );
					}
				}
			}
			if ( frac <= 0.0f )
			{
				inst.toneActive = false;
			}
			else
			{
				foundTone = true;
			}
		}
	}
	anyKnownActive = foundActive;
	anyToneActive = foundTone;
}

void idSJRagdollManager::Publish( const PhysicsSystem& physics, const idSJColliders& owner, const idSJWorldMesh* ground, bool collectImpacts )
{
	if ( liveCount == 0 )
	{
		published.clear();
		publishedActiveCount = 0;
		publishedTotalCount = 0;
		publishedDirty = false;
		allPublishedStablyAsleep = false;
		return;
	}

	const auto& locks = physics.GetBodyLockInterfaceNoLock();

	// NP-10 sleeping fast-path: skip GetSJEvents() & TryGetBody() when zero ragdolls were active or held.
	if ( !anyKnownActive && heldCount == 0 && !publishedDirty )
	{
		bool wokeDuringStep = false;
		const uint32 numActive = physics.GetNumActiveBodies( EBodyType::RigidBody );
		if ( numActive > 0 )
		{
			const BodyID* activeIDs = physics.GetActiveBodiesUnsafe( EBodyType::RigidBody );
			for ( uint32 i = 0; i < numActive; ++i )
			{
				const Body* b = locks.TryGetBody( activeIDs[i] );
				if ( b && ( b->GetUserData() & SJ_USERDATA_RAGDOLL_BIT ) != 0 )
				{
					wokeDuringStep = true;
					break;
				}
			}
		}
		if ( !wokeDuringStep )
		{
			if ( allPublishedStablyAsleep )
			{
				return;
			}
			bool allCached = true;
			for ( const instance_t& inst : instances )
			{
				if ( inst.alive && inst.ragdoll && ( !inst.hasPublishedOnce || !inst.wasPublishedSleeping ) )
				{
					allCached = false;
					break;
				}
			}
			if ( allCached )
			{
				published.clear();
				publishedActiveCount = 0;
				publishedTotalCount = 0;
				published.reserve( liveCount );
				bool allClean = true;
				for ( instance_t& inst : instances )
				{
					if ( !inst.alive || !inst.ragdoll ) continue;
					if ( collectImpacts )
					{
						inst.pendingImpact.valid = false;
						inst.pendingImpactScore = 0.0f;
					}
					sjRagdollPublished_t pub{};
					pub.handle = inst.handle;
					pub.entityTag = inst.entityTag;
					pub.numParts = inst.numParts;
					pub.sleeping = true;
					pub.moved = inst.pendingMoved;
					pub.activeTime = inst.lastActiveTime;
					pub.parts = inst.cachedPoses;
					pub.impact = inst.pendingImpact;
					if ( pub.moved || pub.impact.valid )
					{
						allClean = false;
					}
					published.push_back( pub );
					++publishedTotalCount;
				}
				allPublishedStablyAsleep = allClean;
				return;
			}
		}
		else
		{
			anyKnownActive = true;
			allPublishedStablyAsleep = false;
		}
	}

	published.clear();
	publishedActiveCount = 0;
	publishedTotalCount = 0;
	publishedDirty = false;

	if ( collectImpacts )
	{
		for ( instance_t& inst : instances )
		{
			if ( !inst.alive || !inst.ragdoll ) continue;
			inst.pendingImpact.valid = false;
			inst.pendingImpactScore = 0.0f;
		}
		const auto& events = physics.GetSJEvents();
		for ( const auto& event : events )
		{
			if ( !event.mNew || !( event.mImpulse > 0.0f ) || !( event.mApproach > 0.0f ) ) continue;
			const Body* a = locks.TryGetBody( event.mPair.GetBody1ID() );
			const Body* b = locks.TryGetBody( event.mPair.GetBody2ID() );
			if ( !a || !b ) continue;
			const bool aIsRagdoll = ( a->GetUserData() & SJ_USERDATA_RAGDOLL_BIT ) != 0;
			const bool bIsRagdoll = ( b->GetUserData() & SJ_USERDATA_RAGDOLL_BIT ) != 0;
			if ( !aIsRagdoll && !bIsRagdoll ) continue;

			instance_t* instA = aIsRagdoll ? FindByBodyMutable( *a ) : nullptr;
			instance_t* instB = bIsRagdoll ? FindByBodyMutable( *b ) : nullptr;
			if ( instA && instB && instA == instB ) continue;

			const float score = event.mImpulse * event.mApproach;
			const bool wantA = instA != nullptr && score > instA->pendingImpactScore;
			const bool wantB = instB != nullptr && score > instB->pendingImpactScore;
			if ( !wantA && !wantB ) continue;

			const Vec3 relative = a->GetPointVelocity( event.mPoint ) - b->GetPointVelocity( event.mPoint );
			const Vec3 velocity = relative + event.mNormal * ( event.mApproach - relative.Dot( event.mNormal ) );
			const float impulseLbUS = event.mImpulse / ( SJ_KG * SJ_METERS );
			const float approachDoom = event.mApproach / SJ_METERS;

			auto recordImpact = [&]( instance_t* selfInst, const Body& selfBody, const Body& otherBody,
				SubShapeID otherSub, Vec3Arg normal, Vec3Arg v )
			{
				sjRagdollImpact_t& imp = selfInst->pendingImpact;
				imp = {};
				imp.valid = true;
				imp.partIdx = int( selfBody.GetUserData() & 0xFFFFu );
				imp.impulse = impulseLbUS;
				imp.approach = approachDoom;
				StoreVec3( imp.velocity, v / SJ_METERS );
				StoreVec3( imp.hit.point, Vec3( event.mPoint ) / SJ_METERS );
				StoreVec3( imp.hit.normal, normal );

				const idSJColliders::slot_t* target = owner.Find( otherBody );
				if ( target )
				{
					const auto& e = target->edit;
					imp.otherSpawn = e.spawn;
					imp.otherClipId = e.clipId;
					if ( e.shape.index > 0 && e.shape.index <= owner.assets.size() )
					{
						const auto& asset = owner.assets[e.shape.index - 1];
						if ( asset.compound )
						{
							idSJColliders::compoundDecoded_t otherDecoded{};
							if ( owner.DecodeCompoundSubShape( *target, otherBody.GetShape(), otherSub, otherDecoded ) )
							{
								imp.otherPartId = int( otherDecoded.partId );
								imp.hit.contents = otherDecoded.contents;
								imp.hit.materialID = otherDecoded.material;
								imp.hit.polygonID = unsigned( otherDecoded.childTrace->Face( otherDecoded.remainder, ( otherBody.GetRotation() * otherDecoded.part->rot ).Conjugated() * normal ) );
							}
							else
							{
								imp.hit.contents = e.contents;
								imp.hit.materialID = e.material;
							}
						}
						else if ( asset.model )
						{
							const auto* p = asset.model->Source( otherSub, selfInst->clipMask );
							if ( p )
							{
								imp.hit.contents = p->contents;
								imp.hit.materialID = p->materialID;
								imp.hit.polygonID = p->polygonID;
							}
							else
							{
								imp.hit.contents = e.contents;
								imp.hit.materialID = e.material;
							}
						}
						else if ( asset.trace )
						{
							imp.hit.contents = e.contents;
							imp.hit.materialID = e.material;
							imp.hit.polygonID = unsigned( asset.trace->Face( otherSub, otherBody.GetRotation().Conjugated() * normal ) );
						}
					}
				}
				else if ( ( otherBody.GetUserData() & SJ_USERDATA_RAGDOLL_BIT ) != 0 )
				{
					const instance_t* otherInst = FindByBody( otherBody );
					if ( otherInst )
					{
						imp.otherSpawn = unsigned( otherInst->entityTag );
						imp.otherClipId = int( otherBody.GetUserData() & 0xFFFFu );
						imp.hit.contents = otherInst->contents;
					}
				}
				else if ( ground != nullptr )
				{
					const auto* p = ground->Source( otherSub, selfInst->clipMask );
					if ( p )
					{
						imp.hit.contents = p->contents;
						imp.hit.materialID = p->materialID;
						imp.hit.polygonID = p->polygonID;
					}
				}
				selfInst->pendingImpactScore = score;
			};

			if ( wantA )
			{
				recordImpact( instA, *a, *b, event.mPair.GetSubShapeID2(), -event.mNormal, velocity );
			}
			if ( wantB )
			{
				recordImpact( instB, *b, *a, event.mPair.GetSubShapeID1(), event.mNormal, -velocity );
			}
		}
	}

	bool foundAnyActive = false;
	bool allStablyAsleep = ( heldCount == 0 );
	published.reserve( liveCount );
	for ( unsigned slotIdx = 0; slotIdx < instances.size(); ++slotIdx )
	{
		instance_t& inst = instances[slotIdx];
		if ( !inst.alive || !inst.ragdoll ) continue;
		const def_t& def = defs[inst.defIndex];

		if ( inst.held )
		{
			allStablyAsleep = false;
			if ( !inst.hasPublishedOnce || !inst.wasPublishedSleeping )
			{
				bool moved = !inst.hasPublishedOnce;
				for ( unsigned callerIdx = 0; callerIdx < inst.numParts; ++callerIdx )
				{
					const unsigned joltIdx = def.partToJolt[callerIdx];
					const Body* body = locks.TryGetBody( inst.ragdoll->GetBodyID( int( joltIdx ) ) );
					sjRagdollPartPose_t& dst = inst.cachedPoses[callerIdx];
					if ( !body )
					{
						dst = {};
						continue;
					}
					const Vec3 posSI = Vec3( body->GetPosition() );
					const Quat rot = body->GetRotation();
					StoreVec3( dst.origin, posSI / SJ_METERS );
					const Mat44 basis = Mat44::sRotation( rot );
					for ( int c = 0; c < 3; ++c )
					{
						StoreVec3( dst.axis[c], basis.GetColumn3( c ) );
					}
					StoreVec3( dst.linear, inst.savedLinear[joltIdx] / SJ_METERS );
					StoreVec3( dst.angular, inst.savedAngular[joltIdx] );
					if ( !moved )
					{
						const float dPosSq = ( posSI - inst.prevOrigins[callerIdx] ).LengthSq();
						const float qDot = std::abs( rot.Dot( inst.prevQuats[callerIdx] ) );
						if ( dPosSq > 1.0e-10f || qDot < 0.999999f )
						{
							moved = true;
						}
					}
					inst.prevOrigins[callerIdx] = posSI;
					inst.prevQuats[callerIdx] = rot;
				}
				inst.hasPublishedOnce = true;
				inst.wasPublishedSleeping = true;
				inst.pendingMoved |= moved;
			}
			sjRagdollPublished_t pub{};
			pub.handle = inst.handle;
			pub.entityTag = inst.entityTag;
			pub.numParts = inst.numParts;
			pub.sleeping = !inst.wasActiveBeforeHold;
			pub.moved = inst.pendingMoved;
			pub.activeTime = inst.lastActiveTime;
			pub.parts = inst.cachedPoses;
			pub.impact = inst.pendingImpact;
			published.push_back( pub );
			++publishedTotalCount;
			if ( inst.wasActiveBeforeHold )
			{
				++publishedActiveCount;
			}
			continue;
		}

		const bool isActive = IsInstanceActive( locks, inst );
		inst.activeAtStepStart = isActive;
		SyncFilterActive( slotIdx, isActive );
		if ( isActive )
		{
			foundAnyActive = true;
			allStablyAsleep = false;
		}

		if ( inst.hasPublishedOnce && inst.wasPublishedSleeping && !isActive && !inst.pendingMoved && !inst.pendingImpact.valid )
		{
			sjRagdollPublished_t pub{};
			pub.handle = inst.handle;
			pub.entityTag = inst.entityTag;
			pub.numParts = inst.numParts;
			pub.sleeping = true;
			pub.moved = false;
			pub.activeTime = inst.lastActiveTime;
			pub.parts = inst.cachedPoses;
			pub.impact.valid = false;
			published.push_back( pub );
			++publishedTotalCount;
			continue;
		}

		float maxActiveTime = 0.0f;
		bool moved = !inst.hasPublishedOnce;

		for ( unsigned callerIdx = 0; callerIdx < inst.numParts; ++callerIdx )
		{
			const unsigned joltIdx = def.partToJolt[callerIdx];
			const Body* body = locks.TryGetBody( inst.ragdoll->GetBodyID( int( joltIdx ) ) );
			sjRagdollPartPose_t& dst = inst.cachedPoses[callerIdx];
			if ( !body )
			{
				dst = {};
				continue;
			}
			const Vec3 posSI = Vec3( body->GetPosition() );
			const Quat rot = body->GetRotation();
			StoreVec3( dst.origin, posSI / SJ_METERS );
			const Mat44 basis = Mat44::sRotation( rot );
			for ( int c = 0; c < 3; ++c )
			{
				StoreVec3( dst.axis[c], basis.GetColumn3( c ) );
			}
			StoreVec3( dst.linear, body->GetLinearVelocity() / SJ_METERS );
			StoreVec3( dst.angular, body->GetAngularVelocity() );

			if ( body->IsDynamic() )
			{
				maxActiveTime = std::max( maxActiveTime, body->GetMotionProperties()->mSJ.mActiveTime );
			}

			if ( !moved )
			{
				const float dPosSq = ( posSI - inst.prevOrigins[callerIdx] ).LengthSq();
				const float qDot = std::abs( rot.Dot( inst.prevQuats[callerIdx] ) );
				if ( dPosSq > 1.0e-10f || qDot < 0.999999f )
				{
					moved = true;
				}
			}
			inst.prevOrigins[callerIdx] = posSI;
			inst.prevQuats[callerIdx] = rot;
		}
		inst.hasPublishedOnce = true;
		inst.wasPublishedSleeping = !isActive;
		inst.lastActiveTime = maxActiveTime;
		inst.pendingMoved |= moved;

		sjRagdollPublished_t pub{};
		pub.handle = inst.handle;
		pub.entityTag = inst.entityTag;
		pub.numParts = inst.numParts;
		pub.sleeping = !isActive;
		pub.moved = inst.pendingMoved;
		pub.activeTime = maxActiveTime;
		pub.parts = inst.cachedPoses;
		pub.impact = inst.pendingImpact;
		if ( !pub.sleeping || pub.moved || pub.impact.valid )
		{
			allStablyAsleep = false;
		}
		published.push_back( pub );

		++publishedTotalCount;
		if ( isActive )
		{
			++publishedActiveCount;
		}
	}
	anyKnownActive = foundAnyActive;
	allPublishedStablyAsleep = allStablyAsleep;
}

void idSJRagdollManager::QueryFrame( const PhysicsSystem& physics, const idSJColliders& owner, const idSJWorldMesh* ground, sjRagdollFrame_t& outFrame )
{
	if ( publishedDirty )
	{
		Publish( physics, owner, ground, false );
	}
	outFrame.ragdolls = published.empty() ? nullptr : published.data();
	outFrame.numRagdolls = unsigned( published.size() );
	outFrame.activeCount = publishedActiveCount;
	outFrame.totalCount = publishedTotalCount;
	if ( !allPublishedStablyAsleep )
	{
		for ( instance_t& inst : instances )
		{
			if ( !inst.alive ) continue;
			inst.pendingMoved = false;
			inst.pendingImpact = {};
			inst.pendingImpactScore = 0.0f;
		}
	}
}

unsigned idSJRagdollManager::ActiveCount( const PhysicsSystem& physics ) const
{
	if ( liveCount == 0 ) return 0u;
	const auto& locks = physics.GetBodyLockInterfaceNoLock();
	if ( !anyKnownActive && heldCount == 0 )
	{
		const uint32 numActive = physics.GetNumActiveBodies( EBodyType::RigidBody );
		bool anyRagdollActive = false;
		if ( numActive > 0 )
		{
			const BodyID* activeIDs = physics.GetActiveBodiesUnsafe( EBodyType::RigidBody );
			for ( uint32 i = 0; i < numActive; ++i )
			{
				const Body* b = locks.TryGetBody( activeIDs[i] );
				if ( b && ( b->GetUserData() & SJ_USERDATA_RAGDOLL_BIT ) != 0 )
				{
					anyRagdollActive = true;
					break;
				}
			}
		}
		if ( !anyRagdollActive ) return 0u;
	}
	unsigned count = 0;
	for ( const instance_t& inst : instances )
	{
		if ( !inst.alive || !inst.ragdoll ) continue;
		if ( inst.held ? inst.wasActiveBeforeHold : IsInstanceActive( locks, inst ) )
		{
			++count;
		}
	}
	return count;
}

bool idSJRagdollManager::OwnsConstraint( const Constraint* constraint ) const
{
	return constraint != nullptr && ownedConstraints.find( constraint ) != ownedConstraints.end();
}

unsigned idSJRagdollManager::ContentsForBody( const Body& body ) const
{
	const instance_t* inst = FindByBody( body );
	return inst ? inst->contents : 0u;
}

bool idSJRagdollManager::BodyContactInfo( const Body& body, unsigned& outSpawn, int& outClipId, unsigned& outContents ) const
{
	const instance_t* inst = FindByBody( body );
	if ( !inst ) return false;
	outSpawn = unsigned( inst->entityTag );
	outClipId = int( body.GetUserData() & 0xFFFFu );
	outContents = inst->contents;
	return true;
}

void idSJRagdollManager::WakeByBody( PhysicsSystem& physics, const Body& body, unsigned triggerContents,
	unsigned triggerSpawn, unsigned triggerOwner )
{
	const std::uint64_t tag = body.GetUserData();
	if ( ( tag & SJ_USERDATA_RAGDOLL_BIT ) == 0 ) return;
	const std::uint64_t slotPlus1 = ( tag & ~SJ_USERDATA_RAGDOLL_BIT ) >> 16;
	if ( slotPlus1 == 0 || slotPlus1 > instances.size() ) return;
	const unsigned slotIdx = unsigned( slotPlus1 - 1 );
	instance_t& inst = instances[slotIdx];
	if ( !inst.alive || !inst.ragdoll ) return;
	if ( !inst.impactEnabled || inst.clipMask == 0u ) return;
	if ( inst.entityTag != 0 && ( inst.entityTag == triggerSpawn || inst.entityTag == triggerOwner ) ) return;
	if ( triggerContents != 0 && ( inst.clipMask & triggerContents ) == 0 ) return;
	if ( inst.held )
	{
		if ( !inst.wasActiveBeforeHold )
		{
			inst.wasActiveBeforeHold = true;
			inst.wasPublishedSleeping = false;
			publishedDirty = true;
			allPublishedStablyAsleep = false;
		}
		return;
	}
	if ( !body.IsDynamic() ) return;
	inst.ragdoll->Activate( false );
	ResetPartSleepState( physics, inst );
	inst.activeAtStepStart = true;
	SyncFilterActive( slotIdx, true );
	anyKnownActive = true;
	inst.wasPublishedSleeping = false;
	publishedDirty = true;
	allPublishedStablyAsleep = false;
}

ValidateResult idSJRagdollManager::ValidateContact( const Body& a, const Body& b, const CollideShapeResult& hit,
	const idSJColliders& owner, const idSJWorldMesh* ground ) const
{
	const std::uint64_t tagA = a.GetUserData();
	const std::uint64_t tagB = b.GetUserData();
	const bool aIsRagdoll = ( tagA & SJ_USERDATA_RAGDOLL_BIT ) != 0;
	const bool bIsRagdoll = ( tagB & SJ_USERDATA_RAGDOLL_BIT ) != 0;

	if ( aIsRagdoll && bIsRagdoll )
	{
		const std::uint64_t slotAPlus1 = ( tagA & ~SJ_USERDATA_RAGDOLL_BIT ) >> 16;
		const std::uint64_t slotBPlus1 = ( tagB & ~SJ_USERDATA_RAGDOLL_BIT ) >> 16;
		if ( slotAPlus1 == 0 || slotAPlus1 > filterTable.size() ||
			 slotBPlus1 == 0 || slotBPlus1 > filterTable.size() )
		{
			return ValidateResult::RejectContact;
		}
		const ragdollFilter_t& fA = filterTable[size_t( slotAPlus1 - 1 )];
		if ( !fA.alive ) return ValidateResult::RejectContact;
		if ( slotAPlus1 == slotBPlus1 )
		{
			// Intra-ragdoll self-collision already filtered by GroupFilterTable; reject immediately if disabled.
			return fA.selfCollide ? ValidateResult::AcceptContact : ValidateResult::RejectContact;
		}
		const ragdollFilter_t& fB = filterTable[size_t( slotBPlus1 - 1 )];
		if ( !fB.alive ) return ValidateResult::RejectContact;
		if ( ( !fA.impactEnabled && !fA.activeAtStepStart ) || ( !fB.impactEnabled && !fB.activeAtStepStart ) )
		{
			return ValidateResult::RejectContact;
		}
		const bool ok = ( ( fB.contents & fA.clipMask ) != 0 ) &&
			( ( fA.contents & fB.clipMask ) != 0 );
		return ok ? ValidateResult::AcceptContact : ValidateResult::RejectContact;
	}

	const std::uint64_t rTag = aIsRagdoll ? tagA : tagB;
	const Body& oBody = aIsRagdoll ? b : a;
	const SubShapeID otherSub = aIsRagdoll ? hit.mSubShapeID2 : hit.mSubShapeID1;

	const std::uint64_t rSlotPlus1 = ( rTag & ~SJ_USERDATA_RAGDOLL_BIT ) >> 16;
	if ( rSlotPlus1 == 0 || rSlotPlus1 > filterTable.size() ) return ValidateResult::RejectContact;
	const ragdollFilter_t& f = filterTable[size_t( rSlotPlus1 - 1 )];
	if ( !f.alive ) return ValidateResult::RejectContact;

	const idSJColliders::slot_t* otherSlot = owner.Find( oBody );
	if ( !otherSlot )
	{
		// Static world MeshShape ground contact (preserved even if !impactEnabled so resting corpses stay supported).
		const bool ok = ground != nullptr && ground->Source( otherSub, f.clipMask ) != nullptr;
		return ok ? ValidateResult::AcceptContact : ValidateResult::RejectContact;
	}

	// Exclude same-entity and owned collider slots (matching rigid Excluded()).
	if ( f.entityTag != 0 &&
		 ( otherSlot->edit.spawn == f.entityTag || otherSlot->edit.owner == f.entityTag ) )
	{
		return ValidateResult::RejectAllContactsForThisBodyPair;
	}

	// Reject dynamic/proxy impacts onto resting no-impact ragdolls while preserving fixed/mover support.
	if ( !f.impactEnabled && !f.activeAtStepStart &&
		 ( otherSlot->edit.motion == SJ_RIGID || otherSlot->edit.motion == SJ_PROXY ) )
	{
		return ValidateResult::RejectContact;
	}

	const idSJColliders::asset_t* otherAsset = ( otherSlot->edit.shape.index > 0 && otherSlot->edit.shape.index <= owner.assets.size() )
		? &owner.assets[otherSlot->edit.shape.index - 1]
		: nullptr;
	if ( otherAsset && otherAsset->compound )
	{
		idSJColliders::compoundDecoded_t decoded{};
		if ( !owner.DecodeCompoundSubShape( *otherSlot, oBody.GetShape(), otherSub, decoded ) ||
			 ( decoded.contents & f.clipMask ) == 0 )
		{
			return ValidateResult::RejectContact;
		}
	}
	else
	{
		if ( ( otherSlot->edit.contents & f.clipMask ) == 0 )
		{
			return ValidateResult::RejectContact;
		}
		if ( otherAsset && otherAsset->model && otherAsset->model->Source( otherSub, f.clipMask ) == nullptr )
		{
			return ValidateResult::RejectContact;
		}
	}
	if ( otherSlot->edit.motion == SJ_RIGID )
	{
		if ( ( f.contents & otherSlot->rigid.mask ) == 0 )
		{
			return ValidateResult::RejectContact;
		}
	}
	return ValidateResult::AcceptContact;
}

void idSJRagdollManager::Clear( PhysicsSystem& physics )
{
	(void)physics;
	for ( instance_t& inst : instances )
	{
		if ( inst.alive && inst.ragdoll )
		{
			inst.ragdoll->RemoveFromPhysicsSystem( false );
			inst.ragdoll = nullptr;
		}
		inst.alive = false;
		inst.handle = 0;
		inst.activeAtStepStart = false;
		inst.wasPublishedSleeping = false;
		inst.held = false;
		inst.wasActiveBeforeHold = false;
		inst.lastFluidSurfaceZ = -1.0e30f;
		inst.lastFluidVel[0] = inst.lastFluidVel[1] = inst.lastFluidVel[2] = 0.0f;
		inst.hadFluidLastStep = false;
		inst.pendingImpact = {};
		inst.pendingImpactScore = 0.0f;
	}
	instances.clear();
	filterTable.clear();
	freeSlots.clear();
	handleToSlot.clear();
	ownedConstraints.clear();
	defs.clear();
	defHashMap.clear();
	published.clear();
	publishedActiveCount = 0;
	publishedTotalCount = 0;
	liveCount = 0;
	heldCount = 0;
	nextHandle = 0;
	nextGroupID = 0;
	publishedDirty = false;
	anyKnownActive = false;
	anyToneActive = false;
	allPublishedStablyAsleep = false;
}
