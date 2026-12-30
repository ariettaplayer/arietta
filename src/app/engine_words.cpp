// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine_words.h"

#include <QLocale>
#include <QRegularExpression>

#include <algorithm>
#include <cstring>
#include <vector>

namespace {

// What stands at each place of a sentence, a letter for each: n a name (or what else is shown as it is), c a count, d a number,
// q a number with its unit, r a reason or another sentence of these, s stages ("the equaliser and the crossfeed"), f what is
// sent to a player ("WAV, 44.1 kHz, 16 bits"), l a list of names. Only what is marked is ever put into other words: a file may be called anything.
struct Row {
	const char* kinds;
	const char* english;
};
const Row kSentences[] = {
// (The sentences.)
    {"", QT_TRANSLATE_NOOP("EngineWords", "the sound system changed outputs during playback. A brief interruption is possible.")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "%1 sample(s) went above full scale in decoding, as loud masters do in lossy files (measured by Arietta, it is played just low enough for them)")},
    {"cs", QT_TRANSLATE_NOOP("EngineWords", "%1 sample(s) went above full scale behind %2")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "%1 sample(s) went above full scale in the conversion from DSD")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "%1 sample(s) went above full scale in the conversion from DSD (6 dB up)")},
    {"cc", QT_TRANSLATE_NOOP("EngineWords", "%1 sample(s) were at or beyond full scale and were clipped in the reduction to %2 bits")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "%1 sample(s) went above full scale after resampling")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "%1 sample(s) were louder than DSD can carry and were rounded off")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "%1 time(s) the modulator that makes the DSD was driven too hard and distorted for a moment")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", "the output ran out of audio for %1 in total")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "recovered from %1 device underrun")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "recovered from %1 device underruns")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "native DSD has no volume in the player: the volume stays at full, the DAC's own applies")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "%1; carrying on another way")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "output failed: %1")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "this output does not take the %1 stream as it is now (%2); decoding it here instead")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "a station is heard as it comes, at its own speed and pitch")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "this output has no loudspeakers for all the channels of this audio (%1)")},
    {"rn", QT_TRANSLATE_NOOP("EngineWords", "%1, and this audio is %2")},
    {"rn", QT_TRANSLATE_NOOP("EngineWords", "%1; Arietta mixes it down to %2 itself")},
    {"rn", QT_TRANSLATE_NOOP("EngineWords", "%1; Arietta mixes it down to %2 itself, for which the DSD is converted to PCM")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the volume is turned down, which DSD as DSD cannot follow: the DSD is converted to PCM for that and made into %1 again")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the volume is turned down, which DSD as DSD cannot follow: converting DSD to PCM meanwhile")},
    {"sn", QT_TRANSLATE_NOOP("EngineWords", "%1 is on: the DSD is converted to PCM for that and made into %2 again")},
    {"sn", QT_TRANSLATE_NOOP("EngineWords", "%1 are on: the DSD is converted to PCM for that and made into %2 again")},
    {"s", QT_TRANSLATE_NOOP("EngineWords", "%1 is on and works on PCM only: converting DSD to PCM meanwhile")},
    {"s", QT_TRANSLATE_NOOP("EngineWords", "%1 are on and work on PCM only: converting DSD to PCM meanwhile")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "playing DSD as loud as the rest: it is converted to PCM for that and made into %1 again")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "playing DSD as loud as the rest means converting it to PCM, as asked")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the volume is turned down, and the device's own volume cannot follow it now: the DSD is converted to PCM for that and made into %1 again")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the volume is turned down, and the device's own volume cannot follow it now: converting DSD to PCM meanwhile")},
    {"s", QT_TRANSLATE_NOOP("EngineWords", "%1 does not reach DSD that goes out as DSD")},
    {"s", QT_TRANSLATE_NOOP("EngineWords", "%1 do not reach DSD that goes out as DSD")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "this output does not take native DSD now (%1); converting DSD to PCM instead")},
    {"rn", QT_TRANSLATE_NOOP("EngineWords", "this output does not take native DSD now (%1); converting DSD to PCM instead, and that to %2")},
    {"qq", QT_TRANSLATE_NOOP("EngineWords", "upsampling to %1 was asked for, which this output does not take: %2 goes out as it is")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "this DSD format cannot be converted to PCM")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", "the correction filter cannot be brought to %1: this is played without it")},
    {"cc", QT_TRANSLATE_NOOP("EngineWords", "the correction filter is made for %1 channels and this audio has %2: it is played without it")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the volume is turned down, which DSD cannot follow: playing PCM meanwhile")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "this output does not take %1 now (%2): playing PCM instead")},
    {"qn", QT_TRANSLATE_NOOP("EngineWords", "%1 PCM cannot be made into %2: playing PCM instead")},
    {"qq", QT_TRANSLATE_NOOP("EngineWords", "the sound system runs at %1 and would resample this %2 audio; Arietta does it instead, with its own filter")},
    {"qq", QT_TRANSLATE_NOOP("EngineWords", "this output does not take this audio at %1; Arietta resamples to %2, with its own filter")},
    {"qq", QT_TRANSLATE_NOOP("EngineWords", "this output cannot run at %1; Arietta resamples to %2, with its own filter")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "reducing the audio to %1 bits with dither, as asked")},
    {"cc", QT_TRANSLATE_NOOP("EngineWords", "the device takes %1 bits; Arietta reduces the audio to %2 bits with dither, instead of letting the sound system round the rest away")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the volume is turned down, which a stream handed to the receiver as it is cannot follow: the %1 stream is decoded here meanwhile")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "the volume is turned down, which a stream handed to the receiver as it is cannot follow: the %1 stream is decoded here meanwhile, without %2")},
    {"sn", QT_TRANSLATE_NOOP("EngineWords", "%1 is on, which a stream handed to the receiver as it is would go past: the %2 stream is decoded here meanwhile")},
    {"sn", QT_TRANSLATE_NOOP("EngineWords", "%1 are on, which a stream handed to the receiver as it is would go past: the %2 stream is decoded here meanwhile")},
    {"snn", QT_TRANSLATE_NOOP("EngineWords", "%1 is on, which a stream handed to the receiver as it is would go past: the %2 stream is decoded here meanwhile, without %3")},
    {"snn", QT_TRANSLATE_NOOP("EngineWords", "%1 are on, which a stream handed to the receiver as it is would go past: the %2 stream is decoded here meanwhile, without %3")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "The receiver is given the DTS core of this DTS-HD track, without what DTS-HD adds to it: it decodes DTS, and not DTS-HD over this output")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "The receiver is given the DTS core of this DTS-HD track, without what DTS-HD adds to it (DTS:X among it): it decodes DTS, and not DTS-HD over this output")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "%1 piece(s) of audio are damaged or missing (skipped or played as silence)")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "its audio changes its kind again and again (%1, %2), as damaged data does; it ends here")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "the audio changes from %1 to %2 here; it plays on in a stream of that kind")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the station changed its kind of audio; it plays on as it sends it now")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the equaliser")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the correction filter")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the mono mix")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the crossfeed")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the change of speed")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the change of pitch")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the de-emphasis")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "a track on a server")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "cannot connect to PipeWire: %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "timed out waiting for PipeWire to accept the stream")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the path to the device could not be checked")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the chosen output (%1) is no longer there (unplugged or switched off?)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the connection to the sound system was lost")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the default output is another one now, which does not take this DSD")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "DSD over PCM had to stop: %1")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "DSD over PCM is not possible: %1")},
    {"ff", QT_TRANSLATE_NOOP("EngineWords", "the output now takes DSD another way (%1 before, %2 now)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the output stopped taking audio (was the device unplugged or switched off?)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device stopped taking audio (was it unplugged or switched off?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the device %1 is in use by another program")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "the device %1 is in use: %2")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "there is no device %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the device %1 leads to PipeWire, which is not running")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "cannot open %1: %2")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "cannot open %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the device %1 cannot be set up")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "it needs a hardware device (\"hw:...\"), which passes the samples on untouched; %1 is not one")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "it needs a hardware device (\"hw:...\"), which passes the words on untouched; %1 is not one")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "it is allowed for another output, not for \"%1\"")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "this output cannot be marked as carrying data and not sound, without which no stream is handed to a receiver")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the device %1 does not take native DSD")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "%1: its clock is not valid at that rate (set to an outside clock that is not there?)")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "the device refused the settings: %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device reports no buffer")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "the device has its channels in another order (%1) than the audio (%2)")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "the device does not start (%1)")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "the device does not start: %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device is gone (unplugged or switched off?)")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "the device reported: %1")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "the sound card (%1) whose output %2 is connected to is not there")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "more than one output of this computer has a %1 connected, and by name they cannot be told apart: choose one of them anew")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 is not connected at the moment: it is switched off or in standby, or its cable is out. Nothing is played anywhere else instead")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "ALSA's default device: %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 holds the device and will not let go of it")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 holds the device and did not give it up")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "another program")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "PipeWire offers no outputs")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "PipeWire is not there (%1)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "ASIO® drivers are Windows' (there are none on Linux)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device is in use (another program has it to itself, or, for the exclusive way, other programs play through it)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Windows' sound settings do not let programs have this device to themselves (its properties, Advanced: \"Allow applications to take exclusive control of this device\")")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device does not take this format")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device is gone (unplugged, switched off or disabled?)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device's settings were changed while it played")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Windows' audio service is not running")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Windows could not open the device")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Windows' audio engine is overloaded")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "out of memory")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "access denied")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "streams for a receiver to decode do not go through this output yet")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Windows has no native DSD, and DSD over PCM is not switched on for this output")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "DSD over PCM needs the device to itself (the exclusive way): through Windows' audio engine it cannot be kept intact")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "this DSD rate cannot be sent as DSD over PCM")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the device cannot wake Arietta (%1)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the device takes no audio (%1)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Windows' COM could not be started for the sound")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "Windows' list of sound devices cannot be read (%1)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Windows has no sound output to play to")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "this output is not there (unplugged, switched off or disabled?)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "this output is not available now (unplugged, switched off or disabled?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the device cannot be opened (%1)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the device cannot be asked for its format (%1)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the device would not open (%1)")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", "the device does not take the carrier of DSD over PCM (%1, 24 bits)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "Windows' default output is now %1; the music goes on there")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "another one")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the device would not start again after the pause (%1)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device would not start again after the pause")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "there is no ASIO® driver called \"%1\" (uninstalled?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver \"%1\" is registered wrongly")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver \"%1\" would not start: %2")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver \"%1\" would not start")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "no ASIO® driver is installed")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "streams for a receiver to decode do not go through an ASIO® driver")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® output takes one or two channels, and the audio has %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Windows' COM could not be started for the ASIO® driver")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "another ASIO® driver plays in Arietta now")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver takes no native DSD at %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver takes no native DSD")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver does not take the carrier of DSD over PCM (%1)")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver does not take %1")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver would not be set to %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver does not say what its outputs take")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver takes samples of a kind Arietta does not write (ASIO's type %1)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver's DSD mode takes %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver takes DSD in its PCM mode")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "DSD over PCM needs 24 bits or more in whole numbers, and the ASIO® driver takes %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver names no buffer size")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver's buffer is no whole number of bytes of DSD")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver would not make its buffers: %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver would not make its buffers")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver made no buffers")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver would not start: %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver would not start")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver asked to be opened again (its settings were changed?)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver lost its clock")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver now runs at %1, set from outside Arietta")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver stopped asking for audio (was the device unplugged or switched off?)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver would not start again after the pause")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver stopped taking audio (was the device unplugged or switched off?)")},
    {"rf", QT_TRANSLATE_NOOP("EngineWords", "%1. It played none of what it was sent (%2). It may show the reason on its own screen; what it is sent at the most is a choice under Settings, Output (\"Sent at most\")")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "DSD is not sent as DSD to this network player")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 is above what is sent to this network player as DSD")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 does not say that it takes DSD")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "%1 says it takes DSD and did not play %2 when it was sent it")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "%1 did not play %2 when it was sent it")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "a network player")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "The network player")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 is sent two channels over the network (network players take no more)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "a coded stream is not sent to a player on the network")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "no network player is chosen")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "%1 cannot be reached: %2")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "a network player is sent DSD in two channels")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "a network player is sent two channels")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the rate is above what is sent to this network player")},
    {"rq", QT_TRANSLATE_NOOP("EngineWords", "%1; at the next try it is sent nothing above %2")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "48 kHz and 16 bits")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "%1. It has not looked at it either: it may be busy, or still be starting its program for this. \"Play\" tries again")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 went to the next track before this one was over; from now on it is told of each when its time has come")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "%1 cannot be reached (%2). If it stays that way, switch it off and on: its network part may have stopped")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it answers nothing that makes sense")},
    {"nf", QT_TRANSLATE_NOOP("EngineWords", "%1 did not take what it was sent (%2)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 does not answer any more. If it does not come back by itself, switch it off and on: its network part may have stopped")},
    {"nf", QT_TRANSLATE_NOOP("EngineWords", "%1 did not come for what it was told to fetch (%2)")},
    {"nf", QT_TRANSLATE_NOOP("EngineWords", "%1 says that it cannot play what it was sent (%2)")},
    {"nf", QT_TRANSLATE_NOOP("EngineWords", "%1 says that it plays, and has not fetched what it would need for that (%2)")},
    {"nnn", QT_TRANSLATE_NOOP("EngineWords", "%1 was told to fetch the music from this computer and has not come for it. A firewall on this computer is the usual reason: it must let the player in at port %2 (with ufw: %3)")},
    {"nf", QT_TRANSLATE_NOOP("EngineWords", "%1 took the beginning of what it was sent and paused by itself (%2)")},
    {"nf", QT_TRANSLATE_NOOP("EngineWords", "%1 says that it plays, and has got no further for a while (%2)")},
    {"nf", QT_TRANSLATE_NOOP("EngineWords", "%1 says that it plays, and has got no further for a while (%2). It was given the same once more, and stood still again: it may be showing something else")},
    {"nf", QT_TRANSLATE_NOOP("EngineWords", "%1 has let go of what it was sent after its beginning (%2)")},
    {"nf", QT_TRANSLATE_NOOP("EngineWords", "%1 says that it plays, and has only taken the beginning of what it was sent (%2)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 played something else when it last said what it plays (another program plays to it), and has got no further with the music from here")},
    {"ndf", QT_TRANSLATE_NOOP("EngineWords", "%1 has got no further for %2 seconds (%3)")},
    {"ndf", QT_TRANSLATE_NOOP("EngineWords", "%1 has been filling up for %2 seconds and does not begin to play what it was sent (%3)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 plays something else now (another program plays to it)")},
    {"nf", QT_TRANSLATE_NOOP("EngineWords", "%1 stopped playing what it was sent (%2)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 was stopped at its own controls, or something else plays on it now: paused here, and \"play\" goes on from this place")},
    {"ndfr", QT_TRANSLATE_NOOP("EngineWords", "%1 stopped after %2 seconds (%3): at its own controls, or because it cannot play that. Paused here, and \"play\" goes on from this place%4")},
    {"ndf", QT_TRANSLATE_NOOP("EngineWords", "%1 stopped after %2 seconds (%3): at its own controls, or because it cannot play that. Paused here, and \"play\" goes on from this place")},
    {"", QT_TRANSLATE_NOOP("EngineWords", ", with something else than this")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", ", with nothing above %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", ", sent in another form")},
    {"", QT_TRANSLATE_NOOP("EngineWords", ". If it shows an error, it can be sent less (Settings, Output)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 let go of the stream during the pause; it is sent the music anew from the same place")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 did not go on after the jump; it is sent the music anew from the same place")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "DSD as it is to %1 over the network")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it answered, but not as a Cast device does")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "no address was given")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "its media player could not be started")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "it did not load it (%1)")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "the endpoint \"%1\": %2")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "the endpoint at %1: %2")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "this Arietta's keys are in %1, which cannot be read")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "this Arietta's keys cannot be kept in %1")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "it cannot be reached (%1)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it stopped answering")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it has not been paired with this Arietta yet: type the six figures it shows")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it did not answer")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it does not answer as an endpoint of Arietta does")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "this Arietta's keys, in %1, became others meanwhile, and its key is not kept: type the figures it shows now")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "its key cannot be kept in %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "another endpoint answered at its address")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "it did not say whether it could play %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "\"%1\" is no address")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "nothing answers at port %1 (%2)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "This endpoint is of a newer release of Arietta than the one that plays to it: put the newer one there too.")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "This endpoint is of an older release of Arietta than the one that plays to it: put the newer one here too.")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "This endpoint has no such session.")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Pairing with this endpoint is shut after too many wrong figures: start the endpoint again for new ones.")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Pairing with this endpoint is shut for a minute after five wrong figures.")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Those are not the figures this endpoint shows.")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "This endpoint does not know this Arietta: pair it with the figures the endpoint shows.")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "this endpoint has no output to play to")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it answered nothing")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it answered, but not as an AirPlay receiver does")},
    {"nr", QT_TRANSLATE_NOOP("EngineWords", "%1 did not answer (%2)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 asks for a password, which Arietta cannot give it yet")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 is playing from another device now")},
    {"nrn", QT_TRANSLATE_NOOP("EngineWords", "%1 said no to %2 (%3)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "being asked what it does")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "being introduced (auth-setup)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "no port of this computer could be had for AirPlay's packets")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "a stream of Apple Lossless (44.1 kHz, 16 bits)")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "%1 did not answer (where the stream is to go). Such a receiver asks this computer the time first, at port %2 (UDP), and nothing came: if a firewall runs here, it must let that port in from the local network")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "where the stream is to go")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 did not say where the stream is to go")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "being told to play")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 is sent PCM by AirPlay")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "AirPlay carries 44.1 kHz in two channels")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 takes AirPlay 2's encrypted streams only, which Arietta does not send")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 ended the connection (switched off, or playing from another device now?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 no longer answers (switched off, or taken by another device?)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "an AirPlay receiver")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 is sent two channels by AirPlay (it carries no more)")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "this file is named %1, but what is in it could not be told for certain (at a guess %2); it is damaged or wrongly named")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "this file holds no audio that can be told for certain (at a guess %1, which is what damaged data often looks like)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "this FFmpeg cannot read DVD program streams")},
    {"rn", QT_TRANSLATE_NOOP("EngineWords", "cannot read stream info (%1): %2")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "cannot read stream info (%1)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "no playable audio stream: %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "no playable audio stream")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "no audio stream")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "this FFmpeg cannot read the LPCM of a DVD-Audio disc (FFmpeg 9 or later can)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "decoder setup failed")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "cannot open decoder (%1)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "unsupported channel count or rate")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "no audio could be decoded")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "decoder produced no usable audio")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "it says that it has %1 samples a second, which is no rate of music")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "unsupported sample format")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "stream changed format mid-track, at a place it does not say")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "decoding failed: %1")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "it can no longer be read (%1)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "it comes as %1, which is not played from the network")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the server did not take a jump")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the file ended early")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it ended its stream")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "the station stopped sending audio (%1)")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "the station could not be reached (%1)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "not an address of a station: %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the drive %1 could not be opened (is a disc in it?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the disc in %1 could not be read")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the disc in %1 holds no music")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "another disc is in the drive now")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the disc can no longer be read")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "not a track of a disc: %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the disc has no track %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "its samples change their kind in the middle (another rate or other channels), and what they carry ends there")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "this file carries %1 in its samples, which cannot be decoded here")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "this file carries %1 in its samples, and no frame of it could be decoded")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the beginning of the track cannot be reached")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the file could not be read on")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "this file carries no stream in its samples")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "not a readable SACD image: %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "not a readable DSDIFF file: %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "no such track on the disc: %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "cannot select track %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the image file is cut short and ends before this track: %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "cannot read DSDIFF track: %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "unsupported SACD stream parameters in %1")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "not a valid DSF file (%1): %2")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "not a kind of game music Game Music Emu knows")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "the emulator stopped: %1")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Game Music Emu failed on this file (its helper process ended)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "Game Music Emu took longer than %1 s on this file and was stopped")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "a file of game music without songs")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "this Arietta is built without Game Music Emu")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the server this track is on is not known here (any more)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "cannot go to the start of this part of the file")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "no such DVD track")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the encrypted connection failed")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "No such file or directory")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Permission denied")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Input/output error")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Invalid data found when processing input")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "End of file")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Connection refused")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Connection reset by peer")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Connection timed out")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "No route to host")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Network is unreachable")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "No such device")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Device or resource busy")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Invalid argument")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Server returned 404 Not Found")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Server returned 403 Forbidden (access denied)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Server returned 401 Unauthorized (authorization failed)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "Server returned 5XX Server Error reply")},
    {"rn", QT_TRANSLATE_NOOP("EngineWords", "cannot open decoder (%1): %2")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 is not audio a filter can be read from")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 is longer than thirty seconds: that is not a filter")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 changes its kind of audio in the middle: that is not a filter")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 holds no audio")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "no file was named")},
    {"qn", QT_TRANSLATE_NOOP("EngineWords", "several of the files are for %1 and %2 holds more than one channel: it cannot be told which filter is for which channel")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", "the files for %1 hold only silence")},
    {"qcqc", QT_TRANSLATE_NOOP("EngineWords", "the files for %1 hold filters for %2 channel(s), those for %3 for %4: they do not belong together")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "no description of a player is at that address (the device said %1)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device at that address describes itself at a length no player does")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device at that address is no player (it has no part that plays what it is told to)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the player at that address does not say where it takes orders")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "\"%1\" is no address of a device on the network (it would look like 192.168.1.20)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "nothing answered at %1 (is the player switched on, and is that its address?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "there is a device at %1, but no description of a player was found at the usual places; if you know the address of its description, give that")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the drive could not be opened")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "an image of a disc has no tray")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the system does not allow it")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the drive cannot open its tray by itself")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the drive did not open (a program may be using it)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the playlist could not be read")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "names nothing Arietta plays")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "is not there")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the cue sheet could not be read")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "nothing could be read from it")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "cannot read %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 is longer than any equaliser profile")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 could not be read")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "no filters in %1 (the text files of Equalizer APO and AutoEq are what is read: lines like \"Filter 1: ON PK Fc 1000 Hz Gain -3 dB Q 1.4\")")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "not a track of a server: %1")},
    {"rr", QT_TRANSLATE_NOOP("EngineWords", "%1; DSD over PCM is not possible either: %2")},
    {"rr", QT_TRANSLATE_NOOP("EngineWords", "%1; and DSD over PCM: %2")},
    {"nfr", QT_TRANSLATE_NOOP("EngineWords", "%1 did not take what it was sent (%2): %3")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it did not start its media player in time")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "bare samples")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "WAV without a length")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "WAV as %1")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 as a DSF stream")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "%1 as a DSDIFF stream")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "%1 bits")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "the audio has %1 channels")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "the device takes no sample format that carries %1 bits")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "the device does not take %1 channels")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "the device does not take DSD%1")},
    {"q", QT_TRANSLATE_NOOP("EngineWords", "the device does not run at %1")},
    {"ccq", QT_TRANSLATE_NOOP("EngineWords", "the device does not take %1 bits in %2 channels at %3")},
    {"qr", QT_TRANSLATE_NOOP("EngineWords", "the device lists %1 and refuses it when it is set (%2)")},
    {"qcc", QT_TRANSLATE_NOOP("EngineWords", "the device does not take %1 with %2 channels and %3 bits or more")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the device would not start")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "Windows reported error %1")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver \"%1\" could not be loaded (%2)")},
    {"c", QT_TRANSLATE_NOOP("EngineWords", "the device has %1 outputs")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver “%1” asked to be opened again (its settings were changed?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver “%1” lost its clock")},
    {"nq", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver “%1” now runs at %2, set from outside Arietta")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver “%1” stopped asking for audio (was the device unplugged or switched off?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver “%1” would not start again after the pause")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the ASIO® driver “%1” stopped taking audio (was the device unplugged or switched off?)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "cannot create a PipeWire stream")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "stream error")},
    {"nc", QT_TRANSLATE_NOOP("EngineWords", "%1 does not take DSD%2 as DSD")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "native DSD needs %1 to itself, and %2 has a stream open on it")},
    {"nl", QT_TRANSLATE_NOOP("EngineWords", "native DSD needs %1 to itself, and %2 have a stream open on it")},
    {"rn", QT_TRANSLATE_NOOP("EngineWords", "%1 — the chosen output (%2) cannot take native DSD right now")},
    {"r", QT_TRANSLATE_NOOP("EngineWords", "%1 — no free native-DSD output. Something else is connected to the DAC (another app playing or holding a stream open, an EQ filter), or the output does not support DSD")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "a coded stream is handed to a receiver only directly, not through the sound system")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the endpoint \"%1\" stopped answering (was it switched off, or the network lost?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the endpoint at %1 stopped answering (was it switched off, or the network lost?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the endpoint \"%1\" is there, and the audio does not come through to it any more")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the endpoint at %1 is there, and the audio does not come through to it any more")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the endpoint \"%1\" stopped taking the audio (was it switched off, or the network lost?)")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "the endpoint at %1 stopped taking the audio (was it switched off, or the network lost?)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it is an endpoint of an older release than this Arietta, and the two do not play together: put this release on its computer too")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it is an endpoint of a newer release than this Arietta, and the two do not play together: put that release here too")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it could not prove that it is the endpoint this Arietta was paired with")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it refused")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it let go of this Arietta")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "Another Arietta, \"%1\", plays to this endpoint now.")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "the connection to it was lost")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "it did not answer in time")},
    {"n", QT_TRANSLATE_NOOP("EngineWords", "it did not start its media player (%1)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "its audio changes its kind here (another rate or other channels), and from the network it is played up to here")},
    {"nn", QT_TRANSLATE_NOOP("EngineWords", "this file is named %1, but holds no audio that can be told for certain (at a guess %2, which is what damaged data often looks like)")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "LSB first")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "No such device or address")},
    {"", QT_TRANSLATE_NOOP("EngineWords", "target not found")},
