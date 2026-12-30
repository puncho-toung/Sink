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

#include "Game_local.h"
#include "Destructible.h"
#include "FluidSystem.h"
#include "physics/Physics_SJWorld.h"
#include "physics/Physics_SJLight.h"
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>

extern idCVar sj_weaponPushScale;

namespace
{
constexpr int		DESTRUCT_SHARD_SOLID_MS		= 2000;
constexpr int		DESTRUCT_SHARD_LIFETIME_MS	= 5000;
constexpr float		DESTRUCT_MAX_LIN_SPEED		= 600.0f;
constexpr float		DESTRUCT_MAX_ANG_SPEED		= 20.0f;
constexpr const char* DESTRUCT_SNAPSHOT_MODEL	= "_Destruct_Snapshot_";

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

void ClampBoxHalfExtents( const idBounds& inBounds, idBounds& outBounds )
{
	if( inBounds.IsCleared() )
	{
		outBounds[0].Set( -1.0f, -1.0f, -1.0f );
		outBounds[1].Set( 1.0f, 1.0f, 1.0f );
		return;
	}
	outBounds = inBounds;
	const idVec3 center = outBounds.GetCenter();
	for( int axis = 0; axis < 3; ++axis )
	{
		const float half = 0.5f * ( outBounds[1][axis] - outBounds[0][axis] );
		if( half < 0.125f )
		{
			outBounds[0][axis] = center[axis] - 0.125f;
			outBounds[1][axis] = center[axis] + 0.125f;
		}
	}
}

void ClampVelocities( idVec3& linVel, idVec3& angVel )
{
	const float linSpeed = linVel.Length();
	if( !std::isfinite( linSpeed ) )
	{
		linVel.Zero();
	}
	else if( linSpeed > DESTRUCT_MAX_LIN_SPEED )
	{
		linVel *= ( DESTRUCT_MAX_LIN_SPEED / linSpeed );
	}

	const float angSpeed = angVel.Length();
	if( !std::isfinite( angSpeed ) )
	{
		angVel.Zero();
	}
	else if( angSpeed > DESTRUCT_MAX_ANG_SPEED )
	{
		angVel *= ( DESTRUCT_MAX_ANG_SPEED / angSpeed );
	}
}

void WriteU16( idSaveGame* savefile, uint16_t val )
{
	savefile->WriteShort( static_cast<short>( val ) );
}

void ReadU16( idRestoreGame* savefile, uint16_t& out )
{
	short tmp = 0;
	savefile->ReadShort( tmp );
	out = static_cast<uint16_t>( tmp );
}

void WriteU32( idSaveGame* savefile, uint32_t val )
{
	savefile->WriteInt( static_cast<int>( val ) );
}

void ReadU32( idRestoreGame* savefile, uint32_t& out )
{
	int tmp = 0;
	savefile->ReadInt( tmp );
	out = static_cast<uint32_t>( tmp );
}

void WriteUint64( idSaveGame* savefile, uint64_t val )
{
	WriteU32( savefile, static_cast<uint32_t>( val & 0xFFFFFFFFull ) );
	WriteU32( savefile, static_cast<uint32_t>( ( val >> 32 ) & 0xFFFFFFFFull ) );
}

void ReadUint64( idRestoreGame* savefile, uint64_t& out )
{
	uint32_t lo = 0, hi = 0;
	ReadU32( savefile, lo );
	ReadU32( savefile, hi );
	out = ( static_cast<uint64_t>( hi ) << 32 ) | static_cast<uint64_t>( lo );
}

void WritePlaneSafe( idSaveGame* savefile, const idPlane& pl )
{
	savefile->WriteVec4( pl.ToVec4() );
}

void ReadPlaneSafe( idRestoreGame* savefile, idPlane& pl )
{
	idVec4 v;
	savefile->ReadVec4( v );
	pl.ToVec4() = v;
}

void WriteDestructObject( idSaveGame* savefile, const destructObject_t& obj )
{
	savefile->WriteString( obj.name );
	savefile->WriteInt( obj.mapEntityOrdinal );
	WriteUint64( savefile, obj.sourceHash64 );
	savefile->WriteVec3( obj.entityOrigin );
	WriteU16( savefile, obj.pieceCount );
	WriteU16( savefile, obj.breakMode );
	WriteU32( savefile, obj.fractureSeed );
	savefile->WriteInt( obj.health );
	savefile->WriteInt( obj.minDamage );
	savefile->WriteInt( obj.chunkHealth );
	savefile->WriteFloat( obj.chunkDecay );
	savefile->WriteFloat( obj.lightVolumeU3 );
	savefile->WriteFloat( obj.frictionStatic );
	savefile->WriteFloat( obj.frictionKinetic );
	savefile->WriteString( obj.cutMaterial );
	savefile->WriteString( obj.physicsMaterial );
	WriteUint64( savefile, obj.fixedMask[0] );
	WriteUint64( savefile, obj.fixedMask[1] );
	savefile->WriteBounds( obj.localBounds );

	savefile->WriteInt( obj.pieces.Num() );
	for( int i = 0; i < obj.pieces.Num(); ++i )
	{
		const destructPiece_t& pc = obj.pieces[i];
		WriteU16( savefile, pc.id );
		WriteU16( savefile, pc.flags );
		savefile->WriteInt( pc.structuralHealth );
		savefile->WriteInt( pc.chunkHealth );
		savefile->WriteFloat( pc.volumeU3 );
		savefile->WriteFloat( pc.massLb );
		savefile->WriteVec3( pc.comLocal );
		savefile->WriteMat3( pc.inertiaLocal );
		savefile->WriteBounds( pc.boundsLocal );
		WriteU32( savefile, pc.firstHullVert );
		WriteU32( savefile, pc.numHullVerts );
		WriteU32( savefile, pc.firstHullFace );
		WriteU32( savefile, pc.numHullFaces );
		WriteU32( savefile, pc.firstRange );
		WriteU32( savefile, pc.numRanges );
		WriteUint64( savefile, pc.adjMask[0] );
		WriteUint64( savefile, pc.adjMask[1] );
	}

	savefile->WriteInt( obj.ranges.Num() );
	for( int i = 0; i < obj.ranges.Num(); ++i )
	{
		const destructRange_t& rg = obj.ranges[i];
		savefile->WriteString( rg.materialName );
		WriteU16( savefile, rg.ownerPiece );
		WriteU16( savefile, rg.neighbourPiece );
		WriteU32( savefile, rg.firstVert );
		WriteU32( savefile, rg.numVerts );
		WriteU32( savefile, rg.firstIndex );
		WriteU32( savefile, rg.numIndexes );
		WritePlaneSafe( savefile, rg.plane );
		savefile->WriteFloat( rg.area );
	}

	savefile->WriteInt( obj.hullVerts.Num() );
	for( int i = 0; i < obj.hullVerts.Num(); ++i )
	{
		savefile->WriteVec3( obj.hullVerts[i] );
	}

	savefile->WriteInt( obj.hullFaces.Num() );
	for( int i = 0; i < obj.hullFaces.Num(); ++i )
	{
		WritePlaneSafe( savefile, obj.hullFaces[i].plane );
		WriteU32( savefile, obj.hullFaces[i].firstRingVert );
		WriteU32( savefile, obj.hullFaces[i].numRingVerts );
	}

	savefile->WriteInt( obj.hullFaceVerts.Num() );
	for( int i = 0; i < obj.hullFaceVerts.Num(); ++i )
	{
		WriteU16( savefile, obj.hullFaceVerts[i] );
	}

	savefile->WriteInt( obj.verts.Num() );
	if( obj.verts.Num() > 0 )
	{
		savefile->Write( obj.verts.Ptr(), obj.verts.Num() * int( sizeof( idDrawVert ) ) );
	}

	savefile->WriteInt( obj.indexes.Num() );
	for( int i = 0; i < obj.indexes.Num(); ++i )
	{
		WriteU16( savefile, static_cast<uint16_t>( obj.indexes[i] ) );
	}
}

void ReadDestructObject( idRestoreGame* savefile, destructObject_t& obj )
{
	obj = destructObject_t{};
	savefile->ReadString( obj.name );
	savefile->ReadInt( obj.mapEntityOrdinal );
	ReadUint64( savefile, obj.sourceHash64 );
	savefile->ReadVec3( obj.entityOrigin );
	ReadU16( savefile, obj.pieceCount );
	ReadU16( savefile, obj.breakMode );
	ReadU32( savefile, obj.fractureSeed );
	savefile->ReadInt( obj.health );
	savefile->ReadInt( obj.minDamage );
	savefile->ReadInt( obj.chunkHealth );
	savefile->ReadFloat( obj.chunkDecay );
	savefile->ReadFloat( obj.lightVolumeU3 );
	savefile->ReadFloat( obj.frictionStatic );
	savefile->ReadFloat( obj.frictionKinetic );
	savefile->ReadString( obj.cutMaterial );
	savefile->ReadString( obj.physicsMaterial );
	ReadUint64( savefile, obj.fixedMask[0] );
	ReadUint64( savefile, obj.fixedMask[1] );
	savefile->ReadBounds( obj.localBounds );

	int n = 0;
	savefile->ReadInt( n );
	if( n < 0 || n > int( DSTR_MAX_PIECES ) || obj.pieceCount != uint16_t( n ) )
	{
		savefile->Error( "ReadDestructObject: invalid pieces count %d (pieceCount=%u)", n, unsigned( obj.pieceCount ) );
	}
	obj.pieces.SetNum( n );
	for( int i = 0; i < n; ++i )
	{
		destructPiece_t& pc = obj.pieces[i];
		ReadU16( savefile, pc.id );
		ReadU16( savefile, pc.flags );
		savefile->ReadInt( pc.structuralHealth );
		savefile->ReadInt( pc.chunkHealth );
		savefile->ReadFloat( pc.volumeU3 );
		savefile->ReadFloat( pc.massLb );
		savefile->ReadVec3( pc.comLocal );
		savefile->ReadMat3( pc.inertiaLocal );
		savefile->ReadBounds( pc.boundsLocal );
		ReadU32( savefile, pc.firstHullVert );
		ReadU32( savefile, pc.numHullVerts );
		ReadU32( savefile, pc.firstHullFace );
		ReadU32( savefile, pc.numHullFaces );
		ReadU32( savefile, pc.firstRange );
		ReadU32( savefile, pc.numRanges );
		ReadUint64( savefile, pc.adjMask[0] );
		ReadUint64( savefile, pc.adjMask[1] );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > int( DSTR_MAX_PIECES ) * 256 )
	{
		savefile->Error( "ReadDestructObject: invalid ranges count %d", n );
	}
	obj.ranges.SetNum( n );
	for( int i = 0; i < obj.ranges.Num(); ++i )
	{
		destructRange_t& rg = obj.ranges[i];
		savefile->ReadString( rg.materialName );
		ReadU16( savefile, rg.ownerPiece );
		ReadU16( savefile, rg.neighbourPiece );
		ReadU32( savefile, rg.firstVert );
		ReadU32( savefile, rg.numVerts );
		ReadU32( savefile, rg.firstIndex );
		ReadU32( savefile, rg.numIndexes );
		ReadPlaneSafe( savefile, rg.plane );
		savefile->ReadFloat( rg.area );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > int( DSTR_MAX_PIECES ) * 64 )
	{
		savefile->Error( "ReadDestructObject: invalid hullVerts count %d", n );
	}
	obj.hullVerts.SetNum( n );
	for( int i = 0; i < obj.hullVerts.Num(); ++i )
	{
		savefile->ReadVec3( obj.hullVerts[i] );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > int( DSTR_MAX_PIECES ) * 64 )
	{
		savefile->Error( "ReadDestructObject: invalid hullFaces count %d", n );
	}
	obj.hullFaces.SetNum( n );
	for( int i = 0; i < obj.hullFaces.Num(); ++i )
	{
		ReadPlaneSafe( savefile, obj.hullFaces[i].plane );
		ReadU32( savefile, obj.hullFaces[i].firstRingVert );
		ReadU32( savefile, obj.hullFaces[i].numRingVerts );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > int( DSTR_MAX_PIECES ) * 1024 )
	{
		savefile->Error( "ReadDestructObject: invalid hullFaceVerts count %d", n );
	}
	obj.hullFaceVerts.SetNum( n );
	for( int i = 0; i < obj.hullFaceVerts.Num(); ++i )
	{
		ReadU16( savefile, obj.hullFaceVerts[i] );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > 262144 )
	{
		savefile->Error( "ReadDestructObject: invalid verts count %d", n );
	}
	obj.verts.SetNum( n );
	if( obj.verts.Num() > 0 )
	{
		savefile->Read( obj.verts.Ptr(), obj.verts.Num() * int( sizeof( idDrawVert ) ) );
	}

	savefile->ReadInt( n );
	if( n < 0 || n > 524288 )
	{
		savefile->Error( "ReadDestructObject: invalid indexes count %d", n );
	}
	obj.indexes.SetNum( n );
	for( int i = 0; i < obj.indexes.Num(); ++i )
	{
		uint16_t idx = 0;
		ReadU16( savefile, idx );
		obj.indexes[i] = triIndex_t( idx );
	}

	// Validate piece, hull, and draw range slices to prevent OOB accesses on corrupt saves.
	const uint32_t totalHullVerts = uint32_t( obj.hullVerts.Num() );
	const uint32_t totalHullFaces = uint32_t( obj.hullFaces.Num() );
	const uint32_t totalHullFaceVerts = uint32_t( obj.hullFaceVerts.Num() );
	const uint32_t totalRanges = uint32_t( obj.ranges.Num() );
	const uint32_t totalVerts = uint32_t( obj.verts.Num() );
	const uint32_t totalIndexes = uint32_t( obj.indexes.Num() );
	for( int i = 0; i < obj.pieces.Num(); ++i )
	{
		const destructPiece_t& pc = obj.pieces[i];
		if( pc.firstHullVert > totalHullVerts || pc.numHullVerts > totalHullVerts - pc.firstHullVert ||
			pc.firstHullFace > totalHullFaces || pc.numHullFaces > totalHullFaces - pc.firstHullFace ||
			pc.firstRange > totalRanges || pc.numRanges > totalRanges - pc.firstRange )
		{
			savefile->Error( "ReadDestructObject: piece %d slice OOB", i );
		}
		for( uint32_t f = 0; f < pc.numHullFaces; ++f )
		{
			const destructHullFace_t& hf = obj.hullFaces[int( pc.firstHullFace + f )];
			if( hf.firstRingVert > totalHullFaceVerts || hf.numRingVerts > totalHullFaceVerts - hf.firstRingVert )
			{
				savefile->Error( "ReadDestructObject: piece %d face %u ring slice OOB", i, f );
			}
			for( uint32_t k = 0; k < hf.numRingVerts; ++k )
			{
				if( uint32_t( obj.hullFaceVerts[int( hf.firstRingVert + k )] ) >= pc.numHullVerts )
				{
					savefile->Error( "ReadDestructObject: piece %d face %u vert index OOB", i, f );
				}
			}
		}
	}
	for( int i = 0; i < obj.ranges.Num(); ++i )
	{
		const destructRange_t& rg = obj.ranges[i];
		if( rg.firstVert > totalVerts || rg.numVerts > totalVerts - rg.firstVert ||
			rg.firstIndex > totalIndexes || rg.numIndexes > totalIndexes - rg.firstIndex )
		{
			savefile->Error( "ReadDestructObject: range %d slice OOB", i );
		}
		for( uint32_t k = 0; k < rg.numIndexes; ++k )
		{
			const uint32_t idx = uint32_t( obj.indexes[int( rg.firstIndex + k )] );
			if( idx < rg.firstVert || idx >= rg.firstVert + rg.numVerts )
			{
				savefile->Error( "ReadDestructObject: range %d index %u OOB", i, idx );
			}
		}
	}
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
		ClampBoxHalfExtents( idBounds(), box );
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
	ClampBoxHalfExtents( fallbackBounds, fallbackBounds );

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
	ClampVelocities( clampedLin, clampedAng );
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
			WriteU32( savefile, static_cast<uint32_t>( surf.indexes[j] ) );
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
			ReadU32( savefile, idx );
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
	ClampBoxHalfExtents( attachedLocalBounds, attachedLocalBounds );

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
		ClampBoxHalfExtents( vesselBounds, vesselBounds );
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
		ClampBoxHalfExtents( apLocal, apLocal );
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
	ClampBoxHalfExtents( local, local );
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
			ClampBoxHalfExtents( localBox, localBox );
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

void idFuncDestruct::SpawnLightShard( int pieceId, const idVec3& linVel, const idVec3& angVel )
{
	if( activeObj == NULL || pieceId < 0 || pieceId >= activeObj->pieces.Num() )
	{
		return;
	}

	const destructPiece_t& pc = activeObj->pieces[pieceId];
	idTraceModel trm;
	Destruct_BuildPieceTraceModel( *activeObj, pieceId, true, trm );

	idClipModel* cm = new( TAG_PHYSICS_CLIP_MOVER ) idClipModel( trm );
	if( activeObj->physicsMaterial.Length() > 0 )
	{
		cm->SetMaterial( declManager->FindMaterial( activeObj->physicsMaterial.c_str(), false ) );
	}

	const idPhysics* parentPhys = GetPhysics();
	const idVec3 shardWorldOrigin = parentPhys->GetOrigin() + pc.comLocal * parentPhys->GetAxis();
	const idMat3 shardWorldAxis = parentPhys->GetAxis();

	sjDestructLightShard_t* shard = new( TAG_PARTICLE ) sjDestructLightShard_t;
	shard->pieceId = pieceId;
	shard->droppedTimeMs = gameLocal.time;
	shard->solidCleared = true;
	shard->clipModel = cm;
	shard->comLocal = pc.comLocal;
	shard->clipId = 10000 + ( nextShardClipToken++ & 0x3FFFFFFF );
	lightShards.Append( shard );

	shard->physicsObj.SetSelf( this );
	shard->physicsObj.SetClipModel( cm, 0.5f );
	cm->SetId( shard->clipId );
	shard->physicsObj.SetOrigin( shardWorldOrigin );
	shard->physicsObj.SetAxis( shardWorldAxis );
	shard->physicsObj.SetMass( Max( 0.25f, pc.massLb ) );
	shard->physicsObj.SetGravity( gameLocal.GetGravity() );
	// NP-12a: Spawn M4-B light shards non-solid and unlinked from gameLocal.clip (no shard-vs-shard broadphase churn).
	shard->physicsObj.SetContents( 0 );
	shard->physicsObj.UnlinkClip();
	shard->physicsObj.SetClipMask( MASK_SOLID | CONTENTS_BODY | CONTENTS_MOVEABLECLIP );

	idVec3 vLin = linVel;
	idVec3 vAng = angVel;
	ClampVelocities( vLin, vAng );
	shard->physicsObj.SetLinearVelocity( vLin );
	shard->physicsObj.SetWorldAngularVelocity( vAng );
	shard->physicsObj.Activate();

	shardVisualsChanged = true;
	shardBoundsDirty = true;
	UpdateShardRenderBounds();
	BecomeActive( TH_PHYSICS | TH_THINK | TH_UPDATEVISUALS );
}

void idFuncDestruct::ReleasePieces( const uint64_t releaseMask[2], const idVec3& hitPoint, const idVec3& breakDir, float impulseMag, bool forceAllLightShards )
{
	if( activeObj == NULL )
	{
		return;
	}
	if( releaseMask[0] == 0ull && releaseMask[1] == 0ull )
	{
		return;
	}

	const int n = GetPieceCount();
	const idPhysics* parentPhys = GetPhysics();
	const idVec3 parentOrigin = parentPhys->GetOrigin();
	const idMat3 parentAxis = parentPhys->GetAxis();
	const idVec3 parentLinVel = parentPhys->GetLinearVelocity();
	const idVec3 parentAngVel = parentPhys->GetAngularVelocity();
	const idVec3 parentWorldCOM = dynamicVessel ? ( parentOrigin + vesselComLocal * parentAxis ) : parentOrigin;

	idVec3 dirNorm = breakDir;
	if( dirNorm.Normalize() < 1.0e-4f )
	{
		dirNorm.Set( 0.0f, 0.0f, 1.0f );
	}

	idBounds combinedReleasedBounds;
	combinedReleasedBounds.Clear();
	bool clipsRemoved = false;

	for( int p = 0; p < n; ++p )
	{
		if( !TestAttachedBit( releaseMask, p ) || !IsPieceAttached( p ) )
		{
			continue;
		}

		ClearPieceAttached( p );
		const destructPiece_t& pc = activeObj->pieces[p];
		const idVec3 pieceWorldCOM = parentOrigin + pc.comLocal * parentAxis;

		// 1. Synchronous hydraulic aperture unsealing for SJ4-B
		if( p < pieceApertures.Num() && pieceApertures[p] != 0u )
		{
			const idBounds pwBounds = PieceWorldBounds( p );
			idVec3 clampedBreakPoint = hitPoint;
			if( !pwBounds.IsCleared() )
			{
				clampedBreakPoint.x = idMath::ClampFloat( pwBounds[0].x, pwBounds[1].x, hitPoint.x );
				clampedBreakPoint.y = idMath::ClampFloat( pwBounds[0].y, pwBounds[1].y, hitPoint.y );
				clampedBreakPoint.z = idMath::ClampFloat( pwBounds[0].z, pwBounds[1].z, hitPoint.z );
			}
			SJ_OpenFluidAperture( pieceApertures[p], clampedBreakPoint, dirNorm );
		}

		// 2. Remove from native idClip multi-part wall
		if( !dynamicVessel && p < staticPhysics.GetNumClipModels() )
		{
			staticPhysics.SetClipModel( NULL, 1.0f, p, true );
			clipsRemoved = true;
		}
		else
		{
			clipsRemoved = true;
		}

		combinedReleasedBounds.AddBounds( PieceWorldBounds( p ) );

		// 3. Inherited rigid velocity + outward break velocity (NM-16 signed lever arm & gyration scaling)
		const idVec3 rArm = pieceWorldCOM - parentWorldCOM;
		const idVec3 vInherit = parentLinVel + parentAngVel.Cross( rArm );

		idVec3 radial = pieceWorldCOM - hitPoint;
		const float rawDist = radial.Normalize();
		const float radialDist = Max( 8.0f, rawDist );
		const float falloff = 1.0f / ( 1.0f + 0.02f * radialDist );
		const float speedPush = Min( 240.0f, Max( 20.0f, impulseMag * falloff / Max( 1.0f, pc.massLb ) ) );
		idVec3 pushDir = ( rawDist > 1.0e-3f ) ? ( dirNorm * 0.65f + radial * 0.35f ) : dirNorm;
		if( pushDir.Normalize() < 1.0e-4f )
		{
			pushDir = dirNorm;
		}
		idVec3 pieceLinVel = vInherit + pushDir * speedPush;

		const idBounds pieceWorldBnd = PieceWorldBounds( p );
		idVec3 hitOnPiece = hitPoint;
		if( !pieceWorldBnd.IsCleared() )
		{
			hitOnPiece.x = idMath::ClampFloat( pieceWorldBnd[0].x, pieceWorldBnd[1].x, hitPoint.x );
			hitOnPiece.y = idMath::ClampFloat( pieceWorldBnd[0].y, pieceWorldBnd[1].y, hitPoint.y );
			hitOnPiece.z = idMath::ClampFloat( pieceWorldBnd[0].z, pieceWorldBnd[1].z, hitPoint.z );
		}
		const idVec3 leverArm = hitOnPiece - pieceWorldCOM;
		const float pieceRadius = Max( 4.0f, 0.5f * ( pc.boundsLocal[1] - pc.boundsLocal[0] ).Length() );
		idVec3 pieceAngVel = parentAngVel + leverArm.Cross( dirNorm ) * ( speedPush / ( 0.45f * pieceRadius * pieceRadius ) );
		ClampVelocities( pieceLinVel, pieceAngVel );

		// 4. Two-tier DQ6 debris spawn: < lightVolumeU3 (or explicit light flag, or budget refusal) -> M4-B light shard
		const bool isLightPiece = forceAllLightShards ||
								  ( pc.volumeU3 < activeObj->lightVolumeU3 ) ||
								  ( ( pc.flags & DSTR_PIECE_FLAG_LIGHT_DEBRIS ) != 0 );

		bool spawnedChunkEntity = false;
		if( !isLightPiece )
		{
			idDict pieceArgs;
			pieceArgs.Set( "classname", "func_destruct_piece" );
			pieceArgs.SetVector( "origin", pieceWorldCOM );
			pieceArgs.SetInt( "health", Max( 1, pc.chunkHealth ) );
			pieceArgs.SetBool( "nodrop", true );
			pieceArgs.SetBool( "_init_from_piece", true );

			idEntity* spawned = NULL;
			if( gameLocal.SpawnEntityDef( pieceArgs, &spawned ) && spawned != NULL && spawned->IsType( idDestructPiece::Type ) )
			{
				idDestructPiece* chunk = static_cast<idDestructPiece*>( spawned );
				chunk->InitFromPiece( this, *activeObj, p, pieceWorldCOM, parentAxis, pieceLinVel, pieceAngVel, activeObj->chunkDecay );
				spawnedChunkEntity = true;
			}
		}

		if( !spawnedChunkEntity )
		{
			SpawnLightShard( p, pieceLinVel, pieceAngVel );
		}
	}

	const bool anyAttached = ( attachedMask[0] | attachedMask[1] ) != 0ull;
	health = anyAttached ? structuralHealth : 0;

	if( clipsRemoved )
	{
		if( dynamicVessel )
		{
			if( !anyAttached )
			{
				rigidPhysics.SetContents( 0 );
				rigidPhysics.SetClipMask( 0 );
				rigidPhysics.PutToRest();
			}
			else
			{
				UpdateRigidVesselClipBoundsAndMass( false );
			}
		}
		else
		{
			if( !anyAttached )
			{
				staticPhysics.SetContents( 0 );
			}
			WakeTouchingRigidProps( combinedReleasedBounds );
		}

		SJ_EntityClipsChanged( this, false );
	}

	if( !anyAttached )
	{
		gameLocal.NotifyObstacleRemove( this );
	}
	else if( dynamicVessel )
	{
		if( rigidPhysics.IsAtRest() )
		{
			gameLocal.NotifyObstacleSleep( this );
		}
		else
		{
			gameLocal.NotifyObstacleWake( this );
		}
	}
	else
	{
		gameLocal.NotifyObstacleWake( this );
	}

	if( lightShards.Num() > 0 )
	{
		UpdateShardRenderBounds();
		shardVisualsChanged = true;
		BecomeActive( TH_PHYSICS | TH_THINK | TH_UPDATEVISUALS );
	}

	// NP-7: Defer wall render-model rebuild to once per frame in Think()/Present() (and Save()) so multi-hit blasts coalesce.
	wallModelDirty = true;
	if( !anyAttached )
	{
		RebuildWallRenderModel();
		UpdateVisuals();
		Present();
	}
	else
	{
		BecomeActive( TH_THINK | TH_UPDATEVISUALS );
	}

	if( !anyAttached )
	{
		fl.takedamage = false;
		ActivateTargets( this );
		if( removeOnBreak && lightShards.Num() == 0 )
		{
			PostEventMS( &EV_Remove, 0 );
		}
	}
}

void idFuncDestruct::Damage( idEntity* inflictor, idEntity* attacker, const idVec3& dir, const char* damageDefName, const float damageScale, const int location )
{
	if( !fl.takedamage || activeObj == NULL )
	{
		return;
	}
	if( ( attachedMask[0] | attachedMask[1] ) == 0ull )
	{
		return;
	}

	const idDict* damageDef = gameLocal.FindEntityDefDict( damageDefName, false );
	const float baseDamage = damageDef ? damageDef->GetFloat( "damage", "0" ) : 0.0f;
	const int dHit = int( std::floor( Max( 0.0f, baseDamage * damageScale ) ) );

	// DQ5 minimum damage gate (default 10; no fractional chip accumulation).
	if( dHit <= 0 || dHit < activeObj->minDamage )
	{
		return;
	}

	const int n = GetPieceCount();
	idVec3 dirNorm = dir;
	if( dirNorm.Normalize() < 1.0e-4f )
	{
		dirNorm.Set( 0.0f, 0.0f, 1.0f );
	}

	int hitPiece = -1;
	idVec3 hitPoint = GetPhysics()->GetAbsBounds().GetCenter();

	if( !dynamicVessel && location >= 0 && location < n && IsPieceAttached( location ) )
	{
		hitPiece = location;
		hitPoint = PieceWorldCOM( hitPiece );
	}
	else if( !dynamicVessel && lastImpulseTime == gameLocal.time && lastImpulsePiece >= 0 && IsPieceAttached( lastImpulsePiece ) )
	{
		hitPiece = lastImpulsePiece;
		hitPoint = lastImpulsePoint;
	}
	else if( inflictor != NULL && inflictor != attacker )
	{
		const idVec3 inflictorOrigin = inflictor->GetPhysics()->GetAbsBounds().GetCenter();
		hitPiece = RaycastAttachedPieces( inflictorOrigin - dirNorm * 24.0f, inflictorOrigin + dirNorm * 96.0f, &hitPoint );
		if( hitPiece < 0 )
		{
			hitPoint = inflictorOrigin;
			hitPiece = ResolveHitPiece( hitPoint, INVALID_JOINT );
		}
	}
	else if( dir.LengthSqr() > 1.05f )
	{
		const idVec3 explosionOrigin = GetPhysics()->GetAbsBounds().GetCenter() - dir;
		hitPoint = explosionOrigin;
		hitPiece = ResolveHitPiece( hitPoint, INVALID_JOINT );
	}
	else
	{
		if( attacker != NULL )
		{
			const idVec3 rayStart = attacker->IsType( idPlayer::Type )
				? static_cast<const idPlayer*>( attacker )->GetEyePosition()
				: attacker->GetPhysics()->GetAbsBounds().GetCenter();
			hitPiece = RaycastAttachedPieces( rayStart, rayStart + dirNorm * 4096.0f, &hitPoint );
		}
		if( hitPiece < 0 )
		{
			hitPoint = ( inflictor != NULL ) ? inflictor->GetPhysics()->GetAbsBounds().GetCenter() : GetPhysics()->GetAbsBounds().GetCenter();
			hitPiece = ResolveHitPiece( hitPoint, INVALID_JOINT );
		}
	}

	if( hitPiece < 0 )
	{
		return;
	}

	uint64_t toRelease[2] = { 0ull, 0ull };

	if( activeObj->breakMode == DSTR_BREAK_ALL )
	{
		structuralHealth -= dHit;
		if( structuralHealth <= 0 )
		{
			toRelease[0] = attachedMask[0] & ~activeObj->fixedMask[0];
			toRelease[1] = attachedMask[1] & ~activeObj->fixedMask[1];
			// NB-23: Only release all pieces when the object actually has no fixed anchors (never shatter anchors on hit 2).
			if( ( activeObj->fixedMask[0] | activeObj->fixedMask[1] ) == 0ull )
			{
				// Dynamic vessels or walls without fixed anchors release everything on structural failure.
				toRelease[0] = attachedMask[0];
				toRelease[1] = attachedMask[1];
			}
		}
	}
	else
	{
		// DSTR_BREAK_SUPPORTED
		pieceHealth[hitPiece] -= dHit;
		if( pieceHealth[hitPiece] <= 0 )
		{
			uint64_t remaining[2] = { attachedMask[0], attachedMask[1] };
			ClearAttachedBit( remaining, hitPiece );

			const uint64_t fixedSeedLo = remaining[0] & activeObj->fixedMask[0];
			const uint64_t fixedSeedHi = remaining[1] & activeObj->fixedMask[1];
			const bool hasAnyFixedAnchor = ( ( activeObj->fixedMask[0] | activeObj->fixedMask[1] ) != 0ull ) || requireSupport;

			if( hasAnyFixedAnchor )
			{
				// 128-bit BFS from intact anchored pieces along adjMask edges.
				uint64_t reachable[2] = { fixedSeedLo, fixedSeedHi };
				uint64_t frontier[2] = { fixedSeedLo, fixedSeedHi };

				while( ( frontier[0] | frontier[1] ) != 0ull )
				{
					uint64_t nextFrontier[2] = { 0ull, 0ull };
					for( int p = 0; p < n; ++p )
					{
						if( !TestAttachedBit( frontier, p ) )
						{
							continue;
						}
						const destructPiece_t& pc = activeObj->pieces[p];
						const uint64_t addLo = ( pc.adjMask[0] & remaining[0] ) & ~reachable[0];
						const uint64_t addHi = ( pc.adjMask[1] & remaining[1] ) & ~reachable[1];
						reachable[0] |= addLo;
						reachable[1] |= addHi;
						nextFrontier[0] |= addLo;
						nextFrontier[1] |= addHi;
					}
					frontier[0] = nextFrontier[0];
					frontier[1] = nextFrontier[1];
				}

				toRelease[0] = attachedMask[0] & ~reachable[0];
				toRelease[1] = attachedMask[1] & ~reachable[1];
			}
			else
			{
				// No anchors defined: break only the destroyed piece.
				SetAttachedBit( toRelease, hitPiece );
			}
		}
	}

	health = ( ( attachedMask[0] | attachedMask[1] ) == 0ull ) ? 0 : structuralHealth;

	if( ( toRelease[0] | toRelease[1] ) != 0ull )
	{
		const float pushScale = idMath::ClampFloat( 0.25f, 4.0f, damageScale ) * Max( 0.0f, sj_weaponPushScale.GetFloat() );
		const float basePush = damageDef ? Max( 50.0f, damageDef->GetFloat( "push", "400" ) * 0.25f ) : 100.0f;
		const float pushImpulse = basePush * pushScale;
		ReleasePieces( toRelease, hitPoint, dir, pushImpulse, false );
	}
}

bool idFuncDestruct::Collide( const trace_t& collision, const idVec3& velocity )
{
	if( steppingFallbackShards || !dynamicVessel || activeObj == NULL || !fl.takedamage )
	{
		return false;
	}

	const float impactSpeed = -( velocity * collision.c.normal );
	const float breakSpeed = spawnArgs.GetFloat( "break_velocity", "180" );
	if( impactSpeed <= breakSpeed )
	{
		return false;
	}

	const float relImpact = ( impactSpeed - breakSpeed ) * 0.25f + float( activeObj->minDamage );
	if( int( std::floor( relImpact ) ) < activeObj->minDamage )
	{
		return false;
	}

	const int hitPiece = ResolveHitPiece( collision.c.point, collision.c.id );
	if( hitPiece < 0 )
	{
		return false;
	}

	uint64_t toRelease[2] = { 0ull, 0ull };
	if( activeObj->breakMode == DSTR_BREAK_ALL || impactSpeed >= breakSpeed * 1.75f )
	{
		toRelease[0] = attachedMask[0];
		toRelease[1] = attachedMask[1];
	}
	else
	{
		SetAttachedBit( toRelease, hitPiece );
	}

	ReleasePieces( toRelease, collision.c.point, -collision.c.normal, impactSpeed * 2.0f, false );
	return true;
}

void idFuncDestruct::ApplyImpulse( idEntity* ent, int id, const idVec3& point, const idVec3& impulse )
{
	( void )ent;
	if( id >= 10000 )
	{
		for( int k = 0; k < lightShards.Num(); ++k )
		{
			if( lightShards[k] != NULL && lightShards[k]->clipId == id )
			{
				lightShards[k]->physicsObj.ApplyImpulse( 0, point, impulse );
				return;
			}
		}
		return;
	}
	if( dynamicVessel )
	{
		rigidPhysics.ApplyImpulse( 0, point, impulse );
		return;
	}
	if( id >= 0 && id < GetPieceCount() )
	{
		lastImpulsePiece = id;
		lastImpulsePoint = point;
		lastImpulseTime = gameLocal.time;
	}
}

void idFuncDestruct::AddForce( idEntity* ent, int id, const idVec3& point, const idVec3& force )
{
	( void )ent;
	if( id >= 10000 )
	{
		for( int k = 0; k < lightShards.Num(); ++k )
		{
			if( lightShards[k] != NULL && lightShards[k]->clipId == id )
			{
				lightShards[k]->physicsObj.AddForce( 0, point, force );
				return;
			}
		}
		return;
	}
	if( dynamicVessel )
	{
		rigidPhysics.AddForce( 0, point, force );
		return;
	}
	if( id >= 0 && id < GetPieceCount() )
	{
		lastImpulsePiece = id;
		lastImpulsePoint = point;
		lastImpulseTime = gameLocal.time;
	}
}

void idFuncDestruct::Hide()
{
	const idBounds prevBounds = GetPhysics()->GetAbsBounds();
	idEntity::Hide();
	FreeShardModelDef();
	if( dynamicVessel )
	{
		rigidPhysics.SetContents( 0 );
	}
	else
	{
		staticPhysics.SetContents( 0 );
	}
	SJ_EntityClipsChanged( this, false );
	gameLocal.NotifyObstacleRemove( this );
	WakeTouchingRigidProps( prevBounds );
}

void idFuncDestruct::Show()
{
	idEntity::Show();
	if( ( attachedMask[0] | attachedMask[1] ) != 0ull )
	{
		if( dynamicVessel )
		{
			rigidPhysics.SetContents( CONTENTS_SOLID );
		}
		else
		{
			staticPhysics.SetContents( CONTENTS_SOLID );
		}
		SJ_EntityClipsChanged( this, false );
		if( !dynamicVessel || rigidPhysics.IsAtRest() )
		{
			gameLocal.NotifyObstacleSleep( this );
		}
	}
	Present();
}

void idFuncDestruct::RebuildWallRenderModel()
{
	if( activeObj == NULL )
	{
		return;
	}

	const bool hasAttached = ( attachedMask[0] | attachedMask[1] ) != 0ull;
	if( !hasAttached )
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
		visualBounds.Clear();
		wallModelDirty = false;
		wallDefNeedsUpdate = false;
		return;
	}

	if( ownedRenderModel == NULL )
	{
		ownedRenderModel = renderModelManager->AllocModel();
	}
	ownedRenderModel->InitEmpty( DESTRUCT_SNAPSHOT_MODEL );

	const idMaterial* cutMat = defaultCutMaterial;
	if( cutMat == NULL )
	{
		cutMat = declManager->FindMaterial( "_default" );
	}

	struct drawBatch_t
	{
		const idMaterial*		mat;
		idList<int>				rangeIndices;
	};
	idList<drawBatch_t> batches;
	auto findOrCreateBatch = [&]( const idMaterial* mat ) -> int
	{
		for( int b = 0; b < batches.Num(); ++b )
		{
			if( batches[b].mat == mat )
			{
				return b;
			}
		}
		return batches.Append( drawBatch_t{ mat, {} } );
	};

	// Collect visible faces of attached pieces (exterior faces + faces whose neighbour broke off)
	for( int r = 0; r < activeObj->ranges.Num(); ++r )
	{
		const destructRange_t& rg = activeObj->ranges[r];
		if( rg.numVerts == 0 || rg.numIndexes == 0 )
		{
			continue;
		}
		if( !IsPieceAttached( int( rg.ownerPiece ) ) )
		{
			continue;
		}
		if( rg.neighbourPiece != DSTR_NEIGHBOUR_EXTERIOR && IsPieceAttached( int( rg.neighbourPiece ) ) )
		{
			continue;
		}
		const idMaterial* m = ( r < rangeMaterials.Num() && rangeMaterials[r] != NULL ) ? rangeMaterials[r] : cutMat;
		batches[findOrCreateBatch( m )].rangeIndices.Append( r );
	}

	visualBounds.Clear();

	for( int b = 0; b < batches.Num(); ++b )
	{
		const drawBatch_t& batch = batches[b];
		int totalVerts = 0;
		int totalIdx = 0;
		for( int k = 0; k < batch.rangeIndices.Num(); ++k )
		{
			const destructRange_t& rg = activeObj->ranges[batch.rangeIndices[k]];
			totalVerts += int( rg.numVerts );
			totalIdx += int( rg.numIndexes );
		}
		if( totalVerts <= 0 || totalIdx <= 0 )
		{
			continue;
		}

		srfTriangles_t* tris = ownedRenderModel->AllocSurfaceTriangles( totalVerts, totalIdx );
		for( int k = 0; k < batch.rangeIndices.Num(); ++k )
		{
			const destructRange_t& rg = activeObj->ranges[batch.rangeIndices[k]];
			const int baseVert = tris->numVerts;
			const uint32_t vEnd = Min( uint32_t( activeObj->verts.Num() ), rg.firstVert + rg.numVerts );
			for( uint32_t v = rg.firstVert; v < vEnd; ++v )
			{
				tris->verts[tris->numVerts++] = activeObj->verts[int( v )];
			}
			const uint32_t iEnd = Min( uint32_t( activeObj->indexes.Num() ), rg.firstIndex + rg.numIndexes );
			for( uint32_t idx = rg.firstIndex; idx < iEnd; ++idx )
			{
				const uint32_t rel = uint32_t( activeObj->indexes[int( idx )] ) - rg.firstVert;
				tris->indexes[tris->numIndexes++] = triIndex_t( baseVert + int( rel ) );
			}
		}

		tris->tangentsCalculated = true;
		SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );
		visualBounds.AddBounds( tris->bounds );

		modelSurface_t surf = {};
		surf.id = b;
		surf.shader = batch.mat;
		surf.geometry = tris;
		ownedRenderModel->AddSurface( surf );
	}

