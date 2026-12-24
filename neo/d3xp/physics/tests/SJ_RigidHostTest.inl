// Developer build only. Drive a disposable moveable through the public game
// API. Commands are separated by real engine frames, never a nested Update.
static bool SJ_CheckRigid( idEntity& ent, const char* action )
{
	static int launchFrame;
	static unsigned spawn;
	static unsigned initialSteps;
	const float hz = com_engineHz_latched;
	idPhysics& p = *ent.GetPhysics();
	if( !ent.IsType( idMoveable::Type ) || !p.IsType( idPhysics_RigidBody::Type ) ||
		!static_cast<idPhysics_RigidBody&>( p ).UsesSunkJolt() ) return false;
	idPhysics_RigidBody& b = static_cast<idPhysics_RigidBody&>( p );
	sjColliderStats_t stats;
	if( !SJ_ColliderStats( stats ) ) return false;
	const idVec3 start( 160, 300, 120 );
	const idVec3 offset( 2, -1, 2 );
	const idVec3 x( 1, 0, 0 );
	const idVec3 y( 0, 1, 0 );
	const idVec3 z( 0, 0, 1 );
	const float mass = 44.0f;
	const float epsilon = 1.0e-4f;
	if( !idStr::Icmp( action, "clocks" ) || !idStr::Icmp( action, "elapsed" ) ||
		!idStr::Icmp( action, "bind" ) || !idStr::Icmp( action, "release" ) || !idStr::Icmp( action, "released" ) )
	{
		idEntity* child = gameLocal.FindEntity( "sj_clock_peer" );
		if( !child || !child->GetPhysics()->IsType( idPhysics_RigidBody::Type ) ||
			!static_cast<idPhysics_RigidBody*>( child->GetPhysics() )->UsesSunkJolt() ) return false;
		idPhysics& peer = *child->GetPhysics();
		const idVec3 separation = y * 64.0f;
		if( !idStr::Icmp( action, "clocks" ) || !idStr::Icmp( action, "bind" ) )
		{
			const bool bind = !idStr::Icmp( action, "bind" );
			ent.SetTimeGroup( TIME_GROUP1 );
			child->SetTimeGroup( bind ? TIME_GROUP1 : TIME_GROUP2 );
			p.SetGravity( vec3_zero );
			p.SetOrigin( start );
			p.SetAxis( mat3_identity );
			p.SetLinearVelocity( x * hz );
			p.SetAngularVelocity( vec3_zero );
			peer.SetGravity( vec3_zero );
			peer.SetOrigin( start + separation );
			peer.SetAxis( mat3_identity );
			peer.SetLinearVelocity( bind ? vec3_zero : x * hz );
			peer.SetAngularVelocity( vec3_zero );
			ent.UpdateVisuals();
			child->UpdateVisuals();
			if( bind ) child->Bind( &ent, true );
			launchFrame = gameLocal.GetFrameNum();
			initialSteps = stats.steps;
			return true;
		}
		const int dt = gameLocal.GetFrameNum() - launchFrame;
		if( !idStr::Icmp( action, "elapsed" ) )
		{
			const float slow = p.GetOrigin().x - start.x;
			const float fast = peer.GetOrigin().x - start.x;
			common->Printf( "sunkJolt clocks %d ticks %u steps, slow %.5f fast %.5f\n", dt, stats.steps - initialSteps, slow, fast );
			return dt >= 8 && stats.steps - initialSteps == unsigned( dt ) && idMath::Fabs( fast - dt ) < .01f &&
				slow >= dt / 4 - .01f && slow <= ( dt + 3 ) / 4 + .01f;
		}
		const bool bound = !idStr::Icmp( action, "release" );
		const bool aligned = ( peer.GetOrigin() - p.GetOrigin() ).Compare( separation, .01f ) &&
			peer.GetClipModel()->GetOrigin().Compare( peer.GetOrigin(), .001f ) &&
			child->GetRenderEntity()->origin.Compare( peer.GetOrigin(), .001f );
		common->Printf( "sunkJolt team %d ticks, offset %s, velocity %s\n", dt,
			( peer.GetOrigin() - p.GetOrigin() ).ToString( 3 ), peer.GetLinearVelocity().ToString( 3 ) );
		if( !aligned || child->IsBoundTo( &ent ) != bound || !peer.GetLinearVelocity().Compare( x * hz, .01f ) ) return false;
		if( bound ) child->Unbind();
		return true;
	}
	// Contents changes govern who can find this prop. They must not
	// withdraw its solver or replay a force on the next visible tick.
	if( !idStr::Icmp( action, "hide" ) )
	{
		p.SetMass( mass );
		p.SetGravity( vec3_zero );
		p.SetOrigin( start );
		p.SetAxis( mat3_identity );
		p.SetLinearVelocity( x * hz );
		p.SetAngularVelocity( vec3_zero );
		ent.Hide();
		launchFrame = gameLocal.GetFrameNum();
		p.AddForce( 0, p.GetOrigin() + offset * p.GetAxis(), x * ( mass * hz ) );
		return p.GetContents() == 0;
	}
	if( !idStr::Icmp( action, "show" ) || !idStr::Icmp( action, "shown" ) )
	{
		const bool hidden = !idStr::Icmp( action, "show" );
		const int frames = gameLocal.GetFrameNum() - launchFrame;
		const float expected = start.x + frames * ( hz + 1 ) / hz - ( hz <= 60 ? .25f / hz : 0 );
		common->Printf( "sunkJolt visibility %d ticks, expected %.5f actual %.5f velocity %.5f\n",
			frames, expected, p.GetOrigin().x, p.GetLinearVelocity().x );
		const bool ok = frames > 0 && ( p.GetContents() == 0 ) == hidden &&
			idMath::Fabs( p.GetOrigin().x - expected ) < .002f && p.GetLinearVelocity().Compare( x * ( hz + 1 ), .001f ) &&
			p.GetClipModel()->GetOrigin().Compare( p.GetOrigin(), .001f );
		if( hidden ) ent.Show();
		return ok;
	}
	if( !idStr::Icmp( action, "launch" ) )
	{
		// Unequal principal moments and a noncentral origin make a wrong
		// inertia frame, missing COM offset or extra factor of six visible.
		p.SetClipBox( idBounds( idVec3( -6, -7, -2 ), idVec3( 10, 5, 6 ) ), 0.25f );
		p.SetContents( CONTENTS_SOLID );
		p.SetMass( mass );
		p.SetGravity( vec3_zero );
		p.SetOrigin( start );
		p.SetAxis( idAngles( 13, 37, -11 ).ToMat3() );
		const idVec3 center = start + offset * p.GetAxis();
		const idVec3 spin( 1.5f, -0.625f, 0.25f );
		p.SetLinearVelocity( x * 9.0f );
		p.SetAngularVelocity( spin );
		impactInfo_t info;
		p.GetImpactInfo( 0, center + y, &info );
		if( !info.position.Compare( y, epsilon ) || !info.velocity.Compare( x * 9.0f + spin.Cross( y ), epsilon ) ) return false;
		p.ApplyImpulse( 0, center + y, z * mass );
		if( !p.GetAngularVelocity().Compare( spin + info.invInertiaTensor * ( x * mass ), epsilon ) ) return false;
		p.SetAxis( mat3_identity );
		p.SetAngularVelocity( vec3_zero );
		p.SetLinearVelocity( x * 60.0f );
		p.ApplyImpulse( 0, start + offset, x * mass );
		p.AddForce( 0, start + offset, x * ( 2.0f * mass * hz ) );
		p.SaveState();
		p.Translate( y * 16.0f );
		if( !p.GetClipModel()->GetOrigin().Compare( start + y * 16.0f, epsilon ) ) return false;
		p.AddForce( 0, start, z * ( mass * hz ) );
		p.ApplyImpulse( 0, start, y * mass );
		p.PutToRest();
		p.RestoreState();
		if( p.IsAtRest() || p.GetOrigin() != start || p.GetClipModel()->GetOrigin() != start ||
			!p.GetLinearVelocity().Compare( x * 61.0f, epsilon ) || p.GetAngularVelocity() != vec3_zero ) return false;
		launchFrame = gameLocal.GetFrameNum();
		spawn = gameLocal.GetSpawnId( &ent );
		initialSteps = stats.steps;
		return true;
	}
	if( spawn != unsigned( gameLocal.GetSpawnId( &ent ) ) ) return false;
	if( !idStr::Icmp( action, "fall" ) )
	{
		const int frames = gameLocal.GetFrameNum() - launchFrame;
		// A continuous force adds 1 u/s before each of the first two
		// substeps at 60 Hz and the whole 2 u/s before the first at 120.
		const idVec3 expected = start + x * ( ( frames * 63.0f - ( hz <= 60.0f ? 0.5f : 0.0f ) ) / hz );
		common->Printf( "sunkJolt flight %d ticks, %u steps, expected %s, actual %s, v %s\n",
			frames, stats.steps - initialSteps, expected.ToString( 4 ), p.GetOrigin().ToString( 4 ), p.GetLinearVelocity().ToString( 4 ) );
		if( frames < 2 || stats.steps - initialSteps != unsigned( frames ) ||
			!p.GetOrigin().Compare( expected, .002f ) || !p.GetLinearVelocity().Compare( x * 63.0f, .001f ) ||
			!p.GetAngularVelocity().Compare( vec3_zero, epsilon ) ||
			!ent.GetRenderEntity()->origin.Compare( expected, .002f ) || !p.GetClipModel()->GetOrigin().Compare( expected, .002f ) ) return false;
		p.SetLinearVelocity( vec3_zero );
		p.SetGravity( gameLocal.GetGravity() );
		return true;
	}
	if( !idStr::Icmp( action, "land" ) )
	{
		common->Printf( "sunkJolt landing z %.6f contacts %d ground %d asleep %d\n",
			p.GetOrigin().z, p.GetNumContacts(), p.HasGroundContacts(), p.IsAtRest() );
		if( !p.IsAtRest() || p.GetNumContacts() > 10 || !p.IsGroundClipModel( ENTITYNUM_WORLD, 0 ) ||
			idMath::Fabs( p.GetOrigin().z - 2.0f ) > .15f ) return false;
		b.DisableImpact();
		p.ApplyImpulse( 0, p.GetOrigin(), z * ( mass * 200.0f ) );
		p.AddForce( 0, p.GetOrigin(), z * mass );
		if( !p.IsAtRest() || p.IsPushable() ) return false;
		b.EnableImpact();
		p.ApplyImpulse( 0, p.GetOrigin() + offset * p.GetAxis(), z * ( mass * 200.0f ) );
		return !p.IsAtRest() && p.IsPushable();
	}
	if( !idStr::Icmp( action, "rise" ) )
	{
		if( p.IsAtRest() || p.GetOrigin().z < 3.0f || p.HasGroundContacts() ) return false;
		p.SetOrigin( start );
		p.SetAxis( mat3_identity );
		b.DropToFloor();
		return true;
	}
	if( !idStr::Icmp( action, "placed" ) )
	{
		common->Printf( "sunkJolt placement z %.6f contacts %d ground %d asleep %d\n",
			p.GetOrigin().z, p.GetNumContacts(), p.HasGroundContacts(), p.IsAtRest() );
		return p.IsAtRest() && p.GetOrigin().z >= 2.0f && p.GetOrigin().z <= 2.0f + CONTACT_EPSILON + epsilon &&
			p.GetClipModel()->IsLinked() && p.GetClipModel()->IsEnabled() && p.IsGroundEntity( ENTITYNUM_WORLD );
	}
	return false;
}

static void SJ_RigidTest_f( const idCmdArgs& args )
{
	idEntity* ent = gameLocal.FindEntity( args.Argv( 1 ) );
	const bool ok = ent && SJ_CheckRigid( *ent, args.Argv( 2 ) );
	common->Printf( "sunkJolt host test %s %s at %.2f Hz\n", args.Argv( 2 ), ok ? "PASS" : "FAIL", com_engineHz_latched );
}
