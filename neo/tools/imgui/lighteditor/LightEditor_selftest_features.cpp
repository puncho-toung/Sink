/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.
Copyright (C) 2015 Daniel Gibson
Copyright (C) 2020-2023 Robert Beckebans

This file is part of the Doom 3 GPL Source Code ("Doom 3 Source Code").

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

#include "precompiled.h"
#pragma hdrstop

#include "LightEditor.h"

#include "../imgui/BFGimgui.h"

#include "renderer/Material.h"
#include "renderer/Image.h"

#include "../../renderer/Emitter.h"

#include "LightEditor_local.h"

#if !defined( ID_RETAIL )

namespace ImGuiTools
{

// V7: the Fog tab's keys ( round trips, defaults, another light's shaderParm3 ), its density mapping, its material list,
// and a type switch that keeps the keys
static void SelfTestFogKeys( LightSelfTest& test )
{
	LightInfo first;
	LightInfo second;
	idDict written;

	idDict fog;
	fog.Set( "classname", "light" );
	fog.Set( "light_radius", "128 128 128" );
	fog.Set( "texture", "fogs/basicFog" );
	fog.Set( "_color", "0.3 0.35 0.4" );
	fog.Set( "shaderParm3", "600" );
	fog.Set( "fog_albedo", "0.6" );
	fog.Set( "fog_emission", "0.5" );
	fog.Set( "fog_edge", "64" );
	fog.Set( "volumetric", "2" );
	const bool fogSame = SelfTestRoundTrip( fog, first, second, written );
	test.Check( fogSame && idStr::Cmp( written.GetString( "fog_albedo" ), "0.6" ) == 0 && idStr::Cmp( written.GetString( "fog_emission" ), "0.5" ) == 0
				&& idStr::Cmp( written.GetString( "fog_edge" ), "64" ) == 0 && idStr::Cmp( written.GetString( "volumetric" ), "2" ) == 0
				&& first.fogParm3 == 600.0f && first.fogAlbedo == 0.6f && first.fogEmission == 0.5f && first.fogEdge == 64.0f && first.volumetricMode == 2
				&& second.fogAlbedo == first.fogAlbedo && second.fogEmission == first.fogEmission && second.fogEdge == first.fogEdge
				&& second.volumetricMode == first.volumetricMode && idStr::Cmp( written.GetString( "shaderParm3" ), "600" ) == 0,
				"V7 FK-01: each fog key round trips; shaderParm3 is written back as read when the Fog tab did not change it" );

	idDict plain;
	plain.Set( "classname", "light" );
	plain.Set( "light_radius", "128 128 128" );
	plain.Set( "texture", "fogs/basicFog" );
	plain.Set( "fog_emission", "1" );
	plain.Set( "fog_edge", "0" );
	plain.Set( "volumetric", "0" );
	SelfTestRoundTrip( plain, first, second, written );
	test.Check( SelfTestDeletes( written, "fog_albedo" ) && SelfTestDeletes( written, "fog_emission" ) && SelfTestDeletes( written, "fog_edge" )
				&& SelfTestDeletes( written, "volumetric" ) && !first.fogAlbedoOwn && !second.fogAlbedoOwn,
				"V7 FK-02: a default writes no key and deletes a stale one ( WP-J23: a light without fog_albedo has none of its own )" );

	// TRACK J ( WP-J23 ): fog_albedo 0 is the light's own ( no longer the default: that is r_volumetricFogLightAlbedo ) and
	// round trips as 0
	plain.Set( "fog_albedo", "0" );
	const bool zeroSame = SelfTestRoundTrip( plain, first, second, written );
	test.Check( zeroSame && first.fogAlbedoOwn && second.fogAlbedoOwn && first.fogAlbedo == 0.0f && idStr::Cmp( written.GetString( "fog_albedo" ), "0" ) == 0,
				"WP-J23 FK-02b: fog_albedo 0 is kept as the light's own and written back as 0" );
	// Neon's review 2: the own box unticked deletes the key; the editor and the game's parse agree on what is a key of the
	// light's own ( absent, empty, not a number and NaN are none: the cvar's albedo ), and on its value where it is
	first.fogAlbedoOwn = false;
	written.Clear();
	first.ToDict( &written );
	const bool untickDeletes = SelfTestDeletes( written, "fog_albedo" );
	plain.Delete( "fog_albedo" );
	static const char* albedoTexts[] = { NULL, "", "0", "0.6", "1.5", "-2", "nan", "abc", "0.25abc" };
	static const bool albedoOwn[] = { false, false, true, true, true, true, false, false, true };
	bool parity = true;
	for( int i = 0; i < 9; i++ )
	{
		idDict d = plain;
		if( albedoTexts[i] != NULL )
		{
			d.Set( "fog_albedo", albedoTexts[i] );
		}
		LightInfo read;
		read.FromDict( &d );
		renderLight_t parsed;
		memset( &parsed, 0, sizeof( parsed ) );
		gameEdit->ParseSpawnArgsToRenderLight( &d, &parsed );
		parity &= read.fogAlbedoOwn == albedoOwn[i] && ( parsed.fogAlbedoOwn != 0 ) == albedoOwn[i]
				  && ( !albedoOwn[i] || read.fogAlbedo == parsed.fogAlbedo );
	}
	test.Check( untickDeletes && parity, "WP-J23 FK-02c: unticking Own albedo deletes fog_albedo; the editor and the game read the same keys as the light's own, with the same value" );

	idDict texture;
	texture.Set( "classname", "light" );
	texture.Set( "light_radius", "128 128 128" );
	texture.Set( "texture", "lights/squarelight1" );
	texture.Set( "shaderParm3", "0.25" );
	SelfTestRoundTrip( texture, first, second, written );
	bool textureKept = idStr::Cmp( written.GetString( "shaderParm3" ), "0.25" ) == 0;
	// review CN4-3: a density edit flagged on a light that is no fog light writes nothing new ( QR3-1 )
	first.fogParm3 = 300.0f;
	first.fogParm3Edited = true;
	written.Clear();
	first.ToDict( &written );
	textureKept &= idStr::Cmp( written.GetString( "shaderParm3" ), "0.25" ) == 0;
	idDict emitter;
	emitter.Set( "classname", "light" );
	emitter.Set( "emitter", "1" );
	emitter.Set( "emit_shape", "omni" );
	emitter.Set( "light_radius", "200 200 200" );
	emitter.Set( "shaderParm3", "7" );
	SelfTestRoundTrip( emitter, first, second, written );
	test.Check( textureKept && idStr::Cmp( written.GetString( "shaderParm3" ), "7" ) == 0, "V7 FK-03: a texture light's and an emitter's shaderParm3 is written back as read, never changed" );

	first.FromDict( &fog );
	first.fogParm3 = 250.0f;
	first.fogParm3Edited = true;
	written.Clear();
	first.ToDict( &written );
	test.Check( idStr::Cmp( written.GetString( "shaderParm3" ), "250" ) == 0, "V7 FK-04: a density changed in the Fog tab writes shaderParm3" );

	idDict faint = fog;
	faint.Set( "shaderParm3", "0.5" );
	SelfTestRoundTrip( faint, first, second, written );
	first.fogParm3Edited = true;
	written.Clear();
	first.ToDict( &written );
	test.Check( first.fogParm3 == 0.5f && LightFogFaint( first.fogParm3 ) && !LightFogFaint( 1.0f ) && !LightFogFaint( 600.0f )
				&& idStr::Cmp( written.GetString( "shaderParm3" ), "0.5" ) == 0, "V7 FK-05: a shaderParm3 of 0.5 opens in the Faint form and comes back as 0.5" );

	test.Check( idMath::Fabs( LightFogDensityToDistance( 0.0f ) - 8192.0f ) < 0.05f && idMath::Fabs( LightFogDensityToDistance( 50.0f ) - 512.0f ) < 0.05f
				&& idMath::Fabs( LightFogDensityToDistance( 100.0f ) - 32.0f ) < 0.05f && idMath::Fabs( LightFogDistanceToDensity( 8192.0f ) ) < 0.01f
				&& idMath::Fabs( LightFogDistanceToDensity( 512.0f ) - 50.0f ) < 0.01f && idMath::Fabs( LightFogDistanceToDensity( 32.0f ) - 100.0f ) < 0.01f,
				"V7 FK-06: the density slider and the distance are inverses at 0, 50 and 100 ( 8,192, 512, 32 )" );

	const idMaterial* basicFog = declManager->FindMaterial( "fogs/basicFog", false );
	const idMaterial* pitFog = declManager->FindMaterial( "fogs/pitFog", false );
	test.Check( basicFog != NULL && basicFog->IsFogLight() && pitFog != NULL && !pitFog->IsFogLight(),
				"V7 FK-07: the fog material test ( IsFogLight, which LoadLightTextures' fog list uses ) takes fogs/basicFog and not fogs/pitFog" );

	first.FromDict( &fog );
	first.DefaultProjected();
	// WP-J23 ( Neon's review 2 ): and the albedo's own flag, also for an own 0
	idDict fogZero = fog;
	fogZero.Set( "fog_albedo", "0" );
	second.FromDict( &fogZero );
	second.DefaultProjected();
	test.Check( first.fogParm3 == 600.0f && first.fogAlbedo == 0.6f && first.fogEmission == 0.5f && first.fogEdge == 64.0f && first.volumetricMode == 2
				&& first.fogAlbedoOwn && second.fogAlbedoOwn && second.fogAlbedo == 0.0f,
				"V7 FK-08: a type switch keeps the fog keys ( WP-J23: an own albedo, 0 included )" );

	// review CN3-4: "Make it a fog light" writes the texture ( and an emitter's kind ) and no fog key, no shaderParm3
	// review O2-5: the whole written dict before and after; only the texture may differ
	texture.Set( "fog_albedo", "0.3" );
	first.FromDict( &texture );
	idDict before;
	first.ToDict( &before );
	LightMakeFogLight( first );
	written.Clear();
	first.ToDict( &written );
	bool onlyTexture = written.GetNumKeyVals() == before.GetNumKeyVals();
	for( int i = 0; i < written.GetNumKeyVals(); i++ )
	{
		const idKeyValue* kv = written.GetKeyVal( i );
		onlyTexture &= kv->GetKey().Icmp( "texture" ) == 0 || idStr::Cmp( before.GetString( kv->GetKey() ), kv->GetValue() ) == 0;
	}
	const bool textureMade = idStr::Cmp( written.GetString( "texture" ), "fogs/basicFog" ) == 0 && onlyTexture;
	first.FromDict( &emitter );
	LightMakeFogLight( first );
	written.Clear();
	first.ToDict( &written );
	test.Check( textureMade && !first.emitter.enabled && idStr::Cmp( written.GetString( "texture" ), "fogs/basicFog" ) == 0
				&& idStr::Cmp( written.GetString( "shaderParm3" ), "7" ) == 0 && LightIsFogLight( first ),
				"V7 FK-09: Make it a fog light changes a texture light's texture alone, makes an emitter a texture light with the fog material, shaderParm3 as read" );

	// reviews CN3-1, O2-1: Cancel writes original.ToDict: a light without shaderParm3 that the tab edits gets the key removed
	// again; after a save ( original = cur ) the saved density stays
	idDict bare = fog;
	bare.Delete( "shaderParm3" );
	LightInfo original;
	original.FromDict( &bare );
	first = original;
	first.fogParm3 = 300.0f;
	first.fogParm3Edited = true;
	written.Clear();
	original.ToDict( &written );
	const bool cancelRemoves = SelfTestDeletes( written, "shaderParm3" );
	original = first;
	written.Clear();
	original.ToDict( &written );
	test.Check( cancelRemoves && idStr::Cmp( written.GetString( "shaderParm3" ), "300" ) == 0,
				"V7 FK-10: Cancel removes a density the light did not have, and keeps one saved before it" );

	// review O2-5: volumetric 1 round trips
	idDict always = fog;
	always.Set( "volumetric", "1" );
	test.Check( SelfTestRoundTrip( always, first, second, written ) && first.volumetricMode == 1 && idStr::Cmp( written.GetString( "volumetric" ), "1" ) == 0,
				"V7 FK-11: volumetric 1 is read and written back" );

	// ---- WP-J21: the emitter's switch, emit_glow, round trips on a fog light and on a texture light, where it makes no
	// emitter block; its default writes no key; a type switch keeps it ----
	idDict noGlowFog = fog;
	noGlowFog.Set( "emit_glow", "0" );
	const bool noGlowFogSame = SelfTestRoundTrip( noGlowFog, first, second, written );
	test.Check( noGlowFogSame && !first.emitGlow && !second.emitGlow && idStr::Cmp( written.GetString( "emit_glow" ), "0" ) == 0,
				"WP-J21 FK-12: emit_glow 0 is read and written back on a fog light" );

	idDict noGlowTexture = texture;
	noGlowTexture.Set( "emit_glow", "0" );
	const bool noGlowTextureSame = SelfTestRoundTrip( noGlowTexture, first, second, written );
	const bool noBlock = !first.hasEmitterBlock && !first.emitter.enabled && !second.emitGlow && !HasEmitterBlockKey( written, "emit" );
	LightInfo seeded;
	seeded.FromDict( &noGlowTexture );
	SwitchToEmitter( seeded, noGlowTexture );
	LightInfo seededPlain;
	seededPlain.FromDict( &texture );
	SwitchToEmitter( seededPlain, texture );
	test.Check( noGlowTextureSame && noBlock && idStr::Cmp( written.GetString( "emit_glow" ), "0" ) == 0 && !seeded.emitGlow
				&& memcmp( &seeded.emitter, &seededPlain.emitter, sizeof( seeded.emitter ) ) == 0,
				"WP-J21 FK-13: on a texture light emit_glow 0 round trips and is no emitter block; the Emitter tab seeds the light as without it" );

	idDict glowing = fog;
	glowing.Set( "emit_glow", "1" );
	SelfTestRoundTrip( glowing, first, second, written );
	test.Check( first.emitGlow && second.emitGlow && SelfTestDeletes( written, "emit_glow" ),
				"WP-J21 FK-14: emit_glow 1, the default, writes no key and deletes a stale one" );

	first.FromDict( &noGlowFog );
	first.DefaultProjected();
	test.Check( !first.emitGlow, "WP-J21 FK-15: a type switch keeps emit_glow" );
	// ---- END WP-J21 ----

	// ---- WP-L1: mediaShadows spawnarg round trips, default 0 deletes key, kept on type switch, and matches ParseSpawnArgsToRenderLight ----
	idDict mediaShadowTex = texture;
	mediaShadowTex.Set( "mediaShadows", "1" );
	renderLight_t parsedMediaShadow = {};
	gameEdit->ParseSpawnArgsToRenderLight( &mediaShadowTex, &parsedMediaShadow );
	const bool msOnSame = SelfTestRoundTrip( mediaShadowTex, first, second, written );
	test.Check( msOnSame && first.mediaShadows && second.mediaShadows && parsedMediaShadow.mediaShadows == 1
				&& idStr::Cmp( written.GetString( "mediaShadows" ), "1" ) == 0,
				"WP-L1 FK-16: mediaShadows 1 round trips and matches ParseSpawnArgsToRenderLight" );
	idDict mediaShadowOff = texture;
	mediaShadowOff.Set( "mediaShadows", "0" );
	renderLight_t parsedMediaOff = {};
	gameEdit->ParseSpawnArgsToRenderLight( &mediaShadowOff, &parsedMediaOff );
	SelfTestRoundTrip( mediaShadowOff, first, second, written );
	test.Check( !first.mediaShadows && !second.mediaShadows && parsedMediaOff.mediaShadows == 0
				&& SelfTestDeletes( written, "mediaShadows" ),
				"WP-L1 FK-17: mediaShadows 0, the default, writes no key and deletes a stale one" );
	first.FromDict( &mediaShadowTex );
	first.DefaultProjected();
	test.Check( first.mediaShadows, "WP-L1 FK-18: a type switch keeps mediaShadows" );
	// ---- END WP-L1 ----

	// ---- WP-J27: the light's own bloom, the bloom_* keys ( LightBloom ): defaults write no key and delete stale ones; a star and
	// a glow round trip and keep the other shape's keys; the hot boost is the light's own only with its key; clamps and values
	// that are not numbers read as idLight::ParseBloomStyle reads them; a type switch and the kind tabs keep the keys; they are
	// no emitter block; Cancel takes them off a light that had none; a shape switch keeps the other shape's values ----
	static const char* const bloomKeys[] =
	{
		BLOOM_KEY_SHAPE, BLOOM_KEY_INTENSITY, BLOOM_KEY_HOT_BOOST, BLOOM_KEY_SPIKES, BLOOM_KEY_SPIKE_ROTATION, BLOOM_KEY_SPIKE_RADIUS,
		BLOOM_KEY_SPIKE_BLUR, BLOOM_KEY_SPIKE_SPREAD, BLOOM_KEY_SPIKE_RATIO, BLOOM_KEY_SPIKE_RINGING, BLOOM_KEY_SPIKE_SHIFT,
		BLOOM_KEY_SPIKE_FALLOFF, BLOOM_KEY_GLOW_RADIUS, BLOOM_KEY_GLARE
	};
	static const int numBloomKeys = sizeof( bloomKeys ) / sizeof( bloomKeys[ 0 ] );

	idDict bloomDefaults = texture;
	bloomDefaults.Set( BLOOM_KEY_SHAPE, "0" );
	bloomDefaults.Set( BLOOM_KEY_INTENSITY, "1" );
	bloomDefaults.Set( BLOOM_KEY_SPIKES, "3" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_ROTATION, "0.5" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_RADIUS, "0" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_BLUR, "0" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_SPREAD, "0" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_RATIO, "0" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_RINGING, "0.75" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_SHIFT, "0.1" );
	bloomDefaults.Set( BLOOM_KEY_SPIKE_FALLOFF, "0" );
	bloomDefaults.Set( BLOOM_KEY_GLOW_RADIUS, "1" );
	bloomDefaults.Set( BLOOM_KEY_GLARE, "0" );
	SelfTestRoundTrip( bloomDefaults, first, second, written );
	bool bloomAllDeleted = true;
	for( int i = 0; i < numBloomKeys; i++ )
	{
		bloomAllDeleted &= SelfTestDeletes( written, bloomKeys[ i ] );
	}
	LightBloom viewBloom;
	viewBloom.Defaults();
	test.Check( bloomAllDeleted && first.bloom.Same( viewBloom ) && second.bloom.Same( viewBloom ),
				"WP-J27 FK-16: every bloom key at its default writes no key and deletes a stale one" );

	idDict bloomStar = texture;
	bloomStar.Set( BLOOM_KEY_SHAPE, "1" );
	bloomStar.Set( BLOOM_KEY_INTENSITY, "2.5" );
	bloomStar.Set( BLOOM_KEY_SPIKES, "5" );
	bloomStar.Set( BLOOM_KEY_SPIKE_ROTATION, "0.25" );
	bloomStar.Set( BLOOM_KEY_SPIKE_RADIUS, "0.6" );
	bloomStar.Set( BLOOM_KEY_SPIKE_BLUR, "0.3" );
	bloomStar.Set( BLOOM_KEY_SPIKE_SPREAD, "0.2" );
	bloomStar.Set( BLOOM_KEY_SPIKE_RATIO, "-0.4" );
	bloomStar.Set( BLOOM_KEY_SPIKE_RINGING, "0.5" );
	bloomStar.Set( BLOOM_KEY_SPIKE_SHIFT, "0.3" );
	bloomStar.Set( BLOOM_KEY_SPIKE_FALLOFF, "0.7" );
	bloomStar.Set( BLOOM_KEY_GLOW_RADIUS, "0.4" );		// the glow's: it stays on a star
	const bool starSame = SelfTestRoundTrip( bloomStar, first, second, written );
	const LightBloom& star = first.bloom;
	test.Check( starSame && star.Same( second.bloom ) && star.shape == BLOOM_STYLE_STAR && star.intensity == 2.5f && star.spikes == 5
				&& star.spikeRotation == 0.25f && star.spikeRadius == 0.6f && star.spikeBlur == 0.3f && star.spikeSpread == 0.2f
				&& star.spikeRatio == -0.4f && star.spikeRinging == 0.5f && star.spikeShift == 0.3f && star.spikeFalloff == 0.7f
				&& star.glowRadius == 0.4f && idStr::Cmp( written.GetString( BLOOM_KEY_SHAPE ), "1" ) == 0
				&& idStr::Cmp( written.GetString( BLOOM_KEY_SPIKES ), "5" ) == 0 && idStr::Cmp( written.GetString( BLOOM_KEY_SPIKE_RATIO ), "-0.4" ) == 0
				&& idStr::Cmp( written.GetString( BLOOM_KEY_GLOW_RADIUS ), "0.4" ) == 0,
				"WP-J27 FK-17: a star with every value set round trips; the glow's key stays on it" );
	LightBloom starBloom = first.bloom;

	idDict bloomGlow = texture;
	bloomGlow.Set( BLOOM_KEY_SHAPE, "2" );
	bloomGlow.Set( BLOOM_KEY_INTENSITY, "0.5" );
	bloomGlow.Set( BLOOM_KEY_GLOW_RADIUS, "0.5" );
	bloomGlow.Set( BLOOM_KEY_GLARE, "0.25" );
	bloomGlow.Set( BLOOM_KEY_SPIKES, "6" );		// the star's: it stays on a glow
	const bool glowSame = SelfTestRoundTrip( bloomGlow, first, second, written );
	test.Check( glowSame && first.bloom.Same( second.bloom ) && first.bloom.shape == BLOOM_STYLE_GLOW && first.bloom.intensity == 0.5f
				&& first.bloom.glowRadius == 0.5f && first.bloom.glare == 0.25f && first.bloom.spikes == 6
				&& idStr::Cmp( written.GetString( BLOOM_KEY_SHAPE ), "2" ) == 0 && idStr::Cmp( written.GetString( BLOOM_KEY_GLARE ), "0.25" ) == 0
				&& idStr::Cmp( written.GetString( BLOOM_KEY_SPIKES ), "6" ) == 0,
				"WP-J27 FK-18: a glow round trips; the star's key stays on it" );

	SelfTestRoundTrip( texture, first, second, written );
	const bool hotAbsent = !first.bloom.hotBoostOwn && !second.bloom.hotBoostOwn && SelfTestDeletes( written, BLOOM_KEY_HOT_BOOST );
	idDict hotZero = texture;
	hotZero.Set( BLOOM_KEY_HOT_BOOST, "0" );
	SelfTestRoundTrip( hotZero, first, second, written );
	bool hotOwn = first.bloom.hotBoostOwn && first.bloom.hotBoost == 0.0f && second.bloom.hotBoostOwn && second.bloom.hotBoost == 0.0f
				  && idStr::Cmp( written.GetString( BLOOM_KEY_HOT_BOOST ), "0" ) == 0;
	first.bloom.hotBoostOwn = false;		// the tab's "Own hot boost" unticked
	written.Clear();
	first.ToDict( &written );
	hotOwn &= SelfTestDeletes( written, BLOOM_KEY_HOT_BOOST );
	idDict hotHigh = texture;
	hotHigh.Set( BLOOM_KEY_HOT_BOOST, "12" );
	SelfTestRoundTrip( hotHigh, first, second, written );
	const bool hotClamped = first.bloom.hotBoostOwn && first.bloom.hotBoost == 8.0f && idStr::Cmp( written.GetString( BLOOM_KEY_HOT_BOOST ), "8" ) == 0;
	idDict hotNan = texture;
	hotNan.Set( BLOOM_KEY_HOT_BOOST, "nan" );
	SelfTestRoundTrip( hotNan, first, second, written );
	const bool hotNanView = !first.bloom.hotBoostOwn && SelfTestDeletes( written, BLOOM_KEY_HOT_BOOST );
	test.Check( hotAbsent && hotOwn && hotClamped && hotNanView,
				"WP-J27 FK-19: without bloom_hot_boost the light takes the view's; 0 present is its own 0; unticking deletes it; 12 is 8; nan is as no key" );

	idDict bloomWild = texture;
	bloomWild.Set( BLOOM_KEY_SHAPE, "5" );
	bloomWild.Set( BLOOM_KEY_INTENSITY, "nan" );
	bloomWild.Set( BLOOM_KEY_SPIKES, "9" );
	bloomWild.Set( BLOOM_KEY_SPIKE_ROTATION, "nan" );
	bloomWild.Set( BLOOM_KEY_SPIKE_RATIO, "-3" );
	bloomWild.Set( BLOOM_KEY_GLARE, "2" );
	first.FromDict( &bloomWild );
	bool wildRead = first.bloom.shape == BLOOM_STYLE_VIEW && first.bloom.intensity == 1.0f && first.bloom.spikes == 7
					&& first.bloom.spikeRotation == 0.5f && first.bloom.spikeRatio == -1.0f && first.bloom.glare == 1.0f;
	bloomWild.Set( BLOOM_KEY_SHAPE, "-1" );
	bloomWild.Set( BLOOM_KEY_INTENSITY, "6" );
	bloomWild.Set( BLOOM_KEY_SPIKES, "0" );
	first.FromDict( &bloomWild );
	wildRead &= first.bloom.shape == BLOOM_STYLE_VIEW && first.bloom.intensity == 4.0f && first.bloom.spikes == 1;
	test.Check( wildRead, "WP-J27 FK-20: a shape other than 1 or 2 is the view's, a value out of range is clamped, one that is not a number takes its default" );

	first.FromDict( &bloomStar );
	first.DefaultProjected();
	const bool typeKept = first.bloom.Same( starBloom );
	LightInfo kind;
	kind.FromDict( &bloomStar );
	SwitchToEmitter( kind, bloomStar );
	idDict kindWritten;
	kind.ToDict( &kindWritten );
	const bool toEmitterKept = kind.emitter.enabled && kind.bloom.Same( starBloom ) && idStr::Cmp( kindWritten.GetString( BLOOM_KEY_SHAPE ), "1" ) == 0
							   && idStr::Cmp( kindWritten.GetString( BLOOM_KEY_SPIKES ), "5" ) == 0;
	SwitchToTexture( kind );
	kindWritten.Clear();
	kind.ToDict( &kindWritten );
	const bool toTextureKept = !kind.emitter.enabled && kind.bloom.Same( starBloom ) && idStr::Cmp( kindWritten.GetString( BLOOM_KEY_SHAPE ), "1" ) == 0
							   && idStr::Cmp( kindWritten.GetString( BLOOM_KEY_SPIKES ), "5" ) == 0;
	test.Check( typeKept && toEmitterKept && toTextureKept, "WP-J27 FK-21: a type switch, the Emitter tab and the Texture tab keep the bloom keys" );

	first.FromDict( &bloomStar );
	written.Clear();
	first.ToDict( &written );
	LightInfo seededStar;
	seededStar.FromDict( &bloomStar );
	SwitchToEmitter( seededStar, bloomStar );
	LightInfo seededBare;
	seededBare.FromDict( &texture );
	SwitchToEmitter( seededBare, texture );
	test.Check( !first.hasEmitterBlock && !first.emitter.enabled && !HasEmitterBlockKey( bloomStar, "emit" ) && !HasEmitterBlockKey( written, "emit" )
				&& memcmp( &seededStar.emitter, &seededBare.emitter, sizeof( seededStar.emitter ) ) == 0,
				"WP-J27 FK-22: the bloom keys are no emitter block; the Emitter tab seeds a light as without them" );

	LightInfo bareOriginal;
	bareOriginal.FromDict( &texture );
	first = bareOriginal;
	first.bloom = starBloom;
	first.bloom.hotBoostOwn = true;
	first.bloom.hotBoost = 2.0f;
	idDict edited = texture;
	written.Clear();
	first.ToDict( &written );
	SelfTestMerge( edited, written );		// the live preview
	const bool editApplied = edited.FindKey( BLOOM_KEY_SHAPE ) != NULL && edited.FindKey( BLOOM_KEY_HOT_BOOST ) != NULL;
	written.Clear();
	bareOriginal.ToDict( &written );
	SelfTestMerge( edited, written );		// Cancel
	test.Check( editApplied && edited.MatchPrefix( "bloom_" ) == NULL, "WP-J27 FK-23: Cancel takes every bloom key off a light that had none" );

	first.FromDict( &bloomStar );
	first.bloom.shape = BLOOM_STYLE_GLOW;		// the tab's Shape combo
	written.Clear();
	first.ToDict( &written );
	idDict switched = bloomStar;
	SelfTestMerge( switched, written );
	second.FromDict( &switched );
	const bool glowChosen = second.bloom.shape == BLOOM_STYLE_GLOW && idStr::Cmp( written.GetString( BLOOM_KEY_SHAPE ), "2" ) == 0;
	second.bloom.shape = BLOOM_STYLE_STAR;
	test.Check( glowChosen && second.bloom.Same( starBloom ), "WP-J27 FK-24: a shape switch keeps the other shape's values on the light; switching back restores them" );
	// ---- END WP-J27 ----
}

// ---- TRACK J ( WP-J10 ): the lamp's size and the shadow's softness ( lamp_radius and shadow_softness ): round trips, a
// default that writes no key, an explicit 1 that is a key of its own, the clamps and values that are not numbers, and a
// type switch that keeps them, all as idLight::ParseLightShapeKeys reads them ( d3xp/Light.cpp )
static void SelfTestLightShapeKeys( LightSelfTest& test )
{
	LightInfo first;
	LightInfo second;
	idDict written;

	idDict lamp;
	lamp.Set( "classname", "light" );
	lamp.Set( "light_radius", "128 128 128" );
	lamp.Set( "texture", "lights/squarelight1" );
	lamp.Set( "lamp_radius", "24" );
	lamp.Set( "shadow_softness", "2" );
	const bool lampSame = SelfTestRoundTrip( lamp, first, second, written );
	test.Check( lampSame && first.lampRadius == 24.0f && first.shadowSoftnessOwn && first.shadowSoftness == 2.0f
				&& idStr::Cmp( written.GetString( "lamp_radius" ), "24" ) == 0 && idStr::Cmp( written.GetString( "shadow_softness" ), "2" ) == 0
				&& second.lampRadius == first.lampRadius && second.shadowSoftnessOwn == first.shadowSoftnessOwn
				&& second.shadowSoftness == first.shadowSoftness,
				"WP-J10 LS-01: lamp_radius and shadow_softness round trip: parse, write, parse again gives the same fields" );

	idDict point = lamp;
	point.Set( "lamp_radius", "0" );
	point.Delete( "shadow_softness" );
	const bool pointSame = SelfTestRoundTrip( point, first, second, written );
	test.Check( pointSame && first.lampRadius == 0.0f && !first.shadowSoftnessOwn && SelfTestDeletes( written, "lamp_radius" )
				&& SelfTestDeletes( written, "shadow_softness" ),
				"WP-J10 LS-02: a 0 lamp and no shadow_softness write no key and delete a stale one" );

	idDict explicitOne = lamp;
	explicitOne.Set( "lamp_radius", "32" );
	explicitOne.Set( "shadow_softness", "1" );
	const bool explicitSame = SelfTestRoundTrip( explicitOne, first, second, written );
	test.Check( explicitSame && first.lampRadius == 32.0f && first.shadowSoftnessOwn && first.shadowSoftness == 1.0f
				&& idStr::Cmp( written.GetString( "lamp_radius" ), "32" ) == 0 && idStr::Cmp( written.GetString( "shadow_softness" ), "1" ) == 0,
				"WP-J10 LS-03: an explicit shadow_softness 1 is a key of its own, unlike no key at all" );

	// a value above the range clamps, and a negative, a nan or an empty value reads as no key: 0
	static const char* const radiusValues[] = { "500", "-4", "nan", "", "inf" };
	static const float radiusRead[] = { 256.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	// a value outside 0.4 to 4 clamps, and 0, a nan, an empty value or text is no key at all, which leaves the softness at 1
	static const char* const softnessValues[] = { "0.1", "16", "0", "nan", "", "abc" };
	static const bool softnessOwn[] = { true, true, false, false, false, false };
	static const float softnessRead[] = { 0.4f, 4.0f, 1.0f, 1.0f, 1.0f, 1.0f };
	static const int numRadiusValues = sizeof( radiusValues ) / sizeof( radiusValues[ 0 ] );
	static const int numSoftnessValues = sizeof( softnessValues ) / sizeof( softnessValues[ 0 ] );
	bool junkOK = true;
	for( int i = 0; i < numRadiusValues; i++ )
	{
		idDict junk = lamp;
		junk.Set( "lamp_radius", radiusValues[ i ] );
		junk.Delete( "shadow_softness" );
		first.FromDict( &junk );
		junkOK &= first.lampRadius == radiusRead[ i ];
	}
	for( int i = 0; i < numSoftnessValues; i++ )
	{
		idDict junk = lamp;
		junk.Delete( "lamp_radius" );
		junk.Set( "shadow_softness", softnessValues[ i ] );
		first.FromDict( &junk );
		junkOK &= first.shadowSoftnessOwn == softnessOwn[ i ] && first.shadowSoftness == softnessRead[ i ];
	}
	test.Check( junkOK, "WP-J10 LS-04: lamp_radius clamps to 256 and reads 0 for a negative, a nan, an inf or an empty value; shadow_softness clamps to 0.4 and 4 and is no key for 0, a nan, an empty value or text" );

	first.FromDict( &lamp );
	first.DefaultProjected();
	test.Check( first.lampRadius == 24.0f && first.shadowSoftnessOwn && first.shadowSoftness == 2.0f,
				"WP-J10 LS-05: a type switch keeps the lamp's radius and the shadow's softness" );

	// the game's own reader ( idGameEdit::ParseSpawnArgsToRenderLight -> ParseLightShapeKeys, d3xp/Light.cpp ), which the
	// renderer takes, over the same values: it must agree with the editor's on every one ( review G-1 of the Qwen pass )
	bool gameOK = true;
	for( int i = 0; i < numRadiusValues; i++ )
	{
		idDict junk = lamp;
		junk.Set( "lamp_radius", radiusValues[ i ] );
		junk.Delete( "shadow_softness" );
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &junk, &parsed );
		first.FromDict( &junk );
		gameOK &= parsed.lampRadius == radiusRead[ i ] && parsed.lampRadius == first.lampRadius && parsed.shadowSoftness == 0.0f;
	}
	for( int i = 0; i < numSoftnessValues; i++ )
	{
		idDict junk = lamp;
		junk.Delete( "lamp_radius" );
		junk.Set( "shadow_softness", softnessValues[ i ] );
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &junk, &parsed );
		first.FromDict( &junk );
		gameOK &= ( parsed.shadowSoftness > 0.0f ) == softnessOwn[ i ] && ( !softnessOwn[ i ] || parsed.shadowSoftness == softnessRead[ i ] )
				  && ( parsed.shadowSoftness > 0.0f ) == first.shadowSoftnessOwn && parsed.lampRadius == 0.0f;
	}
	{
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &lamp, &parsed );
		gameOK &= parsed.lampRadius == 24.0f && parsed.shadowSoftness == 2.0f;
	}
	// the sun's angular diameter over the same two readers: it is read on every light, though the renderer takes it only on a sun
	static const char* const sunAngleValues[] = { "0.53", "45", "-1", "nan", "inf", "" };
	static const float sunAngleRead[] = { 0.53f, 30.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	static const int numSunAngleValues = sizeof( sunAngleValues ) / sizeof( sunAngleValues[ 0 ] );
	for( int i = 0; i < numSunAngleValues; i++ )
	{
		idDict junk = lamp;
		junk.Delete( "lamp_radius" );
		junk.Delete( "shadow_softness" );
		junk.Set( "sun_angle", sunAngleValues[ i ] );
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &junk, &parsed );
		first.FromDict( &junk );
		gameOK &= parsed.sunAngle == sunAngleRead[ i ] && parsed.sunAngle == first.sunAngle;
	}
	test.Check( gameOK, "WP-J10 LS-06: the game's parser ( ParseLightShapeKeys ) reads every LS-04 value and every sun_angle as the editor does, and 24 / 2 as written" );

	// a sun's own angular diameter: the round trip, a 0 that writes no key, and the same clamps and values that are not numbers
	idDict sun;
	sun.Set( "classname", "light" );
	sun.Set( "parallel", "1" );
	sun.Set( "light_radius", "2048 2048 1024" );
	sun.Set( "light_center", "4 4 32" );
	sun.Set( "sun_angle", "0.53" );
	const bool sunSame = SelfTestRoundTrip( sun, first, second, written );
	const bool sunAngleSame = sunSame && first.lightType == LIGHT_SUN && first.sunAngle == 0.53f && second.sunAngle == 0.53f
				&& idStr::Cmp( written.GetString( "sun_angle" ), "0.53" ) == 0;

	idDict sunPoint = sun;
	sunPoint.Set( "sun_angle", "0" );
	const bool sunPointSame = SelfTestRoundTrip( sunPoint, first, second, written );
	const bool sunAngleNoKey = sunPointSame && first.sunAngle == 0.0f && SelfTestDeletes( written, "sun_angle" );

	// a value above the range clamps to 30, and a negative, a nan, an inf, an empty value or text reads as no key: 0
	static const char* const sunAngleJunkValues[] = { "45", "-1", "nan", "inf", "", "abc" };
	static const float sunAngleJunkRead[] = { 30.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	static const int numSunAngleJunkValues = sizeof( sunAngleJunkValues ) / sizeof( sunAngleJunkValues[ 0 ] );
	bool sunAngleOK = true;
	for( int i = 0; i < numSunAngleJunkValues; i++ )
	{
		idDict junk = sun;
		junk.Set( "sun_angle", sunAngleJunkValues[ i ] );
		first.FromDict( &junk );
		sunAngleOK &= first.sunAngle == sunAngleJunkRead[ i ];
	}
	test.Check( sunAngleSame && sunAngleNoKey && sunAngleOK,
				"WP-J10 LS-07: a sun's sun_angle round trips, a 0 writes no key and deletes a stale one, and it clamps to 30 and reads 0 for a negative, a nan, an inf, an empty value or text" );
}
// ---- END TRACK J ----

