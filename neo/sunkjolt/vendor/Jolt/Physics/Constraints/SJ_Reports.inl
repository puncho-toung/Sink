// SPDX-License-Identifier: MIT
// Included inside JPH_NAMESPACE_BEGIN in ContactConstraintManager.cpp.
// A prescribed proxy and a static wall can demand incompatible positions.
// Give the fixed surface priority. With rotations now fixed, all points
// in a manifold have the same translation Jacobian. Its minimum-norm
// correction is the deepest residual along that normal, once per manifold.
// Use only validated, finite witnesses. No new ray, plane or velocity.
void ContactConstraintManager::ProjectSJStaticContacts(const uint32 *inBegin, const uint32 *inEnd)
{
	// One translation can reopen an oblique neighboring contact. Revisit
	// the island only when needed, within the normal position step budget.
	for (uint pass = 0; pass < mPhysicsSettings.mNumPositionSteps; ++pass)
	{
		bool moved = false;
		for (const uint32 *it = inBegin; it != inEnd; ++it)
		{
			const auto &c = *reinterpret_cast<const ContactConstraintBase *>(mConstraints + *it);
			const Body &a = *c.mBody1, &b = *c.mBody2;
			if (!a.IsStatic() && !b.IsStatic())
				continue;

			const Vec3 normal = c.GetWorldSpaceNormal();
			const Vec3 delta = Vec3(a.GetCenterOfMassPosition() - b.GetCenterOfMassPosition());
			const Mat44 r1 = Mat44::sRotation(a.GetRotation()), r2 = Mat44::sRotation(b.GetRotation());
			const CachedManifold &cm = mWriteCache->FromHandle(c.mCachedManifoldHandle)->GetValue();
			// A large rotation in the position solve can lift every cached
			// corner while moving the opposite face through the contact.
			// The centered inner sphere bounds the convex extent from
			// below along every axis, even after rotation. Undo the map
			// adapter's optional mass offset to get its geometric center.
			const Body &dynamic = a.IsStatic()? b : a;
			const Shape *shape = dynamic.GetShape();
			const float radius = shape->GetInnerRadius();
			Vec3 center = Vec3::sZero();
			if (shape->GetSubType() == EShapeSubType::OffsetCenterOfMass)
				center = dynamic.GetRotation() * -static_cast<const OffsetCenterOfMassShape *>(shape)->GetOffset();
			float depth = mPhysicsSettings.mPenetrationSlop;
			for (uint32 j = 0; j < c.mNumContactPoints; ++j)
			{
				const CachedContactPoint &point = cm.mContactPoints[j];
				Vec3 p1 = r1.Multiply3x3(Vec3::sLoadFloat3Unsafe(point.mPosition1));
				Vec3 p2 = r2.Multiply3x3(Vec3::sLoadFloat3Unsafe(point.mPosition2));
				depth = max(depth, (p1 - p2 + delta).Dot(normal));
				Vec3 to_center = a.IsStatic()? p1 - center : center - p2;
				depth = max(depth, (to_center + delta).Dot(normal) + radius);
			}
			// Leave ordinary settling to the coupled solver. The extra
			// translation only corrects deep overlap beyond the shape's
			// existing linear-cast penetration allowance.
			const float limit = max(mPhysicsSettings.mPenetrationSlop, mPhysicsSettings.mLinearCastMaxPenetration * radius);
			if (depth > limit)
			{
				moved = true;
				const Vec3 correction = normal * min(depth - limit, mPhysicsSettings.mMaxPenetrationDistance);
				if (a.IsStatic())
					c.mBody2->AddPositionStep(correction);
				else
					c.mBody1->AddPositionStep(-correction);
			}
		}
		if (!moved)
			break;
	}
}

void ContactConstraintManager::BeginSJUpdate()
{
	mSJEvents.clear();
	mSJStats = {};
	mSJLongSleeps.store(0, memory_order_relaxed);
}

void ContactConstraintManager::RecordSJPath(uint32 inOffset, ESJDirect inPath)
{
	auto &c = *reinterpret_cast<ContactConstraintBase *>(mConstraints + inOffset);
	c.mSJPath = inPath;
	c.mSJSplit = false;
}

