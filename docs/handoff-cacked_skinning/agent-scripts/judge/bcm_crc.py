# judge: the map checksum stored in the stock version 100 .bcm inside a .resources archive, beside the one in a loose
# collision file ( text: third token; CMBF: header ). Read only.
import struct, sys
from res_toc import toc

def v100_header(buf):
    n = struct.unpack_from('>i', buf, 0)[0]
    l = struct.unpack_from('<i', buf, 4)[0]
    fmt = '<i'
    if not (0 <= l < 1024):
        l = struct.unpack_from('>i', buf, 4)[0]; fmt = '>i'
    name = buf[8:8 + l].decode('latin-1')
    crc = struct.unpack_from('>I', buf, 8 + l)[0]
    return n, name, crc

res = sys.argv[1]
for name, offset, length in toc(res):
    if name.lower().endswith('.bcm'):
        with open(res, 'rb') as f:
            f.seek(offset); buf = f.read(4096)
        n, mapname, crc = v100_header(buf)
        print('%s in the archive: %d models, map "%s", checksum %u ( 0x%08x )' % (name, n, mapname, crc, crc))
for path in sys.argv[2:]:
    with open(path, 'rb') as f:
        head = f.read(64)
    if head[:4] == b'CMBF':
        version, flags, crc = struct.unpack_from('<III', head, 4)
        print('%s: CMBF version %u flags %u checksum %u ( 0x%08x )' % (path, version, flags, crc, crc))
    elif head[:2] == b'CM':
        toks = head.split()
        print('%s: text, checksum %s ( 0x%08x )' % (path, toks[2].decode(), int(toks[2])))
    else:
        try:
            n, mapname, crc = v100_header(head + open(path, 'rb').read(4096))
            print('%s: version 100, %d models, map "%s", checksum %u ( 0x%08x )' % (path, n, mapname, crc, crc))
        except Exception as e:
            print(path, 'unreadable', e)
