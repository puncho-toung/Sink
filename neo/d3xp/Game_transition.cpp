#include "precompiled.h"
#pragma hdrstop
#include "Game_local.h"
#include <float.h>
#if defined( USE_SOUND_MIXER )
#include "../tools/imgui/soundeditor/SoundEditor.h"	//puncho - DLE2f (R-DLE-4): the transition's forced close
#endif

int idGameLocal::GetPlayerOrigins( idVec3* origins, int maxOrigins ) const
{
	int count = 0;
	for( int i = 0; i < MAX_CLIENTS && count < maxOrigins; i++ )
	{
		if( entities[i] != NULL && entities[i]->IsType( idPlayer::Type ) )
		{
			origins[count++] = entities[i]->GetPhysics()->GetOrigin();
		}
	}
	return count;
}

static idCVar g_transitionLandmarks( "g_transitionLandmarks", "0", CVAR_NOCHEAT | CVAR_GAME | CVAR_BOOL, "preserve landmark-relative party placement" );
static idCVar g_transitionCarry( "g_transitionCarry", "0", CVAR_NOCHEAT | CVAR_GAME | CVAR_BOOL, "carry eligible entities in transition volumes" );
static idCVar g_showTransition( "g_showTransition", "0", CVAR_GAME | CVAR_BOOL, "draw transition landmarks" );
static const int MAX_TRANSITION_CARRY = 64;
static const int MAX_TRANSITION_RECORD_BYTES = 168;	//puncho - P2b.1.2: a carried MREC v3 created entry (WorldStore.h)
compile_time_assert( MAX_TRANSITION_RECORD_BYTES == MAX_WORLD_CREATED_CARRY_BYTES );
compile_time_assert( MAX_TRANSITION_CARRY == MAX_TRANSITION_CARRY_RECORDS );	//puncho - P2b.1.2 (review)

struct transitionPlayer_t
{
	lobbyUserID_t user;
	idVec3 offset, velocity, expected, actual;
	idAngles angles;
	idBounds bounds;
	idMat3 axis;
	idDict info;
	bool valid, placed, selected, crouched, spectating, wantSpectate;
};
struct transitionCarry_t
{
	byte bytes[MAX_TRANSITION_RECORD_BYTES];
	int length, entity, master, joint, body;
	bool orientated, applied;
	idEntityPtr<idEntity> spawned;
};
struct partyTransition_t
{
	mapTransition_t request;
	transitionPlayer_t players[MAX_CLIENTS];
	transitionCarry_t carry[MAX_TRANSITION_CARRY];
	int count, fallback, rotationIgnored;
	int arrivalStart;	// Sys_Milliseconds of the first placement on the arrival map, 0 before it
	bool pending, active, relative, carryApplied;
};
static partyTransition_t partyTransition;
//puncho - transitions (stage 3 review): CommitMapTransition's carry scratch (14 bytes a slot: 448 KB at 15 entity bits), off the 1 MB Game/Draw stack; only
// the game thread commits. rootOf is each entity's candidate root (-1 if none), found once instead of once per group
static struct
{
	idEntity*	touching[MAX_GENTITIES];
	int			rootOf[MAX_GENTITIES];
	bool		roots[MAX_GENTITIES];
	bool		accepted[MAX_GENTITIES];
} transitionCarryScratch;
#if !defined( ID_RETAIL )	//puncho - dev guard (P2b.1.1a): testPartyPlacement's fixture placement is test scaffolding
static bool transitionTestPlacementPending;
static bool transitionTestFarPeer;

bool QueueTransitionTestParty( const mapTransition_t& request, bool farPeer )
{
	if( !gameLocal.BeginMapTransition( request ) )
	{
		return false;
	}
	transitionTestPlacementPending = true;
	transitionTestFarPeer = farPeer;
	return true;
}
#endif


static int TransitionPlayerIndex( int client )
{
	if( client < 0 || client >= MAX_CLIENTS )
	{
		return -1;
	}
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		if( partyTransition.players[i].valid &&
			( ( !common->IsMultiplayer() && i == client ) ||
			( gameLocal.lobbyUserIDs[client].IsValid() && partyTransition.players[i].user.CompareIgnoreLobbyType( gameLocal.lobbyUserIDs[client] ) ) ) )
		{
			return i;
		}
	}
	return -1;
}

