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

#include <atomic>
#include "../renderer/MediaLayers.h"

namespace
{

std::atomic<int> declElementRevision( 1 );

const char* const RESERVED_ELEMENT_KEYS[] =
{
	"density", "viscosity", "yield", "film", "rise", "spread", "thin",
	"contents", "damage", "drownSeconds", "sight", "suffocates", "toxic", "scald",
	"snd_flow", "fx_splash", "surface", "ior", "absorption", "frost", "waves",
	"caustics", "mirror", "glow", "load", "burnRate", "smokeYield", "flame",
	"entrain", "wetDarken", "wetRough", "drySeconds", "light"
};

bool IsReservedElementKey( const idStr& key )
{
	for( unsigned i = 0; i < sizeof( RESERVED_ELEMENT_KEYS ) / sizeof( RESERVED_ELEMENT_KEYS[0] ); i++ )
	{
		if( key.Icmp( RESERVED_ELEMENT_KEYS[i] ) == 0 )
		{
			return true;
		}
	}
	return false;
}

int ParseMediaEdgeType( const idStr& s, bool& ok )
{
	ok = true;
	if( s.Icmp( "fbm" ) == 0 || s.Icmp( "1" ) == 0 )
	{
		return MEDIA_NOISE_FBM;
	}
	if( s.Icmp( "worley" ) == 0 || s.Icmp( "2" ) == 0 )
	{
		return MEDIA_NOISE_WORLEY;
	}
	if( s.Icmp( "perlinworley" ) == 0 || s.Icmp( "3" ) == 0 )
	{
		return MEDIA_NOISE_PERLINWORLEY;
	}
	if( s.Icmp( "steerable" ) == 0 || s.Icmp( "6" ) == 0 )
	{
		return MEDIA_NOISE_STEERABLE;
	}
	ok = false;
	return MEDIA_NOISE_FBM;
}

} // namespace

/*
===================
idDeclElement::GetRevision
===================
*/
int idDeclElement::GetRevision()
{
	return declElementRevision.load( std::memory_order_acquire );
}

/*
===================
idDeclElement::idDeclElement
===================
*/
idDeclElement::idDeclElement()
{
	FreeData();
}

size_t idDeclElement::Size() const
{
	return sizeof( idDeclElement ) + elemClass.Allocated() + reservedParms.Allocated();
}

const char* idDeclElement::DefaultDefinition() const
{
	return "{\n\tclass low\n\tdistance 256\n\talbedo 0.9 0.9 0.9\n\tphaseG 0\n}";
}

void idDeclElement::FreeData()
{
	elemClass = "low";
	distance = 256.0f;
	albedo.Set( 0.9f, 0.9f, 0.9f );
	phaseG = 0.0f;
	softness = 12.0f;
	edgeType = MEDIA_NOISE_FBM;
	edgeScale = 48.0f;
	edgeOctaves = 3;
	topNoise = 4.0f;
	topNoiseScale = 96.0f;
	topNoiseOctaves = 3;
	topNoiseDrift = 0.0f;

	hasSoftness = false;
	hasEdgeType = false;
	hasEdgeScale = false;
	hasEdgeOctaves = false;
	hasTopNoise = false;
	hasTopNoiseScale = false;
	hasTopNoiseOctaves = false;
	hasTopNoiseDrift = false;
	reservedParms.Clear();
	declElementRevision.fetch_add( 1, std::memory_order_release );
}

