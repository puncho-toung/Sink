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

#include "Game_local.h"

/***********************************************************************

	animation state

***********************************************************************/

/*
=====================
idActor::SetAnimState
=====================
*/
void idActor::SetAnimState( int channel, const char* statename, int blendFrames )
{
	const function_t* func;

	func = scriptObject.GetFunction( statename );
	if( !func )
	{
		assert( 0 );
		gameLocal.Error( "Can't find function '%s' in object '%s'", statename, scriptObject.GetTypeName() );
	}

	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			headAnim.SetState( statename, blendFrames );
			allowEyeFocus = true;
			break;

		case ANIMCHANNEL_TORSO :
			torsoAnim.SetState( statename, blendFrames );
			legsAnim.Enable( blendFrames );
			allowPain = true;
			allowEyeFocus = true;
			break;

		case ANIMCHANNEL_LEGS :
			legsAnim.SetState( statename, blendFrames );
			torsoAnim.Enable( blendFrames );
			allowPain = true;
			allowEyeFocus = true;
			break;

		default:
			gameLocal.Error( "idActor::SetAnimState: Unknown anim group" );
			break;
	}
}

/*
=====================
idActor::GetAnimState
=====================
*/
const char* idActor::GetAnimState( int channel ) const
{
	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			return headAnim.state;
			break;

		case ANIMCHANNEL_TORSO :
			return torsoAnim.state;
			break;

		case ANIMCHANNEL_LEGS :
			return legsAnim.state;
			break;

		default:
			gameLocal.Error( "idActor::GetAnimState: Unknown anim group" );
			return NULL;
			break;
	}
}

/*
=====================
idActor::InAnimState
=====================
*/
bool idActor::InAnimState( int channel, const char* statename ) const
{
	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			if( headAnim.state == statename )
			{
				return true;
			}
			break;

		case ANIMCHANNEL_TORSO :
			if( torsoAnim.state == statename )
			{
				return true;
			}
			break;

		case ANIMCHANNEL_LEGS :
			if( legsAnim.state == statename )
			{
				return true;
			}
			break;

		default:
			gameLocal.Error( "idActor::InAnimState: Unknown anim group" );
			break;
	}

	return false;
}

/*
=====================
idActor::WaitState
=====================
*/
const char* idActor::WaitState() const
{
	if( waitState.Length() )
	{
		return waitState;
	}
	else
	{
		return NULL;
	}
}

/*
=====================
idActor::SetWaitState
=====================
*/
void idActor::SetWaitState( const char* _waitstate )
{
	waitState = _waitstate;
}

/*
=====================
idActor::UpdateAnimState
=====================
*/
void idActor::UpdateAnimState()
{
	headAnim.UpdateState();
	torsoAnim.UpdateState();
	legsAnim.UpdateState();
}

/*
=====================
idActor::GetAnim
=====================
*/
int idActor::GetAnim( int channel, const char* animname )
{
	int			anim;
	idStr		temp;
	idAnimator* animatorPtr;

	if( channel == ANIMCHANNEL_HEAD )
	{
		if( !head.GetEntity() )
		{
			return 0;
		}
		animatorPtr = head.GetEntity()->GetAnimator();
	}
	else
	{
		animatorPtr = &animator;
	}

	if( animPrefix.Length() )
	{
		temp = va( "%s_%s", animPrefix.c_str(), animname );
		anim = animatorPtr->GetAnim( temp );
		if( anim )
		{
			return anim;
		}
	}

	anim = animatorPtr->GetAnim( animname );

	return anim;
}

/*
===============
idActor::SyncAnimChannels
===============
*/
void idActor::SyncAnimChannels( int channel, int syncToChannel, int blendFrames )
{
	idAnimator*		headAnimator;
	idAFAttachment*	headEnt;
	int				anim;
	idAnimBlend*		syncAnim;
	int				starttime;
	int				blendTime;
	int				cycle;

	blendTime = FRAME2MS( blendFrames );
	if( channel == ANIMCHANNEL_HEAD )
	{
		headEnt = head.GetEntity();
		if( headEnt )
		{
			headAnimator = headEnt->GetAnimator();
			syncAnim = animator.CurrentAnim( syncToChannel );
			if( syncAnim )
			{
				anim = headAnimator->GetAnim( syncAnim->AnimFullName() );
				if( !anim )
				{
					anim = headAnimator->GetAnim( syncAnim->AnimName() );
				}
				if( anim )
				{
					cycle = animator.CurrentAnim( syncToChannel )->GetCycleCount();
					starttime = animator.CurrentAnim( syncToChannel )->GetStartTime();
					headAnimator->PlayAnim( ANIMCHANNEL_ALL, anim, gameLocal.time, blendTime );
					headAnimator->CurrentAnim( ANIMCHANNEL_ALL )->SetCycleCount( cycle );
					headAnimator->CurrentAnim( ANIMCHANNEL_ALL )->SetStartTime( starttime );
					headAnimator->ForceUpdate();
				}
				else
				{
					headEnt->PlayIdleAnim( blendTime );
				}
			}
		}
	}
	else if( syncToChannel == ANIMCHANNEL_HEAD )
	{
		headEnt = head.GetEntity();
		if( headEnt )
		{
			headAnimator = headEnt->GetAnimator();
			syncAnim = headAnimator->CurrentAnim( ANIMCHANNEL_ALL );
			if( syncAnim )
			{
				anim = GetAnim( channel, syncAnim->AnimFullName() );
				if( !anim )
				{
					anim = GetAnim( channel, syncAnim->AnimName() );
				}
				if( anim )
				{
					cycle = headAnimator->CurrentAnim( ANIMCHANNEL_ALL )->GetCycleCount();
					starttime = headAnimator->CurrentAnim( ANIMCHANNEL_ALL )->GetStartTime();
					animator.PlayAnim( channel, anim, gameLocal.time, blendTime );
					animator.CurrentAnim( channel )->SetCycleCount( cycle );
					animator.CurrentAnim( channel )->SetStartTime( starttime );
					animator.ForceUpdate();
				}
			}
		}
	}
	else
	{
		animator.SyncAnimChannels( channel, syncToChannel, gameLocal.time, blendTime );
	}
}

/***********************************************************************

	Damage

***********************************************************************/

