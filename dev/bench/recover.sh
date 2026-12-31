# builds the test against the receiver's objects (after swrx/build.sh): recover.sh OUT
cd "$(dirname "$0")/../../swrx"; D=dsp; g++ -std=c++20 -O3 -march=native -fno-math-errno -Isrc -I$D ../dev/bench/recover.cpp $(ls build/obj/*.o | grep -v 'main.o\|web.o\|view.o') -pthread -o "$1" 2>&1 | grep -E 'error|undefined' | head
