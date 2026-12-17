import io
R = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\renderer"
def rd(p): return io.open(p, "r", encoding="latin-1", newline="").read()
def wr(p, s): io.open(p, "w", encoding="latin-1", newline="").write(s)
def sub(s, a, b, n=1):
    a = a.replace("\n", "\r\n"); b = b.replace("\n", "\r\n")
    assert s.count(a) == n, (s.count(a), a[:80])
    return s.replace(a, b)
p = R + r"\RenderBackend.h"; s = rd(p)
s = sub(s, """		bindingCache.GetStats( numSets, numBuckets, made, dropped );
	}
""", """		bindingCache.GetStats( numSets, numBuckets, made, dropped );
	}
	void				PrintBindingSetCost()
	{
		bindingCache.PrintCost( "back end" );
	}
""")
wr(p, s)
p = R + r"\RenderSystem_init.cpp"; s = rd(p)
i = s.find("void R_InitCommands()")
assert i > 0
j = s.rfind("/*", 0, i)
assert 0 < i - j < 400, i - j
print(repr(s[j:i]))
add = """/*
=================
R_ListBindingSets_f

What the back end's binding sets cost to make, and the most made in one frame since the last call ( BindingCache::PrintCost )
=================
*/
static void R_ListBindingSets_f( const idCmdArgs& args )
{
	backEnd.PrintBindingSetCost();
}

""".replace("\n", "\r\n")
s = s[:j] + add + s[j:]
s = sub(s, """	cmdSystem->AddCommand( "skinCensus", R_SkinCensus_f, CMD_FL_RENDERER, "prints skinning and animation telemetry census: skinCensus [reset|N]" );
""", """	cmdSystem->AddCommand( "skinCensus", R_SkinCensus_f, CMD_FL_RENDERER, "prints skinning and animation telemetry census: skinCensus [reset|N]" );
	cmdSystem->AddCommand( "listBindingSets", R_ListBindingSets_f, CMD_FL_RENDERER, "prints how many binding sets the back end holds, what they cost to make, and the most made in one frame since the last call" );
""")
wr(p, s)
print("ok")
