# judge: which static meshes the entityDefs name under a "model*" key, and whether the def that names them takes its
# collision from somewhere else ( a clipmodel, mins/maxs or size key, or noclipmodel ), so that neither
# idEntity::InitDefaultPhysics nor a TrmFromModel caller would ever ask for a collision model of that mesh.
# These are the meshes the precache of phase 7 ( LoadModel with precache true no longer stops before LoadRenderModel )
# converts on a tree without cache files, and the old precache never did.
# "inherit" is followed. A rough count: map entities may still use such a mesh as a func_static, which converts it anyway.
#   python def_models.py <def folder>
import os
import re
import sys

STATIC = ('.lwo', '.ase', '.ma', '.dae', '.obj', '.glb', '.gltf')


def parse(folder):
    defs = {}
    rx_head = re.compile(r'^\s*entityDef\s+(\S+)\s*\{?\s*$', re.I)
    rx_kv = re.compile(r'^\s*"([^"]*)"\s+"([^"]*)"')
    for name in sorted(os.listdir(folder)):
        if not name.lower().endswith('.def'):
            continue
        cur = None
        depth = 0
        with open(os.path.join(folder, name), 'r', errors='replace') as f:
            for line in f:
                line = line.split('//')[0]
                if cur is None:
                    m = rx_head.match(line)
                    if m:
                        cur = m.group(1).lower()
                        defs[cur] = {}
                        depth = line.count('{')
                    continue
                depth += line.count('{')
                m = rx_kv.match(line)
                if m:
                    defs[cur].setdefault(m.group(1).lower(), m.group(2))
                depth -= line.count('}')
                if depth <= 0 and '}' in line:
                    cur = None
    return defs


def resolved(defs, name, seen=None):
    seen = seen or set()
    if name in seen or name not in defs:
        return {}
    seen.add(name)
    out = dict(defs[name])
    for key, value in list(defs[name].items()):
        if key.startswith('inherit'):
            for k, v in resolved(defs, value.lower(), seen).items():
                out.setdefault(k, v)
    return out


def main():
    defs = parse(sys.argv[1])
    exact_used, exact_other, variant = set(), set(), set()
    examples = []
    for name in defs:
        d = resolved(defs, name)
        elsewhere = ('clipmodel' in d and d['clipmodel']) or 'mins' in d or 'size' in d or d.get('noclipmodel', '0') not in ('0', '')
        for key, value in defs[name].items():
            if not key.startswith('model') or key == 'modeltarget' or key.startswith('modelscale'):
                continue
            base = value.split('#')[0].lower()
            if not base.endswith(STATIC):
                continue
            if key != 'model':
                variant.add(base)
            elif elsewhere:
                exact_other.add(base)
                if len(examples) < 8:
                    examples.append((name, value, 'clipmodel ' + d['clipmodel'] if d.get('clipmodel') else 'size/mins' if ('size' in d or 'mins' in d) else 'noclipmodel'))
            else:
                exact_used.add(base)
    never = (exact_other | variant) - exact_used
    print('%d entityDefs' % len(defs))
    print('static meshes under the key "model" in a def with no other collision source: %d' % len(exact_used))
    print('static meshes under "model" in a def that has clipmodel, mins/maxs, size or noclipmodel: %d' % len(exact_other))
    print('static meshes under another "model*" key ( model_view, model_gib ... ): %d' % len(variant))
    print('meshes no def uses for collision, which the new precache converts all the same: %d' % len(never))
    for e in examples:
        print('  e.g. %s: model %s, collision from %s' % e)


if __name__ == '__main__':
    main()