	ownedRenderModel->FinishSurfaces( false );
	renderEntity.hModel = ownedRenderModel;
	renderEntity.bounds = visualBounds.IsCleared() ? idBounds( vec3_origin ) : visualBounds;
	wallModelDirty = false;
	wallDefNeedsUpdate = true;
}

void idFuncDestruct::UpdateShardRenderBounds()
{
	shardRenderBounds.Clear();
	for( int i = 0; i < lightShards.Num(); ++i )
	{
		const sjDestructLightShard_t* shard = lightShards[i];
		if( shard == NULL || shard->clipModel == NULL )
		{
			continue;
		}
		idBounds wb;
		wb.FromTransformedBounds( shard->clipModel->GetBounds(), shard->physicsObj.GetOrigin(), shard->physicsObj.GetAxis() );
		shardRenderBounds.AddBounds( wb );
	}
	if( shardRenderBounds.IsCleared() )
	{
		shardRenderBounds = idBounds( vec3_origin ).Expand( 1.0f );
	}
	shardBoundsDirty = false;
}

bool idFuncDestruct::UpdateShardRenderEntity( renderEntity_s* renderEntityArg, const renderView_t* renderView ) const
{
	if( renderView == NULL || activeObj == NULL || lightShards.Num() <= 0 )
	{
		return false;
	}
	if( lastShardRenderUpdate == gameLocal.time || !shardVisualsChanged )
	{
		return false;
	}

	lastShardRenderUpdate = gameLocal.time;
	shardVisualsChanged = false;

	renderEntityArg->hModel->InitEmpty( DESTRUCT_SNAPSHOT_MODEL );

	const idMaterial* cutMat = defaultCutMaterial;
	if( cutMat == NULL )
	{
		cutMat = declManager->FindMaterial( "_default" );
	}

	struct shardBatch_t
	{
		const idMaterial*	mat;
		idList<int>			shardIndices;
		idList<int>			shardRangeIndices;
	};
	idList<shardBatch_t> batches;
	auto findOrCreateBatch = [&]( const idMaterial* mat ) -> int
	{
		for( int b = 0; b < batches.Num(); ++b )
		{
			if( batches[b].mat == mat )
			{
				return b;
			}
		}
		return batches.Append( shardBatch_t{ mat, {}, {} } );
	};

	for( int s = 0; s < lightShards.Num(); ++s )
	{
		const sjDestructLightShard_t* shard = lightShards[s];
		if( shard == NULL || shard->pieceId < 0 || shard->pieceId >= activeObj->pieces.Num() )
		{
			continue;
		}
		const destructPiece_t& pc = activeObj->pieces[shard->pieceId];
		const uint32_t endR = Min( uint32_t( activeObj->ranges.Num() ), pc.firstRange + pc.numRanges );
		for( uint32_t r = pc.firstRange; r < endR; ++r )
		{
			const destructRange_t& rg = activeObj->ranges[int( r )];
			if( rg.numVerts == 0 || rg.numIndexes == 0 )
			{
				continue;
			}
			const idMaterial* m = ( int( r ) < rangeMaterials.Num() && rangeMaterials[int( r )] != NULL ) ? rangeMaterials[int( r )] : cutMat;
			const int b = findOrCreateBatch( m );
			batches[b].shardIndices.Append( s );
			batches[b].shardRangeIndices.Append( int( r ) );
		}
	}

	for( int b = 0; b < batches.Num(); ++b )
	{
		const shardBatch_t& batch = batches[b];
		int totalVerts = 0;
		int totalIdx = 0;
		for( int k = 0; k < batch.shardRangeIndices.Num(); ++k )
		{
			const destructRange_t& rg = activeObj->ranges[batch.shardRangeIndices[k]];
			totalVerts += int( rg.numVerts );
			totalIdx += int( rg.numIndexes );
		}
		if( totalVerts <= 0 || totalIdx <= 0 )
		{
			continue;
		}

		srfTriangles_t* tris = renderEntityArg->hModel->AllocSurfaceTriangles( totalVerts, totalIdx );
		for( int k = 0; k < batch.shardIndices.Num(); ++k )
		{
			const sjDestructLightShard_t* shard = lightShards[batch.shardIndices[k]];
			const destructRange_t& rg = activeObj->ranges[batch.shardRangeIndices[k]];
			const int ageMs = gameLocal.time - shard->droppedTimeMs;
			float fade = 1.0f;
			float shrink = 1.0f;
			if( ageMs > DESTRUCT_SHARD_SOLID_MS )
			{
				const float t = idMath::ClampFloat( 0.0f, 1.0f, float( ageMs - DESTRUCT_SHARD_SOLID_MS ) / float( DESTRUCT_SHARD_LIFETIME_MS - DESTRUCT_SHARD_SOLID_MS ) );
				fade = 1.0f - t;
				shrink = 1.0f - 0.65f * t;
			}
			const dword packedCol = PackColor( idVec4(
				renderEntityArg->shaderParms[SHADERPARM_RED] * fade,
				renderEntityArg->shaderParms[SHADERPARM_GREEN] * fade,
				renderEntityArg->shaderParms[SHADERPARM_BLUE] * fade,
				fade ) );

			const idVec3 shardOrigin = shard->physicsObj.GetOrigin() - renderEntityArg->origin;
			const idMat3& shardAxis = shard->physicsObj.GetAxis();

			const int baseVert = tris->numVerts;
			const uint32_t vEnd = Min( uint32_t( activeObj->verts.Num() ), rg.firstVert + rg.numVerts );
			for( uint32_t v = rg.firstVert; v < vEnd; ++v )
			{
				idDrawVert& dst = tris->verts[tris->numVerts++];
				dst = activeObj->verts[int( v )];
				const idVec3 localToCom = ( dst.xyz - shard->comLocal ) * shrink;
				dst.xyz = shardOrigin + localToCom * shardAxis;
				// NB-24: Rotate normals & tangents into world space so tumbling shards shade accurately.
				dst.SetNormal( dst.GetNormal() * shardAxis );
				dst.SetTangent( dst.GetTangent() * shardAxis );
				dst.SetColor( packedCol );
			}
			const uint32_t iEnd = Min( uint32_t( activeObj->indexes.Num() ), rg.firstIndex + rg.numIndexes );
			for( uint32_t idx = rg.firstIndex; idx < iEnd; ++idx )
			{
				const uint32_t rel = uint32_t( activeObj->indexes[int( idx )] ) - rg.firstVert;
				tris->indexes[tris->numIndexes++] = triIndex_t( baseVert + int( rel ) );
			}
		}

		tris->tangentsCalculated = true;
		SIMDProcessor->MinMax( tris->bounds[0], tris->bounds[1], tris->verts, tris->numVerts );

		modelSurface_t surf = {};
		surf.id = b;
		surf.shader = batch.mat;
		surf.geometry = tris;
		renderEntityArg->hModel->AddSurface( surf );
	}

	return true;
}