// (Their end.)
};

struct Sentence {
	const Row* row;
	QStringList own;         // its own words, between the places
	QRegularExpression form;
	QRegularExpression first;  // the same, but a name ends where it can end first
	int before = 0;          // which are tried first
	qsizetype length = 0;    // of its own words
};

// Those that go on behind a reason first ("%1; carrying on another way"), then those that begin with words of their own, then those that begin
// with a name; of each the ones with most words of their own first ("... takes no native DSD at %1" before "... does not take %1").
const std::vector<Sentence>& sentences() {
	static const std::vector<Sentence> all = [] {
		static const QRegularExpression place(QStringLiteral("%(\\d)"));
		std::vector<Sentence> made;
		for (const Row& row : kSentences) {
			const QString text = QString::fromUtf8(row.english);
			Sentence s{&row, {}, {}, {}};
			QString form;
			qsizetype at = 0;
			for (auto it = place.globalMatch(text); it.hasNext();) {
				const auto m = it.next();
				const char kind = row.kinds[m.captured(1).toInt() - 1];
				s.own << text.mid(at, m.capturedStart() - at);
				form += QRegularExpression::escape(s.own.back()) + QStringLiteral("(?<p%1>%2)").arg(m.captured(1), kind == 'c' ? QStringLiteral("\\d+") : kind == 'd' ? QStringLiteral("\\d+(?:\\.\\d+)?") : QStringLiteral(".+"));
				at = m.capturedEnd();
			}
			s.own << text.mid(at);
			form += QRegularExpression::escape(s.own.back());
			for (const QString& words : s.own) s.length += words.size();
			s.form = QRegularExpression(QRegularExpression::anchoredPattern(form), QRegularExpression::DotMatchesEverythingOption);
			s.first = QRegularExpression(s.form.pattern(), QRegularExpression::DotMatchesEverythingOption | QRegularExpression::InvertedGreedinessOption);
			s.before = !s.own.front().isEmpty() ? 1 : row.kinds[0] == 'r' ? 0 : 2;
			made.push_back(std::move(s));
		}
		std::stable_sort(made.begin(), made.end(), [](const Sentence& a, const Sentence& b) { return a.before != b.before ? a.before < b.before : a.length > b.length; });
		return made;
	}();
	return all;
}