//puncho start - transitions (stage 3 review): arrival ends once every departing roster slot is placed or dropped (its
// lobby user left the session). The last placement made the carry's final attempt, so a record that still cannot spawn
// is dropped rather than held pending; pending, it refused every later exit and save and made each respawn restore the
// departure inventory for the rest of the map
static bool TransitionPartyPlaced()
{
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		if( partyTransition.players[i].valid && !partyTransition.players[i].placed )
		{
			return false;
		}
	}
	return true;
}

static void EndTransitionArrival()
{
	int unapplied = 0;
	for( int i = 0; i < partyTransition.count; i++ )
	{
		unapplied += partyTransition.carry[i].applied ? 0 : 1;
	}
	if( unapplied > 0 )
	{
		gameLocal.Warning( "transition: %d carried records could not spawn; dropped", unapplied );
	}
	partyTransition.active = false;
	// The departure dictionaries are dead once arrival ends. Emptying them also keeps this file-static's idDicts from
	// freeing into idDict's global pools, another translation unit's statics, at exit
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		partyTransition.players[i].info.Clear();
	}
	gameLocal.Printf( "transition_arrived carry=%d fallback=%d rotation_ignored=%d\n", partyTransition.count, partyTransition.fallback, partyTransition.rotationIgnored );
}
//puncho end

void idGameLocal::ClearMapTransition()
{
	sessionCommand.Clear();
	worldStore.SetContinue( false );
	partyTransition.pending = partyTransition.active = false;
#if !defined( ID_RETAIL )
	transitionTestPlacementPending = false;
#endif
	for( int i = 0; i < partyTransition.count; i++ )
	{
		partyTransition.carry[i].spawned = NULL;
	}
	partyTransition.count = 0;
	partyTransition.carryApplied = false;
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		partyTransition.players[i].valid = false;
		partyTransition.players[i].info.Clear();
	}
}

bool idGameLocal::BeginMapTransition( const mapTransition_t& request )
{
	if( common->IsClient() || partyTransition.pending || partyTransition.active )
	{
		Warning( "transition refused: client or transition already pending" );
		return false;
	}
	idStr normalizedMap = request.nextMap;
	normalizedMap.BackSlashesToSlashes();
	normalizedMap.StripLeading( "maps/" );
	normalizedMap.StripFileExtension();
	//puncho - transitions (stage 3 review): the 63-character and ':' limits serve the co-op wire name (64 bytes) and the
	// world records; with no transition feature on, target_endlevel keeps the stock acceptance of any map name
	const bool transitionFeatures = g_transitionLandmarks.GetBool() || g_transitionCarry.GetBool() || worldStore.IsActive() || ( common->IsMultiplayer() && cvarSystem->GetCVarBool( "net_coopTransitions" ) );
	if( normalizedMap.IsEmpty() || ( transitionFeatures && ( normalizedMap.Length() > 63 || normalizedMap.Find( ':' ) >= 0 ) ) || normalizedMap.Find( '"' ) >= 0 || normalizedMap.Find( '\n' ) >= 0 || normalizedMap.Find( ';' ) >= 0 || normalizedMap.Find( ".." ) >= 0 || normalizedMap[0] == '/' )
	{
		Warning( "transition refused: invalid map name" );
		return false;
	}
	//puncho - transitions (stage 3 review): the acting game-state lobby, as ProcessGameReturn and the transition hold use,
	// so the game never commits a crossing that common then decides differently about
	if( common->IsMultiplayer() && session->GetActingGameStateLobbyBase().HasActivePeers() && ( !cvarSystem->GetCVarBool( "net_coopTransitions" ) || !( session->GetGameLobbyBase().GetMatchParms().matchFlags & MATCH_REQUIRE_PARTY_LOBBY ) ) )
	{
		Warning( "transition refused: net_coopTransitions is disabled" );
		return false;
	}
	partyTransition.request = request;
	partyTransition.request.nextMap = normalizedMap;
	partyTransition.pending = true;
	return true;
}