/*
============
idActor::Gib
============
*/
void idActor::Gib( const idVec3& dir, const char* damageDefName )
{
	// no gibbing in multiplayer - by self damage or by moving objects
	if( common->IsMultiplayer() )
	{
		return;
	}
	// only gib once
	if( gibbed )
	{
		return;
	}
	idAFEntity_Gibbable::Gib( dir, damageDefName );
	gameLocal.LeaveEntityBudget( this );	//puncho - P2b.1.10c: a gibbed body is no corpse; EV_Gibbed removes it
	if( head.GetEntity() )
	{
		head.GetEntity()->Hide();
	}
	StopSound( SND_CHANNEL_VOICE, false );
}


/*
============
idActor::Damage

this		entity that is being damaged
inflictor	entity that is causing the damage
attacker	entity that caused the inflictor to damage targ
	example: this=monster, inflictor=rocket, attacker=player

dir			direction of the attack for knockback in global space
point		point at which the damage is being inflicted, used for headshots
damage		amount of damage being inflicted

inflictor, attacker, dir, and point can be NULL for environmental effects

Bleeding wounds and surface overlays are applied in the collision code that
calls Damage()
============
*/
idCVar actor_noDamage(	"actor_noDamage",			"0",		CVAR_BOOL, "actors don't take damage -- for testing" );
void idActor::Damage( idEntity* inflictor, idEntity* attacker, const idVec3& dir,
					  const char* damageDefName, const float damageScale, const int location )
{
	if( !fl.takedamage || actor_noDamage.GetBool() )
	{
		return;
	}

	if( !inflictor )
	{
		inflictor = gameLocal.world;
	}
	if( !attacker )
	{
		attacker = gameLocal.world;
	}

	if( finalBoss && idStr::FindText( GetEntityDefName(), "monster_boss_cyberdemon" ) == 0 && !inflictor->IsType( idSoulCubeMissile::Type ) )
	{
		return;
	}

	// for killed by fists achievement
	if( attacker->IsType( idPlayer::Type ) && idStr::Cmp( "damage_fists", damageDefName ) )
	{
		damageNotByFists = true;
	}

	SetTimeState ts( GetTimeGroup() );

	// Helltime boss is immune to all projectiles except the helltime killer
	if( finalBoss && idStr::Icmp( GetEntityDefName(), "monster_hunter_helltime" ) == 0 &&  idStr::Icmp( inflictor->GetEntityDefName(), "projectile_helltime_killer" ) )
	{
		return;
	}

	// Maledict is immume to the falling asteroids
	if( !idStr::Icmp( GetEntityDefName(), "monster_boss_d3xp_maledict" ) &&
			( !idStr::Icmp( damageDefName, "damage_maledict_asteroid" ) || !idStr::Icmp( damageDefName, "damage_maledict_asteroid_splash" ) ) )
	{
		return;
	}

	const idDict* damageDef = gameLocal.FindEntityDefDict( damageDefName );
	if( damageDef == NULL )
	{
		gameLocal.Error( "Unknown damageDef '%s'", damageDefName );
		return;
	}

	int	damage = damageDef->GetInt( "damage" ) * damageScale;
	damage = GetDamageForLocation( damage, location );

	// inform the attacker that they hit someone
	if( attacker )
	{
		attacker->DamageFeedback( this, inflictor, damage );
	}
	if( damage > 0 )
	{
		//puncho start - ai-combat (plans/ai-combat/00-PLAN.md §2.4): hits landed on live monsters, and the ones from a team mate;
		// paid at the damage event only. attacker is never NULL here (the world stands in); the monster's own splash is not
		// friendly; a corpse (takedamage stays set after Killed) is not a hit
		if( health > 0 && IsType( idAI::Type ) )
		{
			gameLocal.aiStats.damageEvents++;
			if( attacker != this && attacker->IsType( idActor::Type ) && static_cast<idActor*>( attacker )->team == team )
			{
				gameLocal.aiStats.friendlyDamage++;
			}
		}
		//puncho end
		int oldHealth = health;
		health -= damage;

		//Check the health against any damage cap that is currently set
		if( damageCap >= 0 && health < damageCap )
		{
			health = damageCap;
		}

		if( health <= 0 )
		{
			if( health < -999 )
			{
				health = -999;
			}

			if( oldHealth > 0 )
			{
				idPlayer* player = NULL;
				if( ( attacker && attacker->IsType( idPlayer::Type ) ) )
				{
					player = static_cast< idPlayer* >( attacker );
				}

				if( player != NULL )
				{
					if( !damageNotByFists && player->GetExpansionType() == GAME_BASE )
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_KILL_20_ENEMY_FISTS_HANDS );
					}
					if( player->PowerUpActive( HELLTIME ) )
					{
						player->GetAchievementManager().IncrementHellTimeKills();
					}
					if( player->PowerUpActive( BERSERK ) && player->GetExpansionType() == GAME_D3XP && !damageNotByFists )
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_ARTIFACT_WITH_BERSERK_PUNCH_20 );
					}
					if( player->GetCurrentWeaponSlot() == player->weapon_chainsaw )
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_KILL_20_ENEMY_WITH_CHAINSAW );
					}
					if( ( !name.Find( "monster_boss_vagary" ) || !name.Find( "vagaryaftercin" ) ) && player->GetExpansionType() == GAME_BASE )
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_DEFEAT_VAGARY_BOSS );
					}
					if( !name.Find( "monster_boss_sabaoth" ) )
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_DEFEAT_SABAOTH_BOSS );
					}
					if( !name.Find( "monster_boss_cyberdemon" ) )
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_DEFEAT_CYBERDEMON_BOSS );
					}
					if( name.Icmp( "hunter_berzerk" ) == 0 )
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_DEFEAT_BERSERK_HUNTER );
					}
					if( !name.Find( "monster_hunter_helltime" ) )
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_DEFEAT_HELLTIME_HUNTER );
					}
					if( name.Icmp( "hunter" ) == 0 )
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_DEFEAT_INVULNERABILITY_HUNTER );
					}
					if( inflictor && inflictor->IsType( idSoulCubeMissile::Type ) )
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_USE_SOUL_CUBE_TO_DEFEAT_20_ENEMY );
					}
					if( inflictor && inflictor->IsType( idMoveable::Type ) )
					{
						idMoveable* moveable = static_cast< idMoveable* >( inflictor );
						// if a moveable is doing damage
						// AND it has an attacker (set when the grabber picks up a moveable )
						// AND the moveable's attacker is the attacker here (the player)
						// then the player has killed an enemy with a launched moveable from the Grabber
						if( moveable != NULL && moveable->GetAttacker() != NULL && moveable->GetAttacker()->IsType( idPlayer::Type ) && moveable->GetAttacker() == attacker && player->GetExpansionType() == GAME_D3XP && team != player->team )
						{
							player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_GRABBER_KILL_20_ENEMY );
						}
					}

					idProjectile* projectile = NULL;
					if( inflictor != NULL && inflictor->IsType( idProjectile::Type ) )
					{
						projectile = static_cast< idProjectile* >( inflictor );
						if( projectile != NULL )
						{
							if( projectile->GetLaunchedFromGrabber() && player->GetExpansionType() == GAME_D3XP && team != player->team )
							{
								player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_GRABBER_KILL_20_ENEMY );
							}
							if( renderEntity.hModel &&
								( idStr::Icmp( renderEntity.hModel->Name(), "models/md5/monsters/imp/imp.md5mesh" ) == 0 ||
								  idStr::Icmp( renderEntity.hModel->Name(), "models/md5/monsters/imp/imp.glb" ) == 0 ||
								  idStr::Icmp( renderEntity.hModel->Name(), "models/md5/monsters/imp/imp.gltf" ) == 0 ) )
							{
								if( idStr::FindText( inflictor->GetName(), "shotgun" ) > -1 )
								{
									idStr impName;
									int	  lastKilledImpTime = player->GetAchievementManager().GetLastImpKilledTime();
									if( ( gameLocal.GetTime() - lastKilledImpTime ) <= 100 && ( impName.Icmp( name ) != 0 ) )
									{
										player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_KILL_TWO_IMPS_ONE_SHOTGUN );
									}
									else
									{
										player->GetAchievementManager().SetLastImpKilledTime( gameLocal.GetTime() );
									}
								}
							}
						}
					}

					if( player->health == 1 && player->team != this->team )  	// make sure it doesn't unlock if you kill a friendly dude when you have 1 heath....
					{
						player->GetAchievementManager().EventCompletesAchievement( ACHIEVEMENT_KILL_MONSTER_WITH_1_HEALTH_LEFT );
					}
				}
			}

			//puncho - c15c (P2b.1.10c): the cap runs only at the death that joins the class; a hit on a body already in it
			// (Killed returns at AI_DEAD, a corpse keeps takedamage) evicts nothing
			const bool joins = ( budgetClass == BUDGET_NONE );
			Killed( inflictor, attacker, damage, dir, location );
			if( ( health < -20 ) && spawnArgs.GetBool( "gib" ) && damageDef->GetBool( "gib" ) )
			{
				Gib( dir, damageDefName );
			}
			//puncho - c15b (P2b.1.10c): the corpse class's cap after the gib test, so a body that gibs costs no corpse
			if( joins && budgetClass == BUDGET_CORPSE )
			{
				gameLocal.EnforceCorpseBudget( this, false );
			}
		}
		else
		{
			Pain( inflictor, attacker, damage, dir, location );
		}
	}
	else
	{
		// don't accumulate knockback
		if( af.IsLoaded() )
		{
			// clear impacts
			af.Rest();

			// physics is turned off by calling af.Rest()
			BecomeActive( TH_PHYSICS );
		}
	}
}

