"""Groups the indexed textures that are one picture (same shape, small pictures alike in detail, whatever tint or size),
marks groups that a finished list already covers. Writes world/groups.csv: hash hd short w h group rep listed zones"""
import csv, glob, re, os, numpy as np, collections
U = {}; T = []; Z = collections.defaultdict(set)
for p in sorted(glob.glob('world/part_*.csv')):
    t = np.load(p[:-3] + 'npz')['t']
    for r in csv.DictReader(open(p, encoding='utf-8')):
        Z[r['hash']].add((r['dat'], r['label']))
        if r['hash'] not in U: U[r['hash']] = [r, len(T)]; T.append(t[int(r['k'])])
        elif r['hd'] and not U[r['hash']][0]['hd']: U[r['hash']][0]['hd'] = r['hd']
K = list(U); T = np.array(T).astype(np.float32); D = {}
# pictures the hand-made zone lists already cover
for zn in ('rulude', 'moghouse', 'sandoria', 'bastok', 'windurst'):
    for r in csv.DictReader(open(zn + '/list.csv')): D[r['hash'].upper().zfill(16)] = zn + ':' + r['name'].split()[-1]
# compare detail only: brightness with the average taken out and the contrast evened
lum = T @ np.array([.299, .587, .114], np.float32); f = lum.reshape(len(K), -1); sd = f.std(1); f = (f - f.mean(1, keepdims=True)) / np.maximum(sd, 1e-3)[:, None] / 32
col = T.reshape(len(K), -1, 3).mean(1); asp = np.array([np.log2(int(U[k][0]['w']) / int(U[k][0]['h'])) for k in K]); par = list(range(len(K)))
def find(i):
    while par[i] != i: par[i] = par[par[i]]; i = par[i]
    return i
size = np.array([int(U[k][0]['w']) * int(U[k][0]['h']) for k in K]); order = sorted(range(len(K)), key=lambda i: (K[i] not in D, -len(Z[K[i]]))); rep = []; R = np.zeros((0, 1024), np.float32); g = np.zeros(len(K), int)
for i in order:  # against representatives only, so groups don't chain away
    j = -1
    if rep and sd[i] > 1.5:
        c = R @ f[i]; ok = (c > .97) & (np.abs(asp[rep] - asp[i]) < .01) & (np.abs(col[rep] - col[i]).max(1) < 45); c = np.where(ok, c, 0); j = int(c.argmax()) if c.max() > 0 else -1
    if j < 0: rep.append(i); R = np.vstack([R, f[i][None]]); j = len(rep) - 1
    g[i] = j
w = csv.writer(open('world/groups.csv', 'w', newline='', encoding='utf-8')); w.writerow('hash hd short w h group rep listed zones'.split())
for i in order: r = U[K[i]][0]; w.writerow([K[i], r['hd'], r['short'], r['w'], r['h'], g[i], K[rep[g[i]]], D.get(K[rep[g[i]]], ''), '|'.join(sorted({l for _, l in Z[K[i]]}))])
L = [K[i] in D for i in rep]; print('textures', len(K), 'pictures', len(rep), 'already listed', sum(L), 'left to look at', len(rep) - sum(L), '| textures still to cover', sum(not L[g[i]] for i in range(len(K))))
print('without an HD version', sum(not U[k][0]['hd'] for k in K))
