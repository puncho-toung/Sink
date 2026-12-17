"""fix_cachecallers.py: the callers of the binary model and anim caches in my tree go through the cache trailer
( framework/File.h ): every cache the engine writes gets one, every cache it reads is checked first. Also gives
CacheFile_Payload a 'damaged' out flag, so a damaged file is a warning and a file without a trailer a plain line."""
TREE = r"D:\NecroGame\claudespace\rbdoom-u7-sk\neo"


def crlf(t):
    return t.replace("\r\n", "\n").replace("\n", "\r\n")


def edit(rel, pairs):
    p = TREE + "\\" + rel
    s = open(p, "rb").read().decode("utf-8")
    for old, new, count in pairs:
        old, new = crlf(old), crlf(new)
        n = s.count(old)
        assert n == count, (rel, n, old[:80])
        s = s.replace(old, new)
    open(p, "wb").write(s.encode("utf-8"))
    print(rel, "ok")


# CacheFile_Payload( ..., bool* damaged )
edit("framework\\File.h", [(
    "idFile*\t\tCacheFile_Payload( idFile* file, bool sourceExists, idStr& refusal );\n",
    "idFile*\t\tCacheFile_Payload( idFile* file, bool sourceExists, idStr& refusal, bool* damaged = NULL );\n", 1)])
edit("framework\\File.cpp", [
    ("idFile* CacheFile_Payload( idFile* file, bool sourceExists, idStr& refusal )\n{\n\trefusal.Clear();\n",
     "idFile* CacheFile_Payload( idFile* file, bool sourceExists, idStr& refusal, bool* damaged )\n{\n\trefusal.Clear();\n\tif( damaged != NULL )\n\t{\n\t\t*damaged = false;\n\t}\n", 1),
    ("\t\t\tif( words[2] != ( unsigned int )payload || words[1] != CRC32_BlockChecksum( buffer, payload ) )\n\t\t\t{\n\t\t\t\tMem_Free( buffer );\n",
     "\t\t\tif( words[2] != ( unsigned int )payload || words[1] != CRC32_BlockChecksum( buffer, payload ) )\n\t\t\t{\n\t\t\t\tMem_Free( buffer );\n\t\t\t\tif( damaged != NULL )\n\t\t\t\t{\n\t\t\t\t\t*damaged = true;\n\t\t\t\t}\n", 1),
])

READ_OLD = "const bool loadedBin = model->LoadBinaryModel( file, sourceTimeStamp, declSourceTimeStamp );"
READ_NEW = """// the engine's own caches carry a trailer ( File.h ): a damaged one, or one without it beside its source, is built again
{TAB}idStr cacheRefusal;
{TAB}bool cacheDamaged = false;
{TAB}idFileLocal cacheFile( CacheFile_Payload( file, sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP, cacheRefusal, &cacheDamaged ) );
{TAB}if( cacheDamaged )
{TAB}{
{TAB}	common->Warning( "%s: %s; built again from its source", generatedFileName.c_str(), cacheRefusal.c_str() );
{TAB}}
{TAB}else if( !cacheRefusal.IsEmpty() )
{TAB}{
{TAB}	common->Printf( "%s: %s; built again from its source\\n", generatedFileName.c_str(), cacheRefusal.c_str() );
{TAB}}
{TAB}const bool loadedBin = ( cacheFile != NULL ) && model->LoadBinaryModel( cacheFile, sourceTimeStamp, declSourceTimeStamp );"""
edit("renderer\\ModelManager.cpp", [
    ("\t\t\t\t" + READ_OLD + "\n", "\t\t\t\t" + READ_NEW.replace("{TAB}", "\t\t\t\t") + "\n", 1),
    ("\t\t\t" + READ_OLD + "\n", "\t\t\t" + READ_NEW.replace("{TAB}", "\t\t\t") + "\n", 1),
    ("""					idFileLocal outputFile( fileSystem->OpenFileWrite( generatedFileName, "fs_basepath" ) );
					idLib::Printf( "Writing %s\\n", generatedFileName.c_str() );
					model->WriteBinaryModel( outputFile, &sourceTimeStamp );
""", """					// written whole, with its trailer: a build stopped half-way leaves a file the next one refuses
					idFile_Memory cacheOut( generatedFileName.c_str() );
					idLib::Printf( "Writing %s\\n", generatedFileName.c_str() );
					model->WriteBinaryModel( &cacheOut, &sourceTimeStamp );
					CacheFile_Write( generatedFileName.c_str(), cacheOut.GetDataPtr(), cacheOut.Length() );
""", 1),
])

ANIM_READ = """{TAB}if( fileptr != nullptr )
{TAB}{
{TAB}	// the engine's own caches carry a trailer ( File.h ): a damaged one, or one without it beside its source, is built again
{TAB}	idStr cacheRefusal;
{TAB}	bool cacheDamaged = false;
{TAB}	idFile* payload = CacheFile_Payload( fileptr, sourceTimeStamp != FILE_NOT_FOUND_TIMESTAMP, cacheRefusal, &cacheDamaged );
{TAB}	delete fileptr;
{TAB}	fileptr = payload;
{TAB}	if( cacheDamaged )
{TAB}	{
{TAB}		common->Warning( "%s: %s; built again from its source", generatedFileName.c_str(), cacheRefusal.c_str() );
{TAB}	}
{TAB}	else if( !cacheRefusal.IsEmpty() )
{TAB}	{
{TAB}		common->Printf( "%s: %s; built again from its source\\n", generatedFileName.c_str(), cacheRefusal.c_str() );
{TAB}	}
{TAB}}
"""
edit("d3xp\\anim\\Anim.cpp", [
    ("""			fileptr = fileSystem->OpenFileReadMemory( generatedFileName );
			openedFromCache = ( fileptr != nullptr );
""", """			fileptr = fileSystem->OpenFileReadMemory( generatedFileName );
""" + ANIM_READ.replace("{TAB}", "\t\t\t") + """			openedFromCache = ( fileptr != nullptr );
""", 1),
    ("""		fileptr = fileSystem->OpenFileReadMemory( generatedFileName );
	}
""", """		fileptr = fileSystem->OpenFileReadMemory( generatedFileName );
""" + ANIM_READ.replace("{TAB}", "\t\t") + """	}
""", 1),
    ("""fileSystem->WriteFile( generatedFileName, memFile->GetDataPtr(), memFile->GetAllocated(), "fs_basepath" );""",
     """CacheFile_Write( generatedFileName, memFile->GetDataPtr(), memFile->Length(), "fs_basepath" );""", 2),
    ("""		idFileLocal outputFile( fileSystem->OpenFileWrite( generatedFileName, "fs_basepath" ) );
		WriteBinary( outputFile, sourceTimeStamp );
""", """		// written whole, with its trailer: a build stopped half-way leaves a file the next one refuses
		idFile_Memory cacheOut( generatedFileName.c_str() );
		WriteBinary( &cacheOut, sourceTimeStamp );
		CacheFile_Write( generatedFileName.c_str(), cacheOut.GetDataPtr(), cacheOut.Length() );
""", 1),
])
