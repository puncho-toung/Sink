# one-off: the keeper's list holds every shader and layout asked for, not only those a kept pipeline names
nl = "\r\n"
p = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\renderer\PipelineCache.cpp"
s = open(p, encoding="latin-1", newline="").read()
def rep(old, new, count=1):
    global s
    old = old.replace("\n", nl); new = new.replace("\n", nl)
    assert s.count(old) == count, (s.count(old), old[:90])
    s = s.replace(old, new)

rep('''static const char* const KEEPER_LIST_VERSION = "pipelines2 1 nvrhi14";''', '''static const char* const KEEPER_LIST_VERSION = "pipelines2 2 nvrhi14";''')
rep('''	idStr									label;			// for the report
	bool									stale = false;	// a shader of the list whose file gives other bytes now
};''', '''	idStr									label;			// for the report
	int										runsUnused = 0;
	bool									asked = false;	// by the engine, in this run
	bool									stale = false;	// a part of the list that this run could not make: a shader whose file gives other bytes now
};''')

# asked: where a part is handed out or made
rep('''	if( index >= 0 && keeper.parts[KEPT_SHADER][index].object )
	{
		keeper.handedOut[KEPT_SHADER]++;
		return static_cast<nvrhi::IShader*>( keeper.parts[KEPT_SHADER][index].object.Get() );
	}''', '''	if( index >= 0 && keeper.parts[KEPT_SHADER][index].object )
	{
		// not when the warm-up loads it: asked means by the engine
		keeper.parts[KEPT_SHADER][index].asked = keeper.parts[KEPT_SHADER][index].asked || !pipelineKeeper.IsWarmingUp();
		keeper.handedOut[KEPT_SHADER]++;
		return static_cast<nvrhi::IShader*>( keeper.parts[KEPT_SHADER][index].object.Get() );
	}''')
rep('''	keptPart_t& part = keeper.parts[KEPT_SHADER][index];
	part.object = shader.Get();
	part.label = d.debugName.c_str();
	Keeper_AddPointer( shader.Get(), KEPT_SHADER, index );
	return shader;''', '''	keptPart_t& part = keeper.parts[KEPT_SHADER][index];
	part.object = shader.Get();
	part.label = d.debugName.c_str();
	part.asked = part.asked || !pipelineKeeper.IsWarmingUp();
	Keeper_AddPointer( shader.Get(), KEPT_SHADER, index );
	return shader;''')
rep('''	if( index >= 0 && keeper.parts[KEPT_INPUT_LAYOUT][index].object )
	{
		keeper.handedOut[KEPT_INPUT_LAYOUT]++;''', '''	if( index >= 0 && keeper.parts[KEPT_INPUT_LAYOUT][index].object )
	{
		keeper.parts[KEPT_INPUT_LAYOUT][index].asked = true;
		keeper.handedOut[KEPT_INPUT_LAYOUT]++;''')
rep('''	keeper.parts[KEPT_INPUT_LAYOUT][index].object = layout.Get();
	Keeper_AddPointer( layout.Get(), KEPT_INPUT_LAYOUT, index );
	return layout;''', '''	keeper.parts[KEPT_INPUT_LAYOUT][index].object = layout.Get();
	keeper.parts[KEPT_INPUT_LAYOUT][index].asked = true;
	Keeper_AddPointer( layout.Get(), KEPT_INPUT_LAYOUT, index );
	return layout;''')
rep('''	if( index >= 0 && keeper.parts[KEPT_BINDING_LAYOUT][index].object )
	{
		keeper.handedOut[KEPT_BINDING_LAYOUT]++;''', '''	if( index >= 0 && keeper.parts[KEPT_BINDING_LAYOUT][index].object )
	{
		keeper.parts[KEPT_BINDING_LAYOUT][index].asked = true;
		keeper.handedOut[KEPT_BINDING_LAYOUT]++;''')
