#ifndef __SND_AUDIORECORD_H__
#define __SND_AUDIORECORD_H__

#if defined( USE_SOUND_MIXER )

struct sndAudioRecordStatus_t
{
	bool			active;
	bool			applyMasterGain;
	float			elapsedSec;
	unsigned int	bytesWritten;
	unsigned int	droppedBlocks;
	float			peakLevel;
	char			path[MAX_OSPATH];
};

bool	SndAudioRecord_Start( const char* tag = NULL, bool applyMasterGain = true );
bool	SndAudioRecord_Stop();
void	SndAudioRecord_GetStatus( sndAudioRecordStatus_t& out );

#endif // USE_SOUND_MIXER

#endif // !__SND_AUDIORECORD_H__
