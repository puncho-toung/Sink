/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2016 Robert Beckebans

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

#include "RenderCommon.h"
#include "Model_local.h"
#include "TraceSkinCache.h"

/*
===================
idRenderWorldLocal::NumAreas
===================
*/
int idRenderWorldLocal::NumAreas() const
{
	return numPortalAreas;
}

/*
===================
idRenderWorldLocal::NumPortalsInArea
===================
*/
int idRenderWorldLocal::NumPortalsInArea( int areaNum )
{
	portalArea_t*	area;
	int				count;
	portal_t*		portal;

	if( areaNum >= numPortalAreas || areaNum < 0 )
	{
		common->Error( "idRenderWorld::NumPortalsInArea: bad areanum %i", areaNum );
	}
	area = &portalAreas[areaNum];

	count = 0;
	for( portal = area->portals; portal; portal = portal->next )
	{
		count++;
	}
	return count;
}

/*
===================
idRenderWorldLocal::GetPortal
===================
*/
exitPortal_t idRenderWorldLocal::GetPortal( int areaNum, int portalNum )
{
	portalArea_t*	area;
	int				count;
	portal_t*		portal;
	exitPortal_t	ret;

	if( areaNum > numPortalAreas )
	{
		common->Error( "idRenderWorld::GetPortal: areaNum > numAreas" );
	}
	area = &portalAreas[areaNum];

	count = 0;
	for( portal = area->portals; portal; portal = portal->next )
	{
		if( count == portalNum )
		{
			ret.areas[0] = areaNum;
			ret.areas[1] = portal->intoArea;
			ret.w = portal->w;
			ret.blockingBits = portal->doublePortal->blockingBits;
			ret.portalHandle = portal->doublePortal - doublePortals + 1;
			return ret;
		}
		count++;
	}

	common->Error( "idRenderWorld::GetPortal: portalNum > numPortals" );

	memset( &ret, 0, sizeof( ret ) );
	return ret;
}

/*
===================
RB: idRenderWorldLocal::AreaBounds
===================
*/
idBounds idRenderWorldLocal::AreaBounds( int areaNum ) const
{
	if( areaNum < 0 || areaNum > numPortalAreas )
	{
		common->Error( "idRenderWorld::GetPortal: areaNum > numAreas" );
	}

	portalArea_t* area = &portalAreas[areaNum];

	return area->globalBounds;
}

/*
===============
idRenderWorldLocal::PointInAreaNum

Will return -1 if the point is not in an area, otherwise
it will return 0 <= value < tr.world->numPortalAreas
===============
*/
int idRenderWorldLocal::PointInArea( const idVec3& point ) const
{
	areaNode_t*	node;
	int			nodeNum;
	float		d;

	node = areaNodes;
	if( !node )
	{
		return -1;
	}
	while( 1 )
	{
		d = point * node->plane.Normal() + node->plane[3];
		if( d > 0 )
		{
			nodeNum = node->children[0];
		}
		else
		{
			nodeNum = node->children[1];
		}
		if( nodeNum == 0 )
		{
			return -1;		// in solid
		}
		if( nodeNum < 0 )
		{
			nodeNum = -1 - nodeNum;
			if( nodeNum >= numPortalAreas )
			{
				common->Error( "idRenderWorld::PointInArea: area out of range" );
			}
			return nodeNum;
		}
		node = areaNodes + nodeNum;
	}

	return -1;
}

/*
===================
idRenderWorldLocal::BoundsInAreas_r
===================
*/
void idRenderWorldLocal::BoundsInAreas_r( int nodeNum, const idBounds& bounds, int* areas, int* numAreas, int maxAreas ) const
{
	int side, i;
	areaNode_t* node;

	do
	{
		if( nodeNum < 0 )
		{
			nodeNum = -1 - nodeNum;

			for( i = 0; i < ( *numAreas ); i++ )
			{
				if( areas[i] == nodeNum )
				{
					break;
				}
			}
			if( i >= ( *numAreas ) && ( *numAreas ) < maxAreas )
			{
				areas[( *numAreas )++] = nodeNum;
			}
			return;
		}

		node = areaNodes + nodeNum;

		side = bounds.PlaneSide( node->plane );
		if( side == PLANESIDE_FRONT )
		{
			nodeNum = node->children[0];
		}
		else if( side == PLANESIDE_BACK )
		{
			nodeNum = node->children[1];
		}
		else
		{
			if( node->children[1] != 0 )
			{
				BoundsInAreas_r( node->children[1], bounds, areas, numAreas, maxAreas );
				if( ( *numAreas ) >= maxAreas )
				{
					return;
				}
			}
			nodeNum = node->children[0];
		}
	}
	while( nodeNum != 0 );

	return;
}

/*
===================
idRenderWorldLocal::BoundsInAreas

  fills the *areas array with the number of the areas the bounds are in
  returns the total number of areas the bounds are in
===================
*/
int idRenderWorldLocal::BoundsInAreas( const idBounds& bounds, int* areas, int maxAreas ) const
{
	int numAreas = 0;

	assert( areas );
	assert( bounds[0][0] <= bounds[1][0] && bounds[0][1] <= bounds[1][1] && bounds[0][2] <= bounds[1][2] );

	// Sink Render Bridge fast-path: synthetic single-area world bypasses < 1e4f BSP assert
	if( numPortalAreas == 1 && numAreaNodes == 0 && areaNodes != NULL )
	{
		if( maxAreas > 0 )
		{
			areas[0] = 0;
			return 1;
		}
		return 0;
	}

	assert( bounds[1][0] - bounds[0][0] < 1e4f && bounds[1][1] - bounds[0][1] < 1e4f && bounds[1][2] - bounds[0][2] < 1e4f );

	if( !areaNodes )
	{
		return numAreas;
	}
	BoundsInAreas_r( 0, bounds, areas, &numAreas, maxAreas );
	return numAreas;
}

/*
================
idRenderWorldLocal::GuiTrace

checks a ray trace against any gui surfaces in an entity, returning the
fraction location of the trace on the gui surface, or -1,-1 if no hit.
this doesn't do any occlusion testing, simply ignoring non-gui surfaces.
start / end are in global world coordinates.
================
*/
guiPoint_t idRenderWorldLocal::GuiTrace( qhandle_t entityHandle, const idVec3 start, const idVec3 end ) const
{
	guiPoint_t	pt;
	pt.x = pt.y = -1;
	pt.guiId = 0;

	if( ( entityHandle < 0 ) || ( entityHandle >= entityDefs.Num() ) )
	{
		common->Printf( "idRenderWorld::GuiTrace: invalid handle %i\n", entityHandle );
		return pt;
	}

	idRenderEntityLocal* def = entityDefs[entityHandle];
	if( def == NULL )
	{
		common->Printf( "idRenderWorld::GuiTrace: handle %i is NULL\n", entityHandle );
		return pt;
	}

	idRenderModel* model = def->parms.hModel;
	if( model == NULL || model->IsDynamicModel() != DM_STATIC || def->parms.callback != NULL )
	{
		return pt;
	}

	// transform the points into local space
	idVec3 localStart, localEnd;
	R_GlobalPointToLocal( def->modelMatrix, start, localStart );
	R_GlobalPointToLocal( def->modelMatrix, end, localEnd );

	for( int i = 0; i < model->NumSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );

		const srfTriangles_t* tri = surf->geometry;
		if( tri == NULL )
		{
			continue;
		}

		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );
		if( shader == NULL )
		{
			continue;
		}
		// only trace against gui surfaces
		if( !shader->HasGui() )
		{
			continue;
		}

		localTrace_t local = R_LocalTrace( localStart, localEnd, 0.0f, tri );
		if( local.fraction < 1.0f )
		{
			idVec3 origin, axis[3];

			R_SurfaceToTextureAxis( tri, origin, axis );
			const idVec3 cursor = local.point - origin;

			float axisLen[2];
			axisLen[0] = axis[0].Length();
			axisLen[1] = axis[1].Length();

			pt.x = ( cursor * axis[0] ) / ( axisLen[0] * axisLen[0] );
			pt.y = ( cursor * axis[1] ) / ( axisLen[1] * axisLen[1] );
			pt.guiId = shader->GetEntityGui();

			return pt;
		}
	}

	return pt;
}

