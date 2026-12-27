/*
===========================================================================
Sink Render Bridge (SRB) - Headless End-to-End GPU Smoke Test
Links ONLY sink_bridge_client (zero Sink engine headers or GPU SDKs).
===========================================================================
*/
#include "../sink_render_bridge.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static void WritePPM( const char* path, const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t pitch )
{
	FILE* fp = fopen( path, "wb" );
	if( !fp ) return;
	fprintf( fp, "P6\n%u %u\n255\n", w, h );
	for( uint32_t y = 0; y < h; ++y )
	{
		const uint8_t* row = rgba + ( size_t )y * pitch;
		for( uint32_t x = 0; x < w; ++x )
		{
			if( fwrite( row + x * 4u, 1, 3, fp ) != 3 )
			{
				fclose( fp );
				return;
			}
		}
	}
	fclose( fp );
}

static void ComputeFrameStats( const srb_frame_desc_t& f, double& avgR, double& avgG, double& avgB, uint32_t& nonBlack, float& centerDepth )
{
	double sr = 0, sg = 0, sb = 0;
	nonBlack = 0;
	const uint8_t* c = ( const uint8_t* )f.color_ptr;
	for( uint32_t y = 0; y < f.height; ++y )
	{
		const uint8_t* row = c + ( size_t )y * f.color_pitch;
		for( uint32_t x = 0; x < f.width; ++x )
		{
			const uint8_t r = row[x * 4 + 0];
			const uint8_t g = row[x * 4 + 1];
			const uint8_t b = row[x * 4 + 2];
			sr += r; sg += g; sb += b;
			if( r > 2 || g > 2 || b > 2 ) ++nonBlack;
		}
	}
	const double n = ( double )f.width * ( double )f.height;
	avgR = sr / n; avgG = sg / n; avgB = sb / n;
	centerDepth = 0.0f;
	if( f.depth_ptr )
	{
		const uint8_t* drow = ( const uint8_t* )f.depth_ptr + ( size_t )( f.height / 2 ) * f.depth_pitch;
		const float* df = ( const float* )drow;
		centerDepth = df[f.width / 2];
	}
}

static void BuildQuad( std::vector<srb_vertex_t>& verts, std::vector<uint32_t>& idx,
	const float p0[3], const float p1[3], const float p2[3], const float p3[3],
	const float n[3] )
{
	uint32_t base = ( uint32_t )verts.size();
	const float pts[4][3] = {
		{ p0[0], p0[1], p0[2] }, { p1[0], p1[1], p1[2] },
		{ p2[0], p2[1], p2[2] }, { p3[0], p3[1], p3[2] }
	};
	const float uvs[4][2] = { {0, 0}, {4, 0}, {4, 4}, {0, 4} };
	for( int i = 0; i < 4; ++i )
	{
		srb_vertex_t v;
		memset( &v, 0, sizeof( v ) );
		memcpy( v.pos, pts[i], sizeof( v.pos ) );
		memcpy( v.uv, uvs[i], sizeof( v.uv ) );
		memcpy( v.normal, n, sizeof( v.normal ) );
		v.color[0] = v.color[1] = v.color[2] = v.color[3] = 255;
		verts.push_back( v );
	}
	// Doom 3 front-face winding (CCW when viewed from normal side)
	idx.push_back( base + 0 ); idx.push_back( base + 2 ); idx.push_back( base + 1 );
	idx.push_back( base + 0 ); idx.push_back( base + 3 ); idx.push_back( base + 2 );
}

