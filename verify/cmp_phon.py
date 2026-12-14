import os, subprocess, sys
dirv = os.environ['VOICE']
bad = 0; tot = 0
for line in open(sys.argv[1], encoding='latin1'):
    line = line.rstrip('\n')
    if not line: continue
    tot += 1
    o = subprocess.run([os.environ.get('ORACLE','./oracle'), '-n', '-d', dirv, '-o', '/dev/null', '-p', '/dev/stdout', line], capture_output=True).stdout
    m = subprocess.run([os.environ.get('PVPHON','./pvphon'), '-d', dirv, line], capture_output=True).stdout
    if o != m:
        bad += 1
        print('MISMATCH:', repr(line)); print('  oracle:', o); print('  mine  :', m)
print('%d/%d match' % (tot - bad, tot))
