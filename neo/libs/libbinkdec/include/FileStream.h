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

#ifndef _BinkFileStream_h_
#define _BinkFileStream_h_

#include <string>
#include <iostream>
#include <fstream>
#include <stdint.h>

// Engine-header-free plain-C stream callbacks for reading Bink files from VFS / pack archives
struct BinkStreamCallbacks
{
	void*    user;
	int32_t  (*read)( void* user, uint8_t* dst, uint32_t bytes );
	int64_t  (*seek)( void* user, int64_t offset, int origin ); // origin: 0=cur, 1=start, 2=end; returns new pos or -1
	int64_t  (*tell)( void* user );
	int64_t  (*length)( void* user );
	void     (*close)( void* user ); // optional, invoked at most once in Close() / ~FileStream()
};

namespace BinkCommon {

class FileStream
{
	public:

		static const uint32_t kReadAheadSize = 32768u;

		FileStream();
		~FileStream();

		FileStream(const FileStream&) = delete;
		FileStream& operator=(const FileStream&) = delete;

		bool Open(const std::string &fileName);
		bool OpenStream(const BinkStreamCallbacks &callbacks);
		bool Is_Open();
		void Close();

		int32_t ReadBytes(uint8_t *data, uint32_t nBytes);

		uint32_t ReadUint32LE();
		uint32_t ReadUint32BE();

		uint16_t ReadUint16LE();
		uint16_t ReadUint16BE();

		uint8_t ReadByte();

		enum SeekDirection{
			kSeekCurrent = 0,
			kSeekStart   = 1,
			kSeekEnd     = 2
		};

		bool Seek(int64_t offset, SeekDirection = kSeekStart);
		bool Skip(int64_t offset);

		int64_t GetPosition();
		bool Is_Eos();

	private:
		bool RefillBuffer();

		std::ifstream file;

		bool                useStream;
		bool                streamEos;
		BinkStreamCallbacks callbacks;
		int64_t             streamPos;
		int64_t             bufStartPos;
		uint32_t            bufPos;
		uint32_t            bufValid;
		uint8_t             readBuf[kReadAheadSize];
};

} // close namespace BinkCommon

#endif
