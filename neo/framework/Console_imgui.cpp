/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2017-2024 Robert Beckebans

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

#include "Console_local.h"
#include "Common_local.h"
#include "imgui_internal.h"

#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;

/*
=============================================================================

	Misc stats

=============================================================================
*/

/*
==================
idConsoleLocal::DrawTextLeftAlign
==================
*/
void idConsoleLocal::DrawTextLeftAlign( float x, float& y, const char* text, ... )
{
	char string[MAX_STRING_CHARS];
	va_list argptr;
	va_start( argptr, text );
	idStr::vsnPrintf( string, sizeof( string ), text, argptr );
	va_end( argptr );
	renderSystem->DrawSmallStringExt( x, y + 2, string, colorWhite, true );
	y += SMALLCHAR_HEIGHT + 4;
}

/*
==================
idConsoleLocal::DrawTextRightAlign
==================
*/
void idConsoleLocal::DrawTextRightAlign( float x, float& y, const char* text, ... )
{
	char string[MAX_STRING_CHARS];
	va_list argptr;
	va_start( argptr, text );
	int i = idStr::vsnPrintf( string, sizeof( string ), text, argptr );
	va_end( argptr );
	if( i < 0 )
	{
		i = sizeof( string ) - 1;
	}
	renderSystem->DrawSmallStringExt( x - i * SMALLCHAR_WIDTH, y + 2, string, colorWhite, true );
	y += SMALLCHAR_HEIGHT + 4;
}




/*
==================
idConsoleLocal::SampleFPS
==================
*/
bool idConsoleLocal::SampleFPS( int& outFps, float& outCpuUsage, float& outGpuUsage )
{
	// don't use serverTime, because that will be drifting to
	// correct for internet lag changes, timescales, timedemos, etc
	int t = Sys_Milliseconds();
	int frameTime = t - fpsPrevious;
	fpsPrevious = t;

	outFps = 0;
	outCpuUsage = 0.0f;
	outGpuUsage = 0.0f;

	const float milliSecondsPerFrame = 1000.0f / com_engineHz_latched;

	fpsPreviousTimes[fpsIndex % FPS_FRAMES] = frameTime;
	fpsPreviousTimesNormalized[fpsIndex % FPS_FRAMES_HISTORY] = frameTime / milliSecondsPerFrame;
	fpsValuesOffset = ( fpsValuesOffset + 1 ) % FPS_FRAMES_HISTORY;
	fpsIndex++;
	if( fpsIndex > FPS_FRAMES )
	{
		// average multiple frames together to smooth changes out a bit
		int total = 0;
		for( int i = 0 ; i < FPS_FRAMES ; i++ )
		{
			total += fpsPreviousTimes[i];
			outCpuUsage += fpsPreviousCpuUsage[i];
			outGpuUsage += fpsPreviousGpuUsage[i];
		}
		if( !total )
		{
			total = 1;
		}
		outFps = 1000000 * FPS_FRAMES / total;
		outFps = ( outFps + 500 ) / 1000;
		outCpuUsage /= FPS_FRAMES;
		outGpuUsage /= FPS_FRAMES;
		return true;
	}

	return false;
}

/*
==================
idConsoleLocal::DrawFPS
==================
*/
float idConsoleLocal::DrawFPS( float y )
{
	// DG: "com_showFPS 1" means: show FPS only, like in classic doom3.
	// Levels > 1 are submitted as an ImGui overlay in DrawImGuiStats() before ImGuiHook::Render().
	if( com_showFPS.GetInteger() == 1 )
	{
		int fps = 0;
		float cpuUsage = 0.0f;
		float gpuUsage = 0.0f;
		if( SampleFPS( fps, cpuUsage, gpuUsage ) )
		{
			idStr s = va( "%ifps", fps );
			int w = strlen( s ) * BIGCHAR_WIDTH;
			renderSystem->DrawBigStringExt( LOCALSAFE_RIGHT - w, idMath::Ftoi( y ) + 2, s, colorWhite, true );
		}
	}

	y += BIGCHAR_HEIGHT + 4;
	return y;
}

/*
==================
idConsoleLocal::DrawImGuiStats
==================
*/
extern bool R_UseTemporalAA();
extern void R_SupersampleFrameInUse( int& quarters, bool& taa );		// TRACK J ( WP-J32 )
extern int R_MsaaLastDrawnSamples();		// TRACK J ( WP-J17 )
extern int R_MsaaFrameInUse();				// TRACK J ( WP-J17 )