bool idFuncDestruct::ShardModelCallback( renderEntity_s* renderEntityArg, const renderView_t* renderView )
{
	if( renderEntityArg == NULL || renderEntityArg->entityNum < 0 || renderEntityArg->entityNum >= MAX_GENTITIES )
	{
		return false;
	}
	const idEntity* ent = gameLocal.entities[renderEntityArg->entityNum];
	if( ent == NULL || !ent->IsType( idFuncDestruct::Type ) )
	{
		return false;
	}
	return static_cast<const idFuncDestruct*>( ent )->UpdateShardRenderEntity( renderEntityArg, renderView );
}

void idFuncDestruct::PresentShards()
{
	if( lightShards.Num() <= 0 || IsHidden() )
	{
		FreeShardModelDef();
		return;
	}
	if( shardModelDefHandle != -1 && !shardVisualsChanged && !shardBoundsDirty )
	{
		return;
	}

	if( shardRenderModel == NULL )
	{
		shardRenderModel = renderModelManager->AllocModel();
		shardRenderModel->InitEmpty( DESTRUCT_SNAPSHOT_MODEL );
	}
	if( shardBoundsDirty || shardRenderBounds.IsCleared() )
	{
		UpdateShardRenderBounds();
	}

	shardRenderEntity.entityNum = entityNumber;
	shardRenderEntity.hModel = shardRenderModel;
	shardRenderEntity.callback = idFuncDestruct::ShardModelCallback;
	shardRenderEntity.noShadow = true;
	shardRenderEntity.noSelfShadow = true;
	shardRenderEntity.noDynamicInteractions = false;
	shardRenderEntity.entityFlags = RE_FLAG_DEBRIS_PIECE | RE_FLAG_NO_STATIC_SHADOW_CACHE;
	shardRenderEntity.origin = vec3_origin;
	shardRenderEntity.axis = mat3_identity;
	shardRenderEntity.bounds = shardRenderBounds;
	shardRenderEntity.shaderParms[SHADERPARM_RED] = renderEntity.shaderParms[SHADERPARM_RED];
	shardRenderEntity.shaderParms[SHADERPARM_GREEN] = renderEntity.shaderParms[SHADERPARM_GREEN];
	shardRenderEntity.shaderParms[SHADERPARM_BLUE] = renderEntity.shaderParms[SHADERPARM_BLUE];
	shardRenderEntity.shaderParms[SHADERPARM_ALPHA] = renderEntity.shaderParms[SHADERPARM_ALPHA];
	shardRenderEntity.timeGroup = GetTimeGroup();
	shardRenderEntity.maxVisDist = renderEntity.maxVisDist;
	shardRenderEntity.minVisPixels = renderEntity.minVisPixels;
	shardRenderEntity.forceUpdate = 1;

	if( shardModelDefHandle == -1 )
	{
		shardModelDefHandle = gameRenderWorld->AddEntityDef( &shardRenderEntity );
	}
	else
	{
		gameRenderWorld->UpdateEntityDef( shardModelDefHandle, &shardRenderEntity );
	}
	shardRenderEntity.forceUpdate = 0;
	shardVisualsChanged = true;
}

