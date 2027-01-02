#!/usr/bin/env python3
"""fuzz.py IMAGE [N] [FIRST]: N random requests and disturbances of op 17 in the model, in parallel. Lists every case with a wrong sample, a model fault, a
negative lead or an unclean end. slow: register accesses as slow as the notes give for the real chip (150 ns), or slower."""
import collections, concurrent.futures as c, os, random, re, subprocess, sys
D = os.path.dirname(os.path.abspath(__file__)); I = os.path.abspath(sys.argv[1]); N = int(sys.argv[2]) if len(sys.argv) > 2 else 400; F = int(sys.argv[3]) if len(sys.argv) > 3 else 0
LAY = [[(140, 735), (104, 106), (112, 117)], [(104, 707)], [(300, 735), (104, 180), (184, 186), (190, 290)]]      # order() in sim.c
def one(i):
    R = random.Random(i); a = dict(total=128 * R.randint(1, 400), v0=R.randint(0, 77000), order=R.choice([0, 1, 2]), fs=round(R.uniform(20, 26.5), 2), batch=R.choice([1, 2, 4, 8, 16]), over=R.choice([0, 1]), win=R.choice([320, 350, 400, 450]), limit_ms=R.choice([1, 5, 20, 1000]), host_us=R.choice([20, 100, 1000]), thr=33)
    lay = LAY[a['order']]; v = (a['v0'] + 35) % sum(128 * (z - b + 1) for b, z in lay)       # as the host: not with less than 2100 words of a run left
    for b, z in lay:
        if v < 128 * (z - b + 1): break
        v -= 128 * (z - b + 1)
    if 128 * (z - b + 1) - v < 2100: a['v0'] = 1000
    if R.random() < .5: a['halt_at'] = R.choice([R.randint(1, 1200), R.randint(1000, 60000)])
    if R.random() < .5: a.update(slow_at=R.randint(1000, 50000), slow_for=R.choice([50, 400, 3000]), slow_send=R.choice([2, 5, 50, 400]))
    if R.random() < .5: a.update(rd=R.choice([100, 150, 200]), wr=R.choice([25, 50, 100]), make=R.choice([1.0, 1.05, 1.1, 1.16]))
    t = subprocess.run([D + '/sim', I, 'op=17'] + ['%s=%s' % k for k in a.items()], capture_output=True, text=True).stdout
    g = lambda p: (lambda m: int(m[1]) if m else None)(re.search(p, t))
    return a, {l.split(': ', 1)[1].split('(')[0] for l in t.splitlines() if 'FAULT' in l}, g(r'right, (\d+) wrong'), g(r'clean (\d)'), g(r'least lead (-?\d+)'), g(r'stalls (\d+)'), g(r'status (\d+)')
k = collections.Counter(); bad = 0
with c.ThreadPoolExecutor(8) as ex:
    for a, f, w, cl, ld, st, s in ex.map(one, range(F, F + N)):
        x = bool(f or w or cl != 1 or ld < 0); bad += x; k['stalled' if st else 'no stall'] += 1
        if x: print('BAD', ' '.join('%s=%s' % v for v in a.items()), '|', f or '', 'wrong', w, 'clean', cl, 'lead', ld, 'stalls', st, 'status', s)
print('%d of %d bad; %s' % (bad, N, dict(k))); sys.exit(bad > 0)
