/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2013 Robert Beckebans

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
#if defined( USE_SOUND_MIXER )
#include "../snd_local.h"
#include "../snd_acoustics.h"
#include "MX_SoundHardware_local.h"
#include "../../imgui/BFGimgui.h"
#include "../../libs/pffft/pffft.h"

extern idCVar s_occlusionEdge;

static float MixerHud_LinToDb( float lin )
{
	return ( lin > 1e-6f ) ? Max( -60.0f, 20.0f * log10f( lin ) ) : -99.0f;
}

static float MixerHud_DbToFrac( float db )
{
	return idMath::ClampFloat( 0.0f, 1.0f, ( db + 60.0f ) / 60.0f );
}

void idSoundHardware_Mixer::DrawHudOverlay() const
{
	const int mode = s_showMixer.GetInteger();
	if( mode <= 0 || !sink.IsOpen() )
	{
		return;
	}

	static const ImVec4 colCyan( 0.30f, 0.85f, 0.94f, 1.00f );
	static const ImVec4 colGreen( 0.35f, 0.90f, 0.50f, 1.00f );
	static const ImVec4 colYellow( 0.96f, 0.82f, 0.28f, 1.00f );
	static const ImVec4 colOrange( 0.98f, 0.58f, 0.20f, 1.00f );
	static const ImVec4 colRed( 0.96f, 0.30f, 0.28f, 1.00f );
	static const ImVec4 colGold( 1.00f, 0.84f, 0.32f, 1.00f );
	static const ImVec4 colText( 0.90f, 0.93f, 0.96f, 1.00f );
	static const ImVec4 colDim( 0.56f, 0.62f, 0.68f, 1.00f );

	const float panelWidth = 372.0f;
	ImGui::SetNextWindowPos( ImVec2( 12.0f, 12.0f ), ImGuiCond_Always );
	ImGui::SetNextWindowSize( ImVec2( panelWidth, 0.0f ), ImGuiCond_Always );

	ImGui::PushStyleColor( ImGuiCol_WindowBg, ImVec4( 0.05f, 0.06f, 0.08f, 0.82f ) );
	ImGui::PushStyleColor( ImGuiCol_Border, ImVec4( 0.28f, 0.42f, 0.52f, 0.50f ) );
	ImGui::PushStyleVar( ImGuiStyleVar_WindowPadding, ImVec2( 10.0f, 8.0f ) );
	ImGui::PushStyleVar( ImGuiStyleVar_ItemSpacing, ImVec2( 6.0f, 3.0f ) );
	ImGui::PushStyleVar( ImGuiStyleVar_WindowRounding, 4.0f );
	ImGui::PushStyleVar( ImGuiStyleVar_WindowBorderSize, 1.0f );

	const ImGuiWindowFlags flags =
		ImGuiWindowFlags_NoDecoration |
		ImGuiWindowFlags_NoInputs |
		ImGuiWindowFlags_NoDocking |
		ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoSavedSettings |
		ImGuiWindowFlags_NoFocusOnAppearing |
		ImGuiWindowFlags_AlwaysAutoResize;

	if( ImGui::Begin( "##AudioMixerHud", NULL, flags ) )
	{
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const float innerWidth = panelWidth - 20.0f;
		const bool baked = ( reverbOwner != NULL && reverbOwner->acoustics != NULL );
		const bool hrtf = ( streamChannels == 2 && s_roomHeadphones.GetBool() && mixer.HeadphonesReady() );

		// 1. Header: title + REC indicator + active audio pipeline badges
		ImGui::TextColored( colCyan, "AUDIO MIXER" );
		if( recordFile != NULL )
		{
			const float recSec = ( float )recordFramesWritten / ( float )SND_MIX_SAMPLE_RATE;
			const int mins = ( int )( recSec / 60.0f );
			const int secs = ( int )recSec % 60;
			ImGui::SameLine( 0.0f, 8.0f );
			ImGui::TextColored( colRed, "[REC %02d:%02d]", mins, secs );
		}
		char badge[64];
		const char* outLabel = hrtf ? "HRTF" : ( streamChannels == 2 ? "STEREO" : ( streamChannels == 6 ? "5.1" : ( streamChannels == 8 ? "7.1" : "MULTI" ) ) );
		const int edgeMode = s_occlusionEdge.GetInteger();
		const char* edgeLabel = ( edgeMode == 2 ) ? "D2" : ( ( edgeMode == 1 ) ? "D1" : "D0" );
		idStr::snPrintf( badge, sizeof( badge ), "%s%s | %s", outLabel, ( baked && roomHasZoneFoa ) ? "+FOA" : "", edgeLabel );
		const float badgeW = ImGui::CalcTextSize( badge ).x;
		ImGui::SameLine( Max( 110.0f, 10.0f + innerWidth - badgeW ) );
		ImGui::TextColored( hrtf ? colGreen : colGold, "%s", badge );

		ImGui::Separator();

		// 2. Integrated Output Level Meter (-60..0 dBFS, RMS + instant peak + peak hold)
		const float labelColW = 24.0f;
		const float dbColW = 60.0f;
		const float meterW = innerWidth - labelColW - dbColW - 12.0f;
		const float meterH = 11.0f;

		// Scale ticks header aligned to exact meter track X positions
		{
			const float scaleH = ImGui::GetTextLineHeight();
			const ImVec2 scaleStart = ImGui::GetCursorScreenPos();
			ImGui::Dummy( ImVec2( innerWidth, scaleH ) );
			const float barX0 = scaleStart.x + labelColW + 6.0f;
			const ImU32 tickTextCol = IM_COL32( 135, 150, 165, 210 );
			dl->AddText( ImVec2( scaleStart.x, scaleStart.y ), tickTextCol, "OUT" );
			static const float scaleDbs[] = { -48.0f, -24.0f, -12.0f, -6.0f, 0.0f };
			static const char* scaleLbls[] = { "-48", "-24", "-12", "-6", "0" };
			for( int t = 0; t < 5; t++ )
			{
				const float tx = barX0 + meterW * MixerHud_DbToFrac( scaleDbs[t] );
				const float tw = ImGui::CalcTextSize( scaleLbls[t] ).x;
				const float drawX = ( t == 4 ) ? ( tx - tw ) : ( tx - tw * 0.5f );
				dl->AddText( ImVec2( drawX, scaleStart.y ), tickTextCol, scaleLbls[t] );
			}
		}

		const int chCount = Min( streamChannels, SND_MIX_MAX_OUT );
		const float threshYellow = MixerHud_DbToFrac( -12.0f );	// 0.80
		const float threshRed = MixerHud_DbToFrac( -3.0f );		// 0.95
		static const float gridFracs[] = { 0.20f, 0.60f, 0.80f, 0.90f, 0.95f };	// -48, -24, -12, -6, -3 dB

		for( int ch = 0; ch < chCount; ch++ )
		{
			const float rmsVal = hudMetersValid ? hudRms[ch] : 0.0f;
			const float peakVal = hudMetersValid ? hudPeak[ch] : 0.0f;
			const float holdVal = hudMetersValid ? hudPeakHold[ch] : 0.0f;

			const float rmsDb = MixerHud_LinToDb( rmsVal );
			const float peakDb = MixerHud_LinToDb( peakVal );
			const float holdDb = MixerHud_LinToDb( holdVal );

			const float rmsFrac = MixerHud_DbToFrac( rmsDb );
			const float peakFrac = MixerHud_DbToFrac( peakDb );
			const float holdFrac = MixerHud_DbToFrac( holdDb );

			const float rowH = Max( meterH, ImGui::GetTextLineHeight() );
			const ImVec2 rowStart = ImGui::GetCursorScreenPos();
			ImGui::Dummy( ImVec2( innerWidth, rowH ) );

			const char* chName = ( hudChannelNames[ch][0] != '\0' ) ? hudChannelNames[ch] : "CH";
			dl->AddText( ImVec2( rowStart.x, rowStart.y ), IM_COL32( 185, 200, 215, 240 ), chName );

			const float bx0 = rowStart.x + labelColW + 6.0f;
			const float by0 = rowStart.y + ( rowH - meterH ) * 0.5f;
			const float bx1 = bx0 + meterW;
			const float by1 = by0 + meterH;

			// Track background
			dl->AddRectFilled( ImVec2( bx0, by0 ), ImVec2( bx1, by1 ), IM_COL32( 22, 26, 34, 240 ), 2.0f );

			// Instant transient peak backdrop (soft glow between RMS and peak)
			if( peakFrac > rmsFrac )
			{
				const float px0 = bx0 + meterW * rmsFrac;
				const float px1 = bx0 + meterW * peakFrac;
				const ImU32 peakBg = ( peakFrac >= threshRed )
					? IM_COL32( 235, 75, 65, 115 )
					: ( ( peakFrac >= threshYellow ) ? IM_COL32( 245, 200, 35, 105 ) : IM_COL32( 80, 220, 140, 95 ) );
				dl->AddRectFilled( ImVec2( px0, by0 + 1.0f ), ImVec2( px1, by1 - 1.0f ), peakBg );
			}

			// Segmented green / yellow / red RMS bar
			if( rmsFrac > 0.001f )
			{
				const float gEnd = Min( rmsFrac, threshYellow );
				dl->AddRectFilled( ImVec2( bx0, by0 + 1.0f ), ImVec2( bx0 + meterW * gEnd, by1 - 1.0f ), IM_COL32( 46, 204, 113, 235 ) );
				if( rmsFrac > threshYellow )
				{
					const float yEnd = Min( rmsFrac, threshRed );
					dl->AddRectFilled( ImVec2( bx0 + meterW * threshYellow, by0 + 1.0f ), ImVec2( bx0 + meterW * yEnd, by1 - 1.0f ), IM_COL32( 241, 196, 15, 240 ) );
				}
				if( rmsFrac > threshRed )
				{
					dl->AddRectFilled( ImVec2( bx0 + meterW * threshRed, by0 + 1.0f ), ImVec2( bx0 + meterW * rmsFrac, by1 - 1.0f ), IM_COL32( 231, 76, 60, 250 ) );
				}
			}

			// Grid hairlines
			for( int g = 0; g < 5; g++ )
			{
				const float gx = floorf( bx0 + meterW * gridFracs[g] ) + 0.5f;
				dl->AddLine( ImVec2( gx, by0 ), ImVec2( gx, by1 ), IM_COL32( 10, 12, 16, 175 ), 1.0f );
			}

			// Peak-hold marker tick
			if( holdFrac > 0.005f )
			{
				const float hx = bx0 + meterW * holdFrac;
				const ImU32 holdCol = ( holdFrac >= threshRed )
					? IM_COL32( 255, 72, 72, 255 )
					: ( ( holdFrac >= threshYellow ) ? IM_COL32( 255, 235, 90, 255 ) : IM_COL32( 235, 248, 255, 245 ) );
				dl->AddRectFilled( ImVec2( Max( bx0, hx - 1.5f ), by0 ), ImVec2( Min( bx1, hx + 1.0f ), by1 ), holdCol );
			}

			// Subtle frame outline
			dl->AddRect( ImVec2( bx0, by0 ), ImVec2( bx1, by1 ), IM_COL32( 70, 88, 104, 140 ), 2.0f );

			// Numeric peak-hold dBFS readout right-aligned
			char dbBuf[24];
			if( holdDb <= -59.9f )
			{
				idStr::snPrintf( dbBuf, sizeof( dbBuf ), " -inf dB" );
			}
			else
			{
				idStr::snPrintf( dbBuf, sizeof( dbBuf ), "%5.1f dB", holdDb );
			}
			const ImU32 dbCol = ( holdDb >= -0.5f )
				? IM_COL32( 255, 80, 75, 255 )
				: ( ( holdDb >= -6.0f ) ? IM_COL32( 250, 215, 85, 255 ) : IM_COL32( 195, 208, 220, 230 ) );
			const float dbTw = ImGui::CalcTextSize( dbBuf ).x;
			dl->AddText( ImVec2( rowStart.x + innerWidth - dbTw, rowStart.y ), dbCol, dbBuf );
		}

		// Master volume / HDR / compressor / limiter line
		const float compDb = Max( 0.0f, lastStatus.master.compSumReductionDb / SND_MASTER_PIECE );
		const float limitDb = Max( 0.0f, -LinearToDB( Max( 1e-20f, lastStatus.master.limitMinGain ) ) );
		const bool muted = soundSystem->IsMuted();
		if( muted )
		{
			ImGui::TextColored( colRed, "Vol MUTE" );
		}
		else
		{
			ImGui::TextColored( colDim, "Vol %.1fdB", s_volume_dB.GetFloat() );
		}
		ImGui::SameLine();
		if( lastStatus.sceneDb == SND_HDR_SILENT )
		{
			ImGui::TextColored( colDim, "| HDR silent" );
		}
		else
		{
			ImGui::TextColored( colText, "| HDR %.1f", lastStatus.sceneDb );
		}
		ImGui::SameLine();
		if( compDb > 0.05f )
		{
			ImGui::TextColored( colOrange, "| C -%.1f", compDb );
		}
		else
		{
			ImGui::TextColored( colDim, "| C 0.0" );
		}
		ImGui::SameLine();
		if( limitDb > 0.05f )
		{
			ImGui::TextColored( colRed, "| L -%.1f", limitDb );
		}
		else
		{
			ImGui::TextColored( colDim, "| L 0.0" );
		}

		// 2b. 32-band Log RTA Frequency Histogram (35 Hz .. 16 kHz, -60..0 dBFS)
		{
			const float specH = 54.0f;
			const float axisH = ImGui::GetTextLineHeight();
			const ImVec2 specStart = ImGui::GetCursorScreenPos();
			ImGui::Dummy( ImVec2( innerWidth, specH + axisH + 2.0f ) );

			const float sx0 = specStart.x;
			const float sy0 = specStart.y + 1.0f;
			const float sx1 = sx0 + innerWidth;
			const float sy1 = sy0 + specH;

			// Plot background & frame
			dl->AddRectFilled( ImVec2( sx0, sy0 ), ImVec2( sx1, sy1 ), IM_COL32( 16, 20, 27, 235 ), 2.0f );

			// Horizontal dB gridlines (-48, -24, -12 dB)
			static const float hGridDbs[] = { -48.0f, -24.0f, -12.0f };
			for( int g = 0; g < 3; g++ )
			{
				const float gy = floorf( sy1 - specH * MixerHud_DbToFrac( hGridDbs[g] ) ) + 0.5f;
				dl->AddLine( ImVec2( sx0 + 1.0f, gy ), ImVec2( sx1 - 1.0f, gy ), IM_COL32( 46, 58, 72, 130 ), 1.0f );
			}

			// 32 vertical bars (9 px bar + 2 px gap = 350 px centered in 352 px)
			const float gap = 2.0f;
			const float barW = floorf( ( innerWidth - 2.0f - ( SPEC_NUM_BANDS - 1 ) * gap ) / ( float )SPEC_NUM_BANDS );
			const float totalBarsW = SPEC_NUM_BANDS * barW + ( SPEC_NUM_BANDS - 1 ) * gap;
			const float bxStart = sx0 + floorf( ( innerWidth - totalBarsW ) * 0.5f );

			for( int b = 0; b < SPEC_NUM_BANDS; b++ )
			{
				const float db = specValid ? specBandDb[b] : -99.0f;
				const float pkDb = specValid ? specBandPeakDb[b] : -99.0f;
				const float frac = MixerHud_DbToFrac( db );
				const float pkFrac = MixerHud_DbToFrac( pkDb );

				const float x0 = bxStart + b * ( barW + gap );
				const float x1 = x0 + barW;

				if( frac > 0.005f )
				{
					const float gEnd = Min( frac, threshYellow );
					dl->AddRectFilled( ImVec2( x0, sy1 - specH * gEnd ), ImVec2( x1, sy1 - 1.0f ), IM_COL32( 42, 196, 118, 220 ) );
					if( frac > threshYellow )
					{
						const float yEnd = Min( frac, threshRed );
						dl->AddRectFilled( ImVec2( x0, sy1 - specH * yEnd ), ImVec2( x1, sy1 - specH * threshYellow ), IM_COL32( 241, 196, 15, 235 ) );
					}
					if( frac > threshRed )
					{
						dl->AddRectFilled( ImVec2( x0, sy1 - specH * frac ), ImVec2( x1, sy1 - specH * threshRed ), IM_COL32( 235, 76, 60, 245 ) );
					}
				}
				if( pkFrac > 0.01f )
				{
					const float py = sy1 - specH * pkFrac;
					const ImU32 pkCol = ( pkFrac >= threshRed )
						? IM_COL32( 255, 80, 75, 255 )
						: ( ( pkFrac >= threshYellow ) ? IM_COL32( 255, 235, 95, 255 ) : IM_COL32( 205, 240, 255, 225 ) );
					dl->AddRectFilled( ImVec2( x0, Max( sy0 + 1.0f, py - 1.5f ) ), ImVec2( x1, Min( sy1 - 1.0f, py + 0.5f ) ), pkCol );
				}
			}

			dl->AddRect( ImVec2( sx0, sy0 ), ImVec2( sx1, sy1 ), IM_COL32( 65, 82, 98, 145 ), 2.0f );

			// Log-frequency axis ticks (35 Hz .. 16 kHz)
			const float logMin = logf( 35.0f );
			const float logSpan = logf( 16000.0f ) - logMin;
			static const float freqTicks[] = { 63.0f, 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f };
			static const char* freqLbls[] = { "63", "125", "250", "500", "1k", "2k", "4k", "8k", "16k" };
			const ImU32 axisCol = IM_COL32( 132, 148, 162, 215 );
			const float axisY = sy1 + 1.0f;
			for( int t = 0; t < 9; t++ )
			{
				const float u = ( logf( freqTicks[t] ) - logMin ) / logSpan;
				const float tx = bxStart + totalBarsW * u;
				const float tw = ImGui::CalcTextSize( freqLbls[t] ).x;
				const float drawX = ( t == 8 ) ? Min( sx1 - tw, tx - tw * 0.5f ) : Max( sx0, tx - tw * 0.5f );
				dl->AddText( ImVec2( drawX, axisY ), axisCol, freqLbls[t] );
			}
		}

		ImGui::Separator();

		// 3. Engine voices & audio thread timing (throttle COM GetPerformanceData query to 4 Hz)
		const int hudNowMs = Sys_Milliseconds();
		if( hudLatencyMs < 0 || ( hudNowMs - hudLatencyMs ) >= 250 )
		{
			hudLatencyFrames = sink.LatencyFrames();
			hudLatencyMs = hudNowMs;
		}
		const float blockMs = lastStatus.blockUs * 0.001f;
		const float maxMs = lastStatus.maxBlockUs * 0.001f;
		const float latMs = ( float )hudLatencyFrames * ( 1000.0f / ( float )SND_MIX_SAMPLE_RATE );

		ImGui::TextColored( colText, "Voices %3d/%d", lastStatus.voicesMixed, SND_MIX_MAX_VOICES );
		if( lastStatus.voicesSkipped > 0 )
		{
			ImGui::SameLine();
			ImGui::TextColored( colYellow, "(skip %d)", lastStatus.voicesSkipped );
		}
		ImGui::SameLine();
		ImGui::TextColored( colDim, "| Lat %.0fms | Pub %uus", latMs, publishUs );

		const ImVec4 blockCol = ( blockMs < 5.0f ) ? colGreen : ( ( blockMs < 8.0f ) ? colYellow : colRed );
		ImGui::TextColored( blockCol, "Block  %.2fms", blockMs );
		ImGui::SameLine();
		ImGui::TextColored( ( maxMs >= 8.0f ) ? colYellow : colDim, "(max %.2f)", maxMs );
		ImGui::SameLine();
		ImGui::TextColored( ( lastStatus.lateBlocks > 0 ) ? colRed : colGreen, "| Late %u", lastStatus.lateBlocks );

		ImGui::Separator();

		// 4. Baked Acoustics & Active Reverb Slots
		if( baked )
		{
			unsigned int blockMax = 0;
			const unsigned int blockCount = roomBlockCount.load( std::memory_order_acquire );
			unsigned int blocks[64];
			for( int i = 0; i < 64; i++ )
			{
				blocks[i] = roomBlockUs[i].load( std::memory_order_relaxed );
			}
			const unsigned int blockMedian = Mixer_RingMedian( blocks, blockCount, blockMax );
			const int ownZone = reverbOwner->zone;
			const int numZones = reverbOwner->acoustics->NumZones();
			const float ramMB = ( float )RoomBytes() / ( 1024.0f * 1024.0f );

			ImGui::TextColored( colCyan, "Zone   %d/%d", ownZone, numZones );
			ImGui::SameLine();
			ImGui::TextColored( colDim, "| Rev %.2f/%.2fms | %.1fMB", blockMedian * 0.001f, blockMax * 0.001f, ramMB );
			if( roomLockFailures > 0 )
			{
				ImGui::SameLine();
				ImGui::TextColored( colRed, "LOCK!" );
			}

			int shownSlots = 0;
			for( int i = 0; i < SND_MIX_MAX_ROOMS; i++ )
			{
				if( reverbMix.State( i ) == 0 )
				{
					continue;
				}
				shownSlots++;
				const int st = reverbMix.State( i );
				const int z = reverbMix.Zone( i );
				const bool isLive = ( st == 3 );
				const bool isHold = ( isLive && z == ownZone && z >= 0 );
				const bool isFeed = ( isLive && roomOut[i].inGain > 0.001f );
				const bool isFoa3D = ( isLive && roomConvolverZX[i] != NULL && roomFoaWeight[i] > 0.01f );
				float levelDb = -60.0f, alphaDeg = 0.0f, rho = 0.0f;
				const bool hasTrack = isLive && reverbOwner->GetRoomTrackView( z, levelDb, alphaDeg, rho );
				const float barFrac = hasTrack
					? MixerHud_DbToFrac( levelDb )
					: ( isLive ? idMath::ClampFloat( 0.0f, 1.0f, roomOut[i].inGain * 2.0f ) : 0.0f );
				const int rawTail = lastStatus.rooms[i].tail;
				const float tailSec = ( rawTail > 0 ) ? ( rawTail * 0.01f ) : 0.0f;

				const float rowH = ImGui::GetTextLineHeight();
				const ImVec2 rowStart = ImGui::GetCursorScreenPos();
				ImGui::Dummy( ImVec2( innerWidth, rowH ) );

				char leftBuf[32];
				idStr::snPrintf( leftBuf, sizeof( leftBuf ), " #%d Z%-2d", i, z );
				dl->AddText( ImVec2( rowStart.x, rowStart.y ), IM_COL32( 210, 222, 232, 240 ), leftBuf );

				const char* roleStr = !isLive ? "STBY" : ( isHold ? "HOLD" : ( isFeed ? "FEED" : "TAIL" ) );
				const ImU32 roleCol = !isLive
					? IM_COL32( 115, 128, 142, 200 )
					: ( isHold ? IM_COL32( 76, 217, 240, 255 ) : ( isFeed ? IM_COL32( 90, 230, 128, 255 ) : IM_COL32( 140, 152, 165, 220 ) ) );
				dl->AddText( ImVec2( rowStart.x + 62.0f, rowStart.y ), roleCol, roleStr );

				// Activity bar
				const float sbx0 = rowStart.x + 104.0f;
				const float sby0 = rowStart.y + ( rowH - 8.0f ) * 0.5f;
				const float sbW = 104.0f;
				const float sbH = 8.0f;
				dl->AddRectFilled( ImVec2( sbx0, sby0 ), ImVec2( sbx0 + sbW, sby0 + sbH ), IM_COL32( 22, 26, 34, 240 ), 2.0f );
				if( barFrac > 0.01f )
				{
					const ImU32 barCol = isHold
						? IM_COL32( 64, 196, 225, 225 )
						: ( isFeed ? IM_COL32( 72, 204, 120, 220 ) : IM_COL32( 130, 145, 160, 190 ) );
					dl->AddRectFilled( ImVec2( sbx0, sby0 + 1.0f ), ImVec2( sbx0 + sbW * barFrac, sby0 + sbH - 1.0f ), barCol );
				}
				dl->AddRect( ImVec2( sbx0, sby0 ), ImVec2( sbx0 + sbW, sby0 + sbH ), IM_COL32( 65, 82, 98, 130 ), 2.0f );

				// 3D/2D FOA badge + decay tail + spread width
				dl->AddText( ImVec2( sbx0 + sbW + 8.0f, rowStart.y ),
					isFoa3D ? IM_COL32( 255, 214, 82, 255 ) : IM_COL32( 125, 136, 148, 210 ),
					isLive ? ( isFoa3D ? "3D" : "2D" ) : "--" );

				char rightBuf[40];
				if( !isLive || rawTail < 0 )
				{
					idStr::snPrintf( rightBuf, sizeof( rightBuf ), "  --" );
				}
				else if( hasTrack && alphaDeg > 0.5f )
				{
					idStr::snPrintf( rightBuf, sizeof( rightBuf ), "%4.1fs %2.0fdeg", tailSec, alphaDeg );
				}
				else
				{
					idStr::snPrintf( rightBuf, sizeof( rightBuf ), "%4.1fs", tailSec );
				}
				const float rtw = ImGui::CalcTextSize( rightBuf ).x;
				dl->AddText( ImVec2( rowStart.x + innerWidth - rtw, rowStart.y ), IM_COL32( 180, 194, 208, 230 ), rightBuf );
			}
			if( shownSlots == 0 )
			{
				ImGui::TextColored( colDim, " (no active reverb slots)" );
			}
		}
		else
		{
			ImGui::TextColored( colDim, "Acoustics: unbaked / off" );
		}

		// 5. Sync / Glitch row on s_showMixer 2 (throttle COM GetPerformanceData query to 4 Hz)
		if( mode >= 2 )
		{
			ImGui::Separator();
			if( hudGlitchMs < 0 || ( hudNowMs - hudGlitchMs ) >= 250 )
			{
				idSoundSink_XAudio2::glitches_t glitches;
				sink.Glitches( glitches );
				hudGlitchTotal = glitches.Total();
				hudGlitchMs = hudNowMs;
			}
			const unsigned int gTot = hudGlitchTotal;
			ImGui::TextColored( ( stalls > 0 || gTot > 0 ) ? colRed : colDim,
				"Sync  f:%u w:%u (%lluus) | stall:%u glitch:%u",
				fences, fenceWaits, ( unsigned long long )maxFenceWaitUs, stalls, gTot );
		}
	}
	ImGui::End();

	ImGui::PopStyleVar( 4 );
	ImGui::PopStyleColor( 2 );
}

