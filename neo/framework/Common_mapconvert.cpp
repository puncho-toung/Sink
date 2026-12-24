/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015-2021 Robert Beckebans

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
#include "../renderer/Image.h"



class OBJExporter
{
public:
	struct OBJFace
	{
		const idMaterial*			material;
		idList<idDrawVert>			verts;
		idList<triIndex_t>			indexes;
	};

	struct OBJObject
	{
		idStr						name;
		idList<OBJFace>				faces;
	};

	struct OBJGroup
	{
		idStr						name;
		idList<OBJObject>			objects;
	};

	idList<OBJGroup>				groups;
	idList< const idMaterial* >		materials;

	void	ConvertBrushToOBJ( OBJGroup& group, const idMapBrush* mapBrush, int entityNum, int primitiveNum, const idMat4& transform );
	void	ConvertPatchToOBJ( OBJGroup& group, const idMapPatch* patch, int entityNum, int primitiveNum, const idMat4& transform );
	void	ConvertMeshToOBJ( OBJGroup& group, const MapPolygonMesh* mesh, int entityNum, int primitiveNum, const idMat4& transform );

	void	Write( const char* relativePath, const char* basePath = "fs_basepath" );
};

void OBJExporter::Write( const char* relativePath, const char* basePath )
{
	idStrStatic< MAX_OSPATH > convertedFileName = relativePath;

	convertedFileName.SetFileExtension( ".obj" );
	idFileLocal objFile( fileSystem->OpenFileWrite( convertedFileName, basePath ) );

	convertedFileName.SetFileExtension( ".mtl" );
	idFileLocal mtlFile( fileSystem->OpenFileWrite( convertedFileName, basePath ) );

	int totalVerts = 0;

	for( int g = 0; g < groups.Num(); g++ )
	{
		const OBJGroup& group = groups[g];

		objFile->Printf( "g %s\n", group.name.c_str() );

		for( int o = 0; o < group.objects.Num(); o++ )
		{
			const OBJObject& geometry = group.objects[o];

			//objFile->Printf( "g %s\n", group.name.c_str() );
			//objFile->Printf( "o %s\n", geometry.name.c_str() );

			for( int i = 0; i < geometry.faces.Num(); i++ )
			{
				const OBJFace& face = geometry.faces[i];

				for( int j = 0; j < face.verts.Num(); j++ )
				{
					const idVec3& v = face.verts[j].xyz;

					objFile->Printf( "v %1.6f %1.6f %1.6f\n", v.x, v.y, v.z );
				}

				for( int j = 0; j < face.verts.Num(); j++ )
				{
					const idVec2& vST = face.verts[j].GetTexCoord();

					objFile->Printf( "vt %1.6f %1.6f\n", vST.x, vST.y );
				}

				for( int j = 0; j < face.verts.Num(); j++ )
				{
					const idVec3& n = face.verts[j].GetNormal();

					objFile->Printf( "vn %1.6f %1.6f %1.6f\n", n.x, n.y, n.z );
				}

				//objFile->Printf( "g %s\n", group.name.c_str() );
				//objFile->Printf( "o %s\n", geometry.name.c_str() );
				objFile->Printf( "usemtl %s\n", face.material->GetName() );

				objFile->Printf( "f " );
				//for( int j = 0; j < face.indexes.Num(); j++ )

				// flip order for OBJ
				for( int j = face.indexes.Num() - 1; j >= 0; j-- )
				{
					objFile->Printf( "%i/%i/%i ",
									 face.indexes[j] + 1 + totalVerts,
									 face.indexes[j] + 1 + totalVerts,
									 face.indexes[j] + 1 + totalVerts );
				}

				objFile->Printf( "\n\n" );
			}

			for( int i = 0; i < geometry.faces.Num(); i++ )
			{
				const OBJFace& face = geometry.faces[i];
				totalVerts += face.verts.Num();
			}
		}
	}

	for( int i = 0; i < materials.Num(); i++ )
	{
		const idMaterial* material = materials[i];

		mtlFile->Printf( "newmtl %s\n", material->GetName() );

		if( material->GetFastPathDiffuseImage() )
		{
			idStr path = material->GetFastPathDiffuseImage()->GetName();
			path.SlashesToBackSlashes();
			path.DefaultFileExtension( ".tga" );

			mtlFile->Printf( "\tmap_Kd //..\\..\\..\\%s\n", path.c_str() );
		}
		else if( material->GetEditorImage() )
		{
			idStr path = material->GetEditorImage()->GetName();
			path.SlashesToBackSlashes();
			path.DefaultFileExtension( ".tga" );

			mtlFile->Printf( "\tmap_Kd //..\\..\\..\\%s\n", path.c_str() );
		}


		mtlFile->Printf( "\n" );
	}
}


