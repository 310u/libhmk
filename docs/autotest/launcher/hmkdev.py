"""One interactive Codex session per Linux Git worktree. No hardware access."""
import fcntl
import os
from pathlib import Path
import signal
import subprocess
import sys

BRANCH = "feature/mochiko40he-autotest"
DOCS = "1e82077e40d795198c8590cd0af86fabc7b9804f"
MODES = {
    "auto": "進捗と現物を照合し、未完了のA3 Fix1レビュー、broker B0〜B4の順で進める。完了済みなら残課題と次案を報告する。",
    "review": "A3 Fix1のレビューと範囲内の修正・回帰試験だけを行う。brokerの実装に進まない。",
    "broker": "A3 Fix1の状態を確認し、必要なレビューを経てbroker B0〜B4の未完了分を進める。",
}


def git(*args):
    return subprocess.check_output(["git", *args], text=True).rstrip("\n")


def other_codex(root):
    # Best effort for pre-migration CLIs, not the mutual exclusion primitive.
    for proc in Path("/proc").glob("[0-9]*"):
        try:
            if proc.stat().st_uid != os.getuid():
                continue
            if (proc / "comm").read_bytes().rstrip(b"\n") != b"codex":
                continue
            cwd = (proc / "cwd").resolve(strict=True)
            if cwd != root and (root not in cwd.parents or
                                any((p / ".git").exists() for p in (cwd, *cwd.parents)
                                    if root in p.parents)):
                continue
            args = (proc / "cmdline").read_bytes().split(b"\0")
            if len(args) > 1 and args[1] in (b"app-server", b"exec-server"):
                continue
            return proc.name
        except (OSError, RuntimeError):
            continue
    return None


def main(args):
    if args == ["--help"]:
        print("hmkdev [auto|review|broker|status]")
        return 0
    mode = args[0] if args else "auto"
    if len(args) > 1 or mode not in (*MODES, "status"):
        return 2
    root = Path(git("rev-parse", "--show-toplevel")).resolve(strict=True)
    os.chdir(root)
    lock = Path(git("rev-parse", "--absolute-git-dir")) / "hmkdev.lock"
    with os.fdopen(os.open(lock, os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o600), "r+") as fd:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            print(f"BUSY {root}  既存のhmkdevセッションを確認してください。", file=sys.stderr)
            return 75
        pid = other_codex(root)
        if pid:
            print(f"BUSY {root}  Codex PID {pid} の終了後に再開してください。", file=sys.stderr)
            return 75
        if mode == "status":
            print(f"FREE {root}  {lock}")
            return 0
        if git("branch", "--show-current") != BRANCH:
            sys.exit(f"対象ブランチは {BRANCH} です。")
        for path in ("AGENTS.md", "docs/autotest/BROKER.md", "docs/autotest/PROGRESS.md"):
            git("cat-file", "-e", DOCS + ":" + path)
        prompt = f"""Mochiko40HE AutoTest 自律開発。今回のモードは {mode}。
{MODES[mode]}
実装先のAGENTS.mdを守り、git show {DOCS}:<path> で同じ指示書版の次の文書を読む。
AGENTS.md、docs/autotest/ の DEVELOPMENT.md、REVIEW.md、GOALS.md、PROGRESS.md、BROKER.md、
docs/Mochiko40HE_Phase3-C1.2_AutoTest_A3.md と docs/Mochiko40HE_Phase3-C1.2_AutoTest_A3_Fix1.md。
進捗は git rev-parse --git-path mochiko40he-autotest-progress.md の既存記録を保持して追記する。
既存差分を保護し、通常の判断、オフライン修正、検証、再レビューを継続する。
実機・USB列挙・doctor・sudo・配備・OS設定変更・Flash・Fix9・commit・pushは禁止。
進捗にある承認を再利用しない。hmkdevや別Codexを起動しない。日本語で結果と未検証事項を報告する。"""
        print(f"hmkdev {mode}  {root}", flush=True)
        # Keep the lock in the supervisor and pass it across exec as well.
        with subprocess.Popen(["codex", prompt], pass_fds=(fd.fileno(),)) as child:
            def forward(sig, frame):
                child.send_signal(sig)
            signal.signal(signal.SIGTERM, forward)
            signal.signal(signal.SIGHUP, forward)
            signal.signal(signal.SIGINT, lambda *_: None)  # foreground child receives Ctrl-C
            rc = child.wait()
            return rc if rc >= 0 else 128 - rc


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except (OSError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
