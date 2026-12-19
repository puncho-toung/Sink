/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2014-2024 Robert Beckebans
Copyright (C) 2014-2016 Kot in Action Creative Artel
Copyright (C) 2022 Stephen Pridham
Copyright (C) 2026 Phillip Melnichenko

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

#ifndef __RENDERSYSTEM_INIT_LOCAL_H__
#define __RENDERSYSTEM_INIT_LOCAL_H__

class DeviceManager;
class idCmdArgs;
class idCVar;
struct srfTriangles_t;

extern DeviceManager* deviceManager;
extern idCVar r_msaaDepthResolve;
extern idCVar r_forceScreenWidthCentimeters;

// Console command callbacks registered by R_InitCommands()
void R_SizeUp_f( const idCmdArgs& args );
void R_SizeDown_f( const idCmdArgs& args );
void R_TouchGui_f( const idCmdArgs& args );
void R_ScreenShot_f( const idCmdArgs& args );
void R_ScreenShotHDR_f( const idCmdArgs& args );
void R_EnvShot_f( const idCmdArgs& args );
void R_TransformEnvToSkybox_f( const idCmdArgs& args );
void R_TransformSkyboxToEnv_f( const idCmdArgs& args );
void GfxInfo_f( const idCmdArgs& args );
void R_TestImage_f( const idCmdArgs& args );
void R_TestVideo_f( const idCmdArgs& args );
void R_DecalSelfTest_f( const idCmdArgs& args );
void R_ReportSurfaceAreas_f( const idCmdArgs& args );
void R_ListModes_f( const idCmdArgs& args );
void R_ReloadSurface_f( const idCmdArgs& args );

// Built-in geometry and startup self-test helpers called by idRenderSystemLocal::Init()
srfTriangles_t* R_MakeFullScreenTris();
srfTriangles_t* R_MakeZeroOneCubeTris();
srfTriangles_t* R_MakeZeroOneSphereTris();
srfTriangles_t* R_MakeTestImageTriangles();

#if defined( USE_INTRINSICS_SSE )
void R_MakeZeroOneCubeTrisForMaskedOcclusionCulling();
void R_MakeUnitCubeTrisForMaskedOcclusionCulling();
#endif

#if ID_REVERSED_Z
void R_TestDepthConvention();
#endif

#endif // __RENDERSYSTEM_INIT_LOCAL_H__