void OBJExporter::ConvertBrushToOBJ( OBJGroup& group, const idMapBrush* mapBrush, int entityNum, int primitiveNum, const idMat4& transform )
{
	OBJExporter::OBJObject& geometry = group.objects.Alloc();

	geometry.name.Format( "Primitive.%i", primitiveNum );

	// fix degenerate planes
	idPlane* planes = ( idPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( planes[0] ) );
	for( int i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		planes[i] = mapBrush->GetSide( i )->GetPlane();
		planes[i].FixDegeneracies( DEGENERATE_DIST_EPSILON );
	}

	//idFixedWinding w;
	idList<idFixedWinding> planeWindings;
	idBounds bounds;
	bounds.Clear();

	int numVerts = 0;
	int numIndexes = 0;

	bool badBrush = false;



	for( int i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		idMapBrushSide* mapSide = mapBrush->GetSide( i );

		const idMaterial* material = declManager->FindMaterial( mapSide->GetMaterial() );
		//contents |= ( material->GetContentFlags() & CONTENTS_REMOVE_UTIL );
		materials.AddUnique( material );

		// chop base plane by other brush sides
		idFixedWinding& w = planeWindings.Alloc();
		w.BaseForPlane( -planes[i] );

		if( !w.GetNumPoints() )
		{
			common->Printf( "Entity %i, Brush %i: base winding has no points\n", entityNum, primitiveNum );
			badBrush = true;
		}

		for( int j = 0; j < mapBrush->GetNumSides() && w.GetNumPoints(); j++ )
		{
			if( i == j )
			{
				continue;
			}


			if( !w.ClipInPlace( -planes[j], 0 ) )
			{
				// no intersection
				//badBrush = true;
				common->Printf( "Entity %i, Brush %i: no intersection with other brush plane\n", entityNum, primitiveNum );
				//break;
			}
		}

		if( w.GetNumPoints() <= 2 )
		{
			continue;
		}

		for( int j = 0; j < w.GetNumPoints(); j++ )
		{
			const idVec3& v = w[j].ToVec3();
			bounds.AddPoint( v );
		}
	}

	// allocate the surface

	// copy the data from the windings and build polygons
	for( int i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		idMapBrushSide* mapSide = mapBrush->GetSide( i );

		idFixedWinding& w = planeWindings[i];
		if( !w.GetNumPoints() )
		{
			continue;
		}

		OBJExporter::OBJFace& face = geometry.faces.Alloc();

		face.material = declManager->FindMaterial( mapSide->GetMaterial() );

		for( int j = 0; j < w.GetNumPoints(); j++ )
		{
			idDrawVert& dv = face.verts.Alloc();

			const idVec3& xyz = w[j].ToVec3();

			dv.xyz = ( transform * idVec4( xyz.x, xyz.y, xyz.z, 1 ) ).ToVec3();

			// calculate texture s/t from brush primitive texture matrix
			idVec4 texVec[2];
			mapSide->GetTextureVectors( texVec );

			idVec2 st;
			st.x = ( xyz * texVec[0].ToVec3() ) + texVec[0][3];
			st.y = ( xyz * texVec[1].ToVec3() ) + texVec[1][3];

			// RB: support Valve 220 projection
			if( ( mapSide->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 ) )
			{
				const idMaterial* material = declManager->FindMaterial( mapSide->GetMaterial() );

				// RB: TODO
				idVec2i texSize;

				idImage* image = material->GetEditorImage();
				if( image != NULL )
				{
					texSize.x = image->GetUploadWidth();
					texSize.y = image->GetUploadHeight();
				}
				else
				{
					texSize = mapSide->GetTextureSize();
				}

				st.x /= texSize.x;
				st.y /= texSize.y;
			}

			// flip y
			st.y = 1.0f - st.y;

			dv.SetTexCoord( st );

			// copy normal
			dv.SetNormal( transform * mapSide->GetPlane().Normal() );

			//if( dv->GetNormal().Length() < 0.9 || dv->GetNormal().Length() > 1.1 )
			//{
			//	common->Error( "Bad normal in TriListForSide" );
			//}
		}

#if 0
		// triangulate
		for( int j = 1; j < w.GetNumPoints() - 1; j++ )
		{
			face.indexes.Append( numVerts );
			face.indexes.Append( numVerts + j );
			face.indexes.Append( numVerts + j + 1 );
		}
#else
		// export n-gon

		//for( int j = 0; j < w.GetNumPoints(); j++ )

		// reverse order, so normal does not point inwards
		for( int j = w.GetNumPoints() - 1; j >= 0; j-- )
		{
			face.indexes.Append( numVerts + j );
		}
#endif

		numVerts += w.GetNumPoints();
	}
}


