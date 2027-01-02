# builds the HDZero test against the receiver's objects (after swrx/build.sh): hdzero.sh OUT; needs some 1 GB of memory to run
cd "$(dirname "$0")/../../swrx"; g++ -std=c++20 -O3 -march=native -ffast-math -Isrc ../dev/bench/hdzero.cpp hdzero/rx/fake.cpp hdzero/rx/synth.cpp build/obj/hd.o build/obj/hdz_*.o -pthread -o "$1" 2>&1 | grep -E 'error|undefined' | head
