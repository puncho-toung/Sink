# judge: finds where the frames of one AddressSanitizer report lie in the exe that made it, without a linker map: the
# image is loaded at a 64 KB boundary, so each return address keeps its low 16 bits, and the distances between the
# frames are kept. A candidate is a place in .text where every frame's return address follows a call instruction.
# Prints the RVA of frame #1 ( the function that called __asan_memcpy ). Read only.
import struct
import sys

# run-time return addresses of frames #1 to #7 of the first report of logs/asan-dig.txt ( GtaoPass.cpp:221 )
FRAMES = [f + 1 for f in [0x7ff71617f6f6, 0x7ff716d64a34, 0x7ff715d2e9a2, 0x7ff715f8af0c, 0x7ff716f1f07d, 0x7ff716f1bc6b, 0x7ff716f0bedc]]    # a report prints the return address less 1


def main():
    path = sys.argv[1]
    data = open(path, 'rb').read()
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    num_sections = struct.unpack_from('<H', data, pe + 6)[0]
    opt_size = struct.unpack_from('<H', data, pe + 20)[0]
    opt = pe + 24
    image_base = struct.unpack_from('<Q', data, opt + 24)[0]
    stack_reserve = struct.unpack_from('<Q', data, opt + 72)[0]
    print('image base 0x%x, stack reserve %d' % (image_base, stack_reserve))
    sec = opt + opt_size
    sections = []
    for i in range(num_sections):
        name = data[sec:sec + 8].rstrip(b'\0').decode('latin-1')
        vsize, vaddr, rsize, rptr = struct.unpack_from('<IIII', data, sec + 8)
        sections.append((name, vaddr, vsize, rptr, rsize))
        sec += 40
    text = [s for s in sections if s[0] == '.text'][0]
    name, vaddr, vsize, rptr, rsize = text

    def after_call(rva):
        if not (vaddr + 8 <= rva < vaddr + min(vsize, rsize)):
            return False
        o = rptr + rva - vaddr
        if data[o - 5] == 0xE8:                         # call rel32
            return True
        if data[o - 6] == 0xFF and data[o - 5] == 0x15:  # call qword ptr [rip+disp32]
            return True
        if data[o - 2] == 0xFF and (data[o - 1] & 0x38) == 0x10:    # call reg / [reg]
            return True
        if data[o - 3] == 0xFF and (data[o - 2] & 0x38) == 0x10:    # call [reg+disp8]
            return True
        if data[o - 6] == 0xFF and (data[o - 5] & 0x38) == 0x10:    # call [reg+disp32]
            return True
        return False

    low = FRAMES[0] & 0xFFFF
    found = []
    first = (vaddr & ~0xFFFF) + low
    for rva in range(first, vaddr + vsize, 0x10000):
        if all(after_call(rva + f - FRAMES[0]) for f in FRAMES):
            found.append(rva)
    for rva in found:
        print('frame #1 returns to RVA 0x%x ( address 0x%x in the file\'s own numbering ); load base was 0x%x' % (
            rva, image_base + rva, FRAMES[0] - rva))
    if not found:
        print('no place found')


if __name__ == '__main__':
    main()
