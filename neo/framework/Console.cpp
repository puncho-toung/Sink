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
#include "ConsoleHistory.h"
#include "ConsoleLog.h"
#include "ConsoleSaveModal.h"
#include "../renderer/ResolutionScale.h"
#include "Common_local.h"
#include "../imgui/BFGimgui.h"
#include "imgui_internal.h"

#include <atomic>
#include <stdio.h>
#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;

#define	CON_TEXTSIZE			0x30000
#define	NUM_CON_TIMES			4
#define CONSOLE_FIRSTREPEAT		200
#define CONSOLE_REPEAT			100

#define	COMMAND_HISTORY			64

struct overlayText_t
{
	idStr			text;
	justify_t		justify;
	int				time;
};

// the console will query the cvar and command systems for
// command completion information

class idConsoleLocal : public idConsole
{
public:
	virtual	void		Init();
	virtual void		Shutdown();
	virtual	bool		ProcessEvent( const sysEvent_t* event, bool forceAccept );
	virtual	bool		Active();
	virtual	void		ClearNotifyLines();
	virtual void		Open();
	virtual	void		Close();
	virtual	void		Print( const char* text );
	virtual	void		Draw( bool forceFullScreen );

	virtual void		PrintOverlay( idOverlayHandle& handle, justify_t justify, const char* text, ... );

	virtual idDebugGraph* 	CreateGraph( int numItems );
	virtual void			DestroyGraph( idDebugGraph* graph );

	virtual void		DrawImGuiStats();

	virtual bool		IsVisible();
	virtual bool		WantsImGuiInput();
	virtual bool		IsModalOpen();
	virtual void		DrawImGuiConsole();
	virtual void		ServiceMainThreadActions();
	virtual uint64		GetLastImGuiDrawMicroSec() const;

	void				Dump( const char* toFile, bool viewOnly = false );
	void				Clear();

private:
	bool				UseImGuiConsole() const;
	size_t				GetMaxHistoryBytes() const;
	void				SetToast( const char* msg, bool isError );
	void				NotifyShellMouseLeave();

	void				Resize();

	void				KeyDownEvent( int key );

	void				Linefeed();

	void				PageUp();
	void				PageDown();
	void				Top();
	void				Bottom();

	void				DrawInput();
	void				DrawNotify();
	void				DrawSolidConsole( float frac );

	void				Scroll();
	void				SetDisplayFraction( float frac );
	void				UpdateDisplayFraction();

	void				DrawTextLeftAlign( float x, float& y, const char* text, ... );
	void				DrawTextRightAlign( float x, float& y, const char* text, ... );

	bool				SampleFPS( int& outFps, float& outCpuUsage, float& outGpuUsage );
	float				DrawFPS( float y );
	float				DrawMemoryUsage( float y );

	void				DrawOverlayText( float& leftY, float& rightY, float& centerY );
	void				DrawDebugGraphs();

	//============================

	// allow these constants to be adjusted for HMD
	int					LOCALSAFE_LEFT;
	int					LOCALSAFE_RIGHT;
	int					LOCALSAFE_TOP;
	int					LOCALSAFE_BOTTOM;
	int					LOCALSAFE_WIDTH;
	int					LOCALSAFE_HEIGHT;
	int					LINE_WIDTH;
	int					TOTAL_LINES;

	bool				keyCatching;

	short				text[CON_TEXTSIZE];
	int					current;		// line where next message will be printed
	int					x;				// offset in current line for next print
	int					display;		// bottom of console displays this line
	int					lastKeyEvent;	// time of last key event for scroll delay
	int					nextKeyEvent;	// keyboard repeat rate

	float				displayFrac;	// approaches finalFrac at con_speed
	float				finalFrac;		// 0.0 to 1.0 lines of console to display
	int					fracTime;		// time of last displayFrac update

	int					vislines;		// in scanlines

	int					times[NUM_CON_TIMES];	// cls.realtime time the line was generated
	// for transparent notify lines
	idVec4				color;

	idEditField			historyEditLines[COMMAND_HISTORY];

	int					nextHistoryLine;// the last line in the history buffer, not masked
	int					historyLine;	// the line being displayed from history buffer
	// will be <= nextHistoryLine

	idEditField			consoleField;

	idList< overlayText_t >	overlayText;
	idList< idDebugGraph*> debugGraphs;

	int					lastVirtualScreenWidth;
	int					lastVirtualScreenHeight;

	static const int	FPS_FRAMES = 6;
	static const int	FPS_FRAMES_HISTORY = 90;
	float				fpsPreviousTimes[FPS_FRAMES];
	float				fpsPreviousCpuUsage[FPS_FRAMES];
	float				fpsPreviousGpuUsage[FPS_FRAMES];
	float				fpsPreviousTimesNormalized[FPS_FRAMES_HISTORY];
	int					fpsIndex;
	int					fpsPrevious;
	int					fpsValuesOffset;

	static idCVar		con_speed;
	static idCVar		con_notifyTime;
	static idCVar		con_noPrint;
	static idCVar		con_heightFrac;
	static idCVar		con_fontScale;
	static idCVar		con_maxHistoryMB;
	static idCVar		con_legacyDraw;

	// Structured session log, wrap cache, save modal, and ImGui console state
	idSysMutex			consoleMutex;
	idConsoleLog		sessionLog;
	idConsoleWrapCache	wrapCache;
	idConsoleSaveModal	saveModal;

	bool				filterWarnHitchOnly;
	bool				wordWrap;
	bool				autoScroll;
	int					pendingPageScroll;
	bool				pendingJumpTop;
	bool				pendingJumpBottom;

	float				mouseX;
	float				mouseY;
	bool				mouseSeen;
	bool				swallowNextGraveChar;
	bool				draggingBorder;
	bool				draggingFontSlider;
	std::atomic<bool>	liveFontScalePending;
	float				liveFontScale;
	bool				compactOpen;
	bool				isShutdown;
	int					lastImGuiContextGen;
	std::atomic<uint64>	lastImGuiDrawUs;

	uint32				lastTotalVisualRows;
	uint64				pausedAtSeq;
	uint64				contextMenuLineSeq;

	// Deferred main-thread actions triggered from DrawImGuiConsole() (guarded by consoleMutex)
	bool				pendingOpenSaveModal;
	bool				pendingOpenSaveModalWarnOnly;
	bool				pendingClipboardValid;
	idStr				pendingClipboardText;
	bool				pendingHeightFracSave;
	float				pendingHeightFracValue;
	bool				pendingFontScaleSave;
	float				pendingFontScaleValue;

	idStr				toastMsg;
	int					toastExpireMs;
	bool				toastIsError;

	struct clippedRowScratch_t
	{
		uint64			lineSeq;
		uint32			textOffset;
		uint16			textLen;
		uint8			flags;
		uint8			startColor;
		uint8			isContinuation;
		ImVec2			screenPos;
	};
	idList<clippedRowScratch_t>	clippedRows;
	idList<char>				clippedChars;
};

static idConsoleLocal localConsole;
idConsole* console = &localConsole;

idCVar idConsoleLocal::con_speed( "con_speed", "3", CVAR_SYSTEM, "speed at which the console moves up and down" );
idCVar idConsoleLocal::con_notifyTime( "con_notifyTime", "3", CVAR_SYSTEM, "time messages are displayed onscreen when console is pulled up" );
#ifdef DEBUG
	idCVar idConsoleLocal::con_noPrint( "con_noPrint", "0", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "print on the console but not onscreen when console is pulled up" );
#else
	idCVar idConsoleLocal::con_noPrint( "con_noPrint", "1", CVAR_BOOL | CVAR_SYSTEM | CVAR_NOCHEAT, "print on the console but not onscreen when console is pulled up" );
#endif
idCVar idConsoleLocal::con_heightFrac( "con_heightFrac", "0.75", CVAR_SYSTEM | CVAR_FLOAT | CVAR_ARCHIVE, "default height fraction of the dev console (0.20 - 0.95)" );
idCVar idConsoleLocal::con_fontScale( "con_fontScale", "1.0", CVAR_SYSTEM | CVAR_FLOAT | CVAR_ARCHIVE, "font scale multiplier for the dev console (0.75 - 2.0)" );
idCVar idConsoleLocal::con_maxHistoryMB( "con_maxHistoryMB", "64", CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE, "maximum session log history retained in MB (4 - 512)" );
idCVar idConsoleLocal::con_legacyDraw( "con_legacyDraw", "0", CVAR_SYSTEM | CVAR_BOOL, "use legacy virtual-screen console renderer" );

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
==================
idConsoleLocal::DrawMemoryUsage
==================
*/
float idConsoleLocal::DrawMemoryUsage( float y )
{
	return y;
}

//=========================================================================

/*
==============
Con_Clear_f
==============
*/
static void Con_Clear_f( const idCmdArgs& args )
{
	localConsole.Clear();
}

