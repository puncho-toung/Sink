# rot_sum.py - judge: the tables of several rot_exp2 runs added up, as a markdown table
import sys, re
files = sys.argv[1:]
order = []
tot = {}
cases = 0
heads = []
for f in files:
    lines = open(f, encoding='utf-8').read().splitlines()
    m = re.match(r'mode (\w+), seed (\d+): (\d+) cases', lines[0])
    heads.append('%s seed %s: %s' % (m.group(1), m.group(2), m.group(3)))
    cases += int(m.group(3))
    for l in lines[2:]:
        if not l.strip():
            break
        name = l[:20].strip()
        nums = [int(x) for x in re.findall(r'-?\d+', l[20:])]
        if len(nums) != 9:
            continue
        if name not in tot:
            tot[name] = [0] * 9
            order.append(name)
        for i in range(9):
            tot[name][i] += nums[i]
print('runs: ' + '; '.join(heads) + ' = %d cases' % cases)
print('| variant | lets the body in | stops with nothing within 0.40 | stops while the distance does not fall | sooner than stock | later | stock in, this not | stock right, this stops sooner and wrongly | stock not in, this in | stock stopped wrongly, this goes on |')
print('|---|---|---|---|---|---|---|---|---|---|')
for name in order:
    t = tot[name]
    print('| %s | %d | %d | %d | %d | %d | %d | %d | %d | %d |' % (name, t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8]))