/*
=====================
idActor::ClearPain
=====================
*/
void idActor::ClearPain()
{
	pain_debounce_time = 0;
}

/*
=====================
idActor::Pain
=====================
*/
bool idActor::Pain( idEntity* inflictor, idEntity* attacker, int damage, const idVec3& dir, int location )
{
	if( af.IsLoaded() )
	{
		// clear impacts
		af.Rest();

		// physics is turned off by calling af.Rest()
		BecomeActive( TH_PHYSICS );
	}

	if( gameLocal.time < pain_debounce_time )
	{
		return false;
	}

	// don't play pain sounds more than necessary
	pain_debounce_time = gameLocal.time + pain_delay;

	if( health > 75 )
	{
		StartSound( "snd_pain_small", SND_CHANNEL_VOICE, 0, false, NULL );
	}
	else if( health > 50 )
	{
		StartSound( "snd_pain_medium", SND_CHANNEL_VOICE, 0, false, NULL );
	}
	else if( health > 25 )
	{
		StartSound( "snd_pain_large", SND_CHANNEL_VOICE, 0, false, NULL );
	}
	else
	{
		StartSound( "snd_pain_huge", SND_CHANNEL_VOICE, 0, false, NULL );
	}

	if( !allowPain || ( gameLocal.time < painTime ) )
	{
		// don't play a pain anim
		return false;
	}

	if( pain_threshold && ( damage < pain_threshold ) )
	{
		return false;
	}

	// set the pain anim
	idStr damageGroup = GetDamageGroup( location );

	painAnim = "";
	if( animPrefix.Length() )
	{
		if( damageGroup.Length() && ( damageGroup != "legs" ) )
		{
			sprintf( painAnim, "%s_pain_%s", animPrefix.c_str(), damageGroup.c_str() );
			if( !animator.HasAnim( painAnim ) )
			{
				sprintf( painAnim, "pain_%s", damageGroup.c_str() );
				if( !animator.HasAnim( painAnim ) )
				{
					painAnim = "";
				}
			}
		}

		if( !painAnim.Length() )
		{
			sprintf( painAnim, "%s_pain", animPrefix.c_str() );
			if( !animator.HasAnim( painAnim ) )
			{
				painAnim = "";
			}
		}
	}
	else if( damageGroup.Length() && ( damageGroup != "legs" ) )
	{
		sprintf( painAnim, "pain_%s", damageGroup.c_str() );
		if( !animator.HasAnim( painAnim ) )
		{
			sprintf( painAnim, "pain_%s", damageGroup.c_str() );
			if( !animator.HasAnim( painAnim ) )
			{
				painAnim = "";
			}
		}
	}

	if( !painAnim.Length() )
	{
		painAnim = "pain";
	}

	if( g_debugDamage.GetBool() )
	{
		gameLocal.Printf( "Damage: joint: '%s', zone '%s', anim '%s'\n", animator.GetJointName( ( jointHandle_t )location ),
						  damageGroup.c_str(), painAnim.c_str() );
	}

	return true;
}

