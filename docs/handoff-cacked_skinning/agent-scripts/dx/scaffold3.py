"""scaffold3.py apply|revert : temporary code for one question: does the climb of Vulkan's host memory over level loads
( about 40 MB in steps of 2 to 6 MiB, then flat ) come from upload buffers and command buffers that are in flight together?
  r_scaffoldImageWait 1   the image manager's upload list waits for the GPU after each execution, so one upload buffer
                          and one command buffer go round
apply keeps the file as it was in scaffold3-backup/; revert puts it back byte for byte. Nothing of this is delivered."""
import os, shutil, sys
N = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo"
HERE = os.path.dirname(os.path.abspath(__file__))
BK = os.path.join(HERE, "scaffold3-backup")
FILES = [r"renderer\ImageManager.cpp"]
def edit(rel, pairs):
    p = os.path.join(N, rel)
    raw = open(p, "rb").read()
    nl = "\r\n" if b"\r\n" in raw else "\n"
    s = raw.decode("latin-1")
    for old, new in pairs:
        old = old.replace("\n", nl); new = new.replace("\n", nl)
        assert s.count(old) == 1, (rel, s.count(old), old[:80])
        s = s.replace(old, new)
    open(p, "wb").write(s.encode("latin-1"))
if sys.argv[1] == "revert":
    for rel in FILES:
        shutil.copy2(os.path.join(BK, rel.replace("\\", "_")), os.path.join(N, rel))
        os.utime(os.path.join(N, rel), None)
        assert b"SCAFFOLD" not in open(os.path.join(N, rel), "rb").read(), rel
    shutil.rmtree(BK)
    print("reverted", len(FILES), "files")
    sys.exit(0)
assert sys.argv[1] == "apply" and not os.path.exists(BK)
os.makedirs(BK)
for rel in FILES:
    shutil.copy2(os.path.join(N, rel), os.path.join(BK, rel.replace("\\", "_")))
edit(FILES[0], [
('''	nvrhi::IDevice* device = deviceManager->GetDevice();
	commandList->close();
	device->executeCommandList( commandList );
	device->runGarbageCollection();
	commandList->open();
	uploadBytes = 0;
	uploadExecutions++;
''', '''	nvrhi::IDevice* device = deviceManager->GetDevice();
	commandList->close();
	device->executeCommandList( commandList );
	static idCVar r_scaffoldImageWait( "r_scaffoldImageWait", "0", CVAR_RENDERER | CVAR_BOOL, "SCAFFOLD" );
	if( r_scaffoldImageWait.GetBool() ) { device->waitForIdle(); }	// SCAFFOLD
	device->runGarbageCollection();
	commandList->open();
	uploadBytes = 0;
	uploadExecutions++;
'''),
('''	commandList->close();
	deviceManager->GetDevice()->executeCommandList( commandList );
	// the list goes, and its upload buffers with it once the GPU has done the copies out of them
	commandList.Reset();
''', '''	commandList->close();
	deviceManager->GetDevice()->executeCommandList( commandList );
	if( cvarSystem->GetCVarBool( "r_scaffoldImageWait" ) ) { deviceManager->GetDevice()->waitForIdle(); deviceManager->GetDevice()->runGarbageCollection(); }	// SCAFFOLD
	// the list goes, and its upload buffers with it once the GPU has done the copies out of them
	commandList.Reset();
'''),
])
print("applied")