void OBJExporter::ConvertPatchToOBJ( OBJGroup& group, const idMapPatch* patch, int entityNum, int primitiveNum, const idMat4& transform )
{
	OBJExporter::OBJObject& geometry = group.objects.Alloc();

	geometry.name.Format( "Primitive.%i", primitiveNum );

	idSurface_Patch* cp = new idSurface_Patch( *patch );

	if( patch->GetExplicitlySubdivided() )
	{
		cp->SubdivideExplicit( patch->GetHorzSubdivisions(), patch->GetVertSubdivisions(), true );
	}
	else
	{
		cp->Subdivide( DEFAULT_CURVE_MAX_ERROR, DEFAULT_CURVE_MAX_ERROR, DEFAULT_CURVE_MAX_LENGTH, true );
	}

	const idMaterial* material = declManager->FindMaterial( patch->GetMaterial() );
	materials.AddUnique( material );

	for( int i = 0; i < cp->GetNumIndexes(); i += 3 )
	{
		OBJExporter::OBJFace& face = geometry.faces.Alloc();
		face.material = material;

		idDrawVert& dv0 = face.verts.Alloc();
		idDrawVert& dv1 = face.verts.Alloc();
		idDrawVert& dv2 = face.verts.Alloc();

		dv0 = ( *cp )[cp->GetIndexes()[i + 1]];
		dv1 = ( *cp )[cp->GetIndexes()[i + 2]];
		dv2 = ( *cp )[cp->GetIndexes()[i + 0]];

		dv0.xyz = ( transform * idVec4( dv0.xyz.x, dv0.xyz.y, dv0.xyz.z, 1 ) ).ToVec3();
		dv1.xyz = ( transform * idVec4( dv1.xyz.x, dv1.xyz.y, dv1.xyz.z, 1 ) ).ToVec3();
		dv2.xyz = ( transform * idVec4( dv2.xyz.x, dv2.xyz.y, dv2.xyz.z, 1 ) ).ToVec3();

		//face.indexes.Append( cp->GetIndexes()[i + 0] );
		//face.indexes.Append( cp->GetIndexes()[i + 1] );
		//face.indexes.Append( cp->GetIndexes()[i + 2] );

		face.indexes.Append( i + 0 );
		face.indexes.Append( i + 1 );
		face.indexes.Append( i + 2 );
	}

	delete cp;
}

void OBJExporter::ConvertMeshToOBJ( OBJGroup& group, const MapPolygonMesh* mesh, int entityNum, int primitiveNum, const idMat4& transform )
{
	OBJExporter::OBJObject& geometry = group.objects.Alloc();

	geometry.name.Format( "Primitive.%i", primitiveNum );

	const idList<idDrawVert>& verts = mesh->GetDrawVerts();

	int numVerts = 0;

	for( int i = 0; i < mesh->GetNumPolygons(); i++ )
	{
		const MapPolygon& poly = mesh->GetFace( i );

		const idMaterial* material = declManager->FindMaterial( poly.GetMaterial() );
		materials.AddUnique( material );

		OBJExporter::OBJFace& face = geometry.faces.Alloc();
		face.material = material;

		const idList<int>& indexes = poly.GetIndexes();

		for( int j = 0; j < verts.Num(); j++ )
		{
			idDrawVert& dv = face.verts.Alloc();

			dv = verts[j];

			dv.xyz = ( transform * idVec4( dv.xyz.x, dv.xyz.y, dv.xyz.z, 1 ) ).ToVec3();
		}

#if 0
		//for( int j = 0; j < indexes.Num(); j++ )
		for( int j = 1; j < indexes.Num() - 1; j++ )
		{
			int index = indexes[j];

			//face.indexes.Append( j );

			face.indexes.Append( numVerts + j + 1 );
			face.indexes.Append( numVerts + j );
			face.indexes.Append( numVerts );
		}
#else
		for( int j = 0; j < indexes.Num(); j++ )
		{
			int index = indexes[j];

			face.indexes.Append( numVerts + index );
		}
#endif

		numVerts += verts.Num();
	}
}