int main( int argc, char** argv )
{
	if( argc < 3 )
	{
		fprintf( stderr, "Usage: srb_smoke_test <RBDoom3BFG.exe> <fs_basepath> [extra_args]\n" );
		return 2;
	}

	srb_init_desc_t desc;
	memset( &desc, 0, sizeof( desc ) );
	desc.api_version     = SRB_API_VERSION;
	desc.engine_exe_path = argv[1];
	desc.basepath        = argv[2];
	std::string defaultExtraArgs;
	if( argc >= 4 )
	{
		desc.extra_args = argv[3];
	}
	else
	{
		const char* tmpDir = getenv( "TEMP" );
		if( !tmpDir || !tmpDir[0] ) tmpDir = getenv( "TMP" );
		if( tmpDir && tmpDir[0] )
		{
			defaultExtraArgs = std::string( "+set fs_savepath \"" ) + tmpDir + "/srb_smoke\"";
			desc.extra_args = defaultExtraArgs.c_str();
		}
	}
	desc.width           = 640;
	desc.height          = 360;
	desc.timeout_ms      = 60000;

	printf( "[1] Spawning headless Sink Render Bridge...\n" );
	srb_context_t* ctx = NULL;
	srb_result_t r = srb_create( &desc, &ctx );
	if( r != SRB_OK || !ctx )
	{
		fprintf( stderr, "FAIL: srb_create returned %d\n", ( int )r );
		return 1;
	}
	printf( "    Connected! GPU: %s\n", srb_get_gpu_name( ctx ) );

	srb_camera_t cam;
	memset( &cam, 0, sizeof( cam ) );
	cam.origin[0]  = -120.0f; cam.origin[1]  = 0.0f; cam.origin[2]  = 48.0f;
	cam.forward[0] = 1.0f;    cam.forward[1] = 0.0f; cam.forward[2] = 0.0f;
	cam.left[0]    = 0.0f;    cam.left[1]    = 1.0f; cam.left[2]    = 0.0f;
	cam.up[0]      = 0.0f;    cam.up[1]      = 0.0f; cam.up[2]      = 1.0f;
	cam.fov_x_deg  = 90.0f;
	cam.fov_y_deg  = 58.7f;
	cam.z_near     = 1.0f;
	cam.time_ms    = 1000;
	cam.rdflags    = SRB_RDF_MAINVIEW;

	// Test A: Empty scene must clear to black + depth 0.0 (Carbon S5.2)
	srb_frame_desc_t frame;
	r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: empty render failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
		srb_destroy( ctx );
		return 1;
	}
	double ar, ag, ab; uint32_t nb; float cd;
	ComputeFrameStats( frame, ar, ag, ab, nb, cd );
	printf( "[2] Empty scene: %ux%u avg=(%.2f,%.2f,%.2f) nonBlack=%u centerDepth=%.6f zNear=%.2f\n",
		frame.width, frame.height, ar, ag, ab, nb, cd, frame.effective_z_near );
	if( nb != 0 || fabsf( cd ) > 1e-5f )
	{
		fprintf( stderr, "FAIL: empty scene not cleared! nb=%u cd=%f\n", nb, cd );
		srb_destroy( ctx );
		return 1;
	}

	// Test B: Push a lit wall + floor at x = +128 (distance = 248 from camera at x=-120)
	std::vector<srb_vertex_t> verts;
	std::vector<uint32_t> idx;
	// Back wall facing -X (toward camera at x=-120), at x = 128
	const float w0[3] = { 128,  256,   0 };
	const float w1[3] = { 128, -256,   0 };
	const float w2[3] = { 128, -256, 256 };
	const float w3[3] = { 128,  256, 256 };
	const float wn[3] = { -1, 0, 0 };
	BuildQuad( verts, idx, w0, w1, w2, w3, wn );
	// Floor at z = 0 facing +Z
	const float f0[3] = { -256, -256, 0 };
	const float f1[3] = {  256, -256, 0 };
	const float f2[3] = {  256,  256, 0 };
	const float f3[3] = { -256,  256, 0 };
	const float fn[3] = { 0, 0, 1 };
	BuildQuad( verts, idx, f0, f1, f2, f3, fn );

	// Create a live material using _white so it works regardless of which texture pak is mounted
	const char* testMatDecl =
		"{\n"
		"  diffusemap _white\n"
		"}\n";
	r = srb_override_decl_text( ctx, SRB_DECL_MATERIAL, "textures/srb_smoke_test", testMatDecl, ( uint32_t )strlen( testMatDecl ) );
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: srb_override_decl_text failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
		srb_destroy( ctx );
		return 1;
	}

	srb_surface_desc_t surf;
	surf.material_name = "textures/srb_smoke_test";
	surf.verts         = verts.data();
	surf.num_verts     = ( uint32_t )verts.size();
	surf.indices       = idx.data();
	surf.num_indices   = ( uint32_t )idx.size();
	surf.vertex_flags  = SRB_VFLAG_HAS_NORMAL | SRB_VFLAG_HAS_COLOR;

	r = srb_mesh_upsert( ctx, 1, &surf, 1, NULL, NULL, 0 );
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: srb_mesh_upsert failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
		srb_destroy( ctx );
		return 1;
	}

	// Push a dynamic emitter light illuminating the wall & floor
	srb_kv_t lightKvs[] = {
		{ "classname",    "light" },
		{ "origin",       "0 0 96" },
		{ "light_radius", "512 512 512" },
		{ "_color",       "1.0 0.85 0.65" },
		{ "emitter",      "1" },
		{ "emit_effect",  "flicker" },
		{ "emit_effect_speed", "3.0" },
		{ "emit_effect_amount", "0.6" }
	};
	srb_dict_t lightDict = { lightKvs, ( uint32_t )( sizeof( lightKvs ) / sizeof( lightKvs[0] ) ) };
	r = srb_object_upsert( ctx, 100, SRB_OBJ_LIGHT, &lightDict, NULL );
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: srb_object_upsert(light) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
		srb_destroy( ctx );
		return 1;
	}

	r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: lit render failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
		srb_destroy( ctx );
		return 1;
	}
	ComputeFrameStats( frame, ar, ag, ab, nb, cd );
	const float expectedDepth = frame.effective_z_near / 248.0f;
	printf( "[3] Lit scene: avg=(%.2f,%.2f,%.2f) nonBlack=%u centerDepth=%.6f (expected ~%.6f) draws=%u lights=%u\n",
		ar, ag, ab, nb, cd, expectedDepth, frame.num_draws, frame.num_lights );
	const char* outPpm = getenv( "SRB_SMOKE_OUT_PPM" );
	if( outPpm && outPpm[0] )
	{
		WritePPM( outPpm, ( const uint8_t* )frame.color_ptr, frame.width, frame.height, frame.color_pitch );
	}
	if( nb < 1000 || fabsf( cd - expectedDepth ) > 0.002f )
	{
		fprintf( stderr, "FAIL: lit scene pixels or reversed-Z depth invalid! nb=%u cd=%f expected=%f\n", nb, cd, expectedDepth );
		srb_destroy( ctx );
		return 1;
	}

	// Test C: Live material override changes pixels immediately (green tint)
	const char* greenMatDecl =
		"{\n"
		"  {\n"
		"    blend diffusemap\n"
		"    map _white\n"
		"    red 0.1\n"
		"    green 1.0\n"
		"    blue 0.1\n"
		"  }\n"
		"}\n";
	r = srb_override_decl_text( ctx, SRB_DECL_MATERIAL, "textures/srb_smoke_test", greenMatDecl, ( uint32_t )strlen( greenMatDecl ) );
	r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
	double gr, gg, gb; uint32_t gnb; float gcd;
	ComputeFrameStats( frame, gr, gg, gb, gnb, gcd );
	printf( "[4] Live .mtr override (green): avg=(%.2f,%.2f,%.2f) nonBlack=%u\n", gr, gg, gb, gnb );
	if( !( gg > gr * 1.3 && gg > gb * 1.3 ) )
	{
		fprintf( stderr, "FAIL: live .mtr override did not shift color to green!\n" );
		srb_destroy( ctx );
		return 1;
	}

	// Test D: Live RGBA8 image override (bright red on guis/assets/white) + revert
	std::vector<uint8_t> redTex( 16 * 16 * 4 );
	for( size_t i = 0; i < 16 * 16; ++i ) { redTex[i*4+0] = 255; redTex[i*4+1] = 16; redTex[i*4+2] = 16; redTex[i*4+3] = 255; }
	r = srb_override_decl_text( ctx, SRB_DECL_MATERIAL, "textures/srb_smoke_test", testMatDecl, ( uint32_t )strlen( testMatDecl ) );
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: srb_override_decl_text(restore) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
		srb_destroy( ctx );
		return 1;
	}
	r = srb_override_image_rgba8( ctx, "guis/assets/white", 16, 16, redTex.data() );
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: srb_override_image_rgba8 failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
		srb_destroy( ctx );
		return 1;
	}
	r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: red override render failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
		srb_destroy( ctx );
		return 1;
	}
	double rr, rg, rb; uint32_t rnb; float rcd;
	ComputeFrameStats( frame, rr, rg, rb, rnb, rcd );
	printf( "[5] Live RGBA8 override (red): avg=(%.2f,%.2f,%.2f)\n", rr, rg, rb );
	if( !( rr > rg * 1.3 && rr > rb * 1.3 ) )
	{
		fprintf( stderr, "FAIL: live RGBA8 image override did not shift color to red!\n" );
		srb_destroy( ctx );
		return 1;
	}
	r = srb_override_image_rgba8( ctx, "guis/assets/white", 0, 0, NULL ); // revert
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: srb_override_image_rgba8(revert) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
		srb_destroy( ctx );
		return 1;
	}
	r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: post-revert render failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
		srb_destroy( ctx );
		return 1;
	}
	double revR, revG, revB; uint32_t revNb; float revCd;
	ComputeFrameStats( frame, revR, revG, revB, revNb, revCd );
	printf( "    Live RGBA8 revert verified: avg=(%.2f,%.2f,%.2f)\n", revR, revG, revB );
	if( !( fabs( revR - ar ) < 15.0 && revG > rr * 0.5 ) )
	{
		fprintf( stderr, "FAIL: live RGBA8 image revert did not restore white!\n" );
		srb_destroy( ctx );
		return 1;
	}

	// Test E: Dynamic resize grow & shrink verifying BOTH upper & lower halves render lit pixels (tr.renderCrops[0])
	{
		const uint32_t sizes[][2] = { { 1280, 720 }, { 320, 180 }, { 960, 720 }, { 640, 360 } };
		for( size_t si = 0; si < sizeof( sizes ) / sizeof( sizes[0] ); ++si )
		{
			const uint32_t rw = sizes[si][0];
			const uint32_t rh = sizes[si][1];
			r = srb_resize( ctx, rw, rh );
			if( r != SRB_OK )
			{
				fprintf( stderr, "FAIL: srb_resize(%ux%u) failed: %d (%s)\n", rw, rh, ( int )r, srb_get_last_error( ctx ) );
				srb_destroy( ctx );
				return 1;
			}
			cam.time_ms += 100;
			r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
			if( r != SRB_OK || frame.width != rw || frame.height != rh )
			{
				fprintf( stderr, "FAIL: post-resize render mismatch: got %ux%u expected %ux%u (r=%d)\n",
					frame.width, frame.height, rw, rh, ( int )r );
				srb_destroy( ctx );
				return 1;
			}
			uint32_t upperNonBlack = 0, lowerNonBlack = 0;
			const uint8_t* c = ( const uint8_t* )frame.color_ptr;
			for( uint32_t y = 0; y < frame.height; ++y )
			{
				const uint8_t* row = c + ( size_t )y * frame.color_pitch;
				for( uint32_t x = 0; x < frame.width; ++x )
				{
					if( row[x * 4 + 0] > 2 || row[x * 4 + 1] > 2 || row[x * 4 + 2] > 2 )
					{
						if( y < frame.height / 2 ) ++upperNonBlack;
						else ++lowerNonBlack;
					}
				}
			}
			if( upperNonBlack < 100 || lowerNonBlack < 100 )
			{
				fprintf( stderr, "FAIL: post-resize %ux%u clipped render crop! upperNonBlack=%u lowerNonBlack=%u\n",
					rw, rh, upperNonBlack, lowerNonBlack );
				srb_destroy( ctx );
				return 1;
			}
		}
		printf( "[6] Dynamic resize grow/shrink (1280x720 -> 320x180 -> 960x720 -> 640x360) verified!\n" );
	}

	// Test H: Image reload safety (FBO / _ldr textures must not be destroyed by reloadAll or named reload)
	{
		r = srb_reload_all_images( ctx, 1 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_reload_all_images(1) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		r = srb_reload_image( ctx, "_ldr", 1 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_reload_image(_ldr, 1) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		cam.time_ms += 100;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: post-reload_images render failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		double hr, hg, hb; uint32_t hnb; float hcd;
		ComputeFrameStats( frame, hr, hg, hb, hnb, hcd );
		if( hnb < 1000 )
		{
			fprintf( stderr, "FAIL: post-reload_images render black! nonBlack=%u\n", hnb );
			srb_destroy( ctx );
			return 1;
		}
		printf( "[6b] Image reload safety (all + _ldr) verified: avg=(%.2f,%.2f,%.2f) nonBlack=%u\n", hr, hg, hb, hnb );
	}

	// Test I: Degenerate / NaN / zero / collinear camera inputs must not crash or disconnect
	{
		srb_camera_t badCam = cam;
		badCam.origin[0] = nanf( "" );
		badCam.forward[0] = nanf( "" );
		r = srb_render_frame( ctx, &badCam, SRB_FRAME_WANT_DEPTH, &frame );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: NaN camera failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}

		badCam = cam;
		memset( badCam.forward, 0, sizeof( badCam.forward ) );
		memset( badCam.left, 0, sizeof( badCam.left ) );
		memset( badCam.up, 0, sizeof( badCam.up ) );
		r = srb_render_frame( ctx, &badCam, SRB_FRAME_WANT_DEPTH, &frame );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: zero-basis camera failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}

		badCam = cam;
		badCam.forward[0] = 0.0f; badCam.forward[1] = 0.0f; badCam.forward[2] = 1.0f;
		badCam.left[0]    = 0.0f; badCam.left[1]    = 0.0f; badCam.left[2]    = 1.0f;
		badCam.up[0]      = 0.0f; badCam.up[1]      = 0.0f; badCam.up[2]      = 1.0f;
		r = srb_render_frame( ctx, &badCam, SRB_FRAME_WANT_DEPTH, &frame );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: collinear camera failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}

		// Subsequent valid camera must still render normally
		cam.time_ms += 100;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		double ir, ig, ib; uint32_t inb; float icd;
		ComputeFrameStats( frame, ir, ig, ib, inb, icd );
		if( r != SRB_OK || inb < 1000 )
		{
			fprintf( stderr, "FAIL: post-bad-camera normal render failed: r=%d nb=%u\n", ( int )r, inb );
			srb_destroy( ctx );
			return 1;
		}
		printf( "[6c] Degenerate/NaN/collinear camera resilience verified!\n" );
	}

	// Test J: Multi-stage "<none>" DECL_FX must not infinitely re-trigger expired unnamed stages
	{
		// Temporarily remove main light 100 so only the FX lights illuminate the white wall
		r = srb_object_destroy( ctx, 100 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: destroy light 100 for FX test failed: %d\n", ( int )r );
			srb_destroy( ctx );
			return 1;
		}
		const char* unnamedFxDecl =
			"fx fx/srb_unnamed_stage_test {\n"
			"  {\n"
			"    delay 0\n"
			"    duration 0.1\n"
			"    light \"lights/defaultPointLight\", 0.0, 1.0, 0.0, 400\n"
			"  }\n"
			"  {\n"
			"    delay 0\n"
			"    duration 5.0\n"
			"    light \"lights/defaultPointLight\", 0.0, 0.0, 1.0, 400\n"
			"  }\n"
			"}\n";
		r = srb_override_decl_text( ctx, SRB_DECL_FX, "fx/srb_unnamed_stage_test", unnamedFxDecl, ( uint32_t )strlen( unnamedFxDecl ) );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: override unnamed FX decl failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		srb_kv_t fxEntKvs[] = {
			{ "classname", "func_fx" },
			{ "origin",    "0 0 96" },
			{ "fx",        "fx/srb_unnamed_stage_test" }
		};
		srb_dict_t fxEntDict = { fxEntKvs, ( uint32_t )( sizeof( fxEntKvs ) / sizeof( fxEntKvs[0] ) ) };
		r = srb_object_upsert( ctx, 210, SRB_OBJ_FX, &fxEntDict, NULL );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: upsert func_fx 210 failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		const uint32_t t0 = 5000;
		r = srb_fx_trigger( ctx, 210, t0 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: trigger func_fx 210 failed: %d\n", ( int )r );
			srb_destroy( ctx );
			return 1;
		}
		// At t0 + 50 ms: both stage 0 (green) and stage 1 (blue) are active
		cam.time_ms = t0 + 50;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		double g0r, g0g, g0b; uint32_t g0nb; float g0cd;
		ComputeFrameStats( frame, g0r, g0g, g0b, g0nb, g0cd );
		if( r != SRB_OK || g0g < 5.0 || g0b < 5.0 )
		{
			fprintf( stderr, "FAIL: unnamed FX t+50ms expected green+blue active, got avg=(%.2f,%.2f,%.2f)\n", g0r, g0g, g0b );
			srb_destroy( ctx );
			return 1;
		}
		// At t0 + 500 ms and t0 + 600 ms: stage 0 (duration 0.1s) must be expired and NOT re-trigger
		cam.time_ms = t0 + 500;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		cam.time_ms = t0 + 600;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		double g1r, g1g, g1b; uint32_t g1nb; float g1cd;
		ComputeFrameStats( frame, g1r, g1g, g1b, g1nb, g1cd );
		printf( "[6d] Unnamed multi-stage DECL_FX: t+50ms=(%.2f,%.2f,%.2f) t+600ms=(%.2f,%.2f,%.2f)\n",
			g0r, g0g, g0b, g1r, g1g, g1b );
		if( r != SRB_OK || g1b < 5.0 || g1g > g1b * 0.35 )
		{
			fprintf( stderr, "FAIL: unnamed FX stage 0 re-triggered after expiry! t+600ms=(%.2f,%.2f,%.2f)\n", g1r, g1g, g1b );
			srb_destroy( ctx );
			return 1;
		}
		srb_object_destroy( ctx, 210 );
		// Restore main light 100
		r = srb_object_upsert( ctx, 100, SRB_OBJ_LIGHT, &lightDict, NULL );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: restore light 100 failed: %d\n", ( int )r );
			srb_destroy( ctx );
			return 1;
		}
	}

	// Test K: func_decal projected onto wall at x=128, survives wall mesh_upsert rebuild, clears on destroy
	{
		const char* decalMatDecl =
			"{\n"
			"  DECAL_MACRO\n"
			"  {\n"
			"    blend blend\n"
			"    map _white\n"
			"    red 0.05\n"
			"    green 0.05\n"
			"    blue 1.0\n"
			"  }\n"
			"}\n";
		r = srb_override_decl_text( ctx, SRB_DECL_MATERIAL, "textures/srb_test_decal", decalMatDecl, ( uint32_t )strlen( decalMatDecl ) );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: override decal material failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		auto sampleCenterRgb = []( const srb_frame_desc_t& f, double& cr, double& cg, double& cb ) {
			const uint8_t* px = ( const uint8_t* )f.color_ptr
				+ ( size_t )( f.height / 2 ) * f.color_pitch
				+ ( size_t )( f.width / 2 ) * 4u;
			cr = px[0]; cg = px[1]; cb = px[2];
		};

		// Baseline warm-white wall at center (no decal)
		cam.time_ms += 100;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		double baseR, baseG, baseB;
		sampleCenterRgb( frame, baseR, baseG, baseB );

		srb_kv_t decalKvs[] = {
			{ "classname", "func_decal" },
			{ "origin",    "120 0 48" },
			{ "angles",    "0 180 0" },
			{ "material",  "textures/srb_test_decal" },
			{ "decalSize", "160 160" },
			{ "depth",     "32" },
			{ "parallel",  "1" }
		};
		srb_dict_t decalDict = { decalKvs, ( uint32_t )( sizeof( decalKvs ) / sizeof( decalKvs[0] ) ) };
		r = srb_object_upsert( ctx, 220, SRB_OBJ_ENTITY, &decalDict, NULL );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: upsert func_decal failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		cam.time_ms += 100;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		double decR, decG, decB;
		sampleCenterRgb( frame, decR, decG, decB );
		if( r != SRB_OK || !( decB > decR + 40.0 && decB > decG + 40.0 ) )
		{
			fprintf( stderr, "FAIL: func_decal did not project blue decal! base=(%.0f,%.0f,%.0f) decal=(%.0f,%.0f,%.0f)\n",
				baseR, baseG, baseB, decR, decG, decB );
			srb_destroy( ctx );
			return 1;
		}

		// Rebuild wall mesh -> decal MUST survive
		r = srb_mesh_upsert( ctx, 1, &surf, 1, NULL, NULL, 0 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: wall rebuild during decal test failed: %d\n", ( int )r );
			srb_destroy( ctx );
			return 1;
		}
		cam.time_ms += 100;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		double rebR, rebG, rebB;
		sampleCenterRgb( frame, rebR, rebG, rebB );
		if( r != SRB_OK || !( rebB > rebR + 40.0 && rebB > rebG + 40.0 ) )
		{
			fprintf( stderr, "FAIL: func_decal lost after wall mesh_upsert! rebuild=(%.0f,%.0f,%.0f)\n", rebR, rebG, rebB );
			srb_destroy( ctx );
			return 1;
		}

		// Destroy decal -> wall must return to warm-white (R >= B)
		r = srb_object_destroy( ctx, 220 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: destroy func_decal failed: %d\n", ( int )r );
			srb_destroy( ctx );
			return 1;
		}
		cam.time_ms += 100;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		double clrR, clrG, clrB;
		sampleCenterRgb( frame, clrR, clrG, clrB );
		printf( "[6e] func_decal verified: base=(%.0f,%.0f,%.0f) decal=(%.0f,%.0f,%.0f) postRebuild=(%.0f,%.0f,%.0f) postDestroy=(%.0f,%.0f,%.0f)\n",
			baseR, baseG, baseB, decR, decG, decB, rebR, rebG, rebB, clrR, clrG, clrB );
		if( r != SRB_OK || clrB > clrR + 20.0 )
		{
			fprintf( stderr, "FAIL: func_decal did not clear after destroy! postDestroy=(%.0f,%.0f,%.0f)\n", clrR, clrG, clrB );
			srb_destroy( ctx );
			return 1;
		}
	}

	// Test F: FX volume upsert, live spec override, trigger, render & destroy
	{
		srb_kv_t fxKvs[] = {
			{ "classname", "fx_volume" },
			{ "origin",    "32 0 64" },
			{ "size",      "64 64 64" }
		};
		srb_dict_t fxDict = { fxKvs, ( uint32_t )( sizeof( fxKvs ) / sizeof( fxKvs[0] ) ) };
		r = srb_object_upsert( ctx, 200, SRB_OBJ_FX_VOLUME, &fxDict, NULL );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_object_upsert(fx_volume) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		srb_fx_volume_live_spec_t live;
		memset( &live, 0, sizeof( live ) );
		live.enabled        = 1;
		live.opacity        = 0.85f;
		live.blend_mode     = -1;
		live.depth_feather  = 8.0f;
		live.edge_feather   = 0.15f;
		live.billboard      = 1;
		live.sprite_size    = 1.25f;
		live.bottom_size    = 1.0f;
		live.top_size       = 1.0f;
		live.color[0]       = 1.0f; live.color[1] = 0.6f; live.color[2] = 0.2f; live.color[3] = 1.0f;
		live.emissive_scale = 2.0f;
		r = srb_fx_volume_set_live_spec( ctx, 200, &live );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_fx_volume_set_live_spec failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		r = srb_fx_trigger( ctx, 0, cam.time_ms );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_fx_trigger failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		cam.time_ms += 250;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: FX volume render failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		r = srb_object_destroy( ctx, 200 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_object_destroy(fx_volume) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		printf( "[7] FX volume upsert + live override + trigger + destroy OK!\n" );
	}

	// Test L: Full mipmap chain + persistent live image override cache + _s/_rmao alias + alphaTest cutout + reload(force=0)
	{
		const uint32_t texW = 64, texH = 64;
		std::vector<uint8_t> basecolorTex( texW * texH * 4u );
		std::vector<uint8_t> normalTex( texW * texH * 4u );
		std::vector<uint8_t> rmaoTex( texW * texH * 4u );
		for( uint32_t y = 0; y < texH; ++y )
		{
			for( uint32_t x = 0; x < texW; ++x )
			{
				const size_t idx4 = ( ( size_t )y * texW + x ) * 4u;
				// High-contrast cyan-teal checker to exercise sRGB mip downsampling + 50% transparent half for real alphaTest cutout
				const bool brightCell = ( ( ( x >> 3 ) ^ ( y >> 3 ) ) & 1u ) != 0u;
				basecolorTex[idx4 + 0] = brightCell ? 32 : 16;
				basecolorTex[idx4 + 1] = brightCell ? 236 : 168;
				basecolorTex[idx4 + 2] = brightCell ? 248 : 184;
				basecolorTex[idx4 + 3] = ( x < texW / 2 ) ? 255 : 0;

				// Gentle tangent-space wave normal to exercise normal mip renormalization
				const float nx = 0.25f * sinf( ( float )x * 0.25f );
				const float ny = 0.25f * cosf( ( float )y * 0.25f );
				const float nz = sqrtf( 1.0f - nx * nx - ny * ny );
				normalTex[idx4 + 0] = ( uint8_t )( ( nx * 0.5f + 0.5f ) * 255.0f + 0.5f );
				normalTex[idx4 + 1] = ( uint8_t )( ( ny * 0.5f + 0.5f ) * 255.0f + 0.5f );
				normalTex[idx4 + 2] = ( uint8_t )( ( nz * 0.5f + 0.5f ) * 255.0f + 0.5f );
				normalTex[idx4 + 3] = 255;

				// Linear RMAO (roughness=160, metal=0, ao=255) uploaded under _rmao to test _s -> _rmao alias resolution
				rmaoTex[idx4 + 0] = 160;
				rmaoTex[idx4 + 1] = 0;
				rmaoTex[idx4 + 2] = 255;
				rmaoTex[idx4 + 3] = 255;
			}
		}

		// Upload 64x64 live image overrides BEFORE creating the virtual material decl
		r = srb_override_image_rgba8( ctx, "textures/srb_live_mip_d", texW, texH, basecolorTex.data() );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_override_image_rgba8(basecolor 64x64) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		r = srb_override_image_rgba8( ctx, "textures/srb_live_mip_local", texW, texH, normalTex.data() );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_override_image_rgba8(normal 64x64) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		r = srb_override_image_rgba8( ctx, "textures/srb_live_mip_rmao", texW, texH, rmaoTex.data() );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_override_image_rgba8(rmao 64x64) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}

		const char* mipMatOpaque =
			"{\n"
			"  diffusemap textures/srb_live_mip_d\n"
			"  bumpmap textures/srb_live_mip_local\n"
			"  specularmap textures/srb_live_mip_s\n"
			"}\n";
		r = srb_override_decl_text( ctx, SRB_DECL_MATERIAL, "textures/srb_live_mip_mat", mipMatOpaque, ( uint32_t )strlen( mipMatOpaque ) );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_override_decl_text(srb_live_mip_mat opaque) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}

		srb_surface_desc_t mipSurf = surf;
		mipSurf.material_name = "textures/srb_live_mip_mat";
		r = srb_mesh_upsert( ctx, 1, &mipSurf, 1, NULL, NULL, 0 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_mesh_upsert(srb_live_mip_mat) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}

		cam.time_ms += 100;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: render srb_live_mip_mat (opaque) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		double mr0, mg0, mb0; uint32_t mnb0; float mcd0;
		ComputeFrameStats( frame, mr0, mg0, mb0, mnb0, mcd0 );
		if( mnb0 < 1000 || !( mg0 > mr0 * 1.4 && mb0 > mr0 * 1.4 ) )
		{
			fprintf( stderr, "FAIL: cached live overrides not applied on virtual material! avg=(%.2f,%.2f,%.2f) nb=%u\n",
				mr0, mg0, mb0, mnb0 );
			srb_destroy( ctx );
			return 1;
		}

		// Toggle alphaTest 0.5 on the virtual material: cached live overrides must persist AND cut out the alpha==0 half!
		const char* mipMatAlphaTest =
			"{\n"
			"  {\n"
			"    blend diffusemap\n"
			"    map textures/srb_live_mip_d\n"
			"    alphaTest 0.5\n"
			"  }\n"
			"  bumpmap textures/srb_live_mip_local\n"
			"  specularmap textures/srb_live_mip_s\n"
			"}\n";
		r = srb_override_decl_text( ctx, SRB_DECL_MATERIAL, "textures/srb_live_mip_mat", mipMatAlphaTest, ( uint32_t )strlen( mipMatAlphaTest ) );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_override_decl_text(srb_live_mip_mat alphaTest) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}

		cam.time_ms += 100;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: render srb_live_mip_mat (alphaTest) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		double mr1, mg1, mb1; uint32_t mnb1; float mcd1;
		ComputeFrameStats( frame, mr1, mg1, mb1, mnb1, mcd1 );
		if( mnb1 < 1000 || !( mg1 > mr1 * 1.4 && mb1 > mr1 * 1.4 ) || !( mnb1 < mnb0 * 3u / 4u ) )
		{
			fprintf( stderr, "FAIL: live alphaTest cutout/cache mismatch! opaque=(%.2f,%.2f,%.2f) nb=%u alphaTest=(%.2f,%.2f,%.2f) nb=%u\n",
				mr0, mg0, mb0, mnb0, mr1, mg1, mb1, mnb1 );
			srb_destroy( ctx );
			return 1;
		}

		// Non-forced reload (force=0) of an overridden image must evict the override and restore default/disk pixels
		r = srb_reload_image( ctx, "textures/srb_live_mip_d", 0 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: srb_reload_image(srb_live_mip_d, force=0) failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		cam.time_ms += 100;
		r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: render after non-forced reload failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		double mr2, mg2, mb2; uint32_t mnb2; float mcd2;
		ComputeFrameStats( frame, mr2, mg2, mb2, mnb2, mcd2 );
		printf( "[7b] Live 64x64 mipmap + _s/_rmao + alphaTest + reload(force=0): opaque=(%.2f,%.2f,%.2f) nb=%u alphaTest=(%.2f,%.2f,%.2f) nb=%u postReload=(%.2f,%.2f,%.2f)\n",
			mr0, mg0, mb0, mnb0, mr1, mg1, mb1, mnb1, mr2, mg2, mb2 );
		if( mg2 > mr2 * 1.4 && mb2 > mr2 * 1.4 )
		{
			fprintf( stderr, "FAIL: srb_reload_image(force=0) left stale cyan override on GPU! avg=(%.2f,%.2f,%.2f)\n",
				mr2, mg2, mb2 );
			srb_destroy( ctx );
			return 1;
		}

		// Revert remaining live image overrides cleanly with NULL
		if( srb_override_image_rgba8( ctx, "textures/srb_live_mip_d", 0, 0, NULL ) != SRB_OK
			|| srb_override_image_rgba8( ctx, "textures/srb_live_mip_local", 0, 0, NULL ) != SRB_OK
			|| srb_override_image_rgba8( ctx, "textures/srb_live_mip_rmao", 0, 0, NULL ) != SRB_OK )
		{
			fprintf( stderr, "FAIL: reverting live 64x64 image overrides failed: %s\n", srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		r = srb_override_decl_text( ctx, SRB_DECL_MATERIAL, "textures/srb_live_mip_mat", NULL, 0 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: reverting srb_live_mip_mat decl failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
		// Restore original wall mesh surface for stress test
		r = srb_mesh_upsert( ctx, 1, &surf, 1, NULL, NULL, 0 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: restoring mesh 1 after Test L failed: %d (%s)\n", ( int )r, srb_get_last_error( ctx ) );
			srb_destroy( ctx );
			return 1;
		}
	}

	// Test G: Rapid mesh upsert stress test (>100 edits exercising static slice uploads)
	for( int iter = 0; iter < 110; ++iter )
	{
		float org[3] = { 0.0f, 0.0f, ( float )( iter % 4 ) * 0.5f };
		r = srb_mesh_upsert( ctx, 1, &surf, 1, org, NULL, 0 );
		if( r != SRB_OK )
		{
			fprintf( stderr, "FAIL: stress mesh upsert failed at iter %d: %d\n", iter, ( int )r );
			srb_destroy( ctx );
			return 1;
		}
	}
	r = srb_render_frame( ctx, &cam, SRB_FRAME_WANT_DEPTH, &frame );
	if( r != SRB_OK )
	{
		fprintf( stderr, "FAIL: post-stress render failed: %d\n", ( int )r );
		srb_destroy( ctx );
		return 1;
	}
	printf( "[7] 110 rapid mesh upserts + render OK!\n" );

	srb_destroy( ctx );
	printf( "[8] Clean shutdown complete. ALL SMOKE TESTS PASSED!\n" );
	return 0;
}
