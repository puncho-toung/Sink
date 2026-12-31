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

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include <cmath>
#include <cfloat>
#include <cstdlib>
#include "Game_local.h"
#include "Destructible_local.h"
#include "physics/Physics_SJWorld.h"
#include "physics/Physics_SJLight.h"

namespace
{
idStr					capturedDestructMapName;
idList<destructObject_t>	capturedDestructObjects;

void EnsureImplicitEntityDef( const char* name, const char* spawnclass, const char* declText )
{
	if( declManager == NULL || name == NULL || spawnclass == NULL || declText == NULL )
	{
		return;
	}

	const idDeclEntityDef* existing = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, name, false ) );
	if( existing == NULL )
	{
		const idDecl* decl = declManager->FindDeclWithoutParsing( DECL_ENTITYDEF, name, true );
		if( decl == NULL )
		{
			const int count = declManager->GetNumDecls( DECL_ENTITYDEF );
			if( count > 0 )
			{
				decl = declManager->DeclByIndex( DECL_ENTITYDEF, count - 1, false );
			}
		}
		if( decl != NULL && idStr::Icmp( decl->GetName(), name ) == 0 )
		{
			const_cast<idDecl*>( decl )->SetText( declText );
		}
		existing = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, name, false ) );
	}

	if( existing != NULL && existing->IsImplicit() )
	{
		const char* curSpawnClass = existing->dict.GetString( "spawnclass", "" );
		if( existing->GetState() == DS_DEFAULTED || idStr::Icmp( curSpawnClass, spawnclass ) != 0 )
		{
			idDeclEntityDef* mutableDecl = const_cast<idDeclEntityDef*>( existing );
			mutableDecl->SetText( declText );
			mutableDecl->Invalidate();
			mutableDecl->EnsureNotPurged();
		}
	}
}

bool ComputeMapEntityBrushBounds( const idMapEntity* mapEnt, idList<idBounds>& outBrushBounds )
{
	if( mapEnt == NULL )
	{
		return false;
	}

	bool anyAdded = false;
	const idVec3 origin = mapEnt->epairs.GetVector( "origin", "0 0 0" );
	for( int p = 0; p < mapEnt->GetNumPrimitives(); ++p )
	{
		const idMapPrimitive* prim = mapEnt->GetPrimitive( p );
		if( prim == NULL || prim->GetType() != idMapPrimitive::TYPE_BRUSH )
		{
			continue;
		}
		const idMapBrush* brush = static_cast<const idMapBrush*>( prim );
		const int nSides = brush->GetNumSides();
		if( nSides < 4 )
		{
			continue;
		}

		bool hasSolid = false;
		bool hasDrawn = false;
		bool skipBrush = false;
		bool allOrigin = true;
		idList<idPlane> planes;
		planes.SetNum( nSides );
		for( int s = 0; s < nSides; ++s )
		{
			const idMapBrushSide* side = brush->GetSide( s );
			planes[s] = side->GetPlane();
			const char* matName = side->GetMaterial();
			if( matName == NULL || matName[0] == '\0' )
			{
				hasSolid = true;
				allOrigin = false;
				continue;
			}
			if( idStr::Icmp( matName, "textures/common/origin" ) != 0 &&
				idStr::Icmp( matName, "common/origin" ) != 0 )
			{
				allOrigin = false;
			}
			if( idStr::FindText( matName, "visportal", false ) >= 0 ||
				idStr::FindText( matName, "playerclip", false ) >= 0 ||
				idStr::FindText( matName, "monsterclip", false ) >= 0 ||
				idStr::FindText( matName, "common/trigger", false ) >= 0 ||
				idStr::FindText( matName, "common/nodrawnonsolid", false ) >= 0 ||
				idStr::FindText( matName, "common/clip", false ) >= 0 ||
				idStr::FindText( matName, "common/weapclip", false ) >= 0 )
			{
				skipBrush = true;
				break;
			}
			if( idStr::Icmp( matName, "textures/common/nodraw" ) == 0 ||
				idStr::Icmp( matName, "common/nodraw" ) == 0 )
			{
				continue;
			}
			const idMaterial* mat = declManager->FindMaterial( matName, false );
			if( mat != NULL )
			{
				const int cf = mat->GetContentFlags();
				if( ( cf & ( CONTENTS_AREAPORTAL | CONTENTS_PLAYERCLIP | CONTENTS_MONSTERCLIP | CONTENTS_TRIGGER ) ) != 0 )
				{
					skipBrush = true;
					break;
				}
				if( ( cf & CONTENTS_SOLID ) != 0 )
				{
					hasSolid = true;
				}
				if( mat->IsDrawn() )
				{
					hasDrawn = true;
				}
			}
			else
			{
				hasSolid = true;
				hasDrawn = true;
			}
		}
		if( allOrigin || skipBrush || !hasSolid || !hasDrawn )
		{
			continue;
		}

		idBounds bb;
		bb.Clear();
		bool anyVert = false;
		for( int s = 0; s < nSides; ++s )
		{
			idFixedWinding w;
			w.BaseForPlane( planes[s] );
			bool clippedOut = false;
			for( int j = 0; j < nSides; ++j )
			{
				if( j != s )
				{
					if( !w.ClipInPlace( -planes[j], 0.01f, true ) )
					{
						clippedOut = true;
						break;
					}
				}
			}
			if( clippedOut || w.GetNumPoints() < 3 )
			{
				continue;
			}
			for( int k = 0; k < w.GetNumPoints(); ++k )
			{
				const idVec3 pt = w[k].ToVec3();
				bb.AddPoint( origin + pt );
				anyVert = true;
			}
		}
		if( anyVert && !bb.IsCleared() )
		{
			outBrushBounds.Append( bb );
			anyAdded = true;
		}
	}
	return anyAdded;
}
} // namespace

void SJ_RegisterDestructEntityDefs()
{
	static const char* const funcDestructText =
		"entityDef func_destruct\n"
		"{\n"
		"\t\"spawnclass\"\t\t\"idFuncDestruct\"\n"
		"\t\"health\"\t\t\t\"40\"\n"
		"\t\"min_damage\"\t\t\"10\"\n"
		"\t\"chunk_health\"\t\t\"40\"\n"
		"\t\"chunk_decay\"\t\t\"0\"\n"
		"\t\"light_volume_u3\"\t\"512\"\n"
		"\t\"break_mode\"\t\t\"all\"\n"
		"}\n";

	static const char* const funcDestructPieceText =
		"entityDef func_destruct_piece\n"
		"{\n"
		"\t\"spawnclass\"\t\t\"idDestructPiece\"\n"
		"\t\"health\"\t\t\t\"40\"\n"
		"\t\"density\"\t\t\t\"0.5\"\n"
		"\t\"friction\"\t\t\"0.4\"\n"
		"\t\"bouncyness\"\t\t\"0.15\"\n"
		"\t\"nodrop\"\t\t\t\"1\"\n"
		"\t\"persist_lifetime\"\t\"0\"\n"
		"}\n";

	EnsureImplicitEntityDef( "func_destruct", "idFuncDestruct", funcDestructText );
	EnsureImplicitEntityDef( "func_destruct_piece", "idDestructPiece", funcDestructPieceText );
}

void SJ_ClearCapturedDestructBrushes()
{
	capturedDestructMapName.Clear();
	capturedDestructObjects.Clear();
}

const destructObject_t* SJ_FindCapturedDestructObject( const char* entityName, uint64_t expectedSourceHash64 )
{
	if( entityName == NULL || entityName[0] == '\0' )
	{
		return NULL;
	}
	for( int i = 0; i < capturedDestructObjects.Num(); ++i )
	{
		const destructObject_t& obj = capturedDestructObjects[i];
		if( idStr::Icmp( obj.name.c_str(), entityName ) == 0 )
		{
			if( expectedSourceHash64 == 0ull || obj.sourceHash64 == 0ull || obj.sourceHash64 == expectedSourceHash64 )
			{
				return &obj;
			}
		}
	}
	return NULL;
}

