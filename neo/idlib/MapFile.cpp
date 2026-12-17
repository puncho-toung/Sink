/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015-2025 Robert Beckebans
Copyright (C) 2020 Admer (id Tech Fox)
Copyright (C) 2022 Harrie van Ginneken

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
#include "MapInline.h"


loadedLevel_t loadedLevel;

idCVar gltf_MapSceneName( "gltf_MapSceneName", "Scene", CVAR_SYSTEM , "Scene to use when d-mapping a gltf/glb" );

/*
===============
FloatCRC
===============
*/
ID_INLINE unsigned int FloatCRC( float f )
{
	return *( unsigned int* )&f;
}

/*
===============
StringCRC
===============
*/
ID_INLINE unsigned int StringCRC( const char* str )
{
	unsigned int i, crc;
	const unsigned char* ptr;

	crc = 0;
	ptr = reinterpret_cast<const unsigned char*>( str );
	for( i = 0; str[i]; i++ )
	{
		crc ^= str[i] << ( i & 3 );
	}
	return crc;
}

/*
=================
ComputeAxisBase

WARNING : special case behaviour of atan2(y,x) <-> atan(y/x) might not be the same everywhere when x == 0
rotation by (0,RotY,RotZ) assigns X to normal
=================
*/
static void ComputeAxisBase( const idVec3& normal, idVec3& texS, idVec3& texT )
{
	float RotY, RotZ;
	idVec3 n;

	// do some cleaning
	n[0] = ( idMath::Fabs( normal[0] ) < 1e-6f ) ? 0.0f : normal[0];
	n[1] = ( idMath::Fabs( normal[1] ) < 1e-6f ) ? 0.0f : normal[1];
	n[2] = ( idMath::Fabs( normal[2] ) < 1e-6f ) ? 0.0f : normal[2];

	RotY = -atan2( n[2], idMath::Sqrt( n[1] * n[1] + n[0] * n[0] ) );
	RotZ = atan2( n[1], n[0] );
	// rotate (0,1,0) and (0,0,1) to compute texS and texT
	texS[0] = -sin( RotZ );
	texS[1] = cos( RotZ );
	texS[2] = 0;
	// the texT vector is along -Z ( T texture coorinates axis )
	texT[0] = -sin( RotY ) * cos( RotZ );
	texT[1] = -sin( RotY ) * sin( RotZ );
	texT[2] = -cos( RotY );
}

/*
=================
idMapBrushSide::GetTextureVectors
=================
*/
void idMapBrushSide::GetTextureVectors( idVec4 v[2] ) const
{
	if( projection == PROJECTION_VALVE220 )
	{
		v[0][0] = texValve[0][0] * ( 1.0f / texScale[0] );
		v[0][1] = texValve[0][1] * ( 1.0f / texScale[0] );
		v[0][2] = texValve[0][2] * ( 1.0f / texScale[0] );
		v[0][3] = texValve[0][3];

		v[1][0] = texValve[1][0] * ( 1.0f / texScale[1] );
		v[1][1] = texValve[1][1] * ( 1.0f / texScale[1] );
		v[1][2] = texValve[1][2] * ( 1.0f / texScale[1] );
		v[1][3] = texValve[1][3];
	}
	else
	{
		idVec3 texX, texY;

		ComputeAxisBase( plane.Normal(), texX, texY );
		for( int i = 0; i < 2; i++ )
		{
			v[i][0] = texX[0] * texMat[i][0] + texY[0] * texMat[i][1];
			v[i][1] = texX[1] * texMat[i][0] + texY[1] * texMat[i][1];
			v[i][2] = texX[2] * texMat[i][0] + texY[2] * texMat[i][1];
			v[i][3] = texMat[i][2] + ( origin * v[i].ToVec3() );
		}
	}
}

// RB begin
inline bool BrushPrimitive_Degenerate( const idVec3& bpTexMatX, const idVec3& bpTexMatY )
{
	// 2D cross product
	return ( bpTexMatX[0] * bpTexMatY[1] - bpTexMatX[1] * bpTexMatY[0] ) == 0;
}

// heavily inspired by Valve220_from_BP from Netradiant-custom
void idMapBrushSide::ConvertToValve220Format( const idMat4& entityTransform, idStrList& textureCollections )
{
	if( projection == idMapBrushSide::PROJECTION_VALVE220 )
	{
		return;
	}

	// from DoomEdit's void BrushPrimit_Parse( brush_t* b, bool newFormat, const idVec3 origin )

	idVec3 origin = entityTransform.GetTranslation();

	idPlane fixedPlane = plane;
	fixedPlane.FixDegeneracies( DEGENERATE_DIST_EPSILON );

	idWinding w;
	w.BaseForPlane( fixedPlane );

	for( int j = 0; j < 3; j++ )
	{
		planepts[j].x = w[j].x + origin.x;
		planepts[j].y = w[j].y + origin.y;
		planepts[j].z = w[j].z + origin.z;
	}
	ClearPlanePointsDouble();	//puncho - Phase 2C P2.4: new points

	idVec3 texX, texY;

	ComputeAxisBase( plane.Normal(), texX, texY );

	texValve[0][0] = texX[0];
	texValve[0][1] = texX[1];
	texValve[0][2] = texX[2];

	texValve[1][0] = texY[0];
	texValve[1][1] = texY[1];
	texValve[1][2] = texY[2];

	texScale[0] = 1.0f;
	texScale[1] = 1.0f;

	if( BrushPrimitive_Degenerate( texX, texY ) )
	{
		//idLib::Warning( "non orthogonal texture matrix in ConvertToValve220Format" );
	}

	// rotate initial axes
	for( int i = 0; i < 2; i++ )
	{
		texValve[i][0] = texX[0] * texMat[i][0] + texY[0] * texMat[i][1];
		texValve[i][1] = texX[1] * texMat[i][0] + texY[1] * texMat[i][1];
		texValve[i][2] = texX[2] * texMat[i][0] + texY[2] * texMat[i][1];
		//texValve[i][3] = texMat[i][2] + ( origin * texValve[i].ToVec3() );

		texValve[i][3] = 0;
		texValve[i].Normalize();
	}

	idMapFile::AddMaterialToCollection( GetMaterial(), textureCollections );

	const idMaterial* material = declManager->FindMaterial( GetMaterial() );

	idImage* image = material->GetEditorImage();
	if( image != NULL )
	{
		texSize.x = image->GetUploadWidth();
		texSize.y = image->GetUploadHeight();
	}

	// remove texture dimensions from texMat
	idVec3 localMat[2];
	localMat[0] = texMat[0] * texSize.x;
	localMat[1] = texMat[1] * texSize.y;

	// from DoomEdit TexMatToFakeTexCoords
	// compute a fake shift scale rot representation from the texture matrix
	// these shift scale rot values are to be understood in the local axis base
	texScale[0] = 1.0f / idMath::Sqrt( localMat[0][0] * localMat[0][0] + localMat[1][0] * localMat[1][0] );
	texScale[1] = 1.0f / idMath::Sqrt( localMat[0][1] * localMat[0][1] + localMat[1][1] * localMat[1][1] );

	if( IsNAN( texScale[0] ) )
	{
		texScale[0] = 0.5f;
	}

	if( IsNAN( texScale[1] ) )
	{
		texScale[1] = 0.5f;
	}

	if( texMat[0][0] < idMath::FLOAT_EPSILON )
	{
		texValve[0] = -texValve[0];
		texScale[0] = -texScale[0];
	}

	if( texMat[1][0] < idMath::FLOAT_EPSILON )
	{
		texValve[1] = -texValve[1];
		texScale[1] = -texScale[1];
	}

	// shift
	texValve[0][3] = localMat[0][2];
	texValve[1][3] = localMat[1][2];

	projection = idMapBrushSide::PROJECTION_VALVE220;
}

/*
=================
idMapPatch::Parse
=================
*/
idMapPatch* idMapPatch::Parse( idLexer& src, const idVec3& origin, bool patchDef3, int version )
{
	float		info[7];
	idDrawVert* vert;
	idToken		token;
	int			i, j;

	if( !src.ExpectTokenString( "{" ) )
	{
		return NULL;
	}

	// read the material (we had an implicit 'textures/' in the old format...)
	if( !src.ReadToken( &token ) )
	{
		src.Error( "idMapPatch::Parse: unexpected EOF" );
		return NULL;
	}

	// Parse it
	if( patchDef3 )
	{
		if( !src.Parse1DMatrix( 7, info ) )
		{
			src.Error( "idMapPatch::Parse: unable to Parse patchDef3 info" );
			return NULL;
		}
	}
	else
	{
		if( !src.Parse1DMatrix( 5, info ) )
		{
			src.Error( "idMapPatch::Parse: unable to parse patchDef2 info" );
			return NULL;
		}
	}

	idMapPatch* patch = new( TAG_IDLIB ) idMapPatch( info[0], info[1] );

	patch->SetSize( info[0], info[1] );

	idStr matName = token;

	// version 220 might be missing textures/ if saved by TrenchBroom
	if( version < 2 || ( version == 220 && matName.IcmpPrefix( "textures/" ) != 0 ) )
	{
		patch->SetMaterial( "textures/" + token );
	}
	else
	{
		patch->SetMaterial( token );
	}

	if( patchDef3 )
	{
		patch->SetHorzSubdivisions( info[2] );
		patch->SetVertSubdivisions( info[3] );
		patch->SetExplicitlySubdivided( true );
	}

	if( patch->GetWidth() < 0 || patch->GetHeight() < 0 )
	{
		src.Error( "idMapPatch::Parse: bad size" );
		delete patch;
		return NULL;
	}

	// these were written out in the wrong order, IMHO
	if( !src.ExpectTokenString( "(" ) )
	{
		src.Error( "idMapPatch::Parse: bad patch vertex data" );
		delete patch;
		return NULL;
	}


	for( j = 0; j < patch->GetWidth(); j++ )
	{
		if( !src.ExpectTokenString( "(" ) )
		{
			src.Error( "idMapPatch::Parse: bad vertex row data" );
			delete patch;
			return NULL;
		}
		for( i = 0; i < patch->GetHeight(); i++ )
		{
			float v[5];

			if( !src.Parse1DMatrix( 5, v ) )
			{
				src.Error( "idMapPatch::Parse: bad vertex column data" );
				delete patch;
				return NULL;
			}

			vert = &( ( *patch )[i * patch->GetWidth() + j] );
			vert->xyz[0] = v[0] - origin[0];
			vert->xyz[1] = v[1] - origin[1];
			vert->xyz[2] = v[2] - origin[2];
			vert->SetTexCoord( v[3], v[4] );
		}
		if( !src.ExpectTokenString( ")" ) )
		{
			delete patch;
			src.Error( "idMapPatch::Parse: unable to parse patch control points" );
			return NULL;
		}
	}

	if( !src.ExpectTokenString( ")" ) )
	{
		src.Error( "idMapPatch::Parse: unable to parse patch control points, no closure" );
		delete patch;
		return NULL;
	}

	// read any key/value pairs
	while( src.ReadToken( &token ) )
	{
		if( token == "}" )
		{
			src.ExpectTokenString( "}" );
			break;
		}
		if( token.type == TT_STRING )
		{
			idStr key = token;
			src.ExpectTokenType( TT_STRING, 0, &token );
			patch->epairs.Set( key, token );
		}
	}

	return patch;
}

/*
============
idMapPatch::Write
============
*/
bool idMapPatch::Write( idFile* fp, int primitiveNum, const idVec3& origin ) const
{
	int i, j;
	const idDrawVert* v;

	if( GetExplicitlySubdivided() )
	{
		fp->WriteFloatString( "// primitive %d\n{\n patchDef3\n {\n", primitiveNum );
		fp->WriteFloatString( "  \"%s\"\n  ( %d %d %d %d 0 0 0 )\n", GetMaterial(), GetWidth(), GetHeight(), GetHorzSubdivisions(), GetVertSubdivisions() );
	}
	else
	{
		fp->WriteFloatString( "// primitive %d\n{\n patchDef2\n {\n", primitiveNum );
		fp->WriteFloatString( "  \"%s\"\n  ( %d %d 0 0 0 )\n", GetMaterial(), GetWidth(), GetHeight() );
	}

	fp->WriteFloatString( "  (\n" );
	idVec2 st;
	for( i = 0; i < GetWidth(); i++ )
	{
		fp->WriteFloatString( "   ( " );
		for( j = 0; j < GetHeight(); j++ )
		{
			v = &verts[ j * GetWidth() + i ];
			st = v->GetTexCoord();
			fp->WriteFloatString( " ( %f %f %f %f %f )", v->xyz[0] + origin[0],
								  v->xyz[1] + origin[1], v->xyz[2] + origin[2], st[0], st[1] );
		}
		fp->WriteFloatString( " )\n" );
	}
	fp->WriteFloatString( "  )\n }\n}\n" );

	return true;
}

/*
===============
idMapPatch::GetGeometryCRC
===============
*/
unsigned int idMapPatch::GetGeometryCRC() const
{
	int i, j;
	unsigned int crc;

	crc = GetHorzSubdivisions() ^ GetVertSubdivisions();
	for( i = 0; i < GetWidth(); i++ )
	{
		for( j = 0; j < GetHeight(); j++ )
		{
			crc ^= FloatCRC( verts[j * GetWidth() + i].xyz.x );
			crc ^= FloatCRC( verts[j * GetWidth() + i].xyz.y );
			crc ^= FloatCRC( verts[j * GetWidth() + i].xyz.z );
		}
	}

	crc ^= StringCRC( GetMaterial() );

	return crc;
}

/*
=================
idMapBrush::Parse
=================
*/
idMapBrush* idMapBrush::Parse( idLexer& src, const idVec3& origin, bool newFormat, int version )
{
	int i;
	idVec3 planepts[3];
	idToken token;
	idList<idMapBrushSide*> sides;
	idMapBrushSide*	side;
	idDict epairs;

	if( !src.ExpectTokenString( "{" ) )
	{
		return NULL;
	}

	do
	{
		if( !src.ReadToken( &token ) )
		{
			src.Error( "idMapBrush::Parse: unexpected EOF" );
			sides.DeleteContents( true );
			return NULL;
		}
		if( token == "}" )
		{
			break;
		}

		// here we may have to jump over brush epairs ( only used in editor )
		do
		{
			// if token is a brace
			if( token == "(" )
			{
				break;
			}
			// the token should be a key string for a key/value pair
			if( token.type != TT_STRING )
			{
				src.Error( "idMapBrush::Parse: unexpected %s, expected ( or epair key string", token.c_str() );
				sides.DeleteContents( true );
				return NULL;
			}

			idStr key = token;

			if( !src.ReadTokenOnLine( &token ) || token.type != TT_STRING )
			{
				src.Error( "idMapBrush::Parse: expected epair value string not found" );
				sides.DeleteContents( true );
				return NULL;
			}

			epairs.Set( key, token );

			// try to read the next key
			if( !src.ReadToken( &token ) )
			{
				src.Error( "idMapBrush::Parse: unexpected EOF" );
				sides.DeleteContents( true );
				return NULL;
			}
		}
		while( 1 );

		src.UnreadToken( &token );

		side = new( TAG_IDLIB ) idMapBrushSide();
		sides.Append( side );

		if( newFormat )
		{
			if( !src.Parse1DMatrix( 4, side->plane.ToFloatPtr() ) )
			{
				src.Error( "idMapBrush::Parse: unable to read brush side plane definition" );
				sides.DeleteContents( true );
				return NULL;
			}
		}
		else
		{
			// read the three point plane definition
			if( !src.Parse1DMatrix( 3, planepts[0].ToFloatPtr() ) ||
					!src.Parse1DMatrix( 3, planepts[1].ToFloatPtr() ) ||
					!src.Parse1DMatrix( 3, planepts[2].ToFloatPtr() ) )
			{
				src.Error( "idMapBrush::Parse: unable to read brush side plane definition" );
				sides.DeleteContents( true );
				return NULL;
			}

			planepts[0] -= origin;
			planepts[1] -= origin;
			planepts[2] -= origin;

			side->plane.FromPoints( planepts[0], planepts[1], planepts[2] );
		}

		// read the texture matrix
		// this is odd, because the texmat is 2D relative to default planar texture axis
		if( !src.Parse2DMatrix( 2, 3, side->texMat[0].ToFloatPtr() ) )
		{
			src.Error( "idMapBrush::Parse: unable to read brush side texture matrix" );
			sides.DeleteContents( true );
			return NULL;
		}
		side->origin = origin;

		// read the material
		if( !src.ReadTokenOnLine( &token ) )
		{
			src.Error( "idMapBrush::Parse: unable to read brush side material" );
			sides.DeleteContents( true );
			return NULL;
		}

		// we had an implicit 'textures/' in the old format...
		if( version < 2 )
		{
			side->material = "textures/" + token;
		}
		else
		{
			side->material = token;
		}

		// Q2 allowed override of default flags and values, but we don't any more
		if( src.ReadTokenOnLine( &token ) )
		{
			if( src.ReadTokenOnLine( &token ) )
			{
				if( src.ReadTokenOnLine( &token ) )
				{
				}
			}
		}
	}
	while( 1 );

	if( !src.ExpectTokenString( "}" ) )
	{
		sides.DeleteContents( true );
		return NULL;
	}

	idMapBrush* brush = new( TAG_IDLIB ) idMapBrush();
	for( i = 0; i < sides.Num(); i++ )
	{
		brush->AddSide( sides[i] );
	}

	brush->epairs = epairs;

	return brush;
}

/*
=================
idMapBrush::ParseQ3
=================
*/
idMapBrush* idMapBrush::ParseQ3( idLexer& src, const idVec3& origin )
{
	int i, shift[2], rotate;
	float scale[2];
	idVec3 planepts[3];
	idToken token;
	idList<idMapBrushSide*> sides;
	idMapBrushSide*	side;
	idDict epairs;

	do
	{
		if( src.CheckTokenString( "}" ) )
		{
			break;
		}

		side = new( TAG_IDLIB ) idMapBrushSide();
		sides.Append( side );

		// read the three point plane definition
		if( !src.Parse1DMatrix( 3, planepts[0].ToFloatPtr() ) ||
				!src.Parse1DMatrix( 3, planepts[1].ToFloatPtr() ) ||
				!src.Parse1DMatrix( 3, planepts[2].ToFloatPtr() ) )
		{
			src.Error( "idMapBrush::ParseQ3: unable to read brush side plane definition" );
			sides.DeleteContents( true );
			return NULL;
		}

		planepts[0] -= origin;
		planepts[1] -= origin;
		planepts[2] -= origin;

		side->plane.FromPoints( planepts[0], planepts[1], planepts[2] );

		// read the material
		if( !src.ReadTokenOnLine( &token ) )
		{
			src.Error( "idMapBrush::ParseQ3: unable to read brush side material" );
			sides.DeleteContents( true );
			return NULL;
		}

		// we have an implicit 'textures/' in the old format
		side->material = "textures/" + token;

		// read the texture shift, rotate and scale
		shift[0] = src.ParseInt();
		shift[1] = src.ParseInt();
		rotate = src.ParseInt();
		scale[0] = src.ParseFloat();
		scale[1] = src.ParseFloat();
		side->texMat[0] = idVec3( 0.03125f, 0.0f, 0.0f );
		side->texMat[1] = idVec3( 0.0f, 0.03125f, 0.0f );
		side->origin = origin;

		// Q2 allowed override of default flags and values, but we don't any more
		if( src.ReadTokenOnLine( &token ) )
		{
			if( src.ReadTokenOnLine( &token ) )
			{
				if( src.ReadTokenOnLine( &token ) )
				{
				}
			}
		}
	}
	while( 1 );

	idMapBrush* brush = new( TAG_IDLIB ) idMapBrush();
	for( i = 0; i < sides.Num(); i++ )
	{
		brush->AddSide( sides[i] );
	}

	brush->epairs = epairs;

	return brush;
}