/*
=====================
idActor::SpawnGibs
=====================
*/
void idActor::SpawnGibs( const idVec3& dir, const char* damageDefName )
{
	idAFEntity_Gibbable::SpawnGibs( dir, damageDefName );
	RemoveAttachments();
}

/*
=====================
idActor::SetupDamageGroups

FIXME: only store group names once and store an index for each joint
=====================
*/
void idActor::SetupDamageGroups()
{
	int						i;
	const idKeyValue*		arg;
	idStr					groupname;
	idList<jointHandle_t>	jointList;
	int						jointnum;
	float					scale;

	// create damage zones
	damageGroups.SetNum( animator.NumJoints() );
	arg = spawnArgs.MatchPrefix( "damage_zone ", NULL );
	while( arg )
	{
		groupname = arg->GetKey();

		// RB: TrenchBroom interop use damage_zone.<name> instead so we can build this up using the FGD files
		//groupname.Strip( "damage_zone " );
		if( !groupname.StripLeadingOnce( "damage_zone " ) )
		{
			groupname.StripLeadingOnce( "damage_zone." );
		}
		// RB end

		animator.GetJointList( arg->GetValue(), jointList );
		for( i = 0; i < jointList.Num(); i++ )
		{
			jointnum = jointList[ i ];
			damageGroups[ jointnum ] = groupname;
		}
		jointList.Clear();
		arg = spawnArgs.MatchPrefix( "damage_zone ", arg );
	}

	// initilize the damage zones to normal damage
	damageScale.SetNum( animator.NumJoints() );
	for( i = 0; i < damageScale.Num(); i++ )
	{
		damageScale[ i ] = 1.0f;
	}

	// set the percentage on damage zones
	arg = spawnArgs.MatchPrefix( "damage_scale ", NULL );
	while( arg )
	{
		scale = atof( arg->GetValue() );
		groupname = arg->GetKey();

		// RB: TrenchBroom interop use damage_scale.<name> instead so we can build this up using the FGD files
		//groupname.Strip( "damage_scale " );
		if( !groupname.StripLeadingOnce( "damage_scale " ) )
		{
			groupname.StripLeadingOnce( "damage_scale." );
		}
		// RB end

		for( i = 0; i < damageScale.Num(); i++ )
		{
			if( damageGroups[ i ] == groupname )
			{
				damageScale[ i ] = scale;
			}
		}
		arg = spawnArgs.MatchPrefix( "damage_scale ", arg );
	}
}

/*
=====================
idActor::GetDamageForLocation
=====================
*/
int idActor::GetDamageForLocation( int damage, int location )
{
	if( ( location < 0 ) || ( location >= damageScale.Num() ) )
	{
		return damage;
	}

	return ( int )ceil( damage * damageScale[ location ] );
}

/*
=====================
idActor::GetDamageGroup
=====================
*/
const char* idActor::GetDamageGroup( int location )
{
	if( ( location < 0 ) || ( location >= damageGroups.Num() ) )
	{
		return "";
	}

	return damageGroups[ location ];
}


/***********************************************************************

	Events

***********************************************************************/

/*
=====================
idActor::Event_EnableEyeFocus
=====================
*/
void idActor::PlayFootStepSound()
{
	const char* sound = NULL;
	const idMaterial* material;

	if( !GetPhysics()->HasGroundContacts() )
	{
		return;
	}

	// start footstep sound based on material type (falls back through legacySurfType, then generic snd_footstep)
	material = GetPhysics()->GetContact( 0 ).material;
	if( material != NULL )
	{
		sound = gameLocal.GetSurfaceTypeString( spawnArgs, "snd_footstep_", material->GetSurfaceType(), true );
	}
	if( sound != NULL && *sound == '\0' )
	{
		sound = spawnArgs.GetString( "snd_footstep" );
	}
	if( sound != NULL && *sound != '\0' )
	{
		StartSoundShader( declManager->FindSound( sound ), SND_CHANNEL_BODY, 0, false, NULL );
	}
}

/*
=====================
idActor::Event_EnableEyeFocus
=====================
*/
void idActor::Event_EnableEyeFocus()
{
	allowEyeFocus = true;
	blink_time = gameLocal.time + blink_min + gameLocal.random.RandomFloat() * ( blink_max - blink_min );
}

/*
=====================
idActor::Event_DisableEyeFocus
=====================
*/
void idActor::Event_DisableEyeFocus()
{
	allowEyeFocus = false;

	idEntity* headEnt = head.GetEntity();
	if( headEnt )
	{
		headEnt->GetAnimator()->Clear( ANIMCHANNEL_EYELIDS, gameLocal.time, FRAME2MS( 2 ) );
	}
	else
	{
		animator.Clear( ANIMCHANNEL_EYELIDS, gameLocal.time, FRAME2MS( 2 ) );
	}
}

/*
===============
idActor::Event_Footstep
===============
*/
void idActor::Event_Footstep()
{
	PlayFootStepSound();
}

/*
=====================
idActor::Event_EnableWalkIK
=====================
*/
void idActor::Event_EnableWalkIK()
{
	walkIK.EnableAll();
}

/*
=====================
idActor::Event_DisableWalkIK
=====================
*/
void idActor::Event_DisableWalkIK()
{
	walkIK.DisableAll();
}

/*
=====================
idActor::Event_EnableLegIK
=====================
*/
void idActor::Event_EnableLegIK( int num )
{
	walkIK.EnableLeg( num );
}

/*
=====================
idActor::Event_DisableLegIK
=====================
*/
void idActor::Event_DisableLegIK( int num )
{
	walkIK.DisableLeg( num );
}

/*
=====================
idActor::Event_PreventPain
=====================
*/
void idActor::Event_PreventPain( float duration )
{
	painTime = gameLocal.time + SEC2MS( duration );
}

/*
===============
idActor::Event_DisablePain
===============
*/
void idActor::Event_DisablePain()
{
	allowPain = false;
}

/*
===============
idActor::Event_EnablePain
===============
*/
void idActor::Event_EnablePain()
{
	allowPain = true;
}

/*
=====================
idActor::Event_GetPainAnim
=====================
*/
void idActor::Event_GetPainAnim()
{
	if( !painAnim.Length() )
	{
		idThread::ReturnString( "pain" );
	}
	else
	{
		idThread::ReturnString( painAnim );
	}
}