// ---- TRACK J ( J-d editor ): the panel's tint and intensity ( LE-TI-01 to 04 ) and a sun aimed by angle, in the panel and by
// the TrenchBroom keys sun_azimuth and sun_elevation ( LS-08 to LS-13 ), the keys as idLight's ParseSunAimKeys reads them
// ( d3xp/Light.cpp )
static void SelfTestTintAndSunAim( LightSelfTest& test )
{
	// ---- the tint and the intensity: the panel's frame is PanelTintSync, then an edit's PanelTintSet
	bool valid = false;
	idVec3 shown( 1.0f, 1.0f, 1.0f );
	idVec3 tint( 1.0f, 1.0f, 1.0f );
	float intensity = 1.0f;

	LightInfo warm;
	warm.DefaultPoint();
	warm.color.Set( 0.8f, 0.6f, 0.4f );
	const idVec3 warmColor = warm.color;
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool readOK = valid && intensity == 1.0f && tint == warmColor;
	// the owner's case: the tint dragged down, a frame, and dragged back up
	tint = warmColor * 0.25f;
	PanelTintSet( warm, tint, intensity, shown );
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool darkOK = intensity == 1.0f && warm.color.Compare( idVec3( 0.2f, 0.15f, 0.1f ), 1e-6f ) && tint.Compare( idVec3( 0.2f, 0.15f, 0.1f ), 1e-6f );
	tint = warmColor;
	PanelTintSet( warm, tint, intensity, shown );
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	test.Check( readOK && darkOK && intensity == 1.0f && warm.color == warmColor && tint == warmColor,
				"J-d editor LE-TI-01: a tint darkened and then restored leaves the intensity at 1 and gives the same _color back" );

	// blown out: the intensity above 1 over the same tint, a tint edit under it, and the intensity back down
	PanelTintSet( warm, tint, 3.0f, shown );
	intensity = 3.0f;
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool blownOK = intensity == 3.0f && tint == warmColor && warm.color.Compare( idVec3( 2.4f, 1.8f, 1.2f ), 1e-5f );
	tint.Set( 0.5f, 0.5f, 1.0f );
	PanelTintSet( warm, tint, intensity, shown );
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool blownTintOK = intensity == 3.0f && tint == idVec3( 0.5f, 0.5f, 1.0f ) && warm.color.Compare( idVec3( 1.5f, 1.5f, 3.0f ), 1e-5f );
	// off and on again: the tint is kept through an intensity of 0
	PanelTintSet( warm, tint, 0.0f, shown );
	intensity = 0.0f;
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool offOK = warm.color == vec3_zero && intensity == 0.0f && tint == idVec3( 0.5f, 0.5f, 1.0f );
	PanelTintSet( warm, tint, 1.0f, shown );
	test.Check( blownOK && blownTintOK && offOK && warm.color == idVec3( 0.5f, 0.5f, 1.0f ),
				"J-d editor LE-TI-02: an intensity above 1 blows the light out past the tint, a tint edit keeps it, and an intensity of 0 keeps the tint" );

	// a stored _color below, at and above white splits into a tint of channels 0 to 1 and an intensity of 1 or more, and back
	static const idVec3 storedColors[] = { idVec3( 0.25f, 0.5f, 0.125f ), idVec3( 1.0f, 1.0f, 1.0f ), idVec3( 1.0f, 0.5f, 0.25f ),
										   idVec3( 2.0f, 1.0f, 0.5f ), idVec3( 0.3f, 6.0f, 1.5f ), idVec3( 0.0f, 0.0f, 0.0f )
										 };
	static const float storedIntensity[] = { 1.0f, 1.0f, 1.0f, 2.0f, 6.0f, 1.0f };
	static const int numStoredColors = sizeof( storedColors ) / sizeof( storedColors[ 0 ] );
	bool splitOK = true;
	for( int i = 0; i < numStoredColors; i++ )
	{
		idVec3 splitTint;
		float splitIntensity = 0.0f;
		PanelTintSplit( storedColors[ i ], splitTint, splitIntensity );
		LightInfo back;
		back.DefaultPoint();
		idVec3 backShown;
		PanelTintSet( back, splitTint, splitIntensity, backShown );
		splitOK &= splitIntensity == storedIntensity[ i ] && Max3( splitTint.x, splitTint.y, splitTint.z ) <= 1.0f
				   && back.color.Compare( storedColors[ i ], 1e-6f ) && backShown == back.color;
		// below and at white the tint is the colour itself, so the picker shows what the map holds
		splitOK &= ( storedIntensity[ i ] > 1.0f ) || splitTint == storedColors[ i ];
	}
	test.Check( splitOK, "J-d editor LE-TI-03: _color below, at and above white splits into its tint and an intensity of 1 or its excess, and tint * intensity gives it back" );

	// a colour changed from outside the two controls ( an undo, Cancel, the T modal ) is split afresh; an untouched one is not
	PanelTintSet( warm, idVec3( 0.2f, 0.2f, 0.2f ), 4.0f, shown );
	tint.Set( 0.2f, 0.2f, 0.2f );
	intensity = 4.0f;
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool keptOK = intensity == 4.0f && tint == idVec3( 0.2f, 0.2f, 0.2f );
	warm.color.Set( 3.0f, 1.5f, 0.75f );
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	const bool outsideOK = intensity == 3.0f && tint.Compare( idVec3( 1.0f, 0.5f, 0.25f ), 1e-6f ) && shown == warm.color;
	valid = false;		// a selection ( Reset ) of a light with the colour the pair last stood for
	tint.Set( 0.75f, 0.375f, 0.1875f );
	intensity = 4.0f;
	PanelTintSync( warm.color, valid, shown, tint, intensity );
	test.Check( keptOK && outsideOK && valid && intensity == 3.0f && tint.Compare( idVec3( 1.0f, 0.5f, 0.25f ), 1e-6f ),
				"J-d editor LE-TI-04: the pair is kept while _color is its own, and split again after a change from outside or a selection" );

	// ---- the sun's aim. The angles and the directions they stand for, negative components and both poles among them
	static const float aims[][ 2 ] = { { 0.0f, 45.0f }, { 90.0f, 0.0f }, { 180.0f, 30.0f }, { 225.0f, 60.0f }, { 315.0f, -30.0f },
									   { 135.0f, -75.0f }, { 30.0f, 90.0f }, { 200.0f, -90.0f }, { 359.5f, 0.5f }, { 45.0f, 35.2644f }
									 };
	static const int numAims = sizeof( aims ) / sizeof( aims[ 0 ] );
	const float root2 = idMath::Sqrt( 2.0f );
	bool aimOK = SunAimCenter( 0.0f, 45.0f, 2.0f ).Compare( idVec3( root2, 0.0f, root2 ), 1e-5f )
				 && SunAimCenter( 90.0f, 0.0f, 3.0f ).Compare( idVec3( 0.0f, 3.0f, 0.0f ), 1e-5f )
				 && SunAimCenter( 180.0f, 0.0f, 1.0f ).Compare( idVec3( -1.0f, 0.0f, 0.0f ), 1e-5f )
				 && SunAimCenter( 270.0f, 0.0f, 1.0f ).Compare( idVec3( 0.0f, -1.0f, 0.0f ), 1e-5f )
				 && SunAimCenter( 123.0f, 90.0f, 5.0f ).Compare( idVec3( 0.0f, 0.0f, 5.0f ), 1e-5f )
				 && SunAimCenter( 45.0f, -90.0f, 5.0f ).Compare( idVec3( 0.0f, 0.0f, -5.0f ), 1e-5f )
				 && SunAimCenter( 225.0f, -45.0f, 2.0f ).Compare( idVec3( -1.0f, -1.0f, -root2 ), 1e-5f );
	for( int i = 0; i < numAims; i++ )
	{
		float azimuth = 77.0f;
		float elevation = 0.0f;
		SunAimFromCenter( SunAimCenter( aims[ i ][ 0 ], aims[ i ][ 1 ], 48.0f ), azimuth, elevation );
		const bool pole = idMath::Fabs( aims[ i ][ 1 ] ) == 90.0f;
		// at a pole the direction holds no azimuth, and the one passed in is kept
		aimOK &= SelfTestNear( elevation, aims[ i ][ 1 ], 1e-3f ) && SelfTestNear( azimuth, pole ? 77.0f : aims[ i ][ 0 ], 1e-3f );
	}
	{
		float azimuth = 77.0f;
		float elevation = 0.0f;
		SunAimFromCenter( vec3_zero, azimuth, elevation );
		aimOK &= elevation == 90.0f && azimuth == 77.0f && SunAimLength( vec3_zero ) == SUN_AIM_DEFAULT_LENGTH
				 && SelfTestNear( SunAimLength( idVec3( 3.0f, 4.0f, 12.0f ) ), 13.0f, 1e-4f );
		aimOK &= SunAimWrapAzimuth( 360.0f ) == 360.0f && SunAimWrapAzimuth( 0.0f ) == 0.0f && SelfTestNear( SunAimWrapAzimuth( -90.0f ), 270.0f, 1e-4f )
				 && SelfTestNear( SunAimWrapAzimuth( 765.0f ), 45.0f, 1e-4f );
		aimOK &= idStr::Cmp( SunAimKeyText( 29.999998f ), "30" ) == 0 && idStr::Cmp( SunAimKeyText( 359.99997f ), "0" ) == 0
				 && idStr::Cmp( SunAimKeyText( -0.0001f ), "0" ) == 0 && idStr::Cmp( SunAimKeyText( -37.5f ), "-37.5" ) == 0
				 && idStr::Cmp( SunAimKeyText( 100.0f ), "100" ) == 0 && idStr::Cmp( SunAimKeyText( 0.125f ), "0.125" ) == 0;
	}
	test.Check( aimOK, "J-d editor LS-08: azimuth 0 = +X and 90 = +Y, the elevation above the horizon; a direction gives its angles back, negative components and the poles too, where the azimuth is kept; the wrap and the key text" );

	// the game's reader ( idGameEdit::ParseSpawnArgsToRenderLight -> ParseSunAimKeys ) against the editor's over every aim, on a
	// texture sun with a light_center ( its length kept ), on one without ( length 64 ) and on an emitter sun
	idDict sun;
	sun.Set( "classname", "light" );
	sun.Set( "parallel", "1" );
	sun.Set( "light_radius", "2048 2048 1024" );
	sun.Set( "light_center", "-3 4 -12" );
	sun.Set( "texture", "lights/squarelight1" );
	idDict bareSun = sun;
	bareSun.Delete( "light_center" );
	idDict emitterSun = bareSun;
	emitterSun.Delete( "parallel" );
	emitterSun.Delete( "texture" );
	emitterSun.Set( "emitter", "1" );
	emitterSun.Set( "emit_shape", "sun" );
	const idDict* const sunDicts[] = { &sun, &bareSun, &emitterSun };
	static const float sunLengths[] = { 13.0f, SUN_AIM_DEFAULT_LENGTH, SUN_AIM_DEFAULT_LENGTH };
	bool parityOK = true;
	for( int d = 0; d < 3; d++ )
	{
		for( int i = 0; i < numAims; i++ )
		{
			idDict aimed = *sunDicts[ d ];
			aimed.Set( "sun_azimuth", idStr( aims[ i ][ 0 ] ).c_str() );
			aimed.Set( "sun_elevation", idStr( aims[ i ][ 1 ] ).c_str() );
			renderLight_t parsed;
			gameEdit->ParseSpawnArgsToRenderLight( &aimed, &parsed );
			LightInfo read;
			read.FromDict( &aimed );
			const idVec3 expected = SunAimCenter( aims[ i ][ 0 ], aims[ i ][ 1 ], sunLengths[ d ] );
			parityOK &= parsed.parallel && read.lightType == LIGHT_SUN && read.hasSunAngles && read.hasCenter
						&& parsed.lightCenter.Compare( expected, 1e-3f ) && read.lightCenter.Compare( parsed.lightCenter, 1e-4f );
		}
	}
	test.Check( parityOK, "J-d editor LS-09: the game's parser ( ParseSunAimKeys ) and the editor read sun_azimuth and sun_elevation alike on a texture sun, a sun without light_center and an emitter sun, over light_center and at its length" );

	// one key of the pair, values that are not numbers, and lights the keys do not belong to
	static const char* const azimuthValues[] = { "120", NULL, "", "nan", "inf", "abc", "-90", "30" };
	static const char* const elevationValues[] = { NULL, "10", "20", "-20", "", "nan", "abc", "inf" };
	static const float pairAzimuth[] = { 120.0f, 0.0f, 0.0f, 0.0f, -1.0f, -1.0f, -90.0f, 30.0f };		// -1: neither key is a number, the light is as without them
	static const float pairElevation[] = { 45.0f, 10.0f, 20.0f, -20.0f, 0.0f, 0.0f, 45.0f, 45.0f };
	static const int numPairs = sizeof( azimuthValues ) / sizeof( azimuthValues[ 0 ] );
	bool pairOK = true;
	for( int i = 0; i < numPairs; i++ )
	{
		idDict aimed = sun;
		if( azimuthValues[ i ] != NULL )
		{
			aimed.Set( "sun_azimuth", azimuthValues[ i ] );
		}
		if( elevationValues[ i ] != NULL )
		{
			aimed.Set( "sun_elevation", elevationValues[ i ] );
		}
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &aimed, &parsed );
		LightInfo read;
		read.FromDict( &aimed );
		const bool absent = pairAzimuth[ i ] == -1.0f;
		const idVec3 expected = absent ? idVec3( -3.0f, 4.0f, -12.0f ) : SunAimCenter( pairAzimuth[ i ], pairElevation[ i ], 13.0f );
		pairOK &= parsed.lightCenter.Compare( expected, 1e-3f ) && read.lightCenter.Compare( parsed.lightCenter, 1e-4f ) && read.hasSunAngles == !absent;
		if( absent )
		{
			// keys that are not numbers are deleted on a write, and the sun keeps its light_center
			idDict written;
			read.ToDict( &written );
			pairOK &= SelfTestDeletes( written, "sun_azimuth" ) && SelfTestDeletes( written, "sun_elevation" )
					  && idStr::Cmp( written.GetString( "light_center" ), "-3 4 -12" ) == 0;
		}
	}
	{
		// a point light and a spot with the keys: the game leaves light_center alone, and so does the editor
		idDict point = sun;
		point.Delete( "parallel" );
		point.Set( "sun_azimuth", "120" );
		point.Set( "sun_elevation", "10" );
		renderLight_t parsed;
		gameEdit->ParseSpawnArgsToRenderLight( &point, &parsed );
		LightInfo read;
		read.FromDict( &point );
		idDict written;
		read.ToDict( &written );
		pairOK &= !parsed.parallel && parsed.lightCenter == idVec3( -3.0f, 4.0f, -12.0f ) && read.lightType == LIGHT_POINT
				  && read.lightCenter == parsed.lightCenter && read.hasSunAngles
				  && SelfTestDeletes( written, "sun_azimuth" ) && SelfTestDeletes( written, "sun_elevation" );

		idDict spot = sun;
		spot.Delete( "light_center" );
		spot.Delete( "light_radius" );
		spot.Set( "light_target", "0 0 -256" );
		spot.Set( "light_up", "0 -128 0" );
		spot.Set( "light_right", "-128 0 0" );
		spot.Set( "sun_azimuth", "120" );
		gameEdit->ParseSpawnArgsToRenderLight( &spot, &parsed );
		LightInfo spotRead;
		spotRead.FromDict( &spot );
		pairOK &= !parsed.pointLight && parsed.lightCenter == vec3_zero && spotRead.lightType == LIGHT_SPOT && spotRead.lightCenter == vec3_zero;
	}
	test.Check( pairOK, "J-d editor LS-10: a missing sun_azimuth reads 0 and a missing sun_elevation 45; an empty value, text, a nan or an inf is absent, in the game as in the editor; a point light and a spot ignore the keys, and a write deletes them there" );

	// the round trip: a sun with the keys writes both and a light_center that agrees with them; a sun without writes neither
	LightInfo first;
	LightInfo second;
	idDict written;
	idDict keyed = sun;
	keyed.Set( "sun_azimuth", "30" );
	keyed.Set( "sun_elevation", "60" );
	const bool keyedSame = SelfTestRoundTrip( keyed, first, second, written );
	idVec3 writtenCenter;
	written.GetVector( "light_center", "0 0 0", writtenCenter );
	const bool keyedOK = keyedSame && first.hasSunAngles && second.hasSunAngles
						 && idStr::Cmp( written.GetString( "sun_azimuth" ), "30" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "60" ) == 0
						 && writtenCenter.Compare( SunAimCenter( 30.0f, 60.0f, 13.0f ), 1e-2f )
						 && second.lightCenter.Compare( first.lightCenter, 2e-2f ) && second.hasCenter;
	// one key of the pair comes back as both, and an aim changed in the panel is what the keys then say
	idDict half = sun;
	half.Set( "sun_elevation", "20" );
	const bool halfSame = SelfTestRoundTrip( half, first, second, written );
	const bool halfOK = halfSame && idStr::Cmp( written.GetString( "sun_azimuth" ), "0" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "20" ) == 0;
	bool aimValid = false;
	idVec3 aimShown;
	float panelAzimuth = 0.0f;
	float panelElevation = 0.0f;
	PanelSunAimSync( first, aimValid, aimShown, panelAzimuth, panelElevation );
	const bool panelReadOK = SelfTestNear( panelAzimuth, 0.0f, 1e-3f ) && SelfTestNear( panelElevation, 20.0f, 1e-3f );
	panelAzimuth = -135.0f;
	panelElevation = -15.0f;
	PanelSunAimSet( first, panelAzimuth, panelElevation, aimShown );
	written.Clear();
	first.ToDict( &written );
	const bool panelWriteOK = panelAzimuth == 225.0f && SelfTestNear( first.lightCenter.Length(), 13.0f, 1e-3f ) && first.lightCenter.x < 0.0f
							  && first.lightCenter.y < 0.0f && first.lightCenter.z < 0.0f
							  && idStr::Cmp( written.GetString( "sun_azimuth" ), "225" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "-15" ) == 0;
	// without the keys: light_center only, as before
	const bool plainSame = SelfTestRoundTrip( sun, first, second, written );
	const bool plainOK = plainSame && !first.hasSunAngles && first.lightCenter == idVec3( -3.0f, 4.0f, -12.0f ) && second.lightCenter == first.lightCenter
						 && SelfTestDeletes( written, "sun_azimuth" ) && SelfTestDeletes( written, "sun_elevation" )
						 && idStr::Cmp( written.GetString( "light_center" ), "-3 4 -12" ) == 0;
	test.Check( keyedOK && halfOK && panelReadOK && panelWriteOK && plainOK,
				"J-d editor LS-11: a sun with sun_azimuth or sun_elevation round trips and writes both with a light_center that agrees; a panel aim becomes the keys; a sun without them writes light_center only" );

	// the panel's sliders: they keep light_center's length, wrap the azimuth, hold it through a pole, give a sun without a
	// centre one, and follow a centre changed from outside ( the Center drag, AUTO )
	LightInfo panelSun;
	panelSun.DefaultSun();
	const float defaultLength = panelSun.lightCenter.Length();
	aimValid = false;
	PanelSunAimSync( panelSun, aimValid, aimShown, panelAzimuth, panelElevation );
	const bool defaultOK = panelSun.hasCenter && SelfTestNear( panelAzimuth, 45.0f, 1e-3f ) && SelfTestNear( panelElevation, RAD2DEG( idMath::ATan( 32.0f, idMath::Sqrt( 32.0f ) ) ), 1e-3f );
	panelAzimuth = 250.0f;
	panelElevation = 90.0f;
	PanelSunAimSet( panelSun, panelAzimuth, panelElevation, aimShown );
	PanelSunAimSync( panelSun, aimValid, aimShown, panelAzimuth, panelElevation );
	const bool poleOK = panelAzimuth == 250.0f && panelElevation == 90.0f && panelSun.lightCenter.Compare( idVec3( 0.0f, 0.0f, defaultLength ), 1e-3f );
	panelElevation = 10.0f;
	PanelSunAimSet( panelSun, panelAzimuth, panelElevation, aimShown );
	const bool backOK = panelSun.lightCenter.Compare( SunAimCenter( 250.0f, 10.0f, defaultLength ), 1e-3f ) && panelSun.lightCenter.x < 0.0f && panelSun.lightCenter.y < 0.0f;
	panelSun.lightCenter.Set( 0.0f, -8.0f, 0.0f );		// the Center drag, below 0
	PanelSunAimSync( panelSun, aimValid, aimShown, panelAzimuth, panelElevation );
	const bool outsideAimOK = SelfTestNear( panelAzimuth, 270.0f, 1e-3f ) && SelfTestNear( panelElevation, 0.0f, 1e-3f );
	panelSun.hasCenter = false;							// Center unticked: straight up, as the renderer reads no key
	PanelSunAimSync( panelSun, aimValid, aimShown, panelAzimuth, panelElevation );
	const bool noCenterOK = panelElevation == 90.0f && SelfTestNear( panelAzimuth, 270.0f, 1e-3f );
	panelElevation = 30.0f;
	PanelSunAimSet( panelSun, panelAzimuth, panelElevation, aimShown );
	test.Check( defaultOK && poleOK && backOK && outsideAimOK && noCenterOK && panelSun.hasCenter
				&& panelSun.lightCenter.Compare( SunAimCenter( 270.0f, 30.0f, SUN_AIM_DEFAULT_LENGTH ), 1e-3f ),
				"J-d editor LS-12: the sliders keep light_center's length, hold the azimuth through straight up, follow a centre changed elsewhere and give a sun without a centre one" );

	// a new sun has its centre and writes it ( DefaultSun used to leave hasCenter off, so ToDict deleted the key ), and a light
	// that came with the keys keeps them through a type switch and back
	LightInfo newSun;
	newSun.DefaultPoint();
	newSun.DefaultSun();
	written.Clear();
	newSun.ToDict( &written );
	const bool newSunOK = newSun.hasCenter && idStr::Cmp( written.GetString( "light_center" ), "4 4 32" ) == 0 && SelfTestDeletes( written, "sun_azimuth" );
	LightInfo switched;
	switched.FromDict( &keyed );
	switched.DefaultPoint();
	written.Clear();
	switched.ToDict( &written );
	const bool asPointOK = switched.hasSunAngles && SelfTestDeletes( written, "sun_azimuth" ) && SelfTestDeletes( written, "sun_elevation" );
	switched.DefaultSun();
	written.Clear();
	switched.ToDict( &written );
	test.Check( newSunOK && asPointOK && idStr::Cmp( written.GetString( "sun_azimuth" ), "45" ) == 0 && written.GetString( "sun_elevation" )[ 0 ] != '\0'
				&& idStr::Cmp( written.GetString( "light_center" ), "4 4 32" ) == 0,
				"J-d editor LS-13: a new sun has its light_center and writes it; a light with the sun keys loses them as a point light and writes them again as a sun" );
}
// ---- END TRACK J ----