/*
==============
Con_Dump_f
==============
*/
static void Con_Dump_f( const idCmdArgs& args )
{
	bool viewOnly = false;
	idStr prefix = "condump";

	int argIdx = 1;
	if( args.Argc() > argIdx && idStr::Icmp( args.Argv( argIdx ), "-view" ) == 0 )
	{
		viewOnly = true;
		argIdx++;
	}

	if( args.Argc() > argIdx + 1 )
	{
		common->Printf( "usage: conDump [-view] [tag]\n" );
		return;
	}

	if( args.Argc() == argIdx + 1 && args.Argv( argIdx )[ 0 ] != '\0' )
	{
		prefix = args.Argv( argIdx );
		prefix.StripFileExtension();
	}

	const idStr fileName = FS_BuildDebugFilePath( "console", prefix.c_str(), "txt", true, "fs_savepath" );
	localConsole.Dump( fileName.c_str(), viewOnly );
}

/*
==============
idConsoleLocal::UseImGuiConsole
==============
*/
bool idConsoleLocal::UseImGuiConsole() const
{
	return !con_legacyDraw.GetBool() && ImGuiHook::IsInitialized();
}

/*
==============
idConsoleLocal::GetMaxHistoryBytes
==============
*/
size_t idConsoleLocal::GetMaxHistoryBytes() const
{
	const int mb = idMath::ClampInt( 4, 512, con_maxHistoryMB.GetInteger() );
	return ( size_t )mb * 1024ULL * 1024ULL;
}

/*
==============
idConsoleLocal::SetToast
==============
*/
void idConsoleLocal::SetToast( const char* msg, bool isError )
{
	toastMsg = ( msg != NULL ) ? msg : "";
	toastIsError = isError;
	toastExpireMs = Sys_Milliseconds() + 4000;
}

/*
==============
idConsoleLocal::NotifyShellMouseLeave
==============
*/
void idConsoleLocal::NotifyShellMouseLeave()
{
	if( game != NULL && ( game->Shell_IsActive() || game->IsPDAOpen() ) )
	{
		sysEvent_t leaveEv = {};
		leaveEv.evType = SE_MOUSE_LEAVE;
		commonLocal.MenuEvent( &leaveEv );
	}
}

/*
==============
idConsoleLocal::GetLastImGuiDrawMicroSec
==============
*/
uint64 idConsoleLocal::GetLastImGuiDrawMicroSec() const
{
	return lastImGuiDrawUs.load( std::memory_order_relaxed );
}

/*
==============
idConsoleLocal::ServiceMainThreadActions
==============
*/
void idConsoleLocal::ServiceMainThreadActions()
{
	// Clear per-frame draw timer at main-thread frame start so closed frames report 0.
	lastImGuiDrawUs.store( 0, std::memory_order_relaxed );

	if( !UseImGuiConsole() )
	{
		if( saveModal.IsOpen() )
		{
			saveModal.Close();
		}
		if( LINE_WIDTH > 0 )
		{
			consoleField.SetWidthInChars( LINE_WIDTH );
		}
		pendingPageScroll = 0;
	}

	bool doOpenModal = false;
	bool doOpenModalWarnOnly = false;
	bool doClipboard = false;
	idStr clipText;
	bool doSaveHeight = false;
	float heightVal = 0.75f;
	bool doSaveFontScale = false;
	float fontScaleVal = 1.0f;

	{
		idScopedCriticalSection lock( consoleMutex );
		if( pendingOpenSaveModal )
		{
			doOpenModal = true;
			doOpenModalWarnOnly = pendingOpenSaveModalWarnOnly;
			pendingOpenSaveModal = false;
			pendingOpenSaveModalWarnOnly = false;
		}
		if( pendingClipboardValid )
		{
			doClipboard = true;
			clipText = pendingClipboardText;
			pendingClipboardText.Clear();
			pendingClipboardValid = false;
		}
		if( pendingHeightFracSave )
		{
			doSaveHeight = true;
			heightVal = pendingHeightFracValue;
			pendingHeightFracSave = false;
		}
		if( pendingFontScaleSave )
		{
			doSaveFontScale = true;
			fontScaleVal = pendingFontScaleValue;
			pendingFontScaleSave = false;
		}
	}

	if( doClipboard )
	{
		Sys_SetClipboardData( clipText.c_str() );
	}
	if( doSaveHeight )
	{
		con_heightFrac.SetFloat( heightVal );
	}
	if( doSaveFontScale )
	{
		con_fontScale.SetFloat( fontScaleVal );
		liveFontScalePending.store( false, std::memory_order_relaxed );
	}
	if( doOpenModal && keyCatching && UseImGuiConsole() )
	{
		swallowNextGraveChar = false;
		saveModal.Open( doOpenModalWarnOnly );
	}
}

/*
==============
idConsoleLocal::Init
==============
*/
void idConsoleLocal::Init()
{
	int		i;

	keyCatching = false;

	LOCALSAFE_LEFT		= 0;
	LOCALSAFE_RIGHT		= SCREEN_WIDTH - LOCALSAFE_LEFT;
	LOCALSAFE_TOP		= 24;
	LOCALSAFE_BOTTOM	= SCREEN_HEIGHT - LOCALSAFE_TOP;
	LOCALSAFE_WIDTH		= LOCALSAFE_RIGHT - LOCALSAFE_LEFT;
	LOCALSAFE_HEIGHT	= LOCALSAFE_BOTTOM - LOCALSAFE_TOP;

	LINE_WIDTH = ( ( LOCALSAFE_WIDTH / SMALLCHAR_WIDTH ) - 2 );
	TOTAL_LINES = ( CON_TEXTSIZE / LINE_WIDTH );

	lastKeyEvent = -1;
	nextKeyEvent = CONSOLE_FIRSTREPEAT;

	filterWarnHitchOnly = false;
	wordWrap = true;
	autoScroll = true;
	pendingPageScroll = 0;
	pendingJumpTop = false;
	pendingJumpBottom = false;
	mouseX = 0.0f;
	mouseY = 0.0f;
	mouseSeen = false;
	swallowNextGraveChar = false;
	draggingBorder = false;
	draggingFontSlider = false;
	liveFontScalePending.store( false, std::memory_order_relaxed );
	liveFontScale = 1.0f;
	compactOpen = false;
	isShutdown = false;
	lastImGuiContextGen = -1;
	lastImGuiDrawUs.store( 0, std::memory_order_relaxed );
	lastTotalVisualRows = 0;
	pausedAtSeq = 0;
	contextMenuLineSeq = 0;
	pendingOpenSaveModal = false;
	pendingOpenSaveModalWarnOnly = false;
	pendingClipboardValid = false;
	pendingClipboardText.Clear();
	pendingHeightFracSave = false;
	pendingHeightFracValue = 0.75f;
	pendingFontScaleSave = false;
	pendingFontScaleValue = 1.0f;
	toastMsg.Clear();
	toastExpireMs = 0;
	toastIsError = false;

	memset( fpsPreviousTimes, 0, sizeof( fpsPreviousTimes ) );
	memset( fpsPreviousCpuUsage, 0, sizeof( fpsPreviousCpuUsage ) );
	memset( fpsPreviousGpuUsage, 0, sizeof( fpsPreviousGpuUsage ) );
	memset( fpsPreviousTimesNormalized, 0, sizeof( fpsPreviousTimesNormalized ) );
	fpsIndex = 0;
	fpsPrevious = 0;
	fpsValuesOffset = 0;

	consoleField.Clear();
	consoleField.SetWidthInChars( LINE_WIDTH );

	for( i = 0 ; i < COMMAND_HISTORY ; i++ )
	{
		historyEditLines[i].Clear();
		historyEditLines[i].SetWidthInChars( LINE_WIDTH );
	}

	cmdSystem->AddCommand( "clear", Con_Clear_f, CMD_FL_SYSTEM, "clears the console" );
	cmdSystem->AddCommand( "conDump", Con_Dump_f, CMD_FL_SYSTEM, "dumps the console text to a file" );
}

/*
==============
idConsoleLocal::Shutdown
==============
*/
void idConsoleLocal::Shutdown()
{
	if( cmdSystem != NULL )
	{
		cmdSystem->RemoveCommand( "clear" );
		cmdSystem->RemoveCommand( "conDump" );
	}

	debugGraphs.DeleteContents( true );

	saveModal.Shutdown();
	{
		idScopedCriticalSection lock( consoleMutex );
		isShutdown = true;
		pendingOpenSaveModal = false;
		pendingOpenSaveModalWarnOnly = false;
		pendingClipboardValid = false;
		pendingClipboardText.Clear();
		pendingHeightFracSave = false;
		pendingFontScaleSave = false;
		draggingFontSlider = false;
		liveFontScalePending.store( false, std::memory_order_relaxed );
		wrapCache.Shutdown();
		sessionLog.Shutdown();
	}
	clippedRows.Clear();
	clippedChars.Clear();
	toastMsg.Clear();
}

/*
================
idConsoleLocal::Active
================
*/
bool	idConsoleLocal::Active()
{
	return keyCatching;
}

