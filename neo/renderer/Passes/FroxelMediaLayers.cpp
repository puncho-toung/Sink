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

#include "../RenderCommon.h"
#include "../MediaLayers.h"
#include "../VolumetricFog.h"
#include "VolumetricFogPass_cb.h"
#include "FroxelMediaLayers.h"

// M1c: two media in one slice ( the unified design's 5.1 )
idCVar r_volumetricMediaDebug( "r_volumetricMediaDebug", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "track M debug views: 1 each volume's shape ( green ) and padded bounds ( yellow ) as lines, and the fog coloured by its light samples ( green one span, red two, blue the whole slice ); 2 the layers' extinction as white fog; 3 the edge noise ( red where it lifts the ceiling, blue where it lowers it )", 0, 3 );
static idCVar r_volumetricMediaSpanRule( "r_volumetricMediaSpanRule", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "track M: where two media share a fog slice, a light sample in each ( 1 ); 0 = one sample in the union of the slice's media ( M1b's rule )" );
// the look bite ( 2026-12-02 ): options for the owner to compare; at their defaults the M1c kernel runs
static idCVar r_volumetricMediaSteps( "r_volumetricMediaSteps", "4", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "track M look: the steps a fog slice's piece of a ray may take through a layer ( 4 as built; 8 and 16 follow finer billows, at a cost )", 1, 16 );
static idCVar r_volumetricMediaCutTolerance( "r_volumetricMediaCutTolerance", "8", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "track M look: the step rule's tolerance times this ( 1 as built ): larger keeps finer noise at the same steps and admits more error", 0.25f, 64.0f );
static idCVar r_volumetricMediaDetail( "r_volumetricMediaDetail", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "track M look: 1 = the noise the step rule cuts, down to the froxel's width, is read once at the middle of each slice's piece and held over it ( detail across the view without more steps )" );
static idCVar r_volumetricMediaSelfShadow( "r_volumetricMediaSelfShadow", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "track M look: 1 = each lamp's light in the placed fog is dimmed by the fog between the point and the lamp ( the fog's own shading: lit tops, dark undersides ); the sun and the ambient are untouched" );
// WP-B1: the surface solve's switch, for the gates' failing form
static idCVar r_fieldFogFast( "r_fieldFogFast", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "track M ( fog placements, WP-B1b ): the blanket's fast forms in the field kernel: a piece wholly inside under its top's band takes sigma times its length ( exact ), a piece of its tail wholly above the band takes the point sample at its middle ( form a ); 0 = the closed form everywhere" );
static idCVar r_fieldFogBaseInject( "r_fieldFogBaseInject", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "track M ( fog placements, WP-B1b ): form ( c ), for timing: a view whose only placed fog is the blanket takes the inject's own forms ( the light sample over the whole slice ) in place of the span forms" );
static idCVar r_fieldFogNoiseHeld( "r_fieldFogNoiseHeld", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "track M ( fog placements, WP-B1b ): a top noise's octaves the step rule cuts are held over each piece ( detail across the view ); 0 = cut, as the CPU twin integrates it ( the gates' form )" );
// WP-B1b: a listed layer carries a top noise ( its look lane w )
static bool R_MediaViewHasTopNoise( const mediaView_t* mv )
{
	for( int l = 0; mv->layerLook != NULL && l < mv->numLayers; l++ )
	{
		if( mv->layerLook[2 * l + 1].w > 0.5f )
		{
			return true;
		}
	}
	return false;
}
// lane L B2 ( the billows rebuilt, the owner's ruling 37 ): the map-wide mist's ( the blanket's ) layer when the billows take it, else -1: an
// fBm top noise with an amount the noisy budget has not quieted ( its look lane w ), on a box with no soft sides and no rim ( the closed form's
// layers, froxel_inject.cs.hlsl ), fog in it ( a density share, its element's sigma_t ). A placement's top keeps its mean top ( lanes/l/B2/
// DESIGN.md, section 3 ): a view without the blanket's top noise runs neither the map nor the billows' forms
static int R_MediaBlanketBillowLayer( const mediaView_t* mv )
{
	if( mv == NULL || mv->blanket < 0 || mv->blanket >= mv->numVolumes || mv->layerLook == NULL )
	{
		return -1;
	}
	const mediaGpuVolume_t& vol = mv->volumes[mv->blanket];
	const int l = ( int )vol.info.x;
	if( l < 0 || l >= mv->numLayers || ( int )vol.info.y < 1 )
	{
		return -1;
	}
	const mediaGpuLayer_t& L = mv->layers[l];
	const idVec4& look0 = mv->layerLook[2 * l];
	const idVec4& look1 = mv->layerLook[2 * l + 1];
	const int element = ( int )L.info.x;
	if( look1.w > 0.5f && L.edge.x > 0.0f && ( ( int )L.noise3.x == MEDIA_NOISE_FBM || ( int )L.noise3.x == MEDIA_NOISE_STEERABLE ) && ( int )L.shape.x == MEDIA_SHAPE_BOX
			&& look0.x <= 0.0f && look0.y <= 0.0f && L.edge2.y <= 0.0f && L.span.z > 0.0f && L.edge.z > 0.0f
			&& element >= 0 && element < mv->numElements && mv->elements[element].sigma.w > 0.0f )
	{
		return l;
	}
	return -1;
}

// lane L B2: the map's form ( lanes/l/B2/DESIGN.md ): BILLOW_MAP_SIZE texels a side, six texels a finest cell ( 4 units at the ruled 96 / 48 /
// 24 ), remade when the eye's noise coordinate has moved BILLOW_MAP_MOVE texels from the map's centre. The B2 fix ( the review's remake pop ):
// the plane's reach is a disc round the eye, BILLOW_MAP_REACH texels, that the map covers with a texel to spare through the whole remake
// cycle ( 512 / 2 - 64 - 1 = 191: 764 units at the ruled keys ), the plane faded out over its outer BILLOW_MAP_EDGE texels; a remake moves
// the map, never the reach ( lanes/l/B2/NOTES.md, the review's section )
static const int BILLOW_MAP_SIZE = 512;
static const int BILLOW_MAP_MOVE = 64;
static const int BILLOW_MAP_REACH = BILLOW_MAP_SIZE / 2 - BILLOW_MAP_MOVE - 1;
static const float BILLOW_MAP_EDGE = 16.0f;
// the fade's relief band as a share of the edge amount ( edgeTop, the clamp's whole reach, the S1 review's EDGE ): the range the top noise's
// n really takes ( max - min over 2,000,000 points, fBm of gain 0.5, by octaves 1 .. 8: lanes/l/B2/model/nrange.txt ). With half the tail as
// the band's floor ( MediaBillowFade ) never worse than the flat top in every table of lanes/l/B2/model ( column M ); the clamp's whole reach
// ( share 1 ) is too, but fades the billows out at steeper lamps where the amount is large
static const float BILLOW_RELIEF_SHARE[8] = { 0.782f, 0.589f, 0.509f, 0.492f, 0.470f, 0.464f, 0.460f, 0.459f };

// lane L B2: tests: the map made every view ( its cost in Fog_Media ), or each remake printed ( the remake gate finds its frames )
static idCVar r_fieldFogBillowsRemake( "r_fieldFogBillowsRemake", "0", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "track M ( tests of the billows ): 1 = the map of the map-wide mist's top is made again in every view whose billows run ( r_fieldFogBillows 1 ), so that its cost shows in the fog's media zone; 2 = as 0, and each time the map is made is printed; 0 = the map is made only when the eye has moved from the map's centre or a noise key changes", 0, 2 );

// fogBillowMap: set by the console command, taken by the next fog view whose billows run ( the main thread, as fogProbe's flag )
static bool billowMapCheckRequested = false;
CONSOLE_COMMAND( fogBillowMap, "lane L B2: reads the map of the map-wide mist's top back after the next fog view whose billows run ( r_fieldFogBillows 1 ) and compares 4096 of its texels with the CPU twin's noise at their noise coordinates", NULL )
{
	billowMapCheckRequested = true;
	common->Printf( "fogBillowMap: the map is copied in the next fog view whose billows run ( r_fieldFogBillows 1, the self-shadow on, the map-wide mist with a top noise ) and read %d fog views later\n", ( int )NUM_FRAME_DATA );
}
static idCVar r_fieldFogSurface( "r_fieldFogSurface", "1", CVAR_RENDERER | CVAR_INTEGER | CVAR_NEW, "track M ( fog placements ): the fog slice that holds its column's centre pixel's surface is solved for that surface and its light sample kept in front of it, the slices beyond keep the whole slice; 0 = the plain mean over the whole slice ( the failing form, for gates ); 2 = WP-B1's form ( the column's farthest surface alone )", 0, 2 );
// review L-19 ( the review lead's O1, for the owner ): how high a smaller placement takes a larger one's fog away inside its outline
idCVar r_fieldFogCutHeight( "r_fieldFogCutHeight", "0", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "track M ( fog placements ): 1 = a placement inside a larger one takes the larger one's fog away only up to its own top and tail ( a knee-deep pool in a room-high smoke leaves the smoke above it ); the map's blanket is still taken away at every height; 0 = at every height ( a shaft through the smoke to the ceiling, as built )" );
// lane L S1: the owner's ruling 7 ( 2026-12-03 ), "Shade the billows: go on, shade the billows"; lane L B2: ruling 37, "Shaded billows: rebuild
// them the right way, then show me": the rebuilt form, off by default until the owner turns it on
static idCVar r_fieldFogBillows( "r_fieldFogBillows", "1", CVAR_RENDERER | CVAR_BOOL | CVAR_NEW, "track M ( fog placements, the owner's rulings 7, 37 and 39: shade the billows, on by default ): with the self-shadow on, a lamp's light in the map-wide mist follows its top noise's billows: a map of the top round the eye gives each lamp's shadow the top's slope where the shadow crosses the mist's mean top, so a billow's side facing the lamp has a shorter path to it ( lit ) and its far side a longer one ( darker ); faded to the flat top where the shadow runs so low that the slope would mislead; 0 = the mean top ( a flat lid in the self-shadow )" );
static idCVar r_volumetricMediaSpanSplit( "r_volumetricMediaSpanSplit", "0.2", CVAR_RENDERER | CVAR_FLOAT | CVAR_NEW, "track M: two light samples where the weaker of two media in a slice holds more than this share of its scattering", 0.01f, 0.5f );

extern idCVar r_mediaStir;
extern idCVar r_mediaStirMaxTiles;

struct mediaStirStatus_t
{
	bool	enabled;
	bool	poolAllocated;
	int		activeTiles;
	int		maxTiles;
	int		vramBytes;
	float	maxPeak;
};
static mediaStirStatus_t g_mediaStirStatus = {};

static void R_UpdateMediaStirStatus( bool poolAllocated, int activeTiles, float maxPeak )
{
	const int perStaging = ( int )( MAX_MEDIA_STIR_TILES * sizeof( uint32 ) );
	const int poolBytes = ( 64 * 64 * MAX_MEDIA_STIR_TILES * 4 )		// RG16F 2DArray (512 KiB)
						  + ( 64 * 64 * 4 )							// RG16F 2D scratch (16 KiB)
						  + ( MAX_MEDIA_STIR_TILES * ( int )sizeof( mediaStirTileGpu_t ) )
						  + ( MAX_MEDIA_STIR_EVENTS * 48 )
						  + perStaging
						  + ( NUM_FRAME_DATA * perStaging );
	g_mediaStirStatus.enabled = r_mediaStir.GetBool();
	g_mediaStirStatus.poolAllocated = poolAllocated;
	g_mediaStirStatus.activeTiles = activeTiles;
	g_mediaStirStatus.maxTiles = idMath::ClampInt( 0, MAX_MEDIA_STIR_TILES, r_mediaStirMaxTiles.GetInteger() );
	g_mediaStirStatus.vramBytes = poolAllocated ? poolBytes : 0;
	g_mediaStirStatus.maxPeak = maxPeak;
}

CONSOLE_COMMAND( mediaStirStatus, "WP-M2: print current GPU stir tile pool allocation, active tile count, and peak displacement", NULL )
{
	R_UpdateMediaStirStatus( g_mediaStirStatus.poolAllocated, g_mediaStirStatus.activeTiles, g_mediaStirStatus.maxPeak );
	common->Printf( "mediaStirStatus: enabled=%d pool=%s activeTiles=%d/%d vram=%d KiB (%d B) maxPeak=%.4f\n",
					g_mediaStirStatus.enabled ? 1 : 0,
					g_mediaStirStatus.poolAllocated ? "allocated" : "idle",
					g_mediaStirStatus.activeTiles,
					g_mediaStirStatus.maxTiles,
					g_mediaStirStatus.vramBytes / 1024,
					g_mediaStirStatus.vramBytes,
					g_mediaStirStatus.maxPeak );
}

float FroxelMediaLayers::SpanRule()
{
	return r_volumetricMediaSpanRule.GetBool() ? idMath::ClampFloat( 0.01f, 0.5f, r_volumetricMediaSpanSplit.GetFloat() ) : 0.0f;
}

// the store scale of the froxel volumes ( VolumetricFogPass.cpp FROXEL_STORE_SCALE ): the adapter's alone, the layers work in plain units
static const float LAYERS_STORE_SCALE = 1024.0f;
const float FroxelMediaLayers::MAX_FOOTPRINT = 64.0f;

// the layer kernel's constants ( froxel_media_layers.cs.hlsl froxelLayerConstants_t )
struct froxelLayerConstants_t
{
	idVec4	parms;		// x the view's volumes, y 1 where the plain pass ran first, z the store scale, w the largest vertical footprint
	idVec4	origin;		// xyz the dispatch's first column, row and slice, w the span rule ( M1c )
	idVec4	debug;		// M1c: x r_volumetricMediaDebug ( 2 density, 3 edge noise, 1 the samples' spans ), yzw 0
	idVec4	look;		// the look bite ( read by the look kernel alone ): x steps, y the tolerance scale, z the held detail, w 0 ( WP-B1, the field kernel: the blanket's index + 1 )
	idVec4	field;		// WP-B1b ( the field kernel alone ): x 1 = the blanket's fast forms ( r_fieldFogFast ), y 1 = a top noise's cut octaves held, z the cut height, w = WP-R5b eddy count
	idVec4	stir;		// WP-M2: x = active stir tile count (t9/t10), y = invTileSize (1/256), z = clearScale, w = speedClearScale
};
compile_time_assert( sizeof( froxelLayerConstants_t ) == 96 );
compile_time_assert( sizeof( billowMapConstants_t ) == 112 );

struct stirStepConstants_t
{
	idVec4	simParams;								// x = dt (seconds), y = decayRate, z = diffusion, w = numEvents
	idVec4	tileOriginParams[MAX_MEDIA_STIR_TILES];	// [activeIdx]: xy = tile world-space min corner, z = slice index, w = 1 if needs clear before step
};
compile_time_assert( MAX_MEDIA_STIR_TILES == 32 );
compile_time_assert( sizeof( stirStepConstants_t ) == 528 );

struct mediaStirEventGpu_t
{
	idVec4	originRadius;		// xyz = world origin, w = radius
	idVec4	velStrength;		// xyz = velocity / axis, w = signed strength
	uint32	typeFlags[4];		// x = fieldEventType_t, yzw = 0
};
compile_time_assert( sizeof( mediaStirEventGpu_t ) == 48 );

