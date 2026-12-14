import os, subprocess, sys, os, hashlib
from concurrent.futures import ThreadPoolExecutor
dirv = os.environ['VOICE']
args = sys.argv[2:]
lines = [l.rstrip('\n') for l in open(sys.argv[1], encoding='latin1') if l.strip()]
env = dict(os.environ)
soft = '-soft' in args
oargs = [a for a in args if a != '-soft']
if soft: env['NOHWVOL'] = '1'
def run(item):
    k, line = item
    a = line.encode('latin1')
    o1, o2 = '/tmp/cmp_o_%d.raw' % k, '/tmp/cmp_m_%d.raw' % k
    r1 = subprocess.run([os.environ.get('ORACLE','./oracle'), '-d', dirv, '-o', o1] + oargs + [a], capture_output=True, timeout=300, env=env)
    r2 = subprocess.run([os.environ.get('PVSAY','./pvsay_raw'), '-d', dirv, '-o', o2] + args + [a], capture_output=True, timeout=300)
    A = open(o1, 'rb').read(); B = open(o2, 'rb').read()
    os.unlink(o1); os.unlink(o2)
    first = next((i for i in range(min(len(A), len(B))) if A[i] != B[i]), None)
    return line, len(A), len(B), A == B, first, r1.returncode, r1.stderr.decode()[-300:]
bad = 0; total = 0
with ThreadPoolExecutor(8) as ex:
    for line, la, lb, ok, first, rc, err in ex.map(run, enumerate(lines)):
        total += la
        if not ok or rc:
            bad += 1
            if bad <= 10: print('MISMATCH %r oracle=%d mine=%d first_diff=%s rc=%d %s' % (line, la, lb, first, rc, err.strip()))
print('%d/%d identical, %d bytes compared' % (len(lines) - bad, len(lines), total))
