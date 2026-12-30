"""world/<batch>.txt (one line per picture) -> world/<batch>_all.txt with a line for every copy. Usage: expand.py <batch>..."""
import csv, sys
def lines(p): return {l.split(':')[0].strip(): l.split('#')[0].split(':', 1)[1].strip() for l in open(p) if ':' in l and l[0] != '#'}
# a picture an earlier zone already covers has rep = <zone>:<name> and takes that zone's line; w00 is made of nothing else
for b in sys.argv[1:]:
    S = {} if b == 'w00' else lines('world/%s.txt' % b); R = list(csv.DictReader(open('world/%s/list.csv' % b))); used = set(); O = []; base = {}
    for r in R:
        p = r['rep']
        if ':' in p: z, n = p.split(':'); base.setdefault(z, lines(z + '.txt')); s = base[z][n]
        else: s = S.get(p); used.add(p)
        if s is None: print(b, 'NO LINE FOR', p); continue
        O.append(r['name'] + ': ' + s)
    if set(S) - used: print(b, 'names not on the sheets', set(S) - used)
    open('world/%s_all.txt' % b, 'w').write('\n'.join(O) + '\n'); print(b, len(S), 'lines ->', len(O))
