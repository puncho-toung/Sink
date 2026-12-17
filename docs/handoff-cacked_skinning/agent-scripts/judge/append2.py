# judge: every call of an Append member with exactly two arguments at the top level, in the engine's own sources
# ( not libs, not extern ): the candidates for idStr::Append( const char* text, int l ). Read only.
import os, re, sys
root = sys.argv[1]
skip = ('libs', 'extern')
out = []
for sub in sorted(os.listdir(root)):
    if sub in skip or not os.path.isdir(os.path.join(root, sub)):
        continue
    for dp, dn, fn in os.walk(os.path.join(root, sub)):
        for f in fn:
            if not f.endswith(('.cpp', '.h', '.inl')):
                continue
            p = os.path.join(dp, f)
            try:
                text = open(p, 'r', errors='replace').read()
            except OSError:
                continue
            for m in re.finditer(r'(\.|->)Append\s*\(', text):
                i = m.end(); depth = 1; args = 1; j = i
                while j < len(text) and depth > 0:
                    c = text[j]
                    if c in '([{': depth += 1
                    elif c in ')]}': depth -= 1
                    elif c == ',' and depth == 1: args += 1
                    elif c == '"':
                        j += 1
                        while j < len(text) and text[j] != '"':
                            j += 2 if text[j] == '\\' else 1
                    j += 1
                if args == 2:
                    line = text.count('\n', 0, m.start()) + 1
                    out.append('%s:%d: %s' % (os.path.relpath(p, root), line, ' '.join(text[m.start() - 30:j].split())[:150]))
print(len(out), 'calls')
for o in out: print(o)