// ---- TRACK J ( J-d editor, phase 2 ): the Carbon review's fixes that a check without an entity can hold ( LE-RF-01.. )
static void SelfTestReviewFixesJ( LightSelfTest& test )
{
	LightInfo first;
	LightInfo second;
	idDict written;

	// C5: a light_origin fixture keeps its "rotation"; the light's own axis goes to light_rotation and reads back
	idDict fixture;
	fixture.Set( "classname", "light" );
	fixture.Set( "origin", "64 0 32" );
	fixture.Set( "light_origin", "64 0 96" );
	fixture.Set( "model", "models/mapobjects/lights/fixture.lwo" );
	fixture.Set( "rotation", "0 1 0 -1 0 0 0 0 1" );
	fixture.Set( "light_radius", "200 200 200" );
	fixture.Set( "texture", "lights/squarelight1" );
	const bool fixtureSame = SelfTestRoundTrip( fixture, first, second, written );
	idMat3 writtenAxis;
	const bool fixtureOK = fixtureSame && first.hasLightOrigin && first.hasEntityRotation && written.FindKey( "rotation" ) == NULL
						   && written.GetMatrix( "light_rotation", "1 0 0 0 1 0 0 0 1", writtenAxis ) && writtenAxis.Compare( first.angles.ToMat3(), 1e-5f )
						   && first.angles.ToMat3().Compare( idMat3( 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f ), 1e-5f );
	// turned in the editor: the fixture's key is still not written, the light's axis is
	first.angles.yaw += 30.0f;
	written.Clear();
	first.ToDict( &written );
	idDict turned = fixture;
	SelfTestMerge( turned, written );
	second.FromDict( &turned );
	const bool turnedOK = idStr::Cmp( turned.GetString( "rotation" ), "0 1 0 -1 0 0 0 0 1" ) == 0 && second.angles.ToMat3().Compare( first.angles.ToMat3(), 1e-4f );
	// a light without light_origin still loses a matrix rotation to "angles", as before
	idDict plain = fixture;
	plain.Delete( "light_origin" );
	plain.Delete( "model" );
	const bool plainSame = SelfTestRoundTrip( plain, first, second, written );
	test.Check( fixtureOK && turnedOK && plainSame && !first.hasEntityRotation && SelfTestDeletes( written, "rotation" ) && SelfTestDeletes( written, "light_rotation" ),
				"J-d editor LE-RF-01 ( C5 ): a light_origin fixture keeps its rotation key and the light's axis round trips through light_rotation; another light writes angles as before" );

	// C6: a fog light is still one after a type switch, with its material, its edited distance and its style
	idDict fog;
	fog.Set( "classname", "light" );
	fog.Set( "light_radius", "256 256 256" );
	fog.Set( "texture", "fogs/basicFog" );
	fog.Set( "shaderParm3", "600" );
	fog.Set( "style", "3" );
	LightInfo fogLight;
	fogLight.FromDict( &fog );
	const bool fogRead = LightIsFogLight( fogLight ) && fogLight.lightStyle == 3;
	fogLight.fogParm3 = 900.0f;
	fogLight.fogParm3Edited = true;
	fogLight.DefaultProjected();
	written.Clear();
	fogLight.ToDict( &written );
	const bool fogSpotOK = LightIsFogLight( fogLight ) && fogLight.strTexture.Icmp( "fogs/basicFog" ) == 0 && fogLight.lightStyle == 3
						   && idStr::Icmp( written.GetString( "texture" ), "fogs/basicFog" ) == 0 && written.GetFloat( "shaderParm3" ) == 900.0f
						   && written.GetInt( "style", "-1" ) == 3;
	fogLight.DefaultSun();
	written.Clear();
	fogLight.ToDict( &written );
	const bool fogSunOK = fogLight.lightStyle == 3 && SelfTestDeletes( written, "style" ) && idStr::Icmp( written.GetString( "texture" ), "fogs/basicFog" ) == 0;
	fogLight.DefaultPoint();
	written.Clear();
	fogLight.ToDict( &written );
	test.Check( fogRead && fogSpotOK && fogSunOK && written.GetInt( "style", "-1" ) == 3 && LightIsFogLight( fogLight ),
				"J-d editor LE-RF-02 ( C6 ): a type switch keeps the light's material and style: a fog light stays one with its edited distance; a sun writes no style and gives it back" );

	// C4: emit keys edited as an emitter and kept by a switch to Texture reach the dict of a commit
	idDict live;
	live.Set( "classname", "light" );
	live.Set( "light_radius", "300 300 300" );
	live.Set( "emitter", "1" );
	live.Set( "emit_shape", "omni" );
	live.Set( "emit_size", "40" );
	LightInfo emitterLight;
	emitterLight.FromDict( &live );
	emitterLight.emitter.size = 77.0f;
	emitterLight.emitter.pattern = EMP_NONE + 1;
	emitterLight.autoRange = false;
	written.Clear();
	emitterLight.ToDict( &written );		// the preview, as TempApplyChanges puts it on the entity
	SelfTestMerge( live, written );
	const idStr sizeKey = live.GetString( "emit_size" );
	const idStr patternKey = live.GetString( "emit_pattern" );
	SwitchToTexture( emitterLight );
	written.Clear();
	emitterLight.ToDict( &written );
	SelfTestMerge( live, written );
	idDict bare;
	emitterLight.ToDict( &bare );
	idDict commitDict;
	LightCommitDict( emitterLight, &live, commitDict );
	test.Check( !emitterLight.emitter.enabled && emitterLight.hasEmitterBlock && sizeKey.Length() > 0 && patternKey.Length() > 0
				&& bare.FindKey( "emit_size" ) == NULL
				&& idStr::Cmp( commitDict.GetString( "emitter" ), "0" ) == 0 && sizeKey.Cmp( commitDict.GetString( "emit_size" ) ) == 0
				&& patternKey.Cmp( commitDict.GetString( "emit_pattern" ) ) == 0 && commitDict.GetFloat( "emit_size" ) == 77.0f,
				"J-d editor LE-RF-03 ( C4 ): a commit after Emitter -> Texture carries the kept emit keys with their edited values and emitter 0" );

	// C8, C10: what a frame's edits may not leave on the light
	LightInfo guarded;
	guarded.DefaultPoint();
	guarded.origin.Set( 10.0f, 20.0f, 30.0f );
	LightInfo was = guarded;
	const float nanValue = strtof( "nan", NULL );		// as a field takes a typed "nan" or "inf"
	const float infValue = strtof( "inf", NULL );
	guarded.origin.y = nanValue;
	guarded.color.x = infValue;
	guarded.fogEdge = nanValue;
	guarded.lightRadius.Set( 0.0f, -5.0f, 80.0f );
	PanelGuardEdits( guarded, was );
	const bool floatsOK = guarded.origin == was.origin && guarded.color == was.color && guarded.fogEdge == was.fogEdge
						  && guarded.lightRadius == idVec3( 1.0f, 1.0f, 80.0f );
	// a light that came with a zero radius is left alone until its radius is edited
	LightInfo zeroRadius = was;
	zeroRadius.lightRadius.Zero();
	LightInfo zeroWas = zeroRadius;
	zeroRadius.origin.x += 1.0f;
	PanelGuardEdits( zeroRadius, zeroWas );
	LightInfo spot;
	spot.DefaultProjected();
	const LightInfo spotWas = spot;
	spot.lightTarget.Zero();
	spot.lightRight *= 2.0f;
	spot.lightUp.Set( 0.0f, 1e-3f, 0.0f );
	PanelGuardEdits( spot, spotWas );
	LightInfo emitterGuard;
	emitterGuard.FromDict( &live );
	SwitchToEmitter( emitterGuard, live );
	const LightInfo emitterWas = emitterGuard;
	emitterGuard.emitter.size = nanValue;
	emitterGuard.emitter.effectPhase = infValue;
	PanelGuardEdits( emitterGuard, emitterWas );
	test.Check( PanelFloatBad( nanValue ) && PanelFloatBad( infValue ) && floatsOK && zeroRadius.lightRadius == vec3_zero && spot.lightTarget == spotWas.lightTarget && spot.lightRight == spotWas.lightRight * 2.0f
				&& spot.lightUp == spotWas.lightUp && emitterGuard.emitter.size == emitterWas.emitter.size && emitterGuard.emitter.effectPhase == emitterWas.emitter.effectPhase,
				"J-d editor LE-RF-04 ( C8, C10 ): a nan or an inf goes back to the value before the frame, an edited radius stays at 1 or more, a spot vector edited to zero goes back" );

	// Neon 2.4: a sun's light_center keeps four decimals, so a unit direction is not turned by the write; a point light's keeps two
	idDict unitSun;
	unitSun.Set( "classname", "light" );
	unitSun.Set( "parallel", "1" );
	unitSun.Set( "light_radius", "2048 2048 1024" );
	unitSun.Set( "light_center", "0.2673 -0.5345 0.8018" );
	const bool unitSame = SelfTestRoundTrip( unitSun, first, second, written );
	const bool unitOK = unitSame && idStr::Cmp( written.GetString( "light_center" ), "0.2673 -0.5345 0.8018" ) == 0 && second.lightCenter.Compare( first.lightCenter, 1e-6f );
	LightInfo aimedSun = first;
	bool aimValid = false;
	idVec3 aimShown;
	float azimuth = 0.0f;
	float elevation = 0.0f;
	PanelSunAimSync( aimedSun, aimValid, aimShown, azimuth, elevation );
	azimuth = 33.3f;
	elevation = 41.7f;
	PanelSunAimSet( aimedSun, azimuth, elevation, aimShown );
	written.Clear();
	aimedSun.ToDict( &written );
	idVec3 aimedWritten;
	written.GetVector( "light_center", "0 0 0", aimedWritten );
	float writtenAzimuth = 0.0f;
	float writtenElevation = 0.0f;
	SunAimFromCenter( aimedWritten, writtenAzimuth, writtenElevation );
	unitSun.Delete( "parallel" );
	unitSun.Set( "light_center", "0.2673 -0.5345 0.8018" );
	first.FromDict( &unitSun );
	written.Clear();
	first.ToDict( &written );
	test.Check( unitOK && SelfTestNear( writtenAzimuth, 33.3f, 0.01f ) && SelfTestNear( writtenElevation, 41.7f, 0.01f )
				&& idStr::Cmp( written.GetString( "light_center" ), "0.27 -0.53 0.8" ) == 0,
				"J-d editor LE-RF-05 ( Neon 2.4 ): a sun's unit light_center is written at four decimals and an aim comes back within 0.01 degree; a point light's centre keeps two" );

	// ---- phase 3, the Carbon check of phases 1 and 2 ( V6, V9, V4 )
	// V6: the azimuth outlives the poles, in the keys as in the panel
	idDict poleSun;
	poleSun.Set( "classname", "light" );
	poleSun.Set( "parallel", "1" );
	poleSun.Set( "light_radius", "2048 2048 1024" );
	poleSun.Set( "sun_azimuth", "215" );
	poleSun.Set( "sun_elevation", "90" );
	const bool poleSame = SelfTestRoundTrip( poleSun, first, second, written );
	const bool poleKeysOK = poleSame && first.sunAzimuth == 215.0f && idStr::Cmp( written.GetString( "sun_azimuth" ), "215" ) == 0
							&& idStr::Cmp( written.GetString( "sun_elevation" ), "90" ) == 0 && second.sunAzimuth == 215.0f;
	aimValid = false;
	PanelSunAimSync( first, aimValid, aimShown, azimuth, elevation );
	const bool polePanelOK = azimuth == 215.0f && SelfTestNear( elevation, 90.0f, 1e-3f );
	// a sun at 45 taken to straight down in the panel, and its Center unticked: the keys keep its azimuth
	poleSun.Set( "sun_elevation", "45" );
	first.FromDict( &poleSun );
	aimValid = false;
	PanelSunAimSync( first, aimValid, aimShown, azimuth, elevation );
	elevation = -90.0f;
	PanelSunAimSet( first, azimuth, elevation, aimShown );
	written.Clear();
	first.ToDict( &written );
	const bool nadirOK = idStr::Cmp( written.GetString( "sun_azimuth" ), "215" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "-90" ) == 0;
	first.hasCenter = false;
	written.Clear();
	first.ToDict( &written );
	const bool uncentredOK = idStr::Cmp( written.GetString( "sun_azimuth" ), "215" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "90" ) == 0;
	// an elevation outside -90 to 90 is held at the pole, in the game as in the editor, and does not turn the azimuth
	poleSun.Set( "sun_azimuth", "30" );
	poleSun.Set( "sun_elevation", "120" );
	poleSun.Set( "light_center", "0 0 0.25" );
	renderLight_t parsed;
	gameEdit->ParseSpawnArgsToRenderLight( &poleSun, &parsed );
	first.FromDict( &poleSun );
	written.Clear();
	first.ToDict( &written );
	const bool clampOK = parsed.lightCenter.Compare( idVec3( 0.0f, 0.0f, 1.0f ), 1e-5f ) && first.lightCenter.Compare( parsed.lightCenter, 1e-6f )
						 && idStr::Cmp( written.GetString( "sun_azimuth" ), "30" ) == 0 && idStr::Cmp( written.GetString( "sun_elevation" ), "90" ) == 0;
	// a centre too short for four decimals is written a unit long, never as 0 0 0
	LightInfo tinySun;
	tinySun.DefaultSun();
	tinySun.lightCenter.Set( 0.00003f, 0.0f, -0.00004f );
	written.Clear();
	tinySun.ToDict( &written );
	test.Check( poleKeysOK && polePanelOK && nadirOK && uncentredOK && clampOK && idStr::Cmp( written.GetString( "light_center" ), "0.6 0 -0.8" ) == 0,
				"J-d editor LE-RF-06 ( V6 ): sun_azimuth is kept through straight up and down, sun_elevation is held to -90 to 90 by both parsers, and a tiny light_center is written a unit long" );

	// V9: a kept emitter block's emit_shape follows a type switch made as a texture light
	idDict omni;
	omni.Set( "classname", "light" );
	omni.Set( "light_radius", "300 300 300" );
	omni.Set( "emitter", "1" );
	omni.Set( "emit_shape", "omni" );
	omni.Set( "emit_size", "40" );
	LightInfo keptBlock;
	keptBlock.FromDict( &omni );
	SwitchToTexture( keptBlock );
	keptBlock.DefaultProjected();
	idDict keptCommit;
	LightCommitDict( keptBlock, &omni, keptCommit );
	const bool spotShapeOK = !keptBlock.emitter.enabled && keptBlock.hasEmitterBlock && idStr::Cmp( keptCommit.GetString( "emitter" ), "0" ) == 0
							 && idStr::Cmp( keptCommit.GetString( "emit_shape" ), "spot" ) == 0 && idStr::Cmp( keptCommit.GetString( "emit_size" ), "40" ) == 0;
	keptBlock.DefaultSun();
	keptCommit.Clear();
	LightCommitDict( keptBlock, &omni, keptCommit );
	// read back with the block switched on, as TrenchBroom would switch it
	idDict revived = omni;
	SelfTestMerge( revived, keptCommit );
	revived.Set( "emitter", "1" );
	LightInfo revivedLight;
	revivedLight.FromDict( &revived );
	test.Check( spotShapeOK && idStr::Cmp( keptCommit.GetString( "emit_shape" ), "sun" ) == 0 && revivedLight.emitter.enabled && revivedLight.lightType == LIGHT_SUN,
				"J-d editor LE-RF-07 ( V9 ): a texture light's kept emitter block is written with the emit_shape of the light's type, so it comes back as that shape" );

	// V4: an easy-mode gesture that scales a light to nothing is held by the same guard as the panel's edits
	LightInfo scaled;
	scaled.DefaultPoint();
	scaled.lightRadius.Set( 1.0f, 1.0f, 1.0f );
	const LightInfo scaledWas = scaled;
	ModalScale( scaled, scaledWas, -100000.0f, 0.004f );
	const bool scaledSmall = scaled.lightRadius.x < 1.0f;
	PanelGuardEdits( scaled, scaledWas );
	test.Check( scaledSmall && scaled.lightRadius == idVec3( 1.0f, 1.0f, 1.0f ),
				"J-d editor LE-RF-08 ( V4 ): Q on a texture light of radius 1 goes below 1 by itself and is held at 1 by the guard RunFrame now runs" );
}
// ---- END TRACK J ----

