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

#ifndef __GAME_MEDIAVOLUMEENTITY_H__
#define __GAME_MEDIAVOLUMEENTITY_H__

/*
===============================================================================

	Track M ( WP-B1, the unified design's 3.6 ): func_mediavolume, a fog placement a mapper places. A box ( its brush's bounds, or
	"size" about its origin ) with its own top, tail, softness, penumbra, falloff, edge noise, distance and albedo; inside its
	outline it replaces any larger placement's fog ( the map's blanket among them ). The game moves its top, tail and distance
	and clears it over a time ( triggers and script events ): each change is a ramp ( from, to, start, duration ) on the game's
	clock, saved and sent like a mover's, so every machine and a loaded game show the same height at the same game time.
	Picture only: what a fog does to those inside it waits for the physics build ( the design's 3.8 ).

===============================================================================
*/

class idMediaVolume : public idEntity
{
public:
	CLASS_PROTOTYPE( idMediaVolume );

	idMediaVolume();
	~idMediaVolume();

	void				Spawn();
	void				Save( idSaveGame* savefile ) const;
	void				Restore( idRestoreGame* savefile );

	virtual void		Think();
	virtual void		ClientThink( const int curTime, const float fraction, const bool predict );		// a client works its ramps too ( Neon's review )
	virtual void		WriteToSnapshot( idBitMsg& msg ) const;
	virtual void		ReadFromSnapshot( const idBitMsg& msg );

private:
	enum
	{
		CH_TOP,			// the top, a height of the world
		CH_TAIL,		// the tail, units
		CH_DISTANCE,	// D, units ( sigma_t = 5.54 / D )
		CH_SHOW,		// 1 shown, 0 cleared: the density's scale
		CH_COUNT
	};
	struct ramp_t
	{
		float			from;
		float			to;
		int				start;		// game time in ms
		int				duration;	// ms; 0: at "to" from the start
		float			At( int time ) const;
		bool			Moving( int time ) const
		{
			return duration > 0 && time - start < duration;		// review L-2: no start + duration overflow
		}
	};

	// review S2-A1: what a mapper or script sets on a placement, read once from the spawn arguments and the spawn frame. A placement
	// spawned during play sends this ( about 130 bytes ), never its renderMedia_t ( 788 bytes, over MAX_ENTITY_STATE_SIZE ); the client
	// rebuilds rest from it with the same code ( BuildRest )
	struct mediaKeys_t
	{
		idVec3			origin;			// the spawn frame
		idMat3			axis;
		idBounds		local;			// the box in that frame ( the brush's bounds, "size", or the default )
		float			top;
		int				shape;
		float			albedo;
		float			softness;
		int				element;
		float			penumbra[2];
		int				falloff;
		float			edge;
		float			edgeScale;
		int				edgeType;
		int				edgeOctaves;
		float			outline;
		float			outlineScale;
		bool			rimNoise;
		float			topNoise;
		float			topNoiseScale;
		int				topNoiseOctaves;
		float			topDrift;
		bool			placement;		// WP-M1d: true = replaces larger placements (MEDIA_PLACEMENT_PLACED), false = additive
		bool			explicitTop;	// WP-M1d: explicit "top" spawnarg overrides capsule brush/radius Z
		bool			highAnchor;		// WP-M1d: ceiling-anchored thickness scale (e.g. class high)
	};

	ramp_t				ramps[CH_COUNT];
	mediaKeys_t			keys;			// review S2-A1: the placement as keyed
	renderMedia_t		rest;			// the placement's keys ( the box's frame and its layer ) without the ramps
	float				bottom;			// the box's bottom, the entity's local z
	float				restTop;		// the top as placed ( the trigger's toggle returns to it )
	qhandle_t			mediaHandle;
	bool				toggled;		// the trigger's toggle
	bool				animating;		// a ramp moves: think and present each frame
	bool				spawnedInPlay;	// review S2-E1: not built from the map file's own entity ( a console or script spawn ): its keys go
										// with its entity state. What it is, not the slot it took: at net_mapOrdinals 0 a removed map
										// entity's slot is handed out again. The same on every machine, and after a load

	bool				SpawnedInPlay() const;
	void				ParseKeys();
	void				ReadKeys( mediaKeys_t& k ) const;
	static void			BuildRest( const mediaKeys_t& k, renderMedia_t& rest, float& bottom, float& restTop );
	static void			WriteKeys( idBitMsg& msg, const mediaKeys_t& k );
	static void			ReadKeys( const idBitMsg& msg, mediaKeys_t& k );
	void				CheckSnapshotSize() const;
	int					Now() const;		// review L-2: the ramps' clock ( the server's game time, on a client too )
	void				ThinkAt( const int now );
	void				SetRamp( int channel, float to, float seconds );
	void				PresentMedia( const int now );
	void				Event_Activate( idEntity* activator );
	void				Event_SetTop( float height, float seconds );
	void				Event_SetTail( float tail, float seconds );
	void				Event_SetDistance( float distance, float seconds );
	void				Event_FogClear( float seconds );
	void				Event_FogShow( float seconds );
	void				Event_Stir( const idVec3& origin, float radius, float strength );
};

#endif // !__GAME_MEDIAVOLUMEENTITY_H__