/*
=====================
idActor::Event_SetAnimPrefix
=====================
*/
void idActor::Event_SetAnimPrefix( const char* prefix )
{
	animPrefix = prefix;
}

/*
===============
idActor::Event_StopAnim
===============
*/
void idActor::Event_StopAnim( int channel, int frames )
{
	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			headAnim.StopAnim( frames );
			break;

		case ANIMCHANNEL_TORSO :
			torsoAnim.StopAnim( frames );
			break;

		case ANIMCHANNEL_LEGS :
			legsAnim.StopAnim( frames );
			break;

		default:
			gameLocal.Error( "Unknown anim group" );
			break;
	}
}

/*
===============
idActor::Event_PlayAnim
===============
*/
void idActor::Event_PlayAnim( int channel, const char* animname )
{
	animFlags_t	flags;
	idEntity* headEnt;
	int	anim;

	anim = GetAnim( channel, animname );
	if( !anim )
	{
		if( ( channel == ANIMCHANNEL_HEAD ) && head.GetEntity() )
		{
			gameLocal.DPrintf( "missing '%s' animation on '%s' (%s)\n", animname, name.c_str(), spawnArgs.GetString( "def_head", "" ) );
		}
		else
		{
			gameLocal.DPrintf( "missing '%s' animation on '%s' (%s)\n", animname, name.c_str(), GetEntityDefName() );
		}
		idThread::ReturnInt( 0 );
		return;
	}

	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			headEnt = head.GetEntity();
			if( headEnt )
			{
				headAnim.idleAnim = false;
				headAnim.PlayAnim( anim );
				flags = headAnim.GetAnimFlags();
				if( !flags.prevent_idle_override )
				{
					if( torsoAnim.IsIdle() )
					{
						torsoAnim.animBlendFrames = headAnim.lastAnimBlendFrames;
						SyncAnimChannels( ANIMCHANNEL_TORSO, ANIMCHANNEL_HEAD, headAnim.lastAnimBlendFrames );
						if( legsAnim.IsIdle() )
						{
							legsAnim.animBlendFrames = headAnim.lastAnimBlendFrames;
							SyncAnimChannels( ANIMCHANNEL_LEGS, ANIMCHANNEL_HEAD, headAnim.lastAnimBlendFrames );
						}
					}
				}
			}
			break;

		case ANIMCHANNEL_TORSO :
			torsoAnim.idleAnim = false;
			torsoAnim.PlayAnim( anim );
			flags = torsoAnim.GetAnimFlags();
			if( !flags.prevent_idle_override )
			{
				if( headAnim.IsIdle() )
				{
					headAnim.animBlendFrames = torsoAnim.lastAnimBlendFrames;
					SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_TORSO, torsoAnim.lastAnimBlendFrames );
				}
				if( legsAnim.IsIdle() )
				{
					legsAnim.animBlendFrames = torsoAnim.lastAnimBlendFrames;
					SyncAnimChannels( ANIMCHANNEL_LEGS, ANIMCHANNEL_TORSO, torsoAnim.lastAnimBlendFrames );
				}
			}
			break;

		case ANIMCHANNEL_LEGS :
			legsAnim.idleAnim = false;
			legsAnim.PlayAnim( anim );
			flags = legsAnim.GetAnimFlags();
			if( !flags.prevent_idle_override )
			{
				if( torsoAnim.IsIdle() )
				{
					torsoAnim.animBlendFrames = legsAnim.lastAnimBlendFrames;
					SyncAnimChannels( ANIMCHANNEL_TORSO, ANIMCHANNEL_LEGS, legsAnim.lastAnimBlendFrames );
					if( headAnim.IsIdle() )
					{
						headAnim.animBlendFrames = legsAnim.lastAnimBlendFrames;
						SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_LEGS, legsAnim.lastAnimBlendFrames );
					}
				}
			}
			break;

		default :
			gameLocal.Error( "Unknown anim group" );
			break;
	}
	idThread::ReturnInt( 1 );
}

/*
===============
idActor::Event_PlayCycle
===============
*/
void idActor::Event_PlayCycle( int channel, const char* animname )
{
	animFlags_t	flags;
	int			anim;

	anim = GetAnim( channel, animname );
	if( !anim )
	{
		if( ( channel == ANIMCHANNEL_HEAD ) && head.GetEntity() )
		{
			gameLocal.DPrintf( "missing '%s' animation on '%s' (%s)\n", animname, name.c_str(), spawnArgs.GetString( "def_head", "" ) );
		}
		else
		{
			gameLocal.DPrintf( "missing '%s' animation on '%s' (%s)\n", animname, name.c_str(), GetEntityDefName() );
		}
		idThread::ReturnInt( false );
		return;
	}

	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			headAnim.idleAnim = false;
			headAnim.CycleAnim( anim );
			flags = headAnim.GetAnimFlags();
			if( !flags.prevent_idle_override )
			{
				if( torsoAnim.IsIdle() && legsAnim.IsIdle() )
				{
					torsoAnim.animBlendFrames = headAnim.lastAnimBlendFrames;
					SyncAnimChannels( ANIMCHANNEL_TORSO, ANIMCHANNEL_HEAD, headAnim.lastAnimBlendFrames );
					legsAnim.animBlendFrames = headAnim.lastAnimBlendFrames;
					SyncAnimChannels( ANIMCHANNEL_LEGS, ANIMCHANNEL_HEAD, headAnim.lastAnimBlendFrames );
				}
			}
			break;

		case ANIMCHANNEL_TORSO :
			torsoAnim.idleAnim = false;
			torsoAnim.CycleAnim( anim );
			flags = torsoAnim.GetAnimFlags();
			if( !flags.prevent_idle_override )
			{
				if( headAnim.IsIdle() )
				{
					headAnim.animBlendFrames = torsoAnim.lastAnimBlendFrames;
					SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_TORSO, torsoAnim.lastAnimBlendFrames );
				}
				if( legsAnim.IsIdle() )
				{
					legsAnim.animBlendFrames = torsoAnim.lastAnimBlendFrames;
					SyncAnimChannels( ANIMCHANNEL_LEGS, ANIMCHANNEL_TORSO, torsoAnim.lastAnimBlendFrames );
				}
			}
			break;

		case ANIMCHANNEL_LEGS :
			legsAnim.idleAnim = false;
			legsAnim.CycleAnim( anim );
			flags = legsAnim.GetAnimFlags();
			if( !flags.prevent_idle_override )
			{
				if( torsoAnim.IsIdle() )
				{
					torsoAnim.animBlendFrames = legsAnim.lastAnimBlendFrames;
					SyncAnimChannels( ANIMCHANNEL_TORSO, ANIMCHANNEL_LEGS, legsAnim.lastAnimBlendFrames );
					if( headAnim.IsIdle() )
					{
						headAnim.animBlendFrames = legsAnim.lastAnimBlendFrames;
						SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_LEGS, legsAnim.lastAnimBlendFrames );
					}
				}
			}
			break;

		default:
			gameLocal.Error( "Unknown anim group" );
	}

	idThread::ReturnInt( true );
}

