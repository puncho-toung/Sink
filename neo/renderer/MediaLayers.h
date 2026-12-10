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
#ifndef __MEDIALAYERS_H__
#define __MEDIALAYERS_H__

/*
===============================================================================

	The layer core of track M ( placed fog volumes as layered height fields, WP-M1a ).

	A volume's shape is a floor and a ceiling over its outline seen from above; a layer is the fog between fractions
	of that height, its surfaces moved by 2D noise and blurred over its softness. R_MediaLayerOpticalDepth is the
	optical depth of one layer along a segment of the volume's frame, in closed form between cuts ( the CPU twin, in
	double, of shaders/builtin/media/media_layers.inc.hlsl; both port the reference model
	plans/renderer-upgrade/media-heightfield-2026-12-02/tools/layers_model.py, tau_layer ).

	It stands alone: it knows nothing of the froxel fog, its constants or its images, so that another renderer can
	call it as the fog does. Nothing draws with it yet ( M1b ).

===============================================================================
*/

enum mediaLayerShape_t
{
	MEDIA_SHAPE_BOX			= 0,
	MEDIA_SHAPE_ELLIPSOID	= 1,	// a sphere when the three radii match
	MEDIA_SHAPE_CAPSULE_X	= 2,	// lying along x: radius ey ( = ez ), total half length ex
	MEDIA_SHAPE_CAPSULE_Z	= 3		// standing on z: radius ex ( = ey ), total half height ez
};

// M1c: the noise slots' kinds and operations ( media_noise.inc.hlsl, V4's numbers; TEST is the reference model's stand-in )
enum mediaNoiseType_t
{
	MEDIA_NOISE_NONE			= 0,
	MEDIA_NOISE_FBM				= 1,
	MEDIA_NOISE_WORLEY			= 2,
	MEDIA_NOISE_PERLINWORLEY	= 3,
	MEDIA_NOISE_CURL			= 4,
	MEDIA_NOISE_TEST			= 5,
	MEDIA_NOISE_STEERABLE		= 6
};

enum mediaNoiseOp_t
{
	MEDIA_OP_MULTIPLY	= 0,
	MEDIA_OP_ADD		= 1,
	MEDIA_OP_ERODE		= 2,
	MEDIA_OP_REMAP		= 3
};

// one layer in its volume's frame ( z up ), plain units ( not the fog's store scale )
struct mediaLayerCore_t
{
	int		shape;			// mediaLayerShape_t
	double	extents[3];		// half extents of the shape
	double	layerBottom;	// the layer's floor and ceiling as fractions 0..1 of the shape's height at each point
	double	layerTop;
	double	density;		// extinction per unit inside the layer
	double	softness;		// units: floor and ceiling blurred by a box this wide ( 0 = hard )
	double	edgeTop;		// units the edge noise moves the ceiling up ( billows )
	double	edgeBottom;		// units the edge noise moves the floor down ( tears )
	double	noiseFreq;		// the edge noise ( M1a: the model's stand-in of two sines; M1c: V4's 2D slots )
	double	noiseSeed;
	double	noiseBias;		// added to the noise less one half ( V4's n + bias )
	double	rim;			// units over which the density fades out toward the outline ( 0 = none )
	double	interior;		// how much the interior noise thins the density ( 0 = off )
	double	interiorFreq;
	int		element;		// M1c: the element index in the caller's element table ( the core does not read it )
	double	anchor;			// M1c: the thickness scale's anchor: 0 the floor stays ( a low layer ), 1 the ceiling stays ( a high layer )
	double	rimForm;		// M1c: 0 the rim fades over the plan inset, 1 over the dome's height ( an ellipsoid, a lying capsule )
	double	noise3[4];		// M1c: slot 3, the edge: type ( mediaNoiseType_t; frequency noiseFreq, seed noiseSeed ), octaves, gain, metric
	double	noise1[4];		// M1c: slot 1, the density: type, op, octaves, metric ( MEDIA_NOISE_TEST: the stand-in, interior and interiorFreq )
	double	shape1[4];		//		frequency, gain, strength, bias
	double	noise2[4];		// M1c: slot 2
	double	shape2[4];
	// WP-B1: the look keys a fog placement at rest uses ( media_layers.inc.hlsl look0; the outline noise stays the GPU's ); 0 = M1c's layer
	double	penumbra[2] = { 0.0, 0.0 };	// the share of each half extent from the outline inward over which the fog thins ( a round outline takes [0] )
	double	falloff = 0.0;				// its curve: 0 linear, 1 smooth, 2 exponential ( the emitter's )
	double	tail = 0.0;					// a box's: units over which the fog thins to 1 / e above its ceiling ( 0: the softness )
};