/*
===================
R_TransformTraceToModelLocal / R_TransformLocalNormalToWorld

Handles orthogonal scaled refEnt->axis (S * R) without transpose-inverting scale or
emitting non-unit normals in ModelTrace / Trace. Fast-path untouched for unit axes.
===================
*/
static void R_PrepareScaledTrace( const idMat3& axis, const idVec3& origin, const idVec3& start, const idVec3& end, float radius,
								  float modelMatrix[16], idVec3& localStart, idVec3& localEnd, float& localRadius,
								  bool& outScaled, idVec3& outInvRowLenSqr )
{
	R_AxisToModelMatrix( axis, origin, modelMatrix );
	R_GlobalPointToLocal( modelMatrix, start, localStart );
	R_GlobalPointToLocal( modelMatrix, end, localEnd );
	localRadius = radius;
	outScaled = false;
	outInvRowLenSqr.Set( 1.0f, 1.0f, 1.0f );

	const float lenSqr0 = axis[0].LengthSqr();
	const float lenSqr1 = axis[1].LengthSqr();
	const float lenSqr2 = axis[2].LengthSqr();
	if( ( idMath::Fabs( lenSqr0 - 1.0f ) > 1e-4f || idMath::Fabs( lenSqr1 - 1.0f ) > 1e-4f || idMath::Fabs( lenSqr2 - 1.0f ) > 1e-4f ) &&
		lenSqr0 > 1e-6f && lenSqr1 > 1e-6f && lenSqr2 > 1e-6f )
	{
		outScaled = true;
		outInvRowLenSqr.Set( 1.0f / lenSqr0, 1.0f / lenSqr1, 1.0f / lenSqr2 );
		localStart.x *= outInvRowLenSqr.x;
		localStart.y *= outInvRowLenSqr.y;
		localStart.z *= outInvRowLenSqr.z;
		localEnd.x *= outInvRowLenSqr.x;
		localEnd.y *= outInvRowLenSqr.y;
		localEnd.z *= outInvRowLenSqr.z;
		if( radius > 0.0f )
		{
			const float minLenSqr = Min( lenSqr0, Min( lenSqr1, lenSqr2 ) );
			localRadius = radius * idMath::InvSqrt( minLenSqr );
		}
	}
}

static ID_INLINE idVec3 R_TransformLocalNormalToWorld( const idVec3& localNormal, const idMat3& axis, bool scaled, const idVec3& invRowLenSqr )
{
	if( !scaled )
	{
		return localNormal * axis;
	}
	idVec3 worldNormal = idVec3( localNormal.x * invRowLenSqr.x, localNormal.y * invRowLenSqr.y, localNormal.z * invRowLenSqr.z ) * axis;
	if( worldNormal.Normalize() == 0.0f )
	{
		worldNormal = localNormal * axis;
		worldNormal.Normalize();
	}
	return worldNormal;
}

/*
===================
R_RaySegmentIntersectsBounds

WP-CQ3: Conservative slab test for local segment start + t * (end - start), t in [0, maxFraction],
against bounds expanded by a scale-aware + radius margin. Returns true on cleared/non-finite bounds.
===================
*/
static ID_INLINE bool R_RaySegmentIntersectsBounds( const idVec3& start, const idVec3& end,
													const idBounds& bounds, const float margin,
													const float maxFraction )
{
	if( bounds.IsCleared() || !std::isfinite( margin ) || !std::isfinite( maxFraction ) )
	{
		return true;
	}
	float tmin = 0.0f;
	float tmax = maxFraction;
	if( tmax < 0.0f )
	{
		return false;
	}
	for( int axis = 0; axis < 3; axis++ )
	{
		const float bmin = bounds[0][axis] - margin;
		const float bmax = bounds[1][axis] + margin;
		const float s = start[axis];
		const float d = end[axis] - s;
		if( !std::isfinite( bmin ) || !std::isfinite( bmax ) || !std::isfinite( s ) || !std::isfinite( d ) )
		{
			return true;
		}
		if( idMath::Fabs( d ) < 1e-12f )
		{
			const float segEnd = s + d * maxFraction;
			if( ( s < bmin && segEnd < bmin ) || ( s > bmax && segEnd > bmax ) )
			{
				return false;
			}
		}
		else
		{
			const float invD = 1.0f / d;
			float t0 = ( bmin - s ) * invD;
			float t1 = ( bmax - s ) * invD;
			if( t0 > t1 )
			{
				SwapValues( t0, t1 );
			}
			if( t0 > tmin )
			{
				tmin = t0;
			}
			if( t1 < tmax )
			{
				tmax = t1;
			}
			if( tmin > tmax )
			{
				return false;
			}
		}
	}
	return true;
}

/*
===================
R_TraceBaselineModel / R_VerifyModelTraceResult

WP-CQ3: Unculled baseline trace against an already-resolved model (never instantiating twice)
and exact A/B verification under r_traceVerify 1.
===================
*/
static idSysInterlockedInteger s_traceVerifyMismatches;

static void R_TraceBaselineModel( modelTrace_t& outTrace, const idRenderEntityLocal* def, const idRenderModel* model,
								  const float modelMatrix[16], const idVec3& localStart, const idVec3& localEnd,
								  const float localRadius, const bool axisScaled, const idVec3& invRowLenSqr,
								  const idVec3& worldEnd )
{
	memset( &outTrace, 0, sizeof( outTrace ) );
	outTrace.fraction = 1.0f;
	outTrace.point = worldEnd;

	if( model == NULL )
	{
		return;
	}

	const renderEntity_t* refEnt = &def->parms;
	const int numBase = model->NumBaseSurfaces();

	bool collisionSurface = false;
	for( int i = 0; i < numBase; i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL )
		{
			continue;
		}
		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );
		if( shader != NULL && ( shader->GetSurfaceFlags() & SURF_COLLISION ) )
		{
			collisionSurface = true;
			break;
		}
	}

	for( int i = 0; i < numBase; i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL || surf->geometry == NULL )
		{
			continue;
		}
		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );
		if( shader == NULL )
		{
			continue;
		}

		if( collisionSurface )
		{
			if( ( shader->GetSurfaceFlags() & SURF_COLLISION ) == 0 )
			{
				continue;
			}
		}
		else
		{
			if( !shader->IsDrawn() || ( shader->Coverage() != MC_OPAQUE && shader->Coverage() != MC_PERFORATED ) )
			{
				continue;
			}
		}

		localTrace_t localTrace = R_LocalTrace( localStart, localEnd, localRadius, surf->geometry );

		if( localTrace.fraction < outTrace.fraction )
		{
			outTrace.fraction = localTrace.fraction;
			R_LocalPointToGlobal( modelMatrix, localTrace.point, outTrace.point );
			outTrace.normal = R_TransformLocalNormalToWorld( localTrace.normal, refEnt->axis, axisScaled, invRowLenSqr );
			outTrace.material = shader;
			outTrace.entity = &def->parms;
			outTrace.jointNumber = refEnt->hModel->NearestJoint( surf->id, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );
		}
	}
}

