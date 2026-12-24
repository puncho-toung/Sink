/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015-2023 Robert Beckebans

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

#ifndef __MAPFILE_H__
#define __MAPFILE_H__
#include "gltfProperties.h"
#include "MapTerrain.h"	//puncho - Phase 2C 2C-2 (WP2.3): the terrain fold seam
#include "MapShare.h"	// WP-SL2: sharelocked prefabs (func_sharechunk / info_shareplace)

/*
===============================================================================

	Reads or writes the contents of .map files into a standard internal
	format, which can then be moved into private formats for collision
	detection, map processing, or editor use.

	No validation (duplicate planes, null area brushes, etc) is performed.
	There are no limits to the number of any of the elements in maps.
	The order of entities, brushes, and sides is maintained.

===============================================================================
*/

const int OLD_MAP_VERSION					= 1;
// RB: added new map format
const int DOOM3_MAP_VERSION					= 2;
const int CURRENT_MAP_VERSION				= 3;
// RB end
const int DEFAULT_CURVE_SUBDIVISION			= 4;
const float DEFAULT_CURVE_MAX_ERROR			= 4.0f;
const float DEFAULT_CURVE_MAX_ERROR_CD		= 24.0f;
const float DEFAULT_CURVE_MAX_LENGTH		= -1.0f;
const float DEFAULT_CURVE_MAX_LENGTH_CD		= -1.0f;


class idMapPrimitive
{
public:
	// RB: new mesh primitive to work with Blender Ngons
	enum { TYPE_INVALID = -1, TYPE_BRUSH, TYPE_PATCH, TYPE_MESH };
	// RB end

	idDict					epairs;

	idMapPrimitive()
	{
		type = TYPE_INVALID;
	}
	virtual					~idMapPrimitive() { }
	int						GetType() const
	{
		return type;
	}
	//puncho start - Phase 2C H3: where the map file held the primitive, in the editor's numbering (sinkbroom's
	// "// entity N" / "// brush M": the entity's place in the file, the primitive's in its entity, brushes and patches
	// counted together, from 0); -1 = not from the map file (a brush the terrain fold made). It stays with the primitive
	// when the loader moves a func_group's primitives into worldspawn.
	int						GetFileEntity() const
	{
		return fileEntity;
	}
	int						GetFilePrimitive() const
	{
		return filePrimitive;
	}
	void					SetFileNumbers( int entity, int primitive )
	{
		fileEntity = entity;
		filePrimitive = primitive;
	}
	//puncho end
	// WP-SL2: provenance for brushes expanded from an info_shareplace (-1 for ordinary primitives)
	int						GetShareRecord() const
	{
		return shareRecord;
	}
	int						GetShareSource() const
	{
		return shareSource;
	}
	void					SetShareProvenance( int rec, int src )
	{
		shareRecord = rec;
		shareSource = src;
	}

protected:
	int						type;
	int						fileEntity = -1;	//puncho - Phase 2C H3
	int						filePrimitive = -1;	//puncho - Phase 2C H3
	int						shareRecord = -1;	// WP-SL2
	int						shareSource = -1;	// WP-SL2
};


class idMapBrushSide
{
	friend class idMapBrush;

public:
	idMapBrushSide();
	~idMapBrushSide();	//puncho - Phase 2C P2.4: frees the double points
	//puncho start - Phase 2C P2.4: a side owns its double points, and nothing copies a side
	idMapBrushSide( const idMapBrushSide& ) = delete;
	idMapBrushSide& 		operator=( const idMapBrushSide& ) = delete;
	//puncho end

	const char* 			GetMaterial() const
	{
		return material;
	}
	void					SetMaterial( const char* p )
	{
		material = p;
	}
	const idPlane& 			GetPlane() const
	{
		return plane;
	}
	void					SetPlane( const idPlane& p )
	{
		plane = p;
	}
	void					SetTextureMatrix( const idVec3 mat[2] )
	{
		texMat[0] = mat[0];
		texMat[1] = mat[1];
	}
	void					GetTextureMatrix( idVec3& mat1, idVec3& mat2 )
	{
		mat1 = texMat[0];
		mat2 = texMat[1];
	}
	void					GetTextureVectors( idVec4 v[2] ) const;