//puncho start - Phase 2C P2.4
/*
=================
idMapBrushSide::SetPlanePointsDouble

A map point read in float is off by up to half an ulp of its coordinates (about 0.001 at 28k), so rotated content far
from the origin is not the content at the origin moved. planepts keep the float points (the stored plane, the written
map and every other reader see what they saw before); the points are kept in double as well, for the compilers
(idMapBrushSide::GetPlanePoints: dmap's and the collision model's S5b planes, the AAS's planes), only where one of them
is not planepts' value, so integer and float-exact points cost nothing: the pointer fits the side's allocation, which
Mem_Alloc rounds to 16 bytes, and a side with double points allocates 72 bytes more (112 bytes of heap).
=================
*/
void idMapBrushSide::SetPlanePointsDouble( const double points[3][3] )
{
	ClearPlanePointsDouble();
	bool exact = true;
	for( int k = 0; k < 3; k++ )
	{
		for( int j = 0; j < 3; j++ )
		{
			if( ( double )planepts[k][j] != points[k][j] )
			{
				exact = false;
			}
		}
	}
	if( exact )
	{
		return;
	}
	planeptsDouble = ( double( * )[3] )Mem_Alloc( sizeof( double[3][3] ), TAG_IDLIB );
	memcpy( planeptsDouble, points, sizeof( double[3][3] ) );
}
//puncho end

/*
=================
idMapBrush::ParseValve220
=================
*/
idMapBrush* idMapBrush::ParseValve220( idLexer& src, const idVec3& origin )
{
	float scale[2], rotate;
	idVec3 planepts[3];
	double points[3][3];	//puncho - Phase 2C P2.4
	idToken token;
	idList<idMapBrushSide*> sides;
	idMapBrushSide*	side;
	idDict epairs;

	do
	{
		if( src.CheckTokenString( "}" ) )
		{
			break;
		}

		side = new( TAG_IDLIB ) idMapBrushSide();
		sides.Append( side );

		// read the three point plane definition
		//puncho - Phase 2C P2.4: each number also as its text rounds to double, in points
		if( !src.Parse1DMatrix( 3, planepts[0].ToFloatPtr(), points[0] ) ||
				!src.Parse1DMatrix( 3, planepts[1].ToFloatPtr(), points[1] ) ||
				!src.Parse1DMatrix( 3, planepts[2].ToFloatPtr(), points[2] ) )
		{
			src.Error( "idMapBrush::ParseValve220: unable to read brush side plane definition" );
			sides.DeleteContents( true );
			return NULL;
		}

		// backup source points
		side->planepts[0] = planepts[0];
		side->planepts[1] = planepts[1];
		side->planepts[2] = planepts[2];

		planepts[0] -= origin;
		planepts[1] -= origin;
		planepts[2] -= origin;

		side->plane.FromPoints( planepts[0], planepts[1], planepts[2] );

		//puncho start - Phase 2C P2.6: an axial side keeps no double points (Opus E NOTE 2): idBrushFrame::PlaneFromPoints
		// returns before it reads a point when the reader's plane is axial: the collision model's and the AAS's is this one,
		// degeneracies fixed (axial stays axial); dmap's is its plane set's match (an earlier side's within NORMAL_EPSILON)
		if( side->plane.Type() >= PLANETYPE_TRUEAXIAL )
		{
			side->SetPlanePointsDouble( points );	//puncho - Phase 2C P2.4: kept where float does not hold the text's value
		}
		//puncho end

		// read the material
		if( !src.ReadTokenOnLine( &token ) )
		{
			src.Error( "idMapBrush::ParseValve220: unable to read brush side material" );
			sides.DeleteContents( true );
			return NULL;
		}

		idToken matPrefix;
		idToken numberToken;
		if( token == "*" || token == "+" || token.type == TT_NUMBER )
		{
			// RB: try again for Quake 1 maps

			matPrefix = token;

			if( token == "+" )
			{
				if( !src.ReadTokenOnLine( &numberToken ) )
				{
					src.Error( "idMapBrush::ParseValve220: unable to read brush side material" );
					sides.DeleteContents( true );
					return NULL;
				}

				if( numberToken.type == TT_NUMBER )
				{
					if( !src.ReadTokenOnLine( &token ) )
					{
						src.Error( "idMapBrush::ParseValve220: unable to read brush side material" );
						sides.DeleteContents( true );
						return NULL;
					}
				}
			}
			else if( !src.ReadTokenOnLine( &token ) )
			{
				src.Error( "idMapBrush::ParseValve220: unable to read brush side material" );
				sides.DeleteContents( true );
				return NULL;
			}
		}

		// we have an implicit 'textures/' in the old format
		if( numberToken.type == TT_NUMBER )
		{
			side->material = "textures/" + numberToken + token;
		}
		else
		{
			side->material = "textures/" + token;
		}
		side->projection = idMapBrushSide::PROJECTION_VALVE220;

		for( int axis = 0; axis < 2; axis++ )
		{
			src.ExpectTokenString( "[" );

			for( int comp = 0; comp < 4; comp++ )
			{
				side->texValve[axis][comp] = src.ParseFloat();
			}

			src.ExpectTokenString( "]" );
		}

		// read the texture rotate and scale
		rotate = src.ParseFloat();

		scale[0] = src.ParseFloat();
		scale[1] = src.ParseFloat();

		/*
		RB: negative values seem to be valid and the q3map2 implementation in netradiant-custom is faulty
		if( scale[0] < idMath::FLOAT_EPSILON )
		{
			scale[0] = 1.0f;
		}
		if( scale[1] < idMath::FLOAT_EPSILON )
		{
			scale[1] = 1.0f;
		}
		*/

		side->texScale[0] = scale[0];
		side->texScale[1] = scale[1];

		side->texMat[0] = idVec3( 0.03125f, 0.0f, 0.0f );
		side->texMat[1] = idVec3( 0.0f, 0.03125f, 0.0f );
		side->origin = origin;

		// Q2 allowed override of default flags and values, but we don't any more
		if( src.ReadTokenOnLine( &token ) )
		{
			if( src.ReadTokenOnLine( &token ) )
			{
				if( src.ReadTokenOnLine( &token ) )
				{
				}
			}
		}
	}
	while( 1 );

	idMapBrush* brush = new( TAG_IDLIB ) idMapBrush();
	for( int i = 0; i < sides.Num(); i++ )
	{
		brush->AddSide( sides[i] );
	}

	brush->epairs = epairs;

	return brush;
}

/*
============
idMapBrush::Write
============
*/
bool idMapBrush::Write( idFile* fp, int primitiveNum, const idVec3& origin ) const
{
	int i;
	idMapBrushSide* side;

	fp->WriteFloatString( "// primitive %d\n{\n brushDef3\n {\n", primitiveNum );

	// write brush epairs
	for( i = 0; i < epairs.GetNumKeyVals(); i++ )
	{
		fp->WriteFloatString( "  \"%s\" \"%s\"\n", epairs.GetKeyVal( i )->GetKey().c_str(), epairs.GetKeyVal( i )->GetValue().c_str() );
	}

	// write brush sides
	for( i = 0; i < GetNumSides(); i++ )
	{
		side = GetSide( i );
		fp->WriteFloatString( "  ( %f %f %f %f ) ", side->plane[0], side->plane[1], side->plane[2], side->plane[3] );
		fp->WriteFloatString( "( ( %f %f %f ) ( %f %f %f ) ) \"%s\" 0 0 0\n",
							  side->texMat[0][0], side->texMat[0][1], side->texMat[0][2],
							  side->texMat[1][0], side->texMat[1][1], side->texMat[1][2],
							  side->material.c_str() );
	}

	fp->WriteFloatString( " }\n}\n" );

	return true;
}

/*
============
RB idMapBrush::WriteValve220
============
*/
bool idMapBrush::WriteValve220( idFile* fp, int primitiveNum, const idVec3& origin ) const
{
	int i;
	idMapBrushSide* side;

	fp->WriteFloatString( "// brush %d\n{\n", primitiveNum );

	// write brush epairs
	for( i = 0; i < epairs.GetNumKeyVals(); i++ )
	{
		fp->WriteFloatString( "  \"%s\" \"%s\"\n", epairs.GetKeyVal( i )->GetKey().c_str(), epairs.GetKeyVal( i )->GetValue().c_str() );
	}

	// write brush sides
	for( i = 0; i < GetNumSides(); i++ )
	{
		side = GetSide( i );
		fp->WriteFloatString( "( %f %f %f ) ( %f %f %f ) ( %f %f %f )",
							  side->planepts[0][0], side->planepts[0][1], side->planepts[0][2],
							  side->planepts[1][0], side->planepts[1][1], side->planepts[1][2],
							  side->planepts[2][0], side->planepts[2][1], side->planepts[2][2] );

		// strip off textures/
		if( idStr::Icmpn( side->material.c_str(), "textures/", 9 ) == 0 )
		{
			fp->WriteFloatString( " %s ", side->material.c_str() + 9 );
		}
		else
		{
			fp->WriteFloatString( " %s ", side->material.c_str() );
		}

		fp->WriteFloatString( "[ %f %f %f %f ] [ %f %f %f %f ] 0 %f %f 0 0 0\n",
							  side->texValve[0][0], side->texValve[0][1], side->texValve[0][2], side->texValve[0][3],
							  side->texValve[1][0], side->texValve[1][1], side->texValve[1][2], side->texValve[1][3],
							  side->texScale[0], side->texScale[1] );
	}

	fp->WriteFloatString( "}\n" );

	return true;
}

/*
============
RB idMapBrush::SetPlanePointsFromWindings
============
*/
void idMapBrush::SetPlanePointsFromWindings( const idVec3& origin, int entityNum, int primitiveNum )
{
	// fix degenerate planes
	idPlane* planes = ( idPlane* ) _alloca16( GetNumSides() * sizeof( planes[0] ) );
	for( int i = 0; i < GetNumSides(); i++ )
	{
		planes[i] = GetSide( i )->GetPlane();
		planes[i].FixDegeneracies( DEGENERATE_DIST_EPSILON );
	}

	idBounds bounds;
	bounds.Clear();

	idFixedWinding w;

	for( int i = 0; i < GetNumSides(); i++ )
	{
		idMapBrushSide* mapSide = GetSide( i );

		w.BaseForPlane( -planes[i] );

		if( !w.GetNumPoints() )
		{
			common->Printf( "Entity %i, Brush %i: base winding has no points\n", entityNum, primitiveNum );
			break;
		}

		// chop base plane by other brush planes
		for( int j = 0; j < GetNumSides() && w.GetNumPoints(); j++ )
		{
			if( i == j )
			{
				continue;
			}

			if( !w.ClipInPlace( -planes[j], 0 ) )
			{
				common->Printf( "Entity %i, Brush %i: no intersection with other brush plane\n", entityNum, primitiveNum );
				break;
			}
		}

		if( w.GetNumPoints() >= 3 )
		{
			// reverse order to invert normal
			mapSide->planepts[0] = w[2].ToVec3() + origin;
			mapSide->planepts[1] = w[1].ToVec3() + origin;
			mapSide->planepts[2] = w[0].ToVec3() + origin;
			mapSide->ClearPlanePointsDouble();	//puncho - Phase 2C P2.4: new points
		}

		// only used for debugging
		for( int j = 0; j < w.GetNumPoints(); j++ )
		{
			const idVec3& v = w[j].ToVec3();
			bounds.AddPoint( v );
		}
	}
}

/*
===============
idMapBrush::GetGeometryCRC
===============
*/
unsigned int idMapBrush::GetGeometryCRC() const
{
	int i, j;
	idMapBrushSide* mapSide;
	unsigned int crc;

	crc = 0;
	for( i = 0; i < GetNumSides(); i++ )
	{
		mapSide = GetSide( i );
		for( j = 0; j < 4; j++ )
		{
			crc ^= FloatCRC( mapSide->GetPlane()[j] );
		}
		crc ^= StringCRC( mapSide->GetMaterial() );
	}

	return crc;
}

/*
===============
idMapBrush::IsOriginBrush
===============
*/
bool idMapBrush::IsOriginBrush() const
{
	for( int i = 0; i < GetNumSides(); i++ )
	{
		const idMaterial* material = declManager->FindMaterial( sides[i]->GetMaterial() );
		if( material && material->GetContentFlags() & CONTENTS_ORIGIN )
		{
			return true;
		}
	}

	return false;
}

/*
================
idMapEntity::Parse
================
*/
idMapEntity* idMapEntity::Parse( idLexer& src, bool worldSpawn, int version )
{
	idToken	token;
	idMapEntity* mapEnt;
	idMapPatch* mapPatch;
	idMapBrush* mapBrush;
	// RB begin
	MapPolygonMesh* mapMesh;
	// RB end
	bool worldent;
	idVec3 origin;
	double v1, v2, v3;

	if( !src.ReadToken( &token ) )
	{
		return NULL;
	}

	if( token != "{" )
	{
		src.Error( "idMapEntity::Parse: { not found, found %s", token.c_str() );
		return NULL;
	}

	mapEnt = new( TAG_IDLIB ) idMapEntity();

	if( worldSpawn )
	{
		mapEnt->primitives.Resize( 1024, 256 );
	}

	origin.Zero();
	worldent = false;
	do
	{
		if( !src.ReadToken( &token ) )
		{
			src.Error( "idMapEntity::Parse: EOF without closing brace" );
			return NULL;
		}
		if( token == "}" )
		{
			break;
		}

		if( token == "{" )
		{
			// parse a brush or patch
			if( !src.ReadToken( &token ) )
			{
				src.Error( "idMapEntity::Parse: unexpected EOF" );
				return NULL;
			}

			if( worldent )
			{
				origin.Zero();
			}

			// if is it a brush: brush, brushDef, brushDef2, brushDef3
			if( token.Icmpn( "brush", 5 ) == 0 )
			{
				mapBrush = idMapBrush::Parse( src, origin, ( !token.Icmp( "brushDef2" ) || !token.Icmp( "brushDef3" ) ), version );
				if( !mapBrush )
				{
					return NULL;
				}
				mapEnt->AddPrimitive( mapBrush );
			}
			// if is it a patch: patchDef2, patchDef3
			else if( token.Icmpn( "patch", 5 ) == 0 )
			{
				mapPatch = idMapPatch::Parse( src, origin, !token.Icmp( "patchDef3" ), version );
				if( !mapPatch )
				{
					return NULL;
				}
				mapEnt->AddPrimitive( mapPatch );
			}
			// RB: new mesh primitive with ngons
			else if( token.Icmpn( "mesh", 4 ) == 0 )
			{
				mapMesh = MapPolygonMesh::Parse( src, origin, version );
				if( !mapMesh )
				{
					return NULL;
				}
				mapEnt->AddPrimitive( mapMesh );
			}
			// RB end
			// assume it's a brush in Valve 220 style from TrenchBroom
			else
			{
				src.UnreadToken( &token );
				mapBrush = idMapBrush::ParseValve220( src, origin );
				if( !mapBrush )
				{
					return NULL;
				}
				mapEnt->AddPrimitive( mapBrush );
			}
		}
		else
		{
			idStr key, value;

			// parse a key / value pair
			key = token;
			src.ReadTokenOnLine( &token );
			value = token;

			// strip trailing spaces that sometimes get accidentally
			// added in the editor
			value.StripTrailingWhitespace();
			key.StripTrailingWhitespace();

			mapEnt->epairs.Set( key, value );

			if( !idStr::Icmp( key, "origin" ) )
			{
				// scanf into doubles, then assign, so it is idVec size independent
				v1 = v2 = v3 = 0;
				sscanf( value, "%lf %lf %lf", &v1, &v2, &v3 );
				origin.x = v1;
				origin.y = v2;
				origin.z = v3;
			}
			else if( !idStr::Icmp( key, "classname" ) && !idStr::Icmp( value, "worldspawn" ) )
			{
				worldent = true;
			}
		}
	}
	while( 1 );

	if( version == 220 )
	{
		mapEnt->CalculateBrushOrigin();
	}

	return mapEnt;
}

/*
============
idMapEntity::Write
============
*/
bool idMapEntity::Write( idFile* fp, int entityNum, bool valve220 ) const
{
	int i;
	idMapPrimitive* mapPrim;
	idVec3 origin;

	fp->WriteFloatString( "// entity %d\n{\n", entityNum );

	// write entity epairs
	for( i = 0; i < epairs.GetNumKeyVals(); i++ )
	{
		fp->WriteFloatString( "\"%s\" \"%s\"\n", epairs.GetKeyVal( i )->GetKey().c_str(), epairs.GetKeyVal( i )->GetValue().c_str() );
	}

	// the primitives are relative to the "origin" key alone: a Valve 220 originOffset is not taken out of
	// patches or meshes on parse, so it must not be added on write; ConvertToValve220Format bakes the key
	// into the patches when it replaces it by an origin brush
	origin = epairs.GetVector( "origin", "0 0 0" );

	// write pritimives
	for( i = 0; i < GetNumPrimitives(); i++ )
	{
		mapPrim = GetPrimitive( i );

		switch( mapPrim->GetType() )
		{
			case idMapPrimitive::TYPE_BRUSH:
				if( valve220 )
				{
					static_cast<idMapBrush*>( mapPrim )->WriteValve220( fp, i, origin );
				}
				else
				{
					static_cast<idMapBrush*>( mapPrim )->Write( fp, i, origin );
				}
				break;
			case idMapPrimitive::TYPE_PATCH:
				static_cast<idMapPatch*>( mapPrim )->Write( fp, i, origin );
				break;
			// RB begin
			case idMapPrimitive::TYPE_MESH:
				static_cast<MapPolygonMesh*>( mapPrim )->Write( fp, i, origin );
				break;
				// RB end
		}
	}

	fp->WriteFloatString( "}\n" );

	return true;
}

// RB begin
bool idMapEntity::WriteJSON( idFile* fp, int entityNum, int numEntities ) const
{
	idVec3 origin;

	fp->WriteFloatString( "\t\t{\n\t\t\t\"entity\": \"%d\",\n", entityNum );

	idStr key;
	idStr value;

	for( int i = 0; i < epairs.GetNumKeyVals(); i++ )
	{
		key = epairs.GetKeyVal( i )->GetKey();

		key.ReplaceChar( '\t', ' ' );

		value = epairs.GetKeyVal( i )->GetValue();
		value.BackSlashesToSlashes();

		fp->WriteFloatString( "\t\t\t\"%s\": \"%s\"%s\n", key.c_str(), value.c_str(), ( ( i == ( epairs.GetNumKeyVals() - 1 ) ) && !GetNumPrimitives() ) ? "" : "," );
	}

	epairs.GetVector( "origin", "0 0 0", origin );

	// write pritimives
	if( GetNumPrimitives() )
	{
		fp->WriteFloatString( "\t\t\t\"primitives\":\n\t\t\t[\n" );
	}

	int numPrimitives = GetNumPrimitives();
	for( int i = 0; i < numPrimitives; i++ )
	{
		idMapPrimitive* mapPrim = GetPrimitive( i );

		switch( mapPrim->GetType() )
		{
#if 0
			case idMapPrimitive::TYPE_BRUSH:
				static_cast<idMapBrush*>( mapPrim )->Write( fp, i, origin );
				break;
			case idMapPrimitive::TYPE_PATCH:
				static_cast<idMapPatch*>( mapPrim )->Write( fp, i, origin );
				break;
#endif
			case idMapPrimitive::TYPE_MESH:
				static_cast<MapPolygonMesh*>( mapPrim )->WriteJSON( fp, i, origin );
				break;

			default:
				continue;
		}

		// find next mesh primitive
		idMapPrimitive* nextPrim = NULL;
		for( int j = i + 1; j < numPrimitives; j++ )
		{
			nextPrim = GetPrimitive( j );
			if( nextPrim->GetType() == idMapPrimitive::TYPE_MESH )
			{
				break;
			}
		}


		if( nextPrim && ( nextPrim->GetType() == idMapPrimitive::TYPE_MESH ) )
		{
			fp->WriteFloatString( ",\n" );
		}
		else
		{
			fp->WriteFloatString( "\n" );
		}
	}

	if( GetNumPrimitives() )
	{
		fp->WriteFloatString( "\t\t\t]\n" );
	}

	fp->WriteFloatString( "\t\t}%s\n", ( entityNum == ( numEntities - 1 ) ) ? "" : "," );

	return true;
}

