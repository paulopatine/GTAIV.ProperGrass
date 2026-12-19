#!/bin/sh
# Builds and runs the automated tests (needs g++-mingw-w64-i686; on Linux also wine32).
#   tests/run.sh                         unit tests
#   tests/run.sh path/to/GTAIV.exe ...   unit tests + version detection on each executable
set -e
cd "$(dirname "$0")/.."
mkdir -p build
# linked at a fixed base away from 0x400000, so the game's executable can be mapped at its own base
"${CXX:-i686-w64-mingw32-g++}" -std=c++17 -O2 -mstackrealign -Wno-multichar -static -Wl,--image-base,0x10000000 -Wl,--disable-dynamicbase -o build/unit_tests.exe tests/unit_tests.cpp
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) exec build/unit_tests.exe "$@" ;;
    *) WINEDEBUG=-all WINEPREFIX="${WINEPREFIX:-$PWD/build/wine}" exec wine build/unit_tests.exe "$@" ;;
esac
