/*
 * libbinkdec - Bink video decoder
 * Copyright (C) 2011 Barry Duncan
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

/* This code is based on the Bink decoder from the FFmpeg project which can be obtained from http://www.ffmpeg.org/
 * below is the license from FFmpeg
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/*
 * Bink video decoder
 * Copyright (c) 2009 Konstantin Shishkov
 * Copyright (C) 2011 Peter Ross <pross@xvid.org>
 *
 * This file is part of FFmpeg.
 *
 * FFmpeg is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * FFmpeg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with FFmpeg; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include "BinkDecoder.h"
#include "LogError.h"
#include "FFmpeg_includes.h"

std::vector<class BinkDecoder*> classInstances;

static BinkHandle RegisterBinkInstance(BinkDecoder *newDecoder)
{
	BinkHandle newHandle;
	newHandle.isValid = true;
	newHandle.instanceIndex = -1;

	// find a free slot if available
	for (size_t i = 0; i < classInstances.size(); i++)
	{
		if (!classInstances[i])
		{
			classInstances[i] = newDecoder;
			newHandle.instanceIndex = static_cast<int>(i);
			return newHandle;
		}
	}

	// add instance to global instance vector
	classInstances.push_back(newDecoder);

	// get a handle ID
	// SRS - added int cast for type consistency
	newHandle.instanceIndex = static_cast<int>(classInstances.size()) - 1;

	return newHandle;
}

BinkHandle Bink_Open(const char* fileName)
{
	BinkHandle newHandle;
	newHandle.isValid = false;
	newHandle.instanceIndex = -1;

	if (!fileName)
	{
		return newHandle;
	}

	BinkDecoder *newDecoder = new BinkDecoder();
	if (!newDecoder->Open(fileName))
	{
		delete newDecoder;
		return newHandle;
	}

	return RegisterBinkInstance(newDecoder);
}

BinkHandle Bink_OpenStream(const BinkStreamCallbacks &callbacks)
{
	BinkHandle newHandle;
	newHandle.isValid = false;
	newHandle.instanceIndex = -1;

	BinkDecoder *newDecoder = new BinkDecoder();
	if (!newDecoder->OpenStream(callbacks))
	{
		delete newDecoder;
		return newHandle;
	}

	return RegisterBinkInstance(newDecoder);
}

void Bink_Close(BinkHandle &handle)
{
	if (handle.instanceIndex < 0 || handle.instanceIndex >= static_cast<int>(classInstances.size()))
	{
		// invalid handle
		handle.instanceIndex = -1;
		handle.isValid = false;
		return;
	}

	if (!classInstances[handle.instanceIndex])
	{
		// invalid handle
		handle.instanceIndex = -1;
		handle.isValid = false;
		return;
	}

	// close bink decoder
	delete classInstances[handle.instanceIndex];
	classInstances[handle.instanceIndex] = 0;

	handle.instanceIndex = -1;
	handle.isValid = false;
}

uint32_t Bink_GetNumAudioTracks(BinkHandle &handle)
{
	if (handle.instanceIndex == -1)
		return 0;
	else
		return classInstances[handle.instanceIndex]->GetNumAudioTracks();
}

AudioInfo Bink_GetAudioTrackDetails(BinkHandle &handle, uint32_t trackIndex)
{
	return classInstances[handle.instanceIndex]->GetAudioTrackDetails(trackIndex);
}

/* Get a frame's worth of audio data. 
 * 
 * 'data' needs to be a pointer to allocated memory that this function will fill.
 * You can find the size (in bytes) to make this buffer by calling Bink_GetAudioTrackDetails()
 * and checking the 'idealBufferSize' member in the returned AudioInfo struct
 */
uint32_t Bink_GetAudioData(BinkHandle &handle, uint32_t trackIndex, int16_t *data)
{
	return classInstances[handle.instanceIndex]->GetAudioData(trackIndex, data);
}

uint32_t Bink_GetNumFrames(BinkHandle &handle)
{
	return classInstances[handle.instanceIndex]->GetNumFrames();
}

void Bink_GetFrameSize(BinkHandle &handle, uint32_t &width, uint32_t &height)
{
	width  = classInstances[handle.instanceIndex]->frameWidth;
	height = classInstances[handle.instanceIndex]->frameHeight;
}

