# judge: does a float survive the text form of a collision file? The writer prints "%1.10f" and strips zeros
# ( framework/File.cpp:345-351, FS_WriteFloatString ); the lexer adds the digits up in a double ( idToken::NumberValue ),
# which is exact enough to give the nearest float back. Counts, per magnitude, how many of 200,000 random floats come back
# with other bits.
import random, struct

def f32(x): return struct.unpack('<f', struct.pack('<f', x))[0]
def bits(x): return struct.unpack('<I', struct.pack('<f', x))[0]

def lexer(text):
    # idToken::NumberValue: whole part digit by digit, then each decimal times 0.1, 0.01 ... in a double
    neg = text.startswith('-'); text = text.lstrip('-')
    whole, _, frac = text.partition('.')
    v = 0.0
    for c in whole: v = v * 10.0 + (ord(c) - 48)
    m = 0.1
    for c in frac:
        v += (ord(c) - 48) * m; m *= 0.1
    return -v if neg else v

rnd = random.Random(1)
for lo, hi, what in ((1.0, 4096.0, 'a coordinate or a plane distance, 1 to 4096'), (0.01, 1.0, 'a normal component, 0.01 to 1'),
                     (2.0 ** -10, 0.01, 'a normal component, 0.00098 to 0.01'), (1e-6, 2.0 ** -10, 'a normal component, 0.000001 to 0.00098'),
                     (1e-9, 1e-6, 'a normal component, 1e-9 to 1e-6')):
    bad = 0; n = 200000
    for _ in range(n):
        x = f32(rnd.uniform(lo, hi)) * rnd.choice((1.0, -1.0))
        s = ('%1.10f' % x).rstrip('0').rstrip('.')
        if bits(f32(lexer(s))) != bits(x): bad += 1
    print('%-45s %6d of %d come back changed' % (what, bad, n))