void idFuncDestruct::Present()
{
	if( !gameLocal.isNewFrame )
	{
		return;
	}

	BecomeInactive( TH_UPDATEVISUALS );

	if( pieceApertures.Num() > 0 &&
		( GetPhysics()->GetOrigin() != renderEntity.origin || !GetPhysics()->GetAxis().Compare( renderEntity.axis, 1.0e-5f ) ) )
	{
		SyncFluidApertureTransforms();
	}

	if( IsHidden() )
	{
		FreeModelDef();
		FreeShardModelDef();
		return;
	}

	const bool hasAttached = ( attachedMask[0] | attachedMask[1] ) != 0ull;
	if( hasAttached )
	{
		if( wallModelDirty )
		{
			RebuildWallRenderModel();
		}
		if( renderEntity.hModel != NULL )
		{
			renderEntity.origin = GetPhysics()->GetOrigin();
			renderEntity.axis = GetPhysics()->GetAxis();
			renderEntity.forceUpdate = wallDefNeedsUpdate ? 1 : 0;

			if( modelDefHandle == -1 )
			{
				modelDefHandle = gameRenderWorld->AddEntityDef( &renderEntity );
			}
			else
			{
				gameRenderWorld->UpdateEntityDef( modelDefHandle, &renderEntity );
			}
			renderEntity.forceUpdate = 0;
			wallDefNeedsUpdate = false;
		}
	}
	else
	{
		FreeModelDef();
		wallModelDirty = false;
		wallDefNeedsUpdate = false;
	}

	if( lightShards.Num() > 0 )
	{
		PresentShards();
	}
	else
	{
		FreeShardModelDef();
	}
}