void SndMixer_DrawHudOverlay()
{
	soundSystemLocal.hardware.DrawHudOverlay();
}

/*
========================
Spectrum Analyzer (pffft 2048-point real FFT -> 32 log RTA bands)
========================
*/
void idSoundHardware_Mixer::EnsureSpectrumInit()
{
	if( specSetup != NULL && specArena != NULL )
	{
		return;
	}
	specSetup = pffft_new_setup( SPEC_FFT_SIZE, PFFFT_REAL );
	if( specSetup == NULL )
	{
		return;
	}
	specArena = ( float* )pffft_aligned_malloc( 5 * SPEC_FFT_SIZE * sizeof( float ) );
	if( specArena == NULL )
	{
		pffft_destroy_setup( specSetup );
		specSetup = NULL;
		return;
	}
	const float invNm1 = 1.0f / ( float )( SPEC_FFT_SIZE - 1 );
	for( int n = 0; n < SPEC_FFT_SIZE; n++ )
	{
		specHann[n] = 0.5f * ( 1.0f - cosf( 2.0f * idMath::PI * ( float )n * invNm1 ) );
	}
	const float fMin = 35.0f;
	const float fMax = 16000.0f;
	const float ratio = fMax / fMin;
	const float df = ( float )SND_MIX_SAMPLE_RATE / ( float )SPEC_FFT_SIZE;
	for( int b = 0; b <= SPEC_NUM_BANDS; b++ )
	{
		const float freq = fMin * powf( ratio, ( float )b / ( float )SPEC_NUM_BANDS );
		specBandEdges[b] = freq / df;
	}
}