QString in_words(const char* english) { return QCoreApplication::translate("EngineWords", english); }

// "44.1 kHz", "48.0 kHz", "0.25 s", "1.5": as numbers are written here.
QString number(const QString& what) {
	static const QRegularExpression form(QStringLiteral("^(\\d{1,9})\\.(\\d{1,6})( kHz| MHz| dB| s|)$"));
	const auto m = form.match(what);
	if (!m.hasMatch()) return what;
	const QString after = m.captured(2);
	const bool round = after.count(QLatin1Char('0')) == after.size();
	QLocale here;
	here.setNumberOptions(QLocale::OmitGroupSeparator);
	return here.toString((m.captured(1) + QLatin1Char('.') + after).toDouble(), 'f', round ? 0 : int(after.size())) + m.captured(3);
}

// One message on its way into the window's language.
class Reader {
public:
	struct Said {
		QString words;          // null: not known here
		bool own = false;       // it begins with words of its own, not with a name
	};

	Said message(const QString& said) {
		const QList<qsizetype> cuts = colons(said);
		// The reports of a track, behind its name: "Song.flac: 12 sample(s) went above ...; 3 sample(s) ...".
		for (const qsizetype at : cuts)
			if (const QString rest = reports(said.mid(at + 2)); !rest.isNull()) return {name(said.left(at)) + QStringLiteral(": ") + rest, false};
		if (Said whole = reason(said); !whole.words.isNull()) return whole;
		if (const QString all = reports(said); !all.isNull()) return {all, true};
		return behind_name(said);
	}

private:
	int depth_ = 0, asked_ = 0;

