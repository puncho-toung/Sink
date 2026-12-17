"""add_modelcacheverify.py: appends the selftest command modelCacheVerify to my tree's renderer/ModelManager.cpp ( CRLF )."""
p = r"D:\NecroGame\claudespace\rbdoom-u7-sk\neo\renderer\ModelManager.cpp"
CODE = r'''

#if !defined( ID_RETAIL ) && !defined( DMAP )
/*
===============================================================================

	selftest: modelCacheVerify <label> <damaged cache> <good cache> <source> [import options] [pack]

	A binary model cache file ( .bmd5mesh, .bglb, a static model's ) taken as the model manager takes a model's first
	reference: a new model of the source's kind, LoadBinaryModel, and when that refuses, InitFromFile from the source on
	the same model. The result and the two references ( the good cache loaded, the source built ) are written with
	WriteBinaryModel and compared byte for byte. One line a case:
		"refused, rebuilt equal"	the file was refused and the model built from its source is the right one
		"refused, rebuilt DIFFERS"	refused, but the refused load left state that changed the rebuilt model
		"loaded, equal"				the damage changed nothing the model keeps
		"loaded, DIFFERS"			a silently wrong model
	"pack" loads as a pack's file without a source is loaded ( no source time stamp, nothing to rebuild from: a refusal
	gives the default model ). A loaded model is then used once: a snapshot in its default pose, skinned on the CPU.

===============================================================================
*/
static idRenderModel* ModelCacheVerifyNew( const idStr& source )
{
	idStr ext;
	source.ExtractFileExtension( ext );
	if( ext.Icmp( "glb" ) == 0 || ext.Icmp( "gltf" ) == 0 )
	{
		idRenderModelGLTF* gltf = new( TAG_MODEL ) idRenderModelGLTF;
		gltf->SetRequestedNameAndSource( source.c_str(), source.c_str() );
		return gltf;
	}
	if( ext.Icmp( MD5_MESH_EXT ) == 0 )
	{
		return new( TAG_MODEL ) idRenderModelMD5;
	}
	return new( TAG_MODEL ) idRenderModelStatic;
}

// the model as WriteBinaryModel writes it, with one time stamp for all
static void ModelCacheVerifyBytes( const idRenderModel* model, idFile_Memory& out )
{
	ID_TIME_T fixedTimeStamp = 0;
	model->WriteBinaryModel( &out, &fixedTimeStamp );
}

// -1 where equal, else the first byte that differs
static int ModelCacheVerifyCompare( const idFile_Memory& a, const idFile_Memory& b )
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

// a snapshot of the model in its default pose, skinned on the CPU, as the front end makes one to draw it
static void ModelCacheVerifyUse( idRenderModel* model )
{
	const int numJoints = model->NumJoints();
	if( numJoints <= 0 || model->GetJoints() == NULL || model->GetDefaultPose() == NULL )
	{
		return;
	}
	const idMD5Joint* joints = model->GetJoints();
	const idJointQuat* pose = model->GetDefaultPose();
	renderEntity_t ent;
	memset( &ent, 0, sizeof( ent ) );
	ent.hModel = model;
	ent.numJoints = numJoints;
	ent.joints = ( idJointMat* )Mem_Alloc16( SIMD_ROUND_JOINTS( numJoints ) * sizeof( ent.joints[0] ), TAG_JOINTMAT );
	for( int j = 0; j < numJoints; j++ )
	{
		ent.joints[j].SetRotation( pose[j].q.ToMat3() );
		ent.joints[j].SetTranslation( pose[j].t );
		if( joints[j].parent != NULL )
		{
			ent.joints[j] *= ent.joints[ joints[j].parent - joints ];
		}
	}
	SIMD_INIT_LAST_JOINT( ent.joints, numJoints );
	const bool gpuSkinning = r_useGPUSkinning.GetBool();
	r_useGPUSkinning.SetBool( false );
	idRenderModel* snapshot = model->InstantiateDynamicModel( &ent, NULL, NULL );
	r_useGPUSkinning.SetBool( gpuSkinning );
	delete snapshot;
	Mem_Free16( ent.joints );
}

CONSOLE_COMMAND( modelCacheVerify, "selftest: modelCacheVerify <label> <damaged cache> <good cache> <source> [import options] [pack]: a model cache file loaded as at a model's first reference, against its good cache and its source", NULL )
{
	if( args.Argc() < 5 )
	{
		common->Printf( "usage: modelCacheVerify <label> <damaged cache> <good cache> <source> [import options] [pack]\n" );
		return;
	}
	const idStr label = args.Argv( 1 );
	const idStr damaged = args.Argv( 2 );
	const idStr good = args.Argv( 3 );
	const idStr source = args.Argv( 4 );
	bool pack = false;
	idStr optionLine;
	for( int i = 5; i < args.Argc(); i++ )
	{
		if( idStr::Icmp( args.Argv( i ), "pack" ) == 0 )
		{
			pack = true;
		}
		else
		{
			optionLine = args.Argv( i );
		}
	}
	idImportOptions importOptions;
	const idImportOptions* options = NULL;
	if( optionLine.Length() > 0 )
	{
		importOptions.Init( optionLine.c_str(), source.c_str() );
		options = &importOptions;
	}
	idStr ext;
	source.ExtractFileExtension( ext );
	const bool isGLTF = ( ext.Icmp( "glb" ) == 0 || ext.Icmp( "gltf" ) == 0 );
	ID_TIME_T sourceTimeStamp = isGLTF ? idRenderModelGLTF::GetSourceTimestamp( source.c_str() ) : fileSystem->GetTimestamp( source.c_str() );
	if( pack )
	{
		sourceTimeStamp = FILE_NOT_FOUND_TIMESTAMP;
	}
	const ID_TIME_T declSourceTimeStamp = ( options != NULL ) ? options->declSourceTimeStamp : 0;

	// the references: the good cache loaded, the source built
	idFile_Memory loadedRef( "modelCacheVerify_loaded" );
	idFile_Memory builtRef( "modelCacheVerify_built" );
	{
		idRenderModel* ref = ModelCacheVerifyNew( source );
		idFileLocal goodFile( fileSystem->OpenFileReadMemory( good.c_str() ) );
		const bool goodLoads = ( goodFile != NULL ) && ref->LoadBinaryModel( goodFile, sourceTimeStamp, declSourceTimeStamp );
		if( goodLoads )
		{
			ModelCacheVerifyBytes( ref, loadedRef );
		}
		delete ref;
		if( !goodLoads )
		{
			common->Printf( "modelCacheVerify: %s: the good cache '%s' does not load\n", label.c_str(), good.c_str() );
			return;
		}
	}
	if( !pack )
	{
		idRenderModel* ref = ModelCacheVerifyNew( source );
		ref->InitFromFile( source.c_str(), options );
		ModelCacheVerifyBytes( ref, builtRef );
		delete ref;
	}

	idRenderModel* model = ModelCacheVerifyNew( source );
	idFileLocal file( fileSystem->OpenFileReadMemory( damaged.c_str() ) );
	const bool loaded = ( file != NULL ) && model->LoadBinaryModel( file, sourceTimeStamp, declSourceTimeStamp );
	idFile_Memory got( "modelCacheVerify_got" );
	if( loaded )
	{
		ModelCacheVerifyBytes( model, got );
		const int at = ModelCacheVerifyCompare( got, loadedRef );
		if( at < 0 )
		{
			common->Printf( "modelCacheVerify: %s: loaded, equal\n", label.c_str() );
		}
		else
		{
			common->Printf( "modelCacheVerify: %s: loaded, DIFFERS at byte %d of %d\n", label.c_str(), at, got.Length() );
		}
		ModelCacheVerifyUse( model );
		common->Printf( "modelCacheVerify: %s: used\n", label.c_str() );
	}
	else if( pack )
	{
		common->Printf( "modelCacheVerify: %s: refused\n", label.c_str() );
	}
	else
	{
		model->InitFromFile( source.c_str(), options );
		ModelCacheVerifyBytes( model, got );
		const int at = ModelCacheVerifyCompare( got, builtRef );
		if( at < 0 )
		{
			common->Printf( "modelCacheVerify: %s: refused, rebuilt equal\n", label.c_str() );
		}
		else
		{
			common->Printf( "modelCacheVerify: %s: refused, rebuilt DIFFERS at byte %d of %d\n", label.c_str(), at, got.Length() );
		}
	}
	delete model;
}
#endif // !ID_RETAIL && !DMAP
'''
s = open(p, "rb").read().decode("utf-8")
assert "modelCacheVerify" not in s
s = s.rstrip("\r\n") + "\r\n" + CODE.replace("\r\n", "\n").replace("\n", "\r\n")
open(p, "wb").write(s.encode("utf-8"))
print("appended", CODE.count("\n"), "lines")