void idSoundHardware_Mixer::FreeSpectrum()
{
	specTapEnabled.store( 0, std::memory_order_relaxed );
	if( specArena != NULL )
	{
		pffft_aligned_free( specArena );
		specArena = NULL;
	}
	if( specSetup != NULL )
	{
		pffft_destroy_setup( specSetup );
		specSetup = NULL;
	}
	specValid = false;
}

void idSoundHardware_Mixer::UpdateSpectrum( int nowMs, float dtSec, float masterGain )
{
	EnsureSpectrumInit();
	if( specSetup == NULL || specArena == NULL )
	{
		return;
	}

	const float releaseDecay = expf( -dtSec / 0.12f );
	const float attackAlpha = 1.0f - expf( -dtSec / 0.015f );
	const float peakFallDb = 24.0f * dtSec;
	const int holdMs = Max( 0, s_meterTopTime.GetInteger() );

	const unsigned int w = specWritePos.load( std::memory_order_acquire );
	if( w == specLastReadPos )
	{
		// No new audio block since last frame; decay smoothly
		for( int b = 0; b < SPEC_NUM_BANDS; b++ )
		{
			specBandDb[b] = Max( -99.0f, specBandDb[b] - 48.0f * dtSec );
			if( nowMs >= specBandPeakTimes[b] )
			{
				specBandPeakDb[b] = Max( specBandDb[b], specBandPeakDb[b] - peakFallDb );
			}
		}
		return;
	}

	float* timeInL  = specArena;
	float* timeInR  = specArena + SPEC_FFT_SIZE;
	float* freqOutL = specArena + 2 * SPEC_FFT_SIZE;
	float* freqOutR = specArena + 3 * SPEC_FFT_SIZE;
	float* work     = specArena + 4 * SPEC_FFT_SIZE;

	const unsigned int sinceEnable = w - specEnablePos;
	const unsigned int avail = Min( sinceEnable, ( unsigned int )SPEC_FFT_SIZE );
	const unsigned int pad = ( unsigned int )SPEC_FFT_SIZE - avail;
	for( unsigned int n = 0; n < pad; n++ )
	{
		timeInL[n] = 0.0f;
		timeInR[n] = 0.0f;
	}
	const unsigned int startIdx = w - avail;
	for( unsigned int n = 0; n < avail; n++ )
	{
		const unsigned int slot = ( startIdx + n ) & SPEC_RING_MASK;
		const float wGain = masterGain * specHann[pad + n];
		timeInL[pad + n] = specRingL[slot].load( std::memory_order_relaxed ) * wGain;
		timeInR[pad + n] = specRingR[slot].load( std::memory_order_relaxed ) * wGain;
	}

	// Seqlock verification: acquire fence prevents preceding ring loads from reordering past wAfter;
	// reserve one full in-flight SND_MIX_BLOCK margin so the writer cannot overwrite our oldest samples
	std::atomic_thread_fence( std::memory_order_acquire );
	const unsigned int wAfter = specWritePos.load( std::memory_order_relaxed );
	if( ( wAfter - w ) > ( unsigned int )( SPEC_RING_SIZE - SPEC_FFT_SIZE - SND_MIX_BLOCK ) )
	{
		return;
	}
	specLastReadPos = w;

	pffft_transform_ordered( specSetup, timeInL, freqOutL, work, PFFFT_FORWARD );
	pffft_transform_ordered( specSetup, timeInR, freqOutR, work, PFFFT_FORWARD );

	// Parseval-exact stereo power-averaged one-sided Hann normalization:
	// P[k] = 0.5 * (|X_L[k]|^2 + |X_R[k]|^2) * 16 / (3 * N^2).
	// Preserves anti-phase binaural/reverb energy without mono-sum comb cancellation.
	const float normScale = 8.0f / ( 3.0f * ( float )SPEC_FFT_SIZE * ( float )SPEC_FFT_SIZE );
	const int maxBin = SPEC_FFT_SIZE / 2 - 1;

	for( int b = 0; b < SPEC_NUM_BANDS; b++ )
	{
		const float lo = specBandEdges[b];
		const float hi = specBandEdges[b + 1];
		const int kLo = Max( 1, ( int )floorf( lo + 0.5f ) );
		const int kHi = Min( maxBin, ( int )ceilf( hi - 0.5f ) );
		float bandPow = 0.0f;
		for( int k = kLo; k <= kHi; k++ )
		{
			const float binLo = ( float )k - 0.5f;
			const float binHi = ( float )k + 0.5f;
			const float ovLo = Max( lo, binLo );
			const float ovHi = Min( hi, binHi );
			const float overlap = ovHi - ovLo;
			if( overlap > 0.0f )
			{
				const float reL = freqOutL[2 * k];
				const float imL = freqOutL[2 * k + 1];
				const float reR = freqOutR[2 * k];
				const float imR = freqOutR[2 * k + 1];
				bandPow += overlap * ( reL * reL + imL * imL + reR * reR + imR * imR ) * normScale;
			}
		}
		const float targetDb = ( bandPow > 1e-12f ) ? Max( -60.0f, 10.0f * log10f( bandPow ) ) : -99.0f;
		if( !specValid )
		{
			specBandDb[b] = targetDb;
			specBandPeakDb[b] = targetDb;
			specBandPeakTimes[b] = nowMs + holdMs;
		}
		else
		{
			const float cur = Max( -60.0f, specBandDb[b] );
			const float tgt = Max( -60.0f, targetDb );
			if( tgt >= cur )
			{
				specBandDb[b] = ( targetDb <= -60.0f ) ? -99.0f : ( cur + ( tgt - cur ) * attackAlpha );
			}
			else
			{
				const float next = tgt + ( cur - tgt ) * releaseDecay;
				specBandDb[b] = ( next <= -59.8f && targetDb <= -60.0f ) ? -99.0f : next;
			}
			if( specBandDb[b] >= specBandPeakDb[b] )
			{
				specBandPeakDb[b] = specBandDb[b];
				specBandPeakTimes[b] = nowMs + holdMs;
			}
			else if( nowMs >= specBandPeakTimes[b] )
			{
				specBandPeakDb[b] = Max( specBandDb[b], specBandPeakDb[b] - peakFallDb );
			}
		}
	}
	specValid = true;
}

