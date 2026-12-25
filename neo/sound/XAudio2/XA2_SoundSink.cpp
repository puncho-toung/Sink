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
//puncho - C3e-C: device selection copied from today's backend; one pull per voice pass.
#pragma hdrstop
#include "precompiled.h"
#include "../snd_local.h"
#include <ks.h>
#include <ksmedia.h>
#if defined( USE_DOOMCLASSIC )
#include "../../../doomclassic/doom/i_sound.h"
#endif

idCVar s_device( "s_device", "-1", CVAR_INTEGER | CVAR_ARCHIVE, "Which audio device to use (listDevices to list, -1 for default)" );
extern idCVar s_volume_dB;

#if defined(USE_WINRT)
HRESULT GetAudioDeviceDetails( _In_ IMMDevice* immDevice, _Out_ AudioDevice* pInfo )
{
	IPropertyStore* propStore = nullptr;
	PROPVARIANT     varName;
	PROPVARIANT     varId;

	PropVariantInit( &varId );
	PropVariantInit( &varName );

	HRESULT hResult = immDevice->OpenPropertyStore( STGM_READ, &propStore );

	if( SUCCEEDED( hResult ) )
	{
		hResult = propStore->GetValue( PKEY_AudioEndpoint_Path, &varId );
	}

	if( SUCCEEDED( hResult ) )
	{
		hResult = propStore->GetValue( PKEY_Device_FriendlyName, &varName );
	}

	if( SUCCEEDED( hResult ) )
	{
		if( varId.vt == VT_LPWSTR && varId.pwszVal != nullptr && varName.vt == VT_LPWSTR && varName.pwszVal != nullptr )
		{
			// Now save somewhere the device display name & id
			pInfo->name = varName.pwszVal;
			pInfo->id = varId.pwszVal;
		}
		else
		{
			hResult = E_FAIL;
		}
	}

	PropVariantClear( &varName );
	PropVariantClear( &varId );

	if( propStore != nullptr )
	{
		propStore->Release();
	}

	return hResult;
}

std::vector<AudioDevice> EnumerateAudioDevices( _Out_opt_ AudioDevice* defaultDevice = nullptr )
{
	UINT32                   deviceCount      = 0;
	IMMDeviceEnumerator*     immDevEnum       = nullptr;
	IMMDeviceCollection*     immDevCollection = nullptr;
	std::vector<AudioDevice> vAudioDevices;

	HRESULT hResult = CoCreateInstance(
						  __uuidof( MMDeviceEnumerator ), NULL,
						  CLSCTX_ALL, __uuidof( IMMDeviceEnumerator ), ( void** ) &immDevEnum );

	if( FAILED( hResult ) )
	{
		idLib::Warning( "Failed to get audio enumerator" );
		return std::move( vAudioDevices );
	}

	if( defaultDevice != nullptr )
	{
		*defaultDevice = AudioDevice();

		IMMDevice* defaultImmDev = nullptr;

		// @pjb: get the default audio endpoint and make it the first one in the list
		if( SUCCEEDED( immDevEnum->GetDefaultAudioEndpoint( eRender, eConsole, &defaultImmDev ) ) )
		{
			GetAudioDeviceDetails( defaultImmDev, defaultDevice );
			defaultImmDev->Release();
		}
	}

	hResult = immDevEnum->EnumAudioEndpoints( eRender, DEVICE_STATE_ACTIVE, &immDevCollection );
	if( FAILED( hResult ) )
	{
		idLib::Warning( "Failed to get audio endpoints" );
		immDevEnum->Release();
		return std::move( vAudioDevices );
	}

	hResult = immDevCollection->GetCount( &deviceCount );
	if( FAILED( hResult ) )
	{
		idLib::Warning( "No audio devices found" );
		immDevCollection->Release();
		immDevEnum->Release();
		return std::move( vAudioDevices );
	}

	for( UINT i = 0; i < deviceCount; i++ )
	{
		AudioDevice ad;
		IMMDevice* immDev = nullptr;

		hResult = immDevCollection->Item( i, &immDev );
		if( SUCCEEDED( hResult ) )
		{
			hResult = GetAudioDeviceDetails( immDev, &ad );
		}

		if( SUCCEEDED( hResult ) )
		{
			vAudioDevices.push_back( ad );
		}

		if( immDev != nullptr )
		{
			immDev->Release();
		}
	}

	immDevCollection->Release();
	immDevEnum->Release();

	return std::move( vAudioDevices );
}

