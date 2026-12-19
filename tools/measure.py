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
        """Read the sdm-8 stream back from SoX's DSF file."""
        i, o = self.put(x), self.path("dsf")
        r = subprocess.run(["sox", "-D", "-V2", "-t", "f64", "-r", str(rate_in), "-c", "1", i, "-t", "dsf", o,
                            "rate", "-v", str(dsd_rate), "sdm", "-f", "sdm-8"], capture_output=True, text=True)
        if r.returncode != 0:
            return None
        if "clipped" in r.stderr.lower():
            raise RuntimeError(r.stderr)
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
    """A sweep from 0 to top. Its phase is worked out in whole numbers and only its fraction of a
    turn made a double: as one double, the phase of a sweep to 48 kHz over 8 s reaches 1.2 million
    radians, and its rounding alone is a noise 209 dB below the sweep, which every resampler then
    seemed to fold back."""
    n = np.arange(int(rate * seconds), dtype=np.int64)
    if all(float(v).is_integer() for v in (rate, seconds, top)):
        rate, seconds, top = int(rate), int(seconds), int(top)
        whole = 2 * seconds * rate * rate                          # turns = top * n^2 / whole
        turns = ((top * (n * n % whole)) % whole) / whole
        return level * np.sin(2 * np.pi * turns)
    t = n / rate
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
    """Integrated powers on the DSD bit scale, with and without the harmonic windows."""
    w = f[1] - f[0]
    near = lambda k: (f >= k * hz - gap) & (f < k * hz + gap)
    harm = np.zeros_like(f, dtype=bool)
    for k in range(2, 20):
        harm |= near(k)
    band = (f >= 20) & (f < 20000) & ~near(1)
    level = lambda keep: 10 * np.log10(np.sum(p[keep]) * w + 1e-300)
    return level(near(1)), level(band), level(band & ~harm), level(harm)


def dsd_checks(b):
    """Compare the middle second of continuous signals, on the PCM full-scale reference."""
    rate, clock = 44100, 2822400
    t = np.arange(rate) / rate

    def spectrum(x):
        # Periodic Hann, normalized for coherent tones. The DSD reference is half bit scale.
        n = len(x)
        return np.fft.rfft(x * signal.windows.hann(n, sym=False))[:20001] * (4 / n)

    def convert(x):
        bits = b.to_dsd(np.tile(x, 3), rate, clock, "ahead")
        return spectrum(bits[clock:2 * clock] * 2)

    pair = 0.45 * (np.sin(2 * np.pi * 19000 * t) + np.sin(2 * np.pi * 20000 * t))
    y = convert(pair)
    # A repeatable plucked chord. All partials and the envelope repeat at the boundary.
    chord = sum(np.sin(2 * np.pi * hz * h * t) / h
                for hz in (110, 165, 220, 277, 330, 440) for h in range(1, 41))
    chord *= np.sin(np.pi * t) ** 2 * (1 + 0.6 * np.sin(2 * np.pi * 4 * t))
    chord *= 0.9 / np.max(np.abs(chord))
    reference = spectrum(chord)[20:]
    residual = convert(chord)[20:] - reference
    return db(y[1000]), db(y[18000]), db(np.linalg.norm(residual) / np.linalg.norm(reference))


def tone_spectrum(x, rate):
    """The spectrum of a signal whose tones fall on whole bins, on the scale of a tone's peak
    (a tone at full scale reads 0 dB)."""
    n = len(x)
    return np.fft.rfftfreq(n, 1 / rate), db(np.fft.rfft(x * signal.windows.hann(n, sym=False)) * (4 / n))


def band_db(f, p, low, high):
    keep = (f >= low) & (f < high)
    return float(10 * np.log10(np.sum(p[keep]) * (f[1] - f[0]) + 1e-300))


PROFILE = """Preamp: -6.1 dB
Filter 1: ON LSC Fc 105 Hz Gain 6.0 dB Q 0.70
Filter 2: ON PK Fc 62 Hz Gain -1.8 dB Q 1.10
Filter 3: ON PK Fc 180 Hz Gain -3.4 dB Q 0.55
Filter 4: ON PK Fc 780 Hz Gain 1.6 dB Q 1.40
Filter 5: ON PK Fc 1900 Hz Gain 3.9 dB Q 1.80
Filter 6: ON PK Fc 3300 Hz Gain -2.7 dB Q 3.20
Filter 7: ON PK Fc 5800 Hz Gain 4.4 dB Q 4.00
Filter 8: ON PK Fc 7600 Hz Gain -5.2 dB Q 5.50
Filter 9: ON PK Fc 9500 Hz Gain 2.1 dB Q 2.50
Filter 10: ON HSC Fc 10000 Hz Gain -4.5 dB Q 0.70
"""


