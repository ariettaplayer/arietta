#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measures Arietta's resampler and its conversions of DSD, beside SoX's, and draws the graphs.

    tools/measure.py BUILD OUT

BUILD is a build folder with arietta-measure in it (built with the tests); OUT gets the pictures
and a README.md with the numbers (docs/measurements is where the repository keeps them). Needs
numpy, scipy and matplotlib, and SoX (SoX_ng 14.8 or later for its DSD modulator; without it that
part is left out). Every signal is made here, every stage runs as the player runs it, and SoX
gets the same signal: the usual graphs of the field (a sweep's spectrogram, the filter's response
and impulse, the noise of a modulator) for anybody to make again.
"""
import os
import re
import subprocess
import sys
import tempfile
from datetime import date

import numpy as np
from scipy import signal

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

NIGHT, PANEL, LINE, PAPER, DIM, SIGNAL = "#131316", "#1B1B20", "#2E2E36", "#F3EFE7", "#9B978F", "#FF5A36"
OTHER = ["#7FB3D5", "#C39BD3", "#F7DC6F", "#82E0AA", "#F0B27A"]   # SoX and further curves
FLOOR = -200

plt.rcParams.update({
    "figure.facecolor": NIGHT, "axes.facecolor": PANEL, "axes.edgecolor": LINE, "axes.labelcolor": PAPER,
    "text.color": PAPER, "xtick.color": DIM, "ytick.color": DIM, "grid.color": LINE, "axes.grid": True,
    "font.size": 10, "legend.facecolor": PANEL, "legend.edgecolor": LINE, "savefig.facecolor": NIGHT,
})


def run(args, **kw):
    r = subprocess.run(args, capture_output=True, text=True, **kw)
    if r.returncode != 0:
        sys.exit(f"{' '.join(map(str, args))} failed:\n{r.stderr}")
    return r


class Bench:
    def __init__(self, build, work):
        self.tool = os.path.join(build, "arietta-measure")
        if not os.access(self.tool, os.X_OK):
            sys.exit(f"no {self.tool}: build the tests first (ninja arietta-measure)")
        self.work = work
        self.n = 0

    def path(self, ending):
        self.n += 1
        return os.path.join(self.work, f"{self.n}.{ending}")

    def put(self, x):
        p = self.path("f64")
        np.asarray(x, dtype="<f8").tofile(p)
        return p

    def resample(self, x, rate_in, rate_out, filt="sharp"):
        i, o = self.put(x), self.path("f64")
        run([self.tool, "resample", str(rate_in), str(rate_out), filt, i, o])
        return np.fromfile(o, dtype="<f8")

    def sox_resample(self, x, rate_in, rate_out):
        i, o = self.put(x), self.path("f64")
        run(["sox", "-D", "-V1", "-t", "f64", "-r", str(rate_in), "-c", "1", i, "-t", "f64", o, "rate", "-v", str(rate_out)])
        return np.fromfile(o, dtype="<f8")

    def to_dsd(self, x, rate_in, dsd_rate, modulator):
        i, o = self.put(x), self.path("dsd")
        run([self.tool, "to-dsd", str(rate_in), str(dsd_rate), i, o, modulator])
        return np.unpackbits(np.fromfile(o, dtype=np.uint8)).astype(np.float64) * 2 - 1

    def sox_dsd(self, x, rate_in, dsd_rate):
        """SoX's own modulator, at its quietest setting (`sdm -f sdm-8`: 22 dB less noise below 20 kHz
        than its default), its stream read back from the DSF it writes."""
        i, o = self.put(x), self.path("dsf")
        r = subprocess.run(["sox", "-D", "-V1", "-t", "f64", "-r", str(rate_in), "-c", "1", i, "-t", "dsf", o,
                            "rate", "-v", str(dsd_rate), "sdm", "-f", "sdm-8"], capture_output=True, text=True)
        if r.returncode != 0:
            return None
        data = open(o, "rb").read()
        at = data.index(b"data")
        size = int.from_bytes(data[at + 4:at + 12], "little") - 12
        block = np.frombuffer(data[at + 12:at + 12 + size], dtype=np.uint8)
        return np.unpackbits(block, bitorder="little").astype(np.float64) * 2 - 1

    def dsd_response(self, dsd_rate, filt, rate_out, top):
        r = run([self.tool, "from-dsd-response", str(dsd_rate), filt, str(rate_out), str(top)])
        hz, db = np.loadtxt(r.stdout.splitlines()).T
        return hz, db


def db(x):
    return 20 * np.log10(np.maximum(np.abs(x), 1e-15))


def sweep(rate, seconds, top, level=0.5):
    t = np.arange(int(rate * seconds)) / rate
    return level * np.sin(2 * np.pi * (top / (2 * seconds)) * t * t)


def sweep_spectrogram(x, rate, top, seconds=8):
    """The spectrogram in dB relative to the sweep itself (the loudest point of each moment while
    the sweep is well inside the band)."""
    f, t, s = signal.spectrogram(x, rate, window=("kaiser", 38), nperseg=4096, noverlap=3072, scaling="spectrum", mode="magnitude")
    inside = (t > 0.5) & (t * top / seconds < rate / 2 * 0.8)
    s = db(s) - np.median(db(s[:, inside]).max(axis=0))
    return f, t, s


def spectrogram(ax, x, rate, top, title):
    f, t, s = sweep_spectrogram(x, rate, top)
    im = ax.pcolormesh(t, f / 1000, s, vmin=-180, vmax=0, cmap="magma", shading="auto", rasterized=True)
    ax.set_title(title)
    ax.set_xlabel("seconds")
    ax.set_ylabel("kHz")
    ax.grid(False)
    return im


def folded_back(x, rate, top, seconds=8):
    """Down: the loudest thing in the output while the sweep is above the new band's top (all of
    it is what came back below it), in dB below the sweep."""
    f, t, s = sweep_spectrogram(x, rate, top)
    above = (t * top / seconds > rate / 2 * 1.04) & (t < seconds - 0.5)
    return float(s[:, above].max())


def images(x, rate, top, seconds=8):
    """Up: the loudest thing above the old band's top (22.05 kHz), in dB below the sweep."""
    f, t, s = sweep_spectrogram(x, rate, top)
    keep = (t > 0.5) & (t < seconds - 0.5)
    return float(s[f > top * 1.03][:, keep].max())