idMapEntity* idMapEntity::ParseJSON( idLexer& src )
{
	idToken	token;
	idMapEntity* mapEnt;
	//idMapPatch* mapPatch;
	//idMapBrush* mapBrush;
	// RB begin
	MapPolygonMesh* mapMesh;
	// RB end
	bool worldent;
	idVec3 origin;
	double v1, v2, v3;

	if( !src.ReadToken( &token ) )
	{
		return NULL;
	}

	if( token == "]" )
	{
		return NULL;
	}

	if( token == "," )
	{
		if( !src.ReadToken( &token ) )
		{
			return NULL;
		}
	}

	if( token != "{" )
	{
		src.Error( "idMapEntity::ParseJSON: { not found, found %s", token.c_str() );
		return NULL;
	}

	mapEnt = new idMapEntity();

	/*
	if( worldSpawn )
	{
		mapEnt->primitives.Resize( 1024, 256 );
	}
	*/

	origin.Zero();
	worldent = false;
	do
	{
		if( !src.ReadToken( &token ) )
		{
			src.Error( "idMapEntity::ParseJSON: EOF without closing brace" );
			return NULL;
		}

		if( token == "}" )
		{
			break;
		}

		if( token == "," )
		{
			continue;
		}

		// RB: new mesh primitive with ngons
		if( token == "primitives" )
		{
			if( !src.ExpectTokenString( ":" ) )
			{
				delete mapEnt;
				src.Error( "idMapEntity::ParseJSON: expected : for primitives" );
				return NULL;
			}

			if( !src.ExpectTokenString( "[" ) )
			{
				delete mapEnt;
				src.Error( "idMapEntity::ParseJSON: expected [ for primitives" );
				return NULL;
			}

			while( true )
			{
				if( !src.ReadToken( &token ) )
				{
					src.Error( "idMapEntity::ParseJSON: EOF without closing brace" );
					return NULL;
				}

				if( token == "]" )
				{
					break;
				}

				if( token == "," )
				{
					continue;
				}

				if( token == "{" )
				{
					mapMesh = MapPolygonMesh::ParseJSON( src );
					if( !mapMesh )
					{
						break;
					}

					mapEnt->AddPrimitive( mapMesh );
				}
			}
		}
		else
		{
			idStr key, value;

			// parse a key / value pair
			key = token;

			if( !src.ReadToken( &token ) )
			{
				src.Error( "idMapEntity::ParseJSON: EOF without closing brace" );
				delete mapEnt;
				return NULL;
			}

			if( token != ":" )
			{
				delete mapEnt;
				return NULL;
			}

			src.ReadTokenOnLine( &token );
			value = token;

			// strip trailing spaces that sometimes get accidentally
			// added in the editor
			value.StripTrailingWhitespace();
			key.StripTrailingWhitespace();

			mapEnt->epairs.Set( key, value );

			if( !idStr::Icmp( key, "origin" ) )
			{
				// scanf into doubles, then assign, so it is idVec size independent
				v1 = v2 = v3 = 0;
				sscanf( value, "%lf %lf %lf", &v1, &v2, &v3 );
				origin.x = v1;
				origin.y = v2;
				origin.z = v3;
			}
			else if( !idStr::Icmp( key, "classname" ) && !idStr::Icmp( value, "worldspawn" ) )
			{
				worldent = true;
			}
		}
	}
	while( 1 );

	return mapEnt;
}
// RB end

/*
===============
idMapEntity::RemovePrimitiveData
===============
*/
void idMapEntity::RemovePrimitiveData()
{
	primitives.DeleteContents( true );
}

/*
===============
idMapEntity::MovePrimitivesTo

Transfers ownership of this entity's primitives to dest without deleting them,
leaving this entity with none. Used to fold a func_emissive panel's brushes,
patches and meshes into worldspawn so the .cm and .proc agree with dmap's.
===============
*/
void idMapEntity::MovePrimitivesTo( idMapEntity* dest )
{
	if( dest == NULL || dest == this || primitives.Num() == 0 )
	{
		return;
	}
	dest->primitives.Append( primitives );
	primitives.Clear();
}

/*
===============
idMapEntity::GetGeometryCRC
===============
*/
unsigned int idMapEntity::GetGeometryCRC() const
{
	unsigned int crc;
	idMapPrimitive*	mapPrim;

	crc = 0;
	for( int i = 0; i < GetNumPrimitives(); i++ )
	{
		mapPrim = GetPrimitive( i );

		switch( mapPrim->GetType() )
		{
			case idMapPrimitive::TYPE_BRUSH:
				crc ^= static_cast<idMapBrush*>( mapPrim )->GetGeometryCRC();
				break;
			case idMapPrimitive::TYPE_PATCH:
				crc ^= static_cast<idMapPatch*>( mapPrim )->GetGeometryCRC();
				break;

			// RB begin
			case idMapPrimitive::TYPE_MESH:
				crc ^= static_cast<MapPolygonMesh*>( mapPrim )->GetGeometryCRC();
				break;
				// RB end
		}
	}

	return crc;
}

/*
===============
idMapEntity::GetEmissivePanelCRC

Order-sensitive hash over primitives for func_emissive matching (avoids XOR self-cancellation on duplicate geometry)
without modifying idMapEntity::GetGeometryCRC().
===============
*/
unsigned int idMapEntity::GetEmissivePanelCRC() const
{
	unsigned int crc;
	CRC32_InitChecksum( crc );

	const int numPrims = LittleLong( GetNumPrimitives() );
	CRC32_UpdateChecksum( crc, &numPrims, sizeof( numPrims ) );

	for( int i = 0; i < GetNumPrimitives(); i++ )
	{
		const idMapPrimitive* mapPrim = GetPrimitive( i );
		const int type = LittleLong( mapPrim->GetType() );
		unsigned int pCrc = 0;
		switch( mapPrim->GetType() )
		{
			case idMapPrimitive::TYPE_BRUSH:
				pCrc = static_cast<const idMapBrush*>( mapPrim )->GetGeometryCRC();
				break;
			case idMapPrimitive::TYPE_PATCH:
				pCrc = static_cast<const idMapPatch*>( mapPrim )->GetGeometryCRC();
				break;
			case idMapPrimitive::TYPE_MESH:
				pCrc = static_cast<const MapPolygonMesh*>( mapPrim )->GetGeometryCRC();
				break;
		}
		pCrc = LittleLong( pCrc );
		CRC32_UpdateChecksum( crc, &type, sizeof( type ) );
		CRC32_UpdateChecksum( crc, &pCrc, sizeof( pCrc ) );
	}

	CRC32_FinishChecksum( crc );
	return crc;
}

/*
===============
Admer

idMapEntity::CalculateBrushOrigin
===============
*/
void idMapEntity::CalculateBrushOrigin()
{
	// Collect the origin brushes
	idList<idMapBrush*> originBrushes;
	for( int i = 0; i < primitives.Num(); i++ )
	{
		if( primitives[i]->GetType() == idMapPrimitive::TYPE_BRUSH )
		{
			idMapBrush* brush = static_cast<idMapBrush*>( primitives[i] );
			if( brush->IsOriginBrush() )
			{
				originBrushes.Append( brush );
			}
		}
	}

	if( !originBrushes.Num() )
	{
		return;
	}

	// Accumulate and average the origin brushes centres
	for( int i = 0; i < originBrushes.Num(); i++ )
	{
		MapPolygonMesh mesh;
		idBounds bounds;

		mesh.ConvertFromBrush( originBrushes[i], 0, 0 );
		mesh.GetBounds( bounds );

		originOffset += bounds.GetCenter();
	}

	originOffset /= static_cast<float>( originBrushes.Num() );
}

static bool LayerHoldsPatch( const char* mapName, int layer );	//puncho - MP-A5 (K41)

/*
===============
idMapFile::Parse
===============
*/
bool idMapFile::Parse( const char* filename, bool ignoreRegion, bool osPath, bool ignoreExtraEnts, int patchLayerLimit, bool layerEntitiesCRCs )
{
	idList<char> layerText;		//puncho - MP-A5 (K41): a patch's text read from one layer; outlives src
	// no string concatenation for epairs and allow path names for materials
	idLexer src( LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );
	idToken token;
	idStr fullName;
	idMapEntity* mapEnt;
	int i, j, k;

	idStr extension;
	name = filename;
	name.StripFileExtension();
	name.StripFileExtension(); // RB: there might be .map.map
	fullName = name;
	hasPrimitiveData = false;

	//puncho start - MP-A5 (K21a): with layers the form served from the highest layer is read, so a mod's .map replaces
	// a lower layer's .json or glTF; the json > glb > gltf > map order breaks ties inside one layer only
	const char* servedForm = NULL;
	if( readLayer < 0 && !osPath && idLib::fileSystem->GetNumLayers() > 1 )
	{
		// P1-M2: a top-level merging parse lists the layers afresh, so a map file or a patch added to or removed from a
		// layer since the last query serves, and merges, as a fresh process would
		if( !ignoreExtraEnts )
		{
			idLib::fileSystem->ClearLayerSets();
		}
		static const char* forms[] = { "json", "glb", "gltf", "map" };
		int servedLayer = -1;
		for( int form = ignoreRegion ? 1 : 0; form < 4; form++ )
		{
			fullName.SetFileExtension( forms[form] );
			const int layer = idLib::fileSystem->GetFileLayer( fullName );
			if( layer > servedLayer )
			{
				servedLayer = layer;
				servedForm = forms[form];
			}
		}
	}
	//puncho end

	bool isJSON = false;
	if( !ignoreRegion && ( servedForm == NULL || idStr::Cmp( servedForm, "json" ) == 0 ) )	//puncho - MP-A5 (K21a)
	{
		// RB: try loading a .json file first
		fullName.SetFileExtension( "json" );
		if( readLayer >= 0 )	//puncho - MP-A5 (K41): a patch reads its own layer's copy, never the served one
		{
			LoadLayerSource( src, fullName, layerText );
		}
		else
		{
			src.LoadFile( fullName, osPath );
		}

		if( src.IsLoaded() )
		{
			isJSON = true;
		}
	}

	bool isGTLF = false;
	if( !src.IsLoaded() && readLayer < 0 )	//puncho - MP-A5 (K41): a patch is a .map or a .json
	{
		// HVG: try loading a .gltf/glb second
		fullName.SetFileExtension( "glb" );
		isGTLF = ( servedForm == NULL || idStr::Cmp( servedForm, "glb" ) == 0 ) && src.LoadFile( fullName, osPath );	//puncho - MP-A5 (K21a)
		if( !isGTLF )
		{
			fullName.SetFileExtension( "gltf" );
			isGTLF = ( servedForm == NULL || idStr::Cmp( servedForm, "gltf" ) == 0 ) && src.LoadFile( fullName, osPath );	//puncho - MP-A5 (K21a)
		}
	}

	if( !src.IsLoaded() && ( servedForm == NULL || idStr::Cmp( servedForm, "map" ) == 0 ) )	//puncho - MP-A5 (K21a)
	{
		// now try a .map file
		fullName.SetFileExtension( "map" );
		if( readLayer >= 0 )	//puncho - MP-A5 (K41)
		{
			LoadLayerSource( src, fullName, layerText );
		}
		else
		{
			src.LoadFile( fullName, osPath );
		}
		if( !src.IsLoaded() )
		{
			// didn't get anything at all
			return false;
		}
	}
	if( !src.IsLoaded() )	//puncho - MP-A5 (K21a): the served form could not be read after all
	{
		return false;
	}
	sourceName = fullName;	//puncho - MP-A5 (K41a)
	entityLines.Clear();
	groupsFolded = false;
	layerEntitiesCRC.Clear();	//puncho - content check (P1-A3b, K38): filled only by a merge through the layers
	relightMerged = -1;		// TRACK J ( WP-J22 )
	relightSkipped = 0;

	version = OLD_MAP_VERSION;
	fileTime = src.GetFileTime();
	entities.DeleteContents( true );

	if( !isGTLF && !src.ReadToken( &token ) )
	{
		return false;
	}

	if( isJSON )
	{
		while( true )
		{
			if( !src.ReadToken( &token ) )
			{
				break;
			}

			if( token == "entities" )
			{
				if( !src.ReadToken( &token ) )
				{
					return false;
				}

				if( token != ":" )
				{
					src.Error( "idMapFile::Parse: : not found, found %s", token.c_str() );
					return false;
				}

				if( !src.ReadToken( &token ) )
				{
					return false;
				}

				if( token != "[" )
				{
					src.Error( "idMapFile::Parse: [ not found, found %s", token.c_str() );
					return false;
				}

				while( true )
				{
					//puncho start - MP-A5 (K41b): a patch keeps each entity's line for the merge log
					int line = 0;
					if( readLayer >= 0 && src.ReadToken( &token ) )
					{
						line = src.GetLineNum();
						src.UnreadToken( &token );
					}
					//puncho end
					mapEnt = idMapEntity::ParseJSON( src );
					if( !mapEnt )
					{
						break;
					}
					entities.Append( mapEnt );
					entityLines.Append( line );	//puncho - MP-A5 (K41b)
				}
			}
		}

		// move world spawn to first place if it was written by Python's JSON serializer
		if( entities.Num() > 0 && ( idStr::Icmp( entities[0]->epairs.GetString( "classname" ), "worldspawn" ) != 0 ) )
		{
			for( int i = 1; i < entities.Num(); i++ )
			{
				if( idStr::Icmp( entities[i]->epairs.GetString( "classname" ), "worldspawn" ) == 0 )
				{
					idMapEntity* tmp = entities[0];
					entities[0] = entities[i];
					entities[i] = tmp;
					break;
				}
			}
		}
	}
	else if( isGTLF )
	{
		gltfFormat = true;

		GLTF_Parser gltf;
		gltf.Load( fullName );
		idMapEntity::GetEntities( gltf.currentAsset, entities, gltf.currentAsset->GetSceneId( gltf_MapSceneName.GetString() ) );
	}
	else
	{
		if( token == "Version" )
		{
			src.ReadTokenOnLine( &token );
			version = token.GetIntValue();
		}
		else
		{
			// Valve 220 format and idMapEntity::Parse will expect {
			src.UnreadToken( &token );
			valve220Format = true;
			version = 220;
		}

		while( 1 )
		{
			//puncho start - MP-A5 (K41b): a patch keeps each entity's line for the merge log
			int line = 0;
			if( readLayer >= 0 && src.ReadToken( &token ) )
			{
				line = src.GetLineNum();
				src.UnreadToken( &token );
			}
			//puncho end
			mapEnt = idMapEntity::Parse( src, ( entities.Num() == 0 ), version );
			if( !mapEnt )
			{
				break;
			}
			entities.Append( mapEnt );
			entityLines.Append( line );	//puncho - MP-A5 (K41b)
		}
	}

	SetGeometryCRC();

	// if the map has a worldspawn
	if( entities.Num() )
	{
		// "removeEntities" "classname" can be set in the worldspawn to remove all entities with the given classname
		const idKeyValue* removeEntities = entities[0]->epairs.MatchPrefix( "removeEntities", NULL );
		while( removeEntities )
		{
			RemoveEntities( removeEntities->GetValue() );
			removeEntities = entities[0]->epairs.MatchPrefix( "removeEntities", removeEntities );
		}

		// "overrideMaterial" "material" can be set in the worldspawn to reset all materials
		idStr material;
		if( entities[0]->epairs.GetString( "overrideMaterial", "", material ) )
		{
			for( i = 0; i < entities.Num(); i++ )
			{
				mapEnt = entities[i];
				for( j = 0; j < mapEnt->GetNumPrimitives(); j++ )
				{
					idMapPrimitive* mapPrimitive = mapEnt->GetPrimitive( j );
					switch( mapPrimitive->GetType() )
					{
						case idMapPrimitive::TYPE_BRUSH:
						{
							idMapBrush* mapBrush = static_cast<idMapBrush*>( mapPrimitive );
							for( k = 0; k < mapBrush->GetNumSides(); k++ )
							{
								mapBrush->GetSide( k )->SetMaterial( material );
							}
							break;
						}
						case idMapPrimitive::TYPE_PATCH:
						{
							static_cast<idMapPatch*>( mapPrimitive )->SetMaterial( material );
							break;
						}
					}
				}
			}
		}

		// force all entities to have a name key/value pair
		if( entities[0]->epairs.GetBool( "forceEntityNames" ) )
		{
			for( i = 1; i < entities.Num(); i++ )
			{
				mapEnt = entities[i];
				if( !mapEnt->epairs.FindKey( "name" ) )
				{
					mapEnt->epairs.Set( "name", va( "%s%d", mapEnt->epairs.GetString( "classname", "forcedName" ), i ) );
				}
			}
		}

		// move the primitives of any func_group entities to the worldspawn

		// RB: TrenchBroom interop - especially those created by TrenchBroom and
		// they also won't be spawned by the gamecode
		if( entities[0]->epairs.GetBool( "moveFuncGroups" ) || valve220Format )
		{
			for( i = 1; i < entities.Num(); i++ )
			{
				mapEnt = entities[i];
				if( idStr::Icmp( mapEnt->epairs.GetString( "classname" ), "func_group" ) == 0 )
				{
					groupsFolded = groupsFolded || mapEnt->primitives.Num() > 0;
					entities[0]->primitives.Append( mapEnt->primitives );
					mapEnt->primitives.Clear();
				}
			}
		}
	}

	if( valve220Format )
	{
		// it might be possible that the level designer missed to set the name/model keys to be protected
		// so the game code would fail to load the map because entities have then the same name
		FixDuplicatedNamesInGroupInstances();
	}

	// RB: <name>_extra_ents.map allows to add and override existing entities
	if( !ignoreExtraEnts )
	{
		//puncho start - MP-A5 (K41): every layer's patch applies, lowest layer first, so a later layer's keys override
		// and its unmatched entities append. Each patch is parsed with ignoreExtraEnts. An os path keeps the old single
		// file. The game, dmap and the AAS compiler all get the merged map, since all three parse through here.
		fullName = name;
		fullName += "_extra_ents";
		patchLog.Clear();
		patchEntities.Clear();	// P1-m3
		if( osPath )
		{
			idMapFile extrasMap;
			if( extrasMap.Parse( fullName, ignoreRegion, osPath, true ) )
			{
				MergePatch( extrasMap, -1 );
			}
		}
		else
		{
			const int numLayers = idLib::fileSystem->GetNumLayers();
			const int lastLayer = ( patchLayerLimit >= 0 && patchLayerLimit < numLayers ) ? patchLayerLimit : numLayers;
			// patches apply from the layer that serves the map file up: a lower layer's patch was written against a map
			// that a higher layer replaces whole, so it is skipped and logged
			const int mapLayer = ( numLayers > 1 ) ? Max( idLib::fileSystem->GetFileLayer( sourceName ), 0 ) : 0;

			// content check (P1-A3b, K38): each layer's part, taken before the merge: the served map file's entities
			// count for the layer that serves it, and each patch for its own layer. A shadowed copy is never read.
			// Only multiplayer's content check reads them, so only a load that asks pays for the walk
			if( layerEntitiesCRCs )
			{
				const unsigned int mapEntitiesCRC = GetEntitiesCRC();
				layerEntitiesCRC.SetNum( numLayers );
				for( int layer = 0; layer < numLayers; layer++ )
				{
					CRC32_InitChecksum( layerEntitiesCRC[layer] );
					if( layer == mapLayer )
					{
						const unsigned int crc = LittleLong( mapEntitiesCRC );
						CRC32_UpdateChecksum( layerEntitiesCRC[layer], &crc, sizeof( crc ) );
					}
				}
			}

			// TRACK J ( WP-J22 ): with g_relight 1 the relight patch of the layer that serves the map merges first, so every layer's
			// _extra_ents ( hand edits, mods ) wins over it; merge-only, so a light it names that the map lacks is skipped, never
			// appended. A mod that serves the map whole serves no relight patch of base's. It is below a writer's patch limit
			// whenever the serving layer is ( WriteLevelEdits diffs the edits over it ), and it is part of the serving layer's digest
			if( ( patchLayerLimit < 0 || mapLayer <= patchLayerLimit ) && RelightWanted() && RelightPatchExists( name, mapLayer ) )
			{
				idMapFile relightMap;
				relightMap.readLayer = mapLayer;
				// the .map only ( ignoreRegion: no .reg or .json form is looked for )
				if( relightMap.Parse( name + "_relight", true, false, true ) )
				{
					if( layerEntitiesCRCs )
					{
						const unsigned int crc = LittleLong( relightMap.GetEntitiesCRC() );
						CRC32_UpdateChecksum( layerEntitiesCRC[mapLayer], &crc, sizeof( crc ) );
					}
					MergePatch( relightMap, mapLayer, true );
					relightFileTime = relightMap.GetFileTime();
				}
			}
			// TRACK J end

			for( int layer = 0; layer < lastLayer; layer++ )
			{
				if( layer < mapLayer )
				{
					if( LayerHoldsPatch( name, layer ) )
					{
						patchLog.Append( va( "%s %s_extra_ents: skipped; %s serves %s whole above it", idLib::fileSystem->GetLayerName( layer ), name.c_str(), idLib::fileSystem->GetLayerName( mapLayer ), sourceName.c_str() ) );
						idLib::Printf( "map patch: %s\n", patchLog[ patchLog.Num() - 1 ].c_str() );
					}
					continue;
				}
				idMapFile extrasMap;
				extrasMap.readLayer = layer;
				if( extrasMap.Parse( fullName, ignoreRegion, false, true ) )
				{
					if( layerEntitiesCRCs )
					{
						const unsigned int crc = LittleLong( extrasMap.GetEntitiesCRC() );
						CRC32_UpdateChecksum( layerEntitiesCRC[layer], &crc, sizeof( crc ) );
					}
					MergePatch( extrasMap, layer );
				}
			}

			if( layerEntitiesCRCs )
			{
				for( int layer = 0; layer < numLayers; layer++ )
				{
					CRC32_FinishChecksum( layerEntitiesCRC[layer] );
				}
			}
		}
		//puncho end
		SetEntityIdentity();
	}

	hasPrimitiveData = true;
	return true;
}