	// Where a name in front may end. (A few: whoever names a file chooses how many there are.)
	static QList<qsizetype> colons(const QString& said) {
		QList<qsizetype> all;
		for (qsizetype at = said.indexOf(QStringLiteral(": "), 1); at > 0 && all.size() < 12; at = said.indexOf(QStringLiteral(": "), at + 2)) all << at;
		return all;
	}

	Said sentence(const QString& said) {
		if (said.isEmpty() || depth_ > 3 || ++asked_ > 80) return {};
		// "this output does not take ... now (one reason; and DSD over PCM: another); ...": two reasons joined are
		// that only where the first is one that is known, else they lie within another sentence.
		const Said sure = sentence(said, true);
		return sure.words.isNull() ? sentence(said, false) : sure;
	}

	Said sentence(const QString& said, bool sure) {
		for (const Sentence& s : sentences()) {
			const bool joined = s.before == 0;
			if (!sure && !joined) continue;
			// Its own words, one after the other, or it is not this one: much cheaper than asking the form.
			if (!said.startsWith(s.own.front()) || !said.endsWith(s.own.back())) continue;
			qsizetype at = 0;
			for (const QString& words : s.own)
				if ((at = said.indexOf(words, at)) < 0) break;
				else at += words.size();
			if (at < 0) continue;
			auto m = s.form.match(said);
			if (!m.hasMatch()) continue;
			++depth_;
			if (sure && joined && reason(m.captured(QStringLiteral("p1"))).words.isNull()) {
				--depth_;
				continue;
			}
			// "the endpoint "Desk": it is of an older release: put this one there too": where the reason is none, the name may have ended sooner.
			if (const char* at_reason = std::strchr(s.row->kinds, 'r'); at_reason && at_reason != s.row->kinds) {
				const QString place = QStringLiteral("p%1").arg(at_reason - s.row->kinds + 1);
				if (reason(m.captured(place)).words.isNull())
					if (const auto sooner = s.first.match(said); sooner.hasMatch() && !reason(sooner.captured(place)).words.isNull()) m = sooner;
			}
			// "Song: TV did not ...": the name of the song stays in front, whatever stands around the device's in these words.
			QString label;
			if (s.row->kinds[0] == 'n' && s.own.front().isEmpty())
				if (const qsizetype end = m.captured(QStringLiteral("p1")).lastIndexOf(QStringLiteral(": ")); end >= 0) label = name(said.left(end)) + QStringLiteral(": ");
			// All places at once: what is put in may hold a "%1" of its own.
			const QString text = in_words(s.row->english);
			Said out{label.isNull() ? QStringLiteral("") : label, label.isNull() && !text.startsWith(QLatin1Char('%'))};
			for (qsizetype i = 0; i < text.size(); ++i) {
				if (text[i] != QLatin1Char('%') || i + 1 >= text.size() || !text[i + 1].isDigit()) {
					// (A question put in ends its sentence by itself.)
					if (text[i] != QLatin1Char('.') || !out.words.endsWith(QLatin1Char('?'))) out.words += text[i];
					continue;
				}
				const int which = text[++i].digitValue();
				QString what = m.captured(QStringLiteral("p%1").arg(which));
				if (which == 1 && !label.isNull()) what = said.mid(label_length(m.captured(QStringLiteral("p1"))), what.size() - label_length(what));
				const char kind = which >= 1 && which <= (int)std::strlen(s.row->kinds) ? s.row->kinds[which - 1] : 'n';
				if (kind == 'r') {
					const Said inner = behind_name(what);
					if (i == 1) out.own = inner.own;
					out.words += inner.words.isNull() ? name(what) : inner.words;
				} else {
					out.words += kind == 'q' ? quantity(what) : kind == 'd' ? number(what) : kind == 's' ? stages(what) : kind == 'f' ? sent(what) : kind == 'l' ? listed(what) : name(what);
				}
			}
			--depth_;
			return out;
		}
		return {};
	}

