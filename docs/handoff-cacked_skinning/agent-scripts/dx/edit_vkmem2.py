import io
p = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\sys\DeviceManager_VK.cpp"
s = io.open(p, "r", encoding="latin-1", newline="").read()
def sub(s, a, b, n=1):
    a = a.replace("\n", "\r\n"); b = b.replace("\n", "\r\n")
    assert s.count(a) == n, (s.count(a), a[:80])
    return s.replace(a, b)
s = sub(s, """bool DeviceManager_VK::CreateDeviceAndSwapChain()
{
""", """static void VK_MemInfo_f( const idCmdArgs& args );

bool DeviceManager_VK::CreateDeviceAndSwapChain()
{
""")
s = sub(s, """static void VK_MemInfo_f( const idCmdArgs& args )
{
	if( deviceManager != NULL""", """extern DeviceManager* deviceManager;

static void VK_MemInfo_f( const idCmdArgs& args )
{
	if( deviceManager != NULL""")
io.open(p, "w", encoding="latin-1", newline="").write(s)
print("ok")