void idConsoleLocal::DrawImGuiStats()
{
	if( com_showFPS.GetInteger() <= 1 )
	{
		return;
	}

	extern idCVar r_swapInterval;
	extern idCVar net_snapDryRun;		//puncho - ai-harness: Common_network.cpp, tags the snap: row

	int fps = 0;
	float cpuUsage = 0.0f;
	float gpuUsage = 0.0f;
	SampleFPS( fps, cpuUsage, gpuUsage );

	// SRS - Shouldn't use these getters since they access and return int-sized variables measured in milliseconds
	//const uint64 gameThreadTotalTime = commonLocal.GetGameThreadTotalTime();
	//const uint64 gameThreadGameTime = commonLocal.GetGameThreadGameTime();
	//const uint64 gameThreadRenderTime = commonLocal.GetGameThreadRenderTime();

	const uint64 gameThreadTotalTime	= commonLocal.mainFrameTiming.finishDrawTime - commonLocal.mainFrameTiming.startGameTime;
	const uint64 gameThreadGameTime		= commonLocal.mainFrameTiming.finishGameTime - commonLocal.mainFrameTiming.startGameTime;
	const uint64 gameThreadRenderTime	= commonLocal.mainFrameTiming.finishDrawTime - commonLocal.mainFrameTiming.finishGameTime;

	const uint64 rendererBackEndTime = commonLocal.GetRendererBackEndMicroseconds();
	const uint64 rendererMaskedOcclusionCullingTime = commonLocal.GetRendererMaskedOcclusionRasterizationMicroseconds();
	const uint64 rendererGPUTime = commonLocal.GetRendererGPUMicroseconds();
	const uint64 rendererGPUEarlyZTime = commonLocal.GetRendererGpuBeginDrawingMicroseconds() + commonLocal.GetRendererGpuEarlyZMicroseconds() + commonLocal.GetRendererGpuMsaaDepthMicroseconds() + commonLocal.GetRendererGpuHiZMicroseconds() + commonLocal.GetRendererGpuSoftParticleDepthMicroseconds() + commonLocal.GetRendererGpuGeometryMicroseconds();
	const uint64 rendererGPU_SSAOTime = commonLocal.GetRendererGpuSSAOMicroseconds();
	const uint64 rendererGPU_SSRTime = commonLocal.GetRendererGpuSsrMicroseconds();
	const uint64 rendererGPUAmbientPassTime = commonLocal.GetRendererGpuAmbientPassMicroseconds();
	const uint64 rendererGPUShadowAtlasTime = commonLocal.GetRendererGpuShadowAtlasPassMicroseconds();
	const uint64 rendererGPUInteractionsTime = commonLocal.GetRendererGpuInteractionsMicroseconds() + commonLocal.GetRendererGpuInteractionsTranslucentMicroseconds();	// X0 - the row shows both interaction phases
	// X0 - volumetrics apply, the translucent interactions and the forward translucent pass draw inside
	// the MRB_DRAW_SHADER_PASSES pair after X0, so their time is already inside gpuShaderPassMicroSec;
	// subtract it so it is not counted twice ( each shows on its own row ). Subtract only when the shader
	// pass block is non-zero: with r_skipShaderPasses 1 the blocks are not nested in it. Clamped at 0
	// because the sum is unsigned
	const uint64 shaderPassNestedTime = commonLocal.GetRendererGpuShaderPassMicroseconds() > 0 ? commonLocal.GetRendererGpuVolumetricsApplyMicroseconds() + commonLocal.GetRendererGpuInteractionsTranslucentMicroseconds() + commonLocal.GetRendererGpuForwardTranslucentMicroseconds() + commonLocal.GetRendererGpuSsrColorPreTransMicroseconds() : 0;
	const uint64 shaderPassTotalTime = commonLocal.GetRendererGpuShaderPassMicroseconds() + commonLocal.GetRendererGpuFogAllLightsMicroseconds() + commonLocal.GetRendererGpuShaderPassPostMicroseconds() + commonLocal.GetRendererGpuDrawGuiMicroseconds();
	const uint64 rendererGPUShaderPassesTime = shaderPassTotalTime > shaderPassNestedTime ? shaderPassTotalTime - shaderPassNestedTime : 0;
	const uint64 rendererGPU_TAATime = commonLocal.GetRendererGpuMotionVectorsMicroseconds() + commonLocal.GetRendererGpuTAAMicroseconds();
	const uint64 rendererGPUPostProcessingTime = commonLocal.GetRendererGpuToneMapPassMicroseconds() + commonLocal.GetRendererGpuPostProcessingMicroseconds() + commonLocal.GetRendererGpuCrtPostProcessingMicroseconds();
	//puncho start - the two halves of rendererGPUInteractionsTime above
	const uint64 rendererGPUInteractionsTexTime = commonLocal.GetRendererGpuInteractionsTexMicroseconds();
	const uint64 rendererGPUInteractionsEmitterTime = commonLocal.GetRendererGpuInteractionsEmitterMicroseconds();
	//puncho end
	// ---- X0: the new GPU buckets (renderer upgrade seams) ----
	const uint64 rendererGPUShadowCacheTime = commonLocal.GetRendererGpuShadowCacheMicroseconds();
	const uint64 rendererGPUForwardTime = commonLocal.GetRendererGpuForwardPassMicroseconds() + commonLocal.GetRendererGpuForwardTranslucentMicroseconds();
	const uint64 rendererGPUVolumetricsTime = commonLocal.GetRendererGpuVolumetricsMicroseconds();
	const uint64 rendererGPUFogApplyTime = commonLocal.GetRendererGpuVolumetricsApplyMicroseconds();
	// ---- TRACK G: the bloom chain's GPU time ----
	const uint64 rendererGPUBloomTime = commonLocal.GetRendererGpuBloomMicroseconds();
	// ---- END TRACK G ----
	// ---- END X0 ----
	// ---- TRACK S: HUD values ----
	// ---- END TRACK S ----
	// ---- TRACK F: HUD values ----
	// ---- END TRACK F ----
	// ---- TRACK V: HUD values ----
	// ---- END TRACK V ----

	// SRS - Calculate max fps and max frame time based on glConfig.displayFrequency if vsync enabled and lower than engine Hz, otherwise use com_engineHz_latched
	const int maxFPS = ( r_swapInterval.GetInteger() > 0 && glConfig.displayFrequency > 0 ? std::min( glConfig.displayFrequency, int( com_engineHz_latched ) ) : com_engineHz_latched );
	const int maxTime = ( 1000.0 / maxFPS ) * 1050; // slight 5% tolerance offset to avoid flickering of the stats

	// SRS - Frame idle and busy time calculations are based on direct frame-over-frame measurement relative to finishSyncTime
	const int64 frameIdleTime = int64( commonLocal.mainFrameTiming.startGameTime ) - int64( commonLocal.mainFrameTiming.finishSyncTime );
	const int64 frameBusyTime = int64( commonLocal.frameTiming.finishSyncTime ) - int64( commonLocal.mainFrameTiming.startGameTime );

	// SRS - Frame sync time represents swap buffer synchronization + other frame time spent outside of game thread and renderer backend
	const int64 gameThreadWaitTime = int64( commonLocal.mainFrameTiming.finishSyncTime_EndFrame ) - int64( commonLocal.mainFrameTiming.finishRenderTime );
	//puncho - R-E6-31: the last frame's soundSystem->Render() falls inside the Sync window; show it as its own row and count it as CPU busy
	const int64 frameSoundTime = int64( commonLocal.mainFrameTiming.finishSoundTime ) - int64( commonLocal.mainFrameTiming.startSoundTime );
	const int64 frameSyncTime = int64( commonLocal.frameTiming.finishSyncTime ) - int64( commonLocal.mainFrameTiming.startRenderTime + rendererBackEndTime ) - gameThreadWaitTime - frameSoundTime;

	// SRS - GPU idle time is simply the difference between measured frame-over-frame time and GPU busy time (directly from GPU timers)
	const int64 rendererGPUIdleTime = frameBusyTime + frameIdleTime - rendererGPUTime;

	// SRS - Estimate CPU busy time measured from start of game thread until completion of game thread and renderer backend (including excess MoltenVK encoding time if applicable)
#if defined(__APPLE__) && defined( USE_MoltenVK )
	const int64 rendererMvkEncodeTime = commonLocal.GetRendererMvkEncodeMicroseconds();
	const int64 rendererQueueSubmitTime = int64( commonLocal.mainFrameTiming.finishRenderTime - commonLocal.mainFrameTiming.startRenderTime ) - int64( rendererBackEndTime );
	const int64 rendererCPUBusyTime = int64( commonLocal.mainFrameTiming.finishSyncTime_EndFrame - commonLocal.mainFrameTiming.startGameTime ) + Min( Max( int64( 0 ), rendererMvkEncodeTime - rendererQueueSubmitTime - gameThreadWaitTime ), frameSyncTime - rendererQueueSubmitTime ) + frameSoundTime; //puncho - R-E6-31
#else
	const int64 rendererCPUBusyTime = int64( commonLocal.mainFrameTiming.finishSyncTime_EndFrame - commonLocal.mainFrameTiming.startGameTime ) + frameSoundTime; //puncho - R-E6-31
#endif

	// SRS - Save current CPU and GPU usage factors in ring buffer to calculate smoothed averages for future frames
	fpsPreviousCpuUsage[( fpsIndex - 1 ) % FPS_FRAMES] = float( rendererCPUBusyTime ) / float( frameBusyTime + frameIdleTime ) * 100.0f;
	fpsPreviousGpuUsage[( fpsIndex - 1 ) % FPS_FRAMES] = float( rendererGPUTime ) / float( rendererGPUTime + rendererGPUIdleTime ) * 100.0f;

	// RB: use ImGui to show more detailed stats about the scene loads
	if( ImGuiHook::IsReadyToRender() )
	{
		// start smaller
		int32 statsWindowWidth = com_showFPS.GetInteger() >= 5 ? 850 : 320;
		int32 statsWindowHeight = 370 + 80 + ( com_showFPS.GetInteger() >= 5 ? 120 : 0 );		//puncho - reconcile: +40 for the Int(tex)/Int(emit) rows; X0: +80 for the four new GPU rows
#if defined(__APPLE__) && defined( USE_MoltenVK )
		statsWindowHeight += 20;		//puncho - R-E6-31: the Sound row has a line of its own on this branch
#endif
		// Each track adds its own row count to statsWindowHeight here.
		// ---- TRACK S: extra stats rows ----
		if( commonLocal.stats_frontend.c_shadowCacheCells > 0 )
		{
			statsWindowHeight += 60;		// S3b: the shadow cache's capacity line; S5: its two decision lines
		}
		// ---- END TRACK S ----
		// ---- TRACK F: extra stats rows ----
		//puncho - reconcile: reserve a row for each active forward diagnostic
		if( commonLocal.stats_backend.c_lightListRecords > 0 )
		{
			statsWindowHeight += 20;
		}
		if( commonLocal.stats_backend.c_lightDiffValid != 0 )
		{
			statsWindowHeight += 20;
		}
		// ---- END TRACK F ----
		// ---- TRACK V: extra stats rows ----
		// ---- END TRACK V ----
		// ---- TRACK T ( WP-T2 ) ----
		const bool softHudShown = cvarSystem->GetCVarBool( "r_softParticles" )
								  && ( commonLocal.stats_backend.c_softParticleStages + commonLocal.stats_backend.c_softParticleStagesHard + commonLocal.stats_frontend.c_softParticleQuadsCulled > 0
									   || commonLocal.GetRendererGpuSoftParticleDepthMicroseconds() > 0 );
		if( softHudShown )
		{
			statsWindowHeight += 20;
		}
		// ---- END TRACK T ----

		//puncho start - ai-harness (plans/ai-harness/00-PLAN.md §2.5): the host's AI census of the last tic, read in
		// place with no copy and no lock because the game thread is idle or has just finished when this draws (on the
		// game thread right after the tic, or from UpdateScreen on the main thread after WaitForThread); NULL on a
		// client, with g_aiStats 0 or before the game module is up (the game != NULL convention of common_frame.cpp)
		const aiHudStats_t* aiHud = ( game != NULL ) ? game->GetAIStats() : NULL;
		//puncho end

		if( com_showFPS.GetInteger() > 2 )
		{
			statsWindowWidth += 230;
			statsWindowHeight += 160;		//puncho: +20 for the LIGHTS line
			if( aiHud != NULL && com_showFPS.GetInteger() > 3 )	//puncho - ai-combat: the AI rows are com_showFPS 4
			{
				statsWindowWidth += 150;	//puncho: the AI rows are about 100 characters wide (ai-harness)
				statsWindowHeight += 200;	//puncho: +20 per AI row (ten rows since ai-combat)
			}
		}

		ImVec2 pos;
		pos.x = renderSystem->GetWidth() - statsWindowWidth;
		pos.y = 0;

		ImGui::SetNextWindowPos( pos );
		ImGui::SetNextWindowSize( ImVec2( statsWindowWidth, statsWindowHeight ) );

		static ImVec4 colorBlack	= ImVec4( 0.00f, 0.00f, 0.00f, 1.00f );
		static ImVec4 colorWhite	= ImVec4( 1.00f, 1.00f, 1.00f, 1.00f );
		static ImVec4 colorRed		= ImVec4( 1.00f, 0.00f, 0.00f, 1.00f );
		static ImVec4 colorGreen	= ImVec4( 0.00f, 1.00f, 0.00f, 1.00f );
		static ImVec4 colorBlue		= ImVec4( 0.00f, 0.00f, 1.00f, 1.00f );
		static ImVec4 colorYellow	= ImVec4( 1.00f, 1.00f, 0.00f, 1.00f );
		static ImVec4 colorMagenta	= ImVec4( 1.00f, 0.00f, 1.00f, 1.00f );
		static ImVec4 colorCyan		= ImVec4( 0.00f, 1.00f, 1.00f, 1.00f );
		static ImVec4 colorOrange	= ImVec4( 1.00f, 0.50f, 0.00f, 1.00f );
		static ImVec4 colorPurple	= ImVec4( 0.60f, 0.00f, 0.60f, 1.00f );
		static ImVec4 colorPink		= ImVec4( 0.73f, 0.40f, 0.48f, 1.00f );
		static ImVec4 colorBrown	= ImVec4( 0.40f, 0.35f, 0.08f, 1.00f );
		static ImVec4 colorLtGrey	= ImVec4( 0.75f, 0.75f, 0.75f, 1.00f );
		static ImVec4 colorMdGrey	= ImVec4( 0.50f, 0.50f, 0.50f, 1.00f );
		static ImVec4 colorDkGrey	= ImVec4( 0.25f, 0.25f, 0.25f, 1.00f );
		static ImVec4 colorGold		= ImVec4( 0.68f, 0.63f, 0.36f, 1.00f );
		static ImVec4 colorPastelMagenta = ImVec4( 1.0f, 0.5f, 1.0f, 1.00f );

		ImGui::Begin( "Performance Stats", NULL, ImGuiWindowFlags_NoSavedSettings );

		static const int gfxNumValues = 3;

		static const char* gfxValues[gfxNumValues] =
		{
			"DX11",
			"DX12",
			"Vulkan",
		};

		const char* API = gfxValues[ int( deviceManager->GetGraphicsAPI() ) ];

		extern idCVar r_antiAliasing;

		// ---- TRACK J ( WP-J32 ): SMAA removed ( the owner's word, plan row 367 ); r_antiAliasing is 0 none, 1 SSAA, 2 TAA,
		// 3 Yes ( WP-J17: MSAA + TAA ), 4 MSAA. The label is what runs, not the value: the TAA part by R_UseTemporalAA, which is false in
		// the retro modes and at r_useTemporalAA 0 too, the supersampling part and its TAA by the frame being built ( its
		// factor after the cap; 1 in the retro modes and under TAA alone ), read on this thread, the front end's, named as
		// the panel names it, by the pixels ----
		int ssQuarters = 4;
		bool ssTaa = false;
		R_SupersampleFrameInUse( ssQuarters, ssTaa );
		static const char* ssNames[9] = { "", "", "", "", "", "SSAA 1.5x", "SSAA 2x", "SSAA 3x", "SSAA 4x" };
		const char* ssName = ( ssQuarters > 4 && ssQuarters <= 8 ) ? ssNames[ssQuarters] : NULL;
		static const int aaNumValues = 5;

		static const char* aaValues[aaNumValues] =
		{
			"None",
			"None",
			"None",
			"None",
			"None",
		};

		static const char* taaValues[aaNumValues] =
		{
			"None",
			"None",
			"TAA",
			"TAA",
			"None",
		};

		compile_time_assert( aaNumValues == ( ANTI_ALIASING_MSAA + 1 ) );
		// ---- END TRACK J ----

		const char* aaMode = NULL;
		idStr ssLabel;
		// TRACK J ( WP-J17 ): MSAA by the count the last main view drew with ( 1 where it drew single-sampled, as when the targets
		// could not be made ), named as the panel names it, while the frame's method is MSAA's: on a 2D screen after the method
		// changed, the last main view's count is not the method's ( the Neon review of phase B, 7 )
		const int msaaSamples = ( R_MsaaFrameInUse() > 1 ) ? R_MsaaLastDrawnSamples() : 1;
		if( msaaSamples > 1 )		// TRACK J ( WP-J17 )
		{
			ssLabel = R_UseTemporalAA() ? va( "Yes ( MSAA %dx + TAA )", msaaSamples ) : va( "MSAA %dx", msaaSamples );
			aaMode = ssLabel.c_str();
		}
		else if( ssName != NULL )		// TRACK J ( WP-J32 ): with supersampling the label says the factor
		{
			ssLabel = ssTaa ? va( "Yes ( %s + TAA )", ssName ) : ssName;
			aaMode = ssLabel.c_str();
		}
		else if( R_UseTemporalAA() )
		{
			aaMode = taaValues[ r_antiAliasing.GetInteger() ];
		}
		else
		{
			aaMode = aaValues[ r_antiAliasing.GetInteger() ];
		}

		static const int rrNumValues = 10;
		static const char* rrValues[rrNumValues] =
		{
			"Doom",
			"2-bit",
			"2-bit Hi",
			"C64",
			"C64 Hi",
			"CPC",
			"CPC Hi",
			"Sega",
			"Sega Hi",
			"Sony PSX",
		};

		compile_time_assert( rrNumValues == ( RENDERMODE_PSX + 1 ) );

		const char* retroRenderMode = rrValues[ r_renderMode.GetInteger() ];

		//idStr resolutionText;
		//resolutionScale.GetConsoleText( resolutionText );

		int width = renderSystem->GetWidth();
		int height = renderSystem->GetHeight();

		ImGui::TextColored( colorCyan, "API: %s, AA[%i, %i]: %s, R: %s", API, width, height, aaMode, retroRenderMode );

		if( com_showFPS.GetInteger() >= 5 )
		{
			char rows[MAP_STAT_ROWS][MAP_STAT_ROW_CHARS];
			bool high[MAP_STAT_ROWS];
			commonLocal.FormatMapRows( rows, high );
			for( int i = 0; i < MAP_STAT_ROWS; i++ )
			{
				ImGui::TextColored( high[i] ? ImVec4( 1, 0.2f, 0.2f, 1 ) : colorLtGrey, "%s", rows[i] );
			}
		}
		ImGui::TextColored( colorGold, "Device: %s", deviceManager->GetRendererString() );
		ImGui::TextColored( colorPastelMagenta, "VRAM Usage: %llu MB", commonLocal.GetRendererGpuMemoryMB() );

		ImGui::TextColored( colorLtGrey, "GENERAL: views:%i draws:%i tris:%i",
							commonLocal.stats_frontend.c_numViews,
							commonLocal.stats_backend.c_drawElements + commonLocal.stats_backend.c_shadowElements,
							( commonLocal.stats_backend.c_drawIndexes + commonLocal.stats_backend.c_shadowIndexes ) / 3 );

		if( com_showFPS.GetInteger() > 2 )
		{
			int atlasPercentage = idMath::Ftoi( 100.0f * ( commonLocal.stats_backend.c_shadowAtlasUsage / ( float )Square( r_shadowMapAtlasSize.GetInteger() ) ) );
			ImGui::TextColored( colorLtGrey, "SHADOWS: atlas usage:%2i%% views:%i draws:%i tris:%i failed:%i",
								atlasPercentage,
								commonLocal.stats_backend.c_shadowViews,
								commonLocal.stats_backend.c_shadowElements,
								commonLocal.stats_backend.c_shadowIndexes / 3, commonLocal.stats_backend.c_shadowAtlasFailed );

			ImGui::TextColored( colorLtGrey, "DYNAMIC: callback:%-2i md5:%i dfrmVerts:%i dfrmTris:%i tangTris:%i guis:%i",
								commonLocal.stats_frontend.c_entityDefCallbacks,
								commonLocal.stats_frontend.c_generateMd5,
								commonLocal.stats_frontend.c_deformedVerts,
								commonLocal.stats_frontend.c_deformedIndexes / 3,
								commonLocal.stats_frontend.c_tangentIndexes / 3,
								commonLocal.stats_frontend.c_guiSurfs
							  );

			//ImGui::Text( "Cull: %i box in %i box out\n",
			//					commonLocal.stats_frontend.c_box_cull_in, commonLocal.stats_frontend.c_box_cull_out );

			ImGui::TextColored( colorLtGrey, "MASKCULL: tests:%-3i lightCulls:%i surfCulls:%i verts:%i tris:%i",
								commonLocal.stats_frontend.c_mocTests,
								commonLocal.stats_frontend.c_mocCulledLights,
								commonLocal.stats_frontend.c_mocCulledSurfaces,
								commonLocal.stats_frontend.c_mocVerts,
								commonLocal.stats_frontend.c_mocIndexes / 3 );
			const performanceCounters_t& open = commonLocal.stats_frontend;
			ImGui::TextColored( colorLtGrey, "OPEN: cull:%i/%i lights:%i fade:%i refs:%i max:%i mismatch:%i LOD:%i/%i/%i trisSaved:%i",
				open.c_cullDistEntities, open.c_cullPixelEntities, open.c_cullLights, open.c_fadedLights,
				open.c_lightRefsWalked, open.c_lightRefsWalkedMax, open.c_gatherMismatch,
				open.c_lodEntities1, open.c_lodEntities2, open.c_lodEntities3, open.c_lodTrisSaved );


			ImGui::TextColored( colorLtGrey, "ADDMODEL: callback:%-2i createInteractions:%i createShadowVolumes:%i",
								commonLocal.stats_frontend.c_entityDefCallbacks,
								commonLocal.stats_frontend.c_createInteractions,
								commonLocal.stats_frontend.c_createShadowVolumes );

			ImGui::TextColored( colorLtGrey, "viewEntities:%-3i  shadowEntities:%-3i  viewLights:%i\n",	commonLocal.stats_frontend.c_visibleViewEntities,
								commonLocal.stats_frontend.c_shadowViewEntities,
								commonLocal.stats_frontend.c_viewLights );

			ImGui::TextColored( colorLtGrey, "UPDATES: entityUpdates:%-3i  entityRefs:%-3i  lightUpdates:%-2i  lightRefs:%i\n",
								commonLocal.stats_frontend.c_entityUpdates, commonLocal.stats_frontend.c_entityReferences,
								commonLocal.stats_frontend.c_lightUpdates, commonLocal.stats_frontend.c_lightReferences );

			//puncho start - emit:/tex: are lights that entered the interaction path (backend, summed over every
			// 3D view in the frame); view: and emitInView: are the frontend's last view, counted once the
			// interactions exist (R_OptimizeViewLightsList), so a light that passed the portal, frustum and
			// occlusion tests but holds no visible surface is not in view. Under com_smp 1 the frontend counts
			// are one frame ahead of the backend ones, so with one 3D view and a still camera emit + tex <= view,
			// the gap being fog and blend lights. A light behind a wall still counts while its volume reaches
			// past the wall or holds the camera (the occlusion test is skipped then; r_showLights 1 highlights
			// those): its interactions with the surfaces on this side are drawn, shadowed to nothing when the
			// light casts shadows. r_showEmitters repaints every emitter with a debug field, so the line says
			// so in orange.
			static const int emDebugNameCount = 5;
			static const char* emDebugNames[emDebugNameCount] =
			{
				"",
				"  [DEBUG: falloff t]",
				"  [DEBUG: spot mask]",
				"  [DEBUG: pattern]",
				"  [DEBUG: unlit in volume]",
			};
			//puncho - reconcile: emitters in place of math lights in track F; emit and tex count the legacy pass.
			// A light whose surfaces all list it has no legacy lit surface left and is in neither;
			// the LIGHTLISTS row counts those lights ( listed ).
			const int emDebug = idMath::ClampInt( 0, emDebugNameCount - 1, r_showEmitters.GetInteger() );
			ImGui::TextColored( emDebug > 0 ? colorOrange : colorLtGrey, "LIGHTS: view:%-3i  emit:%-3i  tex:%-3i  emitInView:%i%s",
								commonLocal.stats_frontend.c_viewLights,
								commonLocal.stats_backend.c_emitterLights,
								commonLocal.stats_backend.c_textureLights,
								commonLocal.stats_frontend.c_emitterViewLights,
								emDebugNames[emDebug] );
			//puncho end

			//puncho start - ai-harness: six rows, last tic, ms with one decimal (00-PLAN.md §2.5). Derived here, never
			// stored: decide = perceive + script; post = move - path - avoid - phys (negative when Event_RestoreMove ran
			// GetMovePos or the avoidance outside Move that tic); present = think - decide - move - animUpdate; ik is
			// Anim::Controllers, which also sits inside phys because RunPhysics calls it (§2.1).
			// ai-combat: the rows are their own level, com_showFPS 4, so 3 stays the stock timing view
			if( aiHud != NULL && com_showFPS.GetInteger() > 3 )
			{
				const aiTicStats_t& t = aiHud->tic;
				ImGui::TextColored( colorLtGrey, "dormancy: tests %d asleep %d closed %d far %d unseen %d wakes %d sleeps %d deferred %d forced %d violations %d catchups %d",
					t.dormTests, t.dormAsleep, t.dormClosedOff, t.dormFar, t.dormUnseen, t.dormWakes, t.dormSleeps, t.dormDeferred, t.dormForced, t.dormViolations, t.dormCatchUps );

				ImGui::TextColored( colorLtGrey, "AI    thinks %-3i  moving %-3i  think %.1f ms  [max128 %.1f]   worst %s %.2f ms",
									t.thinks, t.moveTics, t.usThink * 0.001f, aiHud->usThinkMax128 * 0.001f,
									aiHud->worstName, aiHud->worst.usThink * 0.001f );
				ImGui::TextColored( colorLtGrey, "      decide %.1f  (perceive %.1f  script %.1f)    move %.1f  (path %.1f  avoid %.1f  phys %.1f  post %.1f)",
									( t.usPerceive + t.usScript ) * 0.001f, t.usPerceive * 0.001f, t.usScript * 0.001f,
									t.usMove * 0.001f, t.usMovePath * 0.001f, t.usMoveAvoid * 0.001f, t.usMovePhysics * 0.001f,
									( t.usMove - t.usMovePath - t.usMoveAvoid - t.usMovePhysics ) * 0.001f );
				ImGui::TextColored( colorLtGrey, "      path: req %-3i fail %-3i queued %-3i age %i ms    anim %.1f  (update %.1f  ik %.1f)    present %.1f",
									t.pathRequests, t.pathFailed, t.pathQueued, t.pathAgeMaxMs,
									( t.usAnimUpdate + t.usAnimCtl ) * 0.001f, t.usAnimUpdate * 0.001f, t.usAnimCtl * 0.001f,
									( t.usThink - t.usPerceive - t.usScript - t.usMove - t.usAnimUpdate ) * 0.001f );
				ImGui::TextColored( colorLtGrey, "      counts: los %-3i area %-4i wpv %-5i script %-6i enemyWalk %-3i obst %i",
									t.losTraces, t.areaLookups, t.walkPathValid, t.scriptInstr, t.enemyWalks, t.obstacleQueries );
				//puncho start - ai-avoidance (plans/ai-avoidance/00-PLAN.md): the avoid split and its counts
				ImGui::TextColored( colorLtGrey, "      avoid: gather %.1f (walls %.1f) tree %.1f optimal %.1f    cand %-5i obst %-4i walls %-4i trees %-3i skipped %-3i blocked %-3i dropped %-4i truncated %i held %-3i groupSkip %i",
									t.usAvoidGather * 0.001f, t.usAvoidWalls * 0.001f, t.usAvoidTree * 0.001f, t.usAvoidOptimal * 0.001f,
									t.avoidCandidates, t.avoidObstacles, t.avoidWallEdges, t.avoidTrees, t.avoidSkipped, t.avoidBlocked, t.avoidActorsDropped, t.avoidTruncated,
									t.avoidHeld, t.clipGroupSkipped );
				ImGui::TextColored( colorLtGrey, "      crowd: grid %.2f ms    sep pairs %-4i steered %-3i corrections %i",
									t.usGrid * 0.001f, t.sepPairs, t.sepSteered, t.sepCorrections );
				ImGui::TextColored( colorLtGrey, "      flow: followers %-3i on field %-3i promoted %-2i    cells built %-3i fields opened %i    squads %i pinned %i",
									t.roleFollowers, t.flowSteps, t.flowPromoted, t.flowCellsBuilt, t.flowFieldsOpened, aiHud->squads, aiHud->squadsPinned );
				//puncho end
				//puncho start - ai-combat (plans/ai-combat/00-PLAN.md §2.4): the combat loop's events of the last tic
				ImGui::TextColored( colorLtGrey, "      combat: melee %-3i missile %-3i charge %-2i proj %-3i dmg %-3i friendly %-2i pain %-3i deaths %-2i ragdolls %-3i enemyChg %-2i lost %-2i noEnemy %-3i canHit %-3i atkPos %-2i cover %-2i traces %.2f ms",
									t.attacksMelee, t.attacksMissile, t.attacksCharge, t.projectilesAlive, t.damageEvents, t.friendlyDamage, t.painEvents, t.deaths,
									t.ragdollsActive, t.enemyChanges, t.enemyLost, t.noEnemy, t.canHitTraces, t.attackPosSearches, t.coverSearches, t.usCombatTraces * 0.001f );
				//puncho end
				//puncho start - P2b.2.6: the phase block of the last tic, 0 unless ai_thinkPhases ran it
				ImGui::TextColored( colorLtGrey, "      phases: sense %.1f  decide %.1f  move %.1f  present %.1f    members %-3i late %i",
									t.usPhaseSense * 0.001f, t.usPhaseDecide * 0.001f, t.usPhaseMove * 0.001f, t.usPhasePresent * 0.001f,
									t.phasedMonsters, t.phaseLateJoins );
				//puncho end
				// the clip difference spans the whole think loop, the player's own traces included, ServiceEvents excluded
				ImGui::TextColored( colorLtGrey, "      clip (think loop): trans %-4i cont %-3i contacts %-3i gathers %-4i cand %-5i trm %i",
									t.clipTranslations, t.clipContents, t.clipContacts, t.clipGathers, t.clipGatherCandidates, t.clipTrmQueries );
				// [dry run] follows the cvar: with it set and no peers the dry run wrote the snapshot; with a peer the
				// real send did and the tag is only a reminder that the cvar is on
				ImGui::TextColored( colorLtGrey, "      snap: %i minions of %i objects, %i B, write %.2f ms (minions %.2f)%s",
									aiHud->snap.minionObjects, aiHud->snap.objects, aiHud->snap.minionBytes,
									aiHud->snap.usWrite * 0.001f, aiHud->snap.usMinion * 0.001f,
									net_snapDryRun.GetBool() ? "  [dry run]" : "" );
			}
			//puncho end
		}

		//ImGui::Text( "frameData: %i (%i)\n", frameData->frameMemoryAllocated.GetValue(), frameData->highWaterAllocated );

		//ImGui::Spacing();
		//ImGui::Spacing();
		ImGui::Spacing();

		if( com_showFPS.GetInteger() > 2 )
		{
			idStr overlay = va( "Average FPS %-4i", fps );

			ImGui::PlotLines( "Relative\nFrametime ms", fpsPreviousTimesNormalized, FPS_FRAMES_HISTORY, fpsValuesOffset, overlay, -10.0f, 10.0f, ImVec2( 0, 50 ) );
		}
		else
		{
			ImGui::TextColored( fps < maxFPS ? colorRed : colorYellow, "Average FPS %i", fps );
		}

		ImGui::Spacing();

		ImGui::TextColored( colorMdGrey,													"CPU                 GPU" );
		ImGui::TextColored( gameThreadTotalTime > maxTime ? colorRed : colorWhite,			"Game+RF: %5llu us   EarlyZ:       %5llu us", gameThreadTotalTime, rendererGPUEarlyZTime );
		ImGui::TextColored( gameThreadGameTime > maxTime ? colorRed : colorWhite,			"Game:    %5llu us   SSAO:         %5llu us", gameThreadGameTime, rendererGPU_SSAOTime );
		ImGui::TextColored( gameThreadRenderTime > maxTime ? colorRed : colorWhite,			"RF:      %5llu us   SSR:          %5llu us", gameThreadRenderTime, rendererGPU_SSRTime );
		ImGui::TextColored( rendererBackEndTime > maxTime ? colorRed : colorWhite,			"RB:      %5llu us   Ambient Pass: %5llu us", rendererBackEndTime, rendererGPUAmbientPassTime );
		ImGui::TextColored( rendererMaskedOcclusionCullingTime > maxTime ? colorRed : colorWhite,	"MOC:     %5llu us   Shadow Atlas: %5llu us", rendererMaskedOcclusionCullingTime, rendererGPUShadowAtlasTime );
#if defined(__APPLE__) && defined( USE_MoltenVK )
		// SRS - For more recent versions of MoltenVK with enhanced performance statistics (v1.2.6 and later), display the Vulkan to Metal encoding thread time on macOS
		ImGui::TextColored( rendererMvkEncodeTime > maxTime || rendererGPUInteractionsTime > maxTime ? colorRed : colorWhite,	"Encode:  %5lld us   Interactions: %5llu us", rendererMvkEncodeTime, rendererGPUInteractionsTime );
		ImGui::TextColored( rendererGPUShaderPassesTime > maxTime ? colorRed : colorWhite,	"Sync:    %5lld us   Shader Pass:  %5llu us", frameSyncTime, rendererGPUShaderPassesTime );
		ImGui::TextColored( frameSoundTime > maxTime ? colorRed : colorWhite,				"Sound:   %5lld us", frameSoundTime );	//puncho - R-E6-31
#else
		ImGui::TextColored( rendererGPUInteractionsTime > maxTime ? colorRed : colorWhite,	"Sync:    %5lld us   Interactions: %5llu us", frameSyncTime, rendererGPUInteractionsTime );
		//puncho - R-E6-31: the Sound row takes the empty CPU cell of the Shader Pass line, so the window keeps its height
		ImGui::TextColored( frameSoundTime > maxTime || rendererGPUShaderPassesTime > maxTime ? colorRed : colorWhite,	"Sound:   %5lld us   Shader Pass:  %5llu us", frameSoundTime, rendererGPUShaderPassesTime );
#endif
		ImGui::TextColored( rendererGPU_TAATime > maxTime ? colorRed : colorWhite,			"                    TAA:          %5llu us", rendererGPU_TAATime );
		ImGui::TextColored( rendererGPUPostProcessingTime > maxTime ? colorRed : colorWhite, "                    PostFX:       %5llu us", rendererGPUPostProcessingTime );
		//puncho start - with the other GPU-only rows, after the __APPLE__/USE_MoltenVK branch; labels are
		// padded to the 14-character column set by "Interactions: "
		ImGui::TextColored( rendererGPUInteractionsTexTime > maxTime ? colorRed : colorWhite,  "                    Int(tex):     %5llu us", rendererGPUInteractionsTexTime );
		ImGui::TextColored( rendererGPUInteractionsEmitterTime > maxTime ? colorRed : colorWhite, "                    Int(emit):    %5llu us", rendererGPUInteractionsEmitterTime );
		//puncho end
		// ---- X0: the new GPU rows, same 14-character label column and colour rule (renderer upgrade seams) ----
		ImGui::TextColored( rendererGPUShadowCacheTime > maxTime ? colorRed : colorWhite,		"                    Shadow cache: %5llu us", rendererGPUShadowCacheTime );
		ImGui::TextColored( rendererGPUForwardTime > maxTime ? colorRed : colorWhite,			"                    Forward:      %5llu us", rendererGPUForwardTime );
		ImGui::TextColored( rendererGPUVolumetricsTime > maxTime ? colorRed : colorWhite,		"                    Volumetrics:  %5llu us", rendererGPUVolumetricsTime );
		ImGui::TextColored( rendererGPUFogApplyTime > maxTime ? colorRed : colorWhite,			"                    Fog apply:    %5llu us", rendererGPUFogApplyTime );
		// ---- TRACK G: the bloom chain's time; it is also inside the PostFX row above, because the
		// tonemap block holds the chain ( only the main view is timed: the backend switches the timers
		// off for every other view ) ----
		ImGui::TextColored( rendererGPUBloomTime > maxTime ? colorRed : colorWhite,			"                    Bloom:        %5llu us", rendererGPUBloomTime );
		// ---- END TRACK G ----
		// ---- END X0 ----
		// ---- TRACK S: HUD rows ----
		// S3b: the shadow cache's capacity line ( only while the cache runs: r_shadowCache 2 ). Cached units
		// of the main view, lights whose static maps were drawn, lights drawn without the cache, places given
		// up, and the cells of the cache atlas in use ( the capacity, D77 )
		if( commonLocal.stats_frontend.c_shadowCacheCells > 0 )
		{
			ImGui::TextColored( commonLocal.stats_frontend.c_shadowCacheLightsWaiting > 0 ? colorYellow : colorLtGrey,
								"SHADOWCACHE: units:%i built:%i waiting:%i evicted:%i cells:%i/%i",
								commonLocal.stats_frontend.c_shadowCacheUnits, commonLocal.stats_frontend.c_shadowCacheLightsBuilt,
								commonLocal.stats_frontend.c_shadowCacheLightsWaiting, commonLocal.stats_frontend.c_shadowCacheEvicted,
								commonLocal.stats_frontend.c_shadowCacheCellsUsed, commonLocal.stats_frontend.c_shadowCacheCells );
			// S5: the units by what the cache did with them ( reuse + patch + build = the units above ) and the units drawn
			// without it; then the static casters drawn into static maps, the changes since the last frame, the lights whose
			// history of changes ran out, the budget used and the budget. Two lines: one does not fit the stats window
			const ImVec4& decisionColor = ( commonLocal.stats_frontend.c_shadowCacheUnitsRebuilt > 0 || commonLocal.stats_frontend.c_shadowCacheLost > 0 ) ? colorYellow : colorLtGrey;
			ImGui::TextColored( decisionColor, "SHADOWCACHE: reuse:%i patch:%i build:%i uncached:%i",
								commonLocal.stats_frontend.c_shadowCacheUnitsReused, commonLocal.stats_frontend.c_shadowCacheUnitsPatched,
								commonLocal.stats_frontend.c_shadowCacheUnitsRebuilt, commonLocal.stats_frontend.c_shadowCacheUnitsUncached );
			ImGui::TextColored( decisionColor, "SHADOWCACHE: casters:%i changes:%i lost:%i budget:%i/%i",
								commonLocal.stats_frontend.c_shadowCacheCastersDrawn, commonLocal.stats_frontend.c_shadowCacheChanges,
								commonLocal.stats_frontend.c_shadowCacheLost, commonLocal.stats_frontend.c_shadowCacheBudgetUsed,
								commonLocal.stats_frontend.c_shadowCacheBudget );
		}
		// ---- END TRACK S ----
		// ---- TRACK F: HUD rows ----
		// F1: the light lists' line ( only while a view builds them: r_useForwardLists 1, or the froxel fog reading the view's records ). The records of the main
		// view, its shadow rows, and the bytes of tables written to the six buffers
		if( commonLocal.stats_backend.c_lightListRecords > 0 )
		{
			ImGui::TextColored( colorLtGrey, "LIGHTLISTS: records:%i rows:%i upload:%i KiB listed:%i",
								commonLocal.stats_backend.c_lightListRecords, commonLocal.stats_backend.c_lightListRows,
								commonLocal.stats_backend.c_lightListUploadBytes / 1024, commonLocal.stats_frontend.c_listedLights );
		}
		// F2: the difference view's read-out ( r_showLightDiff 2 ): how far the forward light is from the legacy light,
		// in linear HDR units, beside the legacy picture's mean. Two frames old
		if( commonLocal.stats_backend.c_lightDiffValid != 0 )
		{
			ImGui::TextColored( colorLtGrey, "LIGHTDIFF: mean:%.6f max:%.5f legacyMean:%.4f",
								commonLocal.stats_backend.c_lightDiffMean, commonLocal.stats_backend.c_lightDiffMax, commonLocal.stats_backend.c_lightDiffLegacyMean );
		}
		// ---- END TRACK F ----
		// ---- TRACK K ( WP-K6 ): the reflections' row. The main view: off, chain ( blood in view: the pyramid and the chain,
		// no trace ) or trace ( a material with the keyword ssr ); whether last frame's chain was valid; blood stages drawn with
		// the chain / with the probe alone; the pass's images; the frame's first copies of the screen into _currentRender
		// ( a portal sky's reader ) and the views that made none ----
		{
			const backEndCounters_t& ssr = commonLocal.stats_backend;
			if( ssr.c_ssrView > 0 || ssr.c_ssrImageKiB > 0 || ssr.c_ssrSceneCopies > 0 || ssr.c_ssrBloodProbe > 0 )
			{
				static const char* ssrViewNames[3] = { "off", "chain", "trace" };
				ImGui::TextColored( colorLtGrey, "SSR: view:%s chain:%s blood:%i/%i images:%.1f MB sceneCopy:%i skipped:%i",
									ssrViewNames[ idMath::ClampInt( 0, 2, ssr.c_ssrView ) ], ssr.c_ssrChainValid ? "valid" : "none",
									ssr.c_ssrBloodStages, ssr.c_ssrBloodStages + ssr.c_ssrBloodProbe, ssr.c_ssrImageKiB / 1024.0f,
									ssr.c_ssrSceneCopies, ssr.c_ssrSceneCopiesSkipped );
			}
		}
		// ---- TRACK K end ----
		// ---- TRACK V: HUD rows ----
		// V5 ( D21 ): the frame's fog lights: those the froxel fog drew as media and those the fog pass drew ( beyond the fog's
		// reach, a texture matrix, "volumetric" 2, another spectrum, a parallel fog light, or a view without the froxel fog )
		// ( shown only with the froxel fog on: with it off the fog pass draws every fog light, as before V5 )
		const bool froxelFogOn = cvarSystem->GetCVarBool( "r_volumetricFog" );
		if( froxelFogOn && commonLocal.stats_backend.c_fogLightsFroxel + commonLocal.stats_backend.c_fogLightsFogPass > 0 )
		{
			// V5f ( reviews F1-1, F1-3 ): the stages after the apply that the swap left unfogged, and the fog portals the medium's
			// rule decided and of those the ones it never culls
			ImGui::TextColored( colorLtGrey, "FOGLIGHTS: froxel:%i fogpass:%i unfogged:%i portals:%i nocull:%i",
								commonLocal.stats_backend.c_fogLightsFroxel, commonLocal.stats_backend.c_fogLightsFogPass, commonLocal.stats_backend.c_fogStagesUnfogged,
								commonLocal.stats_frontend.c_fogPortalsMedium, commonLocal.stats_frontend.c_fogPortalsNeverCulled );
		}
		// V5 ( row 66 ): the atlas's places taken by lights that light only the fog, as a share of the atlas, and the lights with
		// surfaces it refused: whether surfaces lose their shadows to the fog
		if( froxelFogOn && ( commonLocal.stats_backend.c_shadowAtlasFogOnlyLights > 0 || commonLocal.stats_backend.c_shadowAtlasFogOnlyTexels > 0 || commonLocal.stats_backend.c_shadowAtlasSurfaceRefused > 0 ) )
		{
			const int fogOnlyPercentage = idMath::Ftoi( 100.0f * ( commonLocal.stats_backend.c_shadowAtlasFogOnlyTexels / ( float )Square( r_shadowMapAtlasSize.GetInteger() ) ) );
			ImGui::TextColored( colorLtGrey, "FOGATLAS: fog-only lights:%i usage:%2i%% surface lights refused:%i",
								commonLocal.stats_backend.c_shadowAtlasFogOnlyLights, fogOnlyPercentage, commonLocal.stats_backend.c_shadowAtlasSurfaceRefused );
		}
		// V6 ( row 182 ): the fog's zones ( r_volumetricFogZones 1 ), by FOG_ZONE_*: the sky mask, the five kernels, and the
		// Volumetrics block less the kernels
		if( froxelFogOn && cvarSystem->GetCVarBool( "r_volumetricFogZones" ) )
		{
			const uint64* zone = commonLocal.stats_backend.gpuFogZoneMicroSec;
			const int64 other = ( int64 )rendererGPUVolumetricsTime - ( int64 )( zone[1] + zone[2] + zone[3] + zone[4] + zone[5] );
			ImGui::TextColored( colorLtGrey, "FOGZONES: sky:%llu col:%llu media:%llu inject:%llu resolve:%llu integ:%llu other:%lld",
								( unsigned long long )zone[0], ( unsigned long long )zone[1], ( unsigned long long )zone[2], ( unsigned long long )zone[3],
								( unsigned long long )zone[4], ( unsigned long long )zone[5], ( long long )other );
		}
		// ---- END TRACK V ----
		// ---- TRACK T ( WP-T2 ) ----
		if( softHudShown )
		{
			const int softStages = commonLocal.stats_backend.c_softParticleStages;
			const int hardStages = commonLocal.stats_backend.c_softParticleStagesHard;
			ImGui::TextColored( colorLtGrey, "SOFTPARTICLES: stages:%i soft:%i hard:%i culled:%i depth:%llu us",
								softStages + hardStages, softStages, hardStages, commonLocal.stats_frontend.c_softParticleQuadsCulled,
								( unsigned long long )commonLocal.GetRendererGpuSoftParticleDepthMicroseconds() );
		}
		// ---- END TRACK T ----
		ImGui::TextColored( frameBusyTime > maxTime || rendererGPUTime > maxTime ? colorRed : colorWhite, "Total:   %5lld us   Total:        %5lld us", frameBusyTime, rendererGPUTime );
		ImGui::TextColored( colorWhite,														"Idle:    %5lld us   Idle:         %5lld us", frameIdleTime, rendererGPUIdleTime );
		// SRS - Show CPU and GPU overall usage statistics
		//ImGui::TextColored( colorWhite,														"Frame:     %3.0f %%    Frame:          %3.0f %%", cpuUsage, gpuUsage );

		ImGui::End();
	}
}



