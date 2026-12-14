#!/bin/sh
# Check the library with a 32-bit 'long', as on Windows (32- and 64-bit),
# on a host where long is 64-bit: copies the sources, rewrites long as int,
# and runs the test vectors with UndefinedBehaviorSanitizer and
# AddressSanitizer, then optimised without them.  Run from the top directory.
set -e
T=$(mktemp -d)
cp -r src include tests "$T"/
cd "$T"
for f in src/*.c src/*.h include/*.h tests/check_vectors.c; do
    perl -pi -e 's/\bunsigned long\b/unsigned int/g; s/\blong\b/int/g;
                 s/\b(0x[0-9A-Fa-f]+|\d+)UL\b/$1U/g; s/\b(0x[0-9A-Fa-f]+|\d+)L\b/$1/g' "$f"
done
perl -pi -e 's/%(0?\d*)l([uxd])/%$1$2/g' tests/check_vectors.c
# GCC defines left shifts of negative values, which the engine relies on
gcc -O1 -g -fsanitize=undefined,address -fno-sanitize=shift-base -fno-sanitize-recover=undefined \
    -Iinclude -Isrc -o cv tests/check_vectors.c src/pv_*.c
ASAN_OPTIONS=detect_leaks=0 ./cv tests/vectors.txt
gcc -O2 -Iinclude -Isrc -o cv2 tests/check_vectors.c src/pv_*.c
./cv2 tests/vectors.txt
cd /; rm -rf "$T"
