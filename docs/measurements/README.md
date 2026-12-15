<!-- SPDX-FileCopyrightText: 2026 Arietta contributors -->
<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Measurements

Made by `tools/measure.py` on 2026-12-15 from Arietta's sources of that day (version
0.4.0 and what came after it), beside SoX_ng v14.8.0.1.
Every signal is made by the script and goes through Arietta's stages as the player runs them
(`arietta-measure`, built with the tests), and through SoX: its resampler at its "very high"
quality, its DSD modulator at its quietest setting. Run it again to see the same.

| What | Arietta | SoX |
|---|---|---|
| 96 to 44.1 kHz: what comes back below 22.05 kHz of a sweep above it | -189.4 dB | -192.8 dB |
| 96 to 44.1 kHz, the sharp filter: level at 20 kHz | 0.0 dB | 0.0 dB |
| 96 to 44.1 kHz, the sharp filter with no ringing before: level at 20 kHz | 0.0 dB |  |
| 96 to 44.1 kHz, the sharp filter with little ringing before: level at 20 kHz | 0.0 dB |  |
| 96 to 44.1 kHz, the apodizing filter: level at 19 kHz | 0.0 dB |  |
| 96 to 44.1 kHz, the apodizing filter: level at 20 kHz | -125.6 dB |  |
| 96 to 44.1 kHz, the gentle filter: level at 20 kHz | -22.6 dB |  |
| 96 to 44.1 kHz, the sharp filter: an impulse's energy a millisecond and more before it | -46.1 dB | -47.5 dB |
| 96 to 44.1 kHz, the sharp filter with little ringing before: the same | -78.1 dB |  |
| A click recorded at 44.1 kHz with a symmetric filter, played at 176.4 kHz: its energy a millisecond and more before the peak, sharp filter | -41.8 dB | -41.9 dB |
| The same, the sharp filter with no ringing before | -84.9 dB |  |
| The same, the apodizing filter | -198.3 dB |  |
| 44.1 to 96 kHz: the loudest image above 22.05 kHz | -187.5 dB | -183.7 dB |
| Arietta, DSD64, a tone at half of PCM full scale (-15.1 dB): noise 20 Hz to 20 kHz | -155.2 dB |  |
| Arietta, DSD64, a tone at half of PCM full scale: its harmonics | -156.0 dB |  |
| Arietta, DSD128, a tone at half of PCM full scale (-15.1 dB): noise 20 Hz to 20 kHz | -160.6 dB |  |
| Arietta, DSD128, a tone at half of PCM full scale: its harmonics | -159.8 dB |  |
| Arietta, DSD64, the plain modulator, a tone at half of PCM full scale (-15.1 dB): noise 20 Hz to 20 kHz | -130.6 dB |  |
| Arietta, DSD64, the plain modulator, a tone at half of PCM full scale: its harmonics | -131.0 dB |  |
| SoX (SoX_ng v14.8.0.1, sdm -f sdm-8), DSD64, a tone at half of PCM full scale (-15.1 dB): noise 20 Hz to 20 kHz | -152.7 dB |  |
| SoX (SoX_ng v14.8.0.1, sdm -f sdm-8), DSD64, a tone at half of PCM full scale: its harmonics | -152.7 dB |  |
| Arietta, DSD64, a tone at 1.2 times PCM full scale (-7.4 dB): noise 20 Hz to 20 kHz | -154.4 dB |  |
| Arietta, DSD64, a tone at 1.2 times PCM full scale: its harmonics | -155.1 dB |  |
| Arietta, DSD128, a tone at 1.2 times PCM full scale (-7.4 dB): noise 20 Hz to 20 kHz | -159.9 dB |  |
| Arietta, DSD128, a tone at 1.2 times PCM full scale: its harmonics | -157.2 dB |  |
| Arietta, DSD64, the plain modulator, a tone at 1.2 times PCM full scale (-7.4 dB): noise 20 Hz to 20 kHz | -133.5 dB |  |
| Arietta, DSD64, the plain modulator, a tone at 1.2 times PCM full scale: its harmonics | -131.8 dB |  |
| SoX (SoX_ng v14.8.0.1, sdm -f sdm-8), DSD64, a tone at 1.2 times PCM full scale (-8.2 dB): noise 20 Hz to 20 kHz | -89.4 dB |  |
| SoX (SoX_ng v14.8.0.1, sdm -f sdm-8), DSD64, a tone at 1.2 times PCM full scale: its harmonics | -30.8 dB |  |
| DSD64 to PCM, standard: level at 20 kHz | 0.0 dB |  |
| DSD64 to PCM, standard: level at 100 kHz | -164.7 dB |  |
| DSD64 to PCM, steep: level at 20 kHz | 0.0 dB |  |
| DSD64 to PCM, steep: level at 100 kHz | -195.8 dB |  |
| DSD64 to PCM, wide: level at 20 kHz | 0.0 dB |  |
| DSD64 to PCM, wide: level at 100 kHz | -167.1 dB |  |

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
