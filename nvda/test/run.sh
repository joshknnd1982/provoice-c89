#!/bin/sh
# Test the NVDA driver on Linux against stand-in NVDA modules (test/fakenvda):
# builds the DLL source as a shared library and loads it as lib/x64/provoice.dll.
set -e
cd "$(dirname "$0")"
rm -rf build && mkdir -p build/provoice/lib/x64
cp ../addon/synthDrivers/provoice/__init__.py build/provoice/
gcc -std=c89 -pedantic -Wall -O2 -shared -fPIC -I../../include -I../../src \
    -o build/provoice/lib/x64/provoice.dll ../dll/pvdll.c ../../src/pv_*.c
python3 test_driver.py
python3 stress.py
