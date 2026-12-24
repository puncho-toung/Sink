// sunkJolt SJ1 patch 7. Included in ContactConstraintManager.cpp inside JPH.
// All state is private to the unsplit island's worker. Entry is immediately
// after Jolt warm start, so failure must restore those velocities and caches.
struct ContactConstraintManager::SJIsland
{
	using Part = ContactConstraintPart1<EMotionType::Static>;
	using Friction = void (*)(const SJIsland &, ContactConstraintBase &);
	static constexpr uint N = SJ_LCP_MAX_ROWS;

	struct Pair
	{
		ContactConstraintBase *c;
		Friction solve;
		uint8 anchor;
		Part *parts[3];
		float lambda[3];
	};
	struct Velocity
	{
		MotionProperties *mp;
		Vec3 linear, angular;
		double v[6];

		void Read()
		{
			Vec3 l = mp->GetLinearVelocity(), a = mp->GetAngularVelocity();
			for (uint k = 0; k < 3; ++k)
			{
				v[k] = l[k];
				v[k + 3] = a[k];
			}
		}
	};
	struct Side
	{
		Velocity *body;
		double j[6], response[6];
	};
	struct Row
	{
		Part *part;
		double bias;
		float distance;
		Side side[2];
	};
	Pair pairs[N];
	Velocity bodies[2 * N];
	Row rows[N];
	uint np = 0, nb = 0, nr = 0;
	double A[N * N], b[N], previous[N], original[N];
	sjLcpWorkspace_t work;
	sjLcpResult_t result;

	bool AddSide(Row &row, uint idx, Body &body, float invMass, float scale, Vec3Arg axis, Vec3Arg arm)
	{
		Side &s = row.side[idx];
		s.body = nullptr;
		if (body.IsStatic())
			return true;
		const double sign = idx == 0 ? -1.0 : 1.0;
		MotionProperties *mp = body.GetMotionProperties();
		if (body.IsKinematic())
		{
			for (uint k = 0; k < 3; ++k)
				row.bias += sign * (double(axis[k]) * mp->GetLinearVelocity()[k] + double(arm[k]) * mp->GetAngularVelocity()[k]);
			return true;
		}

		// A single physical M is required. Per-pair mass overrides and
		// locked degrees of freedom stay on Jolt's general solver.
		if (mp->GetAllowedDOFs() != EAllowedDOFs::All || invMass != mp->GetInverseMass() || scale != 1.0f)
			return false;
		uint i = 0;
		while (i < nb && bodies[i].mp != mp) ++i;
		if (i == nb)
		{
			bodies[nb].mp = mp;
			bodies[nb].linear = mp->GetLinearVelocity();
			bodies[nb].angular = mp->GetAngularVelocity();
			++nb;
		}
		s.body = bodies + i;
		for (uint k = 0; k < 3; ++k)
		{
			s.j[k] = sign * axis[k];
			s.j[k + 3] = sign * arm[k];
			s.response[k] = s.j[k] * invMass;
			s.response[k + 3] = 0;
		}
		// Recreate the same principal axes as GetInverseInertiaForRotation.
		// Compute R D R^T j in double. Using independently rounded float
		// inverse-inertia products would destroy symmetry and exact nulls.
		Mat44 axes = Mat44::sRotation(body.GetRotation()).Multiply3x3(Mat44::sRotation(mp->GetInertiaRotation()));
		Vec3 diagonal = mp->GetInverseInertiaDiagonal();
		for (uint a = 0; a < 3; ++a)
		{
			Vec3 r = axes.GetColumn3(a);
			double d = 0;
			for (uint k = 0; k < 3; ++k) d += r[k] * s.j[k + 3];
			d *= diagonal[a];
			for (uint k = 0; k < 3; ++k) s.response[k + 3] += r[k] * d;
		}
		return true;
	}

