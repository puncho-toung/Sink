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

/*
===============================================================================

	Trace model vs. polygonal model collision detection.

===============================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "CollisionModel_local.h"
#include <cmath>
#include <limits>

/*
===============================================================================

Visualisation code

===============================================================================
*/

const char* cm_contentsNameByIndex[] =
{
	"none",							// 0
	"solid",						// 1
	"opaque",						// 2
	"water",						// 3
	"playerclip",					// 4
	"monsterclip",					// 5
	"moveableclip",					// 6
	"ikclip",						// 7
	"blood",						// 8
	"body",							// 9
	"corpse",						// 10
	"trigger",						// 11
	"aas_solid",					// 12
	"aas_obstacle",					// 13
	"flashlight_trigger",			// 14
	NULL
};

int cm_contentsFlagByIndex[] =
{
	-1,								// 0
	CONTENTS_SOLID,					// 1
	CONTENTS_OPAQUE,				// 2
	CONTENTS_WATER,					// 3
	CONTENTS_PLAYERCLIP,			// 4
	CONTENTS_MONSTERCLIP,			// 5
	CONTENTS_MOVEABLECLIP,			// 6
	CONTENTS_IKCLIP,				// 7
	CONTENTS_BLOOD,					// 8
	CONTENTS_BODY,					// 9
	CONTENTS_CORPSE,				// 10
	CONTENTS_TRIGGER,				// 11
	CONTENTS_AAS_SOLID,				// 12
	CONTENTS_AAS_OBSTACLE,			// 13
	CONTENTS_FLASHLIGHT_TRIGGER,	// 14
	0
};

idCVar cm_drawMask(	"cm_drawMask",			"none",		CVAR_GAME,				"collision mask", cm_contentsNameByIndex, idCmdSystem::ArgCompletion_String<cm_contentsNameByIndex> );
idCVar cm_drawColor(	"cm_drawColor",			"1 0 0 .5",	CVAR_GAME,				"color used to draw the collision models" );
idCVar cm_drawFilled(	"cm_drawFilled",		"0",		CVAR_GAME | CVAR_BOOL,	"draw filled polygons" );
idCVar cm_drawInternal(	"cm_drawInternal",		"1",		CVAR_GAME | CVAR_BOOL,	"draw internal edges green" );
idCVar cm_drawNormals(	"cm_drawNormals",		"0",		CVAR_GAME | CVAR_BOOL,	"draw polygon and edge normals" );
idCVar cm_backFaceCull(	"cm_backFaceCull",		"0",		CVAR_GAME | CVAR_BOOL,	"cull back facing polygons" );
idCVar cm_debugCollision(	"cm_debugCollision",	"0",		CVAR_GAME | CVAR_BOOL,	"debug the collision detection" );

static idVec4 cm_color;

/*
================
idCollisionModelManagerLocal::ContentsFromString
================
*/
int idCollisionModelManagerLocal::ContentsFromString( const char* string ) const
{
	int i, contents = 0;
	idLexer src( string, idStr::Length( string ), "ContentsFromString" );
	idToken token;

	while( src.ReadToken( &token ) )
	{
		if( token == "," )
		{
			continue;
		}
		for( i = 1; cm_contentsNameByIndex[i] != NULL; i++ )
		{
			if( token.Icmp( cm_contentsNameByIndex[i] ) == 0 )
			{
				contents |= cm_contentsFlagByIndex[i];
				break;
			}
		}
	}

	return contents;
}

/*
================
idCollisionModelManagerLocal::StringFromContents
================
*/
const char* idCollisionModelManagerLocal::StringFromContents( const int contents ) const
{
	int i, length = 0;
	static char contentsString[MAX_STRING_CHARS];

	contentsString[0] = '\0';

	for( i = 1; cm_contentsFlagByIndex[i] != 0; i++ )
	{
		if( contents & cm_contentsFlagByIndex[i] )
		{
			if( length != 0 )
			{
				length += idStr::snPrintf( contentsString + length, sizeof( contentsString ) - length, "," );
			}
			length += idStr::snPrintf( contentsString + length, sizeof( contentsString ) - length, cm_contentsNameByIndex[i] );
		}
	}

	return contentsString;
}

/*
================
idCollisionModelManagerLocal::DrawEdge
================
*/
void idCollisionModelManagerLocal::DrawEdge( const cm_model_t* model, int edgeNum, const idVec3& origin, const idMat3& axis )
{
	int side;
	const cm_edge_t* edge;
	idVec3 start, end, mid;
	bool isRotated;

	isRotated = axis.IsRotated();

	edge = model->edges + abs( edgeNum );
	side = edgeNum < 0;

	start = model->vertices[edge->vertexNum[side]].p;
	end = model->vertices[edge->vertexNum[!side]].p;
	if( isRotated )
	{
		start *= axis;
		end *= axis;
	}
	start += origin;
	end += origin;

	if( edge->internal )
	{
		if( cm_drawInternal.GetBool() )
		{
			common->RW()->DebugArrow( colorGreen, start, end, 1 );
		}
	}
	else
	{
		if( edge->numUsers > 2 )
		{
			common->RW()->DebugArrow( colorBlue, start, end, 1 );
		}
		else
		{
			common->RW()->DebugArrow( cm_color, start, end, 1 );
		}
	}

	if( cm_drawNormals.GetBool() )
	{
		mid = ( start + end ) * 0.5f;
		if( isRotated )
		{
			end = mid + 5 * ( axis * edge->normal );
		}
		else
		{
			end = mid + 5 * edge->normal;
		}
		common->RW()->DebugArrow( colorCyan, mid, end, 1 );
	}
}

