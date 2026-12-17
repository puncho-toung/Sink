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

protected:
	int						type;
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
	void					MovePrimitivesTo( idMapEntity* dest );

protected:
	void					CalculateBrushOrigin();

	idList<idMapPrimitive*, TAG_IDLIB_LIST_MAP>	primitives;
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

/*
What a .map was when something was made from it. The .proc, the .lightgrid and the .shprobes say it in a comment near their start
( WriteMadeFrom ), which every older reader skips, so that a load can tell that the map changed since. GetGeometryCRC alone cannot:
an even number of equal sides cancels in it, so a box that took another material on every side keeps its value.
*/
struct mapIdentity_t
{
	unsigned int			geometry;	// GetGeometryCRC
	unsigned int			brushes;	// the planes, points and materials of every primitive and the entity it belongs to
	unsigned int			compiled;	// texture alignment, and the keys dmap compiles into the .proc
	unsigned int			drawn;		// as brushes, without the editor-only ones ( clip, triggers ): what a light bake sees
	unsigned int			lights;		// the lights, func_emissive panels and light grid hints
};

// the key that keeps idMapFile::GetRelightSourceCRC with each light of a _relight.map; it never reaches the entity
#define RELIGHT_SOURCE_KEY	"relight_source"

// the level the game loaded last: for the bakes, which write its identity into their files, and for the saves, which write over a
// file only while the level in memory holds what it says
struct loadedLevel_t
{
	idStr					name;		// without an extension, empty before the first load
	mapIdentity_t			identity;
	bool					edited;		// an editor has written the .map or its patch since: its lights are the files' now
	idStr					source;		// GetSourceName
	ID_TIME_T				sourceTime;	// the times of the source, the _extra_ents.map and the _relight.map that the level
	ID_TIME_T				patchTime;	// in memory holds: whoever writes what it holds into one of them sets the new time
	ID_TIME_T				relightTime;
};
extern loadedLevel_t		loadedLevel;

class idMapFile
{
public:
	idMapFile();
	~idMapFile()
	{
		entities.DeleteContents( true );
	}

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
	// the file Parse read, with its extension: the .map, or the .json or glTF that is read in its place
	const char*				GetSourceName() const
	{
		return sourceName;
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
		return identity.geometry;
	}
	// what the files made from this map are compared with; complete after a Parse that merges the patches
	const mapIdentity_t&	GetIdentity() const
	{
		return identity;
	}
	static void				WriteMadeFrom( idFile* f, const mapIdentity_t& madeFrom );
	// false when the file is missing or says nothing ( a stock file, or one from before the comment )
	static bool				ReadMadeFrom( const char* fileName, mapIdentity_t& madeFrom );
	// the same from text that is already in memory ( the start of a file, the white space a lexer skipped ); false = no such comment
	static bool				ParseMadeFrom( const char* text, mapIdentity_t& madeFrom );
	// true when the .proc beside the map says that it was made from other brushes
	bool					ProcIsOld() const;
	// for the game's load: names each file beside the map that says it was made from another version of it, and the command
	// that makes it again; and keeps the map as loadedLevel
	void					LevelLoaded() const;
	// the CRC of the keys relightMap reads of a light, which its patch keeps with the light
	static unsigned int		GetRelightSourceCRC( const idDict& light );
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
	// with wholeMap the caller writes a whole map itself ( the console's save commands splice the map's text ): it is set, and
	// nothing is written. Without it a map whose TrenchBroom groups or layers hold brushes is refused, since Parse has moved
	// them into worldspawn
	bool					WriteLevelEdits( const char* fileName, bool* wholeMap = NULL );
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
	//puncho - merge review G2: whether a patch on disk now holds the entity of that name, so that its keys there win over its
	// block in the map file at the next load: the serving layer's relight patch ( whatever g_relight says: it can be set again ),
	// then each layer's _extra_ents from that layer up. patchFile names the patch. No patch can name an unnamed entity
	bool					FindEntityPatch( const char* entityName, idStr& patchFile ) const;
	// the next Parse's relight: -1 ( the default ) as g_relight says, 0 never, 1 whenever the serving layer holds a patch. The
	// converter parses with 0; a level writer's diff base with the state its edited map was parsed in
	void					SetRelightMode( int mode )
	{
		relightMode = mode;
	}
	// TRACK J end

protected:
	int						version;
	ID_TIME_T					fileTime;
	mapIdentity_t			identity;
	bool					groupsFolded;	// Parse moved the brushes of a func_group into worldspawn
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
	int						relightMerged;		// TRACK J ( WP-J22 ): GetRelightMerged
	int						relightSkipped;		// TRACK J ( WP-J22 ): GetRelightSkipped
	int						relightMode;		// TRACK J ( WP-J22 ): SetRelightMode
	ID_TIME_T				relightFileTime;	// TRACK J ( WP-J22 ): the merged relight patch's time, for NeedsReload
	bool					RelightWanted() const;	// TRACK J ( WP-J22 ): relightMode, else g_relight

private:
	void					SetGeometryCRC();
	void					SetEntityIdentity();
	bool					LoadLayerSource( idLexer& src, const char* fileName, idList<char>& text );	//puncho - MP-A5 (K41)
	void					MergePatch( const idMapFile& patch, int layer, bool mergeOnly = false );	//puncho - MP-A5 (K41, K41b); TRACK J ( WP-J22 ): mergeOnly
	const char*				GetUniqueEntityName( const char* classname ) const; // RB
};

ID_INLINE idMapFile::idMapFile()
{
	version = CURRENT_MAP_VERSION;
	fileTime = 0;
	memset( &identity, 0, sizeof( identity ) );
	groupsFolded = false;
	entities.Resize( 1024, 256 );
	hasPrimitiveData = false;
	valve220Format = false;
	gltfFormat = false;
	readLayer = -1;		//puncho - MP-A5 (K41)
	relightMerged = -1;	// TRACK J ( WP-J22 )
	relightSkipped = 0;
	relightMode = -1;
	relightFileTime = 0;
}

#endif /* !__MAPFILE_H__ */
