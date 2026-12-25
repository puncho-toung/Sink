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
#ifndef __FROXELMEDIALAYERS_H__
#define __FROXELMEDIALAYERS_H__

/*
===============================================================================

	Track M ( WP-M1b ): the froxel fog's adapter to the placed volumes. Everything the froxel fog must know to draw a
	view's volumes ( renderer/MediaVolume.h, viewDef_t::mediaView ) lives here, in
	shaders/builtin/volumetrics/froxel_media_layers.cs.hlsl and froxel_inject_span.cs.hlsl, and in the TRACK M blocks of
	VolumetricFogPass.cpp, tr_frontend_volumetricfog.cpp and froxel_inject.cs.hlsl: the media pass that sums the volumes'
	layers over each froxel's slice ( their exact mean ), the span volume that tells the inject where in a slice the layers
	lie, the inject's span forms, the boxes where a volume came, went or moved, and the probe's CPU twin. A renderer that
	is not the froxel fog replaces these and nothing of the volumes or the layer core.

===============================================================================
*/

struct froxelConstants_t;
struct viewDef_t;
struct mediaView_t;

// lane L B2: the map kernel's constants ( froxel_billow_map.cs.hlsl billowMapConstants_t )
struct billowMapConstants_t
{
	idVec4	corner;		// xy q at texel ( 0, 0 )'s corner, z the spacing, w the size
	idVec4	kind;		// x type, y 0, z octaves, w metric
	idVec4	shape;		// x frequency, y gain, zw 0
	idVec4	cut;		// x the cut width ( two texels ), yzw 0
	uint32	seed[4];	// x the seed ( MediaLayerSeed ), yzw 0
	idVec4	swirlStir;	// x numEddies, y numStirTiles, z blanket top drift, w clearScale
	idVec4	relOrigin;	// xy renderOrigin.xy, z blanket ceiling Z in view-relative frame, w speedClearScale
};

class FroxelMediaLayers
{
public:
	FroxelMediaLayers();

	void						Init( nvrhi::IDevice* device );
	void						InitInject( const nvrhi::BindingLayoutDesc& injectLayout, nvrhi::IShader* const shaders[2][2], bool glow );

	// the view's volumes for the froxel fog: 0 without the switches ( fogMedia: r_volumetricFogMedia; r_volumetricMediaVolumes )
	static int					ViewVolumes( const viewDef_t* viewDef, bool fogMedia );
	static float				SpanRule();		// M1c: 0 = M1b's union span, else the share above which two media take a sample each

	// once a fog view on the media path, after V4's list and its moved box: uploads the view's volumes and appends the
	// boxes of volumes that came, went or moved ( flag 1 in the min's w ) after numMovedBoxes; whether the layer kernel runs
	bool						Begin( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, nvrhi::IBuffer* movedBuffer, int& numMovedBoxes, int maxMovedBoxes, bool cut, nvrhi::ITexture* media );
	// WP-L1: idempotent per-(viewDef, frameCount) GPU upload of Track M volumes, layers, elements, layerLook, swirl eddies, and stir tile step
	void						UploadMediaDataForView( nvrhi::ICommandList* commandList, const viewDef_t* viewDef );
	// a fog view off the media path: nothing held, nothing running ( Neon's review of M1b, 2 )
	void						Reset();
	void						ResetForLevelLoad();
	void						WarmUpPipelines();
	// the grid's volumes go ( VolumetricFogPass::ReleaseVolume ): the span volume and the sets that name volumes
	void						ReleaseVolumes();
	void						InvalidateInjectSets();

