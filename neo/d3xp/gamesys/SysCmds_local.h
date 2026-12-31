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

In addition, the Doom 3 BFG Edition Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 BFG Edition Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#ifndef __SYSCMDS_LOCAL_H__
#define __SYSCMDS_LOCAL_H__

// SysCmds.cpp
void Cmd_Noclip_f( const idCmdArgs& args );

// SysCmds_tools.cpp
void Cmd_ListCollisionModels_f( const idCmdArgs& args );
void Cmd_CollisionModelInfo_f( const idCmdArgs& args );
void Cmd_ReloadAnims_f( const idCmdArgs& args );
void Cmd_ListAnims_f( const idCmdArgs& args );
void Cmd_AASStats_f( const idCmdArgs& args );
void Cmd_AASRoute_f( const idCmdArgs& args );
void Cmd_AASPick_f( const idCmdArgs& args );
void Cmd_TestDamage_f( const idCmdArgs& args );
void Cmd_TestBoneFx_f( const idCmdArgs& args );
void Cmd_TestDeath_f( const idCmdArgs& args );
void Cmd_WeaponSplat_f( const idCmdArgs& args );
void Cmd_SaveSelected_f( const idCmdArgs& args );
void Cmd_DeleteSelected_f( const idCmdArgs& args );
void Cmd_SaveMoveables_f( const idCmdArgs& args );
void Cmd_SaveRagdolls_f( const idCmdArgs& args );
void Cmd_BindRagdoll_f( const idCmdArgs& args );
void Cmd_UnbindRagdoll_f( const idCmdArgs& args );
void Cmd_GameError_f( const idCmdArgs& args );
void Cmd_SaveLights_f( const idCmdArgs& args );
void Cmd_SaveEnvprobes_f( const idCmdArgs& args );
void Cmd_SaveParticles_f( const idCmdArgs& args );
void Cmd_DisasmScript_f( const idCmdArgs& args );
void Cmd_TestSave_f( const idCmdArgs& args );
void Cmd_TestSaveRoundTrip_f( const idCmdArgs& args );
void Cmd_TestSaveTraceWrite_f( const idCmdArgs& args );
void Cmd_TestSaveTraceCompare_f( const idCmdArgs& args );
void Cmd_TestSnapTraceCompare_f( const idCmdArgs& args );
void Cmd_RecordViewNotes_f( const idCmdArgs& args );
void Cmd_CloseViewNotes_f( const idCmdArgs& args );
void Cmd_ShowViewNotes_f( const idCmdArgs& args );
void Cmd_NextGUI_f( const idCmdArgs& args );
void Cmd_SetActorState_f( const idCmdArgs& args );
void Cmd_TestId_f( const idCmdArgs& args );
void Cmd_EditLights_f( const idCmdArgs& args );
void Cmd_LightEditorSelect_f( const idCmdArgs& args );
void Cmd_ShowAfEditor_f( const idCmdArgs& args );
#if defined( USE_SOUND_MIXER )
void Cmd_EditSounds_f( const idCmdArgs& args );
#endif

// SysCmds_tests.cpp
#if !defined( ID_RETAIL )
void Cmd_TestSpawnRead_f( const idCmdArgs& args );
#endif
void Cmd_TestSpawnChurn_f( const idCmdArgs& args );
#if !defined( ID_RETAIL )
void Cmd_TestSpawnFill_f( const idCmdArgs& args );
#endif
void Cmd_TestDeclRemap_f( const idCmdArgs& args );
void Cmd_TestLaunch_f( const idCmdArgs& args );
void Cmd_TestUnspectate_f( const idCmdArgs& args );
void Cmd_TestEntState_f( const idCmdArgs& args );
void Cmd_TestHitClaim_f( const idCmdArgs& args );
void Cmd_TestSnapSubmit_f( const idCmdArgs& args );
void Cmd_ListMap_f( const idCmdArgs& args );
void Cmd_WorldTime_f( const idCmdArgs& args );
#if !defined( ID_RETAIL )
void Cmd_CMSelfTest_f( const idCmdArgs& args );
void Cmd_ClipSelfTest_f( const idCmdArgs& args );
void Cmd_ClipTraceTest_f( const idCmdArgs& args );
void Cmd_ClipSectorTest_f( const idCmdArgs& args );
#endif
void Cmd_ClipCensus_f( const idCmdArgs& args );
void Cmd_CheckPVSAreas_f( const idCmdArgs& args );
void Cmd_ListDormancy_f( const idCmdArgs& args );
void Cmd_RunScriptFunction_f( const idCmdArgs& args );
#if !defined( ID_RETAIL )
void Cmd_RecordTest_f( const idCmdArgs& args );
#endif
void Cmd_ListMapRecords_f( const idCmdArgs& args );
void Cmd_SetWorldTime_f( const idCmdArgs& args );
void Cmd_DumpMapState_f( const idCmdArgs& args );
#if !defined( ID_RETAIL )
void Cmd_RecordDump_f( const idCmdArgs& args );
#endif
void Cmd_ListTransition_f( const idCmdArgs& args );
#if !defined( ID_RETAIL )
void Cmd_TestPartyPlacement_f( const idCmdArgs& args );
void Cmd_TransitionTest_f( const idCmdArgs& args );
void Cmd_ListEvents_f( const idCmdArgs& args );
void Cmd_EventStorm_f( const idCmdArgs& args );
void Cmd_EventChain_f( const idCmdArgs& args );
#endif

// SysCmds_tests_aas.cpp
void Cmd_AASDumpText_f( const idCmdArgs& args );
void Cmd_AASVerifyBinary_f( const idCmdArgs& args );
#if !defined( ID_RETAIL )
void Cmd_AASBinaryTest_f( const idCmdArgs& args );
void AASToolkitTest_Command_f( const idCmdArgs& args );
void Cmd_ClipParallelTest_f( const idCmdArgs& args );
void Cmd_PoseCacheTest_f( const idCmdArgs& args );
void Cmd_AASSunkJoltObsTest_f( const idCmdArgs& args );
#endif

// SysCmds_tests_physics.cpp
void Cmd_SJScaleTest_f( const idCmdArgs& args );
void Cmd_SJWeaponImpulseTest_f( const idCmdArgs& args );
void Cmd_SJRagdollTest_f( const idCmdArgs& args );
void Cmd_SJDestructTest_f( const idCmdArgs& args );
void Cmd_AISpawnHorde_f( const idCmdArgs& args );
void Cmd_AD9MemReport_f( const idCmdArgs& args );

// SysCmds_tests_fluid.cpp & FluidGrid_snapshot.cpp
void Cmd_SJFluidStats_f( const idCmdArgs& args );
void Cmd_SJFluidTest_f( const idCmdArgs& args );
void Cmd_SJContainerTest_f( const idCmdArgs& args );

// Game_local_obstacles_tests.cpp
#if !defined( ID_RETAIL )
void AASStaticPropTest_Command_f( const idCmdArgs& args );
#endif

#endif /* !__SYSCMDS_LOCAL_H__ */