// ---- TRACK J ( WP-J26 ): emit_texture in the game's parse and the editor ----
// the game's render light of a light's keys; the time offset is the same for both parses of a check ( no map: time 0 )
static void SelfTestParse( const idDict& args, renderLight_t& rl )
{
	gameEdit->ParseSpawnArgsToRenderLight( &args, &rl );
}

// the render light of the texture light and of the same light at emit_texture 2 are equal but for the emitter block
static bool SelfTestPictureSame( const idDict& textureLight )
{
	idDict picture = textureLight;
	picture.Set( "emitter", "1" );
	picture.Set( "emit_texture", "2" );
	renderLight_t a;
	renderLight_t b;
	SelfTestParse( textureLight, a );
	SelfTestParse( picture, b );
	const bool blockOK = b.emitter.enabled && b.emitter.textureMode == EMT_PICTURE;
	b.emitter = a.emitter;
	return blockOK && memcmp( &a, &b, sizeof( a ) ) == 0;
}

// the editor reads a light at 2, writes it, and the game parses the merged keys to the same render light; the frustum keys stay
static bool SelfTestPictureRoundTrip( const idDict& picture, idDict& merged )
{
	LightInfo info;
	info.FromDict( &picture );
	idDict written;
	info.ToDict( &written );
	merged = picture;
	SelfTestMerge( merged, written );
	renderLight_t a;
	renderLight_t b;
	SelfTestParse( picture, a );
	SelfTestParse( merged, b );
	// the block's other fields follow the editor's light type ( emit_shape "spot" on a projected light ) and shape nothing at 2
	const bool blockOK = b.emitter.enabled && b.emitter.textureMode == EMT_PICTURE;
	b.emitter = a.emitter;
	const bool same = memcmp( &a, &b, sizeof( a ) ) == 0;
	const bool keys = idStr::Cmp( merged.GetString( "emitter" ), "1" ) == 0 && idStr::Cmp( merged.GetString( "emit_texture" ), "2" ) == 0;
	if( !( info.pictureEmitter && !info.emitter.enabled && blockOK && same && keys ) )
	{
		common->Printf( "le_selfTest WP-J26 round trip of '%s': held as picture %d, block %d, same render light %d, keys %d\n", picture.GetString( "name" ),
						info.pictureEmitter ? 1 : 0, blockOK ? 1 : 0, same ? 1 : 0, keys ? 1 : 0 );
		return false;
	}
	return true;
}

