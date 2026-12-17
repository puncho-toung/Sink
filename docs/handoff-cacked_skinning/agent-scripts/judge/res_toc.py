# judge: lists the table of contents of a .resources archive ( idResourceContainer: magic 0xD000000D, table offset and
# length big endian; the table: a count, then per file a length-prefixed name ( little endian length ), offset and
# length big endian ), and reads the model name stored in each version 100 .bcmodel ( big endian magic, time stamp,
# then a length-prefixed name ). Read only.
#   python res_toc.py <file.resources> [substring ...]
import struct
import sys


def toc(path):
    with open(path, 'rb') as f:
        magic, table_offset, table_length = struct.unpack('>III', f.read(12))
        if magic != 0xD000000D:
            raise SystemExit('%s: magic %08x' % (path, magic))
        f.seek(table_offset)
        table = f.read(table_length)
    pos = 0
    (count,) = struct.unpack_from('>i', table, pos)
    pos += 4
    out = []
    for _ in range(count):
        (n,) = struct.unpack_from('<i', table, pos)
        pos += 4
        name = table[pos:pos + n].decode('latin-1')
        pos += n
        offset, length = struct.unpack_from('>ii', table, pos)
        pos += 8
        out.append((name, offset, length))
    return out


def bcmodel_name(f, offset, length):
    f.seek(offset)
    head = f.read(min(length, 4096 + 32))
    if len(head) < 16:
        return None, None
    (magic,) = struct.unpack_from('>I', head, 0)
    if head[:4] == b'CMBM':
        return 'CMBM', None
    # BCM_MAGIC, then ID_TIME_T ( 8 bytes ), then the string: int length ( big endian in ReadBig? the v100 reader uses its own )
    for int_fmt in ('>i', '<i'):
        (n,) = struct.unpack_from(int_fmt, head, 12)
        if 0 < n < 1024 and 16 + n <= len(head):
            raw = head[16:16 + n]
            if all(32 <= b < 127 for b in raw):
                return 'v100 magic %08x' % magic, raw.decode('latin-1')
    return 'v100 magic %08x' % magic, None


if __name__ == '__main__':
    path = sys.argv[1]
    wanted = [s.lower() for s in sys.argv[2:]]
    entries = toc(path)
    print('%s: %d files' % (path, len(entries)))
    by_ext = {}
    for name, offset, length in entries:
        ext = name.rsplit('.', 1)[-1].lower() if '.' in name else ''
        by_ext[ext] = by_ext.get(ext, 0) + 1
    print('by extension:', ', '.join('%s %d' % kv for kv in sorted(by_ext.items(), key=lambda kv: -kv[1])))
    for name, offset, length in entries:
        low = name.lower()
        if any(w in low for w in wanted):
            print('  %10d  %s' % (length, name))
    # the stored names of the collision caches
    other = 0
    total = 0
    with open(path, 'rb') as f:
        for name, offset, length in entries:
            if not name.lower().endswith('.bcmodel'):
                continue
            total += 1
            kind, stored = bcmodel_name(f, offset, length)
            base = name[len('generated/collision/'):-len('.bcmodel')].lower()
            if stored is None:
                print('  ?? %s ( %s )' % (name, kind))
                continue
            stored_base = stored.replace('\\', '/').lower()
            stored_noext = stored_base.rsplit('.', 1)[0] if '.' in stored_base.rsplit('/', 1)[-1] else stored_base
            if stored_noext != base:
                other += 1
                print('  the file %s holds the name %s' % (name, stored))
    print('%d .bcmodel files, %d hold a name whose path is not the file\'s' % (total, other))
    exts = {}
    with open(path, 'rb') as f:
        for name, offset, length in entries:
            if name.lower().endswith('.bcmodel'):
                kind, stored = bcmodel_name(f, offset, length)
                if stored:
                    e = stored.rsplit('.', 1)[-1].lower() if '.' in stored else '(none)'
                    exts[e] = exts.get(e, 0) + 1
    print('stored name extensions:', exts)
