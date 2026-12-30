"""Short lists to full ones. Usage: mk.py <batch> [<first> <last sheet>] < short text   -> appends to chara/<batch>.txt
  "none = 12 13 14" gives each picture that material; "12 rough; none 0 0 4 4" is one picture. Numbers are the picture numbers on the sheets.
With sheet numbers, every picture of those sheets must be there."""
import sys, csv, os
b = sys.argv[1]; N = list(dict.fromkeys(r['rep'] for r in csv.DictReader(open('chara/%s/list.csv' % b))))  # sheet order, copies left out
I = {n.split('_')[0]: n for n in N}; p = 'chara/%s.txt' % b; have = {l.split(':')[0] for l in open(p)} if os.path.exists(p) else set(); out = {}
for l in sys.stdin:
    l = l.split('#')[0].strip()
    if not l: continue
    for i, s in [(x, l.split('=')[0].strip()) for x in l.split('=')[1].split()] if '=' in l else [tuple(l.split(None, 1))]:
        if i not in I: sys.exit('no picture %s, nothing written' % i)
        n = I[i]
        if n in out or n in have: sys.exit('twice: %s, nothing written' % n)
        out[n] = s
if len(sys.argv) > 2:
    lo, hi = int(sys.argv[2]) * 20, int(sys.argv[3]) * 20 + 20; O = N
    miss = [n for n in O[lo:hi] if n not in out]; extra = [n for n in out if n not in O[lo:hi]]
    if miss or extra: sys.exit('nothing written; missing %s; not on these sheets %s' % (miss, extra))
open(p, 'a', newline='\n').write(''.join('%s: %s\n' % q for q in out.items())); print(b, 'added', len(out), 'now', len(have) + len(out))
