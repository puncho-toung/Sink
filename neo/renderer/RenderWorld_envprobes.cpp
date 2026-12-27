/*
===========================================================================

Doom 3 BFG Edition GPL Source Code
Copyright (C) 1993-2012 id Software LLC, a ZeniMax Media company.
Copyright (C) 2020-2025 Robert Beckebans
Copyright (C) 2022 Stephen Pridham
Copyright (C) 2026 Phillip Melnichenko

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

#include <cmath>

#include "../libs/mesa/format_r11g11b10f.h"

#include "RenderCommon.h"
#include "CmdlineProgressbar.h"
#include "../framework/Common_local.h" // commonLocal.WaitGameThread();
#include "../framework/FileSystem_smfpack.h"

#include "../libs/mesa/format_r11g11b10f.h"

#include <sys/DeviceManager.h>
extern DeviceManager* deviceManager;

// ---- review J34-r2 ( stage 2, 3 ): the GPU blur gives the CPU blur's bits only while the CPU code below is compiled without
// float contraction ( a fused multiply-add rounds once where the shader rounds twice ). The lane's flags already say
// -ffp-contract=off ( neo/CMakeLists.txt, every configuration but Debug, which does not contract ); this pins it for this
// file on every compiler ----
#if defined( __clang__ )
	#pragma clang fp contract( off )
#elif defined( __GNUC__ )
	#pragma GCC optimize( "fp-contract=off" )
#elif defined( _MSC_VER )
	#pragma fp_contract( off )
	#pragma float_control( precise, on )
#endif
// ---- END review J34-r2 ----

/*
=============
R_SetEnvprobeDefViewEnvprobe

If the envprobeDef is not already on the viewEnvprobe list, create
a viewEnvprobe and add it to the list with an empty scissor rect.
=============
*/
viewEnvprobe_t* R_SetEnvprobeDefViewEnvprobe( RenderEnvprobeLocal* probe )
{
	if( probe->viewCount == tr.viewCount )
	{
		// already set up for this frame
		return probe->viewEnvprobe;
	}
	probe->viewCount = tr.viewCount;

	// add to the view light chain
	viewEnvprobe_t* vProbe = ( viewEnvprobe_t* )R_ClearedFrameAlloc( sizeof( *vProbe ), FRAME_ALLOC_VIEW_LIGHT );
	vProbe->envprobeDef = probe;

	// the scissorRect will be expanded as the envprobe bounds is accepted into visible portal chains
	// and the scissor will be reduced in R_AddSingleEnvprobe based on the screen space projection
	vProbe->scissorRect.Clear();

	// copy data used by backend
	// RB: this would normaly go into R_AddSingleEnvprobe
	// the origin is stored relative to this view's render origin, once; the bounds and the
	// projection stay absolute ( nothing live reads them )
	vProbe->originRel = probe->parms.origin;
	if( !tr.viewDef->renderOrigin.IsZero() )
	{
		vProbe->originRel = ( idVec3d( probe->parms.origin ) - tr.viewDef->renderOrigin ).ToVec3();
	}
	vProbe->globalProbeBounds = probe->globalProbeBounds;
	vProbe->inverseBaseProbeProject = probe->inverseBaseProbeProject;

	//if( probe->irradianceImage->IsLoaded() )
	{
		vProbe->irradianceImage = probe->irradianceImage;
	}
	//else
	//{
	//	vProbe->irradianceImage = globalImages->defaultUACIrradianceCube;
	//}

	//if( probe->radianceImage->IsLoaded() )
	{
		vProbe->radianceImage = probe->radianceImage;
	}
	//else
	//{
	//	vProbe->radianceImage = globalImages->defaultUACRadianceCube;
	//}

	// link the view light
	vProbe->next = tr.viewDef->viewEnvprobes;
	tr.viewDef->viewEnvprobes = vProbe;

	probe->viewEnvprobe = vProbe;

	return vProbe;
}


/*
================
CullEnvprobeByPortals

Return true if the light frustum does not intersect the current portal chain.
================
*/
bool idRenderWorldLocal::CullEnvprobeByPortals( const RenderEnvprobeLocal* probe, const portalStack_t* ps )
{
	if( r_useLightPortalCulling.GetInteger() == 1 )
	{
		ALIGNTYPE16 frustumCorners_t corners;
		idRenderMatrix::GetFrustumCorners( corners, probe->inverseBaseProbeProject, bounds_zeroOneCube );
		for( int i = 0; i < ps->numPortalPlanes; i++ )
		{
			if( idRenderMatrix::CullFrustumCornersToPlane( corners, ps->portalPlanes[i] ) == FRUSTUM_CULL_FRONT )
			{
				return true;
			}
		}

	}

	return false;
}

/*
===================
AddAreaViewEnvprobes

This is the only point where lights get added to the viewLights list.
Any lights that are visible through the current portalStack will have their scissor rect updated.
===================
*/
void idRenderWorldLocal::AddAreaViewEnvprobes( int areaNum, const portalStack_t* ps )
{
	portalArea_t* area = &portalAreas[ areaNum ];

	for( areaReference_t* lref = area->envprobeRefs.areaNext; lref != &area->envprobeRefs; lref = lref->areaNext )
	{
		RenderEnvprobeLocal* probe = lref->envprobe;

		// debug tool to allow viewing of only one light at a time
		if( r_singleEnvprobe.GetInteger() >= 0 && r_singleEnvprobe.GetInteger() != probe->index )
		{
			continue;
		}

#if 0
		// check for being closed off behind a door
		// a light that doesn't cast shadows will still light even if it is behind a door
		if( r_useLightAreaCulling.GetBool() //&& !envprobe->LightCastsShadows()
				&& probe->areaNum != -1 && !tr.viewDef->connectedAreas[ probe->areaNum ] )
		{
			continue;
		}

		// cull frustum
		if( CullEnvprobeByPortals( probe, ps ) )
		{
			// we are culled out through this portal chain, but it might
			// still be visible through others
			continue;
		}
#endif

		viewEnvprobe_t* vProbe = R_SetEnvprobeDefViewEnvprobe( probe );

		// expand the scissor rect
		vProbe->scissorRect.Union( ps->rect );
	}
}

/*
==================
R_SampleCubeMapHDR
==================
*/
void R_SampleCubeMapHDR( const idVec3& dir, int size, byte* buffers[6], float result[3], float& u, float& v )
{
	float	adir[3];
	int		axis, x, y;

	adir[0] = fabs( dir[0] );
	adir[1] = fabs( dir[1] );
	adir[2] = fabs( dir[2] );

	if( dir[0] >= adir[1] && dir[0] >= adir[2] )
	{
		axis = 0;
	}
	else if( -dir[0] >= adir[1] && -dir[0] >= adir[2] )
	{
		axis = 1;
	}
	else if( dir[1] >= adir[0] && dir[1] >= adir[2] )
	{
		axis = 2;
	}
	else if( -dir[1] >= adir[0] && -dir[1] >= adir[2] )
	{
		axis = 3;
	}
	else if( dir[2] >= adir[1] && dir[2] >= adir[2] )
	{
		axis = 4;
	}
	else
	{
		axis = 5;
	}

	float	fx = ( dir * tr.cubeAxis[axis][1] ) / ( dir * tr.cubeAxis[axis][0] );
	float	fy = ( dir * tr.cubeAxis[axis][2] ) / ( dir * tr.cubeAxis[axis][0] );

	fx = -fx;
	fy = -fy;
	x = size * 0.5 * ( fx + 1 );
	y = size * 0.5 * ( fy + 1 );
	if( x < 0 )
	{
		x = 0;
	}
	else if( x >= size )
	{
		x = size - 1;
	}
	if( y < 0 )
	{
		y = 0;
	}
	else if( y >= size )
	{
		y = size - 1;
	}

	u = x;
	v = y;

	// unpack RGBA8 to 3 floats
	union
	{
		uint32	i;
		byte	b[4];
	} tmp;

	tmp.b[0] = buffers[axis][( y * size + x ) * 4 + 0];
	tmp.b[1] = buffers[axis][( y * size + x ) * 4 + 1];
	tmp.b[2] = buffers[axis][( y * size + x ) * 4 + 2];
	tmp.b[3] = buffers[axis][( y * size + x ) * 4 + 3];

	//uint32_t value = ( *( const uint32_t* )buffers[axis][( y * size + x ) * 4 + 0] );

	r11g11b10f_to_float3( tmp.i, result );
}

//puncho - concurrency TB1c: the texel choice of R_SampleCubeMapHDR16F, moved out unchanged, so that the light-grid
// bake's table ( R_BuildLightGridShTable ) picks the texel this sampler reads
void R_CubeMapTexelHDR16F( const idVec3& dir, int size, int& axis, int& x, int& y )
{
	float	adir[3];

	adir[0] = fabs( dir[0] );
	adir[1] = fabs( dir[1] );
	adir[2] = fabs( dir[2] );

	if( dir[0] >= adir[1] && dir[0] >= adir[2] )
	{
		axis = 0;
	}
	else if( -dir[0] >= adir[1] && -dir[0] >= adir[2] )
	{
		axis = 1;
	}
	else if( dir[1] >= adir[0] && dir[1] >= adir[2] )
	{
		axis = 2;
	}
	else if( -dir[1] >= adir[0] && -dir[1] >= adir[2] )
	{
		axis = 3;
	}
	else if( dir[2] >= adir[1] && dir[2] >= adir[2] )
	{
		axis = 4;
	}
	else
	{
		axis = 5;
	}

	float	fx = ( dir * tr.cubeAxis[axis][1] ) / ( dir * tr.cubeAxis[axis][0] );
	float	fy = ( dir * tr.cubeAxis[axis][2] ) / ( dir * tr.cubeAxis[axis][0] );

	fx = -fx;
	fy = -fy;
	x = size * 0.5 * ( fx + 1 );
	y = size * 0.5 * ( fy + 1 );
	if( x < 0 )
	{
		x = 0;
	}
	else if( x >= size )
	{
		x = size - 1;
	}
	if( y < 0 )
	{
		y = 0;
	}
	else if( y >= size )
	{
		y = size - 1;
	}

}

void R_SampleCubeMapHDR16F( const idVec3& dir, int size, halfFloat_t* buffers[6], float result[3], float& u, float& v )
{
	int		axis, x, y;

	R_CubeMapTexelHDR16F( dir, size, axis, x, y );

	u = x;
	v = y;

	// unpack RGB16F to 3 floats
	result[0] = F16toF32( buffers[axis][( y * size + x ) * 3 + 0] );
	result[1] = F16toF32( buffers[axis][( y * size + x ) * 3 + 1] );
	result[2] = F16toF32( buffers[axis][( y * size + x ) * 3 + 2] );
}


/*
==================
R_SampleCubeMapHDR16F_Bilinear

Same axis selection and projection as R_SampleCubeMapHDR16F, but interpolates the
four texels around the sample point instead of snapping to the nearest one. Edges
clamp to the face border (cross-face filtering is left to a future pass; at
ENVPROBE_CAPTURE_SIZE the 1-texel border error is below BC6H quantization).
==================
*/
static void R_SampleCubeMapHDR16F_Bilinear(const idVec3& dir, int size, halfFloat_t* buffers[6], float result[3], const float* halfToFloat)
{
	float	adir[3];
	int		axis;

	adir[0] = fabs(dir[0]);
	adir[1] = fabs(dir[1]);
	adir[2] = fabs(dir[2]);

	if (dir[0] >= adir[1] && dir[0] >= adir[2])
	{
		axis = 0;
	}
	else if (-dir[0] >= adir[1] && -dir[0] >= adir[2])
	{
		axis = 1;
	}
	else if (dir[1] >= adir[0] && dir[1] >= adir[2])
	{
		axis = 2;
	}
	else if (-dir[1] >= adir[0] && -dir[1] >= adir[2])
	{
		axis = 3;
	}
	else if (dir[2] >= adir[1] && dir[2] >= adir[2])
	{
		axis = 4;
	}
	else
	{
		axis = 5;
	}

	const float denom = dir * tr.cubeAxis[axis][0];
	float fx = (dir * tr.cubeAxis[axis][1]) / denom;
	float fy = (dir * tr.cubeAxis[axis][2]) / denom;

	fx = -fx;
	fy = -fy;

	// continuous texel-center coordinates (the -0.5 moves us into center space)
	const float xf = size * 0.5f * (fx + 1.0f) - 0.5f;
	const float yf = size * 0.5f * (fy + 1.0f) - 0.5f;

	int x0 = (int)idMath::Floor(xf);
	int y0 = (int)idMath::Floor(yf);

	// fractions are computed from the UNCLAMPED corner, before edge clamping
	const float tx = xf - (float)x0;
	const float ty = yf - (float)y0;

	int x1 = x0 + 1;
	int y1 = y0 + 1;

	// within-face bilinear: clamp the four taps to the face border
	x0 = idMath::ClampInt(0, size - 1, x0);
	x1 = idMath::ClampInt(0, size - 1, x1);
	y0 = idMath::ClampInt(0, size - 1, y0);
	y1 = idMath::ClampInt(0, size - 1, y1);

	const halfFloat_t* buf = buffers[axis];

	const int i00 = (y0 * size + x0) * 3;
	const int i10 = (y0 * size + x1) * 3;
	const int i01 = (y1 * size + x0) * 3;
	const int i11 = (y1 * size + x1) * 3;

	//puncho start - concurrency TB1a: inside a bake the half table, built from F16toF32 itself; the interpolation
	// is today's
	if (halfToFloat != NULL)
	{
		for (int c = 0; c < 3; c++)
		{
			const float c00 = halfToFloat[buf[i00 + c]];
			const float c10 = halfToFloat[buf[i10 + c]];
			const float c01 = halfToFloat[buf[i01 + c]];
			const float c11 = halfToFloat[buf[i11 + c]];

			const float a = c00 + (c10 - c00) * tx;
			const float b = c01 + (c11 - c01) * tx;
			result[c] = a + (b - a) * ty;
		}
	}
	else	// bakeEnvironmentProbes -exactHalf: today's loop
	//puncho end
	for (int c = 0; c < 3; c++)
	{
		const float c00 = F16toF32(buf[i00 + c]);
		const float c10 = F16toF32(buf[i10 + c]);
		const float c01 = F16toF32(buf[i01 + c]);
		const float c11 = F16toF32(buf[i11 + c]);

		const float a = c00 + (c10 - c00) * tx;
		const float b = c01 + (c11 - c01) * tx;
		result[c] = a + (b - a) * ty;
	}
}



// http://holger.dammertz.org/stuff/notes_HammersleyOnHemisphere.html

// To implement the Hammersley point set we only need an efficent way to implement the Van der Corput radical inverse phi2(i).
// Since it is in base 2 we can use some basic bit operations to achieve this.
// The brilliant book Hacker's Delight [warren01] provides us a a simple way to reverse the bits in a given 32bit integer. Using this, the following code then implements phi2(i)


// RB: radical inverse implementation from the Mitsuba PBR system

// Van der Corput radical inverse in base 2 with single precision
inline float RadicalInverse_VdC( uint32_t n, uint32_t scramble = 0U )
{
	/* Efficiently reverse the bits in 'n' using binary operations */
#if (defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 2))) || defined(__clang__)
	n = __builtin_bswap32( n );
#else
	n = ( n << 16 ) | ( n >> 16 );
	n = ( ( n & 0x00ff00ff ) << 8 ) | ( ( n & 0xff00ff00 ) >> 8 );
#endif
	n = ( ( n & 0x0f0f0f0f ) << 4 ) | ( ( n & 0xf0f0f0f0 ) >> 4 );
	n = ( ( n & 0x33333333 ) << 2 ) | ( ( n & 0xcccccccc ) >> 2 );
	n = ( ( n & 0x55555555 ) << 1 ) | ( ( n & 0xaaaaaaaa ) >> 1 );

	// Account for the available precision and scramble
	n = ( n >> ( 32 - 24 ) ) ^ ( scramble & ~ -( 1 << 24 ) );

	return ( float ) n / ( float )( 1U << 24 );
}

// The ith point xi is then computed by
inline idVec2 Hammersley2D( uint i, uint N )
{
	return idVec2( float( i ) / float( N ), RadicalInverse_VdC( i ) );
}

idVec3 ImportanceSampleGGX( const idVec2& Xi, const idVec3& N, float roughness )
{
	float a = roughness * roughness;

	// cosinus distributed direction (Z-up or tangent space) from the hammersley point xi
	float Phi = 2 * idMath::PI * Xi.x;
	float cosTheta = idMath::Sqrt( ( 1 - Xi.y ) / ( 1 + ( a * a - 1 ) * Xi.y ) );
	float sinTheta = idMath::Sqrt( 1 - cosTheta * cosTheta );

	idVec3 H;
	H.x = sinTheta * idMath::Cos( Phi );
	H.y = sinTheta * idMath::Sin( Phi );
	H.z = cosTheta;

	// rotate from tangent space to world space along N
	idVec3 upVector = abs( N.z ) < 0.999f ? idVec3( 0, 0, 1 ) : idVec3( 1, 0, 0 );
	idVec3 tangentX = upVector.Cross( N );
	tangentX.Normalize();
	idVec3 tangentY = N.Cross( tangentX );

	idVec3 sampleVec = tangentX * H.x + tangentY * H.y + N * H.z;
	sampleVec.Normalize();

	return sampleVec;
}

/*
==================
ImportanceSampleGGXTangent, R_BuildGGXSampleTable

//puncho - concurrency TB1b: the first half of ImportanceSampleGGX, its lines copied unchanged: the tangent-space H
depends only on the sample and the roughness, so a bake tabulates it once. CalculateRadianceJob does the second half,
the frame of N, once a texel with the same lines. Entry [( mip - 1 ) * samples + s] is H for mip 1 .. numMips - 1, with
CalculateRadianceJob's roughness for that mip and its Hammersley point for sample s.
==================
*/
static idVec3 ImportanceSampleGGXTangent( const idVec2& Xi, float roughness )
{
	float a = roughness * roughness;

	// cosinus distributed direction (Z-up or tangent space) from the hammersley point xi
	float Phi = 2 * idMath::PI * Xi.x;
	float cosTheta = idMath::Sqrt( ( 1 - Xi.y ) / ( 1 + ( a * a - 1 ) * Xi.y ) );
	float sinTheta = idMath::Sqrt( 1 - cosTheta * cosTheta );

	idVec3 H;
	H.x = sinTheta * idMath::Cos( Phi );
	H.y = sinTheta * idMath::Sin( Phi );
	H.z = cosTheta;

	return H;
}

// RB3-01: the caller allocates the table, ( numMips - 1 ) * samples entries, and records it in the bake context first
static void R_BuildGGXSampleTable( idVec3* table, int numMips, int samples )
{
	for( int mip = 1; mip < numMips; mip++ )
	{
		const float roughness = (numMips > 1) ? ((float)mip / (float)(numMips - 1)) : 0.0f;

		for( int s = 0; s < samples; s++ )
		{
			idVec2 Xi = Hammersley2D(s, samples);
			table[( mip - 1 ) * samples + s] = ImportanceSampleGGXTangent( Xi, roughness );
		}
	}
}