	// RB: support Valve 220 projection by TrenchBroom
	enum ProjectionType
	{
		PROJECTION_BP		= 0,
		PROJECTION_VALVE220	= 1
	};

	ProjectionType			GetProjectionType() const
	{
		return projection;
	}

	const idVec2i&			GetTextureSize() const
	{
		return texSize;
	}

	void					ConvertToValve220Format( const idMat4& entityTransform, idStrList& textureCollections );
	// RB end

	//puncho start - Phase 2C P2.1: the entity origin the parser subtracted from planepts before making the plane
	// (planepts keep the map's coordinates)
	const idVec3&			GetOrigin() const
	{
		return origin;
	}
	//puncho end

	//puncho start - Phase 2C P2.4: the map points as the map's text has them
	// keeps the side's map points in double, as the text has them, when one of them is not planepts' value (planepts
	// are set first: the points as idLexer::ParseFloat reads them)
	void					SetPlanePointsDouble( const double points[3][3] );
	// forgets the double points: whoever changes planepts calls this (planepts then are the side's points)
	void					ClearPlanePointsDouble();
	// true when the side keeps its map points in double (float does not hold one of them)
	bool					HasPlanePointsDouble() const;
	// the map points in double: the kept points when textPrecision is set and the side has them, else planepts widened
	void					GetPlanePoints( double points[3][3], const bool textPrecision ) const;
	//puncho end

	//puncho start - Phase 2C 2C-2 (WP2.2): the side set-up of idMapBrush::ParseValve220, which the parser and the terrain fold
	// (idMapTerrain) both call, so a folded brush equals the parse of its own Valve 220 text bit for bit (TC7). points: the
	// three points as read (float), pointsDouble: the same as the text rounds to double (P2.4); origin: the entity origin the
	// parser subtracts before making the plane; material: the full name, "textures/" included; the texture rotate is read
	// and ignored by the parser, so it is no argument
	void					SetValve220( const idVec3 points[3], const double pointsDouble[3][3], const idVec3& origin, const char* material,
										 const float valve[2][4], const float scale[2] );
	//puncho end

protected:
	idStr					material;
	idPlane					plane;
	idVec3					texMat[2];
	idVec3					origin;

public:
	// RB
	idVec3					planepts[ 3 ]; // for writing back original planepts
	ProjectionType			projection;
	idVec4					texValve[ 2 ]; // alternative texture coordinate mapping
	idVec2					texScale;
	idVec2i					texSize;

	//puncho start - Phase 2C P2.4
private:
	// the Valve 220 map points as their text rounds to double when one of them is not planepts' value, else NULL (72
	// bytes of their own; the pointer takes the side from 184 to 192 bytes, which Mem_Alloc's 16-byte rounding allocated
	// already)
	double					( *planeptsDouble )[3];
	//puncho end
};

ID_INLINE idMapBrushSide::idMapBrushSide()
{
	plane.Zero();
	texMat[0].Zero();
	texMat[1].Zero();
	origin.Zero();

	projection = PROJECTION_BP;
	texValve[0].Zero();
	texValve[1].Zero();
	texScale[0] = 1.0f;
	texScale[1] = 1.0f;
	texSize[0] = 32;
	texSize[1] = 32;
	planeptsDouble = NULL;	//puncho - Phase 2C P2.4
}

//puncho start - Phase 2C P2.4
ID_INLINE idMapBrushSide::~idMapBrushSide()
{
	Mem_Free( planeptsDouble );
}

ID_INLINE void idMapBrushSide::ClearPlanePointsDouble()
{
	Mem_Free( planeptsDouble );
	planeptsDouble = NULL;
}

ID_INLINE bool idMapBrushSide::HasPlanePointsDouble() const
{
	return planeptsDouble != NULL;
}

ID_INLINE void idMapBrushSide::GetPlanePoints( double points[3][3], const bool textPrecision ) const
{
	for( int k = 0; k < 3; k++ )
	{
		for( int j = 0; j < 3; j++ )
		{
			points[k][j] = ( textPrecision && planeptsDouble != NULL ) ? planeptsDouble[k][j] : ( double )planepts[k][j];
		}
	}
}
//puncho end