/*
================
idConsoleLocal::IsVisible
================
*/
bool	idConsoleLocal::IsVisible()
{
	return UseImGuiConsole() && ( keyCatching || displayFrac > 0.0f || finalFrac > 0.0f );
}

/*
================
idConsoleLocal::WantsImGuiInput
================
*/
bool	idConsoleLocal::WantsImGuiInput()
{
	return UseImGuiConsole() && keyCatching;
}

/*
================
idConsoleLocal::IsModalOpen
================
*/
bool	idConsoleLocal::IsModalOpen()
{
	return saveModal.IsOpen();
}

/*
================
idConsoleLocal::ClearNotifyLines
================
*/
void	idConsoleLocal::ClearNotifyLines()
{
	int		i;

	for( i = 0 ; i < NUM_CON_TIMES ; i++ )
	{
		times[i] = 0;
	}
}

/*
================
idConsoleLocal::Open
================
*/
void	idConsoleLocal::Open()
{
	if( keyCatching )
	{
		return;    // already open
	}

	consoleField.ClearAutoComplete();
	consoleField.Clear();
	keyCatching = true;
	compactOpen = false;
	draggingBorder = false;
	mouseSeen = false;
	SetDisplayFraction( idMath::ClampFloat( 0.20f, 0.95f, con_heightFrac.GetFloat() ) );
	if( UseImGuiConsole() )
	{
		ImGuiHook::ResetInputLatches();
		ImGuiHook::ForgetMouse();
		NotifyShellMouseLeave();
	}
}

/*
================
idConsoleLocal::Close
================
*/
void	idConsoleLocal::Close()
{
	const bool wasImGui = keyCatching && UseImGuiConsole();
	saveModal.Close();
	keyCatching = false;
	swallowNextGraveChar = false;
	draggingBorder = false;
	draggingFontSlider = false;
	liveFontScalePending.store( false, std::memory_order_relaxed );
	liveFontScale = 1.0f;
	compactOpen = false;
	{
		idScopedCriticalSection lock( consoleMutex );
		pendingOpenSaveModal = false;
		pendingOpenSaveModalWarnOnly = false;
	}
	SetDisplayFraction( 0 );
	displayFrac = 0;	// don't scroll to that point, go immediately
	ClearNotifyLines();
	if( wasImGui && ImGuiHook::IsInitialized() )
	{
		ImGui::ClearActiveID();
		if( GImGui != NULL && GImGui->OpenPopupStack.Size > 0 )
		{
			ImGui::ClosePopupToLevel( 0, false );
		}
		ImGuiHook::ResetInputLatches();
	}
}

/*
================
idConsoleLocal::Clear
================
*/
void idConsoleLocal::Clear()
{
	{
		idScopedCriticalSection lock( consoleMutex );
		for( int i = 0 ; i < CON_TEXTSIZE ; i++ )
		{
			text[i] = ( idStr::ColorIndex( C_COLOR_WHITE ) << 8 ) | ' ';
		}
		Bottom();		// go to end
		sessionLog.ClearView();
	}
	autoScroll = true;
	pendingJumpBottom = true;
}

/*
================
idConsoleLocal::Dump

Save the console log out to a file (unwrapped, color-stripped).
Defaults to the full retained session log; pass viewOnly=true (-view) for post-clear lines only.
================
*/
void idConsoleLocal::Dump( const char* fileName, bool viewOnly )
{
	char* exportBuf = NULL;
	size_t exportLen = 0;
	uint64 exportLines = 0;
	bool snapshotOk = false;

#if defined( _WIN32 )
	const bool useCRLF = true;
#else
	const bool useCRLF = false;
#endif

	{
		idScopedCriticalSection lock( consoleMutex );
		snapshotOk = sessionLog.BuildStrippedExportBuffer( false, useCRLF, exportBuf, exportLen, exportLines, viewOnly );
	}

	if( !snapshotOk || exportBuf == NULL )
	{
		common->Warning( "couldn't snapshot console log for %s", fileName );
		return;
	}

	idFile* f = fileSystem->OpenFileWrite( fileName, "fs_savepath" );
	if( !f )
	{
		Mem_Free( exportBuf );
		common->Warning( "couldn't open %s", fileName );
		return;
	}
	FS_WriteDebugFileHeader( f, "// " );
	f->Printf( "\n" );
	size_t writtenOffset = 0;
	while( writtenOffset < exportLen )
	{
		const size_t rem = exportLen - writtenOffset;
		const int chunk = ( rem > ( 64 * 1024 ) ) ? ( 64 * 1024 ) : ( int )rem;
		if( f->Write( exportBuf + writtenOffset, chunk ) != chunk )
		{
			break;
		}
		writtenOffset += ( size_t )chunk;
	}

	Mem_Free( exportBuf );
	fileSystem->CloseFile( f );
	if( writtenOffset != exportLen )
	{
		common->Warning( "short write while dumping console text to %s (%llu/%llu bytes)",
						 fileName, ( unsigned long long )writtenOffset, ( unsigned long long )exportLen );
		return;
	}
	common->Printf( "Dumped %llu console lines to %s.\n", ( unsigned long long )exportLines, fileName );
}

/*
==============
idConsoleLocal::Resize
==============
*/
void idConsoleLocal::Resize()
{
	if( renderSystem->GetVirtualWidth() == lastVirtualScreenWidth && renderSystem->GetVirtualHeight() == lastVirtualScreenHeight )
	{
		return;
	}

	lastVirtualScreenWidth = renderSystem->GetVirtualWidth();
	lastVirtualScreenHeight = renderSystem->GetVirtualHeight();
	LOCALSAFE_RIGHT		= renderSystem->GetVirtualWidth() - LOCALSAFE_LEFT;
	LOCALSAFE_BOTTOM	= renderSystem->GetVirtualHeight() - LOCALSAFE_TOP;
	LOCALSAFE_WIDTH		= LOCALSAFE_RIGHT - LOCALSAFE_LEFT;
	LOCALSAFE_HEIGHT	= LOCALSAFE_BOTTOM - LOCALSAFE_TOP;

#if 0
	LINE_WIDTH = ( ( LOCALSAFE_WIDTH / SMALLCHAR_WIDTH ) - 2 );

	consoleField.Clear();
	consoleField.SetWidthInChars( LINE_WIDTH );

	for( int i = 0 ; i < COMMAND_HISTORY ; i++ )
	{
		historyEditLines[i].Clear();
		historyEditLines[i].SetWidthInChars( LINE_WIDTH );
	}
#endif
}

/*
================
idConsoleLocal::PageUp
================
*/
void idConsoleLocal::PageUp()
{
	display -= 2;
	if( current - display >= TOTAL_LINES )
	{
		display = current - TOTAL_LINES + 1;
	}
}

/*
================
idConsoleLocal::PageDown
================
*/
void idConsoleLocal::PageDown()
{
	display += 2;
	if( display > current )
	{
		display = current;
	}
}

/*
================
idConsoleLocal::Top
================
*/
void idConsoleLocal::Top()
{
	display = 0;
}

/*
================
idConsoleLocal::Bottom
================
*/
void idConsoleLocal::Bottom()
{
	display = current;
}


/*
=============================================================================

CONSOLE LINE EDITING

==============================================================================
*/