float Geometry_SchlickGGX( float NdotV, float roughness )
{
	// note that we use a different k for IBL
	float a = roughness;
	float k = ( a * a ) / 2.0;

	float nom = NdotV;
	float denom = NdotV * ( 1.0 - k ) + k;

	return nom / denom;
}

float Geometry_Smith( idVec3 N, idVec3 V, idVec3 L, float roughness )
{
	float NdotV = Max( ( N * V ), 0.0f );
	float NdotL = Max( ( N * L ), 0.0f );

	float ggx2 = Geometry_SchlickGGX( NdotV, roughness );
	float ggx1 = Geometry_SchlickGGX( NdotL, roughness );

	return ggx1 * ggx2;
}

idVec2 IntegrateBRDF( float NdotV, float roughness, int sampleCount )
{
	idVec3 V;
	V.x = sqrt( 1.0 - NdotV * NdotV );
	V.y = 0.0;
	V.z = NdotV;

	float A = 0.0;
	float B = 0.0;

	idVec3 N( 0.0f, 0.0f, 1.0f );
	for( int i = 0; i < sampleCount; ++i )
	{
		// generates a sample vector that's biased towards the
		// preferred alignment direction (importance sampling).
		idVec2 Xi = Hammersley2D( i, sampleCount );

		idVec3 H = ImportanceSampleGGX( Xi, N, roughness );
		idVec3 L = ( 2.0 * ( V * H ) * H - V );
		L.Normalize();

		float NdotL = Max( L.z, 0.0f );
		float NdotH = Max( H.z, 0.0f );
		float VdotH = Max( ( V * H ), 0.0f );

		if( NdotL > 0.0 )
		{
			float G = Geometry_Smith( N, V, L, roughness );
			float G_Vis = ( G * VdotH ) / ( NdotH * NdotV );
			float Fc = idMath::Pow( 1.0 - VdotH, 5.0 );

			A += ( 1.0 - Fc ) * G_Vis;
			B += Fc * G_Vis;
		}
	}

	A /= float( sampleCount );
	B /= float( sampleCount );

	return idVec2( A, B );
}


// Compute normalized oct coord, mapping top left of top left pixel to (-1,-1)
idVec2 NormalizedOctCoord( int x, int y, const int probeWithBorderSide )
{
#if 0
	// 1 pixel border
	const int margin = 1;

	int probeSideLength = Max( 2, probeWithBorderSide - ( margin * 2 ) );

	idVec2 octFragCoord;
	octFragCoord.x = idMath::ClampInt( 0, probeSideLength - 1, x - margin );
	octFragCoord.y = idMath::ClampInt( 0, probeSideLength - 1, y - margin );

	return ( idVec2( octFragCoord ) ) * ( 2.0f / float( probeSideLength ) ) - idVec2( 1.0f, 1.0f );
#else

	const int margin = 2;

	// ---- TRACK J ( WP-J6 ) ----
	// the tile is 2 texels of border on each side ( 4 per axis ) round 12 interior texels: octahedral -1 .. +1 spans
	// texel positions 2 .. 14; R_LightGridTileParms tells the readers this layout ( until WP-J6 they read 14 texels from 1 )
	// ---- END TRACK J ----
	int probeSideLength = Max( 2, probeWithBorderSide - ( margin * 2 ) );

	idVec2 octFragCoord = idVec2( ( x - margin ) % probeWithBorderSide, ( y - margin ) % probeWithBorderSide );

	// Add back the half pixel to get pixel center normalized coordinates
	return ( idVec2( octFragCoord ) + idVec2( 0.5f, 0.5f ) ) * ( 2.0f / float( probeSideLength ) ) - idVec2( 1.0f, 1.0f );

#endif
}

static inline idVec2 NormalizedOctCoordNoBorder( int x, int y, const int probeWithBorderSide )
{
	int probeSideLength = probeWithBorderSide;

	idVec2 octFragCoord = idVec2( x % probeWithBorderSide, y % probeWithBorderSide );

	// Add back the half pixel to get pixel center normalized coordinates
	return ( idVec2( octFragCoord ) + idVec2( 0.5f, 0.5f ) ) * ( 2.0f / float( probeSideLength ) ) - idVec2( 1.0f, 1.0f );
}

/*
static inline float LatLongTexelArea( const idVec2i& pos, const idVec2i& imageSize )
{
	idVec2 uv0;
	uv0.x = pos.x / imageSize.x;
	uv0.y = pos.y / imageSize.y;

	idVec2 uv1;
	uv1.x = ( pos.x + 1 ) / imageSize.x;
	uv1.y = ( pos.y + 1 ) / imageSize.y;

	float theta0 = idMath::PI * ( uv0.x * 2.0f - 1.0f );
	float theta1 = idMath::PI * ( uv1.x * 2.0f - 1.0f );

	float phi0 = idMath::PI * ( uv0.y - 0.5f );
	float phi1 = idMath::PI * ( uv1.y - 0.5f );

	return abs( theta1 - theta0 ) * abs( sin( phi1 ) - sin( phi0 ) );
}


static inline idVec2 CartesianToLatLongTexcoord( const idVec3& p )
{
	// http://gl.ict.usc.edu/Data/HighResProbes

	float u = ( 1.0f + idMath::ATan( p.x, -p.z ) / idMath::PI );
	float v = idMath::ACos( p.y ) / idMath::PI;

	return idVec2( u * 0.5f, v );
}
*/


/// http://www.mpia-hd.mpg.de/~mathar/public/mathar20051002.pdf
/// http://www.rorydriscoll.com/2012/01/15/cubemap-texel-solid-angle/
static inline float AreaElement( float _x, float _y )
{
	return atan2f( _x * _y, sqrtf( _x * _x + _y * _y + 1.0f ) );
}

/// u and v should be center adressing and in [-1.0 + invSize.. 1.0 - invSize] range.
static inline float CubemapTexelSolidAngle( float u, float v, float _invFaceSize )
{
	// Specify texel area.
	const float x0 = u - _invFaceSize;
	const float x1 = u + _invFaceSize;
	const float y0 = v - _invFaceSize;
	const float y1 = v + _invFaceSize;

	// Compute solid angle of texel area.
	const float solidAngle = AreaElement( x1, y1 )
							 - AreaElement( x0, y1 )
							 - AreaElement( x1, y0 )
							 + AreaElement( x0, y0 )
							 ;

	return solidAngle;
}

static inline idVec3 MapXYSToDirection( uint64 x, uint64 y, uint64 s, uint64 width, uint64 height )
{
	float u = ( ( x + 0.5f ) / float( width ) ) * 2.0f - 1.0f;
	float v = ( ( y + 0.5f ) / float( height ) ) * 2.0f - 1.0f;
	v *= -1.0f;

	idVec3 dir( 0, 0, 0 );

	// +x, -x, +y, -y, +z, -z
	switch( s )
	{
		case 0:
			dir = idVec3( 1.0f, v, -u );
			break;
		case 1:
			dir = idVec3( -1.0f, v, u );
			break;
		case 2:
			dir = idVec3( u, 1.0f, -v );
			break;
		case 3:
			dir = idVec3( u, -1.0f, v );
			break;
		case 4:
			dir = idVec3( u, v, 1.0f );
			break;
		case 5:
			dir = idVec3( -u, v, -1.0f );
			break;
	}

	dir.Normalize();

	return dir;
}

void CalculateIrradianceJob( calcEnvprobeParms_t* parms )
{
	halfFloat_t*		buffers[6];

	int	start = Sys_Milliseconds();

	for( int i = 0; i < 6; i++ )
	{
		buffers[ i ] = ( halfFloat_t* ) parms->radiance[ i ];
	}

	const float invDstSize = 1.0f / float( ENVPROBE_CAPTURE_SIZE );
	const idVec2i sourceImageSize( ENVPROBE_CAPTURE_SIZE, ENVPROBE_CAPTURE_SIZE );

	CommandlineProgressBar progressBar( R_CalculateUsedAtlasPixels( parms->outHeight ), parms->printWidth, parms->printHeight );
	if( parms->printProgress )
	{
		progressBar.Start();
	}

	// build L4 Spherical Harmonics from source image
	SphericalHarmonicsT<idVec3, 4> shRadiance;

	for( int i = 0; i < shSize( 4 ); i++ )
	{
		shRadiance[i].Zero();
	}

	// build SH by iterating over all cubemap pixels
	idVec4 dstRect = R_CalculateMipRect( parms->outHeight, 0 );

	for( int side = 0; side < 6; side++ )
	{
		for( int x = 0; x < sourceImageSize.x; x++ )
		{
			for( int y = 0; y < sourceImageSize.y; y++ )
			{
				// convert UV coord to 3D direction
				idVec3 dir = MapXYSToDirection( x, y, side, sourceImageSize.x, sourceImageSize.y );

				float u, v;
				idVec3 radiance;
				R_SampleCubeMapHDR16F( dir, ENVPROBE_CAPTURE_SIZE, buffers, &radiance[0], u, v );
				for( int c = 0; c < 3; c++ )
				{
					if( !std::isfinite( radiance[c] ) || radiance[c] < 0.0f )
					{
						radiance[c] = 0.0f;
					}
				}

				const float uu = 2.0f * ( u * invDstSize ) - 1.0f;
				const float vv = 2.0f * ( v * invDstSize ) - 1.0f;

				float texelArea = CubemapTexelSolidAngle( uu, vv, invDstSize );

				const SphericalHarmonicsT<float, 4>& sh = shEvaluate<4>( dir );

				bool shValid = true;
				for( int i = 0; i < shSize( 4 ); i++ )
				{
					if( IsNAN( sh[i] ) )
					{
						shValid = false;
						break;
					}
				}

				if( shValid )
				{
					shAddWeighted( shRadiance, sh, radiance * texelArea );
				}
			}
		}
	}

	for (int i = 0; i < 9; i++)
	{
		parms->shIrradiance[i] = shRadiance[i];
	}

	// reset image to black
	for( int x = 0; x < parms->outWidth; x++ )
	{
		for( int y = 0; y < parms->outHeight; y++ )
		{
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 0] = F32toF16( 0 );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 1] = F32toF16( 0 );
			parms->outBuffer[( y * parms->outWidth + x ) * 3 + 2] = F32toF16( 0 );
		}
	}

	const int numMips = idMath::BitsForInteger( parms->outHeight );

	for( int mip = 0; mip < numMips; mip++ )
	{
		idVec4 dstRect = R_CalculateMipRect( parms->outHeight, mip );

		for( int x = dstRect.x; x < ( dstRect.x + dstRect.z ); x++ )
		{
			for( int y = dstRect.y; y < ( dstRect.y + dstRect.w ); y++ )
			{
				idVec2 octCoord;
				if( mip > 0 )
				{
					// move back to [0, 1] coords
					octCoord = NormalizedOctCoordNoBorder( x - dstRect.x, y - dstRect.y, dstRect.z );
				}
				else
				{
					octCoord = NormalizedOctCoordNoBorder( x, y, dstRect.z );
				}

				// convert UV coord to 3D direction
				idVec3 dir;

				dir.FromOctahedral( octCoord );

				idVec3 outColor( 0, 0, 0 );

#if 1
				// generate ambient colors by evaluating the L4 Spherical Harmonics
				SphericalHarmonicsT<float, 4> shDirection = shEvaluate<4>( dir );

				idVec3 sampleIrradianceSh = shEvaluateDiffuse<idVec3, 4>( shRadiance, dir ) / idMath::PI;

				outColor[0] = Max( 0.0f, sampleIrradianceSh.x );
				outColor[1] = Max( 0.0f, sampleIrradianceSh.y );
				outColor[2] = Max( 0.0f, sampleIrradianceSh.z );
#else
				// generate ambient colors using Monte Carlo method
				for( int s = 0; s < parms->samples; s++ )
				{
					idVec2 Xi = Hammersley2D( s, parms->samples );
					idVec3 H = ImportanceSampleGGX( Xi, dir, 0.95f );

					float u, v;
					idVec3 radiance;
					R_SampleCubeMapHDR( L, parms->outHeight, buffers, &radiance[0], u, v );

					outColor[0] += radiance[0];
					outColor[1] += radiance[1];
					outColor[2] += radiance[2];
				}

				outColor[0] /= parms->samples;
				outColor[1] /= parms->samples;
				outColor[2] /= parms->samples;
#endif

				//outColor = dir * 0.5 + idVec3( 0.5f, 0.5f, 0.5f );
				parms->outBuffer[( y * parms->outWidth + x ) * 3 + 0] = F32toF16( outColor[0] );
				parms->outBuffer[( y * parms->outWidth + x ) * 3 + 1] = F32toF16( outColor[1] );
				parms->outBuffer[( y * parms->outWidth + x ) * 3 + 2] = F32toF16( outColor[2] );

				if( parms->printProgress )
				{
					progressBar.Increment( true );
				}
			}
		}
	}

	int	end = Sys_Milliseconds();

	parms->time = end - start;
}

void CalculateRadianceJob(calcEnvprobeParms_t* parms)
{
	halfFloat_t* buffers[6];

	int	start = Sys_Milliseconds();

	for (int i = 0; i < 6; i++)
	{
		buffers[i] = (halfFloat_t*)parms->radiance[i];	// captured faces (ENVPROBE_CAPTURE_SIZE)
	}

	// parms->outHeight is now the cube face size, cube faces get hardware seam filtering,
	// all mips are usable
	const int faceSize = parms->outHeight;
	const int numMips = idMath::BitsForInteger(faceSize);

	CommandlineProgressBar progressBar(faceSize * faceSize * 6, parms->printWidth, parms->printHeight);
	if (parms->printProgress)
	{
		progressBar.Start();
	}

	for (int mip = 0; mip < numMips; mip++)
	{
		const float roughness = (numMips > 1) ? ((float)mip / (float)(numMips - 1)) : 0.0f;
		const int   mipSize = Max(1, faceSize >> mip);

		for (int face = 0; face < 6; face++)
		{
			for (int y = 0; y < mipSize; y++)
			{
				for (int x = 0; x < mipSize; x++)
				{
					// cube-face texel -> world direction (replaces FromOctahedral)
					idVec3 N = MapXYSToDirection(x, y, face, mipSize, mipSize);

					// Epic split-sum: V = R = N (unchanged from the octahedral path)
					const idVec3 R = N;
					const idVec3 V = R;

					idVec3 outColor(0, 0, 0);

					if (mip == 0)
					{
						// 'samples'-tap weighted average collapses to a single tap along N.
						float sample[3];
						R_SampleCubeMapHDR16F_Bilinear(N, ENVPROBE_CAPTURE_SIZE, buffers, sample, parms->halfToFloat);

						outColor[0] = sample[0];
						outColor[1] = sample[1];
						outColor[2] = sample[2];
					}
					else
					{
						const idVec3 R = N;
						const idVec3 V = R;
						float totalWeight = 0.0f;

						//puncho start - concurrency TB1b: with the bake's table, ImportanceSampleGGX in its two halves:
						// H from the table, and the frame of N once a texel, the same lines as ImportanceSampleGGX
						const idVec3* ggxH = ( parms->ggxH != NULL ) ? &parms->ggxH[( mip - 1 ) * parms->samples] : NULL;
						idVec3 tangentX;
						idVec3 tangentY;
						if( ggxH != NULL )
						{
							idVec3 upVector = abs( N.z ) < 0.999f ? idVec3( 0, 0, 1 ) : idVec3( 1, 0, 0 );
							tangentX = upVector.Cross( N );
							tangentX.Normalize();
							tangentY = N.Cross( tangentX );
						}
						//puncho end

						for (int s = 0; s < parms->samples; s++)
						{
							//puncho start - concurrency TB1b
							idVec3 H;
							if( ggxH != NULL )
							{
								H = tangentX * ggxH[s].x + tangentY * ggxH[s].y + N * ggxH[s].z;
								H.Normalize();
							}
							else	// bakeEnvironmentProbes -exactGgx: today's call
							{
								idVec2 Xi = Hammersley2D(s, parms->samples);
								H = ImportanceSampleGGX(Xi, N, roughness);
							}
							//puncho end
							idVec3 L = (2.0 * (H * (V * H)) - V);

							float NdotL = Max((N * L), 0.0f);
							if (NdotL > 0.0)
							{
								float sample[3];
								R_SampleCubeMapHDR16F_Bilinear(L, ENVPROBE_CAPTURE_SIZE, buffers, sample, parms->halfToFloat);
								for( int c = 0; c < 3; c++ )
								{
									if( !std::isfinite( sample[c] ) || sample[c] < 0.0f )
									{
										sample[c] = 0.0f;
									}
								}

								outColor[0] += sample[0] * NdotL;
								outColor[1] += sample[1] * NdotL;
								outColor[2] += sample[2] * NdotL;
								totalWeight += NdotL;
							}
						}

						outColor /= Max(totalWeight, 1e-4f);
					}

					// write the prefiltered texel into this face+mip's RGB16F buffer,
					// using the same F32toF16 idiom the octahedron path used:
					halfFloat_t* dst = parms->outFaces[face][mip];	// RGB16F, mipSize x mipSize
					const int    idx = (y * mipSize + x) * 3;
					dst[idx + 0] = F32toF16(outColor[0]);
					dst[idx + 1] = F32toF16(outColor[1]);
					dst[idx + 2] = F32toF16(outColor[2]);

					// ---- TRACK J ( WP-J34 ): compareBlur keeps the floats before the store ( the GPU blur's layout ) ----
					if( parms->cpuSums != NULL )
					{
						int base = 0;
						for( int m = 0, s = faceSize; m < mip; m++, s = Max( 1, s >> 1 ) )
						{
							base += 6 * s * s;
						}
						float* sums = parms->cpuSums + ( base + ( face * mipSize + y ) * mipSize + x ) * 3;
						sums[0] = outColor[0];
						sums[1] = outColor[1];
						sums[2] = outColor[2];
					}
					// ---- END TRACK J ----

					if (parms->printProgress)
					{
						progressBar.Increment(true);
					}
				}
			}
		}
	}

	int	end = Sys_Milliseconds();
	parms->time = end - start;
}

//puncho - concurrency TB1b: the radiance job's sample count, which R_BuildGGXSampleTable tabulates
static const int ENVPROBE_RADIANCE_SAMPLES = 1000;

REGISTER_PARALLEL_JOB( CalculateIrradianceJob, "CalculateIrradianceJob" );
REGISTER_PARALLEL_JOB( CalculateRadianceJob, "CalculateRadianceJob" );

// ---- TRACK J ( WP-J34 ): the blur on the GPU, the encode jobs, and what a bake of them holds ----
/*
==================
The probe bake's GPU blur ( envprobe_blur.cs.hlsl )

CalculateRadianceJob's arithmetic on the GPU, one dispatch a level. The faces go up as the floats the bake's half table
gives ( so the GPU reads the very values the CPU job reads ), the levels come back as F32toF16's bits through one staging
buffer and are unpacked into the job's outFaces, after which everything is today's code. Every object here is made at a
bake's first probe and released by R_EnvprobeBakeRelease, which R_BakeEnd calls on every way out of a bake.
==================
*/
struct envprobeBlurConstants_t
{
	int								level[4];		// mip, its size, its face 0's first texel, samples
	int								table[4];		// first half vector, capture size, write sums, 0
};