static void SelfTestEmitTexture( LightSelfTest& test )
{
	idDict projected;
	projected.Set( "classname", "light" );
	projected.Set( "name", "j26_projected" );
	projected.Set( "origin", "136 136 192" );
	projected.Set( "light_target", "0 0 -184" );
	projected.Set( "light_right", "140 0 0" );
	projected.Set( "light_up", "0 140 0" );
	projected.Set( "light_start", "0 0 24" );
	projected.Set( "light_end", "0 0 -184" );
	projected.Set( "texture", "lights/grate8" );
	idDict point;
	point.Set( "classname", "light" );
	point.Set( "name", "j26_point" );
	point.Set( "origin", "136 136 160" );
	point.Set( "light_radius", "300 300 260" );
	point.Set( "light_center", "0 0 24" );
	point.Set( "texture", "lights/fanlightgrate" );
	idDict parallel;
	parallel.Set( "classname", "light" );
	parallel.Set( "name", "j26_parallel" );
	parallel.Set( "origin", "136 136 160" );
	parallel.Set( "parallel", "1" );
	parallel.Set( "light_center", "30 20 200" );
	parallel.Set( "light_radius", "200 200 150" );
	parallel.Set( "texture", "lights/cloudscroll" );
	test.Check( SelfTestPictureSame( projected ) && SelfTestPictureSame( point ) && SelfTestPictureSame( parallel ),
				"WP-J26: at emit_texture 2 the game parses a projected, a point and a parallel light to the texture light's render light ( the block aside )" );

	idDict projectedPicture = projected;
	projectedPicture.Set( "emitter", "1" );
	projectedPicture.Set( "emit_texture", "2" );
	idDict pointPicture = point;
	pointPicture.Set( "emitter", "1" );
	pointPicture.Set( "emit_texture", "2" );
	idDict parallelPicture = parallel;
	parallelPicture.Set( "emitter", "1" );
	parallelPicture.Set( "emit_texture", "2" );
	idDict merged;
	const bool projectedKept = SelfTestPictureRoundTrip( projectedPicture, merged )
							   && idStr::Cmp( merged.GetString( "light_target" ), "" ) != 0 && idStr::Cmp( merged.GetString( "light_start" ), "" ) != 0;
	const bool pointKept = SelfTestPictureRoundTrip( pointPicture, merged ) && idStr::Cmp( merged.GetString( "light_center" ), "" ) != 0;
	const bool parallelKept = SelfTestPictureRoundTrip( parallelPicture, merged ) && merged.GetBool( "parallel" );
	test.Check( projectedKept && pointKept && parallelKept,
				"WP-J26: the editor reads a light at emit_texture 2 as its texture light and writes it back: the frustum keys, the centre and parallel kept, the same render light" );

	// 2 to 1 takes the curve's shape ( a spot: no frustum keys, R R R ), 1 to 2 the texture light's again: both derive anew
	LightInfo info;
	info.FromDict( &projectedPicture );
	SetEmitTexture( info, EMT_COLOR, projectedPicture );
	idDict atOne;
	info.ToDict( &atOne );
	idDict mergedOne = projectedPicture;
	SelfTestMerge( mergedOne, atOne );
	renderLight_t one;
	SelfTestParse( mergedOne, one );
	SetEmitTexture( info, EMT_PICTURE, mergedOne );
	idDict atTwo;
	info.ToDict( &atTwo );
	idDict mergedTwo = mergedOne;
	SelfTestMerge( mergedTwo, atTwo );
	renderLight_t two;
	SelfTestParse( mergedTwo, two );
	test.Check( one.emitter.enabled && one.emitter.textureMode == EMT_COLOR && one.emitter.shape == EM_SPOT && mergedOne.FindKey( "light_target" ) == NULL
				&& one.shader == declManager->FindMaterial( "lights/grate8", false )
				&& two.emitter.enabled && two.emitter.textureMode == EMT_PICTURE && !two.pointLight && mergedTwo.FindKey( "light_target" ) != NULL && two.target.Length() > 0.0f,
				"WP-J26: the editor's switch from 2 to 1 gives a spot emitter on the curve with the material's colour, and back to 2 a texture spot again" );

	// a light at 1 that kept its texture light's frustum keys ( WP-J22's converted light ): the switch to 2 takes those keys, and the game
	// then parses the texture light it was
	idDict colorKept = projected;
	colorKept.Set( "emitter", "1" );
	colorKept.Set( "emit_texture", "1" );
	LightInfo kept;
	kept.FromDict( &colorKept );
	const bool keptWasOmni = kept.emitter.enabled && kept.lightType == LIGHT_POINT;
	SetEmitTexture( kept, EMT_PICTURE, colorKept );
	idDict keptWritten;
	kept.ToDict( &keptWritten );
	idDict keptMerged = colorKept;
	SelfTestMerge( keptMerged, keptWritten );
	renderLight_t keptLight;
	renderLight_t textureLight;
	SelfTestParse( keptMerged, keptLight );
	SelfTestParse( projected, textureLight );
	const bool keptBlock = keptLight.emitter.enabled && keptLight.emitter.textureMode == EMT_PICTURE;
	keptLight.emitter = textureLight.emitter;
	test.Check( keptWasOmni && keptBlock && memcmp( &keptLight, &textureLight, sizeof( keptLight ) ) == 0,
				"WP-J26: the editor's switch from 1 to 2 on a light that kept its frustum keys gives the texture light it was" );

	// Neon's review 1: a picture spot with its own emit keys, to Texture and back by the Source radio, comes back with the keys and the
	// frustum it had ( SwitchToEmitter would have made a cone of the frustum and an auto range )
	idDict keyed = projectedPicture;
	keyed.Set( "emit_cone", "45" );
	keyed.Set( "emit_size", "200" );
	keyed.Set( "emit_auto_range", "0" );
	LightInfo radio;
	radio.FromDict( &keyed );
	const idVec3 targetBefore = radio.lightTarget;
	radio.pictureEmitter = false;		// the radio's Texture on a picture emitter
	idDict radioTexture;
	radio.ToDict( &radioTexture );
	idDict radioLive = keyed;
	SelfTestMerge( radioLive, radioTexture );
	const bool radioWasTexture = idStr::Cmp( radioLive.GetString( "emitter" ), "0" ) == 0 && radioLive.GetInt( "emit_texture" ) == EMT_PICTURE;
	SourceToEmitter( radio, radioLive );
	test.Check( radioWasTexture && radio.pictureEmitter && !radio.emitter.enabled && SelfTestNear( radio.emitter.coneH, 45.0f, 1e-4f ) && SelfTestNear( radio.emitter.size, 200.0f, 1e-4f )
				&& !radio.autoRange && radio.lightTarget.Compare( targetBefore, 1e-4f ) && radio.lightType == LIGHT_SPOT,
				"WP-J26 ( Neon's review 1 ): a picture emitter to Texture and back by the Source radio keeps its emit keys and its frustum" );

	// Neon's review 2: a material the game refuses at 1 and 2 never makes a picture or colour emitter in the editor
	idDict refusedKeys = projected;
	refusedKeys.Set( "texture", "fogs/basicFog" );
	refusedKeys.Set( "emitter", "0" );
	refusedKeys.Set( "emit_texture", "2" );
	LightInfo refusedRadio;
	refusedRadio.FromDict( &refusedKeys );
	SourceToEmitter( refusedRadio, refusedKeys );
	LightInfo refusedChoice;
	refusedChoice.FromDict( &refusedKeys );
	SwitchToEmitter( refusedChoice, refusedKeys );
	refusedChoice.emitter.textureMode = EMT_OWN;
	const int refusedApplied = SetEmitTexture( refusedChoice, EMT_PICTURE, refusedKeys );
	test.Check( !refusedRadio.pictureEmitter && refusedRadio.emitter.enabled && refusedRadio.emitter.textureMode == EMT_OWN
				&& refusedApplied == EMT_OWN && !refusedChoice.pictureEmitter && refusedChoice.emitter.enabled && refusedChoice.emitter.textureMode == EMT_OWN,
				"WP-J26 ( Neon's review 2 ): a fog material is refused by the Source radio's way back and by the Light from choice: the light stays at 0" );

	// 0 writes no emit_texture, so an emitter saved today writes the text it wrote; 1 and 2 write theirs
	idDict omni;
	omni.Set( "classname", "light" );
	omni.Set( "origin", "0 0 0" );
	omni.Set( "light_radius", "200 200 200" );
	omni.Set( "emitter", "1" );
	LightInfo own;
	own.FromDict( &omni );
	idDict ownWritten;
	own.ToDict( &ownWritten );
	test.Check( SelfTestDeletes( ownWritten, "emit_texture" ) && !own.pictureEmitter && own.emitter.textureMode == EMT_OWN,
				"WP-J26: an emitter at emit_texture 0 writes the key as deleted ( absent )" );

	// a fog, blend or ambient material is refused at 1 and 2: the light is today's emitter, in the game and in the editor
	idDict fogPicture = omni;
	fogPicture.Set( "texture", "fogs/basicFog" );
	fogPicture.Set( "emit_texture", "2" );
	renderLight_t refused;
	SelfTestParse( fogPicture, refused );
	LightInfo refusedInfo;
	refusedInfo.FromDict( &fogPicture );
	test.Check( refused.emitter.enabled && refused.emitter.textureMode == EMT_OWN && refused.shader == declManager->FindMaterial( "lights/defaultPointLight", false )
				&& refusedInfo.emitter.enabled && !refusedInfo.pictureEmitter && refusedInfo.emitter.textureMode == EMT_OWN,
				"WP-J26: a fog material at emit_texture 2 is refused: the game and the editor read today's emitter" );

	// Carbon's review 3, first case: a light read at 2 with no curve key ( emitter and emit_texture alone ) switched to 0 is seeded, its size
	// fitted to its range, also after a preview ( which writes no curve keys for it: Carbon's review of the fixes 1, and the light read
	// again has none ) or with curve keys on the light that were not read
	idDict bare;
	bare.Set( "classname", "light" );
	bare.Set( "name", "j26_bare" );
	bare.Set( "origin", "0 0 0" );
	bare.Set( "light_radius", "500 500 500" );
	bare.Set( "texture", "lights/fanlightgrate" );
	bare.Set( "emitter", "1" );
	bare.Set( "emit_texture", "2" );
	LightInfo fresh;
	fresh.FromDict( &bare );
	const bool freshFlag = fresh.noCurveKeys;
	SetEmitTexture( fresh, EMT_OWN, bare );
	LightInfo previewed;
	previewed.FromDict( &bare );
	idDict previewWritten;
	previewed.ToDict( &previewWritten );
	idDict previewLive = bare;
	SelfTestMerge( previewLive, previewWritten );
	const bool previewNoCurve = SelfTestDeletes( previewWritten, "emit_size" ) && previewLive.FindKey( "emit_size" ) == NULL && previewLive.FindKey( "emit_shape" ) == NULL;
	LightInfo reread;
	reread.FromDict( &previewLive );
	idDict polluted = previewLive;
	polluted.Set( "emit_size", "96" );
	polluted.Set( "emit_falloff", "invsquare_clamped" );
	SetEmitTexture( previewed, EMT_OWN, polluted );
	const float freshRange = EM_Range( fresh.lightRadius );
	test.Check( freshFlag && previewNoCurve && reread.noCurveKeys && fresh.emitter.enabled && fresh.emitter.textureMode == EMT_OWN && fresh.autoRange
				&& EM_RangeInStep( fresh.emitter, LightIntensity( fresh ), freshRange ) && SelfTestNear( freshRange, 500.0f, 1e-3f )
				&& previewed.autoRange && memcmp( &previewed.emitter, &fresh.emitter, sizeof( fresh.emitter ) ) == 0 && previewed.lightRadius == fresh.lightRadius,
				"WP-J26 ( Carbon's review 3, of the fixes 1 ): a light read at 2 without curve keys is written without them and comes to 0 seeded, auto range on" );

	// Carbon's review of the fixes 3: effect keys alone are no kept curve: the light is seeded, its effect kept
	idDict effectOnly;
	effectOnly.Set( "classname", "light" );
	effectOnly.Set( "origin", "0 0 0" );
	effectOnly.Set( "light_radius", "500 500 500" );
	effectOnly.Set( "emitter", "0" );
	effectOnly.Set( "emit_effect", "pulse" );
	LightInfo effectLight;
	effectLight.FromDict( &effectOnly );
	SwitchToEmitter( effectLight, effectOnly );
	test.Check( effectLight.emitter.enabled && effectLight.emitter.effect == EME_PULSE && effectLight.autoRange
				&& EM_RangeInStep( effectLight.emitter, LightIntensity( effectLight ), EM_Range( effectLight.lightRadius ) ),
				"WP-J26 ( Carbon's review of the fixes 3 ): a light with effect keys alone comes to the curve seeded, its effect kept" );

	// Carbon's review 3, second case: a converted light at 1 that kept its frustum keys, edited first ( the preview's ToDict deletes them
	// from the light ), then switched to 2: the kept keys give the texture light it was, a spot with no centre
	idDict keptCentre = colorKept;
	keptCentre.Set( "light_center", "0 0 16" );
	LightInfo edited;
	edited.FromDict( &keptCentre );
	idDict keptFrustum;
	CopyFrustumKeys( keptCentre, keptFrustum );
	idDict editWritten;
	edited.ToDict( &editWritten );
	idDict editLive = keptCentre;
	SelfTestMerge( editLive, editWritten );
	const bool editDeleted = editLive.FindKey( "light_target" ) == NULL && edited.hasCenter;
	idDict switchKeys = editLive;
	AddKeptFrustum( switchKeys, keptFrustum );
	SetEmitTexture( edited, EMT_PICTURE, switchKeys );
	idDict pictureWritten;
	edited.ToDict( &pictureWritten );
	idDict pictureLive = editLive;
	SelfTestMerge( pictureLive, pictureWritten );
	renderLight_t editedLight;
	SelfTestParse( pictureLive, editedLight );
	const bool editedBlock = editedLight.emitter.enabled && editedLight.emitter.textureMode == EMT_PICTURE;
	editedLight.emitter = textureLight.emitter;
	test.Check( editDeleted && editedBlock && edited.pictureEmitter && edited.lightType == LIGHT_SPOT && edited.emitter.shape == EM_SPOT && !edited.hasCenter
				&& memcmp( &editedLight, &textureLight, sizeof( editedLight ) ) == 0,
				"WP-J26 ( Carbon's review 3 ): a converted light edited at 1 and switched to 2 takes its kept frustum keys: the texture light it was" );

	// the switch 2, 1, 2 on a light read at 2 ( a spot at 1 turns to its beam ): back at 2 the frustum it was read with, in its own
	// rotation; a spot turned while at 1 keeps its aim and gets the pyramid round its cone
	LightInfo toggled;
	toggled.FromDict( &projectedPicture );
	idDict toggledShape;
	CopyFrustumKeys( projectedPicture, toggledShape );
	SetEmitTexture( toggled, EMT_COLOR, projectedPicture );
	idDict toggledWritten;
	toggled.ToDict( &toggledWritten );
	idDict toggledLive = projectedPicture;
	SelfTestMerge( toggledLive, toggledWritten );
	const bool toggledTurned = toggled.lightType == LIGHT_SPOT && !toggled.angles.Compare( ang_zero, 1e-2f );
	LightInfo turned = toggled;
	turned.angles.yaw += 30.0f;
	const idAngles turnedAim = turned.angles;
	idDict toggledKeys = toggledLive;
	AddKeptFrustum( toggledKeys, toggledShape );
	SetEmitTexture( toggled, EMT_PICTURE, toggledKeys );
	SetEmitTexture( turned, EMT_PICTURE, toggledKeys );
	idDict backWritten;
	toggled.ToDict( &backWritten );
	idDict backLive = toggledLive;
	SelfTestMerge( backLive, backWritten );
	renderLight_t backLight;
	SelfTestParse( backLive, backLight );
	const bool backBlock = backLight.emitter.enabled && backLight.emitter.textureMode == EMT_PICTURE;
	backLight.emitter = textureLight.emitter;
	test.Check( toggledTurned && toggledLive.FindKey( "light_target" ) == NULL && backBlock && memcmp( &backLight, &textureLight, sizeof( backLight ) ) == 0
				&& turned.pictureEmitter && turned.angles.Compare( turnedAim ) && turned.lightTarget.x > 0.0f && turned.lightTarget.y == 0.0f && turned.lightTarget.z == 0.0f,
				"WP-J26 ( Carbon's review 3 ): the switch 2, 1, 2 gives the texture light read at 2 back, in its rotation; a spot turned at 1 keeps its aim" );

	// Carbon's review 2: the Texture combo refuses a fog material at 1 and 2, not at 0 or on a texture light
	LightInfo pickPicture;
	pickPicture.FromDict( &projectedPicture );
	LightInfo pickColor;
	pickColor.FromDict( &colorKept );
	LightInfo pickOwn;
	pickOwn.FromDict( &omni );
	LightInfo pickTexture;
	pickTexture.FromDict( &projected );
	test.Check( TexturePickRefused( pickPicture, "fogs/basicFog" ) && !TexturePickRefused( pickPicture, "lights/grate8" ) && !TexturePickRefused( pickPicture, "" )
				&& TexturePickRefused( pickColor, "fogs/basicFog" ) && !TexturePickRefused( pickOwn, "fogs/basicFog" ) && !TexturePickRefused( pickTexture, "fogs/basicFog" ),
				"WP-J26 ( Carbon's review 2 ): the Texture combo refuses a fog material at emit_texture 1 and 2 only" );

	// Carbon's review 5: emit_texture is exactly 0, 1 or 2
	static const char* const badModes[] = { "1.5", "2.9", "+0", "-", ".", "3", "01", "-1", "1 " };
	bool badZero = true;
	for( int i = 0; i < ( int )( sizeof( badModes ) / sizeof( badModes[0] ) ); i++ )
	{
		badZero &= EM_ParseTextureMode( badModes[i], NULL ) == EMT_OWN;
	}
	test.Check( badZero && EM_ParseTextureMode( "0", NULL ) == EMT_OWN && EM_ParseTextureMode( "1", NULL ) == EMT_COLOR && EM_ParseTextureMode( "2", NULL ) == EMT_PICTURE
				&& EM_ParseTextureMode( "", NULL ) == EMT_OWN,
				"WP-J26 ( Carbon's review 5 ): emit_texture reads 0, 1 and 2 and nothing else" );

	// Carbon's review 4: at 2 a texture that does not resolve gives the light kind's default material, the one R_DeriveLightData gives.
	// An empty name is the decl manager's "_emptyName", a default material once anything has asked for it with makeDefault: then the
	// texture light's own, never NULL
	idDict noTexturePoint = pointPicture;
	noTexturePoint.Set( "texture", "lights/jklj26_no_such_point" );
	idDict noTextureSpot = projectedPicture;
	noTextureSpot.Set( "texture", "lights/jklj26_no_such_material" );
	idDict emptyPicture = pointPicture;
	emptyPicture.Set( "texture", "" );
	idDict emptyTexture = point;
	emptyTexture.Set( "texture", "" );
	renderLight_t noPoint;
	renderLight_t noSpot;
	renderLight_t emptyAtTwo;
	renderLight_t emptyLight;
	SelfTestParse( noTexturePoint, noPoint );
	SelfTestParse( noTextureSpot, noSpot );
	SelfTestParse( emptyPicture, emptyAtTwo );
	SelfTestParse( emptyTexture, emptyLight );
	const idMaterial* emptyWant = ( emptyLight.shader != NULL ) ? emptyLight.shader : declManager->FindMaterial( "lights/defaultPointLight" );
	test.Check( noPoint.emitter.textureMode == EMT_PICTURE && noPoint.pointLight && noPoint.shader == declManager->FindMaterial( "lights/defaultPointLight" )
				&& noSpot.emitter.textureMode == EMT_PICTURE && !noSpot.pointLight && noSpot.shader == declManager->FindMaterial( "lights/defaultProjectedLight" )
				&& emptyAtTwo.emitter.textureMode == EMT_PICTURE && emptyAtTwo.shader == emptyWant,
				"WP-J26 ( Carbon's review 4 ): at emit_texture 2 a texture that does not resolve is the light kind's default material, an empty one the texture light's" );
}
// ---- END TRACK J ----

