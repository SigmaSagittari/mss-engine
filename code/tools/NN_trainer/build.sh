#!/usr/bin/env bash
set -euo pipefail

here="$(cd -- "$(dirname -- "$0")" && pwd)"
root="$(cd -- "$here/../../.." && pwd)"
code="$root/code"
ort="$(cd -- "${ORT_DIR:?请指定 ONNX Runtime GPU 目录 ORT_DIR}" && pwd)"
arch=native
out="$root/bin_source/NN_trainer/nn_trainer"
ort_lib=(-L "$ort/lib" "-Wl,-rpath,$ort/lib" -lonnxruntime)
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        arch=x86-64
        out="$out.exe"
        ort_lib=("$ort/lib/onnxruntime.dll") ;;
esac
out="${NN_TRAINER:-$out}"
cuda_lib=(-lcudart)
if [[ -n "${CUDART_LIB:-}" ]]; then
    cuda_lib=("$CUDART_LIB")
    if [[ "$arch" == native ]]; then cuda_lib+=("-Wl,-rpath,$(dirname -- "$CUDART_LIB")"); fi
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
sources+=("$here"/*.cpp)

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
    "$cxx" "${flags[@]}" "-I$code" -isystem "$ort/include" -c "${sources[i]}" -o "$object" &
    pids+=("$!")
    if ((${#pids[@]} == jobs)); then wait_compilers; fi
done
wait_compilers
mkdir -p -- "$(dirname -- "$out")"
"$cxx" "${flags[@]}" "${objects[@]}" "${ort_lib[@]}" "${cuda_lib[@]}" -lz -o "$out"
echo "$out"