static void R_VerifyModelTraceResult( const modelTrace_t& fastTrace, const modelTrace_t& baseTrace,
									  qhandle_t entityHandle, const char* modelName,
									  const idVec3& start, const idVec3& end )
{
	const bool fastHit = ( fastTrace.fraction < 1.0f );
	const bool baseHit = ( baseTrace.fraction < 1.0f );

	bool mismatch = ( fastHit != baseHit );
	if( !mismatch && fastHit )
	{
		const float fracDiff = idMath::Fabs( fastTrace.fraction - baseTrace.fraction );
		const float pointTol = 0.03f;
		const float pointDiff = ( fastTrace.point - baseTrace.point ).Length();
		const float normalDiff = ( fastTrace.normal - baseTrace.normal ).Length();

		if( fracDiff > 1e-3f || pointDiff > pointTol || normalDiff > 1e-2f ||
			fastTrace.material != baseTrace.material || fastTrace.jointNumber != baseTrace.jointNumber )
		{
			mismatch = true;
		}
	}

	if( mismatch )
	{
		const int count = s_traceVerifyMismatches.Increment();
		if( count <= 64 || ( count % 1000 ) == 0 )
		{
			common->Warning( "r_traceVerify mismatch #%d on entity %d (%s): hit=%d/%d frac=%.6f/%.6f pt=(%.3f %.3f %.3f)/(%.3f %.3f %.3f) n=(%.3f %.3f %.3f)/(%.3f %.3f %.3f) mat=%s/%s joint=%d/%d",
							 count, ( int )entityHandle, ( modelName != NULL ) ? modelName : "<null>",
							 fastHit ? 1 : 0, baseHit ? 1 : 0,
							 fastTrace.fraction, baseTrace.fraction,
							 fastTrace.point.x, fastTrace.point.y, fastTrace.point.z,
							 baseTrace.point.x, baseTrace.point.y, baseTrace.point.z,
							 fastTrace.normal.x, fastTrace.normal.y, fastTrace.normal.z,
							 baseTrace.normal.x, baseTrace.normal.y, baseTrace.normal.z,
							 ( fastTrace.material != NULL ) ? fastTrace.material->GetName() : "<null>",
							 ( baseTrace.material != NULL ) ? baseTrace.material->GetName() : "<null>",
							 fastTrace.jointNumber, baseTrace.jointNumber );
		}
	}
}

/*
===================
R_CanUseFastSkeletalModelTrace / R_ModelTraceCallbackIsPrepared

WP-CQ4 (Hazard 7): Shared fast-skeletal eligibility predicate and read-only callback
freshness check used by ModelTrace, PrepareModelTrace, and ModelTraceReadOnly.
===================
*/
static ID_INLINE bool R_CanUseFastSkeletalModelTrace( const renderEntity_t* refEnt )
{
	if( refEnt == NULL || !( r_traceSurfaceCull.GetBool() || r_traceSkinCache.GetBool() ) || r_showSkel.GetInteger() > 1 )
	{
		return false;
	}
	const idRenderModel* baseModel = refEnt->hModel;
	if( baseModel == NULL || baseModel->IsDynamicModel() == DM_STATIC )
	{
		return false;
	}
	const int numTraceSurfaces = baseModel->NumTraceSurfaces();
	const idJointMat* invDefaultPose = baseModel->GetInvertedDefaultPose();
	const int numModelJoints = baseModel->NumJoints();
	return ( numTraceSurfaces > 0 &&
			 invDefaultPose != NULL &&
			 refEnt->joints != NULL &&
			 numModelJoints > 0 &&
			 numModelJoints <= 256 &&
			 refEnt->numJoints == numModelJoints );
}

static ID_INLINE bool R_ModelTraceCallbackIsPrepared( const idRenderEntityLocal* def )
{
	if( def->parms.callback == NULL )
	{
		return true;
	}
	const int curGameTime = R_GetEntityCurrentGameTime( def, tr.viewDef );
	if( curGameTime >= 0 && def->prepareTraceFrameCount == tr.frameCount && def->prepareTraceGameTime == curGameTime )
	{
		if( def->parms.poseSortKey == 0 )
		{
			return true;
		}
		const uint64 curPose = R_ReadEntityPoseVersion( &def->parms );
		const uint64 expectedPose = ( def->dynamicModel != NULL ) ? def->lastBuiltPoseVersion : def->lastCallbackPoseVersion;
		if( curPose == 0 || curPose == expectedPose )
		{
			return true;
		}
	}
	if( tr.viewDef != NULL && def->callbackViewCount == tr.viewCount && def->callbackViewCount != 0 )
	{
		return true;
	}
	if( def->parms.poseSortKey != 0 && curGameTime >= 0 &&
		def->callbackFrameCount == tr.frameCount && def->callbackGameTime == curGameTime )
	{
		const uint64 curPose = R_ReadEntityPoseVersion( &def->parms );
		const uint64 expectedPose = ( def->dynamicModel != NULL ) ? def->lastBuiltPoseVersion : def->lastCallbackPoseVersion;
		if( curPose != 0 && curPose == expectedPose )
		{
			return true;
		}
	}
	if( def->dynamicModel != NULL && tr.frameCount > 0 && def->dynamicModelFrameCount == tr.frameCount &&
		curGameTime >= 0 && def->callbackGameTime == curGameTime &&
		( def->parms.poseSortKey == 0 || R_ReadEntityPoseVersion( &def->parms ) == 0 ) )
	{
		return true;
	}
	return false;
}

/*
===================
idRenderWorldLocal::PrepareModelTrace

WP-CQ4 (Hazard 7): Main-thread-only pre-pass before parallel collision workers run.
Ensures deferred entity callbacks are current and materializes def->dynamicModel for
any non-static entity that cannot use the read-only fast skeletal trace path.
===================
*/
void idRenderWorldLocal::PrepareModelTrace( qhandle_t entityHandle ) const
{
	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		return;
	}

	idRenderEntityLocal* def = entityDefs[entityHandle];
	if( def == NULL )
	{
		return;
	}

	R_EnsureEntityDefCallback( def, NULL );

	const int curGameTime = R_GetEntityCurrentGameTime( def, tr.viewDef );
	const renderEntity_t* refEnt = &def->parms;
	const idRenderModel* baseModel = refEnt->hModel;
	if( baseModel == NULL )
	{
		def->prepareTraceFrameCount = tr.frameCount;
		def->prepareTraceGameTime = curGameTime;
		return;
	}

	const bool useFastSkeletal = R_CanUseFastSkeletalModelTrace( refEnt );
	const bool needsDynamicModel =
		( baseModel->IsDynamicModel() != DM_STATIC ) &&
		( !useFastSkeletal || ( refEnt->callback != NULL && refEnt->poseSortKey == 0 ) );
	if( needsDynamicModel )
	{
		R_EntityDefDynamicModel( def );
	}
	def->prepareTraceFrameCount = tr.frameCount;
	def->prepareTraceGameTime = curGameTime;
}