/*
====================
KeyDownEvent

Handles history and console scrollback
====================
*/
void idConsoleLocal::KeyDownEvent( int key )
{

	// Execute F key bindings
	if( key >= K_F1 && key <= K_F12 )
	{
		idKeyInput::ExecKeyBinding( key );
		return;
	}

	// ctrl-L clears screen
	if( key == K_L && ( idKeyInput::IsDown( K_LCTRL ) || idKeyInput::IsDown( K_RCTRL ) ) )
	{
		Clear();
		return;
	}

	// enter finishes the line
	if( key == K_ENTER || key == K_KP_ENTER )
	{

		common->Printf( "]%s\n", consoleField.GetBuffer() );

		cmdSystem->BufferCommandText( CMD_EXEC_APPEND, consoleField.GetBuffer() );	// valid command
		cmdSystem->BufferCommandText( CMD_EXEC_APPEND, "\n" );

		// copy line to history buffer

		if( consoleField.GetBuffer()[ 0 ] != '\n' && consoleField.GetBuffer()[ 0 ] != '\0' )
		{
			consoleHistory.AddToHistory( consoleField.GetBuffer() );
		}

		consoleField.Clear();
		if( !UseImGuiConsole() )
		{
			consoleField.SetWidthInChars( LINE_WIDTH );
		}
		autoScroll = true;
		pendingJumpBottom = true;

		const bool captureToImage = false;
		common->UpdateScreen( captureToImage );// force an update, because the command
		// may take some time
		return;
	}

	// command completion

	if( key == K_TAB )
	{
		consoleField.AutoComplete();
		return;
	}

	// command history (ctrl-p ctrl-n for unix style)

	if( ( key == K_UPARROW ) ||
			( key == K_P && ( idKeyInput::IsDown( K_LCTRL ) || idKeyInput::IsDown( K_RCTRL ) ) ) )
	{
		idStr hist = consoleHistory.RetrieveFromHistory( true );
		if( !hist.IsEmpty() )
		{
			consoleField.SetBuffer( hist );
		}
		return;
	}

	if( ( key == K_DOWNARROW ) ||
			( key == K_N && ( idKeyInput::IsDown( K_LCTRL ) || idKeyInput::IsDown( K_RCTRL ) ) ) )
	{
		idStr hist = consoleHistory.RetrieveFromHistory( false );
		if( !hist.IsEmpty() )
		{
			consoleField.SetBuffer( hist );
		}
		else // DG: if no more lines are in the history, show a blank line again
		{
			consoleField.Clear();
		} // DG end

		return;
	}

	// console scrolling
	if( key == K_PGUP )
	{
		PageUp();
		pendingPageScroll -= 1;
		autoScroll = false;
		lastKeyEvent = eventLoop->Milliseconds();
		nextKeyEvent = CONSOLE_FIRSTREPEAT;
		return;
	}

	if( key == K_PGDN )
	{
		PageDown();
		pendingPageScroll += 1;
		lastKeyEvent = eventLoop->Milliseconds();
		nextKeyEvent = CONSOLE_FIRSTREPEAT;
		return;
	}

	if( key == K_MWHEELUP )
	{
		PageUp();
		return;
	}

	if( key == K_MWHEELDOWN )
	{
		PageDown();
		return;
	}

	// ctrl-home = top of console
	if( key == K_HOME && ( idKeyInput::IsDown( K_LCTRL ) || idKeyInput::IsDown( K_RCTRL ) ) )
	{
		Top();
		pendingJumpTop = true;
		pendingJumpBottom = false;
		autoScroll = false;
		return;
	}

	// ctrl-end = bottom of console
	if( key == K_END && ( idKeyInput::IsDown( K_LCTRL ) || idKeyInput::IsDown( K_RCTRL ) ) )
	{
		Bottom();
		pendingJumpBottom = true;
		pendingJumpTop = false;
		autoScroll = true;
		return;
	}

	// pass to the normal editline routine
	consoleField.KeyDownEvent( key );
}

/*
==============
Scroll
deals with scrolling text because we don't have key repeat
==============
*/
void idConsoleLocal::Scroll()
{
	if( saveModal.IsOpen() )
	{
		return;
	}
	const int now = eventLoop->Milliseconds();
	if( UseImGuiConsole() )
	{
		if( lastKeyEvent == -1 || ( lastKeyEvent + nextKeyEvent ) > now )
		{
			return;
		}
		if( idKeyInput::IsDown( K_PGUP ) )
		{
			PageUp();
			pendingPageScroll -= 1;
			autoScroll = false;
			lastKeyEvent = now;
			nextKeyEvent = CONSOLE_REPEAT;
			return;
		}
		if( idKeyInput::IsDown( K_PGDN ) )
		{
			PageDown();
			pendingPageScroll += 1;
			lastKeyEvent = now;
			nextKeyEvent = CONSOLE_REPEAT;
			return;
		}
	}
	else
	{
		if( lastKeyEvent == -1 || ( lastKeyEvent + 200 ) > now )
		{
			return;
		}
		if( idKeyInput::IsDown( K_PGUP ) )
		{
			PageUp();
			nextKeyEvent = CONSOLE_REPEAT;
			return;
		}
		if( idKeyInput::IsDown( K_PGDN ) )
		{
			PageDown();
			nextKeyEvent = CONSOLE_REPEAT;
			return;
		}
	}
}

/*
==============
SetDisplayFraction

Causes the console to start opening the desired amount.
==============
*/
void idConsoleLocal::SetDisplayFraction( float frac )
{
	finalFrac = frac;
	fracTime = Sys_Milliseconds();
}

/*
==============
UpdateDisplayFraction

Scrolls the console up or down based on conspeed
==============
*/
void idConsoleLocal::UpdateDisplayFraction()
{
	if( con_speed.GetFloat() <= 0.1f )
	{
		fracTime = Sys_Milliseconds();
		displayFrac = finalFrac;
		return;
	}

	// scroll towards the destination height
	if( finalFrac < displayFrac )
	{
		displayFrac -= con_speed.GetFloat() * ( Sys_Milliseconds() - fracTime ) * 0.001f;
		if( finalFrac > displayFrac )
		{
			displayFrac = finalFrac;
		}
		fracTime = Sys_Milliseconds();
	}
	else if( finalFrac > displayFrac )
	{
		displayFrac += con_speed.GetFloat() * ( Sys_Milliseconds() - fracTime ) * 0.001f;
		if( finalFrac < displayFrac )
		{
			displayFrac = finalFrac;
		}
		fracTime = Sys_Milliseconds();
	}
}

/*
==============
ProcessEvent
==============
*/
bool	idConsoleLocal::ProcessEvent( const sysEvent_t* event, bool forceAccept )
{
	const bool consoleKey = event->evType == SE_KEY && event->evValue == K_GRAVE && com_allowConsole.GetBool();

	// Swallow the trailing SE_CHAR '`'/'~' paired with a console toggle key press
	if( swallowNextGraveChar && event->evType == SE_CHAR && ( event->evValue == '`' || event->evValue == '~' ) )
	{
		swallowNextGraveChar = false;
		return true;
	}

	// we always catch the console key event unless the save modal is open for path/filename typing
	if( !forceAccept && consoleKey && !saveModal.IsOpen() )
	{
		// ignore up events and clear any paired grave-char latch
		if( event->evValue2 == 0 )
		{
			swallowNextGraveChar = false;
			return true;
		}

		swallowNextGraveChar = true;
		consoleField.ClearAutoComplete();

		// a down event will toggle the destination lines
		if( keyCatching )
		{
			Close();
			Sys_GrabMouseCursor( true );
		}
		else
		{
			consoleField.Clear();
			keyCatching = true;
			draggingBorder = false;
			mouseSeen = false;
			if( idKeyInput::IsDown( K_LSHIFT ) || idKeyInput::IsDown( K_RSHIFT ) )
			{
				// if the shift key is down, don't open the console as much
				compactOpen = true;
				SetDisplayFraction( 0.2f );
			}
			else
			{
				compactOpen = false;
				SetDisplayFraction( idMath::ClampFloat( 0.20f, 0.95f, con_heightFrac.GetFloat() ) );
			}
			if( UseImGuiConsole() )
			{
				ImGuiHook::ResetInputLatches();
				ImGuiHook::ForgetMouse();
				NotifyShellMouseLeave();
			}
		}
		return true;
	}

	// if we aren't key catching, dump all the other events
	if( !forceAccept && !keyCatching )
	{
		return false;
	}

	// Route mouse movement & leave events to ImGui while ImGui console is active
	if( UseImGuiConsole() )
	{
		if( event->evType == SE_MOUSE_ABSOLUTE )
		{
			mouseX = ( float )event->evValue;
			mouseY = ( float )event->evValue2;
			mouseSeen = true;
			ImGuiHook::InjectSysEvent( event );
			return true;
		}
		if( event->evType == SE_MOUSE )
		{
			// Win32 fullscreen relative-mouse fallback
			const float maxW = Max( 1.0f, ( float )renderSystem->GetWidth() - 1.0f );
			const float maxH = Max( 1.0f, ( float )renderSystem->GetHeight() - 1.0f );
			if( !mouseSeen )
			{
				mouseX = maxW * 0.5f;
				mouseY = maxH * 0.25f;
				mouseSeen = true;
			}
			mouseX = idMath::ClampFloat( 0.0f, maxW, mouseX + ( float )event->evValue );
			mouseY = idMath::ClampFloat( 0.0f, maxH, mouseY + ( float )event->evValue2 );
			sysEvent_t absEv = *event;
			absEv.evType = SE_MOUSE_ABSOLUTE;
			absEv.evValue = idMath::Ftoi( mouseX );
			absEv.evValue2 = idMath::Ftoi( mouseY );
			ImGuiHook::InjectSysEvent( &absEv );
			return true;
		}
		if( event->evType == SE_MOUSE_LEAVE )
		{
			mouseSeen = false;
			ImGuiHook::InjectSysEvent( event );
			return true;
		}
	}

	// When the Save Log modal is open, route all keyboard/char/mouse-button/wheel input to it
	if( saveModal.IsOpen() )
	{
		if( event->evType == SE_KEY && event->evValue == K_ESCAPE )
		{
			if( event->evValue2 != 0 )
			{
				saveModal.HandleEscape();
			}
			return true;
		}
		if( event->evType == SE_KEY && ( event->evValue == K_MWHEELUP || event->evValue == K_MWHEELDOWN ) )
		{
			if( event->evValue2 != 0 )
			{
				ImGuiHook::InjectMouseWheel( ( event->evValue == K_MWHEELUP ) ? 1 : -1 );
			}
			return true;
		}
		if( event->evType == SE_KEY || event->evType == SE_CHAR )
		{
			ImGuiHook::InjectSysEvent( event );
			return true;
		}
		return false;
	}

	// handle key and character events
	if( event->evType == SE_CHAR )
	{
		// never send the console key as a character
		if( event->evValue != '`' && event->evValue != '~' )
		{
			consoleField.CharEvent( event->evValue );
		}
		return true;
	}

	if( event->evType == SE_KEY )
	{
		if( event->evValue >= K_MOUSE1 && event->evValue <= K_MOUSE5 )
		{
			if( UseImGuiConsole() )
			{
				ImGuiHook::InjectSysEvent( event );
			}
			return true;
		}

		if( event->evValue == K_MWHEELUP || event->evValue == K_MWHEELDOWN )
		{
			if( event->evValue2 == 0 )
			{
				return true;
			}
			if( UseImGuiConsole() )
			{
				ImGuiHook::InjectMouseWheel( ( event->evValue == K_MWHEELUP ) ? 1 : -1 );
			}
			else
			{
				KeyDownEvent( event->evValue );
			}
			return true;
		}

		// ignore up key events
		if( event->evValue2 == 0 )
		{
			return true;
		}

		KeyDownEvent( event->evValue );
		return true;
	}

	// we don't handle things like joystick and network packets
	return false;
}