class XA2EndpointNotificationClient final : public IMMNotificationClient
{
public:
	XA2EndpointNotificationClient() : refCount( 1 ), defaultChanged( false ), stateChanged( false ) {}

	HRESULT STDMETHODCALLTYPE QueryInterface( REFIID riid, void** ppvObject ) override
	{
		if( ppvObject == nullptr )
		{
			return E_POINTER;
		}
		if( riid == IID_IUnknown || riid == __uuidof( IMMNotificationClient ) )
		{
			*ppvObject = static_cast<IMMNotificationClient*>( this );
			AddRef();
			return S_OK;
		}
		*ppvObject = nullptr;
		return E_NOINTERFACE;
	}

	ULONG STDMETHODCALLTYPE AddRef() override
	{
		return ( ULONG )( refCount.fetch_add( 1, std::memory_order_relaxed ) + 1 );
	}

	ULONG STDMETHODCALLTYPE Release() override
	{
		const LONG count = refCount.fetch_sub( 1, std::memory_order_acq_rel ) - 1;
		if( count == 0 )
		{
			delete this;
			return 0;
		}
		return ( ULONG )count;
	}

	HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged( EDataFlow flow, ERole role, LPCWSTR ) override
	{
		if( flow == eRender && role == eConsole )
		{
			defaultChanged.store( true, std::memory_order_release );
		}
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE OnDeviceStateChanged( LPCWSTR, DWORD ) override
	{
		stateChanged.store( true, std::memory_order_release );
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE OnDeviceAdded( LPCWSTR ) override
	{
		stateChanged.store( true, std::memory_order_release );
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE OnDeviceRemoved( LPCWSTR ) override
	{
		stateChanged.store( true, std::memory_order_release );
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE OnPropertyValueChanged( LPCWSTR, const PROPERTYKEY ) override
	{
		return S_OK;
	}

	bool Consume()
	{
		const bool def = defaultChanged.exchange( false, std::memory_order_acq_rel );
		const bool st = stateChanged.exchange( false, std::memory_order_acq_rel );
		return def || st;
	}

private:
	~XA2EndpointNotificationClient() = default;

	std::atomic<LONG>	refCount;
	std::atomic<bool>	defaultChanged;
	std::atomic<bool>	stateChanged;
};
#endif

void idSoundSink_XAudio2::ListDevices( const idCmdArgs& args )
{

	IXAudio2* pXAudio2 = soundSystemLocal.hardware.GetIXAudio2();

	if( pXAudio2 == NULL )
	{
		idLib::Warning( "No xaudio object" );
		return;
	}

// RB: not available on Windows 8 SDK
#if defined(USE_WINRT) //(_WIN32_WINNT >= 0x0602 /*_WIN32_WINNT_WIN8*/)
	AudioDevice defaultDevice;
	auto vAudioDevices = EnumerateAudioDevices( &defaultDevice );
	if( vAudioDevices.size() == 0 )
	{
		idLib::Warning( "No audio devices found" );
		return;
	}

	for( size_t i = 0; i < vAudioDevices.size(); ++i )
	{
		idLib::Printf( "%s %3d: %S %S\n", vAudioDevices[i].id == defaultDevice.id ? "*" : " ", ( int )i, vAudioDevices[i].name.c_str(), vAudioDevices[i].id.c_str() );
	}
#else
	UINT32 deviceCount = 0;
	if( pXAudio2->GetDeviceCount( &deviceCount ) != S_OK || deviceCount == 0 )
	{
		idLib::Warning( "No audio devices found" );
		return;
	}

	for( unsigned int i = 0; i < deviceCount; i++ )
	{
		XAUDIO2_DEVICE_DETAILS deviceDetails;
		if( pXAudio2->GetDeviceDetails( i, &deviceDetails ) != S_OK )
		{
			continue;
		}
		idStaticList< const char*, 5 > roles;
		if( deviceDetails.Role & DefaultConsoleDevice )
		{
			roles.Append( "Console Device" );
		}
		if( deviceDetails.Role & DefaultMultimediaDevice )
		{
			roles.Append( "Multimedia Device" );
		}
		if( deviceDetails.Role & DefaultCommunicationsDevice )
		{
			roles.Append( "Communications Device" );
		}
		if( deviceDetails.Role & DefaultGameDevice )
		{
			roles.Append( "Game Device" );
		}
		idStaticList< const char*, 11 > channelNames;
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_FRONT_LEFT )
		{
			channelNames.Append( "Front Left" );
		}
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_FRONT_RIGHT )
		{
			channelNames.Append( "Front Right" );
		}
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_FRONT_CENTER )
		{
			channelNames.Append( "Front Center" );
		}
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_LOW_FREQUENCY )
		{
			channelNames.Append( "Low Frequency" );
		}
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_BACK_LEFT )
		{
			channelNames.Append( "Back Left" );
		}
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_BACK_RIGHT )
		{
			channelNames.Append( "Back Right" );
		}
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_FRONT_LEFT_OF_CENTER )
		{
			channelNames.Append( "Front Left of Center" );
		}
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_FRONT_RIGHT_OF_CENTER )
		{
			channelNames.Append( "Front Right of Center" );
		}
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_BACK_CENTER )
		{
			channelNames.Append( "Back Center" );
		}
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_SIDE_LEFT )
		{
			channelNames.Append( "Side Left" );
		}
		if( deviceDetails.OutputFormat.dwChannelMask & SPEAKER_SIDE_RIGHT )
		{
			channelNames.Append( "Side Right" );
		}
		char mbcsDisplayName[ 256 ];
		wcstombs( mbcsDisplayName, deviceDetails.DisplayName, sizeof( mbcsDisplayName ) );
		idLib::Printf( "%3d: %s\n", i, mbcsDisplayName );
		idLib::Printf( "     %d channels, %d Hz\n", deviceDetails.OutputFormat.Format.nChannels, deviceDetails.OutputFormat.Format.nSamplesPerSec );
		if( channelNames.Num() != deviceDetails.OutputFormat.Format.nChannels )
		{
			idLib::Printf( S_COLOR_YELLOW "WARNING: " S_COLOR_RED "Mismatch between # of channels and channel mask\n" );
		}
		if( channelNames.Num() == 1 )
		{
			idLib::Printf( "     %s\n", channelNames[0] );
		}
		else if( channelNames.Num() == 2 )
		{
			idLib::Printf( "     %s and %s\n", channelNames[0], channelNames[1] );
		}
		else if( channelNames.Num() > 2 )
		{
			idLib::Printf( "     %s", channelNames[0] );
			for( int i = 1; i < channelNames.Num() - 1; i++ )
			{
				idLib::Printf( ", %s", channelNames[i] );
			}
			idLib::Printf( ", and %s\n", channelNames[channelNames.Num() - 1] );
		}
		if( roles.Num() == 1 )
		{
			idLib::Printf( "     Default %s\n", roles[0] );
		}
		else if( roles.Num() == 2 )
		{
			idLib::Printf( "     Default %s and %s\n", roles[0], roles[1] );
		}
		else if( roles.Num() > 2 )
		{
			idLib::Printf( "     Default %s", roles[0] );
			for( int i = 1; i < roles.Num() - 1; i++ )
			{
				idLib::Printf( ", %s", roles[i] );
			}
			idLib::Printf( ", and %s\n", roles[roles.Num() - 1] );
		}
	}