//puncho start - MP-A5 (K41, K41a, K41b)
/*
===============
idMapFile::LoadLayerSource

Loads readLayer's own copy of fileName into src; text holds it for as long as src reads it
===============
*/
bool idMapFile::LoadLayerSource( idLexer& src, const char* fileName, idList<char>& text )
{
	idFile* f = idLib::fileSystem->OpenFileReadFromLayer( fileName, readLayer );
	if( f == NULL )
	{
		return false;
	}
	const int length = f->Length();
	//puncho start - P2b.3.1b: never parse an incomplete byte stream
	if( length < 0 )
	{
		idLib::fileSystem->CloseFile( f );
		idLib::Error( "idMapFile::LoadLayerSource: length failed for %s", fileName );
		return false;
	}
	text.SetNum( length + 1 );
	const int bytesRead = f->Read( text.Ptr(), length );
	if( bytesRead != length )
	{
		idLib::fileSystem->CloseFile( f );
		idLib::Error( "idMapFile::LoadLayerSource: read failed for %s", fileName );
		return false;
	}
	//puncho end - P2b.3.1b
	text[length] = '\0';
	fileTime = f->Timestamp();
	idLib::fileSystem->CloseFile( f );
	return src.LoadMemory( text.Ptr(), length, fileName ) != 0;
}

/*
===============
idMapFile::MergePatch

Applies one layer's patch: a named entity overrides keys on the map entity of that name (an empty value deletes the
key), anything else appends, and a worldspawn patch is skipped. The merge log keeps each appended or skipped entity
with its file:line, since a misspelled name appends a second entity silently. Mechanism only (P1-m3): every patch
entity is recorded with what it did (GetPatchEntities), and policy over the records, such as the use_aas advice of
idGameLocal::SpawnMapEntities, is the caller's.
TRACK J ( WP-J22 ): mergeOnly ( the relight patch ) appends nothing: an entity the map has no entity of its name for is
skipped and warned, and the counts are kept for GetRelightMerged and GetRelightSkipped.
===============
*/
void idMapFile::MergePatch( const idMapFile& patch, int layer, bool mergeOnly )
{
	const char* layerName = ( layer >= 0 ) ? idLib::fileSystem->GetLayerName( layer ) : "os path";
	const int firstLogLine = patchLog.Num();
	// base's own patches (the retail env probes) merge silently unless developer is set; a mod's are logged entity by
	// entity
	const bool developer = idLib::cvarSystem->GetCVarBool( "developer" );
	const bool logEntities = ( layer > 0 || developer );
	int numMerged = 0;
	int numAppended = 0;
	int numSkipped = 0;
	int numChanged = 0;
	for( int i = 0; i < patch.entities.Num(); i++ )
	{
		const idMapEntity* extraEnt = patch.entities[i];
		const int line = ( i < patch.entityLines.Num() ) ? patch.entityLines[i] : 0;
		const char* classname = extraEnt->epairs.GetString( "classname", "no classname" );
		idMapEntity* mapEnt = NULL;
		// TRACK J ( WP-J22 ): a relight patch's entities are not merge records ( dmap's acoustic test and the use_aas advice read
		// those as the patches' ); its counts are GetRelightMerged and GetRelightSkipped
		mapPatchEntity_t relightRecord;
		mapPatchEntity_t& record = mergeOnly ? relightRecord : patchEntities.Alloc();	// P1-m3
		// TRACK J end
		record.layer = layer;
		record.file = patch.sourceName;
		record.line = line;

		const idKeyValue* kv = extraEnt->epairs.FindKey( "name" );
		if( kv && kv->GetValue().Length() )
		{
			mapEnt = FindEntity( kv->GetValue().c_str() );
			if( mapEnt && mergeOnly )
			{
				// the patch holds this light as relightMap converted it: one edited in the map since keeps the edit
				const idKeyValue* source = extraEnt->epairs.FindKey( RELIGHT_SOURCE_KEY );
				if( source != NULL && ( unsigned int )strtoul( source->GetValue(), NULL, 16 ) != GetRelightSourceCRC( mapEnt->epairs ) )
				{
					numChanged++;
					continue;
				}
			}
			if( mapEnt )
			{
				// allow override old settings
				for( int j = 0; j < extraEnt->epairs.GetNumKeyVals(); j++ )
				{
					const idKeyValue* kv2 = extraEnt->epairs.GetKeyVal( j );
					const char* key = kv2->GetKey();
					const char* val = kv2->GetValue();

					if( idStr::Icmp( key, "name" ) != 0 && !( mergeOnly && idStr::Icmp( key, RELIGHT_SOURCE_KEY ) == 0 ) )
					{
						// DG: if val is "", delete key from the entity
						//     => same behavior as EntityChangeSpawnArgs()
						if( val[0] == '\0' )
						{
							mapEnt->epairs.Delete( key );
						}
						else
						{
							mapEnt->epairs.Set( key, val );
						}
					}
				}
				numMerged++;
				record.entity = entities.FindIndex( mapEnt );
				record.result = MAP_PATCH_MERGED;
			}
		}

		// TRACK J ( WP-J22 ): the relight patch only changes keys of the map's own entities; a name the map lacks ( misspelled,
		// or a light deleted from the map ) is skipped and warned, every time, whatever the layer
		if( mapEnt == NULL && mergeOnly )
		{
			numSkipped++;
			record.entity = -1;
			record.result = MAP_PATCH_SKIPPED;
			patchLog.Append( va( "%s %s:%d: skipped '%s' (%s): %s has no entity of that name, and a relight patch appends nothing", layerName, patch.sourceName.c_str(), line,
								 ( kv != NULL ) ? kv->GetValue().c_str() : "", classname, name.c_str() ) );
			idLib::Warning( "relight: %s", patchLog[ patchLog.Num() - 1 ].c_str() );
			continue;
		}
		// TRACK J end

		if( mapEnt == NULL )
		{
			// entity wasn't found so add new one
			if( idStr::Icmp( classname, "worldspawn" ) != 0 )
			{
				mapEnt = new( TAG_SYSTEM ) idMapEntity();
				entities.Append( mapEnt );

				// don't grab brushes or polys
				mapEnt->epairs.Copy( extraEnt->epairs );
				numAppended++;
				record.entity = entities.Num() - 1;
				record.result = MAP_PATCH_APPENDED;
				if( logEntities && kv && kv->GetValue().Length() )
				{
					patchLog.Append( va( "%s %s:%d: appended '%s' (%s): %s has no entity of that name", layerName, patch.sourceName.c_str(), line, kv->GetValue().c_str(), classname, name.c_str() ) );
				}
				else if( logEntities )
				{
					patchLog.Append( va( "%s %s:%d: appended an unnamed %s", layerName, patch.sourceName.c_str(), line, classname ) );
				}
			}
			else
			{
				numSkipped++;
				record.entity = -1;
				record.result = MAP_PATCH_SKIPPED;
				if( logEntities )
				{
					patchLog.Append( va( "%s %s:%d: skipped a worldspawn patch; a patch cannot address worldspawn", layerName, patch.sourceName.c_str(), line ) );
				}
			}
		}
	}

	// TRACK J ( WP-J22 ): a relight merge always prints its counts ( gate 1 reads them ), and its skips were warned above
	if( mergeOnly )
	{
		relightMerged = numMerged;
		relightSkipped = numSkipped;
		idLib::Printf( "relight patch %s from %s: %d merged, %d skipped\n", patch.sourceName.c_str(), layerName, numMerged, numSkipped );
		if( numChanged > 0 )
		{
			idLib::Warning( "%d light(s) of %s.map were edited since %s was made and are as the map has them: relightMap %s converts them", numChanged, name.c_str(), patch.sourceName.c_str(), name.c_str() );
		}
		return;
	}
	// TRACK J end
	if( idLib::fileSystem->GetNumLayers() > 1 || developer )
	{
		idLib::Printf( "map patch %s from %s: %d merged, %d appended, %d skipped\n", patch.sourceName.c_str(), layerName, numMerged, numAppended, numSkipped );
	}
	for( int i = firstLogLine; i < patchLog.Num(); i++ )
	{
		idLib::Printf( "  %s\n", patchLog[i].c_str() );
	}
}

/*
===============
LayerHoldsPatch
===============
*/
static bool LayerHoldsPatch( const char* mapName, int layer )
{
	idFile* f = idLib::fileSystem->OpenFileReadFromLayer( va( "%s_extra_ents.map", mapName ), layer );
	if( f == NULL )
	{
		f = idLib::fileSystem->OpenFileReadFromLayer( va( "%s_extra_ents.json", mapName ), layer );
	}
	if( f == NULL )
	{
		return false;
	}
	idLib::fileSystem->CloseFile( f );
	return true;
}

// ---- TRACK J ( WP-J22 ) ----
/*
===============
idMapFile::RelightWanted

relightMode, else g_relight: a game cvar, absent in rbdmap, which then never merges a relight patch
===============
*/
bool idMapFile::RelightWanted() const
{
#if defined( DMAP )
	return false;
#else
	return ( relightMode >= 0 ) ? ( relightMode != 0 ) : idLib::cvarSystem->GetCVarBool( "g_relight" );
#endif
}

/*
===============
idMapFile::RelightPatchExists
===============
*/
bool idMapFile::RelightPatchExists( const char* mapName, int mapLayer )
{
	idFile* f = idLib::fileSystem->OpenFileReadFromLayer( va( "%s_relight.map", mapName ), Max( mapLayer, 0 ) );
	if( f == NULL )
	{
		return false;
	}
	idLib::fileSystem->CloseFile( f );
	return true;
}
// ---- END TRACK J ----

/*
===============
idMapFile::FindEntityPatch

merge review G2: each patch is read as Parse reads it for the merge; the map itself is not read
===============
*/
bool idMapFile::FindEntityPatch( const char* entityName, idStr& patchFile ) const
{
	patchFile.Clear();
	if( entityName == NULL || entityName[0] == '\0' )
	{
		return false;
	}
	idLib::fileSystem->ClearLayerSets();	// the patches as they are now, not as first listed
	const int numLayers = idLib::fileSystem->GetNumLayers();
	const int mapLayer = ( numLayers > 1 ) ? Max( idLib::fileSystem->GetFileLayer( sourceName ), 0 ) : 0;
	if( RelightPatchExists( name, mapLayer ) )
	{
		idMapFile relightMap;
		relightMap.readLayer = mapLayer;
		if( relightMap.Parse( name + "_relight", true, false, true ) && relightMap.FindEntity( entityName ) != NULL )
		{
			patchFile = relightMap.sourceName;
			return true;
		}
	}
	for( int layer = mapLayer; layer < numLayers; layer++ )
	{
		if( !LayerHoldsPatch( name, layer ) )
		{
			continue;
		}
		idMapFile extrasMap;
		extrasMap.readLayer = layer;
		if( extrasMap.Parse( name + "_extra_ents", false, false, true ) && extrasMap.FindEntity( entityName ) != NULL )
		{
			patchFile = extrasMap.sourceName;
			return true;
		}
	}
	return false;
}

/*
===============
idMapFile::RefuseWholeMapWrite
===============
*/
bool idMapFile::RefuseWholeMapWrite( const char* mapName, int exceptLayer )
{
	idStr patchName = mapName;
	patchName.StripFileExtension();
	patchName.StripFileExtension();
	idStr layers;
	for( int layer = 0; layer < idLib::fileSystem->GetNumLayers(); layer++ )
	{
		if( layer != exceptLayer && LayerHoldsPatch( patchName, layer ) )
		{
			layers += layers.IsEmpty() ? "" : ", ";
			layers += idLib::fileSystem->GetLayerName( layer );
		}
	}
	if( layers.IsEmpty() )
	{
		return false;
	}
	idLib::common->Warning( "%s is not written whole: it would bake in the map patches (%s_extra_ents) that %s hold, which then apply twice", patchName.c_str(), patchName.c_str(), layers.c_str() );
	return true;
}
//puncho end

/*
============
OpenMapWriter

A map file is written as <name>.tmp, which CloseMapWriter renames over it once every byte is in: a full disk, an Error or a crash
halfway leaves the map that was there
============
*/
static bool OpenMapWriter( const idStr& qpath, bool fromBasePath, idFile_WriteBuffer& writer )
{
	idFile* fp = fromBasePath ? idLib::fileSystem->OpenFileWrite( qpath + ".tmp", "fs_basepath" ) : idLib::fileSystem->OpenExplicitFileWrite( qpath );
	if( fp == NULL )
	{
		idLib::common->Warning( "Couldn't open %s\n", qpath.c_str() );
		return false;
	}
	writer.Init( fp );
	return true;
}

static bool CloseMapWriter( const idStr& qpath, bool fromBasePath, idFile_WriteBuffer& writer )
{
	const idStr tmpPath = qpath + ".tmp";
	if( !writer.Close() )
	{
		idLib::common->Warning( "%s could not be written in full", qpath.c_str() );
		return false;
	}
	if( fromBasePath && !idLib::fileSystem->RenameFile( tmpPath, qpath, "fs_basepath" ) )
	{
		idLib::fileSystem->RemoveFile( tmpPath );
		return false;
	}
	return true;
}

/*
============
idMapFile::Write
============
*/
bool idMapFile::Write( const char* fileName, const char* ext, bool fromBasePath )
{
	int i;
	idStr qpath;
	idFile* fp;

	// TRACK J ( WP-J22 ): a map parsed with its relight patch is never written whole: the converted lights would stay in it at
	// g_relight 0 ( the level editors' save diffs them into _extra_ents.map instead, WriteLevelEdits )
	if( relightMerged >= 0 )
	{
		idLib::common->Warning( "%s is not written whole: it holds the lights of its relight patch ( %s_relight.map ); set g_relight 0 and load it again to write it", fileName, name.c_str() );
		return false;
	}
	// TRACK J end

	qpath = fileName;
	qpath.SetFileExtension( ext );

	idLib::common->Printf( "writing %s...\n", qpath.c_str() );

	idFile_WriteBuffer mapWriter;
	if( !OpenMapWriter( qpath, fromBasePath, mapWriter ) )
	{
		return false;
	}
	fp = &mapWriter;

	if( valve220Format )
	{
		fp->WriteFloatString( "// Game: Doom 3 BFG\n// Format: Doom3 (Valve)\n" );
	}
	else
	{
		fp->WriteFloatString( "Version %d\n", CURRENT_MAP_VERSION );
	}

	for( i = 0; i < entities.Num(); i++ )
	{
		entities[i]->Write( fp, i, valve220Format );
	}

	return CloseMapWriter( qpath, fromBasePath, mapWriter );
}

// RB begin
bool idMapFile::WriteJSON( const char* fileName, const char* ext, bool fromBasePath )
{
	int i;
	idStr qpath;
	idFile* fp;

	// TRACK J ( WP-J22 ): as Write
	if( relightMerged >= 0 )
	{
		idLib::common->Warning( "%s is not written whole: it holds the lights of its relight patch ( %s_relight.map ); set g_relight 0 and load it again to write it", fileName, name.c_str() );
		return false;
	}
	// TRACK J end

	qpath = fileName;
	qpath.SetFileExtension( ext );

	idLib::common->Printf( "writing %s...\n", qpath.c_str() );

	idFile_WriteBuffer mapWriter;
	if( !OpenMapWriter( qpath, fromBasePath, mapWriter ) )
	{
		return false;
	}
	fp = &mapWriter;

	fp->Printf( "{\n" );
	fp->WriteFloatString( "\t\"version\": \"%d\",\n", CURRENT_MAP_VERSION );
	fp->Printf( "\t\"entities\": \n\t[\n" );

	for( i = 0; i < entities.Num(); i++ )
	{
		entities[i]->WriteJSON( fp, i, entities.Num() );
	}

	fp->Printf( "\t]\n" );
	fp->Printf( "}\n" );

	return CloseMapWriter( qpath, fromBasePath, mapWriter );
}