void SJ_CaptureDestructBrushes( idMapFile* mapFile )
{
	SJ_RegisterDestructEntityDefs();

	if( mapFile == NULL )
	{
		return;
	}

	bool anyPrimitives = false;
	for( int i = 1; i < mapFile->GetNumEntities(); ++i )
	{
		const idMapEntity* mapEnt = mapFile->GetEntity( i );
		const char* cls = mapEnt->epairs.GetString( "classname", "" );
		const bool isDestruct = idDeclEntityDef::IsDestructClass( cls );
		if( isDestruct && mapEnt->GetNumPrimitives() > 0 )
		{
			anyPrimitives = true;
			break;
		}
	}

	// Preserve captured records across sameMap restart after primitives were already stripped,
	// and skip scanning worldspawn brushes when the map has 0 func_destruct entities with primitives.
	if( !anyPrimitives )
	{
		if( !( capturedDestructObjects.Num() > 0 && idStr::Icmp( capturedDestructMapName.c_str(), mapFile->GetName() ) == 0 ) )
		{
			capturedDestructObjects.Clear();
			capturedDestructMapName = mapFile->GetName();
		}
		return;
	}

	capturedDestructObjects.Clear();
	capturedDestructMapName = mapFile->GetName();

	idList<idBounds> worldAnchors;
	bool worldAnchorsComputed = false;

	for( int i = 1; i < mapFile->GetNumEntities(); ++i )
	{
		const idMapEntity* mapEnt = mapFile->GetEntity( i );
		const char* cls = mapEnt->epairs.GetString( "classname", "" );
		if( !idDeclEntityDef::IsDestructClass( cls ) )
		{
			continue;
		}

		const char* entName = mapEnt->epairs.GetString( "name", "" );
		const uint64_t sourceHash = Destruct_ComputeEntitySourceHash( mapEnt );
		const destructObject_t* prebaked = Destruct_FindLoadedBprocObject( entName, sourceHash );
		if( prebaked != NULL )
		{
			capturedDestructObjects.Append( *prebaked );
			continue;
		}

		if( mapEnt->GetNumPrimitives() <= 0 )
		{
			continue;
		}

		const char* anchorSides = mapEnt->epairs.GetString( "anchor_sides", "" );
		const bool anchorNone = ( idStr::Icmp( anchorSides, "none" ) == 0 );
		const bool isDynamicVessel = mapEnt->epairs.GetBool( "dynamic_vessel", "0" );
		const bool useWorldAnchors = !anchorNone && !isDynamicVessel;

		if( useWorldAnchors && !worldAnchorsComputed )
		{
			worldAnchorsComputed = true;
			if( mapFile->GetNumEntities() > 0 )
			{
				ComputeMapEntityBrushBounds( mapFile->GetEntity( 0 ), worldAnchors );
			}
		}

		destructObject_t cookedObj;
		idStr error;
		if( Destruct_CookMapEntity( mapEnt, i, useWorldAnchors ? &worldAnchors : NULL, cookedObj, error ) )
		{
			capturedDestructObjects.Append( cookedObj );
		}
		else
		{
			common->Warning( "func_destruct '%s' (map entity %d): cook failed (%s)", entName, i, error.c_str() );
		}
	}
}

bool Destruct_BuildPieceTraceModel( const destructObject_t& obj, int pieceId, bool centeredAtCom, idTraceModel& outTrm )
{
	if( pieceId < 0 || pieceId >= obj.pieces.Num() )
	{
		idBounds box;
		Destruct_ClampBoxHalfExtents( idBounds(), box );
		outTrm.SetupBox( box );
		return false;
	}

	const destructPiece_t& pc = obj.pieces[pieceId];
	const idVec3 originShift = centeredAtCom ? -pc.comLocal : vec3_origin;

	idBounds fallbackBounds = pc.boundsLocal;
	if( centeredAtCom && !fallbackBounds.IsCleared() )
	{
		fallbackBounds.TranslateSelf( originShift );
	}
	Destruct_ClampBoxHalfExtents( fallbackBounds, fallbackBounds );

	if( pc.numHullVerts < 4 || pc.numHullVerts > uint32_t( MAX_TRACEMODEL_VERTS ) ||
		pc.numHullFaces < 4 || pc.numHullFaces > uint32_t( MAX_TRACEMODEL_POLYS ) ||
		pc.firstHullVert + pc.numHullVerts > uint32_t( obj.hullVerts.Num() ) ||
		pc.firstHullFace + pc.numHullFaces > uint32_t( obj.hullFaces.Num() ) )
	{
		common->Warning( "Destruct_BuildPieceTraceModel: '%s' piece %d fell back to box hull (verts=%u, faces=%u)",
						 obj.name.c_str(), pieceId, pc.numHullVerts, pc.numHullFaces );
		outTrm.SetupBox( fallbackBounds );
		return false;
	}

	outTrm.SetupBox( fallbackBounds );
	outTrm.type = TRM_CUSTOM;
	outTrm.isConvex = true;
	outTrm.numVerts = int( pc.numHullVerts );
	outTrm.bounds.Clear();
	for( int v = 0; v < outTrm.numVerts; ++v )
	{
		outTrm.verts[v] = obj.hullVerts[int( pc.firstHullVert ) + v] + originShift;
		outTrm.bounds.AddPoint( outTrm.verts[v] );
	}

	for( int axis = 0; axis < 3; ++axis )
	{
		if( outTrm.bounds[1][axis] - outTrm.bounds[0][axis] < 0.2f )
		{
			common->Warning( "Destruct_BuildPieceTraceModel: '%s' piece %d fell back to box hull (thin axis %d)",
							 obj.name.c_str(), pieceId, axis );
			outTrm.SetupBox( fallbackBounds );
			return false;
		}
	}

	int numEdges = 0;
	int edgeV0[MAX_TRACEMODEL_EDGES + 1] = {};
	int edgeV1[MAX_TRACEMODEL_EDGES + 1] = {};
	auto findOrAddEdge = [&]( int a, int b ) -> int
	{
		for( int e = 1; e <= numEdges; ++e )
		{
			if( edgeV0[e] == a && edgeV1[e] == b )
			{
				return e;
			}
			if( edgeV0[e] == b && edgeV1[e] == a )
			{
				return -e;
			}
		}
		if( numEdges >= MAX_TRACEMODEL_EDGES )
		{
			return 0;
		}
		++numEdges;
		edgeV0[numEdges] = a;
		edgeV1[numEdges] = b;
		outTrm.edges[numEdges].v[0] = a;
		outTrm.edges[numEdges].v[1] = b;
		outTrm.edges[numEdges].normal.Zero();
		return numEdges;
	};

	outTrm.numPolys = int( pc.numHullFaces );
	for( int f = 0; f < outTrm.numPolys; ++f )
	{
		const destructHullFace_t& hf = obj.hullFaces[int( pc.firstHullFace ) + f];
		if( hf.numRingVerts < 3 || hf.numRingVerts > uint32_t( MAX_TRACEMODEL_POLYEDGES ) ||
			hf.firstRingVert + hf.numRingVerts > uint32_t( obj.hullFaceVerts.Num() ) )
		{
			common->Warning( "Destruct_BuildPieceTraceModel: '%s' piece %d fell back to box hull (face %d ring verts=%u)",
							 obj.name.c_str(), pieceId, f, hf.numRingVerts );
			outTrm.SetupBox( fallbackBounds );
			return false;
		}

		traceModelPoly_t& poly = outTrm.polys[f];
		poly.numEdges = int( hf.numRingVerts );
		poly.normal = hf.plane.Normal();
		if( poly.normal.LengthSqr() < 1.0e-6f )
		{
			common->Warning( "Destruct_BuildPieceTraceModel: '%s' piece %d fell back to box hull (zero face normal)",
							 obj.name.c_str(), pieceId );
			outTrm.SetupBox( fallbackBounds );
			return false;
		}
		poly.normal.Normalize();
		poly.bounds.Clear();

		for( int k = 0; k < poly.numEdges; ++k )
		{
			const int vA = int( obj.hullFaceVerts[int( hf.firstRingVert ) + uint32_t( k )] );
			const int vB = int( obj.hullFaceVerts[int( hf.firstRingVert ) + uint32_t( ( k + 1 ) % poly.numEdges )] );
			if( vA < 0 || vA >= outTrm.numVerts || vB < 0 || vB >= outTrm.numVerts || vA == vB )
			{
				common->Warning( "Destruct_BuildPieceTraceModel: '%s' piece %d fell back to box hull (invalid ring vert index)",
								 obj.name.c_str(), pieceId );
				outTrm.SetupBox( fallbackBounds );
				return false;
			}
			const int signedEdge = findOrAddEdge( vA, vB );
			if( signedEdge == 0 )
			{
				common->Warning( "Destruct_BuildPieceTraceModel: '%s' piece %d fell back to box hull (edge cap > %d)",
								 obj.name.c_str(), pieceId, MAX_TRACEMODEL_EDGES );
				outTrm.SetupBox( fallbackBounds );
				return false;
			}
			poly.edges[k] = signedEdge;
			poly.bounds.AddPoint( outTrm.verts[vA] );
		}
		// Preserve the exact cooked half-space plane distance (shifted by originShift) so SJ_TraceShape::BrushCorners
		// recovers exact triple-plane intersections within 2^-20 tolerance; fall back to firstVert projection if plane is unset.
		const float planeNormalLen = hf.plane.Normal().Length();
		if( planeNormalLen > 1.0e-4f )
		{
			poly.dist = ( hf.plane.Dist() / planeNormalLen ) + ( poly.normal * originShift );
		}
		else
		{
			const int firstVert = int( obj.hullFaceVerts[hf.firstRingVert] );
			poly.dist = poly.normal * outTrm.verts[firstVert];
		}
	}

	outTrm.numEdges = numEdges;
	outTrm.offset = centeredAtCom ? vec3_origin : pc.comLocal;
	outTrm.GenerateEdgeNormals();

	float testMass = 0.0f;
	idVec3 testCom;
	idMat3 testInertia;
	outTrm.GetMassProperties( 1.0f, testMass, testCom, testInertia );
	if( !std::isfinite( testMass ) || testMass <= 1.0e-4f ||
		!std::isfinite( testInertia[0][0] ) || !std::isfinite( testInertia[1][1] ) || !std::isfinite( testInertia[2][2] ) ||
		testInertia[0][0] <= 1.0e-5f || testInertia[1][1] <= 1.0e-5f || testInertia[2][2] <= 1.0e-5f )
	{
		common->Warning( "Destruct_BuildPieceTraceModel: '%s' piece %d fell back to box hull (degenerate mass properties)",
						 obj.name.c_str(), pieceId );
		outTrm.SetupBox( fallbackBounds );
		return false;
	}

	return true;
}