#endif
// RB end
}

//puncho - DL8b2: no closing buffer, no glitch yet (the counts run for the program's life, across restarts)
idSoundSink_XAudio2::idSoundSink_XAudio2() : lost( false ), criticalErrorHr( S_OK ), closing( SND_MIX_CLOSE_NONE ), shortPasses( 0 ), refused( 0 ), errors( 0 )
{
	owner = NULL;
	pXAudio2 = NULL;
	pMasterVoice = NULL;
	pSourceVoice = NULL;
	buffers = NULL;
	nextBuffer = outputChannels = channelMask = 0;
	classicInitialized = false;
#if defined(USE_WINRT)
	pNotifyEnum = nullptr;
	pNotifyClient = nullptr;
	openedExplicitPreference = false;
	endpointWentEmpty = false;
#endif
	deviceGlitchesClosed = 0;
}

idSoundSink_XAudio2::~idSoundSink_XAudio2() = default;

bool idSoundSink_XAudio2::Open( idSoundHardware_Mixer* owner_ )
{
	assert( pXAudio2 == NULL );
	owner = owner_;
#if defined(USE_WINRT)
	endpointWentEmpty = false;
#endif
	criticalErrorHr.store( S_OK, std::memory_order_relaxed );
	lost.store( false, std::memory_order_seq_cst );
	closing.store( SND_MIX_CLOSE_NONE, std::memory_order_seq_cst );	//puncho - DL8b2 (AXDL6R2-1): no request's buffer
	DWORD xAudioCreateFlags = 0;

// RB: not available on Windows 8 SDK
#if !defined(USE_WINRT) && defined(_DEBUG) // (_WIN32_WINNT < 0x0602 /*_WIN32_WINNT_WIN8*/) && defined(_DEBUG)
	xAudioCreateFlags |= XAUDIO2_DEBUG_ENGINE;
#endif
// RB end

	XAUDIO2_PROCESSOR xAudioProcessor = XAUDIO2_DEFAULT_PROCESSOR;

// RB: not available on Windows 8 SDK
	if( FAILED( XAudio2Create( &pXAudio2, xAudioCreateFlags, xAudioProcessor ) ) )
	{
#if !defined(USE_WINRT) && defined(_DEBUG) // (_WIN32_WINNT < 0x0602 /*_WIN32_WINNT_WIN8*/) && defined(_DEBUG)
		if( xAudioCreateFlags & XAUDIO2_DEBUG_ENGINE )
		{
			// in case the debug engine isn't installed
			xAudioCreateFlags &= ~XAUDIO2_DEBUG_ENGINE;
			if( FAILED( XAudio2Create( &pXAudio2, xAudioCreateFlags, xAudioProcessor ) ) )
			{
				idLib::Warning( "Failed to create XAudio2 engine.  Try installing the latest DirectX." );
				Close();
				return false;
			}
		}
		else
#endif
// RB end
		{
			idLib::Warning( "Failed to create XAudio2 engine.  Try installing the latest DirectX." );
			Close();
			return false;
		}
	}
#ifdef _DEBUG
	XAUDIO2_DEBUG_CONFIGURATION debugConfiguration = { 0 };
	debugConfiguration.TraceMask = XAUDIO2_LOG_WARNINGS;
	debugConfiguration.BreakMask = XAUDIO2_LOG_ERRORS;
	pXAudio2->SetDebugConfiguration( &debugConfiguration );
#endif

	// Register the sound engine callback
	pXAudio2->RegisterForCallbacks( this );
	DWORD outputSampleRate = SND_MIX_SAMPLE_RATE; //puncho - R-E6-39: the voices' filter rate is this rate (snd_local.h) // Max( (DWORD)XAUDIO2FX_REVERB_MIN_FRAMERATE, Min( (DWORD)XAUDIO2FX_REVERB_MAX_FRAMERATE, deviceDetails.OutputFormat.Format.nSamplesPerSec ) );

	idCmdArgs args;
	ListDevices( args );

	// RB: not available on Windows 8 SDK
#if defined(USE_WINRT) //(_WIN32_WINNT >= 0x0602 /*_WIN32_WINNT_WIN8*/)
	AudioDevice defaultDevice;
	std::vector<AudioDevice> vAudioDevices = EnumerateAudioDevices( &defaultDevice );

	if( !vAudioDevices.empty() )
	{

		AudioDevice selectedDevice;

		int preferredDevice = s_device.GetInteger();
		bool validPreference = ( preferredDevice >= 0 && preferredDevice < ( int )vAudioDevices.size() );
		// Do we select a device automatically?
		if( validPreference )
		{
			// Use the user's selected device
			selectedDevice = vAudioDevices[preferredDevice];
		}
		else if( !defaultDevice.id.empty() )
		{
			// Fall back to the default device if there is one
			selectedDevice = defaultDevice;
		}
		else
		{
			// Fall back to first device
			selectedDevice = vAudioDevices[0];
		}

		const LPCWSTR targetDeviceId = ( !validPreference && !defaultDevice.id.empty() ) ? nullptr : selectedDevice.id.c_str();
		LPCWSTR activeDeviceId = targetDeviceId;
		HRESULT masterHr = pXAudio2->CreateMasteringVoice( &pMasterVoice,
						   XAUDIO2_DEFAULT_CHANNELS,
						   outputSampleRate,
						   0,
						   activeDeviceId,
						   NULL,
						   AudioCategory_GameEffects );
		if( FAILED( masterHr ) && activeDeviceId == nullptr )
		{
			pMasterVoice = NULL;
			activeDeviceId = selectedDevice.id.c_str();
			masterHr = pXAudio2->CreateMasteringVoice( &pMasterVoice,
					   XAUDIO2_DEFAULT_CHANNELS,
					   outputSampleRate,
					   0,
					   activeDeviceId,
					   NULL,
					   AudioCategory_GameEffects );
		}

		if( SUCCEEDED( masterHr ) )
		{
			XAUDIO2_VOICE_DETAILS deviceDetails;
			pMasterVoice->GetVoiceDetails( &deviceDetails );

			pMasterVoice->SetVolume( DBtoLinear( s_volume_dB.GetFloat() ) );

			outputChannels = deviceDetails.InputChannels;
			DWORD win8_channelMask;
			pMasterVoice->GetChannelMask( &win8_channelMask );

			channelMask = ( unsigned int )win8_channelMask;
			if( outputChannels > SND_MIX_MAX_OUT )
			{
				pMasterVoice->DestroyVoice();
				pMasterVoice = NULL;
				if( FAILED( pXAudio2->CreateMasteringVoice( &pMasterVoice, SND_MIX_MAX_OUT, outputSampleRate, 0,
					activeDeviceId, NULL, AudioCategory_GameEffects ) ) )
				{
					idLib::Warning( "Failed to create 8-channel master voice" );
					Close();
					return false;
				}
				outputChannels = SND_MIX_MAX_OUT;
				channelMask = SPEAKER_7POINT1_SURROUND;
				pMasterVoice->SetVolume( DBtoLinear( s_volume_dB.GetFloat() ) );
			}
			openedDeviceId = selectedDevice.id;
			openedDeviceName = selectedDevice.name;
			openedExplicitPreference = validPreference;
			idLib::Printf( "Using device: %S\n", selectedDevice.name.c_str() );
		}
		else
		{
			idLib::Warning( "Failed to create master voice" );
			Close();
			return false;
		}
	}

#else
	UINT32 deviceCount = 0;
	if( pXAudio2->GetDeviceCount( &deviceCount ) != S_OK || deviceCount == 0 )
	{
		idLib::Warning( "No audio devices found" );
		Close();
		return false;
	}

	int preferredDevice = s_device.GetInteger();
	if( preferredDevice < 0 || preferredDevice >= ( int )deviceCount )
	{
		int preferredChannels = 0;
		for( unsigned int i = 0; i < deviceCount; i++ )
		{
			XAUDIO2_DEVICE_DETAILS deviceDetails;
			if( pXAudio2->GetDeviceDetails( i, &deviceDetails ) != S_OK )
			{
				continue;
			}

			if( deviceDetails.Role & DefaultGameDevice )
			{
				// if we find a device the user marked as their preferred 'game' device, then always use that
				preferredDevice = i;
				preferredChannels = deviceDetails.OutputFormat.Format.nChannels;
				break;
			}

			if( deviceDetails.OutputFormat.Format.nChannels > preferredChannels )
			{
				preferredDevice = i;
				preferredChannels = deviceDetails.OutputFormat.Format.nChannels;
			}
		}
	}

	idLib::Printf( "Using device %d\n", preferredDevice );

	XAUDIO2_DEVICE_DETAILS deviceDetails;
	if( pXAudio2->GetDeviceDetails( preferredDevice, &deviceDetails ) != S_OK )
	{
		// One way this could happen is if a device is removed between the loop and this line of code
		// Highly unlikely but possible
		idLib::Warning( "Failed to get device details" );
		Close();
		return false;
	}


	if( FAILED( pXAudio2->CreateMasteringVoice( &pMasterVoice, XAUDIO2_DEFAULT_CHANNELS, outputSampleRate, 0, preferredDevice, NULL ) ) )
	{
		idLib::Warning( "Failed to create master voice" );
		Close();
		return false;
	}
	pMasterVoice->SetVolume( DBtoLinear( s_volume_dB.GetFloat() ) );

	outputChannels = deviceDetails.OutputFormat.Format.nChannels;
	channelMask = deviceDetails.OutputFormat.dwChannelMask;
	if( outputChannels > SND_MIX_MAX_OUT )
	{
		pMasterVoice->DestroyVoice();
		pMasterVoice = NULL;
		if( FAILED( pXAudio2->CreateMasteringVoice( &pMasterVoice, SND_MIX_MAX_OUT, outputSampleRate, 0, preferredDevice, NULL ) ) )
		{
			idLib::Warning( "Failed to create 8-channel master voice" );
			Close();
			return false;
		}
		outputChannels = SND_MIX_MAX_OUT;
		channelMask = SPEAKER_7POINT1_SURROUND;
		pMasterVoice->SetVolume( DBtoLinear( s_volume_dB.GetFloat() ) );
	}

#endif // #if (_WIN32_WINNT < 0x0602 /*_WIN32_WINNT_WIN8*/)


	if( pMasterVoice == NULL || outputChannels < 1 || outputChannels > SND_MIX_MAX_OUT )
	{
		idLib::Warning( "sound mixer: no supported output device (1 to 8 channels required)" );
		Close();
		return false;
	}
#if defined( USE_DOOMCLASSIC )
	I_InitSoundHardware( outputChannels, channelMask );
	classicInitialized = true;
#endif
	buffers = ( float* )Mem_Alloc16( 4 * SND_MIX_BLOCK * outputChannels * sizeof( float ), TAG_AUDIO );
	if( buffers == NULL )
	{
		idLib::Warning( "sound mixer: could not allocate stream buffers" );
		Close();
		return false;
	}
	nextBuffer = 0;
	WAVEFORMATEXTENSIBLE format = {};
	format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
	format.Format.nChannels = ( WORD )outputChannels;
	format.Format.nSamplesPerSec = SND_MIX_SAMPLE_RATE;
	format.Format.wBitsPerSample = 32;
	format.Format.nBlockAlign = ( WORD )( outputChannels * sizeof( float ) );
	format.Format.nAvgBytesPerSec = format.Format.nSamplesPerSec * format.Format.nBlockAlign;
	format.Format.cbSize = sizeof( WAVEFORMATEXTENSIBLE ) - sizeof( WAVEFORMATEX );
	format.Samples.wValidBitsPerSample = 32;
	format.dwChannelMask = channelMask;
	format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
	XAUDIO2_SEND_DESCRIPTOR send = { 0, pMasterVoice };
	XAUDIO2_VOICE_SENDS sends = { 1, &send };
	if( FAILED( pXAudio2->CreateSourceVoice( &pSourceVoice, &format.Format, 0, 1.0f, this, &sends ) ) )
	{
		idLib::Warning( "sound mixer: could not create stream voice" );
		Close();
		return false;
	}
	float matrix[SND_MIX_MAX_OUT * SND_MIX_MAX_OUT] = {};
	for( int i = 0; i < outputChannels; i++ )
	{
		matrix[i * outputChannels + i] = 1.0f;
	}
	if( FAILED( pSourceVoice->SetOutputMatrix( pMasterVoice, outputChannels, outputChannels, matrix ) ) ||
		FAILED( pSourceVoice->Start( 0 ) ) )
	{
		idLib::Warning( "sound mixer: could not route or start stream voice" );
		Close();
		return false;
	}
#if defined(USE_WINRT)
	if( SUCCEEDED( CoCreateInstance( __uuidof( MMDeviceEnumerator ), NULL, CLSCTX_ALL,
									 __uuidof( IMMDeviceEnumerator ), ( void** )&pNotifyEnum ) ) )
	{
		pNotifyClient = new XA2EndpointNotificationClient();
		if( FAILED( pNotifyEnum->RegisterEndpointNotificationCallback( pNotifyClient ) ) )
		{
			pNotifyClient->Release();
			pNotifyClient = nullptr;
			pNotifyEnum->Release();
			pNotifyEnum = nullptr;
		}
	}
	else
	{
		pNotifyEnum = nullptr;
	}
#endif
	return true;
}

