import os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
dirv = os.environ['VOICE']
lines = [l.rstrip('\n') for l in open(sys.argv[1], encoding='latin1') if l.strip()]
def run(line):
    a = line.encode('latin1')
    o = subprocess.run([os.environ.get('ORACLE','./oracle'), '-n', '-d', dirv, '-o', '/dev/null', '-p', '/dev/stdout', a], capture_output=True, timeout=60)
    m = subprocess.run([os.environ.get('PVPHON','./pvphon'), '-d', dirv, a], capture_output=True, timeout=60)
    return line, o.stdout, m.stdout, o.returncode, m.returncode
bad = 0
with ThreadPoolExecutor(8) as ex:
    for line, o, m, orc, mrc in ex.map(run, lines):
        if o != m or orc != 0:
            bad += 1
            if bad <= 15: print('MISMATCH', repr(line), orc, mrc); print('  O:', o[:400]); print('  M:', m[:400])
print('%d/%d match' % (len(lines) - bad, len(lines)))
