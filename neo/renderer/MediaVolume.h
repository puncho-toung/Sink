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
#ifndef __MEDIAVOLUME_H__
#define __MEDIAVOLUME_H__

/*
===============================================================================

	Track M ( WP-M1b ): placed fog volumes as layered height fields, as the render world holds them and as a view
	lists them. A volume is a box, ellipsoid or capsule in its own frame ( z up for its layers ) holding one to four
	layers ( renderer/MediaLayers.h, shaders/builtin/media/media_layers.inc.hlsl ).

	Nothing here knows how a renderer draws the volumes: the view's list ( mediaView_t ) is in the view's relative frame,
	in plain units, ready to upload; the froxel fog reads it through its own adapter ( renderer/Passes/FroxelMediaLayers.cpp ).

===============================================================================
*/

const int MAX_MEDIA_LAYERS			= 4;		// layers a volume
const int MAX_MEDIA_VIEW_VOLUMES	= 64;		// volumes a view: the nearest are kept
const float MEDIA_OPACITY_AT_D		= 5.54f;	// sigma_t = 5.54 / distance: 1/255 of the light is left after it ( MV, ruled )
const int MAX_MEDIA_ELEMENTS		= 16;		// M1c: the render world's element table ( a layer's element 0..15; -1 its volume's own )
const int MAX_MEDIA_SWIRL_EDDIES	= 16;		// WP-R5b / H2: kinematic Rankine swirl eddies per view ( t8 )
const int MAX_MEDIA_STIR_TILES		= 32;		// WP-M2 / B2: active 64x64 RG16F departure-offset tiles ( t9, 256 u/tile = 512 KiB max, 0 B idle )
const int MAX_MEDIA_STIR_EVENTS		= 32;		// WP-M2: max field events buffered per frame

// WP-M2 / B2: interactive media disturbance event fed via idRenderWorld::AddFieldEvent
enum fieldEventType_t
{
	FIELD_EVENT_WAKE	= 0,	// moving body: directional push + wake displacement
	FIELD_EVENT_BLAST	= 1,	// explosion / shockwave: radial outward departure
	FIELD_EVENT_CARVE	= 2,	// localized clearing hole
	FIELD_EVENT_PUSH	= 3,	// directional push impulse
	FIELD_EVENT_ADD		= 4,	// localized puff / convergence
	FIELD_EVENT_STIR	= 5		// vortex curl impulse ( drives both t9 stir tile & t8 Rankine swirl )
};

struct renderFieldEvent_t
{
	fieldEventType_t	type;
	idVec3				origin;			// world space
	idVec3				velocity;		// world space impulse direction or vortex axis ( STIR )
	float				radius;			// world units ( > 0 )
	float				strength;		// signed impulse magnitude ( world units )
	int					element;		// element hint (-1 = all; currently stirTiles is a shared displacement field)
	int					eventFlags;		// bit 0: game-owned region ( skip render world stir )
};

// WP-M2: GPU tile metadata slot ( 16 bytes; matches froxel_media_layers.cs.hlsl & froxel_billow_map.cs.hlsl t10 )
struct mediaStirTileGpu_t
{
	idVec4	relOriginInvSizeSlice;	// xy = view-relative tile min corner, z = 1 / 256, w = slice index
};
compile_time_assert( sizeof( mediaStirTileGpu_t ) == 16 );

// WP-R5b / H1: kinematic Rankine vortex eddy ( 32 bytes; matches steerable_noise.inc.hlsl swirlEddy_t )
struct swirlEddy_t
{
	idVec4	centerRadius;	// xyz = center in view-relative space, w = core radius R ( units, >= 1 )
	idVec4	axisStrength;	// xyz = unit vortex axis, w = signed swirl strength
};
compile_time_assert( sizeof( swirlEddy_t ) == 32 );

// M1c: an element ( a kind of matter ) as the picture sees it: a render-side table, which a decl may fill later
struct renderMediaElement_t
{
	float				distance;		// D: sigma_t = MEDIA_OPACITY_AT_D / D at full density; 0 = the slot is empty
	idVec3				albedo;			// per channel, the share of the light taken out that is scattered
	float				phaseG;			// the phase function's g ( stored; the froxel fog has one phase a view today )
};

// M1c: a density noise slot ( V4's slot in 2D: media_noise.inc.hlsl )
struct renderMediaSlot_t
{
	int		type;				// mediaNoiseType_t ( MediaLayers.h ): 0 none, 1 fBm, 2 Worley, 3 Perlin-Worley, 4 curl ( a warp )
	int		op;					// mediaNoiseOp_t: 0 multiply, 1 add, 2 erode, 3 remap
	int		octaves;
	int		metric;				// Worley: 0 = 1 - F1, 1 = F2 - F1
	float	frequency;			// 1 / the base cell in units
	float	gain;
	float	strength;
	float	bias;
};