/*
====================
R_MediaLayerOpticalDepth

The optical depth of one layer along p0 -> p1 ( volume frame ). maxSteps caps the steps the noise asks for ( 4 for a
froxel's piece, 16 for a long segment ); footprintH ( units ) keeps the noise from periods under two footprints;
footprintV widens the softness to sqrt( softness^2 + footprintV^2 ). stepsOut, edgeCutOut and interiorCutOut take the
step count ( -1 when the segment misses the layer ) and the cut periods of the edge and the interior noise, when not
NULL.
====================
*/
double	R_MediaLayerOpticalDepth( const mediaLayerCore_t& layer, const double p0[3], const double p1[3], const int maxSteps,
								  const double footprintH, const double footprintV, int* stepsOut, double* edgeCutOut, double* interiorCutOut,
								  const double thicknessScale = 1.0 );

// the look bite ( 2026-12-02 ): the step rule's tolerances times tolScale, and forceSteps > 0 integrates with that many steps
// at the cut the rule chose ( the reference the step options' error is measured against ); ( 1, 0 ) is M1c's rule
void	R_MediaLayerSetLook( const double tolScale, const int forceSteps );

// WP-B1b: the edge noise read at the plan point plus ( x, y ): the blanket's world origin ( its frame is recentred on the eye ) less a
// top noise's drift ( the field kernel's g_MediaNoiseOffset and info.w ); ( 0, 0 ) is every other layer
void	R_MediaLayerSetNoiseOffset( const double x, const double y );

// WP-B1: the layer's density share at a point p ( volume frame ), as the layered form integrates it: the sides' falloff, the ceiling's
// tail or softness and the floor's softness, the density share ( the fallback box's gate: r_fieldFog 0 reads the same at rest )
double	R_MediaLayerDensityAt( const mediaLayerCore_t& layer, const double p[3] );

// lane L S1 ( the second review's Proposal 1 ( a ) ): the closed form of a box layer at its mean shape with no penumbra, rim or density
// slot ( the self-shadow's blanket and plain boxes ), its edge noise the line clamp( noise0 + noise1 t, 0, 1 ) along p0 -> p1 ( 0.5, 0:
// the mean shape; a tilted line: the billows' tangent plane ); w the softness, tail the ceiling's, reachRoot the GPU's look1.z
double	R_MediaLayerSlabDepth( const mediaLayerCore_t& layer, const double p0[3], const double p1[3], const double w, const double tail,
							   const double reachRoot, const double noise0, const double noise1 );

// lane L B2 ( the billows rebuilt, the owner's ruling 37 ): an fBm top noise's n and gradient per unit at q ( the GPU's MediaSlotNoiseGrad;
// kind ( type, 0, octaves, metric ), shape ( frequency, gain, 0, bias ) ): the map's texel, fogBillowMap's twin
void	R_MediaTopNoiseGrad( const double kind[4], const double shape[4], const double qx, const double qy, const uint32 seed, const double width,
							 double& n, double& gx, double& gy );
// lane L B2: the billows' self-shadow on a plain slab in double ( media_layers.inc.hlsl MediaBillowCross, MediaBillowOutside, MediaBillowFade,
// MediaBillowSlabDepth ): where a -> b meets the mean top ( clamped to the segment ), whether a -> b lies wholly under the top's reach or over the
// ceiling's ( the plane changes nothing there ), the plane's weight from the segment's plan run across the band where the top's shape counts
// against the finest cell, and the optical depth with the noise line weighted by fade against the mean top's
double	R_MediaBillowCross( const mediaLayerCore_t& layer, const double a[3], const double b[3], const double reachRoot );
bool	R_MediaBillowOutside( const mediaLayerCore_t& layer, const double a[3], const double b[3], const double reachRoot, const double tail );
double	R_MediaBillowFade( const mediaLayerCore_t& layer, const double seg[3], const double reachRoot, const double reliefShare, const double cell,
						   const double tail );
double	R_MediaBillowSlabDepth( const mediaLayerCore_t& layer, const double p0[3], const double p1[3], const double w, const double tail,
								const double reachRoot, const double noise0, const double noise1, const double fade );

#endif // !__MEDIALAYERS_H__