/*
================
idCollisionModelManagerLocal::DrawPolygon
================
*/
void idCollisionModelManagerLocal::DrawPolygon( const cm_model_t* model, const cm_polygon_t* p, const idVec3& origin, const idMat3& axis, const idVec3& viewOrigin, idList< byte >& visitedEdges )
{
	int i, edgeNum;
	const cm_edge_t* edge;
	idVec3 center, end, dir;

	if( cm_backFaceCull.GetBool() )
	{
		edgeNum = p->edges[0];
		edge = model->edges + abs( edgeNum );
		dir = model->vertices[edge->vertexNum[0]].p - viewOrigin;
		if( dir * p->plane.Normal() > 0.0f )
		{
			return;
		}
	}

	if( cm_drawNormals.GetBool() )
	{
		center = vec3_origin;
		for( i = 0; i < p->numEdges; i++ )
		{
			edgeNum = p->edges[i];
			edge = model->edges + abs( edgeNum );
			center += model->vertices[edge->vertexNum[edgeNum < 0]].p;
		}
		center *= ( 1.0f / p->numEdges );
		if( axis.IsRotated() )
		{
			center = center * axis + origin;
			end = center + 5 * ( axis * p->plane.Normal() );
		}
		else
		{
			center += origin;
			end = center + 5 * p->plane.Normal();
		}
		common->RW()->DebugArrow( colorMagenta, center, end, 1 );
	}

	if( cm_drawFilled.GetBool() )
	{
		idFixedWinding winding;
		for( i = p->numEdges - 1; i >= 0; i-- )
		{
			edgeNum = p->edges[i];
			edge = model->edges + abs( edgeNum );
			winding += origin + model->vertices[edge->vertexNum[INT32_SIGNBITSET( edgeNum )]].p * axis;
		}
		common->RW()->DebugPolygon( cm_color, winding );
	}
	else
	{
		for( i = 0; i < p->numEdges; i++ )
		{
			edgeNum = p->edges[i];
			const int absEdgeNum = abs( edgeNum );
			if( absEdgeNum < visitedEdges.Num() )
			{
				if( visitedEdges[ absEdgeNum ] != 0 )
				{
					continue;
				}
				visitedEdges[ absEdgeNum ] = 1;
			}
			DrawEdge( model, edgeNum, origin, axis );
		}
	}
}

/*
================
idCollisionModelManagerLocal::DrawNodePolygons
================
*/
void idCollisionModelManagerLocal::DrawNodePolygons( const cm_model_t* model, const cm_node_t* node,
		const idVec3& origin, const idMat3& axis,
		const idVec3& viewOrigin, const float radius,
		cmVisitedSet_t& visitedPolys, idList< byte >& visitedEdges )
{
	int i;
	const cm_polygon_t* p;
	const cm_polygonRef_t* pref;

	while( 1 )
	{
		for( pref = node->polygons; pref; pref = pref->next )
		{
			p = pref->p;
			if( radius )
			{
				// polygon bounds should overlap with trace bounds
				for( i = 0; i < 3; i++ )
				{
					if( p->bounds[0][i] > viewOrigin[i] + radius )
					{
						break;
					}
					if( p->bounds[1][i] < viewOrigin[i] - radius )
					{
						break;
					}
				}
				if( i < 3 )
				{
					continue;
				}
			}
			if( !( p->contents & cm_contentsFlagByIndex[cm_drawMask.GetInteger()] ) )
			{
				continue;
			}
			if( !visitedPolys.Visit( p ) )
			{
				continue;
			}

			DrawPolygon( model, p, origin, axis, viewOrigin, visitedEdges );
		}
		if( node->planeType == -1 )
		{
			break;
		}
		if( radius && viewOrigin[node->planeType] > node->planeDist + radius )
		{
			node = node->children[0];
		}
		else if( radius && viewOrigin[node->planeType] < node->planeDist - radius )
		{
			node = node->children[1];
		}
		else
		{
			DrawNodePolygons( model, node->children[1], origin, axis, viewOrigin, radius, visitedPolys, visitedEdges );
			node = node->children[0];
		}
	}
}

/*
================
idCollisionModelManagerLocal::DrawModel
================
*/
void idCollisionModelManagerLocal::DrawModel( cmHandle_t handle, const idVec3& modelOrigin, const idMat3& modelAxis,
		const idVec3& viewOrigin, const float radius )
{

	const cm_model_t* model;
	idVec3 viewPos;

	model = ResolveModel( mainQueryCtx, handle );
	if( model == NULL || model->node == NULL )
	{
		return;
	}

	if( cm_drawColor.IsModified() )
	{
		sscanf( cm_drawColor.GetString(), "%f %f %f %f", &cm_color.x, &cm_color.y, &cm_color.z, &cm_color.w );
		cm_drawColor.ClearModified();
	}

	viewPos = ( viewOrigin - modelOrigin ) * modelAxis.Transpose();
	cmVisitedSet_t visitedPolys;
	visitedPolys.Reserve( model->numPolygons );
	idList< byte > visitedEdges;
	const int edgeCap = Max( model->numEdges + 1, model->maxEdges );
	if( edgeCap > 0 )
	{
		visitedEdges.SetNum( edgeCap );
		memset( visitedEdges.Ptr(), 0, ( size_t )edgeCap );
	}
	DrawNodePolygons( model, model->node, modelOrigin, modelAxis, viewPos, radius, visitedPolys, visitedEdges );
}

/*
===============================================================================

Speed test code

===============================================================================
*/

static idCVar cm_testCollision(	"cm_testCollision",		"0",					CVAR_GAME | CVAR_BOOL,		"" );
static idCVar cm_testRotation(	"cm_testRotation",		"1",					CVAR_GAME | CVAR_BOOL,		"" );
static idCVar cm_testModel(	"cm_testModel",			"0",					CVAR_GAME | CVAR_INTEGER,	"" );
static idCVar cm_testTimes(	"cm_testTimes",			"1000",					CVAR_GAME | CVAR_INTEGER,	"" );
static idCVar cm_testRandomMany(	"cm_testRandomMany",	"0",					CVAR_GAME | CVAR_BOOL,		"" );
static idCVar cm_testOrigin(	"cm_testOrigin",		"0 0 0",				CVAR_GAME,					"" );
static idCVar cm_testReset(	"cm_testReset",			"0",					CVAR_GAME | CVAR_BOOL,		"" );
static idCVar cm_testBox(	"cm_testBox",			"-16 -16 0 16 16 64",	CVAR_GAME,					"" );
static idCVar cm_testBoxRotation(	"cm_testBoxRotation",	"0 0 0",				CVAR_GAME,					"" );
static idCVar cm_testWalk(	"cm_testWalk",			"1",					CVAR_GAME | CVAR_BOOL,		"" );
static idCVar cm_testLength(	"cm_testLength",		"1024",					CVAR_GAME | CVAR_FLOAT,		"" );
static idCVar cm_testRadius(	"cm_testRadius",		"64",					CVAR_GAME | CVAR_FLOAT,		"" );
static idCVar cm_testAngle(	"cm_testAngle",			"60",					CVAR_GAME | CVAR_FLOAT,		"" );