bool idGameLocal::TransitionPartyReady( const char* landmark ) const
{
	const transitionVolume_t* volume = mapLandmarks.FindTransitionVolume( landmark );
	if( volume == NULL )
	{
		Warning( "wait_party: no volume for landmark '%s'", landmark );
		return false;
	}
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		if( entities[i] != NULL && entities[i]->IsType( idPlayer::Type ) && entities[i]->health > 0 && !volume->bounds.ContainsPoint( entities[i]->GetPhysics()->GetOrigin() ) )
		{
			static int nextNotice = 0;
			if( Sys_Milliseconds() >= nextNotice )
			{
				nextNotice = Sys_Milliseconds() + 1000;
				char notice[160];
				idStr::snPrintf( notice, sizeof( notice ), "%s is outside %s", entities[i]->name.c_str(), landmark );
				Printf( "wait_party: %s\n", notice );
				if( common->IsMultiplayer() )
				{
					gameLocal.mpGame.ProcessChatMessage( -1, false, "Waiting for party", notice, NULL );
				}
				else if( gameLocal.GetLocalPlayer() != NULL )
				{
					gameLocal.GetLocalPlayer()->ShowTip( "Waiting for party", notice, true );
				}
			}
			return false;
		}
	}
	return true;
}

static idEntity* TransitionBindRoot( idEntity* ent )
{
	for( int depth = 0; ent != NULL && depth < MAX_GENTITIES; depth++ )
	{
		if( ent->GetBindMaster() == NULL )
		{
			return ent;
		}
		ent = ent->GetBindMaster();
	}
	return NULL;
}

void idGameLocal::CarryTransitionSounds()
{
	if( cvarSystem->GetCVarBool( "s_transitionCarry" ) )
	{
		if( common->GetLevelKeep() < 1 )
		{
			Warning( "transition sound disabled: requires com_levelKeep >= 1" );
		}
		else
		{
			for( int i = 0; i < num_entities; i++ )
			{
				if( entities[i] != NULL && entities[i]->IsType( idSound::Type ) )
				{
					static_cast<idSound*>( entities[i] )->CarryTransitionSound();
				}
			}
		}
	}
}