bool idDeclElement::Parse( const char* text, const int textLength, bool allowBinaryVersion )
{
	idLexer src;
	src.LoadMemory( text, textLength, GetFileName(), GetLineNum() );
	src.SetFlags( DECL_LEXER_FLAGS );
	src.SkipUntilString( "{" );

	idToken tok;
	while( src.ReadToken( &tok ) )
	{
		if( tok == "}" )
		{
			break;
		}
		if( tok.Icmp( "class" ) == 0 )
		{
			idToken val;
			if( !src.ReadTokenOnLine( &val ) )
			{
				src.Warning( "element '%s': missing value for 'class'", GetName() );
				MakeDefault();
				return false;
			}
			if( val.Icmp( "bed" ) != 0 && val.Icmp( "liquid" ) != 0 && val.Icmp( "low" ) != 0 && val.Icmp( "high" ) != 0 )
			{
				src.Warning( "element '%s': unknown class '%s' (expected bed, liquid, low, high)", GetName(), val.c_str() );
				MakeDefault();
				return false;
			}
			elemClass = val;
		}
		else if( tok.Icmp( "distance" ) == 0 )
		{
			const float d = src.ParseFloat();
			distance = ( d > 0.0f ) ? d : 0.0f;
		}
		else if( tok.Icmp( "albedo" ) == 0 )
		{
			idToken c0, c1, c2;
			if( !src.ReadTokenOnLine( &c0 ) )
			{
				src.Warning( "element '%s': missing value for 'albedo'", GetName() );
				MakeDefault();
				return false;
			}
			const float v0 = idMath::ClampFloat( 0.0f, 1.0f, ( float )atof( c0.c_str() ) );
			if( src.ReadTokenOnLine( &c1 ) )
			{
				if( !src.ReadTokenOnLine( &c2 ) )
				{
					src.Warning( "element '%s': 'albedo' expects 1 or 3 numbers", GetName() );
					MakeDefault();
					return false;
				}
				albedo.Set(
					v0,
					idMath::ClampFloat( 0.0f, 1.0f, ( float )atof( c1.c_str() ) ),
					idMath::ClampFloat( 0.0f, 1.0f, ( float )atof( c2.c_str() ) ) );
			}
			else
			{
				albedo.Set( v0, v0, v0 );
			}
		}
		else if( tok.Icmp( "phaseG" ) == 0 || tok.Icmp( "phase" ) == 0 )
		{
			phaseG = idMath::ClampFloat( -0.99f, 0.99f, src.ParseFloat() );
		}
		else if( tok.Icmp( "softness" ) == 0 )
		{
			softness = Max( 0.0f, src.ParseFloat() );
			hasSoftness = true;
		}
		else if( tok.Icmp( "edge_type" ) == 0 )
		{
			idToken val;
			if( !src.ReadTokenOnLine( &val ) )
			{
				src.Warning( "element '%s': missing value for 'edge_type'", GetName() );
				MakeDefault();
				return false;
			}
			bool ok = false;
			edgeType = ParseMediaEdgeType( val, ok );
			if( !ok )
			{
				src.Warning( "element '%s': unknown edge_type '%s'", GetName(), val.c_str() );
				MakeDefault();
				return false;
			}
			hasEdgeType = true;
		}
		else if( tok.Icmp( "edge_scale" ) == 0 )
		{
			edgeScale = Max( 1.0f, src.ParseFloat() );
			hasEdgeScale = true;
		}
		else if( tok.Icmp( "edge_octaves" ) == 0 )
		{
			edgeOctaves = idMath::ClampInt( 1, 8, src.ParseInt() );
			hasEdgeOctaves = true;
		}
		else if( tok.Icmp( "top_noise" ) == 0 )
		{
			topNoise = Max( 0.0f, src.ParseFloat() );
			hasTopNoise = true;
		}
		else if( tok.Icmp( "top_noise_scale" ) == 0 )
		{
			topNoiseScale = Max( 1.0f, src.ParseFloat() );
			hasTopNoiseScale = true;
		}
		else if( tok.Icmp( "top_noise_octaves" ) == 0 )
		{
			topNoiseOctaves = idMath::ClampInt( 1, 8, src.ParseInt() );
			hasTopNoiseOctaves = true;
		}
		else if( tok.Icmp( "top_noise_drift" ) == 0 )
		{
			topNoiseDrift = idMath::ClampFloat( -1024.0f, 1024.0f, src.ParseFloat() );
			hasTopNoiseDrift = true;
		}
		else if( IsReservedElementKey( tok ) )
		{
			idStr rest;
			src.ParseRestOfLine( rest );
			reservedParms.Set( tok.c_str(), rest.c_str() );
		}
		else
		{
			src.Warning( "element '%s': unknown key '%s'", GetName(), tok.c_str() );
			src.SkipRestOfLine();
		}
	}

	declElementRevision.fetch_add( 1, std::memory_order_release );
	return true;
}

