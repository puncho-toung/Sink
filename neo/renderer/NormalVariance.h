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
#ifndef __NORMALVARIANCE_H__
#define __NORMALVARIANCE_H__

/*
================================================================================================

	TRACK J ( WP-J12, WP-J12b ): normal variance in the normal map's red channel, its direction in blue ( NormalVariance.cpp )

WP-J12c: both the engine and rbdmap build NormalVariance.cpp and the DXT decoder, so a normal map that either converts
is packed: red and blue written into its own generated file, which keeps its name, its header and the encoders' level
sizes, with a trailer after its last level. The console command, its census and self-test and the two cvars are the
engine's only ( #if !defined( DMAP ) ).

================================================================================================
*/

class idBinaryImage;
class idFile;

// the widening's cap in GGX's alpha squared ( Tokuyoshi's 0.18, as the shaders' SpecularAAKernel ): a side file's red
// holds e = sqrt( 2 sigma^2 / cap ), and the shaders add cap * e * e
#define NORMAL_VARIANCE_CAP		0.18f

#if !defined( DMAP )
// WP-J12b: the stretched highlights' switch, read per view by the backend ( rpShading.z bit 32 )
extern idCVar r_normalVarianceAniso;

// the reviews of 2026-12-01 ( Neon 1 ): a bake on the load pacifier, for a caller that shows it ( the main thread at a
// level load ): Begin before the bake ( its size on the pacifier, the bar from 0 ), Step as the bake's nvBakeProgressFn_t,
// End after the bake ( one log line: the steps, the share reached, the time ). Main thread only
void	R_NormalVariancePacifierBegin( int width, int height );
void	R_NormalVariancePacifierStep( int level, int numLevels, float done );
void	R_NormalVariancePacifierEnd( const char* name );
#endif

// true when base is a chain the bake takes: 2D, DXT5, CFM_NORMAL_DXT5, more than one level, every level whole
bool	R_NormalVarianceEligible( const idBinaryImage& base );

// the side file's key, kept where a generated file keeps its source time: a CRC-32 of the base chain ( its header's
// texture type, format, colour format, size and level count, then every level's level, slice, width, height and block
// bytes, and those bytes ). Never 0, which LoadFromGeneratedFile would take as "no time to compare"
uint32	R_NormalVarianceBaseCRC( const idBinaryImage& base );

// the side file's generated name: the base's resolved generated name with _nv2 before any extension
// ( foo#__0300 -> foo#__0300_nv2, foo#__0300_m1 -> foo#__0300_m1_nv2 ). WP-J12b: _nv2, not WP-J12's _nv, as blue now holds
// the anisotropy: a build of either kind neither reads nor overwrites the other's files ( the director's decision 5 )
#define NORMAL_VARIANCE_SIDE_SUFFIX	"_nv2"
void	R_NormalVarianceSideName( idStr& sideName, const char* generatedName );

// ---- WP-J12c: the packed base ----
// the bake's version, written in a packed base's trailer: a build re-derives in place a base packed by a lower version,
// never one of a higher version ( the director's decision 2 )
#define NORMAL_VARIANCE_PACK_VERSION	1

// a packed base's trailer, 16 bytes after its last level: "NVPK", the bake's version and the CRC-32 of the packed chain
// ( R_NormalVarianceBaseCRC ), both big-endian like the rest of the file, then "J12C". Older builds, rbdmap and TbLitLib
// read exactly numLevels levels and never the end of the file
#define NORMAL_VARIANCE_TRAILER_BYTES	16

// what a normal map's generated file holds, as R_NormalVarianceLoadBase read it
struct nvBaseFile_t
{
	int		packVersion;	// the trailer's bake version; 0 when there is none, or it is cut or damaged, or with the CRC
							// checked not this chain's
	bool	levelsWhole;	// every level holds the bytes the encoders write ( ( w + 3 ) / 4 * ( h + 3 ) / 4 * 16 ), nothing missing
	bool	cut;			// the file ends inside its levels: LoadFromGeneratedFile accepts a short last read
	bool	crcChecked;		// review fix F6: the trailer's CRC was checked against the chain ( verifyCrc )
	bool	damaged;		// review fix F7: a whole trailer whose CRC fails ( crcChecked ), or whose version is not above 0
	uint32	trailerCrc;		// big-endian swapped CRC read from a whole trailer
	bool	hasTrailer;		// whole trailer with valid magics and version > 0 was read
	int		length;			// the file's length
	idStr	fullPath;		// the file's own path ( idFile::GetFullPath ): an OS path for a loose file, the relative
							// name for a pack's entry or a file the prefetch store served