/*
===============================================================================

	idDestructPiece

===============================================================================
*/

CLASS_DECLARATION( idMoveable, idDestructPiece )
END_CLASS

idDestructPiece::idDestructPiece()
{
	pieceIndex = -1;
	chunkDecay = 0.0f;
	decayAccumulator = 0.0f;
	lastThinkTimeMs = 0;
	initializedFromPiece = false;
	ownedRenderModel = NULL;
	pieceLocalBounds.Clear();
}

idDestructPiece::~idDestructPiece()
{
	FreeOwnedModel();
}

void idDestructPiece::FreeOwnedModel()
{
	FreeModelDef();
	if( ownedRenderModel != NULL )
	{
		if( renderEntity.hModel == ownedRenderModel )
		{
			renderEntity.hModel = NULL;
		}
		renderModelManager->FreeModel( ownedRenderModel );
		ownedRenderModel = NULL;
	}
}

void idDestructPiece::InitPhysicsDefaults()
{
	const float densityVal = idMath::ClampFloat( 0.001f, 1000.0f, spawnArgs.GetFloat( "density", "0.5" ) );
	const float frictionVal = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "friction", "0.4" ) );
	const float bounceVal = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "bouncyness", "0.15" ) );

	MOVEABLE_SCHEMA( SCHEMA_SPAWN, ( *this ) )

	fl.takedamage = true;
	fl.networkSync = false;
	attacker = NULL;
	canDamage = false;
	nextCollideFxTime = 0;
	nextDamageTime = 0;
	nextSoundTime = 0;

	physicsObj.SetSelf( this );
	if( !spawnArgs.GetBool( "_init_from_piece", "0" ) )
	{
		idTraceModel fallbackTrm;
		idBounds box( idVec3( -4.0f, -4.0f, -4.0f ), idVec3( 4.0f, 4.0f, 4.0f ) );
		fallbackTrm.SetupBox( box );
		physicsObj.SetClipModel( new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( fallbackTrm ), densityVal );
		physicsObj.SetOrigin( GetPhysics()->GetOrigin() );
		physicsObj.SetAxis( GetPhysics()->GetAxis() );
		SetPhysics( &physicsObj );
		physicsObj.SetBouncyness( bounceVal );
		physicsObj.SetFriction( 0.6f, 0.6f, frictionVal );
		physicsObj.SetGravity( gameLocal.GetGravity() );
		physicsObj.SetContents( CONTENTS_SOLID );
		physicsObj.SetClipMask( MASK_SOLID | CONTENTS_BODY | CONTENTS_CORPSE | CONTENTS_MOVEABLECLIP );
	}

	lastThinkTimeMs = gameLocal.time;
}

void idDestructPiece::SpawnPiece()
{
	idEntity::Spawn();
	InitPhysicsDefaults();
}

void idDestructPiece::Spawn()
{
	InitPhysicsDefaults();
}

bool idDestructPiece::RebuildRenderModelFromPieceSurfs()
{
	if( ownedRenderModel == NULL )
	{
		ownedRenderModel = renderModelManager->AllocModel();
	}
	ownedRenderModel->InitEmpty( DESTRUCT_SNAPSHOT_MODEL );

	const idMaterial* fallbackMat = declManager->FindMaterial( "_default" );

	for( int g = 0; g < pieceSurfs.Num(); ++g )
	{
		const pieceSavedSurf_t& saved = pieceSurfs[g];
		if( saved.verts.Num() <= 0 || saved.indexes.Num() <= 0 )
		{
			continue;
		}
		const idMaterial* mat = ( saved.materialName.Length() > 0 ) ? declManager->FindMaterial( saved.materialName.c_str(), false ) : NULL;
		if( mat == NULL )
		{
			mat = fallbackMat;
		}

		srfTriangles_t* tris = ownedRenderModel->AllocSurfaceTriangles( saved.verts.Num(), saved.indexes.Num() );
		memcpy( tris->verts, saved.verts.Ptr(), size_t( saved.verts.Num() ) * sizeof( idDrawVert ) );
		tris->numVerts = saved.verts.Num();
		memcpy( tris->indexes, saved.indexes.Ptr(), size_t( saved.indexes.Num() ) * sizeof( triIndex_t ) );
		tris->numIndexes = saved.indexes.Num();
		tris->tangentsCalculated = true;
		SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );

		modelSurface_t surf = {};
		surf.id = g;
		surf.shader = mat;
		surf.geometry = tris;
		ownedRenderModel->AddSurface( surf );
	}

	if( pieceLocalBounds.IsCleared() )
	{
		pieceLocalBounds = idBounds( idVec3( -2.0f, -2.0f, -2.0f ), idVec3( 2.0f, 2.0f, 2.0f ) );
	}

	ownedRenderModel->FinishSurfaces( false );
	renderEntity.hModel = ownedRenderModel;
	renderEntity.bounds = pieceLocalBounds;
	return true;
}

bool idDestructPiece::BuildPieceRenderModel( const destructObject_t& obj, int pieceId )
{
	if( pieceId < 0 || pieceId >= obj.pieces.Num() )
	{
		return false;
	}

	const destructPiece_t& pc = obj.pieces[pieceId];
	pieceSurfs.Clear();

	const idMaterial* cutMat = ( obj.cutMaterial.Length() > 0 ) ? declManager->FindMaterial( obj.cutMaterial.c_str(), false ) : NULL;
	if( cutMat == NULL )
	{
		cutMat = declManager->FindMaterial( "_default" );
	}

	struct matGroup_t
	{
		const idMaterial*		mat;
		idList<int>				rangeIdx;
	};
	idList<matGroup_t> groups;

	const uint32_t firstR = pc.firstRange;
	const uint32_t endR = Min( uint32_t( obj.ranges.Num() ), firstR + pc.numRanges );
	for( uint32_t r = firstR; r < endR; ++r )
	{
		const destructRange_t& rg = obj.ranges[int( r )];
		if( rg.numIndexes == 0 || rg.numVerts == 0 )
		{
			continue;
		}
		const idMaterial* m = ( rg.materialName.Length() > 0 ) ? declManager->FindMaterial( rg.materialName.c_str(), false ) : NULL;
		if( m == NULL )
		{
			m = cutMat;
		}
		int gIdx = -1;
		for( int g = 0; g < groups.Num(); ++g )
		{
			if( groups[g].mat == m )
			{
				gIdx = g;
				break;
			}
		}
		if( gIdx < 0 )
		{
			gIdx = groups.Append( matGroup_t{ m, {} } );
		}
		groups[gIdx].rangeIdx.Append( int( r ) );
	}

	for( int g = 0; g < groups.Num(); ++g )
	{
		int totalVerts = 0;
		int totalIdx = 0;
		for( int k = 0; k < groups[g].rangeIdx.Num(); ++k )
		{
			const destructRange_t& rg = obj.ranges[groups[g].rangeIdx[k]];
			totalVerts += int( rg.numVerts );
			totalIdx += int( rg.numIndexes );
		}
		if( totalVerts <= 0 || totalIdx <= 0 )
		{
			continue;
		}

		const int sIdx = pieceSurfs.Append( pieceSavedSurf_t{} );
		pieceSavedSurf_t& saved = pieceSurfs[sIdx];
		saved.materialName = groups[g].mat->GetName();
		saved.verts.AssureSize( totalVerts );
		saved.verts.SetNum( 0 );
		saved.indexes.AssureSize( totalIdx );
		saved.indexes.SetNum( 0 );

		for( int k = 0; k < groups[g].rangeIdx.Num(); ++k )
		{
			const destructRange_t& rg = obj.ranges[groups[g].rangeIdx[k]];
			const int baseOutVert = saved.verts.Num();
			const uint32_t vEnd = Min( uint32_t( obj.verts.Num() ), rg.firstVert + rg.numVerts );
			for( uint32_t v = rg.firstVert; v < vEnd; ++v )
			{
				idDrawVert dst = obj.verts[int( v )];
				dst.xyz -= pc.comLocal;
				saved.verts.Append( dst );
			}
			const uint32_t iEnd = Min( uint32_t( obj.indexes.Num() ), rg.firstIndex + rg.numIndexes );
			for( uint32_t idx = rg.firstIndex; idx < iEnd; ++idx )
			{
				const uint32_t rel = uint32_t( obj.indexes[int( idx )] ) - rg.firstVert;
				saved.indexes.Append( triIndex_t( baseOutVert + int( rel ) ) );
			}
		}
	}

	pieceLocalBounds = pc.boundsLocal;
	if( !pieceLocalBounds.IsCleared() )
	{
		pieceLocalBounds.TranslateSelf( -pc.comLocal );
	}
	else
	{
		pieceLocalBounds = idBounds( idVec3( -2.0f, -2.0f, -2.0f ), idVec3( 2.0f, 2.0f, 2.0f ) );
	}

	return RebuildRenderModelFromPieceSurfs();
}