void idSoundSink_XAudio2::Close()
{
	// The owner's gate has joined the mixer. DestroyVoice joins this voice's callbacks
	// before the ring or its dimensions can change, including zero-only pulls.
	if( pSourceVoice != NULL )
	{
		pSourceVoice->DestroyVoice();
		pSourceVoice = NULL;
	}
#if defined( USE_DOOMCLASSIC )
	if( classicInitialized )
	{
		I_ShutdownSoundHardware();
		classicInitialized = false;
	}
#endif
#if defined(USE_WINRT)
	if( pNotifyEnum != nullptr )
	{
		if( pNotifyClient != nullptr )
		{
			pNotifyEnum->UnregisterEndpointNotificationCallback( pNotifyClient );
			pNotifyClient->Release();
			pNotifyClient = nullptr;
		}
		pNotifyEnum->Release();
		pNotifyEnum = nullptr;
	}
	else if( pNotifyClient != nullptr )
	{
		pNotifyClient->Release();
		pNotifyClient = nullptr;
	}
	openedDeviceId.clear();
	openedDeviceName.clear();
	openedExplicitPreference = false;
	endpointWentEmpty = false;
#endif
	if( pXAudio2 != NULL )
	{
		pXAudio2->UnregisterForCallbacks( this );
	}
	if( pMasterVoice != NULL )
	{
		pMasterVoice->DestroyVoice();
		pMasterVoice = NULL;
	}
	if( pXAudio2 != NULL )
	{
		//puncho - DL8b2 (carried row 14): this engine's dropouts kept before it goes, so the count runs on across restarts
		XAUDIO2_PERFORMANCE_DATA data = {};
		pXAudio2->GetPerformanceData( &data );
		deviceGlitchesClosed += data.GlitchesSinceEngineStarted;
		pXAudio2->Release();
		pXAudio2 = NULL;
	}
	if( buffers != NULL )
	{
		Mem_Free16( buffers );
		buffers = NULL;
	}
	lost.store( false, std::memory_order_seq_cst );
	criticalErrorHr.store( S_OK, std::memory_order_relaxed );
	owner = NULL;
	outputChannels = channelMask = nextBuffer = 0;
}