bool idMapFile::WriteDiff( const idMapFile* otherMap, const char* fileName, const char* ext, bool fromBasePath )
{
	int i;
	idStr qpath;
	idFile* fp;

	qpath = fileName;
	qpath.SetFileExtension( ext );

	idLib::common->Printf( "writing %s...\n", qpath.c_str() );

	idFile_WriteBuffer mapWriter;
	if( !OpenMapWriter( qpath, fromBasePath, mapWriter ) )
	{
		return false;
	}
	fp = &mapWriter;

	if( valve220Format )
	{
		fp->WriteFloatString( "// Game: Doom 3 BFG\n// Format: Doom3 (Valve)\n" );
	}
	else
	{
		fp->WriteFloatString( "Version %d\n", CURRENT_MAP_VERSION );
	}

	static const char* DELETE_VAL = "";

	//puncho start - MP-A5 (K41a): with layers, the edited map holds every unnamed entity of this one, which a patch can
	// neither address nor append again without a second copy at every load. They are matched by their key/values, each
	// once, so a removed entity cannot pair one of them with another. With one layer every unnamed entity is written.
	idList<unsigned int> unnamedChecksums;
	if( idLib::fileSystem->GetNumLayers() > 1 || relightMerged >= 0 )	// TRACK J ( WP-J22 ): a relight base is a patch's base too
	{
		for( i = 1; i < entities.Num(); i++ )
		{
			if( entities[i]->epairs.GetString( "name" )[0] == '\0' )
			{
				unnamedChecksums.Append( entities[i]->epairs.Checksum() );
			}
		}
	}
	//puncho end

	for( i = 1; i < otherMap->entities.Num(); i++ )
	{
		idMapEntity* otherEnt = otherMap->entities[i];

		idDict epairs;

		// TODO build epairs diff and only write different entities
		const idKeyValue* kv = otherEnt->epairs.FindKey( "name" );
		if( kv && kv->GetValue().Length() )
		{
			idMapEntity* origEnt = FindEntity( kv->GetValue().c_str() );
			if( origEnt )
			{
				// delete all entries that have been deleted
				for( int d = 0; d < origEnt->epairs.GetNumKeyVals(); d++ )
				{
					const idKeyValue* kv = origEnt->epairs.GetKeyVal( d );
					const char* key = kv->GetKey();

					if( !otherEnt->epairs.FindKey( key ) )
					{
						epairs.Set( key, DELETE_VAL );
					}
				}

				// update new entries
#if 1
				// more compact
				bool haveEpairsChanged = epairs.GetNumKeyVals() > 0;

				// scan for changes
				for( int d = 0; d < otherEnt->epairs.GetNumKeyVals(); d++ )
				{
					const idKeyValue* kv = otherEnt->epairs.GetKeyVal( d );
					const char* key = kv->GetKey();
					const char* val = kv->GetValue();

					const idKeyValue* kv2 = origEnt->epairs.FindKey( key );
					if( kv2 )
					{
						const char* val2 = kv2->GetValue();

						if( idStr::Cmp( val, val2 ) != 0 )
						{
							haveEpairsChanged = true;
							break;
						}
					}
					else
					{
						haveEpairsChanged = true;
						break;
					}
				}

				// apply changes
				if( haveEpairsChanged )
				{
					for( int d = 0; d < otherEnt->epairs.GetNumKeyVals(); d++ )
					{
						const idKeyValue* kv = otherEnt->epairs.GetKeyVal( d );
						const char* key = kv->GetKey();
						const char* val = kv->GetValue();

						if( idStr::Icmp( key, "name" ) == 0 )
						{
							epairs.Set( key, val );
						}
						else
						{
							const idKeyValue* kv2 = origEnt->epairs.FindKey( key );
							if( kv2 )
							{
								const char* val2 = kv2->GetValue();

								if( idStr::Cmp( val, val2 ) != 0 )
								{
									epairs.Set( key, val );
								}
							}
							else
							{
								// new key
								epairs.Set( key, val );
							}
						}
					}
				}
#else
				// better if you want to read the values in TrenchBroom
				if( origEnt->epairs.GetNumKeyVals() != otherEnt->epairs.GetNumKeyVals() )
				{
					epairs.Copy( otherEnt->epairs );
				}
#endif
			}
			else
			{
				// it is a new entity
				epairs.Copy( otherEnt->epairs );
			}
		}
		//puncho - MP-A5 (K41a): an unnamed entity this map already holds
		else if( unnamedChecksums.Remove( otherEnt->epairs.Checksum() ) )
		{
			continue;
		}
		else
		{
			// it is a new entity
			epairs.Copy( otherEnt->epairs );
		}

		if( epairs.GetNumKeyVals() )
		{
			fp->WriteFloatString( "// entity %d\n{\n", i );

			for( int j = 0; j < epairs.GetNumKeyVals(); j++ )
			{
				fp->WriteFloatString( "\"%s\" \"%s\"\n", epairs.GetKeyVal( j )->GetKey().c_str(), epairs.GetKeyVal( j )->GetValue().c_str() );
			}

			fp->WriteFloatString( "}\n" );
		}
	}

	return CloseMapWriter( qpath, fromBasePath, mapWriter );
}
// RB end

//puncho start - MP-A5 (K41a)
/*
===============
idMapFile::WriteLevelEdits

The level map is the map file merged with every layer's patch, so writing it whole would bake the patches into the
write target, and they would apply again at the next load. With one layer the map is written whole, and a glTF map,
which cannot be written, gets the edits as a patch diffed against the map file alone: the editors (TrenchBroom) read
the .map, and a removal (popLight) has no patch form. With layers, while a patch is in play the edits go into the write
target's own <map>_extra_ents.map as a diff against the map merged with the patches of the layers below the write
target, which carries that patch's earlier edits over: for a map served below the write target (a base or mod map
under fs_game), a glTF map, and the write target's own map while a patch at or below it applies. A patch above the
write target (a mod over base with fs_game empty) applies after it, so its keys cannot be told apart from the edits:
refused. With no patch the map is written whole; a new map name is too, refused while that name has a patch.
===============
*/
bool idMapFile::WriteLevelEdits( const char* fileName, bool* wholeMap )
{
	idStr target = fileName;
	target.StripFileExtension();
	target.StripFileExtension();
	if( wholeMap != NULL )
	{
		*wholeMap = false;
	}
	auto writeWhole = [&]() -> bool
	{
		if( relightMerged >= 0 )
		{
			return Write( target, ".map" );	// a map under a new name would keep the relight patch's lights: refused there, and said
		}
		if( wholeMap != NULL )
		{
			*wholeMap = true;
			return true;
		}
		if( groupsFolded )
		{
			idLib::common->Warning( "%s is not written: a whole write would move the brushes of its TrenchBroom groups and layers into the world", fileName );
			return false;
		}
		if( !hasPrimitiveData )
		{
			idLib::common->Warning( "%s is not written: the level in memory no longer holds its brushes. Load the map again", fileName );
			return false;
		}
		return Write( target, ".map" );
	};
	// the edits as the map's patch, a diff over the map and the patches below it
	auto writePatch = [&]( idMapFile& below ) -> bool
	{
		const idStr patchName = name + "_extra_ents.map";
		if( !below.WriteDiff( this, patchName, ".map" ) )
		{
			return false;
		}
		if( loadedLevel.name.Icmp( name ) == 0 )
		{
			loadedLevel.edited = true;
			loadedLevel.patchTime = idLib::fileSystem->GetTimestamp( patchName );
		}
		return true;
	};
	// TRACK J ( WP-J22 ): whether this map was parsed with its relight patch, whatever g_relight says now ( Neon's design read B2 )
	const bool relit = ( relightMerged >= 0 );
	// TRACK J end
	if( idLib::fileSystem->GetNumLayers() == 1 )
	{
		// TRACK J ( WP-J22 ): a map parsed with its relight patch is not written whole ( Write refuses it ), a glTF map's neither:
		// the edits, with the _extra_ents.map they were merged with, go into _extra_ents.map as a diff over the map and its relight
		// patch ( Parse with the patch limit 0 and the relight forced on merges the relight patch and no _extra_ents )
		if( relit && target.Icmp( name ) == 0 )
		{
			idMapFile below;
			below.SetRelightMode( 1 );
			if( !below.Parse( name, false, false, false, 0 ) )
			{
				idLib::common->Warning( "%s: couldn't parse %s to diff the edits against", fileName, sourceName.c_str() );
				return false;
			}
			return writePatch( below );
		}
		// TRACK J end
		if( gltfFormat )
		{
			idMapFile origFile;
			if( !origFile.Parse( name, true, false, true ) )
			{
				return false;
			}
			return writePatch( origFile );
		}
		return writeWhole();
	}
	if( target.Icmp( name ) != 0 )
	{
		if( RefuseWholeMapWrite( target ) )
		{
			return false;
		}
		return writeWhole();
	}

	idLib::fileSystem->ClearLayerSets();	//puncho - P1-M2: the serving layer as it is now, not as first listed
	const int numLayers = idLib::fileSystem->GetNumLayers();
	const int writeLayer = idLib::fileSystem->GetWriteLayer();
	const int mapLayer = idLib::fileSystem->GetFileLayer( sourceName );
	if( mapLayer > writeLayer )
	{
		idLib::common->Warning( "%s is served by %s, above the write target %s: set fs_game to keep the edits as a patch", sourceName.c_str(), idLib::fileSystem->GetLayerName( mapLayer ), idLib::fileSystem->GetLayerName( writeLayer ) );
		return false;
	}
	for( int layer = writeLayer + 1; layer < numLayers; layer++ )
	{
		if( LayerHoldsPatch( name, layer ) )
		{
			idLib::common->Warning( "%s: %s, above the write target %s, patches it too: set fs_game to keep the edits as a patch", name.c_str(), idLib::fileSystem->GetLayerName( layer ), idLib::fileSystem->GetLayerName( writeLayer ) );
			return false;
		}
	}

	bool patched = gltfFormat || mapLayer < writeLayer;
	for( int layer = Max( mapLayer, 0 ); layer <= writeLayer && !patched; layer++ )
	{
		patched = LayerHoldsPatch( name, layer );
	}
	// TRACK J ( WP-J22 ): a map parsed with its relight patch keeps it in the base below ( the same relight state as this map's,
	// whatever g_relight says now ), so the edits go into _extra_ents.map as a diff over the converted lights
	patched = patched || relit;
	// TRACK J end
	if( !patched )
	{
		return writeWhole();
	}

	idMapFile below;
	below.SetRelightMode( relit ? 1 : 0 );	// TRACK J ( WP-J22 )
	if( !below.Parse( name, false, false, false, writeLayer ) )
	{
		idLib::common->Warning( "%s: couldn't parse %s to diff the edits against", fileName, sourceName.c_str() );
		return false;
	}
	return writePatch( below );
}
//puncho end

// clip, trigger, portal and caulk: a brush that has nothing else is not drawn
static bool EditorOnlyMaterial( const char* material )
{
	return idStr::Icmpn( material, "textures/common/", 16 ) == 0 || idStr::Icmpn( material, "textures/editor/", 16 ) == 0;
}

/*
===============
AddPrimitiveIdentity

Adds one brush, patch or mesh to the map's identity. owner is the name of its entity, empty for the world
===============
*/
static void AddPrimitiveIdentity( const idMapPrimitive* prim, const char* owner, mapIdentity_t& identity )
{
	unsigned int crc, alignment;
	bool drawn = false;
	CRC32_InitChecksum( crc );
	CRC32_InitChecksum( alignment );

	switch( prim->GetType() )
	{
		case idMapPrimitive::TYPE_BRUSH:
		{
			const idMapBrush* brush = static_cast<const idMapBrush*>( prim );
			for( int i = 0; i < brush->GetNumSides(); i++ )
			{
				idMapBrushSide* side = brush->GetSide( i );
				const char* material = side->GetMaterial();
				CRC32_UpdateChecksum( crc, side->GetPlane().ToFloatPtr(), 4 * sizeof( float ) );
				CRC32_UpdateChecksum( crc, material, idStr::Length( material ) + 1 );
				if( EditorOnlyMaterial( material ) )
				{
					continue;
				}
				drawn = true;
				if( side->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 )
				{
					CRC32_UpdateChecksum( alignment, side->texValve[0].ToFloatPtr(), 4 * sizeof( float ) );
					CRC32_UpdateChecksum( alignment, side->texValve[1].ToFloatPtr(), 4 * sizeof( float ) );
					CRC32_UpdateChecksum( alignment, side->texScale.ToFloatPtr(), 2 * sizeof( float ) );
				}
				else
				{
					idVec3 mat[2];
					side->GetTextureMatrix( mat[0], mat[1] );
					CRC32_UpdateChecksum( alignment, mat[0].ToFloatPtr(), 3 * sizeof( float ) );
					CRC32_UpdateChecksum( alignment, mat[1].ToFloatPtr(), 3 * sizeof( float ) );
				}
			}
			break;
		}
		case idMapPrimitive::TYPE_PATCH:
		{
			const idMapPatch* patch = static_cast<const idMapPatch*>( prim );
			const char* material = patch->GetMaterial();
			const int size[4] = { patch->GetWidth(), patch->GetHeight(), patch->GetHorzSubdivisions(), patch->GetVertSubdivisions() };
			CRC32_UpdateChecksum( crc, size, sizeof( size ) );
			CRC32_UpdateChecksum( crc, material, idStr::Length( material ) + 1 );
			for( int i = 0; i < patch->GetWidth() * patch->GetHeight(); i++ )
			{
				const idDrawVert& vert = ( *patch )[i];
				const idVec2 st = vert.GetTexCoord();
				CRC32_UpdateChecksum( crc, vert.xyz.ToFloatPtr(), 3 * sizeof( float ) );
				CRC32_UpdateChecksum( alignment, st.ToFloatPtr(), 2 * sizeof( float ) );
			}
			drawn = !EditorOnlyMaterial( material );
			break;
		}
		case idMapPrimitive::TYPE_MESH:
		{
			const MapPolygonMesh* mesh = static_cast<const MapPolygonMesh*>( prim );
			const idList<idDrawVert>& verts = mesh->GetDrawVerts();
			for( int i = 0; i < verts.Num(); i++ )
			{
				const idVec2 st = verts[i].GetTexCoord();
				CRC32_UpdateChecksum( crc, verts[i].xyz.ToFloatPtr(), 3 * sizeof( float ) );
				CRC32_UpdateChecksum( alignment, st.ToFloatPtr(), 2 * sizeof( float ) );
			}
			for( int i = 0; i < mesh->GetNumPolygons(); i++ )
			{
				const MapPolygon& face = mesh->GetFace( i );
				const char* material = face.GetMaterial();
				CRC32_UpdateChecksum( crc, face.GetIndexes().Ptr(), face.GetIndexes().Num() * sizeof( int ) );
				CRC32_UpdateChecksum( crc, material, idStr::Length( material ) + 1 );
				drawn = drawn || !EditorOnlyMaterial( material );
			}
			break;
		}
	}
	CRC32_FinishChecksum( crc );
	CRC32_FinishChecksum( alignment );

	// a brush's entity counts too: the .proc holds a door's brushes as that door's model
	const unsigned int owned[2] = { crc, CRC32_BlockChecksum( owner, idStr::Length( owner ) + 1 ) };
	identity.brushes += CRC32_BlockChecksum( owned, sizeof( owned ) );
	if( drawn )
	{
		identity.drawn += crc;
		identity.compiled += alignment;
	}
}

/*
===============
idMapFile::SetGeometryCRC
===============
*/
void idMapFile::SetGeometryCRC()
{
	int i;

	memset( &identity, 0, sizeof( identity ) );
	for( i = 0; i < entities.Num(); i++ )
	{
		const idMapEntity* ent = entities[i];
		identity.geometry ^= ent->GetGeometryCRC();

		// the primitives are added up: a brush that TrenchBroom only moved to another layer or place in the file changes nothing,
		// and one that is there twice does not cancel
		const bool world = ( i == 0 || idStr::Icmp( ent->epairs.GetString( "classname" ), "func_group" ) == 0 );
		const char* owner = world ? "" : ent->epairs.GetString( "name" );
		for( int j = 0; j < ent->GetNumPrimitives(); j++ )
		{
			AddPrimitiveIdentity( ent->GetPrimitive( j ), owner, identity );
		}
	}
}

/*
===============
KeysCRC

The keys of args that the list names, whatever their order. An entry that ends in '*' is a prefix; the list ends with NULL
===============
*/
static unsigned int KeysCRC( const idDict& args, const char* const* keys )
{
	unsigned int sum = 0;
	for( int i = 0; i < args.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = args.GetKeyVal( i );
		bool listed = false;
		for( int k = 0; keys[k] != NULL && !listed; k++ )
		{
			const int length = idStr::Length( keys[k] );
			listed = ( keys[k][length - 1] == '*' ) ? ( kv->GetKey().Icmpn( keys[k], length - 1 ) == 0 ) : ( kv->GetKey().Icmp( keys[k] ) == 0 );
		}
		if( listed )
		{
			idStr key = kv->GetKey();
			key.ToLower();
			unsigned int crc;
			CRC32_InitChecksum( crc );
			CRC32_UpdateChecksum( crc, key.c_str(), key.Length() + 1 );
			CRC32_UpdateChecksumNoCR( crc, kv->GetValue().c_str(), kv->GetValue().Length() + 1 );
			CRC32_FinishChecksum( crc );
			sum += crc;
		}
	}
	return CRC32_BlockChecksum( &sum, sizeof( sum ) );	// so that two entities cannot trade a value unseen
}

// what RL_ConvertLight ( framework/Common_relight.cpp ) reads of a light, but for its origin: a light that only moved converts the same
static const char* const relightSourceKeys[] =
{
	"classname", "texture", "light", "light_*", "_color", "color_demonic", "shaderParm*", "angle", "angles", "rotation", "noshadows", "nospecular",
	"parallel", "primarySun", "emitter", "emit_*", "mat_demonic", "mtr_broken", "health", "break", "style", "model", "bind", "bindToJoint", NULL
};

/*
===============
idMapFile::GetRelightSourceCRC
===============
*/
unsigned int idMapFile::GetRelightSourceCRC( const idDict& light )
{
	return KeysCRC( light, relightSourceKeys );
}

/*
===============
idMapFile::SetEntityIdentity

The entity half of the identity, after the patches have merged
===============
*/
void idMapFile::SetEntityIdentity()
{
	// the worldspawn keys dmap reads ( those of the acoustics are in the .sndbake's own checks )
	static const char* const worldKeys[] = { "chunkGrid", "dmap_smoothAngle", "inlineAllStatics", "overrideMaterial", "removeEntities*", "moveFuncGroups", NULL };
	static const char* const inlinedKeys[] = { "classname", "model", "origin", "angle", "angles", "rotation", "modelscale", "modelscale_vec", NULL };
	static const char* const allKeys[] = { "*", NULL };
	static const char* const placeKeys[] =
	{
		"origin", "start_off", "bounce_set", "fog_*", "forward", "volumetric", "caustics", "num_styles", "mediaShadows",
		"sun_*", "lamp_radius", "shadow_softness", NULL
	};
	static const char* const panelKeys[] = { "_color", "emissive_scale", "emissive_bake", NULL };
	static const char* const hintKeys[] = { "origin", "gridSize", "limit", NULL };

	if( entities.Num() == 0 )
	{
		return;
	}
	const idDict& world = entities[0]->epairs;
	identity.compiled += KeysCRC( world, worldKeys );
	for( int i = 1; i < entities.Num(); i++ )
	{
		const idDict& args = entities[i]->epairs;
		const char* classname = args.GetString( "classname" );
		const char* reason;
		if( idStr::Icmp( classname, "func_decal" ) == 0 || idStr::Icmp( classname, "func_vertexcolor" ) == 0 )
		{
			identity.compiled += KeysCRC( args, allKeys );
		}
		else if( MapInlineEligible( world, args, reason ) )
		{
			identity.compiled += KeysCRC( args, inlinedKeys );
		}
		else if( idStr::Icmp( classname, "func_emissive" ) == 0 )
		{
			identity.lights += KeysCRC( args, panelKeys );
		}
		else if( idStr::Icmp( classname, "info_lightgrid_hint" ) == 0 )
		{
			identity.lights += KeysCRC( args, hintKeys );
		}
		else if( idStr::Icmpn( classname, "light", 5 ) == 0 || args.FindKey( "light_radius" ) != NULL || args.FindKey( "light_target" ) != NULL || args.FindKey( "emitter" ) != NULL )
		{
			const unsigned int parts[2] = { KeysCRC( args, relightSourceKeys ), KeysCRC( args, placeKeys ) };
			identity.lights += CRC32_BlockChecksum( parts, sizeof( parts ) );
		}
	}
}

static const char* const MADE_FROM_TAG = "// made from: ";

/*
===============
idMapFile::WriteMadeFrom
===============
*/
void idMapFile::WriteMadeFrom( idFile* f, const mapIdentity_t& madeFrom )
{
	const idStr line = va( "%sgeometry %08x brushes %08x compiled %08x drawn %08x lights %08x\n\n", MADE_FROM_TAG,
						   madeFrom.geometry, madeFrom.brushes, madeFrom.compiled, madeFrom.drawn, madeFrom.lights );
	f->Write( line.c_str(), line.Length() );
}