FroxelMediaLayers::FroxelMediaLayers()
	: device( NULL )
	, view( NULL )
	, running( false )
	, hold( false )
	, prevNum( 0 )
	, prevWorld( NULL )
	, spanSupported( false )
	, probeValid( false )
	, lookRunning( false )
	, fieldRunning( false )
	, baseInject( false )
	, billowsRunning( false )
	, billowMapHadDynamic( false )
	, billowMapLastEddyCount( 0 )
	, billowMapLastStirCount( 0 )
	, billowMapLastDrift( 0.0f )
	, billowMapLastZ( 0.0f )
	, billowParmsWritten( false )
	, billowsMade( false )
	, billowShaderIndex( -1 )
	, billowMapValid( false )
	, billowMapDirty( false )
	, billowMapSpacing( 0.0f )
	, billowMapBuilds( 0 )
	, billowCheckWait( 0 )
	, billowMapProbeWait( 0 )
	, billowCheckSpacing( 0.0f )
	, stirMade( false )
	, stirShaderIndex( -1 )
	, stirPeakWriteSlot( 0 )
	, activeSwirlCount( 0 )
	, activeStirCount( 0 )
	, stirStepped( false )
	, stirClearSerial( 0 )
	, nextStirEpoch( 0 )
	, uploadedViewDef( NULL )
	, uploadedFrame( -1 )
	, stirWorld( NULL )
{
	InvalidateInjectSets();
	memset( kernelSetKey, 0, sizeof( kernelSetKey ) );
	memset( billowMapSetKey, 0, sizeof( billowMapSetKey ) );
	memset( billowMapLastEddies, 0, sizeof( billowMapLastEddies ) );
	memset( stirSlots, 0, sizeof( stirSlots ) );
	memset( stirPeakReadbacks, 0, sizeof( stirPeakReadbacks ) );
	billowMapCorner[0] = billowMapCorner[1] = 0.0;		// lane L B2
	memset( &billowMapPending, 0, sizeof( billowMapPending ) );
	billowCheckCorner[0] = billowCheckCorner[1] = 0.0;
	for( int i = 0; i < 6; i++ )
	{
		billowMapNoise[i] = 0.0f;
		billowCheckNoise[i] = 0.0f;
	}
}

/*
========================
FroxelMediaLayers::Init

The layer kernel, its layout and pipeline, its constants and the view's two buffers ( volumes, layers ).
========================
*/
void FroxelMediaLayers::Init( nvrhi::IDevice* device_ )
{
	device = device_;
	const nvrhi::FormatSupport spanFormat = nvrhi::FormatSupport::Texture | nvrhi::FormatSupport::ShaderUavStore | nvrhi::FormatSupport::ShaderLoad;
	spanSupported = ( device->queryFormatSupport( nvrhi::Format::RG8_UNORM ) & spanFormat ) == spanFormat;
	const idList<shaderMacro_t> noMacros;
	shader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_media_layers", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	nvrhi::BindingLayoutDesc layoutDesc;
	layoutDesc.visibility = nvrhi::ShaderType::Compute;
	layoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 1 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 1 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 2 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 3 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 4 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 5 ),		// the look bite's keys ( the M1c kernel does not read it )
		nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 1 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 2 ),
		// WP-R3 ( H2 ): reserve compute sockets u3 / t8 / t9 / t10 cleanly ( bound to 1x1 dummies when idle; slice mask lives in froxel_slice_mask.cs.hlsl )
		nvrhi::BindingLayoutItem::Texture_UAV( 3 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 8 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 9 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 10 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 6 ),		// WP-B1b: the field kernel's depth and sky mask ( the other kernels do not read them )
		nvrhi::BindingLayoutItem::Texture_SRV( 7 )
	};
	layout = device->createBindingLayout( layoutDesc );

	nvrhi::TextureDesc dummyMaskDesc;
	dummyMaskDesc.dimension = nvrhi::TextureDimension::Texture2D;
	dummyMaskDesc.width = 1;
	dummyMaskDesc.height = 1;
	dummyMaskDesc.mipLevels = 1;
	dummyMaskDesc.format = nvrhi::Format::RGBA32_UINT;
	dummyMaskDesc.isUAV = true;
	dummyMaskDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
	dummyMaskDesc.keepInitialState = true;
	dummyMaskDesc.debugName = "Fog/MediaDummySliceMask";
	dummySliceMask = device->createTexture( dummyMaskDesc );

	nvrhi::BufferDesc dummySwirlDesc;
	dummySwirlDesc.byteSize = sizeof( swirlEddy_t );
	dummySwirlDesc.structStride = sizeof( swirlEddy_t );
	dummySwirlDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	dummySwirlDesc.keepInitialState = true;
	dummySwirlDesc.debugName = "Fog/MediaDummySwirl";
	dummySwirlEddies = device->createBuffer( dummySwirlDesc );

	nvrhi::TextureDesc dummyStirDesc;
	dummyStirDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
	dummyStirDesc.width = 1;
	dummyStirDesc.height = 1;
	dummyStirDesc.arraySize = 1;
	dummyStirDesc.mipLevels = 1;
	dummyStirDesc.format = nvrhi::Format::RG16_FLOAT;
	dummyStirDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	dummyStirDesc.keepInitialState = true;
	dummyStirDesc.debugName = "Fog/MediaDummyStir";
	dummyStirTiles = device->createTexture( dummyStirDesc );

	nvrhi::BufferDesc dummyStirMetaDesc;
	dummyStirMetaDesc.byteSize = sizeof( mediaStirTileGpu_t );
	dummyStirMetaDesc.structStride = sizeof( mediaStirTileGpu_t );
	dummyStirMetaDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	dummyStirMetaDesc.keepInitialState = true;
	dummyStirMetaDesc.debugName = "Fog/MediaDummyStirMeta";
	dummyStirTileMeta = device->createBuffer( dummyStirMetaDesc );
	if( shader && layout )
	{
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { layout };
		pipelineDesc.CS = shader;
		pipeline = R_CreateComputePipelineTimed( device, pipelineDesc );
	}
	// the look bite: the kernel with its options, on the same layout
	lookShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_media_layers_look", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( lookShader && layout )
	{
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { layout };
		pipelineDesc.CS = lookShader;
		lookPipeline = R_CreateComputePipelineTimed( device, pipelineDesc );
	}
	if( !lookPipeline )
	{
		common->Warning( "VolumetricFogPass: the placed volumes' look kernel could not be made: the look options are ignored" );
	}
	// WP-B1: the kernel for fog placements ( froxel_media_layers_field.cs ), on the same layout
	fieldShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_media_layers_field", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT ) );
	if( fieldShader && layout )
	{
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { layout };
		pipelineDesc.CS = fieldShader;
		fieldPipeline = R_CreateComputePipelineTimed( device, pipelineDesc );
	}
	if( !fieldPipeline )
	{
		common->Warning( "VolumetricFogPass: the fog placements' kernel could not be made: placements draw with the look kernel ( no surface solve, no innermost rule, no blanket )" );
	}
	// lane L B2 ( the billows rebuilt, the owner's ruling 37 ): the billows' kernels and buffers are made on the first view whose billows run
	// ( InitBillows; the B2 review: not at every fog pass's making ); here only the 1 x 1 stand-in for t23, a 2D texture of the map's format
	// that the self-shadow forms' sets name until the map is made ( the forms without the billows do not declare t23 )
	nvrhi::TextureDesc noneDesc;
	noneDesc.dimension = nvrhi::TextureDimension::Texture2D;
	noneDesc.width = 1;
	noneDesc.height = 1;
	noneDesc.mipLevels = 1;
	noneDesc.format = nvrhi::Format::RGBA16_FLOAT;
	noneDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	noneDesc.keepInitialState = true;
	noneDesc.debugName = "Fog/MediaBillowMapNone";
	billowMapNone = device->createTexture( noneDesc );
	if( !billowMapNone )
	{
		common->Warning( "VolumetricFogPass: the stand-in for the map of the mist's top could not be made: the placements' self-shadow is off" );
	}
	nvrhi::BufferDesc lookDesc;
	lookDesc.byteSize = 2 * ( MAX_MEDIA_VIEW_VOLUMES + 1 ) * MAX_MEDIA_LAYERS * sizeof( idVec4 );		// WP-B1: and the blanket
	lookDesc.structStride = sizeof( idVec4 );
	lookDesc.debugName = "Fog/MediaLayerLook";
	lookDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	lookDesc.keepInitialState = true;
	layerLook = device->createBuffer( lookDesc );

	nvrhi::BufferDesc constantDesc;
	constantDesc.byteSize = sizeof( froxelLayerConstants_t );
	constantDesc.debugName = "Fog/LayerConstants";
	constantDesc.isConstantBuffer = true;
	constantDesc.isVolatile = true;
	constantDesc.maxVersions = c_MaxRenderPassConstantBufferVersions;
	constants = device->createBuffer( constantDesc );

	nvrhi::BufferDesc volumeDesc;
	volumeDesc.byteSize = ( MAX_MEDIA_VIEW_VOLUMES + 1 ) * sizeof( mediaGpuVolume_t );		// WP-B1: and the blanket
	volumeDesc.structStride = sizeof( mediaGpuVolume_t );
	volumeDesc.debugName = "Fog/MediaVolumes";
	volumeDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	volumeDesc.keepInitialState = true;
	volumes = device->createBuffer( volumeDesc );
	nvrhi::BufferDesc layerDesc;
	layerDesc.byteSize = ( MAX_MEDIA_VIEW_VOLUMES + 1 ) * MAX_MEDIA_LAYERS * sizeof( mediaGpuLayer_t );
	layerDesc.structStride = sizeof( mediaGpuLayer_t );
	layerDesc.debugName = "Fog/MediaLayers";
	layerDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	layerDesc.keepInitialState = true;
	layers = device->createBuffer( layerDesc );
	nvrhi::BufferDesc elementDesc;
	elementDesc.byteSize = ( MAX_MEDIA_ELEMENTS + MAX_MEDIA_VIEW_VOLUMES + 1 ) * sizeof( mediaGpuElement_t );
	elementDesc.structStride = sizeof( mediaGpuElement_t );
	elementDesc.debugName = "Fog/MediaElements";
	elementDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	elementDesc.keepInitialState = true;
	elements = device->createBuffer( elementDesc );
	if( !pipeline || !spanSupported )
	{
		common->Warning( "VolumetricFogPass: the placed volumes' media pass could not be made%s: no placed volume is drawn", spanSupported ? "" : " ( R8G8_UNORM storage images are not supported )" );
		pipeline = nullptr;
	}
}

/*
========================
FroxelMediaLayers::InitInject

The inject's span forms on the inject's own layout plus t17, the span volume ( one call for the plain layout, one for
the glow layout ). shaders: the forms without and with clear air.
========================
*/
// the self-shadow form's suffix and macros: clear air ( c ), glow ( g ) and compute wave ops ( w )
static const char* R_ShadowFormName( int c, int g, int w, idList<shaderMacro_t>& macros )
{
	macros = g
		? idList<shaderMacro_t>( { { "FROXEL_CLEAR_AIR", c ? "1" : "0" }, { "USE_GLOW", "1" }, { "USE_WAVE_OPS", w ? "1" : "0" } } )
		: idList<shaderMacro_t>( { { "FROXEL_CLEAR_AIR", c ? "1" : "0" }, { "USE_WAVE_OPS", w ? "1" : "0" } } );
	if( w )
	{
		return g ? ( c ? "_clearAir_glow_wave" : "_glow_wave" ) : ( c ? "_clearAir_wave" : "_wave" );
	}
	return g ? ( c ? "_clearAir_glow" : "_glow" ) : ( c ? "_clearAir" : "" );
}

void FroxelMediaLayers::InitInject( const nvrhi::BindingLayoutDesc& injectLayout, nvrhi::IShader* const shaders[2][2], bool glow )
{
	nvrhi::BindingLayoutDesc desc = injectLayout;
	desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 17 ) );
	desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 18 ) );		// M1c
	const int g = glow ? 1 : 0;
	injectLayouts[g] = device->createBindingLayout( desc );
	for( int c = 0; c < 2; c++ )
	{
		for( int w = 0; w < 2; w++ )
		{
			injectPipelines[c][g][w] = nullptr;
			if( injectLayouts[g] && shaders[c][w] )
			{
				nvrhi::ComputePipelineDesc pipelineDesc;
				pipelineDesc.bindingLayouts = { injectLayouts[g] };
				pipelineDesc.CS = shaders[c][w];
				injectPipelines[c][g][w] = R_CreateComputePipelineTimed( device, pipelineDesc );
			}
		}
	}
	// the look bite: the self-shadow forms ( froxel_inject_shadow.cs.hlsl ) on this layout and the volumes, layers, look keys, elements
	desc.bindings.push_back( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 19 ) );
	desc.bindings.push_back( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 20 ) );
	desc.bindings.push_back( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 21 ) );
	desc.bindings.push_back( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 22 ) );
	desc.bindings.push_back( nvrhi::BindingLayoutItem::Texture_SRV( 23 ) );		// lane L S1 / B2: the map of the mist's top ( the billows' forms alone read it )
	desc.bindings.push_back( nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 24 ) );		// lane L B2: the map's placement ( the billows' forms alone )
	shadowLayouts[g] = device->createBindingLayout( desc );
	for( int c = 0; c < 2; c++ )
	{
		for( int w = 0; w < 2; w++ )
		{
			idList<shaderMacro_t> macros;
			const char* suffix = R_ShadowFormName( c, g, w, macros );
			nvrhi::ShaderHandle shader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject_shadow", SHADER_STAGE_COMPUTE, suffix, macros, true, LAYOUT_DRAW_VERT ) );
			shadowPipelines[c][g][w] = nullptr;
			shadowBillowPipelines[c][g][w] = nullptr;		// lane L B2: made by InitBillows when the billows first run
			if( shadowLayouts[g] && shader )
			{
				nvrhi::ComputePipelineDesc pipelineDesc;
				pipelineDesc.bindingLayouts = { shadowLayouts[g] };
				pipelineDesc.CS = shader;
				shadowPipelines[c][g][w] = R_CreateComputePipelineTimed( device, pipelineDesc );
			}
		}
	}
}

bool FroxelMediaLayers::ShadowForms() const
{
	return r_volumetricMediaSelfShadow.GetBool() && running && view != NULL && shadowPipelines[0][0][0] != nullptr && billowMapNone != nullptr;
}