bool idSoundSink_XAudio2::Lost( HRESULT* outError )
{
	if( !lost.exchange( false, std::memory_order_seq_cst ) )
	{
		return false;
	}
	const HRESULT hr = criticalErrorHr.exchange( S_OK, std::memory_order_relaxed );
	if( outError != nullptr )
	{
		*outError = hr;
	}
	return true;
}

bool idSoundSink_XAudio2::ConsumeEndpointNotify()
{
#if defined(USE_WINRT)
	if( pNotifyClient != nullptr )
	{
		return pNotifyClient->Consume();
	}
#endif
	return false;
}

bool idSoundSink_XAudio2::ShouldRestartForEndpointChange() const
{
#if defined(USE_WINRT)
	AudioDevice defaultDevice;
	std::vector<AudioDevice> vAudioDevices = EnumerateAudioDevices( &defaultDevice );
	if( vAudioDevices.empty() )
	{
		endpointWentEmpty = true;
		return false;
	}

	const int preferredDevice = s_device.GetInteger();
	const bool validPreference = ( preferredDevice >= 0 && preferredDevice < ( int )vAudioDevices.size() );
	AudioDevice candidate;
	if( validPreference )
	{
		candidate = vAudioDevices[preferredDevice];
	}
	else if( !defaultDevice.id.empty() )
	{
		candidate = defaultDevice;
	}
	else
	{
		candidate = vAudioDevices[0];
	}

	if( openedExplicitPreference )
	{
		endpointWentEmpty = false;
		return false;
	}
	if( endpointWentEmpty || validPreference || candidate.id != openedDeviceId )
	{
		const bool recoveredFromEmpty = endpointWentEmpty;
		endpointWentEmpty = false;
		if( recoveredFromEmpty && candidate.id == openedDeviceId )
		{
			idLib::Printf( "sound sink: audio endpoint returned (%S); scheduling restart\n", candidate.name.c_str() );
		}
		else
		{
			idLib::Printf( "sound sink: audio endpoint changed (%S -> %S); scheduling restart\n", openedDeviceName.c_str(), candidate.name.c_str() );
		}
		return true;
	}
#endif
	return false;
}