void idGameLocal::CommitMapTransition()
{
	if( g_showTransition.GetBool() )
	{
		for( int i = 0; i < mapLandmarks.NumLandmarks(); i++ )
		{
			const landmark_t& lm = mapLandmarks.GetLandmark( i );
			gameRenderWorld->DebugBounds( colorCyan, idBounds( idVec3( -8, -8, -8 ), idVec3( 8, 8, 8 ) ), lm.origin );
			gameRenderWorld->DebugSphere( colorCyan, idSphere( lm.origin, lm.radius ) );
		}
	}
	if( g_showTransition.GetBool() && mapFile != NULL )
	{
		//puncho - c15b (P2b.1.10j): the landings ReadMapData classed at the load
		for( int i = 0; i < mapLandmarks.NumLandings(); i++ )
		{
			gameRenderWorld->DebugBounds( colorGreen, idBounds( idVec3( -8, -8, 0 ), idVec3( 8, 8, 16 ) ), mapLandmarks.Landing( i ).origin );
		}
	}
	//puncho start - transitions (stage 3 review): a departing peer that never comes back must not hold arrival open. Each
	// host tic on the arrival map drops slots whose lobby user has left (the acting lobby common's hold uses), and a party
	// not placed within twice net_transitionArriveMs of the first placement is released
	if( partyTransition.active && common->IsMultiplayer() && !common->IsClient() && !common->IsTransitionDraining() )
	{
		idLobbyBase& lobby = session->GetActingGameStateLobbyBase();
		for( int i = 0; i < MAX_CLIENTS; i++ )
		{
			transitionPlayer_t& record = partyTransition.players[i];
			if( record.valid && !record.placed && !lobby.IsLobbyUserValid( record.user ) )
			{
				Printf( "transition_player_left slot=%d\n", i );
				record.valid = false;
				record.info.Clear();
			}
		}
		const int timeout = 2 * cvarSystem->GetCVarInteger( "net_transitionArriveMs" );
		const bool timedOut = partyTransition.arrivalStart != 0 && Sys_Milliseconds() - partyTransition.arrivalStart >= timeout;
		if( timedOut )
		{
			Warning( "transition: party not placed within %d ms; arrival released", timeout );
		}
		if( timedOut || TransitionPartyPlaced() )
		{
			ApplyTransitionCarry();
			EndTransitionArrival();
		}
	}
	//puncho end
	if( !partyTransition.pending || common->IsClient() )
	{
		return;
	}
#if defined( USE_SOUND_MIXER )
	//puncho - DLE2f (R-DLE-4): the forced close sits here, not in RunFrame: partyTransition is file-static to this
	// translation unit, and IsMapTransitionActive() is also true during the arrival, so only the pending test at
	// the capture boundary sees the departure; RunFrame calls this on every game tic, so a departure raised on any
	// tic of a frame is closed (draft discarded, mode 2 and the sound bit cleared, noclip restored) before capture
	if( ImGuiTools::SoundEditor::Instance().IsSessionOpen() )
	{
		SoundEditorCloseSession( true );
	}
#endif
	const uint64 carryStart = Sys_Microseconds();
	partyTransition.pending = false;
	partyTransition.active = true;
	partyTransition.count = partyTransition.fallback = partyTransition.rotationIgnored = 0;
	partyTransition.arrivalStart = 0;
	partyTransition.carryApplied = false;
	const landmark_t* depart = mapLandmarks.FindLandmark( partyTransition.request.departLandmark );
#if !defined( ID_RETAIL )
	if( transitionTestPlacementPending )
	{
		// Developer fixture setup shares the post-think capture boundary. Otherwise
		// remote client-authoritative physics can undo a console teleport before capture.
		transitionTestPlacementPending = false;
		int count = 0;
		for( int i = 0; depart != NULL && i < MAX_CLIENTS; i++ )
		{
			if( entities[i] == NULL || !entities[i]->IsType( idPlayer::Type ) )
			{
				continue;
			}
			idPlayer* player = static_cast<idPlayer*>( entities[i] );
			idVec3 origin = depart->origin + idVec3( -40.0f, count == 0 ? -48.0f : 48.0f, -35.5f );
			if( transitionTestFarPeer && count > 0 )
			{
				origin.x = 0.0f;
			}
			player->Teleport( origin, ang_zero, NULL );
			player->GetPhysics()->SetLinearVelocity( idVec3( 8.0f, 0.0f, 0.0f ) );
			count++;
		}
		Printf( "testPartyPlacement players=%d farPeer=%d\n", count, transitionTestFarPeer );
	}
#endif

	partyTransition.relative = g_transitionLandmarks.GetBool() && depart != NULL && !partyTransition.request.arrivalLandmark.IsEmpty();
	if( g_transitionLandmarks.GetBool() && !partyTransition.relative )
	{
		Warning( "transition: missing departure/arrival landmark; using ordinary spawn" );
	}
	if( depart != NULL && !depart->axis.Compare( mat3_identity ) )
	{
		partyTransition.rotationIgnored++;
		Warning( "transition: landmark rotation ignored (translation only)" );
	}
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		transitionPlayer_t& record = partyTransition.players[i];
		record.valid = entities[i] != NULL && entities[i]->IsType( idPlayer::Type );
		record.placed = record.selected = false;
		if( !record.valid )
		{
			record.info.Clear();
			continue;
		}
		idPlayer* player = static_cast<idPlayer*>( entities[i] );
		record.user = lobbyUserIDs[i];
		record.spectating = player->spectating;
		record.wantSpectate = player->wantSpectate;
		record.offset = player->GetPhysics()->GetOrigin() - ( depart != NULL ? depart->origin : vec3_origin );
		record.velocity = player->GetPhysics()->GetLinearVelocity();
		record.angles = player->viewAngles;
		record.bounds = player->GetPhysics()->GetBounds();
		record.axis = player->GetPhysics()->GetAxis();
		record.crouched = static_cast<idPhysics_Player*>( player->GetPlayerPhysics() )->IsCrouching();
		player->SavePersistantInfo();
		record.info = persistentPlayerInfo[i];
		// A spectator can have no equipped weapon (-1). The snapshot field is
		// unsigned; preserve the desired slot, or the empty slot, before holding tics.
		if( record.info.GetInt( "current_weapon", "0" ) < 0 )
		{
			record.info.SetInt( "current_weapon", idMath::ClampInt( 0, MAX_WEAPONS - 1, player->GetIdealWeapon() ) );
		}
		Printf( "transition_player_depart slot=%d offset=%.9g,%.9g,%.9g health=%d infoHash=%08x\n", i, record.offset.x, record.offset.y, record.offset.z, player->health, record.info.Checksum() );
	}
	const transitionVolume_t* volume = mapLandmarks.FindTransitionVolume( partyTransition.request.departLandmark );
	if( g_transitionCarry.GetBool() && partyTransition.relative && worldStore.IsActive() && volume != NULL && volume->carryAll )
	{
		// Transition-only fixed scratch. Bound teams are ranked as a unit; no frame allocation.
		idEntity** touching = transitionCarryScratch.touching;
		int* rootOf = transitionCarryScratch.rootOf;
		bool* roots = transitionCarryScratch.roots;
		bool* accepted = transitionCarryScratch.accepted;
		memset( roots, 0, sizeof( transitionCarryScratch.roots ) );
		memset( accepted, 0, sizeof( transitionCarryScratch.accepted ) );
		const int touchingCount = clip.EntitiesTouchingBounds( volume->bounds, -1, touching, MAX_GENTITIES );
		for( int i = 0; i < touchingCount; i++ )
		{
			idEntity* root = TransitionBindRoot( touching[i] );
			if( root != NULL && root->entityNumber >= MAX_CLIENTS && root->entityNumber < ENTITYNUM_WORLD && root->CanCrossTransition() && root->spawnArgs.GetBool( "transition", "1" ) && volume->bounds.ContainsPoint( root->GetPhysics()->GetOrigin() ) )
			{
				roots[root->entityNumber] = true;
			}
		}
		for( int i = MAX_CLIENTS; i < ENTITYNUM_WORLD; i++ )
		{
			idEntity* root = entities[i] != NULL ? TransitionBindRoot( entities[i] ) : NULL;
			rootOf[i] = root != NULL && roots[root->entityNumber] ? root->entityNumber : -1;
		}
		const int cap = idMath::ClampInt( 0, MAX_TRANSITION_CARRY, volume->cap );
		int acceptedCount = 0;
		for( ;; )
		{
			int best = -1;
			float distance = FLT_MAX;
			for( int i = MAX_CLIENTS; i < ENTITYNUM_WORLD; i++ )
			{
				if( roots[i] )
				{
					const float d = ( entities[i]->GetPhysics()->GetOrigin() - depart->origin ).LengthSqr();
					if( d < distance )
					{
						best = i; distance = d;
					}
				}
			}
			if( best < 0 )
			{
				break;
			}
			roots[best] = false;
			int group[MAX_TRANSITION_CARRY];
			int groupCount = 0;
			bool valid = true;
			for( int i = MAX_CLIENTS; i < ENTITYNUM_WORLD; i++ )
			{
				idEntity* ent = entities[i];
				if( ent == NULL || rootOf[i] != best )
				{
					continue;
				}
				if( !ent->CanCrossTransition() || !ent->spawnArgs.GetBool( "transition", "1" ) || groupCount >= MAX_TRANSITION_CARRY )
				{
					valid = false; break;
				}
				group[groupCount++] = i;
			}
			if( !valid )
			{
				continue;
			}
			if( acceptedCount + groupCount > cap )
			{
				Warning( "transition carry cap %d: whole team %d remains", cap, best );
				continue;
			}
			for( int i = 0; i < groupCount; i++ )
			{
				idFile_Memory bytes;
				//puncho - P2.4 (bug review 2026-10-28): sizing only; a rejected team keeps no created identity
				if( !worldStore.MeasureCreated( entities[group[i]], depart->origin, bytes ) || bytes.Length() > MAX_TRANSITION_RECORD_BYTES )
				{
					valid = false; break;
				}
			}
			if( !valid )
			{
				Warning( "transition carry: team %d has an unsupported or oversized record", best );
				continue;
			}
			for( int i = 0; i < groupCount; i++ )
			{
				accepted[group[i]] = true;
			}
			acceptedCount += groupCount;
		}
		for( int i = MAX_CLIENTS; i < ENTITYNUM_WORLD; i++ )
		{
			if( !accepted[i] )
			{
				continue;
			}
			idEntity* ent = entities[i];
			idFile_Memory bytes;
			if( !worldStore.WriteCreated( ent, depart->origin, bytes ) || bytes.Length() > MAX_TRANSITION_RECORD_BYTES )
			{
				continue;
			}
			transitionCarry_t& record = partyTransition.carry[partyTransition.count++];
			record.length = bytes.Length();
			memcpy( record.bytes, bytes.GetDataPtr(), record.length );
			record.entity = i;
			record.master = ent->GetBindMaster() != NULL ? ent->GetBindMaster()->entityNumber : -1;
			record.joint = ent->GetBindJoint();
			record.body = ent->GetBindBody();
			record.orientated = ent->fl.bindOrientated;
			record.applied = false;
			record.spawned = NULL;
			worldStore.MarkDeparted( ent );
		}
	}
	//puncho - transitions (stage 3 review): no CarryTransitionSounds here. Detaching at commit, before the map change was
	// accepted, left a refused change's speakers playing ownerless forever; the host now carries at MapShutdown, inside
	// the accepted load, as clients do
	worldStore.SetContinue( worldStore.IsActive() );
	worldStore.CommitCurrentMap();
	common->ReportTransitionMetric( TRANSITION_CARRY_US, Sys_Microseconds() - carryStart );
	sessionCommand = partyTransition.relative ? "transition " : "map ";
	sessionCommand += partyTransition.request.nextMap;
	int playerCount = 0;
	for( int i = 0; i < MAX_CLIENTS; i++ ) { playerCount += partyTransition.players[i].valid ? 1 : 0; }
	Printf( "transition_commit players=%d carry=%d map=%s\n", playerCount, partyTransition.count, partyTransition.request.nextMap.c_str() );
}

