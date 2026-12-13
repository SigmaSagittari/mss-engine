"""将无前缀旧根或 DOMROOT2/3 的零前缀根转换为 DOMROOT4。"""

import argparse
from pathlib import Path
import shutil


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("legacy", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source_ids = args.legacy.with_name(args.legacy.name + ".games")
    output_ids = args.output.with_name(args.output.name + ".games")

    created = []
    try:
        with args.legacy.open("rb") as source:
            magic = source.read(8)
            start, stride = 0, 96
            if magic == b"DOMROOT2":
                start, stride = 8, 97
            elif magic == b"DOMROOT3":
                if source.read(1) != b"\0":
                    parser.error("仅支持旧自然母图文件")
                start, stride = 9, 97
            size = args.legacy.stat().st_size - start
            if magic == b"DOMROOT4" or size <= 0 or size % stride:
                parser.error("输入须为完整的旧根文件")
            source.seek(start)
            count = size // stride
            if source_ids.exists():
                with source_ids.open("rb") as ids:
                    if ids.read(8) != b"DOMGAME1" or source_ids.stat().st_size != 32 + 16 * count:
                        parser.error("源对局 ID 未与旧根对齐，请先完成旧根的续跑恢复")
                    ids.seek(0)
                    with output_ids.open("xb") as target:
                        created.append(output_ids)
                        shutil.copyfileobj(ids, target)
            elif output_ids.exists():
                parser.error("输出路径已有源对局 ID 文件")
            with args.output.open("xb") as target:
                created.append(args.output)
                target.write(b"DOMROOT4\0")
                for index in range(count):
                    record = source.read(stride)
                    if len(record) != stride:
                        raise OSError("未完整读取旧根")
                    if stride == 97 and record[96]:
                        raise ValueError(f"第 {index} 个旧根含非零前缀，无法按新 Order 原样迁移")
                    target.write(record[:96] + bytes(1))
    except (OSError, ValueError, KeyboardInterrupt) as error:
        for path in reversed(created):
            path.unlink()
        parser.exit(1, f"{error}\n")
    print(f"roots={count} k=0")


if __name__ == "__main__":
    main()