void idSoundSink_XAudio2::SetMasterVolume( float volume )
{
	if( pMasterVoice != NULL )
	{
		pMasterVoice->SetVolume( volume );
	}
}

int idSoundSink_XAudio2::LatencyFrames() const
{
	if( pXAudio2 == NULL )
	{
		return 0;
	}
	XAUDIO2_PERFORMANCE_DATA data;
	pXAudio2->GetPerformanceData( &data );
	return data.CurrentLatencyInSamples;
}

void STDMETHODCALLTYPE idSoundSink_XAudio2::OnCriticalError( HRESULT error )
{
	criticalErrorHr.store( error, std::memory_order_relaxed );
	lost.store( true, std::memory_order_seq_cst );
}

void STDMETHODCALLTYPE idSoundSink_XAudio2::OnVoiceProcessingPassStart( UINT32 bytesRequired )
{
	if( bytesRequired == 0 )
	{
		return;
	}
	float* out = buffers + nextBuffer * SND_MIX_BLOCK * outputChannels;
	nextBuffer = ( nextBuffer + 1 ) % 4;
	const UINT32 blockBytes = ( UINT32 )( SND_MIX_BLOCK * outputChannels * sizeof( float ) );
	//puncho - DL8b2 (carried row 14): a pass that asks more than the one block a pull gives leaves the voice short
	if( bytesRequired > blockBytes )
	{
		shortPasses.fetch_add( 1, std::memory_order_relaxed );
	}
	owner->PullBlock( out, outputChannels );
	XAUDIO2_BUFFER buffer = {};
	buffer.AudioBytes = blockBytes;
	buffer.pAudioData = ( const BYTE* )out;
	//puncho - DL8b2 (AXDL6R2-1): the block a closing request's claiming pull filled (PullBlock marked it) goes with the
	// closing tag, and its submission's result is recorded; a refused submission of any block is a missing buffer
	const bool closingBlock = closing.load( std::memory_order_seq_cst ) == SND_MIX_CLOSE_CLAIMED;
	buffer.pContext = closingBlock ? ( void* )&closing : NULL;
	const HRESULT submitted = pSourceVoice->SubmitSourceBuffer( &buffer );
	if( FAILED( submitted ) )
	{
		refused.fetch_add( 1, std::memory_order_relaxed );
	}
	if( closingBlock )
	{
		closing.store( SUCCEEDED( submitted ) ? SND_MIX_CLOSE_SUBMITTED : SND_MIX_CLOSE_REFUSED, std::memory_order_seq_cst );
	}
}

