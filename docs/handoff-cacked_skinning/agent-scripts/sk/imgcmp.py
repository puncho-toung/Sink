"""imgcmp.py A.png B.png [x0 y0 x1 y1]: compares two screenshots pixel by pixel ( every pixel, not a sample ).
For each pixel the difference is the largest of the three channel differences ( 0 to 255 ). Prints the number of pixels
whose difference is above 0, 2, 4, 8, 16, 32 and 64, the largest difference and its place, and the mean, inside the box
( default: the whole picture ). The png decoder is the rig's imgdiff.py one ( 8-bit RGB or RGBA, no interlace )."""
import sys, zlib, struct


def png(p):
    d = open(p, "rb").read()
    i = 8
    z = b""
    while i < len(d):
        n, t = struct.unpack(">I4s", d[i:i + 8])
        c = d[i + 8:i + 8 + n]
        i += 12 + n
        if t == b"IHDR":
            w, h, bd, ct = struct.unpack(">IIBB", c[:10])
        if t == b"IDAT":
            z += c
    r = zlib.decompress(z)
    bpp = {2: 3, 6: 4, 0: 1}[ct]
    st = w * bpp
    out = bytearray()
    prev = bytearray(st)
    k = 0
    for y in range(h):
        f = r[k]
        l = bytearray(r[k + 1:k + 1 + st])
        k += 1 + st
        if f == 1:
            for x in range(bpp, st):
                l[x] = (l[x] + l[x - bpp]) & 255
        elif f == 2:
            for x in range(st):
                l[x] = (l[x] + prev[x]) & 255
        elif f == 3:
            for x in range(st):
                l[x] = (l[x] + (((l[x - bpp] if x >= bpp else 0) + prev[x]) >> 1)) & 255
        elif f == 4:
            for x in range(st):
                a = l[x - bpp] if x >= bpp else 0
                b = prev[x]
                c = prev[x - bpp] if x >= bpp else 0
                q = a + b - c
                pa, pb, pc = abs(q - a), abs(q - b), abs(q - c)
                l[x] = (l[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out += l
        prev = l
    return w, h, bpp, out


def compare(a_path, b_path, box=None):
    w, h, bp, a = png(a_path)
    w2, h2, bq, b = png(b_path)
    if (w, h) != (w2, h2):
        return "size %dx%d against %dx%d" % (w, h, w2, h2)
    x0, y0, x1, y1 = box if box else (0, 0, w, h)
    th = [0, 2, 4, 8, 16, 32, 64]
    cnt = [0] * len(th)
    tot = 0
    mx = 0
    at = (0, 0)
    n = 0
    for y in range(y0, y1):
        ra = y * w
        for x in range(x0, x1):
            p = ra + x
            m = max(abs(a[p * bp + j] - b[p * bq + j]) for j in range(3))
            n += 1
            tot += m
            if m > mx:
                mx = m
                at = (x, y)
            for i, t in enumerate(th):
                if m > t:
                    cnt[i] += 1
    return "%d px, over " % n + " ".join("%d:%d" % (t, c) for t, c in zip(th, cnt)) + ", max %d at %d,%d, mean %.4f" % (mx, at[0], at[1], tot / max(1, n))


def diffmap(a_path, b_path, out_path, gain=8):
    """writes a grey png of the per-pixel difference times gain ( clamped ), to see where two pictures differ"""
    w, h, bp, a = png(a_path)
    _, _, bq, b = png(b_path)
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            p = y * w + x
            m = max(abs(a[p * bp + j] - b[p * bq + j]) for j in range(3))
            raw.append(min(255, m * gain))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    open(out_path, "wb").write(data)


if __name__ == "__main__":
    if len(sys.argv) >= 5 and sys.argv[3] == "--map":
        diffmap(sys.argv[1], sys.argv[2], sys.argv[4], int(sys.argv[5]) if len(sys.argv) > 5 else 8)
        print("wrote", sys.argv[4])
    else:
        box = tuple(int(v) for v in sys.argv[3:7]) if len(sys.argv) >= 7 else None
        print(compare(sys.argv[1], sys.argv[2], box))