static int total_translation;
static int min_translation = 999999;
static int max_translation = -999999;
static int num_translation = 0;
static int total_rotation;
static int min_rotation = 999999;
static int max_rotation = -999999;
static int num_rotation = 0;
static idVec3 start;
static idVec3* testend;

#include "../sys/sys_public.h"

void idCollisionModelManagerLocal::DebugOutput( const idVec3& origin )
{
	int i, k, t;
	char buf[128];
	idVec3 end;
	idAngles boxAngles;
	idMat3 modelAxis, boxAxis;
	idBounds bounds;
	trace_t trace;

	if( !cm_testCollision.GetBool() )
	{
		return;
	}

	testend = ( idVec3* ) Mem_Alloc( cm_testTimes.GetInteger() * sizeof( idVec3 ), TAG_COLLISION );

	if( cm_testReset.GetBool() || ( cm_testWalk.GetBool() && !start.Compare( start ) ) )
	{
		total_translation = total_rotation = 0;
		min_translation = min_rotation = 999999;
		max_translation = max_rotation = -999999;
		num_translation = num_rotation = 0;
		cm_testReset.SetBool( false );
	}

	if( cm_testWalk.GetBool() )
	{
		start = origin;
		cm_testOrigin.SetString( va( "%1.2f %1.2f %1.2f", start[0], start[1], start[2] ) );
	}
	else
	{
		sscanf( cm_testOrigin.GetString(), "%f %f %f", &start[0], &start[1], &start[2] );
	}

	sscanf( cm_testBox.GetString(), "%f %f %f %f %f %f", &bounds[0][0], &bounds[0][1], &bounds[0][2],
			&bounds[1][0], &bounds[1][1], &bounds[1][2] );
	sscanf( cm_testBoxRotation.GetString(), "%f %f %f", &boxAngles[0], &boxAngles[1], &boxAngles[2] );
	boxAxis = boxAngles.ToMat3();
	modelAxis.Identity();

	idTraceModel itm( bounds );
	idRandom random( 0 );
	idTimer timer;

	if( cm_testRandomMany.GetBool() )
	{
		// if many traces in one random direction
		for( i = 0; i < 3; i++ )
		{
			testend[0][i] = start[i] + random.CRandomFloat() * cm_testLength.GetFloat();
		}
		for( k = 1; k < cm_testTimes.GetInteger(); k++ )
		{
			testend[k] = testend[0];
		}
	}
	else
	{
		// many traces each in a different random direction
		for( k = 0; k < cm_testTimes.GetInteger(); k++ )
		{
			for( i = 0; i < 3; i++ )
			{
				testend[k][i] = start[i] + random.CRandomFloat() * cm_testLength.GetFloat();
			}
		}
	}

	// translational collision detection
	timer.Clear();
	timer.Start();
	for( i = 0; i < cm_testTimes.GetInteger(); i++ )
	{
		Translation( &trace, start, testend[i], &itm, boxAxis, CONTENTS_SOLID | CONTENTS_PLAYERCLIP, cm_testModel.GetInteger(), vec3_origin, modelAxis );
	}
	timer.Stop();
	t = timer.Milliseconds();
	if( t < min_translation )
	{
		min_translation = t;
	}
	if( t > max_translation )
	{
		max_translation = t;
	}
	num_translation++;
	total_translation += t;
	if( cm_testTimes.GetInteger() > 9999 )
	{
		idStr::snPrintf( buf, sizeof( buf ), "%3dK", ( int )( cm_testTimes.GetInteger() / 1000 ) );
	}
	else
	{
		idStr::snPrintf( buf, sizeof( buf ), "%4d", cm_testTimes.GetInteger() );
	}
	common->Printf( "%s translations: %4d milliseconds, (min = %d, max = %d, av = %1.1f)\n", buf, t, min_translation, max_translation, ( float ) total_translation / num_translation );

	if( cm_testRandomMany.GetBool() )
	{
		// if many traces in one random direction
		for( i = 0; i < 3; i++ )
		{
			testend[0][i] = start[i] + random.CRandomFloat() * cm_testRadius.GetFloat();
		}
		for( k = 1; k < cm_testTimes.GetInteger(); k++ )
		{
			testend[k] = testend[0];
		}
	}
	else
	{
		// many traces each in a different random direction
		for( k = 0; k < cm_testTimes.GetInteger(); k++ )
		{
			for( i = 0; i < 3; i++ )
			{
				testend[k][i] = start[i] + random.CRandomFloat() * cm_testRadius.GetFloat();
			}
		}
	}

	if( cm_testRotation.GetBool() )
	{
		// rotational collision detection
		idVec3 vec( random.CRandomFloat(), random.CRandomFloat(), random.RandomFloat() );
		vec.Normalize();
		idRotation rotation( vec3_origin, vec, cm_testAngle.GetFloat() );

		timer.Clear();
		timer.Start();
		for( i = 0; i < cm_testTimes.GetInteger(); i++ )
		{
			rotation.SetOrigin( testend[i] );
			Rotation( &trace, start, rotation, &itm, boxAxis, CONTENTS_SOLID | CONTENTS_PLAYERCLIP, cm_testModel.GetInteger(), vec3_origin, modelAxis );
		}
		timer.Stop();
		t = timer.Milliseconds();
		if( t < min_rotation )
		{
			min_rotation = t;
		}
		if( t > max_rotation )
		{
			max_rotation = t;
		}
		num_rotation++;
		total_rotation += t;
		if( cm_testTimes.GetInteger() > 9999 )
		{
			idStr::snPrintf( buf, sizeof( buf ), "%3dK", ( int )( cm_testTimes.GetInteger() / 1000 ) );
		}
		else
		{
			idStr::snPrintf( buf, sizeof( buf ), "%4d", cm_testTimes.GetInteger() );
		}
		common->Printf( "%s rotation: %4d milliseconds, (min = %d, max = %d, av = %1.1f)\n", buf, t, min_rotation, max_rotation, ( float ) total_rotation / num_rotation );
	}

	Mem_Free( testend );
	testend = NULL;
}