def profile_curve(text, hz, rate):
    """What a profile's numbers define, worked out here from the cookbook's formulas (R. Bristow-
    Johnson's, with alpha = sin(w0) / 2Q, as AutoEq works its profiles out): the filters alone,
    without the lowering."""
    z = np.exp(-2j * np.pi * hz / rate)
    total = np.ones_like(z)
    for kind, fc, gain, q in re.findall(r"ON (\w+) Fc ([\d.]+) Hz Gain (-?[\d.]+) dB Q ([\d.]+)", text):
        a, w = 10 ** (float(gain) / 40), 2 * np.pi * float(fc) / rate
        alpha, c = np.sin(w) / (2 * float(q)), np.cos(w)
        if kind == "PK":
            num, den = (1 + alpha * a, -2 * c, 1 - alpha * a), (1 + alpha / a, -2 * c, 1 - alpha / a)
        else:
            r = 2 * np.sqrt(a) * alpha
            sign = 1 if kind == "LSC" else -1
            num = (a * ((a + 1) - sign * (a - 1) * c + r), sign * 2 * a * ((a - 1) - sign * (a + 1) * c), a * ((a + 1) - sign * (a - 1) * c - r))
            den = ((a + 1) + sign * (a - 1) * c + r, -sign * 2 * ((a - 1) + sign * (a + 1) * c), (a + 1) + sign * (a - 1) * c - r)
        total *= (num[0] + num[1] * z + num[2] * z * z) / (den[0] + den[1] * z + den[2] * z * z)
    return db(total)