/*
========================
FroxelMediaLayers::InitBillows

Lane L B2 ( the review's fixes ): the billows' kernels and buffers, made on the first view whose billows run rather than at every fog pass's
making: the map kernel ( froxel_billow_map.cs ), its layout and constants, the map's placement ( Fog/MediaBillowParms, the self-shadow
forms' t24 ) and a billows' twin of every self-shadow form there is ( froxel_inject_shadow_billows.cs, the same layouts; the glow forms'
only where the glow forms were made ). Made again after reloadShaders: the shaders are looked up by their indices every view, and a new
handle drops the kernels and the map ( the rest of the fog pass keeps the shaders it was made with until vid_restart or a map load ).
False where they cannot be made ( warned once ).
========================
*/
bool FroxelMediaLayers::InitBillows()
{
	if( billowsMade && billowShaderIndex >= 0 && renderProgManager.GetShader( billowShaderIndex ).Get() != billowMapShader.Get() )
	{
		ReleaseBillows();		// reloadShaders: the kernels of the old shaders go, and the map they made
	}
	if( billowsMade )
	{
		return BillowForms();
	}
	billowsMade = true;
	const idList<shaderMacro_t> noMacros;
	billowShaderIndex = renderProgManager.FindShader( "builtin/volumetrics/froxel_billow_map", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT );
	billowMapShader = ( billowShaderIndex >= 0 ) ? renderProgManager.GetShader( billowShaderIndex ) : nvrhi::ShaderHandle();
	nvrhi::BindingLayoutDesc mapLayoutDesc;
	mapLayoutDesc.visibility = nvrhi::ShaderType::Compute;
	mapLayoutDesc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 8 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 9 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 10 )
	};
	billowMapLayout = device->createBindingLayout( mapLayoutDesc );
	if( billowMapShader && billowMapLayout )
	{
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.bindingLayouts = { billowMapLayout };
		pipelineDesc.CS = billowMapShader;
		billowMapPipeline = R_CreateComputePipelineTimed( device, pipelineDesc );
	}
	nvrhi::BufferDesc mapConstantDesc;
	mapConstantDesc.byteSize = sizeof( billowMapConstants_t );
	mapConstantDesc.debugName = "Fog/MediaBillowMapConstants";
	mapConstantDesc.isConstantBuffer = true;
	mapConstantDesc.isVolatile = true;
	mapConstantDesc.maxVersions = c_MaxRenderPassConstantBufferVersions;
	billowMapConstants = device->createBuffer( mapConstantDesc );
	nvrhi::BufferDesc parmsDesc;
	parmsDesc.byteSize = 3 * sizeof( idVec4 );
	parmsDesc.structStride = sizeof( idVec4 );
	parmsDesc.debugName = "Fog/MediaBillowParms";
	parmsDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	parmsDesc.keepInitialState = true;
	billowParms = device->createBuffer( parmsDesc );
	billowParmsWritten = false;
	for( int g = 0; g < 2; g++ )
	{
		for( int c = 0; c < 2; c++ )
		{
			for( int w = 0; w < 2; w++ )
			{
				shadowBillowPipelines[c][g][w] = nullptr;
				if( !shadowLayouts[g] || !shadowPipelines[c][g][w] )
				{
					continue;
				}
				idList<shaderMacro_t> macros;
				const char* suffix = R_ShadowFormName( c, g, w, macros );
				nvrhi::ShaderHandle billowShader = renderProgManager.GetShader( renderProgManager.FindShader( "builtin/volumetrics/froxel_inject_shadow_billows", SHADER_STAGE_COMPUTE, suffix, macros, true, LAYOUT_DRAW_VERT ) );
				if( billowShader )
				{
					nvrhi::ComputePipelineDesc pipelineDesc;
					pipelineDesc.bindingLayouts = { shadowLayouts[g] };
					pipelineDesc.CS = billowShader;
					shadowBillowPipelines[c][g][w] = R_CreateComputePipelineTimed( device, pipelineDesc );
				}
			}
		}
	}
	InvalidateShadowSets();		// made again naming the placement ( t24 )
	const bool made = BillowForms();
	if( !made )
	{
		// the B2 fix review ( Carbon 6.3 ): what was made goes; billowsMade stays, so that this is not tried again every view ( until a
		// reloadShaders: the map kernel's handle is kept for that test )
		ReleaseBillowKernels();
		common->Warning( "VolumetricFogPass: the billows' kernels could not be made: the billows are not shaded ( r_fieldFogBillows )" );
	}
	return made;
}

// lane L B2: the billows' kernels, buffers and map dropped ( reloadShaders ), made again by InitBillows
void FroxelMediaLayers::ReleaseBillows()
{
	ReleaseBillowMap();
	ReleaseBillowKernels();
	billowsMade = false;
	billowShaderIndex = -1;
	billowMapShader = nullptr;
}

// lane L B2: the billows' layout, pipelines and buffers ( not the map kernel's shader handle, InitBillows' reload test )
void FroxelMediaLayers::ReleaseBillowKernels()
{
	billowMapLayout = nullptr;
	billowMapPipeline = nullptr;
	billowMapConstants = nullptr;
	billowParms = nullptr;
	billowParmsWritten = false;
	for( int g = 0; g < 2; g++ )
	{
		for( int c = 0; c < 2; c++ )
		{
			for( int w = 0; w < 2; w++ )
			{
				shadowBillowPipelines[c][g][w] = nullptr;
			}
		}
	}
	InvalidateShadowSets();		// they name t24
}

// lane L B2: the map and its set dropped ( the volumes released, the switch back at 0, a view with no fog media, the kernels made again ),
// and the self-shadow sets that name it ( the B2 fix review, Carbon 2: a set keeps its texture alive ). fogBillowMap's copy is its own
// texture: a read under way finishes ( Carbon 4 )
void FroxelMediaLayers::ReleaseBillowMap()
{
	if( billowMap && r_fieldFogBillowsRemake.GetInteger() == 2 )
	{
		// the test of the release ( r_fieldFogBillowsRemake 2 ): one reference kept for NUM_FRAME_DATA + 1 fog views, then dropped and the
		// references left printed ( 0: the map is freed; more: something still holds it ) by BillowMapRead
		billowMapProbe = billowMap;
		billowMapProbeWait = ( int )NUM_FRAME_DATA + 1;
	}
	billowMap = nullptr;
	billowMapSet = nullptr;
	memset( billowMapSetKey, 0, sizeof( billowMapSetKey ) );
	billowMapHadDynamic = false;
	billowMapLastEddyCount = 0;
	billowMapLastStirCount = 0;
	billowMapLastDrift = 0.0f;
	billowMapLastZ = 0.0f;
	billowMapValid = false;
	billowMapDirty = false;
	InvalidateShadowSets();
}

bool FroxelMediaLayers::InitStirKernels()
{
	if( stirMade && stirShaderIndex >= 0 && renderProgManager.GetShader( stirShaderIndex ).Get() != stirShader.Get() )
	{
		ReleaseStirKernels();
	}
	if( stirMade )
	{
		return stirPipeline && stirLayout && stirConstants;
	}
	stirMade = true;
	const idList<shaderMacro_t> noMacros;
	stirShaderIndex = renderProgManager.FindShader( "builtin/volumetrics/froxel_media_stir", SHADER_STAGE_COMPUTE, "", noMacros, true, LAYOUT_DRAW_VERT );
	stirShader = ( stirShaderIndex >= 0 ) ? renderProgManager.GetShader( stirShaderIndex ) : nvrhi::ShaderHandle();

	nvrhi::BindingLayoutDesc desc;
	desc.visibility = nvrhi::ShaderType::Compute;
	desc.bindings =
	{
		nvrhi::BindingLayoutItem::VolatileConstantBuffer( 0 ),
		nvrhi::BindingLayoutItem::Texture_SRV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_SRV( 1 ),
		nvrhi::BindingLayoutItem::Texture_UAV( 0 ),
		nvrhi::BindingLayoutItem::StructuredBuffer_UAV( 1 )
	};
	stirLayout = device->createBindingLayout( desc );
	if( stirShader && stirLayout )
	{
		nvrhi::ComputePipelineDesc pDesc;
		pDesc.bindingLayouts = { stirLayout };
		pDesc.CS = stirShader;
		stirPipeline = R_CreateComputePipelineTimed( device, pDesc );
	}
	nvrhi::BufferDesc cDesc;
	cDesc.byteSize = sizeof( stirStepConstants_t );
	cDesc.debugName = "Fog/MediaStirConstants";
	cDesc.isConstantBuffer = true;
	cDesc.isVolatile = true;
	cDesc.maxVersions = Max( c_MaxRenderPassConstantBufferVersions, ( uint32 )( ( NUM_FRAME_DATA + 1 ) * 4 ) );
	stirConstants = device->createBuffer( cDesc );

	const bool ok = stirPipeline && stirLayout && stirConstants;
	if( !ok )
	{
		stirSet = nullptr;
		stirLayout = nullptr;
		stirPipeline = nullptr;
		stirConstants = nullptr;
		common->Warning( "VolumetricFogPass: froxel_media_stir kernel could not be created: r_mediaStir inactive" );
	}
	return ok;
}

void FroxelMediaLayers::ReleaseStirKernels()
{
	stirSet = nullptr;
	stirLayout = nullptr;
	stirPipeline = nullptr;
	stirConstants = nullptr;
	stirShader = nullptr;
	stirShaderIndex = -1;
	stirMade = false;
}

bool FroxelMediaLayers::EnsureStirPool()
{
	if( stirTiles && stirScratch && stirTileMeta && stirEventsBuf && stirPeakBuf )
	{
		bool stagingOk = true;
		for( int i = 0; i < STIR_PEAK_SLOTS; i++ )
		{
			stagingOk = stagingOk && ( bool )stirPeakStaging[i];
		}
		if( stagingOk )
		{
			return true;
		}
	}
	nvrhi::TextureDesc tilesDesc;
	tilesDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
	tilesDesc.width = 64;
	tilesDesc.height = 64;
	tilesDesc.arraySize = MAX_MEDIA_STIR_TILES;
	tilesDesc.mipLevels = 1;
	tilesDesc.format = nvrhi::Format::RG16_FLOAT;
	tilesDesc.isUAV = false;
	tilesDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	tilesDesc.keepInitialState = true;
	tilesDesc.debugName = "Fog/MediaStirTiles";
	stirTiles = device->createTexture( tilesDesc );

	nvrhi::TextureDesc scratchDesc;
	scratchDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
	scratchDesc.width = 64;
	scratchDesc.height = 64;
	scratchDesc.arraySize = MAX_MEDIA_STIR_TILES;
	scratchDesc.mipLevels = 1;
	scratchDesc.format = nvrhi::Format::RG16_FLOAT;
	scratchDesc.isUAV = true;
	scratchDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
	scratchDesc.keepInitialState = true;
	scratchDesc.debugName = "Fog/MediaStirScratch";
	stirScratch = device->createTexture( scratchDesc );

	nvrhi::BufferDesc metaDesc;
	metaDesc.byteSize = MAX_MEDIA_STIR_TILES * sizeof( mediaStirTileGpu_t );
	metaDesc.structStride = sizeof( mediaStirTileGpu_t );
	metaDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	metaDesc.keepInitialState = true;
	metaDesc.debugName = "Fog/MediaStirTileMeta";
	stirTileMeta = device->createBuffer( metaDesc );

	nvrhi::BufferDesc evDesc;
	evDesc.byteSize = MAX_MEDIA_STIR_EVENTS * sizeof( mediaStirEventGpu_t );
	evDesc.structStride = sizeof( mediaStirEventGpu_t );
	evDesc.initialState = nvrhi::ResourceStates::ShaderResource;
	evDesc.keepInitialState = true;
	evDesc.debugName = "Fog/MediaStirEvents";
	stirEventsBuf = device->createBuffer( evDesc );

	nvrhi::BufferDesc peakDesc;
	peakDesc.byteSize = MAX_MEDIA_STIR_TILES * sizeof( uint32 );
	peakDesc.structStride = sizeof( uint32 );
	peakDesc.canHaveUAVs = true;
	peakDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
	peakDesc.keepInitialState = true;
	peakDesc.debugName = "Fog/MediaStirPeaks";
	stirPeakBuf = device->createBuffer( peakDesc );

	nvrhi::BufferDesc stgDesc;
	stgDesc.byteSize = MAX_MEDIA_STIR_TILES * sizeof( uint32 );
	stgDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
	stgDesc.initialState = nvrhi::ResourceStates::CopyDest;
	stgDesc.keepInitialState = true;
	stgDesc.debugName = "Fog/MediaStirPeakStaging";
	bool ok = stirTiles && stirScratch && stirTileMeta && stirEventsBuf && stirPeakBuf;
	for( int i = 0; i < STIR_PEAK_SLOTS; i++ )
	{
		stirPeakStaging[i] = device->createBuffer( stgDesc );
		ok = ok && ( bool )stirPeakStaging[i];
	}
	if( !ok )
	{
		ReleaseStirPool();
		return false;
	}
	return true;
}

void FroxelMediaLayers::ReleaseStirPool()
{
	const bool hadPool = ( bool )stirTiles || ( bool )stirScratch || ( bool )stirTileMeta || ( bool )stirEventsBuf || ( bool )stirPeakBuf || activeStirCount > 0;
	stirSet = nullptr;
	stirTiles = nullptr;
	stirScratch = nullptr;
	stirTileMeta = nullptr;
	stirEventsBuf = nullptr;
	stirPeakBuf = nullptr;
	for( int i = 0; i < STIR_PEAK_SLOTS; i++ )
	{
		stirPeakStaging[i] = nullptr;
	}
	memset( stirSlots, 0, sizeof( stirSlots ) );
	memset( stirPeakReadbacks, 0, sizeof( stirPeakReadbacks ) );
	stirPeakWriteSlot = 0;
	activeStirCount = 0;
	stirStepped = false;
	if( hadPool )
	{
		kernelSet = nullptr;
		memset( kernelSetKey, 0, sizeof( kernelSetKey ) );
		billowMapSet = nullptr;
		memset( billowMapSetKey, 0, sizeof( billowMapSetKey ) );
	}
	R_UpdateMediaStirStatus( false, 0, 0.0f );
}

void FroxelMediaLayers::PollStirReadbacks()
{
	if( !device )
	{
		return;
	}
	float maxPeak = 0.0f;
	for( int i = 0; i < STIR_PEAK_SLOTS; i++ )
	{
		stirPeakReadback_t& rb = stirPeakReadbacks[i];
		if( !rb.pending || --rb.waitViews > 0 )
		{
			continue;
		}
		if( stirPeakStaging[i] )
		{
			const uint32* peaks = ( const uint32* )device->mapBuffer( stirPeakStaging[i], nvrhi::CpuAccessMode::Read );
			if( peaks != NULL )
			{
				for( int s = 0; s < MAX_MEDIA_STIR_TILES; s++ )
				{
					if( stirSlots[s].active && stirSlots[s].epoch == rb.tileEpoch[s] )
					{
						float peak = 0.0f;
						memcpy( &peak, &peaks[s], sizeof( float ) );
						stirSlots[s].lastPeak = ( peak == peak ) ? peak : 0.0f;
						stirSlots[s].hasPeak = true;
					}
				}
				device->unmapBuffer( stirPeakStaging[i] );
			}
		}
		rb.pending = false;
	}
	for( int s = 0; s < MAX_MEDIA_STIR_TILES; s++ )
	{
		if( stirSlots[s].active )
		{
			maxPeak = Max( maxPeak, stirSlots[s].lastPeak );
		}
	}
	R_UpdateMediaStirStatus( ( bool )stirTiles, activeStirCount, maxPeak );
}