/*
===================
idRenderWorldLocal::ModelTraceReadOnly

WP-CQ4 (Hazard 7): Strictly read-only, thread-safe model trace for parallel workers.
Never invokes callbacks, never instantiates or clears dynamicModel, never touches
cullHot, tr.pc, or r_traceVerify. Sets outNeedsSerialPrepare = true and returns false
whenever the entity requires main-thread preparation.
===================
*/
bool idRenderWorldLocal::ModelTraceReadOnly( modelTrace_t& trace, qhandle_t entityHandle, const idVec3& start, const idVec3& end, const float radius, bool& outNeedsSerialPrepare ) const
{
	outNeedsSerialPrepare = false;
	memset( &trace, 0, sizeof( trace ) );
	trace.fraction = 1.0f;
	trace.point = end;

	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		return false;
	}

	const idRenderEntityLocal* def = entityDefs[entityHandle];
	if( def == NULL )
	{
		return false;
	}

	if( !R_ModelTraceCallbackIsPrepared( def ) )
	{
		outNeedsSerialPrepare = true;
		return false;
	}

	const renderEntity_t* refEnt = &def->parms;
	const idRenderModel* baseModel = refEnt->hModel;
	if( baseModel == NULL )
	{
		return false;
	}

	float modelMatrix[16];
	idVec3 localStart;
	idVec3 localEnd;
	float localRadius = radius;
	bool axisScaled = false;
	idVec3 invRowLenSqr;
	R_PrepareScaledTrace( refEnt->axis, refEnt->origin, start, end, radius, modelMatrix, localStart, localEnd, localRadius, axisScaled, invRowLenSqr );

	const float maxAbs = Max(
		Max( idMath::Fabs( localStart.x ), Max( idMath::Fabs( localStart.y ), idMath::Fabs( localStart.z ) ) ),
		Max( idMath::Fabs( localEnd.x ), Max( idMath::Fabs( localEnd.y ), idMath::Fabs( localEnd.z ) ) ) );
	const float cullMargin = Max( 1e-4f, 1e-5f * maxAbs ) + Max( 0.0f, localRadius );

	if( R_CanUseFastSkeletalModelTrace( refEnt ) )
	{
		const idJointMat* invDefaultPose = baseModel->GetInvertedDefaultPose();
		const int numTraceSurfaces = baseModel->NumTraceSurfaces();
		const int numModelJoints = baseModel->NumJoints();
		const uint64 curPose = R_ReadEntityPoseVersion( refEnt );

		const bool hasRemap = ( refEnt->customSkin != NULL || refEnt->customShader != NULL );
		struct cachedTraceSurf_t
		{
			traceSurface_t		ts;
			const idMaterial*	shader;
			int					surfIndex;
		};
		static const int STACK_TRACE_SURFS = 32;
		cachedTraceSurf_t cachedSurfs[STACK_TRACE_SURFS];
		const bool useSurfCache = ( numTraceSurfaces <= STACK_TRACE_SURFS );
		int numCached = 0;

		bool collisionSurface = false;
		if( useSurfCache )
		{
			for( int i = 0; i < numTraceSurfaces; i++ )
			{
				traceSurface_t& ts = cachedSurfs[numCached].ts;
				if( !baseModel->GetTraceSurface( i, ts ) )
				{
					continue;
				}
				const idMaterial* shader = hasRemap ? R_RemapShaderBySkin( ts.shader, refEnt->customSkin, refEnt->customShader ) : ts.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				if( shader->GetSurfaceFlags() & SURF_COLLISION )
				{
					collisionSurface = true;
				}
				cachedSurfs[numCached].shader = shader;
				cachedSurfs[numCached].surfIndex = i;
				numCached++;
			}
		}
		else
		{
			for( int i = 0; i < numTraceSurfaces; i++ )
			{
				traceSurface_t ts;
				if( !baseModel->GetTraceSurface( i, ts ) )
				{
					continue;
				}
				const idMaterial* shader = hasRemap ? R_RemapShaderBySkin( ts.shader, refEnt->customSkin, refEnt->customShader ) : ts.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				if( shader->GetSurfaceFlags() & SURF_COLLISION )
				{
					collisionSurface = true;
					break;
				}
			}
		}

		// Compute skinning matrices strictly into worker stack-local storage from immutable
		// refEnt->joints and invDefaultPose (never touching cachedDynamicModel / sharedJointsValid).
		alignas( 16 ) idJointMat localSkinMats[256];
		bool skinMatsReady = false;
		const bool allowCache = ( r_traceSkinCache.GetBool() && curPose != 0 );

		auto ensureSkinMats = [&]() -> const idJointMat*
		{
			if( !skinMatsReady )
			{
				R_TraceSkinComputeJoints( localSkinMats, numModelJoints, refEnt->joints, invDefaultPose );
				skinMatsReady = true;
			}
			return localSkinMats;
		};

		struct scratchPosGuard_t
		{
			idVec3* ptr;
			int		cap;
			scratchPosGuard_t() : ptr( NULL ), cap( 0 ) {}
			~scratchPosGuard_t()
			{
				if( ptr != NULL )
				{
					Mem_Free16( ptr );
					ptr = NULL;
					cap = 0;
				}
			}
		} heapScratch;
		idVec3 stackPositions[2048];

		const int pass2Count = useSurfCache ? numCached : numTraceSurfaces;
		for( int idx = 0; idx < pass2Count; idx++ )
		{
			traceSurface_t fetchedTs;
			const traceSurface_t* tsPtr = NULL;
			const idMaterial* shader = NULL;
			int surfIndex = idx;
			if( useSurfCache )
			{
				tsPtr = &cachedSurfs[idx].ts;
				shader = cachedSurfs[idx].shader;
				surfIndex = cachedSurfs[idx].surfIndex;
			}
			else
			{
				if( !baseModel->GetTraceSurface( idx, fetchedTs ) )
				{
					continue;
				}
				shader = hasRemap ? R_RemapShaderBySkin( fetchedTs.shader, refEnt->customSkin, refEnt->customShader ) : fetchedTs.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				tsPtr = &fetchedTs;
			}
			const traceSurface_t& ts = *tsPtr;

			if( collisionSurface )
			{
				if( ( shader->GetSurfaceFlags() & SURF_COLLISION ) == 0 )
				{
					continue;
				}
			}
			else
			{
				if( !shader->IsDrawn() || ( shader->Coverage() != MC_OPAQUE && shader->Coverage() != MC_PERFORATED ) )
				{
					continue;
				}
			}

			localTrace_t localTrace;
			localTrace.fraction = 1.0f;

			if( allowCache )
			{
				traceSkinPin_t pin;
				bool havePos = R_TraceSkinCache_TryPinSurface( def, baseModel, curPose, surfIndex, ts.numVerts, pin );
				if( havePos )
				{
					if( r_traceSurfaceCull.GetBool() && pin.hasBounds &&
						!R_RaySegmentIntersectsBounds( localStart, localEnd, pin.bounds, cullMargin, trace.fraction ) )
					{
						continue;
					}
				}
				else
				{
					if( r_traceSurfaceCull.GetBool() )
					{
						idBounds surfBounds;
						if( baseModel->TraceSurfaceBounds( surfIndex, refEnt, surfBounds ) )
						{
							if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
							{
								continue;
							}
						}
					}
					const idJointMat* sm = ensureSkinMats();
					havePos = R_TraceSkinCache_AcquireSurface( def, baseModel, curPose, surfIndex, ts.verts, ts.numVerts, sm, numModelJoints, pin );
					if( havePos && r_traceSurfaceCull.GetBool() && pin.hasBounds &&
						!R_RaySegmentIntersectsBounds( localStart, localEnd, pin.bounds, cullMargin, trace.fraction ) )
					{
						continue;
					}
				}
				if( !havePos || !pin.IsValid() )
				{
					continue;
				}
				localTrace = R_LocalTracePositions( localStart, localEnd, localRadius, pin.positions, pin.numVerts, ts.indexes, ts.numIndexes );
			}
			else
			{
				if( r_traceSurfaceCull.GetBool() )
				{
					idBounds surfBounds;
					if( baseModel->TraceSurfaceBounds( surfIndex, refEnt, surfBounds ) )
					{
						if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
						{
							continue;
						}
					}
				}
				const idJointMat* sm = ensureSkinMats();
				idVec3* scratchPos = stackPositions;
				if( ts.numVerts > 2048 )
				{
					if( ts.numVerts > heapScratch.cap )
					{
						if( heapScratch.ptr != NULL )
						{
							Mem_Free16( heapScratch.ptr );
							heapScratch.ptr = NULL;
							heapScratch.cap = 0;
						}
						heapScratch.ptr = ( idVec3* )Mem_Alloc16( ( size_t )ts.numVerts * sizeof( idVec3 ), TAG_TEMP );
						heapScratch.cap = ( heapScratch.ptr != NULL ) ? ts.numVerts : 0;
					}
					scratchPos = heapScratch.ptr;
				}
				if( scratchPos == NULL )
				{
					continue;
				}
				R_TraceSkinPositions( scratchPos, ts.verts, ts.numVerts, sm, numModelJoints );
				localTrace = R_LocalTracePositions( localStart, localEnd, localRadius, scratchPos, ts.numVerts, ts.indexes, ts.numIndexes );
			}

			if( localTrace.fraction < trace.fraction )
			{
				trace.fraction = localTrace.fraction;
				R_LocalPointToGlobal( modelMatrix, localTrace.point, trace.point );
				trace.normal = R_TransformLocalNormalToWorld( localTrace.normal, refEnt->axis, axisScaled, invRowLenSqr );
				trace.material = shader;
				trace.entity = refEnt;
				trace.jointNumber = baseModel->NearestJoint( ts.surfaceId, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );
			}
		}

		return ( trace.fraction < 1.0f );
	}

	const idRenderModel* model = NULL;
	if( baseModel->IsDynamicModel() == DM_STATIC )
	{
		model = baseModel;
	}
	else
	{
		const uint64 curPose = R_ReadEntityPoseVersion( refEnt );
		const int curGameTime = R_GetEntityCurrentGameTime( def, tr.viewDef );
		const bool dynTimeCurrent = ( tr.frameCount > 0 ) ? ( def->dynamicModelFrameCount == tr.frameCount ) : ( curGameTime >= 0 && def->dynamicModelGameTime == curGameTime );
		const bool poseFresh = ( curPose == 0 ) || ( curPose == def->lastBuiltPoseVersion );
		const bool contFresh = ( baseModel->IsDynamicModel() != DM_CONTINUOUS ) || dynTimeCurrent;
		const bool skinModeFresh = ( refEnt->numJoints <= 0 ) || ( def->dynamicModelGpuSkinned == r_useGPUSkinning.GetBool() );
		if( def->dynamicModel == NULL )
		{
			if( !dynTimeCurrent || !poseFresh || !skinModeFresh )
			{
				outNeedsSerialPrepare = true;
			}
			return false;
		}
		if( !poseFresh || !contFresh || !skinModeFresh )
		{
			outNeedsSerialPrepare = true;
			return false;
		}
		model = def->dynamicModel;
	}

	bool collisionSurface = false;
	for( int i = 0; i < model->NumBaseSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL )
		{
			continue;
		}
		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, refEnt->customSkin, refEnt->customShader );
		if( shader != NULL && ( shader->GetSurfaceFlags() & SURF_COLLISION ) )
		{
			collisionSurface = true;
			break;
		}
	}

	for( int i = 0; i < model->NumBaseSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL || surf->geometry == NULL )
		{
			continue;
		}
		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, refEnt->customSkin, refEnt->customShader );
		if( shader == NULL )
		{
			continue;
		}

		if( collisionSurface )
		{
			if( ( shader->GetSurfaceFlags() & SURF_COLLISION ) == 0 )
			{
				continue;
			}
		}
		else
		{
			if( !shader->IsDrawn() || ( shader->Coverage() != MC_OPAQUE && shader->Coverage() != MC_PERFORATED ) )
			{
				continue;
			}
		}

		const srfTriangles_t* tri = surf->geometry;
		if( tri->verts == NULL || tri->indexes == NULL || tri->numVerts <= 0 || tri->numIndexes < 3 )
		{
			continue;
		}

		if( r_traceSurfaceCull.GetBool() )
		{
			const idRenderModel* boundsModel = ( refEnt->hModel != NULL ) ? refEnt->hModel : model;
			const int boundsSurfIdx = ( boundsModel == model ) ? i : surf->id;
			idBounds surfBounds;
			if( boundsModel->TraceSurfaceBounds( boundsSurfIdx, refEnt, surfBounds ) )
			{
				if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
				{
					continue;
				}
			}
		}

		localTrace_t localTrace = R_LocalTrace( localStart, localEnd, localRadius, tri );

		if( localTrace.fraction < trace.fraction )
		{
			trace.fraction = localTrace.fraction;
			R_LocalPointToGlobal( modelMatrix, localTrace.point, trace.point );
			trace.normal = R_TransformLocalNormalToWorld( localTrace.normal, refEnt->axis, axisScaled, invRowLenSqr );
			trace.material = shader;
			trace.entity = refEnt;
			trace.jointNumber = baseModel->NearestJoint( surf->id, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );
		}
	}

	return ( trace.fraction < 1.0f );
}

