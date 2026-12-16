"""Run commands on Linux, in WSL, against this checkout's current commit (#298).

Several PRs passed on Windows and then failed on Linux CI. This lets an agent
on Windows build and test on Linux before a push; `check.py --linux` is built
on it. It needs WSL 2 with a Fedora distro (any distro, if you provision it
yourself), and Python 3 on Windows. No pip packages.

  wsl.py provision          install the toolchain in the distro, as root with
                            dnf (wsl_provision.sh); safe to re-run
  wsl.py run [opts] -- CMD  run CMD in a fresh Linux-side clone of HEAD, with
                            VCPKG_ROOT set to vcpkg at the submodule's commit
  wsl.py run --no-tree -- CMD
                            run CMD in WSL, in the home directory, with no clone
  wsl.py clean              remove every run directory and the vcpkg checkouts
                            (vcpkg's binary cache is kept)

The clone is of the commit, not the working tree: commit (a WIP commit will
do) before running. It lives on the Linux filesystem, never under /mnt/c,
which is slow and brings back CRLF trouble; wsl_run.sh documents the layout.
Every run gets its own directory, so concurrent runs from different worktrees
don't interfere, and the directory is removed afterwards unless the command
failed (--keep changes that). The exit status is CMD's.

From Git Bash, call it through wsl.sh, not `python wsl.py`: Git Bash rewrites
arguments that look like POSIX paths (/usr/bin/ls becomes C:/Program Files/
Git/usr/bin/ls) when it starts a Windows program, and wsl.sh turns that off.

LYRA_WSL_DISTRO picks a distro other than WSL's default.
"""

import argparse
import os
import random
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
# What a provisioned distro has; `provision` installs the rest.
REQUIRED = ["git", "cmake", "make", "gcc", "g++", "python3", "flock", "curl", "zip",
            "unzip", "tar"]
PROBE_TIMEOUT = 120  # seconds; a cold WSL VM starts in a few
KEEP = ("failure", "always", "never")


class WslError(Exception):
    """WSL is missing, broken or unprovisioned; the message says what to do."""


def wsl_env():
    env = dict(os.environ)
    env["WSL_UTF8"] = "1"  # wsl.exe's own messages are UTF-16 otherwise
    return env


def wsl_cmd(*args, user=None, environ=os.environ):
    """The wsl.exe command line that runs `args` in the distro."""
    exe = shutil.which("wsl")
    if not exe:
        raise WslError("wsl.exe not found: WSL isn't installed on this machine. "
                       "See .claude/README.md, \"Linux checks in WSL\".")
    cmd = [exe]
    distro = environ.get("LYRA_WSL_DISTRO")
    if distro:
        cmd += ["-d", distro]
    if user:
        cmd += ["-u", user]
    return cmd + ["-e", *args]


def probe(*args, user=None, timeout=PROBE_TIMEOUT):
    """Run a short command in WSL; return (status, output). Never hangs."""
    try:
        p = subprocess.run(wsl_cmd(*args, user=user), env=wsl_env(), stdin=subprocess.DEVNULL,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                           encoding="utf-8", errors="replace", timeout=timeout)
    except subprocess.TimeoutExpired:
        raise WslError(f"WSL did not answer within {timeout}s. Check `wsl --status` "
                       "and `wsl -l -v` in a terminal; `wsl --shutdown` restarts it.")
    return p.returncode, p.stdout.replace("\0", "")


def to_wsl_path(path):
    """`path` (Windows) as wsl_run.sh wants it: forward slashes, for wslpath."""
    return os.path.abspath(path).replace("\\", "/")


def check_ready():
    """Raise WslError unless WSL runs and has the toolchain."""
    status, out = probe("sh", "-c", "for t in " + " ".join(REQUIRED) +
                        "; do command -v $t >/dev/null || echo \"missing: $t\"; done; echo ok")
    if status != 0 or not out.rstrip().endswith("ok"):
        raise WslError("WSL is installed but no Linux distro would run a command:\n"
                       + out.strip() + "\nInstall one (`wsl --install -d FedoraLinux-45`) "
                       "or set LYRA_WSL_DISTRO.")
    missing = re.findall(r"^missing: (\S+)", out, re.M)
    if missing:
        raise WslError(f"WSL lacks {', '.join(missing)}. Provision it once with: "
                       "python .claude/bin/wsl.py provision")


def git(root, *args):
    p = subprocess.run(["git", *args], cwd=root, capture_output=True, text=True)
    if p.returncode != 0:
        raise WslError(f"git {' '.join(args)} failed: {p.stderr.strip()}")
    return p.stdout.strip()


def repo_root(cwd=None):
    p = subprocess.run(["git", "rev-parse", "--show-toplevel"], cwd=cwd, capture_output=True,
                       text=True)
    if p.returncode != 0:
        raise WslError("not inside a git checkout")
    return os.path.normpath(p.stdout.strip())


