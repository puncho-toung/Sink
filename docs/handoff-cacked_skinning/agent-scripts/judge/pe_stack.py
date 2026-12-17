# judge: the stack reserve of an exe ( PE optional header ) and every function prologue that asks __chkstk for more than
# a given size ( x64 MSVC: "mov eax, imm32" then "call __chkstk" then "sub rsp, rax" ), largest first. With the linker's
# .map beside the exe ( same name ) the function that holds each prologue is named. Read only.
#   python pe_stack.py <exe> [min bytes, default 65536]
import bisect
import os
import re
import struct
import sys


def main():
    path = sys.argv[1]
    minimum = int(sys.argv[2]) if len(sys.argv) > 2 else 65536
    data = open(path, 'rb').read()
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    assert data[pe:pe + 4] == b'PE\0\0'
    num_sections = struct.unpack_from('<H', data, pe + 6)[0]
    opt_size = struct.unpack_from('<H', data, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from('<H', data, opt)[0]
    assert magic == 0x20B, 'PE32+ expected'
    image_base = struct.unpack_from('<Q', data, opt + 24)[0]
    stack_reserve, stack_commit = struct.unpack_from('<QQ', data, opt + 72)
    print('%s: stack reserve %d bytes ( 0x%x ), commit %d' % (os.path.basename(path), stack_reserve, stack_reserve, stack_commit))
    sections = []
    sec = opt + opt_size
    for i in range(num_sections):
        name = data[sec:sec + 8].rstrip(b'\0').decode('latin-1')
        vsize, vaddr, rsize, rptr = struct.unpack_from('<IIII', data, sec + 8)
        sections.append((name, vaddr, vsize, rptr, rsize))
        sec += 40

    def rva_of(offset):
        for name, vaddr, vsize, rptr, rsize in sections:
            if rptr <= offset < rptr + rsize:
                return vaddr + offset - rptr
        return None

    # the linker map: " 0001:00a3b2c0       ?Init@idRenderProgManager@@QEAAXPEAVIDevice@nvrhi@@@Z 0000000140a3c2c0 f   file.obj"
    symbols = []
    map_path = os.path.splitext(path)[0] + '.map'
    if os.path.exists(map_path):
        rx = re.compile(r'^\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s+f')
        with open(map_path, 'r', errors='replace') as f:
            for line in f:
                m = rx.match(line)
                if m:
                    symbols.append((int(m.group(2), 16), m.group(1)))
        symbols.sort()
    addresses = [a for a, _ in symbols]

    def name_of(va):
        if not symbols:
            return '?'
        i = bisect.bisect_right(addresses, va) - 1
        return '%s + 0x%x' % (symbols[i][1], va - symbols[i][0]) if i >= 0 else '?'

    found = []
    text = [s for s in sections if s[0] == '.text'][0]
    start, end = text[3], text[3] + text[4]
    i = data.find(b'\xB8', start)
    while 0 <= i < end - 12:
        # mov eax, imm32 ; call rel32 ; sub rsp, rax ( 48 2B E0 )
        if data[i + 5] == 0xE8 and data[i + 10:i + 13] == b'\x48\x2B\xE0':
            size = struct.unpack_from('<I', data, i + 1)[0]
            if minimum <= size < 0x10000000:
                found.append((size, i))
        i = data.find(b'\xB8', i + 1)
    found.sort(reverse=True)
    print('%d prologues of %d bytes or more:' % (len(found), minimum))
    for size, offset in found[:25]:
        rva = rva_of(offset)
        print('  %9d bytes ( 0x%x )  %3.0f%% of the reserve  %s' % (size, size, 100.0 * size / stack_reserve, name_of(image_base + rva)))


if __name__ == '__main__':
    main()
