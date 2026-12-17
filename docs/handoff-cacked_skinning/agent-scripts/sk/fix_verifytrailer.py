"""fix_verifytrailer.py: modelCacheVerify and animCacheVerify take their files through CacheFile_Payload, as the engine now
does, and say which check refused a file ( the trailer or the reader )."""
TREE = r"D:\NecroGame\claudespace\rbdoom-u7-sk\neo"


def crlf(t):
    return t.replace("\r\n", "\n").replace("\n", "\r\n")


def edit(rel, pairs):
    p = TREE + "\\" + rel
    s = open(p, "rb").read().decode("utf-8")
    for old, new, count in pairs:
        old, new = crlf(old), crlf(new)
        n = s.count(old)
        assert n == count, (rel, n, old[:90])
        s = s.replace(old, new)
    open(p, "wb").write(s.encode("utf-8"))
    print(rel, "ok")


edit("renderer\\ModelManager.cpp", [
    ("""		idFileLocal goodFile( fileSystem->OpenFileReadMemory( good.c_str() ) );
		const bool goodLoads = ( goodFile != NULL ) && ref->LoadBinaryModel( goodFile, sourceTimeStamp, declSourceTimeStamp );""",
     """		idFileLocal goodFile( fileSystem->OpenFileReadMemory( good.c_str() ) );
		idStr goodRefusal;
		idFileLocal goodPayload( CacheFile_Payload( goodFile, !pack, goodRefusal ) );
		const bool goodLoads = ( goodPayload != NULL ) && ref->LoadBinaryModel( goodPayload, sourceTimeStamp, declSourceTimeStamp );""", 1),
    ("""	idFileLocal file( fileSystem->OpenFileReadMemory( damaged.c_str() ) );
	const bool loaded = ( file != NULL ) && model->LoadBinaryModel( file, sourceTimeStamp, declSourceTimeStamp );""",
     """	// as the model manager reads a cache: the trailer first ( a refusal there never reaches the reader ), then the reader
	idFileLocal file( fileSystem->OpenFileReadMemory( damaged.c_str() ) );
	idStr trailerRefusal;
	idFileLocal payload( CacheFile_Payload( file, !pack, trailerRefusal ) );
	const char* refusedBy = ( payload == NULL ) ? "the trailer" : "the reader";
	const bool loaded = ( payload != NULL ) && model->LoadBinaryModel( payload, sourceTimeStamp, declSourceTimeStamp );""", 1),
    ("""		common->Printf( "modelCacheVerify: %s: refused\\n", label.c_str() );""",
     """		common->Printf( "modelCacheVerify: %s: refused by %s\\n", label.c_str(), refusedBy );""", 1),
    ("""			common->Printf( "modelCacheVerify: %s: refused, rebuilt equal\\n", label.c_str() );""",
     """			common->Printf( "modelCacheVerify: %s: refused by %s, rebuilt equal\\n", label.c_str(), refusedBy );""", 1),
    ("""			common->Printf( "modelCacheVerify: %s: refused, rebuilt DIFFERS at byte %d of %d\\n", label.c_str(), at, got.Length() );""",
     """			common->Printf( "modelCacheVerify: %s: refused by %s, rebuilt DIFFERS at byte %d of %d\\n", label.c_str(), refusedBy, at, got.Length() );""", 1),
])

edit("d3xp\\anim\\Anim_Testmodel.cpp", [
    ("""		idFileLocal goodFile( fileSystem->OpenFileReadMemory( good.c_str() ) );
		if( goodFile == NULL || !ref.LoadBinary( goodFile, sourceTimeStamp ) )""",
     """		idFileLocal goodFile( fileSystem->OpenFileReadMemory( good.c_str() ) );
		idStr goodRefusal;
		idFileLocal goodPayload( CacheFile_Payload( goodFile, !pack, goodRefusal ) );
		if( goodPayload == NULL || !ref.LoadBinary( goodPayload, sourceTimeStamp ) )""", 1),
    ("""	idFileLocal file( fileSystem->OpenFileReadMemory( damaged.c_str() ) );
	const bool loaded = ( file != NULL ) && anim.LoadBinary( file, sourceTimeStamp );""",
     """	// as LoadAnim reads a cache: the trailer first ( a refusal there never reaches the reader ), then the reader
	idFileLocal file( fileSystem->OpenFileReadMemory( damaged.c_str() ) );
	idStr trailerRefusal;
	idFileLocal payload( CacheFile_Payload( file, !pack, trailerRefusal ) );
	const char* refusedBy = ( payload == NULL ) ? "the trailer" : "the reader";
	const bool loaded = ( payload != NULL ) && anim.LoadBinary( payload, sourceTimeStamp );""", 1),
    ("""		gameLocal.Printf( "animCacheVerify: %s: refused\\n", label.c_str() );""",
     """		gameLocal.Printf( "animCacheVerify: %s: refused by %s\\n", label.c_str(), refusedBy );""", 1),
    ("""			gameLocal.Printf( "animCacheVerify: %s: refused, rebuilt equal\\n", label.c_str() );""",
     """			gameLocal.Printf( "animCacheVerify: %s: refused by %s, rebuilt equal\\n", label.c_str(), refusedBy );""", 1),
    ("""			gameLocal.Printf( "animCacheVerify: %s: refused, rebuilt DIFFERS at byte %d of %d\\n", label.c_str(), at, got.Length() );""",
     """			gameLocal.Printf( "animCacheVerify: %s: refused by %s, rebuilt DIFFERS at byte %d of %d\\n", label.c_str(), refusedBy, at, got.Length() );""", 1),
])
