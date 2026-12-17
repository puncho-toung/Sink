"""edit_imagewait.py : the image manager's upload list has one part in flight at a time ( ImageManager.cpp, CountUpload ):
the part executed before is waited for and collected before the next is executed."""
import io
p = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo\renderer\ImageManager.cpp"
s = io.open(p, "r", encoding="latin-1", newline="").read()
a = """	// nothing waits here: the GPU copies while the next images are read. The device collects what the GPU has finished,
	// which is what lets the next recording take an upload buffer again
	nvrhi::IDevice* device = deviceManager->GetDevice();
	commandList->close();
	device->executeCommandList( commandList );
	device->runGarbageCollection();
	commandList->open();
	uploadBytes = 0;
	uploadExecutions++;
""".replace("\n", "\r\n")
b = """	// One part in flight at a time. The part executed before this one is waited for and collected first, so that its upload
	// buffer and its command buffer are free for the part recorded next: two of each go round. The GPU has had the time
	// it took to read and record this part, so the wait ends at once unless the GPU is a whole part behind, and the GPU
	// still copies while the next images are read.
	// Without the wait every part still in flight took another of each. The upload buffers went with the list; but on
	// Vulkan NVRHI's queue keeps every command buffer it ever needed at one time, each with a command pool of its own,
	// for the life of the device ( extern/nvrhi/src/vulkan/vulkan-queue.cpp, getOrCreateCommandBuffer ), and the driver
	// keeps each at the size of its largest recording: measured, 26 MB more host memory after thirty level loads
	nvrhi::IDevice* device = deviceManager->GetDevice();
	commandList->close();
	device->waitForIdle();
	device->runGarbageCollection();
	device->executeCommandList( commandList );
	commandList->open();
	uploadBytes = 0;
	uploadExecutions++;
""".replace("\n", "\r\n")
assert s.count(a) == 1, s.count(a)
s = s.replace(a, b)
io.open(p, "w", encoding="latin-1", newline="").write(s)
print("ok")
