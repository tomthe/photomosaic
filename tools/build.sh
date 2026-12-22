#!/bin/sh
# Builds the desktop harness.
cd "$(dirname "$0")" && mkdir -p build && ${CXX:-g++} -O3 -march=native -std=c++17 -Wall -Wextra -o build/mosaic_cli mosaic_cli.cpp ../app/src/main/cpp/engine.cpp ../app/src/main/cpp/layout*.cpp ../app/src/main/cpp/imaging.cpp ../app/src/main/cpp/store.cpp -pthread
