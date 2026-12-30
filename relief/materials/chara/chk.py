"""Is a list complete? Usage: python chara/chk.py <batch>...
Names listed twice, missing or unknown, and areas outside 0-16. Everything after the counts must be empty."""
import csv, sys, os
sys.path.insert(0, '.'); from matbump import spec
for b in sys.argv[1:]:
    N = [l.split(':')[0].strip() for l in open('chara/%s.txt' % b) if ':' in l]; S = spec('chara/%s.txt' % b); R = {r['rep'] for r in csv.DictReader(open('chara/%s/list.csv' % b))}
    bad = [n for n, L in S.items() for m, (x, y, u, v) in L if not (0 <= x < u <= 16 and 0 <= y < v <= 16)]
    print(b, len(N), 'of', len(R), 'twice', {n for n in N if N.count(n) > 1}, 'missing', sorted(R - set(N))[:8], 'unknown', sorted(set(N) - R)[:8], 'bad areas', bad)
