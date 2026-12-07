#!/usr/bin/env bash
set -euo pipefail

here="$(cd -- "$(dirname -- "$0")" && pwd)"
root="$(cd -- "$here/../../.." && pwd)"
trainer="$root/bin_source/NN_trainer/nn_trainer"
if [[ -f "$trainer.exe" ]]; then trainer="$trainer.exe"; fi
trainer="${NN_TRAINER:-$trainer}"
python="${PYTHON:-python}"
native=()
train_args=()
out_dir= name=
while (($#)); do
    case "$1" in
        --teacher|--games|--val-games|--per-game|--backend|--device|--batch-size|--reservoir|--trt-cache|--workers)
            native+=("$1" "${2:?缺少选项值}")
            shift 2 ;;
        --width|--blocks|--epochs|--lr|--warm-start)
            train_args+=("$1" "${2:?缺少选项值}")
            shift 2 ;;
        --train-batch-size)
            train_args+=(--batch-size "${2:?缺少选项值}")
            shift 2 ;;
        --out-dir) out_dir="${2:?缺少输出目录}"; shift 2 ;;
        --name) name="${2:?缺少模型名称}"; shift 2 ;;
        --help)
            echo 'distill.sh --teacher FILE --games N --val-games N --out-dir DIR --name NAME [--warm-start PT] [--width N] [--blocks N] [--epochs N] [--lr F]'
            exit 0 ;;
        *) echo "未知蒸馏选项 $1" >&2; exit 2 ;;
    esac
done
if [[ -z "$out_dir" || -z "$name" ]]; then
    echo '请指定 --out-dir 和 --name' >&2
    exit 2
fi

sample_dir="$(mktemp -d)"
cleanup() {
    rm -f -- "$sample_dir/train.bin" "$sample_dir/validation.bin"
    rmdir -- "$sample_dir"
}
trap cleanup EXIT
"$trainer" distill-collect "${native[@]}" --sample-dir "$sample_dir"
"$python" "$here/train/distill.py" --sample-dir "$sample_dir" --out-dir "$out_dir" --name "$name" "${train_args[@]}"