void idGameLocal::ApplyTransitionCarry()
{
	if( !partyTransition.active || partyTransition.carryApplied || common->IsClient() )
	{
		return;
	}
	const landmark_t* arrival = mapLandmarks.FindLandmark( partyTransition.request.arrivalLandmark );
	idVec3 origin;
	if( arrival != NULL )
	{
		origin = arrival->origin;
		if( !arrival->axis.Compare( mat3_identity ) )
		{
			partyTransition.rotationIgnored++;
			Warning( "transition: arrival rotation ignored" );
		}
	}
	else
	{
		// Player spawn selection supplies the fallback after the map's records apply.
		int player = -1;
		for( int i = 0; i < MAX_CLIENTS; i++ )
		{
			if( partyTransition.players[i].placed )
			{
				player = i; break;
			}
		}
		if( player < 0 )
		{
			return;
		}
		origin = partyTransition.players[player].actual;
		Warning( "transition: no arrival landmark; carry uses stock player spawn" );
	}
	bool allApplied = true;
	for( int i = 0; i < partyTransition.count; i++ )
	{
		transitionCarry_t& record = partyTransition.carry[i];
		if( record.applied )
		{
			continue;
		}
		idFile_Memory bytes( "transition-created", ( const char* )record.bytes, record.length );
		record.spawned = worldStore.SpawnCreated( bytes, mat3_identity, origin );
		record.applied = record.spawned.GetEntity() != NULL;
		allApplied &= record.applied;
		if( !record.applied )
		{
			Warning( "transition: carry %d could not spawn; record retained", i );
		}
	}
	for( int i = 0; i < partyTransition.count; i++ )
	{
		idEntity* ent = partyTransition.carry[i].spawned.GetEntity();
		if( ent == NULL || partyTransition.carry[i].master < 0 )
		{
			continue;
		}
		for( int j = 0; j < partyTransition.count; j++ )
		{
			idEntity* master = partyTransition.carry[j].spawned.GetEntity();
			if( master == NULL || partyTransition.carry[j].entity != partyTransition.carry[i].master )
			{
				continue;
			}
			if( partyTransition.carry[i].joint != INVALID_JOINT )
			{
				ent->BindToJoint( master, static_cast<jointHandle_t>( partyTransition.carry[i].joint ), partyTransition.carry[i].orientated );
			}
			else if( partyTransition.carry[i].body >= 0 )
			{
				ent->BindToBody( master, partyTransition.carry[i].body, partyTransition.carry[i].orientated );
			}
			else
			{
				ent->Bind( master, partyTransition.carry[i].orientated );
			}
			break;
		}
	}
	partyTransition.carryApplied = allApplied;
}

