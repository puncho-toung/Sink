# judge: a port of idHashIndex ( neo/idlib/containers/HashIndex.h, .cpp ) and of the director's FindModel / LoadModel
# roll-back ( neo/cm/CollisionModel_load.cpp:6159-6209, 6769-6792 in the main tree ), to see what the index holds after
# "collision file for '%s' contains different model".
#
# Nothing of the engine is run. The port follows the source line by line:
#   Add( key, index ):  h = key & hashMask; indexChain[index] = hash[h]; hash[h] = index;
#   Clear():            memset( hash, 0xff ) ( the chain is left as it is )
#   First( key ):       hash[key & hashMask & lookupMask]
#   Next( index ):      indexChain[index & lookupMask]
import sys

HASH_SIZE = 1024


class HashIndex:
    def __init__(self):
        self.hash = None          # INVALID_INDEX
        self.chain = None
        self.index_size = 1024
        self.mask = HASH_SIZE - 1

    def free(self):
        self.hash = None
        self.chain = None

    def clear(self):
        if self.hash is not None:
            self.hash = [-1] * HASH_SIZE

    def add(self, key, index):
        if self.hash is None:
            self.hash = [-1] * HASH_SIZE
            self.chain = [-1] * max(self.index_size, index + 1)
        elif index >= len(self.chain):
            self.chain += [-1] * (index + 1 - len(self.chain))
        h = key & self.mask
        self.chain[index] = self.hash[h]
        self.hash[h] = index

    def first(self, key):
        if self.hash is None:
            return -1             # INVALID_INDEX[0] with lookupMask 0
        return self.hash[key & self.mask]

    def next(self, index):
        return self.chain[index]


def to_lower(c):
    return c + 32 if 65 <= c <= 90 else c


def name_key(name):
    # CM_ModelNameKey: int arithmetic; Python ints do not wrap, the mask is applied on use, so the low 10 bits agree
    key = 0
    for i, ch in enumerate(name.encode('latin-1')):
        c = 47 if ch == 92 else to_lower(ch)
        key += c * (i + 119)
    return key


def icmp_path_equal(a, b):
    f = lambda s: ''.join('/' if ch == '\\' else (ch.lower() if 'A' <= ch <= 'Z' else ch) for ch in s)
    return f(a) == f(b)


class Manager:
    def __init__(self, fixed):
        self.models = []          # names; None = freed slot
        self.num_models = 0
        self.hash = HashIndex()
        self.num_hashed = 0
        self.fixed = fixed

    def append(self, name):
        if self.num_models < len(self.models):
            self.models[self.num_models] = name
        else:
            self.models.append(name)
        self.num_models += 1

    def find_model(self, name, step_limit=100000):
        if self.num_hashed > self.num_models or (self.fixed and self.num_hashed == 0):
            self.hash.clear()
            self.num_hashed = 0
        while self.num_hashed < self.num_models:
            self.hash.add(name_key(self.models[self.num_hashed]), self.num_hashed)
            self.num_hashed += 1
        found = -1
        steps = 0
        i = self.hash.first(name_key(name))
        while i != -1:
            steps += 1
            if steps > step_limit:
                return 'ENDLESS LOOP ( chain is a ring )'
            if self.models[i] is None:
                return 'NULL model dereferenced at index %d' % i
            if (found == -1 or i < found) and icmp_path_equal(self.models[i], name):
                found = i
            i = self.hash.next(i)
        return found

    def walk(self, name):
        for i in range(self.num_models):
            if icmp_path_equal(self.models[i], name):
                return i
        return -1

    def load_model_with_wrong_cm(self, asked, names_in_cm, then_cached=True):
        # LoadModel: FindModel; LoadCollisionModelFile appends the .cm's models; FindModel again; not found -> roll back
        r = self.find_model(asked)
        assert r == -1, r
        first = self.num_models
        for n in names_in_cm:
            self.append(n)
        r = self.find_model(asked)
        assert r == -1, r
        while self.num_models > first:
            self.num_models -= 1
            self.models[self.num_models] = None
        self.num_hashed = 0       # "FindModel listed them above"
        if then_cached:
            self.append(asked)    # LoadBinaryModel or LoadRenderModel gives the model


def run(fixed):
    m = Manager(fixed)
    world = ['worldMap'] + ['func_door_%d' % i for i in range(1, 40)] + ['models/mapobjects/filler/crate%d.lwo' % i for i in range(60)]
    for n in world:
        m.append(n)
    # every name is found before the roll-back
    for n in world:
        assert m.find_model(n) == m.walk(n)
    m.load_model_with_wrong_cm('models/props/thing.glb#MeshB', ['models/props/thing.glb#MeshA'])
    bad = 0
    first_bad = None
    probes = world + ['models/props/thing.glb#MeshB', 'models/props/thing.glb#MeshA', 'no/such/model.lwo']
    for n in probes:
        got = m.find_model(n)
        want = m.walk(n)
        if got != want:
            bad += 1
            if first_bad is None:
                first_bad = (n, got, want)
    return bad, len(probes), first_bad


def keys_agree():
    # IcmpPath-equal names must have one key: every case and slash spelling of a path
    import random
    rnd = random.Random(7)
    alphabet = 'abcXYZ/\\._#09 '
    for _ in range(20000):
        s = ''.join(rnd.choice(alphabet) for _ in range(rnd.randint(1, 24)))
        t = ''.join(('\\' if ch == '/' and rnd.random() < 0.5 else '/' if ch == '\\' and rnd.random() < 0.5 else
                     ch.upper() if rnd.random() < 0.5 else ch.lower()) for ch in s)
        assert icmp_path_equal(s, t)
        if (name_key(s) & 1023) != (name_key(t) & 1023):
            return False
    return True


if __name__ == '__main__':
    print('keys of IcmpPath-equal names agree:', keys_agree())
    for fixed in (False, True):
        bad, total, first_bad = run(fixed)
        print('%s: %d of %d lookups after the roll-back answer otherwise than the plain walk%s' % (
            'with Clear at numModelsHashed == 0' if fixed else 'as the director wrote it', bad, total,
            '' if first_bad is None else '; first: FindModel( "%s" ) -> %s, the walk gives %d' % first_bad))