void idFuncDestruct::Think()
{
	const int dtMs = gameLocal.time - gameLocal.previousTime;
	const bool useLightDebris = SJ_LightDebrisActive();

	// 1. Step and expire M4-B light shards
	bool anyShardMovingOrFading = false;
	for( int i = 0; i < lightShards.Num(); ++i )
	{
		sjDestructLightShard_t* shard = lightShards[i];
		const int ageMs = gameLocal.time - shard->droppedTimeMs;
		if( ageMs >= DESTRUCT_SHARD_LIFETIME_MS )
		{
			RemoveLightShard( i );
			--i;
			continue;
		}
		if( !shard->solidCleared && ageMs >= DESTRUCT_SHARD_SOLID_MS )
		{
			shard->solidCleared = true;
			shard->physicsObj.SetContents( 0 );
			shard->physicsObj.UnlinkClip();
		}

		if( dtMs > 0 )
		{
			if( useLightDebris )
			{
				SJ_CheckLightRigidSupport( &shard->physicsObj );
				SJ_StepLightRigidBody( this, &shard->physicsObj, dtMs, false );
			}
			else
			{
				struct scopedFallbackShardStepGuard_t
				{
					bool& flag;
					explicit scopedFallbackShardStepGuard_t( bool& f ) : flag( f ) { flag = true; }
					~scopedFallbackShardStepGuard_t() { flag = false; }
					scopedFallbackShardStepGuard_t( const scopedFallbackShardStepGuard_t& ) = delete;
					scopedFallbackShardStepGuard_t& operator=( const scopedFallbackShardStepGuard_t& ) = delete;
				} guard( steppingFallbackShards );
				shard->physicsObj.Evaluate( dtMs, gameLocal.time );
			}
		}

		if( !shard->physicsObj.IsAtRest() || ageMs >= DESTRUCT_SHARD_SOLID_MS )
		{
			anyShardMovingOrFading = true;
		}
	}

	if( lightShards.Num() == 0 )
	{
		FreeShardModelDef();
	}
	else if( anyShardMovingOrFading || shardBoundsDirty )
	{
		UpdateShardRenderBounds();
		shardVisualsChanged = true;
		BecomeActive( TH_UPDATEVISUALS );
	}

	// 2. Step parent physics (static / bound / dynamic_vessel)
	const idVec3 prevOrigin = GetPhysics()->GetOrigin();
	const idMat3 prevAxis = GetPhysics()->GetAxis();
	RunPhysics();
	if( GetPhysics()->GetOrigin() != prevOrigin || !GetPhysics()->GetAxis().Compare( prevAxis, 1.0e-5f ) )
	{
		SyncFluidApertureTransforms();
	}

	if( lightShards.Num() > 0 || ( dynamicVessel && !rigidPhysics.IsAtRest() ) )
	{
		BecomeActive( TH_THINK );
	}
	else
	{
		BecomeInactive( TH_THINK | TH_PHYSICS );
	}

	if( wallModelDirty )
	{
		RebuildWallRenderModel();
	}

	if( ( attachedMask[0] | attachedMask[1] ) == 0ull && lightShards.Num() == 0 )
	{
		FreeModelDef();
		FreeShardModelDef();
		BecomeInactive( TH_THINK | TH_PHYSICS | TH_UPDATEVISUALS );
		if( removeOnBreak )
		{
			PostEventMS( &EV_Remove, 0 );
		}
		return;
	}

	Present();
}