class idMapBrush : public idMapPrimitive
{
public:
	idMapBrush()
	{
		type = TYPE_BRUSH;
		sides.Resize( 8, 4 );
	}
	~idMapBrush()
	{
		sides.DeleteContents( true );
	}
	static idMapBrush* 		Parse( idLexer& src, const idVec3& origin, bool newFormat = true, int version = CURRENT_MAP_VERSION );
	static idMapBrush* 		ParseQ3( idLexer& src, const idVec3& origin );
	static idMapBrush* 		ParseValve220( idLexer& src, const idVec3& origin ); // RB
	bool					Write( idFile* fp, int primitiveNum, const idVec3& origin ) const;
	bool					WriteValve220( idFile* fp, int primitiveNum, const idVec3& origin ) const; // RB
	bool					WriteValve220Precise( idFile* fp, int primitiveNum ) const; // WP-SL2: 17-digit double points for mapShareExpand

	// returns an origin brush with the size of (2, 2, 2) by default
	// so we can center the brush on a grid size of 1 in TrenchBroom
	static idMapBrush*		MakeOriginBrush( const idVec3& origin, const idVec3& scale = vec3_one );

	void					SetPlanePointsFromWindings( const idVec3& origin, int entityNum, int primitiveNum );

	int						GetNumSides() const
	{
		return sides.Num();
	}
	int						AddSide( idMapBrushSide* side )
	{
		return sides.Append( side );
	}
	idMapBrushSide* 		GetSide( int i ) const
	{
		return sides[i];
	}
	unsigned int			GetGeometryCRC() const;

	bool					IsOriginBrush() const;

protected:
	int						numSides;
	idList<idMapBrushSide*, TAG_IDLIB_LIST_MAP> sides;
};


class idMapPatch : public idMapPrimitive, public idSurface_Patch
{
public:
	idMapPatch();
	idMapPatch( int maxPatchWidth, int maxPatchHeight );
	~idMapPatch() { }
	static idMapPatch* 		Parse( idLexer& src, const idVec3& origin, bool patchDef3, int version );
	bool					Write( idFile* fp, int primitiveNum, const idVec3& origin ) const;
	const char* 			GetMaterial() const
	{
		return material;
	}
	void					SetMaterial( const char* p )
	{
		material = p;
	}
	int						GetHorzSubdivisions() const
	{
		return horzSubdivisions;
	}
	int						GetVertSubdivisions() const
	{
		return vertSubdivisions;
	}
	bool					GetExplicitlySubdivided() const
	{
		return explicitSubdivisions;
	}
	void					SetHorzSubdivisions( int n )
	{
		horzSubdivisions = n;
	}
	void					SetVertSubdivisions( int n )
	{
		vertSubdivisions = n;
	}
	void					SetExplicitlySubdivided( bool b )
	{
		explicitSubdivisions = b;
	}
	unsigned int			GetGeometryCRC() const;

protected:
	idStr					material;
	int						horzSubdivisions;
	int						vertSubdivisions;
	bool					explicitSubdivisions;
};

ID_INLINE idMapPatch::idMapPatch()
{
	type = TYPE_PATCH;
	horzSubdivisions = vertSubdivisions = 0;
	explicitSubdivisions = false;
	width = height = 0;
	maxWidth = maxHeight = 0;
	expanded = false;
}

ID_INLINE idMapPatch::idMapPatch( int maxPatchWidth, int maxPatchHeight )
{
	type = TYPE_PATCH;
	horzSubdivisions = vertSubdivisions = 0;
	explicitSubdivisions = false;
	width = height = 0;
	maxWidth = maxPatchWidth;
	maxHeight = maxPatchHeight;
	verts.SetNum( maxWidth * maxHeight );
	expanded = false;
}


// RB begin
class MapPolygon
{
	friend class MapPolygonMesh;

public:
	MapPolygon();
	MapPolygon( int numIndexes );
	~MapPolygon() { }

	const char* 			GetMaterial() const
	{
		return material;
	}

	void					SetMaterial( const char* p )
	{
		material = p;
	}

	void					AddIndex( int index )
	{
		indexes.Append( index );
	}

	void					SetIndexes( const idTempArray<int>& _indexes )
	{
		indexes.Resize( _indexes.Num() );

		for( unsigned int i = 0; i < _indexes.Num(); i++ )
		{
			indexes[i] = _indexes[i];
		}
	}

	const idList<int>&		GetIndexes() const
	{
		return indexes;
	}


protected:
	idStr					material;
	idList<int>				indexes;		// [3..n] references to vertices for each face
};