void idDeclElement::Print() const
{
	if( GetState() == DS_UNPARSED )
	{
		common->Printf( "element '%s': <unparsed>\n", GetName() );
		return;
	}
	common->Printf( "element '%s': class=%s distance=%.2f albedo=(%.3f %.3f %.3f) phaseG=%.2f\n",
					GetName(), elemClass.c_str(), distance, albedo.x, albedo.y, albedo.z, phaseG );
	if( reservedParms.GetNumKeyVals() > 0 )
	{
		common->Printf( "  reserved keys: %d\n", reservedParms.GetNumKeyVals() );
	}
}

/*
===================
idDeclReaction
===================
*/
idDeclReaction::idDeclReaction()
{
	FreeData();
}

size_t idDeclReaction::Size() const
{
	return sizeof( idDeclReaction ) + elemA.Allocated() + elemB.Allocated() + where.Allocated()
		   + givesElem[0].Allocated() + givesElem[1].Allocated() + eventName.Allocated();
}

const char* idDeclReaction::DefaultDefinition() const
{
	return "{\n}";
}

void idDeclReaction::FreeData()
{
	valid = false;
	elemA.Clear();
	elemB.Clear();
	where = "contact";
	usesA = 0;
	usesB = 0;
	givesElem[0].Clear();
	givesElem[1].Clear();
	givesCount[0] = 0;
	givesCount[1] = 0;
	numGives = 0;
	rate = 1.0f;
	heat = 0.0f;
	reach = 0;
	eventName.Clear();
}

bool idDeclReaction::ConflictsWithOther( const idDeclReaction* other ) const
{
	if( other == NULL || other == this || !other->valid )
	{
		return false;
	}
	if( numGives == 0 || other->numGives == 0 )
	{
		return false;
	}
	// Detect zero-deadband reversible cycles: A + B -> C [+ D] alongside C [+ D] -> A + B without endothermic barrier
	const bool outputsMatchOtherInputs =
		( numGives == 1 && other->elemA.Icmp( givesElem[0] ) == 0 && other->elemB.Icmp( givesElem[0] ) == 0 )
		|| ( numGives == 2 && ( ( other->elemA.Icmp( givesElem[0] ) == 0 && other->elemB.Icmp( givesElem[1] ) == 0 )
							|| ( other->elemA.Icmp( givesElem[1] ) == 0 && other->elemB.Icmp( givesElem[0] ) == 0 ) ) );
	const bool otherOutputsMatchMyInputs =
		( other->numGives == 1 && elemA.Icmp( other->givesElem[0] ) == 0 && elemB.Icmp( other->givesElem[0] ) == 0 )
		|| ( other->numGives == 2 && ( ( elemA.Icmp( other->givesElem[0] ) == 0 && elemB.Icmp( other->givesElem[1] ) == 0 )
									|| ( elemA.Icmp( other->givesElem[1] ) == 0 && elemB.Icmp( other->givesElem[0] ) == 0 ) ) );
	if( outputsMatchOtherInputs && otherOutputsMatchMyInputs && heat <= 0.0f && other->heat <= 0.0f )
	{
		return true;
	}
	return false;
}