void FroxelMediaLayers::UploadSwirlAndStepStir( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, const mediaView_t* mv, bool worldChanged )
{
	stirStepped = false;
	const bool mediaActive = ( mv != NULL && mv->numVolumes > 0 && pipeline != nullptr );
	const int numEddies = ( mediaActive && mv->swirlEddies != NULL && mv->numSwirlEddies > 0 ) ? Min( mv->numSwirlEddies, MAX_MEDIA_SWIRL_EDDIES ) : 0;
	activeSwirlCount = numEddies;
	if( numEddies > 0 )
	{
		if( !swirlEddies )
		{
			nvrhi::BufferDesc swirlDesc;
			swirlDesc.byteSize = MAX_MEDIA_SWIRL_EDDIES * sizeof( swirlEddy_t );
			swirlDesc.structStride = sizeof( swirlEddy_t );
			swirlDesc.initialState = nvrhi::ResourceStates::ShaderResource;
			swirlDesc.keepInitialState = true;
			swirlDesc.debugName = "Fog/MediaSwirlEddies";
			swirlEddies = device->createBuffer( swirlDesc );
		}
		if( swirlEddies )
		{
			commandList->writeBuffer( swirlEddies, mv->swirlEddies, numEddies * sizeof( swirlEddy_t ) );
		}
		else
		{
			activeSwirlCount = 0;
		}
	}
	else if( swirlEddies )
	{
		swirlEddies = nullptr;
		kernelSet = nullptr;
		memset( kernelSetKey, 0, sizeof( kernelSetKey ) );
		billowMapSet = nullptr;
		memset( billowMapSetKey, 0, sizeof( billowMapSetKey ) );
	}

	const int maxTiles = idMath::ClampInt( 0, MAX_MEDIA_STIR_TILES, r_mediaStirMaxTiles.GetInteger() );
	const int clearSerial = R_MediaStirClearSerial();
	if( !mediaActive || !r_mediaStir.GetBool() || maxTiles == 0 || clearSerial != stirClearSerial || worldChanged )
	{
		stirClearSerial = clearSerial;
		ReleaseStirPool();
		if( !mediaActive || !r_mediaStir.GetBool() || maxTiles == 0 )
		{
			return;
		}
	}

	// Auto-sleep quiescent tiles ONLY as game time advances (preserves g_stopTime 1 still-camera parity)
	if( mv->stirDt > 0.0f )
	{
		for( int s = 0; s < MAX_MEDIA_STIR_TILES; s++ )
		{
			stirTileSlot_t& slot = stirSlots[s];
			if( !slot.active )
			{
				continue;
			}
			if( slot.hasPeak )
			{
				if( slot.lastPeak < 0.05f )
				{
					slot.quietFrames++;
				}
				else
				{
					slot.quietFrames = 0;
				}
				slot.hasPeak = false;
				if( slot.quietFrames >= 2 )
				{
					slot.active = false;
					slot.needsClear = false;
				}
			}
		}
	}

	activeStirCount = 0;
	for( int s = 0; s < MAX_MEDIA_STIR_TILES; s++ )
	{
		if( stirSlots[s].active )
		{
			activeStirCount++;
		}
	}

	// Wake tiles covering incoming fieldEvents (never evict already-awake tiles when full)
	const int numEv = ( mv->fieldEvents != NULL && mv->numFieldEvents > 0 ) ? Min( mv->numFieldEvents, MAX_MEDIA_STIR_EVENTS ) : 0;
	for( int i = 0; i < numEv; i++ )
	{
		const renderFieldEvent_t& ev = mv->fieldEvents[i];
		const float r = Max( ev.radius, 1.0f );
		const int tx0 = ( int )floorf( ( ev.origin.x - r ) / 256.0f );
		const int tx1 = ( int )floorf( ( ev.origin.x + r ) / 256.0f );
		const int ty0 = ( int )floorf( ( ev.origin.y - r ) / 256.0f );
		const int ty1 = ( int )floorf( ( ev.origin.y + r ) / 256.0f );
		for( int ty = ty0; ty <= ty1; ty++ )
		{
			for( int tx = tx0; tx <= tx1; tx++ )
			{
				int match = -1;
				int freeIdx = -1;
				for( int s = 0; s < MAX_MEDIA_STIR_TILES; s++ )
				{
					if( stirSlots[s].active && stirSlots[s].tileX == tx && stirSlots[s].tileY == ty )
					{
						match = s;
						break;
					}
					if( !stirSlots[s].active && freeIdx < 0 )
					{
						freeIdx = s;
					}
				}
				if( match >= 0 )
				{
					stirSlots[match].epoch = ++nextStirEpoch;
					stirSlots[match].quietFrames = 0;
					stirSlots[match].hasPeak = false;
				}
				else if( freeIdx >= 0 && activeStirCount < maxTiles )
				{
					stirTileSlot_t& slot = stirSlots[freeIdx];
					slot.active = true;
					slot.needsClear = true;
					slot.hasPeak = false;
					slot.tileX = tx;
					slot.tileY = ty;
					slot.epoch = ++nextStirEpoch;
					slot.quietFrames = 0;
					slot.lastPeak = 0.0f;
					activeStirCount++;
				}
			}
		}
	}

	if( activeStirCount == 0 )
	{
		if( stirTiles )
		{
			ReleaseStirPool();
		}
		else
		{
			R_UpdateMediaStirStatus( false, 0, 0.0f );
		}
		return;
	}

	if( !InitStirKernels() || !EnsureStirPool() )
	{
		ReleaseStirPool();
		return;
	}

	bool anyNeedsClear = false;
	for( int s = 0; s < MAX_MEDIA_STIR_TILES && !anyNeedsClear; s++ )
	{
		anyNeedsClear = stirSlots[s].active && stirSlots[s].needsClear;
	}
	const bool shouldStep = ( numEv > 0 || mv->stirDt > 0.0f || anyNeedsClear );
	if( shouldStep )
	{
		if( numEv > 0 )
		{
			mediaStirEventGpu_t gpuEv[MAX_MEDIA_STIR_EVENTS];
			for( int i = 0; i < numEv; i++ )
			{
				const renderFieldEvent_t& src = mv->fieldEvents[i];
				gpuEv[i].originRadius.Set( src.origin.x, src.origin.y, src.origin.z, Max( src.radius, 1.0f ) );
				gpuEv[i].velStrength.Set( src.velocity.x, src.velocity.y, src.velocity.z, src.strength );
				gpuEv[i].typeFlags[0] = ( uint32 )src.type;
				gpuEv[i].typeFlags[1] = 0u;
				gpuEv[i].typeFlags[2] = 0u;
				gpuEv[i].typeFlags[3] = 0u;
			}
			commandList->writeBuffer( stirEventsBuf, gpuEv, ( size_t )numEv * sizeof( mediaStirEventGpu_t ) );
		}
		commandList->clearBufferUInt( stirPeakBuf, 0 );
		if( !stirSet )
		{
			nvrhi::BindingSetDesc setDesc;
			setDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, stirConstants ),
				nvrhi::BindingSetItem::Texture_SRV( 0, stirTiles ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 1, stirEventsBuf ),
				nvrhi::BindingSetItem::Texture_UAV( 0, stirScratch ),
				nvrhi::BindingSetItem::StructuredBuffer_UAV( 1, stirPeakBuf )
			};
			stirSet = device->createBindingSet( setDesc, stirLayout );
		}
		if( stirSet )
		{
			stirStepConstants_t sc;
			memset( &sc, 0, sizeof( sc ) );
			sc.simParams.Set( mv->stirDt, 1.6f, 6.0f, ( float )numEv );
			int activeSlices[MAX_MEDIA_STIR_TILES];
			int dispatchTiles = 0;
			for( int s = 0; s < MAX_MEDIA_STIR_TILES; s++ )
			{
				stirTileSlot_t& slot = stirSlots[s];
				if( !slot.active )
				{
					continue;
				}
				sc.tileOriginParams[dispatchTiles].Set( ( float )( slot.tileX * 256 ), ( float )( slot.tileY * 256 ), ( float )s, slot.needsClear ? 1.0f : 0.0f );
				activeSlices[dispatchTiles] = s;
				dispatchTiles++;
				slot.needsClear = false;
			}
			if( dispatchTiles > 0 )
			{
				commandList->writeBuffer( stirConstants, &sc, sizeof( sc ) );
				nvrhi::ComputeState state;
				state.pipeline = stirPipeline;
				state.bindings = { stirSet };
				commandList->setComputeState( state );
				commandList->dispatch( 8, 8, ( uint32 )dispatchTiles );

				// Batch all active slice transitions into a single barrier before copies and a single barrier after
				for( int i = 0; i < dispatchTiles; i++ )
				{
					const nvrhi::ArraySlice s = ( nvrhi::ArraySlice )activeSlices[i];
					commandList->setTextureState( stirScratch, nvrhi::TextureSubresourceSet( 0, 1, s, 1 ), nvrhi::ResourceStates::CopySource );
					commandList->setTextureState( stirTiles, nvrhi::TextureSubresourceSet( 0, 1, s, 1 ), nvrhi::ResourceStates::CopyDest );
				}
				commandList->commitBarriers();
				for( int i = 0; i < dispatchTiles; i++ )
				{
					nvrhi::TextureSlice slice;
					slice.arraySlice = ( nvrhi::ArraySlice )activeSlices[i];
					commandList->copyTexture( stirTiles, slice, stirScratch, slice );
				}
				for( int i = 0; i < dispatchTiles; i++ )
				{
					const nvrhi::ArraySlice s = ( nvrhi::ArraySlice )activeSlices[i];
					commandList->setTextureState( stirScratch, nvrhi::TextureSubresourceSet( 0, 1, s, 1 ), nvrhi::ResourceStates::UnorderedAccess );
					commandList->setTextureState( stirTiles, nvrhi::TextureSubresourceSet( 0, 1, s, 1 ), nvrhi::ResourceStates::ShaderResource );
				}
				commandList->commitBarriers();
			}
			stirPeakReadback_t& rb = stirPeakReadbacks[stirPeakWriteSlot];
			if( !rb.pending && stirPeakStaging[stirPeakWriteSlot] )
			{
				commandList->copyBuffer( stirPeakStaging[stirPeakWriteSlot], 0, stirPeakBuf, 0, MAX_MEDIA_STIR_TILES * sizeof( uint32 ) );
				rb.pending = true;
				rb.waitViews = ( int )NUM_FRAME_DATA + 1;
				for( int s = 0; s < MAX_MEDIA_STIR_TILES; s++ )
				{
					rb.tileEpoch[s] = stirSlots[s].active ? stirSlots[s].epoch : 0u;
				}
				stirPeakWriteSlot = ( stirPeakWriteSlot + 1 ) % STIR_PEAK_SLOTS;
			}
			stirStepped = true;
		}
	}

	mediaStirTileGpu_t metaOut[MAX_MEDIA_STIR_TILES];
	int compactCount = 0;
	float maxPeak = 0.0f;
	for( int s = 0; s < MAX_MEDIA_STIR_TILES && compactCount < activeStirCount; s++ )
	{
		if( !stirSlots[s].active )
		{
			continue;
		}
		metaOut[compactCount].relOriginInvSizeSlice.Set(
			( float )( ( double )( stirSlots[s].tileX * 256 ) - viewDef->renderOrigin.x ),
			( float )( ( double )( stirSlots[s].tileY * 256 ) - viewDef->renderOrigin.y ),
			1.0f / 256.0f,
			( float )s );
		maxPeak = Max( maxPeak, stirSlots[s].lastPeak );
		compactCount++;
	}
	if( compactCount > 0 )
	{
		commandList->writeBuffer( stirTileMeta, metaOut, ( size_t )compactCount * sizeof( mediaStirTileGpu_t ) );
	}
	R_UpdateMediaStirStatus( true, compactCount, maxPeak );
}

// lane L S1 / B2: the billows' kernels, every one the view may take: the map kernel and its buffers, and a billows' twin of every self-shadow
// form there is ( the glow forms' only where the glow forms were made )
bool FroxelMediaLayers::BillowForms() const
{
	for( int g = 0; g < 2; g++ )
	{
		for( int c = 0; c < 2; c++ )
		{
			for( int w = 0; w < 2; w++ )
			{
				if( shadowPipelines[c][g][w] != nullptr && shadowBillowPipelines[c][g][w] == nullptr )
				{
					return false;
				}
			}
		}
	}
	return billowMapPipeline != nullptr && billowMapConstants != nullptr && billowParms != nullptr && billowMapNone != nullptr;
}

float FroxelMediaLayers::ShadowVolumes() const
{
	return ShadowForms() ? ( float )view->numVolumes : 0.0f;
}

// lane L B2: the map of the mist's top, or the 1 x 1 stand-in of its format the kernels never read ( the forms without the billows do not
// declare t23; the billows' forms run only with the map ); both 2D ( the review: no 3D texture in the 2D slot )
nvrhi::ITexture* FroxelMediaLayers::BillowMapTexture() const
{
	return billowMap ? billowMap.Get() : billowMapNone.Get();
}

int FroxelMediaLayers::ViewVolumes( const viewDef_t* viewDef, bool fogMedia )
{
	if( !fogMedia || !r_volumetricMediaVolumes.GetBool() || viewDef == NULL || viewDef->mediaView == NULL )
	{
		return 0;
	}
	return viewDef->mediaView->numVolumes;
}

// the span volume: R8G8_UNORM, the media volume's size
bool FroxelMediaLayers::CheckSpan( nvrhi::ITexture* media )
{
	if( media == NULL || !spanSupported )
	{
		return false;
	}
	const nvrhi::TextureDesc& m = media->getDesc();
	if( span && span->getDesc().width == m.width && span->getDesc().height == m.height && span->getDesc().depth == m.depth )
	{
		return true;
	}
	nvrhi::TextureDesc desc;
	desc.dimension = nvrhi::TextureDimension::Texture3D;
	desc.width = m.width;
	desc.height = m.height;
	desc.depth = m.depth;
	desc.mipLevels = 1;
	desc.format = nvrhi::Format::RG8_UNORM;
	desc.isUAV = true;
	desc.initialState = nvrhi::ResourceStates::ShaderResource;
	desc.keepInitialState = true;
	desc.debugName = "Fog/MediaSpan";
	span = device->createTexture( desc );
	// M1c: the second sample's span, its share and the rule
	desc.format = nvrhi::Format::RGBA8_UNORM;
	desc.debugName = "Fog/MediaSpan2";
	span2 = device->createTexture( desc );
	if( !span || !span2 )
	{
		span = nullptr;		// Neon's second review: nothing kept where the span volumes cannot be made
		span2 = nullptr;
		return false;
	}
	return true;
}