ID_INLINE MapPolygon::MapPolygon()
{
}

ID_INLINE MapPolygon::MapPolygon( int numIndexes )
{
	//indexes.AssureSize( 3 );
}


class MapPolygonMesh : public idMapPrimitive
{
public:
	MapPolygonMesh();
	~MapPolygonMesh()
	{
		//verts.DeleteContents();
		//polygons.DeleteContents( true );
	}

	void					ConvertFromBrush( const idMapBrush* brush, int entityNum, int primitiveNum );
	void					ConvertFromPatch( const idMapPatch* patch, int entityNum, int primitiveNum );
	static MapPolygonMesh*	ConvertFromMeshGltf( const gltfMesh_Primitive* prim, gltfData* _data, const idMat4& transform );
	static MapPolygonMesh*	Parse( idLexer& src, const idVec3& origin, float version = CURRENT_MAP_VERSION );
	bool					Write( idFile* fp, int primitiveNum, const idVec3& origin ) const;

	static MapPolygonMesh*	ParseJSON( idLexer& src );
	bool					WriteJSON( idFile* fp, int primitiveNum, const idVec3& origin ) const;



	int						GetNumVertices() const
	{
		return verts.Num();
	}

	int						AddVertex( const idDrawVert& v )
	{
		return verts.Append( v );
	}

	int						AddVertices( const idList<idDrawVert>& v )
	{
		return verts.Append( v );
	}

	int						GetNumPolygons() const
	{
		return polygons.Num();
	}

	//int						AddPolygon( MapPolygon* face )
	//{
	//	return polygons.Append( face );
	//}

	const MapPolygon& 			GetFace( int i ) const
	{
		return polygons[i];
	}

	unsigned int			GetGeometryCRC() const;

	const idList<idDrawVert>&	GetDrawVerts() const
	{
		return verts;
	}

	bool					IsOpaque() const
	{
		return opaque;
	}

	bool					IsAreaportal() const;

	void					GetBounds( idBounds& bounds ) const;

private:
	void					SetContents();

	int						originalType;

protected:

	idList<idDrawVert>		verts;			// vertices can be shared between polygons
	idList<MapPolygon>		polygons;

	// derived data after parsing

	// material surface flags
	int						contents;
	bool					opaque;
};
// RB end




class idMapEntity
{
	friend class			idMapFile;
	friend class			idMapTerrain;	//puncho - Phase 2C 2C-2: sizes worldspawn's primitive list once for the folded brushes

public:
	typedef idList<idMapEntity*, TAG_IDLIB_LIST_MAP>  EntityList;
	typedef idList<idMapEntity*, TAG_IDLIB_LIST_MAP>& EntityListRef;
	typedef idList<idMapEntity*, TAG_IDLIB_LIST_MAP>* EntityListPtr;

	idDict					epairs;
	idVec3					originOffset{ vec3_origin };

public:
	idMapEntity()
	{
		epairs.SetHashSize( 64 );
	}
	~idMapEntity()
	{
		primitives.DeleteContents( true );
	}
	// HVG check gltf scene for entities
	static int				GetEntities( gltfData* data, EntityListRef entities, int scene = 0 );
	static idMapEntity* 	Parse( idLexer& src, bool worldSpawn = false, int version = CURRENT_MAP_VERSION );
	bool					Write( idFile* fp, int entityNum, bool valve220 ) const;

	// HVG NOTE: this is not compatible with gltf (extra) json!
	// RB begin
	static idMapEntity* 	ParseJSON( idLexer& src );
	bool					WriteJSON( idFile* fp, int entityNum, int numEntities ) const;
	// RB end
	int						GetNumPrimitives() const
	{
		return primitives.Num();
	}
	idMapPrimitive* 		GetPrimitive( int i ) const
	{
		return primitives[i];
	}
	void					AddPrimitive( idMapPrimitive* p )
	{
		primitives.Append( p );
	}
	unsigned int			GetGeometryCRC() const;
	unsigned int			GetEmissivePanelCRC() const;
	void					RemovePrimitiveData();
	//puncho start - Phase 2C H3: the entity's place in the map file (sinkbroom's "// entity N"); -1 = not from the map
	// file (an entity a layer patch appended). Entities a worldspawn removeEntities key removes shift the loader's index,
	// not this.
	int						GetFileNumber() const
	{
		return fileNumber;
	}
	//puncho end
	void					MovePrimitivesTo( idMapEntity* dest );

protected:
	void					CalculateBrushOrigin();