/*
===============
idMapFile::ReadMadeFrom
===============
*/
bool idMapFile::ReadMadeFrom( const char* fileName, mapIdentity_t& madeFrom )
{
	idFile* f = idLib::fileSystem->OpenFileRead( fileName );
	if( f == NULL )
	{
		return false;
	}
	// the comment follows the file's version, so its start is enough
	char start[256];
	const int length = f->Read( start, sizeof( start ) - 1 );
	idLib::fileSystem->CloseFile( f );
	start[ Max( 0, length ) ] = '\0';
	return ParseMadeFrom( start, madeFrom );
}

/*
===============
idMapFile::ParseMadeFrom
===============
*/
bool idMapFile::ParseMadeFrom( const char* text, mapIdentity_t& madeFrom )
{
	const char* line = strstr( text, MADE_FROM_TAG );
	return line != NULL && sscanf( line + idStr::Length( MADE_FROM_TAG ), "geometry %x brushes %x compiled %x drawn %x lights %x",
								   &madeFrom.geometry, &madeFrom.brushes, &madeFrom.compiled, &madeFrom.drawn, &madeFrom.lights ) == 5;
}

/*
===============
idMapFile::ProcIsOld
===============
*/
bool idMapFile::ProcIsOld() const
{
	mapIdentity_t madeFrom;
	return ReadMadeFrom( name + ".proc", madeFrom ) && ( madeFrom.geometry != identity.geometry || madeFrom.brushes != identity.brushes );
}

/*
===============
idMapFile::LevelLoaded
===============
*/
void idMapFile::LevelLoaded() const
{
	loadedLevel.name = name;
	loadedLevel.identity = identity;
	loadedLevel.edited = false;
	loadedLevel.source = sourceName;
	loadedLevel.sourceTime = fileTime;
	loadedLevel.patchTime = idLib::fileSystem->GetTimestamp( name + "_extra_ents.map" );
	loadedLevel.relightTime = idLib::fileSystem->GetTimestamp( name + "_relight.map" );

	idStr mapName = name;
	mapName.StripLeadingOnce( "maps/" );
	mapIdentity_t madeFrom;
	if( ReadMadeFrom( name + ".proc", madeFrom ) )
	{
		if( madeFrom.geometry != identity.geometry || madeFrom.brushes != identity.brushes )
		{
			idLib::Warning( "%s.proc was compiled from another version of %s.map: the world that is drawn is the old one. Run rbdmap %s", name.c_str(), name.c_str(), mapName.c_str() );
		}
		else if( madeFrom.compiled != identity.compiled )
		{
			idLib::Warning( "%s.proc is older than %s.map: texture alignment, or an inlined model, func_decal or func_vertexcolor compiled into it, changed since. Run rbdmap %s", name.c_str(), name.c_str(), mapName.c_str() );
		}
	}
	static const char* const bakes[2][2] = { { ".lightgrid", "bakeLightGrids" }, { ".shprobes", "bakeEnvironmentProbes" } };
	for( int i = 0; i < 2; i++ )
	{
		if( ReadMadeFrom( name + bakes[i][0], madeFrom ) && ( madeFrom.drawn != identity.drawn || madeFrom.lights != identity.lights ) )
		{
			idLib::Warning( "%s%s was baked with other %s than the map has now. Run %s", name.c_str(), bakes[i][0],
							( madeFrom.drawn == identity.drawn ) ? "lights" : ( madeFrom.lights == identity.lights ) ? "walls" : "walls and lights", bakes[i][1] );
		}
	}
}

//puncho start - content check (P1-A3a, K37)
/*
===============
UpdateEpairsCRC

Adds one entity's key/values to a running CRC32: the pair count, then each key and value with its terminator, which
keeps the boundaries unambiguous. GetEntitiesCRC and GetEntityCRC share it, so the content check and the world
store's per-entity identity hash an entity the same way.
===============
*/
static void UpdateEpairsCRC( unsigned int& crc, const idDict& epairs )
{
	const int numPairs = LittleLong( epairs.GetNumKeyVals() );
	CRC32_UpdateChecksum( crc, &numPairs, sizeof( numPairs ) );
	for( int i = 0; i < epairs.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = epairs.GetKeyVal( i );
		CRC32_UpdateChecksumNoCR( crc, kv->GetKey().c_str(), kv->GetKey().Length() + 1 );
		CRC32_UpdateChecksumNoCR( crc, kv->GetValue().c_str(), kv->GetValue().Length() + 1 );
	}
}

/*
===============
idMapFile::GetEntitiesCRC

CRC32 of every entity's key/values, entities in map order and pairs in dict order, as they stand after Parse has
merged <map>_extra_ents.map. GetGeometryCRC hashes brushes, patches and meshes only, so this is what proves two peers
spawned the same entities with the same spawn args. Computed on demand: it walks every pair.
===============
*/
unsigned int idMapFile::GetEntitiesCRC() const
{
	unsigned int crc;
	CRC32_InitChecksum( crc );
	for( int i = 0; i < entities.Num(); i++ )
	{
		UpdateEpairsCRC( crc, entities[i]->epairs );
	}
	CRC32_FinishChecksum( crc );
	return crc;
}

/*
===============
idMapFile::GetEntityCRC

CRC32 of one entity's key/values, hashed as GetEntitiesCRC hashes each entity; 0 for an ordinal out of range. The
world store matches a record to its map entity by it. Computed on demand: it walks the entity's pairs.
===============
*/
unsigned int idMapFile::GetEntityCRC( int ordinal ) const
{
	if( ordinal < 0 || ordinal >= entities.Num() )
	{
		return 0;
	}
	unsigned int crc;
	CRC32_InitChecksum( crc );
	UpdateEpairsCRC( crc, entities[ordinal]->epairs );
	CRC32_FinishChecksum( crc );
	return crc;
}
//puncho end

//puncho start - content check (P1-A3b, K38)
/*
===============
idMapFile::GetLayerEntitiesCRC
===============
*/
unsigned int idMapFile::GetLayerEntitiesCRC( int layer ) const
{
	return ( layer >= 0 && layer < layerEntitiesCRC.Num() ) ? layerEntitiesCRC[layer] : 0;
}
//puncho end

/*
===============
idMapFile::AddEntity
===============
*/
int idMapFile::AddEntity( idMapEntity* mapEnt )
{
	int ret = entities.Append( mapEnt );
	return ret;
}

/*
===============
idMapFile::FindEntity
===============
*/
idMapEntity* idMapFile::FindEntity( const char* name ) const
{
	for( int i = 0; i < entities.Num(); i++ )
	{
		idMapEntity* ent = entities[i];
		if( idStr::Icmp( ent->epairs.GetString( "name" ), name ) == 0 )
		{
			return ent;
		}
	}
	return NULL;
}

/*
===============
RB idMapFile::FindEntityAtOrigin
===============
*/
idMapEntity* idMapFile::FindEntityAtOrigin( const idVec3& org ) const
{
	idBounds bo( org );
	bo.ExpandSelf( 0.125f );

	for( int i = 0; i < entities.Num(); i++ )
	{
		idMapEntity* ent = entities[i];

		idVec3 entPos;
		ent->epairs.GetVector( "origin", "", entPos );

		if( bo.ContainsPoint( entPos ) )
		{
			return ent;
		}
	}
	return NULL;
}

/*
=============
RB from idGameEdit::GetUniqueEntityName

generates a unique name for a given classname
=============
*/
const char* idMapFile::GetUniqueEntityName( const char* classname ) const
{
	int			id;
	static char	name[1024];

	// can only have MAX_GENTITIES, so if we have a spot available, we're guaranteed to find one
	for( id = 0; id < 99999; id++ )
	{
		idStr::snPrintf( name, sizeof( name ), "%s_%d", classname, id );
		if( FindEntity( name ) == NULL )
		{
			return name;
		}
	}

	// id == MAX_GENTITIES + 1, which can't be in use if we get here
	idStr::snPrintf( name, sizeof( name ), "%s_%d", classname, id );
	return name;
}

/*
===============
idMapFile::RemoveEntity
===============
*/
void idMapFile::RemoveEntity( idMapEntity* mapEnt )
{
	entities.Remove( mapEnt );
	delete mapEnt;
}

/*
===============
idMapFile::RemoveEntity
===============
*/
void idMapFile::RemoveEntities( const char* classname )
{
	for( int i = 0; i < entities.Num(); i++ )
	{
		idMapEntity* ent = entities[i];
		if( idStr::Icmp( ent->epairs.GetString( "classname" ), classname ) == 0 )
		{
			delete entities[i];
			entities.RemoveIndex( i );
			if( i < entityLines.Num() )
			{
				entityLines.RemoveIndex( i );
			}
			for( int j = 0; j < patchEntities.Num(); j++ )
			{
				if( patchEntities[j].entity == i )
				{
					patchEntities[j].entity = -1;
				}
				else if( patchEntities[j].entity > i )
				{
					patchEntities[j].entity--;
				}
			}
			i--;
		}
	}
}

/*
===============
idMapFile::RemoveAllEntities
===============
*/
void idMapFile::RemoveAllEntities()
{
	entities.DeleteContents( true );
	hasPrimitiveData = false;
}

/*
===============
idMapFile::RemovePrimitiveData
===============
*/
void idMapFile::RemovePrimitiveData()
{
	for( int i = 0; i < entities.Num(); i++ )
	{
		idMapEntity* ent = entities[i];
		ent->RemovePrimitiveData();
	}
	hasPrimitiveData = false;
}

/*
===============
idMapFile::NeedsReload
===============
*/
bool idMapFile::NeedsReload()
{
	// TRACK J ( WP-J22 ): a flip of g_relight, a relight patch come or gone, or a newer one since the last Parse reloads the map,
	// so the same map loaded again after the switch takes its lights from the new state
	if( name.Length() && sourceName.Length() )
	{
		const int mapLayer = ( idLib::fileSystem->GetNumLayers() > 1 ) ? Max( idLib::fileSystem->GetFileLayer( sourceName ), 0 ) : 0;
		const bool inPlay = RelightWanted() && RelightPatchExists( name, mapLayer );
		if( ( relightMerged >= 0 ) != inPlay )
		{
			return true;
		}
		if( inPlay )
		{
			ID_TIME_T time = FILE_NOT_FOUND_TIMESTAMP;
			idFile* f = idLib::fileSystem->OpenFileReadFromLayer( va( "%s_relight.map", name.c_str() ), mapLayer );
			if( f != NULL )
			{
				time = f->Timestamp();
				idLib::fileSystem->CloseFile( f );
			}
			if( time > relightFileTime )
			{
				return true;
			}
		}
	}
	// TRACK J end
	if( name.Length() )
	{
		ID_TIME_T time = FILE_NOT_FOUND_TIMESTAMP;
		if( idLib::fileSystem->ReadFile( name, NULL, &time ) > 0 )
		{
			return ( time > fileTime );
		}
	}
	return true;
}


// RB begin
MapPolygonMesh::MapPolygonMesh()
{
	type = TYPE_MESH;
	originalType = TYPE_MESH;
	polygons.Resize( 8, 4 );

	contents = CONTENTS_SOLID;
	opaque = true;
}

void MapPolygonMesh::ConvertFromBrush( const idMapBrush* mapBrush, int entityNum, int primitiveNum )
{
	originalType = TYPE_BRUSH;

	// fix degenerate planes
	idPlane* planes = ( idPlane* ) _alloca16( mapBrush->GetNumSides() * sizeof( planes[0] ) );
	for( int i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		planes[i] = mapBrush->GetSide( i )->GetPlane();
		planes[i].FixDegeneracies( DEGENERATE_DIST_EPSILON );
	}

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
		//materials.AddUnique( material );

		// chop base plane by other brush sides
		idFixedWinding& w = planeWindings.Alloc();
		w.BaseForPlane( -planes[i] );

		if( !w.GetNumPoints() )
		{
			common->Printf( "Entity %i, Brush %i: base winding has no points\n", entityNum, primitiveNum );
			badBrush = true;
			break;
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

		// only used for debugging
		for( int j = 0; j < w.GetNumPoints(); j++ )
		{
			const idVec3& v = w[j].ToVec3();
			bounds.AddPoint( v );
		}
	}

	if( badBrush )
	{
		//common->Error( "" )
		return;
	}

	// copy the data from the windings and build polygons
	for( int i = 0; i < mapBrush->GetNumSides(); i++ )
	{
		idMapBrushSide* mapSide = mapBrush->GetSide( i );

		idFixedWinding& w = planeWindings[i];
		if( !w.GetNumPoints() )
		{
			continue;
		}

		MapPolygon& polygon = polygons.Alloc();
		polygon.SetMaterial( mapSide->GetMaterial() );


		//for( int j = 0; j < w.GetNumPoints(); j++ )

		// reverse order, so normal does not point inwards
		for( int j = w.GetNumPoints() - 1; j >= 0; j-- )
		{
			polygon.AddIndex( verts.Num() + j );
		}

		for( int j = 0; j < w.GetNumPoints(); j++ )
		{
			idDrawVert& dv = verts.Alloc();

			const idVec3& xyz = w[j].ToVec3();

			dv.xyz = xyz;

			// calculate texture s/t from brush primitive texture matrix
			idVec4 texVec[2];
			mapSide->GetTextureVectors( texVec );

			idVec2 st;
			st.x = ( xyz * texVec[0].ToVec3() ) + texVec[0][3];
			st.y = ( xyz * texVec[1].ToVec3() ) + texVec[1][3];

			// support Valve 220 projection
			if( mapSide->GetProjectionType() == idMapBrushSide::PROJECTION_VALVE220 )
			{
				const idMaterial* material = declManager->FindMaterial( mapSide->GetMaterial() );

				idVec2i texSize = mapSide->GetTextureSize();

				idImage* image = material->GetEditorImage();
				if( image != NULL )
				{
					texSize.x = image->GetUploadWidth();
					texSize.y = image->GetUploadHeight();
				}

				st.x /= texSize[0];
				st.y /= texSize[1];
			}

			// flip y
			//st.y = 1.0f - st.y;

			dv.SetTexCoord( st );

			// copy normal
			dv.SetNormal( mapSide->GetPlane().Normal() );

			//if( dv->GetNormal().Length() < 0.9 || dv->GetNormal().Length() > 1.1 )
			//{
			//	common->Error( "Bad normal in TriListForSide" );
			//}
		}
	}

	SetContents();
}

void MapPolygonMesh::ConvertFromPatch( const idMapPatch* patch, int entityNum, int primitiveNum )
{
	originalType = TYPE_PATCH;

	idSurface_Patch* cp = new idSurface_Patch( *patch );

	if( patch->GetExplicitlySubdivided() )
	{
		cp->SubdivideExplicit( patch->GetHorzSubdivisions(), patch->GetVertSubdivisions(), true );
	}
	else
	{
		cp->Subdivide( DEFAULT_CURVE_MAX_ERROR, DEFAULT_CURVE_MAX_ERROR, DEFAULT_CURVE_MAX_LENGTH, true );
	}

	for( int i = 0; i < cp->GetNumIndexes(); i += 3 )
	{
		verts.Append( ( *cp )[cp->GetIndexes()[i + 1]] );
		verts.Append( ( *cp )[cp->GetIndexes()[i + 2]] );
		verts.Append( ( *cp )[cp->GetIndexes()[i + 0]] );
	}

	for( int i = 0; i < cp->GetNumIndexes(); i += 3 )
	{
		MapPolygon& polygon = polygons.Alloc();
		polygon.SetMaterial( patch->GetMaterial() );

		polygon.AddIndex( i + 0 );
		polygon.AddIndex( i + 1 );
		polygon.AddIndex( i + 2 );
	}

	delete cp;

	SetContents();

	// RB: patch meshes are not opaque
	// avoid BSP splits caused by patches
	opaque = false;
}

bool MapPolygonMesh::Write( idFile* fp, int primitiveNum, const idVec3& origin ) const
{
	fp->WriteFloatString( "// primitive %d\n{\n meshDef\n {\n", primitiveNum );
	//fp->WriteFloatString( "  \"%s\"\n  ( %d %d 0 0 0 )\n", GetMaterial(), GetWidth(), GetHeight() );

	fp->WriteFloatString( "  ( %d %d 0 0 0 )\n", verts.Num(), polygons.Num() );

	fp->WriteFloatString( "  (\n" );
	idVec2 st;
	idVec3 n;
	for( int i = 0; i < verts.Num(); i++ )
	{
		const idDrawVert* v = &verts[ i ];
		st = v->GetTexCoord();
		n = v->GetNormalRaw();

		//fp->WriteFloatString( "   ( %f %f %f %f %f %f %f %f )\n", v->xyz[0] + origin[0], v->xyz[1] + origin[1], v->xyz[2] + origin[2], st[0], st[1], n[0], n[1], n[2] );
		fp->WriteFloatString( "   ( %f %f %f %f %f %f %f %f )\n", v->xyz[0], v->xyz[1], v->xyz[2], st[0], st[1], n[0], n[1], n[2] );
	}
	fp->WriteFloatString( "  )\n" );

	fp->WriteFloatString( "  (\n" );
	for( int i = 0; i < polygons.Num(); i++ )
	{
		const MapPolygon& poly = polygons[ i ];

		fp->WriteFloatString( "   \"%s\" %d = ", poly.GetMaterial(), poly.indexes.Num() );

		for( int j = 0; j < poly.indexes.Num(); j++ )
		{
			fp->WriteFloatString( "%d ", poly.indexes[j] );
		}
		fp->WriteFloatString( "\n" );
	}
	fp->WriteFloatString( "  )\n" );

	fp->WriteFloatString( " }\n}\n" );

	return true;
}

bool MapPolygonMesh::WriteJSON( idFile* fp, int primitiveNum, const idVec3& origin ) const
{
	fp->WriteFloatString( "\t\t\t\t{\n\t\t\t\t\t\"primitive\": \"%d\",\n", primitiveNum );

	if( originalType == TYPE_BRUSH )
	{
		fp->WriteFloatString( "\t\t\t\t\t\"original\": \"brush\",\n" );
	}
	else if( originalType == TYPE_PATCH )
	{
		fp->WriteFloatString( "\t\t\t\t\t\"original\": \"curve\",\n" );
	}

	fp->WriteFloatString( "\t\t\t\t\t\"verts\":\n\t\t\t\t\t[\n" );
	idVec2 st;
	idVec3 n;
	for( int i = 0; i < verts.Num(); i++ )
	{
		const idDrawVert& v = verts[ i ];
		st = v.GetTexCoord();
		n = v.GetNormalRaw();

		//if( IsNAN( v.xyz ) )
		//{
		//   continue;
		//}

		//idVec3 xyz = v.xyz - origin;
		fp->WriteFloatString( "\t\t\t\t\t\t{ \"xyz\": [%f, %f, %f], \"st\": [%f, %f], \"normal\": [%f, %f, %f] }%s\n", v.xyz[0], v.xyz[1], v.xyz[2], st[0], st[1], n[0], n[1], n[2], ( i == ( verts.Num() - 1 ) ) ? "" : "," );
	}
	fp->WriteFloatString( "\t\t\t\t\t],\n" );

	fp->WriteFloatString( "\t\t\t\t\t\"polygons\":\n\t\t\t\t\t[\n" );
	for( int i = 0; i < polygons.Num(); i++ )
	{
		const MapPolygon& poly = polygons[ i ];

		fp->WriteFloatString( "\t\t\t\t\t\t{ \"material\": \"%s\", \"indices\": [", poly.GetMaterial() );

#if 0
		for( int j = 0; j < poly.indexes.Num(); j++ )
		{
			fp->WriteFloatString( "%d%s", poly.indexes[j], ( j == poly.indexes.Num() - 1 ) ? "" : ", " );
		}
#else
		for( int j = poly.indexes.Num() - 1 ; j >= 0; j-- )
		{
			fp->WriteFloatString( "%d%s", poly.indexes[j], ( j == 0 ) ? "" : ", " );
		}
#endif
		fp->WriteFloatString( "] }%s\n", ( i == ( polygons.Num() - 1 ) ) ? "" : "," );
	}
	fp->WriteFloatString( "\t\t\t\t\t]\n" );

	fp->WriteFloatString( "\t\t\t\t}" );

	return true;
}