/*
==============================================================================

PRINTING

==============================================================================
*/

/*
===============
Linefeed
===============
*/
void idConsoleLocal::Linefeed()
{
	int		i;

	// mark time for transparent overlay
	if( current >= 0 )
	{
		times[current % NUM_CON_TIMES] = Sys_Milliseconds();
	}

	x = 0;
	if( display == current )
	{
		display++;
	}
	current++;
	for( i = 0; i < LINE_WIDTH; i++ )
	{
		int offset = ( ( unsigned int )current % TOTAL_LINES ) * LINE_WIDTH + i;
		text[offset] = ( idStr::ColorIndex( C_COLOR_WHITE ) << 8 ) | ' ';
	}
}


/*
================
Print

Handles cursor positioning, line wrapping, etc
================
*/
void idConsoleLocal::Print( const char* txt )
{
	int		y;
	int		c, l;
	int		color;

	if( txt == NULL || txt[ 0 ] == '\0' )
	{
		return;
	}

	const size_t maxBytes = GetMaxHistoryBytes();
	idScopedCriticalSection lock( consoleMutex );

	if( !isShutdown && ( common == NULL || !common->IsRenderBridge() ) )
	{
		sessionLog.AppendText( txt, maxBytes );
	}

	if( TOTAL_LINES == 0 )
	{
		// not yet initialized for legacy notify/text ring
		return;
	}

	color = idStr::ColorIndex( C_COLOR_WHITE );

	while( ( c = *( const unsigned char* )txt ) != 0 )
	{
		if( idStr::IsColor( txt ) )
		{
			if( *( txt + 1 ) == C_COLOR_DEFAULT )
			{
				color = idStr::ColorIndex( C_COLOR_WHITE );
			}
			else
			{
				color = idStr::ColorIndex( *( txt + 1 ) );
			}
			txt += 2;
			continue;
		}

		y = current % TOTAL_LINES;

		// if we are about to print a new word, check to see
		// if we should wrap to the new line
		if( c > ' ' && ( x == 0 || text[y * LINE_WIDTH + x - 1] <= ' ' ) )
		{
			// count word length
			for( l = 0 ; l < LINE_WIDTH ; l++ )
			{
				if( txt[l] <= ' ' )
				{
					break;
				}
			}

			// word wrap
			if( l != LINE_WIDTH && ( x + l >= LINE_WIDTH ) )
			{
				Linefeed();
			}
		}

		txt++;

		switch( c )
		{
			case '\n':
				Linefeed();
				break;
			case '\t':
				do
				{
					text[y * LINE_WIDTH + x] = ( color << 8 ) | ' ';
					x++;
					if( x >= LINE_WIDTH )
					{
						Linefeed();
						x = 0;
					}
				}
				while( x & 3 );
				break;
			case '\r':
				x = 0;
				break;
			default:	// display character and advance
				text[y * LINE_WIDTH + x] = ( color << 8 ) | c;
				x++;
				if( x >= LINE_WIDTH )
				{
					Linefeed();
					x = 0;
				}
				break;
		}
	}


	// mark time for transparent overlay
	if( current >= 0 )
	{
		times[current % NUM_CON_TIMES] = Sys_Milliseconds();
	}
}


/*
==============================================================================

DRAWING

==============================================================================
*/


/*
================
DrawInput

Draw the editline after a ] prompt
================
*/
void idConsoleLocal::DrawInput()
{
	int y, autoCompleteLength;

	y = vislines - ( SMALLCHAR_HEIGHT * 2 );

	if( consoleField.GetAutoCompleteLength() != 0 )
	{
		autoCompleteLength = strlen( consoleField.GetBuffer() ) - consoleField.GetAutoCompleteLength();

		if( autoCompleteLength > 0 )
		{
			renderSystem->DrawFilled( idVec4( 0.8f, 0.2f, 0.2f, 0.45f ),
									  LOCALSAFE_LEFT + 2 * SMALLCHAR_WIDTH + consoleField.GetAutoCompleteLength() * SMALLCHAR_WIDTH,
									  y + 2, autoCompleteLength * SMALLCHAR_WIDTH, SMALLCHAR_HEIGHT - 2 );
		}
	}

	renderSystem->SetColor( idStr::ColorForIndex( C_COLOR_WHITE ) );

	renderSystem->DrawSmallChar( LOCALSAFE_LEFT + 1 * SMALLCHAR_WIDTH, y, ']' );

	consoleField.Draw( LOCALSAFE_LEFT + 2 * SMALLCHAR_WIDTH, y, renderSystem->GetVirtualWidth() - 3 * SMALLCHAR_WIDTH, true );
}


/*
================
DrawNotify

Draws the last few lines of output transparently over the game top
================
*/
void idConsoleLocal::DrawNotify()
{
	int		x, v;
	int		i;
	int		currentColor;

	if( con_noPrint.GetBool() || TOTAL_LINES <= 0 || LINE_WIDTH <= 0 )
	{
		return;
	}

	const int maxCopyWidth = Min( LINE_WIDTH, 256 );
	short notifyRows[ NUM_CON_TIMES ][ 256 ];
	int notifyCount = 0;
	const int nowMs = Sys_Milliseconds();
	const int maxAgeMs = idMath::Ftoi( con_notifyTime.GetFloat() * 1000.0f );

	{
		idScopedCriticalSection lock( consoleMutex );
		for( i = current - NUM_CON_TIMES + 1; i <= current; i++ )
		{
			if( i < 0 )
			{
				continue;
			}
			const int lineTime = times[ i % NUM_CON_TIMES ];
			if( lineTime == 0 )
			{
				continue;
			}
			if( ( nowMs - lineTime ) > maxAgeMs )
			{
				continue;
			}
			const short* text_p = text + ( i % TOTAL_LINES ) * LINE_WIDTH;
			memcpy( notifyRows[ notifyCount ], text_p, ( size_t )maxCopyWidth * sizeof( short ) );
			notifyCount++;
			if( notifyCount >= NUM_CON_TIMES )
			{
				break;
			}
		}
	}

	if( notifyCount == 0 )
	{
		return;
	}

	currentColor = idStr::ColorIndex( C_COLOR_WHITE );
	renderSystem->SetColor( idStr::ColorForIndex( currentColor ) );

	v = 0;
	for( i = 0; i < notifyCount; i++ )
	{
		const short* text_p = notifyRows[ i ];
		for( x = 0; x < maxCopyWidth; x++ )
		{
			if( ( text_p[ x ] & 0xff ) == ' ' )
			{
				continue;
			}
			if( idStr::ColorIndex( text_p[ x ] >> 8 ) != currentColor )
			{
				currentColor = idStr::ColorIndex( text_p[ x ] >> 8 );
				renderSystem->SetColor( idStr::ColorForIndex( currentColor ) );
			}
			renderSystem->DrawSmallChar( LOCALSAFE_LEFT + ( x + 1 ) * SMALLCHAR_WIDTH, v, text_p[ x ] & 0xff );
		}

		v += SMALLCHAR_HEIGHT;
	}

	renderSystem->SetColor( colorWhite );
}