/*
================
Con_ImGuiColorForIndex
Maps Doom ^0..^9 color indices to legible colors on the dark obsidian console background.
================
*/
static ImU32 Con_ImGuiColorForIndex( uint8 colorIdx )
{
	static const ImU32 kPalette[ 16 ] =
	{
		IM_COL32( 235, 235, 230, 255 ), // 0: C_COLOR_DEFAULT -> warm white
		IM_COL32( 255,  92,  86, 255 ), // 1: C_COLOR_RED
		IM_COL32(  92, 235, 112, 255 ), // 2: C_COLOR_GREEN
		IM_COL32( 255, 224,  76, 255 ), // 3: C_COLOR_YELLOW
		IM_COL32( 107, 173, 255, 255 ), // 4: C_COLOR_BLUE (lifted for dark bg legibility)
		IM_COL32(  82, 235, 245, 255 ), // 5: C_COLOR_CYAN
		IM_COL32( 255, 158,  56, 255 ), // 6: C_COLOR_ORANGE
		IM_COL32( 235, 235, 230, 255 ), // 7: C_COLOR_WHITE
		IM_COL32( 158, 163, 168, 255 ), // 8: C_COLOR_GRAY
		IM_COL32( 118, 122, 132, 255 ), // 9: C_COLOR_BLACK (lifted so readable on dark bg)
		IM_COL32( 235, 235, 230, 255 ),
		IM_COL32( 235, 235, 230, 255 ),
		IM_COL32( 235, 235, 230, 255 ),
		IM_COL32( 235, 235, 230, 255 ),
		IM_COL32( 235, 235, 230, 255 ),
		IM_COL32( 235, 235, 230, 255 ),
	};
	return kPalette[ colorIdx & 15 ];
}