/*
===============
idActor::Event_IdleAnim
===============
*/
void idActor::Event_IdleAnim( int channel, const char* animname )
{
	int anim;

	anim = GetAnim( channel, animname );
	if( !anim )
	{
		if( ( channel == ANIMCHANNEL_HEAD ) && head.GetEntity() )
		{
			gameLocal.DPrintf( "missing '%s' animation on '%s' (%s)\n", animname, name.c_str(), spawnArgs.GetString( "def_head", "" ) );
		}
		else
		{
			gameLocal.DPrintf( "missing '%s' animation on '%s' (%s)\n", animname, name.c_str(), GetEntityDefName() );
		}

		switch( channel )
		{
			case ANIMCHANNEL_HEAD :
				headAnim.BecomeIdle();
				break;

			case ANIMCHANNEL_TORSO :
				torsoAnim.BecomeIdle();
				break;

			case ANIMCHANNEL_LEGS :
				legsAnim.BecomeIdle();
				break;

			default:
				gameLocal.Error( "Unknown anim group" );
		}

		idThread::ReturnInt( false );
		return;
	}

	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			headAnim.BecomeIdle();
			if( torsoAnim.GetAnimFlags().prevent_idle_override )
			{
				// don't sync to torso body if it doesn't override idle anims
				headAnim.CycleAnim( anim );
			}
			else if( torsoAnim.IsIdle() && legsAnim.IsIdle() )
			{
				// everything is idle, so play the anim on the head and copy it to the torso and legs
				headAnim.CycleAnim( anim );
				torsoAnim.animBlendFrames = headAnim.lastAnimBlendFrames;
				SyncAnimChannels( ANIMCHANNEL_TORSO, ANIMCHANNEL_HEAD, headAnim.lastAnimBlendFrames );
				legsAnim.animBlendFrames = headAnim.lastAnimBlendFrames;
				SyncAnimChannels( ANIMCHANNEL_LEGS, ANIMCHANNEL_HEAD, headAnim.lastAnimBlendFrames );
			}
			else if( torsoAnim.IsIdle() )
			{
				// sync the head and torso to the legs
				SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_LEGS, headAnim.animBlendFrames );
				torsoAnim.animBlendFrames = headAnim.lastAnimBlendFrames;
				SyncAnimChannels( ANIMCHANNEL_TORSO, ANIMCHANNEL_LEGS, torsoAnim.animBlendFrames );
			}
			else
			{
				// sync the head to the torso
				SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_TORSO, headAnim.animBlendFrames );
			}
			break;

		case ANIMCHANNEL_TORSO :
			torsoAnim.BecomeIdle();
			if( legsAnim.GetAnimFlags().prevent_idle_override )
			{
				// don't sync to legs if legs anim doesn't override idle anims
				torsoAnim.CycleAnim( anim );
			}
			else if( legsAnim.IsIdle() )
			{
				// play the anim in both legs and torso
				torsoAnim.CycleAnim( anim );
				legsAnim.animBlendFrames = torsoAnim.lastAnimBlendFrames;
				SyncAnimChannels( ANIMCHANNEL_LEGS, ANIMCHANNEL_TORSO, torsoAnim.lastAnimBlendFrames );
			}
			else
			{
				// sync the anim to the legs
				SyncAnimChannels( ANIMCHANNEL_TORSO, ANIMCHANNEL_LEGS, torsoAnim.animBlendFrames );
			}

			if( headAnim.IsIdle() )
			{
				SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_TORSO, torsoAnim.lastAnimBlendFrames );
			}
			break;

		case ANIMCHANNEL_LEGS :
			legsAnim.BecomeIdle();
			if( torsoAnim.GetAnimFlags().prevent_idle_override )
			{
				// don't sync to torso if torso anim doesn't override idle anims
				legsAnim.CycleAnim( anim );
			}
			else if( torsoAnim.IsIdle() )
			{
				// play the anim in both legs and torso
				legsAnim.CycleAnim( anim );
				torsoAnim.animBlendFrames = legsAnim.lastAnimBlendFrames;
				SyncAnimChannels( ANIMCHANNEL_TORSO, ANIMCHANNEL_LEGS, legsAnim.lastAnimBlendFrames );
				if( headAnim.IsIdle() )
				{
					SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_LEGS, legsAnim.lastAnimBlendFrames );
				}
			}
			else
			{
				// sync the anim to the torso
				SyncAnimChannels( ANIMCHANNEL_LEGS, ANIMCHANNEL_TORSO, legsAnim.animBlendFrames );
			}
			break;

		default:
			gameLocal.Error( "Unknown anim group" );
	}

	idThread::ReturnInt( true );
}