CONSOLE_COMMAND( exportMapToOBJ, "Convert .map file to .obj/.mtl ", idCmdSystem::ArgCompletion_MapName )
{
	common->SetRefreshOnPrint( true );

	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: exportMapToOBJ <map>\n" );
		return;
	}

	idStr filename = args.Argv( 1 );
	if( !filename.Length() )
	{
		return;
	}
	filename.StripFileExtension();

	idStr mapName;
	sprintf( mapName, "maps/%s.map", filename.c_str() );

	idMapFile map;
	map.SetExpandShare( true );
	if( map.Parse( mapName, false, false ) )
	{
		if( map.HasShareErrors() )
		{
			common->Warning( "exportMapToOBJ: '%s' has sharelocked prefab errors; aborting export:", mapName.c_str() );
			const idStrList& errs = map.GetShareErrors();
			for( int e = 0; e < errs.Num(); e++ )
			{
				common->Warning( "  %s", errs[e].c_str() );
			}
			common->SetRefreshOnPrint( false );
			return;
		}
		OBJExporter exporter;

		int count = map.GetNumEntities();
		for( int j = 0; j < count; j++ )
		{
			idMapEntity* ent = map.GetEntity( j );
			if( ent )
			{
				idStr classname = ent->epairs.GetString( "classname" );

				idVec3 origin;
				origin.Zero();

				idMat3 rot;
				rot.Identity();

				if( ent->GetNumPrimitives() )
				{
					OBJExporter::OBJGroup& group = exporter.groups.Alloc();

					if( classname == "worldspawn" )
					{
						group.name = "BSP";
					}
					else
					{
						group.name = ent->epairs.GetString( "name" );

						origin = ent->epairs.GetVector( "origin", "0 0 0" );

						if( !ent->epairs.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", rot ) )
						{
							float angle = ent->epairs.GetFloat( "angle" );
							if( angle != 0.0f )
							{
								rot = idAngles( 0.0f, angle, 0.0f ).ToMat3();
							}
							else
							{
								rot.Identity();
							}
						}
					}

					idMat4 transform( rot, origin );

					for( int i = 0; i < ent->GetNumPrimitives(); i++ )
					{
						idMapPrimitive*	mapPrim;

						mapPrim = ent->GetPrimitive( i );
						if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
						{
							exporter.ConvertBrushToOBJ( group, static_cast<idMapBrush*>( mapPrim ), j, i, transform );
							continue;
						}

						if( mapPrim->GetType() == idMapPrimitive::TYPE_PATCH )
						{
							exporter.ConvertPatchToOBJ( group, static_cast<idMapPatch*>( mapPrim ), j, i, transform );
							continue;
						}

						if( mapPrim->GetType() == idMapPrimitive::TYPE_MESH )
						{
							exporter.ConvertMeshToOBJ( group, static_cast<MapPolygonMesh*>( mapPrim ), j, i, transform );
							continue;
						}
					}
				}

				//Hack: for info_location
				/*
				bool hasLocation = false;

				idStrList* list;
				listHash.Get( classname, &list );
				if( list )
				{
					for( int k = 0; k < list->Num(); k++ )
					{
						idStr val = ent->epairs.GetString( ( *list )[k], "" );

						if( val.Length() && classname == "info_location" && ( *list )[k] == "location" )
						{
							hasLocation = true;
						}

						if( val.Length() && TestMapVal( val ) )
						{

							if( !hasLocation || ( *list )[k] == "location" )
							{
								//Localize it!!!
								strCount++;
								ent->epairs.Set( ( *list )[k], langDict.AddString( val ) );
							}
						}
					}
				}

				*/
			}
		}

		idStrStatic< MAX_OSPATH > canonical = mapName;
		canonical.ToLower();

		idStrStatic< MAX_OSPATH > extension;
		canonical.ExtractFileExtension( extension );

		idStrStatic< MAX_OSPATH > convertedFileName;

		//convertedFileName = "converted/";
		convertedFileName = canonical;

		exporter.Write( convertedFileName );
	}

	common->SetRefreshOnPrint( false );
}


