bool idDestructPiece::InitFromPiece(
	idEntity* parent,
	const destructObject_t& obj,
	int pieceId,
	const idVec3& worldOrigin,
	const idMat3& worldAxis,
	const idVec3& linearVel,
	const idVec3& angularVel,
	float decayPerSec )
{
	if( pieceId < 0 || pieceId >= obj.pieces.Num() )
	{
		return false;
	}

	parentDestruct = parent;
	pieceIndex = pieceId;
	chunkDecay = Max( 0.0f, decayPerSec );
	decayAccumulator = 0.0f;
	lastThinkTimeMs = gameLocal.time;
	initializedFromPiece = true;

	const destructPiece_t& pc = obj.pieces[pieceId];
	BuildPieceRenderModel( obj, pieceId );

	idTraceModel trm;
	Destruct_BuildPieceTraceModel( obj, pieceId, true, trm );

	const float densityVal = idMath::ClampFloat( 0.001f, 1000.0f, spawnArgs.GetFloat( "density", "0.5" ) );
	idClipModel* clip = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( trm );
	if( obj.physicsMaterial.Length() > 0 )
	{
		clip->SetMaterial( declManager->FindMaterial( obj.physicsMaterial.c_str(), false ) );
	}
	else
	{
		clip->SetMaterial( GetRenderModelMaterial() );
	}

	const float frictionVal = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "friction", "0.4" ) );
	const float bounceVal = idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "bouncyness", "0.15" ) );

	physicsObj.SetSelf( this );
	physicsObj.SetClipModel( clip, densityVal );
	physicsObj.SetOrigin( worldOrigin );
	physicsObj.SetAxis( worldAxis );
	SetPhysics( &physicsObj );
	physicsObj.SetMass( Max( 0.5f, pc.massLb ) );
	physicsObj.SetBouncyness( bounceVal );
	physicsObj.SetFriction( 0.6f, 0.6f, frictionVal );
	if( obj.frictionStatic >= 0.0f || obj.frictionKinetic >= 0.0f )
	{
		const float kf = ( obj.frictionKinetic >= 0.0f ) ? idMath::ClampFloat( 0.0f, 1.0f, obj.frictionKinetic ) : 0.4f;
		physicsObj.SetFriction( 0.6f, 0.6f, kf );
	}
	physicsObj.SetGravity( gameLocal.GetGravity() );
	physicsObj.SetContents( CONTENTS_SOLID );
	physicsObj.SetClipMask( MASK_SOLID | CONTENTS_BODY | CONTENTS_CORPSE | CONTENTS_MOVEABLECLIP );

	idVec3 clampedLin = linearVel;
	idVec3 clampedAng = angularVel;
	Destruct_ClampVelocities( clampedLin, clampedAng );
	physicsObj.SetLinearVelocity( clampedLin );
	physicsObj.SetWorldAngularVelocity( clampedAng );
	physicsObj.Activate();
	gameLocal.GrowMaxObstacleRadius( this );

	health = Max( 1, pc.chunkHealth );
	fl.takedamage = true;

	UpdateVisuals();
	Present();

	if( chunkDecay > 0.0f )
	{
		BecomeActive( TH_THINK );
	}
	return true;
}

void idDestructPiece::Think()
{
	if( chunkDecay > 0.0f && health > 0 )
	{
		const int dtMs = Max( 0, gameLocal.time - lastThinkTimeMs );
		lastThinkTimeMs = gameLocal.time;
		if( dtMs > 0 )
		{
			decayAccumulator += chunkDecay * MS2SEC( dtMs );
			const int drain = int( std::floor( decayAccumulator ) );
			if( drain > 0 )
			{
				decayAccumulator -= float( drain );
				health -= drain;
				if( health <= 0 )
				{
					Killed( this, this, drain, vec3_origin, INVALID_JOINT );
					return;
				}
			}
		}
		BecomeActive( TH_THINK );
	}
	else
	{
		lastThinkTimeMs = gameLocal.time;
	}

	idMoveable::Think();
}

void idDestructPiece::Killed( idEntity* inflictor, idEntity* attackerEnt, int damage, const idVec3& dir, int location )
{
	fl.takedamage = false;
	ActivateTargets( this );
	Hide();
	physicsObj.SetContents( 0 );
	physicsObj.SetClipMask( 0 );
	physicsObj.PutToRest();
	physicsObj.UnlinkClip();
	SJ_ClearEntityCarryDrive( this );
	FreeModelDef();
	PostEventMS( &EV_Remove, 0 );
}

void idDestructPiece::Save( idSaveGame* savefile ) const
{
	parentDestruct.Save( savefile );
	savefile->WriteInt( pieceIndex );
	savefile->WriteFloat( chunkDecay );
	savefile->WriteFloat( decayAccumulator );
	savefile->WriteInt( lastThinkTimeMs );
	savefile->WriteBool( initializedFromPiece );
	savefile->WriteBounds( pieceLocalBounds );

	savefile->WriteInt( pieceSurfs.Num() );
	for( int i = 0; i < pieceSurfs.Num(); ++i )
	{
		const pieceSavedSurf_t& surf = pieceSurfs[i];
		savefile->WriteString( surf.materialName );
		savefile->WriteInt( surf.verts.Num() );
		if( surf.verts.Num() > 0 )
		{
			savefile->Write( surf.verts.Ptr(), surf.verts.Num() * int( sizeof( idDrawVert ) ) );
		}
		savefile->WriteInt( surf.indexes.Num() );
		for( int j = 0; j < surf.indexes.Num(); ++j )
		{
			Destruct_WriteU32( savefile, static_cast<uint32_t>( surf.indexes[j] ) );
		}
	}
}

void idDestructPiece::Restore( idRestoreGame* savefile )
{
	parentDestruct.Restore( savefile );
	savefile->ReadInt( pieceIndex );
	savefile->ReadFloat( chunkDecay );
	savefile->ReadFloat( decayAccumulator );
	savefile->ReadInt( lastThinkTimeMs );
	savefile->ReadBool( initializedFromPiece );
	savefile->ReadBounds( pieceLocalBounds );

	int surfCount = 0;
	savefile->ReadInt( surfCount );
	if( surfCount < 0 || surfCount > 1024 )
	{
		savefile->Error( "idDestructPiece::Restore: invalid pieceSurfs count %d", surfCount );
	}
	pieceSurfs.SetNum( surfCount );
	for( int i = 0; i < surfCount; ++i )
	{
		pieceSavedSurf_t& surf = pieceSurfs[i];
		savefile->ReadString( surf.materialName );

		int vCount = 0;
		savefile->ReadInt( vCount );
		if( vCount < 0 || vCount > 65536 )
		{
			savefile->Error( "idDestructPiece::Restore: invalid vert count %d", vCount );
		}
		surf.verts.SetNum( vCount );
		if( vCount > 0 )
		{
			savefile->Read( surf.verts.Ptr(), vCount * int( sizeof( idDrawVert ) ) );
		}

		int iCount = 0;
		savefile->ReadInt( iCount );
		if( iCount < 0 || iCount > 262144 )
		{
			savefile->Error( "idDestructPiece::Restore: invalid index count %d", iCount );
		}
		surf.indexes.SetNum( iCount );
		for( int j = 0; j < iCount; ++j )
		{
			uint32_t idx = 0;
			Destruct_ReadU32( savefile, idx );
			surf.indexes[j] = triIndex_t( idx );
		}
	}

	ownedRenderModel = NULL;
	renderEntity.hModel = NULL;
	FreeModelDef();
	if( initializedFromPiece )
	{
		RebuildRenderModelFromPieceSurfs();
		UpdateVisuals();
		Present();
	}
}

/*
===============================================================================

	idFuncDestruct

===============================================================================
*/

CLASS_DECLARATION( idEntity, idFuncDestruct )
END_CLASS

idFuncDestruct::idFuncDestruct()
{
	activeObj = NULL;
	usesOwnedCookedObj = false;
	dynamicVessel = false;
	requireSupport = false;
	removeOnBreak = false;
	fluidElement = -1;
	sealedVolumeQ = 0;
	perPieceBaseQ = 0;
	perPieceRemQ = 0;
	attachedMask[0] = 0ull;
	attachedMask[1] = 0ull;
	structuralHealth = 40;
	restoringLightShard = false;
	steppingFallbackShards = false;
	nextShardClipToken = 0;
	lastImpulsePiece = -1;
	lastImpulsePoint = vec3_origin;
	lastImpulseTime = -1;
	ownedRenderModel = NULL;
	wallModelDirty = true;
	wallDefNeedsUpdate = false;
	visualBounds.Clear();
	defaultCutMaterial = NULL;
	shardRenderEntity = {};
	shardModelDefHandle = -1;
	shardRenderModel = NULL;
	shardRenderBounds.Clear();
	lastShardRenderUpdate = -1;
	shardVisualsChanged = false;
	shardBoundsDirty = false;
	vesselMass = 10.0f;
	vesselComLocal = vec3_origin;
	vesselInertiaLocal.Identity();
}

idFuncDestruct::~idFuncDestruct()
{
	gameLocal.NotifyObstacleRemove( this );
	ClearLightShards();
	SJ_UnregisterEntityFluidApertures( entityNumber );
	pieceApertures.Clear();
	FreeOwnedModel();
}

void idFuncDestruct::FreeShardModelDef()
{
	if( shardModelDefHandle != -1 )
	{
		gameRenderWorld->FreeEntityDef( shardModelDefHandle );
		shardModelDefHandle = -1;
	}
}