struct envprobeBlurGpu_t
{
	nvrhi::ShaderHandle				shader;			// the program manager's; not counted, not released here
	nvrhi::BindingLayoutHandle		layout;
	nvrhi::ComputePipelineHandle	pipeline;
	nvrhi::TextureHandle			faces;			// six RGBA32F slices of ENVPROBE_CAPTURE_SIZE
	nvrhi::BufferHandle				ggxH;			// ( levels - 1 ) * samples float4
	nvrhi::BufferHandle				levels;			// one uint2 a texel of every level
	nvrhi::BufferHandle				sums;			// compareBlur: one float4 a texel; else one float4
	nvrhi::BufferHandle				levelsStaging;
	nvrhi::BufferHandle				sumsStaging;
	nvrhi::BindingSetHandle			set;
	nvrhi::EventQueryHandle			query;
	nvrhi::CommandListHandle		commandList;
	float*							upload;			// Mem_Alloc: one face as RGBA32F rows
	bool							withSums;
	bool							ggxWritten;
	bool							tried;			// the first probe tried to make them
	bool							ok;				// and made every one ( review: a partial failure stays failed )
	int								made;			// GPU objects made this bake
	int								runs;
};

static envprobeBlurGpu_t		epBlur;
static void R_EnvprobeResetCompare();	// compareBlur's counts ( below )

extern idCVar image_highQualityCompression;	// BinaryImage.cpp

// the bake's heap blocks outside tr.envprobeJobs and bakeContext_t: counted, so a bake's end can show they are all back
static int64					epHeapBlocks;
static int64					epHeapBytes;

// the harmonics' drawing's six faces while they are captured, before the irradiance job owns them ( RA2-01's probeFaces
// for the second drawing )
static byte*					epHarmonicsFaces[6];

static void* R_EnvprobeAlloc( size_t bytes )
{
	void* p = Mem_Alloc( bytes, TAG_RENDER );
	if( p != NULL )
	{
		epHeapBlocks++;
		epHeapBytes += ( int64 )bytes;
	}
	return p;
}

static void R_EnvprobeFree( void* p, size_t bytes )
{
	if( p != NULL )
	{
		Mem_Free( p );
		epHeapBlocks--;
		epHeapBytes -= ( int64 )bytes;
	}
}

// the texels of every level before mip, faces 0..5 of a level in order: the GPU's and compareBlur's layout
static int R_EnvprobeLevelBase( int faceSize, int mip )
{
	int base = 0;
	for( int m = 0, s = faceSize; m < mip; m++, s = Max( 1, s >> 1 ) )
	{
		base += 6 * s * s;
	}
	return base;
}

/*
==================
R_EnvprobeProcessGpuKiB

The kernel's count of the GPU memory this process holds ( drm-total-vram + drm-total-gtt of each DRM client it has open,
each client once ). Linux only; elsewhere -1. The bake prints it before and after its release.
==================
*/
#if defined( __linux__ )
	#include <dirent.h>
#endif
static int64 R_EnvprobeProcessGpuKiB()
{
#if defined( __linux__ )
	DIR* dir = opendir( "/proc/self/fdinfo" );
	if( dir == NULL )
	{
		return -1;
	}
	idList<int64> clients;
	int64 total = 0;
	struct dirent* ent;
	while( ( ent = readdir( dir ) ) != NULL )
	{
		if( ent->d_name[0] == '.' )
		{
			continue;
		}
		FILE* f = fopen( va( "/proc/self/fdinfo/%s", ent->d_name ), "r" );
		if( f == NULL )
		{
			continue;
		}
		char line[256];
		bool drm = false;
		int64 client = -1;
		int64 kib = 0;
		while( fgets( line, sizeof( line ), f ) != NULL )
		{
			long long v = 0;
			if( idStr::Cmpn( line, "drm-driver:", 11 ) == 0 )
			{
				drm = true;
			}
			else if( sscanf( line, "drm-client-id: %lld", &v ) == 1 )
			{
				client = v;
			}
			else if( sscanf( line, "drm-total-vram: %lld", &v ) == 1 || sscanf( line, "drm-total-gtt: %lld", &v ) == 1 )
			{
				// review J34-r1 ( Neon 7 ): the kernel prints the largest of B, KiB, MiB that divides the size
				const char* unit = strpbrk( line, "BKMG" );
				const int64 scale = ( unit == NULL || unit[0] == 'B' ) ? -1 : ( unit[0] == 'M' ? 1024 : ( unit[0] == 'G' ? 1024 * 1024 : 1 ) );
				kib += ( scale < 0 ) ? v / 1024 : v * scale;
			}
		}
		fclose( f );
		if( drm && client >= 0 && clients.FindIndex( client ) < 0 )
		{
			clients.Append( client );
			total += kib;
		}
	}
	closedir( dir );
	return total;
#else
	return -1;
#endif
}

// the program, the layout and the buffers, at a bake's first probe; false leaves the bake on the CPU blur
static bool R_EnvprobeBlurInit( const bakeContext_t* bake, bool withSums )
{
	if( epBlur.tried )
	{
		return epBlur.ok;	// a failure stays a failure for the whole bake; R_EnvprobeBakeRelease drops what was made
	}
	epBlur.tried = true;

	if( bake->ggxH == NULL )
	{
		return false;	// exactGgx keeps the CPU blur
	}

	nvrhi::IDevice* device = deviceManager->GetDevice();
	const idList<shaderMacro_t> noMacros;
	// review J34-r1 ( Neon 1 ): the program manager stops the engine on a missing blob ( GetBytecode's FatalError ), so the
	// blob is looked for first and its absence leaves the bake on the CPU blur, as the warning below says
	{
#if ID_REVERSED_Z
		const char* blobDir = ( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 ) ? "dxil_rz" : "spirv_rz";
#else
		const char* blobDir = ( deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::D3D12 ) ? "dxil" : "spirv";
#endif
		if( fileSystem->ReadFile( va( "renderprogs2/%s/builtin/bake/envprobe_blur.cs.bin", blobDir ), NULL, NULL ) <= 0 )
		{
			common->Warning( "bakeEnvironmentProbes: renderprogs2/%s/builtin/bake/envprobe_blur.cs.bin is missing; the CPU blurs every probe", blobDir );
			return false;
		}
	}
	epBlur.shader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/bake/envprobe_blur", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( !epBlur.shader )
	{
		common->Warning( "bakeEnvironmentProbes: the GPU blur's program did not load; the CPU blurs every probe" );
		return false;
	}

	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Compute;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::PushConstants( 0, sizeof( envprobeBlurConstants_t ) ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 )
	};
	epBlur.layout = device->createBindingLayout( layoutDesc );
	epBlur.made += epBlur.layout ? 1 : 0;
	if( epBlur.layout )
	{
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { epBlur.layout };
		pipelineDesc.CS = epBlur.shader;
		epBlur.pipeline = R_CreateComputePipelineTimed( device, pipelineDesc );
		epBlur.made += epBlur.pipeline ? 1 : 0;
	}

	const int numMips = idMath::BitsForInteger( RADIANCE_OCTAHEDRON_SIZE );
	const int texels = R_EnvprobeLevelBase( RADIANCE_OCTAHEDRON_SIZE, numMips );

	nvrhi::TextureDesc faceDesc;
	faceDesc.width = ENVPROBE_CAPTURE_SIZE;
	faceDesc.height = ENVPROBE_CAPTURE_SIZE;
	faceDesc.arraySize = 6;
	faceDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
	faceDesc.format = nvrhi::Format::RGBA32_FLOAT;
	faceDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	faceDesc.keepInitialState = true;
	faceDesc.debugName = "EnvprobeBlur Faces";
	epBlur.faces = device->createTexture( faceDesc );
	epBlur.made += epBlur.faces ? 1 : 0;

	nvrhi::BufferDesc ggxDesc;
	ggxDesc.byteSize = ( numMips - 1 ) * ENVPROBE_RADIANCE_SAMPLES * sizeof( idVec4 );
	ggxDesc.structStride = sizeof( idVec4 );
	ggxDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	ggxDesc.keepInitialState = true;
	ggxDesc.debugName = "EnvprobeBlur GGX";
	epBlur.ggxH = device->createBuffer( ggxDesc );
	epBlur.made += epBlur.ggxH ? 1 : 0;

	nvrhi::BufferDesc levelDesc;
	levelDesc.byteSize = texels * 8;
	levelDesc.structStride = 8;
	levelDesc.canHaveUAVs = true;
	levelDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
	levelDesc.keepInitialState = true;
	levelDesc.debugName = "EnvprobeBlur Levels";
	epBlur.levels = device->createBuffer( levelDesc );
	epBlur.made += epBlur.levels ? 1 : 0;

	epBlur.withSums = withSums;
	nvrhi::BufferDesc sumDesc;
	sumDesc.byteSize = withSums ? texels * 16 : 16;
	sumDesc.structStride = 16;
	sumDesc.canHaveUAVs = true;
	sumDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
	sumDesc.keepInitialState = true;
	sumDesc.debugName = "EnvprobeBlur Sums";
	epBlur.sums = device->createBuffer( sumDesc );
	epBlur.made += epBlur.sums ? 1 : 0;

	nvrhi::BufferDesc stagingDesc;
	stagingDesc.byteSize = texels * 8;
	stagingDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
	stagingDesc.initialState = nvrhi::ResourceStates::CopyDest;
	stagingDesc.keepInitialState = true;
	stagingDesc.debugName = "EnvprobeBlur Levels Staging";
	epBlur.levelsStaging = device->createBuffer( stagingDesc );
	epBlur.made += epBlur.levelsStaging ? 1 : 0;
	if( withSums )
	{
		stagingDesc.byteSize = texels * 16;
		stagingDesc.debugName = "EnvprobeBlur Sums Staging";
		epBlur.sumsStaging = device->createBuffer( stagingDesc );
		epBlur.made += epBlur.sumsStaging ? 1 : 0;
	}

	epBlur.query = device->createEventQuery();
	epBlur.made += epBlur.query ? 1 : 0;
	epBlur.commandList = device->createCommandList();
	epBlur.made += epBlur.commandList ? 1 : 0;

	if( !epBlur.pipeline || !epBlur.faces || !epBlur.ggxH || !epBlur.levels || !epBlur.sums || !epBlur.levelsStaging || ( withSums && !epBlur.sumsStaging ) || !epBlur.query || !epBlur.commandList )
	{
		common->Warning( "bakeEnvironmentProbes: the device could not make the GPU blur's objects; the CPU blurs every probe" );
		return false;	// R_EnvprobeBakeRelease drops what was made
	}

	nvrhi::BindingSetDesc setDesc;
	setDesc.bindings =
	{
		nvrhi::BindingSetItem::PushConstants( 0, sizeof( envprobeBlurConstants_t ) ),
		nvrhi::BindingSetItem::Texture_SRV( 0, epBlur.faces ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, epBlur.ggxH ),
		nvrhi::BindingSetItem::StructuredBuffer_UAV( 0, epBlur.levels ),
		nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, epBlur.sums )
	};
	epBlur.set = device->createBindingSet( setDesc, epBlur.layout );
	epBlur.made += epBlur.set ? 1 : 0;

	epBlur.upload = ( float* )R_EnvprobeAlloc( ENVPROBE_CAPTURE_SIZE * ENVPROBE_CAPTURE_SIZE * 4 * sizeof( float ) );
	if( !epBlur.set || epBlur.upload == NULL )
	{
		common->Warning( "bakeEnvironmentProbes: the GPU blur's binding set or upload memory failed; the CPU blurs every probe" );
		return false;
	}
	epBlur.ok = true;
	return true;
}

/*
==================
R_EnvprobeBlurRun

One probe's nine levels from its six captured faces ( RGB16F, as the CPU job reads them ). With linearOut NULL the levels
go into job->outFaces[face][mip]; else into linearOut ( three halves a texel, R_EnvprobeLevelBase's layout ), and the
floats before the store into sumsOut when the bake made the sums buffer. False when a step failed ( nothing is written ).
==================
*/
static bool R_EnvprobeBlurRun( bakeContext_t* bake, byte* const faces[6], calcEnvprobeParms_t* job, halfFloat_t* linearOut, float* sumsOut, uint64& stageTime )
{
	nvrhi::IDevice* device = deviceManager->GetDevice();
	const int captureSize = ENVPROBE_CAPTURE_SIZE;
	const int faceSize = RADIANCE_OCTAHEDRON_SIZE;
	const int numMips = idMath::BitsForInteger( faceSize );
	const int texels = R_EnvprobeLevelBase( faceSize, numMips );
	const float* halfToFloat = bake->halfToFloat;

	for( int face = 0; face < 6; face++ )
	{
		if( faces[face] == NULL )
		{
			return false;	// review J34-r1 ( Neon 2 ): a face whose readback failed; the caller raises the error
		}
	}

	nvrhi::ICommandList* commandList = epBlur.commandList;
	commandList->open();

	if( !epBlur.ggxWritten )
	{
		const int entries = ( numMips - 1 ) * ENVPROBE_RADIANCE_SAMPLES;
		idVec4* table = ( idVec4* )R_EnvprobeAlloc( entries * sizeof( idVec4 ) );
		if( table == NULL )
		{
			commandList->close();
			return false;
		}
		for( int i = 0; i < entries; i++ )
		{
			table[i].Set( bake->ggxH[i].x, bake->ggxH[i].y, bake->ggxH[i].z, 0.0f );
		}
		commandList->writeBuffer( epBlur.ggxH, table, entries * sizeof( idVec4 ) );
		R_EnvprobeFree( table, entries * sizeof( idVec4 ) );
		epBlur.ggxWritten = true;
	}

	// the faces as the CPU job reads them: the bake's half table ( F16toF32 itself ), or F16toF32 under exactHalf
	for( int face = 0; face < 6; face++ )
	{
		const halfFloat_t* src = ( const halfFloat_t* )faces[face];
		float* dst = epBlur.upload;
		for( int p = 0; p < captureSize * captureSize; p++ )
		{
			for( int c = 0; c < 3; c++ )
			{
				dst[p * 4 + c] = ( halfToFloat != NULL ) ? halfToFloat[src[p * 3 + c]] : F16toF32( src[p * 3 + c] );
			}
			dst[p * 4 + 3] = 0.0f;
		}
		commandList->writeTexture( epBlur.faces, face, 0, dst, captureSize * 4 * sizeof( float ) );
	}
	stageTime = R_BakeStage( bake, BAKE_STAGE_GPU_UPLOAD, stageTime );

	nvrhi::ComputeState state;
	state.pipeline = epBlur.pipeline;
	state.bindings = { epBlur.set };
	commandList->setComputeState( state );
	for( int mip = 0, mipSize = faceSize; mip < numMips; mip++, mipSize = Max( 1, mipSize >> 1 ) )
	{
		envprobeBlurConstants_t constants;
		constants.level[0] = mip;
		constants.level[1] = mipSize;
		constants.level[2] = R_EnvprobeLevelBase( faceSize, mip );
		constants.level[3] = ( mip > 0 ) ? ENVPROBE_RADIANCE_SAMPLES : 0;
		constants.table[0] = ( mip > 0 ) ? ( mip - 1 ) * ENVPROBE_RADIANCE_SAMPLES : 0;
		constants.table[1] = captureSize;
		constants.table[2] = ( sumsOut != NULL && epBlur.withSums ) ? 1 : 0;
		constants.table[3] = 0;
		commandList->setPushConstants( &constants, sizeof( constants ) );
		commandList->dispatch( ( mipSize + 7 ) / 8, ( mipSize + 7 ) / 8, 6 );
	}
	commandList->copyBuffer( epBlur.levelsStaging, 0, epBlur.levels, 0, texels * 8 );
	if( sumsOut != NULL && epBlur.withSums )
	{
		commandList->copyBuffer( epBlur.sumsStaging, 0, epBlur.sums, 0, texels * 16 );
	}
	commandList->close();
	device->executeCommandList( commandList );
	device->resetEventQuery( epBlur.query );
	device->setEventQuery( epBlur.query, nvrhi::CommandQueue::Graphics );
	device->waitEventQuery( epBlur.query );
	stageTime = R_BakeStage( bake, BAKE_STAGE_GPU_BLUR, stageTime );

	const uint32_t* bits = ( const uint32_t* )device->mapBuffer( epBlur.levelsStaging, nvrhi::CpuAccessMode::Read );
	if( bits == NULL )
	{
		return false;
	}
	for( int mip = 0, mipSize = faceSize; mip < numMips; mip++, mipSize = Max( 1, mipSize >> 1 ) )
	{
		const int base = R_EnvprobeLevelBase( faceSize, mip );
		for( int face = 0; face < 6; face++ )
		{
			halfFloat_t* dst = ( linearOut != NULL ) ? linearOut + ( base + face * mipSize * mipSize ) * 3 : job->outFaces[face][mip];
			const uint32_t* src = bits + ( base + face * mipSize * mipSize ) * 2;
			for( int p = 0; p < mipSize * mipSize; p++ )
			{
				dst[p * 3 + 0] = ( halfFloat_t )( src[p * 2 + 0] & 0xFFFF );
				dst[p * 3 + 1] = ( halfFloat_t )( src[p * 2 + 0] >> 16 );
				dst[p * 3 + 2] = ( halfFloat_t )( src[p * 2 + 1] & 0xFFFF );
			}
		}
	}
	device->unmapBuffer( epBlur.levelsStaging );
	if( sumsOut != NULL && epBlur.withSums )
	{
		const float* sums = ( const float* )device->mapBuffer( epBlur.sumsStaging, nvrhi::CpuAccessMode::Read );
		if( sums == NULL )
		{
			return false;
		}
		for( int t = 0; t < texels; t++ )
		{
			sumsOut[t * 3 + 0] = sums[t * 4 + 0];
			sumsOut[t * 3 + 1] = sums[t * 4 + 1];
			sumsOut[t * 3 + 2] = sums[t * 4 + 2];
		}
		device->unmapBuffer( epBlur.sumsStaging );
	}
	epBlur.runs++;
	stageTime = R_BakeStage( bake, BAKE_STAGE_GPU_READBACK, stageTime );
	return true;
}

/*
==================
The encode jobs ( WP-J34, design 2.2 )

One job a probe: its levels packed to R11G11B10F ( the finalisation's own loop ) and compressed to BC6H into an
idBinaryImage of its own on the heap, through LoadCubeMipchainBC6HJob, whose encoder records a failure instead of printing.
Heap only ( Mem_Alloc ), no R_StaticAlloc. The main thread writes and loads the images in tr.envprobeJobs' order.
==================
*/
struct envprobeEncodeJob_t
{
	const calcEnvprobeParms_t*		probe;			// read only: outFaces, outHeight, filename
	const float*					halfToFloat;
	idBinaryImage*					image;			// made by the job; NULL when it failed
	byte*							faceMips[6 * 16];
	halfFloat_t*					scratch;
	const char*						error;			// a static string; NULL when the job succeeded
	unsigned int					mxcsr;			// review J34-r1 ( Neon 9 ): the main thread's SSE controls ( FTZ, DAZ ), set in the job
	bool							hq;
};