CONSOLE_COMMAND( convertMap, "Convert .map file to new map format with polygons instead of brushes", idCmdSystem::ArgCompletion_MapNameNoJson )
{
	common->SetRefreshOnPrint( true );

	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: convertMap <map>\n" );
		return;
	}

	idStr filename = args.Argv( 1 );
	if( !filename.Length() )
	{
		return;
	}
	filename.StripFileExtension();

	idStr mapName;
	sprintf( mapName, "maps/%s.map", filename.c_str() );

	idMapFile map;
	if( map.Parse( mapName, true, false ) )
	{
		if( map.GetNumShareChunks() > 0 || map.GetNumSharePlaces() > 0 )
		{
			common->Warning( "convertMap: '%s' contains %d sharelocked chunks and %d placements; run mapShareExpand first before converting",
							 mapName.c_str(), map.GetNumShareChunks(), map.GetNumSharePlaces() );
			common->SetRefreshOnPrint( false );
			return;
		}
		map.ConvertToPolygonMeshFormat();

		idStrStatic< MAX_OSPATH > canonical = mapName;
		canonical.ToLower();

		idStrStatic< MAX_OSPATH > extension;
		canonical.StripFileExtension();

		idStrStatic< MAX_OSPATH > convertedFileName;

		convertedFileName = canonical;
		convertedFileName += "_converted";

		map.Write( convertedFileName, ".map" );
	}

	common->SetRefreshOnPrint( false );
}


CONSOLE_COMMAND( convertMapToJSON, "Convert .map file to new .json map format with polygons instead of brushes", idCmdSystem::ArgCompletion_MapNameNoJson )
{
	common->SetRefreshOnPrint( true );

	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: convertMapToJSON <map>\n" );
		return;
	}

	idStr filename = args.Argv( 1 );
	if( !filename.Length() )
	{
		return;
	}
	filename.StripFileExtension();

	idStr mapName;
	sprintf( mapName, "maps/%s.map", filename.c_str() );

	idMapFile map;
	//puncho - MP-A5 (K41a): this writes the map under its own name, so with layers it is refused while a layer holds
	// a patch for it, which the written map would bake in; with one layer the merged map is converted
	if( !( fileSystem->GetNumLayers() > 1 && idMapFile::RefuseWholeMapWrite( mapName ) ) && map.Parse( mapName, true, false ) )
	{
		if( map.GetNumShareChunks() > 0 || map.GetNumSharePlaces() > 0 )
		{
			common->Warning( "convertMapToJSON: '%s' contains %d sharelocked chunks and %d placements; run mapShareExpand first before converting",
							 mapName.c_str(), map.GetNumShareChunks(), map.GetNumSharePlaces() );
			common->SetRefreshOnPrint( false );
			return;
		}
		map.ConvertToPolygonMeshFormat();

		idStrStatic< MAX_OSPATH > canonical = mapName;
		canonical.ToLower();

		idStrStatic< MAX_OSPATH > extension;
		canonical.StripFileExtension();

		idStrStatic< MAX_OSPATH > convertedFileName;

		convertedFileName = canonical;
		//convertedFileName += "_converted";

		map.WriteJSON( convertedFileName, ".json" );
	}

	common->SetRefreshOnPrint( false );
}

CONSOLE_COMMAND_SHIP( convertMapToValve220, "Convert .map file to the Valve 220 map format for TrenchBroom", idCmdSystem::ArgCompletion_MapNameNoJson )
{
	common->SetRefreshOnPrint( true );

	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: convertMapToValve220 <map>\n" );
		return;
	}

	idStr filename = args.Argv( 1 );
	if( !filename.Length() )
	{
		return;
	}
	filename.StripFileExtension();

	idStr mapName;
	sprintf( mapName, "maps/%s.map", filename.c_str() );

	idMapFile map;
	if( map.Parse( mapName, true, false ) )
	{
		if( map.GetNumShareChunks() > 0 || map.GetNumSharePlaces() > 0 )
		{
			common->Warning( "convertMapToValve220: '%s' contains %d sharelocked chunks and %d placements; run mapShareExpand first before converting",
							 mapName.c_str(), map.GetNumShareChunks(), map.GetNumSharePlaces() );
			common->SetRefreshOnPrint( false );
			return;
		}
		// make sure we have access to all .bimage files for that map
		fileSystem->BeginLevelLoad( filename, NULL, 0 );

		map.ConvertToValve220Format( true );

		fileSystem->EndLevelLoad();

		idStrStatic< MAX_OSPATH > canonical = mapName;
		canonical.ToLower();

		idStrStatic< MAX_OSPATH > extension;
		canonical.StripFileExtension();

		idStrStatic< MAX_OSPATH > convertedFileName;

		convertedFileName = canonical;
		convertedFileName += "_valve220";

		map.Write( convertedFileName, ".map" );
	}

	common->SetRefreshOnPrint( false );
}