	idList<idMapPrimitive*, TAG_IDLIB_LIST_MAP>	primitives;
	int						fileNumber = -1;	//puncho - Phase 2C H3
};


//puncho start - P1-m3: what one map patch entity did to the merged map, mechanism only; policy over the records, such
// as the use_aas advice of idGameLocal::SpawnMapEntities, is the caller's
enum mapPatchResult_t
{
	MAP_PATCH_MERGED,		// set keys on the map entity of its name
	MAP_PATCH_APPENDED,		// a new entity: none of its name, or it has none
	MAP_PATCH_SKIPPED		// a worldspawn patch, which a patch cannot address
};

struct mapPatchEntity_t
{
	int						entity;		// the merged map's entity index, -1 when skipped
	int						layer;		// the patch's layer rank, -1 for an os path
	idStr					file;		// the patch file
	int						line;		// the line the patch entity starts on
	mapPatchResult_t		result;
};
//puncho end

class idMapFile
{
public:
	idMapFile();
	~idMapFile();	//puncho - Phase 2C 2C-2: frees the terrain fold too

	// filename does not require an extension
	// normally this will use a .reg file instead of a .map file if it exists,
	// which is what the game and dmap want, but the editor will want to always
	// load a .map file
	//puncho - MP-A5 (K41): unless ignoreExtraEnts, each layer's <map>_extra_ents.map (or .json) merges in, from the layer
	// that serves the map up; patchLayerLimit stops below that rank (-1 for every layer), which K41a's writers diff
	// against; layerEntitiesCRCs fills GetLayerEntitiesCRC, which only multiplayer's content check reads
	bool					Parse( const char* filename, bool ignoreRegion = false, bool osPath = false, bool ignoreExtraEnts = false, int patchLayerLimit = -1, bool layerEntitiesCRCs = false );
	bool					Write( const char* fileName, const char* ext, bool fromBasePath = true );

	// RB begin
	bool					WriteJSON( const char* fileName, const char* ext, bool fromBasePath = true );
	bool					WriteDiff( const idMapFile* other, const char* fileName, const char* ext, bool fromBasePath = true );
	bool					ConvertToPolygonMeshFormat();
	bool					ConvertToValve220Format( bool recalcPlanePoints );

	void					ClassifyEntitiesForTrenchBroom( idDict& classTypeOverview );

	// converts Wad texture names to valid Doom 3 materials and gives every entity a unique name
	bool					ConvertQuakeToDoom();
	void					FixDuplicatedNamesInGroupInstances();
	// RB end

	// get the number of entities in the map
	int						GetNumEntities() const
	{
		return entities.Num();
	}
	// get the specified entity
	idMapEntity* 			GetEntity( int i ) const
	{
		return entities[i];
	}
	// get the name without file extension
	const char* 			GetName() const
	{
		return name;
	}
	// get the file time
	ID_TIME_T					GetFileTime() const
	{
		return fileTime;
	}
	// get CRC for the map geometry
	// texture coordinates and entity key/value pairs are not taken into account
	unsigned int			GetGeometryCRC() const
	{
		return geometryCRC;
	}
	unsigned int			GetEntityCRC( int ordinal ) const;
	unsigned int			GetEntitiesCRC() const;	//puncho - content check (P1-A3a, K37): CRC of every entity's key/values, '\r' dropped
	//puncho - content check (P1-A3b, K38): one layer's part of the merged entities, the GetEntitiesCRC of the map file the
	// layer serves and of the layer's _extra_ents.map, each as parsed before the merge; 0 when Parse merged no patches
	unsigned int			GetLayerEntitiesCRC( int layer ) const;
	// returns true if the file on disk changed
	bool					NeedsReload();

	int						AddEntity( idMapEntity* mapentity );
	idMapEntity* 			FindEntity( const char* name ) const;
	idMapEntity*			FindEntityAtOrigin( const idVec3& org ) const; // RB
	void					RemoveEntity( idMapEntity* mapEnt );
	void					RemoveEntities( const char* classname );
	void					RemoveAllEntities();
	void					RemovePrimitiveData();
	bool					HasPrimitiveData()
	{
		return hasPrimitiveData;
	}