	// On a supported patch, friction changes the normal impulses needed
	// to prevent rotation. Eliminate the independent tight normals from
	// the tangent's inverse effective mass: Ktt - Ktn Knn^-1 Knt.
	float Project(Vec3Arg t, Vec3Arg arm1, Vec3Arg arm2, float mass) const
	{
		double inv = 1.0 / mass;
		double l[MaxContactPoints][MaxContactPoints], u[MaxContactPoints];
		uint ids[MaxContactPoints], rank = 0;
		for (uint i = 0; i < nr; ++i)
		{
			// Tight redundant rows can have zero load. Use the normal
			// certificate's roundoff bound to distinguish a separating row.
			if (previous[i] == 0.0)
			{
				double scale = std::abs(b[i]);
				for (uint j = 0; j < nr; ++j) scale += std::abs(A[i * N + j] * previous[j]);
				if (result.w[i] > 16.0 * (nr + 1) * DBL_EPSILON * scale) continue;
			}
			double diag = A[i * N + i], coupling = 0;
			const Side &s1 = rows[i].side[0], &s2 = rows[i].side[1];
			for (uint k = 0; k < 3; ++k)
			{
				if (s1.body) coupling -= t[k] * s1.response[k] + arm1[k] * s1.response[k + 3];
				if (s2.body) coupling += t[k] * s2.response[k] + arm2[k] * s2.response[k + 3];
			}
			for (uint j = 0; j < rank; ++j)
			{
				double entry = A[i * N + ids[j]];
				for (uint k = 0; k < j; ++k) entry -= l[rank][k] * l[j][k];
				entry /= l[j][j];
				l[rank][j] = entry;
				diag -= entry * entry;
				coupling -= entry * u[j];
			}
			if (diag <= 16.0 * (nr + 1) * DBL_EPSILON * A[i * N + i]) continue;
			ids[rank] = i;
			l[rank][rank] = std::sqrt(diag);
			u[rank] = coupling / l[rank][rank];
			inv -= u[rank] * u[rank];
			++rank;
		}
		return inv > 16.0 * FLT_EPSILON / mass ? float(1.0 / inv) : mass;
	}

	void Assemble()
	{
		for (uint i = 0; i < nr; ++i)
		{
			original[i] = previous[i] = rows[i].part->GetTotalLambda();
			for (uint j = 0; j <= i; ++j)
			{
				double a = 0;
				for (const Side &s : rows[i].side)
					for (const Side &t : rows[j].side)
						if (s.body && s.body == t.body)
							for (uint k = 0; k < 6; ++k)
								a += s.j[k] * t.response[k];
				A[i * N + j] = A[j * N + i] = a;
			}
		}
	}

	bool Normal()
	{
		// Current velocities include previous normal impulses. Solve for
		// total impulses, then apply only their difference in double.
		for (uint i = 0; i < nb; ++i) bodies[i].Read();
		for (uint i = 0; i < nr; ++i)
		{
			double rhs = -rows[i].bias;
			for (const Side &s : rows[i].side)
				if (s.body)
					for (uint k = 0; k < 6; ++k) rhs -= s.j[k] * s.body->v[k];
			for (uint j = 0; j < nr; ++j) rhs += A[i * N + j] * previous[j];
			b[i] = rhs;
		}
		if (SJ_SolveGramLcp({ nr, N, A, b, previous }, work, result) != SJ_LCP_OK)
			return false;
		for (uint i = 0; i < nr; ++i)
		{
			if (result.lambda[i] > FLT_MAX) return false;
			double delta = result.lambda[i] - previous[i];
			for (const Side &s : rows[i].side)
				if (s.body)
					for (uint k = 0; k < 6; ++k) s.body->v[k] += s.response[k] * delta;
			rows[i].part->SetTotalLambda(float(result.lambda[i]));
			previous[i] = result.lambda[i];
		}
		for (uint i = 0; i < nb; ++i)
		{
			const double *v = bodies[i].v;
			for (uint k = 0; k < 6; ++k)
				if (!(std::abs(v[k]) <= FLT_MAX)) return false;
			bodies[i].mp->ApplyLinearVelocityStep(Vec3(float(v[0]), float(v[1]), float(v[2])));
			bodies[i].mp->ApplyAngularVelocityStep(Vec3(float(v[3]), float(v[4]), float(v[5])));
		}
		return true;
	}