static bool TransitionPositionClear( const transitionPlayer_t& record, const idVec3& origin )
{
	if( gameRenderWorld->PointInArea( origin ) < 0 )
	{
		return false;
	}
	const idTraceModel traceModel( record.bounds );
	idClipModel model( traceModel );
	if( gameLocal.clip.ContentsModel( origin, &model, record.axis, MASK_PLAYERSOLID, 0, vec3_origin, mat3_identity ) )
	{
		return false;
	}
	idBounds bounds;
	bounds.FromTransformedBounds( record.bounds, origin, record.axis );
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		const transitionPlayer_t& other = partyTransition.players[i];
		if( !other.valid || !other.placed )
		{
			continue;
		}
		idBounds placed;
		placed.FromTransformedBounds( other.bounds, other.actual, other.axis );
		if( bounds.IntersectsBounds( placed ) )
		{
			return false;
		}
	}
	return true;
}

bool idGameLocal::SelectTransitionSpawn( idPlayer* player, idVec3& origin, idAngles& angles )
{
	const int index = TransitionPlayerIndex( player->entityNumber );
	//puncho - transitions (stage 3 review): a respawn on the departure map during the co-op drain is not an arrival
	if( !partyTransition.active || !partyTransition.relative || index < 0 || partyTransition.players[index].placed || common->IsTransitionDraining() )
	{
		return false;
	}
	transitionPlayer_t& record = partyTransition.players[index];
	const landmark_t* arrival = mapLandmarks.FindLandmark( partyTransition.request.arrivalLandmark );
	if( arrival == NULL )
	{
		Warning( "transition: arrival '%s' missing; ordinary spawn", partyTransition.request.arrivalLandmark.c_str() );
		return false;
	}
	origin = arrival->origin + record.offset;
	angles = record.angles;
	bool clear = record.offset.LengthSqr() <= arrival->radius * arrival->radius && TransitionPositionClear( record, origin );
	if( !clear && mapFile != NULL )
	{
		// Select by authored index, then ordinal without allocating or reordering map data.
		//puncho - c15b (P2b.1.10j): over the landings ReadMapData classed at the load, in map order, so ties go to the
		// lowest ordinal as the walk of the map file gave them
		int lastIndex = -1, lastOrdinal = -1;
		for( int pass = 0; pass < mapLandmarks.NumLandings(); pass++ )
		{
			int best = -1, bestIndex = INT_MAX;
			for( int i = 0; i < mapLandmarks.NumLandings(); i++ )
			{
				const mapLanding_t& landing = mapLandmarks.Landing( i );
				if( idStr::Icmp( landing.landmark, partyTransition.request.arrivalLandmark ) )
				{
					continue;
				}
				const int number = landing.index;
				if( number < lastIndex || ( number == lastIndex && landing.ordinal <= lastOrdinal ) )
				{
					continue;
				}
				if( number < bestIndex )
				{
					best = i; bestIndex = number;
				}
			}
			if( best < 0 )
			{
				break;
			}
			lastIndex = bestIndex; lastOrdinal = mapLandmarks.Landing( best ).ordinal;
			origin = mapLandmarks.Landing( best ).origin;
			if( TransitionPositionClear( record, origin ) )
			{
				Printf( "transition_landing slot=%d index=%d origin=%.9g,%.9g,%.9g\n", player->entityNumber, bestIndex, origin.x, origin.y, origin.z );
				clear = true; break;
			}
		}
		partyTransition.fallback++;
	}
	if( !clear )
	{
		return false;
	}
	record.expected = origin;
	record.selected = true;
	return true;
}