/*
===================
idRenderWorldLocal::ModelTrace
===================
*/
bool idRenderWorldLocal::ModelTrace( modelTrace_t& trace, qhandle_t entityHandle, const idVec3& start, const idVec3& end, const float radius ) const
{

	memset( &trace, 0, sizeof( trace ) );
	trace.fraction = 1.0f;
	trace.point = end;

	if( entityHandle < 0 || entityHandle >= entityDefs.Num() )
	{
		return false;
	}

	idRenderEntityLocal*	def = entityDefs[entityHandle];
	if( def == NULL )
	{
		return false;
	}

	renderEntity_t* refEnt = &def->parms;

	// Contract 5.2: run entity callback strictly BEFORE reading hModel, joints, or poseVersion.
	R_EnsureEntityDefCallback( def, NULL );

	// transform the points into local space
	float modelMatrix[16];
	idVec3 localStart;
	idVec3 localEnd;
	float localRadius = radius;
	bool axisScaled = false;
	idVec3 invRowLenSqr;
	R_PrepareScaledTrace( refEnt->axis, refEnt->origin, start, end, radius, modelMatrix, localStart, localEnd, localRadius, axisScaled, invRowLenSqr );

	const float maxAbs = Max(
		Max( idMath::Fabs( localStart.x ), Max( idMath::Fabs( localStart.y ), idMath::Fabs( localStart.z ) ) ),
		Max( idMath::Fabs( localEnd.x ), Max( idMath::Fabs( localEnd.y ), idMath::Fabs( localEnd.z ) ) ) );
	const float cullMargin = Max( 1e-4f, 1e-5f * maxAbs ) + Max( 0.0f, localRadius );

	const idRenderModel* baseModel = refEnt->hModel;
	const idJointMat* invDefaultPose = ( baseModel != NULL ) ? baseModel->GetInvertedDefaultPose() : NULL;
	const int numTraceSurfaces = ( baseModel != NULL ) ? baseModel->NumTraceSurfaces() : 0;
	const int numModelJoints = ( baseModel != NULL ) ? baseModel->NumJoints() : 0;

	const bool useFastSkeletal = R_CanUseFastSkeletalModelTrace( refEnt );

	if( useFastSkeletal )
	{
		const uint64 curPose = R_ReadEntityPoseVersion( refEnt );

		const bool hasRemap = ( refEnt->customSkin != NULL || refEnt->customShader != NULL );
		struct cachedTraceSurf_t
		{
			traceSurface_t		ts;
			const idMaterial*	shader;
			int					surfIndex;
		};
		static const int STACK_TRACE_SURFS = 32;
		cachedTraceSurf_t cachedSurfs[STACK_TRACE_SURFS];
		const bool useSurfCache = ( numTraceSurfaces <= STACK_TRACE_SURFS );
		int numCached = 0;

		// Pre-pass: match InstantiateDynamicModel nodraw filtering and detect explicit SURF_COLLISION surfaces
		bool collisionSurface = false;
		if( useSurfCache )
		{
			for( int i = 0; i < numTraceSurfaces; i++ )
			{
				traceSurface_t& ts = cachedSurfs[numCached].ts;
				if( !baseModel->GetTraceSurface( i, ts ) )
				{
					continue;
				}
				const idMaterial* shader = hasRemap ? R_RemapShaderBySkin( ts.shader, refEnt->customSkin, refEnt->customShader ) : ts.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				if( shader->GetSurfaceFlags() & SURF_COLLISION )
				{
					collisionSurface = true;
				}
				cachedSurfs[numCached].shader = shader;
				cachedSurfs[numCached].surfIndex = i;
				numCached++;
			}
		}
		else
		{
			for( int i = 0; i < numTraceSurfaces; i++ )
			{
				traceSurface_t ts;
				if( !baseModel->GetTraceSurface( i, ts ) )
				{
					continue;
				}
				const idMaterial* shader = hasRemap ? R_RemapShaderBySkin( ts.shader, refEnt->customSkin, refEnt->customShader ) : ts.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				if( shader->GetSurfaceFlags() & SURF_COLLISION )
				{
					collisionSurface = true;
					break;
				}
			}
		}

		alignas( 16 ) idJointMat localSkinMats[256];
		const idJointMat* skinMatsPtr = NULL;
		bool skinMatsReady = false;
		const bool allowCache = ( r_traceSkinCache.GetBool() && curPose != 0 );

		auto ensureSkinMats = [&]() -> const idJointMat*
		{
			if( skinMatsReady )
			{
				return skinMatsPtr;
			}
			skinMatsReady = true;
			if( curPose != 0 && def->sharedJointsValid && def->sharedJointsPoseVersion == curPose &&
				def->lastBuiltPoseVersion == curPose && def->dynamicModel != NULL &&
				def->dynamicModel == def->cachedDynamicModel )
			{
				const idRenderModelStatic* dynStatic = static_cast<const idRenderModelStatic*>( def->cachedDynamicModel );
				if( dynStatic != NULL && dynStatic->jointsInverted != NULL && dynStatic->numInvertedJoints >= numModelJoints )
				{
					skinMatsPtr = dynStatic->jointsInverted;
					return skinMatsPtr;
				}
			}
			R_TraceSkinComputeJoints( localSkinMats, numModelJoints, refEnt->joints, invDefaultPose );
			skinMatsPtr = localSkinMats;
			return skinMatsPtr;
		};

		struct scratchPosGuard_t
		{
			idVec3* ptr;
			int		cap;
			scratchPosGuard_t() : ptr( NULL ), cap( 0 ) {}
			~scratchPosGuard_t()
			{
				if( ptr != NULL )
				{
					Mem_Free16( ptr );
					ptr = NULL;
					cap = 0;
				}
			}
		} heapScratch;
		idVec3 stackPositions[2048];

		const int pass2Count = useSurfCache ? numCached : numTraceSurfaces;
		for( int idx = 0; idx < pass2Count; idx++ )
		{
			traceSurface_t fetchedTs;
			const traceSurface_t* tsPtr = NULL;
			const idMaterial* shader = NULL;
			int surfIndex = idx;
			if( useSurfCache )
			{
				tsPtr = &cachedSurfs[idx].ts;
				shader = cachedSurfs[idx].shader;
				surfIndex = cachedSurfs[idx].surfIndex;
			}
			else
			{
				if( !baseModel->GetTraceSurface( idx, fetchedTs ) )
				{
					continue;
				}
				shader = hasRemap ? R_RemapShaderBySkin( fetchedTs.shader, refEnt->customSkin, refEnt->customShader ) : fetchedTs.shader;
				if( shader == NULL || ( !shader->IsDrawn() && !shader->SurfaceCastsShadow() ) )
				{
					continue;
				}
				tsPtr = &fetchedTs;
			}
			const traceSurface_t& ts = *tsPtr;

			if( collisionSurface )
			{
				if( ( shader->GetSurfaceFlags() & SURF_COLLISION ) == 0 )
				{
					continue;
				}
			}
			else
			{
				if( !shader->IsDrawn() || ( shader->Coverage() != MC_OPAQUE && shader->Coverage() != MC_PERFORATED ) )
				{
					continue;
				}
			}

			localTrace_t localTrace;
			localTrace.fraction = 1.0f;

			if( allowCache )
			{
				traceSkinPin_t pin;
				bool havePos = R_TraceSkinCache_TryPinSurface( def, baseModel, curPose, surfIndex, ts.numVerts, pin );
				if( havePos )
				{
					if( r_traceSurfaceCull.GetBool() && pin.hasBounds &&
						!R_RaySegmentIntersectsBounds( localStart, localEnd, pin.bounds, cullMargin, trace.fraction ) )
					{
						continue;
					}
				}
				else
				{
					if( r_traceSurfaceCull.GetBool() )
					{
						idBounds surfBounds;
						if( baseModel->TraceSurfaceBounds( surfIndex, refEnt, surfBounds ) )
						{
							if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
							{
								continue;
							}
						}
					}
					const idJointMat* sm = ensureSkinMats();
					havePos = R_TraceSkinCache_AcquireSurface( def, baseModel, curPose, surfIndex, ts.verts, ts.numVerts, sm, numModelJoints, pin );
					if( havePos && r_traceSurfaceCull.GetBool() && pin.hasBounds &&
						!R_RaySegmentIntersectsBounds( localStart, localEnd, pin.bounds, cullMargin, trace.fraction ) )
					{
						continue;
					}
				}
				if( !havePos || !pin.IsValid() )
				{
					continue;
				}
				localTrace = R_LocalTracePositions( localStart, localEnd, localRadius, pin.positions, pin.numVerts, ts.indexes, ts.numIndexes );
			}
			else
			{
				if( r_traceSurfaceCull.GetBool() )
				{
					idBounds surfBounds;
					if( baseModel->TraceSurfaceBounds( surfIndex, refEnt, surfBounds ) )
					{
						if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
						{
							continue;
						}
					}
				}
				const idJointMat* sm = ensureSkinMats();
				idVec3* scratchPos = stackPositions;
				if( ts.numVerts > 2048 )
				{
					if( ts.numVerts > heapScratch.cap )
					{
						if( heapScratch.ptr != NULL )
						{
							Mem_Free16( heapScratch.ptr );
							heapScratch.ptr = NULL;
							heapScratch.cap = 0;
						}
						heapScratch.ptr = ( idVec3* )Mem_Alloc16( ( size_t )ts.numVerts * sizeof( idVec3 ), TAG_TEMP );
						heapScratch.cap = ( heapScratch.ptr != NULL ) ? ts.numVerts : 0;
					}
					scratchPos = heapScratch.ptr;
				}
				if( scratchPos == NULL )
				{
					continue;
				}
				R_TraceSkinPositions( scratchPos, ts.verts, ts.numVerts, sm, numModelJoints );
				localTrace = R_LocalTracePositions( localStart, localEnd, localRadius, scratchPos, ts.numVerts, ts.indexes, ts.numIndexes );
			}

			if( localTrace.fraction < trace.fraction )
			{
				trace.fraction = localTrace.fraction;
				R_LocalPointToGlobal( modelMatrix, localTrace.point, trace.point );
				trace.normal = R_TransformLocalNormalToWorld( localTrace.normal, refEnt->axis, axisScaled, invRowLenSqr );
				trace.material = shader;
				trace.entity = &def->parms;
				trace.jointNumber = refEnt->hModel->NearestJoint( ts.surfaceId, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );
			}
		}

		if( r_traceVerify.GetBool() )
		{
			const bool hadDynamicModel = ( def->dynamicModel != NULL );
			const int savedCbFrame = def->callbackFrameCount;
			const int savedCbView = def->callbackViewCount;
			const uint64 savedCbPose = def->lastCallbackPoseVersion;
			def->callbackFrameCount = 0;
			def->callbackViewCount = 0;
			def->lastCallbackPoseVersion = 0;

			idRenderModel* baselineModel = R_EntityDefDynamicModel( def );
			modelTrace_t baseTrace;
			R_TraceBaselineModel( baseTrace, def, baselineModel, modelMatrix, localStart, localEnd, localRadius, axisScaled, invRowLenSqr, end );
			R_VerifyModelTraceResult( trace, baseTrace, entityHandle, baseModel->Name(), start, end );

			if( !hadDynamicModel )
			{
				R_ClearEntityDefDynamicModel( def );
				def->callbackFrameCount = savedCbFrame;
				def->callbackViewCount = savedCbView;
				def->lastCallbackPoseVersion = savedCbPose;
			}
		}

		return ( trace.fraction < 1.0f );
	}

	// Static / non-skeletal path (resolves dynamic model at most ONCE even when r_traceVerify 1)
	idRenderModel* model = R_EntityDefDynamicModel( def );
	if( model == NULL )
	{
		return false;
	}

	// if we have explicit collision surfaces, only collide against them
	// (FIXME, should probably have a parm to control this)
	bool collisionSurface = false;
	for( int i = 0; i < model->NumBaseSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL )
		{
			continue;
		}

		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );

		if( shader != NULL && ( shader->GetSurfaceFlags() & SURF_COLLISION ) )
		{
			collisionSurface = true;
			break;
		}
	}

	// only use baseSurfaces, not any overlays
	for( int i = 0; i < model->NumBaseSurfaces(); i++ )
	{
		const modelSurface_t* surf = model->Surface( i );
		if( surf == NULL || surf->geometry == NULL )
		{
			continue;
		}

		const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );
		if( shader == NULL )
		{
			continue;
		}

		if( collisionSurface )
		{
			// only trace vs collision surfaces
			if( ( shader->GetSurfaceFlags() & SURF_COLLISION ) == 0 )
			{
				continue;
			}
		}
		else
		{
			// skip if not drawn or translucent
			if( !shader->IsDrawn() || ( shader->Coverage() != MC_OPAQUE && shader->Coverage() != MC_PERFORATED ) )
			{
				continue;
			}
		}

		const srfTriangles_t* tri = surf->geometry;
		if( tri->verts == NULL || tri->indexes == NULL || tri->numVerts <= 0 || tri->numIndexes < 3 )
		{
			continue;
		}

		if( r_traceSurfaceCull.GetBool() )
		{
			const idRenderModel* boundsModel = ( refEnt->hModel != NULL ) ? refEnt->hModel : model;
			const int boundsSurfIdx = ( boundsModel == model ) ? i : surf->id;
			idBounds surfBounds;
			if( boundsModel->TraceSurfaceBounds( boundsSurfIdx, refEnt, surfBounds ) )
			{
				if( !R_RaySegmentIntersectsBounds( localStart, localEnd, surfBounds, cullMargin, trace.fraction ) )
				{
					continue;
				}
			}
		}

		localTrace_t localTrace = R_LocalTrace( localStart, localEnd, localRadius, tri );

		if( localTrace.fraction < trace.fraction )
		{
			trace.fraction = localTrace.fraction;
			R_LocalPointToGlobal( modelMatrix, localTrace.point, trace.point );
			trace.normal = R_TransformLocalNormalToWorld( localTrace.normal, refEnt->axis, axisScaled, invRowLenSqr );
			trace.material = shader;
			trace.entity = &def->parms;
			trace.jointNumber = refEnt->hModel->NearestJoint( surf->id, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );
		}
	}

	if( r_traceVerify.GetBool() )
	{
		modelTrace_t baseTrace;
		R_TraceBaselineModel( baseTrace, def, model, modelMatrix, localStart, localEnd, localRadius, axisScaled, invRowLenSqr, end );
		R_VerifyModelTraceResult( trace, baseTrace, entityHandle, model->Name(), start, end );
	}

	return ( trace.fraction < 1.0f );
}

