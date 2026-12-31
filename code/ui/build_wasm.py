"""构建单线程网页版，或用 --publish 发布到 origin/gh-pages。"""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time


def git(cwd, *args, env=None):
    return subprocess.run(["git", *args], cwd=cwd, env=env, check=True, timeout=90,
                          encoding="utf-8", stdout=subprocess.PIPE).stdout.strip()


def build(code, output):
    ui = code / "ui"
    compiler = shutil.which("em++") or "D:/codeenvset/emsdk/upstream/emscripten/em++.exe"
    sources = [p for folder in ("core", "game", "algo") for p in sorted((code / folder).rglob("*.cpp"))]
    sources.extend(ui / "internal" / name for name in ("json.cpp", "codec.cpp", "review.cpp", "session.cpp", "session_data.cpp", "task_manager.cpp"))
    sources.append(ui / "wasm_entry.cpp")
    output.mkdir(parents=True, exist_ok=True)
    subprocess.run([
        compiler, "-std=c++20", "-O2", "-I", str(code), *map(str, sources), "--no-entry",
        "-sMODULARIZE=1", "-sEXPORT_NAME=createMss", "-sALLOW_MEMORY_GROWTH=1",
        "-sEXPORTED_FUNCTIONS=_malloc,_free,_session_create,_session_handle,_session_resume,_session_load_model",
        "-sEXPORTED_RUNTIME_METHODS=ccall,UTF8ToString,HEAPU8",
        "-o", str(output / "mss.js")
    ], check=True)


def package(web, output):
    timestamp = str(int(time.time()))
    references = re.compile(r'"((?:\./)?[\w-]+\.(?:js|css|bin))"')
    for file in web.iterdir():
        if not file.is_file() or file.name in ("mss.js", "mss.wasm", "timestamp.json"):
            continue
        target = output / file.name
        if file.suffix in (".html", ".js"):
            text = references.sub(r'"\1?t=' + timestamp + '"', file.read_text(encoding="utf-8"))
            target.write_text(text, encoding="utf-8", newline="\n")
        else:
            shutil.copyfile(file, target)
    (output / "timestamp.json").write_bytes(timestamp.encode("ascii"))
    (output / ".nojekyll").touch()


def publish(repository, output, checkout):
    files = sorted(file for file in output.rglob("*") if file.is_file())
    local_path = re.compile(rb"(?i)[a-z]:[\\/]+users[\\/]+")
    for file in files:
        if local_path.search(file.read_bytes()):
            raise SystemExit(f"{file.name} 含本机用户目录，发布已停止。")

    remote = git(repository, "remote", "get-url", "--push", "origin")
    git(checkout.parent, "clone", "--quiet", "--depth=1", "--single-branch", "--branch", "gh-pages",
        "--no-tags", "--", remote, str(checkout))
    git(checkout, "config", "core.autocrlf", "false")
    name, email = git(checkout, "log", "-1", "--format=%an%n%ae").splitlines()
    if not email.endswith("@users.noreply.github.com"):
        raise SystemExit("gh-pages 最新提交未使用 GitHub noreply 邮箱。")
    for entry in checkout.iterdir():
        if entry.name == ".git":
            continue
        if entry.is_dir():
            shutil.rmtree(entry)
        else:
            entry.unlink()
    for file in files:
        target = checkout / file.relative_to(output)
        target.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(file, target)
    git(checkout, "add", "--all")
    if not git(checkout, "status", "--porcelain"):
        print("网页发布文件相同，gh-pages 已是最新版。")
        return
    identity = os.environ | {"GIT_AUTHOR_NAME": name, "GIT_AUTHOR_EMAIL": email,
                             "GIT_COMMITTER_NAME": name, "GIT_COMMITTER_EMAIL": email}
    git(checkout, "commit", "--quiet", "-m", "Publish MSS WebAssembly site", env=identity)
    git(checkout, "push", "origin", "HEAD:refs/heads/gh-pages")
    print("已推送 gh-pages " + git(checkout, "rev-parse", "--short", "HEAD"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, nargs="?")
    parser.add_argument("--publish", action="store_true")
    args = parser.parse_args()
    if args.output is not None and args.publish:
        parser.error("请指定构建目录，或使用 --publish。")
    code = Path(__file__).resolve().parents[1]
    if args.publish:
        with tempfile.TemporaryDirectory(prefix="mss-wasm-publish-") as directory:
            staging = Path(directory)
            output = staging / "site"
            build(code, output)
            package(code / "ui/web", output)
            publish(code.parent, output, staging / "gh-pages")
    else:
        build(code, args.output.resolve() if args.output else code / "ui/web")


if __name__ == "__main__":
    main()