MapPolygonMesh* MapPolygonMesh::Parse( idLexer& src, const idVec3& origin, float version )
{
	float		info[7];
	idToken		token;
	int			i;

	if( !src.ExpectTokenString( "{" ) )
	{
		return NULL;
	}

	// Parse it
	if( !src.Parse1DMatrix( 5, info ) )
	{
		src.Error( "MapPolygonMesh::Parse: unable to parse meshDef info" );
		return NULL;
	}

	const int numVertices = ( int ) info[0];
	const int numPolygons = ( int ) info[1];

	MapPolygonMesh* mesh = new MapPolygonMesh();

	// parse vertices
	if( !src.ExpectTokenString( "(" ) )
	{
		src.Error( "MapPolygonMesh::Parse: bad mesh vertex data" );
		delete mesh;
		return NULL;
	}

	for( i = 0; i < numVertices; i++ )
	{
		float v[8];

		if( !src.Parse1DMatrix( 8, v ) )
		{
			src.Error( "MapPolygonMesh::Parse: bad vertex column data" );
			delete mesh;
			return NULL;
		}

		// TODO optimize: preallocate vertices
		//vert = &( ( *patch )[i * patch->GetWidth() + j] );

		idDrawVert vert;

		vert.xyz[0] = v[0];// - origin[0];
		vert.xyz[1] = v[1];// - origin[1];
		vert.xyz[2] = v[2];// - origin[2];
		vert.SetTexCoord( v[3], v[4] );

		idVec3 n( v[5], v[6], v[7] );
		vert.SetNormal( n );

		mesh->AddVertex( vert );
	}

	if( !src.ExpectTokenString( ")" ) )
	{
		delete mesh;
		src.Error( "MapPolygonMesh::Parse: unable to parse vertices" );
		return NULL;
	}

	// parse polygons
	if( !src.ExpectTokenString( "(" ) )
	{
		src.Error( "MapPolygonMesh::Parse: bad mesh polygon data" );
		delete mesh;
		return NULL;
	}

	for( i = 0; i < numPolygons; i++ )
	{
		// get material name
		MapPolygon& polygon = mesh->polygons.Alloc();

		src.ReadToken( &token );
		if( token.type == TT_STRING )
		{
			polygon.SetMaterial( token );;
		}
		else
		{
			src.Error( "MapPolygonMesh::Parse: bad mesh polygon data" );
			delete mesh;
			return NULL;
		}

		int numIndexes = src.ParseInt();

		if( !src.ExpectTokenString( "=" ) )
		{
			src.Error( "MapPolygonMesh::Parse: bad mesh polygon data" );
			delete mesh;
			return NULL;
		}

		//idTempArray<int> indexes( numIndexes );
		for( int j = 0; j < numIndexes; j++ )
		{
			//indexes[j] = src.ParseInt();

			int index = src.ParseInt();
			polygon.AddIndex( index );
		}

		//polygon->SetIndexes( indexes );
	}

	if( !src.ExpectTokenString( ")" ) )
	{
		delete mesh;
		src.Error( "MapPolygonMesh::Parse: unable to parse polygons" );
		return NULL;
	}

	if( !src.ExpectTokenString( "}" ) )
	{
		delete mesh;
		src.Error( "MapPolygonMesh::Parse: unable to parse mesh primitive end" );
		return NULL;
	}

	if( !src.ExpectTokenString( "}" ) )
	{
		delete mesh;
		src.Error( "MapPolygonMesh::Parse: unable to parse mesh primitive end" );
		return NULL;
	}

	mesh->SetContents();

	return mesh;
}

MapPolygonMesh* MapPolygonMesh::ParseJSON( idLexer& src )
{
	idToken		token;

	MapPolygonMesh* mesh = new MapPolygonMesh();

	while( true )
	{
		if( !src.ReadToken( &token ) )
		{
			src.Error( "MapPolygonMesh::ParseJSON: EOF without closing brace" );
			return NULL;
		}

		if( token == "}" )
		{
			break;
		}

		if( token == "," )
		{
			continue;
		}

		if( token == "verts" )
		{
			idDrawVert vert;
			float v[8];

			while( true )
			{
				if( !src.ReadToken( &token ) )
				{
					src.Error( "MapPolygonMesh::ParseJSON: EOF without closing brace" );
					return NULL;
				}

				if( token == "}" )
				{
					mesh->AddVertex( vert );
					continue;
				}

				if( token == "]" )
				{
					break;
				}

				if( token == "," )
				{
					continue;
				}

				if( token == "xyz" )
				{
					if( !src.ExpectTokenString( ":" ) )
					{
						delete mesh;
						src.Error( "MapPolygonMesh::ParseJSON: EOF without closing brace" );
						return NULL;
					}

					if( !src.Parse1DMatrixJSON( 3, v ) )
					{
						delete mesh;
						src.Error( "MapPolygonMesh::ParseJSON: bad vertex column data" );
						return NULL;
					}

					vert.xyz[0] = v[0];
					vert.xyz[1] = v[1];
					vert.xyz[2] = v[2];
				}
				else if( token == "st" )
				{
					if( !src.ExpectTokenString( ":" ) )
					{
						delete mesh;
						src.Error( "MapPolygonMesh::ParseJSON: EOF without closing brace" );
						return NULL;
					}

					if( !src.Parse1DMatrixJSON( 2, v ) )
					{
						delete mesh;
						src.Error( "MapPolygonMesh::ParseJSON: bad vertex column data" );
						return NULL;
					}

					vert.SetTexCoord( v[0], v[1] );
				}
				else if( token == "normal" )
				{
					if( !src.ExpectTokenString( ":" ) )
					{
						delete mesh;
						src.Error( "MapPolygonMesh::ParseJSON: EOF without closing brace" );
						return NULL;
					}

					if( !src.Parse1DMatrixJSON( 3, v ) )
					{
						delete mesh;
						src.Error( "MapPolygonMesh::ParseJSON: bad vertex column data" );
						return NULL;
					}

					idVec3 n( v[0], v[1], v[2] );
					vert.SetNormal( n );
				}
			}
		}


		if( token == "polygons" )
		{
			MapPolygon* polygon = NULL;

			while( true )
			{
				if( !src.ReadToken( &token ) )
				{
					src.Error( "MapPolygonMesh::ParseJSON: EOF without closing brace" );
					return NULL;
				}

				if( token == "{" )
				{
					polygon = &mesh->polygons.Alloc();
					continue;
				}

				if( token == "]" )
				{
					break;
				}

				if( token == "," )
				{
					continue;
				}

				if( token == "material" )
				{
					if( !src.ExpectTokenString( ":" ) )
					{
						delete mesh;
						src.Error( "MapPolygonMesh::ParseJSON: EOF without closing brace" );
						return NULL;
					}

					src.ReadToken( &token );
					if( token.type == TT_STRING )
					{
						polygon->SetMaterial( token );
					}
				}
				else if( token == "indices" )
				{
					idList<int> indices;

					while( true )
					{
						if( !src.ReadToken( &token ) )
						{
							src.Error( "MapPolygonMesh::ParseJSON: EOF without closing brace" );
							return NULL;
						}

						if( token == "]" )
						{
							// reverse order from Blender
							for( int i = indices.Num() - 1; i >= 0; i-- )
							{
								polygon->AddIndex( indices[i] );
							}
							break;
						}
						else if( token.type == TT_NUMBER )
						{
							int index = token.GetIntValue();
							indices.Append( index );
						}
						else if( token == "," )
						{
							continue;
						}
					}
				}
			}
		}
	}

	mesh->SetContents();

	return mesh;
}

void MapPolygonMesh::SetContents()
{
	if( polygons.Num() < 1 )
	{
		contents = CONTENTS_SOLID;
		opaque = true;

		return;
	}

	int			c2;

	MapPolygon* poly = &polygons[0];

	const idMaterial* mat = declManager->FindMaterial( poly->GetMaterial() );
	contents = mat->GetContentFlags();

	//b->contentShader = s->material;
	bool mixed = false;

	// a brush is only opaque if all sides are opaque
	opaque = true;

	for( int i = 1 ; i < polygons.Num() ; i++ )
	{
		poly = &polygons[i];

		const idMaterial* mat2 = declManager->FindMaterial( poly->GetMaterial() );

		c2 = mat2->GetContentFlags();
		if( c2 != contents )
		{
			mixed = true;
			contents |= c2;
		}

		if( mat2->Coverage() != MC_OPAQUE )
		{
			opaque = false;
		}
	}
}

unsigned int MapPolygonMesh::GetGeometryCRC() const
{
	int i;
	unsigned int crc = 0;
	for( i = 0; i < verts.Num(); i++ )
	{
#if 0
		crc ^= StringCRC( ( verts[i].xyz * ( i + 1 ) ).ToString() );
#else
		crc ^= FloatCRC( verts[i].xyz.x * ( i + 1 ) );
		crc ^= FloatCRC( verts[i].xyz.y * ( i + 1 ) );
		crc ^= FloatCRC( verts[i].xyz.z * ( i + 1 ) );
#endif
	}

	for( i = 0; i < polygons.Num(); i++ )
	{
		const MapPolygon& poly = polygons[i];
		crc ^= StringCRC( poly.GetMaterial() + idStr( i ) );
	}

	return crc;
}

bool MapPolygonMesh::IsAreaportal() const
{
	return ( ( contents & CONTENTS_AREAPORTAL ) != 0 );
}

void MapPolygonMesh::GetBounds( idBounds& bounds ) const
{
	if( !verts.Num() )
	{
		bounds.Clear();
		return;
	}


	bounds[0] = bounds[1] = verts[0].xyz;
	for( int i = 1; i < verts.Num(); i++ )
	{
		const idVec3& p = verts[i].xyz;

		if( p.x < bounds[0].x )
		{
			bounds[0].x = p.x;
		}
		else if( p.x > bounds[1].x )
		{
			bounds[1].x = p.x;
		}
		if( p.y < bounds[0].y )
		{
			bounds[0].y = p.y;
		}
		else if( p.y > bounds[1].y )
		{
			bounds[1].y = p.y;
		}
		if( p.z < bounds[0].z )
		{
			bounds[0].z = p.z;
		}
		else if( p.z > bounds[1].z )
		{
			bounds[1].z = p.z;
		}
	}
}

bool idMapFile::ConvertToPolygonMeshFormat()
{
	int count = GetNumEntities();
	for( int j = 0; j < count; j++ )
	{
		idMapEntity* ent = GetEntity( j );
		if( ent )
		{
			idStr classname = ent->epairs.GetString( "classname" );

			//if( classname == "worldspawn" )
			{
				for( int i = 0; i < ent->GetNumPrimitives(); i++ )
				{
					idMapPrimitive*	mapPrim;

					mapPrim = ent->GetPrimitive( i );
					if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
					{
						MapPolygonMesh* meshPrim = new MapPolygonMesh();
						meshPrim->epairs.Copy( mapPrim->epairs );

						meshPrim->ConvertFromBrush( static_cast<idMapBrush*>( mapPrim ), j, i );
						ent->primitives[ i ] = meshPrim;

						delete mapPrim;

						continue;
					}
					else if( mapPrim->GetType() == idMapPrimitive::TYPE_PATCH )
					{
						MapPolygonMesh* meshPrim = new MapPolygonMesh();
						meshPrim->epairs.Copy( mapPrim->epairs );

						meshPrim->ConvertFromPatch( static_cast<idMapPatch*>( mapPrim ), j, i );
						ent->primitives[ i ] = meshPrim;

						delete mapPrim;

						continue;
					}
				}
			}
		}
	}

	return true;
}