void ContactConstraintManager::SortSJEvents()
{
	// Avoid moving full point records on every quicksort comparison. All
	// discrete rows are emitted in contiguous runs starting at point zero.
	// CCD emits one row with its own ordinal. Scratch comes from the update
	// arena after all jobs have joined and is returned in reverse order.
	const size_t count = mSJEvents.size();
	if (count < 128 || count > UINT32_MAX / 16)
	{
		QuickSort(mSJEvents.begin(), mSJEvents.end());
		return;
	}

	struct Run { uint64 mBodies; uint32 mStart, mLength; };
	TempAllocator &temp = *mUpdateContext->mTempAllocator;
	Array<Run, STLTempAllocator<Run>> runs { STLTempAllocator<Run>(temp) };
	runs.reserve(count);
	for (uint32 i = 0; i < count; ++i)
	{
		const SJImpulse &e = mSJEvents[i];
		if (e.mPointIndex == 0 || e.IsCCD())
		{
			uint64 key = uint64(e.mPair.GetBody1ID().GetIndexAndSequenceNumber()) << 32
				| e.mPair.GetBody2ID().GetIndexAndSequenceNumber();
			runs.push_back({ key, i, 1 });
		}
		else
		{
			JPH_ASSERT(runs.back().mLength == e.mPointIndex);
			++runs.back().mLength;
		}
	}
	QuickSort(runs.begin(), runs.end(), [&](const Run &a, const Run &b) {
		return a.mBodies != b.mBodies? a.mBodies < b.mBodies : mSJEvents[a.mStart] < mSJEvents[b.mStart];
	});

	// Interleave the same manifold's substeps by point ordinal, preserving
	// exactly the order defined by SJImpulse::operator <.
	Array<uint32, STLTempAllocator<uint32>> order { STLTempAllocator<uint32>(temp) };
	order.reserve(count);
	for (auto first = runs.begin(); first != runs.end(); )
	{
		auto end = first + 1;
		const auto &base = mSJEvents[first->mStart];
		uint32 length = first->mLength;
		while (end != runs.end() && end->mBodies == first->mBodies
			&& mSJEvents[end->mStart].mPair == base.mPair && mSJEvents[end->mStart].IsCCD() == base.IsCCD())
		{
			length = max(length, end->mLength);
			++end;
		}
		for (uint32 j = 0; j < length; ++j)
			for (auto r = first; r != end; ++r)
				if (j < r->mLength)
					order.push_back(r->mStart + j);
		first = end;
	}
	JPH_ASSERT(order.size() == count);
	for (uint32 i = 0; i < count; ++i)
		if (order[i] != i)
		{
			SJImpulse saved = mSJEvents[i];
			uint32 j = i;
			while (order[j] != i)
			{
				uint32 next = order[j];
				mSJEvents[j] = mSJEvents[next];
				order[j] = j;
				j = next;
			}
			mSJEvents[j] = saved;
			order[j] = j;
		}
}