//puncho start - DL8b2 (AXDL6R2-1): the closing buffer played out (its tag); round 3 read a later pull as its drain
void STDMETHODCALLTYPE idSoundSink_XAudio2::OnBufferEnd( void* context )
{
	if( context == ( void* )&closing )
	{
		unsigned int submitted = SND_MIX_CLOSE_SUBMITTED;
		closing.compare_exchange_strong( submitted, SND_MIX_CLOSE_PLAYED, std::memory_order_seq_cst );
	}
}

// carried row 14: the voice's own error, counted with the device's glitches
void STDMETHODCALLTYPE idSoundSink_XAudio2::OnVoiceError( void*, HRESULT )
{
	errors.fetch_add( 1, std::memory_order_relaxed );
}

void idSoundSink_XAudio2::Glitches( glitches_t& out ) const
{
	out.device = deviceGlitchesClosed;
	if( pXAudio2 != NULL )
	{
		XAUDIO2_PERFORMANCE_DATA data = {};
		pXAudio2->GetPerformanceData( &data );
		out.device += data.GlitchesSinceEngineStarted;
	}
	out.shortPasses = shortPasses.load( std::memory_order_relaxed );
	out.refused = refused.load( std::memory_order_relaxed );
	out.errors = errors.load( std::memory_order_relaxed );
}
//puncho end