/*
========================
Stereo 16-bit PCM WAV Audio Recorder (saves to debug/audio/)
========================
*/
static void MixerWav_PutU16LE( unsigned char* dst, unsigned short v )
{
	dst[0] = ( unsigned char )( v & 0xFFu );
	dst[1] = ( unsigned char )( ( v >> 8 ) & 0xFFu );
}

static void MixerWav_PutU32LE( unsigned char* dst, unsigned int v )
{
	dst[0] = ( unsigned char )( v & 0xFFu );
	dst[1] = ( unsigned char )( ( v >> 8 ) & 0xFFu );
	dst[2] = ( unsigned char )( ( v >> 16 ) & 0xFFu );
	dst[3] = ( unsigned char )( ( v >> 24 ) & 0xFFu );
}

static bool MixerWav_WriteHeader( idFile* file, unsigned int dataBytes )
{
	unsigned char hdr[44];
	memcpy( hdr + 0, "RIFF", 4 );
	MixerWav_PutU32LE( hdr + 4, 36u + dataBytes );
	memcpy( hdr + 8, "WAVE", 4 );
	memcpy( hdr + 12, "fmt ", 4 );
	MixerWav_PutU32LE( hdr + 16, 16u );
	MixerWav_PutU16LE( hdr + 20, 1u );								// WAVE_FORMAT_PCM
	MixerWav_PutU16LE( hdr + 22, 2u );								// Stereo
	MixerWav_PutU32LE( hdr + 24, ( unsigned int )SND_MIX_SAMPLE_RATE );
	MixerWav_PutU32LE( hdr + 28, ( unsigned int )SND_MIX_SAMPLE_RATE * 4u );
	MixerWav_PutU16LE( hdr + 32, 4u );								// Block align (2 ch * 2 bytes)
	MixerWav_PutU16LE( hdr + 34, 16u );								// Bits per sample
	memcpy( hdr + 36, "data", 4 );
	MixerWav_PutU32LE( hdr + 40, dataBytes );
	return file->Write( hdr, sizeof( hdr ) ) == ( int )sizeof( hdr );
}