bool idGameLocal::RestoreTransitionPlayerInfo( int clientNum )
{
	const int index = TransitionPlayerIndex( clientNum );
	if( !partyTransition.active || index < 0 )
	{
		return false;
	}
	persistentPlayerInfo[clientNum] = partyTransition.players[index].info;
	return true;
}

void idGameLocal::FinishTransitionSpawn( idPlayer* player )
{
	const int index = TransitionPlayerIndex( player->entityNumber );
	if( !partyTransition.active || index < 0 || partyTransition.players[index].placed || common->IsTransitionDraining() )
	{
		return;
	}
	transitionPlayer_t& record = partyTransition.players[index];
	record.actual = player->GetPhysics()->GetOrigin();
	record.placed = true;
	if( partyTransition.arrivalStart == 0 )
	{
		partyTransition.arrivalStart = Max( 1, Sys_Milliseconds() );
	}
	if( record.selected )
	{
		player->GetPhysics()->SetLinearVelocity( record.velocity );
		static_cast<idPhysics_Player*>( player->GetPlayerPhysics() )->RestoreTransitionCrouch( record.crouched );
	}
	Printf( "transition_player_arrive slot=%d selected=%d positionExact=%d velocityExact=%d healthMatch=%d expected=%.9g,%.9g,%.9g actual=%.9g,%.9g,%.9g\n", player->entityNumber, record.selected, record.selected && record.expected.Compare( record.actual ), record.selected && record.velocity.Compare( player->GetPhysics()->GetLinearVelocity() ), player->health == record.info.GetInt( "health", "100" ), record.expected.x, record.expected.y, record.expected.z, record.actual.x, record.actual.y, record.actual.z );
	ApplyTransitionCarry();
	if( TransitionPartyPlaced() )
	{
		EndTransitionArrival();
	}
}