uint32_t Bink_GetCurrentFrameNum(BinkHandle &handle)
{
	return classInstances[handle.instanceIndex]->GetCurrentFrameNum();
}

uint32_t Bink_GetNextFrame(BinkHandle &handle, YUVbuffer yuv)
{
	BinkDecoder *decoder = classInstances[handle.instanceIndex];

	uint32_t frameIndex = decoder->GetCurrentFrameNum();

	decoder->GetNextFrame(yuv);

	return frameIndex;
}

float Bink_GetFrameRate(BinkHandle &handle)
{
	return classInstances[handle.instanceIndex]->GetFrameRate();
}

void Bink_GotoFrame(BinkHandle &handle, uint32_t frameNum)
{
	classInstances[handle.instanceIndex]->GotoFrame(frameNum);
}

BinkDecoder::BinkDecoder()
{
	frameWidth = 0;
	frameHeight = 0;
	signature = 0;
	fileSize = 0;
	nFrames = 0;
	largestFrameSize = 0;
	fpsDividend = 0;
	fpsDivider = 1;
	videoFlags = 0;
	hasAlpha = false;
	swapPlanes = false;
	currentFrame = 0;
	col_lastval = 0;
	nAudioTracks = 0;
	for (int i = 0; i < BINK_NB_SRC; i++)
	{
		bundle[i].data = NULL;
	}
}

BinkDecoder::~BinkDecoder()
{
	for (uint32_t i = 0; i < planes.size(); i++)
	{
		delete[] planes[i].current;
		delete[] planes[i].last;
	}

	FreeBundles();

	for (uint32_t i = 0; i < audioTracks.size(); i++)
	{
		delete[] audioTracks[i]->buffer;
		delete[] audioTracks[i]->blockBuffer;

		if (kTransformTypeRDFT == audioTracks[i]->transformType)
			ff_rdft_end(&audioTracks[i]->trans.rdft);
		else if (kTransformTypeDCT == audioTracks[i]->transformType)
			ff_dct_end(&audioTracks[i]->trans.dct);

		delete audioTracks[i];
	}
}

uint32_t BinkDecoder::GetNumFrames()
{
	return nFrames;
}

uint32_t BinkDecoder::GetCurrentFrameNum()
{
	return currentFrame;
}

float BinkDecoder::GetFrameRate()
{
	return (float)fpsDividend / (float)fpsDivider;
}

void BinkDecoder::GotoFrame(uint32_t frameNum)
{
	// seek to the desired frame (clamp to valid range)
	currentFrame = (frameNum < nFrames) ? frameNum : nFrames;
}

bool BinkDecoder::Open(const std::string &fileName)
{
	// open the file (read only)
	if (!file.Open(fileName) || !file.Is_Open())
	{
		BinkCommon::LogError("Can't open file " + fileName);
		return false;
	}

	if (!OpenCommon())
	{
		file.Close();
		return false;
	}

	return true;
}

bool BinkDecoder::OpenStream(const BinkStreamCallbacks &callbacks)
{
	if (!file.OpenStream(callbacks) || !file.Is_Open())
	{
		BinkCommon::LogError("Can't open Bink stream");
		return false;
	}

	if (!OpenCommon())
	{
		file.Close();
		return false;
	}

	return true;
}