/*
================
idActor::Event_SetSyncedAnimWeight
================
*/
void idActor::Event_SetSyncedAnimWeight( int channel, int anim, float weight )
{
	idEntity* headEnt;

	headEnt = head.GetEntity();
	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			if( headEnt )
			{
				animator.CurrentAnim( ANIMCHANNEL_ALL )->SetSyncedAnimWeight( anim, weight );
			}
			else
			{
				animator.CurrentAnim( ANIMCHANNEL_HEAD )->SetSyncedAnimWeight( anim, weight );
			}
			if( torsoAnim.IsIdle() )
			{
				animator.CurrentAnim( ANIMCHANNEL_TORSO )->SetSyncedAnimWeight( anim, weight );
				if( legsAnim.IsIdle() )
				{
					animator.CurrentAnim( ANIMCHANNEL_LEGS )->SetSyncedAnimWeight( anim, weight );
				}
			}
			break;

		case ANIMCHANNEL_TORSO :
			animator.CurrentAnim( ANIMCHANNEL_TORSO )->SetSyncedAnimWeight( anim, weight );
			if( legsAnim.IsIdle() )
			{
				animator.CurrentAnim( ANIMCHANNEL_LEGS )->SetSyncedAnimWeight( anim, weight );
			}
			if( headEnt && headAnim.IsIdle() )
			{
				animator.CurrentAnim( ANIMCHANNEL_ALL )->SetSyncedAnimWeight( anim, weight );
			}
			break;

		case ANIMCHANNEL_LEGS :
			animator.CurrentAnim( ANIMCHANNEL_LEGS )->SetSyncedAnimWeight( anim, weight );
			if( torsoAnim.IsIdle() )
			{
				animator.CurrentAnim( ANIMCHANNEL_TORSO )->SetSyncedAnimWeight( anim, weight );
				if( headEnt && headAnim.IsIdle() )
				{
					animator.CurrentAnim( ANIMCHANNEL_ALL )->SetSyncedAnimWeight( anim, weight );
				}
			}
			break;

		default:
			gameLocal.Error( "Unknown anim group" );
	}
	animator.ForceUpdate();
}

/*
===============
idActor::Event_OverrideAnim
===============
*/
void idActor::Event_OverrideAnim( int channel )
{
	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			headAnim.Disable();
			if( !torsoAnim.IsIdle() )
			{
				SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_TORSO, torsoAnim.lastAnimBlendFrames );
			}
			else
			{
				SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_LEGS, legsAnim.lastAnimBlendFrames );
			}
			break;

		case ANIMCHANNEL_TORSO :
			torsoAnim.Disable();
			SyncAnimChannels( ANIMCHANNEL_TORSO, ANIMCHANNEL_LEGS, legsAnim.lastAnimBlendFrames );
			if( headAnim.IsIdle() )
			{
				SyncAnimChannels( ANIMCHANNEL_HEAD, ANIMCHANNEL_TORSO, torsoAnim.lastAnimBlendFrames );
			}
			break;

		case ANIMCHANNEL_LEGS :
			legsAnim.Disable();
			SyncAnimChannels( ANIMCHANNEL_LEGS, ANIMCHANNEL_TORSO, torsoAnim.lastAnimBlendFrames );
			break;

		default:
			gameLocal.Error( "Unknown anim group" );
			break;
	}
}

/*
===============
idActor::Event_EnableAnim
===============
*/
void idActor::Event_EnableAnim( int channel, int blendFrames )
{
	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			headAnim.Enable( blendFrames );
			break;

		case ANIMCHANNEL_TORSO :
			torsoAnim.Enable( blendFrames );
			break;

		case ANIMCHANNEL_LEGS :
			legsAnim.Enable( blendFrames );
			break;

		default:
			gameLocal.Error( "Unknown anim group" );
			break;
	}
}

/*
===============
idActor::Event_SetBlendFrames
===============
*/
void idActor::Event_SetBlendFrames( int channel, int blendFrames )
{
	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			headAnim.animBlendFrames = blendFrames;
			headAnim.lastAnimBlendFrames = blendFrames;
			break;

		case ANIMCHANNEL_TORSO :
			torsoAnim.animBlendFrames = blendFrames;
			torsoAnim.lastAnimBlendFrames = blendFrames;
			break;

		case ANIMCHANNEL_LEGS :
			legsAnim.animBlendFrames = blendFrames;
			legsAnim.lastAnimBlendFrames = blendFrames;
			break;

		default:
			gameLocal.Error( "Unknown anim group" );
			break;
	}
}

/*
===============
idActor::Event_GetBlendFrames
===============
*/
void idActor::Event_GetBlendFrames( int channel )
{
	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			idThread::ReturnInt( headAnim.animBlendFrames );
			break;

		case ANIMCHANNEL_TORSO :
			idThread::ReturnInt( torsoAnim.animBlendFrames );
			break;

		case ANIMCHANNEL_LEGS :
			idThread::ReturnInt( legsAnim.animBlendFrames );
			break;

		default:
			gameLocal.Error( "Unknown anim group" );
			break;
	}
}

/*
===============
idActor::Event_AnimState
===============
*/
void idActor::Event_AnimState( int channel, const char* statename, int blendFrames )
{
	SetAnimState( channel, statename, blendFrames );
}

/*
===============
idActor::Event_GetAnimState
===============
*/
void idActor::Event_GetAnimState( int channel )
{
	const char* state;

	state = GetAnimState( channel );
	idThread::ReturnString( state );
}

/*
===============
idActor::Event_InAnimState
===============
*/
void idActor::Event_InAnimState( int channel, const char* statename )
{
	bool instate;

	instate = InAnimState( channel, statename );
	idThread::ReturnInt( instate );
}

/*
===============
idActor::Event_FinishAction
===============
*/
void idActor::Event_FinishAction( const char* actionname )
{
	if( waitState == actionname )
	{
		SetWaitState( "" );
	}
}

/*
===============
idActor::Event_AnimDone
===============
*/
void idActor::Event_AnimDone( int channel, int blendFrames )
{
	bool result;

	switch( channel )
	{
		case ANIMCHANNEL_HEAD :
			result = headAnim.AnimDone( blendFrames );
			idThread::ReturnInt( result );
			break;

		case ANIMCHANNEL_TORSO :
			result = torsoAnim.AnimDone( blendFrames );
			idThread::ReturnInt( result );
			break;

		case ANIMCHANNEL_LEGS :
			result = legsAnim.AnimDone( blendFrames );
			idThread::ReturnInt( result );
			break;

		default:
			gameLocal.Error( "Unknown anim group" );
	}
}

/*
================
idActor::Event_HasAnim
================
*/
void idActor::Event_HasAnim( int channel, const char* animname )
{
	if( GetAnim( channel, animname ) != 0 )
	{
		idThread::ReturnFloat( 1.0f );
	}
	else
	{
		idThread::ReturnFloat( 0.0f );
	}
}