bool idSoundHardware_Mixer::StartAudioRecord( const char* tag, bool applyMasterGain )
{
	assert( idLib::IsMainThread() );
	if( !sink.IsOpen() )
	{
		idLib::Warning( "s_recordAudio: sound output is not open" );
		return false;
	}
	if( recordFile != NULL )
	{
		idLib::Printf( "s_recordAudio: already recording to %s\n", recordRelPath );
		return false;
	}
	if( fileSystem == NULL || !fileSystem->IsInitialized() )
	{
		return false;
	}

	// Build prefix from current map name (when acoustics loaded) + optional user tag
	idStr mapStem = "audio";
	const char* mapName = ( reverbOwner != NULL && reverbOwner->acoustics != NULL ) ? reverbOwner->acoustics->GetMapName() : NULL;
	if( mapName != NULL && mapName[0] != '\0' )
	{
		idStr base = mapName;
		base.StripPath();
		base.StripFileExtension();
		if( base.Length() > 0 )
		{
			mapStem = va_str( "audio_%s", base.c_str() );
		}
	}
	if( tag != NULL && tag[0] != '\0' )
	{
		const idStr cleanTag = FS_SanitizeFilenameComponent( tag, "", 24 );
		if( cleanTag.Length() > 0 )
		{
			mapStem.Append( "_" );
			mapStem.Append( cleanTag );
		}
	}

	const idStr relPath = FS_BuildDebugFilePath( "audio", mapStem.c_str(), "wav", true, "fs_savepath" );
	idFile* f = fileSystem->OpenFileWrite( relPath.c_str(), "fs_savepath" );
	if( f == NULL )
	{
		idLib::Warning( "s_recordAudio: could not open '%s' for writing", relPath.c_str() );
		return false;
	}

	float* ring = ( float* )Mem_Alloc( RECORD_RING_FRAMES * 2u * sizeof( float ), TAG_AUDIO );
	if( ring == NULL )
	{
		fileSystem->CloseFile( f );
		idLib::Warning( "s_recordAudio: failed to allocate capture buffer" );
		return false;
	}

	if( !MixerWav_WriteHeader( f, 0u ) )
	{
		Mem_Free( ring );
		fileSystem->CloseFile( f );
		idLib::Warning( "s_recordAudio: failed to write WAV header to '%s'", relPath.c_str() );
		return false;
	}
	recordRing = ring;
	recordFile = f;
	recordApplyMasterGain = applyMasterGain;
	recordWriteFailed = false;
	recordFramesWritten = 0;
	recordRecentPeak = 0.0f;
	recordWritePos.store( 0, std::memory_order_relaxed );
	recordReadPos.store( 0, std::memory_order_relaxed );
	recordDroppedBlocks.store( 0, std::memory_order_relaxed );
	idStr::Copynz( recordRelPath, relPath.c_str(), sizeof( recordRelPath ) );

	// Publish last so PullBlock sees initialized ring and indices
	recordActive.store( 1, std::memory_order_seq_cst );
	idLib::Printf( "s_recordAudio: recording 44.1kHz 16-bit stereo WAV to %s\n", recordRelPath );
	return true;
}