static idList<envprobeEncodeJob_t*>	epEncodeJobs;

static void R_EnvprobeEncodeJob( envprobeEncodeJob_t* job )
{
	const int faceSize = job->probe->outHeight;
	const int numLevels = idMath::BitsForInteger( faceSize );
	job->error = NULL;
#if defined( USE_INTRINSICS_SSE )
	// the serial loop runs on the main thread, which flushes denormals ( R_InitOpenGL ); a job thread need not: the encoder
	// runs under the main thread's controls so both give the same bytes, and the thread's own come back after
	const unsigned int jobMxcsr = _mm_getcsr();
	_mm_setcsr( ( job->mxcsr & ~0x3Fu ) | ( jobMxcsr & 0x3Fu ) );
#endif

	for( int side = 0; side < 6; side++ )
	{
		int mipSize = faceSize;
		for( int level = 0; level < numLevels; level++ )
		{
			const halfFloat_t* s = job->probe->outFaces[side][level];
			byte* packed = ( byte* )Mem_Alloc( mipSize * mipSize * 4, TAG_RENDER );
			if( packed == NULL )
			{
				job->error = "out of memory for a packed level";
#if defined( USE_INTRINSICS_SSE )
				_mm_setcsr( jobMxcsr );	// review J34-r2 ( stage 2, 8 ): the thread's own controls back on every way out
#endif
				return;
			}
			job->faceMips[side * numLevels + level] = packed;
			for( int p = 0; p < mipSize * mipSize; p++ )
			{
				float rgb[3];
				for( int c = 0; c < 3; c++ )
				{
					rgb[c] = ( job->halfToFloat != NULL ) ? job->halfToFloat[s[p * 3 + c]] : F16toF32( s[p * 3 + c] );
				}
				( ( uint32_t* )packed )[p] = float3_to_r11g11b10f( rgb );
			}
			mipSize = Max( 1, mipSize >> 1 );
		}
	}

	job->scratch = ( halfFloat_t* )Mem_Alloc( faceSize * faceSize * 4 * sizeof( halfFloat_t ), TAG_RENDER );
	if( job->scratch == NULL )
	{
		job->error = "out of memory for the encoder's half floats";
#if defined( USE_INTRINSICS_SSE )
		_mm_setcsr( jobMxcsr );	// review J34-r2 ( stage 2, 8 )
#endif
		return;
	}

	idStrStatic< MAX_OSPATH > baseName = job->probe->filename;
	baseName.StripFileExtension();
	idStrStatic< MAX_OSPATH > genName = baseName;
	idImage::GetGeneratedName( genName, TD_HDR_LIGHTPROBE, CF_NATIVE_HDR );
	job->image = new( TAG_RENDER ) idBinaryImage( genName );
	if( job->image == NULL )
	{
		job->error = "out of memory for the image";
	}
	else if( !job->image->LoadCubeMipchainBC6HJob( faceSize, ( const byte* const* )job->faceMips, numLevels, job->scratch, &job->error, job->hq ) )
	{
		delete job->image;
		job->image = NULL;
		if( job->error == NULL )
		{
			job->error = "the encoder refused a level";
		}
	}

	for( int i = 0; i < 6 * 16; i++ )
	{
		if( job->faceMips[i] != NULL )
		{
			Mem_Free( job->faceMips[i] );
			job->faceMips[i] = NULL;
		}
	}
	Mem_Free( job->scratch );
	job->scratch = NULL;
#if defined( USE_INTRINSICS_SSE )
	_mm_setcsr( jobMxcsr );
#endif
}

REGISTER_PARALLEL_JOB( R_EnvprobeEncodeJob, "R_EnvprobeEncodeJob" );

// dumpFaces<n>: one captured face as EXR under the save path ( fs_savepath: never the farm's base )
static void R_EnvprobeDumpFace( const idStr& baseName, int probe, int drawing, int side, const byte* face )
{
	idStr dumpName;
	dumpName.Format( "j34faces/%s/probe%d_drawing%d_side%d.exr", baseName.c_str(), probe, drawing, side );
	R_WriteEXR( dumpName, face, 3, ENVPROBE_CAPTURE_SIZE, ENVPROBE_CAPTURE_SIZE, "fs_savepath" );
}

static void R_EnvprobeFreeEncodeJob( envprobeEncodeJob_t* job )
{
	if( job == NULL )
	{
		return;
	}
	for( int i = 0; i < 6 * 16; i++ )
	{
		if( job->faceMips[i] != NULL )
		{
			Mem_Free( job->faceMips[i] );
		}
	}
	if( job->scratch != NULL )
	{
		Mem_Free( job->scratch );
	}
	if( job->image != NULL )
	{
		delete job->image;
	}
	R_EnvprobeFree( job, sizeof( *job ) );
}

/*
==================
R_EnvprobeBakeRelease

R_BakeEnd's release of what WP-J34 holds, on every way out of a bake ( its end, an error's unwinding, the next bake's
begin, shutdown ), after the job lists are quiet: the GPU blur's objects, the encode jobs, the harmonics' faces. With print,
the engine's own counts before and after: objects made and dropped, heap blocks still held, the process's GPU memory.
==================
*/
void R_EnvprobeBakeRelease( bool print )
{
	int held = 0;
	held += epBlur.layout ? 1 : 0;
	held += epBlur.pipeline ? 1 : 0;
	held += epBlur.faces ? 1 : 0;
	held += epBlur.ggxH ? 1 : 0;
	held += epBlur.levels ? 1 : 0;
	held += epBlur.sums ? 1 : 0;
	held += epBlur.levelsStaging ? 1 : 0;
	held += epBlur.sumsStaging ? 1 : 0;
	held += epBlur.set ? 1 : 0;
	held += epBlur.query ? 1 : 0;
	held += epBlur.commandList ? 1 : 0;

	const int made = epBlur.made;
	const int runs = epBlur.runs;
	int encodeJobs = 0;		// the jobs still held: none after a bake that ended normally
	for( int i = 0; i < epEncodeJobs.Num(); i++ )
	{
		encodeJobs += ( epEncodeJobs[i] != NULL ) ? 1 : 0;
	}
	const int64 kibBefore = ( made > 0 ) ? R_EnvprobeProcessGpuKiB() : -1;

	for( int i = 0; i < epEncodeJobs.Num(); i++ )
	{
		R_EnvprobeFreeEncodeJob( epEncodeJobs[i] );
	}
	epEncodeJobs.Clear();
	for( int j = 0; j < 6; j++ )
	{
		if( epHarmonicsFaces[j] != NULL )
		{
			Mem_Free( epHarmonicsFaces[j] );	// R_ReadProbeColorAndDepthRGB16FInBake's, as bakeContext_t::probeFaces
			epHarmonicsFaces[j] = NULL;
		}
	}
	if( epBlur.upload != NULL )
	{
		R_EnvprobeFree( epBlur.upload, ENVPROBE_CAPTURE_SIZE * ENVPROBE_CAPTURE_SIZE * 4 * sizeof( float ) );
	}

	// review J34-r1 ( Neon 6 ): the device idle before the handles are dropped ( every blur run already waited for its own
	// work; this keeps the order safe for anything later )
	if( made > 0 && deviceManager != NULL && deviceManager->GetDevice() != NULL )
	{
		deviceManager->GetDevice()->waitForIdle();
	}
	epBlur.set = nullptr;
	epBlur.pipeline = nullptr;
	epBlur.layout = nullptr;
	epBlur.faces = nullptr;
	epBlur.ggxH = nullptr;
	epBlur.levels = nullptr;
	epBlur.sums = nullptr;
	epBlur.levelsStaging = nullptr;
	epBlur.sumsStaging = nullptr;
	epBlur.query = nullptr;
	epBlur.commandList = nullptr;
	epBlur.shader = nullptr;
	epBlur.upload = NULL;
	epBlur.withSums = false;
	epBlur.ggxWritten = false;
	epBlur.tried = false;
	epBlur.ok = false;
	R_EnvprobeResetCompare();	// an aborted compareBlur's counts do not reach the next bake
	epBlur.made = 0;
	epBlur.runs = 0;

	if( made > 0 && deviceManager != NULL && deviceManager->GetDevice() != NULL )
	{
		deviceManager->GetDevice()->runGarbageCollection();
	}

	if( print && ( made > 0 || encodeJobs > 0 || epHeapBlocks != 0 ) )
	{
		common->Printf( "envprobe bake release: GPU objects made %d, held %d, dropped %d; blur runs %d; encode jobs still held and freed %d; bake heap still held %lld blocks, %lld bytes; process GPU memory %lld KiB before, %lld KiB after\n",
						made, held, held, runs, encodeJobs, ( long long )epHeapBlocks, ( long long )epHeapBytes, ( long long )kibBefore, ( long long )( ( made > 0 ) ? R_EnvprobeProcessGpuKiB() : -1 ) );
	}
}
/*
==================
compareBlur ( gate 2 ): the GPU's levels against the CPU job's, per level over the whole bake
==================
*/
struct envprobeBlurCompare_t
{
	int64							channels[16];
	int64							differ[16];		// half channels that differ, the flips at 2^-14 not counted
	int64							flips[16];		// 0 against 2^-14 ( 0x0400 ): the store's flush
	int64							beyond[16];		// float results beyond 1e-5 * max( |cpu|, the level's mean )
	int								maxSteps[16];
	float							maxRel[16];
	int								worst[16][3];	// probe, face, texel of the largest step
	int								probes;
	int								repeatDiffer;	// gate 3: probes whose second GPU run differed from the first
	int								traced;
	int								tracedNearEdge;
};

static envprobeBlurCompare_t epCmp;

static void R_EnvprobeResetCompare()
{
	memset( &epCmp, 0, sizeof( epCmp ) );
}

static size_t R_EnvprobeCompareTexels()
{
	return ( size_t )R_EnvprobeLevelBase( RADIANCE_OCTAHEDRON_SIZE, idMath::BitsForInteger( RADIANCE_OCTAHEDRON_SIZE ) );
}

static bool R_EnvprobeAllocCompare( calcEnvprobeParms_t* job )
{
	const size_t texels = R_EnvprobeCompareTexels();
	job->gpuLevels = ( halfFloat_t* )R_EnvprobeAlloc( texels * 3 * sizeof( halfFloat_t ) );
	job->gpuSums = ( float* )R_EnvprobeAlloc( texels * 3 * sizeof( float ) );
	job->cpuSums = ( float* )R_EnvprobeAlloc( texels * 3 * sizeof( float ) );
	return job->gpuLevels != NULL && job->gpuSums != NULL && job->cpuSums != NULL;
}

static void R_EnvprobeFreeCompare( calcEnvprobeParms_t* job )
{
	const size_t texels = R_EnvprobeCompareTexels();
	R_EnvprobeFree( job->gpuLevels, texels * 3 * sizeof( halfFloat_t ) );
	R_EnvprobeFree( job->gpuSums, texels * 3 * sizeof( float ) );
	R_EnvprobeFree( job->cpuSums, texels * 3 * sizeof( float ) );
	job->gpuLevels = NULL;
	job->gpuSums = NULL;
	job->cpuSums = NULL;
}

// the smallest margin by which any of a texel's samples chose its face ( ( major - runner-up ) / major ): a sample whose
// direction moves by a last bit can change face only where this is near 0, and the blur does not filter across faces
static float R_EnvprobeTraceTexel( const idVec3* ggxH, int mip, int face, int x, int y, int mipSize )
{
	const idVec3 N = MapXYSToDirection( x, y, face, mipSize, mipSize );
	const idVec3 V = N;
	idVec3 upVector = abs( N.z ) < 0.999f ? idVec3( 0, 0, 1 ) : idVec3( 1, 0, 0 );
	idVec3 tangentX = upVector.Cross( N );
	tangentX.Normalize();
	idVec3 tangentY = N.Cross( tangentX );
	float margin = 1.0f;
	for( int s = 0; s < ENVPROBE_RADIANCE_SAMPLES; s++ )
	{
		const idVec3& h = ggxH[( mip - 1 ) * ENVPROBE_RADIANCE_SAMPLES + s];
		idVec3 H = tangentX * h.x + tangentY * h.y + N * h.z;
		H.Normalize();
		idVec3 L = ( 2.0 * ( H * ( V * H ) ) - V );
		if( ( N * L ) <= 0.0f )
		{
			continue;
		}
		float a[3] = { fabs( L.x ), fabs( L.y ), fabs( L.z ) };
		const float major = Max( a[0], Max( a[1], a[2] ) );
		const float second = ( major == a[0] ) ? Max( a[1], a[2] ) : ( ( major == a[1] ) ? Max( a[0], a[2] ) : Max( a[0], a[1] ) );
		if( major > 0.0f )
		{
			margin = Min( margin, ( major - second ) / major );
		}
	}
	return margin;
}

static void R_EnvprobeCompareBlur( const calcEnvprobeParms_t* job, const idVec3* ggxH, const float* halfToFloat )
{
	const int faceSize = job->outHeight;
	const int numMips = idMath::BitsForInteger( faceSize );
	int probeDiffer = 0;
	int probeBeyond = 0;
	int probeFlips = 0;
	for( int mip = 0, mipSize = faceSize; mip < numMips; mip++, mipSize = Max( 1, mipSize >> 1 ) )
	{
		const int base = R_EnvprobeLevelBase( faceSize, mip );
		double meanSum = 0.0;
		for( int face = 0; face < 6; face++ )
		{
			for( int p = 0; p < mipSize * mipSize * 3; p++ )
			{
				meanSum += fabs( job->cpuSums[( base + face * mipSize * mipSize ) * 3 + p] );
			}
		}
		const float mean = ( float )( meanSum / ( 6.0 * mipSize * mipSize * 3 ) );
		int traced = 0;
		for( int face = 0; face < 6; face++ )
		{
			const halfFloat_t* cpu = job->outFaces[face][mip];
			for( int p = 0; p < mipSize * mipSize; p++ )
			{
				const int t = base + face * mipSize * mipSize + p;
				bool texelBeyond = false;
				for( int c = 0; c < 3; c++ )
				{
					const halfFloat_t a = cpu[p * 3 + c];
					const halfFloat_t b = job->gpuLevels[t * 3 + c];
					epCmp.channels[mip]++;
					if( a != b )
					{
						if( ( a == 0 && b == 0x0400 ) || ( a == 0x0400 && b == 0 ) )
						{
							epCmp.flips[mip]++;
							probeFlips++;
						}
						else
						{
							epCmp.differ[mip]++;
							probeDiffer++;
							const int steps = ( ( a ^ b ) & 0x8000 ) ? 0xFFFF : abs( ( int )a - ( int )b );
							const float fa = ( halfToFloat != NULL ) ? halfToFloat[a] : F16toF32( a );
							const float fb = ( halfToFloat != NULL ) ? halfToFloat[b] : F16toF32( b );
							const float rel = fabs( fa - fb ) / Max( fabs( fa ), 1e-30f );
							if( steps > epCmp.maxSteps[mip] )
							{
								epCmp.maxSteps[mip] = steps;
								epCmp.worst[mip][0] = job->probeIndex;
								epCmp.worst[mip][1] = face;
								epCmp.worst[mip][2] = p;
							}
							epCmp.maxRel[mip] = Max( epCmp.maxRel[mip], rel );
						}
					}
					const float cs = job->cpuSums[t * 3 + c];
					const float gs = job->gpuSums[t * 3 + c];
					if( fabs( gs - cs ) > 1e-5f * Max( fabs( cs ), mean ) )
					{
						texelBeyond = true;
					}
				}
				if( texelBeyond )
				{
					epCmp.beyond[mip]++;
					probeBeyond++;
					if( mip > 0 && traced < 4 && ggxH != NULL )
					{
						const float margin = R_EnvprobeTraceTexel( ggxH, mip, face, p % mipSize, p / mipSize, mipSize );
						epCmp.traced++;
						epCmp.tracedNearEdge += ( margin < 1e-5f ) ? 1 : 0;
						common->Printf( "compareBlur: probe %d mip %d face %d texel %d %d beyond 1e-5: the smallest face margin of its samples %g%s\n",
										job->probeIndex, mip, face, p % mipSize, p / mipSize, margin, ( margin < 1e-5f ) ? " ( a sample at a face edge )" : "" );
						traced++;
					}
				}
			}
		}
	}
	epCmp.probes++;
	common->Printf( "compareBlur: probe %d: %d half channels differ, %d flips at 2^-14, %d texels beyond the float tolerance\n", job->probeIndex, probeDiffer, probeFlips, probeBeyond );
}

static void R_EnvprobePrintCompareBlur()
{
	if( epCmp.probes == 0 )
	{
		return;
	}
	common->Printf( "compareBlur: %d probes; GPU repeat ( gate 3 ): %d probes differed between two GPU runs\n", epCmp.probes, epCmp.repeatDiffer );
	for( int mip = 0; mip < 16 && epCmp.channels[mip] > 0; mip++ )
	{
		common->Printf( "compareBlur: mip %d: channels %lld, differ %lld ( %.6f %% ), flips %lld, max steps %d ( probe %d face %d texel %d ), max rel %g, texels beyond 1e-5 %lld\n",
						mip, ( long long )epCmp.channels[mip], ( long long )epCmp.differ[mip], 100.0 * epCmp.differ[mip] / epCmp.channels[mip], ( long long )epCmp.flips[mip],
						epCmp.maxSteps[mip], epCmp.worst[mip][0], epCmp.worst[mip][1], epCmp.worst[mip][2], epCmp.maxRel[mip], ( long long )epCmp.beyond[mip] );
	}
	common->Printf( "compareBlur: traced %d texels beyond the tolerance, %d of them with a sample at a face edge\n", epCmp.traced, epCmp.tracedNearEdge );
	memset( &epCmp, 0, sizeof( epCmp ) );
}

// compareEncode ( gate 4 ): the job's image against today's serial one, header and every image's bytes
static bool R_EnvprobeSameImage( const idBinaryImage& a, const idBinaryImage& b )
{
	// the fields the loads fill ( sourceFileTime and headerMagic are written by WriteGeneratedFile, review 1 )
	const bimageFile_t& fa = a.GetFileHeader();
	const bimageFile_t& fb = b.GetFileHeader();
	if( fa.textureType != fb.textureType || fa.format != fb.format || fa.colorFormat != fb.colorFormat || fa.width != fb.width
			|| fa.height != fb.height || fa.numLevels != fb.numLevels || a.NumImages() != b.NumImages() )
	{
		return false;
	}
	for( int i = 0; i < a.NumImages(); i++ )
	{
		if( memcmp( &a.GetImageHeader( i ), &b.GetImageHeader( i ), sizeof( bimageImage_t ) ) != 0 )
		{
			return false;
		}
		if( a.GetImageHeader( i ).dataSize != b.GetImageHeader( i ).dataSize || memcmp( a.GetImageData( i ), b.GetImageData( i ), a.GetImageHeader( i ).dataSize ) != 0 )
		{
			return false;
		}
	}
	return true;
}

