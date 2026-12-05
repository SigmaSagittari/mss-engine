#!/usr/bin/env bash
set -euo pipefail
here="$(cd -- "$(dirname -- "$0")" && pwd)"
cd -- "$here/../../../.."

shopt -s globstar nullglob
sources=(code/{core,game,algo}/**/*.cpp "$here/sampler_v1.cpp")
mkdir -p build-linux
"${CXX:-g++}" -std=gnu++20 -O3 -march=x86-64 -fomit-frame-pointer -pthread -Wall -Wextra -pedantic -Werror -Icode "${sources[@]}" -lz -o build-linux/sampler_v1