void idSoundHardware_Mixer::DrainAudioRecord( float masterGain, bool allowAutoStop )
{
	if( recordFile == NULL || recordRing == NULL )
	{
		return;
	}
	static constexpr unsigned int CHUNK_FRAMES = 2048;
	static constexpr unsigned int MAX_RIFF_FRAMES = 0x3FFFFFF0u;	// < 4 GiB RIFF payload limit
	short pcm[CHUNK_FRAMES * 2];

	const float gain = recordApplyMasterGain ? masterGain : 1.0f;
	float peak = 0.0f;

	for( ;; )
	{
		const unsigned int w = recordWritePos.load( std::memory_order_acquire );
		const unsigned int r = recordReadPos.load( std::memory_order_relaxed );
		unsigned int avail = w - r;
		if( avail == 0 )
		{
			break;
		}
		if( avail > CHUNK_FRAMES )
		{
			avail = CHUNK_FRAMES;
		}
		if( recordFramesWritten >= MAX_RIFF_FRAMES )
		{
			if( allowAutoStop )
			{
				idLib::Warning( "s_recordAudio: reached 4 GiB WAV size limit; stopping recording" );
				StopAudioRecord();
			}
			return;
		}
		if( avail > MAX_RIFF_FRAMES - recordFramesWritten )
		{
			avail = MAX_RIFF_FRAMES - recordFramesWritten;
		}
		for( unsigned int n = 0; n < avail; n++ )
		{
			const unsigned int idx = ( ( r + n ) & RECORD_RING_MASK ) * 2u;
			float sL = recordRing[idx] * gain;
			float sR = recordRing[idx + 1] * gain;
			const float aL = fabsf( sL );
			const float aR = fabsf( sR );
			if( aL > peak ) { peak = aL; }
			if( aR > peak ) { peak = aR; }
			sL = idMath::ClampFloat( -1.0f, 1.0f, sL );
			sR = idMath::ClampFloat( -1.0f, 1.0f, sR );
			const int iL = idMath::Ftoi( sL >= 0.0f ? ( sL * 32767.0f + 0.5f ) : ( sL * 32768.0f - 0.5f ) );
			const int iR = idMath::Ftoi( sR >= 0.0f ? ( sR * 32767.0f + 0.5f ) : ( sR * 32768.0f - 0.5f ) );
			pcm[n * 2]     = ( short )idMath::ClampInt( -32768, 32767, iL );
			pcm[n * 2 + 1] = ( short )idMath::ClampInt( -32768, 32767, iR );
		}
		const int expectBytes = ( int )( avail * 4u );
		const int wroteBytes = recordFile->Write( pcm, expectBytes );
		if( wroteBytes != expectBytes )
		{
			if( wroteBytes > 0 )
			{
				recordFramesWritten += ( unsigned int )( wroteBytes / 4 );
			}
			recordReadPos.store( r + avail, std::memory_order_release );
			recordWriteFailed = true;
			if( allowAutoStop )
			{
				idLib::Warning( "s_recordAudio: disk write failed (%d/%d bytes); stopping recording", wroteBytes, expectBytes );
				StopAudioRecord();
			}
			return;
		}
		recordFramesWritten += avail;
		recordReadPos.store( r + avail, std::memory_order_release );
	}
	recordRecentPeak = ( peak >= recordRecentPeak ) ? peak : ( recordRecentPeak * 0.88f );
}

