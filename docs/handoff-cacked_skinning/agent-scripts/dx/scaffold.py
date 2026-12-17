"""scaffold.py apply|revert: temporary measuring code for three before/after counts. apply keeps the files as they
were in scaffold-backup/ and edits them; revert puts them back byte for byte. Nothing of this is delivered.
  r_scaffoldOldUploads 1    the image manager's upload list as it was ( kept, never executed early, NVRHI's chunk size on D3D12 )
  r_scaffoldOldOptick 1     Optick's UnRegisterThread as it was ( the ended thread's entry keeps its storage pointer )
  r_scaffoldNoPresentCheck 1  a failed Present is ignored, as it was
dxMemInfo also prints NVRHI's upload chunks ( alive, their bytes, made in all ); the device manager prints at its end how
many thread entries Optick deleted that still held the storage pointer of an ended thread."""
import os, shutil, sys
N = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo"
HERE = os.path.dirname(os.path.abspath(__file__))
BK = os.path.join(HERE, "scaffold-backup")
FILES = [r"extern\nvrhi\src\d3d12\d3d12-upload.cpp", r"sys\DeviceManager_DX12.cpp", r"renderer\ImageManager.cpp",
         r"libs\optick\optick_core.cpp", r"libs\optick\optick_core.h"]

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
namespace Optick { extern int g_scaffoldDeadWrites; }	// SCAFFOLD
idCVar r_scaffoldNoPresentCheck( "r_scaffoldNoPresentCheck", "0", CVAR_RENDERER | CVAR_BOOL, "SCAFFOLD" );

void DeviceManager_DX12::PrintMemory()
{
	common->Printf( "dxMemInfo: SCAFFOLD upload chunks alive %lld, %lld bytes ( %.1f MB ), made in all %lld\\n", nvrhi::d3d12::g_scaffoldChunksAlive.load(), nvrhi::d3d12::g_scaffoldChunkBytesAlive.load(), nvrhi::d3d12::g_scaffoldChunkBytesAlive.load() / 1048576.0f, nvrhi::d3d12::g_scaffoldChunksMade.load() );
'''),
('''	if( FAILED( presented ) )
	{
		PresentFailed( presented );
	}
''', '''	if( FAILED( presented ) && !r_scaffoldNoPresentCheck.GetBool() )	// SCAFFOLD
	{
		PresentFailed( presented );
	}
'''),
('''void DeviceManager_DX12::DestroyDeviceAndSwapChain()
{
	OPTICK_SHUTDOWN();
''', '''void DeviceManager_DX12::DestroyDeviceAndSwapChain()
{
	OPTICK_SHUTDOWN();
	common->Printf( "SCAFFOLD optick: %d entries of ended threads were deleted with their storage pointer still set ( each a write into freed memory )\\n", Optick::g_scaffoldDeadWrites );
'''),
])
edit(FILES[2], [
('''static const int IMAGE_UPLOAD_FLUSH_MB = 32;
''', '''static const int IMAGE_UPLOAD_FLUSH_MB = 32;
idCVar r_scaffoldOldUploads( "r_scaffoldOldUploads", "0", CVAR_RENDERER | CVAR_BOOL, "SCAFFOLD" );
'''),
('''		else
		{
			// DX12: as the model manager's list has it ( ModelManager.cpp )
			params.setUploadChunkSize(''', '''		else if( !r_scaffoldOldUploads.GetBool() )	// SCAFFOLD
		{
			// DX12: as the model manager's list has it ( ModelManager.cpp )
			params.setUploadChunkSize('''),
('''	uploadBytes += image->IsLoaded() ? image->StorageSize() : 0;
	if( uploadBytes < ( ( int64 )IMAGE_UPLOAD_FLUSH_MB << 20 ) )
	{
		return;
	}''', '''	uploadBytes += image->IsLoaded() ? image->StorageSize() : 0;
	if( uploadBytes < ( ( int64 )IMAGE_UPLOAD_FLUSH_MB << 20 ) || r_scaffoldOldUploads.GetBool() )	// SCAFFOLD
	{
		return;
	}'''),
('''	// the list goes, and its upload buffers with it once the GPU has done the copies out of them
	commandList.Reset();
	uploadBytes = 0;''', '''	// the list goes, and its upload buffers with it once the GPU has done the copies out of them
	if( !r_scaffoldOldUploads.GetBool() )	// SCAFFOLD
	{
		commandList.Reset();
	}
	uploadBytes = 0;'''),
])
edit(FILES[3], [
('''				if (entry->threadTLS != nullptr && entry->description.threadID == Platform::GetThreadID())
				{
					*entry->threadTLS = nullptr;
				}
				entry->threadTLS = nullptr;
				entry->isAlive = false;
				return true;''', '''				if (!g_scaffoldOldOptick)	// SCAFFOLD
				{
				if (entry->threadTLS != nullptr && entry->description.threadID == Platform::GetThreadID())
				{
					*entry->threadTLS = nullptr;
				}
				entry->threadTLS = nullptr;
				}
				entry->isAlive = false;
				return true;'''),
('''bool Core::UnRegisterThread(ThreadID threadID, bool keepAlive)
{''', '''int g_scaffoldDeadWrites = 0;	// SCAFFOLD
bool g_scaffoldOldOptick = false;	// SCAFFOLD
bool Core::UnRegisterThread(ThreadID threadID, bool keepAlive)
{'''),
])
edit(FILES[4], [
('''		// SRS - check threadTLS for null before dereferencing, not *threadTLS
		if (threadTLS != nullptr)
		{
			*threadTLS = nullptr;
        }
''', '''		// SRS - check threadTLS for null before dereferencing, not *threadTLS
		if (threadTLS != nullptr)
		{
			// SCAFFOLD: the write is left out for an ended thread, and counted: it is the fault
			extern int g_scaffoldDeadWrites;
			if (!isAlive) g_scaffoldDeadWrites++; else
			*threadTLS = nullptr;
        }
'''),
])
# the old Optick behaviour is switched by a cvar of the engine's: the device manager copies it each present
edit(FILES[1], [
('''	// DX12 pacing: one word of the frame loop serves one present, its own
	const framePacing_t asked = m_PaceMost;''', '''	{ extern idCVar r_scaffoldOldOptick; extern void Scaffold_SetOldOptick( bool ); Scaffold_SetOldOptick( r_scaffoldOldOptick.GetBool() ); }	// SCAFFOLD
	// DX12 pacing: one word of the frame loop serves one present, its own
	const framePacing_t asked = m_PaceMost;'''),
('''void DeviceManager_DX12::PrintMemory()
{''', '''namespace Optick { extern bool g_scaffoldOldOptick; }	// SCAFFOLD
idCVar r_scaffoldOldOptick( "r_scaffoldOldOptick", "0", CVAR_RENDERER | CVAR_BOOL, "SCAFFOLD" );
void Scaffold_SetOldOptick( bool old ) { Optick::g_scaffoldOldOptick = old; }

void DeviceManager_DX12::PrintMemory()
{'''),
])
print("applied to", len(FILES), "files")