static float Con_CalcConsoleCharWidth( const ImFont* font, float fontScale )
{
	if( font == NULL )
	{
		return Max( 4.0f, ImGui::CalcTextSize( "M" ).x );
	}
	const float winScale = ImGui::GetCurrentWindow()->FontWindowScale;
	const float effSize = Max( 1.0f, ImGui::GetIO().FontGlobalScale * font->FontSize * fontScale ) * winScale;
	return Max( 4.0f, font->CalcTextSizeA( effSize, FLT_MAX, 0.0f, "M" ).x );
}

/*
================
idConsoleLocal::DrawImGuiConsole
================
*/
void idConsoleLocal::DrawImGuiConsole()
{
	const uint64 drawStartUs = Sys_Microseconds();

	UpdateDisplayFraction();

	const bool useImGui = UseImGuiConsole();
	if( displayFrac <= 0.0f || !useImGui )
	{
		lastSentInputVisibleCols = 0;
		if( !useImGui )
		{
			imguiConsoleActive.store( false, std::memory_order_relaxed );
			if( clippedRows.Allocated() > 0 )
			{
				clippedRows.Clear();
			}
			if( clippedChars.Allocated() > 0 )
			{
				clippedChars.Clear();
			}
		}
		rowContextMenuOpen.store( false, std::memory_order_relaxed );
		lastImGuiDrawUs.store( 0, std::memory_order_relaxed );
		return;
	}

	imguiConsoleActive.store( true, std::memory_order_relaxed );

	ImGuiIO& io = ImGui::GetIO();
	const float displayW = Max( 1.0f, io.DisplaySize.x );
	const float displayH = Max( 1.0f, io.DisplaySize.y );

	const float rawH = idMath::Rint( displayH * displayFrac );
	const float consoleH = ( finalFrac > 0.0f && displayFrac >= finalFrac )
						   ? Min( displayH, Max( 120.0f, rawH ) )
						   : Min( displayH, Max( 1.0f, rawH ) );

	// Stable 1.0x ProggyClean base font for window chrome, header bar, and Save Modal
	// (keeps the text-size slider stationary under the cursor while dragging, and keeps modals crisp at 200%)
	const bool useLargeBase = ( displayH >= 1800.0f );
	const float basePx = useLargeBase ? 26.0f : 13.0f;
	ImFont* baseFont = ImGuiHook::GetConsoleFont( useLargeBase );
	float prevBaseFontScale = 1.0f;
	if( baseFont != NULL )
	{
		prevBaseFontScale = baseFont->Scale;
		baseFont->Scale = 1.0f;
		ImGui::PushFont( baseFont );
	}

	// Ensure cursor stays visible when console wants mouse input (overriding SystemOptions hidden-cursor state)
	if( keyCatching && mouseSeen )
	{
		ImGui::SetMouseCursor( draggingBorder ? ImGuiMouseCursor_ResizeNS : ImGuiMouseCursor_Arrow );
	}

	// Re-stick to bottom if the ImGui context was rebuilt (e.g. display resize / vid_restart)
	const int ctxGen = ImGuiHook::ContextGeneration();
	if( ctxGen != lastImGuiContextGen )
	{
		lastImGuiContextGen = ctxGen;
		cachedVerBannerFont = NULL;
		cachedVerBannerFontSize = 0.0f;
		cachedVerBannerW = 0.0f;
		lastSentInputVisibleCols = 0;
		if( autoScroll )
		{
			pendingJumpBottom = true;
		}
	}

	// Transparent backdrop below the console so clicks/hovers/scrolls never leak into underlying ImGui windows
	if( keyCatching && !saveModal.IsOpen() && consoleH < displayH )
	{
		ImGui::SetNextWindowPos( ImVec2( 0.0f, consoleH ), ImGuiCond_Always );
		ImGui::SetNextWindowSize( ImVec2( displayW, displayH - consoleH ), ImGuiCond_Always );
		const ImGuiWindowFlags backdropFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
											   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
											   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
											   ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDocking;
		if( ImGui::Begin( "##DevConsoleBackdrop", NULL, backdropFlags ) )
		{
			if( !ImGui::IsPopupOpen( "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel ) )
			{
				ImGui::BringWindowToDisplayFront( ImGui::GetCurrentWindow() );
			}
		}
		ImGui::End();
	}

	// Scoped Doom 3 Obsidian + Gold theme (never mutates global ImGui::GetStyle())
	const ImVec4 colGold( 0.68f, 0.63f, 0.36f, 1.00f );
	const ImVec4 colGoldBright( 0.90f, 0.82f, 0.45f, 1.00f );
	const float scrollBarW = idMath::ClampFloat( 10.0f, 22.0f, 12.0f * ( basePx / 13.0f ) );

	int pushedColors = 0;
	int pushedVars = 0;
	ImGui::PushStyleColor( ImGuiCol_WindowBg, ImVec4( 0.045f, 0.048f, 0.055f, 0.88f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ChildBg, ImVec4( 0.025f, 0.028f, 0.033f, 0.72f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_PopupBg, ImVec4( 0.055f, 0.058f, 0.068f, 0.96f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_Border, ImVec4( 0.68f, 0.63f, 0.36f, 0.45f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 0.92f, 0.92f, 0.90f, 1.00f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_TextDisabled, ImVec4( 0.52f, 0.53f, 0.55f, 1.00f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_FrameBg, ImVec4( 0.08f, 0.09f, 0.11f, 0.92f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_FrameBgHovered, ImVec4( 0.14f, 0.15f, 0.18f, 0.95f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_FrameBgActive, ImVec4( 0.22f, 0.20f, 0.12f, 0.95f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.12f, 0.13f, 0.16f, 0.92f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 0.30f, 0.27f, 0.16f, 0.95f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ButtonActive, ImVec4( 0.68f, 0.63f, 0.36f, 0.85f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_Header, ImVec4( 0.24f, 0.22f, 0.13f, 0.80f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_HeaderHovered, ImVec4( 0.36f, 0.33f, 0.19f, 0.90f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_HeaderActive, ImVec4( 0.68f, 0.63f, 0.36f, 0.90f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ScrollbarBg, ImVec4( 0.03f, 0.035f, 0.045f, 0.65f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ScrollbarGrab, ImVec4( 0.32f, 0.30f, 0.21f, 0.85f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ScrollbarGrabHovered, ImVec4( 0.68f, 0.63f, 0.36f, 0.92f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_ScrollbarGrabActive, ImVec4( 0.88f, 0.80f, 0.46f, 1.00f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_TitleBg, ImVec4( 0.08f, 0.08f, 0.10f, 1.00f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_TitleBgActive, ImVec4( 0.20f, 0.18f, 0.10f, 1.00f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_CheckMark, colGoldBright ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_SliderGrab, ImVec4( 0.55f, 0.50f, 0.28f, 0.90f ) ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_SliderGrabActive, colGoldBright ); pushedColors++;
	ImGui::PushStyleColor( ImGuiCol_Separator, ImVec4( 0.68f, 0.63f, 0.36f, 0.32f ) ); pushedColors++;

	ImGui::PushStyleVar( ImGuiStyleVar_WindowRounding, 0.0f ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_WindowBorderSize, 0.0f ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_WindowPadding, ImVec2( 8.0f, 6.0f ) ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_ChildRounding, 2.0f ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_FrameRounding, 2.0f ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_ScrollbarRounding, 2.0f ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_ScrollbarSize, scrollBarW ); pushedVars++;
	ImGui::PushStyleVar( ImGuiStyleVar_ItemSpacing, ImVec2( 6.0f, 4.0f ) ); pushedVars++;

	ImGui::SetNextWindowPos( ImVec2( 0.0f, 0.0f ), ImGuiCond_Always );
	ImGui::SetNextWindowSize( ImVec2( displayW, consoleH ), ImGuiCond_Always );

	const ImGuiWindowFlags winFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
									  ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
									  ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
									  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
									  ImGuiWindowFlags_NoNav;

	const int nowMs = Sys_Milliseconds();
	bool drewConsoleBody = false;
	bool rowMenuOpen = false;
	ImFont* logFont = NULL;
	float logFontScale = 1.0f;
	float popupAnchorX = 0.0f;

	conImGuiInputDrawParams_t inputParams;
	inputParams.inputPosX = 0.0f;
	inputParams.inputPosY = 0.0f;
	inputParams.inputAvailW = 0.0f;
	inputParams.inputBarH = 0.0f;
	inputParams.consoleH = consoleH;
	inputParams.displayW = displayW;
	inputParams.displayH = displayH;
	inputParams.charW = 7.0f;
	inputParams.nowMs = nowMs;
	inputParams.maxPopupRows = idMath::ClampInt( 4, 20, con_completionMaxRows.GetInteger() );
	inputParams.keyCatching = keyCatching;
	inputParams.saveModalOpen = saveModal.IsOpen();
	inputParams.contextMenuOpen = false;

	conUiIntents_t frameIntents;
	Con_ClearUiIntents( frameIntents );

	bool frameInputReset = false;
	bool frameOpenSaveModal = false;
	bool frameOpenSaveModalWarnOnly = false;
	bool frameFontScaleSave = false;
	float frameFontScaleValue = 1.0f;
	bool frameHeightFracSave = false;
	float frameHeightFracValue = 0.75f;
	bool frameCopyLineValid = false;
	idStr frameCopyLineText;

	if( ImGui::Begin( "##DevConsole", NULL, winFlags ) )
	{
		if( !saveModal.IsOpen() && !ImGui::IsPopupOpen( "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel ) )
		{
			ImGui::BringWindowToDisplayFront( ImGui::GetCurrentWindow() );
		}

		// Pre-compute log column metrics without mutating logFont->Scale (header bar stays at baseFont->Scale == 1.0f)
		const float logAvailW = Max( 80.0f, ImGui::GetContentRegionAvail().x );
		bool useLiveForLog = draggingFontSlider || liveFontScalePending.load( std::memory_order_relaxed );
		float activeFontScale = useLiveForLog ? liveFontScale : idMath::ClampFloat( 0.75f, 2.0f, con_fontScale.GetFloat() );
		float desiredPx = idMath::ClampFloat( 10.0f, 52.0f, basePx * activeFontScale );
		bool useLargeTier = ( desiredPx >= 19.5f );
		float tierPx = useLargeTier ? 26.0f : 13.0f;
		logFontScale = desiredPx / tierPx;
		if( idMath::Fabs( desiredPx - tierPx ) < 1.0f )
		{
			logFontScale = 1.0f;
		}
		logFont = ImGuiHook::GetConsoleFont( useLargeTier );
		const float preCharW = Con_CalcConsoleCharWidth( logFont, logFontScale );
		const uint32 preMaxCols = ( uint32 )idMath::ClampInt( 16, 4096, ( int )floorf( ( logAvailW - scrollBarW - 22.0f ) / preCharW ) );

		// Counts + UI input snapshot + wrapCache update in ONE consoleMutex acquisition
		uint64 viewAllCount = 0;
		uint64 viewWarnHitchCount = 0;
		uint64 viewErrCount = 0;
		uint64 currentNextSeq = 0;
		uint32 totalRows = 0;
		uint32 maxRowVisLen = 0;
		uint32 droppedFrontRows = 0;
		{
			idScopedCriticalSection lock( consoleMutex );
			viewAllCount = sessionLog.GetViewAllCount();
			viewWarnHitchCount = sessionLog.GetViewWarnHitchCount();
			viewErrCount = sessionLog.GetViewErrorCount();
			currentNextSeq = sessionLog.GetNextSeq();
			if( drawSnapshot.publishSerial != uiSnapshot.publishSerial )
			{
				drawSnapshot.CopyFrom( uiSnapshot );
			}
			wrapCache.Update( sessionLog, preMaxCols, filterWarnHitchOnly, wordWrap, &droppedFrontRows );
			totalRows = wrapCache.GetRowCount();
			maxRowVisLen = wrapCache.GetMaxVisLen();
		}

		bool headerMutatedWrap = false;

		// ================================================================
		// Header Bar (latched style states + stable ### IDs)
		// ================================================================
		char allBtnLabel[ 64 ];
		char warnBtnLabel[ 64 ];
		snprintf( allBtnLabel, sizeof( allBtnLabel ), "All (%llu)###ConAll", ( unsigned long long )viewAllCount );
		snprintf( warnBtnLabel, sizeof( warnBtnLabel ), "Warnings & Hitches (%llu)###ConWarn", ( unsigned long long )viewWarnHitchCount );

		const bool allActive = !filterWarnHitchOnly;
		if( allActive )
		{
			ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.44f, 0.40f, 0.21f, 0.95f ) );
			ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 0.54f, 0.49f, 0.27f, 0.98f ) );
			ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 1.0f, 0.97f, 0.84f, 1.0f ) );
		}
		if( ImGui::Button( allBtnLabel ) )
		{
			if( filterWarnHitchOnly )
			{
				filterWarnHitchOnly = false;
				autoScroll = true;
				pendingJumpBottom = true;
				pausedAtSeq = currentNextSeq;
				pausedAtWarnHitchCount = viewWarnHitchCount;
				headerMutatedWrap = true;
			}
		}
		if( allActive )
		{
			ImGui::PopStyleColor( 3 );
		}

		ImGui::SameLine( 0.0f, 2.0f );

		const bool warnActive = filterWarnHitchOnly;
		int warnBtnColors = 0;
		if( warnActive )
		{
			ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.44f, 0.40f, 0.21f, 0.95f ) ); warnBtnColors++;
			ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 0.54f, 0.49f, 0.27f, 0.98f ) ); warnBtnColors++;
			ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 1.0f, 0.97f, 0.84f, 1.0f ) ); warnBtnColors++;
		}
		else if( viewWarnHitchCount > 0 )
		{
			if( viewErrCount > 0 )
			{
				ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.34f, 0.11f, 0.10f, 0.92f ) ); warnBtnColors++;
				ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 0.48f, 0.16f, 0.14f, 0.95f ) ); warnBtnColors++;
				ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 1.00f, 0.62f, 0.56f, 1.00f ) ); warnBtnColors++;
			}
			else
			{
				ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.32f, 0.22f, 0.08f, 0.92f ) ); warnBtnColors++;
				ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 0.45f, 0.31f, 0.11f, 0.95f ) ); warnBtnColors++;
				ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 1.00f, 0.82f, 0.42f, 1.00f ) ); warnBtnColors++;
			}
		}
		if( ImGui::Button( warnBtnLabel ) )
		{
			if( !filterWarnHitchOnly )
			{
				filterWarnHitchOnly = true;
				autoScroll = true;
				pendingJumpBottom = true;
				pausedAtSeq = currentNextSeq;
				pausedAtWarnHitchCount = viewWarnHitchCount;
				headerMutatedWrap = true;
			}
		}
		if( warnBtnColors > 0 )
		{
			ImGui::PopStyleColor( warnBtnColors );
		}

		ImGui::SameLine( 0.0f, 10.0f );

		const bool wrapWasOn = wordWrap;
		if( wrapWasOn )
		{
			ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.30f, 0.27f, 0.15f, 0.92f ) );
			ImGui::PushStyleColor( ImGuiCol_Text, colGoldBright );
		}
		if( ImGui::Button( "Wrap##ConWrap" ) )
		{
			wordWrap = !wordWrap;
			headerMutatedWrap = true;
		}
		if( wrapWasOn )
		{
			ImGui::PopStyleColor( 2 );
		}

		ImGui::SameLine();
		if( ImGui::Button( "Clear##ConClear" ) )
		{
			ClearLogBuffer();
			viewAllCount = 0;
			viewWarnHitchCount = 0;
			viewErrCount = 0;
			pausedAtSeq = currentNextSeq;
			pausedAtWarnHitchCount = 0;
			frameIntents.dismissPopup = true;
			frameIntents.targetPublishSerial = drawSnapshot.publishSerial;
			frameInputReset = true;
			headerMutatedWrap = true;
		}

		ImGui::SameLine();
		if( ImGui::Button( "Save Log...##ConSave" ) )
		{
			frameOpenSaveModal = true;
			frameOpenSaveModalWarnOnly = filterWarnHitchOnly;
		}
		if( ImGui::IsItemHovered() )
		{
			ImGui::SetTooltip( "Save the currently active log (%s) to a file.",
							   filterWarnHitchOnly ? "Warnings & Hitches" : "All" );
		}

		// Text-size slider (75% - 200%, live preview during drag, persisted via con_fontScale on release)
		ImGui::SameLine( 0.0f, 10.0f );
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored( colGold, "Text" );
		ImGui::SameLine( 0.0f, 4.0f );
		const bool useLiveBeforeSlider = draggingFontSlider || liveFontScalePending.load( std::memory_order_relaxed );
		const float baseSliderScale = useLiveBeforeSlider ? liveFontScale : idMath::ClampFloat( 0.75f, 2.0f, con_fontScale.GetFloat() );
		float sliderPct = idMath::ClampFloat( 75.0f, 200.0f, baseSliderScale * 100.0f );
		ImGui::SetNextItemWidth( 108.0f * ( basePx / 13.0f ) );
		if( ImGui::SliderFloat( "##ConFontScale", &sliderPct, 75.0f, 200.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput ) )
		{
			liveFontScale = idMath::ClampFloat( 0.75f, 2.0f, sliderPct * 0.01f );
			draggingFontSlider = true;
			headerMutatedWrap = true;
		}
		if( ImGui::IsItemDeactivatedAfterEdit() )
		{
			draggingFontSlider = false;
			liveFontScalePending.store( true, std::memory_order_relaxed );
			frameFontScaleSave = true;
			frameFontScaleValue = liveFontScale;
		}
		else if( draggingFontSlider && !ImGui::IsItemActive() )
		{
			draggingFontSlider = false;
			headerMutatedWrap = true;
		}
		if( ImGui::IsItemHovered() )
		{
			ImGui::SetTooltip( "Console text size (con_fontScale): 75%% - 200%%" );
		}

		// Right-aligned gold version string (formatted once and width-cached per ImFont* + fontSize)
		static char verBanner[ 256 ];
		static bool verBannerInit = false;
		if( !verBannerInit )
		{
			snprintf( verBanner, sizeof( verBanner ), "%s %s | Branch %s | %s %s",
					  ENGINE_VERSION, BUILD_STRING, ENGINE_BRANCH, ID__DATE__, ID__TIME__ );
			verBannerInit = true;
		}
		const ImFont* curBannerFont = ImGui::GetFont();
		const float curBannerFontSize = ImGui::GetFontSize();
		if( curBannerFont != cachedVerBannerFont || curBannerFontSize != cachedVerBannerFontSize )
		{
			cachedVerBannerW = ImGui::CalcTextSize( verBanner ).x;
			cachedVerBannerFont = curBannerFont;
			cachedVerBannerFontSize = curBannerFontSize;
		}
		const float verW = cachedVerBannerW;
		const float rightEdge = ImGui::GetWindowContentRegionMax().x;
		const float curAfterBtns = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
		if( rightEdge - verW > curAfterBtns + 16.0f )
		{
			ImGui::SameLine( rightEdge - verW );
			ImGui::AlignTextToFramePadding();
			ImGui::TextColored( colGold, "%s", verBanner );
		}

		ImGui::Separator();

		// Push scaled crisp 13px / 26px ProggyClean font for log body & command input bar
		if( headerMutatedWrap )
		{
			useLiveForLog = draggingFontSlider || liveFontScalePending.load( std::memory_order_relaxed );
			activeFontScale = useLiveForLog ? liveFontScale : idMath::ClampFloat( 0.75f, 2.0f, con_fontScale.GetFloat() );
			desiredPx = idMath::ClampFloat( 10.0f, 52.0f, basePx * activeFontScale );
			useLargeTier = ( desiredPx >= 19.5f );
			tierPx = useLargeTier ? 26.0f : 13.0f;
			logFontScale = desiredPx / tierPx;
			if( idMath::Fabs( desiredPx - tierPx ) < 1.0f )
			{
				logFontScale = 1.0f;
			}
			logFont = ImGuiHook::GetConsoleFont( useLargeTier );
		}
		float prevLogFontScale = 1.0f;
		if( logFont != NULL )
		{
			prevLogFontScale = logFont->Scale;
			logFont->Scale = logFontScale;
			ImGui::PushFont( logFont );
		}

		// ================================================================
		// Virtualized Log Child (exact lineH pitch, 8,000-glyph bottom-up budget)
		// ================================================================
		const float charW = Con_CalcConsoleCharWidth( logFont, logFontScale );
		const float itemSpacingY = ImGui::GetStyle().ItemSpacing.y;
		const float lineH = floorf( Max( 8.0f, ImGui::GetTextLineHeightWithSpacing() ) );
		const float dummyH = Max( 1.0f, lineH - itemSpacingY );
		const float inputBarH = ImGui::GetFrameHeight() + 6.0f;
		const float footerReserve = inputBarH + 10.0f;
		const float logAvailH = Max( 24.0f, ImGui::GetContentRegionAvail().y - footerReserve );

		const uint32 maxCols = ( uint32 )idMath::ClampInt( 16, 4096, ( int )floorf( ( logAvailW - scrollBarW - 22.0f ) / charW ) );

		if( headerMutatedWrap || maxCols != preMaxCols )
		{
			uint32 extraDropped = 0;
			idScopedCriticalSection lock( consoleMutex );
			wrapCache.Update( sessionLog, maxCols, filterWarnHitchOnly, wordWrap, &extraDropped );
			droppedFrontRows += extraDropped;
			totalRows = wrapCache.GetRowCount();
			maxRowVisLen = wrapCache.GetMaxVisLen();
		}

		// Clamp clipper window to stay within float32 scroll precision (~16M px)
		const uint32 maxClipperRows = ( uint32 )Max( 1, ( int )floorf( 16000000.0f / lineH ) );
		const uint32 baseRowOffset = ( totalRows > maxClipperRows ) ? ( totalRows - maxClipperRows ) : 0;
		const uint32 clipperRows = totalRows - baseRowOffset;

		const ImVec2 logChildPos = ImGui::GetCursorScreenPos();
		const ImGuiWindowFlags logChildFlags = ImGuiWindowFlags_AlwaysVerticalScrollbar |
											   ( wordWrap ? 0 : ImGuiWindowFlags_HorizontalScrollbar ) |
											   ImGuiWindowFlags_NoNav;

		bool showJumpBtn = false;
		ImVec2 jumpBtnPos( 0.0f, 0.0f );

		if( ImGui::BeginChild( "##ConsoleLogChild", ImVec2( 0.0f, logAvailH ), false, logChildFlags ) )
		{
			ImGuiWindow* childWin = ImGui::GetCurrentWindow();
			if( droppedFrontRows > 0 && !autoScroll )
			{
				ImGui::SetScrollY( Max( 0.0f, ImGui::GetScrollY() - ( float )droppedFrontRows * lineH ) );
			}

			const float curScrollY = ImGui::GetScrollY();
			const float maxScrollY = ImGui::GetScrollMaxY();
			const float curScrollX = ImGui::GetScrollX();
			const bool draggingScrollbar = ( ImGui::GetActiveID() != 0 &&
											 ImGui::GetActiveID() == ImGui::GetWindowScrollbarID( childWin, ImGuiAxis_Y ) );

			// Process keyboard scroll commands & input-driven auto-scroll pause
			if( pendingJumpTop )
			{
				ImGui::SetScrollY( 0.0f );
				autoScroll = false;
				pausedAtSeq = currentNextSeq;
				pausedAtWarnHitchCount = viewWarnHitchCount;
				pendingJumpTop = false;
			}
			else if( pendingJumpBottom )
			{
				ImGui::SetScrollY( maxScrollY );
				autoScroll = true;
				pausedAtSeq = currentNextSeq;
				pausedAtWarnHitchCount = viewWarnHitchCount;
				pendingJumpBottom = false;
			}
			else if( pendingPageScroll != 0 )
			{
				const float pageStep = Max( lineH, ImGui::GetWindowHeight() - lineH * 2.0f );
				const float targetY = idMath::ClampFloat( 0.0f, Max( 0.0f, maxScrollY ), curScrollY + pageStep * ( float )pendingPageScroll );
				ImGui::SetScrollY( targetY );
				const bool atBottom = ( pendingPageScroll > 0 && targetY >= maxScrollY - lineH * 0.5f );
				if( ( !atBottom && autoScroll ) || atBottom )
				{
					pausedAtSeq = currentNextSeq;
					pausedAtWarnHitchCount = viewWarnHitchCount;
				}
				autoScroll = atBottom;
				pendingPageScroll = 0;
			}
			else if( maxScrollY > 0.0f )
			{
				const bool wheelUp = ( io.MouseWheel > 0.0f && ImGui::IsWindowHovered() );
				if( wheelUp )
				{
					if( autoScroll )
					{
						pausedAtSeq = currentNextSeq;
						pausedAtWarnHitchCount = viewWarnHitchCount;
					}
					autoScroll = false;
				}
				else if( !autoScroll && curScrollY >= maxScrollY - lineH * 0.5f )
				{
					autoScroll = true;
					pausedAtSeq = currentNextSeq;
					pausedAtWarnHitchCount = viewWarnHitchCount;
				}
				else if( autoScroll && draggingScrollbar && curScrollY < maxScrollY - lineH * 0.5f )
				{
					autoScroll = false;
					pausedAtSeq = currentNextSeq;
					pausedAtWarnHitchCount = viewWarnHitchCount;
				}
			}

			// Compute Jump-to-Bottom button rect ahead of row hit-testing so right-clicks on it are suppressed
			showJumpBtn = ( !autoScroll && maxScrollY > lineH );
			char jumpLabel[ 64 ];
			ImVec2 jumpBtnSize( 0.0f, 0.0f );
			if( showJumpBtn )
			{
				const uint64 newCount = filterWarnHitchOnly
										? ( ( viewWarnHitchCount > pausedAtWarnHitchCount ) ? ( viewWarnHitchCount - pausedAtWarnHitchCount ) : 0 )
										: ( ( currentNextSeq > pausedAtSeq ) ? ( currentNextSeq - pausedAtSeq ) : 0 );
				if( newCount > 0 )
				{
					snprintf( jumpLabel, sizeof( jumpLabel ), "v Jump to Bottom (%llu new)###ConJumpBot", ( unsigned long long )newCount );
				}
				else
				{
					idStr::Copynz( jumpLabel, "v Jump to Bottom###ConJumpBot", sizeof( jumpLabel ) );
				}
				const float btnW = ImGui::CalcTextSize( jumpLabel, NULL, true ).x + 18.0f;
				const float btnH = ImGui::GetFrameHeight();
				jumpBtnSize = ImVec2( btnW, btnH );
				jumpBtnPos = ImVec2( logChildPos.x + logAvailW - scrollBarW - btnW - 10.0f,
									 logChildPos.y + logAvailH - btnH - 8.0f );
			}
			const bool mouseOverJumpBtn = showJumpBtn &&
										  io.MousePos.x >= jumpBtnPos.x && io.MousePos.x <= ( jumpBtnPos.x + jumpBtnSize.x ) &&
										  io.MousePos.y >= jumpBtnPos.y && io.MousePos.y <= ( jumpBtnPos.y + jumpBtnSize.y );

			ImDrawList* drawList = ImGui::GetWindowDrawList();
			ImFont* activeFont = ImGui::GetFont();
			const float activeFontSize = ImGui::GetFontSize();
			const float childWinLeft = ImGui::GetWindowPos().x;
			const float childWinRight = childWinLeft + ImGui::GetWindowWidth() - scrollBarW;
			const float rowExtentW = wordWrap
									 ? Max( 1.0f, logAvailW - scrollBarW - 12.0f )
									 : Max( logAvailW - scrollBarW - 12.0f, ( float )maxRowVisLen * charW + 18.0f );

			// Horizontal visible column window for unwrapped mode
			const uint32 visColStart = ( !wordWrap && curScrollX > 6.0f ) ? ( uint32 )floorf( ( curScrollX - 6.0f ) / charW ) : 0u;
			const uint32 visColCount = ( uint32 )ceilf( Max( 1.0f, logAvailW - scrollBarW ) / charW ) + 4u;
			const uint32 visColEnd = wordWrap ? 0xFFFFFFFFu : ( visColStart + visColCount );

			static const int MAX_LOG_GLYPHS_PER_FRAME = 8000;
			int glyphsDrawn = 0;
			bool openRowContextMenu = false;

			ImGuiListClipper clipper;
			clipper.Begin( ( int )clipperRows, lineH );
			while( clipper.Step() )
			{
				const uint32 startIdx = baseRowOffset + ( uint32 )Max( 0, clipper.DisplayStart );
				const uint32 endIdx = baseRowOffset + ( uint32 )Min( ( int )clipperRows, clipper.DisplayEnd );
				if( endIdx <= startIdx )
				{
					continue;
				}

				// Single-pass snapshot into capacity-reusing scratch buffers under consoleMutex
				const int maxClippedRows = ( int )( endIdx - startIdx );
				if( clippedRows.NumAllocated() < maxClippedRows )
				{
					clippedRows.SetGranularity( 64 );
					clippedRows.Resize( ( maxClippedRows + 63 ) & ~63 );
				}
				clippedRows.SetNum( 0 );
				clippedChars.SetNum( 0 );
				if( clippedChars.Allocated() == 0 )
				{
					clippedChars.SetGranularity( 4096 );
					clippedChars.Resize( 8192 );
				}
				{
					idScopedCriticalSection lock( consoleMutex );
					const uint32 lockedTotal = wrapCache.GetRowCount();
					const uint32 clampedEnd = Min( endIdx, lockedTotal );

					for( uint32 rIdx = startIdx; rIdx < clampedEnd; rIdx++ )
					{
						const conVisualRow_t& vr = wrapCache.GetRow( rIdx );
						conLogLine_t lineMeta;
						const char* lineText = NULL;
						if( !sessionLog.GetLineBySeq( vr.lineSeq, lineMeta, lineText ) )
						{
							continue;
						}

						clippedRowScratch_t sr;
						sr.lineSeq = vr.lineSeq;
						sr.textOffset = 0;
						sr.textLen = 0;
						sr.flags = lineMeta.flags;
						sr.startColor = vr.startColor;
						sr.isContinuation = vr.isContinuation;
						sr.screenPos = ImVec2( 0.0f, 0.0f );

						if( vr.byteOffset < lineMeta.len && vr.byteLen > 0 && lineText != NULL )
						{
							const uint32 avail = lineMeta.len - vr.byteOffset;
							const uint32 copyLen = Min( ( uint32 )vr.byteLen, avail );
							const int prevSize = clippedChars.Num();
							const int neededSize = prevSize + ( int )copyLen;
							if( neededSize > clippedChars.NumAllocated() )
							{
								const int grown = Max( neededSize, Max( 8192, clippedChars.NumAllocated() * 2 ) );
								clippedChars.Resize( grown );
							}
							clippedChars.SetNum( neededSize );
							memcpy( clippedChars.Ptr() + prevSize, lineText + vr.byteOffset, copyLen );
							sr.textOffset = ( uint32 )prevSize;
							sr.textLen = ( uint16 )copyLen;
						}
						clippedRows.Append( sr );
					}
				}

				// Pass A (forward): advance ImGui layout by exact lineH (dummyH + itemSpacingY),
				// draw severity tint/accent rects, and capture row screen positions + right-click targets.
				for( int sIdx = 0; sIdx < clippedRows.Num(); sIdx++ )
				{
					clippedRowScratch_t& sr = clippedRows[ sIdx ];
					const ImVec2 rowPos = ImGui::GetCursorScreenPos();
					sr.screenPos = rowPos;
					const float rowTop = rowPos.y;
					const float rowBot = rowTop + lineH;

					if( ( sr.flags & CON_FLAG_ERROR ) != 0 )
					{
						drawList->AddRectFilled( ImVec2( childWinLeft, rowTop ), ImVec2( childWinRight, rowBot ), IM_COL32( 180, 32, 32, 42 ) );
						drawList->AddRectFilled( ImVec2( childWinLeft, rowTop ), ImVec2( childWinLeft + 3.0f, rowBot ), IM_COL32( 255, 76, 72, 230 ) );
					}
					else if( ( sr.flags & CON_FLAG_HITCH ) != 0 )
					{
						drawList->AddRectFilled( ImVec2( childWinLeft, rowTop ), ImVec2( childWinRight, rowBot ), IM_COL32( 195, 110, 20, 34 ) );
						drawList->AddRectFilled( ImVec2( childWinLeft, rowTop ), ImVec2( childWinLeft + 3.0f, rowBot ), IM_COL32( 255, 162, 48, 225 ) );
					}
					else if( ( sr.flags & CON_FLAG_WARNING ) != 0 )
					{
						drawList->AddRectFilled( ImVec2( childWinLeft, rowTop ), ImVec2( childWinRight, rowBot ), IM_COL32( 175, 150, 28, 28 ) );
						drawList->AddRectFilled( ImVec2( childWinLeft, rowTop ), ImVec2( childWinLeft + 3.0f, rowBot ), IM_COL32( 245, 212, 68, 215 ) );
					}

					ImGui::Dummy( ImVec2( rowExtentW, dummyH ) );

					if( !mouseOverJumpBtn && ImGui::IsWindowHovered() &&
						io.MousePos.x >= childWinLeft && io.MousePos.x <= childWinRight &&
						io.MousePos.y >= rowTop && io.MousePos.y < rowBot &&
						ImGui::IsMouseClicked( 1 ) )
					{
						contextMenuLineSeq = sr.lineSeq;
						openRowContextMenu = true;
					}
				}

				// Pass B: draw text spans with 8,000-glyph budget allocated bottom-up when autoScroll is active
				const int nClipped = clippedRows.Num();
				for( int step = 0; step < nClipped && glyphsDrawn < MAX_LOG_GLYPHS_PER_FRAME; step++ )
				{
					const int sIdx = autoScroll ? ( nClipped - 1 - step ) : step;
					const clippedRowScratch_t& sr = clippedRows[ sIdx ];
					if( sr.textLen == 0 )
					{
						continue;
					}

					const float textY = sr.screenPos.y + ( lineH - activeFontSize ) * 0.5f;
					const char* rowText = clippedChars.Ptr() + sr.textOffset;
					const uint32 rowLen = sr.textLen;
					uint8 curColor = sr.startColor;
					uint32 i = 0;
					uint32 visCol = 0;

					// In unwrapped mode, skip off-screen leading columns while tracking Doom color escapes
					if( !wordWrap && visColStart > 0 )
					{
						while( i < rowLen && visCol < visColStart )
						{
							if( i + 1 < rowLen && rowText[ i ] == C_COLOR_ESCAPE && rowText[ i + 1 ] != '\0' && rowText[ i + 1 ] != ' ' )
							{
								const char code = rowText[ i + 1 ];
								curColor = ( code == C_COLOR_DEFAULT )
										   ? ( uint8 )idStr::ColorIndex( C_COLOR_WHITE )
										   : ( uint8 )idStr::ColorIndex( code );
								i += 2;
								continue;
							}
							visCol++;
							i++;
						}
					}

					float penX = sr.screenPos.x + 6.0f + ( float )visCol * charW;

					while( i < rowLen && visCol < visColEnd && glyphsDrawn < MAX_LOG_GLYPHS_PER_FRAME )
					{
						if( i + 1 < rowLen && rowText[ i ] == C_COLOR_ESCAPE && rowText[ i + 1 ] != '\0' && rowText[ i + 1 ] != ' ' )
						{
							const char code = rowText[ i + 1 ];
							curColor = ( code == C_COLOR_DEFAULT )
									   ? ( uint8 )idStr::ColorIndex( C_COLOR_WHITE )
									   : ( uint8 )idStr::ColorIndex( code );
							i += 2;
							continue;
						}

						const uint32 spanStart = i;
						int spanGlyphs = 0;
						bool budgetTruncated = false;
						while( i < rowLen && visCol < visColEnd )
						{
							if( i + 1 < rowLen && rowText[ i ] == C_COLOR_ESCAPE && rowText[ i + 1 ] != '\0' && rowText[ i + 1 ] != ' ' )
							{
								break;
							}
							if( ( unsigned char )rowText[ i ] > ' ' )
							{
								if( glyphsDrawn + spanGlyphs >= MAX_LOG_GLYPHS_PER_FRAME )
								{
									budgetTruncated = true;
									break;
								}
								spanGlyphs++;
							}
							visCol++;
							i++;
						}

						if( i > spanStart )
						{
							const char* segStart = rowText + spanStart;
							const char* segEnd = rowText + i;
							drawList->AddText( activeFont, activeFontSize, ImVec2( penX, textY ), Con_ImGuiColorForIndex( curColor ), segStart, segEnd );
							glyphsDrawn += spanGlyphs;
							if( budgetTruncated || ( i < rowLen && visCol < visColEnd ) )
							{
								penX += activeFont->CalcTextSizeA( activeFontSize, FLT_MAX, 0.0f, segStart, segEnd ).x;
							}
						}

						if( budgetTruncated )
						{
							drawList->AddText( activeFont, activeFontSize, ImVec2( penX, textY ), IM_COL32( 220, 180, 70, 255 ), "..." );
							glyphsDrawn = MAX_LOG_GLYPHS_PER_FRAME;
							break;
						}
					}
				}
			}

			// Reclaim transient high-water-mark clippedChars allocations outside consoleMutex.
			if( clippedChars.NumAllocated() > 65536 && clippedChars.Num() < ( clippedChars.NumAllocated() / 4 ) )
			{
				clippedChars.SetNum( 0 );
				clippedChars.Resize( 65536 );
			}

			if( openRowContextMenu )
			{
				ImGui::OpenPopup( "##ConsoleRowContext" );
			}

			if( ImGui::BeginPopup( "##ConsoleRowContext" ) )
			{
				if( ImGui::MenuItem( "Copy Line" ) )
				{
					char rawBuf[ CON_MAX_SINGLE_LINE + 1 ];
					uint32 rawLen = 0;
					bool foundLine = false;
					{
						idScopedCriticalSection lock( consoleMutex );
						conLogLine_t lineMeta;
						const char* lineText = NULL;
						if( sessionLog.GetLineBySeq( contextMenuLineSeq, lineMeta, lineText ) )
						{
							foundLine = true;
							if( lineMeta.len > 0 && lineText != NULL )
							{
								rawLen = Min( lineMeta.len, CON_MAX_SINGLE_LINE );
								memcpy( rawBuf, lineText, rawLen );
							}
						}
					}
					if( foundLine )
					{
						rawBuf[ rawLen ] = '\0';
						char copyBuf[ CON_MAX_SINGLE_LINE + 1 ];
						Con_StripLineColors( rawBuf, rawLen, copyBuf, ( uint32 )sizeof( copyBuf ) );
						frameCopyLineText = copyBuf;
						frameCopyLineValid = true;
					}
				}
				ImGui::EndPopup();
			}
			const bool childRowMenuOpen = ImGui::IsPopupOpen( "##ConsoleRowContext" );
			rowMenuOpen = childRowMenuOpen;

			if( autoScroll )
			{
				if( lastTotalVisualRows != totalRows || ImGui::GetScrollY() < ImGui::GetScrollMaxY() )
				{
					ImGui::SetScrollHereY( 1.0f );
				}
				pausedAtSeq = currentNextSeq;
				pausedAtWarnHitchCount = viewWarnHitchCount;
			}
			lastTotalVisualRows = totalRows;

			// Render floating Jump-to-Bottom button inside ##ConsoleLogChild right before EndChild()
			if( showJumpBtn )
			{
				const ImVec2 savedCursorPos = childWin->DC.CursorPos;
				const ImVec2 savedCursorMaxPos = childWin->DC.CursorMaxPos;
				ImGui::SetCursorScreenPos( jumpBtnPos );
				ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.44f, 0.40f, 0.20f, 0.94f ) );
				ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 0.62f, 0.56f, 0.29f, 0.98f ) );
				ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 1.0f, 0.97f, 0.85f, 1.0f ) );
				if( ImGui::Button( jumpLabel ) )
				{
					autoScroll = true;
					pendingJumpBottom = true;
					pausedAtSeq = currentNextSeq;
					pausedAtWarnHitchCount = viewWarnHitchCount;
				}
				ImGui::PopStyleColor( 3 );
				childWin->DC.CursorPos = savedCursorPos;
				childWin->DC.CursorMaxPos = savedCursorMaxPos;
			}
		}
		ImGui::EndChild();

		// Transient 4-second save toast on ForegroundDrawList (lifted above Jump-to-Bottom button when shown)
		if( !saveModal.IsOpen() && !toastMsg.IsEmpty() && nowMs < toastExpireMs )
		{
			const float toastPadX = 10.0f;
			const float toastPadY = 5.0f;
			const ImVec2 txtSz = ImGui::CalcTextSize( toastMsg.c_str() );
			const float toastH = txtSz.y + toastPadY * 2.0f;
			const float toastBottomY = showJumpBtn ? ( jumpBtnPos.y - 6.0f ) : ( logChildPos.y + logAvailH - 8.0f );
			const float toastTopY = Max( logChildPos.y + 4.0f, toastBottomY - toastH );
			const ImVec2 toastMin( logChildPos.x + 10.0f, toastTopY );
			const ImVec2 toastMax( Min( logChildPos.x + logAvailW - scrollBarW - 10.0f, toastMin.x + txtSz.x + toastPadX * 2.0f ),
								   toastTopY + toastH );
			ImDrawList* fgDl = ImGui::GetForegroundDrawList();
			const ImU32 bgCol = toastIsError ? IM_COL32( 110, 26, 24, 235 ) : IM_COL32( 36, 46, 30, 235 );
			const ImU32 borderCol = toastIsError ? IM_COL32( 235, 86, 80, 240 ) : IM_COL32( 174, 161, 92, 240 );
			const ImU32 textCol = toastIsError ? IM_COL32( 255, 195, 190, 255 ) : IM_COL32( 235, 240, 210, 255 );
			fgDl->AddRectFilled( toastMin, toastMax, bgCol, 3.0f );
			fgDl->AddRect( toastMin, toastMax, borderCol, 3.0f, 0, 1.0f );
			fgDl->PushClipRect( toastMin, toastMax, true );
			fgDl->AddText( ImGui::GetFont(), ImGui::GetFontSize(), ImVec2( toastMin.x + toastPadX, toastMin.y + toastPadY ), textCol, toastMsg.c_str() );
			fgDl->PopClipRect();
		}

		// ================================================================
		// Command Input Bar (strictly snapshot-driven; zero direct consoleField access)
		// ================================================================
		const float inputAvailW = Max( 80.0f, ImGui::GetContentRegionAvail().x );
		const ImVec2 inputPos = ImGui::GetCursorScreenPos();

		inputParams.inputPosX = inputPos.x;
		inputParams.inputPosY = inputPos.y;
		inputParams.inputAvailW = inputAvailW;
		inputParams.inputBarH = inputBarH;
		inputParams.consoleH = consoleH;
		inputParams.displayW = displayW;
		inputParams.displayH = displayH;
		inputParams.charW = charW;
		inputParams.nowMs = nowMs;
		inputParams.maxPopupRows = idMath::ClampInt( 4, 20, con_completionMaxRows.GetInteger() );
		inputParams.keyCatching = keyCatching;
		inputParams.saveModalOpen = saveModal.IsOpen();
		inputParams.contextMenuOpen = rowMenuOpen;

		Con_DrawImGuiInputBar( drawSnapshot, inputParams, frameIntents, popupAnchorX );
		drewConsoleBody = true;

		// Restore base font scale BEFORE PopFont so PopFont restores baseFont at 1.0f cleanly
		if( logFont != NULL )
		{
			logFont->Scale = prevLogFontScale;
			ImGui::PopFont();
		}

		// ================================================================
		// Signature 2px colorGold Bottom Border + 6px Invisible Resize Handle
		// ================================================================
		ImDrawList* dl = ImGui::GetWindowDrawList();
		ImGui::SetCursorPos( ImVec2( 0.0f, Max( 0.0f, consoleH - 6.0f ) ) );
		ImGui::InvisibleButton( "##ConsoleResizeHandle", ImVec2( displayW, 6.0f ) );
		const bool handleHovered = ImGui::IsItemHovered();
		const bool handleActive = ImGui::IsItemActive();
		if( handleHovered || handleActive )
		{
			ImGui::SetMouseCursor( ImGuiMouseCursor_ResizeNS );
		}
		if( handleActive )
		{
			draggingBorder = true;
			const float newFrac = idMath::ClampFloat( 0.20f, 0.95f, io.MousePos.y / displayH );
			displayFrac = newFrac;
			finalFrac = newFrac;
			fracTime = nowMs;
		}
		else if( draggingBorder )
		{
			draggingBorder = false;
			if( !compactOpen )
			{
				frameHeightFracValue = displayFrac;
				frameHeightFracSave = true;
			}
		}

		const float borderThickness = ( handleHovered || handleActive ) ? 3.0f : 2.0f;
		const ImU32 borderColor = ( handleHovered || handleActive )
								  ? IM_COL32( 230, 209, 115, 255 )
								  : IM_COL32( 173, 161, 92, 255 );
		dl->AddRectFilled( ImVec2( 0.0f, consoleH - borderThickness ), ImVec2( displayW, consoleH ), borderColor );

		// ================================================================
		// Save Log Modal (inside console font & obsidian+gold theme scope)
		// ================================================================
		idStr modalToast;
		bool modalToastErr = false;
		if( saveModal.Draw( sessionLog, consoleMutex, modalToast, modalToastErr ) )
		{
			SetToast( modalToast.c_str(), modalToastErr );
		}
	}
	ImGui::End();

	// ================================================================
	// Completion Popup Overlay (drawn AFTER ##DevConsole inside obsidian+gold style scope
	// so it floats cleanly above BOTH ##DevConsole and ##DevConsoleBackdrop)
	// ================================================================
	if( drewConsoleBody )
	{
		float prevPopupFontScale = 1.0f;
		if( logFont != NULL )
		{
			prevPopupFontScale = logFont->Scale;
			logFont->Scale = logFontScale;
			ImGui::PushFont( logFont );
		}

		Con_DrawImGuiCompletionPopup( drawSnapshot, inputParams, popupAnchorX, lastPopupScrollSerial, frameIntents );

		if( logFont != NULL )
		{
			logFont->Scale = prevPopupFontScale;
			ImGui::PopFont();
		}
	}

	ImGui::PopStyleVar( pushedVars );
	ImGui::PopStyleColor( pushedColors );
	if( baseFont != NULL )
	{
		baseFont->Scale = prevBaseFontScale;
		ImGui::PopFont();
	}

	// Publish context-menu open gate and flush per-frame intents / deferred actions only when needed
	rowContextMenuOpen.store( rowMenuOpen, std::memory_order_relaxed );
	const bool colsChanged = ( frameIntents.inputVisibleCols > 0 &&
							   ( frameInputReset || frameIntents.inputVisibleCols != lastSentInputVisibleCols ) );
	if( frameIntents.clickInputValid || frameIntents.acceptCandidateIdx >= 0 || frameIntents.dismissPopup ||
		colsChanged || frameInputReset || frameOpenSaveModal || frameFontScaleSave || frameHeightFracSave || frameCopyLineValid )
	{
		idScopedCriticalSection lock( consoleMutex );
		if( frameIntents.clickInputValid )
		{
			uiIntents.clickInputValid = true;
			uiIntents.clickInputByte = frameIntents.clickInputByte;
			uiIntents.targetPublishSerial = frameIntents.targetPublishSerial;
			uiIntents.acceptCandidateIdx = -1;
			uiIntents.dismissPopup = false;
		}
		else if( frameIntents.acceptCandidateIdx >= 0 )
		{
			uiIntents.acceptCandidateIdx = frameIntents.acceptCandidateIdx;
			uiIntents.targetPublishSerial = frameIntents.targetPublishSerial;
			uiIntents.clickInputValid = false;
			uiIntents.dismissPopup = false;
		}
		else if( frameIntents.dismissPopup )
		{
			uiIntents.dismissPopup = true;
			uiIntents.targetPublishSerial = frameIntents.targetPublishSerial;
			uiIntents.clickInputValid = false;
			uiIntents.acceptCandidateIdx = -1;
		}

		if( colsChanged )
		{
			uiIntents.inputVisibleCols = frameIntents.inputVisibleCols;
		}

		if( frameInputReset )
		{
			pendingInputReset = true;
		}
		if( frameOpenSaveModal )
		{
			pendingOpenSaveModal = true;
			pendingOpenSaveModalWarnOnly = frameOpenSaveModalWarnOnly;
		}
		if( frameFontScaleSave )
		{
			pendingFontScaleSave = true;
			pendingFontScaleValue = frameFontScaleValue;
		}
		if( frameHeightFracSave )
		{
			pendingHeightFracSave = true;
			pendingHeightFracValue = frameHeightFracValue;
		}
		if( frameCopyLineValid )
		{
			pendingClipboardText = frameCopyLineText;
			pendingClipboardValid = true;
		}
	}
	if( colsChanged )
	{
		lastSentInputVisibleCols = frameIntents.inputVisibleCols;
	}

	const uint64 drawEndUs = Sys_Microseconds();
	lastImGuiDrawUs.store( ( drawEndUs >= drawStartUs ) ? ( drawEndUs - drawStartUs ) : 0, std::memory_order_relaxed );
}