bool idSoundHardware_Mixer::StopAudioRecord()
{
	if( recordFile == NULL && recordRing == NULL )
	{
		return false;
	}
	// Dekker fence with PullBlock's inBlock so the audio thread cannot touch recordRing after we proceed
	recordActive.store( 0, std::memory_order_seq_cst );
	while( inBlock.load( std::memory_order_seq_cst ) != 0 )
	{
		Sys_Sleep( 1 );
	}

	const float masterGain = ( soundSystem != NULL && soundSystem->IsMuted() ) ? 0.0f : DBtoLinear( s_volume_dB.GetFloat() );
	if( recordFile != NULL && recordRing != NULL && !recordWriteFailed )
	{
		DrainAudioRecord( masterGain, false );
	}

	const unsigned int dataBytes = recordFramesWritten * 4u;
	const unsigned int dropped = recordDroppedBlocks.load( std::memory_order_relaxed );
	const float sec = ( float )recordFramesWritten / ( float )SND_MIX_SAMPLE_RATE;

	if( recordFile != NULL )
	{
		if( recordFile->Seek( 0, FS_SEEK_SET ) == 0 )
		{
			MixerWav_WriteHeader( recordFile, dataBytes );
		}
		else
		{
			idLib::Warning( "s_recordAudio: failed to seek to WAV header in '%s'", recordRelPath );
		}
		recordFile->Flush();
		if( fileSystem != NULL && fileSystem->IsInitialized() )
		{
			fileSystem->CloseFile( recordFile );
		}
		else
		{
			delete recordFile;
		}
		recordFile = NULL;
	}
	if( recordRing != NULL )
	{
		Mem_Free( recordRing );
		recordRing = NULL;
	}

	idStr::Copynz( recordLastSavedPath, recordRelPath, sizeof( recordLastSavedPath ) );
	recordRelPath[0] = '\0';
	recordRecentPeak = 0.0f;
	idLib::Printf( "s_recordAudio: saved %s (%.2f s, %.2f MB, dropped %u blocks)\n",
		recordLastSavedPath, sec, ( float )( dataBytes + 44u ) / ( 1024.0f * 1024.0f ), dropped );
	return true;
}

