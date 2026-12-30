#include "precompiled.h"
#pragma hdrstop

#include "../Game_local.h"
#include "../../cm/CollisionModel_world.h"
#include "Physics_SJWorld.h"

// Match the default moveable clip mask. Player/monster/projectile traces
// still go to native CM. No CM access or material lookup on Jolt workers.
static const int worldMask = MASK_SOLID | CONTENTS_BODY | CONTENTS_CORPSE | CONTENTS_MOVEABLECLIP;

static idCVar sj_threads( "sj_threads", "4", CVAR_GAME | CVAR_INTEGER, "sunkJolt worker concurrency including caller thread, read at map load", 1, 16 );
static idCVar sj_maxBodies( "sj_maxBodies", "16384", CVAR_GAME | CVAR_INTEGER, "sunkJolt body capacity for loaded maps, read at map load", 4096, 32768 );

struct sjWeldedProp_t
{
	int row;
	unsigned basePolygonId;
};
static idList<sjWeldedProp_t> sjWeldedProps;
static unsigned sjWeldedWorldGen = 0;

static void SJ_PrintStats()
{
	sjMapStats_t stats;
	if( !SJ_MapStats( stats ) )
	{
		common->Printf( "sunkJolt world inactive\n" );
		return;
	}
	common->Printf( "sunkJolt world %u, %u polygons, %u vertices, %u triangles, %u duplicates (%u conflicting), %u degenerate, %u splits, %u ambiguous, %u sheet copies, %u validation batches, concurrency %d\n",
		stats.generation, stats.polygons, stats.mesh.vertices, stats.mesh.triangles, stats.mesh.duplicates,
		stats.mesh.conflicting, stats.mesh.degenerate, stats.mesh.splits, stats.mesh.ambiguous,
		stats.mesh.sheetCopies, stats.mesh.validationBatches, stats.concurrency );
	SJ_ClipStats();
}

void SJ_InitWorld()
{
	sjWeldedProps.Clear();
	sjWeldedWorldGen = 0;
	if( common->IsClient() )
	{
		return;
	}
	const uint64 start = Sys_Microseconds();
	cmWorldSnapshot_t snapshot;
	int failed;
	if( !CM_ExportWorld( worldMask, snapshot, failed ) )
	{
		common->Warning( "sunkJolt world export failed at CM polygon %d", failed );
		return;
	}
	snapshot.worldPolygons = unsigned( snapshot.polygons.Num() );
	int staticPropsWelded = 0;
	for( int r = 0; r < gameLocal.staticProps.Num(); ++r )
	{
		const idClipModel* cm = gameLocal.staticProps.GetClipModel( r );
		const cmHandle_t h = gameLocal.staticProps.GetCMHandle( r );
		if( cm && h > 0 && ( cm->GetContents() & worldMask ) )
		{
			const int prevCount = snapshot.polygons.Num();
			const unsigned basePolyId = ( prevCount > 0 ) ? ( snapshot.polygons[prevCount - 1].polygonID + 1u ) : 0u;
			int propFailed = -1;
			if( !CM_AppendModel( h, worldMask, cm->GetOrigin(), cm->GetAxis(), snapshot, propFailed ) )
			{
				common->Warning( "sunkJolt static prop row %d (handle %d) append failed at CM polygon %d", r, int( h ), propFailed );
				continue;
			}
			if( snapshot.polygons.Num() > prevCount )
			{
				sjWeldedProps.Append( { r, basePolyId } );
			}
			++staticPropsWelded;
		}
	}
	const uint64 exported = Sys_Microseconds();
	const char* error;
	unsigned polygon;
	if( !SJ_LoadMapEx( snapshot.View(), sj_threads.GetInteger(), unsigned( sj_maxBodies.GetInteger() ), error, polygon ) )
	{
		sjWeldedProps.Clear();
		common->Warning( "sunkJolt world failed at CM polygon %d (%s)", int( polygon ), error );
		return;
	}
	sjMapStats_t stats;
	if( SJ_MapStats( stats ) )
	{
		sjWeldedWorldGen = stats.generation;
		if( !common->IsClient() ) SJ_StartClips( stats.generation, worldMask );
	}
	const uint64 done = Sys_Microseconds();
	SJ_PrintStats();
	common->Printf( "sunkJolt world export %.3f ms (welded %d static props), cook and start %.3f ms, max plane error %.6f u (polygon %d)\n",
		( exported - start ) * 0.001, staticPropsWelded, ( done - exported ) * 0.001, snapshot.maxPlaneError, snapshot.worstPolygon );
}

void SJ_ShutdownWorld()
{
	sjWeldedProps.Clear();
	sjWeldedWorldGen = 0;
	SJ_ClearClips();
	if( !SJ_FreeMap() )
	{
		common->Warning( "sunkJolt world failed to drain" );
	}
}