CONSOLE_COMMAND( checkMapsForBrushEntities, "List all brush entities in all .map files", idCmdSystem::ArgCompletion_MapNameNoJson )
{
	//int totalImagesCount = 0;

	idFileList* files = fileSystem->ListFilesTree( "maps/game", ".map", true, true );

	idDict classTypeOverview;

	for( int f = 0; f < files->GetList().Num(); f++ )
	{
		idStr mapName = files->GetList()[ f ];

		idMapFile map;
		if( map.Parse( mapName, true, false ) )
		{
			map.ClassifyEntitiesForTrenchBroom( classTypeOverview );
		}
	}

	fileSystem->FreeFileList( files );

	int n = classTypeOverview.GetNumKeyVals();

	idLib::Printf( "BrushClasses:\n" );
	for( int i = 0; i < n; i++ )
	{
		const idKeyValue* kv = classTypeOverview.GetKeyVal( i );

		if( kv->GetValue() == "BrushClass" )
		{
			idLib::Printf( "'%s'\n", kv->GetKey().c_str() );
		}
	}

	/*
	idLib::Printf( "\nPointClasses:\n" );
	for( int i = 0; i < n; i++ )
	{
		const idKeyValue* kv = classTypeOverview.GetKeyVal( i );

		if( kv->GetValue() == "PointClass" )
		{
			idLib::Printf( "'%s'\n", kv->GetKey().c_str() );
		}
	}
	*/

	idLib::Printf( "\nMixedClasses:\n" );
	for( int i = 0; i < n; i++ )
	{
		const idKeyValue* kv = classTypeOverview.GetKeyVal( i );

		if( kv->GetValue() == "Mixed" )
		{
			idLib::Printf( "'%s'\n", kv->GetKey().c_str() );
		}
	}
}


CONSOLE_COMMAND_SHIP( convertMapQuakeToDoom, "Convert Quake .map in Valve 220 map format for Doom 3 BFG", idCmdSystem::ArgCompletion_MapNameNoJson )
{
	common->SetRefreshOnPrint( true );

	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: convertMapQuakeToDoom <map>\n" );
		return;
	}

	idStr filename = args.Argv( 1 );
	if( !filename.Length() )
	{
		return;
	}
	filename.StripFileExtension();

	idStr mapName;
	sprintf( mapName, "maps/%s.map", filename.c_str() );

	idMapFile map;
	//puncho - MP-A5 (K41a): this writes the map under its own name, so with layers it is refused while a layer holds
	// a patch for it, which the written map would bake in; with one layer the merged map is converted
	if( !( fileSystem->GetNumLayers() > 1 && idMapFile::RefuseWholeMapWrite( mapName ) ) && map.Parse( mapName, true, false ) )
	{
		if( map.GetNumShareChunks() > 0 || map.GetNumSharePlaces() > 0 )
		{
			common->Warning( "convertMapQuakeToDoom: '%s' contains %d sharelocked chunks and %d placements; run mapShareExpand first before converting",
							 mapName.c_str(), map.GetNumShareChunks(), map.GetNumSharePlaces() );
			common->SetRefreshOnPrint( false );
			return;
		}
		map.ConvertQuakeToDoom();

		idStrStatic< MAX_OSPATH > canonical = mapName;
		canonical.ToLower();

		idStrStatic< MAX_OSPATH > extension;
		canonical.StripFileExtension();

		//idStrStatic< MAX_OSPATH > convertedFileName;
		//convertedFileName = canonical;
		//convertedFileName += "_valve220";

		map.Write( canonical, ".map" );
	}

	common->SetRefreshOnPrint( false );
}

