/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2024 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel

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

#ifndef __TR_FRONTEND_ADDMODELS_LOCAL_H__
#define __TR_FRONTEND_ADDMODELS_LOCAL_H__

static const float CHECK_BOUNDS_EPSILON = 1.0f;

extern idCVar r_forceShadowMapsOnAlphaTestedSurfaces;
extern idCVar r_lodMaterialDistance;
extern idCVar r_mocSurfaceMargin;

struct addModelBatch_t
{
	viewEntity_t**	entities;
	int				count;
};

#if !defined( ID_RETAIL )
extern idSysInterlockedInteger r_ad2ContactedVerifyMismatches;
#endif

static ID_INLINE bool R_EnsureEntityDefCallbackInline( idRenderEntityLocal* def, const renderView_t* view )
{
	if( def == NULL || def->parms.callback == NULL )
	{
		return false;
	}
	return R_EnsureEntityDefCallback( def, view );
}

void R_AddSingleModel( viewEntity_t* vEntity );
void R_AddModelBatch( addModelBatch_t* batch );

#endif // !__TR_FRONTEND_ADDMODELS_LOCAL_H__
