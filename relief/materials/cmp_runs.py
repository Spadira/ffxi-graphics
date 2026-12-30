"""Which dumps of each part did a run of the real DLL not give our heights? Usage: python cmp_runs.py <dump prefix> <parts> [<build id>]  (newest logs)"""
import sys, os, re, glob, collections
L = sorted(glob.glob(os.path.join(os.environ['LOCALAPPDATA'], 'FFXIChain', sys.argv[3] if len(sys.argv) > 3 else '*', 'd3d9bias*.log')), key=os.path.getmtime)[-40:]; logs = {}
# what each log says was drawn with our heights
for f in L:
    t = open(f, errors='replace').read(); o = re.findall(r"normal map (\w+) our heights '(.{0,8}?)\s*' (\d+x\d+), fit ([\d.]+) ([\d.]+)", t); e = re.findall(r"normal map (\w+) heights '(.*?)\s*' \S+", t)
    if o: logs[f] = (collections.Counter((n.strip(), s) for _, n, s, _, _ in o), o, e)
# the log that fits a part of the dumps best is taken as its run
for i in range(int(sys.argv[2])):
    D = collections.Counter()
    for x in os.listdir(sys.argv[1] + str(i)):
        m = re.match(r's1_\w{8}_(\d+x\d+)_\w+?_p\d+_m1_(.*)_\d+\.bin', x); D[m[2].strip(), m[1]] += 1
    b = min(logs, key=lambda f: sum((D - logs[f][0]).values()) + sum((logs[f][0] - D).values()), default=None)
    if b: print(i, os.path.basename(b), 'dumps', sum(D.values()), 'ours', sum(logs[b][0].values()), '| missing', dict(D - logs[b][0]), '| extra', dict(logs[b][0] - D), '| game heights', logs[b][2])
