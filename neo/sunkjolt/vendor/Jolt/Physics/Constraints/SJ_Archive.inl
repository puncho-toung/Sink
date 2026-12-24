// SPDX-License-Identifier: MIT
// Included in ContactConstraintManager.cpp, inside the Jolt namespace.
bool ContactConstraintManager::SJEnabled() const
{
	return mPhysicsSettings.mSJEnabled;
}

bool ContactConstraintManager::SleepManifoldArchive::Insert(const SubShapeIDPair &inKey, const SJArchived &inValue)
{
	auto result = mEntries.try_emplace(inKey, inValue);
	if (!result.second)
		return false;
	for (int side = 0; side < 2; ++side)
	{
		auto &keys = mByBody[side == 0? inKey.GetBody1ID() : inKey.GetBody2ID()];
		result.first->second.mSlot[side] = uint32(keys.size());
		keys.push_back(inKey);
	}
	return true;
}

void ContactConstraintManager::SleepManifoldArchive::Purge(BodyID inID)
{
	auto list = mByBody.find(inID);
	if (list == mByBody.end())
		return;

	// Remove the reciprocal reference in O(1), even for a shared static world.
	for (const SubShapeIDPair &key : list->second)
	{
		int other_side = key.GetBody1ID() == inID? 1 : 0;
		BodyID other = other_side? key.GetBody2ID() : key.GetBody1ID();
		auto entry = mEntries.find(key);
		auto other_list = mByBody.find(other);
		auto &keys = other_list->second;
		uint32 slot = entry->second.mSlot[other_side];
		if (slot + 1 != keys.size())
		{
			keys[slot] = keys.back();
			mEntries.find(keys[slot])->second.mSlot[keys[slot].GetBody1ID() == other? 0 : 1] = slot;
		}
		keys.pop_back();
		if (keys.empty())
			mByBody.erase(other_list);
		mEntries.erase(entry);
	}
	mByBody.erase(list);
}

void ContactConstraintManager::InvalidateSJ(BodyID inBody)
{
	// Different bodies may be edited simultaneously under distinct body locks.
	lock_guard lock(mSJMutationMutex);
	mSJArchive.Purge(inBody);
}

void ContactConstraintManager::ArchiveSleeping()
{
	mSJStats.mLongSleeps = mSJLongSleeps.load(memory_order_relaxed);
	SortSJEvents();
	// After WaitForJobs, before releasing the body locks. Removal callbacks
	// overlap CCD and position jobs and cannot safely inspect the active list.
	for (uint32 i = 0, count = GetNumConstraints(); i < count; ++i)
	{
		const auto &c = *reinterpret_cast<const ContactConstraintBase *>(mConstraints + mConstraintIdxToOffset[i]);
		if (c.mBody1->IsActive() || c.mBody2->IsActive())
			continue;
		const MKeyValue *kv = mWriteCache->FromHandle(c.mCachedManifoldHandle);
		const CachedManifold &cm = kv->GetValue();
		SJArchived entry {};
		entry.mCount = cm.mNumContactPoints;
		entry.mDeltaTime = mUpdateContext->mStepDeltaTime;
		entry.mWarm = cm;
		entry.mWarm.mSleeping = true;
		for (uint32 j = 0; j < entry.mCount; ++j)
			entry.mPoints[j] = cm.mContactPoints[j];
		if (mSJArchive.Insert(kv->GetKey(), entry))
			mWriteCache->FromHandle(c.mCachedManifoldHandle)->GetValue().mSleeping = true;
	}
}

Array<SubShapeIDPair> ContactConstraintManager::SleepManifoldArchive::Sorted(const StateRecorderFilter *inFilter) const
{
	Array<SubShapeIDPair> keys;
	keys.reserve(mEntries.size());
	for (const auto &item : mEntries)
		if (!inFilter || inFilter->ShouldSaveContact(item.first.GetBody1ID(), item.first.GetBody2ID()))
			keys.push_back(item.first);
	QuickSort(keys.begin(), keys.end());
	return keys;
}

bool ContactConstraintManager::RestoreSJArchive(StateRecorder &inStream, const StateRecorderFilter *inFilter)
{
	Array<SubShapeIDPair> keys;
	if (inStream.IsValidating())
		keys = mSJArchive.Sorted(nullptr);
	uint32 count = uint32(keys.size());
	inStream.Read(count);
	for (uint32 i = 0; i < count; ++i)
	{
		SubShapeIDPair key;
		SJArchived entry {};
		if (i < keys.size())
		{
			key = keys[i];
			entry = mSJArchive.mEntries.find(key)->second;
		}
		inStream.Read(key);
		inStream.Read(entry.mCount);
		inStream.Read(entry.mDeltaTime);
		if (static_cast<StreamIn &>(inStream).IsFailed() || key.GetBody1ID().IsInvalid() || key.GetBody2ID().IsInvalid()
			|| key.GetBody1ID() == key.GetBody2ID() || entry.mCount == 0 || entry.mCount > MaxContactPoints
			|| !(entry.mDeltaTime > 0 && entry.mDeltaTime <= FLT_MAX))
			return false;
		entry.mWarm.RestoreState(inStream);
		for (uint32 j = 0; j < entry.mCount; ++j)
			entry.mPoints[j].RestoreState(inStream);
		if (static_cast<StreamIn &>(inStream).IsFailed() || entry.mWarm.mAnchorState > 2)
			return false;
		if ((!inFilter || inFilter->ShouldRestoreContact(key.GetBody1ID(), key.GetBody2ID())) && !mSJRestoring.Insert(key, entry))
			return false;
	}
	if (inStream.IsLastPart())
		mSJArchive = std::move(mSJRestoring);
	return !static_cast<StreamIn &>(inStream).IsFailed();
}