/*
========================
FroxelMediaLayers::CheckBillowMap

Lane L B2 ( the billows rebuilt, the owner's ruling 37 ): the map of the map-wide mist's top for this view ( lanes/l/B2/DESIGN.md ). Its
texels hold the blanket's top noise at their centres in the noise's own plan coordinates q ( the field kernel's MediaLayerEdgeNoise: the
blanket's frame xy + its plan origin - the drift lane, so q is the world's xy less the drift ), cut at two texels ( every octave at the ruled
keys ): n - 0.5 and the gradient over the base frequency. The map is made when the billows first run, and again only when the eye's q has
moved BILLOW_MAP_MOVE texels from the map's centre, a noise key changes or its texture is new ( r_fieldFogBillowsRemake 1: every view, a
timing test ); its placement in the blanket's frame, the eye's plan position there and the reach ( BILLOW_MAP_REACH texels round the eye,
which the map covers through the whole cycle ) are written where they change ( the frame is recentred on the render origin; the drift and
the eye move them ). Here in Begin the view's key and placement are settled; BuildBillowMap makes the map inside the fog's media zone ( its
time counts in Fog_Media ), before the inject. Released with the span volumes and when the switch goes back to 0. False where the view's
billows cannot run: the forms without the billows then run, as with the switch at 0.
========================
*/
bool FroxelMediaLayers::CheckBillowMap( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, const mediaView_t* mv )
{
	billowMapDirty = false;
	const int l = R_MediaBlanketBillowLayer( mv );
	if( l < 0 || viewDef == NULL || !InitBillows() )
	{
		return false;
	}
	const mediaGpuLayer_t& L = mv->layers[l];
	// the noise the field kernel draws the top with ( MediaLayerEdgeNoise's slot: kind ( type, 0, octaves, metric ), shape ( frequency, gain ),
	// the seed MediaLayerSeed ); edge.w is the seed's key
	const float noise[6] = { L.noise3.x, L.noise3.y, L.noise3.z, L.noise3.w, L.edge.z, L.edge.w };
	const int octaves = idMath::ClampInt( 1, 8, ( int )L.noise3.y );
	const double finest = ( 1.0 / ( double )L.edge.z ) / ( double )( 1 << ( octaves - 1 ) );		// the finest cell, units
	const float spacing = ( float )Min( Max( floor( finest / 6.0 + 0.5 ), 1.0 ), 32.0 );		// whole units, clamped before the cast ( the review )
	// the cell the fade measures the run against: the finest the map holds ( octaves under two texels are cut: Neon's design read )
	const double cell = Max( finest, 2.0 * ( double )spacing );
	const double half = 0.5 * BILLOW_MAP_SIZE * ( double )spacing;
	const double drift = ( double )L.info.w;
	const double eyeQ[2] = { viewDef->renderView.vieworg.x - drift, viewDef->renderView.vieworg.y };		// the eye, not the render origin ( r_cameraRelative 0 )
	nvrhi::IBuffer* const swirlBuf = ( activeSwirlCount > 0 && swirlEddies ) ? swirlEddies.Get() : dummySwirlEddies.Get();
	nvrhi::ITexture* const stirTex = ( activeStirCount > 0 && stirTiles ) ? stirTiles.Get() : dummyStirTiles.Get();
	nvrhi::IBuffer* const stirMetaBuf = ( activeStirCount > 0 && stirTileMeta ) ? stirTileMeta.Get() : dummyStirTileMeta.Get();
	if( !swirlBuf || !stirTex || !stirMetaBuf )
	{
		return false;
	}
	const float blanketZRel = L.shape.w * ( 2.0f * L.span.y - 1.0f ) - mv->volumes[mv->blanket].frame[2].w;
	const float blanketZWorld = ( float )( ( double )blanketZRel + viewDef->renderOrigin.z );
	const bool dynamicActive = ( activeSwirlCount > 0 || activeStirCount > 0 );
	const float driftThresh = 0.25f * spacing;
	bool dynamicChanged = ( dynamicActive != billowMapHadDynamic )
						  || stirStepped
						  || ( activeSwirlCount != billowMapLastEddyCount )
						  || ( activeStirCount != billowMapLastStirCount )
						  || ( dynamicActive && ( fabsf( L.info.w - billowMapLastDrift ) > driftThresh || fabsf( blanketZWorld - billowMapLastZ ) > 1e-4f ) );
	if( !dynamicChanged && activeSwirlCount > 0 && mv->swirlEddiesWorld != NULL )
	{
		dynamicChanged = memcmp( mv->swirlEddiesWorld, billowMapLastEddies, ( size_t )activeSwirlCount * sizeof( swirlEddy_t ) ) != 0;
	}
	bool remake = !billowMapValid || !billowMap || !billowMapSet || spacing != billowMapSpacing || memcmp( noise, billowMapNoise, sizeof( noise ) ) != 0 || dynamicChanged || r_fieldFogBillowsRemake.GetInteger() == 1;
	for( int i = 0; i < 2 && !remake; i++ )
	{
		remake = fabs( eyeQ[i] - ( billowMapCorner[i] + half ) ) > BILLOW_MAP_MOVE * ( double )spacing;
	}
	if( remake )
	{
		if( !billowMap )
		{
			nvrhi::TextureDesc desc;
			desc.dimension = nvrhi::TextureDimension::Texture2D;
			desc.width = BILLOW_MAP_SIZE;
			desc.height = BILLOW_MAP_SIZE;
			desc.mipLevels = 1;
			desc.format = nvrhi::Format::RGBA16_FLOAT;
			desc.isUAV = true;
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			desc.debugName = "Fog/MediaBillowMap";
			billowMap = device->createTexture( desc );
			billowMapSet = nullptr;
			memset( billowMapSetKey, 0, sizeof( billowMapSetKey ) );
			if( !billowMap )
			{
				billowMapValid = false;
				return false;
			}
		}
		nvrhi::IResource* const bKey[4] = { billowMap.Get(), swirlBuf, stirTex, stirMetaBuf };
		if( !billowMapSet || memcmp( bKey, billowMapSetKey, sizeof( bKey ) ) != 0 )
		{
			nvrhi::BindingSetDesc setDesc;
			setDesc.bindings =
			{
				nvrhi::BindingSetItem::ConstantBuffer( 0, billowMapConstants ),
				nvrhi::BindingSetItem::Texture_UAV( 0, billowMap ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 8, swirlBuf ),
				nvrhi::BindingSetItem::Texture_SRV( 9, stirTex ),
				nvrhi::BindingSetItem::StructuredBuffer_SRV( 10, stirMetaBuf )
			};
			billowMapSet = device->createBindingSet( setDesc, billowMapLayout );
			if( !billowMapSet )
			{
				billowMapValid = false;
				return false;
			}
			memcpy( billowMapSetKey, bKey, sizeof( bKey ) );
		}
		// centred on the eye's q snapped to a whole texel: a multiple of the spacing, whole units, rounded to float once so that the map kernel
		// and the placement take the same corner ( the review; exact in float up to 2^24 )
		for( int i = 0; i < 2; i++ )
		{
			billowMapCorner[i] = ( double )( float )( floor( eyeQ[i] / spacing + 0.5 ) * spacing - half );
		}
		billowMapSpacing = spacing;
		memcpy( billowMapNoise, noise, sizeof( noise ) );
		billowMapConstants_t& c = billowMapPending;
		c.corner.Set( ( float )billowMapCorner[0], ( float )billowMapCorner[1], spacing, ( float )BILLOW_MAP_SIZE );
		c.kind.Set( L.noise3.x, 0.0f, L.noise3.y, L.noise3.w );
		c.shape.Set( L.edge.z, L.noise3.z, 0.0f, 0.0f );
		c.cut.Set( 2.0f * spacing, 0.0f, 0.0f, 0.0f );
		c.seed[0] = ( uint32 )Max( L.edge.w, 0.0f ) * 131u + 7u;		// MediaLayerSeed
		c.seed[1] = c.seed[2] = c.seed[3] = 0;
		c.swirlStir.Set( ( float )activeSwirlCount, ( float )activeStirCount, L.info.w, 0.12f );
		c.relOrigin.Set( ( float )viewDef->renderOrigin.x, ( float )viewDef->renderOrigin.y, blanketZRel, 0.025f );
		billowMapHadDynamic = dynamicActive;
		billowMapLastEddyCount = activeSwirlCount;
		billowMapLastStirCount = activeStirCount;
		billowMapLastDrift = L.info.w;
		billowMapLastZ = blanketZWorld;
		if( activeSwirlCount > 0 && mv->swirlEddiesWorld != NULL )
		{
			memcpy( billowMapLastEddies, mv->swirlEddiesWorld, ( size_t )activeSwirlCount * sizeof( swirlEddy_t ) );
		}
		billowMapDirty = true;
		billowMapValid = false;		// until BuildBillowMap has made it ( a view that never reaches it makes it again )
		if( r_fieldFogBillowsRemake.GetInteger() == 2 )
		{
			common->Printf( "billow map made: eye q ( %.2f %.2f ), corner q ( %.1f %.1f ), spacing %.0f\n", eyeQ[0], eyeQ[1], billowMapCorner[0], billowMapCorner[1], spacing );
		}
	}
	// the placement in the blanket's frame this view: its xy is q less the plan origin plus the drift ( the field kernel's offset, its float
	// lanes as the GPU takes them ), so the map's corner sits at q_corner - blanketPlan + ( drift, 0 ), worked in double; the eye's plan
	// position in the same frame and the reach round it ( the B2 fix: the plane's fade is the eye's, not the map border's ). Written only
	// where it changed ( the review )
	idVec4 parms[3];
	parms[0].Set( ( float )( billowMapCorner[0] - ( double )mv->blanketPlan.x + drift ), ( float )( billowMapCorner[1] - ( double )mv->blanketPlan.y ),
				  1.0f / spacing, ( float )BILLOW_MAP_SIZE );
	parms[1].Set( ( float )( l + 1 ), BILLOW_RELIEF_SHARE[octaves - 1], ( float )cell, BILLOW_MAP_EDGE * spacing );
	parms[2].Set( ( float )( viewDef->renderView.vieworg.x - ( double )mv->blanketPlan.x ), ( float )( viewDef->renderView.vieworg.y - ( double )mv->blanketPlan.y ),
				  ( float )BILLOW_MAP_REACH * spacing, 0.0f );
	if( !billowParmsWritten || memcmp( parms, billowParmsLast, sizeof( parms ) ) != 0 )
	{
		commandList->writeBuffer( billowParms, parms, sizeof( parms ) );
		memcpy( billowParmsLast, parms, sizeof( parms ) );
		billowParmsWritten = true;
	}
	return true;
}

/*
========================
FroxelMediaLayers::BuildBillowMap

Lane L B2: in the fog's media zone, before the inject: the map made where CheckBillowMap found it stale, then fogBillowMap's copy or read.
========================
*/
void FroxelMediaLayers::BuildBillowMap( nvrhi::ICommandList* commandList )
{
	if( !billowsRunning )
	{
		return;
	}
	if( billowMapDirty )
	{
		commandList->writeBuffer( billowMapConstants, &billowMapPending, sizeof( billowMapPending ) );
		nvrhi::ComputeState state;
		state.pipeline = billowMapPipeline;
		state.bindings = { billowMapSet };
		commandList->setComputeState( state );
		commandList->dispatch( ( BILLOW_MAP_SIZE + 7 ) / 8, ( BILLOW_MAP_SIZE + 7 ) / 8, 1 );
		billowMapDirty = false;
		billowMapValid = true;
		billowMapBuilds++;
	}
	BillowMapCopy( commandList );
}

/*
========================
FroxelMediaLayers::BillowMapRead

Lane L B2: the console check fogBillowMap. The map is copied to a staging texture in the billows' view after the request ( BillowMapCopy ),
read NUM_FRAME_DATA fog views later ( BillowMapRead, at the top of the fog pass's Render, before its early returns: the review ) and compared
with the CPU twin's noise ( R_MediaTopNoiseGrad: ML_SlotNoiseGrad in double, the map's cut width ) at 4,096 texels' q: the map kernel's
addressing, its noise, its stored form ( n - 0.5, the gradient over the base frequency ) and the half precision. Thresholds: n within 1e-3,
the gradient within 1e-3 of the base frequency. The staging texture is released after the read.
========================
*/
void FroxelMediaLayers::BillowMapRead()
{
	PollStirReadbacks();
	if( billowMapProbe && --billowMapProbeWait <= 0 )
	{
		const unsigned long left = billowMapProbe.Reset();
		common->Printf( "billow map released %d fog views ago: %lu other references left: %s\n", ( int )NUM_FRAME_DATA + 1, left, left == 0 ? "freed" : "STILL HELD" );
	}
	// fog views, each of a frame whose commands were handed to the GPU after the copy's ( fogProbe's count; not tr.frameCount, which a
	// screenshot moves without a submission: the review )
	if( billowCheckWait <= 0 || --billowCheckWait > 0 )
	{
		return;
	}
	if( !billowCheckStaging )
	{
		return;
	}
	{
		size_t rowPitch = 0;
		const byte* data = ( const byte* )device->mapStagingTexture( billowCheckStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch );
		if( data == NULL )
		{
			common->Printf( "fogBillowMap: the map could not be read back: NOT RUN\n" );
			billowCheckStaging = nullptr;
			return;
		}
		const double kind[4] = { billowCheckNoise[0], 0.0, billowCheckNoise[1], billowCheckNoise[3] };
		const double shape[4] = { billowCheckNoise[4], billowCheckNoise[2], 0.0, 0.0 };
		const uint32 seed = ( uint32 )Max( billowCheckNoise[5], 0.0f ) * 131u + 7u;
		const double f0 = Max( ( double )billowCheckNoise[4], 1e-12 );
		double worstN = 0.0, worstG = 0.0, sumN = 0.0;
		double range[4] = { 1e30, -1e30, 1e30, -1e30 };		// the map's n and the twin's over the samples ( a flat map would pass a flat twin )
		int over = 0, worstI = -1, worstJ = -1;
		const int samples = 4096;
		for( int s = 0; s < samples; s++ )
		{
			// the texels by a multiplicative hash of the sample's number ( idRandom's few low bits cycled over too few texels here )
			const uint32 h = ( uint32 )( s + 1 ) * 2654435761u;
			const int i = ( int )( ( h >> 7 ) % ( uint32 )BILLOW_MAP_SIZE );
			const int j = ( int )( ( h >> 19 ) % ( uint32 )BILLOW_MAP_SIZE );
			const halfFloat_t* texel = ( const halfFloat_t* )( data + j * rowPitch ) + 4 * i;
			// the stored form back to n and the gradient per unit
			const double gpu[3] = { F16toF32( texel[0] ) + 0.5, F16toF32( texel[1] ) * f0, F16toF32( texel[2] ) * f0 };
			double n, gx, gy;
			// q as the map kernel works it, in float ( Neon's review: past 2^23 units the kernel's half texel rounds away )
			const double qx = ( double )( ( float )billowCheckCorner[0] + ( ( float )i + 0.5f ) * billowCheckSpacing );
			const double qy = ( double )( ( float )billowCheckCorner[1] + ( ( float )j + 0.5f ) * billowCheckSpacing );
			R_MediaTopNoiseGrad( kind, shape, qx, qy, seed,
								 2.0 * billowCheckSpacing, n, gx, gy );
			const double eN = fabs( gpu[0] - n );
			const double eG = Max( fabs( gpu[1] - gx ), fabs( gpu[2] - gy ) ) / f0;
			sumN += eN;
			range[0] = Min( range[0], gpu[0] );
			range[1] = Max( range[1], gpu[0] );
			range[2] = Min( range[2], n );
			range[3] = Max( range[3], n );
			if( s < 2 )
			{
				common->Printf( "fogBillowMap: texel ( %d, %d ) at q ( %.1f %.1f ): gpu n %.6f g ( %.6g %.6g ), twin n %.6f g ( %.6g %.6g )\n", i, j,
								qx, qy, gpu[0], gpu[1], gpu[2], n, gx, gy );
			}
			if( eN > worstN || eN != eN )
			{
				worstI = i;
				worstJ = j;
			}
			worstN = Max( worstN, ( eN != eN ) ? 1e30 : eN );
			worstG = Max( worstG, ( eG != eG ) ? 1e30 : eG );
			if( !( eN <= 1e-3 ) || !( eG <= 1e-3 ) )
			{
				if( over < 8 )
				{
					common->Printf( "fogBillowMap: texel ( %d, %d ): gpu n %.6f g ( %.6g %.6g ), twin n %.6f g ( %.6g %.6g )\n", i, j, gpu[0], gpu[1], gpu[2], n, gx, gy );
				}
				over++;
			}
		}
		device->unmapStagingTexture( billowCheckStaging );
		billowCheckStaging = nullptr;		// the review: not held after the read
		// a map that does not follow the noise fails too: its n must span the twin's where the twin's spans more than 0.1 ( the noise's
		// range is about 0.5 at 3 octaves; where the map's cut takes most of it, as at a noise scale between 2 and 2.5, the texels' match
		// alone decides: the review )
		const bool spans = !( range[3] - range[2] > 0.1 ) || range[1] - range[0] > 0.5 * ( range[3] - range[2] );
		common->Printf( "fogBillowMap: map made %d times; corner q ( %.1f %.1f ), spacing %.0f, %d texels a side; %d texels against the twin's noise: worst n %.3g ( texel %d %d ), mean n %.3g, worst gradient %.3g of the base frequency, %d over 1e-3; n spans %.4f .. %.4f on the map, %.4f .. %.4f in the twin: %s\n",
						billowMapBuilds, billowCheckCorner[0], billowCheckCorner[1], billowCheckSpacing, BILLOW_MAP_SIZE, samples, worstN, worstI, worstJ, sumN / samples, worstG, over,
						range[0], range[1], range[2], range[3], ( over == 0 && spans ) ? "PASS" : "FAIL" );
	}
}

