#!/usr/bin/env python3
"""Run SMM2 Recomp through LaunchServices on macOS so it gets precise timers.

A binary launched directly from a shell is classified for timer coalescing/App Nap and the
runtime's 60 Hz pacing drops to roughly 30-40 fps. LaunchServices (`open`) gives the game
precise timers (60 fps locked here and in the sibling recomp projects). `open` does not pass
the shell environment, so this helper wraps the source-build executable in a temporary .app
whose launcher forwards the game's environment and arguments.

Logging is off by default: output goes to /dev/null and stale launcher logs are removed.
Set SMM2_DEBUG=1 to write and retain smm2recomp.log (rotated, capped by RECOMP_LOG_MAX_MB,
default 64 MiB per chunk).

Usage: tools/lancer_macos.py <exe> <data_dir> [game args...]
"""

from __future__ import annotations

import os
import shlex
import subprocess
import sys
import tempfile

PLIST = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>run</string>
<key>CFBundleIdentifier</key><string>org.smcraft.smm2recomp.devlaunch</string>
<key>CFBundleName</key><string>SMM2 Recomp Dev</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>NSHighResolutionCapable</key><true/>
</dict></plist>
"""

ENV_PREFIXES = ("LARECOMP_", "RECOMP_", "SMM2_", "SDL_", "MTL_", "METAL_", "DYLD_")


def log_files(log: str) -> list[str]:
    stem = log[:-4] if log.endswith(".log") else log
    prev = stem + ".previous.log"
    return [log, log + ".1", prev, prev + "2", prev + "3"]


def clear_logs(log: str) -> None:
    for path in log_files(log):
        try:
            os.remove(path)
        except FileNotFoundError:
            pass


def rotate_logs(log: str) -> None:
    """Keep the three previous sessions, as the runtime does for its .app builds."""
    stem = log[:-4] if log.endswith(".log") else log
    prev = stem + ".previous.log"
    p2, p3 = prev + "2", prev + "3"
    try:
        os.remove(log + ".1")
    except FileNotFoundError:
        pass
    try:
        os.remove(p3)
    except FileNotFoundError:
        pass
    for src, dst in ((p2, p3), (prev, p2), (log, prev)):
        try:
            os.replace(src, dst)
        except FileNotFoundError:
            pass


def env_flag(name: str) -> bool:
    value = os.environ.get(name, "").strip().lower()
    return value not in ("", "0", "false", "no", "off")


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    exe = os.path.abspath(sys.argv[1])
    data = os.path.abspath(sys.argv[2])
    args = sys.argv[3:]
    if not os.path.isfile(exe) or not os.path.isdir(data):
        print(f"lancer_macos: missing executable or data folder ({exe}, {data})", file=sys.stderr)
        return 2
    if sys.platform != "darwin" or not os.path.exists("/usr/bin/open"):
        os.chdir(data)
        os.execv(exe, [exe, *args])

    app = os.path.join(tempfile.mkdtemp(prefix="smm2recomp-launch."), "SMM2RecompDev.app")
    contents = os.path.join(app, "Contents")
    os.makedirs(os.path.join(contents, "MacOS"))
    with open(os.path.join(contents, "Info.plist"), "w") as f:
        f.write(PLIST)

    env = "".join(
        f"export {k}={shlex.quote(v)}\n"
        for k, v in os.environ.items()
        if k.startswith(ENV_PREFIXES) and k != "LARECOMP_LOG_FILE"
    )
    cmd = "".join(" " + shlex.quote(a) for a in args)
    debug = env_flag("SMM2_DEBUG")
    log = os.path.join(data, "smm2recomp.log")
    if debug:
        rotate_logs(log)
        log_env = f"export LARECOMP_LOG_FILE={shlex.quote(log)}\n"
        redirect = f"> {shlex.quote(log)} 2>&1"
    else:
        clear_logs(log)
        log_env = "unset LARECOMP_LOG_FILE\n"
        redirect = "> /dev/null 2>&1"
    run = os.path.join(contents, "MacOS", "run")
    with open(run, "w") as f:
        f.write(
            "#!/bin/sh\n"
            + env
            + log_env
            + f"cd {shlex.quote(data)} || exit 1\n"
            + f"exec {shlex.quote(exe)}{cmd} {redirect}\n"
        )
    os.chmod(run, 0o755)
    subprocess.run(["/usr/bin/open", "-n", app], check=True)
    if debug:
        print(f"Launched Super Mario Maker 2 via LaunchServices (debug log: {log})")
    else:
        print("Launched Super Mario Maker 2 via LaunchServices (logging off; SMM2_DEBUG=1 enables logs)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
