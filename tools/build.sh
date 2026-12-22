#!/bin/sh
# Builds the engine for this computer: the desktop harness mosaic_cli and libmosaic.so, with which the unit tests
# run the real engine. OUT, CXX and FLAGS can be overridden.
cd "$(dirname "$0")" || exit 1
OUT=${OUT:-build}; CXX=${CXX:-g++}; FLAGS=${FLAGS:--O3 -march=native}; mkdir -p "$OUT/obj"
JH=${JAVA_HOME:-$(dirname "$(dirname "$(readlink -f "$(command -v javac)")")")}
ls ../app/src/main/cpp/*.cpp mosaic_cli.cpp |
    xargs -P "$(nproc)" -I{} sh -c "$CXX $FLAGS -std=c++17 -fPIC -Wall -Wextra -I'$JH/include' -I'$JH/include/linux' -c {} -o $OUT/obj/\$(basename {} .cpp).o" || exit 1
$CXX $FLAGS -o "$OUT/mosaic_cli" $(ls "$OUT"/obj/*.o | grep -v /jni.o) -pthread &&
    $CXX $FLAGS -shared -o "$OUT/libmosaic.so" $(ls "$OUT"/obj/*.o | grep -v /mosaic_cli.o) -pthread