	// A reason, or one with a name in front of it: "Song.flac: the device is gone (...)".
	Said behind_name(const QString& said) {
		if (Said whole = reason(said); !whole.words.isNull()) return whole;
		for (const qsizetype at : colons(said))
			if (const Said rest = sentence(said.mid(at + 2)); !rest.words.isNull()) return {name(said.left(at)) + QStringLiteral(": ") + rest.words, false};
		return {};
	}

	// A sentence, or one with the path of the file behind it: "no audio could be decoded: /music/Song.flac".
	Said reason(const QString& said) {
		if (Said whole = sentence(said); !whole.words.isNull()) return whole;
		for (const qsizetype at : colons(said))
			if (Said front = sentence(said.left(at)); !front.words.isNull()) return {front.words + said.mid(at), front.own};
		return {};
	}

	// Several counts, "; " between them; null where one of them is anything else.
	QString reports(const QString& said) {
		if (said.isEmpty() || !said[0].isDigit()) return {};
		QStringList all;
		for (const QString& one : said.split(QStringLiteral("; "))) {
			if (!one.isEmpty() && one[0].isDigit()) all << sentence(one).words;
			if (one.isEmpty() || !one[0].isDigit() || all.back().isNull()) return {};
		}
		return all.join(QStringLiteral("; "));
	}