	nvrhi::IBuffer*				VolumesBuffer() const { return volumes.Get(); }
	nvrhi::IBuffer*				LayersBuffer() const { return layers.Get(); }
	nvrhi::IBuffer*				ElementsBuffer() const { return elements.Get(); }
	nvrhi::IBuffer*				LayerLookBuffer() const { return layerLook.Get(); }
	nvrhi::IBuffer*				SwirlEddiesBuffer() const { return ( activeSwirlCount > 0 && swirlEddies ) ? swirlEddies.Get() : dummySwirlEddies.Get(); }
	nvrhi::ITexture*			StirTilesTexture() const { return ( activeStirCount > 0 && stirTiles ) ? stirTiles.Get() : dummyStirTiles.Get(); }
	nvrhi::IBuffer*				StirTileMetaBuffer() const { return ( activeStirCount > 0 && stirTileMeta ) ? stirTileMeta.Get() : dummyStirTileMeta.Get(); }
	int							ActiveSwirlCount() const { return activeSwirlCount; }
	int							ActiveStirCount() const { return activeStirCount; }
	bool						StirStepped() const { return stirStepped; }
	int							StirClearSerial() const { return stirClearSerial; }
	// the largest vertical footprint the kernel widens a layer's softness by ( units ); the culls and boxes pad by half of it
	static const float			MAX_FOOTPRINT;

	// a view had volumes since the last camera cut ( cut: this view follows one )
	bool						Held( bool cut ) const
	{
		return hold && !cut;
	}
	// the inject runs its span forms ( a view had volumes since the last camera cut )
	bool						SpanForms() const
	{
		return hold && !baseInject && injectPipelines[0][0][0] != nullptr;		// WP-B1b: form ( c ), the blanket alone on the base inject
	}
	bool						Running() const
	{
		return running;
	}
	const mediaView_t*			View() const		// WP-B1: this fog view's volumes while the kernel runs ( the probe's print )
	{
		return view;
	}

	// the media pass with layers; plainRan: the plain pass stored V4's sum first ( this one adds to it ). originX/Y are
	// multiples of 8 ( V8's box )
	void						Dispatch( nvrhi::ICommandList* commandList, nvrhi::IBuffer* froxelConstants, nvrhi::ITexture* columns, nvrhi::ITexture* media,
										  bool plainRan, int groupsX, int groupsY, int slices, int originX, int originY, int originZ,
										  nvrhi::ITexture* depth, nvrhi::ITexture* skyMask );		// WP-B1b: the columns pass's depth and sky mask ( the field kernel's centre pixel )

	// the inject's span forms: their sets from the inject's set ( CheckInjectSet, whenever it makes it; lfSlot 0/1 caches ping-pong atlas )
	void						MakeInjectSets( int lfSlot, const nvrhi::BindingSetDesc& injectDesc, nvrhi::ITexture* media, bool glow, const nvrhi::BindingSetItem& glowItem );
	nvrhi::IComputePipeline*	InjectPipeline( bool clearAir, bool glow, bool wave ) const
	{
		const int c = clearAir ? 1 : 0;
		const int g = glow ? 1 : 0;
		const int w = wave ? 1 : 0;
		if( ShadowForms() )
		{
			// lane L S1 ( the review's finding 3 ): the billows' own forms only where the billows run ( BillowForms holds all forms then )
			return billowsRunning
				? ( shadowBillowPipelines[c][g][w] ? shadowBillowPipelines[c][g][w].Get() : shadowBillowPipelines[c][g][0].Get() )
				: ( shadowPipelines[c][g][w] ? shadowPipelines[c][g][w].Get() : shadowPipelines[c][g][0].Get() );
		}
		return injectPipelines[c][g][w] ? injectPipelines[c][g][w].Get() : injectPipelines[c][g][0].Get();
	}
	// the look bite: the inject's span forms with the fog's self-shadow ( r_volumetricMediaSelfShadow, a view with volumes )
	bool						ShadowForms() const;
	// the volumes the self-shadow forms read ( froxelConstants_t::boundsParms.w ), 0 where they do not run
	float						ShadowVolumes() const;
	nvrhi::ITexture*			BillowMapTexture() const;	// lane L B2: the map of the mist's top, or a stand-in the kernels never read
	// lane L B2: in the fog's media zone, before the inject: the map made where this view found it stale ( CheckBillowMap, in Begin )
	void						BuildBillowMap( nvrhi::ICommandList* commandList );
	// lane L B2 ( the review ): fogBillowMap's read, at the top of the fog pass's Render ( NUM_FRAME_DATA fog views after its copy )
	void						BillowMapRead();
	void						BillowMapRequestNotRun( const char* why );		// lane L B2: its request answered NOT RUN where a fog view cannot take it
	nvrhi::IBindingSet*			InjectSet( int lfSlot, bool glow );