/*
============
WP-SL2: NormalizeMapCommandPath
============
*/
static idStr NormalizeMapCommandPath( const char* arg )
{
	idStr path = arg;
	path.BackSlashesToSlashes();
	path.StripFileExtension();
	if( path.Icmpn( "maps/", 5 ) != 0 )
	{
		path = "maps/" + path;
	}
	return path;
}

/*
============
WP-SL2: mapShareInfo

Parse a map and report sharelocked chunks, placement records, geometry/entities CRCs,
rigid-transform check summary, and any validation errors.
============
*/
CONSOLE_COMMAND( mapShareInfo, "Inspect sharelocked prefab chunks and placements in a .map file", idCmdSystem::ArgCompletion_MapNameNoJson )
{
	if( args.Argc() != 2 )
	{
		common->Printf( "Usage: mapShareInfo <map>\n" );
		return;
	}

	idStr mapName = NormalizeMapCommandPath( args.Argv( 1 ) );
	mapName.SetFileExtension( "map" );

	idMapFile map;
	if( !map.Parse( mapName, true, false ) )
	{
		common->Warning( "mapShareInfo: could not parse '%s'", mapName.c_str() );
		return;
	}

	const int numChunks = map.GetNumShareChunks();
	const int numPlaces = map.GetNumSharePlaces();

	common->Printf( "=== mapShareInfo: %s ===\n", mapName.c_str() );
	common->Printf( "  share_version : %d (engine supports %d)\n", map.GetShareVersion(), MAP_SHARE_VERSION );
	common->Printf( "  entities      : %d (file blocks: %d)\n", map.GetNumEntities(), map.GetFileEntityCount() );
	common->Printf( "  geometryCRC   : 0x%08x (%u)\n", map.GetGeometryCRC(), map.GetGeometryCRC() );
	common->Printf( "  entitiesCRC   : 0x%08x (%u)\n", map.GetEntitiesCRC(), map.GetEntitiesCRC() );
	common->Printf( "  shareChunks   : %d\n", numChunks );
	common->Printf( "  sharePlaces   : %d\n", numPlaces );

	idList<int> placeCounts;
	placeCounts.SetNum( numChunks );
	for( int c = 0; c < numChunks; c++ )
	{
		placeCounts[c] = 0;
	}

	int validPlaces = 0;
	int invalidPlaces = 0;
	double worstErr = 0.0;
	double minDet = 0.0;
	double maxDet = 0.0;
	bool haveDet = false;

	for( int r = 0; r < numPlaces; r++ )
	{
		const idMapSharePlace& rec = map.GetSharePlace( r );
		if( rec.chunkIndex >= 0 && rec.chunkIndex < numChunks )
		{
			placeCounts[rec.chunkIndex]++;
		}
		double err = 0.0;
		double det = 0.0;
		const bool rigidOk = MapShare_CheckRigid( rec.rotation, &err, &det );
		if( ( rec.flags & 1u ) == 0 && rigidOk )
		{
			validPlaces++;
			if( err > worstErr )
			{
				worstErr = err;
			}
			if( !haveDet )
			{
				minDet = maxDet = det;
				haveDet = true;
			}
			else
			{
				if( det < minDet )
				{
					minDet = det;
				}
				if( det > maxDet )
				{
					maxDet = det;
				}
			}
		}
		else
		{
			invalidPlaces++;
		}
	}

	for( int c = 0; c < numChunks; c++ )
	{
		const idMapShareChunk& chunk = map.GetShareChunk( c );
		const int numPrims = ( chunk.entity != NULL ) ? chunk.entity->GetNumPrimitives() : 0;
		common->Printf( "  chunk[%d] '%s': fileEnt=%d, prims=%d, crc=0x%08x, places=%d\n",
						c, chunk.name.c_str(), chunk.fileNumber, numPrims, chunk.geometryCRC, placeCounts[c] );
	}

	if( numPlaces > 0 )
	{
		if( haveDet )
		{
			common->Printf( "  rigid check   : %d valid, %d invalid (maxErr=%.3e, det=[%.9g .. %.9g])\n",
							validPlaces, invalidPlaces, worstErr, minDet, maxDet );
		}
		else
		{
			common->Printf( "  rigid check   : %d valid, %d invalid\n", validPlaces, invalidPlaces );
		}
	}

	if( map.HasShareErrors() )
	{
		const idStrList& errs = map.GetShareErrors();
		common->Printf( "  ERRORS (%d):\n", errs.Num() );
		for( int e = 0; e < errs.Num(); e++ )
		{
			common->Printf( "    %s\n", errs[e].c_str() );
		}
	}
	else
	{
		common->Printf( "  errors        : 0\n" );
	}
}