/*
==================
R_EnvprobePrintAreasWithoutGrid ( PB-6 )

A probe drawn with bounce shows the light grid's light, so the grid is baked first. Every area with surfaces whose grid
image is missing, not loaded or defaulted, or which has no valid grid point, is printed; the count line is what the
re-bake script stops on.
==================
*/
static int R_EnvprobePrintAreasWithoutGrid( idRenderWorldLocal* world )
{
	int count = 0;
	for( int a = 0; a < world->numPortalAreas; a++ )
	{
		portalArea_t* area = &world->portalAreas[a];
		if( area->entityRefs.areaNext == &area->entityRefs )
		{
			continue;	// nothing drawn there
		}
		const LightGrid& grid = area->lightGrid;
		const char* why = NULL;
		// review J34-r1 ( 4f ): an area thinner than one grid cell has no grid point at all ( SetupLightGrid gives it none,
		// no bake writes its atlas, and the load then defaults its image ): said so first, since a re-bake cannot change it
		if( grid.lightGridPoints.Num() == 0 )
		{
			why = "no grid points: the area is smaller than one grid cell, and no bake gives it any";
		}
		else if( grid.irradianceImage == NULL )
		{
			why = "no grid image";
		}
		else if( !grid.irradianceImage->IsLoaded() )
		{
			why = "grid image not loaded";
		}
		else if( grid.irradianceImage->IsDefaulted() )
		{
			why = "grid image defaulted";
		}
		else if( grid.CountValidGridPoints() == 0 )
		{
			why = "no valid grid point";
		}
		if( why != NULL )
		{
			common->Printf( "bakeEnvironmentProbes: area %d has no light grid ( %s ): its world surfaces add no bounce to the probes ( a model reaching an area with a grid takes that grid, as on screen )\n", a, why );
			count++;
		}
	}
	common->Printf( "bakeEnvironmentProbes: %d areas with surfaces and no light grid\n", count );
	return count;
}

// ---- review J34-r2 ( stage 2, 1 ): what a bake's bytes rest on, on record ( one line at the start of both bakes ), and the
// shading set a bounce probe bake needs ----
static constexpr const char* const bakeSettingsCVars[] =
{
	// the shading set ( the ambient pass of a bounce capture reads it too )
	"r_diffuseModel", "r_diffuseOrenNayarScale", "r_diffuseMinnaertK", "r_diffuseChanRetro", "r_diffuseBurleyRenorm",
	"r_normalContrastScale", "r_horizonBendStrength", "r_horizonBendOffset", "r_lightFacingGate", "r_diffuseSpecularShare",
	"r_specularAA", "r_specularAAStrength", "image_normalVariance", "r_normalVarianceAniso",
	"r_anisotropicSpecular", "r_aoMicroShadows", "r_shadingExtForce", "r_skipDiffuse", "r_skipBump",	// r_aoMicroShadows: WP-J9 at the GTAO merge ( a capture's interactions draw it; the only AO cvar a capture rests on: GTAO skips capture views and the ambient pass binds white there )
	// ---- WP-J34 ( Wave 1B ): the shading cvars the bake is now ruled to keep at its default. r_emissiveScale and r_bakeEmissiveScale come with Phase 2: until then Find returns NULL, so the settings line prints ? for them and R_BakeShadingOffDefaults skips them ----
	"r_emissiveScale", "r_bakeEmissiveScale", "r_shHemisphereOcclusion", "r_lightGridConeSteer",
	// ---- END WP-J34 ----
	"r_materialSlots",	// WP-BC7-SLOTS ( Stage 2 ): diffuseSlot / specSlot lobes in the captures' interactions
	// the light, the grid and the bake
	"r_lightScale", "r_forceAmbient", "r_useLightGrid", "r_lightGridDirGain", "r_lightGridBounces", "r_lightGridAtlasEdgeRule",
	"image_highQualityCompression", "r_bakeRayTracing",
	// drawing, culling and shadows ( already before WP-J34 )
	"r_skipInteractions", "r_skipSpecular", "r_skipShaderPasses", "r_skipAmbient", "r_skipTranslucent", "r_skipParticles",
	"r_skipDecals", "r_skipOverlays", "r_skipDeforms", "r_skipDynamicTextures", "r_skipGuiShaders", "r_skipFogLights",
	"r_skipBlendLights", "r_skipSuppress", "r_skipSubviews", "r_skipShadows", "r_skipStaticShadows", "r_skipDynamicShadows",
	"r_singleLight", "r_singleArea", "r_singleEntity", "r_useShadowMapping", "r_useShadowAtlas", "r_shadowMapAtlasSize",
	"r_shadowMapSplits", "r_shadowMapSplitWeight", "r_shadowMapSplitFar", "r_shadowMapLodScale", "r_shadowMapJitterScale",
	"r_shadowMapSamples", "r_shadowMapSingleSide", "r_shadowMapFrustumFOV", "r_shadowMapPolygonFactor",
	"r_shadowMapOccluderFacing", "r_shadowMapRegularDepthBiasScale", "r_shadowMapSunDepthBiasScale", "r_useLightAreaCulling",
	"r_useLightScissors", "r_useAreasConnectedForShadowCulling", "r_lodMaterialDistance", "r_viewDistance", "r_renderMode",
	"r_znear", "image_pixelLook",
	// ---- TRACK J ( bake prep, the owner's rulings 11 to 13 of 2026-12-03 ): the moment ( the frame count of a wait, the
	// game's tic and its stop ), the sound-driven lights' level, and the shadow cache a capture's shadows go through ----
	"com_waitPerFrame", "com_fixedTic", "com_engineHz", "timescale", "g_stopTime", "r_bakeSoundLevel", "r_shadowCache"
	// ---- END TRACK J ----
};
static constexpr int bakeShadingCVarCount = 24;	// the first entries: the shading set and the two skips it shares
static constexpr bool R_BakeCVarNameEq( const char* a, const char* b )
{
	return ( *a == *b ) && ( *a == '\0' || R_BakeCVarNameEq( a + 1, b + 1 ) );
}
static_assert( bakeShadingCVarCount < ( int )( sizeof( bakeSettingsCVars ) / sizeof( bakeSettingsCVars[0] ) )
			   && R_BakeCVarNameEq( bakeSettingsCVars[bakeShadingCVarCount], "r_lightScale" ),
			   "bakeShadingCVarCount must stop right before r_lightScale" );
// ---- TRACK J ( bake prep, Neon's review e ): more of what a capture or a ray bake reads ( drawing, culling, shadows, LOD,
// occlusion, image loading, the subviews' finish ), on a second line: one print holds 4,096 bytes ----
static const char* const bakeSettingsCVars2[] =
{
	"r_textureAnisotropy", "image_mipFilter", "image_lightDeband", "r_forceShadowMapsOnAlphaTestedSurfaces",
	"r_lightKeys", "r_lampRadiusForce", "r_sunAngleForce", "r_showEmitters", "r_emitterEarlyOut", "r_distanceCull",
	"r_cullDistanceScale", "r_cullPixelsScale", "r_cullFadeFraction", "r_skipNewAmbient", "r_skipInteractionFastPath",
	"r_skipStaticInteractions", "r_skipDynamicInteractions", "r_skipPostProcess", "r_shadowMapLodBias",
	"r_shadowSoftnessForce", "r_shadowSoftnessSunBias", "r_shadowSoftnessLocalBias", "r_vkShadowMapPolygonOffset",
	"r_offsetfactor", "r_offsetunits", "r_offsetUnitsReversed", "r_useShadowSurfaceScissor", "r_lightAllBackFaces",
	"r_useMaskedOcclusionCulling", "r_mocFixes", "r_mocOccluderMinPixels", "r_mocOccluderMaxDist", "r_mocTriangleBudget",
	"r_mocSurfaceMargin", "r_modelLod", "r_modelLodPixels", "r_modelLodScale", "r_usePortals", "r_useEntityPortalCulling",
	"r_useLightPortalCulling", "r_useLightPortalFlow", "r_cameraRelative", "r_useEntityCallbacks", "r_singleSurface",
	"r_singleEnvprobe", "r_materialOverride", "r_probeNormalize", "r_ambientMultiBounce", "r_probeReflectionDim", "r_probeSpecularCullThreshold", "r_probeRoughMarchCap",
	"r_bakeClearEmptyFaceDepth", "r_useNodeCommonChildren", "r_areaTangents", "r_exposure", "r_softParticles",
	"r_useSSAO", "r_gtaoQuality", "r_forceSoundOpAmplitude",
	// ---- WP-J34 ( Wave 1B ): whether a map loads its lights as emitters ( maps/<map>_relight.map ) so which lights a bake sees at all ( d3xp/gamesys/SysCvar.cpp ) ----
	"g_relight",
	// ---- WP-EMISSIVE-LIGHTS ( SFX-D13, F1 P0-1 ): Tier-1 emissive proxy light clustering settings (appended to bakeSettingsCVars2 only) ----
	"r_emissiveLights", "r_emissiveLightMinArea", "r_emissiveLightMaxClusterSpan", "r_emissiveLightCone", "r_emissiveLightMaxDist"
};
// ---- END TRACK J ----

// switches: the command's own switches as parsed, or NULL ( integration with WP-J33: bakeLightGrids names its ray switches )
void R_BakePrintSettings( const char* bakeName, const renderView_t& view, const char* switches )
{
	idStr line;
	line.Format( "%s: bake settings:", bakeName );
	for( int i = 0; i < sizeof( bakeSettingsCVars ) / sizeof( bakeSettingsCVars[0] ); i++ )
	{
		const idCVar* cvar = cvarSystem->Find( bakeSettingsCVars[i] );
		line += va( " %s %s", bakeSettingsCVars[i], ( cvar != NULL ) ? cvar->GetString() : "?" );
	}
	if( switches != NULL && switches[0] != '\0' )
	{
		line += va( "; switches: %s", switches );
	}
	line += va( "; view: viewID %d cramZNear %d flipProjection %d time %d %d globalMaterial %s viewEyeBuffer %d stereoScreenSeparation %g",
				view.viewID, view.cramZNear ? 1 : 0, view.flipProjection ? 1 : 0, view.time[0], view.time[1],
				( view.globalMaterial != NULL ) ? view.globalMaterial->GetName() : "none", view.viewEyeBuffer, view.stereoScreenSeparation );
	// ---- TRACK J ( bake prep, ruling 11: the frozen moment, pinned ): the moment the bake captures ( R_BakeMoment: the view's
	// game times, a CRC of the light defs as drawn and one of the entity defs ), then, apart, how many extra runs of the command
	// buffer came during waits ( OS events; com_waitPerFrame 1 lets them take no frame off a wait ) ----
	extern idStr R_BakeMoment( const renderView_t& view );
	extern int cmdWaitExtraRuns;
	line += va( "; moment: %s; wait: extra command-buffer runs %d", R_BakeMoment( view ).c_str(), cmdWaitExtraRuns );
	// ---- END TRACK J ----
	common->Printf( "%s\n", line.c_str() );
	// ---- TRACK J ( bake prep, Neon's review e ): the second line; a value that is empty or holds a space is quoted ----
	idStr more;
	more.Format( "%s: bake settings 2:", bakeName );
	for( int i = 0; i < sizeof( bakeSettingsCVars2 ) / sizeof( bakeSettingsCVars2[0] ); i++ )
	{
		const idCVar* cvar = cvarSystem->Find( bakeSettingsCVars2[i] );
		const char* value = ( cvar != NULL ) ? cvar->GetString() : "?";
		const bool quote = ( value[0] == '\0' ) || ( strchr( value, ' ' ) != NULL );
		more += va( quote ? " %s \"%s\"" : " %s %s", bakeSettingsCVars2[i], value );
	}
	common->Printf( "%s\n", more.c_str() );
	// ---- END TRACK J ----
}

// the names of the shading set's cvars that are not at their defaults ( the ruled defaults: the backend's atRuledDefaults );
// empty when all are
static idStr R_BakeShadingOffDefaults()
{
	idStr off;
	for( int i = 0; i < bakeShadingCVarCount; i++ )
	{
		const idCVar* cvar = cvarSystem->Find( bakeSettingsCVars[i] );
		if( cvar != NULL && atof( cvar->GetString() ) != atof( cvar->GetDefaultString() ) )
		{
			off += va( " %s %s ( default %s )", bakeSettingsCVars[i], cvar->GetString(), cvar->GetDefaultString() );
		}
	}
	return off;
}
// ---- END review J34-r2 ----

// review J34-r1: a switch's number, digits only and at least one
static bool R_EnvprobeSwitchDigits( const idStr& s )
{
	if( s.Length() == 0 || s.Length() > 6 )
	{
		return false;
	}
	for( int i = 0; i < s.Length(); i++ )
	{
		if( s[i] < '0' || s[i] > '9' )
		{
			return false;
		}
	}
	return true;
}
// ---- END TRACK J ----

// The farthest probe distance: what the decode reports for a pixel with no geometry ( the depth
// clear ) and for anything farther, and the G channel's scale. The R channel, the linear distance
// the IBL shaders read, is R11F, which saturates at 65024 ( f32_to_uf11 ), so nothing farther can be
// stored anyway. Nothing reads the G channel ( ( distance / PROBE_DEPTH_FAR )^2 ) at runtime.
static const float PROBE_DEPTH_FAR = 65024.0f;

//puncho - camera-relative WP-CRV: not static, so dumpProbeDepth (RenderVerify.cpp) prints the bake's own decode
// zNear is the near plane R_SetupProjectionMatrix gave the capture ( r_znear, a quarter of it with cramZNear )
float LinearizeProbeDepth(float hwDepth, float zNear, int face, int pixel, int size)
{
	// the exact inverse of the capture's infinite-far projection; the threshold also catches the
	// depth clear, which the half-float read-back cannot tell from the farthest geometry
#if ID_REVERSED_Z
	// reversed: ndc z = zNear / distance, cleared to 0
	const float zEye = ( hwDepth * PROBE_DEPTH_FAR > zNear ) ? ( zNear / hwDepth ) : PROBE_DEPTH_FAR;
#else
	// forward with the -0.999 crunch: ndc z = 0.999 - zNear / distance, cleared to 1
	const float farDepth = 0.999f - hwDepth;
	const float zEye = ( farDepth * PROBE_DEPTH_FAR > zNear ) ? ( zNear / farDepth ) : PROBE_DEPTH_FAR;
#endif

	int    x = pixel % size, y = pixel / size;
	idVec3 dir = MapXYSToDirection(x, y, face, size, size);
	float  cosTheta = dir * tr.cubeAxis[face][0];	// [0] = face forward
	if (cosTheta < 1e-4f)
	{
		cosTheta = 1e-4f;
	}
	return zEye / cosTheta;		// world units from the probe center
}

//puncho - bake case (R0): an .exr bake is read back through R_LoadImage, which lower-cases the whole path, and a
// case-sensitive filesystem folds only the file name ( OpenOSFile ), never a directory: the bake is written, listed and
// deleted under the lower-cased name or a mixed-case map never finds it. A .bimage bake keeps its image's own name,
// which idBinaryImage looks up unfolded
void R_BakeImageName( idStr& name )
{
	name.ToLower();
}

//puncho - concurrency TB1: halfToFloat and ggxH are the bake's tables ( bakeContext_t ), NULL for today's code
//puncho - concurrency TB2: jobList is the list the job is added to when useThreads; NULL leaves that to the caller
// ( the bake's streaming adds a batch's jobs at its Submit, so a list never holds jobs it has not submitted, RA2-01 )
void R_MakeAmbientMap( const char* baseName, byte* buffers[6], const char* suffix, int outSize, bool specular, bool useThreads, int probeIndex, const float* halfToFloat, const idVec3* ggxH, idParallelJobList* jobList )
{
	idStr		fullname;
	renderView_t	ref;
	viewDef_t	primary;
	//byte*		buffers[6];
	//int			width = 0, height = 0;

	// set up the job
	calcEnvprobeParms_t* jobParms = new calcEnvprobeParms_t;

	for( int i = 0; i < 6; i++ )
	{
		jobParms->radiance[ i ] = buffers[ i ];
	}

	jobParms->freeRadiance = specular ? 1 : 0;
	// ---- TRACK J ( WP-J34 ): today's ownership; the bake changes it for two drawings and the GPU blur ----
	jobParms->ownsFaces = specular ? 1 : 0;
	jobParms->gpuBlurred = 0;
	jobParms->gpuLevels = NULL;
	jobParms->gpuSums = NULL;
	jobParms->cpuSums = NULL;
	jobParms->time = 0;		// review J34-r1: set by the job that runs; a GPU-blurred cube's by the bake
	// ---- END TRACK J ----

	jobParms->samples = ENVPROBE_RADIANCE_SAMPLES;
	jobParms->probeIndex = probeIndex;
	jobParms->halfToFloat = halfToFloat;
	jobParms->ggxH = specular ? ggxH : NULL;
	jobParms->filename.Format( "env/%s%s.exr", baseName, suffix );

	jobParms->printProgress = !useThreads;
	jobParms->printWidth = renderSystem->GetWidth();
	jobParms->printHeight = renderSystem->GetHeight();

	jobParms->outWidth = int(outSize * 1.5f);		
	jobParms->outHeight = outSize;					

	if (specular)	// radiance -> GGX cube
	{
		jobParms->outBuffer = NULL;												// unused; the cube writes outFaces
		const int numMips = idMath::BitsForInteger(outSize);					// 512 -> 10, 256 -> 9
		for (int mip = 0, m = outSize; mip < numMips; mip++, m = Max(1, m >> 1))
		{
			for (int side = 0; side < 6; side++)
			{
				jobParms->outFaces[side][mip] =
					(halfFloat_t*)R_StaticAlloc(m * m * 3 * sizeof(halfFloat_t), TAG_IMAGE);
			}
		}
	}
	else			// irradiance -> packed octahedron (unchanged)
	{
		jobParms->outBuffer =
			(halfFloat_t*)R_StaticAlloc(idMath::Ceil(outSize * outSize * 3 * sizeof(halfFloat_t) * 1.5f), TAG_IMAGE);
	}

	tr.envprobeJobs.Append( jobParms );

	if( useThreads && jobList != NULL )	//puncho - concurrency TB2
	{
		if( specular )
		{
			jobList->AddJob( ( jobRun_t )CalculateRadianceJob, jobParms );
		}
		else
		{
			jobList->AddJob( ( jobRun_t )CalculateIrradianceJob, jobParms );
		}
	}
	else if( !useThreads )	//puncho - concurrency TB2
	{
		if( specular )
		{
			CalculateRadianceJob( jobParms );
		}
		else
		{
			CalculateIrradianceJob( jobParms );
		}
	}
}

/*
==================
R_EnvprobeStreamSubmit, R_EnvprobeStreamRetire

//puncho - concurrency TB2: streaming. Every ENVPROBE_STREAM_BATCH probes the irradiance and specular jobs captured
since the last batch are added to the current list and submitted, and the capture goes on, after the other list's
batch is waited for and its six faces freed. Jobs are added only at the submit ( RA2-01 ). Both jobs of a probe read the same six faces and sit in the
same batch, so the faces are freed only after both have run. Everything else ( outBuffer, outFaces, the parms ) stays
in tr.envprobeJobs for today's finalisation after the capture, which is unchanged; it frees radiance only where it is
still set.
==================
*/
static const int ENVPROBE_STREAM_BATCH = 8;		// probes a batch, two jobs each

