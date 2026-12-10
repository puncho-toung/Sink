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

#ifndef __DECLELEMENT_H__
#define __DECLELEMENT_H__

/*
===============================================================================

	Track M ( WP-M1d ): element and reaction declarations ( base/decls/elements.decl ).
	idDeclElement defines optical & noise defaults that sync into the render world's
	MAX_MEDIA_ELEMENTS table when r_mediaElements == 1. idDeclReaction defines
	load-time-validated chemical / thermodynamic transition rules.

===============================================================================
*/

class idDeclElement : public idDecl
{
public:
							idDeclElement();

	virtual size_t			Size() const override;
	virtual const char*		DefaultDefinition() const override;
	virtual bool			Parse( const char* text, const int textLength, bool allowBinaryVersion = false ) override;
	virtual void			FreeData() override;
	virtual void			Print() const override;

	static int				GetRevision();

	const char*				GetClass() const { return elemClass.c_str(); }
	float					GetDistance() const { return distance; }
	const idVec3&			GetAlbedo() const { return albedo; }
	float					GetPhaseG() const { return phaseG; }
	float					GetAnchor() const { return elemClass.Icmp( "high" ) == 0 ? 1.0f : 0.0f; }
	bool					IsConserved() const { return elemClass.Icmp( "liquid" ) == 0 || elemClass.Icmp( "bed" ) == 0; }

	bool					HasSoftness() const { return hasSoftness; }
	float					GetSoftness() const { return softness; }
	bool					HasEdgeType() const { return hasEdgeType; }
	int						GetEdgeType() const { return edgeType; }
	bool					HasEdgeScale() const { return hasEdgeScale; }
	float					GetEdgeScale() const { return edgeScale; }
	bool					HasEdgeOctaves() const { return hasEdgeOctaves; }
	int						GetEdgeOctaves() const { return edgeOctaves; }
	bool					HasTopNoise() const { return hasTopNoise; }
	float					GetTopNoise() const { return topNoise; }
	bool					HasTopNoiseScale() const { return hasTopNoiseScale; }
	float					GetTopNoiseScale() const { return topNoiseScale; }
	bool					HasTopNoiseOctaves() const { return hasTopNoiseOctaves; }
	int						GetTopNoiseOctaves() const { return topNoiseOctaves; }
	bool					HasTopNoiseDrift() const { return hasTopNoiseDrift; }
	float					GetTopNoiseDrift() const { return topNoiseDrift; }

	const idDict&			GetReservedParms() const { return reservedParms; }

private:
	idStr					elemClass;
	float					distance;
	idVec3					albedo;
	float					phaseG;

	float					softness;
	int						edgeType;
	float					edgeScale;
	int						edgeOctaves;
	float					topNoise;
	float					topNoiseScale;
	int						topNoiseOctaves;
	float					topNoiseDrift;

	bool					hasSoftness;
	bool					hasEdgeType;
	bool					hasEdgeScale;
	bool					hasEdgeOctaves;
	bool					hasTopNoise;
	bool					hasTopNoiseScale;
	bool					hasTopNoiseOctaves;
	bool					hasTopNoiseDrift;

	idDict					reservedParms;
};

class idDeclReaction : public idDecl
{
public:
							idDeclReaction();

	virtual size_t			Size() const override;
	virtual const char*		DefaultDefinition() const override;
	virtual bool			Parse( const char* text, const int textLength, bool allowBinaryVersion = false ) override;
	virtual void			FreeData() override;
	virtual void			Print() const override;

	bool					IsValidReaction() const { return valid; }
	const char*				GetElemA() const { return elemA.c_str(); }
	const char*				GetElemB() const { return elemB.c_str(); }
	const char*				GetWhere() const { return where.c_str(); }
	int						GetUsesA() const { return usesA; }
	int						GetUsesB() const { return usesB; }
	int						GetNumGives() const { return numGives; }
	const char*				GetGivesElem( int i ) const { return ( i >= 0 && i < numGives ) ? givesElem[i].c_str() : ""; }
	int						GetGivesCount( int i ) const { return ( i >= 0 && i < numGives ) ? givesCount[i] : 0; }
	float					GetRate() const { return rate; }
	float					GetHeat() const { return heat; }
	int						GetReach() const { return reach; }
	const char*				GetEventName() const { return eventName.c_str(); }

private:
	bool					ValidateSemantics() const;
	bool					ConflictsWithOther( const idDeclReaction* other ) const;

	bool					valid;
	idStr					elemA;
	idStr					elemB;
	idStr					where;
	int						usesA;
	int						usesB;
	idStr					givesElem[2];
	int						givesCount[2];
	int						numGives;
	float					rate;
	float					heat;
	int						reach;
	idStr					eventName;
};

#endif /* !__DECLELEMENT_H__ */