def vcpkg_commit(root, sha):
    """The external/vcpkg submodule commit at `sha`, or None if there is none."""
    out = git(root, "ls-tree", sha, "external/vcpkg")
    m = re.match(r"160000 commit ([0-9a-f]{40})\t", out)
    return m.group(1) if m else None


def run_name(root, sha):
    """A run directory name: which worktree, which commit, and unique."""
    wt = re.sub(r"[^A-Za-z0-9_.-]", "_", os.path.basename(root))[-40:]
    return f"{wt}-{sha[:10]}-{os.getpid()}-{random.randrange(16**6):06x}"


def run_in_tree(cmd, root=None, base=None, keep="failure"):
    """Run `cmd` in a fresh Linux-side clone of HEAD; return its exit status.

    `base`, a commit, becomes origin/main in the clone. Output streams to ours.
    """
    root = root or repo_root()
    sha = git(root, "rev-parse", "HEAD")
    git_dir = git(root, "rev-parse", "--path-format=absolute", "--git-common-dir")
    script = os.path.join(HERE, "wsl_run.sh")
    args = ["bash", "-c", 'exec bash "$(wslpath -u "$0")" "$@"', to_wsl_path(script),
            to_wsl_path(git_dir), sha, base or "-", vcpkg_commit(root, sha) or "-",
            run_name(root, sha), keep, "--", *cmd]
    return stream(wsl_cmd(*args))


def stream(cmd):
    """Run `cmd` with our stdout and stderr; return its exit status."""
    try:
        status = subprocess.run(cmd, env=wsl_env(), stdin=subprocess.DEVNULL).returncode
    except KeyboardInterrupt:
        return 130
    # wsl.exe reports its own failures as -1 (4294967295 unsigned).
    if status in (-1, 0xFFFFFFFF):
        print("wsl: wsl.exe failed before the command ran (see above)", file=sys.stderr)
        return 1
    return status


def unmangled(cmd, environ=os.environ):
    """Fail if Git Bash has rewritten POSIX paths in `cmd` into Windows ones."""
    prefixes = []
    if environ.get("MSYSTEM"):
        git_root = shutil.which("git")
        if git_root:
            # .../Git/cmd/git.exe or .../Git/mingw64/bin/git.exe -> .../Git/
            parts = os.path.normpath(git_root).split(os.sep)
            if "Git" in parts:
                prefixes.append("/".join(parts[:parts.index("Git") + 1]).lower() + "/")
    for a in cmd:
        if any(a.replace("\\", "/").lower().startswith(p) for p in prefixes):
            raise WslError(f"argument {a!r} looks rewritten by Git Bash's path conversion. "
                           "Call .claude/bin/wsl.sh instead of python wsl.py, or set "
                           "MSYS_NO_PATHCONV=1.")
    return cmd


def cmd_provision(args):
    status, out = probe("sh", "-c", "echo ok")
    if status != 0 or "ok" not in out:
        raise WslError("WSL would not run a command:\n" + out.strip())
    script = to_wsl_path(os.path.join(HERE, "wsl_provision.sh"))
    return stream(wsl_cmd("bash", "-c", 'exec bash "$(wslpath -u "$0")"', script, user="root"))


def cmd_run(args):
    cmd = unmangled(args.cmd)
    if not cmd:
        raise WslError("nothing to run: wsl.py run -- CMD...")
    check_ready()
    if args.no_tree:
        return stream(wsl_cmd("sh", "-c", 'cd && exec "$@"', "sh", *cmd))
    return run_in_tree(cmd, keep=args.keep)


def cmd_clean(args):
    return stream(wsl_cmd("sh", "-c", 'd="${XDG_CACHE_HOME:-$HOME/.cache}/lyra-wsl"; '
                          'rm -rf "$d/runs" "$d/vcpkg" && echo "removed $d/runs and $d/vcpkg"'))


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = p.add_subparsers(dest="action", required=True)
    sub.add_parser("provision", help="install the toolchain in WSL (as root, dnf)")
    r = sub.add_parser("run", help="run a command in a Linux-side clone of HEAD")
    r.add_argument("--keep", choices=KEEP, default="failure",
                   help="when to keep the run directory (default: failure)")
    r.add_argument("--no-tree", action="store_true",
                   help="no clone: run in the WSL home directory")
    r.add_argument("cmd", nargs=argparse.REMAINDER)
    sub.add_parser("clean", help="remove run directories and vcpkg checkouts")
    args = p.parse_args(argv)
    if args.action == "run" and args.cmd[:1] == ["--"]:
        args.cmd = args.cmd[1:]
    try:
        return {"provision": cmd_provision, "run": cmd_run, "clean": cmd_clean}[args.action](args)
    except WslError as e:
        print(f"wsl: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