void idSoundHardware_Mixer::GetAudioRecordStatus( sndAudioRecordStatus_t& out ) const
{
	out.active = ( recordFile != NULL );
	out.applyMasterGain = recordApplyMasterGain;
	out.elapsedSec = ( float )recordFramesWritten / ( float )SND_MIX_SAMPLE_RATE;
	out.bytesWritten = ( recordFile != NULL ) ? ( recordFramesWritten * 4u + 44u ) : 0u;
	out.droppedBlocks = recordDroppedBlocks.load( std::memory_order_relaxed );
	out.peakLevel = recordRecentPeak;
	idStr::Copynz( out.path, ( recordFile != NULL ) ? recordRelPath : recordLastSavedPath, sizeof( out.path ) );
}

void idSoundHardware_Mixer::RecordAudio_f( const idCmdArgs& args )
{
	idSoundHardware_Mixer& hw = soundSystemLocal.hardware;
	if( args.Argc() < 2 )
	{
		if( hw.recordFile != NULL )
		{
			hw.StopAudioRecord();
		}
		else
		{
			hw.StartAudioRecord( NULL, true );
		}
		return;
	}
	const char* cmd = args.Argv( 1 );
	if( idStr::Icmp( cmd, "start" ) == 0 )
	{
		const bool untaggedRaw = ( args.Argc() == 3 && idStr::Icmp( args.Argv( 2 ), "raw" ) == 0 );
		const char* tag = ( args.Argc() >= 3 && !untaggedRaw ) ? args.Argv( 2 ) : NULL;
		const bool preMaster = untaggedRaw || ( args.Argc() >= 4 && idStr::Icmp( args.Argv( 3 ), "raw" ) == 0 );
		hw.StartAudioRecord( tag, !preMaster );
	}
	else if( idStr::Icmp( cmd, "stop" ) == 0 )
	{
		if( !hw.StopAudioRecord() )
		{
			idLib::Printf( "s_recordAudio: not currently recording\n" );
		}
	}
	else if( idStr::Icmp( cmd, "status" ) == 0 )
	{
		sndAudioRecordStatus_t st;
		hw.GetAudioRecordStatus( st );
		if( st.active )
		{
			idLib::Printf( "s_recordAudio: RECORDING %s (%.2f s, %.2f MB, dropped %u)\n",
				st.path, st.elapsedSec, ( float )st.bytesWritten / ( 1024.0f * 1024.0f ), st.droppedBlocks );
		}
		else if( st.path[0] != '\0' )
		{
			idLib::Printf( "s_recordAudio: idle (last saved: %s)\n", st.path );
		}
		else
		{
			idLib::Printf( "s_recordAudio: idle\n" );
		}
	}
	else
	{
		idLib::Printf( "usage: s_recordAudio [start [tag] [raw] | stop | status] (no args toggles)\n" );
	}
}

bool SndAudioRecord_Start( const char* tag, bool applyMasterGain )
{
	return soundSystemLocal.hardware.StartAudioRecord( tag, applyMasterGain );
}

bool SndAudioRecord_Stop()
{
	return soundSystemLocal.hardware.StopAudioRecord();
}

void SndAudioRecord_GetStatus( sndAudioRecordStatus_t& out )
{
	soundSystemLocal.hardware.GetAudioRecordStatus( out );
}

#endif // USE_SOUND_MIXER
