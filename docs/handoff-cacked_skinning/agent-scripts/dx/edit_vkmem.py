"""edit_vkmem.py : vkMemInfo, the Vulkan twin of dxMemInfo (item 4's memory test on Vulkan)."""
import io
p = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\sys\DeviceManager_VK.cpp"
s = io.open(p, "r", encoding="latin-1", newline="").read()
def sub(s, a, b, n=1):
    a = a.replace("\n", "\r\n"); b = b.replace("\n", "\r\n")
    assert s.count(a) == n, (s.count(a), a[:80])
    return s.replace(a, b)
s = sub(s, """#include <nvrhi/validation.h>
#include <libs/optick/optick.h>

#if defined( USE_AMD_ALLOCATOR )
""", """#include <nvrhi/validation.h>
#include <libs/optick/optick.h>

#if defined( _WIN32 )
	#include <psapi.h>		// vkMemInfo: the process's committed memory
#endif

#if defined( USE_AMD_ALLOCATOR )
""")
s = sub(s, """	void BeginFrame() override;
	void EndFrame() override;
	void Present() override;

	const char* GetRendererString() const override
""", """	void BeginFrame() override;
	void EndFrame() override;
	void Present() override;
	void PrintMemory();		// vkMemInfo

	const char* GetRendererString() const override
""")
s = sub(s, """void DeviceManager_VK::BeginFrame()
{
	OPTICK_CATEGORY( "Vulkan_BeginFrame", Optick::Category::Wait );
""", """/*
========================
DeviceManager_VK::PrintMemory, VK_MemInfo_f

vkMemInfo: what the driver counts for the process in the card's heaps and in the others ( VK_EXT_memory_budget, as BeginFrame
reads it for the HUD ), and the process's committed memory: the three figures dxMemInfo prints on DX12, so that one load test
reads both.
========================
*/
void DeviceManager_VK::PrintMemory()
{
	vk::PhysicalDeviceMemoryProperties2 memoryProperties2;
	vk::PhysicalDeviceMemoryBudgetPropertiesEXT memoryBudget;
	memoryProperties2.pNext = &memoryBudget;
	m_VulkanPhysicalDevice.getMemoryProperties2( &memoryProperties2 );

	uint64 card = 0;
	uint64 other = 0;
	for( uint32_t i = 0; i < memoryProperties2.memoryProperties.memoryHeapCount; i++ )
	{
		if( memoryProperties2.memoryProperties.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal )
		{
			card += memoryBudget.heapUsage[i];
		}
		else
		{
			other += memoryBudget.heapUsage[i];
		}
	}
	uint64 committed = 0;
#if defined( _WIN32 )
	PROCESS_MEMORY_COUNTERS_EX counters = {};
	counters.cb = sizeof( counters );
	GetProcessMemoryInfo( GetCurrentProcess(), ( PROCESS_MEMORY_COUNTERS* )&counters, sizeof( counters ) );
	committed = counters.PrivateUsage;
#endif
	common->Printf( "vkMemInfo: frame %d: card %llu bytes ( %.1f MB ), system memory used by the device %llu bytes ( %.1f MB ), process committed %llu bytes ( %.1f MB )\\n",
					idLib::frameNumber,
					( unsigned long long )card, card / 1048576.0f,
					( unsigned long long )other, other / 1048576.0f,
					( unsigned long long )committed, committed / 1048576.0f );
}

static void VK_MemInfo_f( const idCmdArgs& args )
{
	if( deviceManager != NULL && deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )
	{
		static_cast<DeviceManager_VK*>( deviceManager )->PrintMemory();
	}
}

void DeviceManager_VK::BeginFrame()
{
	OPTICK_CATEGORY( "Vulkan_BeginFrame", Optick::Category::Wait );
""")
s = sub(s, """	m_KeeperDevice = pipelineKeeper.WrapDevice( m_ValidationLayer ? m_ValidationLayer.Get() : static_cast<nvrhi::IDevice*>( m_NvrhiDevice.Get() ) );
""", """	m_KeeperDevice = pipelineKeeper.WrapDevice( m_ValidationLayer ? m_ValidationLayer.Get() : static_cast<nvrhi::IDevice*>( m_NvrhiDevice.Get() ) );

	cmdSystem->AddCommand( "vkMemInfo", VK_MemInfo_f, CMD_FL_RENDERER, "Vulkan: prints the memory the driver counts for the game on the card and in system memory, and the process's committed memory" );
""")
io.open(p, "w", encoding="latin-1", newline="").write(s)
print("ok")