bool idDeclReaction::ValidateSemantics() const
{
	if( elemA.IsEmpty() || elemB.IsEmpty() || numGives <= 0 )
	{
		common->Warning( "reaction '%s': requires non-empty 'a', 'b', and 'gives'", GetName() );
		return false;
	}
	if( where.Icmp( "contact" ) != 0 && where.Icmp( "arrival" ) != 0 && where.Icmp( "overlap" ) != 0 )
	{
		common->Warning( "reaction '%s': invalid 'where' value '%s'", GetName(), where.c_str() );
		return false;
	}
	if( usesA < 0 || usesB < 0 || ( usesA + usesB ) <= 0 )
	{
		common->Warning( "reaction '%s': invalid uses counts (%d, %d)", GetName(), usesA, usesB );
		return false;
	}
	if( rate <= 0.0f || reach < 0 )
	{
		common->Warning( "reaction '%s': invalid rate (%.3f) or reach (%d)", GetName(), rate, reach );
		return false;
	}
	const idDeclElement* declA = static_cast<const idDeclElement*>( declManager->FindType( DECL_ELEMENT, elemA.c_str(), false ) );
	const idDeclElement* declB = static_cast<const idDeclElement*>( declManager->FindType( DECL_ELEMENT, elemB.c_str(), false ) );
	if( declA == NULL || declB == NULL )
	{
		common->Warning( "reaction '%s': references unknown input element '%s' or '%s'", GetName(), elemA.c_str(), elemB.c_str() );
		return false;
	}
	bool allConserved = declA->IsConserved() && declB->IsConserved();
	int totalGives = 0;
	for( int i = 0; i < numGives; i++ )
	{
		if( givesCount[i] <= 0 )
		{
			common->Warning( "reaction '%s': non-positive product count for '%s'", GetName(), givesElem[i].c_str() );
			return false;
		}
		const idDeclElement* declOut = static_cast<const idDeclElement*>( declManager->FindType( DECL_ELEMENT, givesElem[i].c_str(), false ) );
		if( declOut == NULL )
		{
			common->Warning( "reaction '%s': references unknown product element '%s'", GetName(), givesElem[i].c_str() );
			return false;
		}
		if( !declOut->IsConserved() )
		{
			allConserved = false;
		}
		if( elemA.Icmp( elemB ) == 0 && givesElem[i].Icmp( elemA ) == 0 && givesCount[i] >= ( usesA + usesB ) )
		{
			common->Warning( "reaction '%s': self-reflexive amplification loop on '%s'", GetName(), elemA.c_str() );
			return false;
		}
		totalGives += givesCount[i];
	}
	if( allConserved && totalGives > ( usesA + usesB ) )
	{
		common->Warning( "reaction '%s': violates liquid/bed conservation (%d gives > %d uses)", GetName(), totalGives, usesA + usesB );
		return false;
	}
	return true;
}