void idFuncDestruct::FreeOwnedModel()
{
	FreeModelDef();
	if( ownedRenderModel != NULL )
	{
		if( renderEntity.hModel == ownedRenderModel )
		{
			renderEntity.hModel = NULL;
		}
		renderModelManager->FreeModel( ownedRenderModel );
		ownedRenderModel = NULL;
	}
	FreeShardModelDef();
	if( shardRenderModel != NULL )
	{
		if( shardRenderEntity.hModel == shardRenderModel )
		{
			shardRenderEntity.hModel = NULL;
		}
		renderModelManager->FreeModel( shardRenderModel );
		shardRenderModel = NULL;
	}
}

void idFuncDestruct::ClearLightShards()
{
	for( int i = 0; i < lightShards.Num(); ++i )
	{
		if( lightShards[i] != NULL )
		{
			SJ_ReleaseLightRigidBody( &lightShards[i]->physicsObj );
			delete lightShards[i];
		}
	}
	lightShards.Clear();
}

void idFuncDestruct::RemoveLightShard( int shardIdx )
{
	if( shardIdx < 0 || shardIdx >= lightShards.Num() )
	{
		return;
	}
	sjDestructLightShard_t* shard = lightShards[shardIdx];
	if( shard != NULL )
	{
		SJ_ReleaseLightRigidBody( &shard->physicsObj );
		delete shard;
	}
	lightShards.RemoveIndex( shardIdx );
	shardVisualsChanged = true;
	shardBoundsDirty = true;
}

bool idFuncDestruct::TestAttachedBit( const uint64_t mask[2], int pieceId ) const
{
	if( pieceId < 0 || pieceId >= int( DSTR_MAX_PIECES ) )
	{
		return false;
	}
	const int word = pieceId >> 6;
	const int bit = pieceId & 63;
	return ( mask[word] & ( 1ull << bit ) ) != 0ull;
}

void idFuncDestruct::SetAttachedBit( uint64_t mask[2], int pieceId ) const
{
	if( pieceId < 0 || pieceId >= int( DSTR_MAX_PIECES ) )
	{
		return;
	}
	mask[pieceId >> 6] |= ( 1ull << ( pieceId & 63 ) );
}

void idFuncDestruct::ClearAttachedBit( uint64_t mask[2], int pieceId ) const
{
	if( pieceId < 0 || pieceId >= int( DSTR_MAX_PIECES ) )
	{
		return;
	}
	mask[pieceId >> 6] &= ~( 1ull << ( pieceId & 63 ) );
}

bool idFuncDestruct::IsPieceAttached( int pieceId ) const
{
	return TestAttachedBit( attachedMask, pieceId );
}

void idFuncDestruct::ClearPieceAttached( int pieceId )
{
	ClearAttachedBit( attachedMask, pieceId );
}

int idFuncDestruct::CountAttachedPieces() const
{
	if( activeObj == NULL )
	{
		return 0;
	}
	int count = 0;
	const int n = Min( int( activeObj->pieceCount ), activeObj->pieces.Num() );
	for( int p = 0; p < n; ++p )
	{
		if( IsPieceAttached( p ) )
		{
			++count;
		}
	}
	return count;
}

void idFuncDestruct::GetAttachedMask( uint64_t& outLo, uint64_t& outHi ) const
{
	outLo = attachedMask[0];
	outHi = attachedMask[1];
}

int idFuncDestruct::GetPieceCount() const
{
	return ( activeObj != NULL ) ? Min( int( activeObj->pieceCount ), activeObj->pieces.Num() ) : 0;
}

uint32_t idFuncDestruct::GetPieceAperture( int pieceId ) const
{
	if( pieceId < 0 || pieceId >= pieceApertures.Num() )
	{
		return 0u;
	}
	return pieceApertures[pieceId];
}

int idFuncDestruct::FindShardIndex( const idPhysics_RigidBody* body ) const
{
	if( body == NULL )
	{
		return -1;
	}
	for( int i = 0; i < lightShards.Num(); ++i )
	{
		if( lightShards[i] != NULL && &lightShards[i]->physicsObj == body )
		{
			return i;
		}
	}
	return -1;
}

bool idFuncDestruct::OwnsLightShardClip( const idClipModel* clip ) const
{
	if( clip == NULL )
	{
		return false;
	}
	if( restoringLightShard )
	{
		return true;
	}
	for( int i = 0; i < lightShards.Num(); ++i )
	{
		if( lightShards[i] != NULL && lightShards[i]->clipModel == clip )
		{
			return true;
		}
	}
	return false;
}

void idFuncDestruct::CacheRangeMaterials()
{
	rangeMaterials.Clear();
	defaultCutMaterial = NULL;
	if( activeObj == NULL )
	{
		return;
	}
	defaultCutMaterial = ( activeObj->cutMaterial.Length() > 0 ) ? declManager->FindMaterial( activeObj->cutMaterial.c_str(), false ) : NULL;
	if( defaultCutMaterial == NULL )
	{
		defaultCutMaterial = declManager->FindMaterial( "_default" );
	}
	rangeMaterials.SetNum( activeObj->ranges.Num() );
	for( int r = 0; r < activeObj->ranges.Num(); ++r )
	{
		const destructRange_t& rg = activeObj->ranges[r];
		const idMaterial* m = ( rg.materialName.Length() > 0 ) ? declManager->FindMaterial( rg.materialName.c_str(), false ) : NULL;
		rangeMaterials[r] = ( m != NULL ) ? m : defaultCutMaterial;
	}
}

idPhysics_RigidBody* idFuncDestruct::GetDroppedShardPhysics( int index ) const
{
	if( index < 0 || index >= lightShards.Num() || lightShards[index] == NULL )
	{
		return NULL;
	}
	return &lightShards[index]->physicsObj;
}

void idFuncDestruct::ComputeVesselMassProperties()
{
	vesselMass = 0.0f;
	vesselComLocal.Zero();
	vesselInertiaLocal.Zero();
	if( activeObj == NULL )
	{
		vesselMass = 1.0f;
		vesselInertiaLocal.Identity();
		return;
	}

	const int n = GetPieceCount();
	idVec3 weightedCom = vec3_origin;
	int64_t remainingSealedQ = 0;
	for( int p = 0; p < n; ++p )
	{
		if( !IsPieceAttached( p ) )
		{
			continue;
		}
		const destructPiece_t& pc = activeObj->pieces[p];
		const float m = Max( 0.25f, pc.massLb );
		vesselMass += m;
		weightedCom += pc.comLocal * m;
		if( sealedVolumeQ > 0 )
		{
			remainingSealedQ += perPieceBaseQ + ( ( p < perPieceRemQ ) ? 1 : 0 );
		}
	}

	// FS2-10: Include clamped remaining sealed liquid mass & box inertia about the combined vessel COM.
	float liqMassLb = 0.0f;
	idVec3 liqComLocal = vec3_zero;
	idVec3 liqBoxSize = vec3_zero;
	if( remainingSealedQ > 0 && fluidElement >= 0 && fluidElement < SJ_NUM_LIQUID_ELEMS && !activeObj->localBounds.IsCleared() )
	{
		liqBoxSize = activeObj->localBounds[1] - activeObj->localBounds[0];
		const double outerVolU3 = Max( 0.0, double( liqBoxSize.x ) * double( liqBoxSize.y ) * double( liqBoxSize.z ) );
		const double effVolU3 = Min( double( remainingSealedQ ) / double( SJ_FLUID_Q_PER_U3 ), outerVolU3 );
		if( effVolU3 > 0.0 )
		{
			const float rhoLbPerU3 = SJ_FluidGetElementSpec( static_cast<sjFluidElement_t>( fluidElement ) ).relDensity * 0.036127292f;
			liqMassLb = float( effVolU3 * double( rhoLbPerU3 ) );
			liqComLocal = activeObj->localBounds.GetCenter();
			vesselMass += liqMassLb;
			weightedCom += liqComLocal * liqMassLb;
		}
	}

	if( vesselMass <= 0.0f )
	{
		vesselMass = 1.0f;
		vesselComLocal.Zero();
		vesselInertiaLocal.Identity();
		return;
	}

	vesselComLocal = weightedCom * ( 1.0f / vesselMass );
	for( int p = 0; p < n; ++p )
	{
		if( !IsPieceAttached( p ) )
		{
			continue;
		}
		const destructPiece_t& pc = activeObj->pieces[p];
		const float m = Max( 0.25f, pc.massLb );
		const idVec3 d = pc.comLocal - vesselComLocal;
		const float dSq = d.LengthSqr();
		vesselInertiaLocal += pc.inertiaLocal;
		for( int r = 0; r < 3; ++r )
		{
			for( int c = 0; c < 3; ++c )
			{
				const float delta = ( r == c ? dSq : 0.0f ) - d[r] * d[c];
				vesselInertiaLocal[r][c] += m * delta;
			}
		}
	}

	if( liqMassLb > 0.0f )
	{
		const float inv12 = liqMassLb / 12.0f;
		vesselInertiaLocal[0][0] += inv12 * ( liqBoxSize.y * liqBoxSize.y + liqBoxSize.z * liqBoxSize.z );
		vesselInertiaLocal[1][1] += inv12 * ( liqBoxSize.x * liqBoxSize.x + liqBoxSize.z * liqBoxSize.z );
		vesselInertiaLocal[2][2] += inv12 * ( liqBoxSize.x * liqBoxSize.x + liqBoxSize.y * liqBoxSize.y );
		const idVec3 d = liqComLocal - vesselComLocal;
		const float dSq = d.LengthSqr();
		for( int r = 0; r < 3; ++r )
		{
			for( int c = 0; c < 3; ++c )
			{
				const float delta = ( r == c ? dSq : 0.0f ) - d[r] * d[c];
				vesselInertiaLocal[r][c] += liqMassLb * delta;
			}
		}
	}

	// Guarantee positive definite symmetric tensor about vesselComLocal.
	for( int i = 0; i < 3; ++i )
	{
		vesselInertiaLocal[i][i] = Max( 1.0f, vesselInertiaLocal[i][i] );
	}
	const float i01 = 0.5f * ( vesselInertiaLocal[0][1] + vesselInertiaLocal[1][0] );
	const float i02 = 0.5f * ( vesselInertiaLocal[0][2] + vesselInertiaLocal[2][0] );
	const float i12 = 0.5f * ( vesselInertiaLocal[1][2] + vesselInertiaLocal[2][1] );
	vesselInertiaLocal[0][1] = vesselInertiaLocal[1][0] = i01;
	vesselInertiaLocal[0][2] = vesselInertiaLocal[2][0] = i02;
	vesselInertiaLocal[1][2] = vesselInertiaLocal[2][1] = i12;
}