	// fogProbe: the CPU twin's exact mean of the probe's froxels ( per unit, rgb sigma_s and w sigma_t ), and its point sample
	void						ProbeColumns( const froxelConstants_t& constants, double sliceBias, double sliceStep, const int columns[][2], int numColumns, int slices );
	idVec4						ProbeMedium( int column, int slice ) const;

private:
	struct stirTileSlot_t
	{
		bool	active;
		bool	needsClear;
		bool	hasPeak;
		int		tileX;
		int		tileY;
		uint32	epoch;
		int		quietFrames;
		float	lastPeak;
	};
	struct stirPeakReadback_t
	{
		bool	pending;
		int		waitViews;
		uint32	tileEpoch[MAX_MEDIA_STIR_TILES];
	};

	bool						CheckSpan( nvrhi::ITexture* media );
	// lane L B2: the map of the mist's top for this view ( made when the billows first run, again when the eye leaves its middle or a noise
	// key changes ), and its placement this frame in Fog/MediaBillowParms; false where the view's billows cannot run
	bool						CheckBillowMap( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, const mediaView_t* mv );
	void						BillowMapCopy( nvrhi::ICommandList* commandList );		// lane L B2: the console check fogBillowMap's copy
	bool						BillowForms() const;		// lane L B2: the map kernel and a billows' twin of every self-shadow form
	bool						InitBillows();				// lane L B2 ( the review ): those, made when the billows first run and after reloadShaders
	void						ReleaseBillows();
	void						ReleaseBillowMap();
	void						ReleaseBillowKernels();
	void						InvalidateShadowSets();
	bool						InitStirKernels();
	void						ReleaseStirKernels();
	bool						EnsureStirPool();
	void						ReleaseStirPool();
	void						UploadSwirlAndStepStir( nvrhi::ICommandList* commandList, const viewDef_t* viewDef, const mediaView_t* mv, bool worldChanged );
	void						PollStirReadbacks();