struct envprobeStream_t
{
	idParallelJobList*		lists[2];
	int						first[2];		// the batch each list runs: [first, last) of tr.envprobeJobs; first -1: none
	int						last[2];
	int						current;		// the list the capture adds jobs to
	int						batchFirst;	// the first job of tr.envprobeJobs not yet submitted
};

static void R_EnvprobeStreamRetire( envprobeStream_t& stream, int list )
{
	if( stream.first[list] < 0 )
	{
		return;
	}

	stream.lists[list]->Wait();

	// the specular job owns the faces ( freeRadiance ); its irradiance twin holds the same pointers
	for( int j = stream.first[list]; j < stream.last[list]; j++ )
	{
		calcEnvprobeParms_t* job = tr.envprobeJobs[j];
		// ---- review J34-r1 ( Carbon 5 ): compareBlur compares and frees a batch's 15 MB a probe as the batch retires,
		// instead of holding every probe's until the files are written ( 7.8 GB on a 531-probe map ) ----
		if( job->gpuLevels != NULL )
		{
			R_EnvprobeCompareBlur( job, job->ggxH, job->halfToFloat );
			R_EnvprobeFreeCompare( job );
		}
		if( job->ownsFaces > 0 )	// TRACK J ( WP-J34 ): who frees the faces, apart from the job's kind
		{
			for( int i = 0; i < 6; i++ )
			{
				if( job->radiance[i] )
				{
					Mem_Free( job->radiance[i] );
				}
			}
		}
	}
	for( int j = stream.first[list]; j < stream.last[list]; j++ )
	{
		for( int i = 0; i < 6; i++ )
		{
			tr.envprobeJobs[j]->radiance[i] = NULL;
		}
	}

	stream.first[list] = -1;
}

// submits the jobs added since the last batch, then retires the other list's batch before the capture adds to it
static void R_EnvprobeStreamSubmit( envprobeStream_t& stream, int numThreads )
{
	const int last = tr.envprobeJobs.Num();
	if( last == stream.batchFirst )
	{
		return;
	}

	idParallelJobList* jobList = stream.lists[stream.current];
	for( int j = stream.batchFirst; j < last; j++ )
	{
		calcEnvprobeParms_t* job = tr.envprobeJobs[j];
		// ---- TRACK J ( WP-J34 ): the GPU blur made this cube; no CPU job runs for it ----
		if( job->gpuBlurred )
		{
			continue;
		}
		// ---- END TRACK J ----
		jobList->AddJob( ( job->freeRadiance > 0 ) ? ( jobRun_t )CalculateRadianceJob : ( jobRun_t )CalculateIrradianceJob, job );
	}
	jobList->Submit( NULL, numThreads );

	stream.first[stream.current] = stream.batchFirst;
	stream.last[stream.current] = last;
	stream.batchFirst = last;

	stream.current ^= 1;
	R_EnvprobeStreamRetire( stream, stream.current );
}

/*
==================
R_FreeEnvprobeJobs

//puncho - concurrency RA2-01: R_BakeEnd's release of every environment job a bake left in tr.envprobeJobs, after the
job lists are quiet. A specular job ( freeRadiance ) owns the probe's six faces, which its irradiance twin shares, and its
cube mips; an irradiance job owns its outBuffer. Entries the finalisation already deleted are NULL. Empty after a bake
that ended normally.
==================
*/
void R_FreeEnvprobeJobs()
{
	for( int j = 0; j < tr.envprobeJobs.Num(); j++ )
	{
		calcEnvprobeParms_t* job = tr.envprobeJobs[j];
		if( job == NULL )
		{
			continue;
		}

		// ---- TRACK J ( WP-J34 ): the faces by who owns them, compareBlur's buffers ----
		if( job->ownsFaces > 0 )
		{
			for( int i = 0; i < 6; i++ )
			{
				if( job->radiance[i] )
				{
					Mem_Free( job->radiance[i] );
				}
			}
		}
		R_EnvprobeFreeCompare( job );
		// ---- END TRACK J ----

		if( job->freeRadiance > 0 )
		{
			const int numMips = idMath::BitsForInteger( job->outHeight );
			for( int side = 0; side < 6; side++ )
			{
				for( int mip = 0; mip < numMips; mip++ )
				{
					if( job->outFaces[side][mip] )
					{
						R_StaticFree( job->outFaces[side][mip] );
					}
				}
			}
		}
		else if( job->outBuffer != NULL )
		{
			Mem_Free( job->outBuffer );
		}

		delete job;
	}

	tr.envprobeJobs.Clear();
}