void idFuncDestruct::UpdateRigidVesselMassProperties( bool resetVelocity )
{
	if( !dynamicVessel )
	{
		return;
	}
	const idVec3 oldComLocal = vesselComLocal;
	const idMat3 curAxis = rigidPhysics.GetAxis();
	const idVec3 curLinVel = resetVelocity ? vec3_zero : rigidPhysics.GetLinearVelocity();
	const idVec3 curAngVel = resetVelocity ? vec3_zero : rigidPhysics.GetAngularVelocity();

	ComputeVesselMassProperties();

	SJ_PrepareDestructRigid( this, rigidPhysics, vesselMass, vesselComLocal, vesselInertiaLocal );
	if( !resetVelocity )
	{
		// NM-16: Transport COM linear velocity when COM shifts on fracture.
		const idVec3 comShiftWorld = ( vesselComLocal - oldComLocal ) * curAxis;
		rigidPhysics.SetLinearVelocity( curLinVel + curAngVel.Cross( comShiftWorld ) );
		rigidPhysics.SetWorldAngularVelocity( curAngVel );
	}
}

void idFuncDestruct::UpdateRigidVesselClipBoundsAndMass( bool resetVelocity )
{
	if( !dynamicVessel || activeObj == NULL )
	{
		return;
	}

	const int n = GetPieceCount();
	idBounds attachedLocalBounds;
	attachedLocalBounds.Clear();
	for( int p = 0; p < n; ++p )
	{
		if( IsPieceAttached( p ) )
		{
			attachedLocalBounds.AddBounds( activeObj->pieces[p].boundsLocal );
		}
	}
	Destruct_ClampBoxHalfExtents( attachedLocalBounds, attachedLocalBounds );

	idTraceModel vesselTrm;
	vesselTrm.SetupBox( attachedLocalBounds );

	const idMaterial* physMat = ( activeObj->physicsMaterial.Length() > 0 ) ? declManager->FindMaterial( activeObj->physicsMaterial.c_str(), false ) : NULL;
	idClipModel* vesselClip = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( vesselTrm );
	if( physMat != NULL )
	{
		vesselClip->SetMaterial( physMat );
	}

	const idVec3 oldComLocal = vesselComLocal;
	const idVec3 curOrigin = rigidPhysics.GetOrigin();
	const idMat3 curAxis = rigidPhysics.GetAxis();
	const idVec3 curLinVel = resetVelocity ? vec3_zero : rigidPhysics.GetLinearVelocity();
	const idVec3 curAngVel = resetVelocity ? vec3_zero : rigidPhysics.GetAngularVelocity();
	const int curContents = rigidPhysics.GetContents();
	const int curMask = rigidPhysics.GetClipMask();

	rigidPhysics.SetOrigin( curOrigin );
	rigidPhysics.SetAxis( curAxis );
	rigidPhysics.SetClipModel( vesselClip, 0.5f );
	rigidPhysics.SetContents( curContents );
	rigidPhysics.SetClipMask( curMask );

	UpdateRigidVesselMassProperties( true );
	if( !resetVelocity )
	{
		// NM-16: Transport COM linear velocity when COM shifts on fracture.
		const idVec3 comShiftWorld = ( vesselComLocal - oldComLocal ) * curAxis;
		rigidPhysics.SetLinearVelocity( curLinVel + curAngVel.Cross( comShiftWorld ) );
		rigidPhysics.SetWorldAngularVelocity( curAngVel );
	}
}

void idFuncDestruct::SetupCollisionShapes()
{
	if( activeObj == NULL )
	{
		return;
	}

	const int n = GetPieceCount();
	const idMaterial* physMat = ( activeObj->physicsMaterial.Length() > 0 ) ? declManager->FindMaterial( activeObj->physicsMaterial.c_str(), false ) : NULL;

	if( dynamicVessel )
	{
		idBounds vesselBounds = activeObj->localBounds;
		Destruct_ClampBoxHalfExtents( vesselBounds, vesselBounds );
		idTraceModel vesselTrm;
		vesselTrm.SetupBox( vesselBounds );

		const idVec3 curOrigin = GetPhysics()->GetOrigin();
		const idMat3 curAxis = GetPhysics()->GetAxis();

		idClipModel* vesselClip = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( vesselTrm );
		if( physMat != NULL )
		{
			vesselClip->SetMaterial( physMat );
		}

		rigidPhysics.SetSelf( this );
		SetPhysics( &rigidPhysics );
		rigidPhysics.SetClipModel( vesselClip, 0.5f );
		rigidPhysics.SetOrigin( curOrigin );
		rigidPhysics.SetAxis( curAxis );
		const float kf = ( activeObj->frictionKinetic >= 0.0f ) ? idMath::ClampFloat( 0.0f, 1.0f, activeObj->frictionKinetic ) : 0.4f;
		rigidPhysics.SetFriction( 0.6f, 0.6f, kf );
		rigidPhysics.SetBouncyness( idMath::ClampFloat( 0.0f, 1.0f, spawnArgs.GetFloat( "bouncyness", "0.1" ) ) );
		rigidPhysics.SetGravity( gameLocal.GetGravity() );
		rigidPhysics.SetContents( CONTENTS_SOLID );
		rigidPhysics.SetClipMask( MASK_SOLID | CONTENTS_BODY | CONTENTS_CORPSE | CONTENTS_MOVEABLECLIP );

		UpdateRigidVesselMassProperties( true );
		if( spawnArgs.GetBool( "nodrop", "0" ) )
		{
			rigidPhysics.PutToRest();
		}
		else
		{
			rigidPhysics.Activate();
		}
	}
	else
	{
		const idVec3 curOrigin = GetPhysics()->GetOrigin();
		const idMat3 curAxis = GetPhysics()->GetAxis();

		staticPhysics.SetSelf( this );
		staticPhysics.SetOrigin( curOrigin );
		staticPhysics.SetAxis( curAxis );
		SetPhysics( &staticPhysics );

		for( int p = 0; p < n; ++p )
		{
			if( !IsPieceAttached( p ) )
			{
				continue;
			}
			idTraceModel trm;
			Destruct_BuildPieceTraceModel( *activeObj, p, false, trm );
			idClipModel* cm = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( trm );
			if( physMat != NULL )
			{
				cm->SetMaterial( physMat );
			}
			staticPhysics.SetClipModel( cm, 1.0f, p, true );
			staticPhysics.SetOrigin( curOrigin, p );
			staticPhysics.SetAxis( curAxis, p );
		}
		staticPhysics.SetContents( CONTENTS_SOLID );
		staticPhysics.SetClipMask( MASK_SOLID );
	}
}