//puncho - dev guard (P2 review): cm_selfTest rewrites the live checkCount; test scaffolding stays out of retail builds
#if !defined( ID_RETAIL )
// Hash only defined, portable fields, never padding, pointers or feature identifiers.
static void CM_TestContactCRC( unsigned int& crc, const contactInfo_t& contact )
{
	if( contact.type == CONTACT_NONE )
	{
		// No-hit traces leave the other contact fields unspecified in the static trace work.
		contactInfo_t empty;
		memset( &empty, 0, sizeof( empty ) );
		CRC32_UpdateChecksum( crc, &empty.normal, sizeof( empty.normal ) );
		CRC32_UpdateChecksum( crc, &empty.dist, sizeof( empty.dist ) );
		CRC32_UpdateChecksum( crc, &empty.contents, sizeof( empty.contents ) );
		CRC32_UpdateChecksum( crc, &empty.type, sizeof( empty.type ) );
		return;
	}
	CRC32_UpdateChecksum( crc, &contact.normal, sizeof( contact.normal ) );
	CRC32_UpdateChecksum( crc, &contact.dist, sizeof( contact.dist ) );
	CRC32_UpdateChecksum( crc, &contact.contents, sizeof( contact.contents ) );
	CRC32_UpdateChecksum( crc, &contact.type, sizeof( contact.type ) );
}

unsigned int idCollisionModelManagerLocal::SelfTestDigest( int count, int seed )
{
	idRandom random( seed );
	idTraceModel box;
	box.SetupBox( 2.0f );
	unsigned int crc;
	CRC32_InitChecksum( crc );
	for( int i = 0; i < count; i++ )
	{
		idVec3 start, end;
		for( int j = 0; j < 3; j++ )
		{
			start[j] = models[0]->bounds[0][j] + random.RandomFloat() * ( models[0]->bounds[1][j] - models[0]->bounds[0][j] );
			end[j] = start[j] + random.CRandomFloat() * 64.0f;
		}
		trace_t trace;
		memset( &trace, 0, sizeof( trace ) );
		Translation( &trace, start, end, &box, mat3_identity, -1, 0, vec3_origin, mat3_identity );
		CRC32_UpdateChecksum( crc, &trace.fraction, sizeof( trace.fraction ) );
		CRC32_UpdateChecksum( crc, &trace.endpos, sizeof( trace.endpos ) );
		CM_TestContactCRC( crc, trace.c );
		int contents = Contents( start, &box, mat3_identity, -1, 0, vec3_origin, mat3_identity );
		CRC32_UpdateChecksum( crc, &contents, sizeof( contents ) );
		contents = Contents( start, NULL, mat3_identity, -1, 0, vec3_origin, mat3_identity );
		CRC32_UpdateChecksum( crc, &contents, sizeof( contents ) );
		contactInfo_t contacts[16];
		memset( contacts, 0, sizeof( contacts ) );
		idVec6 direction;
		direction.Zero();
		direction.SubVec3( 0 ) = end - start;
		direction.SubVec3( 0 ).Normalize();
		int n = Contacts( contacts, 16, start, direction, 2.0f, &box, mat3_identity, -1, 0, vec3_origin, mat3_identity );
		CRC32_UpdateChecksum( crc, &n, sizeof( n ) );
		for( int j = 0; j < n; j++ )
		{
			CM_TestContactCRC( crc, contacts[j] );
		}
		idRotation rotation( start + idVec3( 8, 0, 0 ), idVec3( 0, 0, 1 ), 30.0f );
		memset( &trace, 0, sizeof( trace ) );
		Rotation( &trace, start, rotation, &box, mat3_identity, -1, 0, vec3_origin, mat3_identity );
		CRC32_UpdateChecksum( crc, &trace.fraction, sizeof( trace.fraction ) );
		CRC32_UpdateChecksum( crc, &trace.endpos, sizeof( trace.endpos ) );
		CM_TestContactCRC( crc, trace.c );
	}
	CRC32_FinishChecksum( crc );
	return crc;
}

//puncho start - P2b F2: the pointContents audit's reference: every brush of a model once (via local visited set),
// each tested as PointContentsInNode tests a brush
static void CM_SelfTestCollectBrushes( const cm_node_t* node, cmVisitedSet_t& visited, idList<const cm_brush_t*>& brushes )
{
	for( ; node != NULL; node = node->children[0] )
	{
		for( const cm_brushRef_t* bref = node->brushes; bref; bref = bref->next )
		{
			if( visited.Visit( bref->b ) )
			{
				brushes.Append( bref->b );
			}
		}
		if( node->planeType == -1 )
		{
			break;
		}
		CM_SelfTestCollectBrushes( node->children[1], visited, brushes );
	}
}

static bool CM_SelfTestBrushHoldsPoint( const cm_brush_t* b, const idVec3& p )
{
	for( int i = 0; i < 3; i++ )
	{
		if( p[i] < b->bounds[0][i] || p[i] > b->bounds[1][i] )
		{
			return false;
		}
	}
	for( int i = 0; i < b->numPlanes; i++ )
	{
		if( b->planes[i].Distance( p ) >= 0.0f )
		{
			return false;
		}
	}
	return true;
}
//puncho end

