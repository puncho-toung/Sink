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

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "RenderCommon.h"
#include "ColorLut.h"

#define STBI_NO_STDIO
#include "../libs/stb/stb_image.h"		// the implementation is Image_files.cpp's

// track K ( WP-K1 ): the colour LUT. The names are the owner's ( plan row K-6 )
idCVar r_lut( "r_lut", "1", CVAR_RENDERER | CVAR_ARCHIVE | CVAR_BOOL | CVAR_NEW, "the map's colour LUT: 1 reads the table named by r_lutName after the ACES curve and the gamma, in the main view; 0 draws the picture without it, byte for byte" );
idCVar r_lutName( "r_lutName", "", CVAR_RENDERER | CVAR_NEW, "the colour LUT: a strip in base/luts/ without its extension; set from the worldspawn's key \"lut\" at every map spawn and savegame load, empty = none" );
idCVar r_lutStrength( "r_lutStrength", "1", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "the colour LUT's strength: 0 the picture without it, 1 the full table; set from the worldspawn's key \"lut_strength\"", 0.0f, 1.0f );
idCVar r_lutDebug( "r_lutDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "1 draws the neutral strip, one pixel a cell, in the view's corner ahead of the table, so the corner shows the active table exactly ( lutProbe reads it back ); 2 draws the 256 greys 0 to 255 there instead, 4 pixels each, through the picture's own filtered tap ( lutProbe compares them with the CPU's trilinear tap of the table )", 0, 2 );

idColorLut colorLut;

/*
========================
idColorLut::idColorLut
========================
*/
idColorLut::idColorLut()
{
	table = NULL;
	serial = 0;
	active = false;
	builtStrength = 0.0f;
	builtReload = 0;
	built = false;
	reloadRequests = 0;
	uploads = 0;
	probeRequested = false;
	probeStrength = 0.0f;
	latchedOn = false;
	latchedDebug = 0;
	probeMode = 0;
}

/*
========================
idColorLut::Shutdown
========================
*/
void idColorLut::Shutdown()
{
	ClearCache();
	if( table != NULL )
	{
		Mem_Free( table );
		table = NULL;
	}
	// the global's strings are destroyed after idLib::ShutDown: leave them nothing on the heap
	builtName.Clear();
	probeName.Clear();
	probeCompare.Clear();
	cache.Clear();
	active = false;
	built = false;
	probeRequested = false;
	latchedOn = false;
	latchedDebug = 0;
	probeMode = 0;
}

/*
========================
idColorLut::ClearCache
========================
*/
void idColorLut::ClearCache()
{
	for( int i = 0; i < cache.Num(); i++ )
	{
		if( cache[i]->rgb != NULL )
		{
			Mem_Free( cache[i]->rgb );
		}
		delete cache[i];
	}
	cache.Clear();
}

/*
========================
idColorLut::FindStrip

Reads luts/<name>.png, else luts/<name>.tga, once and keeps it, resampled to 32 steps, until the cache is emptied. A
missing, unreadable or misshapen file warns once and is kept as invalid, so it is not read again in every rebuild.
Decoded by stb_image from memory, not by R_LoadImage, whose TGA loader stops the map with common->Error on a bad file
and which would fall back to a JPEG, an EXR or an HDR of the same name
========================
*/
const colorLutStrip_t* idColorLut::FindStrip( const char* name )
{
	for( int i = 0; i < cache.Num(); i++ )
	{
		if( cache[i]->name.Icmp( name ) == 0 )
		{
			return cache[i];
		}
	}

	colorLutStrip_t* strip = new( TAG_RENDER ) colorLutStrip_t;
	strip->name = name;
	strip->valid = false;
	strip->rgb = NULL;
	cache.Append( strip );

	if( idStr::FindChar( name, '/' ) >= 0 || idStr::FindChar( name, '\\' ) >= 0 || idStr::FindChar( name, ':' ) >= 0 || idStr::FindText( name, ".." ) >= 0 )
	{
		common->Warning( "colour LUT '%s': a name under luts/ without a path or an extension is wanted; the map draws without a LUT", name );
		return strip;
	}

	byte* pic = NULL;
	int width = 0;
	int height = 0;
	const char* extensions[2] = { "png", "tga" };
	for( int e = 0; e < 2 && pic == NULL; e++ )
	{
		void* buffer = NULL;
		const int length = fileSystem->ReadFile( va( "luts/%s.%s", name, extensions[e] ), &buffer );
		if( buffer == NULL )
		{
			continue;
		}
		int components = 0;
		// review K-a: the shape from the header first, so a file that is not a strip is never decoded whole ( a
		// 20000 x 20000 picture named by a map's key would take 1.6 GB for a moment )
		// ( the height is tested before height * height, which overflows an int from 46341 up: review K-a, Neon 3 )
		if( stbi_info_from_memory( ( const stbi_uc* )buffer, length, &width, &height, &components ) &&
				( ( height != 16 && height != 32 && height != 64 ) || width != height * height ) )
		{
			fileSystem->FreeFile( buffer );
			common->Warning( "colour LUT '%s': the strip is %i x %i; it must be n * n wide and n high, n 16, 32 or 64; the map draws without a LUT", name, width, height );
			return strip;
		}
		pic = stbi_load_from_memory( ( const stbi_uc* )buffer, length, &width, &height, &components, 4 );
		fileSystem->FreeFile( buffer );
		if( pic == NULL )
		{
			common->Warning( "colour LUT '%s': luts/%s.%s could not be read ( %s )", name, name, extensions[e], stbi_failure_reason() );
		}
	}
	if( pic == NULL )
	{
		common->Warning( "colour LUT '%s': no readable strip luts/%s.png or .tga, the map draws without a LUT", name, name );
		return strip;
	}

	const int n = height;
	// review K-a ( Neon 3 ): n first, so n * n is only formed for 16, 32 or 64 ( a taller file overflowed the int )
	if( ( n != 16 && n != 32 && n != 64 ) || width != n * n )
	{
		common->Warning( "colour LUT '%s': the strip is %i x %i; it must be n * n wide and n high, n 16, 32 or 64; the map draws without a LUT", name, width, height );
		stbi_image_free( pic );
		return strip;
	}

	// 32 steps from n: each step at ( n - 1 ) / 31 of the file's cells, trilinear between them ( exact at n = 32 )
	strip->rgb = ( float* )Mem_Alloc( COLOR_LUT_TEXELS * 3 * sizeof( float ), TAG_RENDER );
	const float scale = ( float )( n - 1 ) / ( float )( COLOR_LUT_SIZE - 1 );
	for( int b = 0; b < COLOR_LUT_SIZE; b++ )
	{
		const float fb = b * scale;
		const int b0 = idMath::ClampInt( 0, n - 2, ( int )fb );
		const float tb = fb - b0;
		for( int g = 0; g < COLOR_LUT_SIZE; g++ )
		{
			const float fg = g * scale;
			const int g0 = idMath::ClampInt( 0, n - 2, ( int )fg );
			const float tg = fg - g0;
			for( int r = 0; r < COLOR_LUT_SIZE; r++ )
			{
				const float fr = r * scale;
				const int r0 = idMath::ClampInt( 0, n - 2, ( int )fr );
				const float tr = fr - r0;
				float* out = &strip->rgb[( ( b * COLOR_LUT_SIZE + g ) * COLOR_LUT_SIZE + r ) * 3];
				for( int c = 0; c < 3; c++ )
				{
					float sum = 0.0f;
					for( int corner = 0; corner < 8; corner++ )
					{
						const int dr = corner & 1;
						const int dg = ( corner >> 1 ) & 1;
						const int db = ( corner >> 2 ) & 1;
						const float w = ( dr ? tr : 1.0f - tr ) * ( dg ? tg : 1.0f - tg ) * ( db ? tb : 1.0f - tb );
						if( w == 0.0f )
						{
							continue;
						}
						const int x = ( b0 + db ) * n + r0 + dr;
						const int y = g0 + dg;
						sum += w * pic[( y * width + x ) * 4 + c];
					}
					out[c] = sum * ( 1.0f / 255.0f );
				}
			}
		}
	}
	stbi_image_free( pic );
	strip->valid = true;
	return strip;
}

/*
========================
idColorLut::BuildTable

The strip mixed with the neutral table by the strength and packed to 10 bits a channel. Ten bits hold the neutral
table exactly ( 1023 / 31 = 33 ) and an 8-bit strip's codes to an eighth of a code.
========================
*/
void idColorLut::BuildTable( const colorLutStrip_t* strip, const float strength, uint32* out ) const
{
	for( int b = 0; b < COLOR_LUT_SIZE; b++ )
	{
		for( int g = 0; g < COLOR_LUT_SIZE; g++ )
		{
			for( int r = 0; r < COLOR_LUT_SIZE; r++ )
			{
				const int texel = ( b * COLOR_LUT_SIZE + g ) * COLOR_LUT_SIZE + r;
				const float neutral[3] = { r / 31.0f, g / 31.0f, b / 31.0f };
				uint32 packed = 3u << 30;
				for( int c = 0; c < 3; c++ )
				{
					const float v = idMath::ClampFloat( 0.0f, 1.0f, neutral[c] + strength * ( strip->rgb[texel * 3 + c] - neutral[c] ) );
					packed |= ( uint32 )idMath::Ftoi( v * 1023.0f + 0.5f ) << ( 10 * c );
				}
				out[texel] = packed;
			}
		}
	}
}

/*
========================
idColorLut::Checksum

FNV-1a over the packed table's bytes, little-endian: what lutProbe prints, so a strip made elsewhere ( SinkBroom's
sampler, WP-K3 ) can be matched with the engine's table
========================
*/
uint32 idColorLut::Checksum( const uint32* packed ) const
{
	uint32 h = 2166136261u;
	for( int i = 0; i < COLOR_LUT_TEXELS; i++ )
	{
		for( int k = 0; k < 4; k++ )
		{
			h ^= ( packed[i] >> ( 8 * k ) ) & 0xFFu;
			h *= 16777619u;
		}
	}
	return h;
}

/*
========================
idColorLut::Update

Once a frame, at the frame's still point ( idRenderBackend::CheckCVars, from SwapCommandBuffers_FinishRendering: the
game thread joined, the console's commands run, the backend idle ), so no draw reads a cvar the game thread may be
writing ( a script's sys.setcvar, a multiplayer restart's spawn ): the switches are latched here for the frame to come.
Compares the cvars and the reload counter with what the table was built from; rebuilds only on a change. A rebuild that makes a table bumps the serial, so the tonemap pass uploads it once.
A name that cannot be loaded, an empty name or a strength of 0 leaves no table: the draw is the one without a LUT.
========================
*/
void idColorLut::Update()
{
	latchedOn = r_lut.GetBool();
	latchedDebug = idMath::ClampInt( 0, 2, r_lutDebug.GetInteger() );
	const int reload = reloadRequests;
	if( !latchedOn )
	{
		// the keys or reloadLuts while the LUT is off: forget the table, so r_lut 1 builds the map's and nothing reports
		// the map before's as active; a plain 1 -> 0 -> 1 on one map keeps it ( no upload )
		if( reload != builtReload )
		{
			ClearCache();
			builtReload = reload;
			built = false;
			active = false;
		}
		return;
	}

	const char* name = r_lutName.GetString();
	float strength = r_lutStrength.GetFloat();
	strength = IsNAN( strength ) ? 0.0f : idMath::ClampFloat( 0.0f, 1.0f, strength );

	if( built && reload == builtReload && strength == builtStrength && builtName.Icmp( name ) == 0 )
	{
		return;
	}

	if( reload != builtReload )
	{
		ClearCache();
	}

	built = true;
	builtName = name;
	builtStrength = strength;
	builtReload = reload;
	active = false;

	if( name[0] == '\0' || strength <= 0.0f )
	{
		return;
	}

	const colorLutStrip_t* strip = FindStrip( name );
	if( !strip->valid )
	{
		return;
	}

	if( table == NULL )
	{
		table = ( uint32* )Mem_Alloc( COLOR_LUT_TEXELS * sizeof( uint32 ), TAG_RENDER );
	}
	BuildTable( strip, strength, table );
	active = true;
	serial++;
}

/*
========================
idColorLut::WantedForView

Only the main view is graded: a mirror, a portal or a remote camera reaches the screen through the main view's
tonemap and is graded there, once; the portal sky's view, a GUI's 3D world and an envshot face are not the main view,
and bakes never reach the tonemap draw. While the map's keys wait for the next Update ( the frames between a map's
load or restore and the frame's still point ) nothing is graded: the table still held is the map before's
========================
*/
bool idColorLut::WantedForView( const viewDef_t* viewDef ) const
{
	return latchedOn && active && reloadRequests == builtReload && viewDef != NULL && viewDef->isMainView;
}

/*
========================
idColorLut::DebugStrip
========================
*/
int idColorLut::DebugStrip() const
{
	return latchedDebug;
}

/*
========================
idColorLut::NoteUpload

One line an upload: the gate "one upload a map change, a load and a typed name, none between" reads these
========================
*/
void idColorLut::NoteUpload()
{
	uploads++;
	common->Printf( "colour LUT: upload %i, '%s' at strength %g, table %08x, frame %i\n", uploads, builtName.c_str(), builtStrength, Checksum( table ), tr.frameCount );
}

/*
========================
idColorLut::RequestReload

Any thread: the next Update empties the cache, reads the strip again and rebuilds the table ( one upload )
========================
*/
void idColorLut::RequestReload()
{
	Sys_InterlockedIncrement( reloadRequests );
}

/*
========================
idColorLut::List
========================
*/
void idColorLut::List()
{
	const char* extensions[2] = { ".png", ".tga" };
	int count = 0;
	for( int e = 0; e < 2; e++ )
	{
		idFileList* files = fileSystem->ListFiles( "luts", extensions[e], true );
		for( int i = 0; i < files->GetNumFiles(); i++ )
		{
			idStr name = files->GetFile( i );
			name.StripFileExtension();
			common->Printf( "%-32s %s%s\n", name.c_str(), extensions[e], ( active && builtName.Icmp( name ) == 0 ) ? "  ( active )" : "" );
			count++;
		}
		fileSystem->FreeFileList( files );
	}
	common->Printf( "%i strips in luts/; r_lut %i, r_lutName '%s', r_lutStrength %g\n", count, r_lut.GetInteger(), r_lutName.GetString(), r_lutStrength.GetFloat() );
}

/*
========================
idColorLut::ProbeCommand
========================
*/
void idColorLut::ProbeCommand( const char* compareName )
{
	if( active && table != NULL )
	{
		common->Printf( "lutProbe: active '%s' strength %g uploads %i table %08x\n", builtName.c_str(), builtStrength, uploads, Checksum( table ) );
	}
	else
	{
		common->Printf( "lutProbe: no active LUT ( r_lut %i, r_lutName '%s', r_lutStrength %g ) uploads %i\n", r_lut.GetInteger(), r_lutName.GetString(), r_lutStrength.GetFloat(), uploads );
	}

	probeName = compareName;
	if( !r_lut.GetBool() || !active )
	{
		common->Printf( "lutProbe: no readback without an active LUT\n" );
		probeRequested = false;
		return;
	}
	if( r_lutDebug.GetInteger() == 0 )
	{
		common->Printf( "lutProbe: r_lutDebug is 0, no readback ( set it to 1 or 2 and probe again )\n" );
		probeRequested = false;
		return;
	}
	probeRequested = true;
}

/*
========================
idColorLut::TakeProbeRequest
========================
*/
bool idColorLut::TakeProbeRequest()
{
	const bool requested = probeRequested;
	probeRequested = false;
	if( requested )
	{
		probeCompare = probeName.Length() ? probeName : builtName;
		probeStrength = builtStrength;
		probeMode = latchedDebug;	// TRACK K ( WP-K1, review K-a ): the strip or the grey ramp, as the copied frame drew it
	}
	return requested;
}

/*
========================
idColorLut::ProbeCompare

The strip as the tonemap wrote it against the table built from the named strip ( the active one by default ) at the
active strength, each 10-bit entry as the 8-bit target stores it. Prints the largest and the mean difference in codes
and "pass" within one code, and writes the readback as lutprobe.ppm to the save path, so a script can compare it with
the file itself; at r_lutDebug 2 the 256 greys against the exact trilinear tap, written as lutgrey/<strip>.ppm
========================
*/
void idColorLut::ProbeCompare( const byte* rgba8, size_t rowPitch )
{
	const char* name = probeCompare.c_str();
	if( name[0] == '\0' )
	{
		return;
	}
	const colorLutStrip_t* strip = FindStrip( name );
	if( !strip->valid )
	{
		common->Printf( "lutProbe: no strip '%s' to compare with\n", name );
		return;
	}

	uint32* expected = ( uint32* )Mem_Alloc( COLOR_LUT_TEXELS * sizeof( uint32 ), TAG_RENDER );
	BuildTable( strip, probeStrength, expected );

	int maxDiff = 0;
	double sumDiff = 0.0;
	// ---- TRACK K ( WP-K1, review K-a ): r_lutDebug 2, the grey ramp through the filtered tap. Each pixel against the
	// CPU's trilinear tap of the same packed table at the same index ( SinkBroom's tapPackedLut: grey g at g / 255 x 31
	// texels, unrounded, 0 to 255 ), so the editor's grey guard can be settled on this GPU: the guard assumes the GPU
	// writes the nearest code except where the exact tap lies within 0.05 code of a half ( 8-bit filter weights ) ----
	if( probeMode == 2 )
	{
		double maxFromTap = 0.0;
		int notNearest = 0;
		int outsideWindow = 0;
		for( int y = 0; y < COLOR_LUT_STRIP_HEIGHT; y++ )
		{
			const byte* row = rgba8 + y * rowPitch;
			for( int x = 0; x < COLOR_LUT_STRIP_WIDTH; x++ )
			{
				const int grey = x >> 2;
				const double index = grey / 255.0 * ( COLOR_LUT_SIZE - 1 );
				const int i0 = Min( ( int )index, COLOR_LUT_SIZE - 2 );
				const double t = index - i0;
				for( int c = 0; c < 3; c++ )
				{
					double sum = 0.0;
					for( int corner = 0; corner < 8; corner++ )
					{
						const int dr = corner & 1;
						const int dg = ( corner >> 1 ) & 1;
						const int db = ( corner >> 2 ) & 1;
						const double w = ( dr ? t : 1.0 - t ) * ( dg ? t : 1.0 - t ) * ( db ? t : 1.0 - t );
						const int texel = ( ( i0 + db ) * COLOR_LUT_SIZE + ( i0 + dg ) ) * COLOR_LUT_SIZE + ( i0 + dr );
						sum += w * ( ( expected[texel] >> ( 10 * c ) ) & 1023u ) / 1023.0;
					}
					const double tap = Max( 0.0, Min( 1.0, sum ) ) * 255.0;
					const int got = row[x * 4 + c];
					const int nearest = ( int )floor( tap + 0.5 );
					const double fromTap = fabs( got - tap );
					maxFromTap = Max( maxFromTap, fromTap );
					maxDiff = Max( maxDiff, abs( got - nearest ) );
					sumDiff += fromTap;
					if( got != nearest )
					{
						notNearest++;
						if( fromTap >= 0.55 )	// further from the exact tap than a rounding within the guard's window ( Neon, K5b )
						{
							outsideWindow++;
						}
					}
				}
			}
		}
		common->Printf( "lutProbe: grey ramp against '%s' at strength %g: max %.4f codes from the exact tap ( mean %.4f ), max %i from its nearest code, %i channels not the nearest, %i of them outside the guard's 0.05 window: %s\n",
						name, probeStrength, maxFromTap, sumDiff / ( COLOR_LUT_STRIP_WIDTH * COLOR_LUT_STRIP_HEIGHT * 3 ), maxDiff, notNearest, outsideWindow,
						( maxDiff <= 1 && outsideWindow == 0 ) ? "pass" : "FAIL" );
	}
	else
	{
		// ---- END TRACK K ----
		for( int y = 0; y < COLOR_LUT_STRIP_HEIGHT; y++ )
		{
			const byte* row = rgba8 + y * rowPitch;
			for( int x = 0; x < COLOR_LUT_STRIP_WIDTH; x++ )
			{
				const int texel = ( ( x / COLOR_LUT_SIZE ) * COLOR_LUT_SIZE + y ) * COLOR_LUT_SIZE + ( x % COLOR_LUT_SIZE );
				for( int c = 0; c < 3; c++ )
				{
					const int want = idMath::Ftoi( ( ( expected[texel] >> ( 10 * c ) ) & 1023u ) * ( 255.0f / 1023.0f ) + 0.5f );
					const int diff = abs( ( int )row[x * 4 + c] - want );
					maxDiff = Max( maxDiff, diff );
					sumDiff += diff;
				}
			}
		}

		common->Printf( "lutProbe: readback against '%s' at strength %g: max %i codes, mean %.4f: %s\n", name, probeStrength, maxDiff,
						sumDiff / ( COLOR_LUT_STRIP_WIDTH * COLOR_LUT_STRIP_HEIGHT * 3 ), ( maxDiff <= 1 ) ? "pass" : "FAIL" );
	}
	Mem_Free( expected );

	// the header by Write, not Printf: idFile::Printf turns "\n" into "\r\n", and a P6 raster starts one byte after "255"
	// ( TRACK K, review K-a: the grey ramp's readback is written per strip, lutgrey/<strip>.ppm, so one run can probe many )
	idStr ppmName = "lutprobe.ppm";
	if( probeMode == 2 )
	{
		ppmName = va( "lutgrey/%s.ppm", name );
	}
	idFile* f = fileSystem->OpenFileWrite( ppmName.c_str(), "fs_savepath" );
	if( f != NULL )
	{
		char header[64];
		const int headerLength = idStr::snPrintf( header, sizeof( header ), "P6\n%i %i\n255\n", COLOR_LUT_STRIP_WIDTH, COLOR_LUT_STRIP_HEIGHT );
		f->Write( header, headerLength );
		byte rgbRow[COLOR_LUT_STRIP_WIDTH * 3];
		for( int y = 0; y < COLOR_LUT_STRIP_HEIGHT; y++ )
		{
			const byte* row = rgba8 + y * rowPitch;
			for( int x = 0; x < COLOR_LUT_STRIP_WIDTH; x++ )
			{
				rgbRow[x * 3 + 0] = row[x * 4 + 0];
				rgbRow[x * 3 + 1] = row[x * 4 + 1];
				rgbRow[x * 3 + 2] = row[x * 4 + 2];
			}
			f->Write( rgbRow, sizeof( rgbRow ) );
		}
		fileSystem->CloseFile( f );
		common->Printf( "lutProbe: wrote %s\n", ppmName.c_str() );
	}
}

/*
========================
R_ColorLutMapKeys

At every spawn and restore of the worldspawn ( d3xp/WorldSpawn.cpp ), beside the fog's keys: a map without the keys has
no LUT, a savegame's load brings back the map's, and a name typed in the console holds until the next spawn or
restore. The reload request makes the next frame read the strip again and upload once, even when the name is the
same as the map's before
========================
*/
void R_ColorLutMapKeys( const idDict& worldspawnArgs )
{
	// review K-a: set as the server's cvars are ( SetCVarsFromDict ), not by SetString: r_lutName and r_lutStrength are
	// cheat cvars, and in a multiplayer session SetString refuses them ( idInternalCVar::Set ), which left the name before
	// ( a single-player map's, or a typed one ) grading a map without the key. A name typed in multiplayer stays refused
	idDict keys;
	keys.Set( "r_lutName", worldspawnArgs.GetString( "lut", r_lutName.GetDefaultString() ) );
	// review K-a ( Neon 8 ): a strength the cvar would refuse ( "nan", "inf", "1e400": not finite ) kept the map before's
	// strength; it is read here as the editor reads it ( SinkBroom's lutStrengthFromValue ): nan and -inf 0, +inf 1
	const char* strength = worldspawnArgs.GetString( "lut_strength", r_lutStrength.GetDefaultString() );
	const double strengthValue = strtod( strength, NULL );
	if( std::isnan( strengthValue ) )
	{
		strength = "0";
	}
	else if( std::isinf( strengthValue ) )
	{
		strength = strengthValue > 0.0 ? "1" : "0";
	}
	keys.Set( "r_lutStrength", strength );
	cvarSystem->SetCVarsFromDict( keys );
	colorLut.RequestReload();
}

CONSOLE_COMMAND_SHIP( reloadLuts, "reads the colour LUT's strip again and uploads the table once", NULL )
{
	colorLut.RequestReload();
}

CONSOLE_COMMAND_SHIP( listLuts, "lists the colour LUT strips in luts/ and the active one", NULL )
{
	colorLut.List();
}

CONSOLE_COMMAND_SHIP( lutProbe, "prints the active colour LUT's name, strength, uploads and checksum; with r_lutDebug 1 reads the strip back from the next graded frame and compares it with the table of the strip named ( default the active one ), within one code; with r_lutDebug 2 reads the grey ramp back, compares it with the exact trilinear tap and writes lutgrey/<strip>.ppm", NULL )
{
	colorLut.ProbeCommand( args.Argc() > 1 ? args.Argv( 1 ) : "" );
}
