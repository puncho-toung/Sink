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

#ifndef __DESTRUCT_COOKER_H__
#define __DESTRUCT_COOKER_H__

/*
===============================================================================

	SJ4-A Pure-CPU Breakable Containment (func_destruct) Fracture Cooker &
	UBC1 'BPRC' v2 Optional 'DSTR' Section Codec
	- Pure CPU: zero RenderWorld_local / NVRHI / d3xp dependencies.
	- Links cleanly into BOTH RBDoom3BFG and standalone rbdmap.

===============================================================================
*/

#include <cstddef>
#include <cstdint>
#include <vector>

#include "../idlib/containers/BinaryContainerFormat.h"

class idMapEntity;
class idMapFile;

inline constexpr uint32_t DSTR_SECTION_VERSION    = 1u;
inline constexpr uint32_t DSTR_MAX_PIECES         = 128u;
inline constexpr uint32_t DSTR_MAX_HULL_VERTS     = 32u;
inline constexpr uint32_t DSTR_MAX_HULL_PLANES    = 12u;
inline constexpr uint32_t DSTR_MAX_HULL_EDGES     = 32u;
inline constexpr uint16_t DSTR_NEIGHBOUR_EXTERIOR = 0xFFFFu;

inline constexpr uint16_t DSTR_BREAK_ALL       = 0u;
inline constexpr uint16_t DSTR_BREAK_SUPPORTED = 1u;

inline constexpr uint16_t DSTR_PIECE_FLAG_FIXED         = ( 1u << 0 );
inline constexpr uint16_t DSTR_PIECE_FLAG_LIGHT_DEBRIS  = ( 1u << 1 );
inline constexpr uint16_t DSTR_PIECE_FLAG_EXPLICIT_MASS = ( 1u << 2 );
inline constexpr uint16_t DSTR_PIECE_FLAG_FLUID_SEAL    = ( 1u << 3 );

struct destructRange_t
{
	idStr		materialName;
	uint16_t	ownerPiece     = 0;
	uint16_t	neighbourPiece = DSTR_NEIGHBOUR_EXTERIOR;
	uint32_t	firstVert      = 0;
	uint32_t	numVerts       = 0;
	uint32_t	firstIndex     = 0;
	uint32_t	numIndexes     = 0;
	idPlane		plane          = idPlane( 0.0f, 0.0f, 1.0f, 0.0f );
	float		area           = 0.0f;
};

struct destructHullFace_t
{
	idPlane		plane          = idPlane( 0.0f, 0.0f, 1.0f, 0.0f );
	uint32_t	firstRingVert  = 0; // Index into destructObject_t::hullFaceVerts (CCW outward)
	uint32_t	numRingVerts   = 0;
};

struct destructPiece_t
{
	uint16_t	id               = 0;
	uint16_t	flags            = 0;
	int32_t		structuralHealth = 40;
	int32_t		chunkHealth      = 40;
	float		volumeU3         = 0.0f;
	float		massLb           = 1.0f;
	idVec3		comLocal         = vec3_origin; // Entity-local centroid/COM in Doom units
	idMat3		inertiaLocal     = mat3_identity; // About comLocal, in lb * u^2
	idBounds	boundsLocal;
	uint32_t	firstHullVert    = 0;
	uint32_t	numHullVerts     = 0;
	uint32_t	firstHullFace    = 0;
	uint32_t	numHullFaces     = 0;
	uint32_t	firstRange       = 0;
	uint32_t	numRanges        = 0;
	uint64_t	adjMask[2]       = { 0ull, 0ull };
};

struct destructObject_t
{
	idStr						name;
	int32_t						mapEntityOrdinal = -1;
	uint64_t					sourceHash64     = 0ull;
	idVec3						entityOrigin     = vec3_origin;
	uint16_t					pieceCount       = 0;
	uint16_t					breakMode        = DSTR_BREAK_ALL;
	uint32_t					fractureSeed     = 1u;
	int32_t						health           = 40;
	int32_t						minDamage        = 10;     // DQ5 default 10
	int32_t						chunkHealth      = 40;
	float						chunkDecay       = 0.0f;   // HP/sec lost after release
	float						lightVolumeU3    = 512.0f; // DQ6 default 512 u^3
	float						frictionStatic   = -1.0f;
	float						frictionKinetic  = -1.0f;
	idStr						cutMaterial;
	idStr						physicsMaterial;
	uint64_t					fixedMask[2]     = { 0ull, 0ull };
	idBounds					localBounds;

	idList<destructPiece_t>		pieces;
	idList<destructRange_t>		ranges;
	idList<idVec3>				hullVerts;     // Entity-local Doom units
	idList<destructHullFace_t>	hullFaces;     // Outward CCW faces per piece
	idList<uint16_t>			hullFaceVerts; // Local piece hull-vert indices [0..numHullVerts-1]
	idList<idDrawVert>			verts;         // Entity-local visual vertices with tangents
	idList<triIndex_t>			indexes;       // Visual triangle indices into verts
};

// Computes deterministic 64-bit hash over mapEnt's destruct epairs + brush planes.
uint64_t Destruct_ComputeEntitySourceHash( const idMapEntity* mapEnt );

// Cooks a single func_destruct map entity (Voronoi decomposition of 1+ brushes, or authored pNNN_* / multi-brush cells).
// Optional worldAnchorBounds provides worldspawn/static brush bounds to auto-detect fixed border anchor pieces in "supported" mode.
bool Destruct_CookMapEntity(
	const idMapEntity* mapEnt,
	int mapEntityOrdinal,
	const idList<idBounds>* worldAnchorBounds,
	destructObject_t& outObj,
	idStr& outError );

// Cooks a solid box or 5-wall open/6-wall sealed hollow box vessel from spawnArgs + localBounds (wallThickness <= 0 => solid block).
bool Destruct_CookBoxOrVessel(
	const idDict& spawnArgs,
	const idBounds& localBounds,
	float wallThickness,
	bool openTop,
	destructObject_t& outObj,
	idStr& outError );

// Cooks all func_destruct entities in mapFile that contain brush primitives.
void Destruct_CookMap( const idMapFile* mapFile, idList<destructObject_t>& outObjects );

// Serializes/deserializes the optional UBC1 'BPRC' v2 'DSTR' section payload.
bool Destruct_SerializeDstrSection( const idList<destructObject_t>& objects, std::vector<uint8_t>& outBytes );
bool Destruct_DeserializeDstrSection( const uint8_t* data, size_t size, idList<destructObject_t>& outObjects, idStr& outError );

// Map-load cache of prebaked 'DSTR' objects read from the active map's 'BPRC' v2 container.
void Destruct_ClearLoadedBprocObjects();
void Destruct_SetLoadedBprocObjects( idList<destructObject_t>&& objects );
const destructObject_t* Destruct_FindLoadedBprocObject( const char* entityName, uint64_t expectedSourceHash64 = 0ull );

#endif /* !__DESTRUCT_COOKER_H__ */