rep('''	keeper.parts[KEPT_BINDING_LAYOUT][index].object = layout.Get();
	Keeper_AddPointer( layout.Get(), KEPT_BINDING_LAYOUT, index );
	return layout;
}

nvrhi::BindingLayoutHandle idPipelineKeeperDevice::createBindingLayout''', '''	keeper.parts[KEPT_BINDING_LAYOUT][index].object = layout.Get();
	keeper.parts[KEPT_BINDING_LAYOUT][index].asked = true;
	Keeper_AddPointer( layout.Get(), KEPT_BINDING_LAYOUT, index );
	return layout;
}

nvrhi::BindingLayoutHandle idPipelineKeeperDevice::createBindingLayout''')

# the list's format
rep('''One line each, the fields parted by tabs:
  s  identity  key          a shader: the render program manager's name for it, and its content's key
  i  key                    an input layout
  l  key                    a binding layout
  g  runs-unused  input-layout  vs hs ds gs ps  count  layout...  state
  c  runs-unused  cs  count  layout...
A pipeline names its parts by their place among the lines of their kind, from 1; 0 is none''', '''One line each, the fields parted by tabs:
  s  runs-unused  identity  key     a shader: the render program manager's name for it, and its content's key
  i  runs-unused  key               an input layout
  l  runs-unused  key               a binding layout
  g  runs-unused  input-layout  vs hs ds gs ps  count  layout...  state
  c  runs-unused  cs  count  layout...
A pipeline names its parts by their place among the lines of their kind, from 1; 0 is none. Every shader and layout the
engine asked for is written, also one no pipeline was made of yet: a pass makes its shaders and layouts when it is made
itself, which may be in play, and the list lets the next run make them at its load''')
rep('''	idList<int> written;
	int count[3] = { 0, 0, 0 };
	for( int i = 0; i < keeper.pipelines.Num(); i++ )''', '''	idList<int> written;
	int count[3] = { 0, 0, 0 };
	for( int kind = 0; kind < 3; kind++ )
	{
		for( int i = 0; i < keeper.parts[kind].Num(); i++ )
		{
			const keptPart_t& part = keeper.parts[kind][i];
			const int runsUnused = part.asked ? 0 : ( part.runsUnused + ( endOfRun ? 1 : 0 ) );
			if( runsUnused <= 10 && ( kind != KEPT_SHADER || !part.identity.IsEmpty() ) )
			{
				place[kind][i] = ++count[kind];
			}
		}
	}
	for( int i = 0; i < keeper.pipelines.Num(); i++ )''')
rep('''			const keptPart_t& part = keeper.parts[kind][order[i]];
			file->Printf( "%c\\t", tags[kind] );
			if( kind == KEPT_SHADER )''', '''			const keptPart_t& part = keeper.parts[kind][order[i]];
			file->Printf( "%c\\t%d\\t", tags[kind], part.asked ? 0 : ( part.runsUnused + ( endOfRun ? 1 : 0 ) ) );
			if( kind == KEPT_SHADER )''')

# reading
rep('''		idList<byte> key;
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
		return true;''', '''		idList<byte> key;
		if( numFields != ( ( kind == KEPT_SHADER ) ? 4 : 3 ) || !Keeper_ReadHex( fields[numFields - 1], key ) )
		{
			return false;
		}
		const int runsUnused = atoi( fields[1] );
		int index = Keeper_FindPart( kind, key );
		if( index < 0 )
		{
			index = Keeper_AddPart( kind, key, ( kind == KEPT_SHADER ) ? fields[2] : "of the list" );
			keeper.parts[kind][index].runsUnused = runsUnused;
		}
		if( kind == KEPT_SHADER && keeper.parts[kind][index].identity.IsEmpty() )
		{
			keeper.parts[kind][index].identity = fields[2];
		}
		place[kind].Append( index );
		return true;''')