// lane L B2 ( the review ): fogBillowMap's request answered and cleared in a fog view that cannot take it, as fogProbe's in clear air
void FroxelMediaLayers::BillowMapRequestNotRun( const char* why )
{
	if( billowMapCheckRequested )
	{
		billowMapCheckRequested = false;
		common->Printf( "fogBillowMap: %s: NOT RUN ( nothing to read )\n", why );
	}
}

// lane L B2: fogBillowMap's copy, in the billows' view after the request ( BuildBillowMap, after the map is made )
void FroxelMediaLayers::BillowMapCopy( nvrhi::ICommandList* commandList )
{
	if( billowMapCheckRequested && billowCheckWait == 0 && billowMapValid && billowMap )
	{
		billowMapCheckRequested = false;
		if( !billowCheckStaging )
		{
			nvrhi::TextureDesc desc = billowMap->getDesc();
			desc.isUAV = false;
			desc.debugName = "Fog/MediaBillowMapStaging";
			billowCheckStaging = device->createStagingTexture( desc, nvrhi::CpuAccessMode::Read );
		}
		if( !billowCheckStaging )
		{
			common->Printf( "fogBillowMap: no staging texture: NOT RUN\n" );
			return;
		}
		commandList->copyTexture( billowCheckStaging, nvrhi::TextureSlice(), billowMap, nvrhi::TextureSlice() );
		billowCheckCorner[0] = billowMapCorner[0];
		billowCheckCorner[1] = billowMapCorner[1];
		billowCheckSpacing = billowMapSpacing;
		memcpy( billowCheckNoise, billowMapNoise, sizeof( billowCheckNoise ) );
		billowCheckWait = ( int )NUM_FRAME_DATA;
		common->Printf( "fogBillowMap: the map copied ( made %d times so far ), read in %d fog views\n", billowMapBuilds, ( int )NUM_FRAME_DATA );
	}
}

/*
========================
FroxelMediaLayers::Begin

The moved boxes: a volume that came, went or whose padded bounds changed since the last fog view gives its last and
its present box ( an empty box where it had or has none ) in this view's relative frame, flag 1 in the min's w ( the span
forms test the slice's piece of the column's ray against it, and read no history inside it ). Past the buffer's room
one box pair holds everything: the whole view's history is not read for a frame.
========================
*/
void FroxelMediaLayers::Reset()
{
	BillowMapRequestNotRun( "the view has no fog media" );		// lane L B2 ( the review ): a request does not wait past a view that cannot take it
	if( billowMap )
	{
		ReleaseBillowMap();		// lane L B2 ( the fix review, Carbon 2 ): no map held through clear air ( made again when the billows run )
	}
	ReleaseStirPool();
	activeSwirlCount = 0;
	swirlEddies = nullptr;
	billowMapSet = nullptr;
	memset( billowMapSetKey, 0, sizeof( billowMapSetKey ) );
	kernelSet = nullptr;
	memset( kernelSetKey, 0, sizeof( kernelSetKey ) );
	lookRunning = false;
	fieldRunning = false;		// WP-B1
	billowsRunning = false;		// lane L S1
	baseInject = false;		// WP-B1b
	hold = false;
	running = false;
	view = NULL;
	prevNum = 0;
	prevWorld = NULL;
	uploadedViewDef = NULL;
	uploadedFrame = -1;
	stirWorld = NULL;
}

void FroxelMediaLayers::InvalidateShadowSets()
{
	for( int s = 0; s < 2; s++ )
	{
		for( int g = 0; g < 2; g++ )
		{
			shadowSets[s][g] = nullptr;
			shadowSetSpan[s][g] = NULL;
			shadowSetBillow[s][g] = NULL;
		}
	}
}

void FroxelMediaLayers::InvalidateInjectSets()
{
	for( int s = 0; s < 2; s++ )
	{
		for( int g = 0; g < 2; g++ )
		{
			injectSets[s][g] = nullptr;
			injectSetSpan[s][g] = NULL;
			injectDescValid[s][g] = false;
		}
	}
	InvalidateShadowSets();
}

void FroxelMediaLayers::ResetForLevelLoad()
{
	// WP-SFX5 (P0-8): clear external binding sets & world/view pointers while preserving all compiled compute PSOs
	Reset();
	InvalidateInjectSets();
	kernelSet = nullptr;
	memset( kernelSetKey, 0, sizeof( kernelSetKey ) );
	billowMapSet = nullptr;
	memset( billowMapSetKey, 0, sizeof( billowMapSetKey ) );
	billowMapValid = false;
	billowMapDirty = false;
	billowParmsWritten = false;
	uploadedViewDef = NULL;
	uploadedFrame = -1;
	prevWorld = NULL;
	stirWorld = NULL;
	view = NULL;
	probeValid = false;
}

void FroxelMediaLayers::WarmUpPipelines()
{
	if( device == nullptr )
	{
		return;
	}
	InitBillows();
	InitStirKernels();
}

void FroxelMediaLayers::ReleaseVolumes()
{
	span = nullptr;
	span2 = nullptr;		// M1c
	ReleaseStirPool();
	stirSet = nullptr;		// R2 P2-1: release binding set referencing freed stir pool while preserving compiled stir PSOs
	activeSwirlCount = 0;
	swirlEddies = nullptr;
	ReleaseBillowMap();		// lane L B2: the map of the mist's top goes with them ( made again when the billows next run )
	billowMapCheckRequested = false;		// Neon's review: a request does not outlive the volumes
	billowMapSet = nullptr;
	memset( billowMapSetKey, 0, sizeof( billowMapSetKey ) );
	kernelSet = nullptr;
	memset( kernelSetKey, 0, sizeof( kernelSetKey ) );
	uploadedViewDef = NULL;
	uploadedFrame = -1;
	stirWorld = NULL;
	InvalidateInjectSets();
}

void FroxelMediaLayers::UploadMediaDataForView( nvrhi::ICommandList* commandList, const viewDef_t* viewDef )
{
	if( commandList == NULL || viewDef == NULL )
	{
		return;
	}
	if( uploadedViewDef == viewDef && uploadedFrame == tr.frameCount )
	{
		return;
	}
	extern idCVar r_volumetricFog;
	const bool worldChanged = ( stirWorld != viewDef->renderWorld );
	stirWorld = viewDef->renderWorld;
	const bool mediaEnabled = r_volumetricFog.GetBool() && R_VolumetricFogMediaEnabled();
	const int numVolumes = ViewVolumes( viewDef, mediaEnabled );
	const mediaView_t* mv = ( numVolumes > 0 ) ? viewDef->mediaView : NULL;
	if( mv != NULL && mv->numVolumes > 0 && volumes && layers && elements )
	{
		commandList->writeBuffer( volumes, mv->volumes, mv->numVolumes * sizeof( mediaGpuVolume_t ) );
		commandList->writeBuffer( layers, mv->layers, mv->numLayers * sizeof( mediaGpuLayer_t ) );
		commandList->writeBuffer( elements, mv->elements, mv->numElements * sizeof( mediaGpuElement_t ) );
		if( layerLook && mv->layerLook != NULL )
		{
			commandList->writeBuffer( layerLook, mv->layerLook, 2 * mv->numLayers * sizeof( idVec4 ) );
		}
	}
	UploadSwirlAndStepStir( commandList, viewDef, mv, worldChanged );
	uploadedViewDef = viewDef;
	uploadedFrame = tr.frameCount;
}

bool FroxelMediaLayers::Begin( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::IBuffer* movedBuffer, int& numMovedBoxes, int maxMovedBoxes, bool cut, nvrhi::ITexture* media )
{
	const int numVolumes = ViewVolumes( viewDef, true );		// the caller runs this on the media path alone ( r_volumetricFogMedia )
	const mediaView_t* mv = ( numVolumes > 0 ) ? viewDef->mediaView : NULL;
	running = numVolumes > 0 && pipeline != nullptr && CheckSpan( media );
	view = running ? mv : NULL;

	// the boxes, in the view's relative frame
	idList<idVec4> boxes;
	const idVec3d& o = viewDef->renderOrigin;
	// grown by half the largest footprint: the kernel widens the softness by up to it
	const float pad = 0.5f * MAX_FOOTPRINT;
	auto relative = [&]( const idBounds & b, idVec4 & lo, idVec4 & hi )
	{
		lo.Set( ( float )( b[0].x - o.x ) - pad, ( float )( b[0].y - o.y ) - pad, ( float )( b[0].z - o.z ) - pad, 1.0f );
		hi.Set( ( float )( b[1].x - o.x ) + pad, ( float )( b[1].y - o.y ) + pad, ( float )( b[1].z - o.z ) + pad, 0.0f );
	};
	const idVec4 emptyLo( idMath::INFINITUM, idMath::INFINITUM, idMath::INFINITUM, 1.0f );
	const idVec4 emptyHi( -idMath::INFINITUM, -idMath::INFINITUM, -idMath::INFINITUM, 0.0f );
	const bool sameWorld = prevWorld == viewDef->renderWorld;
	const int num = ( mv != NULL ) ? mv->numVolumes : 0;
	for( int i = 0; i < num; i++ )
	{
		int p = -1;
		for( int j = 0; sameWorld && j < prevNum; j++ )
		{
			if( prevIds[j] == mv->ids[i] )
			{
				p = j;
				break;
			}
		}
		if( p >= 0 && prevBounds[p] == mv->worldBounds[i] && prevStamps[p] == mv->stamps[i] )
		{
			continue;		// the same volume, unchanged ( a changed layer moves the span and the light sample: Neon's review, 4 )
		}
		idVec4 lo, hi;
		if( p >= 0 )
		{
			relative( prevBounds[p], lo, hi );
		}
		else
		{
			lo = emptyLo;
			hi = emptyHi;
		}
		boxes.Append( lo );
		boxes.Append( hi );
		relative( mv->worldBounds[i], lo, hi );
		boxes.Append( lo );
		boxes.Append( hi );
	}
	for( int j = 0; j < prevNum; j++ )
	{
		bool kept = false;
		for( int i = 0; sameWorld && i < num; i++ )
		{
			kept = kept || ( mv->ids[i] == prevIds[j] );
		}
		if( kept )
		{
			continue;
		}
		idVec4 lo, hi;
		relative( prevBounds[j], lo, hi );
		boxes.Append( lo );
		boxes.Append( hi );
		boxes.Append( emptyLo );
		boxes.Append( emptyHi );
	}
	if( r_mediaStir.GetBool() && mv != NULL && mv->numFieldEvents > 0 && mv->fieldEvents != NULL )
	{
		for( int i = 0; i < mv->numFieldEvents; i++ )
		{
			const renderFieldEvent_t& ev = mv->fieldEvents[i];
			const float r = Max( ev.radius, 1.0f );
			idBounds eb;
			eb[0].Set( ev.origin.x - r, ev.origin.y - r, ev.origin.z - r );
			eb[1].Set( ev.origin.x + r, ev.origin.y + r, ev.origin.z + r );
			idVec4 lo, hi;
			relative( eb, lo, hi );
			boxes.Append( emptyLo );
			boxes.Append( emptyHi );
			boxes.Append( lo );
			boxes.Append( hi );
		}
	}
	// Localized fog-history invalidation for decaying dynamic STIR eddies (SteerableEvalEddy cutoffs: 4R radial, 3R axial)
	if( r_mediaStir.GetBool() && mv != NULL && mv->swirlEddies != NULL && mv->numSwirlEddies > mv->numStaticSwirlEddies )
	{
		for( int i = mv->numStaticSwirlEddies; i < mv->numSwirlEddies; i++ )
		{
			const swirlEddy_t& e = mv->swirlEddies[i];
			const float R = Max( e.centerRadius.w, 1.0f );
			const float ax = fabsf( e.axisStrength.x );
			const float ay = fabsf( e.axisStrength.y );
			const float az = fabsf( e.axisStrength.z );
			const float hx = 3.0f * R * ax + 4.0f * R * sqrtf( Max( 0.0f, 1.0f - ax * ax ) ) + pad;
			const float hy = 3.0f * R * ay + 4.0f * R * sqrtf( Max( 0.0f, 1.0f - ay * ay ) ) + pad;
			const float hz = 3.0f * R * az + 4.0f * R * sqrtf( Max( 0.0f, 1.0f - az * az ) ) + pad;
			const idVec4 lo( e.centerRadius.x - hx, e.centerRadius.y - hy, e.centerRadius.z - hz, 1.0f );
			const idVec4 hi( e.centerRadius.x + hx, e.centerRadius.y + hy, e.centerRadius.z + hz, 0.0f );
			boxes.Append( emptyLo );
			boxes.Append( emptyHi );
			boxes.Append( lo );
			boxes.Append( hi );
		}
	}
	const int room = maxMovedBoxes - numMovedBoxes;
	if( boxes.Num() / 4 > room && room > 0 )
	{
		boxes.SetNum( 4 );
		boxes[0].Set( -1e30f, -1e30f, -1e30f, 1.0f );
		boxes[1].Set( 1e30f, 1e30f, 1e30f, 0.0f );
		boxes[2] = boxes[0];
		boxes[3] = boxes[1];
	}
	if( boxes.Num() > 0 && room > 0 )
	{
		commandList->writeBuffer( movedBuffer, boxes.Ptr(), boxes.Num() * sizeof( idVec4 ), numMovedBoxes * 4 * sizeof( idVec4 ) );
		numMovedBoxes += boxes.Num() / 4;
	}
	// the span forms run from the first view with volumes to the next camera cut, and once more while the last volume's box
	// is uploaded; then the inject's own forms again ( Neon's review, 1 and 2 )
	hold = ( hold && !cut && boxes.Num() > 0 ) || running;
	prevNum = num;
	prevWorld = viewDef->renderWorld;
	for( int i = 0; i < num; i++ )
	{
		prevIds[i] = mv->ids[i];
		prevStamps[i] = mv->stamps[i];
		prevBounds[i] = mv->worldBounds[i];
	}

	// WP-L1 / WP-R5b / WP-M2: idempotent per-(viewDef, frameCount) upload (may already have run in Step 5b for LightFroxelPass)
	UploadMediaDataForView( commandList, viewDef );
	// the look bite: the look kernel where an option is off its default ( else M1c's kernel, byte for byte )
	lookRunning = running && lookPipeline != nullptr && ( mv->look || r_volumetricMediaSteps.GetInteger() != 4 || r_volumetricMediaCutTolerance.GetFloat() != 1.0f || r_volumetricMediaDetail.GetBool() );
	// WP-B1: the field kernel in every view that lists a placement or the blanket ( it reads the look keys too )
	fieldRunning = running && fieldPipeline != nullptr && mv->field;
	// WP-B1b: form ( c ), an option to time: a view whose list is the blanket alone takes the inject's own forms
	baseInject = fieldRunning && r_fieldFogBaseInject.GetBool() && !r_volumetricMediaSelfShadow.GetBool() && mv->blanket == 0 && mv->numVolumes == 1;		// not with the self-shadow forms ( Neon's review )
	// lane L B2: the billows run where the field kernel and the self-shadow forms do and the map-wide mist has a top noise they take; latched
	// here, so that the inject takes its billows' forms for the whole view or not at all ( the forms without the billows' code run then ). The
	// map is made or kept, and its placement written, by CheckBillowMap ( before the inject, in this command list )
	// the switch read once ( the B2 fix review, Carbon 1: a game script's sys.setcvar may run beside the back end )
	const bool wantBillows = r_fieldFogBillows.GetBool();
	billowsRunning = fieldRunning && wantBillows && ShadowForms() && CheckBillowMap( commandList, viewDef, mv );
	if( !wantBillows && billowMap )
	{
		ReleaseBillowMap();		// the switch back at 0: the map's 2 MiB go ( the kernels stay; the self-shadow sets name the stand-in again )
	}
	if( !billowsRunning )
	{
		BillowMapRequestNotRun( "the billows do not run in this view ( r_fieldFogBillows 0, the self-shadow off, or no top noise on the map-wide mist )" );
	}
	return running;
}

