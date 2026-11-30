#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"

shopt -s globstar nullglob
sources=(code/{core,game,algo}/**/*.cpp code/tools/sample_thrp_root.cpp)
mkdir -p build-linux
"${CXX:-g++}" -std=gnu++20 -O3 -march=native -pthread -Wall -Wextra -pedantic -Icode "${sources[@]}" -o build-linux/sample_thrp_root