bool BinkDecoder::OpenCommon()
{
	// check the file signature
	signature = file.ReadUint32BE();
	if (file.Is_Eos() ||
		((signature != kBIKfID)
		&& (signature != kBIKgID)
		&& (signature != kBIKhID)
		&& (signature != kBIKiID)))
	{
		BinkCommon::LogError("Unknown Bink signature");
		return false;
	}

	const uint32_t rawFileSize = file.ReadUint32LE();
	if (file.Is_Eos() || rawFileSize > 0xFFFFFFFFu - 8u)
	{
		BinkCommon::LogError("Invalid Bink file size");
		return false;
	}
	fileSize = rawFileSize + 8u;

	nFrames = file.ReadUint32LE();
	if (file.Is_Eos() || nFrames == 0 || nFrames > 1000000u)
	{
		BinkCommon::LogError("Invalid header, invalid frame count");
		return false;
	}

	largestFrameSize = file.ReadUint32LE();
	if (file.Is_Eos() || largestFrameSize > fileSize)
	{
		BinkCommon::LogError("Largest frame size is greater than file size");
		return false;
	}

	// skip some unknown data
	if (!file.Skip(4))
	{
		BinkCommon::LogError("Truncated Bink header");
		return false;
	}

	frameWidth  = file.ReadUint32LE();
	frameHeight = file.ReadUint32LE();
	fpsDividend = file.ReadUint32LE();
	fpsDivider  = file.ReadUint32LE();
	videoFlags  = file.ReadUint32LE();

	if (file.Is_Eos() || frameWidth == 0 || frameWidth > 8192u || frameHeight == 0 || frameHeight > 8192u)
	{
		BinkCommon::LogError("Invalid header, invalid frame dimensions");
		return false;
	}

	if (fpsDividend == 0 || fpsDivider == 0)
	{
		BinkCommon::LogError("Invalid header, zero frame rate");
		return false;
	}

	nAudioTracks = file.ReadUint32LE();
	if (file.Is_Eos() || nAudioTracks > 16u)
	{
		BinkCommon::LogError("Invalid header, invalid audio track count");
		return false;
	}

	// audio is available
	if (nAudioTracks)
	{
		// skip some useless values (unknown and audio channels)
		if (!file.Skip(static_cast<int64_t>(4) * static_cast<int64_t>(nAudioTracks)))
		{
			BinkCommon::LogError("Truncated Bink audio header");
			return false;
		}

		for (uint32_t i = 0; i < nAudioTracks; i++)
		{
			uint16_t sampleRate = file.ReadUint16LE();
			uint16_t flags      = file.ReadUint16LE();
			if (file.Is_Eos())
			{
				BinkCommon::LogError("Truncated Bink audio track info");
				return false;
			}

			if (!CreateAudioTrack(sampleRate, flags))
			{
				BinkCommon::LogError("Failed to create Bink audio track");
				return false;
			}
		}

		// skip the audio track IDs
		if (!file.Skip(static_cast<int64_t>(4) * static_cast<int64_t>(nAudioTracks)))
		{
			BinkCommon::LogError("Truncated Bink audio track IDs");
			return false;
		}
	}

	// read the video frames (grow incrementally so tiny truncated streams cannot force huge allocations)
	frames.clear();
	frames.reserve(nFrames < 4096u ? nFrames : 4096u);

	uint32_t pos = 0;
	uint32_t nextPos = file.ReadUint32LE();
	if (file.Is_Eos())
	{
		BinkCommon::LogError("Truncated Bink frame table");
		return false;
	}

	for (uint32_t i = 0; i < nFrames; i++)
	{
		pos = nextPos;
		VideoFrame vf;
		if (i == nFrames - 1)
		{
			nextPos = fileSize;
			vf.keyFrame = 0;
		}
		else
		{
			nextPos = file.ReadUint32LE();
			if (file.Is_Eos())
			{
				BinkCommon::LogError("Truncated Bink frame table");
				return false;
			}
			vf.keyFrame = pos & 1;
		}

		pos &= ~1u;
		const uint32_t nextOffset = nextPos & ~1u;

		if (nextOffset < pos || (nextOffset - pos) > (1u << 28))
		{
			BinkCommon::LogError("Invalid Bink frame table entry");
			return false;
		}

		vf.offset = pos;
		vf.size   = nextOffset - pos;
		frames.push_back(vf);
	}

	// determine buffer sizes for audio tracks
	if (!file.Seek(frames[0].offset))
	{
		BinkCommon::LogError("Failed to seek to first Bink frame");
		return false;
	}

	for (uint32_t trackIndex = 0; trackIndex < audioTracks.size(); trackIndex++)
	{
		// check for audio
		uint32_t audioPacketSize = file.ReadUint32LE();
		if (file.Is_Eos())
		{
			BinkCommon::LogError("Truncated Bink audio header in frame 0");
			return false;
		}

		if (audioPacketSize >= 4)
		{
			// size in bytes of largest decoded audio
			uint32_t reportedSize = file.ReadUint32LE();
			if (file.Is_Eos() || reportedSize > (1u << 26))
			{
				BinkCommon::LogError("Invalid Bink audio buffer size");
				return false;
			}

			AudioTrack *track = audioTracks[trackIndex];

			// size in bytes
			track->bufferSize = reportedSize;
			if (reportedSize > 0)
			{
				track->buffer = new uint8_t[reportedSize]();
			}

			// skip to next audio track (and -4 for reportedSize int we read)
			if (!file.Skip(static_cast<int64_t>(audioPacketSize - 4u)))
			{
				BinkCommon::LogError("Truncated Bink audio packet in frame 0");
				return false;
			}
		}
		else
		{
			if (!file.Skip(static_cast<int64_t>(audioPacketSize)))
			{
				BinkCommon::LogError("Truncated Bink audio packet in frame 0");
				return false;
			}
		}
	}

	hasAlpha = (videoFlags & kFlagAlpha) != 0;
	swapPlanes = signature >= kBIKhID;

	InitBundles();
	InitTrees();

	// init plane memory
	Plane newPlane;

	// luma plane
	planes.push_back(newPlane);
	if (!planes.back().Init(frameWidth, frameHeight))
	{
		BinkCommon::LogError("Failed to initialize Bink luma plane");
		return false;
	}

	// chroma planes (round up for odd frame dimensions)
	const uint32_t chromaWidth  = (frameWidth + 1u) / 2u;
	const uint32_t chromaHeight = (frameHeight + 1u) / 2u;

	// 1
	planes.push_back(newPlane);
	if (!planes.back().Init(chromaWidth, chromaHeight))
	{
		BinkCommon::LogError("Failed to initialize Bink chroma plane 1");
		return false;
	}

	// 2
	planes.push_back(newPlane);
	if (!planes.back().Init(chromaWidth, chromaHeight))
	{
		BinkCommon::LogError("Failed to initialize Bink chroma plane 2");
		return false;
	}

	// alpha plane
	if (hasAlpha)
	{
		planes.push_back(newPlane);
		if (!planes.back().Init(frameWidth, frameHeight))
		{
			BinkCommon::LogError("Failed to initialize Bink alpha plane");
			return false;
		}
	}

	return true;
}