	// The second normal solve can unload a manifold. Retest the actual
	// friction and torsion against the final loads, including zero-load
	// contacts. Allow the SSE reciprocal-square-root relative error and
	// a few ulps of accumulation, never an absolute impulse floor.
	bool FrictionValid() const
	{
		uint j = 0;
		for (uint i = 0; i < np; ++i)
		{
			const Pair &p = pairs[i];
			double sum = 0, moment = 0;
			for (uint k = 0; k < p.c->mNumContactPoints; ++k, ++j)
			{
				double load = rows[j].part->GetTotalLambda();
				sum += load;
				moment += load * rows[j].distance;
			}
			double mu = p.c->mSJAnchorState == 1 ? p.c->mCombinedStaticFriction : p.c->mCombinedFriction;
			double cap = mu * sum * (1.0 + 1.0 / 2048);
			double t1 = p.parts[0]->GetTotalLambda(), t2 = p.parts[1]->GetTotalLambda();
			double spin = p.parts[2]->GetTotalLambda();
			if (!(t1 * t1 + t2 * t2 <= cap * cap && std::abs(spin) <= moment * p.c->mCombinedFriction * (1.0 + 8 * FLT_EPSILON)))
				return false;
		}
		return true;
	}

	void Restore()
	{
		for (uint i = 0; i < nb; ++i)
		{
			bodies[i].mp->ApplyLinearVelocityStep(bodies[i].linear);
			bodies[i].mp->ApplyAngularVelocityStep(bodies[i].angular);
		}
		for (uint i = 0; i < nr; ++i) rows[i].part->SetTotalLambda(float(original[i]));
		for (uint i = 0; i < np; ++i)
		{
			Pair &p = pairs[i];
			p.c->mSJAnchorState = p.anchor;
			for (uint k = 0; k < 3; ++k) p.parts[k]->SetTotalLambda(p.lambda[k]);
		}
	}
};

template <EMotionType Type1, EMotionType Type2>
bool ContactConstraintManager::sGatherSJ(SJIsland &out, ContactConstraintBase &inBase)
{
	auto &c = static_cast<ContactConstraint<Type1, Type2> &>(inBase);
	SJIsland::Pair &p = out.pairs[out.np++];
	p.c = &c;
	p.solve = [](const SJIsland &island, ContactConstraintBase &base)
	{
		auto &pair = static_cast<ContactConstraint<Type1, Type2> &>(base);
		auto &f1 = pair.mFrictionConstraint1;
		auto &f2 = pair.mFrictionConstraint2;
		float m1 = f1.mEffectiveMass, m2 = f2.mEffectiveMass;
		// This local projection is valid only for an isolated patch.
		// A second manifold would see the transient angular velocity
		// before the normal backsolve and requires a coupled projection.
		if (island.np == 1 && pair.mSJAnchorState == 1 && pair.mNumContactPoints > 1 && f1.IsActive() && f2.IsActive())
		{
			Vec3 t1, t2;
			pair.GetTangents(t1, t2);
			auto project = [&](auto &part, Vec3Arg t)
			{
				Vec3 a = Vec3::sZero(), b = Vec3::sZero();
				if constexpr (Type1 != EMotionType::Static) a = Vec3::sLoadFloat3Unsafe(part.mR1PlusUxAxis);
				if constexpr (Type2 != EMotionType::Static) b = Vec3::sLoadFloat3Unsafe(part.mR2xAxis);
				return island.Project(t, a, b, part.mEffectiveMass);
			};
			f1.mEffectiveMass = project(f1, t1);
			f2.mEffectiveMass = project(f2, t2);
		}
		sSolveFriction<Type1, Type2>(pair, pair.mBody1->GetMotionPropertiesUnchecked(), pair.mBody2->GetMotionPropertiesUnchecked());
		f1.mEffectiveMass = m1;
		f2.mEffectiveMass = m2;
	};
	p.anchor = c.mSJAnchorState;
	p.parts[0] = &c.mFrictionConstraint1;
	p.parts[1] = &c.mFrictionConstraint2;
	p.parts[2] = &c.mAngularFrictionConstraint;
	for (uint k = 0; k < 3; ++k) p.lambda[k] = p.parts[k]->GetTotalLambda();
	Vec3 axis = c.GetWorldSpaceNormal();
	for (uint i = 0; i < c.mNumContactPoints; ++i)
	{
		auto &part = c.mContactPoints[i].mNonPenetrationConstraint;
		if (!part.IsActive()) return false;
		auto &row = out.rows[out.nr++];
		row.part = &part;
		row.bias = part.mBias;
		row.distance = c.mAngularFrictionConstraint.IsActive()? c.mContactPoints[i].mDistanceToFrictionCenter : 0.0f;
		Vec3 a = Vec3::sZero(), b = Vec3::sZero();
		if constexpr (Type1 != EMotionType::Static) a = Vec3::sLoadFloat3Unsafe(part.mR1PlusUxAxis);
		if constexpr (Type2 != EMotionType::Static) b = Vec3::sLoadFloat3Unsafe(part.mR2xAxis);
		if (!out.AddSide(row, 0, *c.mBody1, c.mInvMass1, c.mInvInertiaScale1, axis, a)
			|| !out.AddSide(row, 1, *c.mBody2, c.mInvMass2, c.mInvInertiaScale2, axis, b))
			return false;
	}
	return true;
}

