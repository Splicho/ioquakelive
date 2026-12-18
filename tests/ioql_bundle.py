#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the bundled launcher against isolated fake game and host executables."""
import argparse
import json
import os
import pty
import select
import time
from pathlib import Path
import shutil
import subprocess
import tempfile


MOCK = """import fcntl, json, os, sys
from pathlib import Path
if sys.argv[0].endswith(".x86_64"):
    # The supervising launcher must still hold the session lock.
    with (Path(os.environ["XDG_CACHE_HOME"]) / "ioql-headless/session.lock").open("r") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            pass
        else:
            raise RuntimeError("Game started without an active session lock")
event = dict(exe=str(Path(sys.argv[0]).resolve()), args=sys.argv[1:],
             cwd=os.getcwd(), affinity=sorted(os.sched_getaffinity(0)),
             library_path=os.environ.get("LD_LIBRARY_PATH"),
             nice=os.getpriority(os.PRIO_PROCESS, 0))
with open(os.environ["IOQL_TEST_TRACE"], "a") as log:
    print(json.dumps(event), file=log)
if sys.argv[1:2] == ["--managed"]:
    # Simulate a local host in an isolated fixture without starting Steam.
    import signal
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    os.write(int(sys.argv[2]), b"R")
    signal.pause()
"""

CLIENTS = {"vulkan": "ioquakelive-vulkan.x86_64", "opengl": "ioquakelive.x86_64"}


def fake_install(root):
    for name in [*CLIENTS.values(), "host/run.sh", "host/ioql-native-host"]:
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(f"#!{os.readlink('/proc/self/exe')}\n" + MOCK)
        path.chmod(0o700)
    for name in ["libSDL3.so.0", "vulkanx86_64.so", "opengl1x86_64.so",
                 "opengl2x86_64.so", "baseq3/pak00.pk3", "baseq3/pak01.pk3",
                 "baseq3/iobin.pk3", "baseq3/qzconfig.cfg", "baseq3/repconfig.cfg"]:
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"fixture\n")


def check_settings(command, env, config, home):
    """Exercise the real TUI in a pseudoterminal, then discard edits."""
    old = config.read_bytes()
    master, slave = pty.openpty()
    try:
        with subprocess.Popen([command, "--settings"], env=env, cwd=home,
                              stdin=slave, stdout=slave, stderr=slave) as session:
            try:
                screen = b""
                deadline = time.monotonic() + 5
                while b"Enter edit" not in screen and time.monotonic() < deadline:
                    if select.select([master], [], [], 0.1)[0]:
                        screen += os.read(master, 16384)
                for label in (b"Settings", b"Game CPU affinity", b"Game niceness",
                              b"Backend CPU affinity", b"Backend niceness", b"Bundled game",
                              b"Renderer", b"Esc discard"):
                    assert label in screen, label
                os.write(master, bytes([27]))
                assert session.wait(timeout=5) == 0
            finally:
                if session.poll() is None:
                    session.kill()
    finally:
        os.close(master)
        os.close(slave)
    assert config.read_bytes() == old, "Esc rewrote launcher settings"


def test(binary, home):
    bundle, stale = home / "new game", home / "prior game"
    fake_install(bundle)
    fake_install(stale)
    shutil.copy2(binary, bundle / "ioql")
    command = home / "commands/ioql"
    command.parent.mkdir()
    command.symlink_to(bundle / "ioql")
    trace = home / "events"
    config = home / "config/ioql-headless/config"
    config.parent.mkdir(parents=True)
    env = dict(HOME=str(home), XDG_CONFIG_HOME=str(home / "config"),
               XDG_CACHE_HOME=str(home / "cache"), XDG_DATA_HOME=str(home / "data"),
               PATH=os.defpath, IOQL_TEST_TRACE=str(trace))
    cpu = max(os.sched_getaffinity(0))
    nice = min(19, os.getpriority(os.PRIO_PROCESS, 0) + 2)

    def run(option, success=True):
        trace.write_bytes(b"")
        before = config.read_bytes()
        result = subprocess.run([command] + ([option] if option else []), env=env, cwd=home, timeout=10,
                                stdin=subprocess.DEVNULL, capture_output=True, text=True)
        assert (result.returncode == 0 if success else result.returncode > 0), result
        assert config.read_bytes() == before, "Launcher rewrote the saved configuration"
        assert all(p.read_bytes() == b"fixture\n" for p in
                   [bundle / "baseq3/qzconfig.cfg", bundle / "baseq3/repconfig.cfg"])
        return result.stdout, [json.loads(line) for line in trace.read_text().splitlines()]

    config.write_text(f'game "{stale}"\n')
    version, calls = run("--version")
    assert "2.2.41" in version and "0.1.3" in version and not calls, version

    help_text, calls = run("--help")
    assert "Usage: ioql [--settings|--check|--prepare|--compat-report|--version]" in help_text
    assert not calls
    check_settings(command, env, config, home)

    for renderer, executable in CLIENTS.items():
        config.write_text(f'game "{stale}"\nrenderer "{renderer}"\ngame_cpu "{cpu}"\n'
                          f'game_nice "{nice}"\nbackend_nice "{nice}"\naccount "fixture"\n')
        config.chmod(0o600)
        _, calls = run("--check")
        assert len(calls) == 1 and calls[0]["exe"] == str(bundle / "host/run.sh"), calls
        assert calls[0]["args"] == ["--check"], calls

        _, calls = run(None)
        assert len(calls) == 2, calls
        host, game = calls
        assert host["exe"] == str(bundle / "host/run.sh") and host["args"][0] == "--managed", host
        assert host["nice"] == nice, host
        assert game["exe"] == str(bundle / executable) and game["cwd"] == str(bundle), game
        assert game["library_path"].split(":")[0] == str(bundle), game
        assert game["affinity"] == [cpu] and game["nice"] == nice, game
        assert game["args"] == ["+set", "com_steamPrompt", "0"], game

        # Even a complete installation at the stale config path must not
        # rescue the launcher from a missing file in its own directory.
        renderers = (["vulkanx86_64.so"] if renderer == "vulkan"
                     else ["opengl1x86_64.so", "opengl2x86_64.so"])
        for name in [executable, *renderers, "libSDL3.so.0", "baseq3/pak00.pk3",
                     "baseq3/pak01.pk3", "baseq3/iobin.pk3"]:
            missing = bundle / name
            moved = missing.with_suffix(".bak")
            missing.rename(moved)
            try:
                for option in ["--check", None]:
                    _, calls = run(option, success=False)
                    assert not calls, (missing, option, calls)
            finally:
                moved.rename(missing)

    (bundle / "host").rename(bundle / "missing-host")
    _, calls = run(None, success=False)
    assert not calls


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime", type=Path, help="staged Linux directory containing ioql")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="ioql bundle ") as temporary:
        test(args.runtime.resolve() / "ioql", Path(temporary).resolve())
    print("PASS bundled launcher, settings TUI, local host, normal launch, scheduling, renderers and missing files")
