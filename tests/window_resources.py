#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Linux offscreen measurements. Run with one or more build directories.
Each build creates a fresh profile and indexes the same generated WAV files.
Startup ends at a completed PNG and process exit, including the shell and
encoding. First launch uses fresh profile caches, not a cold OS disk cache.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
import wave

DEV_RUN = Path(__file__).resolve().parents[1] / "tools/dev_run.sh"


def usage(pid):
    proc = Path("/proc") / str(pid)
    stat = (proc / "stat").read_text().rsplit(")", 1)[1].split()
    memory = {}
    for line in (proc / "smaps_rollup").read_text().splitlines():
        key, _, value = line.partition(":")
        if key in ("Rss", "Pss"):
            memory[key] = int(value.split()[0])
    io = dict(line.split(":") for line in (proc / "io").read_text().splitlines())
    return time.monotonic(), (int(stat[11]) + int(stat[12])) / os.sysconf("SC_CLK_TCK"), memory, int(io["read_bytes"])


def measure(build, root, music, repeats, seconds):
    env = dict(os.environ, HOME=str(root / "home"), ARIETTA_CD_DRIVES="", XDG_CONFIG_HOME=str(root / "config"))
    launch = ["bash", DEV_RUN, root]
    subprocess.run([*launch, build / "arietta-library", "--db", root / "library.db", "add", music],
                   env=env, check=True, stdout=subprocess.DEVNULL, timeout=60)
    app = [*launch, build / "arietta", "--silent", "--no-mpris", "--size", "900x560"]
    times = []
    for _ in range(repeats + 1):
        start = time.monotonic()
        subprocess.run([*app, "--page", "albums", "--shot", root / "shot.png", "--shot-after", "0.001"],
                       check=True, env=env, timeout=30, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        times.append(round(1000 * (time.monotonic() - start), 1))
    # A normal silent window also runs the folder watcher. Give its initial scan time to finish.
    with subprocess.Popen([*app, "--state", root / "session.json", "--quit-after", str(seconds + 7)],
                          env=env, stdout=subprocess.DEVNULL) as proc:
        time.sleep(5)
        start, cpu, before, read = usage(proc.pid)
        time.sleep(seconds)
        end, used, after, total = usage(proc.pid)
        if proc.wait(timeout=15):
            raise RuntimeError("The silent window failed")
    return dict(build=str(build), first_ms=times[0], warm_ms=times[1:], seconds=round(end - start, 2),
                cpu_percent_one_core=round(100 * (used - cpu) / (end - start), 2),
                initial_KiB=before, final_KiB=after, storage_read_bytes=total - read)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("builds", type=Path, nargs="+")
    parser.add_argument("--repeats", type=int, default=5)
    parser.add_argument("--seconds", type=int, default=15)
    args = parser.parse_args()
    if args.repeats < 1 or args.seconds < 1:
        parser.error("Use positive times and repeat counts")
    with tempfile.TemporaryDirectory() as work:
        music = Path(work) / "music"
        for album in range(10):
            folder = music / f"Band - Album {album} (2020)"
            folder.mkdir(parents=True)
            for track in range(1, 11):
                with wave.open(str(folder / f"{track:02d} - Song {track}.wav"), "wb") as wav:
                    wav.setparams((1, 2, 8000, 0, "NONE", ""))
                    wav.writeframes(bytes(16000))
        for i, build in enumerate(args.builds):
            root = Path(work) / str(i)
            root.mkdir()
            print(json.dumps(measure(build.resolve(), root, music, args.repeats, args.seconds)), flush=True)


if __name__ == "__main__":
    main()