void ContactConstraintManager::ReduceSJ(uint32 inStep)
{
	// No velocity writer remains. This also covers split islands, where the
	// next batch can start before StoreAppliedImpulses on the previous batch.
	const BodyManager &manager = *mUpdateContext->mBodyManager;
	if (!mSJArchive.mEntries.empty())
	{
		const BodyID *active = manager.GetActiveBodiesUnsafe(EBodyType::RigidBody);
		for (uint32 i = 0, n = manager.GetNumActiveBodies(EBodyType::RigidBody); i < n; ++i)
			mSJArchive.Purge(active[i]);
	}

	Vec3 gravity = mUpdateContext->mPhysicsSystem->GetGravity();
	const float g = gravity.Length();
	const Vec3 up = g > 0? -gravity / g : Vec3::sZero();
	const float dt = mUpdateContext->mStepDeltaTime;
	const IslandBuilder &islands = *mUpdateContext->mIslandBuilder;
	// One bounded output buffer for the full update. Each admitted point
	// owns exactly one slot, even when a manifold spans multiple substeps.
	size_t capacity = (size_t(mMaxConstraints) * MaxContactPoints + manager.GetNumActiveCCDBodies()) * mUpdateContext->mSteps.size();
	if (mSJEvents.capacity() < capacity)
		mSJEvents.reserve(capacity);

	for (uint32 island = 0; island < islands.GetNumIslands(); ++island)
	{
		uint32 *begin, *end;
		if (!islands.GetContactsInIsland(island, begin, end))
			continue;
		const auto &first = *reinterpret_cast<const ContactConstraintBase *>(mConstraints + *begin);
		if (first.mSJPath == ESJDirect::Solved)
			++mSJStats.mDirect;
		else
		{
			++mSJStats.mIterative;
			mSJStats.mFailed += first.mSJPath == ESJDirect::Failed;
			mSJStats.mSplit += first.mSJSplit;
		}

		for (const uint32 *it = begin; it != end; ++it)
		{
			const auto &c = *reinterpret_cast<const ContactConstraintBase *>(mConstraints + *it);
			auto &kv = *mWriteCache->FromHandle(c.mCachedManifoldHandle);
			const CachedManifold &cm = kv.GetValue();
			mSJStats.mRestored += c.mSJRestored;
			mSJStats.mPoints += c.mNumContactPoints;
			mSJStats.mCold += c.mSJCold;
			mSJStats.mHolding += c.mSJAnchorState == 1;
			mSJStats.mSlipped += c.mSJAnchorState == 2;
			Vec3 normal = c.GetWorldSpaceNormal();
			const bool mover = c.mBody1->IsKinematic() || c.mBody2->IsKinematic();
			float load = 0;
			for (uint32 i = 0; i < c.mNumContactPoints; ++i)
				load += cm.mContactPoints[i].mNonPenetrationLambda;
			float max_slip_sq = 0;
			float supported_load = 0;
			const bool anyProp = (c.mBody1->IsDynamic() && c.mBody1->GetMotionProperties()->mSJ.mSleepProfile == 0)
				|| (c.mBody2->IsDynamic() && c.mBody2->GetMotionProperties()->mSJ.mSleepProfile == 0);
			const bool report = mPhysicsSettings.mSJMapRigids
				? anyProp
				: (load > 0.1f || c.mSJNew || mover);
			const bool ragdollFresh = mPhysicsSettings.mSJMapRigids && !anyProp && c.mSJNew;
			uint32 ragdollPointIdx = 0;
			for (uint32 i = 0; i < c.mNumContactPoints; ++i)
			{
				const auto &point = cm.mContactPoints[i];
				const float impulse = point.mNonPenetrationLambda;
				if (impulse == 0 && !report)
					continue;
				Vec3 r1 = c.mBody1->GetRotation() * Vec3::sLoadFloat3Unsafe(point.mPosition1);
				Vec3 r2 = c.mBody2->GetRotation() * Vec3::sLoadFloat3Unsafe(point.mPosition2);
				Vec3 relative = c.mBody1->GetPointVelocityCOM(r1) - c.mBody2->GetPointVelocityCOM(r2);
				float after = relative.Dot(normal);
				if (after >= -mPhysicsSettings.mPointVelocitySleepThreshold)
					supported_load += impulse;
				float slip_sq = (relative - normal * after).LengthSq();
				if (impulse > 0)
					max_slip_sq = max(max_slip_sq, slip_sq);
				if (!report && !(ragdollFresh && impulse > 0.0f && c.mSJApproach[i] > 0.0f))
					continue;
				// Normal work is impulse times mean closing speed. A perfectly
				// elastic reversal dissipates zero, a dead stop dissipates 1/2 mv^2.
				float work = 0.5f * impulse * (c.mSJApproach[i] + after);
				const uint32 pointIdx = report? i : ragdollPointIdx++;
				mSJEvents.push_back({kv.GetKey(), c.mBody1->GetCenterOfMassPosition() + r1, normal,
					impulse, work, max(c.mSJSlip, Sqrt(slip_sq)), c.mSJApproach[i],
					inStep, pointIdx, c.mSJNew, mover});
			}

			// Pre-solve slip includes the gravity kick on a steep wall. A settled
			// kinetic contact must be able to recapture a fresh material point.
			if (c.mSJAnchorState == 2 && load > 0 && max_slip_sq <= Square(mPhysicsSettings.mPointVelocitySleepThreshold))
				kv.GetValue().mAnchorState = 0;

			// A wedged body may be carried by friction between vertical faces.
			// Damping still requires an upward-facing contact normal.
			float vertical = up.Dot(load * normal + Vec3(cm.mFrictionLambda[0], cm.mFrictionLambda[1], cm.mFrictionZ));
			auto support = [&](Body &body, float projection, float upward)
			{
				if (!body.IsDynamic())
					return;
				auto *mp = body.GetMotionProperties();
				auto &history = mp->mSJ;
				history.mVolatile |= c.mSJVolatile;
				// A temporary cone clamp during PGS is not evidence of sliding.
				// Test the final velocity of each loaded witness, including ice.
				// A map rigid with a different gravity axis receives its own
				// acceleration. World up is not a support test for this body.
				history.mSupported |= upward > 0 && (!mPhysicsSettings.mSJMapRigids || mp->GetGravityFactor() > 0);
				history.mSlipped |= (c.mSJAnchorState != 1 && max_slip_sq > Square(mPhysicsSettings.mPointVelocitySleepThreshold))
					|| max_slip_sq > Square(0.4064f);
				float weight = g * mp->GetGravityFactor() * dt;
				if (projection > 0.5f && weight > 0.0f)
					history.mShare = min(1.0f, history.mShare + supported_load * projection * mp->GetInverseMass() / weight);
			};
			float projection = up.Dot(normal);
			support(*c.mBody1, -projection, -vertical);
			support(*c.mBody2, projection, vertical);
		}
	}
}