	nvrhi::IDevice*				device;
	nvrhi::ShaderHandle			shader;
	nvrhi::BindingLayoutHandle	layout;
	nvrhi::ComputePipelineHandle pipeline;
	nvrhi::ShaderHandle			lookShader;		// the look bite: the kernel with its options ( froxel_media_layers_look.cs ), the same layout
	nvrhi::ComputePipelineHandle lookPipeline;
	nvrhi::BufferHandle			layerLook;		// the look keys, two lanes a layer ( t5 )
	bool						lookRunning;	// this view takes the look kernel
	nvrhi::ShaderHandle			fieldShader;	// WP-B1: the kernel for fog placements ( froxel_media_layers_field.cs ), the same layout
	nvrhi::ComputePipelineHandle fieldPipeline;
	bool						fieldRunning;	// this view takes the field kernel
	bool						baseInject;		// WP-B1b: r_fieldFogBaseInject and the blanket alone: the inject's own forms ( no span )
	nvrhi::BufferHandle			constants;
	nvrhi::BufferHandle			volumes;
	nvrhi::BufferHandle			layers;
	nvrhi::BufferHandle			elements;		// M1c: the view's element table ( t4 )
	nvrhi::TextureHandle		span2;			// M1c: the second sample's span, its share, the rule ( RGBA8, u2 / t18 )
	bool						billowsRunning;	// lane L S1 / B2: latched in Begin ( r_fieldFogBillows, the field kernel, the self-shadow forms, the mist's top noise, the map )
	// lane L B2 ( the billows rebuilt, the owner's ruling 37 ): the map of the map-wide mist's top ( froxel_billow_map.cs ) and its placement
	nvrhi::ShaderHandle			billowMapShader;
	nvrhi::BindingLayoutHandle	billowMapLayout;		// b0 its constants, u0 the map
	nvrhi::ComputePipelineHandle billowMapPipeline;
	nvrhi::BufferHandle			billowMapConstants;
	nvrhi::BindingSetHandle		billowMapSet;
	nvrhi::IResource*			billowMapSetKey[4];		// billowMap, swirlBuf, stirTex, stirMetaBuf
	bool						billowMapHadDynamic;
	int							billowMapLastEddyCount;
	int							billowMapLastStirCount;
	float						billowMapLastDrift;
	float						billowMapLastZ;
	swirlEddy_t					billowMapLastEddies[MAX_MEDIA_SWIRL_EDDIES];
	nvrhi::TextureHandle		billowMap;				// Fog/MediaBillowMap: RGBA16F, BILLOW_MAP_SIZE a side ( n - 0.5, the gradient / f0, 1 ), the self-shadow forms' t23
	nvrhi::TextureHandle		billowMapNone;			// a 1 x 1 stand-in of its format for t23 before the map is made ( never read )
	nvrhi::BufferHandle			billowParms;			// Fog/MediaBillowParms: three float4, the self-shadow forms' t24 ( froxel_inject.cs.hlsl )
	idVec4						billowParmsLast[3];		// what it holds ( written only where it changes )
	bool						billowParmsWritten;
	bool						billowsMade;			// InitBillows ran ( since the last reloadShaders )
	int							billowShaderIndex;		// the map kernel's shader index: a new handle there is a reloadShaders
	bool						billowMapValid;			// the map holds the key below
	bool						billowMapDirty;			// this view makes it ( BuildBillowMap ), with these constants
	billowMapConstants_t		billowMapPending;
	double						billowMapCorner[2];		// q at texel ( 0, 0 )'s corner ( the noise's own plan coordinates )
	float						billowMapSpacing;		// units a texel
	float						billowMapNoise[6];		// the noise it holds: type, octaves, gain, metric, frequency, seed
	int							billowMapBuilds;		// how many times it was made ( r_fieldFogBillows' check, fogBillowMap )
	nvrhi::StagingTextureHandle	billowCheckStaging;		// fogBillowMap: the map read back
	int							billowCheckWait;		// the fog views left before a copy is read
	nvrhi::TextureHandle		billowMapProbe;			// r_fieldFogBillowsRemake 2: the released map, held to count what else holds it
	int							billowMapProbeWait;
	double						billowCheckCorner[2];	// the copied map's key
	float						billowCheckSpacing;
	float						billowCheckNoise[6];
	nvrhi::TextureHandle		span;
	nvrhi::BindingSetHandle		kernelSet;
	nvrhi::IResource*			kernelSetKey[9];		// WP-B1b + WP-R5b + WP-M2: and the depth, sky mask, t8 swirl buffer, t9 stirTiles, t10 stirMeta