void BinkDecoder::GetNextFrame(YUVbuffer yuv)
{
	if (currentFrame >= nFrames)
	{
		return;
	}

	const uint32_t maxOutPlanes = (planes.size() < 3u) ? static_cast<uint32_t>(planes.size()) : 3u;

	// seek to frame offset
	if (!file.Seek(frames[currentFrame].offset))
	{
		for (uint32_t i = 0; i < maxOutPlanes; i++)
		{
			yuv[i].width  = planes[i].width;
			yuv[i].height = planes[i].height;
			yuv[i].pitch  = planes[i].pitch;
			yuv[i].data   = planes[i].last;
		}
		currentFrame++;
		return;
	}

	uint32_t frameSize = frames[currentFrame].size;

	for (uint32_t trackIndex = 0; trackIndex < audioTracks.size(); trackIndex++)
	{
		// reset bytes read per frame (we might not get any audio for this frame)
		audioTracks[trackIndex]->bytesReadThisFrame = 0;

		if (frameSize < 4u)
		{
			frameSize = 0;
			break;
		}

		// check for audio
		uint32_t audioPacketSize = file.ReadUint32LE();
		if (file.Is_Eos() || audioPacketSize > frameSize - 4u)
		{
			frameSize = 0;
			break;
		}

		frameSize -= 4u + audioPacketSize;

		if (audioPacketSize >= 4u)
		{
			uint32_t nSamples = file.ReadUint32LE();
			(void)nSamples;

			AudioPacket(trackIndex, audioPacketSize - 4u);
		}
		else
		{
			file.Skip(audioPacketSize);
		}
	}

	// get video packet
	if (frameSize > 0)
	{
		VideoPacket(frameSize);
	}

	// set planes data (strictly cap to 3 YUV planes so hasAlpha never overflows YUVbuffer[3])
	for (uint32_t i = 0; i < maxOutPlanes; i++)
	{
		yuv[i].width  = planes[i].width;
		yuv[i].height = planes[i].height;
		yuv[i].pitch  = planes[i].pitch;
		yuv[i].data   = planes[i].last;
	}

	// frame done
	currentFrame++;
}
