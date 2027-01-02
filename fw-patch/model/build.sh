#!/bin/bash
# build.sh: the model, against the unicorn that the venv of make verify brings
cd "$(dirname "$0")"; U=$(readlink -f ../venv/lib/python3*/site-packages/unicorn)
gcc -O2 -w -I$U/include sim.c -o sim -L$U/lib -l:libunicorn.so.2 -Wl,-rpath,$U/lib -lm