int idCollisionModelManagerLocal::SelfTestScaledModels()
{
	int failures = 0;

	// 1. Canonical name format/parse, unit short-circuit, glTF # fragment, and invalid scale guards
	{
		idStr formatted, baseOut;
		idVec3 canonScale, parsedScale;

		if( !FormatScaledModelName( "models/foo.glb#Mesh_0", idVec3( 2.0f, 1.0f, 1.0f ), formatted, &canonScale ) ||
			formatted.Icmp( "models/foo.glb#Mesh_0?scale=2,1,1" ) != 0 ||
			!ParseScaledModelName( formatted.c_str(), baseOut, parsedScale ) ||
			baseOut.Icmp( "models/foo.glb#Mesh_0" ) != 0 ||
			!parsedScale.Compare( idVec3( 2.0f, 1.0f, 1.0f ), 1e-6f ) )
		{
			common->Printf( "cm_selfTest scaled: glTF #fragment format/parse failed ('%s')\n", formatted.c_str() );
			failures++;
		}

		if( !FormatScaledModelName( "models/foo.glb", idVec3( 1.00005f, 0.99995f, 1.0f ), formatted, &canonScale ) ||
			formatted.Icmp( "models/foo.glb" ) != 0 ||
			!canonScale.Compare( idVec3( 1.0f, 1.0f, 1.0f ), 1e-6f ) )
		{
			common->Printf( "cm_selfTest scaled: unit short-circuit format failed ('%s')\n", formatted.c_str() );
			failures++;
		}

		const float nanVal = std::numeric_limits< float >::quiet_NaN();
		const float infVal = std::numeric_limits< float >::infinity();
		const idVec3 badScales[] =
		{
			idVec3( 0.0f, 1.0f, 1.0f ),
			idVec3( -1.0f, 1.0f, 1.0f ),
			idVec3( 0.005f, 1.0f, 1.0f ),
			idVec3( CM_SCALE_MAX * 2.0f, 1.0f, 1.0f ),
			idVec3( nanVal, 1.0f, 1.0f ),
			idVec3( infVal, 1.0f, 1.0f )
		};
		for( int i = 0; i < ( int )( sizeof( badScales ) / sizeof( badScales[0] ) ); i++ )
		{
			if( FormatScaledModelName( "models/foo.glb", badScales[i], formatted ) )
			{
				common->Printf( "cm_selfTest scaled: bad scale #%d unexpectedly formatted\n", i );
				failures++;
			}
		}

		const char* badNames[] =
		{
			"models/foo.glb?scale=bad",
			"models/foo.glb?scale=1,2",
			"models/foo.glb?scale=2,2,2?scale=3,3,3",
			"?scale=2,2,2",
			"models/foo.glb?scale=-1,1,1",
			"models/foo.glb?scale= 2,1,1",
			"models/foo.glb?scale=\v2,1,1",
			"models/foo.glb?scale=0x2p0,1,1",
			"models/foo.glb?scale=2,1,1extra",
			"models/foo.glb?scale=0.005,1,1",
			"models/foo.glb?scale=1e6,1,1"
		};
		const int beforeBadLoad = numModels;
		for( int i = 0; i < ( int )( sizeof( badNames ) / sizeof( badNames[0] ) ); i++ )
		{
			cmHandle_t dummy = -1;
			if( ParseScaledModelName( badNames[i], baseOut, parsedScale ) || LoadModel( badNames[i], false, dummy ) )
			{
				common->Printf( "cm_selfTest scaled: malformed name '%s' unexpectedly accepted\n", badNames[i] );
				failures++;
			}
		}
		if( numModels != beforeBadLoad )
		{
			common->Printf( "cm_selfTest scaled: malformed names mutated numModels (%d -> %d)\n", beforeBadLoad, numModels );
			failures++;
		}
	}

	// 2. Analytic cube oracle via CloneScaledModel (uniform 0.5, non-uniform 2 1 1 @ 90 yaw, anisotropic 2.5 0.4 1.75 @ 30/45/60)
	if( numModels < CM_MODEL_MAX_NORMAL )
	{
		idTraceModel cubeTrm;
		cubeTrm.SetupBox( idBounds( idVec3( -16.0f, -16.0f, -16.0f ), idVec3( 16.0f, 16.0f, 16.0f ) ) );
		const idMaterial* solidMat = declManager->FindMaterial( "_default" );
		SetupTrmModel( cubeTrm, solidMat );
		cm_model_t* trmCm = GetMainQueryContext()->trmModel;
		const int savedTrmEdges = trmCm->numEdges;
		trmCm->numEdges = cubeTrm.numEdges + 1;
		for( int e = 1; e <= cubeTrm.numEdges; e++ )
		{
			trmCm->edges[e].numUsers = 2;
		}
		cm_model_t* baseCube = CloneScaledModel( trmCm, "__cm_selftest_cube_base", idVec3( 1.0f, 1.0f, 1.0f ) );
		for( int e = 1; e <= cubeTrm.numEdges; e++ )
		{
			trmCm->edges[e].numUsers = 0;
		}
		trmCm->numEdges = savedTrmEdges;
		if( baseCube == NULL )
		{
			common->Printf( "cm_selfTest scaled: failed to clone analytic base cube\n" );
			failures++;
		}
		else
		{
			const idVec3 testScales[3] =
			{
				idVec3( 0.5f, 0.5f, 0.5f ),
				idVec3( 2.0f, 1.0f, 1.0f ),
				idVec3( 2.5f, 0.4f, 1.75f )
			};
			const idMat3 testAxes[3] =
			{
				mat3_identity,
				idAngles( 0.0f, 90.0f, 0.0f ).ToMat3(),
				idAngles( 30.0f, 45.0f, 60.0f ).ToMat3()
			};
			const idVec3 modelOrigin( 128.0f, -64.0f, 32.0f );
			// Use a 6-unit half-extent box so it stays strictly inside all scaled face widths (min half-extent 6.4 on case 2)
			idTraceModel probeBox;
			probeBox.SetupBox( idBounds( idVec3( -6.0f, -6.0f, -6.0f ), idVec3( 6.0f, 6.0f, 6.0f ) ) );

			for( int c = 0; c < 3; c++ )
			{
				const idVec3 sc = testScales[c];
				const idMat3 rot = testAxes[c];
				cm_model_t* scaled = CloneScaledModel( baseCube, va( "__cm_selftest_cube_%d", c ), sc );
				if( scaled == NULL )
				{
					common->Printf( "cm_selfTest scaled: CloneScaledModel failed on case %d\n", c );
					failures++;
					continue;
				}
				const int slot = numModels;
				models[slot] = scaled;
				numModels++;

				// Bounds check
				idBounds b;
				GetModelBounds( slot, b );
				const idVec3 expHalf( 16.0f * sc.x, 16.0f * sc.y, 16.0f * sc.z );
				if( !b[0].Compare( -expHalf, 1e-3f ) || !b[1].Compare( expHalf, 1e-3f ) )
				{
					common->Printf( "cm_selfTest scaled: case %d bounds mismatch\n", c );
					failures++;
				}

				// Ray & box translations along each rotated local axis +X, +Y, +Z
				for( int a = 0; a < 3; a++ )
				{
					const idVec3 worldNormal = rot[a];
					const idVec3 rayStart = modelOrigin + worldNormal * ( expHalf[a] + 40.0f );
					const idVec3 rayEnd = modelOrigin - worldNormal * ( expHalf[a] + 40.0f );
					trace_t tr;
					Translation( &tr, rayStart, rayEnd, NULL, mat3_identity, CONTENTS_SOLID, slot, modelOrigin, rot );
					const float expDist = 40.0f;
					const float totalDist = 2.0f * ( expHalf[a] + 40.0f );
					const float hitDist = tr.fraction * totalDist;
					if( tr.fraction >= 1.0f || idMath::Fabs( hitDist - expDist ) > 0.5f ||
						idMath::Fabs( tr.c.normal.Length() - 1.0f ) > 1e-4f ||
						( tr.c.normal * worldNormal ) < 0.999f )
					{
						common->Printf( "cm_selfTest scaled: case %d axis %d ray mismatch (frac=%.6f hitDist=%.4f exp=%.4f nlen=%.6f dot=%.6f)\n",
							c, a, tr.fraction, hitDist, expDist, tr.c.normal.Length(), tr.c.normal * worldNormal );
						failures++;
					}

					// Swept probe box along worldNormal (unrotated box -> projected half extent = sum |n_k| * 6)
					const float boxProj = ( idMath::Fabs( worldNormal.x ) + idMath::Fabs( worldNormal.y ) + idMath::Fabs( worldNormal.z ) ) * 6.0f;
					const idVec3 boxStart = modelOrigin + worldNormal * ( expHalf[a] + boxProj + 32.0f );
					const idVec3 boxEnd = modelOrigin;
					trace_t btr;
					Translation( &btr, boxStart, boxEnd, &probeBox, mat3_identity, CONTENTS_SOLID, slot, modelOrigin, rot );
					const float boxHitDist = ( btr.endpos - modelOrigin ) * worldNormal;
					if( btr.fraction >= 1.0f || idMath::Fabs( boxHitDist - ( expHalf[a] + boxProj ) ) > 0.5f ||
						idMath::Fabs( btr.c.normal.Length() - 1.0f ) > 1e-4f ||
						( btr.c.normal * worldNormal ) < 0.999f )
					{
						common->Printf( "cm_selfTest scaled: case %d axis %d box mismatch (endDist=%.4f exp=%.4f nlen=%.6f dot=%.6f)\n",
							c, a, boxHitDist, expHalf[a] + boxProj, btr.c.normal.Length(), btr.c.normal * worldNormal );
						failures++;
					}

					// Contents inside vs outside
					const idVec3 ptIn = modelOrigin + worldNormal * ( expHalf[a] * 0.75f );
					const idVec3 ptOut = modelOrigin + worldNormal * ( expHalf[a] + 4.0f );
					if( ( Contents( ptIn, NULL, mat3_identity, CONTENTS_SOLID, slot, modelOrigin, rot ) & CONTENTS_SOLID ) == 0 ||
						( Contents( ptOut, NULL, mat3_identity, CONTENTS_SOLID, slot, modelOrigin, rot ) & CONTENTS_SOLID ) != 0 )
					{
						common->Printf( "cm_selfTest scaled: case %d axis %d point Contents mismatch\n", c, a );
						failures++;
					}
				}

				// Contacts + OQ-B4 GetModelPolygon feature check on +X face
				{
					contactInfo_t contacts[8];
					const idVec3 worldN = rot[0];
					const float boxProj = ( idMath::Fabs( worldN.x ) + idMath::Fabs( worldN.y ) + idMath::Fabs( worldN.z ) ) * 6.0f;
					const idVec3 contactStart = modelOrigin + worldN * ( expHalf[0] + boxProj + 0.5f );
					idVec6 dir6( -worldN.x, -worldN.y, -worldN.z, 0.0f, 0.0f, 0.0f );
					const int nc = Contacts( contacts, 8, contactStart, dir6, 2.0f, &probeBox, mat3_identity, CONTENTS_SOLID, slot, modelOrigin, rot );
					if( nc <= 0 || idMath::Fabs( contacts[0].normal.Length() - 1.0f ) > 1e-4f )
					{
						common->Printf( "cm_selfTest scaled: case %d Contacts failed (nc=%d nlen=%.6f)\n", c, nc, nc > 0 ? contacts[0].normal.Length() : 0.0f );
						failures++;
					}
					idFixedWinding polyW;
					if( GetModelNumPolygons( slot ) != 6 || !GetModelPolygon( slot, 0, polyW ) )
					{
						common->Printf( "cm_selfTest scaled: case %d GetModelPolygon / OQ-B4 check failed (numPolys=%d)\n", c, GetModelNumPolygons( slot ) );
						failures++;
					}
				}

				// Rotation sweep into +X face (pivot 4u outside +X, radius 5u crosses x=expHalf[0] at |y|=3 < min expHalf[1]=6.4)
				{
					const idVec3 worldN = rot[0];
					const idVec3 rotAxis = rot[2];
					const idVec3 pivot = modelOrigin + worldN * ( expHalf[0] + 4.0f );
					const idVec3 startPt = pivot + worldN * 5.0f;
					idRotation sweep( pivot, rotAxis, 180.0f );
					trace_t rtr;
					Rotation( &rtr, startPt, sweep, NULL, mat3_identity, CONTENTS_SOLID, slot, modelOrigin, rot );
					if( rtr.fraction >= 1.0f ||
						idMath::Fabs( rtr.c.normal.Length() - 1.0f ) > 1e-4f ||
						( rtr.c.normal * worldN ) < 0.999f )
					{
						common->Printf( "cm_selfTest scaled: case %d Rotation mismatch (frac=%.6f nlen=%.6f dot=%.6f)\n",
							c, rtr.fraction, rtr.c.normal.Length(), rtr.c.normal * worldN );
						failures++;
					}
				}

				// TrmFromModel on scaled cm_model_t
				{
					idTraceModel extracted;
					if( !TrmFromModel( scaled, extracted ) || !extracted.isConvex ||
						!extracted.bounds[0].Compare( -expHalf, 1e-2f ) || !extracted.bounds[1].Compare( expHalf, 1e-2f ) )
					{
						common->Printf( "cm_selfTest scaled: case %d TrmFromModel mismatch (convex=%d)\n", c, extracted.isConvex ? 1 : 0 );
						failures++;
					}
				}

				numModels--;
				models[slot] = NULL;
				numModelsHashed = 0;
				FreeModel( scaled );
			}
			FreeModel( baseCube );
		}
	}

	// 3. Live Suzanne cache deduplication & geometry check when on test_gltf2_models
	const cmHandle_t suzHalf = FindModel( "models/mapobjects/lofi/suzanne/suzanne.glb?scale=0.5,0.5,0.5" );
	const cmHandle_t suzWide = FindModel( "models/mapobjects/lofi/suzanne/suzanne.glb?scale=2,1,1" );
	if( suzHalf >= 0 && suzWide >= 0 )
	{
		const int countBefore = numModels;
		cmHandle_t hHalf1 = -1, hHalf2 = -1, hWide1 = -1;
		if( !LoadScaledModel( "models/mapobjects/lofi/suzanne/suzanne.glb", idVec3( 0.5f, 0.5f, 0.5f ), false, hHalf1 ) ||
			!LoadModel( "models/mapobjects/lofi/suzanne/suzanne.glb?scale=0.500,0.5,0.50", false, hHalf2 ) ||
			hHalf1 != suzHalf || hHalf2 != suzHalf )
		{
			common->Printf( "cm_selfTest scaled: suzanne 0.5 cache deduplication failed (%d, %d vs %d)\n", hHalf1, hHalf2, suzHalf );
			failures++;
		}
		if( !LoadScaledModel( "models/mapobjects/lofi/suzanne/suzanne.glb", idVec3( 2.0f, 1.0f, 1.0f ), false, hWide1 ) ||
			hWide1 != suzWide )
		{
			common->Printf( "cm_selfTest scaled: suzanne 2,1,1 cache deduplication failed (%d vs %d)\n", hWide1, suzWide );
			failures++;
		}

		idBounds bHalf, bWide;
		GetModelBounds( suzHalf, bHalf );
		GetModelBounds( suzWide, bWide );
		// (2,1,1) vs (0.5,0.5,0.5) must be 4x in X and 2x in Y & Z
		if( idMath::Fabs( bWide[1].x - bHalf[1].x * 4.0f ) > 1e-2f ||
			idMath::Fabs( bWide[0].x - bHalf[0].x * 4.0f ) > 1e-2f ||
			idMath::Fabs( bWide[1].y - bHalf[1].y * 2.0f ) > 1e-2f ||
			idMath::Fabs( bWide[1].z - bHalf[1].z * 2.0f ) > 1e-2f )
		{
			common->Printf( "cm_selfTest scaled: suzanne bounds ratio mismatch\n" );
			failures++;
		}

		// Sweep player box into misc_model_0's exact orientation (angles 0 90 0, modelscale_vec 2 1 1)
		const idMat3 rot90 = idAngles( 0.0f, 90.0f, 0.0f ).ToMat3();
		const idVec3 org( -480.0f, -88.0f, 32.0f );
		idTraceModel playerBox;
		playerBox.SetupBox( idBounds( idVec3( -16.0f, -16.0f, -36.0f ), idVec3( 16.0f, 16.0f, 36.0f ) ) );
		trace_t tr;
		Translation( &tr, org + idVec3( 0.0f, 128.0f, 0.0f ), org, &playerBox, mat3_identity, CONTENTS_SOLID, suzWide, org, rot90 );
		const float expectedFrontY = org.y + bWide[1].x + 16.0f;
		if( tr.fraction >= 1.0f ||
			idMath::Fabs( tr.c.normal.Length() - 1.0f ) > 1e-4f ||
			tr.endpos.y < expectedFrontY - 8.0f )
		{
			common->Printf( "cm_selfTest scaled: suzanne 2,1,1 player sweep failed (frac=%.6f endY=%.2f expFrontY=%.2f nlen=%.6f)\n",
				tr.fraction, tr.endpos.y, expectedFrontY, tr.c.normal.Length() );
			failures++;
		}
		if( numModels != countBefore )
		{
			common->Printf( "cm_selfTest scaled: suzanne cache reuse unexpectedly added models (%d -> %d)\n", countBefore, numModels );
			failures++;
		}
	}

	common->Printf( "cm_selfTest scaled: failures %d\n", failures );
	return failures;
}