bool idMapFile::ConvertToValve220Format( bool recalcPlanePoints )
{
	valve220Format = true;

	idDict classTypeOverview;
	idStrList textureCollections;

	int tbGroupID = 7;

	// just an idea but we can assume that we have no TB groups in the file
	// because we are calling this command for the original Doom 3 BFG .map files
	/*
	idList<int> tbGroupIDs;

	// collect TrenchBroom group IDs
	for( int j = 0; j < count; j++ )
	{
		idMapEntity* ent = GetEntity( j );
		if( ent )
		{
			//idStr classname = ent->epairs.GetString( "classname" );
			const char* name = ent->epairs.GetString( "classname" );
			const char* groupType = ent->epairs.GetString( "_tb_type" );

			if( idStr::Icmp( name, "func_group" ) == 0 && ( idStr::Icmp( groupType, "_tb_group" ) == 0 || idStr::Icmp( groupType, "_tb_layer" ) == 0 ) )
			{
				int id = ent->epairs.GetInt( "_tb_id", -1 );
				tbGroupIDs.AddUnique( id );
			}
		}
	}
	*/

	int count = GetNumEntities();
	for( int j = 0; j < count; j++ )
	{
		idMapEntity* ent = GetEntity( j );
		if( ent )
		{
			idStr classname = ent->epairs.GetString( "classname" );

			// build entity transform
			idVec3 origin;
			origin.Zero();

			idMat3 rot;
			rot.Identity();

			idStr name = ent->epairs.GetString( "name" );

			origin = ent->epairs.GetVector( "origin", "0 0 0" );

			// an idDoor without "movedir" moves along "angle" and resets its axis on spawn (idDoor::Spawn),
			// so there "angle" is a direction and no key orients the entity; only brush entities need the def
			const char* spawnClass = "";
			bool angleIsMoveDir = false;
			if( ent->GetNumPrimitives() > 0 )
			{
				const idDeclEntityDef* def = static_cast<const idDeclEntityDef*>( declManager->FindType( DECL_ENTITYDEF, classname, false ) );
				bool isDoor;
				if( def != NULL )
				{
					spawnClass = def->dict.GetString( "spawnclass" );
					isDoor = ( idStr::Cmp( spawnClass, "idDoor" ) == 0 );
				}
				else
				{
					isDoor = ( idStr::Icmpn( classname, "func_door", 9 ) == 0 );
				}
				angleIsMoveDir = isDoor && !ent->epairs.FindKey( "movedir" ) && ( def == NULL || !def->dict.FindKey( "movedir" ) );
			}

			if( !angleIsMoveDir && !ent->epairs.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", rot ) )
			{
				idAngles angles;

				if( ent->epairs.GetAngles( "angles", "0 0 0", angles ) )
				{
					if( angles.pitch != 0.0f || angles.yaw != 0.0f || angles.roll != 0.0f )
					{
						rot = angles.ToMat3();
					}
					else
					{
						rot.Identity();
					}
				}
				else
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
			//transform.Identity();

			const idKeyValue* modelPair = ent->epairs.FindKey( "model" );
			idStr model = ent->epairs.GetString( "model" );

			// HACK: convert every old .lwo, .ase model to an .obj proxy model so it can be displayed properly in TrenchBroom
			// this wouldn't be necessary for Doom 3 but it is for the BFG edition
			idStr ext;
			model.ExtractFileExtension( ext );

			if( ext.Icmp( "lwo" ) == 0 || ext.Icmp( "ase" ) == 0 || ext.Icmp( "dae" ) == 0 )
			{
				model.SetFileExtension( "obj" );
				model = "_tb/" + model;

				ent->epairs.Set( "proxymodel", model );
			}

			bool isBrushModel = ( ent->GetNumPrimitives() > 0 ) && ( idStr::Icmp( model.c_str(), name.c_str() ) == 0 );
			bool isLight = idStr::Icmp( classname, "light" ) == 0;

			// is this oldschool brushes & patches?
			if( isBrushModel )
			{
				if( isLight )
				{
					// we need to split this up into several entities
					// turn this entity into a func_static and create a separate light and func_group entity

					auto lightEnt = new( TAG_SYSTEM ) idMapEntity();
					entities.Append( lightEnt );

					// don't grab brushes or polys
					lightEnt->epairs.Copy( ent->epairs );

					// we can expect "light_origin" and "light_rotation" at this point from DoomEdit
					// replace them with "origin" and "angles"
					{
						idAngles angles;
						idMat3 mat;
						if( !ent->epairs.GetMatrix( "light_rotation", "1 0 0 0 1 0 0 0 1", mat ) )
						{
							if( !ent->epairs.GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", mat ) )
							{
								// RB: light_angles is specific for lights that have been modified by the editLights command
								// these lights have a static model and are not proper grouped using func_group
								if( ent->epairs.GetAngles( "light_angles", "0 0 0", angles ) )
								{
									angles[ 0 ] = idMath::AngleNormalize360( angles[ 0 ] );
									angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
									angles[ 2 ] = idMath::AngleNormalize360( angles[ 2 ] );

									mat = angles.ToMat3();
								}
								// RB: TrenchBroom interop
								// support "angles" like in Quake 3
								else if( ent->epairs.GetAngles( "angles", "0 0 0", angles ) )
								{
									angles[ 0 ] = idMath::AngleNormalize360( angles[ 0 ] );
									angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
									angles[ 2 ] = idMath::AngleNormalize360( angles[ 2 ] );

									mat = angles.ToMat3();
								}
								else
								{
									ent->epairs.GetFloat( "angle", "0", angles[ 1 ] );
									angles[ 0 ] = 0;
									angles[ 1 ] = idMath::AngleNormalize360( angles[ 1 ] );
									angles[ 2 ] = 0;
									mat = angles.ToMat3();
								}
							}
						}

						// fix degenerate identity matrices
						mat[0].FixDegenerateNormal();
						mat[1].FixDegenerateNormal();
						mat[2].FixDegenerateNormal();

						lightEnt->epairs.Delete( "light_rotation" );
						lightEnt->epairs.Delete( "light_angles" );
						lightEnt->epairs.Delete( "angle" );
						lightEnt->epairs.Delete( "model" );

						angles = mat.ToAngles();
						lightEnt->epairs.SetAngles( "angles", angles );

						idVec3 lightOrigin = ent->epairs.GetVector( "light_origin", "0 0 0" );
						lightEnt->epairs.SetVector( "origin", lightOrigin );
						lightEnt->epairs.Delete( "light_origin" );

						lightEnt->epairs.SetInt( "_tb_group", tbGroupID );
					}

					// turn this entity into a func_static and give it a new unique name
					ent->epairs.Set( "classname", "func_static" );
					idStr uniqueName = GetUniqueEntityName( "light_model" );

					ent->epairs.Set( "name", uniqueName );
					ent->epairs.Set( "model", uniqueName );

					// link idLight to func_static entity for syncing color/broken model using new modelTarget key
					lightEnt->epairs.Set( "modelTarget", uniqueName );
					ent->epairs.SetInt( "_tb_group", tbGroupID );

					// strip any light specific data
					ent->epairs.Delete( "light_origin" );
					ent->epairs.Delete( "light_rotation" );
					ent->epairs.Delete( "light_radius" );
					ent->epairs.Delete( "light_center" );
					ent->epairs.Delete( "angles" );
					ent->epairs.Delete( "angle" );
					ent->epairs.Delete( "noshadows" );
					ent->epairs.Delete( "nodiffuse" );
					ent->epairs.Delete( "nospecular" );
					ent->epairs.Delete( "falloff" );
					ent->epairs.Delete( "texture" );

					// add group entity
					auto groupEnt = new( TAG_SYSTEM ) idMapEntity();
					entities.Append( groupEnt );

					groupEnt->epairs.Set( "classname", "func_group" );
					uniqueName = GetUniqueEntityName( "light_group" );
					groupEnt->epairs.Set( "name", uniqueName );
					groupEnt->epairs.Set( "_tb_name", uniqueName );
					groupEnt->epairs.Set( "_tb_type", "_tb_group" );
					groupEnt->epairs.SetInt( "_tb_id", tbGroupID );

					tbGroupID++;
				}

				if( angleIsMoveDir )
				{
					// keep the direction verbatim so the -1 (up) and -2 (down) codes survive; Set shares the
					// pooled value string of "angle", so it must come before Delete( "angle" ) below
					const char* moveDir;
					if( ent->epairs.GetString( "angle", "", &moveDir ) )
					{
						ent->epairs.Set( "movedir", moveDir );
					}
				}

				// brush entities never carry orientation keys: a rotation is baked into the primitives below
				ent->epairs.Delete( "rotation" );
				ent->epairs.Delete( "angles" );
				ent->epairs.Delete( "angle" );

				bool removedOrigin = false;
				if( !transform.IsIdentity() ) //&& !isLight )
				{
					ent->epairs.Delete( "origin" );

					removedOrigin = true;
				}

				// bake the rotation the engine applies at spawn: it turns the primitives about
				// the entity origin, which a Valve 220 origin brush moves to originOffset
				bool bakeRotation = !rot.IsIdentity();
				idVec3 pivot = ent->originOffset;
				idVec3 mapPivot = pivot + origin;

				if( bakeRotation )
				{
					// these movers run their motion in the entity frame (idPendulum swings in roll on top of the axis,
					// idRotater spins about x_axis / y_axis, scripted rotateTo / rotateOnce take absolute angles),
					// so with the rotation baked and the axis left identity they move about world axes
					static const char* const entityFrameMovers[] = { "idMover", "idElevator", "idMover_Periodic", "idPendulum", "idRotater", "idBobber", "idRiser", NULL };
					for( int m = 0; entityFrameMovers[m] != NULL; m++ )
					{
						if( idStr::Cmp( spawnClass, entityFrameMovers[m] ) == 0 )
						{
							common->Warning( "ConvertToValve220Format: %s '%s' (%s) had its rotation ( %s ) baked into its primitives; its motion now runs about world axes, check it", classname.c_str(), name.c_str(), spawnClass, rot.ToAngles().ToString() );
							break;
						}
					}
				}

				// convert brushes
				for( int i = 0; i < ent->GetNumPrimitives(); i++ )
				{
					idMapPrimitive*	mapPrim;

					mapPrim = ent->GetPrimitive( i );
					if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
					{
						idMapBrush* brushPrim = static_cast<idMapBrush*>( mapPrim );
						for( int s = 0; s < brushPrim->GetNumSides(); s++ )
						{
							idMapBrushSide* side = brushPrim->GetSide( s );

							// converts the projection in entity space and only translates; Valve 220 sides come back
							// untouched from it, but they are rotated below like the rest
							side->ConvertToValve220Format( transform, textureCollections );

							if( bakeRotation )
							{
								// the plane is in entity space, the plane points and the texture are in map space
								side->SetPlane( side->GetPlane().Rotate( pivot, rot ) );

								for( int k = 0; k < 3; k++ )
								{
									side->planepts[k] = ( side->planepts[k] - mapPivot ) * rot + mapPivot;
								}
								side->ClearPlanePointsDouble();	//puncho - Phase 2C P2.4: the points turned in float are the side's points

								// turn the texture with the face and shift it so it stays attached
								for( int k = 0; k < 2; k++ )
								{
									idVec3 texAxis = side->texValve[k].ToVec3();
									idVec3 rotatedAxis = texAxis * rot;

									// drop the float noise of the turn ( 1e-8 instead of 0, and -0 ) before it is written
									for( int c = 0; c < 3; c++ )
									{
										if( idMath::Fabs( rotatedAxis[c] ) < 1e-6f )
										{
											rotatedAxis[c] = 0.0f;
										}
									}

									side->texValve[k][3] += ( mapPivot * texAxis - mapPivot * rotatedAxis ) / side->texScale[k];
									side->texValve[k].ToVec3() = rotatedAxis;
								}
							}
						}

						// RB: this shouldn't necessary but the initial plane definitions are at the border of the max world size
						// so with this function we get sane values that are within the brush boundaries
						if( recalcPlanePoints )
						{
							brushPrim->SetPlanePointsFromWindings( transform.GetTranslation(), j, i );
						}
					}
					else if( mapPrim->GetType() == idMapPrimitive::TYPE_PATCH )
					{
						idMapPatch* patch = static_cast<idMapPatch*>( mapPrim );

						// idMapEntity::Write adds back only the "origin" key, so bake it like the brush plane points
						if( removedOrigin )
						{
							for( int v = 0; v < patch->GetWidth() * patch->GetHeight(); v++ )
							{
								idVec3& xyz = ( *patch )[v].xyz;
								if( bakeRotation )
								{
									xyz = ( xyz - pivot ) * rot + pivot;
								}
								xyz += origin;
							}
						}

						idMapFile::AddMaterialToCollection( patch->GetMaterial(), textureCollections );
					}
				}

				// add origin brush as a replacement for the removed "origin" key
				if( removedOrigin && ( origin != vec3_origin ) )
				{
					idMapBrush* originBrush = idMapBrush::MakeOriginBrush( origin, vec3_one );
					ent->AddPrimitive( originBrush );

					//ent->CalculateBrushOrigin();
					ent->originOffset = origin;
				}

				// collect some statistics

				const idKeyValue* kv = classTypeOverview.FindKey( classname );
				if( kv && kv->GetValue().Length() )
				{
					if( idStr::Icmp( kv->GetValue().c_str(), "PointClass" ) == 0 && idStr::Icmp( kv->GetValue().c_str(), "Mixed" ) != 0 )
					{
						classTypeOverview.Set( classname, "Mixed" );
					}
				}
				else
				{
					classTypeOverview.Set( classname, "BrushClass" );
				}
			}
			else
			{
				// just a regular entity

				// TrenchBroom doesn't allow models for SolidClasses so use helper classes instead
				if( idStr::Icmp( classname, "func_static" ) == 0 && idStr::Icmp( model.c_str(), classname.c_str() ) != 0 )
				{
					ent->epairs.Set( "classname", "misc_model" );
				}
				else if( idStr::Icmp( classname, "func_bobbing" ) == 0 && idStr::Icmp( model.c_str(), classname.c_str() ) != 0 )
				{
					ent->epairs.Set( "classname", "func_bobbing_model" );
				}
				else if( idStr::Icmp( classname, "func_door" ) == 0 && idStr::Icmp( model.c_str(), classname.c_str() ) != 0 )
				{
					ent->epairs.Set( "classname", "func_door_model" );
				}
				else if( idStr::Icmp( classname, "func_elevator" ) == 0 && idStr::Icmp( model.c_str(), classname.c_str() ) != 0 )
				{
					ent->epairs.Set( "classname", "func_elevator_model" );
				}
				else if( idStr::Icmp( classname, "func_mover" ) == 0 && idStr::Icmp( model.c_str(), classname.c_str() ) != 0 )
				{
					ent->epairs.Set( "classname", "func_mover_amodel" );
				}
				else if( idStr::Icmp( classname, "func_rotating" ) == 0 && idStr::Icmp( model.c_str(), classname.c_str() ) != 0 )
				{
					ent->epairs.Set( "classname", "func_rotating_model" );
				}
				else if( idStr::Icmp( classname, "func_plat" ) == 0 && idStr::Icmp( model.c_str(), classname.c_str() ) != 0 )
				{
					ent->epairs.Set( "classname", "func_plat_model" );
				}

				// replace "rotation" with angles because it is not supported by TrenchBroom
				if( ent->epairs.FindKey( "rotation" ) )
				{
					ent->epairs.Delete( "rotation" );

					idAngles angles = rot.ToAngles();
					ent->epairs.SetAngles( "angles", angles );
				}

				const idKeyValue* kv = classTypeOverview.FindKey( classname );
				if( kv && kv->GetValue().Length() )
				{
					if( idStr::Icmp( kv->GetValue().c_str(), "BrushClass" ) == 0 && idStr::Icmp( kv->GetValue().c_str(), "Mixed" ) != 0 )
					{
						classTypeOverview.Set( classname, "Mixed" );
					}
				}
				else
				{
					classTypeOverview.Set( classname, "PointClass" );
				}
			}
		}
	}

	idMapEntity* worldspawn = GetEntity( 0 );
	if( worldspawn )
	{
		//worldspawn->epairs.Set( "_tb_textures", "textures/common;textures/editor;textures/decals;textures/decals2" );

		idStr list;
		for( int i = 0; i < textureCollections.Num(); i++ )
		{
			list += textureCollections[ i ];

			if( i != ( textureCollections.Num() - 1 ) )
			{
				list += ";";
			}
		}

		worldspawn->epairs.Set( "_tb_textures", list );
		worldspawn->epairs.Set( "_tb_def", "builtin:DOOM-3-all.fgd" );
	}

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

	idLib::Printf( "\nPointClasses:\n" );
	for( int i = 0; i < n; i++ )
	{
		const idKeyValue* kv = classTypeOverview.GetKeyVal( i );

		if( kv->GetValue() == "PointClass" )
		{
			idLib::Printf( "'%s'\n", kv->GetKey().c_str() );
		}
	}

	idLib::Printf( "\nMixedClasses:\n" );
	for( int i = 0; i < n; i++ )
	{
		const idKeyValue* kv = classTypeOverview.GetKeyVal( i );

		if( kv->GetValue() == "Mixed" )
		{
			idLib::Printf( "'%s'\n", kv->GetKey().c_str() );
		}
	}

	return true;
}

void idMapFile::ClassifyEntitiesForTrenchBroom( idDict& classTypeOverview )
{
	int count = GetNumEntities();
	for( int j = 0; j < count; j++ )
	{
		idMapEntity* ent = GetEntity( j );
		if( ent )
		{
			idStr classname = ent->epairs.GetString( "classname" );
			idStr name = ent->epairs.GetString( "name" );

			const idKeyValue* modelPair = ent->epairs.FindKey( "model" );
			idStr model = ent->epairs.GetString( "model" );

			bool isBrushModel = ( ent->GetNumPrimitives() > 0 ) && ( idStr::Icmp( model.c_str(), name.c_str() ) == 0 );

			// is this oldschool brushes & patches?
			if( isBrushModel )
			{
				const idKeyValue* kv = classTypeOverview.FindKey( classname );
				if( kv && kv->GetValue().Length() )
				{
					if( idStr::Icmp( kv->GetValue().c_str(), "PointClass" ) == 0 && idStr::Icmp( kv->GetValue().c_str(), "Mixed" ) != 0 )
					{
						classTypeOverview.Set( classname, "Mixed" );
					}
				}
				else
				{
					classTypeOverview.Set( classname, "BrushClass" );
				}
			}
			else
			{
				const idKeyValue* kv = classTypeOverview.FindKey( classname );
				if( kv && kv->GetValue().Length() )
				{
					if( idStr::Icmp( kv->GetValue().c_str(), "BrushClass" ) == 0 && idStr::Icmp( kv->GetValue().c_str(), "Mixed" ) != 0 )
					{
						classTypeOverview.Set( classname, "Mixed" );
					}
				}
				else
				{
					classTypeOverview.Set( classname, "PointClass" );
				}
			}
		}
	}
}

bool idMapFile::ConvertQuakeToDoom()
{
	idStrList textureCollections;

	int count = GetNumEntities();
	for( int j = 0; j < count; j++ )
	{
		idMapEntity* ent = GetEntity( j );
		if( ent )
		{
			bool isWorldspawn = j == 0;

			if( !isWorldspawn )
			{
				idStr classname = ent->epairs.GetString( "classname" );

				const idKeyValue* targetnamePair = ent->epairs.FindKey( "targetname" );
				if( targetnamePair )
				{
					ent->epairs.Set( "name", targetnamePair->GetValue() );
					ent->epairs.Delete( "targetname" );
				}

				const idKeyValue* namePair = ent->epairs.FindKey( "name" );
				if( !namePair )
				{
					idStr uniqueName = GetUniqueEntityName( classname );

					ent->epairs.Set( "name", uniqueName );
				}
				else
				{
					// is there a name clash with another entity?
					bool clash = false;

					for( int i = 1; i < count; i++ )
					{
						if( i == j )
						{
							continue;
						}

						idMapEntity* otherEnt = GetEntity( i );

						const idKeyValue* otherNamePair = otherEnt->epairs.FindKey( "name" );
						if( otherNamePair && !otherNamePair->GetValue().IsEmpty() && idStr::Cmp( namePair->GetValue(), otherNamePair->GetValue() ) == 0 )
						{
							// both entities have the same name, give this one a new name
							idStr uniqueName = GetUniqueEntityName( classname );

							ent->epairs.Set( "name", uniqueName );
							break;
						}
					}
				}

				if( idStr::Icmp( classname, "func_wall" ) == 0 )
				{
					ent->epairs.Set( "classname", "func_static" );
				}

				if( idStr::Icmp( classname, "func_detail" ) == 0 )
				{
					ent->epairs.Set( "classname", "func_static" );
				}

				// fix light color range
				if( idStr::Icmp( classname, "light" ) == 0 )
				{
					idVec3		color;
					ent->epairs.GetVector( "_color", "1 1 1", color );

					if( color.x > 1 || color.y > 1 || color.z > 1 )
					{
						color.x *= 1.0f / 255;
						color.y *= 1.0f / 255;
						color.z *= 1.0f / 255;

						ent->epairs.SetVector( "_color", color );
					}
				}
			}

			if( ent->GetNumPrimitives() > 0 )
			{
				if( !isWorldspawn )
				{
					const idKeyValue* namePair = ent->epairs.FindKey( "name" );
					ent->epairs.Set( "model", namePair->GetValue() );
				}

				// map Wad brushes names to proper Doom 3 compatible material names
				for( int i = 0; i < ent->GetNumPrimitives(); i++ )
				{
					idMapPrimitive*	mapPrim;

					mapPrim = ent->GetPrimitive( i );
					if( mapPrim->GetType() == idMapPrimitive::TYPE_BRUSH )
					{
						idMapBrush* brushPrim = static_cast<idMapBrush*>( mapPrim );
						for( int s = 0; s < brushPrim->GetNumSides(); s++ )
						{
							idMapBrushSide* side = brushPrim->GetSide( s );
							idStr matName;
							WadTextureToMaterial( side->GetMaterial(), matName );
							side->SetMaterial( matName );

							idMapFile::AddMaterialToCollection( side->GetMaterial(), textureCollections );
						}
					}
					else if( mapPrim->GetType() == idMapPrimitive::TYPE_PATCH )
					{
						idMapPatch* patch = static_cast<idMapPatch*>( mapPrim );
						idMapFile::AddMaterialToCollection( patch->GetMaterial(), textureCollections );
					}
				}
			}
		}
	}

	idMapEntity* worldspawn = GetEntity( 0 );
	if( worldspawn )
	{
#if 1
		worldspawn->epairs.Set( "_tb_textures", "textures/common;textures/editor;textures/id1" );
#else
		TODO

		idStr list;
		for( int i = 0; i < textureCollections.Num(); i++ )
		{
			list += textureCollections[ i ];

			if( i != ( textureCollections.Num() - 1 ) )
			{
				list += ";";
			}
		}

		worldspawn->epairs.Set( "_tb_textures", list );
#endif
		worldspawn->epairs.Set( "_tb_def", "builtin:DOOM-3-slim.fgd" );
	}

	return true;
}

void idMapFile::FixDuplicatedNamesInGroupInstances()
{
	int count = GetNumEntities();
	for( int j = 1; j < count; j++ )
	{
		idMapEntity* ent = GetEntity( j );
		if( ent )
		{
			idStr classname = ent->epairs.GetString( "classname" );

			// only fix names in linked group lists
			const idKeyValue* groupPair = ent->epairs.FindKey( "_tb_group" );
			if( !groupPair )
			{
				continue;
			}

			const idKeyValue* namePair = ent->epairs.FindKey( "name" );
			if( !namePair )
			{
				idStr uniqueName = GetUniqueEntityName( classname );

				ent->epairs.Set( "name", uniqueName );
			}
			else
			{
				// is there a name clash with another entity?
				bool clash = false;

				for( int i = 1; i < count; i++ )
				{
					if( i == j )
					{
						continue;
					}

					idMapEntity* otherEnt = GetEntity( i );

					const idKeyValue* otherNamePair = otherEnt->epairs.FindKey( "name" );
					if( otherNamePair && !otherNamePair->GetValue().IsEmpty() && idStr::Cmp( namePair->GetValue(), otherNamePair->GetValue() ) == 0 )
					{
						// both entities have the same name, give this one a new name
						idStr uniqueName = GetUniqueEntityName( classname );

						ent->epairs.Set( "name", uniqueName );

						if( ent->GetNumPrimitives() > 0 )
						{
							ent->epairs.Set( "model", uniqueName );
						}
						break;
					}
				}
			}

			// fix light color range
			if( idStr::Icmp( classname, "light" ) == 0 )
			{
				idVec3		color;
				ent->epairs.GetVector( "_color", "1 1 1", color );

				if( color.x > 1 || color.y > 1 || color.z > 1 )
				{
					color.x *= 1.0f / 255;
					color.y *= 1.0f / 255;
					color.z *= 1.0f / 255;

					ent->epairs.SetVector( "_color", color );
				}
			}
		}
	}
}

void idMapFile::AddMaterialToCollection( const char* material, idStrList& textureCollections )
{
	idStr withoutPath = material;
	withoutPath.StripPath();

	idStr textureCollection = material;
	textureCollection.StripTrailingOnce( "/" + withoutPath );

	textureCollections.AddUnique( textureCollection );
}

#include "MapFile_quaketex.h"

void idMapFile::WadTextureToMaterial( const char* material, idStr& matName )
{
	for( int i = 0 ; i < numTextureConvertNames ; i++ )
	{
		if( !idStr::Icmp( material, textureConvertNames[i].quakeName ) )
		{
			matName = textureConvertNames[i].doomName;
			return;
		}
	}

	matName = material;
}


/*
============
RB idMapBrush::MakeOriginBrush

moved it here so Astyle won't mess up this file
============
*/
idMapBrush* idMapBrush::MakeOriginBrush( const idVec3& origin, const idVec3& scale )
{
	/*
	TrenchBroom

	// brush 0
	{
	( -1 -64 -16 ) ( -1 -63 -16 ) ( -1 -64 -15 ) rock/lfwall15_lanrock1 [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	( -64 -1 -16 ) ( -64 -1 -15 ) ( -63 -1 -16 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	( -64 -64 -1 ) ( -63 -64 -1 ) ( -64 -63 -1 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
	( 64 64 1 ) ( 64 65 1 ) ( 65 64 1 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
	( 64 1 16 ) ( 65 1 16 ) ( 64 1 17 ) rock/lfwall15_lanrock1 [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	( 1 64 16 ) ( 1 64 17 ) ( 1 65 16 ) rock/lfwall15_lanrock1 [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
	}
	*/

	const char* tbUnitBrush = R"(
( -1 -64 -16 ) ( -1 -63 -16 ) ( -1 -64 -15 ) common/origin [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( -64 -1 -16 ) ( -64 -1 -15 ) ( -63 -1 -16 ) common/origin [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( -64 -64 -1 ) ( -63 -64 -1 ) ( -64 -63 -1 ) common/origin [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
( 64 64 1 ) ( 64 65 1 ) ( 65 64 1 ) common/origin [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 0.5 0.5
( 64 1 16 ) ( 65 1 16 ) ( 64 1 17 ) common/origin [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
( 1 64 16 ) ( 1 64 17 ) ( 1 65 16 ) common/origin [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 0.5 0.5
}
}
)";

	idLexer src( LEXFL_NOSTRINGCONCAT | LEXFL_NOSTRINGESCAPECHARS | LEXFL_ALLOWPATHNAMES );

	src.LoadMemory( tbUnitBrush, strlen( tbUnitBrush), "Origin Brush" );
	idMapBrush* brush = idMapBrush::ParseValve220( src, origin );

	idMat3 axis;
	axis.Identity();

	axis[0][0] = scale.x;
	axis[1][1] = scale.y;
	axis[2][2] = scale.z;

	idMat4 transform( axis, origin );

	for( int i = 0; i < brush->GetNumSides(); i++ )
	{
		auto side = brush->GetSide( i );

		side->planepts[0] *= transform;
		side->planepts[1] *= transform;
		side->planepts[2] *= transform;
		side->ClearPlanePointsDouble();	//puncho - Phase 2C P2.4: the transformed float points are the side's points
	}

	return brush;
}

// RB end