void idFuncDestruct::SetupFluidApertures()
{
	SJ_UnregisterEntityFluidApertures( entityNumber );
	pieceApertures.Clear();
	if( activeObj == NULL )
	{
		return;
	}

	const int n = GetPieceCount();
	const idVec3 origin = GetPhysics()->GetOrigin();
	const idMat3 axis = GetPhysics()->GetAxis();
	const unsigned spawnId = unsigned( gameLocal.GetSpawnId( this ) );

	const idVec3 wallExt = activeObj->localBounds[1] - activeObj->localBounds[0];
	int wallThinAxis = -1;
	if( wallExt.x < 16.0f && wallExt.y >= 16.0f )
	{
		wallThinAxis = 0;
	}
	else if( wallExt.y < 16.0f && wallExt.x >= 16.0f )
	{
		wallThinAxis = 1;
	}

	for( int p = 0; p < n; ++p )
	{
		if( !IsPieceAttached( p ) )
		{
			continue;
		}
		const destructPiece_t& pc = activeObj->pieces[p];
		if( fluidElement < 0 && sealedVolumeQ <= 0 && ( pc.flags & DSTR_PIECE_FLAG_FLUID_SEAL ) == 0 )
		{
			continue;
		}
		if( pieceApertures.Num() == 0 )
		{
			pieceApertures.AssureSize( n, 0u );
		}
		idBounds apLocal = pc.boundsLocal;
		Destruct_ClampBoxHalfExtents( apLocal, apLocal );
		int pieceThinAxis = wallThinAxis;
		if( pieceThinAxis < 0 )
		{
			const idVec3 pieceExt = apLocal[1] - apLocal[0];
			if( pieceExt.x < 16.0f && pieceExt.y >= 16.0f )
			{
				pieceThinAxis = 0;
			}
			else if( pieceExt.y < 16.0f && pieceExt.x >= 16.0f )
			{
				pieceThinAxis = 1;
			}
		}
		const int64_t pieceVolQ = ( fluidElement >= 0 || ( pc.flags & DSTR_PIECE_FLAG_FLUID_SEAL ) != 0 )
			? ( perPieceBaseQ + ( p < perPieceRemQ ? 1 : 0 ) )
			: 0;
		pieceApertures[p] = SJ_RegisterFluidAperture(
			entityNumber,
			spawnId,
			p,
			origin,
			axis,
			apLocal,
			fluidElement,
			pieceVolQ,
			pieceThinAxis );
	}
}

void idFuncDestruct::SyncFluidApertureTransforms()
{
	if( pieceApertures.Num() <= 0 )
	{
		return;
	}
	const idVec3 origin = GetPhysics()->GetOrigin();
	const idMat3 axis = GetPhysics()->GetAxis();
	for( int p = 0; p < pieceApertures.Num(); ++p )
	{
		if( pieceApertures[p] != 0u )
		{
			SJ_UpdateFluidApertureTransform( pieceApertures[p], origin, axis );
		}
	}
}

bool idFuncDestruct::BuildCompoundParts( unsigned mapGeneration, idList<sjCompoundPart_t>& outParts, const char*& outError ) const
{
	outParts.SetNum( 0 );
	outError = NULL;
	if( activeObj == NULL || mapGeneration == 0u )
	{
		outError = "missing destruct object";
		return false;
	}

	const int n = GetPieceCount();
	if( n <= 0 )
	{
		outError = "zero pieces";
		return false;
	}

	const idMaterial* physMat = ( activeObj->physicsMaterial.Length() > 0 ) ? declManager->FindMaterial( activeObj->physicsMaterial.c_str(), false ) : NULL;
	const int matIndex = ( physMat != NULL ) ? physMat->Index() : -1;

	outParts.SetNum( n );
	for( int p = 0; p < n; ++p )
	{
		idTraceModel trm;
		Destruct_BuildPieceTraceModel( *activeObj, p, false, trm );

		sjTraceInput_t in = {};
		in.type = trm.type;
		in.convex = trm.isConvex;
		in.numVertices = trm.numVerts;
		in.numEdges = trm.numEdges;
		in.numFaces = trm.numPolys;
		if( in.numVertices < 3 || in.numVertices > 32 || in.numEdges < 3 || in.numEdges > 32 ||
			in.numFaces < 1 || in.numFaces > 16 )
		{
			outError = "compound child trace model limits";
			return false;
		}
		for( int i = 0; i < in.numVertices; ++i )
		{
			in.vertices[i] = { trm.verts[i].x, trm.verts[i].y, trm.verts[i].z };
		}
		for( int i = 1; i <= in.numEdges; ++i )
		{
			in.edges[i][0] = trm.edges[i].v[0];
			in.edges[i][1] = trm.edges[i].v[1];
		}
		for( int i = 0; i < in.numFaces; ++i )
		{
			const traceModelPoly_t& poly = trm.polys[i];
			sjTraceFace_t& face = in.faces[i];
			if( poly.numEdges < 3 || poly.numEdges > 16 )
			{
				outError = "compound child face edge limits";
				return false;
			}
			face.numEdges = poly.numEdges;
			face.dist = poly.dist;
			for( int k = 0; k < 3; ++k )
			{
				face.normal[k] = poly.normal[k];
			}
			for( int j = 0; j < poly.numEdges; ++j )
			{
				face.edges[j] = poly.edges[j];
			}
		}

		sjShapeRef_t childShape = {};
		if( !SJ_TraceCollider( mapGeneration, in, childShape, outError ) )
		{
			return false;
		}

		sjCompoundPart_t& part = outParts[p];
		part = sjCompoundPart_t{};
		part.shape = childShape;
		part.origin[0] = 0.0f;
		part.origin[1] = 0.0f;
		part.origin[2] = 0.0f;
		part.axis[0][0] = 1.0f; part.axis[0][1] = 0.0f; part.axis[0][2] = 0.0f;
		part.axis[1][0] = 0.0f; part.axis[1][1] = 1.0f; part.axis[1][2] = 0.0f;
		part.axis[2][0] = 0.0f; part.axis[2][1] = 0.0f; part.axis[2][2] = 1.0f;
		part.partId = unsigned( p );
		part.contents = unsigned( CONTENTS_SOLID );
		part.material = matIndex;
	}

	return true;
}

void idFuncDestruct::Spawn()
{
	SJ_RegisterDestructEntityDefs();

	dynamicVessel = spawnArgs.GetBool( "dynamic_vessel", "0" );
	requireSupport = spawnArgs.GetBool( "require_support", "0" );
	removeOnBreak = spawnArgs.GetBool( "remove_on_break", "0" );
	fluidElement = spawnArgs.GetInt( "fluid_element", "-1" );
	{
		const char* svStr = spawnArgs.GetString( "sealed_volume_q", "0" );
		if( svStr[0] != '\0' )
		{
			char* endPtr = NULL;
			const long long parsed = std::strtoll( svStr, &endPtr, 10 );
			if( endPtr != NULL && *endPtr == '\0' )
			{
				sealedVolumeQ = ( parsed > 0 ) ? int64_t( parsed ) : 0;
			}
			else
			{
				const double d = std::strtod( svStr, NULL );
				sealedVolumeQ = ( std::isfinite( d ) && d > 0.0 ) ? int64_t( std::llround( d ) ) : 0;
			}
		}
		else
		{
			sealedVolumeQ = 0;
		}
	}

	bool fromMapCache = false;
	const char* entName = spawnArgs.GetString( "name", "" );
	const destructObject_t* captured = SJ_FindCapturedDestructObject( entName );
	if( captured == NULL )
	{
		captured = Destruct_FindLoadedBprocObject( entName );
	}
	if( captured != NULL )
	{
		activeObj = captured;
		usesOwnedCookedObj = false;
		fromMapCache = true;
	}
	else
	{
		idBounds localBox;
		const idKeyValue* vbKey = spawnArgs.FindKey( "vessel_bounds" );
		const idKeyValue* sizeKey = spawnArgs.FindKey( "size" );
		if( vbKey != NULL )
		{
			idLexer vbLex( vbKey->GetValue().c_str(), vbKey->GetValue().Length(), "vessel_bounds", LEXFL_NOERRORS );
			float vals[6] = {};
			bool okVals = true;
			for( int v = 0; v < 6; ++v )
			{
				idToken tok;
				if( !vbLex.ReadToken( &tok ) || tok.type != TT_NUMBER )
				{
					okVals = false;
					break;
				}
				vals[v] = tok.GetFloatValue();
			}
			if( okVals )
			{
				localBox[0].Set( vals[0], vals[1], vals[2] );
				localBox[1].Set( vals[3], vals[4], vals[5] );
			}
			else
			{
				localBox = idBounds( idVec3( -32.0f, -32.0f, -32.0f ), idVec3( 32.0f, 32.0f, 32.0f ) );
			}
		}
		else if( sizeKey != NULL )
		{
			const idVec3 sz = spawnArgs.GetVector( "size", "64 64 64" );
			localBox[0] = -0.5f * sz;
			localBox[1] = 0.5f * sz;
		}
		else
		{
			localBox = idBounds( idVec3( -32.0f, -32.0f, -32.0f ), idVec3( 32.0f, 32.0f, 32.0f ) );
		}

		const float wallThick = spawnArgs.GetFloat( "wall_thickness", "0" );
		const bool openTop = spawnArgs.GetBool( "open_top", "0" );
		idStr error;
		if( !Destruct_CookBoxOrVessel( spawnArgs, localBox, wallThick, openTop, localCookedObj, error ) )
		{
			gameLocal.Warning( "idFuncDestruct '%s': procedural cook failed (%s)", name.c_str(), error.c_str() );
			PostEventMS( &EV_Remove, 0 );
			return;
		}
		activeObj = &localCookedObj;
		usesOwnedCookedObj = true;
	}

	const int n = GetPieceCount();
	if( n <= 0 )
	{
		gameLocal.Warning( "idFuncDestruct '%s': cooked object has 0 pieces", name.c_str() );
		PostEventMS( &EV_Remove, 0 );
		return;
	}

	if( fromMapCache && spawnArgs.FindKey( "origin" ) == NULL && activeObj->entityOrigin != vec3_origin )
	{
		GetPhysics()->SetOrigin( activeObj->entityOrigin );
		renderEntity.origin = activeObj->entityOrigin;
	}

	attachedMask[0] = 0ull;
	attachedMask[1] = 0ull;
	pieceHealth.SetNum( n );
	for( int p = 0; p < n; ++p )
	{
		SetAttachedBit( attachedMask, p );
		pieceHealth[p] = Max( 1, activeObj->pieces[p].structuralHealth );
	}
	structuralHealth = Max( 1, activeObj->health );
	health = structuralHealth;
	fl.takedamage = true;
	perPieceBaseQ = ( n > 0 && sealedVolumeQ > 0 ) ? ( sealedVolumeQ / int64_t( n ) ) : 0;
	perPieceRemQ = ( n > 0 && sealedVolumeQ > 0 ) ? int( sealedVolumeQ % int64_t( n ) ) : 0;

	SetupCollisionShapes();
	SetupFluidApertures();
	CacheRangeMaterials();

	if( lightShards.Num() > 0 || ( dynamicVessel && !rigidPhysics.IsAtRest() ) )
	{
		BecomeActive( TH_THINK );
	}

	wallModelDirty = true;
	RebuildWallRenderModel();
	UpdateVisuals();
	Present();

	if( gameLocal.GameState() == GAMESTATE_ACTIVE && ( !dynamicVessel || rigidPhysics.IsAtRest() ) )
	{
		gameLocal.NotifyObstacleSleep( this );
	}
}