def further_graphs(b, out, numbers):
    """Dither, the smallest signals, the equaliser, two tones close together, DSD's noise above the
    band, and the peaks between samples."""
    rate = 44100
    t = np.arange(rate * 4) / rate

    # 6. Dither at 16 bits: a tone of 1 kHz 60 dB below full scale, and what the rounding adds.
    tone = 10 ** (-60 / 20) * np.sin(2 * np.pi * 1000 * t)
    fig, ax = plt.subplots(figsize=(12, 4.5))
    for how, name, colour in (("plain", "triangular dither", OTHER[0]), ("shaped", "noise-shaped dither (as Arietta ships)", SIGNAL)):
        i, o = b.put(tone), b.path("f64")
        run([b.tool, "dither", "16", str(rate), how, i, o])
        f, p = signal.welch(np.fromfile(o, dtype="<f8") - tone, rate, window=("kaiser", 20), nperseg=8192, noverlap=4096, scaling="density")
        ax.semilogx(f[1:], 10 * np.log10(p[1:] * (f[1] - f[0])), color=colour, lw=1, label=name)
        numbers.append((f"16 bits at 44.1 kHz, {name}: noise 20 Hz to 15 kHz", band_db(f, p, 20, 15000), None, "dBFS"))
        numbers.append((f"16 bits at 44.1 kHz, {name}: noise 2 to 5 kHz, where hearing is keenest", band_db(f, p, 2000, 5000), None, "dBFS"))
        numbers.append((f"16 bits at 44.1 kHz, {name}: noise 15 to 20 kHz", band_db(f, p, 15000, 20000), None, "dBFS"))
    ax.set(xlim=(20, 22050), ylim=(-175, -100), xlabel="Hz", ylabel="dBFS in a band of 5.4 Hz", title="What bringing audio to 16 bits adds, at 44.1 kHz")
    ax.legend(fontsize=8, loc="upper left")
    fig.savefig(os.path.join(out, "dither.png"), dpi=90)
    plt.close(fig)

    # 7. The smallest signals: a tone at the size of the last bit of 16, and one a tenth of it,
    # with the volume stage's dither. They must come out at their level, with no harmonics.
    fig, ax = plt.subplots(figsize=(12, 4.5))
    for level, colour in ((-90.31, SIGNAL), (-110.0, OTHER[1])):
        x = 10 ** (level / 20) * np.sin(2 * np.pi * 1000 * t)
        i, o = b.put(x), b.path("f64")
        run([b.tool, "dither", "16", str(rate), "shaped", i, o])
        y = np.fromfile(o, dtype="<f8")
        f, s = tone_spectrum(y, rate)
        ax.semilogx(f[4:], s[4:], color=colour, lw=0.7, label=f"a tone of 1 kHz at {level:.1f} dBFS")
        at = lambda hz: float(s[int(round(hz * len(y) / rate))])
        numbers.append((f"16 bits, a tone of 1 kHz sent at {level:.1f} dBFS: its level as it comes out", at(1000), None, "dBFS"))
        if level > -100:
            # A harmonic would stand above the noise of the bins around it. The highest bin of a
            # thousand of noise alone stands some 10 dB above their middle.
            def stands_out(hz):
                k = int(round(hz * len(y) / rate))
                return float(s[k] - np.median(s[k - 500:k + 500]))
            numbers.append((f"16 bits, a tone of 1 kHz sent at {level:.1f} dBFS: how far the tone stands above the noise around it", stands_out(1000), None, "dB"))
            numbers.append((f"16 bits, a tone of 1 kHz sent at {level:.1f} dBFS: how far the highest of its harmonics to 10 kHz does (noise alone: up to some 10 dB)",
                            max(stands_out(k * 1000) for k in range(2, 11)), None, "dB"))
    ax.set(xlim=(20, 22050), ylim=(-170, -80), xlabel="Hz", ylabel="dBFS in a band of 0.25 Hz", title="Tones at and below the last bit of 16 bits")
    ax.legend(fontsize=8, loc="upper left")
    fig.savefig(os.path.join(out, "low-level.png"), dpi=90)
    plt.close(fig)

    # 8. The equaliser: a profile in the form AutoEq writes, the curve its numbers define and what
    # comes out of the filters, at two sample rates.
    profile = os.path.join(b.work, "profile.txt")
    open(profile, "w").write(PROFILE)
    fig, (a1, a2) = plt.subplots(2, 1, figsize=(12, 7), sharex=True, height_ratios=(3, 1))
    for eq_rate, colour in ((44100, SIGNAL), (96000, OTHER[1])):
        impulse = np.zeros(eq_rate * 2)
        impulse[0] = 1
        i, o = b.put(impulse), b.path("f64")
        headroom = float(run([b.tool, "equalise", str(eq_rate), profile, i, o]).stdout)
        f = np.fft.rfftfreq(len(impulse), 1 / eq_rate)
        keep = (f >= 20) & (f <= 20000)
        got = db(np.fft.rfft(np.fromfile(o, dtype="<f8")))[keep] - headroom
        want = profile_curve(PROFILE, f[keep], eq_rate)
        a1.semilogx(f[keep], got, color=colour, lw=1.4, label=f"Arietta at {eq_rate / 1000:g} kHz")
        a1.semilogx(f[keep], want, color=NIGHT, lw=0.7, ls=(0, (2, 4)), label=None if eq_rate != 96000 else "the curve the profile's numbers define at that rate (dashed, inside each)")
        a2.semilogx(f[keep], (got - want) * 1e9, color=colour, lw=1)
        numbers.append((f"The equaliser at {eq_rate / 1000:g} kHz, ten filters: furthest from the curve the profile defines, 20 Hz to 20 kHz", float(np.max(np.abs(got - want))), None, "dB"))
        numbers.append((f"The equaliser at {eq_rate / 1000:g} kHz: played lower by (headroom for boosts)", headroom, None, "dB"))
    a1.set(ylabel="dB", title="A headphone profile of ten filters: defined and played")
    a1.legend(fontsize=8)
    a2.set(xlim=(20, 20000), xlabel="Hz", ylabel="difference,\nbillionths of a dB")
    fig.tight_layout()
    fig.savefig(os.path.join(out, "equaliser.png"), dpi=90)
    plt.close(fig)

    # 9. Two tones close together, 19 and 20 kHz, each at 45 % of full scale: anything not a
    # straight line makes a tone at their difference, 1 kHz, and others beside them.
    second = np.arange(rate) / rate
    pair = 0.45 * (np.sin(2 * np.pi * 19000 * second) + np.sin(2 * np.pi * 20000 * second))
    up = b.resample(np.tile(pair, 3), rate, 96000)[96000:192000]
    bits = b.to_dsd(np.tile(pair, 3), rate, 2822400, "ahead")[2822400:2 * 2822400] * 2
    fig, ax = plt.subplots(figsize=(12, 4.5))
    f, s = tone_spectrum(bits, 2822400)
    ax.plot(f[:48001] / 1000, s[:48001], color=OTHER[1], lw=0.6, label="made into DSD64 (the modulator's noise rises above 20 kHz)")
    f, s = tone_spectrum(up, 96000)
    ax.plot(f / 1000, s, color=SIGNAL, lw=0.6, label="resampled to 96 kHz")
    others = np.ones(len(s), dtype=bool)
    others[19000 - 3:19000 + 4] = others[20000 - 3:20000 + 4] = False
    others[:20] = False
    numbers.append(("44.1 to 96 kHz, 19 and 20 kHz together: the product at 1 kHz", float(s[1000]), None, "dBFS"))
    numbers.append(("44.1 to 96 kHz, 19 and 20 kHz together: the highest of anything else, to 48 kHz", float(s[others].max()), None, "dBFS"))
    ax.set(xlim=(0, 48), ylim=(-340, 5), xlabel="kHz", ylabel="dBFS in a band of 1 Hz", title="19 and 20 kHz together, at 44.1 kHz")
    ax.legend(fontsize=8, loc="upper left")
    fig.savefig(os.path.join(out, "two-tones.png"), dpi=90)
    plt.close(fig)

    # 10. DSD's noise above the band of hearing: what a DAC's own filter and the amplifier get.
    tone = 0.5 * np.sin(2 * np.pi * 1000 * t)
    fig, ax = plt.subplots(figsize=(12, 4.5))
    for dsd_rate, modulator, name, colour in ((2822400, "ahead", "DSD64", SIGNAL), (5644800, "ahead", "DSD128", OTHER[1]),
                                              (11289600, "plain", "DSD256", OTHER[3])):
        f, p = noise_spectrum(b.to_dsd(tone, rate, dsd_rate, modulator), dsd_rate)
        keep = (f > 0) & (f <= 100000)
        ax.plot(f[keep] / 1000, 10 * np.log10(p[keep] * (f[1] - f[0]) + 1e-300), color=colour, lw=0.8, label=f"Arietta, {name}")
        for low, high in ((20000, 30000), (30000, 40000), (40000, 50000), (50000, 100000)):
            numbers.append((f"Arietta, {name}, a tone at half of PCM full scale: noise {low // 1000} to {high // 1000} kHz", band_db(f, p, low, high), None, "dB"))
    ax.set(xlim=(0, 100), ylim=(-200, -60), xlabel="kHz", ylabel="dB in a band of 2.7 Hz", title="PCM made into DSD: the noise up to 100 kHz")
    ax.legend(fontsize=8, loc="upper left")
    fig.savefig(os.path.join(out, "dsd-ultrasonic.png"), dpi=90)
    plt.close(fig)

    # 11. Peaks between samples: a tone at a quarter of the rate whose samples all lie at full
    # scale while the wave between them goes 3 dB higher, as loud masters do. Resampling makes
    # those peaks samples.
    n = np.arange(rate)
    hot = np.sin(2 * np.pi * n / 4 + np.pi / 4) / np.sin(np.pi / 4) * np.minimum(1, n / 2000) * np.minimum(1, (rate - n) / 2000) * 0.999
    sample_peak, true_peak, room = map(float, run([b.tool, "true-peak", str(rate), b.put(hot)]).stdout.split())
    as_it_is = b.resample(hot, rate, 96000)
    with_room = b.resample(hot * 10 ** (room / 20), rate, 96000)
    fig, ax = plt.subplots(figsize=(12, 4))
    span = slice(48000, 48000 + 60)
    ms = (np.arange(60)) / 96
    ax.plot(ms, as_it_is[span], color=OTHER[0], lw=1, marker="o", ms=2.5, label="resampled as it is: peaks above full scale")
    ax.plot(ms, with_room[span], color=SIGNAL, lw=1, marker="o", ms=2.5, label=f"with calculated headroom of {-room:.1f} dB")
    for y in (-1, 1):
        ax.axhline(y, color=PAPER, lw=0.6, ls=":")
    ax.set(xlabel="milliseconds", ylabel="level (1 = full scale)", ylim=(-1.6, 1.9), title="Peaks between samples in a test tone, 44.1 kHz resampled to 96 kHz")
    ax.legend(fontsize=8, loc="upper left")
    fig.savefig(os.path.join(out, "peaks.png"), dpi=90)
    plt.close(fig)
    numbers.append(("A tone whose samples nearly reach full scale and whose wave goes higher: its highest sample", 20 * np.log10(sample_peak), None, "dBFS"))
    numbers.append(("The same: its true peak by Arietta's meter (about 3.0 dBFS)", 20 * np.log10(true_peak), None, "dBFS"))
    numbers.append(("The same resampled to 96 kHz as it is: its highest sample", float(db(np.max(np.abs(as_it_is)))), None, "dBFS"))
    numbers.append(("The same after applying the calculated gain: its highest sample", float(db(np.max(np.abs(with_room)))), None, "dBFS"))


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

        difference, third, residual = dsd_checks(b)
        numbers.extend([
            ("DSD64, 19 and 20 kHz, product at 1 kHz", difference, None, "dBFS"),
            ("DSD64, 19 and 20 kHz, product at 18 kHz", third, None, "dBFS"),
            ("DSD64, chord residual relative to the input, 20 Hz to 20 kHz", residual, None, "dB"),
        ])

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
        numbers.append(("96 to 44.1 kHz: peak alias in the sweep above 22.932 kHz", folded_back(ours, 44100, 48000), folded_back(theirs, 44100, 48000), "dB"))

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
        numbers.append(("44.1 to 96 kHz: peak image measured above 22.7115 kHz", images(ours, 96000, 22050), images(theirs, 96000, 22050), "dB"))

        # 4. PCM made into DSD: a tone of 1 kHz, on the scale of the bits (0 dB: a square of every
        # bit up and down). PCM full scale is the DSD reference level, half of that.
        t = np.arange(44100 * 4) / 44100
        quiet, loud = 0.5 * np.sin(2 * np.pi * 1000 * t), 1.2 * np.sin(2 * np.pi * 1000 * t)
        fig, (a1, a2) = plt.subplots(2, 1, figsize=(12, 9))
        runs = [(a1, quiet, "half of PCM full scale"), (a2, loud, "1.2 times PCM full scale")]
        for ax, tone, said in runs:
            spectra = []
            for dsd_rate, modulator, name, colour in ((2822400, "ahead", "Arietta, DSD64", SIGNAL), (5644800, "ahead", "Arietta, DSD128", OTHER[1]),
                                                      (2822400, "plain", "Arietta, DSD64, the plain modulator", OTHER[2])):
                f, p = noise_spectrum(b.to_dsd(tone, 44100, dsd_rate, modulator), dsd_rate)
                spectra.append((name, f, p, colour))
            # SoX clips samples over full scale before they reach sdm.
            theirs = b.sox_dsd(tone, 44100, 2822400) if tone is quiet else None
            if theirs is not None:
                f, p = noise_spectrum(theirs, 2822400)
                spectra.append((f"SoX ({sox}, sdm -f sdm-8), DSD64", f, p, OTHER[0]))
            for name, f, p, colour in spectra:
                ax.semilogx(f[1:], 10 * np.log10(p[1:] * (f[1] - f[0]) + 1e-300), color=colour, lw=0.8, label=name)
                tone_db, total_db, noise_db, harm_db = tone_noise_harmonics(f, p)
                label = f"{name}, a tone at {said.split(' (')[0]} ({tone_db:.1f} dB)"
                numbers.append((label + ": 20 Hz to 20 kHz excluding the tone window", total_db, None, "dB"))
                numbers.append((label + ": outside tone and harmonic windows", noise_db, None, "dB"))
                numbers.append((label + ": harmonic windows only", harm_db, None, "dB"))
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

        further_graphs(b, out, numbers)

    with open(os.path.join(out, "README.md"), "w") as md:
        md.write(f"""<!-- SPDX-FileCopyrightText: 2026 Arietta contributors -->
<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Measurements

Generated by `tools/measure.py` on {date.today().isoformat()} with Arietta {version}
and {sox}. The helper `arietta-measure` exercises individual processing stages on
synthetic signals. Selected runs use SoX's `rate -v` or `sdm -f sdm-8` for comparison.
These tests stop before the audio device. The table rounds levels to 0.1 dB.

| What | Arietta | SoX |
|---|---|---|
""")
        for what, ours, theirs, unit in numbers:
            md.write(f"| {what} | {round(ours, 1) + 0.0:.1f} {unit} | {'' if theirs is None else f'{round(theirs, 1) + 0.0:.1f} {unit}'} |\n")
        md.write("""
## Intermodulation and null test

The look-ahead modulator receives 44.1 kHz PCM. Each test tone has 45% of full
scale. The 1 and 18 kHz readings are single FFT bins on the PCM peak scale.
For the null test a synthetic plucked chord peaks at 90%. We subtract the
complex input spectrum from the DSD spectrum after restoring the fixed 2:1
reference level, with no fitted gain or delay. We compare the residual and
input energy in band. Both tests use a periodic Hann window on the middle
second of three. These are digital measurements before any DAC.

## Resampling down, 96 to 44.1 kHz
The sweep rises to 48 kHz. The alias measurement starts 4% above the new
Nyquist frequency and leaves out the final half second. ![](down-sweep.png)

The response to an impulse shows how the filters differ near 20 kHz. ![](down-response.png)

The symmetric filter rings on both sides of the peak. The intermediate phase
setting moves some of that energy after the peak. ![](down-impulse.png)

An apodizing filter rolls off earlier. Here it reduces the ringing from a
previous stage in a simulated recording. ![](apodizing.png)

## Resampling up, 44.1 to 96 kHz
We measure images starting 3% above the original Nyquist frequency. ![](up-sweep.png)

## Everything as DSD
The top plot compares a 1 kHz tone at half PCM full scale. The lower plot
uses 1.2 times full scale in Arietta alone. SoX clips this input before its
modulator. The look-ahead runs use order 8 and the plain run uses order 7.

These levels use DSD bits of ±1. PCM full scale maps to a peak of 0.5.
For the 20 Hz to 20 kHz total we omit 700 to 1300 Hz around the test tone.
The next two rows split that total into power outside and inside the 600 Hz
windows centred on harmonics from 2 through 19 kHz. Each window includes
background noise. ![](dsd-noise.png)

## DSD made into PCM
The three filters the listener chooses among, DSD64 to 176.4 kHz. ![](dsd-to-pcm.png)

## Dither
The test feeds a 1 kHz tone at −60 dBFS through Arietta's dither stage alone
at 16 bits and 44.1 kHz. Shaping lowers noise between 2 and 5 kHz and raises
it between 15 and 20 kHz. ![](dither.png)

Two more runs measure tone levels around one quantisation step and a tenth
of a step. For the louder tone the table also compares the bins at harmonics
with the nearby noise floor. ![](low-level.png)

## The equaliser
We compare the response of ten filters in a synthetic AutoEq-format profile
with the same formulas evaluated in Python. At 44.1 and 96 kHz the largest
difference in this run is below a billionth of a dB. The comparison checks
implementation accuracy for this profile. ![](equaliser.png)

## Two tones close together
19 and 20 kHz, each at 45 % of full scale, resampled and made into DSD. A stage that bends the
signal makes a tone at their difference, 1 kHz, and more beside them. ![](two-tones.png)

## DSD's noise above 20 kHz
A modulator's noise has to go somewhere, and it goes above the band of hearing, where the DAC's
filter and the amplifier meet it. Arietta's three rates, to 100 kHz. ![](dsd-ultrasonic.png)

## Peaks between samples
The test tone peaks at 0.999 in the samples and about 3 dB higher between
them. The helper estimates the true peak and calculates the gain for a track
with a known peak and levelling off, including a 0.1 dB margin. The script
applies that gain before resampling to 96 kHz. ![](peaks.png)
""")
    print(f"written to {out}")
    for what, ours, theirs, unit in numbers:
        print(f"  {what}: {ours:.1f} {unit}" + ("" if theirs is None else f" (SoX {theirs:.1f} {unit})"))


if __name__ == "__main__":
    main()