/*
================
DrawSolidConsole

Draws the console with the solid background
================
*/
void idConsoleLocal::DrawSolidConsole( float frac )
{
	int				i, x;
	float			y;
	int				rows;
	short*			text_p;
	int				row;
	int				lines;
	int				currentColor;

	lines = idMath::Ftoi( renderSystem->GetVirtualHeight() * frac );
	if( lines <= 0 )
	{
		return;
	}

	if( lines > renderSystem->GetVirtualHeight() )
	{
		lines = renderSystem->GetVirtualHeight();
	}

	// draw the background
	y = frac * renderSystem->GetVirtualHeight() - 2;
	if( y < 1.0f )
	{
		y = 0.0f;
	}
	else
	{
		renderSystem->DrawFilled( idVec4( 0.0f, 0.0f, 0.0f, 0.75f ), 0, 0, renderSystem->GetVirtualWidth(), y );
	}

	renderSystem->DrawFilled( colorGold, 0, y, renderSystem->GetVirtualWidth(), 2 );

	// draw the version number

	renderSystem->SetColor( colorGold );

	// RB begin
	//idStr version = va( "%s.%i.%i", ENGINE_VERSION, BUILD_NUMBER, BUILD_NUMBER_MINOR );
	idStr version = va( "%s %s", ENGINE_VERSION, BUILD_STRING );
	//idStr version = com_version.GetString();
	// RB end

	i = version.Length();

#define VERSION_LINE_SPACE (SMALLCHAR_HEIGHT + 4)

	for( x = 0; x < i; x++ )
	{
		renderSystem->DrawSmallChar( LOCALSAFE_WIDTH - ( i - x ) * SMALLCHAR_WIDTH,
									 ( lines - ( SMALLCHAR_HEIGHT + SMALLCHAR_HEIGHT / 4 ) ) - VERSION_LINE_SPACE - VERSION_LINE_SPACE, version[x] );

	}
// jmarshall
	idStr branchVersion = va( "Branch %s", ENGINE_BRANCH );
	i = branchVersion.Length();

	for( x = 0; x < i; x++ )
	{
		renderSystem->DrawSmallChar( LOCALSAFE_WIDTH - ( i - x ) * SMALLCHAR_WIDTH,
									 ( lines - ( SMALLCHAR_HEIGHT + SMALLCHAR_HEIGHT / 2 ) ) - ( VERSION_LINE_SPACE - 2 ), branchVersion[x] );

	}

	idStr builddate = va( "%s %s", ID__DATE__, ID__TIME__ );
	i = builddate.Length();

	for( x = 0; x < i; x++ )
	{
		renderSystem->DrawSmallChar( LOCALSAFE_WIDTH - ( i - x ) * SMALLCHAR_WIDTH,
									 ( lines - ( SMALLCHAR_HEIGHT + SMALLCHAR_HEIGHT / 2 ) ), builddate[x] );

	}
// jmarshall end

	// draw the text
	vislines = lines;
	rows = ( lines - SMALLCHAR_WIDTH ) / SMALLCHAR_WIDTH;		// rows of text to draw

	y = lines - ( SMALLCHAR_HEIGHT * 3 );

	// draw from the bottom up
	if( display != current )
	{
		// draw arrows to show the buffer is backscrolled
		renderSystem->SetColor( idStr::ColorForIndex( C_COLOR_WHITE ) );
		for( x = 0; x < LINE_WIDTH; x += 4 )
		{
			renderSystem->DrawSmallChar( LOCALSAFE_LEFT + ( x + 1 )*SMALLCHAR_WIDTH, idMath::Ftoi( y ), '^' );
		}
		y -= SMALLCHAR_HEIGHT;
		rows--;
	}

	row = display;

	if( x == 0 )
	{
		row--;
	}

	currentColor = idStr::ColorIndex( C_COLOR_WHITE );
	renderSystem->SetColor( idStr::ColorForIndex( currentColor ) );

	for( i = 0; i < rows; i++, y -= SMALLCHAR_HEIGHT, row-- )
	{
		if( row < 0 )
		{
			break;
		}
		if( current - row >= TOTAL_LINES )
		{
			// past scrollback wrap point
			continue;
		}

		text_p = text + ( row % TOTAL_LINES ) * LINE_WIDTH;

		for( x = 0; x < LINE_WIDTH; x++ )
		{
			if( ( text_p[x] & 0xff ) == ' ' )
			{
				continue;
			}

			if( idStr::ColorIndex( text_p[x] >> 8 ) != currentColor )
			{
				currentColor = idStr::ColorIndex( text_p[x] >> 8 );
				renderSystem->SetColor( idStr::ColorForIndex( currentColor ) );
			}
			renderSystem->DrawSmallChar( LOCALSAFE_LEFT + ( x + 1 )*SMALLCHAR_WIDTH, idMath::Ftoi( y ), text_p[x] & 0xff );
		}
	}

	// draw the input prompt, user text, and cursor if desired
	DrawInput();

	renderSystem->SetColor( colorWhite );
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

/*
================
idConsoleLocal::DrawImGuiConsole
================
*/
void idConsoleLocal::DrawImGuiConsole()
{
	const uint64 drawStartUs = Sys_Microseconds();

	UpdateDisplayFraction();

	if( displayFrac <= 0.0f || !UseImGuiConsole() )
	{
		lastImGuiDrawUs.store( 0, std::memory_order_relaxed );
		return;
	}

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

	if( ImGui::Begin( "##DevConsole", NULL, winFlags ) )
	{
		if( !saveModal.IsOpen() && !ImGui::IsPopupOpen( "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel ) )
		{
			ImGui::BringWindowToDisplayFront( ImGui::GetCurrentWindow() );
		}

		// Quick integer count snapshot under consoleMutex
		uint64 viewAllCount = 0;
		uint64 viewWarnHitchCount = 0;
		uint64 viewErrCount = 0;
		uint64 currentNextSeq = 0;
		{
			idScopedCriticalSection lock( consoleMutex );
			viewAllCount = sessionLog.GetViewAllCount();
			viewWarnHitchCount = sessionLog.GetViewWarnHitchCount();
			viewErrCount = sessionLog.GetViewErrorCount();
			currentNextSeq = sessionLog.GetNextSeq();
		}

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
		}
		if( wrapWasOn )
		{
			ImGui::PopStyleColor( 2 );
		}

		ImGui::SameLine();
		if( ImGui::Button( "Clear##ConClear" ) )
		{
			Clear();
		}

		ImGui::SameLine();
		if( ImGui::Button( "Save Log...##ConSave" ) )
		{
			idScopedCriticalSection lock( consoleMutex );
			pendingOpenSaveModal = true;
			pendingOpenSaveModalWarnOnly = filterWarnHitchOnly;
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
		}
		if( ImGui::IsItemDeactivatedAfterEdit() )
		{
			draggingFontSlider = false;
			liveFontScalePending.store( true, std::memory_order_relaxed );
			idScopedCriticalSection lock( consoleMutex );
			pendingFontScaleSave = true;
			pendingFontScaleValue = liveFontScale;
		}
		else if( draggingFontSlider && !ImGui::IsItemActive() )
		{
			draggingFontSlider = false;
		}
		if( ImGui::IsItemHovered() )
		{
			ImGui::SetTooltip( "Console text size (con_fontScale): 75%% - 200%%" );
		}

		// Right-aligned gold version string
		char verBanner[ 256 ];
		snprintf( verBanner, sizeof( verBanner ), "%s %s | Branch %s | %s %s",
				  ENGINE_VERSION, BUILD_STRING, ENGINE_BRANCH, ID__DATE__, ID__TIME__ );
		const float verW = ImGui::CalcTextSize( verBanner ).x;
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
		const bool useLiveForLog = draggingFontSlider || liveFontScalePending.load( std::memory_order_relaxed );
		const float activeFontScale = useLiveForLog ? liveFontScale : idMath::ClampFloat( 0.75f, 2.0f, con_fontScale.GetFloat() );
		const float desiredPx = idMath::ClampFloat( 10.0f, 52.0f, basePx * activeFontScale );
		const bool useLargeTier = ( desiredPx >= 19.5f );
		const float tierPx = useLargeTier ? 26.0f : 13.0f;
		float logFontScale = desiredPx / tierPx;
		if( idMath::Fabs( desiredPx - tierPx ) < 1.0f )
		{
			logFontScale = 1.0f;
		}
		ImFont* logFont = ImGuiHook::GetConsoleFont( useLargeTier );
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
		const float charW = Max( 4.0f, ImGui::CalcTextSize( "M" ).x );
		const float itemSpacingY = ImGui::GetStyle().ItemSpacing.y;
		const float lineH = floorf( Max( 8.0f, ImGui::GetTextLineHeightWithSpacing() ) );
		const float dummyH = Max( 1.0f, lineH - itemSpacingY );
		const float inputBarH = ImGui::GetFrameHeight() + 6.0f;
		const float footerReserve = inputBarH + 10.0f;
		const float logAvailW = Max( 80.0f, ImGui::GetContentRegionAvail().x );
		const float logAvailH = Max( 24.0f, ImGui::GetContentRegionAvail().y - footerReserve );

		const uint32 maxCols = ( uint32 )idMath::ClampInt( 16, 4096, ( int )floorf( ( logAvailW - scrollBarW - 22.0f ) / charW ) );

		uint32 totalRows = 0;
		uint32 maxRowVisLen = 0;
		uint32 droppedFrontRows = 0;
		{
			idScopedCriticalSection lock( consoleMutex );
			wrapCache.Update( sessionLog, maxCols, filterWarnHitchOnly, wordWrap, &droppedFrontRows );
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
				pendingJumpTop = false;
			}
			else if( pendingJumpBottom )
			{
				ImGui::SetScrollY( maxScrollY );
				autoScroll = true;
				pausedAtSeq = currentNextSeq;
				pendingJumpBottom = false;
			}
			else if( pendingPageScroll != 0 )
			{
				const float pageStep = Max( lineH, ImGui::GetWindowHeight() - lineH * 2.0f );
				const float targetY = idMath::ClampFloat( 0.0f, Max( 0.0f, maxScrollY ), curScrollY + pageStep * ( float )pendingPageScroll );
				ImGui::SetScrollY( targetY );
				const bool atBottom = ( pendingPageScroll > 0 && targetY >= maxScrollY - lineH * 0.5f );
				if( !atBottom && autoScroll )
				{
					pausedAtSeq = currentNextSeq;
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
					}
					autoScroll = false;
				}
				else if( !autoScroll && curScrollY >= maxScrollY - lineH * 0.5f )
				{
					autoScroll = true;
				}
				else if( autoScroll && draggingScrollbar && curScrollY < maxScrollY - lineH * 0.5f )
				{
					autoScroll = false;
					pausedAtSeq = currentNextSeq;
				}
			}

			// Compute Jump-to-Bottom button rect ahead of row hit-testing so right-clicks on it are suppressed
			const bool showJumpBtn = ( !autoScroll && maxScrollY > lineH );
			char jumpLabel[ 64 ];
			ImVec2 jumpBtnPos( 0.0f, 0.0f );
			ImVec2 jumpBtnSize( 0.0f, 0.0f );
			if( showJumpBtn )
			{
				const uint64 newCount = ( currentNextSeq > pausedAtSeq ) ? ( currentNextSeq - pausedAtSeq ) : 0;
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

				// Two-pass single-allocation snapshot under consoleMutex
				clippedRows.SetNum( 0 );
				{
					idScopedCriticalSection lock( consoleMutex );
					const uint32 lockedTotal = wrapCache.GetRowCount();
					const uint32 clampedEnd = Min( endIdx, lockedTotal );

					uint32 totalSliceBytes = 0;
					for( uint32 rIdx = startIdx; rIdx < clampedEnd; rIdx++ )
					{
						const conVisualRow_t& vr = wrapCache.GetRow( rIdx );
						conLogLine_t lineMeta;
						const char* lineText = NULL;
						if( !sessionLog.GetLineBySeq( vr.lineSeq, lineMeta, lineText ) )
						{
							continue;
						}
						if( vr.byteOffset < lineMeta.len && vr.byteLen > 0 )
						{
							const uint32 avail = lineMeta.len - vr.byteOffset;
							totalSliceBytes += Min( ( uint32 )vr.byteLen, avail );
						}
					}

					clippedChars.SetNum( ( int )totalSliceBytes );
					uint32 writeCursor = 0;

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
						sr.textOffset = writeCursor;
						sr.textLen = 0;
						sr.flags = lineMeta.flags;
						sr.startColor = vr.startColor;
						sr.isContinuation = vr.isContinuation;
						sr.screenPos = ImVec2( 0.0f, 0.0f );

						if( vr.byteOffset < lineMeta.len && vr.byteLen > 0 )
						{
							const uint32 avail = lineMeta.len - vr.byteOffset;
							const uint32 copyLen = Min( ( uint32 )vr.byteLen, avail );
							if( writeCursor + copyLen <= totalSliceBytes )
							{
								memcpy( clippedChars.Ptr() + writeCursor, lineText + vr.byteOffset, copyLen );
								writeCursor += copyLen;
								sr.textLen = ( uint16 )copyLen;
							}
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
							penX += activeFont->CalcTextSizeA( activeFontSize, FLT_MAX, 0.0f, segStart, segEnd ).x;
							glyphsDrawn += spanGlyphs;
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

			if( openRowContextMenu )
			{
				ImGui::OpenPopup( "##ConsoleRowContext" );
			}

			if( ImGui::BeginPopup( "##ConsoleRowContext" ) )
			{
				if( ImGui::MenuItem( "Copy Line" ) )
				{
					char copyBuf[ CON_MAX_SINGLE_LINE + 1 ];
					copyBuf[ 0 ] = '\0';
					{
						idScopedCriticalSection lock( consoleMutex );
						conLogLine_t lineMeta;
						const char* lineText = NULL;
						if( sessionLog.GetLineBySeq( contextMenuLineSeq, lineMeta, lineText ) )
						{
							Con_StripLineColors( lineText, lineMeta.len, copyBuf, ( uint32 )sizeof( copyBuf ) );
							pendingClipboardText = copyBuf;
							pendingClipboardValid = true;
						}
					}
				}
				ImGui::EndPopup();
			}

			if( autoScroll )
			{
				if( lastTotalVisualRows != totalRows || ImGui::GetScrollY() < ImGui::GetScrollMaxY() )
				{
					ImGui::SetScrollHereY( 1.0f );
				}
				pausedAtSeq = currentNextSeq;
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
				}
				ImGui::PopStyleColor( 3 );
				childWin->DC.CursorPos = savedCursorPos;
				childWin->DC.CursorMaxPos = savedCursorMaxPos;
			}
		}
		ImGui::EndChild();

		// Transient 4-second save toast on ForegroundDrawList (when save modal is closed)
		const int nowMs = Sys_Milliseconds();
		if( !saveModal.IsOpen() && !toastMsg.IsEmpty() && nowMs < toastExpireMs )
		{
			const float toastPadX = 10.0f;
			const float toastPadY = 5.0f;
			const ImVec2 txtSz = ImGui::CalcTextSize( toastMsg.c_str() );
			const ImVec2 toastMin( logChildPos.x + 10.0f, logChildPos.y + logAvailH - txtSz.y - toastPadY * 2.0f - 8.0f );
			const ImVec2 toastMax( Min( logChildPos.x + logAvailW - scrollBarW - 10.0f, toastMin.x + txtSz.x + toastPadX * 2.0f ),
								   toastMin.y + txtSz.y + toastPadY * 2.0f );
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
		// Command Input Bar (drives idEditField consoleField directly)
		// ================================================================
		const float inputAvailW = Max( 80.0f, ImGui::GetContentRegionAvail().x );
		const ImVec2 inputPos = ImGui::GetCursorScreenPos();
		const ImVec2 inputMax( inputPos.x + inputAvailW, inputPos.y + inputBarH );
		ImDrawList* dl = ImGui::GetWindowDrawList();

		dl->AddRectFilled( inputPos, inputMax, IM_COL32( 16, 18, 22, 235 ), 2.0f );
		dl->AddRect( inputPos, inputMax, IM_COL32( 173, 161, 92, 130 ), 2.0f, 0, 1.0f );

		const int visibleCols = idMath::ClampInt( 32, MAX_EDIT_LINE - 1, ( int )floorf( ( inputAvailW - charW * 3.0f ) / charW ) );
		consoleField.SetWidthInChars( visibleCols );

		const char* editBuf = consoleField.GetBuffer();
		const int editLen = ( int )strlen( editBuf );
		const int cursorIdx = idMath::ClampInt( 0, editLen, consoleField.GetCursor() );
		int prestep = consoleField.GetScroll();
		if( prestep < 0 )
		{
			prestep = 0;
		}
		if( editLen <= visibleCols )
		{
			prestep = 0;
		}
		else
		{
			if( cursorIdx < prestep )
			{
				prestep = cursorIdx;
			}
			else if( cursorIdx >= prestep + visibleCols )
			{
				prestep = cursorIdx - visibleCols + 1;
			}
			if( prestep + visibleCols > editLen + 1 )
			{
				prestep = Max( 0, editLen + 1 - visibleCols );
			}
		}

		const float promptX = inputPos.x + 6.0f;
		const float textStartX = promptX + charW * 1.4f;
		const float inputTextY = inputPos.y + ( inputBarH - ImGui::GetFontSize() ) * 0.5f;

		dl->PushClipRect( inputPos, inputMax, true );

		// Classic red autocomplete highlight (0.8, 0.2, 0.2, 0.45)
		const int acLen = consoleField.GetAutoCompleteLength();
		if( acLen > 0 && acLen < editLen )
		{
			const int visStart = Max( acLen, prestep );
			const int visEnd = Min( editLen, prestep + visibleCols );
			if( visEnd > visStart )
			{
				const float hlX0 = textStartX + ( float )( visStart - prestep ) * charW;
				const float hlX1 = textStartX + ( float )( visEnd - prestep ) * charW;
				dl->AddRectFilled( ImVec2( hlX0, inputPos.y + 2.0f ), ImVec2( hlX1, inputMax.y - 2.0f ), IM_COL32( 204, 51, 51, 115 ) );
			}
		}

		// Gold ']' prompt
		dl->AddText( ImGui::GetFont(), ImGui::GetFontSize(), ImVec2( promptX, inputTextY ), IM_COL32( 173, 161, 92, 255 ), "]" );

		// Visible input text slice
		const int drawCount = Min( visibleCols, Max( 0, editLen - prestep ) );
		if( drawCount > 0 )
		{
			dl->AddText( ImGui::GetFont(), ImGui::GetFontSize(), ImVec2( textStartX, inputTextY ),
						 IM_COL32( 242, 242, 238, 255 ), editBuf + prestep, editBuf + prestep + drawCount );
		}

		// Blinking cursor ('_' insert / block overstrike via idKeyInput::GetOverstrikeMode())
		if( keyCatching && !saveModal.IsOpen() && ( ( ( nowMs / 450 ) & 1 ) == 0 ) )
		{
			const float curX = textStartX + ( float )( cursorIdx - prestep ) * charW;
			if( idKeyInput::GetOverstrikeMode() )
			{
				dl->AddRectFilled( ImVec2( curX, inputTextY ), ImVec2( curX + charW, inputTextY + ImGui::GetFontSize() ), IM_COL32( 230, 209, 115, 160 ) );
			}
			else
			{
				const float underY = inputTextY + ImGui::GetFontSize() - 2.0f;
				dl->AddRectFilled( ImVec2( curX, underY ), ImVec2( curX + charW, underY + 2.0f ), IM_COL32( 230, 209, 115, 255 ) );
			}
		}

		dl->PopClipRect();

		// Click-to-place cursor in input bar (ClearAutoComplete BEFORE clamping against new buffer length!)
		ImGui::SetCursorScreenPos( inputPos );
		if( ImGui::InvisibleButton( "##ConsoleInputClick", ImVec2( inputAvailW, inputBarH ) ) )
		{
			const int clickedOffset = ( int )floorf( ( io.MousePos.x - textStartX + charW * 0.5f ) / charW );
			consoleField.ClearAutoComplete();
			const int postClearLen = ( int )strlen( consoleField.GetBuffer() );
			const int targetCursor = idMath::ClampInt( 0, postClearLen, prestep + Max( 0, clickedOffset ) );
			consoleField.SetCursor( targetCursor );
		}

		// Restore base font scale BEFORE PopFont so PopFont restores baseFont at 1.0f cleanly
		if( logFont != NULL )
		{
			logFont->Scale = prevLogFontScale;
			ImGui::PopFont();
		}

		// ================================================================
		// Signature 2px colorGold Bottom Border + 6px Invisible Resize Handle
		// ================================================================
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
		}
		else if( draggingBorder )
		{
			draggingBorder = false;
			if( !compactOpen )
			{
				idScopedCriticalSection lock( consoleMutex );
				pendingHeightFracValue = displayFrac;
				pendingHeightFracSave = true;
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

	ImGui::PopStyleVar( pushedVars );
	ImGui::PopStyleColor( pushedColors );
	if( baseFont != NULL )
	{
		baseFont->Scale = prevBaseFontScale;
		ImGui::PopFont();
	}

	const uint64 drawEndUs = Sys_Microseconds();
	lastImGuiDrawUs.store( ( drawEndUs >= drawStartUs ) ? ( drawEndUs - drawStartUs ) : 0, std::memory_order_relaxed );
}

/*
==============
Draw

ForceFullScreen is used by the editor
==============
*/
void idConsoleLocal::Draw( bool forceFullScreen )
{
	Resize();

	if( forceFullScreen )
	{
		// if we are forced full screen because of a disconnect,
		// we want the console closed when we go back to a session state
		Close();
		// we are however catching keyboard input
		keyCatching = true;
	}

	Scroll();

	UpdateDisplayFraction();

	if( UseImGuiConsole() && !forceFullScreen )
	{
		if( displayFrac <= 0.0f && !con_noPrint.GetBool() )
		{
			DrawNotify();
		}
	}
	else
	{
		if( forceFullScreen )
		{
			DrawSolidConsole( 1.0f );
		}
		else if( displayFrac )
		{
			DrawSolidConsole( displayFrac );
		}
		else
		{
			// only draw the notify lines if the developer cvar is set,
			// or we are a debug build
			if( !con_noPrint.GetBool() )
			{
				DrawNotify();
			}
		}
	}

	float lefty = LOCALSAFE_TOP;
	float righty = LOCALSAFE_TOP;
	float centery = LOCALSAFE_TOP;

	if( com_showFPS.GetBool() )
	{
		righty = DrawFPS( righty );
	}
	if( com_showMemoryUsage.GetBool() )
	{
		righty = DrawMemoryUsage( righty );
	}

	DrawOverlayText( lefty, righty, centery );
	DrawDebugGraphs();
}

/*
========================
idConsoleLocal::PrintOverlay
========================
*/
void idConsoleLocal::PrintOverlay( idOverlayHandle& handle, justify_t justify, const char* text, ... )
{
	if( handle.index >= 0 && handle.index < overlayText.Num() )
	{
		if( overlayText[handle.index].time == handle.time )
		{
			return;
		}
	}

	char string[MAX_PRINT_MSG];
	va_list argptr;
	va_start( argptr, text );
	idStr::vsnPrintf( string, sizeof( string ), text, argptr );
	va_end( argptr );

	overlayText_t& overlay = overlayText.Alloc();
	overlay.text = string;
	overlay.justify = justify;
	overlay.time = Sys_Milliseconds();

	handle.index = overlayText.Num() - 1;
	handle.time = overlay.time;
}

/*
========================
idConsoleLocal::DrawOverlayText
========================
*/
void idConsoleLocal::DrawOverlayText( float& leftY, float& rightY, float& centerY )
{
	for( int i = 0; i < overlayText.Num(); i++ )
	{
		const idStr& text = overlayText[i].text;

		int maxWidth = 0;
		int numLines = 0;
		for( int j = 0; j < text.Length(); j++ )
		{
			int width = 1;
			for( ; j < text.Length() && text[j] != '\n'; j++ )
			{
				width++;
			}
			numLines++;
			if( width > maxWidth )
			{
				maxWidth = width;
			}
		}

		idVec4 bgColor( 0.0f, 0.0f, 0.0f, 0.75f );

		const float width = maxWidth * SMALLCHAR_WIDTH;
		const float height = numLines * ( SMALLCHAR_HEIGHT + 4 );
		const float bgAdjust = - 0.5f * SMALLCHAR_WIDTH;
		if( overlayText[i].justify == JUSTIFY_LEFT )
		{
			renderSystem->DrawFilled( bgColor, LOCALSAFE_LEFT + bgAdjust, leftY, width, height );
		}
		else if( overlayText[i].justify == JUSTIFY_RIGHT )
		{
			renderSystem->DrawFilled( bgColor, LOCALSAFE_RIGHT - width + bgAdjust, rightY, width, height );
		}
		else if( overlayText[i].justify == JUSTIFY_CENTER_LEFT || overlayText[i].justify == JUSTIFY_CENTER_RIGHT )
		{
			renderSystem->DrawFilled( bgColor, LOCALSAFE_LEFT + ( LOCALSAFE_WIDTH - width + bgAdjust ) * 0.5f, centerY, width, height );
		}
		else
		{
			assert( false );
		}

		idStr singleLine;
		for( int j = 0; j < text.Length(); j += singleLine.Length() + 1 )
		{
			singleLine = "";
			for( int k = j; k < text.Length() && text[k] != '\n'; k++ )
			{
				singleLine.Append( text[k] );
			}
			if( overlayText[i].justify == JUSTIFY_LEFT )
			{
				DrawTextLeftAlign( LOCALSAFE_LEFT, leftY, "%s", singleLine.c_str() );
			}
			else if( overlayText[i].justify == JUSTIFY_RIGHT )
			{
				DrawTextRightAlign( LOCALSAFE_RIGHT, rightY, "%s", singleLine.c_str() );
			}
			else if( overlayText[i].justify == JUSTIFY_CENTER_LEFT )
			{
				DrawTextLeftAlign( LOCALSAFE_LEFT + ( LOCALSAFE_WIDTH - width ) * 0.5f, centerY, "%s", singleLine.c_str() );
			}
			else if( overlayText[i].justify == JUSTIFY_CENTER_RIGHT )
			{
				DrawTextRightAlign( LOCALSAFE_LEFT + ( LOCALSAFE_WIDTH + width ) * 0.5f, centerY, "%s", singleLine.c_str() );
			}
			else
			{
				assert( false );
			}
		}
	}
	overlayText.SetNum( 0 );
}

/*
========================
idConsoleLocal::CreateGraph
========================
*/
idDebugGraph* idConsoleLocal::CreateGraph( int numItems )
{
	idDebugGraph* graph = new( TAG_SYSTEM ) idDebugGraph( numItems );
	debugGraphs.Append( graph );
	return graph;
}

/*
========================
idConsoleLocal::DestroyGraph
========================
*/
void idConsoleLocal::DestroyGraph( idDebugGraph* graph )
{
	debugGraphs.Remove( graph );
	delete graph;
}

/*
========================
idConsoleLocal::DrawDebugGraphs
========================
*/
void idConsoleLocal::DrawDebugGraphs()
{
	for( int i = 0; i < debugGraphs.Num(); i++ )
	{
		debugGraphs[i]->Render( renderSystem );
	}
}