// ---- Unified 4-in-1 3D Light Gizmo self-tests ----
static void SelfTestMakeGizmoView( const idVec3& camPos, const idVec3& target, float fovYDeg, float displayW, float displayH, LightGizmoView& outView )
{
	memset( &outView, 0, sizeof( outView ) );
	outView.cameraPos = camPos;
	outView.displayW = displayW;
	outView.displayH = displayH;

	idVec3 fwd = target - camPos;
	fwd.Normalize();
	idVec3 upRef( 0.0f, 0.0f, 1.0f );
	if( idMath::Fabs( fwd * upRef ) > 0.99f )
	{
		upRef.Set( 0.0f, 1.0f, 0.0f );
	}
	idVec3 left = upRef.Cross( fwd );
	left.Normalize();
	idVec3 right = -left;
	idVec3 up = fwd.Cross( left );
	up.Normalize();

	// Row-vector modelView matching R_SetupViewMatrix (OpenGL eye space: +X right, +Y up, -Z forward)
	outView.m[0] = right.x;		outView.m[1] = up.x;	outView.m[2]  = -fwd.x;		outView.m[3]  = 0.0f;
	outView.m[4] = right.y;		outView.m[5] = up.y;	outView.m[6]  = -fwd.y;		outView.m[7]  = 0.0f;
	outView.m[8] = right.z;		outView.m[9] = up.z;	outView.m[10] = -fwd.z;		outView.m[11] = 0.0f;
	outView.m[12] = -( camPos * right );
	outView.m[13] = -( camPos * up );
	outView.m[14] =  ( camPos * fwd );
	outView.m[15] = 1.0f;

	// Infinite reversed-Z projection matrix (verifies screen-to-ray immunity to infinite reversed-Z)
	const float aspect = displayW / Max( displayH, 1.0f );
	const float fy = 1.0f / idMath::Tan( DEG2RAD( fovYDeg * 0.5f ) );
	const float fx = fy / aspect;
	const float zNear = 3.0f;
	outView.p[0]  = fx;
	outView.p[5]  = fy;
	outView.p[10] = 0.0f;
	outView.p[11] = -1.0f;
	outView.p[14] = zNear;
	outView.p[15] = 0.0f;
}