static void SJ_Stats_f( const idCmdArgs& args )
{
	SJ_PrintStats();
}

static void SJ_MapTest_f( const idCmdArgs& args )
{
	idPlayer* player = gameLocal.GetLocalPlayer();
	sjMapStats_t stats;
	if( !player || !SJ_MapStats( stats ) )
	{
		common->Printf( "sunkJolt map test FAIL, requires a loaded world and local player\n" );
		return;
	}

	// Sample the actual floor with both engines. Use the contact plane, not
	// the trace end point which includes CM_CLIP_EPSILON. A staggered grid
	// keeps probes off integral brush splits and shared triangle edges.
	const idVec3 eye = player->GetEyePosition();
	int rays = 0, mismatches = 0;
	bool dropped = false;
	sjMapDrop_t drop = {};
	float heightError = 0.0f;
	for( int y = -2; y <= 2; ++y )
	{
		for( int x = -2; x <= 2; ++x )
		{
			const idVec3 start = eye + idVec3( x * 4.0f + 0.375f, y * 4.0f + 0.625f, 0 );
			const idVec3 end = start - idVec3( 0, 0, 256 );
			trace_t tr;
			collisionModelManager->Translation( &tr, start, end, NULL, mat3_identity, worldMask, 0, vec3_origin, mat3_identity );
			unsigned expectedPolygonId = unsigned( tr.c.modelFeature );
			if( sjWeldedWorldGen == stats.generation )
			{
				const idBounds rayBounds( idVec3( start.x, start.y, end.z ), idVec3( start.x, start.y, start.z ) );
				for( int p = 0; p < sjWeldedProps.Num(); ++p )
				{
					const int r = sjWeldedProps[p].row;
					if( r < 0 || r >= gameLocal.staticProps.Num() ) continue;
					const idClipModel* cm = gameLocal.staticProps.GetClipModel( r );
					const cmHandle_t h = gameLocal.staticProps.GetCMHandle( r );
					if( !cm || h <= 0 || !( cm->GetContents() & worldMask ) ) continue;
					if( !cm->GetAbsBounds().IntersectsBounds( rayBounds ) ) continue;
					trace_t propTr;
					collisionModelManager->Translation( &propTr, start, end, NULL, mat3_identity, worldMask, h, cm->GetOrigin(), cm->GetAxis() );
					if( propTr.fraction < tr.fraction )
					{
						tr = propTr;
						expectedPolygonId = sjWeldedProps[p].basePolygonId + unsigned( propTr.c.modelFeature );
					}
				}
			}
			sjMapHit_t hit;
			const bool found = SJ_MapRay( start.ToFloatPtr(), end.ToFloatPtr(), hit );
			if( tr.fraction >= 1.0f || tr.c.normal.z <= 0.0f )
			{
				mismatches += found;
				continue;
			}
			++rays;
			const float z = ( tr.c.dist - tr.c.normal.x * start.x - tr.c.normal.y * start.y ) / tr.c.normal.z;
			if( !found || !tr.c.material || hit.polygonID != expectedPolygonId ||
				hit.materialID != unsigned( tr.c.material->Index() ) || hit.contents != unsigned( tr.c.contents ) ||
				idVec3( hit.normal[0], hit.normal[1], hit.normal[2] ) * tr.c.normal < 0.999f ||
				idMath::Fabs( hit.point[2] - z ) > 0.125f )
			{
				++mismatches;
				continue;
			}
			if( !x && !y && tr.c.normal.z > 0.99999f && start.z - z > 16.0f )
			{
				dropped = SJ_MapDrop( start.ToFloatPtr(), drop );
				heightError = idMath::Fabs( drop.height - 4.0f - z );
			}
		}
	}
	const bool ok = rays == 25 && !mismatches && dropped && heightError <= 0.125f;
	common->Printf( "sunkJolt map test %s, world %u, rays %d/25, mismatches %d, landed %d, sleeping %d, floor error %.5f u, idle %.3f us\n",
		ok ? "PASS" : "FAIL", stats.generation, rays, mismatches, drop.landed, drop.sleeping, heightError, drop.idleMicros );
}

void SJ_RegisterWorldCommands()
{
	SJ_RegisterClipCommands();
	cmdSystem->AddCommand( "sj_stats", SJ_Stats_f, CMD_FL_GAME, "show the current sunkJolt world mesh and worker configuration" );
	cmdSystem->AddCommand( "sj_mapTest", SJ_MapTest_f, CMD_FL_GAME | CMD_FL_CHEAT, "compare native and Jolt floor hits and drop a box on a flat open floor" );
}