	// Shown as it is, but for what the engine says where it knows no name.
	static QString name(const QString& what) {
		for (const char* unnamed : {"a track on a server", "another program", "another one", "a network player", "The network player", "an AirPlay receiver"})
			if (what == QLatin1String(unnamed)) return in_words(unnamed);
		return what;
	}

	QString quantity(const QString& what) {
		const QString known = sentence(what).words;
		return known.isNull() ? number(what) : known;
	}

	QString sent(const QString& what) {
		QStringList all = what.split(QStringLiteral(", "));
		for (QString& one : all) one = quantity(one);
		return all.join(QStringLiteral(", "));
	}

	// How much of it is the song's name in front.
	static qsizetype label_length(const QString& what) { return what.lastIndexOf(QStringLiteral(": ")) + 2; }

	static QString listed(const QString& what) {
		const qsizetype last = what.lastIndexOf(QStringLiteral(" and "));
		return last < 0 ? what : QCoreApplication::translate("EngineWords", "%1 and %2", "names").arg(what.left(last), what.mid(last + 5));
	}

	QString stages(const QString& what) {
		static const QRegularExpression between(QStringLiteral(", | and "));
		QStringList names = what.split(between);
		for (QString& one : names)
			if (const QString known = sentence(one).words; !known.isNull()) one = known;
		if (names.size() < 2) return names.join(QString());
		const QString last = names.takeLast();
		return QCoreApplication::translate("EngineWords", "%1 and %2", "names").arg(names.join(QStringLiteral(", ")), last);
	}
};

}  // namespace

QStringList EngineWords::known() {
	QStringList all;
	for (const Row& row : kSentences) all << QString::fromUtf8(row.english);
	return all;
}

QString EngineWords::of(const QString& said) {
	// (In English the engine's words are the window's, and nothing it says is as long as this.)
	if (said.size() > 1500 || tr("the equaliser") == QLatin1String("the equaliser")) return said;
	Reader::Said read = Reader().message(said);
	if (read.words.isNull()) return said;
	if (read.own && !read.words.isEmpty()) read.words[0] = read.words[0].toUpper();
	return read.words;
}