CONSOLE_COMMAND_SHIP( bakeEnvironmentProbes, "Bake environment probes", NULL )
{
	idStr			fullname;
	idStr			baseName;
	renderView_t	ref;
	int				captureSize;

	if( !tr.primaryWorld )
	{
		common->Printf( "No primary world loaded.\n" );
		return;
	}

	int sysWidth = renderSystem->GetWidth();
	int sysHeight = renderSystem->GetHeight();

	bool useThreads = true;
	int numThreads = JOBLIST_PARALLELISM_MAX_CORES;

	//puncho - concurrency TB1: each switch runs today's code in place of one of the bake's tables
	bool exactHalf = false;
	bool exactGgx = false;
	bool noPreviewBlit = false;		// TB3a, opt-in: do not show each capture on the screen
	bool exactStream = false;		// TB2: capture every probe, then run the jobs, as today

	// ---- TRACK J ( WP-J34 ): each switch runs today's code in place of one of the package's parts, or compares them ----
	bool cpuBlur = false;			// the blur on the CPU ( CalculateRadianceJob ), today's
	bool compareBlur = false;		// both blurs on the same faces; the CPU's result is written ( gates 2 and 3 )
	bool serialEncode = false;		// today's compression loop, one probe after another
	bool compareEncode = false;		// both compressions; today's is written ( gate 4 )
	bool noBounce = false;			// one drawing a face with no ambient pass, today's probes
	int dumpFaces = -1;				// dumpFaces<probe>: that probe's faces of each drawing as EXR under fs_savepath
	int testAbort = 0;				// testAbort<k>: a test: an error mid-way ( 1 the second probe's capture, 2 the files )
	// ---- END TRACK J ----

	bool helpRequested = false;
	idStr option;

	for( int i = 1; i < args.Argc(); i++ )
	{
		option = args.Argv( i );
		option.StripLeading( '-' );

		if( option.IcmpPrefix( "mt" ) == 0 )
		{
			option.StripLeading( "mt" );
			int threads = atoi( option );
			if( threads > 0 )
			{
				int maxCores = parallelJobManager->GetLogicalCpuCores();
				numThreads = idMath::ClampInt( 1, maxCores, threads );
			}
		}
		else if( option.Icmp( "exactHalf" ) == 0 )
		{
			exactHalf = true;
		}
		else if( option.Icmp( "exactGgx" ) == 0 )
		{
			exactGgx = true;
		}
		else if( option.Icmp( "noPreviewBlit" ) == 0 )
		{
			noPreviewBlit = true;
		}
		else if( option.Icmp( "exactStream" ) == 0 )
		{
			exactStream = true;
		}
		// ---- TRACK J ( WP-J34 ) ----
		else if( option.Icmp( "cpuBlur" ) == 0 )
		{
			cpuBlur = true;
		}
		else if( option.Icmp( "compareBlur" ) == 0 )
		{
			compareBlur = true;
		}
		else if( option.Icmp( "serialEncode" ) == 0 )
		{
			serialEncode = true;
		}
		else if( option.Icmp( "compareEncode" ) == 0 )
		{
			compareEncode = true;
		}
		else if( option.Icmp( "noBounce" ) == 0 )
		{
			noBounce = true;
		}
		else if( option.IcmpPrefix( "dumpFaces" ) == 0 )
		{
			// review J34-r1: a switch without its number is refused aloud, not read as 0 ( a mistyped testAbort made its gate
			// pass by baking to the end )
			option = option.Right( option.Length() - 9 );	// "dumpFaces" in any case ( Neon 10 )
			if( R_EnvprobeSwitchDigits( option ) )
			{
				dumpFaces = atoi( option );
			}
			else
			{
				common->Warning( "bakeEnvironmentProbes: 'dumpFaces%s' is not dumpFaces<probe>; the switch is ignored", option.c_str() );
			}
		}
		else if( option.IcmpPrefix( "testAbort" ) == 0 )
		{
			option = option.Right( option.Length() - 9 );	// "testAbort" in any case ( Neon 10 )
			if( R_EnvprobeSwitchDigits( option ) && ( atoi( option ) == 1 || atoi( option ) == 2 ) )
			{
				testAbort = atoi( option );
			}
			else
			{
				common->Printf( "bakeEnvironmentProbes: 'testAbort%s' is not testAbort1 or testAbort2: refused, nothing baked\n", option.c_str() );
				return;
			}
		}
		// ---- END TRACK J ----
		else if( option.Icmp( "h" ) == 0 || option.Icmp( "help" ) == 0 )
		{
			helpRequested = true;
			break;
		}
	}

	if( helpRequested )
	{
		idLib::Printf( "USAGE: bakeEnvironmentProbes [<switches>...]\n\n" );
		idLib::Printf( "<Switches>\n" );
		idLib::Printf( " mt[num] : number of threads used for baking (default max logical cores)\n" );
		idLib::Printf( " exactHalf : convert half floats with F16toF32 instead of the bake's table\n" );
		idLib::Printf( " exactGgx : compute each GGX sample direction with today's call instead of the bake's table\n" );
		idLib::Printf( " noPreviewBlit : do not show each captured face on the screen ( refused on Vulkan )\n" );
		idLib::Printf( " ( the readback stays one wait a face here; fastReadback is a bakeLightGrids switch )\n" );
		idLib::Printf( " exactStream : capture every probe before running the jobs instead of batches of %i probes\n", ENVPROBE_STREAM_BATCH );
		// ---- TRACK J ( WP-J34 ) ----
		idLib::Printf( " cpuBlur : blur the reflection levels on the CPU, as before, instead of on the GPU\n" );
		idLib::Printf( " compareBlur : blur on both and compare them level by level ( the CPU's levels are written ); the GPU twice\n" );
		idLib::Printf( " serialEncode : compress the reflection cubes one after another on this thread, as before\n" );
		idLib::Printf( " compareEncode : compress both ways and compare the bytes ( the serial files are written )\n" );
		idLib::Printf( " noBounce : draw each face once with no ambient light, as before ( no bounce light in the probes )\n" );
		idLib::Printf( " dumpFaces<n> : write probe n's captured faces of each drawing as EXR under the save path ( j34faces/ )\n" );
		idLib::Printf( " testAbort<k> : a test of the clean-up: an error at the second probe ( 1 ) or while the files are written ( 2 )\n" );
		// ---- END TRACK J ----
		return;
	}

	// ---- TRACK J ( WP-J34 ): switches that cannot do what they ask are said so ( review 8 ) ----
	if( compareBlur && ( cpuBlur || exactGgx ) )
	{
		common->Printf( "bakeEnvironmentProbes: compareBlur needs the GPU blur; with cpuBlur or exactGgx nothing is compared\n" );
	}
	if( compareEncode && serialEncode )
	{
		common->Printf( "bakeEnvironmentProbes: compareEncode needs the encode jobs; with serialEncode every cube counts as differing\n" );
	}
	// ---- END TRACK J ----

	// ---- TRACK J ( WP-J34 ) ----
	// review J34-r1 had a refusal here away from r_lightScale 3; since the integration with WP-J33 ( 2026-12-03 ) a bounce
	// capture's direct light is fixed at 3 by R_LightScaleForView, as PB-3 fixes its ambient at 1.5 = 3 x 0.5: both kinds
	// of capture light at 3 whatever the player's setting
	// ---- END TRACK J ----

	baseName = tr.primaryWorld->mapName;
	baseName.StripFileExtension();

	captureSize = ENVPROBE_CAPTURE_SIZE;

	if( !tr.primaryView )
	{
		common->Printf( "No primary view.\n" );
		return;
	}

	//puncho start - concurrency TB0/TB1: no return below this; R_BakeEnd at the end restores every switch the bake
	// changes and frees the tables. stageTime is the end of the last timed stage ( R_BakeStage )
	//puncho - concurrency RA2-03: a capture that is not shown can present a Vulkan swapchain image that never reached the
	// present layout, so the switch is refused there
	if( noPreviewBlit && deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		common->Printf( "noPreviewBlit is refused on Vulkan; the preview blits run\n" );
		noPreviewBlit = false;
	}

	// ---- review J34-r2 ( stage 2, 1 ): the bake's inputs on record; a bounce bake only at the ruled shading defaults ( the
	// ambient pass of its captures reads the shading set: the probes would hold one player's look options ) ----
	// TRACK J ( bake prep, Neon's review e ): the probe bake names its switches too ( a noBounce bake printed the same line )
	idStr probeSwitches;
	probeSwitches.Format( "threads %i %i exactHalf %i exactGgx %i exactStream %i noPreviewBlit %i cpuBlur %i compareBlur %i serialEncode %i compareEncode %i noBounce %i dumpFaces %i testAbort %i",
						  useThreads ? 1 : 0, numThreads, exactHalf ? 1 : 0, exactGgx ? 1 : 0, exactStream ? 1 : 0, noPreviewBlit ? 1 : 0, cpuBlur ? 1 : 0,
						  compareBlur ? 1 : 0, serialEncode ? 1 : 0, compareEncode ? 1 : 0, noBounce ? 1 : 0, dumpFaces, testAbort );
	R_BakePrintSettings( "bakeEnvironmentProbes", tr.primaryView->renderView, probeSwitches.c_str() );
	if( !noBounce )
	{
		const idStr off = R_BakeShadingOffDefaults();
		if( off.Length() > 0 )
		{
			common->Printf( "bakeEnvironmentProbes: refused: bounce light needs the ruled shading defaults; off:%s ( reset them, or bake with noBounce )\n", off.c_str() );
			return;
		}
	}
	// ---- END review J34-r2 ----
	bakeContext_t* bake = R_BakeBegin( exactHalf );
	if( !exactGgx )
	{
		//puncho - concurrency RB3-01: recorded in the context before it is filled; a failed allocation is the engine's
		// recoverable error, after which R_BakeEndAfterError gives back what the bake already holds
		const int ggxMips = idMath::BitsForInteger( RADIANCE_OCTAHEDRON_SIZE );
		bake->ggxH = ( idVec3* )Mem_Alloc( ( ggxMips - 1 ) * ENVPROBE_RADIANCE_SAMPLES * sizeof( idVec3 ), TAG_RENDER );
		if( bake->ggxH == NULL )
		{
			common->Error( "bakeEnvironmentProbes: out of memory for the GGX table" );
		}
		R_BuildGGXSampleTable( bake->ggxH, ggxMips, ENVPROBE_RADIANCE_SAMPLES );
	}
	uint64 stageTime = bake->startMicroSec;
	int queuedJobs = 0;		// D18: jobs on tr.envprobeJobList since its last Submit

	// TB2: batches on two alternating lists while the capture continues; needs the job lists ( useThreads )
	const bool streamJobs = !exactStream && useThreads;
	envprobeStream_t epStream;
	epStream.lists[0] = tr.envprobeJobList;
	epStream.lists[1] = tr.envprobeJobList2;
	epStream.first[0] = epStream.first[1] = -1;
	epStream.last[0] = epStream.last[1] = 0;
	epStream.current = 0;
	epStream.batchFirst = tr.envprobeJobs.Num();
	//puncho end

	const viewDef_t primary = *tr.primaryView;

	//--------------------------------------------
	// CONVOLVE CUBEMAPS
	//--------------------------------------------

	// make sure the game / draw thread has completed
	commonLocal.WaitGameThread();

	// turn vsync off for faster capturing of the probes
	r_swapInterval.SetInteger( 0 );	//puncho - concurrency RA2-04: R_BakeBegin saved it, R_BakeEnd restores it

	// turn off clear in between views so we keep the progress bar visible
	r_clear.SetInteger( 0 );	//puncho - concurrency RA2-04: R_BakeBegin saved it, R_BakeEnd restores it

	// disable scissor, so we don't need to adjust all those rects
	r_useScissor.SetBool( false );

	// RB: this really sucks but prevents a crash I couldn't track down
	extern idCVar r_useParallelAddModels;
	extern idCVar r_useParallelAddShadows;
	extern idCVar r_useParallelAddLights;

	r_useParallelAddModels.SetBool( false );
	r_useParallelAddShadows.SetBool( false );
	r_useParallelAddLights.SetBool( false );

	stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );	//puncho - concurrency TB0

	// discard anything currently on the list (this triggers SwapBuffers)
	tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

	stageTime = R_BakeStage( bake, BAKE_STAGE_CLOSEOUT, stageTime );	//puncho - concurrency TB0

	tr.takingEnvprobe = true;

	int totalProcessedProbes = 0;
	int	totalStart = Sys_Milliseconds();

	for( int i = 0; i < tr.primaryWorld->envprobeDefs.Num(); i++ )
	{
		RenderEnvprobeLocal* def = tr.primaryWorld->envprobeDefs[i];
		if( def == NULL )
		{
			continue;
		}

		totalProcessedProbes++;
	}

	idLib::Printf( "Deleting old probes...\n" );

	fullname.Format( "env/%s", baseName.c_str() );
	R_BakeImageName( fullname );

	idFileList* files = fileSystem->ListFilesTree( fullname, "envprobe*.exr", true );
	for( int i = 0; i < files->GetNumFiles(); i++ )
	{
		idLib::Printf( "deleting old envprobe data '%s'\n", files->GetFile( i ) );
		fileSystem->RemoveFile( files->GetFile( i ) );
	}
	fileSystem->FreeFileList( files );

	idLib::Printf( "Shooting %i environment probes...\n", totalProcessedProbes );

	// ---- TRACK J ( WP-J34 ): PB-6, the grid first: with bounce every area without a grid is named ----
	if( !noBounce )
	{
		R_EnvprobePrintAreasWithoutGrid( tr.primaryWorld );
	}
	common->Printf( "bakeEnvironmentProbes: blur %s, compression %s, %s\n", cpuBlur ? "CPU" : ( compareBlur ? "GPU and CPU compared" : "GPU" ),
					serialEncode ? "serial" : ( compareEncode ? "jobs and serial compared" : "jobs" ), noBounce ? "no bounce ( one drawing )" : "bounce ( two drawings )" );
	// ---- END TRACK J ----

	stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );	//puncho - concurrency TB0

	CommandlineProgressBar progressBar( totalProcessedProbes, sysWidth, sysHeight );
	progressBar.Start();

	stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );	//puncho - concurrency TB0

	int	start = Sys_Milliseconds();

	for( int i = 0; i < tr.primaryWorld->envprobeDefs.Num(); i++ )
	{
		RenderEnvprobeLocal* def = tr.primaryWorld->envprobeDefs[i];
		if( def == NULL )
		{
			continue;
		}

		byte* buffers[6];
		byte* depthBuffers[6];
		byte* harmonicsBuffers[6] = { NULL, NULL, NULL, NULL, NULL, NULL };	// TRACK J ( WP-J34 ): the second drawing's faces

		// the near plane of every face: the faces copy primary.renderView, cramZNear included
		const float captureZNear = ( primary.renderView.cramZNear ) ? ( r_znear.GetFloat() * 0.25f ) : r_znear.GetFloat();

		int areaNum = tr.primaryWorld->PointInArea( def->parms.origin );
		idVec3 point = def->parms.origin;
		point.SnapInt();

		// ---- TRACK J ( WP-J34 ): with bounce each face is drawn twice, for the reflection ( faces 0..5 ) and then for the
		// harmonics ( 6..11 ); noBounce draws once with no ambient light, as before ----
		const int numDrawings = noBounce ? 1 : 2;
		bakeStageStats_t statsBefore = bake->stats;
		for( int jj = 0; jj < 6 * numDrawings; jj++ )
		{
			const int j = jj % 6;
			const int drawing = jj / 6;
			if( jj == 6 )
			{
				statsBefore = bake->stats;
			}
			ref = primary.renderView;

			ref.rdflags = noBounce ? ( RDF_NOAMBIENT | RDF_IRRADIANCE ) : ( RDF_IRRADIANCE | RDF_PROBECAPTURE | ( ( drawing == 1 ) ? RDF_PROBEHARMONICS : 0 ) );
			// ---- END TRACK J ----

			//puncho - concurrency TB3a: the capture is not shown; the backend skips its preview blits
			if( noPreviewBlit )
			{
				ref.rdflags |= RDF_BAKE_NODISPLAY;
			}
			ref.fov_x = ref.fov_y = 90;

			ref.vieworg = def->parms.origin;
			ref.viewaxis = tr.cubeAxis[j];

			// discard anything currently on the list
			//tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

			// build commands to render the scene
			tr.primaryWorld->RenderScene( &ref );

			stageTime = R_BakeStage( bake, BAKE_STAGE_FRONTEND, stageTime );	//puncho - concurrency TB0

			// finish off these commands
			const emptyCommand_t* cmd = tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

			stageTime = R_BakeStage( bake, BAKE_STAGE_CLOSEOUT, stageTime );	//puncho - concurrency TB0

			// issue the commands to the GPU
			tr.RenderCommandBuffers( cmd );

			stageTime = R_BakeStage( bake, BAKE_STAGE_BACKEND, stageTime );	//puncho - concurrency TB0

			// discard anything currently on the list (this triggers SwapBuffers)
			tr.SwapCommandBuffers( NULL, NULL, NULL, NULL, NULL, NULL );

			stageTime = R_BakeStage( bake, BAKE_STAGE_CLOSEOUT, stageTime );	//puncho - concurrency TB0

			byte* floatRGB16F = NULL;
			byte* depthPacked = NULL;

			bool  depthOK = R_ReadProbeColorAndDepthRGB16FInBake(deviceManager->GetDevice(), &backEnd.GetCommonPasses(),
				globalImages->envprobeHDRImage->GetTextureHandle(),
				globalImages->envprobeDepthImage->GetTextureHandle(),
				&floatRGB16F, &depthPacked, captureSize, captureSize, bake);

			stageTime = Sys_Microseconds();	//puncho - concurrency TB0: the readback timed its own wait and convert

#if 0
			idStr testName;
			testName.Format( "env/test/%s/area%i_envprobe_%i_%i_%i_side_%i.exr", baseName.c_str(), areaNum, int( point.x ), int( point.y ), int( point.z ), j );
			R_WriteEXR( testName, floatRGB16F, 3, captureSize, captureSize, "fs_basepath" );

			if( !validCapture )
			{
				common->Printf( "failed to capture side %s\n", testName.c_str() );
			}
#endif
			// ---- TRACK J ( WP-J34 ) ----
			if( drawing == 1 )
			{
				// the harmonics' drawing: its faces only; the depth cube is the reflection's drawing's. Held before the
				// dump, so an error in the dump's write frees them
				harmonicsBuffers[j] = floatRGB16F;
				epHarmonicsFaces[j] = floatRGB16F;
				if( floatRGB16F == NULL )
				{
					// review J34-r2 ( stage 2, 9 ): a failed readback is the bake's error, not a NULL face in the irradiance job
					common->Error( "bakeEnvironmentProbes: the harmonics' drawing of probe %d side %d could not be read back", i, j );
				}
				if( depthPacked != NULL )
				{
					R_StaticFree( depthPacked );
				}
				if( i == dumpFaces && floatRGB16F != NULL )
				{
					R_EnvprobeDumpFace( baseName, i, drawing, j, floatRGB16F );
				}
				stageTime = R_BakeStage( bake, BAKE_STAGE_READBACK_CONVERT, stageTime );	// review J34-r1: the dump inside a stage, moved below
				if( j == 5 )
				{
					// the second drawing's time in one stage of its own
					for( int s = 0; s < BAKE_STAGE_COUNT; s++ )
					{
						if( s != BAKE_STAGE_SECOND_DRAWING )
						{
							const uint64 spent = bake->stats.us[s] - statsBefore.us[s];
							bake->stats.us[s] -= spent;
							bake->stats.us[BAKE_STAGE_SECOND_DRAWING] += spent;
						}
					}
				}
				continue;
			}
			// ---- END TRACK J ----
			buffers[ j ] = floatRGB16F;
			bake->probeFaces[j] = floatRGB16F;	//puncho - concurrency RA2-01: the bake owns it until the probe's jobs do
			if( floatRGB16F == NULL && !noBounce )
			{
				// review J34-r2 ( stage 2, 9 ): with bounce a failed readback is the bake's error; noBounce keeps the old path
				common->Error( "bakeEnvironmentProbes: probe %d side %d could not be read back", i, j );
			}

			float* dist = (float*)R_StaticAlloc(captureSize * captureSize * sizeof(float));

			if (!depthOK || depthPacked == NULL)
			{
				common->Warning("depth read-back FAILED, probe %i side %i", i, j);
				for (int p = 0; p < captureSize * captureSize; p++) { dist[p] = 0.0f; }
				if (depthPacked != NULL)
				{
					R_StaticFree(depthPacked);	//puncho - concurrency RB3-05: a rejected readback still allocated it
				}
			}
			else
			{
				const halfFloat_t* dsrc = (const halfFloat_t*)depthPacked;
				for (int p = 0; p < captureSize * captureSize; p++)
				{
					dist[p] = LinearizeProbeDepth(F16toF32(dsrc[p * 3 + 0]), captureZNear, j, p, captureSize);
				}
#if 0 // TEMP: validate depth read-back — delete once confirmed
				if (i == 0)	// first probe only -> 6 files, not hundreds
				{
					idStr dbgName;
					dbgName.Format("env/test/depth_raw_side_%i.exr", j);
					R_WriteEXR(dbgName, depthPacked, 3, captureSize, captureSize, "fs_basepath");

					halfFloat_t* dbg = (halfFloat_t*)R_StaticAlloc(captureSize * captureSize * 3 * sizeof(halfFloat_t));
					for (int p = 0; p < captureSize * captureSize; p++)
					{
						halfFloat_t h = F32toF16(dist[p]);
						dbg[p * 3 + 0] = h;
						dbg[p * 3 + 1] = h;
						dbg[p * 3 + 2] = h;	// grey
					}
					dbgName.Format("env/test/depth_lin_side_%i.exr", j);
					R_WriteEXR(dbgName, (byte*)dbg, 3, captureSize, captureSize, "fs_basepath");
					R_StaticFree(dbg);
				}
#endif
				R_StaticFree(depthPacked);
			}
			depthBuffers[j] = (byte*)dist;
			bake->probeDepth[j] = (byte*)dist;	//puncho - concurrency RA2-01
			// ---- TRACK J ( WP-J34 ): the reflection's drawing, once its face and depth are held by the bake ----
			if( i == dumpFaces && floatRGB16F != NULL )
			{
				R_EnvprobeDumpFace( baseName, i, drawing, j, floatRGB16F );
			}
			// ---- END TRACK J ----

			stageTime = R_BakeStage( bake, BAKE_STAGE_READBACK_CONVERT, stageTime );	//puncho - concurrency TB0: the depth's linearisation
		}

		tr.takingEnvprobe = false;
		progressBar.Increment( true );
		tr.takingEnvprobe = true;

		stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );	//puncho - concurrency TB0

		fullname.Format( "%s/area%i_envprobe_%i_%i_%i", baseName.c_str(), areaNum, int( point.x ), int( point.y ), int( point.z ) );
		fullname.ReplaceChar( '-', '_' );

		//puncho start - concurrency D18: the list reserves ENVPROBE_JOBLIST_MAX_JOBS jobs and each probe adds two, so
		// past that the jobs added so far are submitted and waited for first; the jobs are independent and the
		// results are read after the last wait, in the order of tr.envprobeJobs, so the output is the same
		if( useThreads && !streamJobs && queuedJobs + 2 > ENVPROBE_JOBLIST_MAX_JOBS )
		{
			tr.envprobeJobList->Submit( NULL, numThreads );
			tr.envprobeJobList->Wait();
			queuedJobs = 0;
		}
		queuedJobs += 2;
		//puncho end

		// create 2 jobs
		idParallelJobList* probeJobList = streamJobs ? NULL : tr.envprobeJobList;	//puncho - concurrency TB2: streaming adds the jobs at its submit
		// ---- TRACK J ( WP-J34 ): the harmonics from the second drawing ( with bounce ); the reflection cube from the
		// first, blurred on the GPU now ( and on the CPU under cpuBlur and compareBlur ). Who frees which faces:
		// the irradiance job its own faces, or the shared ones when no CPU blur runs; the radiance job when it runs ----
		stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );	// the D18 chunk's Submit and Wait above
		const bool gpuBlur = !cpuBlur && R_EnvprobeBlurInit( bake, compareBlur );
		stageTime = R_BakeStage( bake, BAKE_STAGE_SETUP, stageTime );		// the GPU blur's objects at the first probe
		const bool cpuRadiance = !gpuBlur || compareBlur;
		// the jobs are made without a list, their fields set, and only then added ( review 7 )
		R_MakeAmbientMap( fullname.c_str(), noBounce ? buffers : harmonicsBuffers, "_amb", IRRADIANCE_OCTAHEDRON_SIZE, false, useThreads, def->index, bake->halfToFloat, bake->ggxH, NULL );
		calcEnvprobeParms_t* irradianceJob = tr.envprobeJobs[tr.envprobeJobs.Num() - 1];
		R_MakeAmbientMap( fullname.c_str(), buffers, "_spec", RADIANCE_OCTAHEDRON_SIZE, true, useThreads, def->index, bake->halfToFloat, bake->ggxH, NULL );
		calcEnvprobeParms_t* radianceJob = tr.envprobeJobs[tr.envprobeJobs.Num() - 1];
		irradianceJob->ownsFaces = ( !noBounce || !cpuRadiance ) ? 1 : 0;
		radianceJob->ownsFaces = cpuRadiance ? 1 : 0;
		radianceJob->gpuBlurred = cpuRadiance ? 0 : 1;
		memset( epHarmonicsFaces, 0, sizeof( epHarmonicsFaces ) );
		if( cpuRadiance || noBounce )
		{
			memset( bake->probeFaces, 0, sizeof( bake->probeFaces ) );	// a job owns the reflection's faces now ( review 2 )
		}
		if( gpuBlur && compareBlur && !R_EnvprobeAllocCompare( radianceJob ) )
		{
			common->Error( "bakeEnvironmentProbes: out of memory for compareBlur" );
		}
		if( probeJobList != NULL )
		{
			probeJobList->AddJob( ( jobRun_t )CalculateIrradianceJob, irradianceJob );
			if( cpuRadiance )
			{
				probeJobList->AddJob( ( jobRun_t )CalculateRadianceJob, radianceJob );
			}
		}
		if( gpuBlur )
		{
			bool blurred;
			if( compareBlur )
			{
				// the CPU job writes cpuSums when it runs; the GPU now, twice ( gate 3 ): a repeat that could not run counts
				// as a difference
				blurred = R_EnvprobeBlurRun( bake, buffers, radianceJob, radianceJob->gpuLevels, radianceJob->gpuSums, stageTime );
				const size_t levelBytes = R_EnvprobeCompareTexels() * 3 * sizeof( halfFloat_t );
				halfFloat_t* repeat = ( halfFloat_t* )R_EnvprobeAlloc( levelBytes );
				if( blurred && repeat != NULL && R_EnvprobeBlurRun( bake, buffers, radianceJob, repeat, NULL, stageTime ) )
				{
					epCmp.repeatDiffer += ( memcmp( repeat, radianceJob->gpuLevels, levelBytes ) != 0 ) ? 1 : 0;
				}
				else
				{
					epCmp.repeatDiffer++;
					common->Warning( "compareBlur: the second GPU run of probe %d did not run; counted as a difference", i );
				}
				R_EnvprobeFree( repeat, levelBytes );
			}
			else
			{
				const int blurStart = Sys_Milliseconds();
				blurred = R_EnvprobeBlurRun( bake, buffers, radianceJob, NULL, NULL, stageTime );
				radianceJob->time = Sys_Milliseconds() - blurStart;	// review J34-r1: no CPU job sets it ( read by the "convolved in" line )
			}
			if( !blurred )
			{
				common->Error( "bakeEnvironmentProbes: the GPU blur of probe %d failed; bake again with cpuBlur", i );
			}
			if( !cpuRadiance && !noBounce )
			{
				// the reflection's faces: nobody reads them after the GPU blur ( the depth was taken from the readback )
				for( int f = 0; f < 6; f++ )
				{
					Mem_Free( buffers[f] );
					buffers[f] = NULL;
					bake->probeFaces[f] = NULL;
					radianceJob->radiance[f] = NULL;
				}
			}
		}
		memset( bake->probeFaces, 0, sizeof( bake->probeFaces ) );	//puncho - concurrency RA2-01: the two jobs in tr.envprobeJobs own the faces now
		if( testAbort == 1 && i >= 1 )
		{
			common->Error( "bakeEnvironmentProbes testAbort1: a missing file forced at probe %d", i );
		}
		// ---- END TRACK J ----

		//puncho - concurrency TB2: a full batch goes to its list, and the other list's batch is waited for and its
		// faces freed before the capture adds to it
		if( streamJobs && tr.envprobeJobs.Num() - epStream.batchFirst >= 2 * ENVPROBE_STREAM_BATCH )
		{
			R_EnvprobeStreamSubmit( epStream, numThreads );
		}

		stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );	//puncho - concurrency TB0

		// write per-probe distance cube in memory
		idStr depthName;
		// env/ like the _amb/_spec maps (R_MakeAmbientMap) and the loader in R_DeriveEnvprobeData,
		// otherwise the cube is unfindable after a reload and zip-lightdata.bat never packs it
		depthName.Format("env/%s_depth", fullname.c_str());

		const byte* depthFaces[6];
		const float invZFar = 1.0f / PROBE_DEPTH_FAR;	// G channel scale; nothing reads G at runtime
		const int   outSize = 64;					// occluder-field resolution
		const int   block = captureSize / outSize;	// 4:1 per axis at 256 -> 64
		assert(captureSize% outSize == 0);			// captureSize is ENVPROBE_CAPTURE_SIZE = 256 (Framebuffer.h:41)

		for (int j = 0; j < 6; j++)
		{
			// MIN keeps the nearest occluder so thin geometry survives distance
			uint32_t* packed = (uint32_t*)R_StaticAlloc(outSize * outSize * 4, TAG_IMAGE);
			const float* d = (const float*)depthBuffers[j];

			for (int oy = 0; oy < outSize; oy++)
			{
				for (int ox = 0; ox < outSize; ox++)
				{
					float m = 1e30f;
					for (int sy = 0; sy < block; sy++)
					{
						for (int sx = 0; sx < block; sx++)
						{
							const float s = d[(oy * block + sy) * captureSize + (ox * block + sx)];
							m = (s < m) ? s : m;
						}
					}

					float nd = m * invZFar;
					float rgb[3] = { m, nd * nd, 0.0f };
					packed[oy * outSize + ox] = float3_to_r11g11b10f(rgb);
				}
			}

			depthFaces[j] = (const byte*)packed;
			R_StaticFree(depthBuffers[j]);
			bake->probeDepth[j] = (byte*)packed;	//puncho - concurrency RA2-01
		}

		{
			idStrStatic< MAX_OSPATH > genName = depthName;
			idImage::GetGeneratedName(genName, TD_HDRI, CF_NATIVE_HDR);	
			idBinaryImage im(genName);
			textureFormat_t fmt = FMT_R11G11B10F;
			im.LoadCubeFromMemory(outSize, depthFaces, 1, fmt, false);
			im.WriteGeneratedFile(FILE_NOT_FOUND_TIMESTAMP);
		}

		stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );	//puncho - concurrency TB0

		def->depthImage = globalImages->ImageFromFile(depthName, TF_LINEAR, TR_CLAMP, TD_HDRI, CF_NATIVE_HDR);

		for (int j = 0; j < 6; j++)
		{
			R_StaticFree((void*)depthFaces[j]);
			bake->probeDepth[j] = NULL;	//puncho - concurrency RA2-01
		}
		def->depthImage = globalImages->ImageFromFile(depthName, TF_LINEAR, TR_CLAMP, TD_HDRI, CF_NATIVE_HDR);

		stageTime = R_BakeStage( bake, BAKE_STAGE_RELOAD, stageTime );	//puncho - concurrency TB0
	}

	int	end = Sys_Milliseconds();

	tr.takingEnvprobe = false;

	//puncho - concurrency D15: back to what they were before the bake, not to true
	R_BakeRestoreCaptureSwitches( bake );

	common->Printf( "captured environment probes %5.1f seconds\n\n", ( end - start ) * 0.001f );

	//puncho start - concurrency TB2: the last, partial batch, then both lists retired, the older batch first; after
	// this every job has run and every face is freed, and the finalisation below reads the outputs as before
	if( streamJobs )
	{
		idLib::Printf( "Processing the last probes on all available cores... Please wait.\n" );
		common->UpdateScreen( false );
		common->UpdateScreen( false );

		stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );

		R_EnvprobeStreamSubmit( epStream, numThreads );
		R_EnvprobeStreamRetire( epStream, epStream.current ^ 1 );
		R_EnvprobeStreamRetire( epStream, epStream.current );
	}
	//puncho end

	if( useThreads && !streamJobs )	//puncho - concurrency TB2: bakeEnvironmentProbes -exactStream, today's path
	{
		idLib::Printf( "Processing probes on all available cores... Please wait.\n" );
		common->UpdateScreen( false );
		common->UpdateScreen( false );

		stageTime = R_BakeStage( bake, BAKE_STAGE_PROGRESS, stageTime );	//puncho - concurrency TB0

		//tr.envprobeJobList->Submit();
		tr.envprobeJobList->Submit( NULL, numThreads );
		tr.envprobeJobList->Wait();
	}

	stageTime = R_BakeStage( bake, BAKE_STAGE_JOB_WAIT, stageTime );	//puncho - concurrency TB0

	const float* halfToFloat = bake->halfToFloat;	//puncho - concurrency TB1a: the finalisation's conversion

	// ---- TRACK J ( WP-J34 ): the encode jobs, one a probe, on all cores; the files are then written in today's order ----