static void SelfTestUnifiedGizmo( LightSelfTest& test )
{
	// 1. LightGizmoProjectPoint + LightGizmoScreenToRay round-trip (< 1e-2 px error) with infinite reversed-Z
	{
		LightGizmoView view;
		SelfTestMakeGizmoView( idVec3( -220.0f, -160.0f, 140.0f ), vec3_zero, 70.0f, 1920.0f, 1080.0f, view );

		static const idVec3 testPts[] =
		{
			idVec3( 0.0f, 0.0f, 0.0f ),
			idVec3( 45.0f, -30.0f, 25.0f ),
			idVec3( -20.0f, 60.0f, -15.0f ),
			idVec3( 80.0f, 40.0f, 70.0f )
		};
		bool roundTripOK = true;
		for( int i = 0; i < 4; i++ )
		{
			idVec2 sc1, sc2;
			float d1 = 0.0f, d2 = 0.0f;
			const bool vis1 = LightGizmoProjectPoint( view, testPts[ i ], sc1, d1 );
			idVec3 rayO, rayD;
			LightGizmoScreenToRay( view, sc1, rayO, rayD );
			const float dist = ( testPts[ i ] - rayO ).Length();
			const idVec3 reconstructed = rayO + rayD * dist;
			const bool vis2 = LightGizmoProjectPoint( view, reconstructed, sc2, d2 );
			roundTripOK &= vis1 && vis2 && rayO.Compare( view.cameraPos, 1e-4f )
						   && ( sc2 - sc1 ).Length() < 1e-2f
						   && ( reconstructed - testPts[ i ] ).Length() < 1e-2f;
		}
		// Point behind camera must fail projection
		idVec2 behindSc;
		float behindD = 0.0f;
		const bool behindRejected = !LightGizmoProjectPoint( view, idVec3( -400.0f, -300.0f, 260.0f ), behindSc, behindD );
		test.Check( roundTripOK && behindRejected,
					"UnifiedGizmo UG-01: ProjectPoint + ScreenToRay round-trip (< 1e-2 px) under infinite reversed-Z, behind-camera rejected" );
	}

	// 2. LightGizmoHitTest: corner, arrow, ring, front face, back-face ignored, priority (corner > face, arrow > face)
	{
		LightGizmoView view;
		SelfTestMakeGizmoView( idVec3( -220.0f, -160.0f, 140.0f ), vec3_zero, 70.0f, 1920.0f, 1080.0f, view );
		const idVec3 center = vec3_zero;
		const idMat3 frame = mat3_identity;
		const float R = LightGizmoWorldRadius( view, center );
		const float cubeHalf = 0.27f * R;

		// Corner 4 is (-1, -1, +1) * cubeHalf (front-most corner)
		idVec2 cornerSc, pzFaceSc, nxFaceSc, arrowZSc, ringZSc;
		float d = 0.0f;
		LightGizmoProjectPoint( view, idVec3( -cubeHalf, -cubeHalf, cubeHalf ), cornerSc, d );
		LightGizmoProjectPoint( view, idVec3( 0.0f, 0.0f, cubeHalf ), pzFaceSc, d );
		LightGizmoProjectPoint( view, idVec3( -cubeHalf, 0.0f, 0.0f ), nxFaceSc, d );
		LightGizmoProjectPoint( view, idVec3( 0.0f, 0.0f, 1.12f * R ), arrowZSc, d );
		LightGizmoProjectPoint( view, idVec3( -0.70710678f * 0.72f * R, -0.70710678f * 0.72f * R, 0.0f ), ringZSc, d );

		const ELightGizmoPart hitCorner = LightGizmoHitTest( view, center, frame, R, cornerSc );
		const ELightGizmoPart hitArrow  = LightGizmoHitTest( view, center, frame, R, arrowZSc );
		const ELightGizmoPart hitRing   = LightGizmoHitTest( view, center, frame, R, ringZSc );
		const ELightGizmoPart hitFace   = LightGizmoHitTest( view, center, frame, R, nxFaceSc );

		// Priority: corner > face (3 px inside +Z face from corner 4 is still within 8.0 px corner radius)
		idVec2 toFace = pzFaceSc - cornerSc;
		toFace.Normalize();
		const ELightGizmoPart hitCornerOverFace = LightGizmoHitTest( view, center, frame, R, cornerSc + toFace * 3.0f );

		// Priority: arrow > face (view from +X slightly oblique so +X arrow passes across front-facing +X face)
		LightGizmoView viewPX;
		SelfTestMakeGizmoView( idVec3( 220.0f, 55.0f, 45.0f ), vec3_zero, 70.0f, 1920.0f, 1080.0f, viewPX );
		const float RPX = LightGizmoWorldRadius( viewPX, center );
		idVec2 arrowXShaftSc;
		LightGizmoProjectPoint( viewPX, idVec3( 0.55f * RPX, 0.0f, 0.0f ), arrowXShaftSc, d );
		const ELightGizmoPart hitArrowOverFace = LightGizmoHitTest( viewPX, center, frame, RPX, arrowXShaftSc );

		// Back-facing face ignored: looking straight from -X toward center, +X face is back-facing;
		// sample in bottom-right quadrant of both quads (clear of +X/+Y/+Z arrows and corners) -> must hit -X face, never +X
		LightGizmoView viewNX;
		SelfTestMakeGizmoView( idVec3( -220.0f, 0.0f, 0.0f ), vec3_zero, 70.0f, 1920.0f, 1080.0f, viewNX );
		const float RNX = LightGizmoWorldRadius( viewNX, center );
		idVec2 backFaceSampleSc;
		LightGizmoProjectPoint( viewNX, idVec3( 0.27f * RNX, -0.14f * RNX, -0.14f * RNX ), backFaceSampleSc, d );
		const ELightGizmoPart hitThroughBack = LightGizmoHitTest( viewNX, center, frame, RNX, backFaceSampleSc );

		test.Check( hitCorner == GIZMO_SCALE_CORNER_4
					&& hitArrow == GIZMO_TRANSLATE_Z
					&& hitRing == GIZMO_ROTATE_Z
					&& hitFace == GIZMO_INTENSITY_FACE_NX
					&& hitCornerOverFace == GIZMO_SCALE_CORNER_4
					&& hitArrowOverFace == GIZMO_TRANSLATE_X
					&& hitThroughBack == GIZMO_INTENSITY_FACE_NX,
					"UnifiedGizmo UG-02: HitTest detects corner/arrow/ring/front-face, ignores back-face, obeys corner>face and arrow>face priority" );
	}

	// 3. LightGizmoApplyTranslate: X/Y/Z translation, bulb offset preserved, gridSnap obeyed
	{
		LightInfo base;
		base.DefaultPoint();
		SeedEmitter( base.emitter, LIGHT_POINT );
		base.origin.Set( 10.0f, 20.0f, 30.0f );
		base.angles.Set( 0.0f, 90.0f, 0.0f );
		base.hasCenter = true;
		base.lightCenter.Set( 12.0f, 0.0f, 0.0f );
		const idVec3 startGizmo = LightGizmoOrigin( base );		// (10, 32, 30)

		LightInfo tx = base;
		LightGizmoApplyTranslate( tx, base, startGizmo, idVec3( 1.0f, 0.0f, 0.0f ), 13.0f, false, 8.0f );
		const bool xOK = LightGizmoOrigin( tx ).Compare( startGizmo + idVec3( 13.0f, 0.0f, 0.0f ), 1e-3f )
						 && tx.lightCenter.Compare( base.lightCenter, 1e-4f );

		LightInfo ty = base;
		LightGizmoApplyTranslate( ty, base, startGizmo, idVec3( 0.0f, 1.0f, 0.0f ), 13.0f, true, 8.0f );
		const bool ySnapOK = LightGizmoOrigin( ty ).Compare( startGizmo + idVec3( 0.0f, 16.0f, 0.0f ), 1e-3f );

		LightInfo tz = base;
		LightGizmoApplyTranslate( tz, base, startGizmo, idVec3( 0.0f, 0.0f, 1.0f ), -5.0f, true, 4.0f );
		const bool zSnapOK = LightGizmoOrigin( tz ).Compare( startGizmo + idVec3( 0.0f, 0.0f, -4.0f ), 1e-3f );

		test.Check( xOK && ySnapOK && zSnapOK,
					"UnifiedGizmo UG-03: ApplyTranslate moves along X/Y/Z, preserves emitter bulb offset, obeys gridSnap" );
	}

	// 4. LightGizmoApplyRotate: +90 deg around Z cleanly, keeps LightGizmoOrigin invariant on offset-bulb emitter omni
	{
		LightInfo base;
		base.DefaultPoint();
		SeedEmitter( base.emitter, LIGHT_POINT );
		base.origin.Set( 100.0f, 50.0f, 20.0f );
		base.angles.Zero();
		base.hasCenter = true;
		base.lightCenter.Set( 16.0f, 0.0f, 0.0f );
		const idVec3 startGizmo = LightGizmoOrigin( base );		// (116, 50, 20)
		const idMat3 startAxis = base.angles.ToMat3();

		LightInfo rot = base;
		LightGizmoApplyRotate( rot, base, startGizmo, startAxis, idVec3( 0.0f, 0.0f, 1.0f ), 90.0f, false, 15.0f );
		const bool rot90OK = SelfTestNear( rot.angles.yaw, 90.0f, 1e-2f )
							 && SelfTestNear( rot.angles.pitch, 0.0f, 1e-2f )
							 && SelfTestNear( rot.angles.roll, 0.0f, 1e-2f )
							 && LightGizmoOrigin( rot ).Compare( startGizmo, 1e-3f )
							 && rot.origin.Compare( idVec3( 116.0f, 34.0f, 20.0f ), 1e-3f );

		LightInfo snapped = base;
		LightGizmoApplyRotate( snapped, base, startGizmo, startAxis, idVec3( 0.0f, 0.0f, 1.0f ), 23.0f, true, 15.0f );
		const bool rotSnapOK = SelfTestNear( snapped.angles.yaw, 30.0f, 1e-2f )
							   && LightGizmoOrigin( snapped ).Compare( startGizmo, 1e-3f );

		test.Check( rot90OK && rotSnapOK,
					"UnifiedGizmo UG-04: ApplyRotate turns Z by +90 deg cleanly, obeys angleSnap, and keeps bulb LightGizmoOrigin invariant" );
	}

	// 5. LightGizmoApplyUniformScale: omni radius, emitter spot range, legacy spot frustum, >= 1.0f clamp, equalRadius preserved
	{
		// Texture omni (equalRadius = true and false, plus >= 1.0 clamp)
		LightInfo omniEq;
		omniEq.DefaultPoint();
		omniEq.lightRadius.Set( 100.0f, 100.0f, 100.0f );
		omniEq.equalRadius = true;
		LightInfo omniEqOut = omniEq;
		LightGizmoApplyUniformScale( omniEqOut, omniEq, 1.5f, false, 0.1f );
		const bool omniEqOK = omniEqOut.lightRadius.Compare( idVec3( 150.0f, 150.0f, 150.0f ), 1e-3f ) && omniEqOut.equalRadius;

		LightInfo omniSmall = omniEq;
		omniSmall.lightRadius.Set( 4.0f, 8.0f, 2.0f );
		omniSmall.equalRadius = false;
		LightInfo omniSmallOut = omniSmall;
		LightGizmoApplyUniformScale( omniSmallOut, omniSmall, 0.1f, false, 0.1f );
		const bool omniClampOK = omniSmallOut.lightRadius.x >= 1.0f && omniSmallOut.lightRadius.y >= 1.0f && omniSmallOut.lightRadius.z >= 1.0f
								 && !omniSmallOut.equalRadius;

		// Emitter spot (range & size scaled uniformly, >= EMITTER_MIN_RANGE)
		LightInfo emSpot;
		emSpot.DefaultProjected();
		SeedEmitter( emSpot.emitter, LIGHT_SPOT );
		emSpot.autoRange = false;
		emSpot.emitter.size = 64.0f;
		SetEmitterRange( emSpot, 300.0f );
		LightInfo emSpotOut = emSpot;
		LightGizmoApplyUniformScale( emSpotOut, emSpot, 1.5f, false, 0.1f );
		LightInfo emSpotMin = emSpot;
		LightGizmoApplyUniformScale( emSpotMin, emSpot, 0.05f, false, 0.1f );
		const bool emSpotOK = SelfTestNear( EM_Range( emSpotOut.lightRadius ), 450.0f, 1e-2f )
							  && SelfTestNear( emSpotOut.emitter.size, 96.0f, 1e-2f )
							  && EM_Range( emSpotMin.lightRadius ) >= EMITTER_MIN_RANGE - 1e-3f;

		// Legacy projected spot (all 5 frustum vectors scaled uniformly + scaleSnap)
		LightInfo legSpot;
		legSpot.DefaultProjected();
		legSpot.lightTarget.Set( 0.0f, 0.0f, -200.0f );
		legSpot.lightRight.Set( 100.0f, 0.0f, 0.0f );
		legSpot.lightUp.Set( 0.0f, 80.0f, 0.0f );
		legSpot.lightStart.Set( 0.0f, 0.0f, -10.0f );
		legSpot.lightEnd.Set( 0.0f, 0.0f, -200.0f );
		LightInfo legSpotOut = legSpot;
		LightGizmoApplyUniformScale( legSpotOut, legSpot, 1.33f, true, 0.25f );		// snaps to 1.25
		const bool legSpotOK = legSpotOut.lightTarget.Compare( legSpot.lightTarget * 1.25f, 1e-3f )
							   && legSpotOut.lightRight.Compare( legSpot.lightRight * 1.25f, 1e-3f )
							   && legSpotOut.lightUp.Compare( legSpot.lightUp * 1.25f, 1e-3f )
							   && legSpotOut.lightStart.Compare( legSpot.lightStart * 1.25f, 1e-3f )
							   && legSpotOut.lightEnd.Compare( legSpot.lightEnd * 1.25f, 1e-3f );

		test.Check( omniEqOK && omniClampOK && emSpotOK && legSpotOK,
					"UnifiedGizmo UG-05: ApplyUniformScale scales omni, emitter spot, and legacy spot uniformly with clamps, snap, and equalRadius preserved" );
	}

	// 6. LightGizmoApplyIntensity: positive brightens, negative dims, fine mode, clamp, snap, color & auto-range updated
	{
		LightInfo em;
		em.DefaultPoint();
		SeedEmitter( em.emitter, LIGHT_POINT );
		em.autoRange = true;
		em.emitter.falloff = EMF_INVSQUARE;
		em.emitter.size = 64.0f;
		em.color.Set( 1.0f, 0.5f, 0.25f );
		EmitterReachChanged( em );
		const float rangeBefore = EM_Range( em.lightRadius );

		const idVec3 startTint( 1.0f, 0.5f, 0.25f );
		const float startInt = 1.0f;
		idVec3 shown;

		LightInfo bright = em;
		const float brightInt = LightGizmoApplyIntensity( bright, startTint, startInt, 100.0f, false, false, 0.1f, 8.0f, shown );
		const bool brightOK = brightInt > 1.5f
							  && bright.color.Compare( startTint * brightInt, 1e-4f )
							  && shown.Compare( bright.color, 1e-5f )
							  && EM_Range( bright.lightRadius ) > rangeBefore;

		LightInfo dim = em;
		const float dimInt = LightGizmoApplyIntensity( dim, startTint, startInt, -100.0f, false, false, 0.1f, 8.0f, shown );
		const bool dimOK = dimInt > 0.0f && dimInt < 0.7f
						   && dim.color.Compare( startTint * dimInt, 1e-4f );

		LightInfo fine = em;
		LightInfo quarter = em;
		const float fineInt = LightGizmoApplyIntensity( fine, startTint, startInt, 100.0f, true, false, 0.1f, 8.0f, shown );
		const float quarterInt = LightGizmoApplyIntensity( quarter, startTint, startInt, 25.0f, false, false, 0.1f, 8.0f, shown );
		const bool fineOK = SelfTestNear( fineInt, quarterInt, 1e-4f );

		LightInfo clampedHi = em;
		const float hiInt = LightGizmoApplyIntensity( clampedHi, startTint, startInt, 5000.0f, false, false, 0.1f, 8.0f, shown );
		LightInfo clampedLo = em;
		const float loInt = LightGizmoApplyIntensity( clampedLo, startTint, startInt, -5000.0f, false, false, 0.1f, 8.0f, shown );
		LightInfo snapped = em;
		const float snapInt = LightGizmoApplyIntensity( snapped, startTint, startInt, 100.0f, false, true, 0.5f, 8.0f, shown );
		const bool clampSnapOK = SelfTestNear( hiInt, 8.0f, 1e-4f )
								 && SelfTestNear( loInt, 0.0f, 1e-4f )
								 && SelfTestNear( snapInt, idMath::Rint( snapInt / 0.5f ) * 0.5f, 1e-4f );

		test.Check( brightOK && dimOK && fineOK && clampSnapOK,
					"UnifiedGizmo UG-06: ApplyIntensity brightens/dims along normal, scales with fineMode, clamps, snaps, updates _color & emitter auto-range" );
	}

	// 7. LightGizmoStepRotate: per-drag planar vs screen-tangent lock & zero-jump edge-on re-entry
	{
		// Subtest A: Edge-on start (planarRotate == false) crossing |denom| >= 0.08f stays smooth & monotonic
		LightGizmoView edgeView;
		SelfTestMakeGizmoView( idVec3( -200.0f, 0.0f, 0.0f ), vec3_zero, 70.0f, 1920.0f, 1080.0f, edgeView );
		LightGizmoState edgeState;
		edgeState.activePart = GIZMO_ROTATE_Z;
		edgeState.startGizmoOrigin = vec3_zero;
		edgeState.startFrameAxes = mat3_identity;
		edgeState.startPlaneVec.Set( 1.0f, 0.0f, 0.0f );
		edgeState.startNormalDir2D.Set( 1.0f, 0.0f );
		edgeState.planarRotate = false;
		edgeState.needReseedPlaneAngle = false;
		const idVec2 edgeStart( 960.0f, 540.0f );
		edgeState.startMouse = edgeStart;
		edgeState.prevMouse = edgeStart;

		float prevDeg = 0.0f;
		float edgeMaxStep = 0.0f;
		bool edgeMonotonic = true;
		bool edgeSawBelow = false;
		bool edgeSawAbove = false;
		const idVec3 ringAxisZ( 0.0f, 0.0f, 1.0f );
		for( int i = 1; i <= 20; i++ )
		{
			const idVec2 m( edgeStart.x + 10.0f * ( float )i, edgeStart.y - 10.0f * ( float )i );
			idVec3 ro, rd;
			LightGizmoScreenToRay( edgeView, m, ro, rd );
			const float absDenom = idMath::Fabs( rd * ringAxisZ );
			if( absDenom < 0.08f )
			{
				edgeSawBelow = true;
			}
			else
			{
				edgeSawAbove = true;
			}
			const float deg = LightGizmoStepRotate( edgeState, edgeView, m, false );
			const float step = deg - prevDeg;
			if( step <= 0.0f )
			{
				edgeMonotonic = false;
			}
			edgeMaxStep = Max( edgeMaxStep, idMath::Fabs( step ) );
			prevDeg = deg;
		}
		const bool edgeOK = edgeSawBelow && edgeSawAbove && edgeMonotonic && edgeMaxStep < 10.0f && prevDeg > 100.0f;

		// Subtest B: Planar start (planarRotate == true) crossing into |denom| < 0.08f and returning preserves angle with zero jump
		LightGizmoView planarView;
		SelfTestMakeGizmoView( idVec3( -200.0f, 0.0f, 32.0f ), vec3_zero, 70.0f, 1920.0f, 1080.0f, planarView );
		const idVec2 planarStart( 1280.0f, 640.0f );
		idVec3 ro0, rd0;
		LightGizmoScreenToRay( planarView, planarStart, ro0, rd0 );
		const float denom0 = rd0 * ringAxisZ;
		const float t0 = ( ( vec3_zero - ro0 ) * ringAxisZ ) / denom0;
		idVec3 v0 = ( ro0 + rd0 * t0 ) - vec3_zero;
		v0 -= ringAxisZ * ( v0 * ringAxisZ );
		v0.Normalize();

		LightGizmoState planarState;
		planarState.activePart = GIZMO_ROTATE_Z;
		planarState.startGizmoOrigin = vec3_zero;
		planarState.startFrameAxes = mat3_identity;
		planarState.startPlaneVec = v0;
		planarState.planarRotate = ( idMath::Fabs( denom0 ) >= 0.08f && t0 > 0.0f );
		planarState.needReseedPlaneAngle = false;
		planarState.startMouse = planarStart;
		planarState.prevMouse = planarStart;
		const float R = LightGizmoWorldRadius( planarView, vec3_zero );
		const idVec3 handleWorld = v0 * ( 0.72f * R );
		const idVec3 tangentWorld = ringAxisZ.Cross( v0 );
		idVec2 hSc, tSc;
		float hD = 0.0f, tD = 0.0f;
		if( LightGizmoProjectPoint( planarView, handleWorld, hSc, hD )
			&& LightGizmoProjectPoint( planarView, handleWorld + tangentWorld * ( 0.25f * R ), tSc, tD ) )
		{
			idVec2 tan2D = tSc - hSc;
			const float len = tan2D.Length();
			planarState.startNormalDir2D = ( len > 1e-3f ) ? ( tan2D / len ) : idVec2( 0.0f, -1.0f );
		}
		else
		{
			planarState.startNormalDir2D.Set( 0.0f, -1.0f );
		}

		bool sawPlanarBefore = planarState.planarRotate;
		bool sawEdgeOn = false;
		bool sawPlanarAfter = false;
		float angleAtReentry = 0.0f;
		float reentryStep = 999.0f;
		float planarPrevDeg = 0.0f;
		float planarMaxStep = 0.0f;

		// Phase 1 & 2: sweep upward from y = 640 to y = 420 (planar -> edge-on |denom| < 0.08f)
		for( int stepIdx = 1; stepIdx <= 55; stepIdx++ )
		{
			const idVec2 m( 1280.0f, 640.0f - 4.0f * ( float )stepIdx );
			const float deg = LightGizmoStepRotate( planarState, planarView, m, false );
			planarMaxStep = Max( planarMaxStep, idMath::Fabs( deg - planarPrevDeg ) );
			planarPrevDeg = deg;
			if( planarState.needReseedPlaneAngle )
			{
				sawEdgeOn = true;
			}
		}
		// Phase 3: sweep back down from y = 420 to y = 640 (edge-on -> planar re-entry with reseed)
		for( int stepIdx = 1; stepIdx <= 55; stepIdx++ )
		{
			const bool wasReseed = planarState.needReseedPlaneAngle;
			const idVec2 m( 1280.0f, 420.0f + 4.0f * ( float )stepIdx );
			const float deg = LightGizmoStepRotate( planarState, planarView, m, false );
			const float stepAbs = idMath::Fabs( deg - planarPrevDeg );
			planarMaxStep = Max( planarMaxStep, stepAbs );
			if( wasReseed && !planarState.needReseedPlaneAngle )
			{
				sawPlanarAfter = true;
				angleAtReentry = deg;
				reentryStep = stepAbs;
			}
			planarPrevDeg = deg;
		}
		const bool planarOK = sawPlanarBefore && sawEdgeOn && sawPlanarAfter
							  && idMath::Fabs( angleAtReentry ) > 30.0f
							  && reentryStep < 1e-3f
							  && planarMaxStep < 15.0f;

		test.Check( edgeOK && planarOK,
					"UnifiedGizmo UG-07: StepRotate locks edge-on vs planar per drag and reseeds cleanly across |denom| = 0.08 without jumps" );
	}
}

} //namespace ImGuiTools