	bool					IsGLTF() const
	{
		return gltfFormat;
	}

	static void				AddMaterialToCollection( const char* material, idStrList& textureCollections );
	static void				WadTextureToMaterial( const char* material, idStr& matName );

	//puncho start - MP-A5 (K41a, K41b)
	// the in-engine writers of the level map: with one layer the map is written whole (a glTF map as a patch); with
	// layers, while a patch is in play the edits go into the write target's <map>_extra_ents.map as a diff against the
	// map merged through the layers below it, and otherwise the map, or a new map name, is written whole
	bool					WriteLevelEdits( const char* fileName );
	// a whole-map write bakes no patch in: it is refused while any layer other than exceptLayer holds a patch for
	// mapName, naming the layers
	static bool				RefuseWholeMapWrite( const char* mapName, int exceptLayer = -1 );
	// the last merge's log: each patch entity appended or skipped, with file:line (P1-m3: a member, no longer global)
	const idStrList&		GetPatchLog() const
	{
		return patchLog;
	}
	// the last merge's records, one per patch entity in merge order (P1-m3)
	const idList<mapPatchEntity_t>&	GetPatchEntities() const
	{
		return patchEntities;
	}
	//puncho end
	// TRACK J ( WP-J22 ): the last Parse's relight patch, <map>_relight.map, merged when g_relight is 1 from the layer that serves the
	// map, before every layer's _extra_ents.map, merge-only: the entities it merged, and those whose name the map lacks ( skipped,
	// warned, never appended ); merged is -1 when no relight patch was read
	int						GetRelightMerged() const
	{
		return relightMerged;
	}
	int						GetRelightSkipped() const
	{
		return relightSkipped;
	}
	// whether mapLayer holds mapName's relight patch
	static bool				RelightPatchExists( const char* mapName, int mapLayer );
	// the next Parse's relight: -1 ( the default ) as g_relight says, 0 never, 1 whenever the serving layer holds a patch. The
	// converter parses with 0; a level writer's diff base with the state its edited map was parsed in
	void					SetRelightMode( int mode )
	{
		relightMode = mode;
	}
	// TRACK J end

	//puncho start - Phase 2C 2C-2 (WP2.3, TC7): the terrain fold seam. A compiler calls SetFoldTerrain( true ) before Parse: the
	// end of Parse then folds every func_terrain into worldspawn brushes (idMapTerrain), refused or not; the caller asks
	// GetTerrain()->IsRefused() and reports. settings may be NULL (no material test, no self-test, workers by core count). The
	// game never folds; its collision fallback parses a private copy with the fold. A map without func_terrain is untouched
	void					SetFoldTerrain( bool fold, const terrainFoldSettings_t* settings = NULL );
	// the fold of the last Parse; NULL unless SetFoldTerrain was set and the map has a func_terrain
	const idMapTerrain*		GetTerrain() const
	{
		return terrain;
	}
	// the func_terrain entities the last Parse read (counted at the geometry CRC, before any merge; folded or not)
	int						GetNumTerrainEntities() const
	{
		return numTerrainEntities;
	}
	// TC7's provenance accessors (the fold's tiles in entity order; worldspawn primitive numbers)
	int						GetNumTerrainTiles() const;
	const exact::terrain::Tile* GetTerrainTile( int i ) const;
	int						GetFirstTerrainPrimitive() const;
	const terrainProvenance_t* GetTerrainProvenance( int worldPrimitive ) const;
	bool					GetTerrainSideRole( int worldPrimitive, int side, int& role, int& flags ) const;
	//puncho end