void idFuncDestruct::Save( idSaveGame* savefile ) const
{
	if( wallModelDirty )
	{
		const_cast<idFuncDestruct*>( this )->RebuildWallRenderModel();
	}

	savefile->WriteBool( usesOwnedCookedObj );
	if( usesOwnedCookedObj )
	{
		WriteDestructObject( savefile, localCookedObj );
	}
	const uint64_t savedSourceHash64 = ( activeObj != NULL ) ? activeObj->sourceHash64 : 0ull;
	WriteUint64( savefile, savedSourceHash64 );

	savefile->WriteBool( dynamicVessel );
	savefile->WriteBool( requireSupport );
	savefile->WriteBool( removeOnBreak );
	savefile->WriteInt( fluidElement );
	WriteUint64( savefile, uint64_t( sealedVolumeQ ) );
	WriteUint64( savefile, uint64_t( perPieceBaseQ ) );
	savefile->WriteInt( perPieceRemQ );
	WriteUint64( savefile, attachedMask[0] );
	WriteUint64( savefile, attachedMask[1] );
	savefile->WriteInt( structuralHealth );
	savefile->WriteInt( nextShardClipToken );

	savefile->WriteInt( pieceHealth.Num() );
	for( int i = 0; i < pieceHealth.Num(); ++i )
	{
		savefile->WriteInt( pieceHealth[i] );
	}

	savefile->WriteInt( pieceApertures.Num() );
	for( int i = 0; i < pieceApertures.Num(); ++i )
	{
		WriteU32( savefile, pieceApertures[i] );
	}

	savefile->WriteFloat( vesselMass );
	savefile->WriteVec3( vesselComLocal );
	savefile->WriteMat3( vesselInertiaLocal );
	savefile->WriteBounds( visualBounds );

	if( dynamicVessel )
	{
		savefile->WriteStaticObject( rigidPhysics );
	}
	else
	{
		savefile->WriteStaticObject( staticPhysics );
	}

	savefile->WriteInt( lightShards.Num() );
	for( int i = 0; i < lightShards.Num(); ++i )
	{
		const sjDestructLightShard_t* shard = lightShards[i];
		savefile->WriteInt( shard->pieceId );
		savefile->WriteInt( shard->droppedTimeMs );
		savefile->WriteBool( shard->solidCleared );
		savefile->WriteVec3( shard->comLocal );
		savefile->WriteInt( shard->clipId );
		savefile->WriteStaticObject( shard->physicsObj );
	}
}