/*
============
WP-SL2: mapShareExpand

Expand all sharelocked placements in <map> into plain Valve 220 world brushes
written with 17-digit double plane points (WriteValve220Precise) and no
func_sharechunk / info_shareplace entities, producing the reference .map for
an unchanged compiler.
============
*/
CONSOLE_COMMAND( mapShareExpand, "Expand sharelocked placements to a plain Valve 220 .map (17-digit precision): mapShareExpand <map> <out>", idCmdSystem::ArgCompletion_MapNameNoJson )
{
	if( args.Argc() != 3 )
	{
		common->Printf( "Usage: mapShareExpand <map> <out>\n" );
		return;
	}

	idStr inName = NormalizeMapCommandPath( args.Argv( 1 ) );
	inName.SetFileExtension( "map" );

	idStr outName = NormalizeMapCommandPath( args.Argv( 2 ) );
	outName.SetFileExtension( "map" );

	idMapFile map;
	map.SetExpandShare( true );
	if( !map.Parse( inName, true, false ) )
	{
		common->Warning( "mapShareExpand: could not parse '%s'", inName.c_str() );
		return;
	}

	if( map.HasShareErrors() )
	{
		common->Warning( "mapShareExpand: '%s' has %d share error(s); refusing to write '%s':",
						 inName.c_str(), map.GetShareErrors().Num(), outName.c_str() );
		const idStrList& errs = map.GetShareErrors();
		for( int e = 0; e < errs.Num(); e++ )
		{
			common->Warning( "  %s", errs[e].c_str() );
		}
		return;
	}

	idFile* fp = fileSystem->OpenFileWrite( outName, "fs_basepath" );
	if( fp == NULL )
	{
		common->Warning( "mapShareExpand: could not open '%s' for writing", outName.c_str() );
		return;
	}

	fp->WriteFloatString( "// Game: Doom 3 BFG\n// Format: Doom3 (Valve)\n" );

	int expandedBrushes = 0;
	for( int e = 0; e < map.GetNumEntities(); e++ )
	{
		const idMapEntity* ent = map.GetEntity( e );
		fp->WriteFloatString( "// entity %d\n{\n", e );

		for( int k = 0; k < ent->epairs.GetNumKeyVals(); k++ )
		{
			const idKeyValue* kv = ent->epairs.GetKeyVal( k );
			// Strip share_version on worldspawn so an unchanged compiler reads a plain Valve 220 map
			if( e == 0 && idStr::Icmp( kv->GetKey().c_str(), "share_version" ) == 0 )
			{
				continue;
			}
			fp->WriteFloatString( "\"%s\" \"%s\"\n", kv->GetKey().c_str(), kv->GetValue().c_str() );
		}

		const idVec3 origin = ent->epairs.GetVector( "origin", "0 0 0" );
		for( int p = 0; p < ent->GetNumPrimitives(); p++ )
		{
			const idMapPrimitive* prim = ent->GetPrimitive( p );
			if( prim->GetShareRecord() >= 0 )
			{
				expandedBrushes++;
			}
			switch( prim->GetType() )
			{
				case idMapPrimitive::TYPE_BRUSH:
				{
					const idMapBrush* brush = static_cast<const idMapBrush*>( prim );
					if( brush->GetNumSides() > 0 && brush->GetSide( 0 )->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 )
					{
						brush->WriteValve220Precise( fp, p );
					}
					else
					{
						brush->Write( fp, p, origin );
					}
					break;
				}
				case idMapPrimitive::TYPE_PATCH:
					static_cast<const idMapPatch*>( prim )->Write( fp, p, origin );
					break;
				case idMapPrimitive::TYPE_MESH:
					static_cast<const MapPolygonMesh*>( prim )->Write( fp, p, origin );
					break;
			}
		}

		fp->WriteFloatString( "}\n" );
	}

	fileSystem->CloseFile( fp );

	common->Printf( "mapShareExpand: wrote '%s' (%d entities, %d places from %d chunks -> %d expanded brushes)\n",
					outName.c_str(), map.GetNumEntities(), map.GetNumSharePlaces(), map.GetNumShareChunks(), expandedBrushes );
}
