# judge: in one or more .resources archives, the model bases that exist as two render binaries ( .base and .blwo ) and
# so can be asked for under two names that share one older collision cache name; and which of the two names the stock
# .bcmodel holds. Read only.
import sys

from res_toc import toc, bcmodel_name

if __name__ == '__main__':
    render = {}
    caches = {}
    for path in sys.argv[1:]:
        entries = toc(path)
        with open(path, 'rb') as f:
            for name, offset, length in entries:
                low = name.lower()
                if low.startswith('generated/rendermodels/') and (low.endswith('.base') or low.endswith('.blwo')):
                    base = low[len('generated/rendermodels/'):].rsplit('.', 1)[0]
                    render.setdefault(base, set()).add(low.rsplit('.', 1)[1])
                elif low.startswith('generated/collision/') and low.endswith('.bcmodel'):
                    base = low[len('generated/collision/'):-len('.bcmodel')]
                    kind, stored = bcmodel_name(f, offset, length)
                    caches[base] = stored
        print('%s: %d files' % (path, len(entries)))
    both = sorted(b for b, exts in render.items() if len(exts) == 2)
    print('%d render model bases, %d of them as .base and as .blwo; %d collision caches' % (len(render), len(both), len(caches)))
    for b in both:
        print('  %s: the cache holds %s' % (b, caches.get(b, '( no cache )')))
    other = [(b, s) for b, s in caches.items() if s is not None and s.replace('\\', '/').lower().rsplit('.', 1)[0] != b]
    print('%d caches hold a name whose path is not the file\'s' % len(other))
    for b, s in other[:20]:
        print('  %s holds %s' % (b, s))
    noname = [b for b, s in caches.items() if s is None]
    print('%d caches whose name could not be read' % len(noname))