/*
========================
FroxelMediaLayers::Dispatch
========================
*/
void FroxelMediaLayers::Dispatch( nvrhi::ICommandList* commandList, nvrhi::IBuffer* froxelConstants, nvrhi::ITexture* columns, nvrhi::ITexture* media,
								  bool plainRan, int groupsX, int groupsY, int slices, int originX, int originY, int originZ, nvrhi::ITexture* depth, nvrhi::ITexture* skyMask )
{
	if( !running || !CheckSpan( media ) || !dummySliceMask || !dummySwirlEddies || !dummyStirTiles || !dummyStirTileMeta || groupsX <= 0 || groupsY <= 0 || slices <= 0 )
	{
		return;
	}
	froxelLayerConstants_t c;
	// WP-B1: the field kernel takes the blanket ( the last volume ) outside the group's mask of 64
	const bool blanket = fieldRunning && view->blanket >= 0;
	c.parms.Set( ( float )( blanket ? view->numVolumes - 1 : view->numVolumes ), plainRan ? 1.0f : 0.0f, LAYERS_STORE_SCALE, MAX_FOOTPRINT );
	c.origin.Set( ( float )originX, ( float )originY, ( float )originZ, SpanRule() );
	c.debug.Set( ( float )idMath::ClampInt( 0, 3, r_volumetricMediaDebug.GetInteger() ), fieldRunning ? ( float )idMath::ClampInt( 0, 2, r_fieldFogSurface.GetInteger() ) : 0.0f,
				 ( blanket ? view->blanketPlan.x : 0.0f ), ( blanket ? view->blanketPlan.y : 0.0f ) );		// WP-B1b: zw the blanket's plan origin in the world ( its noise stays put )
	c.look.Set( ( float )idMath::ClampInt( 1, 16, r_volumetricMediaSteps.GetInteger() ), idMath::ClampFloat( 0.25f, 64.0f, r_volumetricMediaCutTolerance.GetFloat() ),
				r_volumetricMediaDetail.GetBool() ? 1.0f : 0.0f, blanket ? ( float )view->numVolumes : 0.0f );
	nvrhi::IBuffer* swirlBuf = ( activeSwirlCount > 0 && swirlEddies ) ? swirlEddies.Get() : dummySwirlEddies.Get();
	nvrhi::ITexture* stirTex = ( activeStirCount > 0 && stirTiles ) ? stirTiles.Get() : dummyStirTiles.Get();
	nvrhi::IBuffer* stirMetaBuf = ( activeStirCount > 0 && stirTileMeta ) ? stirTileMeta.Get() : dummyStirTileMeta.Get();
	c.field.Set( r_fieldFogFast.GetBool() ? 1.0f : 0.0f, r_fieldFogNoiseHeld.GetBool() ? 1.0f : 0.0f, r_fieldFogCutHeight.GetBool() ? 1.0f : 0.0f, ( float )activeSwirlCount );		// WP-B1b; z review L-19; w WP-R5b eddies
	c.stir.Set( ( float )activeStirCount, 1.0f / 256.0f, 0.12f, 0.025f );
	commandList->writeBuffer( constants, &c, sizeof( c ) );
	nvrhi::BindingSetDesc setDesc;
	setDesc.bindings =
	{
		nvrhi::BindingSetItem::ConstantBuffer( 0, constants ),
		nvrhi::BindingSetItem::ConstantBuffer( 1, froxelConstants ),
		nvrhi::BindingSetItem::Texture_SRV( 1, columns ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 2, volumes ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 3, layers ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 4, elements ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 5, layerLook ),
		nvrhi::BindingSetItem::Texture_UAV( 0, media ),
		nvrhi::BindingSetItem::Texture_UAV( 1, span ),
		nvrhi::BindingSetItem::Texture_UAV( 2, span2 ),
		nvrhi::BindingSetItem::Texture_UAV( 3, dummySliceMask ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 8, swirlBuf ),
		nvrhi::BindingSetItem::Texture_SRV( 9, stirTex ),
		nvrhi::BindingSetItem::StructuredBuffer_SRV( 10, stirMetaBuf ),
		nvrhi::BindingSetItem::Texture_SRV( 6, ( depth != NULL ) ? depth : columns ),		// WP-B1b: read only with the skip on ( a depth then )
		nvrhi::BindingSetItem::Texture_SRV( 7, ( skyMask != NULL ) ? skyMask : columns )
	};
	// the set is made again when a volume it names is another ( the grid changed )
	nvrhi::IResource* const key[9] = { froxelConstants, columns, media, span.Get(), depth, skyMask, swirlBuf, stirTex, stirMetaBuf };		// span2 is made with span
	if( !kernelSet || memcmp( key, kernelSetKey, sizeof( key ) ) != 0 )
	{
		kernelSet = device->createBindingSet( setDesc, layout );
		memcpy( kernelSetKey, key, sizeof( key ) );
	}
	nvrhi::ComputeState state;
	state.pipeline = fieldRunning ? fieldPipeline : ( lookRunning ? lookPipeline : pipeline );		// WP-B1
	state.bindings = { kernelSet };
	commandList->setComputeState( state );
	commandList->dispatch( groupsX, groupsY, slices );
}

/*
========================
FroxelMediaLayers::MakeInjectSets / InjectSet

The span forms' sets: the inject's set and t17. Made again when the inject's set is made again or the span volume is.
Before the first view with volumes there is no span volume: the media volume stands in ( a valid texture the span forms
never read: boundsParms.y is 0 then ).
========================
*/
void FroxelMediaLayers::MakeInjectSets( int lfSlot, const nvrhi::BindingSetDesc& injectDesc, nvrhi::ITexture* media, bool glow, const nvrhi::BindingSetItem& glowItem )
{
	const int s = ( lfSlot == 1 ) ? 1 : 0;
	injectDescs[s][0] = injectDesc;
	injectDescValid[s][0] = true;
	injectSets[s][0] = nullptr;
	injectSets[s][1] = nullptr;
	shadowSets[s][0] = nullptr;		// the look bite
	shadowSets[s][1] = nullptr;
	injectDescValid[s][1] = glow;
	if( glow )
	{
		injectDescs[s][1] = injectDesc;
		injectDescs[s][1].bindings.push_back( glowItem );
	}
}

nvrhi::IBindingSet* FroxelMediaLayers::InjectSet( int lfSlot, bool glow )
{
	const int s = ( lfSlot == 1 ) ? 1 : 0;
	const int g = glow ? 1 : 0;
	if( !injectDescValid[s][g] || !injectLayouts[g] || !span )
	{
		return NULL;
	}
	if( ShadowForms() && shadowLayouts[g] )
	{
		// the look bite: the self-shadow forms' set, the span forms' and t19-t22
		if( !shadowSets[s][g] || shadowSetSpan[s][g] != span.Get() || shadowSetBillow[s][g] != BillowMapTexture() )		// lane L S1 / B2: the map made later
		{
			nvrhi::BindingSetDesc desc = injectDescs[s][g];
			desc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 17, span ) );
			desc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 18, span2 ) );
			desc.bindings.push_back( nvrhi::BindingSetItem::StructuredBuffer_SRV( 19, volumes ) );
			desc.bindings.push_back( nvrhi::BindingSetItem::StructuredBuffer_SRV( 20, layers ) );
			desc.bindings.push_back( nvrhi::BindingSetItem::StructuredBuffer_SRV( 21, layerLook ) );
			desc.bindings.push_back( nvrhi::BindingSetItem::StructuredBuffer_SRV( 22, elements ) );
			// lane L B2: the map of the mist's top and its placement ( the billows' forms alone read them )
			desc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 23, BillowMapTexture() ) );
			desc.bindings.push_back( nvrhi::BindingSetItem::StructuredBuffer_SRV( 24, billowParms ? billowParms : layerLook ) );
			shadowSets[s][g] = device->createBindingSet( desc, shadowLayouts[g] );
			shadowSetSpan[s][g] = span.Get();
			shadowSetBillow[s][g] = BillowMapTexture();
		}
		return shadowSets[s][g];
	}
	if( !injectSets[s][g] || injectSetSpan[s][g] != span.Get() )
	{
		nvrhi::BindingSetDesc desc = injectDescs[s][g];
		desc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 17, span ) );
		desc.bindings.push_back( nvrhi::BindingSetItem::Texture_SRV( 18, span2 ) );		// M1c
		injectSets[s][g] = device->createBindingSet( desc, injectLayouts[g] );
		injectSetSpan[s][g] = span.Get();
	}
	return injectSets[s][g];
}

/*
========================
FroxelMediaLayers::ProbeColumns

fogProbe's CPU twin: for each probed froxel, the exact mean over its slice of the view's volumes' layers, as the layer
kernel works it ( the column's centre ray from the slice's near face to its far face, the same footprints ), in double
( R_MediaLayerOpticalDepth ), per unit. Beside it the point sample ( the layers' density at the froxel's centre ), the
form the media pass would take without the layers' integral: its transmittance at every slice face against the exact
one is printed, the failing form of the gate.
========================
*/
// WP-B1: the innermost rule on the CPU ( the field kernel's pieces ): the parameter ranges of p0 -> p1 ( the view's relative frame )
// outside the plan boxes of the volume's winners ( info.zw, a 64-bit mask ); returns how many ( at most 4 )
static int ProbeWinnerPieces( const mediaView_t* view, const mediaGpuVolume_t& vol, const double p0[3], const double p1[3], double pieces[4][2] )
{
	pieces[0][0] = 0.0;
	pieces[0][1] = 1.0;
	int num = 1;
	uint32 mask[2];
	memcpy( &mask[0], &vol.info.z, sizeof( uint32 ) );
	memcpy( &mask[1], &vol.info.w, sizeof( uint32 ) );
	for( int u = 0; u < 64 && num > 0; u++ )
	{
		if( ( mask[u >> 5] & ( 1u << ( u & 31 ) ) ) == 0 || u >= view->numVolumes )
		{
			continue;
		}
		const mediaGpuVolume_t& w = view->volumes[u];
		const double ex = view->layers[( int )w.info.x].shape.y;
		const double ey = view->layers[( int )w.info.x].shape.z;
		double t0 = 0.0, t1 = 1.0;
		bool hit = true;
		// review L-19: with r_fieldFogCutHeight a placement cuts a placement only up to its own top and tail ( the kernel's
		// MediaVolumeCutTop ); the blanket at every height
		const bool loserIsBlanket = view->blanket >= 0 && &vol == &view->volumes[view->blanket];
		if( r_fieldFogCutHeight.GetBool() && !loserIsBlanket )
		{
			const int wl = ( int )w.info.x;
			const mediaGpuLayer_t& g = view->layers[wl];
			const idVec4& look0 = view->layerLook[2 * wl];
			const bool box = ( int )g.shape.x == MEDIA_SHAPE_BOX;
			double hi = g.shape.w * ( 2.0 * g.span.y - 1.0 );
			hi = box ? hi : Max( hi, 0.0 );
			const double cutTop = hi + 0.5 * Max( g.edge.x, g.edge.y ) * ( 1.0 + 2.0 * fabs( g.edge2.x ) ) + 0.5 * g.span.w + ( box ? 5.54 * look0.w : 0.0 );
			double q0 = w.frame[2].w, q1 = w.frame[2].w;
			for( int j = 0; j < 3; j++ )
			{
				q0 += w.frame[2][j] * p0[j];
				q1 += w.frame[2][j] * p1[j];
			}
			const double d = q1 - q0;
			if( fabs( d ) < 1e-12 )
			{
				hit = q0 <= cutTop;
			}
			else if( d > 0.0 )
			{
				t1 = Min( t1, ( cutTop - q0 ) / d );
			}
			else
			{
				t0 = Max( t0, ( cutTop - q0 ) / d );
			}
		}
		for( int i = 0; i < 2 && hit; i++ )
		{
			double q0 = w.frame[i].w, q1 = w.frame[i].w;
			for( int j = 0; j < 3; j++ )
			{
				q0 += w.frame[i][j] * p0[j];
				q1 += w.frame[i][j] * p1[j];
			}
			const double e = ( i == 0 ) ? ex : ey;
			const double d = q1 - q0;
			if( fabs( d ) < 1e-12 )
			{
				hit = fabs( q0 ) <= e;
				continue;
			}
			const double a = ( -e - q0 ) / d;
			const double b = ( e - q0 ) / d;
			t0 = Max( t0, Min( a, b ) );
			t1 = Min( t1, Max( a, b ) );
		}
		if( !hit || t1 <= t0 )
		{
			continue;
		}
		double kept[4][2];
		int numKept = 0;
		for( int k = 0; k < num; k++ )
		{
			// review S2-B1 ( the kernels' d3071f00 ), in the twin since the stage-2 gates: past four pieces the last one widens to the hull
			// of the rest ( the pieces run in order along the ray ), as the field kernel and the self-shadow do; the twin dropped them
			const double leftEnd = Min( pieces[k][1], t0 );
			if( leftEnd > pieces[k][0] )
			{
				if( numKept < 4 )
				{
					kept[numKept][0] = pieces[k][0];
					kept[numKept++][1] = leftEnd;
				}
				else
				{
					kept[3][1] = Max( kept[3][1], leftEnd );
				}
			}
			const double rightStart = Max( pieces[k][0], t1 );
			if( pieces[k][1] > rightStart )
			{
				if( numKept < 4 )
				{
					kept[numKept][0] = rightStart;
					kept[numKept++][1] = pieces[k][1];
				}
				else
				{
					kept[3][1] = Max( kept[3][1], pieces[k][1] );
				}
			}
		}
		num = numKept;
		memcpy( pieces, kept, sizeof( kept ) );
	}
	return num;
}