// one layer ( the fields of mediaLayerCore_t, MediaLayers.h )
struct renderMediaLayer_t
{
	float	bottom;				// the layer's floor and ceiling, fractions 0..1 of the shape's height at each point
	float	top;
	float	density;			// its share of the volume's extinction ( 1 = full )
	float	softness;			// units the floor and ceiling are blurred over
	float	edgeTop;			// units the edge noise moves the ceiling up
	float	edgeBottom;			// units it moves the floor down
	float	noiseFreq;			// the edge noise's frequency ( M1c: 1 / its base cell in units; the stand-in: radians a unit ) and seed
	float	noiseSeed;
	float	noiseBias;			// added to the noise less one half
	float	rim;				// units over which the density fades out toward the outline ( 0 none )
	float	interior;			// the stand-in's interior noise ( only with slots[0].type MEDIA_NOISE_TEST; the core's fixed cases )
	float	interiorFreq;
	int		element;			// M1c: the element of the render world's table ( 0..MAX_MEDIA_ELEMENTS-1 ), -1 = the volume's own distance and albedo
	float	anchor;				// M1c: the thickness scale's anchor: 0 the floor stays ( a low layer ), 1 the ceiling stays ( a high layer )
	int		edgeType;			// M1c: slot 3, the edge noise: mediaNoiseType_t ( 1 fBm, 2 Worley, 3 Perlin-Worley ), octaves, gain, metric
	int		edgeOctaves;
	float	edgeGain;
	int		edgeMetric;
	renderMediaSlot_t	slots[2];	// M1c: slots 1 and 2, the density across the outline
	int		rimForm;			// M1c: 0 the rim fades over the plan inset, 1 over the dome's height ( an ellipsoid, a lying capsule; else 0 )
	// the look bite ( 2026-12-02; the unified design's 3.6, the emitter's words ): all 0 = M1c's layer
	float	penumbra[2];		// the share of each half extent, from the outline inward, over which the fog thins ( 0 a hard side, 1 soft from the middle out; a round outline takes [0] )
	int		falloff;			// the curve across it: 0 linear, 1 smooth, 2 exponential ( the emitter's )
	float	tail;				// a box's: units over which the fog thins to 1 / e above its ceiling ( 0: the softness )
	float	outline;			// units the outline noise moves the outline inward ( edge_noise )
	float	outlineCell;		// that noise's cell in units ( edge_scale )
	int		rimNoise;			// 1: the edge noise keeps its full reach up to the outline ( M1c scales it by the shape's thickness there )
	// WP-B1b ( the unified design's 3.6: a placement's detail octaves ): the edge noise is a placement's top noise ( its top alone, the
	// field kernel holds the cut octaves over each piece; the fallback box does not take it ); its drift in units a second along x
	int		topNoise;
	float	topDrift;
};

struct renderMedia_t
{
	idVec3				origin;
	idMat3				axis;			// the volume's frame: its z axis is up for its layers
	int					shape;			// mediaLayerShape_t ( MediaLayers.h )
	idVec3				extents;		// half extents
	float				distance;		// D: sigma_t = MEDIA_OPACITY_AT_D / D at full density ( the volume's own element: layers of element -1 )
	float				albedo;			// the share of the light taken out that is scattered ( the volume's own element )
	int					numLayers;
	renderMediaLayer_t	layers[MAX_MEDIA_LAYERS];
	int					eventFlags;		// M1c ( the unified design's 3.8 ): bit 0 "this region is the game's" ( its events go to the game, the render world stamps nothing there ); carried, read by nothing yet
	int					placement;		// WP-B1: MEDIA_PLACEMENT_* ( a fog placement takes part in the innermost rule: the one with the smaller outline wins where two overlap )
};

// WP-B1 ( the unified design's 3.6 ): what kind of placed fog a def is
const int MEDIA_PLACEMENT_NONE		= 0;	// a plain volume ( M1c's ): its fog adds to what overlaps it
const int MEDIA_PLACEMENT_PLACED	= 1;	// a fog placement: inside its outline it replaces every larger placement's fog
const int MEDIA_PLACEMENT_BLANKET	= 2;	// the map's blanket ( worldspawn's keys ): the placement whose outline is the map

// the GPU's entry of a view's volume ( shaders/builtin/media/media_volume.inc.hlsl, lane for lane )
struct mediaGpuVolume_t
{
	idVec4	frame[3];		// coordinate i of the volume frame of a relative point p: dot( frame[i].xyz, p ) + frame[i].w
	idVec4	sphere;			// the padded bounds' sphere: xyz its centre in the relative frame, w its radius
	idVec4	cut;			// review S2 ( B5, B9 ): x the height in its frame up to which it takes a placement's fog away as a winner
							// ( r_fieldFogCutHeight ): the max over its layers of the ceiling and the reach; yzw 0. Was sigma, which no kernel read
	idVec4	info;			// x the first layer, y the layer count, zw 0
};
compile_time_assert( sizeof( mediaGpuVolume_t ) == 96 );