idVec3 idFuncDestruct::PieceWorldCOM( int pieceId ) const
{
	if( activeObj == NULL || pieceId < 0 || pieceId >= activeObj->pieces.Num() )
	{
		return GetPhysics()->GetOrigin();
	}
	const idPhysics* phys = GetPhysics();
	return phys->GetOrigin() + activeObj->pieces[pieceId].comLocal * phys->GetAxis();
}

idBounds idFuncDestruct::PieceWorldBounds( int pieceId ) const
{
	idBounds wb;
	wb.Clear();
	if( activeObj == NULL || pieceId < 0 || pieceId >= activeObj->pieces.Num() )
	{
		return wb;
	}
	const idPhysics* phys = GetPhysics();
	idBounds local = activeObj->pieces[pieceId].boundsLocal;
	Destruct_ClampBoxHalfExtents( local, local );
	wb.FromTransformedBounds( local, phys->GetOrigin(), phys->GetAxis() );
	return wb;
}

bool idFuncDestruct::TraceAttachedPieces( trace_t& results, const idVec3& start, const idVec3& end, int contentMask ) const
{
	results = {};
	results.fraction = 1.0f;
	results.endpos = end;
	results.endAxis = mat3_identity;

	if( activeObj == NULL )
	{
		return false;
	}
	const idPhysics* phys = GetPhysics();
	if( phys == NULL )
	{
		return false;
	}
	if( contentMask != 0 && ( phys->GetContents() & contentMask ) == 0 )
	{
		return false;
	}

	const int n = GetPieceCount();
	if( n <= 0 )
	{
		return false;
	}

	const idVec3 org = phys->GetOrigin();
	const idMat3& axis = phys->GetAxis();
	const idMat3 axisT = axis.Transpose();
	const idVec3 localStart = ( start - org ) * axisT;
	const idVec3 localEnd = ( end - org ) * axisT;
	const idVec3 localDir = localEnd - localStart;

	int bestPiece = -1;
	float bestFrac = 1.0f;
	idVec3 bestNormalLocal( 0.0f, 0.0f, 1.0f );

	for( int p = 0; p < n; ++p )
	{
		if( !IsPieceAttached( p ) )
		{
			continue;
		}
		const destructPiece_t& pc = activeObj->pieces[p];
		if( pc.numHullFaces < 4 || pc.firstHullFace + pc.numHullFaces > uint32_t( activeObj->hullFaces.Num() ) )
		{
			idBounds localBox = pc.boundsLocal;
			Destruct_ClampBoxHalfExtents( localBox, localBox );
			float scale = 1.0f;
			if( localBox.RayIntersection( localStart, localDir, scale ) && scale >= 0.0f && scale < bestFrac )
			{
				bestFrac = scale;
				bestPiece = p;
				const idVec3 hitLocal = localStart + localDir * scale;
				float minMargin = FLT_MAX;
				for( int a = 0; a < 3; ++a )
				{
					const float dMin = idMath::Fabs( hitLocal[a] - localBox[0][a] );
					const float dMax = idMath::Fabs( hitLocal[a] - localBox[1][a] );
					if( dMin < minMargin )
					{
						minMargin = dMin;
						bestNormalLocal.Zero();
						bestNormalLocal[a] = -1.0f;
					}
					if( dMax < minMargin )
					{
						minMargin = dMax;
						bestNormalLocal.Zero();
						bestNormalLocal[a] = 1.0f;
					}
				}
			}
			continue;
		}

		float tEnter = 0.0f;
		float tExit = bestFrac;
		int enterFace = -1;
		bool missed = false;

		for( uint32_t f = 0; f < pc.numHullFaces; ++f )
		{
			const idPlane& plane = activeObj->hullFaces[int( pc.firstHullFace + f )].plane;
			const float dStart = plane.Distance( localStart );
			const float denom = plane.Normal() * localDir;
			if( idMath::Fabs( denom ) < 1.0e-7f )
			{
				if( dStart > 1.0e-4f )
				{
					missed = true;
					break;
				}
			}
			else if( denom < 0.0f )
			{
				const float t = -dStart / denom;
				if( t > tEnter )
				{
					tEnter = t;
					enterFace = int( f );
				}
			}
			else
			{
				const float t = -dStart / denom;
				if( t < tExit )
				{
					tExit = t;
				}
			}

			if( tEnter > tExit + 1.0e-5f )
			{
				missed = true;
				break;
			}
		}

		if( !missed && tEnter <= tExit + 1.0e-5f && tEnter < bestFrac )
		{
			bestFrac = Max( 0.0f, tEnter );
			bestPiece = p;
			if( enterFace >= 0 )
			{
				bestNormalLocal = activeObj->hullFaces[int( pc.firstHullFace ) + enterFace].plane.Normal();
				bestNormalLocal.Normalize();
			}
			else
			{
				bestNormalLocal = -localDir;
				if( bestNormalLocal.Normalize() < 1.0e-4f )
				{
					bestNormalLocal.Set( 0.0f, 0.0f, 1.0f );
				}
			}
		}
	}

	if( bestPiece < 0 )
	{
		return false;
	}

	results.fraction = bestFrac;
	results.endpos = start + ( end - start ) * bestFrac;
	results.c.type = CONTACT_TRMVERTEX;
	results.c.point = results.endpos;
	results.c.normal = bestNormalLocal * axis;
	results.c.normal.Normalize();
	results.c.dist = results.c.normal * results.c.point;
	results.c.contents = phys->GetContents();
	results.c.entityNum = entityNumber;
	results.c.id = bestPiece;
	return true;
}

int idFuncDestruct::RaycastAttachedPieces( const idVec3& rayStart, const idVec3& rayEnd, idVec3* outHitPoint ) const
{
	trace_t tr;
	if( TraceAttachedPieces( tr, rayStart, rayEnd, 0 ) )
	{
		if( outHitPoint != NULL )
		{
			*outHitPoint = tr.endpos;
		}
		return tr.c.id;
	}
	return -1;
}

int idFuncDestruct::ResolveHitPiece( const idVec3& worldPoint, int location ) const
{
	const int n = GetPieceCount();
	if( n <= 0 )
	{
		return -1;
	}

	if( !dynamicVessel )
	{
		int candidate = -1;
		if( location >= 0 && location < n )
		{
			candidate = location;
		}
		else if( location < -1 )
		{
			const int decoded = -1 - location;
			if( decoded >= 0 && decoded < n )
			{
				candidate = decoded;
			}
		}

		if( candidate >= 0 && IsPieceAttached( candidate ) )
		{
			return candidate;
		}
	}

	int bestPiece = -1;
	float bestDistSq = FLT_MAX;
	for( int p = 0; p < n; ++p )
	{
		if( !IsPieceAttached( p ) )
		{
			continue;
		}
		const float dSq = ( PieceWorldCOM( p ) - worldPoint ).LengthSqr();
		if( dSq < bestDistSq )
		{
			bestDistSq = dSq;
			bestPiece = p;
		}
	}
	return bestPiece;
}

void idFuncDestruct::WakeTouchingRigidProps( const idBounds& releaseWorldBounds ) const
{
	if( releaseWorldBounds.IsCleared() )
	{
		return;
	}
	const idBounds queryBounds = releaseWorldBounds.Expand( 8.0f );
	idEntity* list[64];
	const int count = gameLocal.clip.EntitiesTouchingBounds( queryBounds, CONTENTS_SOLID | CONTENTS_MOVEABLECLIP | CONTENTS_BODY, list, 64 );
	for( int i = 0; i < count; ++i )
	{
		idEntity* other = list[i];
		if( other == NULL || other == this )
		{
			continue;
		}
		idPhysics* phys = other->GetPhysics();
		if( phys != NULL &&
			( phys->IsType( idPhysics_RigidBody::Type ) ||
			  phys->IsType( idPhysics_Actor::Type ) ||
			  phys->IsType( idPhysics_AF::Type ) ) )
		{
			phys->Activate();
			other->BecomeActive( TH_PHYSICS );
		}
	}
}