CONSOLE_COMMAND( le_selfTest, "checks the easy-mode light geometry contracts and the map splice", NULL )
{
	ImGuiTools::LightSelfTest test;

	ImGuiTools::SelfTestSplice( test );
	ImGuiTools::SelfTestGeometry( test );
	ImGuiTools::SelfTestColor( test );
	ImGuiTools::SelfTestEmitterKeys( test );
	ImGuiTools::SelfTestEmitterGestures( test );
	ImGuiTools::SelfTestKindSwitch( test );
	ImGuiTools::SelfTestFixBatchB( test );
	ImGuiTools::SelfTestChoicesC( test );
	//puncho start
	ImGuiTools::SelfTestAimStart( test );
	ImGuiTools::SelfTestReviewFixesD( test );
	ImGuiTools::SelfTestEmitterCosts( test );
	//puncho end
	ImGuiTools::SelfTestOpenMode( test );
	ImGuiTools::SelfTestFogKeys( test );		// V7
	ImGuiTools::SelfTestLightShapeKeys( test );		// WP-J10: lamp_radius and shadow_softness
	ImGuiTools::SelfTestTintAndSunAim( test );		// TRACK J ( J-d editor ): tint and intensity, the sun's aim and its keys
	ImGuiTools::SelfTestReviewFixesJ( test );		// TRACK J ( J-d editor ): the Carbon and Neon reviews' fixes
	ImGuiTools::SelfTestEmitTexture( test );		// TRACK J ( WP-J26 ): emit_texture in the game's parse and the editor
	ImGuiTools::SelfTestUnifiedGizmo( test );		// Unified 4-in-1 3D light gizmo

	common->Printf( "le_selfTest: %d checks, %d passed, %d failed\n", test.run, test.run - test.failed, test.failed );
}

#endif // !ID_RETAIL