# the warm-up: every part of the list, then the pipelines
a = s.index("	// the list's shaders first, outside the lock: the render program manager makes them through the device, which fills".replace("\n", nl))
b = s.index("	const uint64 start = Sys_Microseconds();\r\n	warmingUp = true;")
s = s[:a] + '''	// the list's shaders first, outside the lock: the render program manager makes them through the device, which fills
	// their places here. One whose file gives other bytes fills another place, and is asked for once only
	idStrList identities;
	{
		idScopedCriticalSection lock( keeper.mutex );
		for( int i = 0; i < keeper.parts[KEPT_SHADER].Num(); i++ )
		{
			keptPart_t& part = keeper.parts[KEPT_SHADER][i];
			if( !part.object && !part.stale && !part.identity.IsEmpty() )
			{
				part.stale = true;		// until the load below fills it
				identities.Append( part.identity );
			}
		}
	}
'''.replace("\n", nl) + s[b:]

rep('''		for( int i = 0; i < keeper.parts[KEPT_SHADER].Num(); i++ )
		{
			keptPart_t& part = keeper.parts[KEPT_SHADER][i];
			part.stale = part.stale && !part.object;
		}

		idList<keeperFramebuffer_t> framebuffers;''', '''		for( int i = 0; i < keeper.parts[KEPT_SHADER].Num(); i++ )
		{
			keptPart_t& part = keeper.parts[KEPT_SHADER][i];
			part.stale = part.stale && !part.object;
		}

		// the list's layouts, from their keys: a pass that is made in play asks for its layouts then
		for( int i = 0; i < keeper.parts[KEPT_INPUT_LAYOUT].Num(); i++ )
		{
			keptPart_t& part = keeper.parts[KEPT_INPUT_LAYOUT][i];
			if( part.object || part.stale )
			{
				continue;
			}
			idList<nvrhi::VertexAttributeDesc> attributes;
			keeperReader_t r( part.key );
			if( Keeper_ReadInputLayout( r, attributes ) )
			{
				const uint64 partStart = Sys_Microseconds();
				nvrhi::InputLayoutHandle layout = keeper.inner->createInputLayout( attributes.Ptr(), attributes.Num(), NULL );
				Keeper_Made( KEPT_INPUT_LAYOUT, partStart, part.label.c_str() );
				if( layout )
				{
					part.object = layout.Get();
					Keeper_AddPointer( layout.Get(), KEPT_INPUT_LAYOUT, i );
				}
			}
			part.stale = !part.object;		// not asked of the device again in this run
		}
		for( int i = 0; i < keeper.parts[KEPT_BINDING_LAYOUT].Num(); i++ )
		{
			keptPart_t& part = keeper.parts[KEPT_BINDING_LAYOUT][i];
			if( part.object || part.stale )
			{
				continue;
			}
			const uint64 partStart = Sys_Microseconds();
			nvrhi::BindingLayoutHandle layout = Keeper_MakeLayout( keeper.inner, part.key );
			Keeper_Made( KEPT_BINDING_LAYOUT, partStart, part.label.c_str() );
			if( layout )
			{
				part.object = layout.Get();
				Keeper_AddPointer( layout.Get(), KEPT_BINDING_LAYOUT, i );
			}
			part.stale = !part.object;
		}

		idList<keeperFramebuffer_t> framebuffers;''')

# the pipelines' loop no longer makes parts
a = s.index("				const int inputLayout = keeper.pipelines[i].inputLayout;\r\n				if( parts && inputLayout >= 0 && !keeper.parts[KEPT_INPUT_LAYOUT][inputLayout].object )")
b = s.index("				if( !parts )\r\n				{\r\n					passedOver++;\r\n					continue;\r\n				}")
s = s[:a] + '''				const int inputLayout = keeper.pipelines[i].inputLayout;
				parts = parts && ( inputLayout < 0 || keeper.parts[KEPT_INPUT_LAYOUT][inputLayout].object );
				for( int l = 0; parts && l < keeper.pipelines[i].numLayouts; l++ )
				{
					parts = parts && keeper.parts[KEPT_BINDING_LAYOUT][keeper.pipelines[i].layouts[l]].object;
				}
'''.replace("\n", nl) + s[b:]
open(p, "w", encoding="latin-1", newline="").write(s)
print("ok")
