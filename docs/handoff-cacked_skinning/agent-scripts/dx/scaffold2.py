"""scaffold2.py apply|revert : temporary measuring code for the frame command list's upload chunks (item 4, second half).
apply keeps the three files as they were in scaffold2-backup/ and edits them; revert puts them back byte for byte.
Nothing of this is delivered.
  r_scaffoldFrameChunkKB N   the upload chunk of the frame's command list on D3D12, in KiB ( 64 = as it was, 1024 = the fix )
  dxMemInfo also prints NVRHI's upload chunks on D3D12: alive, their bytes, made in all ( every command list's )."""
import os, shutil, sys
N = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo"
HERE = os.path.dirname(os.path.abspath(__file__))
BK = os.path.join(HERE, "scaffold2-backup")
FILES = [r"extern\nvrhi\src\d3d12\d3d12-upload.cpp", r"sys\DeviceManager_DX12.cpp", r"renderer\NVRHI\RenderBackend_NVRHI.cpp"]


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
        b = os.path.join(BK, rel.replace("\\", "_"))
        shutil.copy2(b, os.path.join(N, rel))
        os.utime(os.path.join(N, rel), None)        # newer than the scaffold's objects: the next build compiles it again
    for rel in FILES:
        assert b"SCAFFOLD" not in open(os.path.join(N, rel), "rb").read(), rel
    shutil.rmtree(BK)
    print("reverted", len(FILES), "files")
    sys.exit(0)

assert sys.argv[1] == "apply"
assert not os.path.exists(BK), "already applied"
os.makedirs(BK)
for rel in FILES:
    shutil.copy2(os.path.join(N, rel), os.path.join(BK, rel.replace("\\", "_")))

edit(FILES[0], [
('''    BufferChunk::~BufferChunk()
    {
''', '''    // SCAFFOLD
    std::atomic<long long> g_scaffoldChunksAlive{0}, g_scaffoldChunkBytesAlive{0}, g_scaffoldChunksMade{0};

    BufferChunk::~BufferChunk()
    {
        if (buffer) { g_scaffoldChunksAlive--; g_scaffoldChunkBytesAlive -= (long long)bufferSize; }	// SCAFFOLD
'''),
('''        chunk->bufferSize = size;
        chunk->gpuVA = chunk->buffer->GetGPUVirtualAddress();
''', '''        chunk->bufferSize = size;
        g_scaffoldChunksAlive++; g_scaffoldChunkBytesAlive += (long long)size; g_scaffoldChunksMade++;	// SCAFFOLD
        chunk->gpuVA = chunk->buffer->GetGPUVirtualAddress();
'''),
])
edit(FILES[1], [
('''void DeviceManager_DX12::PrintMemory()
{''', '''namespace nvrhi { namespace d3d12 { extern std::atomic<long long> g_scaffoldChunksAlive, g_scaffoldChunkBytesAlive, g_scaffoldChunksMade; } }	// SCAFFOLD

void DeviceManager_DX12::PrintMemory()
{
	common->Printf( "dxMemInfo: SCAFFOLD upload chunks alive %lld, %lld bytes ( %.1f MB ), made in all %lld\\n", nvrhi::d3d12::g_scaffoldChunksAlive.load(), nvrhi::d3d12::g_scaffoldChunkBytesAlive.load(), nvrhi::d3d12::g_scaffoldChunkBytesAlive.load() / 1048576.0f, nvrhi::d3d12::g_scaffoldChunksMade.load() );
'''),
])
edit(FILES[2], [
('''			params.setUploadChunkSize( 1024 * 1024 );
		}
		commandList = deviceManager->GetDevice()->createCommandList( params );
''', '''			static idCVar r_scaffoldFrameChunkKB( "r_scaffoldFrameChunkKB", "1024", CVAR_RENDERER | CVAR_INTEGER, "SCAFFOLD" );
			params.setUploadChunkSize( ( size_t )r_scaffoldFrameChunkKB.GetInteger() * 1024 );	// SCAFFOLD
		}
		commandList = deviceManager->GetDevice()->createCommandList( params );
'''),
])
print("applied to", len(FILES), "files")