/*
===================
idRenderWorldLocal::Trace
===================
*/
// FIXME: _D3XP added those.
const char* playerModelExcludeList[] =
{
	"models/md5/characters/player/d3xp_spplayer",
	"models/md5/characters/player/head/d3xp_head",
	"models/md5/weapons/pistol_world/worldpistol",
	NULL
};

const char* playerMaterialExcludeList[] =
{
	"muzzlesmokepuff",
	NULL
};

bool idRenderWorldLocal::Trace( modelTrace_t& trace, const idVec3& start, const idVec3& end, const float radius, bool skipDynamic, bool skipPlayer /*_D3XP*/ ) const
{
	trace.fraction = 1.0f;
	trace.point = end;

	// bounds for the whole trace
	idBounds traceBounds;
	traceBounds.Clear();
	traceBounds.AddPoint( start );
	traceBounds.AddPoint( end );

	// get the world areas the trace is in
	int areas[128];
	int numAreas = BoundsInAreas( traceBounds, areas, 128 );

	int numSurfaces = 0;

	// check all areas for models
	for( int i = 0; i < numAreas; i++ )
	{

		portalArea_t* area = &portalAreas[ areas[i] ];

		// check all models in this area
		for( areaReference_t* ref = area->entityRefs.areaNext; ref != &area->entityRefs; ref = ref->areaNext )
		{
			idRenderEntityLocal* def = ref->entity;

			idRenderModel* model = def->parms.hModel;
			if( model == NULL )
			{
				continue;
			}

			if( model->IsDynamicModel() != DM_STATIC )
			{
				if( skipDynamic )
				{
					continue;
				}

#if 1	/* _D3XP addition. could use a cleaner approach */
				if( skipPlayer )
				{
					const char* mName = model->Name();
					bool exclude = false;
					for( int k = 0; playerModelExcludeList[k] != NULL; k++ )
					{
						const char* excl = playerModelExcludeList[k];
						const int exclLen = idStr::Length( excl );
						if( idStr::Icmpn( mName, excl, exclLen ) == 0 )
						{
							const char next = mName[exclLen];
							if( next == '\0' || next == '.' || next == '#' || next == '@' )
							{
								exclude = true;
								break;
							}
						}
					}
					if( exclude )
					{
						continue;
					}
				}
#endif

				R_EnsureEntityDefCallback( def, NULL );
				model = R_EntityDefDynamicModel( def );
				if( !model )
				{
					continue;	// can happen with particle systems, which don't instantiate without a valid view
				}
			}

			idBounds bounds;
			bounds.FromTransformedBounds( model->Bounds( &def->parms ), def->parms.origin, def->parms.axis );

			// if the model bounds do not overlap with the trace bounds
			if( !traceBounds.IntersectsBounds( bounds ) || !bounds.LineIntersection( start, trace.point ) )
			{
				continue;
			}

			// check all model surfaces
			for( int j = 0; j < model->NumSurfaces(); j++ )
			{
				const modelSurface_t* surf = model->Surface( j );

				const idMaterial* shader = R_RemapShaderBySkin( surf->shader, def->parms.customSkin, def->parms.customShader );

				// if no geometry or no shader
				if( surf->geometry == NULL || shader == NULL )
				{
					continue;
				}

#if 1 /* _D3XP addition. could use a cleaner approach */
				if( skipPlayer )
				{
					bool exclude = false;
					for( int k = 0; playerMaterialExcludeList[k] != NULL; k++ )
					{
						if( idStr::Cmp( shader->GetName(), playerMaterialExcludeList[k] ) == 0 )
						{
							exclude = true;
							break;
						}
					}
					if( exclude )
					{
						continue;
					}
				}
#endif

				const srfTriangles_t* tri = surf->geometry;

				bounds.FromTransformedBounds( tri->bounds, def->parms.origin, def->parms.axis );

				// if triangle bounds do not overlap with the trace bounds
				if( !traceBounds.IntersectsBounds( bounds ) || !bounds.LineIntersection( start, trace.point ) )
				{
					continue;
				}

				numSurfaces++;

				// transform the points into local space
				float modelMatrix[16];
				idVec3 localStart, localEnd;
				float localRadius = radius;
				bool axisScaled = false;
				idVec3 invRowLenSqr;
				R_PrepareScaledTrace( def->parms.axis, def->parms.origin, start, end, radius, modelMatrix, localStart, localEnd, localRadius, axisScaled, invRowLenSqr );

				localTrace_t localTrace = R_LocalTrace( localStart, localEnd, localRadius, surf->geometry );

				if( localTrace.fraction < trace.fraction )
				{
					trace.fraction = localTrace.fraction;
					R_LocalPointToGlobal( modelMatrix, localTrace.point, trace.point );
					trace.normal = R_TransformLocalNormalToWorld( localTrace.normal, def->parms.axis, axisScaled, invRowLenSqr );
					trace.material = shader;
					trace.entity = &def->parms;
					trace.jointNumber = def->parms.hModel->NearestJoint( surf->id, localTrace.indexes[0], localTrace.indexes[1], localTrace.indexes[2] );

					traceBounds.Clear();
					traceBounds.AddPoint( start );
					traceBounds.AddPoint( start + trace.fraction * ( end - start ) );
				}
			}
		}
	}
	return ( trace.fraction < 1.0f );
}

