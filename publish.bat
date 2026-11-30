@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "PATH=D:\codeenvset\git\Git\cmd;D:\codeenvset\emsdk\upstream\emscripten;D:\codeenvset\nodejs;%PATH%"
set "EM_CONFIG=D:\codeenvset\emsdk\.emscripten"
"D:\codeenvset\python3\python.exe" -c "import sys; from pathlib import Path; script = Path(sys.argv[1]); exec(script.read_text(encoding='utf-8').split('\n# PYTHON PUBLISH\n', 1)[1])" "%~f0"
set "MSS_PUBLISH_EXIT=%ERRORLEVEL%"
pause
exit /b %MSS_PUBLISH_EXIT%

# PYTHON PUBLISH
import msvcrt
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def git(repository, *args, capture=False):
    return subprocess.run(
        ["git", *args], cwd=repository, check=True, timeout=90, encoding="utf-8",
        stdout=subprocess.PIPE if capture else None,
    ).stdout


def publish(repository):
    if git(repository, "branch", "--show-current", capture=True).strip() != "main":
        raise SystemExit("请在 main 分支运行发布脚本。")

    remote = git(repository, "remote", "get-url", "--push", "origin", capture=True).strip()
    changes = git(repository, "-c", "core.quotePath=false", "status", "--short",
                  "--untracked-files=all", capture=True)
    if changes:
        print(changes, end="", flush=True)
        if git(repository, "ls-files", "--unmerged", capture=True):
            raise SystemExit("请先解决 Git 合并冲突。")
        message = input("请输入 Git 提交说明\n").strip()
        if not message:
            raise SystemExit("提交说明为空，发布已取消。")
        git(repository, "add", "--all")
        git(repository, "commit", "-m", message)

    revision = git(repository, "rev-parse", "HEAD", capture=True).strip()
    print("正在推送源码到 origin/main。", flush=True)
    git(repository, "push", "--no-follow-tags", "origin", f"{revision}:refs/heads/main")

    print("正在编译 Wasm 并发布到 origin/gh-pages。", flush=True)
    # 从刚推送的提交编译，发布期间可以继续编辑工作目录。
    with tempfile.TemporaryDirectory(prefix="mss-release-") as directory:
        staging = Path(directory)
        archive = staging / "source.zip"
        checkout = staging / "source"
        git(repository, "archive", "--format=zip", "--output", str(archive), revision)
        shutil.unpack_archive(archive, checkout)
        git(checkout, "init", "--quiet")
        git(checkout, "remote", "add", "origin", remote)
        subprocess.run([sys.executable, str(checkout / "code" / "ui" / "build_wasm.py"), "--publish"],
                       cwd=checkout, check=True, timeout=600)
    print("发布完成。")


repository = Path(sys.argv[1]).resolve().parent
try:
    git_dir = git(repository, "rev-parse", "--path-format=absolute", "--git-common-dir", capture=True)
    with (Path(git_dir.strip()) / "mss-publish.lock").open("ab") as lock:
        try:
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError:
            raise SystemExit("已有发布正在运行。") from None
        publish(repository)
except subprocess.CalledProcessError as error:
    print(f"发布中止，命令退出码为 {error.returncode}。", file=sys.stderr)
    raise SystemExit(error.returncode) from None
except subprocess.TimeoutExpired as error:
    raise SystemExit(f"发布中止，命令运行超过 {error.timeout} 秒。") from None
except (EOFError, KeyboardInterrupt):
    raise SystemExit("发布已取消。") from None