void idFuncDestruct::Restore( idRestoreGame* savefile )
{
	ClearLightShards();
	FreeModelDef();
	FreeShardModelDef();
	if( shardRenderModel != NULL )
	{
		renderModelManager->FreeModel( shardRenderModel );
		shardRenderModel = NULL;
	}
	ownedRenderModel = NULL;
	renderEntity.hModel = NULL;
	shardRenderEntity = {};
	shardRenderBounds.Clear();
	lastShardRenderUpdate = -1;
	shardVisualsChanged = false;
	shardBoundsDirty = false;
	wallModelDirty = false;
	wallDefNeedsUpdate = false;
	steppingFallbackShards = false;
	lastImpulsePiece = -1;
	lastImpulsePoint = vec3_origin;
	lastImpulseTime = -1;
	activeObj = NULL;

	savefile->ReadBool( usesOwnedCookedObj );
	if( usesOwnedCookedObj )
	{
		ReadDestructObject( savefile, localCookedObj );
		activeObj = &localCookedObj;
	}

	uint64_t savedSourceHash64 = 0ull;
	if( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V6 )
	{
		ReadUint64( savefile, savedSourceHash64 );
	}

	if( !usesOwnedCookedObj )
	{
		const char* entName = spawnArgs.GetString( "name", "" );
		activeObj = SJ_FindCapturedDestructObject( entName, savedSourceHash64 );
		if( activeObj == NULL )
		{
			activeObj = Destruct_FindLoadedBprocObject( entName, savedSourceHash64 );
		}
		if( activeObj == NULL && savedSourceHash64 != 0ull )
		{
			const destructObject_t* fallbackObj = SJ_FindCapturedDestructObject( entName, 0ull );
			if( fallbackObj == NULL )
			{
				fallbackObj = Destruct_FindLoadedBprocObject( entName, 0ull );
			}
			if( fallbackObj != NULL && fallbackObj->sourceHash64 != 0ull && fallbackObj->sourceHash64 != savedSourceHash64 )
			{
				savefile->Error( "idFuncDestruct::Restore: '%s' sourceHash64 mismatch (saved 0x%llx != loaded 0x%llx)",
					GetName(), ( unsigned long long )savedSourceHash64, ( unsigned long long )fallbackObj->sourceHash64 );
			}
			activeObj = fallbackObj;
		}
	}
	else if( savedSourceHash64 != 0ull && activeObj != NULL && activeObj->sourceHash64 != 0ull && activeObj->sourceHash64 != savedSourceHash64 )
	{
		savefile->Error( "idFuncDestruct::Restore: '%s' owned sourceHash64 mismatch (saved 0x%llx != loaded 0x%llx)",
			GetName(), ( unsigned long long )savedSourceHash64, ( unsigned long long )activeObj->sourceHash64 );
	}

	const int pieceCount = GetPieceCount();

	savefile->ReadBool( dynamicVessel );
	savefile->ReadBool( requireSupport );
	savefile->ReadBool( removeOnBreak );
	savefile->ReadInt( fluidElement );
	if( savefile->GetBuildNumber() >= BUILD_NUMBER_SAVE_VERSION_SUNKJOLT_V5 )
	{
		uint64_t sq = 0ull, pb = 0ull;
		ReadUint64( savefile, sq );
		ReadUint64( savefile, pb );
		savefile->ReadInt( perPieceRemQ );
		sealedVolumeQ = int64_t( sq );
		perPieceBaseQ = int64_t( pb );
	}
	else
	{
		float oldSealed = 0.0f, oldPerPiece = 0.0f;
		savefile->ReadFloat( oldSealed );
		savefile->ReadFloat( oldPerPiece );
		sealedVolumeQ = ( oldSealed > 0.0f ) ? int64_t( std::llround( double( oldSealed ) ) ) : 0;
		perPieceBaseQ = ( oldPerPiece > 0.0f ) ? int64_t( std::llround( double( oldPerPiece ) ) ) : 0;
		perPieceRemQ = 0;
	}
	ReadUint64( savefile, attachedMask[0] );
	ReadUint64( savefile, attachedMask[1] );
	// NB-22: Mask restored attachedMask strictly to valid [0, pieceCount) bits (zeros out when activeObj == NULL).
	if( pieceCount <= 0 )
	{
		attachedMask[0] = 0ull;
		attachedMask[1] = 0ull;
	}
	else if( pieceCount < 64 )
	{
		attachedMask[0] &= ( ( 1ull << pieceCount ) - 1ull );
		attachedMask[1] = 0ull;
	}
	else if( pieceCount == 64 )
	{
		attachedMask[1] = 0ull;
	}
	else if( pieceCount < 128 )
	{
		attachedMask[1] &= ( ( 1ull << ( pieceCount - 64 ) ) - 1ull );
	}
	savefile->ReadInt( structuralHealth );
	savefile->ReadInt( nextShardClipToken );

	int count = 0;
	savefile->ReadInt( count );
	if( count < 0 || count > int( DSTR_MAX_PIECES ) )
	{
		savefile->Error( "idFuncDestruct::Restore: invalid pieceHealth count %d", count );
	}
	if( activeObj != NULL && count != pieceCount )
	{
		savefile->Error( "idFuncDestruct::Restore: pieceHealth count %d != pieceCount %d", count, pieceCount );
	}
	pieceHealth.SetNum( count );
	for( int i = 0; i < count; ++i )
	{
		savefile->ReadInt( pieceHealth[i] );
	}
	if( activeObj == NULL )
	{
		pieceHealth.Clear();
	}

	savefile->ReadInt( count );
	if( count < 0 || count > int( DSTR_MAX_PIECES ) )
	{
		savefile->Error( "idFuncDestruct::Restore: invalid pieceApertures count %d", count );
	}
	if( count != 0 && activeObj != NULL && count != pieceCount )
	{
		savefile->Error( "idFuncDestruct::Restore: pieceApertures count %d != pieceCount %d", count, pieceCount );
	}
	pieceApertures.SetNum( count );
	for( int i = 0; i < count; ++i )
	{
		ReadU32( savefile, pieceApertures[i] );
	}
	if( activeObj == NULL )
	{
		pieceApertures.Clear();
	}

	savefile->ReadFloat( vesselMass );
	savefile->ReadVec3( vesselComLocal );
	savefile->ReadMat3( vesselInertiaLocal );
	savefile->ReadBounds( visualBounds );

	if( dynamicVessel )
	{
		savefile->ReadStaticObject( rigidPhysics );
		RestorePhysics( &rigidPhysics );
	}
	else
	{
		savefile->ReadStaticObject( staticPhysics );
		RestorePhysics( &staticPhysics );
	}

	int numShards = 0;
	savefile->ReadInt( numShards );
	if( numShards < 0 || numShards > int( DSTR_MAX_PIECES ) )
	{
		savefile->Error( "idFuncDestruct::Restore: invalid shard count %d", numShards );
	}

	struct scopedRestoreShardGuard_t
	{
		bool& flag;
		explicit scopedRestoreShardGuard_t( bool& f ) : flag( f ) { flag = true; }
		~scopedRestoreShardGuard_t() { flag = false; }
		scopedRestoreShardGuard_t( const scopedRestoreShardGuard_t& ) = delete;
		scopedRestoreShardGuard_t& operator=( const scopedRestoreShardGuard_t& ) = delete;
	};

	for( int i = 0; i < numShards; ++i )
	{
		std::unique_ptr<sjDestructLightShard_t> shard( new( TAG_PARTICLE ) sjDestructLightShard_t );
		savefile->ReadInt( shard->pieceId );
		savefile->ReadInt( shard->droppedTimeMs );
		savefile->ReadBool( shard->solidCleared );
		savefile->ReadVec3( shard->comLocal );
		savefile->ReadInt( shard->clipId );
		if( shard->clipId < 10000 )
		{
			shard->clipId = 10000 + ( nextShardClipToken++ & 0x3FFFFFFF );
		}
		else
		{
			nextShardClipToken = Max( nextShardClipToken, ( shard->clipId - 10000 ) + 1 );
		}

		shard->physicsObj.SetSelf( this );
		{
			scopedRestoreShardGuard_t guard( restoringLightShard );
			savefile->ReadStaticObject( shard->physicsObj );
		}
		shard->physicsObj.SetSelf( this );
		shard->clipModel = shard->physicsObj.GetClipModel();
		if( shard->clipModel != NULL )
		{
			shard->clipModel->SetId( shard->clipId );
		}
		// NB-22: Validate restored shard pieceId against [0, pieceCount) before keeping shard.
		if( activeObj == NULL || shard->pieceId < 0 || shard->pieceId >= pieceCount )
		{
			SJ_ReleaseLightRigidBody( &shard->physicsObj );
			continue;
		}
		if( shard->solidCleared || SJ_LightDebrisActive() )
		{
			shard->solidCleared = true;
			shard->physicsObj.SetContents( 0 );
			shard->physicsObj.UnlinkClip();
		}
		lightShards.Append( shard.release() );
	}

	if( activeObj == NULL )
	{
		gameLocal.Warning( "idFuncDestruct::Restore: '%s' missing cooked object; disabling entity cleanly", GetName() );
		fl.takedamage = false;
		if( dynamicVessel )
		{
			rigidPhysics.SetContents( 0 );
			rigidPhysics.PutToRest();
		}
		else
		{
			staticPhysics.SetContents( 0 );
		}
		BecomeInactive( TH_THINK | TH_PHYSICS | TH_UPDATEVISUALS );
		return;
	}

	CacheRangeMaterials();
	ActivateForShardsOrRestore();
}

void idFuncDestruct::ActivateForShardsOrRestore()
{
	FreeModelDef();
	FreeShardModelDef();

	const bool hasAttached = ( attachedMask[0] | attachedMask[1] ) != 0ull;
	wallModelDirty = hasAttached;
	RebuildWallRenderModel();

	if( lightShards.Num() > 0 )
	{
		UpdateShardRenderBounds();
		shardVisualsChanged = true;
	}

	UpdateVisuals();
	Present();

	if( lightShards.Num() > 0 || ( dynamicVessel && !rigidPhysics.IsAtRest() ) )
	{
		BecomeActive( TH_THINK );
	}
	else
	{
		BecomeInactive( TH_THINK | TH_PHYSICS );
	}

	if( removeOnBreak && !hasAttached && lightShards.Num() == 0 )
	{
		PostEventMS( &EV_Remove, 0 );
	}
}
