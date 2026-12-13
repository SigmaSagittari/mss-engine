#!/usr/bin/env bash
set -euo pipefail

here="$(cd -- "$(dirname -- "$0")" && pwd)"
root="$(cd -- "$here/../../.." && pwd)"
code="$root/code"
out="$root/bin_source/DOMSampler/dom_sampler"
arch=native
windows=false
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) windows=true; arch=x86-64; out="$out.exe" ;;
esac
out="${DOM_SAMPLER:-$out}"
if [[ $# -gt 1 || (${1:-} != "" && ${1:-} != --cpu) ]]; then
    echo 'build.sh [--cpu]' >&2
    exit 2
fi

cxx="${CXX:-g++}"
jobs="${JOBS:-$(nproc)}"
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || { echo 'JOBS 须为正整数' >&2; exit 2; }
if ((jobs > 8)); then jobs=8; fi
flags=(-std=gnu++20 -O3 "-march=$arch" -fomit-frame-pointer -Wall -Wextra -pedantic -Werror -pthread)
if "$cxx" -Werror -Wmaybe-uninitialized -x c++ -fsyntax-only /dev/null >/dev/null 2>&1; then
    flags+=(-Wno-maybe-uninitialized)
fi
mapfile -d '' sources < <(find "$code/core" "$code/game" "$code/algo" -name '*.cpp' -print0 | sort -z)
sources+=("$here/main.cpp" "$here/files.cpp" "$here/sample_dom.cpp" "$here/train_data.cpp")
libs=()
if [[ ${1:-} != --cpu ]]; then
    ort="$(cd -- "${ORT_DIR:?请指定 ONNX Runtime GPU 目录 ORT_DIR}" && pwd)"
    flags+=(-DMSS_DOM_ROOTS -isystem "$ort/include")
    sources+=("$here/sample_roots.cpp" "$code/tools/NN_trainer/"{game_play,infer_reservoir,parallel_game_runner}.cpp)
    libs=(-L "$ort/lib" "-Wl,-rpath,$ort/lib" -lonnxruntime)
    if $windows; then libs=("$ort/lib/onnxruntime.dll"); fi
    if [[ -n ${CUDART_LIB:-} ]]; then
        libs+=("$CUDART_LIB")
        if ! $windows; then libs+=("-Wl,-rpath,$(dirname -- "$CUDART_LIB")"); fi
    else
        libs+=(-lcudart)
    fi
fi

objects=() pids=()
scratch="$(mktemp -d)"
cleanup() {
    if ((${#objects[@]})); then rm -f -- "${objects[@]}"; fi
    rmdir -- "$scratch"
}
trap cleanup EXIT
wait_compilers() {
    local pid failed=0
    for pid in "${pids[@]}"; do wait "$pid" || failed=1; done
    pids=()
    return "$failed"
}
for i in "${!sources[@]}"; do
    object="$scratch/$i.o"
    objects+=("$object")
    "$cxx" "${flags[@]}" "-I$code" -c "${sources[i]}" -o "$object" &
    pids+=("$!")
    if ((${#pids[@]} == jobs)); then wait_compilers; fi
done
wait_compilers
mkdir -p -- "$(dirname -- "$out")"
"$cxx" "${flags[@]}" "${objects[@]}" "${libs[@]}" -o "$out"
echo "$out"
