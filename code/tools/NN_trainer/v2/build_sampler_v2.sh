#!/usr/bin/env bash
set -euo pipefail
here="$(cd -- "$(dirname -- "$0")" && pwd)"
root="$(cd -- "$here/../../../.." && pwd)"
code="$root/code"
out="$root/build-linux/sampler_v2"
ort_dir="${ORT_DIR:-}"
jobs="${JOBS:-$(nproc)}"
if (( jobs > 8 )); then jobs=8; fi
while (($#)); do
    case "$1" in
        --ort-dir) ort_dir="$2"; shift 2 ;;
        --jobs) jobs="$2"; shift 2 ;;
        --help) echo 'build_sampler_v2.sh [--ort-dir DIR] [--jobs N]'; exit 0 ;;
        *) echo "未知构建参数 $1" >&2; exit 2 ;;
    esac
done
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || { echo '--jobs 须为正整数' >&2; exit 2; }
if [[ -z "$ort_dir" ]]; then
    for candidate in "$here"/onnxruntime-linux-*-gpu-* "$here"/.deps/onnxruntime-linux-*-gpu-* "${CONDA_PREFIX:-}/"; do
        if [[ -f "$candidate/include/onnxruntime_cxx_api.h" && -f "$candidate/lib/libonnxruntime.so" ]]; then
            ort_dir="$candidate"
            break
        fi
    done
fi
if [[ ! -f "$ort_dir/include/onnxruntime_cxx_api.h" || ! -f "$ort_dir/lib/libonnxruntime.so" ||
      ! -f "$ort_dir/lib/libonnxruntime_providers_cuda.so" ]]; then
    echo '请用 --ort-dir 或 ORT_DIR 指向 ONNX Runtime GPU 解压目录' >&2
    exit 2
fi
ort_dir="$(cd -- "$ort_dir" && pwd)"
mkdir -p -- "$out/sampler-objects"
cxx="${CXX:-g++}"
cuda_runtime=(-lcudart)
if [[ -n "${CUDART_LIB:-}" ]]; then
    cuda_runtime=("$CUDART_LIB" "-Wl,-rpath,$(dirname -- "$CUDART_LIB")")
else
    IFS=: read -r -a cuda_dirs <<< "${CUDA_LIB_DIRS:-}:${LD_LIBRARY_PATH:-}"
    for directory in "${cuda_dirs[@]}" "${CUDA_HOME:-}/lib64" "${CUDA_HOME:-}/lib" \
        "${VIRTUAL_ENV:-}"/lib/python*/site-packages/nvidia/cuda_runtime/lib \
        "${CONDA_PREFIX:-}"/lib/python*/site-packages/nvidia/cuda_runtime/lib; do
        if [[ -z "$directory" ]]; then continue; fi
        for soname in libcudart.so libcudart.so.12 libcudart.so.13; do
            if [[ -f "$directory/$soname" ]]; then
                cuda_runtime=("$directory/$soname" "-Wl,-rpath,$directory")
                break 2
            fi
        done
    done
fi
flags=(-std=gnu++20 -O3 -march=x86-64 -fomit-frame-pointer -Wall -Wextra -pedantic -Werror -pthread
       "-I$code" -isystem "$ort_dir/include")
mapfile -d '' sources < <(find "$code/core" "$code/game" "$code/algo" -name '*.cpp' -print0 | sort -z)
sources+=("$here/teacher.cpp" "$here/network.cpp" "$here/sampler_v2.cpp")
objects=() pids=()
wait_compilers() {
    local pid failed=0
    for pid in "${pids[@]}"; do wait "$pid" || failed=1; done
    pids=()
    return "$failed"
}
for source in "${sources[@]}"; do
    name="${source#"$code/"}"
    if [[ "$name" == "$source" ]]; then name="${source##*/}"; fi
    object="$out/sampler-objects/${name//\//__}.o"
    objects+=("$object")
    "$cxx" "${flags[@]}" -c "$source" -o "$object" &
    pids+=("$!")
    if ((${#pids[@]} >= jobs)); then wait_compilers; fi
done
wait_compilers
"$cxx" -pthread "${objects[@]}" "-L$ort_dir/lib" "-Wl,-rpath,$ort_dir/lib" -lonnxruntime "${cuda_runtime[@]}" -lz -o "$out/sampler_v2.part"
mv -f -- "$out/sampler_v2.part" "$out/sampler_v2"
printf '%s\n' "$ort_dir" > "$out/ort-dir"
printf '%s\n' "$out/sampler_v2"