void idCollisionModelManagerLocal::SelfTest( int count, int seed )
{
	if( numModels == 0 || models == NULL || models[0] == NULL )
	{
		common->Printf( "cm_selfTest: load a map first\n" );
		return;
	}
	count = idMath::ClampInt( 1, 100000, count );
	idRandom random( seed );
	int boundsFailures = 0, pointFailures = 0, contentsFailures = 0, chordFailures = 0;
	idTraceModel tiny;
	tiny.SetupBox( 0.01f );
	//puncho start - P2b F2: the pointContents audit on the contents check's points. A = the leaf's brushes only
	// (v0001.8), B = PointContents as cm_pointContentsAncestors sets it, the reference = every brush of the world model
	idList<const cm_brush_t*> worldBrushes;
	worldBrushes.SetGranularity( 4096 );
	{
		cmVisitedSet_t brushVisited;
		brushVisited.Reserve( models[0]->numBrushes );
		CM_SelfTestCollectBrushes( models[0]->node, brushVisited, worldBrushes );
	}
	int pcChanged = 0, pcWater = 0, pcSolid = 0, pcPlayerClip = 0, pcMonsterClip = 0, pcOther = 0, pcMismatch = 0, pcMiss = 0;
	//puncho end
	for( int i = 0; i < count; i++ )
	{
		idVec3 origin, pivot, extent, axis;
		for( int j = 0; j < 3; j++ )
		{
			origin[j] = random.CRandomFloat() * 4096.0f;
			pivot[j] = random.CRandomFloat() * 4096.0f;
			extent[j] = 1.0f + random.RandomFloat() * 63.0f;
			axis[j] = random.CRandomFloat();
		}
		if( axis.Normalize() == 0.0f )
		{
			axis.Set( 0, 0, 1 );
		}
		float angle = ( 180.0f + random.RandomFloat() * 540.0f ) * ( ( i & 1 ) ? -1.0f : 1.0f );
		idMat3 modelAxis = idAngles( random.RandomFloat() * 360, random.RandomFloat() * 360, random.RandomFloat() * 360 ).ToMat3();
		if( i == 0 )
		{
			origin.Zero(); pivot.Set( 1000, 0, 0 ); extent.Set( 16, 16, 16 ); axis.Set( 0, 0, 1 ); angle = 270.0f; modelAxis.Identity();
		}
		idBounds local( -extent, extent ), swept, sweptPoint;
		idRotation rotation( pivot, axis, angle );
		swept.FromBoundsRotation( local, origin, modelAxis, rotation );
		swept.ExpandSelf( CM_BOX_EPSILON );
		sweptPoint.FromPointRotation( origin, rotation );
		sweptPoint.ExpandSelf( CM_BOX_EPSILON );
		idVec3 corners[8];
		local.ToPoints( corners );
		for( int j = 0; j < 8; j++ )
		{
			corners[j] = corners[j] * modelAxis + origin;
		}
		bool badBounds = false, badPoint = false;
		int samples = ( int )idMath::Ceil( idMath::Fabs( angle ) );
		for( int step = 0; step <= samples; step++ )
		{
			rotation.SetAngle( angle * step / samples );
			badPoint |= !sweptPoint.ContainsPoint( origin * rotation );
			for( int j = 0; j < 8; j++ )
			{
				badBounds |= !swept.ContainsPoint( corners[j] * rotation );
			}
		}
		boundsFailures += badBounds;
		pointFailures += badPoint;

		idVec3 point;
		for( int j = 0; j < 3; j++ )
		{
			point[j] = models[0]->bounds[0][j] + random.RandomFloat() * ( models[0]->bounds[1][j] - models[0]->bounds[0][j] );
		}
		idVec3 transformed = point * modelAxis;
		int pointContents = Contents( transformed, NULL, mat3_identity, -1, 0, vec3_origin, modelAxis );
		int boxContents = Contents( transformed, &tiny, modelAxis, -1, 0, vec3_origin, modelAxis );
		// A finite box may straddle a surface; only compare samples where the identity oracle agrees.
		int reference = Contents( point, NULL, mat3_identity, -1, 0, vec3_origin, mat3_identity );
		if( boxContents == reference && pointContents != boxContents )
		{
			contentsFailures++;
		}
		//puncho start - P2b F2: changed = A != B, by B's class (the first match of water, solid, playerclip, monsterclip);
		// mismatch = B is neither the contents of a brush that holds the point nor 0 with no such brush; miss = B 0 inside one
		const int leafOnly = PointContentsInNode( point, PointNode( point, models[0] ) );
		const int current = PointContents( point, 0 );
		int held = 0;
		bool currentHeld = false;
		for( int j = 0; j < worldBrushes.Num(); j++ )
		{
			if( CM_SelfTestBrushHoldsPoint( worldBrushes[j], point ) )
			{
				held |= worldBrushes[j]->contents;
				currentHeld |= ( worldBrushes[j]->contents == current );
			}
		}
		if( leafOnly != current )
		{
			pcChanged++;
			if( current & CONTENTS_WATER )
			{
				pcWater++;
			}
			else if( current & CONTENTS_SOLID )
			{
				pcSolid++;
			}
			else if( current & CONTENTS_PLAYERCLIP )
			{
				pcPlayerClip++;
			}
			else if( current & CONTENTS_MONSTERCLIP )
			{
				pcMonsterClip++;
			}
			else
			{
				pcOther++;
			}
		}
		if( current != 0 ? !currentHeld : held != 0 )
		{
			pcMismatch++;
		}
		if( current == 0 && held != 0 )
		{
			pcMiss++;
		}
		//puncho end

		float radius = 1.0f + random.RandomFloat() * 2999.0f;
		angle = 30.0f + random.RandomFloat() * 140.0f;
		rotation.Set( point - idVec3( radius, 0, 0 ), idVec3( 0, 0, 1 ), angle );
		trace_t full, part;
		Rotation( &full, point, rotation, NULL, mat3_identity, -1, 0, vec3_origin, mat3_identity );
		// Splitting the sweep restarts the expel-zone rules at every boundary and is
		// not an oracle for the original sweep. Keep its start and angle identical.
		GetMainQueryContext()->selfTestFullTraversal = true;
		Rotation( &part, point, rotation, NULL, mat3_identity, -1, 0, vec3_origin, mat3_identity );
		GetMainQueryContext()->selfTestFullTraversal = false;
		const float referenceFraction = part.fraction;
		if( ( full.fraction < 1.0f ) != ( referenceFraction < 1.0f ) || idMath::Fabs( full.fraction - referenceFraction ) > 0.00001f )
		{
			if( chordFailures < 8 )
			{
				common->Printf( "cm_selfTest chord case %d: start %.6f %.6f %.6f radius %.6f angle %.6f full %.9f reference %.9f\n",
					i, point.x, point.y, point.z, radius, angle, full.fraction, referenceFraction );
			}
			chordFailures++;
		}
	}
	common->Printf( "cm_selfTest: pointContents samples %d changed %d water %d solid %d playerclip %d monsterclip %d other %d mismatch %d miss %d\n",
		count, pcChanged, pcWater, pcSolid, pcPlayerClip, pcMonsterClip, pcOther, pcMismatch, pcMiss );	//puncho - P2b F2
	unsigned int digest = SelfTestDigest( count, seed );
	GetMainQueryContext()->checkCount = 0xFFFFFFFEu - ( uint32 )( count & ~1 );
	unsigned int wrapDigest = SelfTestDigest( count, seed );
	bool equal = digest == wrapDigest;
	const int scaledFailures = SelfTestScaledModels();
	common->Printf( "cm_selfTest: bounds %d/%d point %d/%d contents %d/%d chord %d/%d scaled %d digest 0x%08x wrap %s mergesRefused %d polygonsRefused %d\n",
		boundsFailures, count, pointFailures, count, contentsFailures, count, chordFailures, count, scaledFailures, digest, equal ? "equal" : "DIFFERENT", numMergesRefused, numPolygonsRefused );
	common->Printf( "%s\n", ( boundsFailures || pointFailures || contentsFailures || chordFailures || scaledFailures || !equal ) ? "FAIL" : "PASS" );
}
#endif
