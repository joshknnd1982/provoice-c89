#!/usr/bin/env python3
"""Generate tests/vectors.txt by running the ORIGINAL engine in the oracle.

usage: gen_vectors.py ORACLE ORIGINAL_DIR CASES_FILE OUT
CASES_FILE lines: "pitch speed volume soft<TAB>text" (latin-1); -1 = default.
"""
import subprocess, sys, os, zlib, tempfile
from concurrent.futures import ThreadPoolExecutor
oracle, odir, cases, out = sys.argv[1:5]
items = []
for line in open(cases, encoding='latin1'):
    line = line.rstrip('\n')
    if not line: continue
    opts, text = line.split('\t', 1)
    items.append((opts.split(), text))
def run(it):
    (p, s, v, soft), text = it
    fd, raw = tempfile.mkstemp(); os.close(fd)
    fd, ph = tempfile.mkstemp(); os.close(fd)
    args = [oracle, '-d', odir, '-o', raw, '-p', ph]
    if p != '-1': args += ['-pitch', p]
    if s != '-1': args += ['-speed', s]
    if v != '-1': args += ['-vol', v]
    env = dict(os.environ)
    if soft == '1': env['NOHWVOL'] = '1'
    r = subprocess.run(args + [text.encode('latin1')], capture_output=True, env=env, timeout=600)
    pcm = open(raw, 'rb').read(); phon = open(ph, 'rb').read()
    os.unlink(raw); os.unlink(ph)
    fault = 1 if r.returncode == 99 else 0
    if r.returncode not in (0, 99): raise SystemExit('oracle failed on %r' % text)
    return '%s %s %s %s\t%08x\t%08x\t%d\t%d\t%s' % (p, s, v, soft, zlib.crc32(phon), zlib.crc32(pcm), len(pcm), fault, text.encode('latin1').hex())
with ThreadPoolExecutor(8) as ex:
    res = list(ex.map(run, items))
with open(out, 'w') as f:
    f.write('# pitch speed volume soft_volume <TAB> crc32(phonetics) <TAB> crc32(pcm) <TAB> pcm_bytes <TAB> engine_fault <TAB> hex(text)\n')
    f.write('# generated from the original FB_SPCH.DLL/FB_NGN.EXE/FB_11K8.DLL by verify/gen_vectors.py\n')
    for r in res: f.write(r + '\n')
print(len(res), 'vectors')
