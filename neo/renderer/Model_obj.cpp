/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2019 Justin Marshall (IcedTech)
Copyright (C) 2021 Robert Beckebans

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


#include "Model_obj.h"
#include <cmath>

/*
======================================================================

	Parses Wavefront export files. This parser is designed to work with Blender and 3D Studio Max


	The goal is to parse the information into memory exactly as it is
	represented in the file.  Users of the data will then move it
	into a form that is more convenient for them.

======================================================================
*/


/*
=================
OBJ_Parse
=================
*/
objModel_t* OBJ_Parse( const char* fileName, const char* objFileBuffer, int length )
{
	objModel_t* model = new( TAG_MODEL ) objModel_t;

	// total
	idList<idVec3> vertexes;
	idList<idVec2> texCoords;
	idList<idVec3> normals;

	// current object or group
	idList<idVec3>		objVertexes;
	idList<idVec2>		objTexCoords;
	idList<idVec3>		objNormals;
	idList<int>			objIndices;
	bool				groupHasExplicitNormals = false;

	idStrStatic< MAX_OSPATH >	material;

	auto flushCurrentGroup = [&]()
	{
		if( objVertexes.Num() > 0 && objIndices.Num() > 0 )
		{
			objObject_t* obj = new objObject_t;
			obj->material = material;
			obj->vertexes = objVertexes;
			obj->texcoords = objTexCoords;
			if( groupHasExplicitNormals )
			{
				obj->normals = objNormals;
			}
			obj->indexes = objIndices;
			model->objects.Append( obj );
		}
		objVertexes.Clear();
		objTexCoords.Clear();
		objNormals.Clear();
		objIndices.Clear();
		groupHasExplicitNormals = false;
	};

	auto resolveObjIndex = []( int rawIdx, int poolSize ) -> int
	{
		if( rawIdx > 0 )
		{
			return rawIdx - 1;
		}
		if( rawIdx < 0 )
		{
			return poolSize + rawIdx;
		}
		return -1;
	};

	auto parseAsciiFloat = []( const char* s, const char** outEnd ) -> float
	{
		while( *s == ' ' || *s == '\t' )
		{
			s++;
		}
		const char* start = s;
		bool neg = false;
		if( *s == '-' )
		{
			neg = true;
			s++;
		}
		else if( *s == '+' )
		{
			s++;
		}
		double val = 0.0;
		bool anyDigit = false;
		while( *s >= '0' && *s <= '9' )
		{
			val = val * 10.0 + ( *s - '0' );
			anyDigit = true;
			s++;
		}
		if( *s == '.' )
		{
			s++;
			double frac = 0.1;
			while( *s >= '0' && *s <= '9' )
			{
				val += ( *s - '0' ) * frac;
				frac *= 0.1;
				anyDigit = true;
				s++;
			}
		}
		if( !anyDigit )
		{
			if( outEnd ) *outEnd = start;
			return 0.0f;
		}
		if( *s == 'e' || *s == 'E' )
		{
			const char* expStart = s;
			s++;
			bool expNeg = false;
			if( *s == '-' )
			{
				expNeg = true;
				s++;
			}
			else if( *s == '+' )
			{
				s++;
			}
			int expVal = 0;
			bool expDigits = false;
			while( *s >= '0' && *s <= '9' )
			{
				if( expVal < 400 )
				{
					expVal = expVal * 10 + ( *s - '0' );
				}
				expDigits = true;
				s++;
			}
			if( expDigits )
			{
				if( expVal >= 350 )
				{
					if( expNeg || val == 0.0 )
					{
						val = 0.0;
					}
					else
					{
						if( outEnd ) *outEnd = s;
						return 0.0f;
					}
				}
				else
				{
					val *= pow( 10.0, expNeg ? -expVal : expVal );
				}
			}
			else
			{
				s = expStart;
			}
		}
		if( outEnd ) *outEnd = s;
		const double signedVal = neg ? -val : val;
		if( !std::isfinite( signedVal ) )
		{
			return 0.0f;
		}
		const float result = ( float )signedVal;
		return std::isfinite( result ) ? result : 0.0f;
	};

	struct objFaceCorner_t
	{
		int v, vt, vn;
	};
	idList<objFaceCorner_t> poly;
	idList<idStr> warnedDirectives;

	const char* cur = objFileBuffer;
	const char* end = objFileBuffer + length;

	while( cur < end )
	{
		const char* lineEnd = cur;
		while( lineEnd < end && *lineEnd != '\n' && *lineEnd != '\r' )
		{
			lineEnd++;
		}
		idStr line;
		line.Append( cur, ( int )( lineEnd - cur ) );
		cur = lineEnd;
		while( cur < end && ( *cur == '\r' || *cur == '\n' ) )
		{
			cur++;
		}

		line.StripLeading( ' ' );
		line.StripLeading( '\t' );
		line.StripTrailingWhitespace();
		if( line.IsEmpty() || line[0] == '#' )
		{
			continue;
		}

		const char* p = line.c_str();
		int kwLen = 0;
		while( p[kwLen] != '\0' && p[kwLen] != ' ' && p[kwLen] != '\t' )
		{
			kwLen++;
		}
		idStr kw = line.Left( kwLen );
		const char* rest = p + kwLen;
		while( *rest == ' ' || *rest == '\t' )
		{
			rest++;
		}

		if( kw == "v" )
		{
			idVec3 vertex( 0.0f, 0.0f, 0.0f );
			const char* next = rest;
			vertex.x = parseAsciiFloat( rest, &next );
			if( next != rest )
			{
				vertex.y = parseAsciiFloat( next, &next );
				vertex.z = parseAsciiFloat( next, &next );
			}
			vertexes.Append( vertex );
		}
		else if( kw == "vt" )
		{
			idVec2 st( 0.0f, 1.0f );
			const char* next = rest;
			st.x = parseAsciiFloat( rest, &next );
			if( next != rest )
			{
				st.y = 1.0f - parseAsciiFloat( next, &next );
			}
			texCoords.Append( st );
		}
		else if( kw == "vn" )
		{
			idVec3 normal( 0.0f, 0.0f, 1.0f );
			const char* next = rest;
			normal.x = parseAsciiFloat( rest, &next );
			if( next != rest )
			{
				normal.y = parseAsciiFloat( next, &next );
				normal.z = parseAsciiFloat( next, &next );
			}
			normals.Append( normal );
		}
		else if( kw == "o" || kw == "g" )
		{
			flushCurrentGroup();
		}
		else if( kw == "usemtl" )
		{
			idStr newMat = rest;
			newMat.StripTrailingWhitespace();
			if( objVertexes.Num() > 0 && material != newMat )
			{
				flushCurrentGroup();
			}
			material = newMat;
		}
		else if( kw == "mtllib" || kw == "s" || kw == "l" || kw == "vp" || kw == "p" || kw == "usemap" || kw == "maplib" )
		{
			// Known non-surface OBJ metadata directives
		}
		else if( kw == "f" )
		{
			poly.SetNum( 0 );

			const char* s = rest;
			while( *s != '\0' )
			{
				while( *s == ' ' || *s == '\t' )
				{
					s++;
				}
				if( *s == '\0' || *s == '#' )
				{
					break;
				}

				char* after = nullptr;
				int rawV = ( int )strtol( s, &after, 10 );
				if( after == s )
				{
					while( *s != '\0' && *s != ' ' && *s != '\t' )
					{
						s++;
					}
					continue;
				}
				int rawVt = 0;
				int rawVn = 0;
				s = after;
				if( *s == '/' )
				{
					s++;
					if( *s != '/' && *s != ' ' && *s != '\t' && *s != '\0' )
					{
						rawVt = ( int )strtol( s, &after, 10 );
						s = after;
					}
					if( *s == '/' )
					{
						s++;
						if( *s != ' ' && *s != '\t' && *s != '\0' )
						{
							rawVn = ( int )strtol( s, &after, 10 );
							s = after;
						}
					}
				}

				objFaceCorner_t c;
				c.v = resolveObjIndex( rawV, vertexes.Num() );
				c.vt = resolveObjIndex( rawVt, texCoords.Num() );
				c.vn = resolveObjIndex( rawVn, normals.Num() );
				if( c.v >= 0 && c.v < vertexes.Num() )
				{
					poly.Append( c );
				}
			}

			if( poly.Num() < 3 )
			{
				continue;
			}

			for( int t = 1; t + 1 < poly.Num(); t++ )
			{
				const objFaceCorner_t triCorners[3] = { poly[0], poly[t], poly[t + 1] };
				const idVec3& p0 = vertexes[triCorners[0].v];
				const idVec3& p1 = vertexes[triCorners[1].v];
				const idVec3& p2 = vertexes[triCorners[2].v];
				idVec3 faceN = ( p1 - p0 ).Cross( p2 - p0 );
				if( faceN.Normalize() == 0.0f )
				{
					faceN.Set( 0.0f, 0.0f, 1.0f );
				}

				for( int k = 0; k < 3; k++ )
				{
					const objFaceCorner_t& c = triCorners[k];
					const bool hasExplicitN = ( c.vn >= 0 && c.vn < normals.Num() );
					if( hasExplicitN )
					{
						groupHasExplicitNormals = true;
					}
					objVertexes.Append( vertexes[c.v] );
					objTexCoords.Append( ( c.vt >= 0 && c.vt < texCoords.Num() ) ? texCoords[c.vt] : idVec2( 0.0f, 0.0f ) );
					objNormals.Append( hasExplicitN ? normals[c.vn] : faceN );
					objIndices.Append( objIndices.Num() );
				}
			}
		}
		else
		{
			bool alreadyWarned = false;
			for( int w = 0; w < warnedDirectives.Num(); w++ )
			{
				if( warnedDirectives[w] == kw )
				{
					alreadyWarned = true;
					break;
				}
			}
			if( !alreadyWarned )
			{
				warnedDirectives.Append( kw );
				common->Warning( "OBJ_Parse(%s): ignoring unknown directive '%s'", fileName, kw.c_str() );
			}
		}
	}

	flushCurrentGroup();
	return model;
}

/*
=================
OBJ_Load
=================
*/
objModel_t* OBJ_Load( const char* fileName )
{
	char* objBuffer;
	ID_TIME_T timeStamp;
	objModel_t* obj;

	int objBufferLen = fileSystem->ReadFile( fileName, ( void** )&objBuffer, &timeStamp );
	if( objBufferLen <= 0 || objBuffer == nullptr )
	{
		return NULL;
	}

	obj = OBJ_Parse( fileName, objBuffer, objBufferLen );
	obj->timeStamp = timeStamp;

	fileSystem->FreeFile( objBuffer );

	return obj;
}

/*
=================
OBJ_Free
=================
*/
void OBJ_Free( objModel_t* model )
{
	if( !model )
	{
		return;
	}

	for( int i = 0; i < model->objects.Num(); i++ )
	{
		objObject_t* obj = model->objects[i];

		delete obj;
	}

	model->objects.Clear();

	delete model;
}
