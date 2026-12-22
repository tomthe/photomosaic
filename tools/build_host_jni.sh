#!/bin/sh
# Builds the JNI library for this computer so that the unit tests can run the real engine.
cd "$(dirname "$0")" && mkdir -p build
JH=${JAVA_HOME:-$(dirname "$(dirname "$(readlink -f "$(command -v javac)")")")}
${CXX:-g++} -O3 -march=native -std=c++17 -shared -fPIC -I"$JH/include" -I"$JH/include/linux" -o build/libmosaic.so ../app/src/main/cpp/*.cpp -pthread