/*
==================
idRenderWorldLocal::RecurseProcBSP
==================
*/
void idRenderWorldLocal::RecurseProcBSP_r( modelTrace_t* results, int parentNodeNum, int nodeNum, float p1f, float p2f, const idVec3& p1, const idVec3& p2 ) const
{
	float		t1, t2;
	float		frac;
	idVec3		mid;
	int			side;
	float		midf;
	areaNode_t* node;

	if( results->fraction <= p1f )
	{
		return;		// already hit something nearer
	}
	// empty leaf
	if( nodeNum < 0 )
	{
		return;
	}
	// if solid leaf node
	if( nodeNum == 0 )
	{
		if( parentNodeNum != -1 )
		{

			results->fraction = p1f;
			results->point = p1;
			node = &areaNodes[parentNodeNum];
			results->normal = node->plane.Normal();
			return;
		}
	}
	node = &areaNodes[nodeNum];

	// distance from plane for trace start and end
	t1 = node->plane.Normal() * p1 + node->plane[3];
	t2 = node->plane.Normal() * p2 + node->plane[3];

	if( t1 >= 0.0f && t2 >= 0.0f )
	{
		RecurseProcBSP_r( results, nodeNum, node->children[0], p1f, p2f, p1, p2 );
		return;
	}
	if( t1 < 0.0f && t2 < 0.0f )
	{
		RecurseProcBSP_r( results, nodeNum, node->children[1], p1f, p2f, p1, p2 );
		return;
	}
	side = t1 < t2;
	frac = t1 / ( t1 - t2 );
	midf = p1f + frac * ( p2f - p1f );
	mid[0] = p1[0] + frac * ( p2[0] - p1[0] );
	mid[1] = p1[1] + frac * ( p2[1] - p1[1] );
	mid[2] = p1[2] + frac * ( p2[2] - p1[2] );
	RecurseProcBSP_r( results, nodeNum, node->children[side], p1f, midf, p1, mid );
	RecurseProcBSP_r( results, nodeNum, node->children[side ^ 1], midf, p2f, mid, p2 );
}