// M1c: the GPU's element ( media_volume.inc.hlsl's mediaGpuElement_t )
struct mediaGpuElement_t
{
	idVec4	sigma;			// rgb sigma_s, a sigma_t at full density, per unit ( plain units )
	idVec4	phase;			// x g, yzw 0
};
compile_time_assert( sizeof( mediaGpuElement_t ) == 32 );

// the GPU's layer ( mediaLayerCore_t of the shader core, four lanes each )
struct mediaGpuLayer_t
{
	idVec4	shape;			// x the kind, yzw the half extents
	idVec4	span;			// bottom, top, density share, softness
	idVec4	edge;			// edgeTop, edgeBottom, noise frequency, seed
	idVec4	edge2;			// bias, rim, interior amount, interior frequency
	idVec4	info;			// M1c: the element index, the thickness scale's anchor, the rim's form, 0
	idVec4	noise3;			// M1c: slot 3: type, octaves, gain, metric
	idVec4	noise1;			// M1c: slot 1: type, op, octaves, metric
	idVec4	shape1;			//		frequency, gain, strength, bias
	idVec4	noise2;			// M1c: slot 2
	idVec4	shape2;
};
compile_time_assert( sizeof( mediaGpuLayer_t ) == 160 );

// a view's volumes ( viewDef_t::mediaView, frame memory; R_MediaVolumesCullView )
struct mediaView_t
{
	int					numVolumes;
	int					numLayers;
	bool				scatters;			// a volume's albedo is above 0
	mediaGpuVolume_t*	volumes;			// [ numVolumes ]
	mediaGpuLayer_t*	layers;				// [ numLayers ]
	int					numElements;		// M1c: the element table: the world's MAX_MEDIA_ELEMENTS, then the volumes' own
	mediaGpuElement_t*	elements;			// [ numElements ] ( a layer's info.x indexes it )
	int*				ids;				// [ numVolumes ] the def's handle, stable while it lives
	int*				stamps;				// [ numVolumes ] the def's change count: another stamp is another volume for a renderer's history
	idBounds*			worldBounds;		// [ numVolumes ] the padded bounds in map space
	bool				look;				// the look bite: a layer has a look key ( penumbra, falloff, tail, outline noise, rimNoise )
	idVec4*				layerLook;			// [ 2 numLayers ] the look keys ( media_layers.inc.hlsl look0, look1 ), zero where a layer has none
	// WP-B1
	bool				field;				// a placement or the blanket is listed: the froxel fog takes the field kernel ( the surface, the innermost rule )
	int					blanket;			// the blanket's index ( always the last volume, outside the cull's 64 ), -1 none
	int					blanketRect[4];		// the blanket's screen box ( x1 y1 x2 y2, viewport pixels; x1 > x2 none ): the visible areas whose floor lies under its top and its tail's end
	int*				screenRects;		// [ 4 numVolumes ] each placement's screen box from the portal areas ( x1 > x2: none, its bounds alone ), as blanketRect
	idVec2				blanketPlan;		// WP-B1b: the blanket's plan origin in the world ( its frame is recentred on the render origin; its noise is not )
	// WP-R5b / H2: kinematic Rankine swirl eddies ( t8 )
	swirlEddy_t*		swirlEddies;		// [ numSwirlEddies ] view-relative, NULL when idle
	swirlEddy_t*		swirlEddiesWorld;	// [ numSwirlEddies ] world-space (for camera-invariant billow map dirty checks), NULL when idle
	int					numSwirlEddies;
	int					numStaticSwirlEddies;	// static r_steerableSwirlTest prefix; [numStaticSwirlEddies .. numSwirlEddies) are decaying dynamic eddies
	// WP-M2 / B2: interactive stir events queued for FroxelMediaLayers ( frame-allocated )
	const renderFieldEvent_t*	fieldEvents;
	int							numFieldEvents;
	float						stirDt;				// view game-time delta ( seconds, 0 when paused/still )
	int							stirViewTimeMs;
};

// the render world's def ( idRenderWorldLocal::mediaDefs )
class idRenderWorldLocal;
struct idRenderMediaLocal
{
	renderMedia_t			parms;
	idRenderWorldLocal*		world;
	int						index;			// its handle
	int						changeCount;	// a stamp unique across defs, new at every add or update that changes its parms ( 0 before the first )
	float					padding;		// how far its fog reaches above and below its shape ( the edge noise, half the softness )
	idBounds				worldBounds;	// the shape's box grown by the padding, in map space ( a renderer that widens the softness pads it more )
};

// WP-M2: monotonic clear counter bumped by console command mediaStirClear so FroxelMediaLayers drops active tiles cleanly
int R_MediaStirClearSerial();

#endif // !__MEDIAVOLUME_H__