#if !defined( ID_RETAIL )
//puncho - P2b.1.2: recordDump decodes the carried created entries (MREC v3's, the only ones holding Motion) while the
// transition still holds them (WorldStore.h)
int TransitionCarryRecords( const byte* records[], int lengths[], int max )
{
	const int count = Min( partyTransition.count, max );
	for( int i = 0; i < count; i++ )
	{
		records[i] = partyTransition.carry[i].bytes;
		lengths[i] = partyTransition.carry[i].length;
	}
	return count;
}
#endif

void idGameLocal::ListTransition() const
{
	common->ListTransitionNetwork();
	Printf( "transition pending=%d active=%d map=%s carry=%d bytes=%d fallback=%d rotation_ignored=%d\n", partyTransition.pending, partyTransition.active, partyTransition.request.nextMap.c_str(), partyTransition.count, ( int )sizeof( partyTransition ), partyTransition.fallback, partyTransition.rotationIgnored );
	for( int i = 0; i < MAX_CLIENTS; i++ )
	{
		const transitionPlayer_t& p = partyTransition.players[i];
		if( p.valid )
		{
			Printf( " player %d placed=%d expected=%s actual=%s\n", i, p.placed, p.expected.ToString(), p.actual.ToString() );
		}
	}
}

bool idGameLocal::PrepareTransitionPlayerSpawn( idPlayer* player )
{
	const int index = TransitionPlayerIndex( player->entityNumber );
	if( !partyTransition.active || index < 0 )
	{
		return false;
	}
	player->spectator = player->entityNumber;
	player->spectating = partyTransition.players[index].spectating;
	player->wantSpectate = partyTransition.players[index].wantSpectate;
	player->forceRespawn = false;
	return true;
}

bool idGameLocal::IsMapTransitionActive() const
{
	return partyTransition.pending || partyTransition.active;
}
