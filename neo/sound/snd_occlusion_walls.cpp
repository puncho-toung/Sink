/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013-2016 Robert Beckebans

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

#if defined( USE_SOUND_MIXER )

#include "snd_local.h"
#include "snd_acoustics.h"
#include "snd_occlusion.h"
#include "snd_occlusion_local.h"
#include "snd_wallmath.h"
#include "../tools/compilers/dmap/acoustic_shared.h"

extern bool AcousticMaterialPasses( const idMaterial* material, int& source, int& preset );
extern int c_declReloads;

idCVar s_occlusionRays( "s_occlusionRays", "2", CVAR_SOUND | CVAR_INTEGER, "same-area wall rays: 0 off, 1 centre, 2 centre and three side rays", 0, 2, idCmdSystem::ArgCompletion_Integer<0, 2> );
idCVar s_occlusionRayRadius( "s_occlusionRayRadius", "48", CVAR_SOUND | CVAR_FLOAT, "side-ray radius in Doom units", 0.0f, 128.0f );
idCVar s_occlusionWallScale( "s_occlusionWallScale", "1", CVAR_SOUND | CVAR_FLOAT, "scale of wall loss in dB before the route loss clamp", 0.0f, 2.0f );
idCVar s_occlusionShowRays( "s_occlusionShowRays", "0", CVAR_SOUND | CVAR_INTEGER, "draw same-area wall rays and counted hits", 0, 1, idCmdSystem::ArgCompletion_Integer<0, 1> );
//puncho - TE7g (TE7G-DESIGN 1): the func_static walls the bake recorded and play placed (BAK_STATICS) in the same-area wall rays;
// 0 is build 175's model 0 alone. A bake without the record places none and plays as build 175 at either value. Not on the echoes
idCVar s_acousticWallStatics( "s_acousticWallStatics", "1", CVAR_SOUND | CVAR_BOOL, "same-area wall rays also meet the func_static walls the bake recorded: 0 model 0 alone (build 175)" );

static const float SND_WALL_PULL = 2.0f;
static const float SND_WALL_OWN = 8.0f;
static const int SND_WALL_MAX_SEGMENTS = 4;
static const int SND_WALL_MAX_TRACES = 8;	//puncho - TE7g (rule B): forward traces a ray at most; the 4 above count model 0's hits
//puncho start - CR3 (CR3-DESIGN D1 to D3, DR-772 (1)): the wall rays on a route's first leg (its exit point to the sound) and
// last leg (the listener to its lastPoint), a bitmask; 0 is build 179 sample for sample
idCVar s_occlusionRouteWalls( "s_occlusionRouteWalls", "3", CVAR_SOUND | CVAR_INTEGER, "the dry route's legs take the wall rays' loss: 0 none (build 179), 1 first legs, 2 last legs, 3 both", 0, 3, idCmdSystem::ArgCompletion_Integer<0, 3> );
//puncho end
//puncho start - CR3 r1 (AXCR-P-1, AX-CR-PERF 3): the route legs' point traces an update a memo miss may start (a started leg
// runs whole); the rest wait on their last result. A starting voice's new legs trace outside it. 0: no limit
idCVar s_occlusionRouteWallTraces( "s_occlusionRouteWallTraces", "48", CVAR_SOUND | CVAR_INTEGER, "route leg wall traces an update before the rest wait on their last result: 0 no limit", 0, 100000 );
static const int SND_LEG_GATE_MAX = 1024;	// the age gate's top, updates //puncho - CR3 r2 (AXCR-O-7 = P-6): 32 starved the legs late in the emitter order; the gate follows the queue
static uint32 sndLegUpdates = 0;			// the leg updates of every occlusion object, so no carry outlives its object's stamp
//puncho end

