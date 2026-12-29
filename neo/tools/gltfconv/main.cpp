#include "ConvTypes.h"
#include "ConvVfs.h"
#include "DefGraph.h"
#include "GltfWriter.h"
#include "Verifier.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;

namespace
{

void PrintUsage()
{
	std::cout <<
		"rbgltfconv - Standalone RBDOOM-3-BFG glTF 2.0 Asset Converter & Combiner\n\n"
		"Usage:\n"
		"  rbgltfconv convert <input_model> -o <output.glb> [--anim <anim1> ...] [--fps <N>] [--scale <S>] [--verify]\n"
		"  rbgltfconv batch   --base <base_dir> --out <out_dir> [--jobs <N>] [--md5-only] [--verify]\n"
		"  rbgltfconv verify  --manifest <manifest.json> --base <base_dir> --out <out_dir>\n"
		"  rbgltfconv inspect <file.glb|file.gltf>\n"
		"  rbgltfconv --help\n";
}

std::string StemFromPath( const std::string& p )
{
	return gltfconv::StripExtension( fs::path( p ).filename().string() );
}

int CmdConvert( int argc, char** argv )
{
	if( argc < 3 )
	{
		PrintUsage();
		return 2;
	}
	std::string inputPath = argv[2];
	std::string outPath;
	std::vector<std::string> animPaths;
	int fps = 0;
	float scale = 1.0f;
	bool fpsSet = false;
	bool scaleSet = false;
	bool verify = false;

	for( int i = 3; i < argc; ++i )
	{
		std::string arg = argv[i];
		if( ( arg == "-o" || arg == "--out" ) && i + 1 < argc )
		{
			outPath = argv[++i];
		}
		else if( arg == "--anim" && i + 1 < argc )
		{
			animPaths.push_back( argv[++i] );
		}
		else if( arg == "--fps" && i + 1 < argc )
		{
			fps = std::atoi( argv[++i] );
			if( fps <= 0 )
			{
				std::cerr << "Error: --fps must be > 0\n";
				return 2;
			}
			fpsSet = true;
		}
		else if( arg == "--scale" && i + 1 < argc )
		{
			scale = std::strtof( argv[++i], nullptr );
			if( !( scale > 0.0f ) )
			{
				std::cerr << "Error: --scale must be > 0\n";
				return 2;
			}
			scaleSet = true;
		}
		else if( arg == "--verify" )
		{
			verify = true;
		}
		else
		{
			std::cerr << "Unknown convert argument: " << arg << "\n";
			return 2;
		}
	}

	if( outPath.empty() )
	{
		outPath = gltfconv::StripExtension( inputPath ) + ".glb";
	}

	std::string ext = gltfconv::FileExtensionLower( inputPath );
	if( ext != ".fbx" )
	{
		if( fpsSet ) std::cerr << "Warning: --fps is only used for FBX input and will be ignored for '" << inputPath << "'\n";
		if( scaleSet ) std::cerr << "Warning: --scale is only used for FBX input and will be ignored for '" << inputPath << "'\n";
	}

	std::vector<uint8_t> bytes;
	if( !gltfconv::ConvVfs::ReadDiskFile( inputPath, bytes ) )
	{
		std::cerr << "Error: unable to read input file: " << inputPath << "\n";
		return 1;
	}

	if( gltfconv::IsLegacyCameraExt( ext ) || ext == ".bcanim" )
	{
		if( !animPaths.empty() )
		{
			std::cerr << "Warning: --anim is ignored for camera input '" << inputPath << "'\n";
		}
		gltfconv::CameraAnimData cam;
		std::string err;
		const bool isBin = ( ext == ".bcanim" );
		if( !gltfconv::LoadCameraFromBytes( bytes, inputPath, isBin, cam, err ) )
		{
			std::cerr << "Error loading camera '" << inputPath << "': " << err << "\n";
			return 1;
		}
		gltfconv::GlbWriteOptions writeOpts;
		if( !gltfconv::WriteCameraGlb( cam, outPath, writeOpts, err ) )
		{
			std::cerr << "Error writing camera GLB '" << outPath << "': " << err << "\n";
			return 1;
		}
		std::cout << "Converted camera: " << inputPath << " -> " << outPath
			<< " (frames=" << cam.frames.size()
			<< ", fps=" << cam.frameRate
			<< ", cuts=" << cam.cuts.size() << ")\n";
		if( verify )
		{
			if( !gltfconv::VerifyCameraRoundTrip( cam, outPath, err ) )
			{
				std::cerr << "Verify Camera FAILED: " << err << "\n";
				return 1;
			}
			std::cout << "Verify Camera: PASS\n";
		}
		return 0;
	}

	gltfconv::ModelData model;
	std::string err;
	bool isBin = ( ext == ".bmd5mesh" || ext == ".blwo" || ext == ".base" || ext == ".bma" || ext == ".bobj" ||
		ext == ".bflt" || ext == ".bglb" || ext == ".bgltf" );
	if( !gltfconv::LoadModelFromVfsOrDisk( bytes, inputPath, isBin, fps, scale, model, err ) )
	{
		std::cerr << "Error loading model '" << inputPath << "': " << err << "\n";
		return 1;
	}

	std::unordered_set<std::string> usedAnimNames;
	for( const std::string& ap : animPaths )
	{
		std::vector<uint8_t> ab;
		if( !gltfconv::ConvVfs::ReadDiskFile( ap, ab ) )
		{
			std::cerr << "Error reading anim '" << ap << "'\n";
			return 1;
		}
		std::string baseName = gltfconv::SanitizeGltfName( StemFromPath( ap ) );
		if( baseName.empty() ) baseName = "anim";
		std::string uniqueName = baseName;
		for( int suffix = 2; !usedAnimNames.insert( gltfconv::ToLowerAscii( uniqueName ) ).second; ++suffix )
		{
			uniqueName = baseName + "_" + std::to_string( suffix );
		}
		gltfconv::AnimClip clip;
		if( !gltfconv::LoadAnimFromBytes( ab, ap, uniqueName, clip, err ) )
		{
			std::cerr << "Error loading anim '" << ap << "': " << err << "\n";
			return 1;
		}
		model.clips.push_back( std::move( clip ) );
	}

	gltfconv::GlbWriteOptions writeOpts;
	writeOpts.legacyDoomTangents = ( ext != ".fbx" && ext != ".obj" && ext != ".bglb" && ext != ".bgltf" );
	if( !gltfconv::WriteModelGlb( model, outPath, writeOpts, err ) )
	{
		std::cerr << "Error writing GLB '" << outPath << "': " << err << "\n";
		return 1;
	}

	std::cout << "Converted: " << inputPath << " -> " << outPath
		<< " (surfaces=" << model.surfaces.size()
		<< ", joints=" << model.joints.size()
		<< ", clips=" << model.clips.size() << ")\n";

	if( verify )
	{
		if( !gltfconv::VerifyGlbSchema( outPath, err ) )
		{
			std::cerr << "Verify Stage 1 FAILED: " << err << "\n";
			return 1;
		}
		if( !gltfconv::VerifyModelRoundTrip( model, outPath, 1e-2f, err ) )
		{
			std::cerr << "Verify Stage 2 FAILED: " << err << "\n";
			return 1;
		}
		if( !model.clips.empty() && !gltfconv::VerifyAnimClipsRoundTrip( model.clips, model.joints, outPath, true, err ) )
		{
			std::cerr << "Verify Stage 3 FAILED: " << err << "\n";
			return 1;
		}
		std::cout << "Verify Stages 1-3: PASS\n";
	}
	return 0;
}

int CmdBatch( int argc, char** argv )
{
	std::string baseDir, outDir;
	int jobs = static_cast<int>( std::max( 1u, std::thread::hardware_concurrency() ) );
	bool verify = false;
	bool md5Only = false;

	for( int i = 2; i < argc; ++i )
	{
		std::string arg = argv[i];
		if( arg == "--base" && i + 1 < argc ) baseDir = argv[++i];
		else if( arg == "--out" && i + 1 < argc ) outDir = argv[++i];
		else if( arg == "--jobs" && i + 1 < argc ) jobs = std::max( 1, std::atoi( argv[++i] ) );
		else if( arg == "--md5-only" ) md5Only = true;
		else if( arg == "--verify" ) verify = true;
		else
		{
			std::cerr << "Unknown batch argument: " << arg << "\n";
			return 2;
		}
	}

	if( baseDir.empty() || outDir.empty() )
	{
		PrintUsage();
		return 2;
	}

	gltfconv::ConvVfs vfs;
	std::string err;
	if( !vfs.MountDir( baseDir, err ) )
	{
		std::cerr << "VFS mount failed: " << err << "\n";
		return 1;
	}
	std::cout << "Mounted VFS (" << vfs.EntryCount() << " entries) from: " << baseDir << "\n";

	gltfconv::BatchReport rep;
	if( !gltfconv::RunBatchConversion( vfs, outDir, jobs, verify, rep, err, md5Only ) )
	{
		std::cerr << "Batch conversion failed: " << err << "\n";
		return 1;
	}

	std::cout << "Batch conversion complete -> " << outDir << "\n"
		<< "  staticConverted=" << rep.staticConverted << " (skippedEmpty=" << rep.staticSkippedEmpty << ", failed=" << rep.staticFailed << ")\n"
		<< "  skinnedConverted=" << rep.skinnedConverted << " (failed=" << rep.skinnedFailed << ")\n"
		<< "  embeddedClips=" << rep.embeddedClips << "\n"
		<< "  animLibsWritten=" << rep.animLibsWritten << " (sharedClips=" << rep.sharedClips << ")\n"
		<< "  animFailed=" << rep.animFailed << " orphanUnmatchedAnims=" << rep.orphanUnmatchedAnims << "\n"
		<< "  camerasConverted=" << rep.camerasConverted << " (failed=" << rep.camerasFailed << ", unresolved=" << rep.camerasUnresolved << ")\n"
		<< "  shadowedDefsWritten=" << rep.defsWritten << "\n"
		<< "  shadowedPreloadsWritten=" << rep.preloadsWritten << "\n"
		<< "  manifest=" << rep.manifestPath << "\n";

	for( size_t i = 0; i < std::min<size_t>( rep.errors.size(), 25 ); ++i )
	{
		std::cerr << "  [error] " << rep.errors[i] << "\n";
	}
	if( rep.errors.size() > 25 )
	{
		std::cerr << "  ... (" << ( rep.errors.size() - 25 ) << " additional errors omitted)\n";
	}

	return ( rep.staticFailed == 0 && rep.skinnedFailed == 0 && rep.animFailed == 0 && rep.camerasFailed == 0 && rep.errors.empty() ) ? 0 : 1;
}

int CmdVerify( int argc, char** argv )
{
	std::string manifestPath, baseDir, outDir;
	for( int i = 2; i < argc; ++i )
	{
		std::string arg = argv[i];
		if( arg == "--manifest" && i + 1 < argc ) manifestPath = argv[++i];
		else if( arg == "--base" && i + 1 < argc ) baseDir = argv[++i];
		else if( arg == "--out" && i + 1 < argc ) outDir = argv[++i];
		else
		{
			std::cerr << "Unknown verify argument: " << arg << "\n";
			return 2;
		}
	}
	if( manifestPath.empty() || baseDir.empty() || outDir.empty() )
	{
		PrintUsage();
		return 2;
	}

	gltfconv::VerifySummary sum;
	std::string err;
	bool ok = gltfconv::VerifyManifestAndDefs( manifestPath, baseDir, outDir, sum, err );
	if( !err.empty() )
	{
		std::cerr << "Verify error: " << err << "\n";
		return 1;
	}
	std::cout << "Verification Summary:\n"
		<< "  filesChecked=" << sum.filesChecked << " passed=" << sum.filesPassed << " failed=" << sum.filesFailed << "\n"
		<< "  clipsChecked=" << sum.clipsChecked << " failed=" << sum.clipsFailed << "\n"
		<< "  camerasChecked=" << sum.camerasChecked << " failed=" << sum.camerasFailed << "\n"
		<< "  defsChecked=" << sum.defsChecked << " defRefsMissing=" << sum.defRefsMissing << "\n"
		<< "  preloadsChecked=" << sum.preloadsChecked << " preloadErrors=" << sum.preloadErrors << "\n";
	for( size_t i = 0; i < std::min<size_t>( sum.errors.size(), 25 ); ++i )
	{
		std::cerr << "  [verify-err] " << sum.errors[i] << "\n";
	}
	return ( ok && sum.camerasFailed == 0 && sum.preloadErrors == 0 ) ? 0 : 1;
}

int CmdInspect( int argc, char** argv )
{
	if( argc < 3 )
	{
		PrintUsage();
		return 2;
	}
	std::string err;
	if( !gltfconv::InspectGltfFile( argv[2], err ) )
	{
		std::cerr << "Inspect failed: " << err << "\n";
		return 1;
	}
	return 0;
}

} // namespace

int main( int argc, char** argv )
{
	try
	{
		if( argc < 2 )
		{
			PrintUsage();
			return 0;
		}
		std::string cmd = argv[1];
		if( cmd == "--help" || cmd == "-h" || cmd == "help" )
		{
			PrintUsage();
			return 0;
		}
		if( cmd == "convert" ) return CmdConvert( argc, argv );
		if( cmd == "batch" ) return CmdBatch( argc, argv );
		if( cmd == "verify" ) return CmdVerify( argc, argv );
		if( cmd == "inspect" ) return CmdInspect( argc, argv );

		std::cerr << "Unknown command: " << cmd << "\n";
		PrintUsage();
		return 2;
	}
	catch( const std::exception& ex )
	{
		std::cerr << "Fatal error: " << ex.what() << "\n";
		return 1;
	}
	catch( ... )
	{
		std::cerr << "Fatal unknown error\n";
		return 1;
	}
}
