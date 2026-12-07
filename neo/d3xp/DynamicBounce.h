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

#ifndef __GAME_DYNAMIC_BOUNCE_H__
#define __GAME_DYNAMIC_BOUNCE_H__

struct renderView_s;
class idPlayer;
class idEntity;

/*
===============================================================================

	idDynamicBounceSystem

	Traces active dynamic emitter lights against level geometry and entities
	and manages a pooled set of wide-cone hemisphere VPL emitter lights so
	indirect bounce illuminates surfaces and reflects off weapons and metals.

===============================================================================
*/
class idDynamicBounceSystem
{
public:
	static const int		MAX_SLOTS = 16;

	idDynamicBounceSystem()
	{
		Clear();
	}

	void					Clear();
	void					Shutdown();
	void					Update( const struct renderView_s* view, idPlayer* player );
	void					RegisterExtraSource( idEntity* ent );

private:
	struct extraSource_t
	{
		int					entNum;
		int					spawnId;
	};

	struct bounceSlot_t
	{
		uint64				sourceKey;
		qhandle_t			lightDefHandle;
		renderLight_t		renderLight;
		idVec3				origin;
		idVec3				normal;
		idVec3				aimDir;
		idVec3				color;
		float				range;
		float				lampRadius;
		float				priority;
		bool				active;
		bool				castsShadow;
		bool				isFlashlight;
		int					lastSeenTimeMs;
	};

	bounceSlot_t			slots[MAX_SLOTS];
	idList<extraSource_t, TAG_GAME> extraSources;
	int						lastViewTimeMs;

	void					FreeSlot( bounceSlot_t& slot );
	void					FreeSlots();
	void					PushSlotLight( bounceSlot_t& slot );
};

#endif /* !__GAME_DYNAMIC_BOUNCE_H__ */
