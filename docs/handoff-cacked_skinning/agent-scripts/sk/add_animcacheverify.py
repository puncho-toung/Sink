"""add_animcacheverify.py: adds the selftest command animCacheVerify to my tree's d3xp/anim/Anim_Testmodel.cpp ( CRLF ),
before its closing #endif, and registers it in d3xp/gamesys/SysCmds.cpp."""
p = r"D:\NecroGame\claudespace\rbdoom-u7-sk\neo\d3xp\anim\Anim_Testmodel.cpp"
CODE = r'''
/*
=====================
Cmd_AnimCacheVerify_f

selftest: animCacheVerify <label> <damaged cache> <good cache> <source> [modelDef] [pack] - an anim's binary cache file
( .bMD5anim, a glTF anim's .g2.bMD5anim ) taken as idMD5Anim::LoadAnim takes it: LoadBinary, and when that refuses, the
anim built from its source on the same object ( the text, or the glTF through the model def's options and skeleton ).
The result and the references ( the good cache loaded, the source built ) are written with WriteBinary and compared
byte for byte; one line a case, as modelCacheVerify prints. A loaded anim is then used once: every frame decoded into a
frame of its own joint count, as BlendAnim decodes it into a model of that count. "pack": no source time stamp, nothing to
rebuild from
=====================
*/
static void AnimCacheVerifyBytes( idMD5Anim& anim, idFile_Memory& out )
{
	anim.WriteBinary( &out, 0 );
}

static int AnimCacheVerifyCompare( const idFile_Memory& a, const idFile_Memory& b )
{
	const int n = Min( a.Length(), b.Length() );
	const char* pa = a.GetDataPtr();
	const char* pb = b.GetDataPtr();
	for( int i = 0; i < n; i++ )
	{
		if( pa[i] != pb[i] )
		{
			return i;
		}
	}
	return ( a.Length() == b.Length() ) ? -1 : n;
}

static void AnimCacheVerifyUse( const idMD5Anim& anim )
{
	const int numJoints = anim.NumJoints();
	const int numFrames = anim.NumFrames();
	if( numJoints <= 0 || numFrames <= 0 )
	{
		return;
	}
	idTempArray<int> index( numJoints );
	for( int j = 0; j < numJoints; j++ )
	{
		index[j] = j;
	}
	idJointQuat* frame = ( idJointQuat* )Mem_Alloc16( numJoints * sizeof( idJointQuat ), TAG_ANIM );
	for( int f = 0; f < numFrames; f++ )
	{
		frameBlend_t blend;
		anim.ConvertTimeToFrame( ( numFrames > 1 ) ? ( int )( ( int64 )anim.Length() * f / ( numFrames - 1 ) ) : 0, 1, blend );
		anim.GetInterpolatedFrame( blend, frame, index.Ptr(), numJoints );
		anim.GetSingleFrame( f, frame, index.Ptr(), numJoints );
	}
	Mem_Free16( frame );
}

void Cmd_AnimCacheVerify_f( const idCmdArgs& args )
{
	if( args.Argc() < 5 )
	{
		gameLocal.Printf( "usage: animCacheVerify <label> <damaged cache> <good cache> <source> [modelDef] [pack]\n" );
		return;
	}
	const idStr label = args.Argv( 1 );
	const idStr damaged = args.Argv( 2 );
	const idStr good = args.Argv( 3 );
	const idStr source = args.Argv( 4 );
	bool pack = false;
	const idImportOptions* options = NULL;
	const idRenderModel* skeleton = NULL;
	for( int i = 5; i < args.Argc(); i++ )
	{
		if( idStr::Icmp( args.Argv( i ), "pack" ) == 0 )
		{
			pack = true;
			continue;
		}
		const idDeclModelDef* def = static_cast<const idDeclModelDef*>( declManager->FindType( DECL_MODELDEF, args.Argv( i ), false ) );
		if( def == NULL )
		{
			gameLocal.Printf( "animCacheVerify: %s: no model def '%s'\n", label.c_str(), args.Argv( i ) );
			return;
		}
		options = def->GetImportOptions();
		skeleton = def->ModelHandle();
	}

	// the source's time stamp, as LoadAnim takes it
	idStr gltfFileName = source;
	int gltfAnimId = -1;
	idStr gltfAnimName;
	gltfManager::ExtractIdentifier( gltfFileName, gltfAnimId, gltfAnimName );
	idStr ext;
	gltfFileName.ExtractFileExtension( ext );
	const bool isGLTF = ( ext.Icmp( "glb" ) == 0 || ext.Icmp( "gltf" ) == 0 );
	ID_TIME_T sourceTimeStamp = isGLTF ? idRenderModelGLTF::GetSourceTimestamp( gltfFileName.c_str() ) : fileSystem->GetTimestamp( source.c_str() );
	if( pack )
	{
		sourceTimeStamp = FILE_NOT_FOUND_TIMESTAMP;
	}

	idFile_Memory loadedRef( "animCacheVerify_loaded" );
	idFile_Memory builtRef( "animCacheVerify_built" );
	{
		idMD5Anim ref;
		idFileLocal goodFile( fileSystem->OpenFileReadMemory( good.c_str() ) );
		if( goodFile == NULL || !ref.LoadBinary( goodFile, sourceTimeStamp ) )
		{
			gameLocal.Printf( "animCacheVerify: %s: the good cache '%s' does not load\n", label.c_str(), good.c_str() );
			return;
		}
		AnimCacheVerifyBytes( ref, loadedRef );
	}
	// a rebuild from the text must not read a cache file: LoadAnim then parses the source
	const bool binaryLoad = cvarSystem->GetCVarBool( "binaryLoadAnim" );
	if( !pack )
	{
		idMD5Anim ref;
		cvarSystem->SetCVarBool( "binaryLoadAnim", false );
		ref.LoadAnim( source.c_str(), options, skeleton );
		cvarSystem->SetCVarBool( "binaryLoadAnim", binaryLoad );
		AnimCacheVerifyBytes( ref, builtRef );
	}

	idMD5Anim anim;
	idFileLocal file( fileSystem->OpenFileReadMemory( damaged.c_str() ) );
	const bool loaded = ( file != NULL ) && anim.LoadBinary( file, sourceTimeStamp );
	idFile_Memory got( "animCacheVerify_got" );
	if( loaded )
	{
		AnimCacheVerifyBytes( anim, got );
		const int at = AnimCacheVerifyCompare( got, loadedRef );
		if( at < 0 )
		{
			gameLocal.Printf( "animCacheVerify: %s: loaded, equal\n", label.c_str() );
		}
		else
		{
			gameLocal.Printf( "animCacheVerify: %s: loaded, DIFFERS at byte %d of %d\n", label.c_str(), at, got.Length() );
		}
		AnimCacheVerifyUse( anim );
		gameLocal.Printf( "animCacheVerify: %s: used\n", label.c_str() );
	}
	else if( pack )
	{
		gameLocal.Printf( "animCacheVerify: %s: refused\n", label.c_str() );
	}
	else
	{
		cvarSystem->SetCVarBool( "binaryLoadAnim", false );
		anim.LoadAnim( source.c_str(), options, skeleton );
		cvarSystem->SetCVarBool( "binaryLoadAnim", binaryLoad );
		AnimCacheVerifyBytes( anim, got );
		const int at = AnimCacheVerifyCompare( got, builtRef );
		if( at < 0 )
		{
			gameLocal.Printf( "animCacheVerify: %s: refused, rebuilt equal\n", label.c_str() );
		}
		else
		{
			gameLocal.Printf( "animCacheVerify: %s: refused, rebuilt DIFFERS at byte %d of %d\n", label.c_str(), at, got.Length() );
		}
	}
}

'''
s = open(p, "rb").read().decode("utf-8")
assert "Cmd_AnimCacheVerify_f" not in s
marker = "#endif // !ID_RETAIL"
i = s.rindex(marker)
s = s[:i] + CODE.replace("\r\n", "\n").replace("\n", "\r\n").lstrip("\r\n") + s[i:]
# the glTF header, as Anim.cpp includes it
inc = '#include "../Game_local.h"\r\n'
assert inc in s
if '#include "../../renderer/Model_gltf.h"' not in s:
    s = s.replace(inc, inc + '#include "../../renderer/Model_gltf.h"\r\n', 1)
open(p, "wb").write(s.encode("utf-8"))

q = r"D:\NecroGame\claudespace\rbdoom-u7-sk\neo\d3xp\gamesys\SysCmds.cpp"
t = open(q, "rb").read().decode("utf-8")
old = '\tvoid Cmd_TestGib_f( const idCmdArgs & args );\r\n'
assert old in t
t = t.replace(old, old + '\tvoid Cmd_AnimCacheVerify_f( const idCmdArgs & args );\r\n', 1)
old2 = 'gibs a gibbable body with that damage def, as the script event gib does" );\r\n'
assert old2 in t
t = t.replace(old2, old2 + '\tcmdSystem->AddCommand( "animCacheVerify",		Cmd_AnimCacheVerify_f,				CMD_FL_GAME | CMD_FL_CHEAT,	"animCacheVerify <label> <damaged cache> <good cache> <source> [modelDef] [pack]: an anim cache file loaded as LoadAnim loads it, against its good cache and its source" );\r\n', 1)
open(q, "wb").write(t.encode("utf-8"))
print("ok")