/*
================
idActor::Event_CheckAnim
================
*/
void idActor::Event_CheckAnim( int channel, const char* animname )
{
	if( !GetAnim( channel, animname ) )
	{
		if( animPrefix.Length() )
		{
			gameLocal.Error( "Can't find anim '%s_%s' for '%s'", animPrefix.c_str(), animname, name.c_str() );
		}
		else
		{
			gameLocal.Error( "Can't find anim '%s' for '%s'", animname, name.c_str() );
		}
	}
}

/*
================
idActor::Event_ChooseAnim
================
*/
void idActor::Event_ChooseAnim( int channel, const char* animname )
{
	int anim;

	anim = GetAnim( channel, animname );
	if( anim )
	{
		if( channel == ANIMCHANNEL_HEAD )
		{
			if( head.GetEntity() )
			{
				idThread::ReturnString( head.GetEntity()->GetAnimator()->AnimFullName( anim ) );
				return;
			}
		}
		else
		{
			idThread::ReturnString( animator.AnimFullName( anim ) );
			return;
		}
	}

	idThread::ReturnString( "" );
}

/*
================
idActor::Event_AnimLength
================
*/
void idActor::Event_AnimLength( int channel, const char* animname )
{
	int anim;

	anim = GetAnim( channel, animname );
	if( anim )
	{
		if( channel == ANIMCHANNEL_HEAD )
		{
			if( head.GetEntity() )
			{
				idThread::ReturnFloat( MS2SEC( head.GetEntity()->GetAnimator()->AnimLength( anim ) ) );
				return;
			}
		}
		else
		{
			idThread::ReturnFloat( MS2SEC( animator.AnimLength( anim ) ) );
			return;
		}
	}

	idThread::ReturnFloat( 0.0f );
}

/*
================
idActor::Event_AnimDistance
================
*/
void idActor::Event_AnimDistance( int channel, const char* animname )
{
	int anim;

	anim = GetAnim( channel, animname );
	if( anim )
	{
		if( channel == ANIMCHANNEL_HEAD )
		{
			if( head.GetEntity() )
			{
				idThread::ReturnFloat( head.GetEntity()->GetAnimator()->TotalMovementDelta( anim ).Length() );
				return;
			}
		}
		else
		{
			idThread::ReturnFloat( animator.TotalMovementDelta( anim ).Length() );
			return;
		}
	}

	idThread::ReturnFloat( 0.0f );
}

/*
================
idActor::Event_HasEnemies
================
*/
void idActor::Event_HasEnemies()
{
	bool hasEnemy;

	hasEnemy = HasEnemies();
	idThread::ReturnInt( hasEnemy );
}

/*
================
idActor::Event_NextEnemy
================
*/
void idActor::Event_NextEnemy( idEntity* ent )
{
	idActor* actor;

	if( !ent || ( ent == this ) )
	{
		actor = enemyList.Next();
	}
	else
	{
		if( !ent->IsType( idActor::Type ) )
		{
			gameLocal.Error( "'%s' cannot be an enemy", ent->name.c_str() );
		}

		actor = static_cast<idActor*>( ent );
		if( actor->enemyNode.ListHead() != &enemyList )
		{
			gameLocal.Error( "'%s' is not in '%s' enemy list", actor->name.c_str(), name.c_str() );
		}
	}

	for( ; actor != NULL; actor = actor->enemyNode.Next() )
	{
		if( !actor->fl.hidden )
		{
			idThread::ReturnEntity( actor );
			return;
		}
	}

	idThread::ReturnEntity( NULL );
}

/*
================
idActor::Event_ClosestEnemyToPoint
================
*/
void idActor::Event_ClosestEnemyToPoint( const idVec3& pos )
{
	idActor* bestEnt = ClosestEnemyToPoint( pos );
	idThread::ReturnEntity( bestEnt );
}

/*
================
idActor::Event_StopSound
================
*/
void idActor::Event_StopSound( int channel, int netSync )
{
	if( channel == SND_CHANNEL_VOICE )
	{
		idEntity* headEnt = head.GetEntity();
		if( headEnt )
		{
			headEnt->StopSound( channel, ( netSync != 0 ) );
		}
	}
	StopSound( channel, ( netSync != 0 ) );
}

/*
=====================
idActor::Event_SetNextState
=====================
*/
void idActor::Event_SetNextState( const char* name )
{
	idealState = GetScriptFunction( name );
	if( idealState == state )
	{
		state = NULL;
	}
}

/*
=====================
idActor::Event_SetState
=====================
*/
void idActor::Event_SetState( const char* name )
{
	idealState = GetScriptFunction( name );
	if( idealState == state )
	{
		state = NULL;
	}
	scriptThread->DoneProcessing();
}

/*
=====================
idActor::Event_GetState
=====================
*/
void idActor::Event_GetState()
{
	if( state )
	{
		idThread::ReturnString( state->Name() );
	}
	else
	{
		idThread::ReturnString( "" );
	}
}

/*
=====================
idActor::Event_GetHead
=====================
*/
void idActor::Event_GetHead()
{
	idThread::ReturnEntity( head.GetEntity() );
}

/*
================
idActor::Event_SetDamageGroupScale
================
*/
void idActor::Event_SetDamageGroupScale( const char* groupName, float scale )
{

	for( int i = 0; i < damageScale.Num(); i++ )
	{
		if( damageGroups[ i ] == groupName )
		{
			damageScale[ i ] = scale;
		}
	}
}

/*
================
idActor::Event_SetDamageGroupScaleAll
================
*/
void idActor::Event_SetDamageGroupScaleAll( float scale )
{

	for( int i = 0; i < damageScale.Num(); i++ )
	{
		damageScale[ i ] = scale;
	}
}

void idActor::Event_GetDamageGroupScale( const char* groupName )
{

	for( int i = 0; i < damageScale.Num(); i++ )
	{
		if( damageGroups[ i ] == groupName )
		{
			idThread::ReturnFloat( damageScale[i] );
			return;
		}
	}

	idThread::ReturnFloat( 0 );
}

void idActor::Event_SetDamageCap( float _damageCap )
{
	damageCap = _damageCap;
}

void idActor::Event_SetWaitState( const char* waitState )
{
	SetWaitState( waitState );
}

void idActor::Event_GetWaitState()
{
	if( WaitState() )
	{
		idThread::ReturnString( WaitState() );
	}
	else
	{
		idThread::ReturnString( "" );
	}
}