/*
========================
idSoundOcclusion::WallTrace

TE7g (TE7G-DESIGN 1): every point trace of the wall rays, counted: model 0's against CONTENTS_SOLID (build 175's call), or
with s_acousticWallStatics and a placed static the union of model 0 and the statics (SndStatics_Translation, the echoes'
trace). Returns which answered: -1 model 0 (or nothing), else the placed static's index
TE7g r1 (AXTE7G-P-3): trace.c is valid only when trace.fraction < 1; a miss carries an earlier call's contact (the collision
manager's own work area), which no caller reads
========================
*/
int idSoundOcclusion::WallTrace( trace_t& trace, const idVec3& start, const idVec3& end )
{
	wallCounts[2]++;
	if( !wallStatics )
	{
		collisionModelManager->Translation( &trace, start, end, NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
		return -1;
	}
	const int model = SndStatics_Translation( trace, start, end, acoustics, ( wallGathered >= 0 ) ? wallGather : NULL, wallGathered );	//puncho - TE7g (step 4)
	wallCounts[3] += ( model >= 0 ) ? 1 : 0;
	return model;
}

/*
========================
idSoundOcclusion::WallVisible

Traces start -> end stepping through up to 3 surfaces that fail AcousticMaterialPasses (grates, undrawn solids)
so D2 edge probes and visibility checks agree with TraceWallRay. Returns true if unobstructed (fraction >= 1).
========================
*/
bool idSoundOcclusion::WallVisible( trace_t& trace, const idVec3& start, const idVec3& end )
{
	idVec3 dir = end - start;
	const float dist = dir.Normalize();
	if( !SndWall_Finite( dist ) || dist <= 0.0f )
	{
		trace.fraction = 1.0f;
		trace.endpos = end;
		return true;
	}
	idVec3 from = start;
	for( int step = 0; step < 8; step++ )
	{
		WallTrace( trace, from, end );
		if( trace.fraction >= 1.0f )
		{
			return true;
		}
		int matSrc = 0, preset = 0;
		// F2-03: step through perforated SURFTYPE_GRATE (0.56 dB, skips D2 via F2-09), keeping FOLIAGE opaque so D2 doesn't erase its 3.5 dB loss.
		const bool passGrate = ( trace.c.material != NULL && trace.c.material->Coverage() != MC_OPAQUE &&
			trace.c.material->GetSurfaceType() == SURFTYPE_GRATE );
		if( !passGrate && AcousticMaterialPasses( trace.c.material, matSrc, preset ) )
		{
			return false;
		}
		const float alongNormal = trace.c.normal * dir;
		float advance = 0.0f;
		if( SndWall_Finite( alongNormal ) && alongNormal < -1e-6f )
		{
			const float crossing = ( trace.c.dist - trace.c.normal * from ) / alongNormal;
			if( !SndWall_Finite( crossing ) )
			{
				return false;
			}
			// F2-12: tight plane-clear step (CM ignores d1 <= 0) for every pass-through surface so flush solid walls behind overlays aren't skipped.
			advance = crossing + Min( 0.02f / -alongNormal, 0.25f );
		}
		else
		{
			advance = 0.125f;
		}
		if( !SndWall_Finite( advance ) || advance <= 0.0f )
		{
			return false;
		}
		if( advance >= ( end - from ) * dir )
		{
			trace.fraction = 1.0f;
			trace.endpos = end;
			return true;
		}
		from += advance * dir;
	}
	return false;
}

/*
========================
idSoundOcclusion::GatherWallStatics

Gathers placed statics whose padded AABB intersects the segment start -> end (slab test), preventing
128-entry overflow on long diagonal legs while supporting dynamic re-gather for thick oblique walls.
========================
*/
void idSoundOcclusion::GatherWallStatics( const idVec3& start, const idVec3& end, const float pad )
{
	wallGathered = -1;
	if( !wallStatics || acoustics == NULL )
	{
		return;
	}
	const idVec3 d = end - start;
	// F2-10: hoist per-axis reciprocals outside the static loop
	bool axisFlat[3];
	float invD[3];
	for( int a = 0; a < 3; a++ )
	{
		axisFlat[a] = ( idMath::Fabs( d[a] ) < 1e-8f );
		invD[a] = axisFlat[a] ? 0.0f : ( 1.0f / d[a] );
	}
	const sndPlacedStatic_t* statics = acoustics->GetPlacedStatics();
	int gathered = 0;
	for( int s = 0, count = acoustics->NumPlacedStatics(); s < count && gathered <= SND_WALL_GATHER_MAX; s++ )
	{
		const idBounds& b = statics[s].bounds;
		float tMin = 0.0f;
		float tMax = 1.0f;
		bool hit = true;
		for( int a = 0; a < 3; a++ )
		{
			const float bMin = b[0][a] - pad;
			const float bMax = b[1][a] + pad;
			if( axisFlat[a] )
			{
				if( start[a] < bMin || start[a] > bMax )
				{
					hit = false;
					break;
				}
			}
			else
			{
				float t0 = ( bMin - start[a] ) * invD[a];
				float t1 = ( bMax - start[a] ) * invD[a];
				if( t0 > t1 )
				{
					const float tmp = t0;
					t0 = t1;
					t1 = tmp;
				}
				if( t0 > tMin ) { tMin = t0; }
				if( t1 < tMax ) { tMax = t1; }
				if( tMin > tMax )
				{
					hit = false;
					break;
				}
			}
		}
		if( hit )
		{
			if( gathered < SND_WALL_GATHER_MAX )
			{
				wallGather[gathered] = s;
			}
			gathered++;
		}
	}
	wallGathered = ( gathered <= SND_WALL_GATHER_MAX ) ? gathered : -1;
}

/*
========================
idSoundOcclusion::GatherWallDoors

F2-14: gathers shut doors meeting the padded leg AABB; shared between initial WallLeg gather and thick-oblique re-gather.
========================
*/
void idSoundOcclusion::GatherWallDoors( const idVec3& start, const idVec3& end, const float pad )
{
	wallDoorsGathered = 0;
	if( !waysOn || numShutDoors <= 0 || acoustics == NULL )
	{
		return;
	}
	idBounds legBox;
	legBox.Clear();
	legBox.AddPoint( start );
	legBox.AddPoint( end );
	legBox.ExpandSelf( pad );
	const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
	int gathered = 0;
	for( int i = 0; i < numShutDoors && gathered <= 16; i++ )
	{
		if( portalEdges[shutDoors[i]].bounds.IntersectsBounds( legBox ) )
		{
			if( gathered < 16 )
			{
				wallDoorGather[gathered] = i;
			}
			gathered++;
		}
	}
	wallDoorsGathered = ( gathered <= 16 ) ? gathered : -1;
}

/*
========================
idSoundOcclusion::WallAir

//puncho - NPD: (NP-DESIGN r2 D2) point-contents air check on model 0 and gathered placed statics.
Uses TransformedPointContentsMask so overlapping clip brushes never hide a CONTENTS_SOLID brush behind them.
========================
*/
bool idSoundOcclusion::WallAir( const idVec3& p )
{
	if( !SndWall_Finite( p.x ) || !SndWall_Finite( p.y ) || !SndWall_Finite( p.z ) )
	{
		return false;
	}
	wallPointTests++;
	if( collisionModelManager->TransformedPointContentsMask( p, CONTENTS_SOLID, 0, vec3_origin, mat3_identity ) != 0 )
	{
		return false;
	}
	if( !wallStatics || acoustics == NULL )
	{
		return true;
	}
	const sndPlacedStatic_t* statics = acoustics->GetPlacedStatics();
	const int count = ( wallGathered >= 0 ) ? wallGathered : acoustics->NumPlacedStatics();
	for( int i = 0; i < count; i++ )
	{
		const int s = ( wallGathered >= 0 ) ? wallGather[i] : i;
		const sndPlacedStatic_t& placed = statics[s];
		if( p.x < placed.bounds[0].x - 0.1f || p.x > placed.bounds[1].x + 0.1f ||
				p.y < placed.bounds[0].y - 0.1f || p.y > placed.bounds[1].y + 0.1f ||
				p.z < placed.bounds[0].z - 0.1f || p.z > placed.bounds[1].z + 0.1f )
		{
			continue;
		}
		if( collisionModelManager->TransformedPointContentsMask( p, CONTENTS_SOLID, placed.model, placed.origin, placed.axis ) != 0 )
		{
			return false;
		}
	}
	return true;
}

/*
========================
idSoundOcclusion::TraceWallRay

The reverse trace tests air between faces without the CM point-contents test.
The advance crosses the actual plane, not CM's epsilon-backed stopping point.
TE7g (TE7G-DESIGN 1): every trace is WallTrace's, so a placed static's face is crossed as a wall's, with its own material
and no thickness. A run is the faces met from a crossing reached through air to the next; an inner hit of another model
than the last hit's (a trim on a wall, the wall under it) raises the run's loss to its lossiest face per band (rule A).
SND_WALL_MAX_SEGMENTS counts model 0's forward hits, SND_WALL_MAX_TRACES all of them (rule B). A sound inside the static
the ray last entered through air (no model 0 face in that run, and no exit face from the ray's end back to its crossing)
takes none of that run's loss, nor its hit (rule C). A ray no static answers runs build 175's traces exactly
TE7g r1: a run's hit is counted at its first counting face, the raise's too (AXTE7G-O-1); rule C first traces that static
alone from past its box back to the sound, and a sound it does not close round keeps the run (AXTE7G-O-2). Limits, carried:
the step past a static's face (to 0.5 units) steps over a world face nearer behind it, as build 175 with a worldspawn patch on
a wall (AXTE7G-O-3); a static's exit face inside a world brush proves air to a later hit in that brush, and a two-sided static
sheet, air and a wall read as one run, the second as in build 175 (AXTE7G-O-4); any face of that static past the sound and
facing away from the ear reads as closing round it, a far sheet or a closed part (a booth of one static with a one-sided front
pane plays its sound open), and a solid of two statics, the sound's reached through the other flush on it, never takes rule C
(AXTE7G-O-5)
========================
*/
template< bool draw >
bool idSoundOcclusion::TraceWallRay( const idVec3& start, const idVec3& end, const idVec3& source,
	idRenderWorld* renderWorld, float loss[2], int& hits, sndWallFirstRun_t* firstRun )
{
	loss[0] = loss[1] = 0.0f;
	hits = 0;
	if( firstRun != NULL )
	{
		firstRun->H = vec3_origin;
		firstRun->n = vec3_origin;
		firstRun->exitPt = vec3_origin;
		firstRun->exitN = vec3_origin;
		firstRun->t = 0.0f;
		firstRun->entrySeg = -1;
		firstRun->valid = false;
		firstRun->hasExit = false;
		firstRun->endAir = true;
		firstRun->endAirKnown = false;
	}
	idVec3 direction = end - start;
	const float distance = direction.Normalize();
	if( !SndWall_Finite( distance ) ) { return false; }
	if( distance <= 0.0f ) { return true; }
	float sum[2] = { 0.0f, 0.0f };
	idVec3 from = start;
	idVec3 drawn = start;
	idVec3 previousCrossing = start;
	idVec3 previousNormal = vec3_origin;
	float previousDist = 0.0f;
	bool hasPrevious = false;
	// Step past SURF_NOACOUSTIC surfaces on back-traces using a tight plane-clear epsilon (CM ignores d1 <= 0)
	// so grates/bars between solid runs never corrupt exit geometry or jump over flush solid walls.
	auto WallTraceSkipNoAcoustic = [&]( trace_t& trace, const idVec3& a, const idVec3& b ) -> int
	{
		idVec3 dir = b - a;
		const float dist = dir.Normalize();
		if( !SndWall_Finite( dist ) || dist <= 0.0f )
		{
			trace.fraction = 1.0f;
			trace.endpos = b;
			return -1;
		}
		idVec3 cur = a;
		for( int step = 0; step < 8; step++ )
		{
			const int m = WallTrace( trace, cur, b );
			if( trace.fraction >= 1.0f || trace.c.material == NULL || ( trace.c.material->GetSurfaceFlags() & SURF_NOACOUSTIC ) == 0 )
			{
				return m;
			}
			const float along = trace.c.normal * dir;
			float adv = 0.125f;
			if( SndWall_Finite( along ) && along < -1e-6f )
			{
				const float cross = ( trace.c.dist - trace.c.normal * cur ) / along;
				if( SndWall_Finite( cross ) )
				{
					const float cand = cross + Min( 0.02f / -along, 0.25f );
					if( SndWall_Finite( cand ) && cand > 0.0f )
					{
						adv = cand;
					}
				}
			}
			if( adv >= ( b - cur ) * dir )
			{
				trace.fraction = 1.0f;
				trace.endpos = b;
				return -1;
			}
			cur += adv * dir;
		}
		trace.fraction = 1.0f;
		trace.endpos = b;
		return -1;
	};
	//puncho start - TE7g: the run entered last through air (the loss it added, its model, whether it counted a hit and met a
	// model 0 face), the last forward hit's model, model 0's forward hits
	float run[2] = { 0.0f, 0.0f };
	int runModel = -1;
	bool runHit = false;
	bool runWorld = false;
	int previousModel = -1;
	int worldHits = 0;
	int noAcousticSkips = 0;
	for( int segment = 0; segment < SND_WALL_MAX_TRACES && worldHits < SND_WALL_MAX_SEGMENTS; segment++ )
	{
		trace_t forward;
		const int model = WallTrace( forward, from, end );
		if( forward.fraction >= 1.0f ) { break; }
		//puncho end
		const contactInfo_t& contact = forward.c;
		const float alongNormal = contact.normal * direction;
		if( !SndWall_Finite( alongNormal ) || alongNormal >= 0.0f ) { return false; }
		const float crossing = ( contact.dist - contact.normal * from ) / alongNormal;
		if( !SndWall_Finite( crossing ) ) { return false; }
		const idVec3 onPlane = from + crossing * direction;
		// SURF_NOACOUSTIC (grates/bars/railings): step cleanly past with tight epsilon without touching worldHits,
		// hasPrevious, previousModel, firstRun, or segment budget (capped at 8 skips to guarantee termination).
		if( contact.material != NULL && ( contact.material->GetSurfaceFlags() & SURF_NOACOUSTIC ) != 0 )
		{
			if( noAcousticSkips >= 8 ) { break; }
			noAcousticSkips++;
			const float advance = crossing + Min( 0.02f / -alongNormal, 0.25f );
			if( !SndWall_Finite( advance ) || advance <= 0.0f ) { return false; }
			if( advance >= ( end - from ) * direction ) { break; }
			from += advance * direction;
			segment--;
			continue;
		}
		bool throughAir = true;
		if( hasPrevious )
		{
			// A zero-length back trace would invoke CM's point test, not test air.
			throughAir = false;
			bool sheetAir = false;
			if( !forward.endpos.Compare( previousCrossing ) )
			{
				trace_t back;
				// The step may have left the brush at an edge. Reach its previous crossing.
				WallTraceSkipNoAcoustic( back, forward.endpos, previousCrossing );	//puncho - TE7g: a static's exit face too
				// A two-sided face's reversed polygon is still the same plane, not air.
				const bool samePlane = back.fraction < 1.0f && back.c.normal.Compare( -previousNormal, 0.000001f ) &&
					idMath::Fabs( back.c.dist + previousDist ) < 0.01f;
				throughAir = back.fraction < 1.0f && !samePlane;
				// F2-02: after a depthless sheet (same-plane reversed poly on two-sided/THIN, or model-0 one-sided sheet with
				// no back poly), probe midpoint air when the gap exceeds 1 u so the next solid wall is not swallowed.
				// Gate back.fraction>=1 to previousModel < 0 because .lwo/.ase render-model statics have no CM brushes.
				if( !throughAir && ( samePlane || ( back.fraction >= 1.0f && previousModel < 0 ) ) &&
					( forward.endpos - previousCrossing ) * direction > 1.0f &&
					WallAir( 0.5f * ( previousCrossing + forward.endpos ) ) )
				{
					throughAir = true;
					sheetAir = true;
				}
				//puncho - NPD: capture Run 1's exit face from the back trace that already proved air between Run 1 and Run 2
				if( throughAir && firstRun != NULL && firstRun->valid && !firstRun->hasExit && segment > firstRun->entrySeg )
				{
					if( sheetAir )
					{
						firstRun->exitPt = firstRun->H;
						firstRun->exitN = -firstRun->n;
						firstRun->t = 0.0f;
						firstRun->hasExit = true;
					}
					else
					{
						idVec3 exitPt = back.endpos;
						const float backAlong = back.c.normal * ( -direction );
						const float maxBack = ( forward.endpos - previousCrossing ) * direction;
						if( SndWall_Finite( backAlong ) && backAlong < -1e-6f && SndWall_Finite( maxBack ) && maxBack >= 0.0f )
						{
							const float backCross = ( back.c.dist - back.c.normal * forward.endpos ) / backAlong;
							if( SndWall_Finite( backCross ) && backCross >= 0.0f && backCross <= maxBack )
							{
								exitPt = forward.endpos - backCross * direction;
							}
						}
						firstRun->exitPt = exitPt;
						firstRun->exitN = back.c.normal;
						firstRun->t = Max( 0.0f, ( firstRun->H - exitPt ) * firstRun->n );
						firstRun->hasExit = true;
					}
				}
			}
		}
		// F2-11: count only through-air model-0 entries so two-sided/THIN reversed inner polygons do not double-charge worldHits.
		worldHits += ( model < 0 && throughAir ) ? 1 : 0;
		//puncho start - TE7g (rule A): a crossing through air starts a run; an inner hit of another model than the last hit's
		// lies in it (no air between: a gap under the trace's back-off is no gap). Inner hits within one model stay dropped
		if( throughAir )
		{
			run[0] = run[1] = 0.0f;
			runModel = model;
			runHit = false;
			runWorld = false;
		}
		runWorld = runWorld || ( model < 0 );
		const bool raise = !throughAir && model != previousModel;
		previousModel = model;
		//puncho end
		int materialSource, preset;
		if( ( throughAir || raise ) && AcousticMaterialPasses( contact.material, materialSource, preset ) &&	//puncho - TE7g: || raise
			idMath::Fabs( contact.normal * source - contact.dist ) > SND_WALL_OWN )
		{
			acousticNumbers_t numbers;
			float surface[2];
			//puncho - NPA: (A2) through the bake's rows when it asked for them (acoustics NULL or a bake without: the rule without rows)
			if( !SndAcousticRows_Resolve( contact.material, acoustics, numbers ) || !SndWall_SurfaceLoss( numbers.transmission, surface ) )	//puncho - NPB: (A review) the object's own table
			{
				return false;
			}
			//puncho - TE7g: the run's loss raised to its lossiest face per band; a crossing through air (run 0) adds its whole
			for( int b = 0; b < 2; b++ )
			{
				const float more = Max( 0.0f, surface[b] - run[b] );
				sum[b] += more;
				run[b] += more;
			}
			if( !runHit )	//puncho - TE7g r1 (AXTE7G-O-1): the run's first counting face, a raise's too (was: through air only)
			{
				if( draw )
				{
					renderWorld->DebugLine( hits == 0 ? colorGreen : colorRed, drawn, onPlane, 20 );
					const idVec4& mark = ( model >= 0 ) ? colorCyan : colorYellow;	//puncho - TE7g: a static's contact in cyan
					renderWorld->DebugLine( mark, onPlane - idVec3( 3.0f, 0.0f, 0.0f ), onPlane + idVec3( 3.0f, 0.0f, 0.0f ), 20 );
					renderWorld->DebugLine( mark, onPlane - idVec3( 0.0f, 0.0f, 3.0f ), onPlane + idVec3( 0.0f, 0.0f, 3.0f ), 20 );
					drawn = onPlane;
				}
				if( hits == 0 && firstRun != NULL && !firstRun->valid )
				{
					firstRun->H = onPlane;
					firstRun->n = contact.normal;
					firstRun->entrySeg = segment;
					firstRun->valid = true;
					firstRun->hasExit = false;
				}
				hits++;
				runHit = true;
			}
		}
		// Inner polygons must not replace the hit whose outward face proves air.
		// A hit reached through air is kept even when it adds no acoustic loss.
		if( throughAir )
		{
			previousCrossing = onPlane;
			previousNormal = contact.normal;
			previousDist = contact.dist;
			hasPrevious = true;
		}
		const float advance = crossing + Min( 0.5f / -alongNormal, 4.0f );
		if( !SndWall_Finite( advance ) || advance <= 0.0f ) { return false; }
		if( advance >= ( end - from ) * direction ) { break; }
		from += advance * direction;
	}
	//puncho start - TE7g (rule C): the sound's own static (speakers sit inside brush machines); a world wall keeps today's rule,
	// SND_WALL_OWN. A zero-length trace would be CM's point test
	if( runModel >= 0 && !runWorld && ( run[0] > 0.0f || run[1] > 0.0f ) && !end.Compare( previousCrossing ) )
	{
		trace_t back;
		WallTraceSkipNoAcoustic( back, end, previousCrossing );
		//puncho start - TE7g r1 (AXTE7G-O-2): no exit face back to the crossing is a sound inside a closed static or one behind a
		// one-sided sheet (a patch, brush sides with no .cm polygon). That static alone, traced from where the ray's line leaves its
		// placed box grown 1 unit (at least 1 unit past the sound) back to the sound, shows a closed static's far face; a sheet
		// before the sound shows none, and the run keeps its loss and hit. Counted as a static's trace
		if( back.fraction >= 1.0f )
		{
			const sndPlacedStatic_t& own = acoustics->GetPlacedStatics()[runModel];
			float leave = idMath::INFINITUM;
			for( int k = 0; k < 3; k++ )
			{
				if( idMath::Fabs( direction[k] ) > 1e-6f )
				{
					const float side = ( direction[k] > 0.0f ) ? own.bounds[1][k] + 1.0f : own.bounds[0][k] - 1.0f;
					leave = Min( leave, ( side - end[k] ) / direction[k] );
				}
			}
			trace_t closed;
			idVec3 ownCur = end + Max( leave, 1.0f ) * direction;
			const idVec3 ownDir = -direction;
			for( int step = 0; step < 8; step++ )
			{
				collisionModelManager->Translation( &closed, ownCur, end, NULL, mat3_identity, CONTENTS_SOLID, own.model, own.origin, own.axis );
				wallCounts[2]++;
				wallCounts[3]++;
				if( closed.fraction >= 1.0f || closed.c.material == NULL || ( closed.c.material->GetSurfaceFlags() & SURF_NOACOUSTIC ) == 0 )
				{
					break;
				}
				const float along = closed.c.normal * ownDir;
				float adv = 0.125f;
				if( SndWall_Finite( along ) && along < -1e-6f )
				{
					const float cross = ( closed.c.dist - closed.c.normal * ownCur ) / along;
					if( SndWall_Finite( cross ) )
					{
						const float cand = cross + Min( 0.02f / -along, 0.25f );
						if( SndWall_Finite( cand ) && cand > 0.0f )
						{
							adv = cand;
						}
					}
				}
				if( adv >= ( end - ownCur ) * ownDir || step == 7 )
				{
					closed.fraction = 1.0f;
					break;
				}
				ownCur += adv * ownDir;
			}
			if( closed.fraction < 1.0f )
			{
				sum[0] = Max( 0.0f, sum[0] - run[0] );
				sum[1] = Max( 0.0f, sum[1] - run[1] );
				hits -= runHit ? 1 : 0;
				if( hits == 0 && firstRun != NULL )
				{
					firstRun->valid = false;
					firstRun->hasExit = false;
					firstRun->t = 0.0f;
				}
			}
		}
		//puncho end
	}
	//puncho end
	//puncho start - NPD: if Run 1 survived Rule C and has no recorded exit yet (sole blocker), find its exit face from end if Air(end)
	if( firstRun != NULL && firstRun->valid && !firstRun->hasExit && hits > 0 )
	{
		const bool endInAir = !end.Compare( firstRun->H ) && WallAir( end );
		firstRun->endAir = endInAir;
		firstRun->endAirKnown = !end.Compare( firstRun->H );
		if( endInAir )
		{
			trace_t back;
			WallTraceSkipNoAcoustic( back, end, firstRun->H );
			if( back.fraction < 1.0f )
			{
				if( back.c.normal.Compare( -firstRun->n, 1e-4f ) && idMath::Fabs( back.c.dist + firstRun->H * firstRun->n ) < 0.01f )
				{
					firstRun->exitPt = firstRun->H;
					firstRun->exitN = -firstRun->n;
					firstRun->t = 0.0f;
					firstRun->hasExit = true;
				}
				else
				{
					idVec3 exitPt = back.endpos;
					const float backAlong = back.c.normal * ( -direction );
					const float maxBack = ( end - firstRun->H ) * direction;
					if( SndWall_Finite( backAlong ) && backAlong < -1e-6f && SndWall_Finite( maxBack ) && maxBack >= 0.0f )
					{
						const float backCross = ( back.c.dist - back.c.normal * end ) / backAlong;
						if( SndWall_Finite( backCross ) && backCross >= 0.0f && backCross <= maxBack )
						{
							exitPt = end - backCross * direction;
						}
					}
					firstRun->exitPt = exitPt;
					firstRun->exitN = back.c.normal;
					firstRun->t = Max( 0.0f, ( firstRun->H - exitPt ) * firstRun->n );
					firstRun->hasExit = true;
				}
			}
			else
			{
				// Air at end and no exit polygon between end and H: depthless one-sided sheet (F4)
				firstRun->exitPt = firstRun->H;
				firstRun->exitN = -firstRun->n;
				firstRun->t = 0.0f;
				firstRun->hasExit = true;
			}
		}
		else
		{
			firstRun->t = Max( 0.0f, ( firstRun->H - end ) * firstRun->n );
		}
	}
	//puncho end
	//puncho - NPC: (C3) a gathered shut door's winding across the ray (not within 2 units of an end: a leg ending on the door) is one
	// more surface: its door's loss per band, and a hit. The door's mover is in no trace; the portal's own winding is its whole frame
	if( wallDoorsGathered != 0 )
	{
		float door[3] = { 0.0f, 0.0f, 0.0f };
		// WallRay tests actual occlusion segments; do not skip shut doors within 2 u of the listener (B2).
		if( ShutDoorCrossed( start, end, door, ( wallDoorsGathered > 0 ) ? wallDoorGather : NULL, wallDoorsGathered, false ) )
		{
			sum[0] += door[0];
			sum[1] += door[1];
			hits++;
		}
	}
	if( draw )
	{
		renderWorld->DebugLine( hits == 0 ? colorGreen : colorRed, drawn, end, 20 );
	}
	return SndWall_RayTotal( sum, wallScale, GetMaxLossDb(), loss );
}

bool idSoundOcclusion::WallRay( const idVec3& start, const idVec3& end, const idVec3& source,
	idRenderWorld* renderWorld, float loss[2], int& hits, sndWallFirstRun_t* firstRun )
{
	// One drawing test per ray. The false instantiation has no drawing work.
	if( wallShow )
	{
		return TraceWallRay< true >( start, end, source, renderWorld, loss, hits, firstRun );
	}
	return TraceWallRay< false >( start, end, source, renderWorld, loss, hits, firstRun );
}

/*
========================
idSoundOcclusion::RefreshWalls

//puncho - CR3: ResolveWalls' first block, once an update, for the route legs too. The leg memo's stamp moves when an input
of the leg rays did since it was taken: the rays, their radius and scale, the loss clamp, the statics switch, the placed set
========================
*/
void idSoundOcclusion::RefreshWalls( const idSoundWorldLocal& world )
{
	if( wallUpdateUs != world.smoothLastUpdateUs )
	{
		wallUpdateUs = world.smoothLastUpdateUs;
		wallRays = s_occlusionRays.GetInteger();
		wallEdge = idMath::ClampInt( 0, 2, s_occlusionEdge.GetInteger() );
		wallRadius = s_occlusionRayRadius.GetFloat();
		if( IsNAN( wallRadius ) )
		{
			wallRadius = ( float )atof( s_occlusionRayRadius.GetDefaultString() );
		}
		wallScale = s_occlusionWallScale.GetFloat();
		if( IsNAN( wallScale ) )
		{
			wallScale = ( float )atof( s_occlusionWallScale.GetDefaultString() );
		}
		wallShow = s_occlusionShowRays.GetBool();
		//puncho - TE7g: the reverb placed the statics before this update's BeginFrame, on this thread; none placed (a bake
		// without BAK_STATICS, an unarmed reverb): build 175's calls
		wallStatics = s_acousticWallStatics.GetBool() && acoustics->NumPlacedStatics() > 0;
		for( int i = 0; i < 4; i++ )	//puncho - TE7g: 4
		{
			wallCounts[i] = 0;
			legCounts[i] = 0;	//puncho - CR3
		}
		wallPointTests = 0;
		wallEdgeProbes = 0;
		wallEdgeChecks = 0;
		wallEdgeFound = 0;
		//puncho start - CR3 r1 (AXCR-P-1): the leg update, the budget, and the gate from the last update's refusals
		legCounts[4] = 0;
		legUpdate = ++sndLegUpdates;
		legBudget = Max( 0, s_occlusionRouteWallTraces.GetInteger() );
		legBudgetTraces = 0;
		//puncho - CR3 r3 (AXCR-O-10, DR-779): after an update that refused no moved leg the gate halves (at least 1), in place
		// of falling by 1: a lone moved leg after a busy stretch no longer waits on an idle budget; the round robin holds
		legGate = legRefused ? Min( legGate + 1, SND_LEG_GATE_MAX ) : Max( legGate / 2, 1 );
		legRefused = false;
		//puncho end
		legCounts[5] = 0;		//puncho - CR3 r2 (AXCR-O-7, AXCR-O-8): the new legs, the queue's oldest and its distinct legs
		legOldest = 0;
		legWaiting = 0;
		//puncho start - CR3 (DR-772 (3)): the leg memo holds while every input of the leg rays stands; a wrapped stamp empties it
		const sndPlacedStatic_t* placed = acoustics->GetPlacedStatics();
		const int numPlaced = acoustics->NumPlacedStatics();
		const float inputs[4] = { ( float )wallRays, wallRadius, wallScale, GetMaxLossDb() };
		//puncho - NPB: (A review, AXNPA-C-4, AXNPA-N-4) and a reparsed decl file (c_declReloads, the rows' pointer table's own
		// counter): a material's numbers may have changed under every leg result and carry, which go with the memo
		extern int c_declReloads;
		//puncho - NPC: (C3) and the shut doors' set the rays meet under the ways (0 while off: 187's rays)
		const uint32 shutInput = waysOn ? ( shutSerial | 0x80000000u ) : 0u;
		const bool waysFlipped = ( ( shutInput ^ wallMemoShutSerial ) & 0x80000000u ) != 0u;
		const bool coreChanged = ( wallMemoStamp == 0 || memcmp( inputs, wallMemoInputs, sizeof( inputs ) ) != 0 ||
								   wallStatics != wallMemoStatics || placed != wallMemoPlaced || numPlaced != wallMemoNumPlaced ||
								   c_declReloads != wallMemoDeclReloads || waysFlipped || wallEdge != wallMemoEdge );
		// F2-08: reset per-update door diff snapshot; populated below only on selective door toggles
		wallShutPrevSerial = wallMemoShutSerial;
		wallShutNumChanged = 0;
		wallShutOverflow = false;
		if( coreChanged )
		{
			//puncho - CR3 r1 (AXCR-P-2): the first stamp too, so that each set's ways start ranked by their order
			if( wallMemoStamp == 0 || ++wallMemoStamp == 0 )
			{
				memset( wallMemo, 0, sizeof( wallMemo ) );
				for( int i = 0; i < SND_WALL_MEMO_SETS * SND_WALL_MEMO_WAYS; i++ )
				{
					wallMemo[i].rank = ( uint8 )( i % SND_WALL_MEMO_WAYS );
				}
				wallMemoStamp = 1;
			}
			legValidFrom = legUpdate;	//puncho - CR3 r1 (AXCR-P-1): the carries are cleared where the memo is
			wallShutUpdate = 0;
			wallShutLastNum = 0;
			wallMaxGatherPad = 138.0f;
			memcpy( wallMemoInputs, inputs, sizeof( inputs ) );
			wallMemoStatics = wallStatics;
			wallMemoPlaced = placed;
			wallMemoNumPlaced = numPlaced;
			wallMemoDeclReloads = c_declReloads;	//puncho - NPB: (A review)
			wallMemoShutSerial = shutInput;			//puncho - NPC
			wallMemoEdge = wallEdge;				//puncho - NPD
			numShutChanged = 0;
			shutChangedOverflow = false;
		}
		else if( shutInput != wallMemoShutSerial )
		{
			wallShutPrevSerial = wallMemoShutSerial;
			wallShutOverflow = shutChangedOverflow;
			wallShutNumChanged = Min( numShutChanged, SND_SHUT_DIFF_MAX );
			if( wallShutNumChanged > 0 )
			{
				memcpy( wallShutChangedEdges, shutChangedEdges, ( size_t )wallShutNumChanged * sizeof( int ) );
			}
			// Selective door-toggle invalidation: leave legValidFrom intact so unrelated carries across the map never drop to SND_LEG_NONE.
			if( !shutChangedOverflow && numShutChanged > 0 && acoustics != NULL )
			{
				const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
				const float invPad = Max( Max( wallRadius, 128.0f ) + 10.0f, wallMaxGatherPad );
				for( int i = 0; i < SND_WALL_MEMO_SETS * SND_WALL_MEMO_WAYS; i++ )
				{
					if( wallMemo[i].stamp != wallMemoStamp )
					{
						continue;
					}
					idBounds mb;
					mb.Clear();
					mb.AddPoint( idVec3( wallMemo[i].ends[0], wallMemo[i].ends[1], wallMemo[i].ends[2] ) );
					mb.AddPoint( idVec3( wallMemo[i].ends[3], wallMemo[i].ends[4], wallMemo[i].ends[5] ) );
					mb.ExpandSelf( invPad );
					for( int k = 0; k < numShutChanged; k++ )
					{
						if( portalEdges[shutChangedEdges[k]].bounds.IntersectsBounds( mb ) )
						{
							wallMemo[i].stamp = 0;
							break;
						}
					}
				}
				// P1-M6: accumulate toggled doors for deferred carry invalidation; overflow falls back to bumping legValidFrom
				bool carryOverflow = false;
				for( int k = 0; k < numShutChanged; k++ )
				{
					const int edge = shutChangedEdges[k];
					bool present = false;
					for( int j = 0; j < wallShutLastNum; j++ )
					{
						if( wallShutLastEdges[j] == edge )
						{
							present = true;
							break;
						}
					}
					if( !present )
					{
						if( wallShutLastNum < SND_SHUT_DIFF_MAX )
						{
							wallShutLastEdges[wallShutLastNum++] = edge;
						}
						else
						{
							carryOverflow = true;
							break;
						}
					}
				}
				if( carryOverflow )
				{
					legValidFrom = legUpdate;
					wallShutUpdate = 0;
					wallShutLastNum = 0;
				}
				else
				{
					wallShutUpdate = legUpdate;
				}
			}
			else
			{
				if( ++wallMemoStamp == 0 )
				{
					memset( wallMemo, 0, sizeof( wallMemo ) );
					for( int i = 0; i < SND_WALL_MEMO_SETS * SND_WALL_MEMO_WAYS; i++ )
					{
						wallMemo[i].rank = ( uint8 )( i % SND_WALL_MEMO_WAYS );
					}
					wallMemoStamp = 1;
				}
				legValidFrom = legUpdate;
				wallShutUpdate = 0;
				wallShutLastNum = 0;
			}
			wallMemoShutSerial = shutInput;
			numShutChanged = 0;
			shutChangedOverflow = false;
		}
		//puncho end
		//puncho - NPC: (C6) the straight legs' own budget, this update's
		straightBudget = Max( 0, s_occlusionStraightTraces.GetInteger() );
		straightBudgetTraces = 0;
	}
}

/*
========================
idSoundOcclusion::WallEdgeProbe

//puncho - NPD: (NP-DESIGN r2 section 6) stateless Maekawa / ISO 9613-2 edge diffraction for a blocked full leg.
Finds free edges, doorway/window openings (<96 u), narrow-corridor gaps, thin partitions, and depthless sheets;
ranks candidates by fade-weighted diffracted power and power-sums all validated edges within a 6-check budget.
========================
*/
bool idSoundOcclusion::WallEdgeProbe( const idVec3& start, const idVec3& end, const idVec3& source, const idVec3& direction,
	const sndWallFirstRun_t& firstRun, const float throughLoss[2], idRenderWorld* renderWorld, float mean[2], const bool logDetail )
{
	const float sole[1][2] = { { throughLoss[0], throughLoss[1] } };
	const float dLS = ( end - start ).Length();
	if( !SndWall_Finite( dLS ) || dLS <= 0.0f )
	{
		return SndWall_Mean( sole, 1, mean );
	}
	const bool isSheet = ( firstRun.t <= 0.01f );
	// Center P0 inside solid brushes (t > 0.01 u); use both E1 and E2 for any solid run or sheet so >45 deg angles never clip back faces.
	const float halfT = !isSheet ? ( firstRun.t * 0.5f ) : 1.0f;
	const idVec3 P0 = firstRun.H - firstRun.n * halfT;
	const bool useE2 = !isSheet;
	const bool usePair = true;

	idVec3 right = direction.Cross( idVec3( 0.0f, 0.0f, 1.0f ) );
	if( right.Normalize() < 0.01f )
	{
		right.Set( 1.0f, 0.0f, 0.0f );
	}
	const idVec3 up = right.Cross( direction );
	const idVec3 rawDirs[4] = { right, -right, up, -up };

	struct edgeCand_t
	{
		idVec3	X;
		idVec3	dir;
		idVec3	E1;
		idVec3	E2;
		float	deltaUnits;
		float	dLine;
		float	edgeSpanM;
		float	fadeW;
		float	score;
		int		dirIdx;
	};
	edgeCand_t cands[4];
	int numCands = 0;

	const auto ComputeEdgePoints = [&]( edgeCand_t& c )
	{
		const idVec3 Xout = c.X + 2.0f * c.dir;
		c.E1 = Xout + firstRun.n * ( 2.0f - ( Xout - firstRun.H ) * firstRun.n );
		if( isSheet )
		{
			c.E2 = Xout + firstRun.n * ( -2.0f - ( Xout - firstRun.H ) * firstRun.n );
		}
		else if( useE2 )
		{
			if( firstRun.hasExit && ( firstRun.exitN * firstRun.n ) < -0.1f )
			{
				// Intersect line Xout + k * firstRun.n with shifted exit plane so tilted exit faces never displace E2 laterally into solid.
				// F2-14: clamp k so nearly perpendicular exit planes (denom near -0.1) cannot project E2 past the gather pad.
				const float denom = firstRun.n * firstRun.exitN;
				float k = ( 2.0f - ( Xout - firstRun.exitPt ) * firstRun.exitN ) / denom;
				const float minK = -( firstRun.t + 100.0f ) - ( Xout - firstRun.H ) * firstRun.n;
				if( !SndWall_Finite( k ) || k < minK )
				{
					k = -( firstRun.t + 2.0f ) - ( Xout - firstRun.H ) * firstRun.n;
				}
				c.E2 = Xout + firstRun.n * k;
				if( ( c.E1 - c.E2 ) * firstRun.n < 0.0f )
				{
					c.E2 = c.E1;
				}
			}
			else
			{
				c.E2 = Xout + firstRun.n * ( -( firstRun.t + 2.0f ) - ( Xout - firstRun.H ) * firstRun.n );
			}
		}
		else
		{
			c.E2 = c.E1;
		}
		const float spanUnits = usePair ? ( c.E2 - c.E1 ).Length() : 0.0f;
		c.edgeSpanM = ( !isSheet && useE2 && SndWall_Finite( spanUnits ) ) ? ( spanUnits * DOOM_TO_METERS ) : 0.0f;
		const float dRound = usePair
			? ( ( c.E1 - start ).Length() + spanUnits + ( end - c.E2 ).Length() )
			: ( ( c.E1 - start ).Length() + ( end - c.E1 ).Length() );
		c.deltaUnits = SndWall_Finite( dRound ) ? Max( 0.0f, dRound - dLS ) : idMath::INFINITUM;
		const idVec3 rel = c.X - start;
		const float proj = idMath::ClampFloat( 0.0f, dLS, rel * direction );
		const float segDist = ( rel - direction * proj ).Length();
		const float probeDist = ( c.X - ( isSheet ? firstRun.H : P0 ) ).Length();
		// Max(segDist, probeDist) guarantees fadeW -> 0 smoothly before the 96 u probe horizon even on oblique walls.
		c.dLine = Max( segDist, probeDist );
		c.fadeW = SndWall_EdgeFade( c.dLine );
		c.score = ( c.fadeW > 0.0f && SndWall_Finite( c.deltaUnits ) )
			? ( c.fadeW * powf( 10.0f, -0.1f * SndWall_MaekawaLoss( c.deltaUnits * DOOM_TO_METERS, 0.86f, c.edgeSpanM ) ) )
			: 0.0f;
	};

	const int* doorList = ( wallDoorsGathered > 0 ) ? wallDoorGather : NULL;
	for( int i = 0; i < 4; i++ )
	{
		idVec3 dir = rawDirs[i] - firstRun.n * ( rawDirs[i] * firstRun.n );
		if( dir.Normalize() < 1e-4f )
		{
			continue;
		}
		if( isSheet )
		{
			// Depthless sheet (t <= 0.01 u): step along the sheet plane with short cross-traces (H +/- 2*n + s*dir) to bracket & bisect its edge.
			static const float sheetSteps[4] = { 24.0f, 48.0f, 72.0f, 96.0f };
			float sLo = 0.0f, sHi = -1.0f;
			for( int si = 0; si < 4; si++ )
			{
				const float s = sheetSteps[si];
				const idVec3 a = firstRun.H + 2.0f * firstRun.n + s * dir;
				const idVec3 b = firstRun.H - 2.0f * firstRun.n + s * dir;
				if( !WallAir( a ) || !WallAir( b ) )
				{
					sLo = s;
					continue;
				}
				trace_t cr;
				const bool clear = WallVisible( cr, a, b ) &&
					!( wallDoorsGathered != 0 && ShutDoorCrossed( a, b, NULL, doorList, wallDoorsGathered, false ) );
				wallEdgeProbes++;
				if( clear )
				{
					sHi = s;
					break;
				}
				sLo = s;
			}
			if( sHi < 0.0f )
			{
				continue;
			}
			// Bisect twice to localize the sheet edge within 3 u.
			for( int bi = 0; bi < 2; bi++ )
			{
				const float sMid = 0.5f * ( sLo + sHi );
				const idVec3 a = firstRun.H + 2.0f * firstRun.n + sMid * dir;
				const idVec3 b = firstRun.H - 2.0f * firstRun.n + sMid * dir;
				trace_t cr;
				const bool clear = WallAir( a ) && WallAir( b ) && WallVisible( cr, a, b ) &&
					!( wallDoorsGathered != 0 && ShutDoorCrossed( a, b, NULL, doorList, wallDoorsGathered, false ) );
				wallEdgeProbes++;
				if( clear ) { sHi = sMid; }
				else        { sLo = sMid; }
			}
			edgeCand_t cand;
			// F2-06: place X at sHi - 2 so Xout = H + sHi*dir lands on the already-proven clear cross-pair (avoids 1-in-6 sheet flicker).
			cand.X = firstRun.H + Max( 0.0f, sHi - 2.0f ) * dir;
			cand.dir = dir;
			cand.dirIdx = i;
			ComputeEdgePoints( cand );
			if( cand.fadeW > 0.0f )
			{
				cands[numCands++] = cand;
			}
			continue;
		}

		idVec3 Q = P0 + 96.0f * dir;
		bool qAir = WallAir( Q );
		if( !qAir )
		{
			// Outward trace finds the far side of any doorway, window, or ceiling/corridor gap shorter than 96 u in 1 trace.
			trace_t out;
			WallTrace( out, P0, Q );
			wallEdgeProbes++;
			if( out.fraction < 1.0f )
			{
				const idVec3 Q2 = out.endpos - 2.0f * dir;
				if( ( Q2 - P0 ) * dir >= 4.0f && WallAir( Q2 ) )
				{
					Q = Q2;
					qAir = true;
				}
				else
				{
					// Buried interior seam stopped outward trace before an opening: fall back to stepping {24, 48, 72}.
					static const float stepReach[3] = { 24.0f, 48.0f, 72.0f };
					for( int s = 0; s < 3 && !qAir; s++ )
					{
						const idVec3 Qs = P0 + stepReach[s] * dir;
						if( WallAir( Qs ) )
						{
							Q = Qs;
							qAir = true;
						}
					}
				}
			}
			if( !qAir )
			{
				if( logDetail )
				{
					common->Printf( "    dir %d: Q(%.1f %.1f %.1f) SOLID\n", i, Q.x, Q.y, Q.z );
				}
				continue;
			}
		}
		trace_t probe;
		const bool probeClear = WallVisible( probe, Q, P0 );
		wallEdgeProbes++;
		if( logDetail )
		{
			common->Printf( "    dir %d: Q(%.1f %.1f %.1f) AIR probe frac=%.4f end(%.1f %.1f %.1f)\n",
				i, Q.x, Q.y, Q.z, probe.fraction, probe.endpos.x, probe.endpos.y, probe.endpos.z );
		}
		if( probeClear || probe.fraction >= 1.0f )
		{
			continue;
		}
		if( wallDoorsGathered != 0 && ShutDoorCrossed( Q, probe.endpos, NULL, doorList, wallDoorsGathered, false ) )
		{
			continue;
		}
		edgeCand_t cand;
		cand.X = probe.endpos;
		cand.dir = dir;
		cand.dirIdx = i;
		ComputeEdgePoints( cand );
		if( cand.fadeW > 0.0f )
		{
			cands[numCands++] = cand;
		}
	}

	// Sort candidates descending by fade-weighted diffracted power so strongest edges are validated first.
	for( int i = 1; i < numCands; i++ )
	{
		edgeCand_t key = cands[i];
		int j = i - 1;
		while( j >= 0 && cands[j].score < key.score )
		{
			cands[j + 1] = cands[j];
			j--;
		}
		cands[j + 1] = key;
	}

	// At most 1 refinement scan per leg (marks refinedOnce unconditionally after first scan so a failed candidate never repeats it).
	bool refinedOnce = isSheet;
	bool endAirChecked = firstRun.endAirKnown;
	bool cachedEndAir = firstRun.endAir;
	float pRound[2] = { 0.0f, 0.0f };
	static const float lambdaM[2] = { 0.86f, 0.137f };
	int validEdges = 0;
	int checksUsed = 0;
	const int checksPerCand = usePair ? 3 : 2;
	for( int ci = 0; ci < numCands && checksUsed + checksPerCand <= 6; ci++ )
	{
		edgeCand_t& c = cands[ci];
		if( !refinedOnce && ( c.X - P0 ).LengthSqr() > 4.0f )
		{
			refinedOnce = true;
			static const float fracs[3] = { 0.25f, 0.50f, 0.75f };
			for( int fi = 0; fi < 3; fi++ )
			{
				const idVec3 mid = P0 + fracs[fi] * ( c.X - P0 );
				if( WallAir( mid ) )
				{
					trace_t reprobe;
					const bool reprobeClear = WallVisible( reprobe, mid, P0 );
					wallEdgeProbes++;
					// Only accept refinement when reprobe hits an acoustic face (F5 hollow patch columns return fraction 1).
					if( !reprobeClear && reprobe.fraction < 1.0f &&
							!( wallDoorsGathered != 0 && ShutDoorCrossed( mid, reprobe.endpos, NULL, doorList, wallDoorsGathered, false ) ) )
					{
						c.X = reprobe.endpos;
						ComputeEdgePoints( c );
					}
					break;
				}
			}
			if( !( c.fadeW > 0.0f ) )
			{
				continue;
			}
		}

		if( !isSheet )
		{
			const bool e1Air = WallAir( c.E1 );
			const bool e2Air = !usePair || WallAir( c.E2 );
			if( !e1Air || !e2Air )
			{
				if( logDetail )
				{
					common->Printf( "    cand dir %d: E1/E2 solid (e1Air=%d e2Air=%d)\n", c.dirIdx, e1Air ? 1 : 0, e2Air ? 1 : 0 );
				}
				continue;
			}
		}
		if( wallDoorsGathered != 0 && ShutDoorCrossed( start, c.E1, NULL, doorList, wallDoorsGathered, false ) )
		{
			continue;
		}
		trace_t tr;
		wallEdgeChecks++;
		checksUsed++;
		if( !WallVisible( tr, start, c.E1 ) )
		{
			if( logDetail )
			{
				common->Printf( "    cand dir %d: L->E1 blocked frac=%.4f\n", c.dirIdx, tr.fraction );
			}
			continue;
		}
		if( usePair && !isSheet )
		{
			if( wallDoorsGathered != 0 && ShutDoorCrossed( c.E1, c.E2, NULL, doorList, wallDoorsGathered, false ) )
			{
				continue;
			}
			wallEdgeChecks++;
			checksUsed++;
			if( !WallVisible( tr, c.E1, c.E2 ) )
			{
				if( logDetail )
				{
					common->Printf( "    cand dir %d: E1->E2 blocked frac=%.4f\n", c.dirIdx, tr.fraction );
				}
				continue;
			}
		}
		const idVec3& lastPt = usePair ? c.E2 : c.E1;
		if( wallDoorsGathered != 0 && ShutDoorCrossed( lastPt, end, NULL, doorList, wallDoorsGathered, false ) )
		{
			continue;
		}
		wallEdgeChecks++;
		checksUsed++;
		if( !WallVisible( tr, lastPt, end ) )
		{
			// Only tolerate hits inside the source's own 8 u brush skin when source itself is not in air (evaluated lazily if unknown).
			if( !endAirChecked )
			{
				endAirChecked = true;
				cachedEndAir = WallAir( end );
			}
			const bool ownBrushHit = !cachedEndAir &&
				( tr.endpos - source ).LengthSqr() <= SND_WALL_OWN * SND_WALL_OWN &&
				idMath::Fabs( tr.c.normal * source - tr.c.dist ) <= SND_WALL_OWN;
			if( !ownBrushHit )
			{
				if( logDetail )
				{
					common->Printf( "    cand dir %d: last->S blocked frac=%.4f\n", c.dirIdx, tr.fraction );
				}
				continue;
			}
		}
		// Valid diffracting edge found: power-sum into pRound so multi-edge pillars/openings contribute physically.
		const float deltaM = c.deltaUnits * DOOM_TO_METERS;
		for( int b = 0; b < 2; b++ )
		{
			const float edgeDb = SndWall_MaekawaLoss( deltaM, lambdaM[b], c.edgeSpanM );
			pRound[b] += c.fadeW * powf( 10.0f, -0.1f * edgeDb );
		}
		validEdges++;
		if( wallShow && renderWorld != NULL )
		{
			renderWorld->DebugLine( colorMagenta, start, c.E1, 20 );
			if( usePair )
			{
				renderWorld->DebugLine( colorMagenta, c.E1, c.E2, 20 );
				renderWorld->DebugLine( colorMagenta, c.E2, end, 20 );
			}
			else
			{
				renderWorld->DebugLine( colorMagenta, c.E1, end, 20 );
			}
		}
		if( logDetail )
		{
			common->Printf( "    WINNER dir %d: X(%.1f %.1f %.1f) delta=%.2fu (%.4fm) span=%.3fm dLine=%.2fu fade=%.3f\n",
				c.dirIdx, c.X.x, c.X.y, c.X.z, c.deltaUnits, deltaM, c.edgeSpanM, c.dLine, c.fadeW );
		}
	}

	if( validEdges > 0 )
	{
		if( !SndWall_CombineEdgePower( throughLoss, pRound, GetMaxLossDb(), mean ) )
		{
			return SndWall_Mean( sole, 1, mean );
		}
		wallEdgeFound++;
		return true;
	}

	// No clear diffracting edge within 96 units: through-wall loss alone.
	return SndWall_Mean( sole, 1, mean );
}

/*
========================
idSoundOcclusion::WallLeg

//puncho - CR3 (CR3-DESIGN D2): ResolveWalls' ray block from start to end: the placed statics gathered for the box of the two
ends, the centre ray and, when it counts a hit, either the three side rays (legacy) or D2's stateless Maekawa edge probes;
source is the end whose own faces within SND_WALL_OWN do not count. blocked: the centre ray counted a hit. True when
every ray held and mean is written
========================
*/
bool idSoundOcclusion::WallLeg( const idVec3& start, const idVec3& end, const idVec3& source, idRenderWorld* renderWorld,
								bool& blocked, float mean[2], const int kind )
{
	blocked = false;
	idVec3 direction = end - start;
	direction.Normalize();
	const bool d2Mode = ( wallRays == 2 && ( kind == SND_LEG_EDGE || ( kind == SND_LEG_FULL && wallEdge >= 2 ) ) );
	const float gatherPad = ( d2Mode ? Max( wallRadius, 96.0f ) : wallRadius ) + 4.0f;
	//puncho start - NPC: (C3) under the ways the shut doors whose box meets the leg's (grown as the statics') gathered once, for every
	// ray of it (TraceWallRay); past the gather's size, all of them. None while the ways are off: 187's rays
	GatherWallDoors( start, end, gatherPad );
	//puncho end
	// Segment-vs-padded-AABB static gather avoids 128-entry overflow on long diagonal legs.
	GatherWallStatics( start, end, gatherPad );
	float loss[4][2] = {};
	int hits;
	sndWallFirstRun_t firstRun;
	//puncho - NPC: (C2.2) the centre ray's part alone, for the straight carry a sound in P seeds
	const int centreStart = wallCounts[2];
	wallCentreFitted = false;
	const bool centreHeld = WallRay( start, end, source, renderWorld, loss[0], hits, d2Mode ? &firstRun : NULL );
	wallCentreTraces = wallCounts[2] - centreStart;
	if( !centreHeld ) { return false; }
	if( hits == 0 ) { return false; }
	blocked = true;
	wallCentreFitted = SndWall_Mean( loss, 1, wallCentreMean );
	// F2-09: skip D2 / side rays when centre through-loss is negligible (e.g., SURFTYPE_GRATE at 0.56/1.08 dB)
	if( loss[0][0] < 1.5f && loss[0][1] < 1.5f )
	{
		return SndWall_Mean( loss, 1, mean );
	}
	if( d2Mode )
	{
		if( firstRun.valid )
		{
			// F2-14: re-gather both statics and shut doors if a thick oblique wall lets Q/E2 reach past the initial gather pad.
			if( firstRun.t + 100.0f > gatherPad )
			{
				const float widePad = firstRun.t + 100.0f;
				wallMaxGatherPad = Max( wallMaxGatherPad, Min( widePad, 512.0f ) );
				GatherWallDoors( start, end, widePad );
				if( wallStatics )
				{
					GatherWallStatics( start, end, widePad );
				}
			}
			const int foundBefore = wallEdgeFound;
			const bool fitted = WallEdgeProbe( start, end, source, direction, firstRun, loss[0], renderWorld, mean );
			if( wallEdgeFound != foundBefore || ( hits == 1 && firstRun.t > 0.01f ) )
			{
				return fitted;
			}
			// Multi-obstacle (hits > 1) or unresolved sheet: fall through to Mode 1 side rays.
		}
		else
		{
			// Blocked solely by a shut door winding (no CM blocker): through-loss alone.
			return SndWall_Mean( loss, 1, mean );
		}
	}
	int count = 1;
	if( wallRays == 2 && kind != SND_LEG_CENTRE )	//puncho - NPC: (C2.2) a centre-only leg takes no side rays
	{
		if( !SndWall_Finite( wallRadius ) ) { return false; }
		idVec3 right = direction.Cross( idVec3( 0.0f, 0.0f, 1.0f ) );
		if( right.Normalize() < 0.01f ) { right.Set( 1.0f, 0.0f, 0.0f ); }
		const idVec3 up = right.Cross( direction );
		const idVec3 offsets[3] = { right * wallRadius, right * -wallRadius, up * wallRadius };
		for( int ray = 0; ray < 3; ray++ )
		{
			idVec3 ends[2] = { start, end };
			// Radius zero must not turn Translation into its point-contents special case.
			if( wallRadius > 0.0f )
			{
				for( int e = 0; e < 2; e++ )
				{
					trace_t offset;
					WallTrace( offset, ends[e], ends[e] + offsets[ray] );	//puncho - TE7g: so an end is not pushed through a static
					idVec3 moved = offset.endpos - ends[e];
					const float length = moved.Normalize();
					ends[e] += Max( 0.0f, length - SND_WALL_PULL ) * moved;
				}
			}
			if( !WallRay( ends[0], ends[1], source, renderWorld, loss[count], hits ) ) { return false; }
			count++;
		}
	}
	return SndWall_Mean( loss, count, mean );
}

/*
========================
idSoundOcclusion::ResolveWalls

//puncho - CR3 (CR3-DESIGN D2): the cvars (RefreshWalls), then WallLeg from the listener to the sound and the fit of build 179
(SndWall_Targets' two halves, bit for bit)
========================
*/
bool idSoundOcclusion::ResolveWalls( idSoundEmitterLocal& emitter )
{
	SND_OCC_MIXER_ONLY( sndCostScope_t cost( SND_COST_WALLS ); )		//puncho - NPC: (C's cost)
	const idSoundWorldLocal& world = *emitter.soundWorld;
	RefreshWalls( world );
	if( wallRays == 0 )
	{
		emitter.wallCacheFlags = 0;
		return false;
	}
	const idVec3& L = world.listener.pos;
	const idVec3& S = emitter.origin;
	idVec3 direction = S - L;
	const float distance = direction.Normalize();
	if( !SndWall_Finite( distance ) || distance <= SND_WALL_NEAR )
	{
		emitter.wallCacheFlags = 0;
		return false;
	}
	wallCounts[0]++;
	// Per-emitter cache for same-area emitters with distance-scaled spatial hysteresis (re-runs SndWall_Fit so live muffle/cutoff changes apply immediately).
	// P1-P2: small spatial hysteresis (2u near, 4u mid, 8u far) matches RouteLeg quantization so walking does not re-trace every blocked emitter on every frame.
	// F2-08: on a selective door toggle, emitters whose padded L..S box misses every changed door adopt the new serial without re-tracing.
	const float moveTol = ( distance < 128.0f ) ? 2.0f : ( ( distance < 512.0f ) ? 4.0f : 8.0f );
	const float moveTolSqr = moveTol * moveTol;
	bool wallCacheValid = !wallShow && ( emitter.wallCacheFlags & 1 ) != 0 && emitter.wallCacheOcc == this &&
		emitter.wallCacheStamp == wallMemoStamp &&
		( L - emitter.wallCacheL ).LengthSqr() <= moveTolSqr &&
		( S - emitter.wallCacheS ).LengthSqr() <= moveTolSqr;
	if( wallCacheValid && emitter.wallCacheShutSerial != wallMemoShutSerial )
	{
		if( !wallShutOverflow && emitter.wallCacheShutSerial == wallShutPrevSerial && wallShutNumChanged > 0 && acoustics != NULL )
		{
			idBounds eb;
			eb.Clear();
			eb.AddPoint( L );
			eb.AddPoint( S );
			eb.ExpandSelf( Max( Max( wallRadius, 128.0f ) + 10.0f, wallMaxGatherPad ) );
			const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
			for( int k = 0; k < wallShutNumChanged; k++ )
			{
				if( portalEdges[wallShutChangedEdges[k]].bounds.IntersectsBounds( eb ) )
				{
					wallCacheValid = false;
					break;
				}
			}
			if( wallCacheValid )
			{
				emitter.wallCacheShutSerial = wallMemoShutSerial;
			}
		}
		else
		{
			wallCacheValid = false;
		}
	}
	if( wallCacheValid )
	{
		const bool blocked = ( emitter.wallCacheFlags & 4 ) != 0;
		const bool fitted = ( emitter.wallCacheFlags & 2 ) != 0;
		wallCounts[1] += blocked ? 1 : 0;
		wallCentreFitted = ( emitter.wallCacheFlags & 8 ) != 0;
		wallCentreMean[0] = emitter.wallCacheCentreMean[0];
		wallCentreMean[1] = emitter.wallCacheCentreMean[1];
		wallCentreTraces = emitter.wallCacheCentreTraces;
		if( fitted )
		{
			SndWall_Fit( emitter.wallCacheMean, GetMuffle(), GetMinCutoff(), emitter.portalLossDb, emitter.portalOcclusion );
		}
		return true;
	}
	bool blocked;
	float mean[2] = { 0.0f, 0.0f };
	const int fullKind = ( wallRays == 2 && wallEdge >= 2 ) ? SND_LEG_EDGE : SND_LEG_FULL;
	const bool fitted = WallLeg( L, S, S, world.renderWorld, blocked, mean, fullKind );
	wallCounts[1] += blocked ? 1 : 0;
	if( fitted )
	{
		SndWall_Fit( mean, GetMuffle(), GetMinCutoff(), emitter.portalLossDb, emitter.portalOcclusion );
	}
	emitter.wallCacheOcc = this;
	emitter.wallCacheL = L;
	emitter.wallCacheS = S;
	emitter.wallCacheStamp = wallMemoStamp;
	emitter.wallCacheShutSerial = wallMemoShutSerial;
	emitter.wallCacheMean[0] = fitted ? mean[0] : 0.0f;
	emitter.wallCacheMean[1] = fitted ? mean[1] : 0.0f;
	emitter.wallCacheCentreMean[0] = wallCentreFitted ? wallCentreMean[0] : 0.0f;
	emitter.wallCacheCentreMean[1] = wallCentreFitted ? wallCentreMean[1] : 0.0f;
	emitter.wallCacheCentreTraces = ( uint16 )Min( Max( wallCentreTraces, 0 ), 65535 );
	emitter.wallCacheFlags = ( uint8 )( 1 | ( fitted ? 2 : 0 ) | ( blocked ? 4 : 0 ) | ( wallCentreFitted ? 8 : 0 ) );
	return true;
}

//puncho start - CR3 (CR3-DESIGN D1 to D3, D6; DR-772)
/*
========================
idSoundOcclusion::RouteLeg

DR-772 (3), fallback (b): WallLeg from start to end with end its source (both legs' rule), answered from the memo when an entry
of this stamp holds the same two ends (model 0 and the placed statics never move); drawn rays (s_occlusionShowRays) always
trace. Its traces count in legCounts, not wallCounts. True when mean is written (WallLeg's result, the memo's or the carry's).
//puncho - CR3 r1: the ends' set of 4 ways (AXCR-P-2), its way made the most recently used. A miss under the budget (AXCR-P-1):
a leg carry holds no result for (new) traces at once when starting, outside the budget, else while this update's budget
traces are under it; a held (moved) leg traces once its age reaches legGate and its last count fits what is left of half
the budget, or nothing was traced yet (a leg over half still gets its turn as the oldest). Any other waits (legCounts[4]):
mean is its carry's, a new leg's none. carry takes every result this update gives
========================
*/
int idSoundOcclusion::RouteLeg( const idVec3& start, const idVec3& end, idRenderWorld* renderWorld, const bool starting,
								sndRouteLeg_t& carry, float mean[2], const int kind, const int grant )
{
	// Quantize memo endpoints (4 u near, 8 u far) so walking gets high memo cache hit rates instead of missing on 0.001 u float drift.
	// F2-07: also support exact-endpoint memo keys so un-snappable portal/wall legs cache cleanly instead of re-tracing forever.
	const float distSqr = ( end - start ).LengthSqr();
	const float qGrid = ( distSqr < 256.0f * 256.0f ) ? 4.0f : 8.0f;
	const float invQ = 1.0f / qGrid;
	const float exactEnds[6] = { start.x, start.y, start.z, end.x, end.y, end.z };
	const float qEnds[6] = {
		floorf( start.x * invQ + 0.5f ) * qGrid, floorf( start.y * invQ + 0.5f ) * qGrid, floorf( start.z * invQ + 0.5f ) * qGrid,
		floorf( end.x * invQ + 0.5f ) * qGrid, floorf( end.y * invQ + 0.5f ) * qGrid, floorf( end.z * invQ + 0.5f ) * qGrid
	};
	auto MemoHashSet = [&]( const float e[6], uint32& outHash, sndWallLegMemo_t*& outSet )
	{
		uint32 h = 2166136261u;
		const byte* bytes = ( const byte* )e;
		for( int i = 0; i < 6 * ( int )sizeof( float ); i++ )
		{
			h = ( h ^ bytes[i] ) * 16777619u;
		}
		//puncho - NPC: (C2.2) and the leg's kind (0 CR3's full leg: its hash as before), held in fitted's bits above the first
		h = ( kind != SND_LEG_FULL ) ? ( h ^ ( uint32 )kind ) * 16777619u : h;
		outHash = h;
		outSet = &wallMemo[ ( h & ( SND_WALL_MEMO_SETS - 1 ) ) * SND_WALL_MEMO_WAYS ];
	};
	auto ProbeMemo = [&]( const float e[6], const sndWallLegMemo_t* s ) -> int
	{
		for( int w = 0; w < SND_WALL_MEMO_WAYS && !wallShow; w++ )
		{
			if( s[w].stamp == wallMemoStamp && ( s[w].fitted >> 1 ) == ( uint8 )kind && memcmp( s[w].ends, e, 6 * sizeof( float ) ) == 0 )
			{
				return w;
			}
		}
		return -1;
	};
	uint32 exactHash = 0, qHash = 0;
	sndWallLegMemo_t* exactSet = NULL;
	sndWallLegMemo_t* qSet = NULL;
	MemoHashSet( exactEnds, exactHash, exactSet );
	sndWallLegMemo_t* set = exactSet;
	uint32 hash = exactHash;
	int way = ProbeMemo( exactEnds, exactSet );
	const bool exactDiffers = ( memcmp( exactEnds, qEnds, sizeof( exactEnds ) ) != 0 );
	if( way < 0 && exactDiffers )
	{
		MemoHashSet( qEnds, qHash, qSet );
		way = ProbeMemo( qEnds, qSet );
		if( way >= 0 )
		{
			set = qSet;
			hash = qHash;
		}
	}
	else if( !exactDiffers )
	{
		qHash = exactHash;
		qSet = exactSet;
	}
	// B1: carry is held only when its recorded kind matches the requested kind (prevents 1-ray/4-ray mismatch & budget corruption).
	const bool kindMatch = ( carry.fitted >> 1 ) == ( uint8 )kind;
	bool held = carry.update != 0 && carry.update >= legValidFrom && kindMatch;
	// P1-M6: invalidate carries traced before a selective door toggle whose expanded AABB intersects a toggled door
	if( held && wallShutLastNum > 0 && carry.update < wallShutUpdate && acoustics != NULL )
	{
		idBounds lb;
		lb.Clear();
		lb.AddPoint( start );
		lb.AddPoint( end );
		lb.ExpandSelf( Max( Max( wallRadius, 128.0f ) + 10.0f, wallMaxGatherPad ) );
		const sndPortalEdge_t* portalEdges = acoustics->GetEdges();
		for( int k = 0; k < wallShutLastNum; k++ )
		{
			if( portalEdges[wallShutLastEdges[k]].bounds.IntersectsBounds( lb ) )
			{
				carry.update = 0;
				held = false;
				break;
			}
		}
	}
	//puncho start - CR3 r2 (AXCR-O-8, AXCR-P-5): a starting voice's leg traces at once, outside the budget, unless its carry was
	// seen in the previous update (pad, //puncho - CR3 r3: seen: the leg update of its last lookup, a hit, a trace or a deferral): an idle emitter's
	// carry is its last sound's, another origin and ear
	//puncho - CR3 r3 (AXCR-P-10 = AXCR-O-11, DR-779): the 16-bit seen word in place of the byte (no wrap at 256 updates)
	//puncho - CR3 r4 (AXCR-O-12 = AXCR-P-12, DR-783): the seen word from seenClock, which BeginFrame advances every armed
	// update: legUpdate stands still while no sound resolves legs, so after a silent idle a restart read "seen last update"
	const bool exempt = starting && !( held && carry.seen == ( uint16 )( seenClock - 1u ) );
	legCounts[5] += ( way < 0 && !held && grant < 0 ) ? 1 : 0;
	carry.seen = ( uint16 )seenClock;
	//puncho end
	//puncho start - NPC: (C6) a straight leg's turn is the plan's (PlanStraightLegs): granted it traces while its estimate fits its budget.
	if( grant >= 0 && way < 0 && !wallShow && !exempt && straightBudget > 0 )
	{
		const int defaultEst = ( kind == SND_LEG_CENTRE ) ? 5 : ( ( kind == SND_LEG_EDGE ) ? 29 : 16 );
		const int estimate = held ? Max( ( int )carry.traces, 1 ) : defaultEst;
		const bool trace = grant > 0 && ( straightBudgetTraces == 0 || straightBudgetTraces + estimate <= straightBudget );
		if( !trace )
		{
			waysCounts[SND_WAYS_COUNT_WAITING]++;
			mean[0] = carry.mean[0];
			mean[1] = carry.mean[1];
			return held ? ( ( ( carry.fitted & 1 ) != 0 ) ? SND_LEG_LOSS : SND_LEG_CLEAR ) : SND_LEG_NONE;
		}
	}
	//puncho end
	if( grant < 0 && way < 0 && legBudget > 0 && !wallShow && !exempt )
	{
		bool trace = legBudgetTraces < legBudget;
		if( held )
		{
			const bool aged = legUpdate - carry.update >= ( uint32 )legGate;
			trace = aged && ( legBudgetTraces == 0 || legBudgetTraces + carry.traces <= legBudget / 2 );
			legRefused = legRefused || ( aged && !trace );
		}
		if( !trace )
		{
			legCounts[4]++;
			//puncho start - CR3 r2 (AXCR-O-7): the queue as ListWallRays shows it: the oldest moved leg waiting, and the distinct
			// moved legs waiting (a leg shared by several emitters' routes is one)
			if( held )
			{
				legOldest = Max( legOldest, ( int )( legUpdate - carry.update ) );
				int w = 0;
				while( w < legWaiting && legWaitHash[w] != hash )
				{
					w++;
				}
				if( w == legWaiting && legWaiting < SND_LEG_WAIT_MAX )
				{
					legWaitHash[legWaiting++] = hash;
				}
			}
			//puncho end
			mean[0] = carry.mean[0];
			mean[1] = carry.mean[1];
			// B7: mask bit 0 only (upper bits store kind).
			return held ? ( ( ( carry.fitted & 1 ) != 0 ) ? SND_LEG_LOSS : SND_LEG_CLEAR ) : SND_LEG_NONE;
		}
	}
	if( way >= 0 )
	{
		legCounts[3] += ( grant < 0 ) ? 1 : 0;		//puncho - NPC: CR3's counts are its legs'
		mean[0] = set[way].mean[0];
		mean[1] = set[way].mean[1];
	}
	else
	{
		const int traces = wallCounts[2];
		const int statics = wallCounts[3];
		const int ptsBefore = wallPointTests;
		bool blocked;
		// Trace snapped grid-cell centers when both exact and snapped ends are in mutually visible air (F2-13);
		// otherwise trace exact ends and store under exactEnds so stationary un-snappable legs still cache (F2-07).
		const bool storeMemo = !wallShow;
		idVec3 traceStart = start;
		idVec3 traceEnd = end;
		const float* storeEnds = exactEnds;
		set = exactSet;
		if( storeMemo && exactDiffers )
		{
			const idVec3 qStart( qEnds[0], qEnds[1], qEnds[2] );
			const idVec3 qEnd( qEnds[3], qEnds[4], qEnds[5] );
			const bool sameStart = qStart.Compare( start, 0.01f );
			const bool sameEnd = qEnd.Compare( end, 0.01f );
			bool snappedOk = true;
			if( !sameStart || !sameEnd )
			{
				GatherWallStatics( start, end, qGrid + 2.0f );
				trace_t link;
				if( !sameStart && ( !WallAir( start ) || !WallAir( qStart ) || !WallVisible( link, start, qStart ) ) )
				{
					snappedOk = false;
				}
				if( snappedOk && !sameEnd && ( !WallAir( end ) || !WallAir( qEnd ) || !WallVisible( link, end, qEnd ) ) )
				{
					snappedOk = false;
				}
			}
			if( snappedOk )
			{
				traceStart = qStart;
				traceEnd = qEnd;
				storeEnds = qEnds;
				set = qSet;
			}
		}
		const bool fitted = WallLeg( traceStart, traceEnd, traceEnd, renderWorld, blocked, mean, kind );
		const int made = wallCounts[2] - traces;
		const int ptsMade = wallPointTests - ptsBefore;
		const int budgetCost = made + ( ptsMade + 3 ) / 4;
		if( grant < 0 )
		{
			legCounts[0]++;
			legCounts[1] += blocked ? 1 : 0;
			legCounts[2] += made;
			legBudgetTraces += exempt ? 0 : budgetCost;	//puncho - CR3 r2 (AXCR-P-5)
		}
		else
		{
			//puncho - NPC: (C6) the straight legs' own counts and budget
			waysCounts[SND_WAYS_COUNT_TRACED]++;
			waysCounts[SND_WAYS_COUNT_TRACES] += made;
			waysCounts[SND_WAYS_COUNT_EXEMPT] += exempt ? 1 : 0;
			straightBudgetTraces += exempt ? 0 : budgetCost;
		}
		wallCounts[2] = traces;
		wallCounts[3] = statics;
		if( !fitted )
		{
			mean[0] = mean[1] = 0.0f;
		}
		if( storeMemo )
		{
			// a way of an old stamp, else the set's least recently used
			for( int w = 0; w < SND_WALL_MEMO_WAYS && way < 0; w++ )
			{
				way = ( set[w].stamp != wallMemoStamp ) ? w : way;
			}
			for( int w = 0; w < SND_WALL_MEMO_WAYS && way < 0; w++ )
			{
				way = ( set[w].rank == SND_WALL_MEMO_WAYS - 1 ) ? w : way;
			}
			sndWallLegMemo_t& memo = set[way];
			memcpy( memo.ends, storeEnds, 6 * sizeof( float ) );
			memo.mean[0] = mean[0];
			memo.mean[1] = mean[1];
			memo.stamp = wallMemoStamp;
			memo.traces = ( uint16 )Min( budgetCost, 65535 );
			memo.fitted = ( uint8 )( ( fitted ? 1 : 0 ) | ( kind << 1 ) );	//puncho - NPC: (C2.2) the kind above the result
		}
		else
		{
			carry.mean[0] = mean[0];
			carry.mean[1] = mean[1];
			carry.update = legUpdate;
			carry.traces = ( uint8 )Min( budgetCost, 255 );
			carry.fitted = ( uint8 )( ( fitted ? 1 : 0 ) | ( kind << 1 ) );
			return fitted ? SND_LEG_LOSS : SND_LEG_CLEAR;
		}
	}
	const uint8 rank = set[way].rank;	// the ways' ranks stay 0 to 3, each once (RefreshWalls ranks them by their order)
	for( int w = 0; w < SND_WALL_MEMO_WAYS; w++ )
	{
		if( set[w].rank < rank )
		{
			set[w].rank++;
		}
	}
	set[way].rank = 0;
	carry.mean[0] = mean[0];
	carry.mean[1] = mean[1];
	carry.update = legUpdate;
	carry.traces = ( uint8 )Min( ( int )set[way].traces, 255 );	//puncho - CR3 r3 (AXCR-P-10): a byte, held (a leg traces at most 74)
	carry.fitted = set[way].fitted;
	return ( ( set[way].fitted & 1 ) != 0 ) ? SND_LEG_LOSS : SND_LEG_CLEAR;	//puncho - NPC: (C2.2) held: clear or loss
}

/*
========================
idSoundOcclusion::RouteHeard

D6 (DR-772 reading 1): false when the route's low-band loss without legs leaves the dry at or under -60 dB, such a route
is not traced. //puncho - CR3 r1 (AXCR-O-2): every occluded positional channel's dry, each by its own curve, range and gain
(gainDb, ResolveEmitter's): under the law its gain + B( I T )( p ) less the loss (p at least the straight metres; none at or
past the channel's range), the stock curve's otherwise. No such channel: false. Evaluations only, no trace
========================
*/
bool idSoundOcclusion::RouteHeard( const idSoundEmitterLocal& emitter, const float gainDb[], const float distance, const float lowDb ) const
{
	const float metres = distance * DOOM_TO_METERS;
	const bool energy = ( emitter.soundWorld->distanceLaw != SND_DISTANCE_MODE_STOCK );
	const double pM = Max( ( double )metres, ( double )emitter.directDistance );
	for( int i = 0; i < emitter.channels.Num(); i++ )
	{
		const idSoundChannel* chan = emitter.channels[i];
		if( ( chan->parms.soundShaderFlags & ( SSF_GLOBAL | SSF_NO_OCCLUSION ) ) != 0 )
		{
			continue;
		}
		if( energy )
		{
			sndDistanceEval_t e;
			if( pM < ( double )chan->routeRangeM && SndDistance_Evaluate( SND_DISTANCE_MODE_ENERGY, chan->distance, pM, false, e, false ) &&
					!e.exactZero && gainDb[i] + 6.0 * log2( e.amplitude ) - lowDb > SND_DLROUTE_FLOOR_DB )
			{
				return true;
			}
		}
		else if( gainDb[i] + SoundDistanceDB( metres, chan->parms.minDistance, chan->parms.maxDistance ) - lowDb > SND_DLROUTE_FLOOR_DB )
		{
			return true;
		}
	}
	return false;
}

/*
========================
idSoundOcclusion::RouteLegs

D1 to D3: a kept route's first leg (mask 1: its exit point, moved SND_LEG_MOVE toward the sound, to the sound) and last leg
(mask 2: the listener to lastPoint), each over SND_WALL_NEAR, through RouteLeg; each adds to loss (before the clamp) past
its portal's bend: bendAt at point, the same for lastPoint on one hop, else the bend the flood made at lastPoint, its hop-2
label's turn from the root's direction (ExtendTo's call again on the same two labels). Legs between portals are not traced.
//puncho - CR3 r1 (DR-775): the side rays on every route again (fallback a dropped). (AXCR-P-1) the route's legs carry in the
emitter's entry of its exit and root edges (the hop-1 label's exit edge), else in the entry no route of this update holds
(held, a bit an entry) whose legs are the oldest, emptied first; starting: RouteLeg's
========================
*/
void idSoundOcclusion::RouteLegs( idSoundEmitterLocal& emitter, const sndOccLabel_t& label, const idVec3& point,
								  const idVec3& lastPoint, const float bendAt[3], const int mask, const bool starting, int& held, float loss[3] )
{
	SND_OCC_MIXER_ONLY( sndCostScope_t cost( SND_COST_LEGS ); )		//puncho - NPC: (C's cost)
	const idSoundWorldLocal& world = *emitter.soundWorld;
	const sndOccLabel_t* root = &label;
	while( root->hops > 1 )
	{
		root = &labels[ root->parent ];
	}
	int slot = -1;
	for( int k = 0; k < 3 && slot < 0; k++ )
	{
		const sndRouteLegCarry_t& c = emitter.legCarry[k];
		slot = ( ( held & BIT( k ) ) == 0 && c.exitEdge == label.exitEdge && c.rootEdge == root->exitEdge ) ? k : slot;
	}
	//puncho start - CR3 r2 (AXCR-O-8): only the root edge changed (his area; an area settles one label per exit edge, so the exit
	// edge is the route's own in an update): the first leg, which barely depends on his area, keeps its carry and plays it as
	// a moved leg until its turn; the last leg's is cleared, a new leg
	for( int k = 0; k < 3 && slot < 0; k++ )
	{
		sndRouteLegCarry_t& c = emitter.legCarry[k];
		if( ( held & BIT( k ) ) == 0 && c.exitEdge == label.exitEdge )
		{
			slot = k;
			c.rootEdge = root->exitEdge;
			memset( &c.leg[1], 0, sizeof( c.leg[1] ) );
		}
	}
	//puncho end
	if( slot < 0 )
	{
		uint32 oldest = 0;
		for( int k = 0; k < 3; k++ )
		{
			const sndRouteLegCarry_t& c = emitter.legCarry[k];
			const uint32 newest = Max( c.leg[0].update, c.leg[1].update );
			if( ( held & BIT( k ) ) == 0 && ( slot < 0 || newest < oldest ) )
			{
				slot = k;
				oldest = newest;
			}
		}
		assert( slot >= 0 );	// at most 3 routes an update
		memset( &emitter.legCarry[slot], 0, sizeof( emitter.legCarry[slot] ) );
		emitter.legCarry[slot].exitEdge = label.exitEdge;
		emitter.legCarry[slot].rootEdge = root->exitEdge;
	}
	held |= BIT( slot );
	sndRouteLegCarry_t& carry = emitter.legCarry[slot];
	float mean[2];
	const int fullKind = ( wallRays == 2 && wallEdge >= 2 ) ? SND_LEG_EDGE : SND_LEG_FULL;
	if( ( mask & 1 ) != 0 )
	{
		idVec3 toSound = emitter.origin - point;
		const float length = toSound.Normalize();
		if( SndWall_Finite( length ) && length > SND_WALL_NEAR &&
				RouteLeg( point + SND_LEG_MOVE * toSound, emitter.origin, world.renderWorld, starting, carry.leg[0], mean, fullKind ) == SND_LEG_LOSS )
		{
			SndLeg_Add( mean, bendAt, loss );
		}
	}
	if( ( mask & 2 ) != 0 )
	{
		const float length = ( lastPoint - world.listener.pos ).Length();
		if( SndWall_Finite( length ) && length > SND_WALL_NEAR &&
				RouteLeg( world.listener.pos, lastPoint, world.renderWorld, starting, carry.leg[1], mean, fullKind ) == SND_LEG_LOSS )
		{
			float bendLast[3] = { bendAt[0], bendAt[1], bendAt[2] };
			if( label.hops > 1 )
			{
				const sndOccLabel_t* at = &label;
				while( at->hops > 2 )
				{
					at = &labels[ at->parent ];
				}
				const sndOccLabel_t& root = labels[ at->parent ];
				bendLast[0] = bendLast[1] = bendLast[2] = 0.0f;
				if( ( at->point - root.point ).Length() >= SND_OCC_MIN_SEGMENT )
				{
					Bend( at->dirOut, root.dirOut, bendLast );
				}
			}
			SndLeg_Add( mean, bendLast, loss );
		}
	}
}
//puncho end

/*
========================
idSoundOcclusion::ListWallRays

The command runs between updates on the main thread, so these counts are complete.
A frame with no call leaves a stale stamp and prints zero instead.
========================
*/
void idSoundOcclusion::ListWallRays( const idSoundWorldLocal& world )
{
	const idSoundOcclusion* wall = world.occlusion;
	const bool read = wall != NULL && wall->wallUpdateUs != 0;
	const bool current = read && wall->wallUpdateUs == world.smoothLastUpdateUs;
	//puncho - TE7g: and the traces a static answered (with rule C's closing traces into one, a miss too: AXTE7G-O-6), only with
	// s_acousticWallStatics on and statics placed (as read)
	//puncho - CR3: and the route legs (traced, blocked, their traces, answered by the memo) while s_occlusionRouteWalls is on;
	//puncho - CR3 r1 (AXCR-P-1): and those the trace budget deferred
	//puncho - CR3 r2 (AXCR-O-7, AXCR-O-8): and the new legs (memo misses with no carry), the distinct moved legs deferred and
	// the oldest of them (updates since its carry was traced or answered)
	common->Printf( "wall rays %d edge %d radius %.6g scale %.6g%s emitters %d blocked %d traces %d%s%s%s\n",
		read ? wall->wallRays : s_occlusionRays.GetInteger(),
		read ? wall->wallEdge : s_occlusionEdge.GetInteger(),
		read ? wall->wallRadius : s_occlusionRayRadius.GetFloat(),
		read ? wall->wallScale : s_occlusionWallScale.GetFloat(), read ? " (as read)" : " (not read)",
		current ? wall->wallCounts[0] : 0, current ? wall->wallCounts[1] : 0, current ? wall->wallCounts[2] : 0,
		( read && wall->wallStatics ) ? va( " statics %d", current ? wall->wallCounts[3] : 0 ) : "",
		( read && wall->wallEdge >= 2 ) ? va( " edgePts %d probes %d checks %d found %d",
				current ? wall->wallPointTests : 0, current ? wall->wallEdgeProbes : 0,
				current ? wall->wallEdgeChecks : 0, current ? wall->wallEdgeFound : 0 ) : "",
		( s_occlusionRouteWalls.GetInteger() != 0 ) ? va( " legs %d blocked %d traces %d memo %d deferred %d new %d waiting %d oldest %d",
				current ? wall->legCounts[0] : 0, current ? wall->legCounts[1] : 0, current ? wall->legCounts[2] : 0,
				current ? wall->legCounts[3] : 0, current ? wall->legCounts[4] : 0, current ? wall->legCounts[5] : 0,
				current ? wall->legWaiting : 0, current ? wall->legOldest : 0 ) : "" );
}

#endif // USE_SOUND_MIXER
