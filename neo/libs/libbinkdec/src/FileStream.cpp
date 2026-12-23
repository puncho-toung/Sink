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

#include "FileStream.h"
#include <stdlib.h>
#include <string.h>

namespace BinkCommon {

FileStream::FileStream()
	: useStream(false)
	, streamEos(false)
	, streamPos(0)
	, bufStartPos(0)
	, bufPos(0)
	, bufValid(0)
{
	memset(&callbacks, 0, sizeof(callbacks));
}

FileStream::~FileStream()
{
	Close();
}

bool FileStream::Open(const std::string &fileName)
{
	Close();
	file.clear();
	file.open(fileName.c_str(), std::ifstream::in | std::ifstream::binary);
	if (!file.is_open())
	{
		// log error
		return false;
	}

	return true;
}

bool FileStream::OpenStream(const BinkStreamCallbacks &inCallbacks)
{
	Close();

	if (!inCallbacks.read || !inCallbacks.seek || !inCallbacks.tell || !inCallbacks.length)
	{
		if (inCallbacks.close)
		{
			inCallbacks.close(inCallbacks.user);
		}
		return false;
	}

	const int64_t initialPos = inCallbacks.tell(inCallbacks.user);
	if (initialPos < 0)
	{
		if (inCallbacks.close)
		{
			inCallbacks.close(inCallbacks.user);
		}
		return false;
	}

	callbacks   = inCallbacks;
	useStream   = true;
	streamEos   = false;
	streamPos   = initialPos;
	bufStartPos = initialPos;
	bufPos      = 0;
	bufValid    = 0;
	return true;
}

bool FileStream::Is_Open()
{
	return useStream || file.is_open();
}

void FileStream::Close()
{
	if (useStream)
	{
		void (*closeFn)(void*) = callbacks.close;
		void *userPtr = callbacks.user;
		memset(&callbacks, 0, sizeof(callbacks));
		useStream   = false;
		streamEos   = false;
		streamPos   = 0;
		bufStartPos = 0;
		bufPos      = 0;
		bufValid    = 0;
		if (closeFn)
		{
			closeFn(userPtr);
		}
	}

	if (file.is_open())
	{
		file.close();
	}
}

bool FileStream::RefillBuffer()
{
	// Caller guarantees buffer is completely drained (bufPos == bufValid),
	// so underlying cursor is exactly at streamPos.
	bufStartPos = streamPos;
	bufPos      = 0;
	bufValid    = 0;

	const int32_t got = callbacks.read(callbacks.user, readBuf, kReadAheadSize);
	if (got <= 0)
	{
		streamEos = true;
		return false;
	}

	bufValid = static_cast<uint32_t>(got);
	return true;
}

int32_t FileStream::ReadBytes(uint8_t *data, uint32_t nBytes)
{
	if (nBytes == 0)
	{
		return 0;
	}

	if (useStream)
	{
		uint32_t totalRead = 0;

		// 1. Drain any remaining buffered bytes first.
		const uint32_t avail = bufValid - bufPos;
		if (avail > 0)
		{
			const uint32_t take = (nBytes < avail) ? nBytes : avail;
			memcpy(data, readBuf + bufPos, take);
			bufPos    += take;
			streamPos += static_cast<int64_t>(take);
			data      += take;
			nBytes    -= take;
			totalRead += take;
			if (nBytes == 0)
			{
				return static_cast<int32_t>(totalRead);
			}
		}

		if (streamEos)
		{
			return static_cast<int32_t>(totalRead);
		}

		// Buffer is now empty; underlying cursor == streamPos.
		// 2. Bypass read-ahead buffer for large requests (>= 32 KiB).
		if (nBytes >= kReadAheadSize)
		{
			bufPos      = 0;
			bufValid    = 0;
			bufStartPos = streamPos;

			while (nBytes > 0)
			{
				const uint32_t chunk = (nBytes > 0x40000000u) ? 0x40000000u : nBytes;
				const int32_t got = callbacks.read(callbacks.user, data, chunk);
				if (got <= 0)
				{
					streamEos = true;
					break;
				}
				const uint32_t ugot = static_cast<uint32_t>(got);
				data       += ugot;
				nBytes     -= ugot;
				streamPos  += static_cast<int64_t>(ugot);
				bufStartPos = streamPos;
				totalRead  += ugot;
			}
			return static_cast<int32_t>(totalRead);
		}

		// 3. Refill 32 KiB read-ahead buffer and serve remaining small request.
		while (nBytes > 0)
		{
			if (!RefillBuffer())
			{
				break;
			}
			const uint32_t take = (nBytes < bufValid) ? nBytes : bufValid;
			memcpy(data, readBuf, take);
			bufPos    += take;
			streamPos += static_cast<int64_t>(take);
			data      += take;
			nBytes    -= take;
			totalRead += take;
		}
		return static_cast<int32_t>(totalRead);
	}

	file.read(reinterpret_cast<char*>(data), static_cast<std::streamsize>(nBytes));

	if (file.eof()) {
		return 0;
	}
	else if (file.fail()) {
		return 0;
	}
	else if (file.bad()) {
		return 0;
	}

	return static_cast<int32_t>(file.gcount());
}

uint32_t FileStream::ReadUint32LE()
{
	if (useStream)
	{
		uint8_t b[4] = { 0, 0, 0, 0 };
		ReadBytes(b, 4);
		return static_cast<uint32_t>(b[0])
			| (static_cast<uint32_t>(b[1]) << 8)
			| (static_cast<uint32_t>(b[2]) << 16)
			| (static_cast<uint32_t>(b[3]) << 24);
	}

	uint32_t value = 0;
	file.read(reinterpret_cast<char*>(&value), 4);
	return value;
}

uint32_t FileStream::ReadUint32BE()
{
	if (useStream)
	{
		uint8_t b[4] = { 0, 0, 0, 0 };
		ReadBytes(b, 4);
		return (static_cast<uint32_t>(b[0]) << 24)
			| (static_cast<uint32_t>(b[1]) << 16)
			| (static_cast<uint32_t>(b[2]) << 8)
			| static_cast<uint32_t>(b[3]);
	}

	uint32_t value = 0;
	file.read(reinterpret_cast<char*>(&value), 4);
#ifdef _MSC_VER
	return _byteswap_ulong(value);
#else // DG: provide alternative for GCC/clang
	return __builtin_bswap32(value);
#endif
}

uint16_t FileStream::ReadUint16LE()
{
	if (useStream)
	{
		uint8_t b[2] = { 0, 0 };
		ReadBytes(b, 2);
		return static_cast<uint16_t>(
			static_cast<uint16_t>(b[0])
			| (static_cast<uint16_t>(b[1]) << 8));
	}

	uint16_t value = 0;
	file.read(reinterpret_cast<char*>(&value), 2);
	return value;
}

uint16_t FileStream::ReadUint16BE()
{
	if (useStream)
	{
		uint8_t b[2] = { 0, 0 };
		ReadBytes(b, 2);
		return static_cast<uint16_t>(
			(static_cast<uint16_t>(b[0]) << 8)
			| static_cast<uint16_t>(b[1]));
	}

	uint16_t value = 0;
	file.read(reinterpret_cast<char*>(&value), 2);
#ifdef _MSC_VER
	return _byteswap_ushort(value);
#else // DG: provide alternative for GCC/clang
	return __builtin_bswap16(value);
#endif
}

uint8_t FileStream::ReadByte()
{
	if (useStream)
	{
		if (bufPos < bufValid)
		{
			const uint8_t value = readBuf[bufPos++];
			streamPos++;
			return value;
		}
		uint8_t value = 0;
		ReadBytes(&value, 1);
		return value;
	}

	uint8_t value = 0;
	file.read(reinterpret_cast<char*>(&value), 1);
	return value;
}

bool FileStream::Seek(int64_t offset, SeekDirection direction)
{
	if (useStream)
	{
		int64_t targetPos = 0;
		if (kSeekStart == direction)
		{
			targetPos = offset;
		}
		else if (kSeekCurrent == direction)
		{
			targetPos = streamPos + offset;
		}
		else if (kSeekEnd == direction)
		{
			const int64_t len = callbacks.length(callbacks.user);
			if (len < 0)
			{
				return false;
			}
			targetPos = len + offset;
		}
		else
		{
			return false;
		}

		if (targetPos < 0)
		{
			return false;
		}

		// Fast-path: targetPos lies inside the buffered window [bufStartPos, bufStartPos + bufValid].
		if (bufValid > 0 &&
			targetPos >= bufStartPos &&
			targetPos <= bufStartPos + static_cast<int64_t>(bufValid))
		{
			bufPos    = static_cast<uint32_t>(targetPos - bufStartPos);
			streamPos = targetPos;
			streamEos = false;
			return true;
		}

		const int64_t newPos = callbacks.seek(callbacks.user, targetPos, kSeekStart);
		if (newPos < 0)
		{
			bufPos    = 0;
			bufValid  = 0;
			streamEos = true;
			const int64_t actualPos = callbacks.tell(callbacks.user);
			if (actualPos >= 0)
			{
				streamPos   = actualPos;
				bufStartPos = actualPos;
			}
			return false;
		}

		bufPos      = 0;
		bufValid    = 0;
		bufStartPos = newPos;
		streamPos   = newPos;
		streamEos   = false;
		return true;
	}

	if (file.eof() && !file.bad())
	{
		file.clear();
	}

	if (kSeekStart == direction) {
		file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
	}
	else if (kSeekCurrent == direction) {
		file.seekg(static_cast<std::streamoff>(offset), std::ios::cur);
	}
	else if (kSeekEnd == direction) {
		file.seekg(static_cast<std::streamoff>(offset), std::ios::end);
	}
	else {
		return false;
	}

	if (file.bad())
	{
		// todo
		return false;
	}
	if (file.fail())
	{
		// todo
		return false;
	}

	return true;
}

bool FileStream::Skip(int64_t offset)
{
	return Seek(offset, kSeekCurrent);
}

bool FileStream::Is_Eos()
{
	if (useStream)
	{
		return streamEos;
	}
	return file.eof();
}

int64_t FileStream::GetPosition()
{
	if (useStream)
	{
		return streamPos;
	}
	return static_cast<int64_t>(file.tellg());
}

} // close namespace BinkCommon