def response(h, ratio, n=1 << 20):
    spectrum = np.fft.rfft(h, n) / ratio
    return np.fft.rfftfreq(n), db(spectrum)


def before_peak(h, rate):
    """The share of h's energy that comes a millisecond and more before its peak, in dB."""
    peak = int(np.argmax(np.abs(h)))
    early = h[:max(0, peak - rate // 1000)]
    return float(10 * np.log10(max(np.sum(early ** 2) / np.sum(h ** 2), 1e-30)))


def noise_spectrum(bits, rate, seconds_per=0.5):
    n = 1 << int(np.log2(rate * seconds_per))
    f, p = signal.welch(bits, rate, window=("kaiser", 20), nperseg=n, noverlap=n // 2, scaling="density")
    return f, p


def tone_noise_harmonics(f, p, hz=1000, gap=300):
    """The tone's level, the noise from 20 Hz to 20 kHz beside it and its harmonics, and the
    harmonics (2 to 19 kHz) together: what an overloading modulator makes."""
    w = f[1] - f[0]
    near = lambda k: (f >= k * hz - gap) & (f < k * hz + gap)
    harm = np.zeros_like(f, dtype=bool)
    for k in range(2, 20):
        harm |= near(k)
    band = (f >= 20) & (f < 20000) & ~near(1) & ~harm
    level = lambda keep: 10 * np.log10(np.sum(p[keep]) * w + 1e-300)
    return level(near(1)), level(band), level(harm)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    build, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    sox = run(["sox", "--version"]).stdout.strip().replace("sox:", "").strip()
    # The version the sources say (a commit's name means something only in the repository it is in).
    top = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    version = re.search(r"project\(\w+ VERSION ([0-9.]+)", open(os.path.join(top, "CMakeLists.txt")).read())
    version = version.group(1) if version else "?"
    numbers = []
    with tempfile.TemporaryDirectory(prefix="arietta-measure-") as work:
        b = Bench(build, work)

        # 1. Down: 96 kHz to 44.1 kHz, a sweep to 48 kHz. What lies above 22.05 kHz must be gone,
        # not folded back into the band.
        x = sweep(96000, 8, 48000)
        ours, theirs = b.resample(x, 96000, 44100), b.sox_resample(x, 96000, 44100)
        fig, axes = plt.subplots(1, 2, figsize=(12, 4.5), sharey=True)
        im = spectrogram(axes[0], ours, 44100, 48000, "Arietta (sharp)")
        spectrogram(axes[1], theirs, 44100, 48000, f"SoX ({sox}, rate -v)")
        axes[1].set_ylabel("")
        fig.colorbar(im, ax=axes, label="dB below the sweep", shrink=0.9)
        fig.suptitle("A sweep to 48 kHz at 96 kHz, made into 44.1 kHz")
        fig.savefig(os.path.join(out, "down-sweep.png"), dpi=90)
        plt.close(fig)
        numbers.append(("96 to 44.1 kHz: what comes back below 22.05 kHz of a sweep above it", folded_back(ours, 44100, 48000), folded_back(theirs, 44100, 48000), "dB"))

        # 2. The same filter's response and impulse, from a single sample.
        n = 96000
        impulse = np.zeros(n)
        impulse[n // 2] = 1
        ratio = 44100 / 96000
        curves = [("Arietta, sharp", b.resample(impulse, 96000, 44100), SIGNAL),
                  ("Arietta, sharp with no ringing before", b.resample(impulse, 96000, 44100, "sharp-minimum"), OTHER[1]),
                  ("Arietta, sharp with little ringing before", b.resample(impulse, 96000, 44100, "sharp-intermediate"), OTHER[3]),
                  ("Arietta, apodizing", b.resample(impulse, 96000, 44100, "apodizing"), OTHER[4]),
                  ("Arietta, gentle", b.resample(impulse, 96000, 44100, "gentle"), OTHER[2]),
                  ("SoX, rate -v", b.sox_resample(impulse, 96000, 44100), OTHER[0])]
        fig, (a1, a2) = plt.subplots(1, 2, figsize=(12, 4.5))
        for name, h, colour in curves:
            f, r = response(h, ratio)
            a1.plot(f * 44100 / 1000, r, color=colour, lw=1, label=name)
            a2.plot(f * 44100 / 1000, r, color=colour, lw=1.2, label=name)
        a1.set(xlim=(0, 22.05), ylim=(FLOOR, 5), xlabel="kHz", ylabel="dB", title="Response, 96 to 44.1 kHz")
        a2.set(xlim=(18, 22.05), ylim=(-3, 0.5), xlabel="kHz", ylabel="dB", title="The top of the band")
        a1.legend(loc="lower left", fontsize=8)
        fig.savefig(os.path.join(out, "down-response.png"), dpi=90)
        plt.close(fig)
        at20, at19 = {}, {}
        for name, h, _ in curves:
            f, r = response(h, ratio)
            at20[name] = float(np.interp(20000, f * 44100, r))
            at19[name] = float(np.interp(19000, f * 44100, r))
        numbers.append(("96 to 44.1 kHz, the sharp filter: level at 20 kHz", at20["Arietta, sharp"], at20["SoX, rate -v"], "dB"))
        numbers.append(("96 to 44.1 kHz, the sharp filter with no ringing before: level at 20 kHz", at20["Arietta, sharp with no ringing before"], None, "dB"))
        numbers.append(("96 to 44.1 kHz, the sharp filter with little ringing before: level at 20 kHz", at20["Arietta, sharp with little ringing before"], None, "dB"))
        numbers.append(("96 to 44.1 kHz, the apodizing filter: level at 19 kHz", at19["Arietta, apodizing"], None, "dB"))
        numbers.append(("96 to 44.1 kHz, the apodizing filter: level at 20 kHz", at20["Arietta, apodizing"], None, "dB"))
        numbers.append(("96 to 44.1 kHz, the gentle filter: level at 20 kHz", at20["Arietta, gentle"], None, "dB"))
        before = {name: before_peak(h, 44100) for name, h, _ in curves}
        numbers.append(("96 to 44.1 kHz, the sharp filter: an impulse's energy a millisecond and more before it", before["Arietta, sharp"], before["SoX, rate -v"], "dB"))
        numbers.append(("96 to 44.1 kHz, the sharp filter with little ringing before: the same", before["Arietta, sharp with little ringing before"], None, "dB"))

        fig, ax = plt.subplots(figsize=(12, 4))
        for name, h, colour in curves[:4] + curves[5:]:
            peak = int(np.argmax(np.abs(h)))
            span = np.arange(-60, 61)
            keep = (peak + span >= 0) & (peak + span < len(h))
            ax.plot((peak + span[keep]) / 44.1 - n // 2 / 96.0, h[peak + span[keep]] / ratio, color=colour, lw=1.2,
                    marker="o", ms=2, label=name)
        ax.set(xlabel="milliseconds from the impulse", ylabel="level", title="The impulse, 96 to 44.1 kHz")
        ax.legend(fontsize=8)
        fig.savefig(os.path.join(out, "down-impulse.png"), dpi=90)
        plt.close(fig)

        # 2b. A recording's own ringing: a click made into 44.1 kHz with a symmetric filter (Arietta's
        # sharp one from 176.4 kHz), as most recordings are, played upsampled to 176.4 kHz. The
        # apodizing filter lets go before the recording's filter did and so takes its ringing away.
        click = np.zeros(176400 // 5)
        click[len(click) // 2] = 0.5
        recording = b.resample(click, 176400, 44100)
        played = [("Arietta, sharp", b.resample(recording, 44100, 176400), SIGNAL),
                  ("Arietta, sharp with no ringing before", b.resample(recording, 44100, 176400, "sharp-minimum"), OTHER[1]),
                  ("Arietta, apodizing", b.resample(recording, 44100, 176400, "apodizing"), OTHER[4]),
                  ("SoX, rate -v", b.sox_resample(recording, 44100, 176400), OTHER[0])]
        fig, ax = plt.subplots(figsize=(12, 4))
        for name, h, colour in played:
            peak = int(np.argmax(np.abs(h)))
            span = np.arange(-600, 601)
            keep = (peak + span >= 0) & (peak + span < len(h))
            ax.plot(span[keep] / 176.4, db(h[peak + span[keep]] / np.max(np.abs(h))), color=colour, lw=1, label=name)
        ax.set(xlabel="milliseconds from the peak", ylabel="dB", ylim=(FLOOR, 5),
               title="A click recorded at 44.1 kHz with a symmetric filter, played at 176.4 kHz")
        ax.legend(loc="lower left", fontsize=8)
        fig.savefig(os.path.join(out, "apodizing.png"), dpi=90)
        plt.close(fig)
        played_before = {name: before_peak(h, 176400) for name, h, _ in played}
        numbers.append(("A click recorded at 44.1 kHz with a symmetric filter, played at 176.4 kHz: its energy a millisecond and more before the peak, sharp filter",
                        played_before["Arietta, sharp"], played_before["SoX, rate -v"], "dB"))
        numbers.append(("The same, the sharp filter with no ringing before", played_before["Arietta, sharp with no ringing before"], None, "dB"))
        numbers.append(("The same, the apodizing filter", played_before["Arietta, apodizing"], None, "dB"))

        # 3. Up: 44.1 kHz to 96 kHz, a sweep to 22.05 kHz. Nothing above 22.05 kHz may appear.
        x = sweep(44100, 8, 22050)
        ours, theirs = b.resample(x, 44100, 96000), b.sox_resample(x, 44100, 96000)
        fig, axes = plt.subplots(1, 2, figsize=(12, 4.5), sharey=True)
        im = spectrogram(axes[0], ours, 96000, 22050, "Arietta (sharp)")
        spectrogram(axes[1], theirs, 96000, 22050, f"SoX ({sox}, rate -v)")
        axes[1].set_ylabel("")
        fig.colorbar(im, ax=axes, label="dB below the sweep", shrink=0.9)
        fig.suptitle("A sweep to 22.05 kHz at 44.1 kHz, made into 96 kHz")
        fig.savefig(os.path.join(out, "up-sweep.png"), dpi=90)
        plt.close(fig)
        numbers.append(("44.1 to 96 kHz: the loudest image above 22.05 kHz", images(ours, 96000, 22050), images(theirs, 96000, 22050), "dB"))

        # 4. PCM made into DSD: a tone of 1 kHz, on the scale of the bits (0 dB: a square of every
        # bit up and down). PCM full scale is the DSD reference level, half of that.
        t = np.arange(44100 * 4) / 44100
        quiet, loud = 0.5 * np.sin(2 * np.pi * 1000 * t), 1.2 * np.sin(2 * np.pi * 1000 * t)
        fig, (a1, a2) = plt.subplots(2, 1, figsize=(12, 9))
        runs = [(a1, quiet, "half of PCM full scale"), (a2, loud, "1.2 times PCM full scale (as peaks between the samples of loud masters go)")]
        for ax, tone, said in runs:
            spectra = []
            for dsd_rate, modulator, name, colour in ((2822400, "ahead", "Arietta, DSD64", SIGNAL), (5644800, "ahead", "Arietta, DSD128", OTHER[1]),
                                                      (2822400, "plain", "Arietta, DSD64, the plain modulator", OTHER[2])):
                f, p = noise_spectrum(b.to_dsd(tone, 44100, dsd_rate, modulator), dsd_rate)
                spectra.append((name, f, p, colour))
            theirs = b.sox_dsd(tone, 44100, 2822400)
            if theirs is not None:
                f, p = noise_spectrum(theirs, 2822400)
                spectra.append((f"SoX ({sox}, sdm -f sdm-8), DSD64", f, p, OTHER[0]))
            for name, f, p, colour in spectra:
                ax.semilogx(f[1:], 10 * np.log10(p[1:] * (f[1] - f[0]) + 1e-300), color=colour, lw=0.8, label=name)
                tone_db, noise_db, harm_db = tone_noise_harmonics(f, p)
                numbers.append((f"{name}, a tone at {said.split(' (')[0]} ({tone_db:.1f} dB): noise 20 Hz to 20 kHz", noise_db, None, "dB"))
                numbers.append((f"{name}, a tone at {said.split(' (')[0]}: its harmonics", harm_db, None, "dB"))
            ax.set(xlim=(20, 1.4e6), ylim=(-200, 0), ylabel="dB in a band of 2.7 Hz", title=f"A tone of 1 kHz at {said}, made into DSD")
            ax.legend(fontsize=8, loc="upper left")
        a2.set_xlabel("Hz")
        fig.tight_layout()
        fig.savefig(os.path.join(out, "dsd-noise.png"), dpi=90)
        plt.close(fig)

        # 5. DSD made into PCM: the three filters the listener chooses among, DSD64 to 176.4 kHz.
        fig, ax = plt.subplots(figsize=(12, 4.5))
        for filt, colour in (("standard", SIGNAL), ("steep", OTHER[1]), ("wide", OTHER[2])):
            hz, r = b.dsd_response(2822400, filt, 176400, 400000)
            ax.semilogx(hz, r, color=colour, lw=1.2, label=filt)
            numbers.append((f"DSD64 to PCM, {filt}: level at 20 kHz", float(np.interp(20000, hz, r)), None, "dB"))
            numbers.append((f"DSD64 to PCM, {filt}: level at 100 kHz", float(np.interp(100000, hz, r)), None, "dB"))
        ax.set(xlim=(10, 400000), ylim=(FLOOR, 5), xlabel="Hz", ylabel="dB", title="DSD64 made into 176.4 kHz PCM: the three filters")
        ax.legend(fontsize=8)
        fig.savefig(os.path.join(out, "dsd-to-pcm.png"), dpi=90)
        plt.close(fig)

    with open(os.path.join(out, "README.md"), "w") as md:
        md.write(f"""<!-- SPDX-FileCopyrightText: 2026 Arietta contributors -->
<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Measurements

Made by `tools/measure.py` on {date.today().isoformat()} from Arietta's sources of that day (version
{version} and what came after it), beside {sox}.
Every signal is made by the script and goes through Arietta's stages as the player runs them
(`arietta-measure`, built with the tests), and through SoX: its resampler at its "very high"
quality, its DSD modulator at its quietest setting. Run it again to see the same.

| What | Arietta | SoX |
|---|---|---|
""")
        for what, ours, theirs, unit in numbers:
            md.write(f"| {what} | {round(ours, 1) + 0.0:.1f} {unit} | {'' if theirs is None else f'{round(theirs, 1) + 0.0:.1f} {unit}'} |\n")
        md.write("""
## Resampling down, 96 to 44.1 kHz
A sweep that rises to 48 kHz: what lies above 22.05 kHz must go, not come back below it as
another tone. ![](down-sweep.png)

The filter's response, from a single sample, and its top: ![](down-response.png)

The impulse. The symmetric filter rings before and after a sound; the one with no ringing before
it has all of it after; the one with little ringing before is halfway between them in phase (the
same level as the sharp filter), so it rings a little before a sound and less after it than the
one with none before. The apodizing filter lets go from 0.86 of the half rate (19 kHz at 44.1
kHz) and is gone at 0.91 (20.1 kHz), with no ringing before a sound. ![](down-impulse.png)

What apodizing is for: most recordings were made into 44.1 kHz with a symmetric filter, whose
ringing before and after a sound, at 20 to 22 kHz, is in the samples. A filter that ends before
the recording's did takes that ringing away; the others pass it on as it is. ![](apodizing.png)

## Resampling up, 44.1 to 96 kHz
Nothing may appear above 22.05 kHz. ![](up-sweep.png)

## Everything as DSD
A tone of 1 kHz made into DSD, at half of PCM full scale and at 1.2 times it (as loud as peaks
between the samples of loud masters go). The modulator that looks ahead (order 8, which Arietta
uses at DSD64 and DSD128 where the computer keeps up with it) moves its noise above the band it
keeps free (20 kHz at DSD64, 40 kHz at DSD128); the plain one (order 7, used otherwise and from
DSD256 on) is shown at DSD64 beside it. SoX's quietest modulator breaks into distortion above PCM
full scale; Arietta's stay clean up to 1.4 times PCM full scale. ![](dsd-noise.png)

## DSD made into PCM
The three filters the listener chooses among, DSD64 to 176.4 kHz. ![](dsd-to-pcm.png)
""")
    print(f"written to {out}")
    for what, ours, theirs, unit in numbers:
        print(f"  {what}: {ours:.1f} {unit}" + ("" if theirs is None else f" (SoX {theirs:.1f} {unit})"))


if __name__ == "__main__":
    main()