void FroxelMediaLayers::ProbeColumns( const froxelConstants_t& fc, double sliceBias, double sliceStep, const int columns[][2], int numColumns, int slices )
{
	probeValid = running && view != NULL;
	memset( probeExact, 0, sizeof( probeExact ) );
	if( !probeValid )
	{
		return;
	}
	const idVec3 eye( fc.viewOrigin.x, fc.viewOrigin.y, fc.viewOrigin.z );
	const idVec3 forward( fc.viewForward.x, fc.viewForward.y, fc.viewForward.z );
	const idVec3 right( fc.viewRight.x, fc.viewRight.y, fc.viewRight.z );
	const idVec3 up( fc.viewUp.x, fc.viewUp.y, fc.viewUp.z );
	slices = Min( slices, PROBE_SLICES );
	for( int c = 0; c < Min( numColumns, PROBE_COLUMNS ); c++ )
	{
		const double lx = ( columns[c][0] + 0.5 ) * fc.rayParms.x - fc.rayParms.z;
		const double ly = ( columns[c][1] + 0.5 ) * fc.rayParms.y - fc.rayParms.w;
		double ray[3];
		for( int i = 0; i < 3; i++ )
		{
			ray[i] = forward[i] + lx * right[i] - ly * up[i];
		}
		const double rayLength = sqrt( ray[0] * ray[0] + ray[1] * ray[1] + ray[2] * ray[2] );
		double exactT = 1.0, pointT = 1.0, worst = 0.0;
		int worstSlice = -1;
		// the look bite: the twin at the options' steps and tolerance ( what the kernel works ), and at 64 steps with the same
		// cut ( the integration error the options admit )
		const int steps = idMath::ClampInt( 1, 16, r_volumetricMediaSteps.GetInteger() );
		const double tolScale = idMath::ClampFloat( 0.25f, 64.0f, r_volumetricMediaCutTolerance.GetFloat() );
		double refT = 1.0, worstRef = 0.0;
		double worstShadow = 0.0;		// the look bite's self-shadow form against its reference
		double planeT = 1.0, worstPlane = 0.0;	// WP-B1: the blanket's plane closed form against the twin
		for( int k = 0; k < slices; k++ )
		{
			const double nearDepth = FroxelCpuSliceFar( ( double )k - 1.0, sliceBias, sliceStep, fc.warpParms, fc.warpSeg );
			const double farDepth = FroxelCpuSliceFar( ( double )k, sliceBias, sliceStep, fc.warpParms, fc.warpSeg );
			const double centreDepth = FroxelCpuSliceFar( ( double )k - 0.5, sliceBias, sliceStep, fc.warpParms, fc.warpSeg );
			const double pieceLength = ( farDepth - nearDepth ) * rayLength;
			const double sizeX = centreDepth * fc.rayParms.x;
			const double sizeY = centreDepth * fc.rayParms.y;
			idVec4 sum( 0.0f, 0.0f, 0.0f, 0.0f );
			double pointTau = 0.0;
			double refTau = 0.0;
			for( int v = 0; v < view->numVolumes; v++ )
			{
				const mediaGpuVolume_t& vol = view->volumes[v];
				double a[3], b[3], pa[3], pb[3];
				for( int i = 0; i < 3; i++ )
				{
					const idVec3 row = vol.frame[i].ToVec3();
					double q0 = vol.frame[i].w, q1 = vol.frame[i].w, qc = vol.frame[i].w, qd = 0.0;
					for( int j = 0; j < 3; j++ )
					{
						q0 += row[j] * ( eye[j] + nearDepth * ray[j] );
						q1 += row[j] * ( eye[j] + farDepth * ray[j] );
						qc += row[j] * ( eye[j] + centreDepth * ray[j] );
						qd += row[j] * ray[j];
					}
					a[i] = q0;
					b[i] = q1;
					// the point sample: a piece a hundredth of a unit long round the centre
					pa[i] = qc - 0.005 * qd / rayLength;
					pb[i] = qc + 0.005 * qd / rayLength;
				}
				const idVec3 z = vol.frame[2].ToVec3();
				const double footprintH = Max( sizeX, sizeY );
				const double footprintV = Min( fabs( right * z ) * sizeX + fabs( up * z ) * sizeY, ( double )MAX_FOOTPRINT );
				// WP-B1: the innermost rule's pieces ( the field kernel's ), in the slice's parameter
				double pieces[4][2];
				int numPieces = 1;
				pieces[0][0] = 0.0;
				pieces[0][1] = 1.0;
				if( fieldRunning )
				{
					double r0[3], r1[3];
					for( int i = 0; i < 3; i++ )
					{
						r0[i] = eye[i] + nearDepth * ray[i];
						r1[i] = eye[i] + farDepth * ray[i];
					}
					numPieces = ProbeWinnerPieces( view, vol, r0, r1, pieces );
				}
				for( int l = ( int )vol.info.x; l < ( int )( vol.info.x + vol.info.y ); l++ )
				{
					mediaLayerCore_t core;
					R_MediaGpuLayerToCore( view->layers[l], core );
					if( fieldRunning || lookRunning )
					{
						R_MediaGpuLookToCore( view->layerLook[2 * l], view->layerLook[2 * l + 1], core );		// WP-B1: the twin takes the look keys at rest
					}
					R_MediaLayerSetLook( tolScale, 0 );
					// WP-B1b: the twin reads the top noise where the field kernel does ( the blanket's world origin, a top's drift )
					const bool noiseBlanket = fieldRunning && v == view->blanket;
					R_MediaLayerSetNoiseOffset( ( noiseBlanket ? ( double )view->blanketPlan.x : 0.0 ) - ( fieldRunning ? ( double )view->layers[l].info.w : 0.0 ), noiseBlanket ? ( double )view->blanketPlan.y : 0.0 );
					double tau = 0.0;
					for( int pc = 0; pc < numPieces; pc++ )
					{
						double pa0[3], pb0[3];
						for( int i = 0; i < 3; i++ )
						{
							pa0[i] = a[i] + pieces[pc][0] * ( b[i] - a[i] );
							pb0[i] = a[i] + pieces[pc][1] * ( b[i] - a[i] );
						}
						tau += R_MediaLayerOpticalDepth( core, pa0, pb0, steps, footprintH, footprintV, NULL, NULL, NULL );
					}
					const double tauPoint = R_MediaLayerOpticalDepth( core, pa, pb, steps, footprintH, footprintV, NULL, NULL, NULL );
					R_MediaLayerSetLook( tolScale, 64 );
					// review L-14: the reference over the same pieces as tau ( the whole segment printed a winner's cut as the twin's error )
					double tauRef = 0.0;
					for( int pc = 0; pc < numPieces; pc++ )
					{
						double pa0[3], pb0[3];
						for( int i = 0; i < 3; i++ )
						{
							pa0[i] = a[i] + pieces[pc][0] * ( b[i] - a[i] );
							pb0[i] = a[i] + pieces[pc][1] * ( b[i] - a[i] );
						}
						tauRef += R_MediaLayerOpticalDepth( core, pa0, pb0, steps, footprintH, footprintV, NULL, NULL, NULL );
					}
					R_MediaLayerSetLook( 1.0, 0 );
					R_MediaLayerSetNoiseOffset( 0.0, 0.0 );
					refTau += view->elements[idMath::ClampInt( 0, view->numElements - 1, core.element )].sigma.w * tauRef;
					// M1c: each layer's own element
					const idVec4& sigma = view->elements[idMath::ClampInt( 0, view->numElements - 1, core.element )].sigma;
					sum += sigma * ( float )( tau / pieceLength );
					pointTau += sigma.w * ( tauPoint / 0.01 ) * pieceLength;
				}
			}
			probeExact[c][k] = sum;
			// WP-B1: the blanket's plane ( sigma under its top, sigma exp( -h / tail ) above it ) along the column's ray, in closed form
			if( fieldRunning && view->blanket >= 0 )
			{
				const mediaGpuVolume_t& vol = view->volumes[view->blanket];
				const int bl = ( int )vol.info.x;
				const mediaGpuLayer_t& g = view->layers[bl];
				const double tail = view->layerLook[2 * bl].w;
				const double sigmaT = view->elements[idMath::ClampInt( 0, view->numElements - 1, ( int )g.info.x )].sigma.w * g.span.z;
				const double top = g.shape.w * ( 2.0 * g.span.y - 1.0 );
				double h0 = vol.frame[2].w, dh = 0.0;
				for( int j = 0; j < 3; j++ )
				{
					h0 += vol.frame[2][j] * ( eye[j] + nearDepth * ray[j] );
					dh += vol.frame[2][j] * ( farDepth - nearDepth ) * ray[j];
				}
				h0 -= top;
				// the integral over u in [ 0, 1 ] of the density share: 1 where h = h0 + dh u <= 0, exp( -h / tail ) above up to the tail's end
				// at 5.54 tails ( the design's: 1/255 left ), 0 past it and with no tail
				double integral = 0.0;
				const double hEnd = 5.54 * tail;
				if( fabs( dh ) < 1e-9 )
				{
					integral = ( h0 <= 0.0 ) ? 1.0 : ( ( tail > 0.0 && h0 <= hEnd ) ? exp( -h0 / tail ) : 0.0 );
				}
				else
				{
					const double uc = Max( 0.0, Min( 1.0, -h0 / dh ) );		// where h crosses 0
					const double ua = ( dh > 0.0 ) ? 0.0 : uc;				// the part under the top
					const double ub = ( dh > 0.0 ) ? uc : 1.0;
					integral = Max( ub - ua, 0.0 );
					const double la = ( dh > 0.0 ) ? uc : 0.0;				// the part above it
					const double lb = ( dh > 0.0 ) ? 1.0 : uc;
					if( lb > la && tail > 0.0 )
					{
						const double ha = Min( Max( h0 + dh * la, 0.0 ), hEnd );
						const double hb = Min( Max( h0 + dh * lb, 0.0 ), hEnd );
						integral += tail / fabs( dh ) * fabs( exp( -ha / tail ) - exp( -hb / tail ) );
					}
				}
				planeT *= exp( -sigmaT * integral * pieceLength );
				worstPlane = Max( worstPlane, fabs( planeT - exactT * exp( -( double )sum.w * pieceLength ) ) );
			}
			if( r_volumetricMediaSelfShadow.GetBool() )
			{
				// the look bite: the self-shadow's form ( 4 steps, as the inject ) against a 64-step reference on the same cut, from the
				// slice's centre to a lamp 300 units straight above it
				double tau4 = 0.0, tau64 = 0.0;
				for( int v = 0; v < view->numVolumes; v++ )
				{
					const mediaGpuVolume_t& vol = view->volumes[v];
					double pa[3], pb[3];
					for( int i = 0; i < 3; i++ )
					{
						const idVec3 row = vol.frame[i].ToVec3();
						pa[i] = vol.frame[i].w;
						for( int j = 0; j < 3; j++ )
						{
							pa[i] += row[j] * ( eye[j] + centreDepth * ray[j] );
						}
						pb[i] = pa[i] + row[2] * 300.0;
					}
					for( int l = ( int )vol.info.x; l < ( int )( vol.info.x + vol.info.y ); l++ )
					{
						mediaLayerCore_t core;
						R_MediaGpuLayerToCore( view->layers[l], core );
						R_MediaGpuLookToCore( view->layerLook[2 * l], view->layerLook[2 * l + 1], core );		// review L-14: the penumbra and the tail, as the inject reads them
						core.noise3[0] = MEDIA_NOISE_NONE;		// the mean shape, as the inject's form
						core.noise1[0] = MEDIA_NOISE_NONE;
						core.noise2[0] = MEDIA_NOISE_NONE;
						const double sigmaT = view->elements[idMath::ClampInt( 0, view->numElements - 1, core.element )].sigma.w;
						R_MediaLayerSetLook( 1.0, 0 );
						tau4 += sigmaT * R_MediaLayerOpticalDepth( core, pa, pb, 4, 0.0, 0.0, NULL, NULL, NULL );
						R_MediaLayerSetLook( 1.0, 64 );
						tau64 += sigmaT * R_MediaLayerOpticalDepth( core, pa, pb, 4, 0.0, 0.0, NULL, NULL, NULL );
						R_MediaLayerSetLook( 1.0, 0 );
					}
				}
				worstShadow = Max( worstShadow, fabs( exp( -tau4 ) - exp( -tau64 ) ) );
			}
			exactT *= exp( -( double )sum.w * pieceLength );
			pointT *= exp( -pointTau );
			refT *= exp( -refTau );
			worstRef = Max( worstRef, fabs( refT - exactT ) );
			if( fabs( pointT - exactT ) > worst )
			{
				worst = fabs( pointT - exactT );
				worstSlice = k;
			}
		}
		common->Printf( "fogprobe: placed volumes, column %d,%d: the point sample's T misses the exact mean's by up to %.6f ( at the far face of slice %d ); T at the last face %.6f exact, %.6f point\n",
						columns[c][0], columns[c][1], worst, worstSlice, exactT, pointT );
		common->Printf( "fogprobe: placed volumes, column %d,%d: at %d steps and tolerance x%g the twin's T is off its 64-step reference ( the same cut ) by up to %.6f%s\n",
						columns[c][0], columns[c][1], steps, tolScale, worstRef, ( view->look || r_volumetricMediaDetail.GetBool() || ( fieldRunning && r_fieldFogNoiseHeld.GetBool() && R_MediaViewHasTopNoise( view ) ) ) ? " ( a look key or the held detail is on: the twin does not follow them )" : "" );
		if( fieldRunning && view->blanket >= 0 )
		{
			common->Printf( "fogprobe: the blanket, column %d,%d: the twin's T against the plane's closed form, worst at a slice face %.6f; T at the last face %.6f plane, %.6f twin ( the same only with no other volume in the column )\n",
							columns[c][0], columns[c][1], worstPlane, planeT, exactT );
		}
		if( r_volumetricMediaSelfShadow.GetBool() )
		{
			common->Printf( "fogprobe: placed volumes, column %d,%d: the self-shadow toward a lamp 300 units above each slice's centre, 4 steps against 64 on the same cut: T off by up to %.6f\n", columns[c][0], columns[c][1], worstShadow );
		}
	}
}

idVec4 FroxelMediaLayers::ProbeMedium( int column, int slice ) const
{
	if( !probeValid || column < 0 || column >= PROBE_COLUMNS || slice < 0 || slice >= PROBE_SLICES )
	{
		return idVec4( 0.0f, 0.0f, 0.0f, 0.0f );
	}
	return probeExact[column][slice];
}
