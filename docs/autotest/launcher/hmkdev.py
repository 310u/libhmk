"""One interactive Codex session per Linux Git worktree. No hardware access."""
import fcntl
import os
from pathlib import Path
import signal
import subprocess
import sys

BRANCH = "feature/mochiko40he-autotest"
FIX9_BLOB = "bb7c5cc7bd6fa538950639e85e75f1998df572b7"
MODES = ("auto", "fix9", "review")


def task(mode):
    if mode == "review":
        return ("Mochiko40HE B1.3-Diag1 Fix9のオフラインレビュー限定。実装先のAGENTS.mdに従い、"
                "git diff、ISRソース、既存の測定結果を読んで問題点と改善案を日本語で報告する。"
                "ファイル編集・実機操作・broker開発・commit・pushは禁止。")
    guide = git("cat-file", "blob", FIX9_BLOB)
    return ("ユーザー依頼はFix9の調査・実装・実機測定。次の手順で直ちに着手する。"
            "Flash書込み前には必ずCLIの対話で停止し、該当計画だけの新しいユーザー承認を待つ。"
            "brokerは凍結。古い自律開発指示を再開しない。報告は日本語。\n" + guide)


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
        print("hmkdev [auto|fix9|review|status]")
        return 0
    mode = args[0] if args else "auto"
    if mode == "broker":
        print("brokerは凍結中です。Fix9は hmkdev で開始します。", file=sys.stderr)
        return 2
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
        prompt = task(mode)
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
