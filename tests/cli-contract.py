#!/usr/bin/env python3
"""CLI-1..4 against a built binary, in an isolated profile (no display needed).

    cli-contract.py PATH/TO/arcade-wheel

ctest runs it on Linux as CliContract.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

binary = sys.argv[1]
home = tempfile.mkdtemp(prefix="wheel-cli-")
env = {**os.environ, "HOME": home, "XDG_CONFIG_HOME": f"{home}/.config", "XDG_DATA_HOME": f"{home}/.local/share",
       "XDG_CACHE_HOME": f"{home}/.cache", "XDG_RUNTIME_DIR": home, "ARCADE_HOME": f"{home}/arcade-link",
       "QT_QPA_PLATFORM": "offscreen", "ARCADE_WHEEL_INSTANCE": home}
fail = []


def run(*args):
    return subprocess.run([binary, *args], env=env, capture_output=True, text=True, timeout=60)


def check(ok, what):
    print(("PASS " if ok else "FAIL ") + what)
    if not ok:
        fail.append(what)


r = run("--status")
lines = [l for l in r.stdout.splitlines() if l.strip()]
check(r.returncode in (0, 3) and len(lines) == 1 and isinstance(json.loads(lines[0]), dict), "CLI-1 --status: one JSON line, exit 0 or 3")
check(json.loads(lines[0]).get("running") is False, "CLI-1 --status reports running:false without a resident")
r = run("--bogus")
check(r.returncode == 2 and r.stderr.strip(), "CLI-2 unknown argument: usage on stderr, exit 2")
r = run("--status", "extra")
check(r.returncode == 2, "CLI-2 an extra argument is refused")
r = run("--help")
check(r.returncode == 0 and r.stdout.strip(), "CLI-2 --help: exit 0 with usage on stdout")
r = run("--version")
check(r.returncode == 0 and r.stdout.startswith("Arcade Wheel ") and r.stdout.split()[-1].count(".") == 2, "CLI-3 --version")
r = run("--arcade-manifest")
check(r.returncode == 0 and json.loads(r.stdout).get("id") == "arcade.wheel", "CLI-4 --arcade-manifest prints the manifest")
check(not os.path.exists(f"{home}/.config/arcade/wheel/settings.json"), "CLI-4 --arcade-manifest creates nothing")

if sys.platform == "linux":
    # Over SSH there is no screen at all, and Qt aborts the process when it finds none.
    for name in ("QT_QPA_PLATFORM", "DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "XDG_SESSION_TYPE"):
        env.pop(name, None)
    for args in (["--version"], ["--help"], ["--arcade-manifest"], ["--menu"], ["--integration-status"],
                 ["--settings-export", f"{home}/wheel.json"]):
        r = run(*args)
        check(r.returncode == 0 and r.stdout.strip(), f"{args[0]} works without a screen")
    r = run("--settings")
    check(r.returncode == 1 and "no screen found" in r.stderr, "--settings without a screen says so")
shutil.rmtree(home, ignore_errors=True)
sys.exit(1 if fail else 0)