/*
==================
idRenderWorldLocal::FastWorldTrace
==================
*/
bool idRenderWorldLocal::FastWorldTrace( modelTrace_t& results, const idVec3& start, const idVec3& end ) const
{
	memset( &results, 0, sizeof( modelTrace_t ) );
	results.fraction = 1.0f;
	if( areaNodes != NULL )
	{
		RecurseProcBSP_r( &results, -1, 0, 0.0f, 1.0f, start, end );
		return ( results.fraction < 1.0f );
	}
	return false;
}


/*
===============
R_RemapShaderBySkin
===============
*/
const idMaterial* R_RemapShaderBySkin( const idMaterial* shader, const idDeclSkin* skin, const idMaterial* customShader )
{
	if( !shader )
	{
		return NULL;
	}

	// never remap surfaces that were originally nodraw, like collision hulls
	if( !shader->IsDrawn() )
	{
		return shader;
	}

	if( customShader )
	{
		// this is sort of a hack, but cause deformed surfaces to map to empty surfaces,
		// so the item highlight overlay doesn't highlight the autosprite surface
		if( shader->Deform() )
		{
			return NULL;
		}
		return const_cast<idMaterial*>( customShader );
	}

	if( !skin )
	{
		return const_cast<idMaterial*>( shader );
	}

	return skin->RemapShaderBySkin( shader );
}

