# one-off: fixes the draft in keeper_impl.txt and appends it to PipelineCache.cpp ( CRLF )
src = open("keeper_impl.txt", encoding="utf-8").read()
def rep(old, new):
    global src
    assert src.count(old) == 1, (src.count(old), old[:70])
    src = src.replace(old, new)

rep("	return r.Done() && ( uint32 )a_FormatCount > 0;\n", "	return r.Done();\n")
rep("	int										shaders[5];							// VS HS DS GS PS, or CS in [0]: index into the shaders, -1 none\n",
    "	int										shaders[5] = { -1, -1, -1, -1, -1 };	// VS HS DS GS PS, or CS in [0]: index into the shaders, -1 none\n")
rep("	int										layouts[nvrhi::c_MaxBindingLayouts];\n", "	int										layouts[nvrhi::c_MaxBindingLayouts] = {};\n")
rep("""	text[bytes.Num() * 2] = '\\0';
	file->Printf( "%s", text.Ptr() );
""", """	text[bytes.Num() * 2] = '\\0';
	file->Write( text.Ptr(), bytes.Num() * 2 );
""")
rep("static_assert( sizeof( nvrhi::RenderState ) == KEEPER_SIZEOF_RENDERSTATE &&", "static_assert( sizeof( nvrhi::RenderState ) == 144 &&")

# the list is read line by line and field by field in place
a = src.index("	char* text = NULL;\n	const int length = fileSystem->ReadFile( Keeper_ListName(), ( void** )&text );")
b = src.index("/*\n========================\nKeeper_WarmUpFramebuffer")
new_read = r'''	char* text = NULL;
	const int length = fileSystem->ReadFile( Keeper_ListName(), ( void** )&text );
	if( length <= 0 || text == NULL )
	{
		return;
	}

	idList<int> place[3];		// a line of a kind to its part here
	bool first = true;
	bool good = true;
	for( char* line = text; good && line != NULL && *line != '\0'; )
	{
		char* next = strchr( line, '\n' );
		if( next != NULL )
		{
			*next++ = '\0';
		}
		const int lineLength = ( int )strlen( line );
		if( lineLength > 0 && line[lineLength - 1] == '\r' )
		{
			line[lineLength - 1] = '\0';
		}
		if( first )
		{
			good = ( idStr::Cmp( line, KEEPER_LIST_VERSION ) == 0 );
			first = false;
		}
		else if( *line != '\0' )
		{
			good = Keeper_ReadLine( line, place );
		}
		line = next;
	}
	fileSystem->FreeFile( text );
}

'''
src = src[:a] + new_read + src[b:]

read_line = r'''/*
========================
Keeper_ReadLine

one line of the list, its fields parted by tabs; false where it is not as this build writes it
========================
*/
static bool Keeper_ReadLine( char* line, idList<int> place[3] )
{
	const int MAX_FIELDS = 10 + nvrhi::c_MaxBindingLayouts;
	const char* fields[MAX_FIELDS];
	int numFields = 0;
	for( char* field = line; field != NULL; )
	{
		if( numFields == MAX_FIELDS )
		{
			return false;
		}
		fields[numFields++] = field;
		field = strchr( field, '\t' );
		if( field != NULL )
		{
			*field++ = '\0';
		}
	}
	if( numFields < 2 || fields[0][0] == '\0' || fields[0][1] != '\0' )
	{
		return false;
	}
	const char tag = fields[0][0];
	if( tag == 's' || tag == 'i' || tag == 'l' )
	{
		const int kind = ( tag == 's' ) ? KEPT_SHADER : ( tag == 'i' ) ? KEPT_INPUT_LAYOUT : KEPT_BINDING_LAYOUT;
		idList<byte> key;
		if( numFields != ( ( kind == KEPT_SHADER ) ? 3 : 2 ) || !Keeper_ReadHex( fields[numFields - 1], key ) )
		{
			return false;
		}
		int index = Keeper_FindPart( kind, key );
		if( index < 0 )
		{
			index = Keeper_AddPart( kind, key, ( kind == KEPT_SHADER ) ? fields[1] : "of the list" );
		}
		if( kind == KEPT_SHADER && keeper.parts[kind][index].identity.IsEmpty() )
		{
			keeper.parts[kind][index].identity = fields[1];
		}
		place[kind].Append( index );
		return true;
	}
	if( tag != 'g' && tag != 'c' )
	{
		return false;
	}

	keptPipeline_t p;
	p.compute = ( tag == 'c' );
	const int head = p.compute ? 4 : 9;		// the fields before the layouts
	if( numFields < head )
	{
		return false;
	}
	int f = 1;
	p.runsUnused = atoi( fields[f++] );
	if( !p.compute )
	{
		const int inputLayout = atoi( fields[f++] );
		if( inputLayout < 0 || inputLayout > place[KEPT_INPUT_LAYOUT].Num() )
		{
			return false;
		}
		p.inputLayout = ( inputLayout > 0 ) ? place[KEPT_INPUT_LAYOUT][inputLayout - 1] : -1;
	}
	for( int s = 0; s < ( p.compute ? 1 : 5 ); s++ )
	{
		const int shader = atoi( fields[f++] );
		if( shader < 0 || shader > place[KEPT_SHADER].Num() )
		{
			return false;
		}
		p.shaders[s] = ( shader > 0 ) ? place[KEPT_SHADER][shader - 1] : -1;
	}
	p.numLayouts = atoi( fields[f++] );
	if( p.numLayouts < 0 || p.numLayouts > ( int )nvrhi::c_MaxBindingLayouts || numFields != head + p.numLayouts + ( p.compute ? 0 : 1 ) )
	{
		return false;
	}
	for( int l = 0; l < p.numLayouts; l++ )
	{
		const int layout = atoi( fields[f++] );
		if( layout < 1 || layout > place[KEPT_BINDING_LAYOUT].Num() )
		{
			return false;
		}
		p.layouts[l] = place[KEPT_BINDING_LAYOUT][layout - 1];
	}
	if( p.compute ? ( p.shaders[0] < 0 ) : !Keeper_ReadHex( fields[f], p.state ) )
	{
		return false;
	}
	const int index = Keeper_FindPipeline( p );
	if( index < 0 )
	{
		Keeper_AddPipeline( p );
	}
	else
	{
		keeper.pipelines[index].runsUnused = Min( keeper.pipelines[index].runsUnused, p.runsUnused );
	}
	return true;
}

'''
rep('''/*
========================
Keeper_ReadList
''', read_line + '''/*
========================
Keeper_ReadList
''')
open("keeper_impl.txt", "w", encoding="utf-8", newline="\n").write(src)

p = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\renderer\PipelineCache.cpp"
s = open(p, encoding="utf-8", newline="").read()
assert "idPipelineKeeper" not in s
old = '#include "sys/DeviceManager.h"\r\n'
assert s.count(old) == 1
s = s.replace(old, old + '#include <nvrhi/utils.h>\r\n')
s = s.rstrip("\r\n") + "\r\n" + src.replace("\n", "\r\n")
open(p, "w", encoding="utf-8", newline="").write(s)
print("appended", len(src.splitlines()), "lines")