	// WP-SL2: sharelocked prefabs (func_sharechunk / info_shareplace)
	void					SetExpandShare( bool expand );
	bool					GetExpandShare() const;
	int						GetNumShareChunks() const;
	const idMapShareChunk&	GetShareChunk( int i ) const;
	int						FindShareChunk( const char* name ) const;
	int						GetNumSharePlaces() const;
	const idMapSharePlace&	GetSharePlace( int i ) const;
	bool					HasShareErrors() const;
	const idStrList&		GetShareErrors() const;
	int						GetShareVersion() const;
	int						FindSharePlaceByFileNumber( int fileNum ) const;
	int						FindShareChunkByFileNumber( int fileNum ) const;
	int						GetFileEntityCount() const;

protected:
	int						version;
	ID_TIME_T					fileTime;
	unsigned int			geometryCRC;
	idMapEntity::EntityList	entities;
	idStr					name;
	bool					hasPrimitiveData;
	bool					valve220Format;	// RB: for TrenchBroom support
	bool					gltfFormat;
	//puncho start - MP-A5 (K41, K41b)
	idStr					sourceName;			// the file Parse loaded, with its extension
	int						readLayer;			// a patch reads this layer's own copy; -1 reads the served copy
	idList<int>				entityLines;		// a patch's entity start lines, for the merge log
	idStrList				patchLog;			// P1-m3: the last merge's log, GetPatchLog
	idList<mapPatchEntity_t>	patchEntities;	// P1-m3: the last merge's records, GetPatchEntities
	//puncho end
	idList<unsigned int>	layerEntitiesCRC;	//puncho - content check (P1-A3b, K38): GetLayerEntitiesCRC per layer rank
	//puncho start - Phase 2C 2C-2 (WP2.3)
	bool					foldTerrain;
	terrainFoldSettings_t	foldSettings;
	idMapTerrain*			terrain;
	int						numTerrainEntities;
	//puncho end
	int						relightMerged;		// TRACK J ( WP-J22 ): GetRelightMerged
	int						relightSkipped;		// TRACK J ( WP-J22 ): GetRelightSkipped
	int						relightMode;		// TRACK J ( WP-J22 ): SetRelightMode
	ID_TIME_T				relightFileTime;	// TRACK J ( WP-J22 ): the merged relight patch's time, for NeedsReload
	bool					RelightWanted() const;	// TRACK J ( WP-J22 ): relightMode, else g_relight
	// WP-SL2: sharelocked prefabs
	struct sharePlaceExtraEpairs_t
	{
		int					placeIndex;
		idDict				epairs;
	};
	bool					expandShare;
	int						shareVersion;
	int						fileEntityCount;
	idList<idMapShareChunk>	shareChunks;
	idHashIndex				shareChunkHash;
	idList<idMapSharePlace>	sharePlaces;
	idList<idStr>			sharePlaceRawChunkNames;
	idList<sharePlaceExtraEpairs_t> sharePlaceExtraEpairs;
	idStrList				shareErrors;

private:
	void					SetGeometryCRC();
	//puncho start - Phase 2C 2C-2 (E8): Write and WriteJSON leave the generated brushes out of a written map
	void					HoldTerrainPrimitives( idList<idMapPrimitive*>& held );
	void					RestoreTerrainPrimitives( idList<idMapPrimitive*>& held );
	//puncho end
	// WP-SL2: sharelocked prefabs helpers
	void					ClearShareData();
	void					ExtractAndValidateShareEntities();
	void					ExpandSharePlaces();
	void					HoldSharePrimitives( idList<idMapPrimitive*>& held );
	void					RestoreSharePrimitives( idList<idMapPrimitive*>& held );
	bool					LoadLayerSource( idLexer& src, const char* fileName, idList<char>& text );	//puncho - MP-A5 (K41)
	void					MergePatch( const idMapFile& patch, int layer, bool mergeOnly = false );	//puncho - MP-A5 (K41, K41b); TRACK J ( WP-J22 ): mergeOnly
	const char*				GetUniqueEntityName( const char* classname ) const; // RB
};

ID_INLINE idMapFile::idMapFile()
{
	version = CURRENT_MAP_VERSION;
	fileTime = 0;
	geometryCRC = 0;
	entities.Resize( 1024, 256 );
	hasPrimitiveData = false;
	valve220Format = false;
	gltfFormat = false;
	readLayer = -1;		//puncho - MP-A5 (K41)
	//puncho start - Phase 2C 2C-2 (WP2.3)
	foldTerrain = false;
	foldSettings.materialTest = NULL;
	foldSettings.selfTest = false;
	foldSettings.numWorkers = 0;
	terrain = NULL;
	numTerrainEntities = 0;
	//puncho end
	relightMerged = -1;	// TRACK J ( WP-J22 )
	relightSkipped = 0;
	relightMode = -1;
	relightFileTime = 0;
	expandShare = false;
	shareVersion = 0;
	fileEntityCount = 0;
}

#endif /* !__MAPFILE_H__ */