	nvBaseFile_t() : packVersion( 0 ), levelsWhole( false ), cut( false ), crcChecked( false ), damaged( false ), trailerCrc( 0 ), hasTrailer( false ), length( 0 ) { }
};

// a generated file into image through LoadFromGeneratedFile, then, for a 2D DXT5 CFM_NORMAL_DXT5 chain, its trailer and
// its length read from the same file ( baseFile ). The other images' state is left at its defaults. Returns the file's
// time, FILE_NOT_FOUND_TIMESTAMP as LoadFromGeneratedFile does. Review fix F6: the trailer's CRC-32 over the whole chain
// only with verifyCrc ( an engine load with a command list and the setting on, and the probe ); without it a whole
// trailer is taken by its magics, version and length
ID_TIME_T	R_NormalVarianceLoadBase( idBinaryImage& image, ID_TIME_T sourceFileTime, nvBaseFile_t& baseFile, bool verifyCrc );
bool		R_NormalVarianceLoadBaseFrom( idBinaryImage& image, idFile* file, ID_TIME_T sourceFileTime, nvBaseFile_t& baseFile, bool verifyCrc );

// review fix F7: a base a load builds again from its source: cut inside its levels, or damaged. Without a source it is
// used as it is ( and a damaged one takes its side file with the setting on )
bool		R_NormalVarianceBaseStale( const nvBaseFile_t& baseFile, bool hasSource );
// the file's part of the test for packing in place: whole levels as the encoders size them, not cut, not damaged ( never
// packed over: review fix F7 ), and no trailer of this bake or a later one
bool		R_NormalVarianceBaseMayPack( const nvBaseFile_t& baseFile );

// a generated file's bytes as WriteGeneratedFile lays them out, each level's dataSize the encoders' block bytes ( not a
// loaded image's GPU-padded size ), and with trailer the packed base's trailer after its last level. Every write is
// checked: false when the file came up short
bool		R_NormalVarianceWriteBase( idFile* file, const idBinaryImage& image, ID_TIME_T sourceFileTime, bool trailer );

// the temporary file a packed base is written to before it is renamed over the base ( idBinaryImage::
// WritePackedGeneratedFile ): review fix F3, <generated file>.<pid>.<sequence>.tmp under fs_basepath, opened for writing
// ( which no .bimage listing matches ); NULL when it cannot be opened ( a folder that cannot be written )
idFile*		R_NormalVarianceOpenTemporary( const char* generatedName );
// true when R_NormalVarianceOpenTemporary can open and remove a temporary file under fs_basepath ( read-only trees return false )
bool		R_NormalVarianceProbeWritable( const char* generatedName );
// that name, a new one each call ( a process-wide atomic sequence ), for the generated file binaryFileName
void		R_NormalVarianceTemporaryName( idStr& temporaryName, const char* binaryFileName );
// true when temporaryName is a temporary file of binaryFileName's: it begins with binaryFileName and a dot and ends in .tmp
bool		R_NormalVarianceIsTemporaryOf( const char* temporaryName, const char* binaryFileName );

// review fix F1: a conversion's write, the bake and the write kept apart. With packedBaked, packed ( PackNormalVarianceFrom
// of im ) through the checked writer into temporary ( R_NormalVarianceOpenTemporary's ) and its orphan _nv2 removed; when
// that fails nothing on disk changes, never the unchecked WriteGeneratedFile, and the caller uploads packed from memory.
// Without packedBaked, im through WriteGeneratedFile as before ( temporary NULL ). Returns the written file's time,
// FILE_NOT_FOUND_TIMESTAMP when nothing was written
ID_TIME_T	R_NormalVarianceWriteConversion( idBinaryImage& im, idBinaryImage& packed, bool packedBaked, ID_TIME_T sourceFileTime, idFile* temporary );

// blockBytes of BC3 blocks with red and blue cleared in both colour endpoints, as the encoders leave them: what
// DecompressNormalMapDXT5 needs of a packed base, which it would read with red as a rotation and blue as a scale ( a
// packed level 0's blue 15 is a scale of 16 ). The TrenchBroom exporter decodes a copy of level 0 so cleared; a plain
// base's blocks are unchanged by it
void		R_NormalVarianceClearRedBlue( byte* blocks, int blockBytes );

// the _nv2 side file of the base generatedName names, removed under fs_basepath and fs_savepath ( never inside a pack ):
// called once its base is packed, never at a later load ( the director's decision 7 )
void		R_NormalVarianceRemoveSideFile( const char* generatedName );
// ---- end WP-J12c ----

#endif // __NORMALVARIANCE_H__