#if defined( USE_INTRINSICS_SSE ) || defined( USE_INTRINSICS_NEON )
	const bool encodeJobs = !serialEncode;
#else
	const bool encodeJobs = false;
#endif
	int encodeNext = 0;
	int encodeSame = 0;
	int encodeDiffer = 0;
	if( encodeJobs )
	{
		for( int j = 0; j < tr.envprobeJobs.Num(); j++ )
		{
			calcEnvprobeParms_t* job = tr.envprobeJobs[j];
			if( job->outHeight != RADIANCE_OCTAHEDRON_SIZE )
			{
				continue;
			}
			envprobeEncodeJob_t* ej = ( envprobeEncodeJob_t* )R_EnvprobeAlloc( sizeof( envprobeEncodeJob_t ) );
			if( ej == NULL )
			{
				common->Error( "bakeEnvironmentProbes: out of memory for the encode jobs" );
			}
			memset( ej, 0, sizeof( *ej ) );
			ej->probe = job;
			ej->halfToFloat = halfToFloat;
			ej->hq = image_highQualityCompression.GetBool();
#if defined( USE_INTRINSICS_SSE )
			ej->mxcsr = _mm_getcsr();	// review J34-r1 ( Neon 9 )
#endif
			epEncodeJobs.Append( ej );
		}
		for( int first = 0; first < epEncodeJobs.Num(); first += ENVPROBE_JOBLIST_MAX_JOBS )
		{
			const int last = Min( first + ENVPROBE_JOBLIST_MAX_JOBS, epEncodeJobs.Num() );
			for( int k = first; k < last; k++ )
			{
				tr.envprobeJobList->AddJob( ( jobRun_t )R_EnvprobeEncodeJob, epEncodeJobs[k] );
			}
			tr.envprobeJobList->Submit( NULL, numThreads );
			tr.envprobeJobList->Wait();
		}
		stageTime = R_BakeStage( bake, BAKE_STAGE_ENCODE_JOBS, stageTime );
	}
	// ---- END TRACK J ----

	for (int j = 0; j < tr.envprobeJobs.Num(); j++)
	{
		calcEnvprobeParms_t* job = tr.envprobeJobs[j];

		if (job->outHeight == RADIANCE_OCTAHEDRON_SIZE)	// _spec (radiance) -> GGX cube .bimage
		{
			const int faceSize = job->outHeight;						// must match the bake & NUM_RADIANCE_MIPS
			const int numLevels = idMath::BitsForInteger(faceSize);		// 512 -> 10, 256 -> 9

			// ---- TRACK J ( WP-J34 ): compareBlur's comparison; the encode job's image, or today's loop below when there is
			// none ( serialEncode, a failed job ) or when compareEncode wants both ----
			if( job->gpuLevels != NULL )
			{
				R_EnvprobeCompareBlur( job, bake->ggxH, halfToFloat );
				R_EnvprobeFreeCompare( job );
			}
			envprobeEncodeJob_t* ej = ( encodeJobs && encodeNext < epEncodeJobs.Num() ) ? epEncodeJobs[encodeNext] : NULL;
			const int ejIndex = encodeNext++;
			if( ej != NULL && ej->image == NULL )
			{
				common->Warning( "bakeEnvironmentProbes: the encode job of %s failed ( %s ); it is compressed here", job->filename.c_str(), ej->error ? ej->error : "?" );
			}
			const bool useJobImage = ( ej != NULL && ej->image != NULL && !compareEncode );
			if( testAbort == 2 && ejIndex >= 1 )
			{
				common->Error( "bakeEnvironmentProbes testAbort2: a missing file forced at %s", job->filename.c_str() );
			}
			// ---- END TRACK J ----

			// (1) convert each prefiltered RGB16F face/level to packed R11G11B10F (BC6 input)
			idList<byte*> faceMips;
			faceMips.SetNum(6 * numLevels);	
			memset( faceMips.Ptr(), 0, faceMips.Num() * sizeof( byte* ) );	// TRACK J ( WP-J34 )
			if( !useJobImage )	// TRACK J ( WP-J34 )
			for (int side = 0; side < 6; side++)
			{
				int mipSize = faceSize;
				for (int level = 0; level < numLevels; level++)
				{
					const halfFloat_t* s = job->outFaces[side][level];	
					byte* packed = (byte*)R_StaticAlloc(mipSize * mipSize * 4, TAG_IMAGE);
					//puncho start - concurrency TB1a: inside a bake the half table, built from F16toF32 itself
					if (halfToFloat != NULL)
					{
						for (int p = 0; p < mipSize * mipSize; p++)
						{
							float rgb[3] = { halfToFloat[s[p * 3 + 0]], halfToFloat[s[p * 3 + 1]], halfToFloat[s[p * 3 + 2]] };
							((uint32_t*)packed)[p] = float3_to_r11g11b10f(rgb);
						}
					}
					else	// bakeEnvironmentProbes -exactHalf: today's loop
					//puncho end
					for (int p = 0; p < mipSize * mipSize; p++)
					{
						float rgb[3] = { F16toF32(s[p * 3 + 0]), F16toF32(s[p * 3 + 1]), F16toF32(s[p * 3 + 2]) };
						((uint32_t*)packed)[p] = float3_to_r11g11b10f(rgb);
					}
					faceMips[side * numLevels + level] = packed;
					bake->finalMips[side * numLevels + level] = packed;	//puncho - concurrency RB3-03
					mipSize = Max(1, mipSize >> 1);
				}
			}

			// no EXR round-trip
			idStrStatic< MAX_OSPATH > baseName = job->filename;
			baseName.StripFileExtension();                                          
			idStrStatic< MAX_OSPATH > genName = baseName;
			idImage::GetGeneratedName(genName, TD_HDR_LIGHTPROBE, CF_NATIVE_HDR); 
			idBinaryImage im(genName);
			textureFormat_t fmt = FMT_BC6H;
			// ---- TRACK J ( WP-J34 ) ----
			if( !useJobImage )
			{
				im.LoadCubeMipchainFromMemory(faceSize, (const byte* const*)faceMips.Ptr(), numLevels, fmt);
			}
			if( compareEncode && ( ej == NULL || ej->image == NULL ) )
			{
				encodeDiffer++;		// nothing to compare is not a pass ( review 8 )
			}
			if( compareEncode && ej != NULL && ej->image != NULL )
			{
				const bool same = R_EnvprobeSameImage( im, *ej->image );
				encodeSame += same ? 1 : 0;
				encodeDiffer += same ? 0 : 1;
				if( !same )
				{
					common->Printf( "compareEncode: %s differs between the job and the serial loop\n", job->filename.c_str() );
				}
			}
			if( useJobImage )
			{
				ej->image->WriteGeneratedFile( FILE_NOT_FOUND_TIMESTAMP );
			}
			else
			{
				im.WriteGeneratedFile(FILE_NOT_FOUND_TIMESTAMP);
			}
			if( ej != NULL )
			{
				R_EnvprobeFreeEncodeJob( ej );
				epEncodeJobs[ejIndex] = NULL;
			}
			// ---- END TRACK J ----

			stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );	//puncho - concurrency TB0

			globalImages->ImageFromFile(baseName, TF_DEFAULT, TR_CLAMP, TD_HDR_LIGHTPROBE, CF_NATIVE_HDR);

			stageTime = R_BakeStage( bake, BAKE_STAGE_RELOAD, stageTime );	//puncho - concurrency TB0

			
			if( !useJobImage )	// TRACK J ( WP-J34 ): the job packed and freed its own
			for (int i = 0; i < faceMips.Num(); i++)
			{
				R_StaticFree(faceMips[i]);
				bake->finalMips[i] = NULL;	//puncho - concurrency RB3-03
			}
			for (int side = 0; side < 6; side++)
			{
				for (int level = 0; level < numLevels; level++)
				{
					R_StaticFree(job->outFaces[side][level]);
				}
			}
			
		}
		else												
		{
			idStrStatic< MAX_OSPATH > origAmbFile = job->filename;
			R_BakeImageName( job->filename );
			R_WriteEXR(job->filename, (byte*)job->outBuffer, 3, job->outWidth, job->outHeight, "fs_basepath");
			// Remove cached _amb .bimage under both unfolded origAmbFile and lowercased job->filename (POSIX case-sensitive dirs)
			idStrStatic< MAX_OSPATH > ambGenName = origAmbFile;
			ambGenName.StripFileExtension();
			idImage::GetGeneratedName( ambGenName, TD_HDR_LIGHTPROBE, CF_2D_PACKED_MIPCHAIN );
			idStr ambBimageFile;
			idBinaryImage::GetGeneratedFileName( ambBimageFile, ambGenName );
			fileSystem->RemoveFile( ambBimageFile );
			if( origAmbFile.Cmp( job->filename ) != 0 )
			{
				idStrStatic< MAX_OSPATH > lowerAmbGenName = job->filename;
				lowerAmbGenName.StripFileExtension();
				idImage::GetGeneratedName( lowerAmbGenName, TD_HDR_LIGHTPROBE, CF_2D_PACKED_MIPCHAIN );
				idStr lowerAmbBimageFile;
				idBinaryImage::GetGeneratedFileName( lowerAmbBimageFile, lowerAmbGenName );
				fileSystem->RemoveFile( lowerAmbBimageFile );
			}
			stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );	//puncho - concurrency TB0
			globalImages->ImageFromFile(job->filename, TF_LINEAR, TR_CLAMP, TD_HDR_LIGHTPROBE, CF_2D_PACKED_MIPCHAIN);
			stageTime = R_BakeStage( bake, BAKE_STAGE_RELOAD, stageTime );	//puncho - concurrency TB0
			Mem_Free(job->outBuffer);
			
			if (job->probeIndex >= 0 && job->probeIndex < tr.primaryWorld->envprobeDefs.Num())
			{
				RenderEnvprobeLocal* shDef = tr.primaryWorld->envprobeDefs[job->probeIndex];
				if (shDef != NULL)
				{
					for (int i = 0; i < 9; i++)
					{
						shDef->shIrradiance[i] = job->shIrradiance[i];
					}
				}
			}
		}

		common->Printf("%s convolved in %5.1f seconds\n\n", job->filename.c_str(), job->time * 0.001f);

		// freeRadiance is 1 only for the radiance job, so this fires once per probe.
		if (job->ownsFaces > 0)	// TRACK J ( WP-J34 ): who owns the faces, apart from the job's kind
		{
			for (int i = 0; i < 6; i++)
			{
				if (job->radiance[i])
				{
					Mem_Free(job->radiance[i]);
				}
			}
		}

		delete job;		// PRESERVED FROM STOCK (L1181)
		tr.envprobeJobs[j] = NULL;	//puncho - concurrency RA2-01: R_FreeEnvprobeJobs skips it if an error stops this loop
	}

	tr.envprobeJobs.Clear();

	// ---- TRACK J ( WP-J34 ) ----
	epEncodeJobs.Clear();	// every entry was freed and set to NULL as its file was written
	R_EnvprobePrintCompareBlur();
	if( compareEncode )
	{
		common->Printf( "compareEncode: %d cubes byte-identical, %d differ\n", encodeSame, encodeDiffer );
	}
	// ---- END TRACK J ----

	// per-probe SH sidecar
	bool shWriteOk = false;
	{
		idStr shName;
		shName.Format("%s.shprobes", baseName.c_str());

		idFile* fp = fileSystem->OpenFileWrite(shName, "fs_basepath");
		if (fp == NULL)
		{
			common->Warning("bakeEnvironmentProbes: couldn't write %s", shName.c_str());
		}
		else
		{
			int numProbes = 0;
			for (int i = 0; i < tr.primaryWorld->envprobeDefs.Num(); i++)
			{
				if (tr.primaryWorld->envprobeDefs[i] != NULL)
				{
					numProbes++;
				}
			}

			fp->WriteFloatString("SHPROBES \"1\"\n\n");
			fp->WriteFloatString("%i\n", numProbes);

			for (int i = 0; i < tr.primaryWorld->envprobeDefs.Num(); i++)
			{
				RenderEnvprobeLocal* def = tr.primaryWorld->envprobeDefs[i];
				if (def == NULL)
				{
					continue;
				}

				int probeAreaNum = tr.primaryWorld->PointInArea(def->parms.origin);

				idVec3 point = def->parms.origin;
				point.SnapInt();

				fp->WriteFloatString("%i ( %i %i %i ) ( ",
					probeAreaNum, int(point.x), int(point.y), int(point.z));

				for (int j = 0; j < 9; j++)
				{
					fp->WriteFloatString("%f %f %f ",
						def->shIrradiance[j].x, def->shIrradiance[j].y, def->shIrradiance[j].z);
				}

				fp->WriteFloatString(")\n");
			}

			shWriteOk = fp->FlushChecked();
			fileSystem->CloseFile(fp);
			common->Printf("wrote %s (%i probes)\n", shName.c_str(), numProbes);
		}
	}

	stageTime = R_BakeStage( bake, BAKE_STAGE_WRITE, stageTime );	//puncho - concurrency TB0

	int	totalEnd = Sys_Milliseconds();

	nvrhi::CommandListHandle commandList = deviceManager->GetDevice()->createCommandList();
	commandList->open();

	//--------------------------------------------
	// LOAD CONVOLVED OCTAHEDRONS INTO THE GPU
	//--------------------------------------------
	for( int i = 0; i < tr.primaryWorld->envprobeDefs.Num(); i++ )
	{
		RenderEnvprobeLocal* def = tr.primaryWorld->envprobeDefs[i];
		if( def == NULL )
		{
			continue;
		}

		def->irradianceImage->Reload( true, commandList );
		def->radianceImage->Reload( true, commandList );
	}

	globalImages->LoadDeferredImages( commandList );

	commandList->close();
	deviceManager->GetDevice()->executeCommandList( commandList );

	stageTime = R_BakeStage( bake, BAKE_STAGE_RELOAD, stageTime );	//puncho - concurrency TB0

	idLib::Printf( "----------------------------------\n" );
	idLib::Printf( "Processed %i light probes\n", totalProcessedProbes );
	common->Printf( "Baked SH irradiance and GGX mip maps in %5.1f minutes\n\n", ( totalEnd - totalStart ) / ( 1000.0f * 60 ) );

	//puncho - concurrency TB0/RA2-04: restores every setting the bake changed ( vsync and clear among them ), prints
	// "bake phase" lines, frees the tables
	R_BakeEnd( true );

	if( shWriteOk && totalProcessedProbes >= 0 )
	{
		FS_PackMapBakeToSmf( baseName.c_str(), SMF_BAKE_ENVPROBES );
	}
}

CONSOLE_COMMAND( makeBrdfLUT, "make a GGX BRDF lookup table", NULL )
{
	int			outSize = 256;
	int			width = 0, height = 0;

	//if( args.Argc() != 2 )
	//{
	//	common->Printf( "USAGE: makeBrdfLut [size]\n" );
	//	return;
	//}

	//if( args.Argc() == 2 )
	//{
	//	outSize = atoi( args.Argv( 1 ) );
	//}

	// resample with hemispherical blending
	int	samples = 1024;

	int ldrBufferSize = outSize * outSize * 4;
	byte* ldrBuffer = ( byte* )Mem_Alloc( ldrBufferSize, TAG_TEMP );

	int hdrBufferSize = outSize * outSize * 2 * sizeof( halfFloat_t );
	halfFloat_t* hdrBuffer = ( halfFloat_t* )Mem_Alloc( hdrBufferSize, TAG_TEMP );

	int sysWidth = renderSystem->GetWidth();
	int sysHeight = renderSystem->GetHeight();

	CommandlineProgressBar progressBar( outSize * outSize, sysWidth, sysHeight );

	int	start = Sys_Milliseconds();

	for( int x = 0 ; x < outSize ; x++ )
	{
		float NdotV = ( x + 0.5f ) / outSize;

		for( int y = 0 ; y < outSize ; y++ )
		{
			float roughness = ( y + 0.5f ) / outSize;

			idVec2 output = IntegrateBRDF( NdotV, roughness, samples );

			ldrBuffer[( y * outSize + x ) * 4 + 0] = byte( output.x * 255 );
			ldrBuffer[( y * outSize + x ) * 4 + 1] = byte( output.y * 255 );
			ldrBuffer[( y * outSize + x ) * 4 + 2] = 0;
			ldrBuffer[( y * outSize + x ) * 4 + 3] = 255;

			halfFloat_t half1 = F32toF16( output.x );
			halfFloat_t half2 = F32toF16( output.y );

			hdrBuffer[( y * outSize + x ) * 2 + 0] = half1;
			hdrBuffer[( y * outSize + x ) * 2 + 1] = half2;
			//hdrBuffer[( y * outSize + x ) * 4 + 2] = 0;
			//hdrBuffer[( y * outSize + x ) * 4 + 3] = 1;

			progressBar.Increment( true );
		}
	}

	idStr fullname = "env/_brdfLut.png";
	idLib::Printf( "writing %s\n", fullname.c_str() );

	R_WritePNG( fullname, ldrBuffer, 4, outSize, outSize, "fs_basepath" );
	//R_WriteEXR( "env/_brdfLut.exr", hdrBuffer, 4, outSize, outSize, "fs_basepath" );


	idFileLocal headerFile( fileSystem->OpenFileWrite( "env/Image_brdfLut.h", "fs_basepath" ) );

	static const char* intro = R"(
#ifndef BRDFLUT_TEX_H
#define BRDFLUT_TEX_H

#define BRDFLUT_TEX_WIDTH 256
#define BRDFLUT_TEX_HEIGHT 256
#define BRDFLUT_TEX_PITCH (BRDFLUT_TEX_WIDTH * 2)
#define BRDFLUT_TEX_SIZE (BRDFLUT_TEX_WIDTH * BRDFLUT_TEX_PITCH)

// Stored in R16G16F format
static const unsigned char brfLutTexBytes[] =
{
)";

	headerFile->Printf( "%s\n", intro );

	const byte* hdrBytes = (const byte* ) hdrBuffer;
	for( int i = 0; i < hdrBufferSize; i++ )
	{
		byte b = hdrBytes[i];

		if( i < ( hdrBufferSize - 1 ) )
		{
			headerFile->Printf( "0x%02hhx, ", b );
		}
		else
		{
			headerFile->Printf( "0x%02hhx", b );
		}

		if( i % 12 == 0 )
		{
			headerFile->Printf( "\n" );
		}
	}
	headerFile->Printf( "\n};\n#endif\n" );

	int	end = Sys_Milliseconds();

	common->Printf( "%s integrated in %5.1f seconds\n\n", fullname.c_str(), ( end - start ) * 0.001f );

	Mem_Free( ldrBuffer );
	Mem_Free( hdrBuffer );
}


