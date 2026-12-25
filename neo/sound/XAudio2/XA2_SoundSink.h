//puncho - C3e-C: one XAudio2 source voice pulls the finished mixer stream.
#ifndef __XA2_SOUNDSINK_H__
#define __XA2_SOUNDSINK_H__

#include <atomic>
#if defined(USE_WINRT)
#include <string>
struct IMMDeviceEnumerator;
class XA2EndpointNotificationClient;
#endif
//puncho - DL8b2 (AXDL6R2-1): SND_MIX_CLOSE_*; snd_local.h includes this header before MX_SoundHardware.h
#include "../snd_mixer.h"

class idSoundHardware_Mixer;

class idSoundSink_XAudio2 : private IXAudio2EngineCallback, private IXAudio2VoiceCallback
{
public:
						idSoundSink_XAudio2();
						~idSoundSink_XAudio2();
	bool				Open( idSoundHardware_Mixer* owner );
	void				Close();
	bool				IsOpen() const { return pSourceVoice != NULL; }
	int					OutputChannels() const { return outputChannels; }
	int					ChannelMask() const { return channelMask; }
	bool				Lost( HRESULT* outError = nullptr );
	bool				ConsumeEndpointNotify();
	bool				ShouldRestartForEndpointChange() const;
	void				SetMasterVolume( float volume );
	int					LatencyFrames() const;
	IXAudio2*			GetIXAudio2() const { return pXAudio2; }
	static void			ListDevices( const idCmdArgs& args );
	//puncho start - DL8b2 (AXDL6R2-1): the closing request's buffer, witnessed by the sink itself. The hardware resets it
	// before it asks (main thread, ResetClosing), its claiming pull marks the block it fills (audio thread, MarkClosing,
	// inside PullBlock); the pass that submits that block records SubmitSourceBuffer's result and OnBufferEnd its end.
	// Closing reads it (snd_mixer.h's SND_MIX_CLOSE_*) for idSoundMixer::GateSink
	void				ResetClosing() { closing.store( SND_MIX_CLOSE_NONE, std::memory_order_seq_cst ); }
	void				MarkClosing() { closing.store( SND_MIX_CLOSE_CLAIMED, std::memory_order_seq_cst ); }
	unsigned int		Closing() const { return closing.load( std::memory_order_seq_cst ); }
	//puncho - DL8b2 (carried row 14, AXDL8A-5): the device's glitches since the program began, every engine and stream
	// voice it opened summed: the engine's own dropouts (XAudio2's GlitchesSinceEngineStarted), passes that asked more
	// than the one block a pull gives (the voice short: a late buffer), refused submissions (a missing buffer) and the
	// voice's errors. Main thread; the callback's counts are relaxed atomics, a print's figure
	struct glitches_t
	{
		unsigned int	device;
		unsigned int	shortPasses;
		unsigned int	refused;
		unsigned int	errors;
		unsigned int	Total() const { return device + shortPasses + refused + errors; }
	};
	void				Glitches( glitches_t& out ) const;
	//puncho end

private:
	STDMETHOD_( void, OnProcessingPassStart )( THIS ) {}
	STDMETHOD_( void, OnProcessingPassEnd )( THIS ) {}
	STDMETHOD_( void, OnCriticalError )( THIS_ HRESULT error );
	STDMETHOD_( void, OnVoiceProcessingPassStart )( THIS_ UINT32 bytesRequired );
	STDMETHOD_( void, OnVoiceProcessingPassEnd )( THIS ) {}
	STDMETHOD_( void, OnStreamEnd )( THIS ) {}
	STDMETHOD_( void, OnBufferStart )( THIS_ void* context ) {}
	STDMETHOD_( void, OnBufferEnd )( THIS_ void* context );		//puncho - DL8b2 (AXDL6R2-1): the closing buffer's end
	STDMETHOD_( void, OnLoopEnd )( THIS_ void* context ) {}
	STDMETHOD_( void, OnVoiceError )( THIS_ void* context, HRESULT error );	//puncho - DL8b2 (carried row 14): counted

	idSoundHardware_Mixer*	owner;
	IXAudio2*			pXAudio2;
	IXAudio2MasteringVoice*	pMasterVoice;
	IXAudio2SourceVoice*	pSourceVoice;
	float*				buffers;
	int					nextBuffer;
	int					outputChannels;
	int					channelMask;
	bool				classicInitialized;
	std::atomic<bool>	lost;
	std::atomic<HRESULT>	criticalErrorHr;
#if defined(USE_WINRT)
	IMMDeviceEnumerator*			pNotifyEnum;
	XA2EndpointNotificationClient*	pNotifyClient;
	std::wstring					openedDeviceId;
	std::wstring					openedDeviceName;
	bool							openedExplicitPreference;
	mutable bool					endpointWentEmpty;
#endif
	//puncho - DL8b2: the closing buffer (SND_MIX_CLOSE_*), and the glitches: the callback's counts and the device count of
	// the engines already released (Close adds each one's before it goes)
	std::atomic<unsigned int>	closing;
	std::atomic<unsigned int>	shortPasses;
	std::atomic<unsigned int>	refused;
	std::atomic<unsigned int>	errors;
	unsigned int		deviceGlitchesClosed;
};

#endif