ContactConstraintManager::ESJDirect ContactConstraintManager::TrySJDirect(const uint32 *inBegin, const uint32 *inEnd)
{
	using M = EMotionType;
	using Gather = bool (*)(SJIsland &, ContactConstraintBase &);
	static constexpr Gather gather[3][3] = {
		{ nullptr, nullptr, sGatherSJ<M::Static, M::Dynamic> },
		{ nullptr, nullptr, sGatherSJ<M::Kinematic, M::Dynamic> },
		{ sGatherSJ<M::Dynamic, M::Static>, sGatherSJ<M::Dynamic, M::Kinematic>, sGatherSJ<M::Dynamic, M::Dynamic> }
	};
	if (inBegin == inEnd) return ESJDirect::Unsupported;
	if (inEnd - inBegin > SJIsland::N) return ESJDirect::TooLarge;
	// Multiple prescribed boundaries can demand incompatible velocities.
	// In a near-singular pinch an exact solution can convert a tiny
	// difference in face angles into extreme lateral speed. Let Jolt
	// iterate on the whole island, preserving the large-island budget.
	const Body *boundary = nullptr;
	bool mixed = false;
	uint n = 0;
	for (auto it = inBegin; it != inEnd; ++it)
	{
		const auto &c = *reinterpret_cast<const ContactConstraintBase *>(mConstraints + *it);
		n += c.mNumContactPoints;
		if (n > SJIsland::N) return ESJDirect::TooLarge;
		if (mPhysicsSettings.mSJMapRigids && (!c.mBody1->IsDynamic() || !c.mBody2->IsDynamic()))
		{
			const Body *other = c.mBody1->IsDynamic()? c.mBody2 : c.mBody1;
			mixed |= boundary && other != boundary && (boundary->IsKinematic() || other->IsKinematic());
			boundary = other;
		}
	}
	if (!n || mixed) return ESJDirect::Unsupported;
	SJIsland island;
	for (auto it = inBegin; it != inEnd; ++it)
	{
		auto &c = *reinterpret_cast<ContactConstraintBase *>(mConstraints + *it);
		if (!gather[int(c.mBody1->GetMotionType())][int(c.mBody2->GetMotionType())](island, c))
			return ESJDirect::Unsupported;
	}
	island.Assemble();
	// Usually one friction pass and one normal backsolve suffice. Only
	// repeat if the revised normal loads invalidate a friction bound.
	for (uint pass = 0; pass < 4; ++pass)
	{
		if (!pass && !island.Normal()) break;
		for (uint i = 0; i < island.np; ++i)
		{
			auto &p = island.pairs[i];
			p.solve(island, *p.c);
		}
		if (!island.Normal()) break;
		if (island.FrictionValid()) return ESJDirect::Solved;
	}
	island.Restore();
	return ESJDirect::Failed;
}
