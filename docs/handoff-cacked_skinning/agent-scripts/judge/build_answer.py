# build_answer.py - judge: answer.md is put together from its parts, so that a part can be rewritten without touching the others
import os
here = os.path.dirname(os.path.abspath(__file__))
out = []
for name in ('parts12.md', 'part3.md', 'part4.md', 'part5.md', 'tail.md'):
    p = os.path.join(here, name)
    if os.path.exists(p):
        t = open(p, encoding='utf-8').read()
        if not t.endswith('\n'):
            t += '\n'
        out.append(t)
open(os.path.join(here, 'answer.md'), 'w', encoding='utf-8', newline='\n').write('\n'.join(out))
print('answer.md: %d lines' % sum(t.count('\n') for t in out))