	nvrhi::BindingLayoutHandle	injectLayouts[2];			// [ glow ]
	nvrhi::ComputePipelineHandle injectPipelines[2][2][2];		// [ clearAir ][ glow ][ wave ]
	nvrhi::BindingLayoutHandle	shadowLayouts[2];			// the look bite: the self-shadow forms ( t19-t22 more ), [ glow ]
	nvrhi::ComputePipelineHandle shadowPipelines[2][2][2];		// [ clearAir ][ glow ][ wave ]
	nvrhi::ComputePipelineHandle shadowBillowPipelines[2][2][2];	// lane L S1: the billows' self-shadow forms ( froxel_inject_shadow_billows.cs ), [ clearAir ][ glow ][ wave ]
	nvrhi::TextureHandle		dummySliceMask;				// WP-R3 ( H2 ): 1x1 RGBA32_UINT dummy bound at u3
	nvrhi::BufferHandle			dummySwirlEddies;			// WP-R3 / WP-R5b ( H2 ): 1x swirlEddy_t dummy bound at t8 when idle
	nvrhi::BufferHandle			swirlEddies;				// WP-R5b: lazy 512 B buffer for <= 16 Rankine swirl eddies ( t8 ); null until active
	nvrhi::TextureHandle		dummyStirTiles;				// WP-R3 ( H2 ): 1x1x1 RG16F dummy bound at t9
	nvrhi::BufferHandle			dummyStirTileMeta;			// WP-M2: 16 B dummy bound at t10 when idle
	bool						stirMade;
	int							stirShaderIndex;
	nvrhi::ShaderHandle			stirShader;
	nvrhi::BindingLayoutHandle	stirLayout;
	nvrhi::ComputePipelineHandle stirPipeline;
	nvrhi::BufferHandle			stirConstants;
	static const int			STIR_PEAK_SLOTS = NUM_FRAME_DATA + 1;
	nvrhi::TextureHandle		stirTiles;					// WP-M2: lazy 64x64x32 RG16F Texture2DArray (0 B idle)
	nvrhi::TextureHandle		stirScratch;				// WP-M2: lazy 64x64x32 RG16F UAV scratch array for batched portable D3D12/VK step
	nvrhi::BufferHandle			stirTileMeta;				// WP-M2: lazy 512 B tile metadata (t10)
	nvrhi::BufferHandle			stirEventsBuf;				// WP-M2: lazy 1536 B active event buffer
	nvrhi::BufferHandle			stirPeakBuf;				// WP-M2: lazy 128 B per-tile max |val| uint32 bits
	nvrhi::BufferHandle			stirPeakStaging[STIR_PEAK_SLOTS];
	nvrhi::BindingSetHandle		stirSet;
	stirTileSlot_t				stirSlots[MAX_MEDIA_STIR_TILES];
	stirPeakReadback_t			stirPeakReadbacks[STIR_PEAK_SLOTS];
	int							stirPeakWriteSlot;
	int							activeSwirlCount;
	int							activeStirCount;
	bool						stirStepped;
	int							stirClearSerial;
	uint32						nextStirEpoch;
	nvrhi::BindingSetHandle		shadowSets[2][2];		// [ lfSlot ][ glow ]
	nvrhi::ITexture*			shadowSetSpan[2][2];
	nvrhi::ITexture*			shadowSetBillow[2][2];		// lane L S1 / B2: the t23 the set names ( the map or its stand-in )
	nvrhi::BindingSetDesc		injectDescs[2][2];
	bool						injectDescValid[2][2];
	nvrhi::BindingSetHandle		injectSets[2][2];
	nvrhi::ITexture*			injectSetSpan[2][2];
	const viewDef_t*			uploadedViewDef;		// WP-L1: idempotent per-(viewDef, frameCount) media upload
	int							uploadedFrame;
	const idRenderWorld*		stirWorld;

	const mediaView_t*			view;			// this fog view's volumes ( frame memory ) while running
	bool						running;		// the layer kernel runs in this fog view
	bool						hold;			// a view had volumes since the last camera cut

	// last fog view's volumes, for the moved boxes
	int							prevNum;
	int							prevIds[MAX_MEDIA_VIEW_VOLUMES + 1];		// WP-B1: and the blanket
	int							prevStamps[MAX_MEDIA_VIEW_VOLUMES + 1];
	bool						spanSupported;	// R8G8_UNORM as a storage image ( not guaranteed by Vulkan )
	idBounds					prevBounds[MAX_MEDIA_VIEW_VOLUMES + 1];
	const idRenderWorld*		prevWorld;

	// the probe
	static const int			PROBE_COLUMNS = 3;
	static const int			PROBE_SLICES = 256;
	idVec4						probeExact[PROBE_COLUMNS][PROBE_SLICES];
	bool						probeValid;
};

#endif // !__FROXELMEDIALAYERS_H__
