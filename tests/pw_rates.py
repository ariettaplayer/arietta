#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare node.rate and node.force-rate on a private 48 kHz graph. Pass arietta-play."""
from pathlib import Path
import sys
import tempfile
import time

import pw_integration as pw


def clock(inst):
    for obj in inst.dump():
        info = obj.get("info", {})
        if info.get("props", {}).get("node.name") == pw.SINK:
            for fmt in info.get("params", {}).get("Format", []):
                if "rate" in fmt:
                    return fmt["rate"]
    return None


def trial(exe, rate, force, kill):
    with tempfile.TemporaryDirectory(prefix="ar-clock-") as work:
        inst = pw.Instance(work)
        try:
            # The host may have set another default. allowed-rates alone does not reset it.
            Path(work, "config/pipewire/pipewire.conf.d/99-rate.conf").write_text(
                "context.properties = { default.clock.rate = 48000 default.clock.allowed-rates = [ 48000 ] }")
            inst.start()
            directory = Path(work, "config/pipewire/client.conf.d")
            directory.mkdir(parents=True)
            if force:
                (directory / "rate.conf").write_text(
                    'stream.rules = [ { matches = [ { node.name = "arietta" } ] '
                    'actions = { update-props = { node.force-rate = %d } } } ]' % rate)
            source = str(Path(work, "count.wav"))
            frames = pw.write_counter_wav(source, 3, rate)
            rec = pw.Recorder(inst, rate, pin=True)
            before = clock(inst)
            player = pw.Player(inst, exe, ["--target", pw.SINK, "--resample", "off", source])
            try:
                time.sleep(1.5)
                during = clock(inst)
                if kill:
                    player.p.kill()
                code = player.finish(10)
                time.sleep(0.7)
                after = clock(inst)
            finally:
                if player.p.poll() is None:
                    player.p.kill()
                    player.p.wait()
                pcm = rec.stop()
            segments, bad = pw.counter_segments(pcm)
            exact = not bad and len(segments) == 1 and segments[0][:2] == [1, frames]
            print(rate, "force" if force else "request", "kill" if kill else "end",
                  before, during, after, code, "exact" if exact else "changed or incomplete", player.last_path())
            if (before != 48000 or after != before or during != (rate if force else before)
                    or code != (-9 if kill else 0) or (not kill and exact != (rate == during))
                    or not player.last_path() or "bit-perfect to" in player.last_path()):
                raise RuntimeError(player.lines)
        finally:
            inst.stop()


if __name__ == "__main__":
    for hz in (44100, 48000, 96000):
        for forced in (False, True):
            trial(sys.argv[1], hz, forced, False)
    trial(sys.argv[1], 44100, True, True)