bool idDeclReaction::Parse( const char* text, const int textLength, bool allowBinaryVersion )
{
	idLexer src;
	src.LoadMemory( text, textLength, GetFileName(), GetLineNum() );
	src.SetFlags( DECL_LEXER_FLAGS );
	src.SkipUntilString( "{" );

	idToken tok;
	bool anyKey = false;
	while( src.ReadToken( &tok ) )
	{
		if( tok == "}" )
		{
			break;
		}
		anyKey = true;
		if( tok.Icmp( "a" ) == 0 )
		{
			idToken v;
			if( !src.ReadTokenOnLine( &v ) ) { MakeDefault(); return false; }
			elemA = v;
		}
		else if( tok.Icmp( "b" ) == 0 )
		{
			idToken v;
			if( !src.ReadTokenOnLine( &v ) ) { MakeDefault(); return false; }
			elemB = v;
		}
		else if( tok.Icmp( "where" ) == 0 )
		{
			idToken v;
			if( !src.ReadTokenOnLine( &v ) ) { MakeDefault(); return false; }
			where = v;
		}
		else if( tok.Icmp( "uses" ) == 0 )
		{
			usesA = src.ParseInt();
			usesB = src.ParseInt();
		}
		else if( tok.Icmp( "gives" ) == 0 )
		{
			idToken e0, n0, e1, n1;
			if( !src.ReadTokenOnLine( &e0 ) || !src.ReadTokenOnLine( &n0 ) )
			{
				src.Warning( "reaction '%s': 'gives' requires '<element> <count>'", GetName() );
				MakeDefault();
				return false;
			}
			givesElem[0] = e0;
			givesCount[0] = atoi( n0.c_str() );
			numGives = 1;
			if( src.ReadTokenOnLine( &e1 ) )
			{
				if( !src.ReadTokenOnLine( &n1 ) )
				{
					src.Warning( "reaction '%s': second 'gives' term missing count", GetName() );
					MakeDefault();
					return false;
				}
				givesElem[1] = e1;
				givesCount[1] = atoi( n1.c_str() );
				numGives = 2;
			}
		}
		else if( tok.Icmp( "rate" ) == 0 )
		{
			rate = src.ParseFloat();
		}
		else if( tok.Icmp( "heat" ) == 0 )
		{
			heat = src.ParseFloat();
		}
		else if( tok.Icmp( "reach" ) == 0 )
		{
			idToken r;
			if( !src.ReadTokenOnLine( &r ) ) { MakeDefault(); return false; }
			reach = atoi( r.c_str() );
			if( reach < 1 )
			{
				src.Warning( "reaction '%s': explicit reach must be >= 1", GetName() );
				MakeDefault();
				return false;
			}
		}
		else if( tok.Icmp( "event" ) == 0 )
		{
			idToken v;
			if( !src.ReadTokenOnLine( &v ) ) { MakeDefault(); return false; }
			eventName = v;
		}
		else
		{
			src.Warning( "reaction '%s': unknown key '%s'", GetName(), tok.c_str() );
			src.SkipRestOfLine();
		}
	}

	if( !anyKey )
	{
		// Empty DefaultDefinition stub: stay cleanly defaulted without re-entering MakeDefault
		valid = false;
		return true;
	}
	if( !ValidateSemantics() )
	{
		MakeDefault();
		return false;
	}
	valid = true;

	// Parse sibling reactions iteratively (bounded depth 1) and reject both members of any
	// zero-deadband cycle deterministically so the outcome never depends on lookup order.
	static thread_local bool inReactionConflictCheck = false;
	if( !inReactionConflictCheck )
	{
		struct reactionConflictGuard_t
		{
			bool& flag;
			explicit reactionConflictGuard_t( bool& f ) : flag( f ) { flag = true; }
			~reactionConflictGuard_t() { flag = false; }
		};
		reactionConflictGuard_t guard( inReactionConflictCheck );

		const int nReact = declManager->GetNumDecls( DECL_REACTION );
		for( int i = 0; i < nReact; i++ )
		{
			declManager->DeclByIndex( DECL_REACTION, i, true );
		}

		idList<idDeclReaction*> conflicting;
		for( int i = 0; i < nReact; i++ )
		{
			const idDecl* di = declManager->DeclByIndex( DECL_REACTION, i, false );
			if( di == NULL || di->GetState() != DS_PARSED )
			{
				continue;
			}
			const idDeclReaction* ri = static_cast<const idDeclReaction*>( di );
			if( !ri->IsValidReaction() )
			{
				continue;
			}
			for( int j = i + 1; j < nReact; j++ )
			{
				const idDecl* dj = declManager->DeclByIndex( DECL_REACTION, j, false );
				if( dj == NULL || dj->GetState() != DS_PARSED )
				{
					continue;
				}
				const idDeclReaction* rj = static_cast<const idDeclReaction*>( dj );
				if( !rj->IsValidReaction() )
				{
					continue;
				}
				if( ri->ConflictsWithOther( rj ) )
				{
					common->Warning( "reaction '%s': zero-deadband cycle with '%s'", ri->GetName(), rj->GetName() );
					conflicting.AddUnique( const_cast<idDeclReaction*>( ri ) );
					conflicting.AddUnique( const_cast<idDeclReaction*>( rj ) );
				}
			}
		}
		for( int i = 0; i < conflicting.Num(); i++ )
		{
			conflicting[i]->MakeDefault();
		}
	}

	return valid;
}

void idDeclReaction::Print() const
{
	if( GetState() == DS_UNPARSED )
	{
		common->Printf( "reaction '%s': <unparsed>\n", GetName() );
		return;
	}
	if( !valid )
	{
		common->Printf( "reaction '%s': <defaulted/invalid>\n", GetName() );
		return;
	}
	common->Printf( "reaction '%s': %d %s + %d %s -> %d %s", GetName(), usesA, elemA.c_str(), usesB, elemB.c_str(), givesCount[0], givesElem[0].c_str() );
	if( numGives > 1 )
	{
		common->Printf( " + %d %s", givesCount[1], givesElem[1].c_str() );
	}
	common->Printf( " (%s, rate=%.2f, heat=%.1f, reach=%d)\n", where.c_str(), rate, heat, reach );
}
