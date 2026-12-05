#!/usr/bin/env bash
set -euo pipefail
here="$(cd -- "$(dirname -- "$0")" && pwd)"
root="$(cd -- "$here/../../../.." && pwd)"
code="$root/code"
out="$root/build-linux/sampler_v2"
sampler="$out/sampler_v2"
cd -- "$here"
ort_dir="${ORT_DIR:-}"
args=(--backend trt --excluded "$here/../common/excluded_seeds.txt")
while (($#)); do
    case "$1" in
        --ort-dir) ort_dir="$2"; shift 2 ;;
        *) args+=("$1"); shift ;;
    esac
done
if [[ -z "$ort_dir" && -f "$out/ort-dir" ]]; then ort_dir="$(<"$out/ort-dir")"; fi
if [[ -n "$ort_dir" ]]; then ort_dir="$(cd -- "$ort_dir" && pwd)"; fi
if [[ ! -x "$sampler" || sampler_v2.cpp -nt "$sampler" || build_sampler_v2.sh -nt "$sampler" ||
      teacher.cpp -nt "$sampler" || teacher.h -nt "$sampler" ||
      network.cpp -nt "$sampler" || network.h -nt "$sampler" ||
      -n "$(find "$here/../common" "$code/core" "$code/game" "$code/algo" -type f \( -name '*.cpp' -o -name '*.h' \) -newer "$sampler" -print -quit)" ||
      ( -n "$ort_dir" && ( ! -f "$out/ort-dir" || "$(<"$out/ort-dir")" != "$ort_dir" ) ) ]]; then
    ORT_DIR="$ort_dir" bash "$here/build_sampler_v2.sh"
fi
if [[ -z "$ort_dir" && -f "$out/ort-dir" ]]; then ort_dir="$(<"$out/ort-dir")"; fi
libraries="${ort_dir:+$ort_dir/lib}"
if [[ -n "${CUDA_LIB_DIRS:-}" ]]; then libraries="${libraries:+$libraries:}$CUDA_LIB_DIRS"; fi
if [[ -n "${TRT_LIB_DIR:-}" ]]; then libraries="${libraries:+$libraries:}$TRT_LIB_DIR"; fi
for environment in "${VIRTUAL_ENV:-}" "${CONDA_PREFIX:-}"; do
    if [[ -z "$environment" ]]; then continue; fi
    for library in "$environment"/lib/python*/site-packages/nvidia/*/lib \
                   "$environment"/lib/python*/site-packages/torch/lib \
                   "$environment"/lib/python*/site-packages/tensorrt_libs; do
        if [[ -d "$library" ]]; then libraries="${libraries:+$libraries:}$library"; fi
    done
done
export LD_LIBRARY_PATH="$libraries${libraries:+${LD_LIBRARY_PATH:+:}}${LD_LIBRARY_PATH:-}"
exec "$sampler" "${args[@]}"

