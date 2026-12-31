#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the PipeWire output against a private, silent sound system.

    python3 tests/pw_integration.py [build/arietta-play] [-k WORD] [-v] [--keep]
    python3 tests/pw_integration.py [build/arietta-play] --load     # the tests under load instead
    python3 tests/pw_integration.py --wine BUILD ROOT [--native-build LINUX_BUILD]

The script starts its own PipeWire and WirePlumber in a temporary directory. That WirePlumber runs
without its hardware monitors, so the private sound system has no sound device at all: nothing can
be heard, and the sound system of the desktop is not touched. It is safe to run while music plays.

A virtual sink stands in for the DAC. Test files are played into it with arietta-play, what the sink
received is recorded from its monitor, and the recording is compared with the file sample by sample.
The direct ALSA precision tests use only a stand-in device. Build arietta-measure and
asound_module_pcm_arietta_fake alongside arietta-play, or point --native-build at their directory.

With --load the script checks playback while the offscreen window searches and rescans
a large library, then keeps every processor busy, twice over, and checks for gaps. That makes the whole machine slow for about two minutes: do not run it while someone listens.
If ARIETTA_TEST_DFF names a DST-compressed DSDIFF file, it is played under load as well.

With --wine the Windows build's arietta-play (BUILD, its libraries in ROOT) plays under Wine through
tools/windows_tests.sh with ARIETTA_WINE_PIPEWIRE: Wine's ALSA driver reaches the private PipeWire
through PipeWire's ALSA plugin, and /dev/snd is empty for it (bubblewrap), so it cannot reach a
sound card either. The S24 and S32 tests use stand-in ALSA and ASIO devices in separate Wine
prefixes. Build fake_asio_driver on Windows and arietta-measure and asound_module_pcm_arietta_fake
on Linux from the same revision (--native-build, default build). Needs wine and bwrap besides.

Needs Python 3.10+ for statistics.correlation in the 24-bit tests, plus pipewire, wireplumber,
pw-cli, pw-dump, pw-record, pw-cat, pw-metadata, pw-top, wpctl.
"""
import argparse
import array
import contextlib
import functools
import glob
import json
import math
import os
import random
import re
import shlex
import shutil
import signal
import statistics
import struct
import socket
import subprocess
import sys
import tempfile
import threading
import time
import wave

SINK = 'arietta-test-sink'
SINK_TEXT = 'Arietta test sink'
SURROUND = 'arietta-test-surround'            # a second sink with six channels, made by the tests that need it
SURROUND_TEXT = 'Arietta test surround'
RATES = '[ 44100 48000 88200 96000 176400 192000 352800 384000 ]'
TOOLS = ['pipewire', 'wireplumber', 'pw-cli', 'pw-dump', 'pw-record', 'pw-cat', 'pw-metadata', 'pw-top', 'wpctl']
DSD_BYTES_PER_SECOND = 2822400 // 8 * 2          # stereo DSD64
DOP_RATE = 176400
RIGHT = b'\x1b[C'                                 # the "seek 10 s forward" key


def wait_for(condition, seconds, what):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if condition():
            return
        time.sleep(0.1)
    raise RuntimeError(what)


class Instance:
    """A private PipeWire + WirePlumber with one virtual sink and no hardware."""

    def __init__(self, work):
        self.work = work
        self.procs = []
        run = os.path.join(work, 'run')
        config = os.path.join(work, 'config')
        os.makedirs(run, mode=0o700)
        os.makedirs(os.path.join(config, 'pipewire', 'pipewire.conf.d'))
        os.makedirs(os.path.join(work, 'state'))
        # Every rate the tests use must be one the graph may switch to.
        with open(os.path.join(config, 'pipewire', 'pipewire.conf.d', '90-arietta-test.conf'), 'w') as f:
            # A system drop-in can cap the graph below the large-quantum test's request.
            f.write('context.properties = {\n'
                    '    default.clock.allowed-rates = %s\n'
                    '    default.clock.quantum-limit = 8192\n'
                    '}\n' % RATES)
        self.env = dict(os.environ)
        for name in ('PIPEWIRE_REMOTE', 'PIPEWIRE_CONFIG_DIR', 'PIPEWIRE_CONFIG_NAME', 'PIPEWIRE_CORE',
                     'ARIETTA_WINE_S32', 'ARIETTA_WINE_S24', 'ARIETTA_WINE_ASIO'):
            self.env.pop(name, None)
        self.env.update(PIPEWIRE_RUNTIME_DIR=run, XDG_CONFIG_HOME=config, XDG_STATE_HOME=os.path.join(work, 'state'))
        # The player counts plays in the listener's library if it finds one: not in these tests.
        self.env.update(ARIETTA_LIBRARY=os.path.join(work, 'no-library.db'), XDG_DATA_HOME=os.path.join(work, 'data'),
                        ARIETTA_OTHER_PLAYERS_HOME=os.path.join(work, 'home'))

    def spawn(self, command, log):
        out = open(os.path.join(self.work, log), 'w')
        p = subprocess.Popen(command, env=self.env, stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT)
        self.procs.append(p)
        return p

    def start(self):
        self.spawn(['pipewire'], 'pipewire.log')
        wait_for(lambda: os.path.exists(os.path.join(self.work, 'run', 'pipewire-0')), 10, 'the private PipeWire did not start')
        # The "policy" profile is the session manager without any device monitor.
        self.spawn(['wireplumber', '-p', 'policy'], 'wireplumber.log')
        wait_for(lambda: self.has_metadata('sm-settings'), 15, 'the private WirePlumber did not start')
        hardware = [o['info']['props'].get('node.name') for o in self.dump()
                    if o.get('type') == 'PipeWire:Interface:Node' and self.is_hardware(o['info'].get('props', {}))]
        if hardware:
            raise RuntimeError('the private sound system sees sound hardware (%s); refusing to play into it' % ', '.join(map(str, hardware)))
        self.make_sink()
        # The session manager publishes its choice of default output once there is one.
        wait_for(lambda: self.has_metadata('default'), 10, 'the private WirePlumber did not take up the test sink')

    def start_pulse(self):
        """PipeWire's PulseAudio server on the private PipeWire, for the scenarios of a system
        without PipeWire: Arietta then reaches it only as PulseAudio, through ALSA's plugin. Its
        socket is in the work folder alone, and it gets no session bus (the desktop's own server
        holds the PulseAudio name there)."""
        pulse = os.path.join(self.work, 'pulse')
        socket_path = os.path.join(pulse, 'native')
        if os.path.exists(socket_path):
            return socket_path
        os.makedirs(pulse, mode=0o700, exist_ok=True)
        env = dict(self.env, PULSE_RUNTIME_PATH=pulse, XDG_RUNTIME_DIR=pulse, DBUS_SESSION_BUS_ADDRESS='unix:path=' + os.path.join(self.work, 'no-bus'))
        out = open(os.path.join(self.work, 'pipewire-pulse.log'), 'w')
        self.pulse = subprocess.Popen(['pipewire-pulse'], env=env, stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT)
        self.procs.append(self.pulse)
        wait_for(lambda: os.path.exists(socket_path), 10, 'the private PulseAudio server did not start')
        return socket_path

    def stop_pulse(self):
        """Ends the private PulseAudio server: left running, it makes a sink of its own ("Dummy
        Output") whenever the last sink goes, which the scenarios after it do not expect."""
        pulse = getattr(self, 'pulse', None)
        if pulse is None:
            return
        if pulse.poll() is None:
            pulse.terminate()
            try:
                pulse.wait(5)
            except subprocess.TimeoutExpired:
                pulse.kill()
        self.procs.remove(pulse)
        self.pulse = None
        shutil.rmtree(os.path.join(self.work, 'pulse'), ignore_errors=True)

    def without_pipewire(self, default_device):
        """The surroundings of a program on a system without PipeWire whose ALSA default device is
        `default_device` (ALSA's words): PipeWire's runtime folder is empty for it, and ALSA reads
        the definition last, after the system's own files (which name PipeWire the default)."""
        home = os.path.join(self.work, 'no-pipewire')
        os.makedirs(os.path.join(home, 'config', 'alsa'), exist_ok=True)
        os.makedirs(os.path.join(home, 'run'), mode=0o700, exist_ok=True)
        with open(os.path.join(home, 'config', 'alsa', 'asoundrc'), 'w') as f:
            f.write('pcm.!default %s\n' % default_device)
        return {'PIPEWIRE_RUNTIME_DIR': os.path.join(home, 'run'), 'XDG_RUNTIME_DIR': os.path.join(home, 'run'),
                'XDG_CONFIG_HOME': os.path.join(home, 'config')}

    def has_metadata(self, name):
        return any(o.get('type') == 'PipeWire:Interface:Metadata' and o.get('props', {}).get('metadata.name') == name for o in self.dump())

    @staticmethod
    def is_hardware(props):
        factory = str(props.get('factory.name', ''))
        return 'device.api' in props or 'api.alsa.path' in props or factory.startswith(('api.alsa', 'api.bluez5', 'api.v4l2'))

    def stop(self):
        for p in reversed(self.procs):
            if p.poll() is None:
                p.terminate()
        for p in self.procs:
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()

    def tool(self, *command):
        return subprocess.run(command, env=self.env, stdin=subprocess.DEVNULL, capture_output=True, timeout=15)

    def dump(self):
        try:
            return json.loads(self.tool('pw-dump').stdout or b'[]')
        except (ValueError, subprocess.TimeoutExpired):
            return []

    def node_id(self, name):
        for o in self.dump():
            if o.get('type') == 'PipeWire:Interface:Node' and o['info'].get('props', {}).get('node.name') == name:
                return o['id']
        return None

    def make_sink(self, name=SINK, text=SINK_TEXT, positions='FL FR'):
        self.tool('pw-cli', 'create-node', 'adapter',
                  '{ factory.name=support.null-audio-sink node.name=%s node.description="%s" media.class=Audio/Sink '
                  'object.linger=true audio.position=[%s] }' % (name, text, positions))
        wait_for(lambda: self.node_id(name) is not None, 5, 'the test sink did not appear')
        time.sleep(0.5)

    def remove_sink(self, name=SINK):
        node = self.node_id(name)
        if node is not None:
            self.tool('pw-cli', 'destroy', str(node))

    def node_that_is_there(self, name):
        """The node's id, waited for: a volume set on nothing would fail the test in another place, or none."""
        wait_for(lambda: self.node_id(name) is not None, 5, 'there is no node "%s"' % name)
        return self.node_id(name)

    def set_volume(self, node_name, volume):
        self.tool('wpctl', 'set-volume', str(self.node_that_is_there(node_name)), str(volume))

    def force_rate(self, rate):
        """Makes the graph run at one rate whatever a stream asks for (0: back to normal)."""
        self.tool('pw-metadata', '-n', 'settings', '0', 'clock.force-rate', str(rate))
        time.sleep(0.5)

    def set_mute(self, node_name, mute):
        self.tool('wpctl', 'set-mute', str(self.node_that_is_there(node_name)), '1' if mute else '0')


class StreamVolume:
    """The volume the sound system keeps for Arietta's streams (its session manager gives each new one what the last had),
    set through a short stream of its own; back at full after `with`."""

    def __init__(self, inst, exe, files, volume):
        self.inst, self.exe, self.files, self.volume = inst, exe, files, volume

    def leave(self, volume=None):
        player = Player(self.inst, self.exe, ['--target', SINK, self.files['count30']])
        time.sleep(1.5)
        self.inst.set_volume('arietta', self.volume if volume is None else volume)
        time.sleep(0.5)
        player.key(b'q')
        player.finish(10)

    def __enter__(self):
        self.leave()

    def __exit__(self, *_):
        self.leave(1.0)


@functools.lru_cache(maxsize=None)
def may_have_realtime():
    """Whether a program started here may be given real-time priority."""
    return shutil.which('chrt') is not None and subprocess.run(['chrt', '-f', '20', 'true'], stderr=subprocess.DEVNULL).returncode == 0


class Recorder:
    """Records what the test sink receives (its monitor), as 32-bit stereo."""

    def __init__(self, inst, rate, realtime=False, target=SINK, channels=2, channel_map=None, name='capture', pin=False):
        self.rate = rate
        self.channels = channels
        self.path = os.path.join(inst.work, name + '.raw')
        # The recorder is an ordinary program: on a machine kept busy on purpose it falls behind and
        # loses blocks, which would look like a fault of the player. The load tests give it
        # real-time priority (below the audio threads), so that it measures instead of suffering. Where the
        # system does not allow that (GitHub's machines), chrt would end without starting the recorder at all.
        prefix = ['chrt', '-f', '20'] if realtime and may_have_realtime() else []
        layout = ['--channel-map', channel_map] if channel_map else []
        # Bare samples on its output, not a WAV file: the libsndfile of some systems (Ubuntu 26.04)
        # makes no WAV of more than two channels for it, and the recording was then empty.
        # A monitor that follows a disappearing sink to the new default would record it twice.
        fixed = ' node.dont-move=true node.dont-fallback=true node.dont-reconnect=true' if pin else ''
        with open(self.path, 'wb') as out:
            self.p = subprocess.Popen(prefix + ['pw-record', '--target', target, '-P', '{ stream.capture.sink = true' + fixed + ' }', '--format', 's32',
                                       '--rate', str(rate), '--channels', str(channels), '--raw'] + layout + ['-'],
                                      env=inst.env, stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.DEVNULL)
        time.sleep(1.2)

    def stop(self):
        time.sleep(1.0)                    # whatever is still on its way
        self.p.send_signal(signal.SIGINT)
        try:
            self.p.wait(5)
        except subprocess.TimeoutExpired:
            self.p.kill()
        with open(self.path, 'rb') as f:
            pcm = f.read()
        os.unlink(self.path)
        frame = 4 * self.channels
        return pcm[:len(pcm) // frame * frame]


class Player:
    def __init__(self, inst, exe, args, trust_virtual=False, extra_env=None):
        env = dict(inst.env)
        if trust_virtual:
            env['ARIETTA_DOP_TRUST_VIRTUAL'] = '1'    # lets DoP go to the virtual sink; see src/cli/main.cpp
        env.update(extra_env or {})
        self.out = tempfile.TemporaryFile(dir=inst.work)
        self.p = subprocess.Popen([exe] + args, env=env, stdin=subprocess.PIPE, stdout=self.out, stderr=subprocess.STDOUT)
        self.lines = []

    def key(self, data):
        try:
            self.p.stdin.write(data)
            self.p.stdin.flush()
        except (BrokenPipeError, ValueError):
            pass

    def says_now(self, text):
        """True if the player has printed `text` by now (it is still running)."""
        size = os.fstat(self.out.fileno()).st_size
        return text in os.pread(self.out.fileno(), size, 0).decode('utf-8', 'replace')

    def path_now(self):
        """The path line printed last (the player is still running)."""
        size = os.fstat(self.out.fileno()).st_size
        text = re.sub(r'\x1b\[K', '', os.pread(self.out.fileno(), size, 0).decode('utf-8', 'replace'))
        paths = [line.strip() for line in re.split(r'[\r\n]', text) if line.strip().startswith('output:')]
        return paths[-1] if paths else ''

    def finish(self, seconds):
        """Waits for the player to end by itself. Returns its exit code, or None if it had to be killed."""
        try:
            code = self.p.wait(seconds)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()
            code = None
        try:
            self.p.stdin.close()
        except (BrokenPipeError, ValueError):
            pass
        self.out.seek(0)
        text = re.sub(r'\x1b\[K', '', self.out.read().decode('utf-8', 'replace')).replace('\r', '\n')
        self.out.close()
        self.lines = [line.strip() for line in text.split('\n') if line.strip() and not line.lstrip().startswith(('♪', '⏸'))]
        return code

    def said(self, text):
        return any(text in line for line in self.lines)

    def last_path(self):
        paths = [line for line in self.lines if line.startswith('output:')]
        return paths[-1] if paths else ''


# ---------------------------------------------------------------------------------------------------
# Test files

def write_counter_wav(path, seconds, rate=48000):
    """24-bit stereo whose samples count up: left n+1, right -(n+1). Every sample is unique."""
    frames = int(seconds * rate)
    data = bytearray()
    for i in range(1, frames + 1):
        data += i.to_bytes(3, 'little', signed=True) + (-i).to_bytes(3, 'little', signed=True)
    header = (b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ' +
              struct.pack('<IHHIIHH', 16, 1, 2, rate, rate * 6, 6, 24) + b'data' + struct.pack('<I', len(data)))
    with open(path, 'wb') as f:
        f.write(header + data)
    return frames


TONES = (1000.0, 19000.0)                    # in the test file for the resampler, each at a quarter of full scale


def write_channels_wav(path, seconds, channels, mask=None, rate=48000):
    """24-bit: channel c of frame n holds (n * 8 + c), counting frames from 1. With a mask the file names its loudspeakers."""
    frames = int(seconds * rate)
    data = bytearray()
    for n in range(1, frames + 1):
        for c in range(channels):
            data += ((n * 8 + c) if channels > 1 else n).to_bytes(3, 'little')
    with open(path, 'wb') as f:
        if mask is None:
            f.write(b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ' +
                    struct.pack('<IHHIIHH', 16, 1, channels, rate, rate * channels * 3, channels * 3, 24))
        else:
            guid = bytes([1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71])
            f.write(b'RIFF' + struct.pack('<I', 60 + len(data)) + b'WAVEfmt ' +
                    struct.pack('<IHHIIHHHHI', 40, 0xFFFE, channels, rate, rate * channels * 3, channels * 3, 24, 22, 24, mask) + guid)
        f.write(b'data' + struct.pack('<I', len(data)) + bytes(data))
    return frames


def write_channel_tones_wav(path, seconds, tones, mask, amplitude=0.2, rate=48000):
    """24-bit, every channel with a tone of its own; the file names its loudspeakers with the mask."""
    channels = len(tones)
    frames = int(seconds * rate)
    data = bytearray()
    for i in range(frames):
        for hz in tones:
            data += int(round(amplitude * math.sin(2 * math.pi * hz * i / rate) * 8388607)).to_bytes(3, 'little', signed=True)
    guid = bytes([1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71])
    with open(path, 'wb') as f:
        f.write(b'RIFF' + struct.pack('<I', 60 + len(data)) + b'WAVEfmt ' +
                struct.pack('<IHHIIHHHHI', 40, 0xFFFE, channels, rate, rate * channels * 3, channels * 3, 24, 22, 24, mask) + guid)
        f.write(b'data' + struct.pack('<I', len(data)) + bytes(data))


def write_tone_wav(path, seconds, rate=44100, tones=TONES, amplitude=0.25):
    """24-bit stereo with tones of the given amplitude each (by default two, one close to the top of the band)."""
    frames = int(seconds * rate)
    data = bytearray()
    for i in range(frames):
        v = sum(amplitude * math.sin(2 * math.pi * hz * i / rate) for hz in tones)
        sample = int(round(v * 8388607)).to_bytes(3, 'little', signed=True)
        data += sample + sample
    header = (b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ' +
              struct.pack('<IHHIIHH', 16, 1, 2, rate, rate * 6, 6, 24) + b'data' + struct.pack('<I', len(data)))
    with open(path, 'wb') as f:
        f.write(header + data)


def tone_purity(pcm, rate):
    """For a recording of the tone file: the level of each tone, and of everything else, in dB.

    Looks at one second from the middle. Both tones make a whole number of cycles in a second, so
    each can be measured and taken out exactly; what remains is what the conversion added.
    """
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    left = values[0::2]
    nonzero = [i for i in range(0, len(left), 64) if left[i]]
    if not nonzero or nonzero[-1] - nonzero[0] < 3 * rate:
        return None
    start = (nonzero[0] + nonzero[-1]) // 2 - rate // 2
    x = [left[start + i] / 2147483648.0 for i in range(rate)]
    levels = []
    for hz in TONES:
        w = 2 * math.pi * hz / rate
        c = sum(x[i] * math.cos(w * i) for i in range(rate)) * 2 / rate
        s_ = sum(x[i] * math.sin(w * i) for i in range(rate)) * 2 / rate
        levels.append(20 * math.log10(max(math.hypot(c, s_), 1e-30)))
        for i in range(rate):
            x[i] -= c * math.cos(w * i) + s_ * math.sin(w * i)
    rest = math.sqrt(sum(v * v for v in x) / rate)
    return levels, 20 * math.log10(max(rest, 1e-30))


def tone_level(pcm, rate, hz, seconds=4):
    """Level in dB of the tone at `hz` in the left channel, over whole seconds from the middle; and
    whether every sample is a whole number of 16-bit steps."""
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    left = values[0::2]
    nonzero = [i for i in range(0, len(left), 16) if left[i]]
    count = rate * seconds
    if not nonzero or nonzero[-1] - nonzero[0] < count:
        return None, False
    start = (nonzero[0] + nonzero[-1]) // 2 - count // 2
    w = 2 * math.pi * hz / rate
    c = sum(left[start + i] * math.cos(w * i) for i in range(count)) * 2 / count / 2147483648.0
    s_ = sum(left[start + i] * math.sin(w * i) for i in range(count)) * 2 / count / 2147483648.0
    sixteen = all(v % 65536 == 0 for v in left[start:start + count])
    return 20 * math.log10(max(math.hypot(c, s_), 1e-30)), sixteen


def write_random_dff(path, seconds, seed):
    """A DSDIFF file with plain stereo DSD64 of random bytes. Returns the audio bytes."""
    audio = random.Random(seed).randbytes(int(seconds * 2822400 / 8) * 2)

    def chunk(tag, body):
        return tag + struct.pack('>Q', len(body)) + body + (b'\0' if len(body) & 1 else b'')

    name = b'not compressed'
    prop = (b'SND ' + chunk(b'FS  ', struct.pack('>I', 2822400)) + chunk(b'CHNL', struct.pack('>H', 2) + b'SLFTSRGT') +
            chunk(b'CMPR', b'DSD ' + bytes([len(name)]) + name))
    body = b'DSD ' + chunk(b'FVER', bytes([1, 5, 0, 0])) + chunk(b'PROP', prop) + chunk(b'DSD ', audio)
    with open(path, 'wb') as f:
        f.write(b'FRM8' + struct.pack('>Q', len(body)) + body)
    return audio


def write_tone_dff(path, seconds, hz, amplitude):
    """A DSDIFF file of plain stereo DSD64 with the same tone in both channels (`amplitude` against
    every bit up), made by a plain modulator of the second order. Returns the audio bytes."""
    rate = 2822400
    n = int(seconds * rate) // 8 * 8
    w = 2 * math.pi * hz / rate
    sin = math.sin
    i1 = i2 = 0.0
    y = 1.0
    out = bytearray(n // 4)
    byte = 0
    for k in range(n):
        x = amplitude * sin(w * k)
        i1 += x - y
        i2 += i1 - y
        y = 1.0 if i2 >= 0 else -1.0
        byte = (byte << 1) | (y > 0)
        if k & 7 == 7:
            out[k >> 2 & ~1] = byte
            out[(k >> 2 & ~1) + 1] = byte
            byte = 0
    audio = bytes(out)

    def chunk(tag, body):
        return tag + struct.pack('>Q', len(body)) + body + (b'\0' if len(body) & 1 else b'')

    name = b'not compressed'
    prop = (b'SND ' + chunk(b'FS  ', struct.pack('>I', rate)) + chunk(b'CHNL', struct.pack('>H', 2) + b'SLFTSRGT') +
            chunk(b'CMPR', b'DSD ' + bytes([len(name)]) + name))
    body = b'DSD ' + chunk(b'FVER', bytes([1, 5, 0, 0])) + chunk(b'PROP', prop) + chunk(b'DSD ', audio)
    with open(path, 'wb') as f:
        f.write(b'FRM8' + struct.pack('>Q', len(body)) + body)
    return audio


# ---------------------------------------------------------------------------------------------------
# Reading a recording

def counter_segments(pcm, channels=2):
    """The counter samples found in a recording, as [first, last, first frame, last frame] per unbroken piece."""
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    segments, strange = [], 0
    for f in range(len(values) // channels):
        at = f * channels
        left, right = values[at], values[at + 1]
        if channels > 2 and any(values[at + 2:at + channels]):
            strange += 1
            continue
        if left == 0 and right == 0:
            continue
        if left == right and abs(left) == 256:
            continue   # the silence that keeps a receiver's signal: the lowest bit of 24, alike in both (the file's are opposite)
        if left & 0xFF or left < 0 or right != -left:
            strange += 1
            continue
        count = left >> 8
        if segments and count == segments[-1][1] + 1 and f == segments[-1][3] + 1:
            segments[-1][1] = count
            segments[-1][3] = f
        else:
            segments.append([count, count, f, f])
    # A frame of a fade can look like a sample of the file by chance (left and right get their own
    # dither, and now and then they agree). A real piece is longer than a handful of frames.
    real = [g for g in segments if g[3] - g[2] >= 16]
    strange += sum(g[3] - g[2] + 1 for g in segments if g[3] - g[2] < 16)
    return real, strange


def dop_runs(pcm, source):
    """Splits a recording at 176.4 kHz into runs of plain zero, DoP words and other audio.

    A DoP run comes back with its marker faults and with what it carried: ('idle', seconds) for DSD
    silence, ('source', first byte, end byte) for a piece of the file, ('unknown', seconds) otherwise.
    """
    frames = len(pcm) // 8
    kinds = bytearray(frames)                     # 0 zero, 1 DoP, 2 other
    zero = bytes(8)
    for f in range(frames):
        w = pcm[f * 8:f * 8 + 8]
        if w == zero:
            continue
        kinds[f] = 1 if (w[3] == w[7] and w[3] in (0x05, 0xFA) and w[0] == 0 and w[4] == 0) else 2
    runs = []
    for m in re.finditer(b'\x00+|\x01+|\x02+', bytes(kinds)):
        kind = ('zero', 'dop', 'other')[kinds[m.start()]]
        # PCM audio holds a stray zero or DoP-looking frame now and then: keep those inside it.
        if runs and runs[-1]['kind'] == 'other' and (kind == 'other' or m.end() - m.start() < 64):
            runs[-1]['end'] = m.end()
        elif runs and kind == 'other' and runs[-1]['end'] - runs[-1]['start'] < 64:
            runs[-1]['kind'] = 'other'
            runs[-1]['end'] = m.end()
        else:
            runs.append({'kind': kind, 'start': m.start(), 'end': m.end()})
    for run in runs:
        run['at'] = run['start'] / DOP_RATE
        run['seconds'] = (run['end'] - run['start']) / DOP_RATE
        if run['kind'] != 'dop':
            continue
        a, b = run['start'], run['end']
        markers = pcm[a * 8 + 3:b * 8:8]
        run['marker_faults'] = sum(1 for i in range(1, len(markers)) if markers[i] == markers[i - 1])
        # The DSD bytes carried: per frame left older, right older, left newer, right newer.
        dsd = bytearray((b - a) * 4)
        dsd[0::4] = pcm[a * 8 + 2:b * 8:8]
        dsd[1::4] = pcm[a * 8 + 6:b * 8:8]
        dsd[2::4] = pcm[a * 8 + 1:b * 8:8]
        dsd[3::4] = pcm[a * 8 + 5:b * 8:8]
        dsd = bytes(dsd)
        parts, p = [], 0
        while p < len(dsd):
            q = p
            while q < len(dsd) and dsd[q:q + 4] == b'\x69\x69\x69\x69':
                q += 4
            if q > p:
                parts.append(('idle', (q - p) / DSD_BYTES_PER_SECOND))
                p = q
                continue
            pos = source.find(dsd[p:p + 64])
            if pos < 0:
                parts.append(('unknown', (len(dsd) - p) / DSD_BYTES_PER_SECOND))
                break
            n, limit = 0, min(len(dsd) - p, len(source) - pos)
            while n < limit and dsd[p + n:p + n + 4096] == source[pos + n:pos + n + 4096]:
                n += 4096
            n = min(n, limit)
            while n < limit and dsd[p + n] == source[pos + n]:
                n += 1
            parts.append(('source', pos, pos + n))
            p += max(n, 4)
            p -= p % 4
        run['parts'] = parts
    return runs


def describe_runs(runs):
    lines = []
    for run in runs:
        text = '%7.3f s  %-5s %6.3f s' % (run['at'], run['kind'], run['seconds'])
        if run['kind'] == 'dop':
            text += '  marker faults %d' % run['marker_faults']
            for part in run['parts']:
                if part[0] == 'source':
                    text += '; file bytes %d..%d' % (part[1], part[2])
                else:
                    text += '; %s %.3f s' % (part[0], part[1])
        lines.append(text)
    return lines


# ---------------------------------------------------------------------------------------------------
# The tests

class Test:
    def __init__(self):
        self.failures = []
        self.notes = []

    def expect(self, condition, text):
        if not condition:
            self.failures.append(text)
        return bool(condition)

    def note(self, text):
        self.notes.append(text)


SCENARIOS = []
LOAD_SCENARIOS = []


def scenario(fn):
    SCENARIOS.append(fn)
    return fn


def load_scenario(fn):
    LOAD_SCENARIOS.append(fn)
    return fn


WINDOWS_SCENARIOS = []


def windows_scenario(fn):
    """A test of the Windows build (--wine): Arietta under Wine, whose sound driver speaks to the
    private sound system and to nothing else (tools/windows_tests.sh, ARIETTA_WINE_PIPEWIRE)."""
    WINDOWS_SCENARIOS.append(fn)
    return fn


def wine_player(work, build, root, runtime):
    """A program that runs the Windows arietta-play under Wine, its file names made Wine's (Z:)."""
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    path = os.path.join(work, 'arietta-play-wine')
    with open(path, 'w') as f:
        f.write('#!/bin/bash\nargs=()\nfor a in "$@"; do case "$a" in /*) args+=("Z:$a") ;; *) args+=("$a") ;; esac; done\n'
                'export ARIETTA_WINE_PIPEWIRE=%s\nexec %s %s %s arietta-play "${args[@]}"\n'
                % (shlex.quote(runtime), shlex.quote(os.path.join(here, 'tools', 'windows_tests.sh')), shlex.quote(build), shlex.quote(root)))
    os.chmod(path, 0o755)
    # Beside it, one for Wine's own commands in the same prefix (reg), which leaves a player running.
    builtin = os.path.join(work, 'wine-builtin')
    with open(builtin, 'w') as f:
        f.write('#!/bin/bash\nexport ARIETTA_WINE_PIPEWIRE=%s\nexec %s %s %s --builtin "$@"\n'
                % (shlex.quote(runtime), shlex.quote(os.path.join(here, 'tools', 'windows_tests.sh')), shlex.quote(build), shlex.quote(root)))
    os.chmod(builtin, 0o755)
    return path


WINE_AUDIO_KEY = 'HKCU\\Software\\Wine\\Drivers\\winealsa.drv'


def wine_reg(inst, exe, env, *args):
    """Wine's reg in the prefix the Windows player runs in."""
    builtin = os.path.join(os.path.dirname(exe), 'wine-builtin')
    full = dict(inst.env)
    full.update(env)
    return subprocess.run([builtin, 'reg'] + list(args), env=full, stdin=subprocess.DEVNULL, capture_output=True, timeout=120)


class Load:
    """Ordinary-priority work for every processor, twice over."""

    def __init__(self):
        count = 2 * (os.cpu_count() or 4)
        self.procs = [subprocess.Popen([sys.executable, '-c', 'while True: pass'], stdin=subprocess.DEVNULL,
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) for _ in range(count)]
        time.sleep(1.5)

    def stop(self):
        for p in self.procs:
            p.terminate()
        for p in self.procs:
            p.wait()


FADE = 1200       # frames at 48 kHz: the most a fade at a pause or a seek may cover (they take 15 ms: 720 frames)


def faded_runs(pcm, after_frame, before_frame):
    """The recorded frames between two exact pieces that are neither silence nor exact: the run that
    follows the first piece (a fade-out) and the run that leads into the second (a fade-in), each as
    a list of left-channel values."""
    values = array.array('i')
    values.frombytes(pcm[(after_frame + 1) * 8:before_frame * 8])
    if sys.byteorder == 'big':
        values.byteswap()
    left = values[0::2]
    out_run, i = [], 0
    while i < len(left) and left[i] != 0:
        out_run.append(left[i])
        i += 1
    in_run, j = [], len(left) - 1
    while j >= i and left[j] != 0:
        in_run.append(left[j])
        j -= 1
    in_run.reverse()
    return out_run, in_run


def expect_whole_counter(t, pcm, frames, pieces=None, pauses=False):
    """Every sample of the counter file arrived exactly once and in order.

    With pauses: at each pause the audio that comes next is heard once fading out and again fading
    in when the pause ends, so the exact pieces leave out those few hundredths of a second. They
    are checked here: the right samples, in order, with a level that only falls, then only rises.
    """
    segments, strange = counter_segments(pcm)
    if not pauses:
        t.expect(strange == 0, '%d recorded frames are not samples of the file' % strange)
    expected = 1
    for index, (first, last, f0, f1) in enumerate(segments):
        gap = first - expected
        if not pauses or index == 0:
            if gap != 0:
                t.expect(False, 'at %.3f s of the recording sample %d follows sample %d (%+d samples)' %
                         (f0 / 48000, first, expected - 1, gap))
        else:
            ok = t.expect(0 < gap <= FADE, 'at %.3f s of the recording sample %d follows sample %d: %d samples are not there exactly' %
                          (f0 / 48000, first, expected - 1, gap))
            out_run, in_run = faded_runs(pcm, segments[index - 1][3], f0)
            if ok:
                t.expect(abs(len(out_run) - gap) <= 4 and abs(len(in_run) - gap) <= 4,
                         'the pause at sample %d: %d frames fade out and %d fade in, %d are missing between the exact pieces' %
                         (expected, len(out_run), len(in_run), gap))
                # each faded frame is its own sample at some level between nothing and full
                down = [v / float((expected + k) << 8) for k, v in enumerate(out_run)]
                up = [v / float((first - len(in_run) + k) << 8) for k, v in enumerate(in_run)]
                t.expect(all(-0.001 <= x <= 1.001 for x in down + up), 'faded frames are not samples of the file at a lower level')
                t.expect(all(b <= a + 0.002 for a, b in zip(down, down[1:])), 'the level does not only fall into the pause')
                t.expect(all(b >= a - 0.002 for a, b in zip(up, up[1:])), 'the level does not only rise out of the pause')
        expected = last + 1
    t.expect(expected - 1 == frames, 'the last sample recorded is %d of %d' % (expected - 1, frames))
    if pieces is not None:
        t.expect(len(segments) == pieces, 'the recording has %d pieces, expected %d' % (len(segments), pieces))
    t.note('pieces: ' + ', '.join('%d..%d' % (s[0], s[1]) for s in segments))


@scenario
def outputs_are_listed(t, inst, exe, files):
    """--outputs names the sink, how to choose it, and what it can do"""
    result = inst.tool(exe, '--outputs')
    text = result.stdout.decode('utf-8', 'replace')
    t.notes += text.strip().split('\n')[:4]
    t.expect(result.returncode == 0, 'exit code %s' % result.returncode)
    t.expect(SINK_TEXT in text and '--target ' + SINK in text, 'the sink is not listed')
    t.expect('(default)' in text, 'the default output is not marked')
    t.expect('not a sound device' in text, 'the sink is not marked as virtual')
    t.expect('44.1, 48, 88.2, 96, 176.4, 192, 352.8, 384 kHz' in text, 'the rates the sound system may use are not listed')
    t.expect('DSD  not native' in text, 'DSD is not described')
    inst.force_rate(48000)
    try:
        forced = inst.tool(exe, '--outputs').stdout.decode('utf-8', 'replace')
    finally:
        inst.force_rate(0)
    t.expect('at 48 kHz' in forced, 'a sound system forced to one rate is not shown as such')


@scenario
def a_report_says_what_the_sound_system_says_of_an_output(t, inst, exe, files):
    """--report: the output as Arietta lists it, then PipeWire's own words for it, and nothing that names the computer"""
    result = inst.tool(exe, '--report', '--target', SINK)
    text = result.stdout.decode('utf-8', 'replace')
    t.notes += text.strip().split('\n')[:3]
    t.expect(result.returncode == 0, 'exit code %s' % result.returncode)
    t.expect(text.startswith('Arietta ') and '\nSystem: ' in text and '\nFFmpeg ' in text, 'the report does not begin with Arietta, the system and FFmpeg')
    t.expect('--target ' + SINK in text and '44.1, 48, 88.2, 96' in text, 'the report does not say what Arietta makes of the output')
    t.expect('The output: ' + SINK in text, 'the report does not describe the sink as PipeWire has it')
    t.expect('Offers:' in text and 'PCM' in text and 'Properties:' in text and 'media.class = Audio/Sink' in text, 'the sink\'s formats and properties are missing')
    t.expect('allowed rates' in text, 'the clock\'s settings are missing')
    t.expect('object.serial' not in text and 'client.id' not in text, 'numbers of the moment are in the report')
    host = socket.gethostname()
    t.expect(len(host) < 4 or host not in text, 'the computer\'s name is in the report')
    default = inst.tool(exe, '--report').stdout.decode('utf-8', 'replace')
    t.expect('The output: ' + SINK in default, 'a report without --target is not about the default output')
    # A sink named as PipeWire names a USB card (its udev serial in the name) with a Bluetooth address:
    # neither is in the report, which is pasted into public bug reports.
    usb = 'alsa_output.usb-Maker_Model_SN0123456789-00.analog-stereo'
    inst.tool('pw-cli', 'create-node', 'adapter',
              '{ factory.name=support.null-audio-sink node.name=%s node.description="Model Analog Stereo" media.class=Audio/Sink '
              'object.linger=true audio.position=[FL FR] api.bluez5.address="AA:BB:CC:DD:EE:FF" }' % usb)
    wait_for(lambda: inst.node_id(usb) is not None, 5, 'the sink of a USB card did not appear')
    time.sleep(0.5)
    try:
        named = inst.tool(exe, '--report', '--target', usb).stdout.decode('utf-8', 'replace')
        t.expect('Model Analog Stereo' in named, 'the report about the USB card does not describe it')
        t.expect('SN0123456789' not in named, 'a serial number is in the report')
        t.expect('AA:BB:CC:DD:EE:FF' not in named, 'a Bluetooth address is in the report')
    finally:
        node = inst.node_id(usb)
        if node is not None:
            inst.tool('pw-cli', 'destroy', str(node))


@scenario
def a_silent_check_tries_every_rate_and_says_what_happened(t, inst, exe, files):
    """--device-check: silence at every rate the output takes, through the shared and the direct way, each as asked"""
    def check(*args, env=None):
        result = subprocess.run([exe, '--device-check'] + list(args), env=dict(inst.env, **(env or {})), stdin=subprocess.DEVNULL,
                                capture_output=True, timeout=120)
        return result.returncode, result.stdout.decode('utf-8', 'replace')
    code, text = check('--target', SINK)
    lines = text.strip().split('\n')
    t.notes += lines[-3:]
    t.expect(code == 0, 'exit code %s' % code)
    t.expect('Turn the volume down' in text, 'the check does not tell the listener to turn the volume down')
    for rate in ('44.1', '48', '88.2', '96', '176.4', '192', '352.8', '384'):
        t.expect(any(l.startswith('24-bit / %s kHz' % rate) for l in lines), 'nothing was tried at %s kHz' % rate)
    t.expect(any(l.startswith('16-bit / 44.1 kHz') for l in lines), '16 bits were not tried')
    t.expect('10 tried: 10 as asked, 0 with something to look at, 0 refused' in text, 'not every try went as asked')
    t.expect(all(' pace 0.9' in l or ' pace 1.0' in l for l in lines if l.startswith(('24-bit', '16-bit'))), 'a pace was not measured or is off')
    t.expect('!' not in text, 'the check found something on a sink that does what it is asked')
    # The same through the direct way (PipeWire's own ALSA device stands in for a card).
    code, text = check('--direct', 'pipewire:NODE=%s' % SINK, env={'ARIETTA_ALSA_TRUST_CLOCK': '1'})
    t.notes += text.strip().split('\n')[-1:]
    t.expect(code == 0, 'direct: exit code %s: %s' % (code, text[-400:]))
    t.expect(' as asked, 0 with something to look at, 0 refused' in text, 'direct: not every try went as asked')


@scenario
def the_self_test_says_what_becomes_of_its_pattern(t, inst, exe, files):
    """--self-test: a pattern through the output, recorded from the sink's monitor: bit-perfect at every rate; Arietta's volume, the stream's and resampling said as such"""
    def run(*args):
        result = subprocess.run([exe, '--self-test', '--target', SINK] + list(args), env=inst.env, stdin=subprocess.DEVNULL,
                                capture_output=True, timeout=240)
        return result.returncode, result.stdout.decode('utf-8', 'replace')
    code, text = run()
    lines = text.strip().split('\n')
    t.notes += lines[-2:]
    t.expect('THIS IS HEARD' in text and 'Turn the volume down' in text, 'the self-test does not say that it is heard')
    t.expect("recorded from PipeWire's monitor of " + SINK_TEXT in text, 'it does not say what it records from')
    t.expect(code == 0, 'exit code %s: %s' % (code, text[-600:]))
    for rate in ('44.1', '48', '88.2', '96', '176.4', '192', '352.8', '384'):
        t.expect(any(l.startswith('24-bit / %s kHz · 2 ch: bit-perfect' % rate) for l in lines), 'not bit-perfect at %s kHz' % rate)
    t.expect(any(l.startswith('16-bit / 44.1 kHz · 2 ch: bit-perfect') for l in lines), '16 bits are not bit-perfect')
    t.expect('10 tried: 10 bit-perfect, 0 not, 0 not played' in text, 'not every pattern came back as it was sent')
    t.expect('!' not in text, 'something was found on a sink that changes nothing')
    # Arietta's own volume: a gain, and the dither of the volume stage.
    code, text = run('--self-test-rate', '48000', '--volume', '-6')
    t.notes += [l for l in text.split('\n') if 'gain' in l or 'dither' in l][:2]
    t.expect(code == 3, 'with the volume down: exit code %s' % code)
    t.expect('24-bit / 48 kHz · 2 ch: not bit-perfect' in text, 'the volume was not found: ' + text[-600:])
    t.expect('! a gain of -6.00 dB on every channel' in text, 'the gain is not said: ' + text[-600:])
    t.expect('dither at 24 bits' in text, 'the dither of the volume stage is not said: ' + text[-600:])
    # The stream's own volume in the sound system (restored by the session manager for the next
    # stream, as it is for music): -18.06 dB, nothing else.
    with StreamVolume(inst, exe, files, 0.5):
        code, text = run('--self-test-rate', '48000')
    t.notes += [l for l in text.split('\n') if 'gain' in l][:1]
    t.expect(code == 3, 'with the stream volume down: exit code %s' % code)
    t.expect('! a gain of -18.06 dB on every channel' in text, 'the stream volume was not found: ' + text[-600:])
    t.expect('otherwise exact' in text, 'more than the gain was found: ' + text[-600:])
    t.expect('stream volume -18.1 dB' in text, 'the player\'s words do not name the stream volume: ' + text[-600:])
    # A sound system fixed at 48 kHz: 44.1 kHz comes back resampled, by Arietta or by the sound system.
    inst.force_rate(48000)
    try:
        resampled = {mode: run('--self-test-rate', '44100', '--resample', mode) for mode in ('auto', 'off')}
    finally:
        inst.force_rate(0)
    for mode, (code, text) in resampled.items():
        t.notes += [l for l in text.split('\n') if 'came back at' in l][:1]
        t.expect(code == 3, '%s: exit code %s' % (mode, code))
        t.expect('24-bit / 44.1 kHz · 2 ch: resampled' in text and 'it came back at 48 kHz, sent at 44.1 kHz' in text, '%s: resampling is not said: %s' % (mode, text[-600:]))
    t.expect('resampled to 48.0 kHz by Arietta' in resampled['auto'][1] or 'by Arietta' in resampled['auto'][1], 'the player\'s words do not say that Arietta resampled')
    t.expect('resampled by the sound system' in resampled['off'][1], 'the player\'s words do not say that the sound system resampled')


@scenario
def drain_waits_for_delayed_sink(t, inst, exe, files):
    """the player waits for the last frame in a 4096-frame cycle plus the sink's 350 ms delay"""
    tests = os.path.join(os.path.dirname(exe), 'arietta-tests')
    if not os.path.isfile(tests):
        t.note('arietta-tests is not built: nothing to test')
        return
    inst.force_rate(48000)
    try:
        inst.tool('pw-metadata', '-n', 'settings', '0', 'clock.force-quantum', '4096')
        result = subprocess.run([tests, '--gtest_filter=PwOutput.WaitsForDelayedSink'],
                                env=dict(inst.env, ARIETTA_PRIVATE_PW_TEST='1'), timeout=15,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    finally:
        inst.tool('pw-metadata', '-n', 'settings', '0', 'clock.force-quantum', '0')
        inst.force_rate(0)
    measurements = [line for line in result.stdout.splitlines() if line.startswith('Delay after last frame')]
    t.notes += measurements
    t.expect(result.returncode == 0 and measurements, result.stdout[-1000:])


@scenario
def more_audio_after_finish(t, inst, exe, files):
    """the same PipeWire stream takes more music during and after a drain"""
    tests = os.path.join(os.path.dirname(exe), 'arietta-tests')
    if not os.path.isfile(tests):
        t.note('arietta-tests is not built: nothing to test')
        return
    rec = Recorder(inst, 48000)
    try:
        result = subprocess.run([tests, '--gtest_filter=PwOutput.MoreAudioAfterFinish'],
                                env=dict(inst.env, ARIETTA_PRIVATE_PW_TEST='1'), timeout=30,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    finally:
        pcm = rec.stop()
    t.expect(result.returncode == 0, result.stdout[-1000:])
    expect_whole_counter(t, pcm, 24480)


@scenario
def pcm_is_bit_perfect(t, inst, exe, files):
    """24-bit PCM reaches the sink sample for sample; the chosen output is also the default one"""
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--target', SINK, files['count6']])
    code = player.finish(20)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    expect_whole_counter(t, pcm, files['count6_frames'], pieces=1)
    path = player.last_path()
    t.note(path)
    t.expect('to ' + SINK_TEXT in path, 'the path line does not name the sink: ' + path)
    t.expect('is not a sound device' in path, 'the path line does not say that the sink is virtual: ' + path)
    t.expect('bit-perfect to' not in path, 'the path line claims bit-perfect for a virtual sink: ' + path)
    t.expect('not checked yet' not in path, 'the path line still has open checks at the end: ' + path)


@scenario
def thirty_two_bits_are_left_alone_at_full_volume(t, inst, exe, files):
    """32-bit integer PCM at full volume, to a sink that takes S32 and to one that takes float: nothing done to it by Arietta, every sample as PipeWire's float carries it"""
    s32 = 'arietta-test-sink-s32'
    inst.tool('pw-cli', 'create-node', 'adapter',
              '{ factory.name=support.null-audio-sink node.name=%s node.description="S32 sink" media.class=Audio/Sink '
              'object.linger=true audio.position=[FL FR] audio.format=S32LE }' % s32)
    wait_for(lambda: inst.node_id(s32) is not None, 5, 'the S32 sink did not appear')
    time.sleep(0.5)
    path = os.path.join(inst.work, 'thirty-two.wav')
    frames = 3 * 48000
    data = bytearray()
    for n in range(1, frames + 1):
        v = n * 37 + 1                       # the low byte in use; below 2^24, so float holds it exactly
        data += v.to_bytes(4, 'little', signed=True) + (-v).to_bytes(4, 'little', signed=True)
    with open(path, 'wb') as f:
        f.write(b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ' +
                struct.pack('<IHHIIHH', 16, 1, 2, 48000, 48000 * 8, 8, 32) + b'data' + struct.pack('<I', len(data)) + data)
    try:
        for sink, kind in ((s32, 'S32'), (SINK, 'float')):
            rec = Recorder(inst, 48000, target=sink)
            player = Player(inst, exe, ['--target', sink, path])
            code = player.finish(20)
            pcm = rec.stop()
            t.expect(code == 0, '%s: exit code %s' % (kind, code))
            line = player.last_path()
            t.note(line)
            t.expect('by Arietta' not in line, '%s: Arietta did something to 32-bit audio at full volume: %s' % (kind, line))
            got = struct.unpack('<%di' % (len(pcm) // 4), pcm)
            first = next((i for i in range(0, len(got) - 1, 2) if got[i] != 0 or got[i + 1] != 0), None)
            t.expect(first is not None, '%s: nothing was recorded' % kind)
            if first is not None:
                heard = got[first:first + 2 * frames]
                wrong = sum(1 for n in range(len(heard) // 2) if heard[2 * n] != n * 37 + 38 or heard[2 * n + 1] != -(n * 37 + 38))
                t.expect(len(heard) == 2 * frames, '%s: only %d of %d frames were recorded' % (kind, len(heard) // 2, frames))
                t.expect(wrong == 0, '%s: %d of %d frames are not as in the file' % (kind, wrong, len(heard) // 2))
    finally:
        node = inst.node_id(s32)
        if node is not None:
            inst.tool('pw-cli', 'destroy', str(node))


class Station:
    """A station of internet radio on this computer, the way an Icecast server answers: the counter
    file as a WAV without an end, sent at the pace it plays (a second at once to a new listener),
    saying what it plays within the stream every `metaint` bytes. It sends the file once and
    then ends the connection; whoever comes again is turned away. Nothing leaves this computer."""

    def __init__(self, wav, titles, metaint=8000):
        with open(wav, 'rb') as f:
            data = f.read()
        self.head = bytearray(data[:44])
        self.head[4:8] = b'\xff\xff\xff\xff'           # as long as it goes
        self.head[40:44] = b'\xff\xff\xff\xff'
        self.body = data[44:]
        self.titles = titles                              # (from which byte of the audio, "Artist - Title")
        self.metaint = metaint
        self.connections = 0
        self.server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind(('127.0.0.1', 0))
        self.server.listen(4)
        self.url = 'http://127.0.0.1:%d/live' % self.server.getsockname()[1]
        self.stopping = False
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        self.server.settimeout(0.2)
        while not self.stopping:
            try:
                c, _ = self.server.accept()
            except (socket.timeout, OSError):
                continue
            self.connections += 1
            try:
                self.talk(c, self.connections)
            except OSError:
                pass
            finally:
                c.close()

    def title_at(self, byte):
        said = ''
        for start, text in self.titles:
            if start <= byte:
                said = text
        return said

    def talk(self, c, which):
        c.settimeout(5)
        request = b''
        while b'\r\n\r\n' not in request and len(request) < 16384:
            got = c.recv(4096)
            if not got:
                return
            request += got
        if which > 1:
            c.sendall(b'HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\n\r\n')
            return
        says = b'icy-metadata: 1' in request.lower()
        answer = b'HTTP/1.0 200 OK\r\nContent-Type: audio/wav\r\nicy-name: Integration FM\r\n'
        if says:
            answer += b'icy-metaint: %d\r\n' % self.metaint
        c.sendall(answer + b'\r\n')
        stream = bytes(self.head) + self.body
        per_second = 48000 * 6
        start = time.monotonic()
        sent = 0                     # of the stream
        since = 0                    # bytes since the last block of what it says
        said = None
        while sent < len(stream) and not self.stopping:
            due = int((1.0 + time.monotonic() - start) * per_second)
            if sent >= due:
                time.sleep(0.005)
                continue
            piece = stream[sent:min(due, sent + per_second // 100, len(stream))]
            out = b''
            at = 0
            while at < len(piece):
                take = min(len(piece) - at, self.metaint - since) if says else len(piece) - at
                out += piece[at:at + take]
                at += take
                since += take
                if says and since == self.metaint:
                    since = 0
                    now = self.title_at(max(0, sent + at - 44))
                    if now != said:
                        said = now
                        block = ("StreamTitle='%s';" % now).encode()
                        units = (len(block) + 15) // 16
                        out += bytes([units]) + block.ljust(units * 16, b'\0')
                    else:
                        out += b'\0'
            c.sendall(out)
            sent += len(piece)

    def stop(self):
        self.stopping = True
        self.thread.join(5)
        self.server.close()


@scenario
def a_station_plays_every_sample_and_says_what_it_plays(t, inst, exe, files):
    """a station of internet radio (on this computer): every sample once, in order, at the pace it is sent; the songs it announces are printed when they are heard"""
    frames = files['count6_frames']
    station = Station(files['count6'], [(0, 'Band A - Song One'), (frames * 6 // 2, 'Band B - Song Two')])
    try:
        rec = Recorder(inst, 48000)
        player = Player(inst, exe, ['--target', SINK, station.url])
        # Six seconds sent at the pace it plays, a second of it at once, a cushion before the first
        # sound: all of it is heard after some eight seconds. Then the station is gone for good.
        time.sleep(9.0)
        heard_first = player.says_now('Song One')
        player.key(b'q')
        code = player.finish(15)
        pcm = rec.stop()
    finally:
        station.stop()
    t.expect(code is not None, 'the player had to be stopped')
    expect_whole_counter(t, pcm, frames, pieces=1)
    t.expect(heard_first, 'the first song was not announced while it played')
    # (What it says from the start is the entry's own name, shown with it: "▶ Song One", "Band A · Integration FM".)
    t.expect(player.said('Song One') and player.said('Band A'), 'the first song was not announced')
    t.expect(player.said('♫ Band B - Song Two'), 'the second song was not announced')
    t.expect(station.connections >= 1, 'the station was not asked')
    t.note(player.last_path())


@scenario
def an_endpoint_of_ariettas_own_plays_every_sample(t, inst, exe, files):
    """arietta-endpoint plays to the sink what arietta-play sends it over the network: paired once by its figures, every sample in order, its own signal path, a pause that loses nothing"""
    endpoint_exe = os.path.join(os.path.dirname(exe), 'arietta-endpoint')
    if not os.path.exists(endpoint_exe):
        t.note('no arietta-endpoint beside the player: nothing to try')
        return
    with socket.socket() as s:                  # a port of its own (19871 may be the desktop's)
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
    # An option where the output belongs is refused: PowerShell leaves out an id in braces given
    # without quotes, and "--direct --dop" played to an output called "--dop" (2026-12-13).
    refused = subprocess.run([endpoint_exe, '--direct', '--dop', '--port', str(port)], env=inst.env, capture_output=True, timeout=20)
    t.expect(refused.returncode == 2 and b'needs the output after it' in refused.stderr,
             'an option was taken for the output: %s %s' % (refused.returncode, refused.stderr[-300:]))
    listed = subprocess.run([endpoint_exe, '--outputs'], env=inst.env, capture_output=True, timeout=30).stdout.decode('utf-8', 'replace')
    t.expect(SINK_TEXT in listed and '--target ' + SINK in listed, 'the endpoint does not list the sink: ' + listed[-400:])
    log_path = os.path.join(inst.work, 'endpoint.log')
    log = open(log_path, 'wb')
    # Named by words of its name that only it has, not by its id.
    endpoint = subprocess.Popen([endpoint_exe, '--name', 'Test endpoint', '--target', SINK_TEXT.lower(), '--port', str(port),
                                 '--keys', os.path.join(inst.work, 'endpoint-keys')], env=inst.env, stdout=log, stderr=subprocess.STDOUT)
    try:
        def said():
            with open(log_path, 'rb') as f:
                return f.read().decode('utf-8', 'replace')
        wait_for(lambda: 'type these figures in Arietta: ' in said(), 10, 'the endpoint did not say its figures')
        t.expect('playing to ' + SINK_TEXT + ' (' in said(), 'the endpoint does not say by its name which output it plays to: ' + said()[-300:])
        figures = said().split('type these figures in Arietta: ')[1].split()[0]
        rec = Recorder(inst, 48000)
        player = Player(inst, exe, ['--endpoint', '127.0.0.1:%d' % port, '--pair', figures, files['count6']])
        code = player.finish(30)
        pcm = rec.stop()
        t.expect(code == 0, 'exit code %s' % code)
        t.expect(player.said('playing to Arietta\'s endpoint "Test endpoint"'), 'it does not say where it plays')
        expect_whole_counter(t, pcm, files['count6_frames'], pieces=1)
        path = player.last_path()
        t.note(path)
        t.expect('to ' + SINK_TEXT in path, 'the path line does not name the endpoint\'s sink: ' + path)
        t.expect('on Arietta\'s endpoint "Test endpoint" over the network, every byte checked on arrival' in path, 'the path line does not name the way there: ' + path)
        t.expect('is not a sound device' in path, 'the endpoint\'s own judgement of its sink is missing: ' + path)
        t.expect('was paired' in said(), 'the endpoint did not say it was paired')
        # Paired for good: no figures from now on. A pause, a long and a short one, loses nothing.
        rec = Recorder(inst, 48000)
        player = Player(inst, exe, ['--endpoint', '127.0.0.1:%d' % port, files['count6']])
        time.sleep(2.0)
        player.key(b' ')
        time.sleep(7.0)
        player.key(b' ')
        time.sleep(1.5)
        player.key(b' ')
        time.sleep(0.2)
        player.key(b' ')
        code = player.finish(25)
        pcm = rec.stop()
        t.expect(code == 0, 'exit code %s' % code)
        expect_whole_counter(t, pcm, files['count6_frames'], pieces=3, pauses=True)
        # Another key than the endpoint gave: not let in, and said.
        player = Player(inst, exe, ['--endpoint', '127.0.0.1:%d' % port, files['count6']],
                        extra_env={'ARIETTA_LIBRARY': os.path.join(inst.work, 'elsewhere', 'library.db')})
        code = player.finish(15)
        t.expect(code == 1, 'an Arietta that was never paired played (exit code %s)' % code)
        t.expect(player.said('has not been paired with this Arietta yet'), 'it does not say why: %s' % player.lines[-3:])
    finally:
        endpoint.send_signal(signal.SIGINT)
        try:
            endpoint.wait(10)
        except subprocess.TimeoutExpired:
            endpoint.kill()
            endpoint.wait()
            t.expect(False, 'the endpoint did not stop when told to')
        log.close()


@scenario
def pcm_pause_loses_nothing(t, inst, exe, files):
    """pause and resume (a long pause, then a short one): nothing lost; the sound fades into each pause and out of it, with the same samples"""
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--target', SINK, files['count6']])
    time.sleep(2.0)
    player.key(b' ')
    time.sleep(7.0)                         # the stream is switched off, and the session manager closes the device
    player.key(b' ')
    time.sleep(1.5)
    player.key(b' ')
    time.sleep(0.2)                         # resumed before it is switched off
    player.key(b' ')
    code = player.finish(20)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    expect_whole_counter(t, pcm, files['count6_frames'], pieces=3, pauses=True)
    paths = [line for line in player.lines if line.startswith('output:')]
    t.expect(len(paths) == 1, 'a pause changed the path line: %s' % paths[1:])


@scenario
def pcm_seek(t, inst, exe, files):
    """seek 10 s forward: playback carries on 10 s later, nothing else is heard in between"""
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--target', SINK, files['count30']])
    time.sleep(2.0)
    player.key(RIGHT)
    time.sleep(2.0)
    player.key(b'q')
    code = player.finish(10)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    segments, strange = counter_segments(pcm)
    # the old place fades out and the new one fades in; everything else is exact, and the 'q' at the end fades too
    t.expect(strange <= 3 * FADE, '%d recorded frames are not samples of the file' % strange)
    if t.expect(len(segments) == 2, 'the recording has %d pieces, expected 2' % len(segments)):
        jump = (segments[1][0] - segments[0][1]) / 48000
        t.note('jumped %.3f s' % jump)
        t.expect(segments[0][0] == 1, 'the recording does not start with the first sample')
        t.expect(9.9 < jump < 10.1, 'the jump is %.3f s' % jump)


@scenario
def plays_from_the_library_and_counts(t, inst, exe, files):
    """an album is found in the library by words, played, and its plays and skips are counted"""
    import shutil
    import sqlite3
    tool = os.path.join(os.path.dirname(os.path.abspath(exe)), 'arietta-library')
    if not t.expect(os.path.exists(tool), 'arietta-library is not beside the player'):
        return
    music = os.path.join(inst.work, 'library-music')
    album = os.path.join(music, 'Test Band - Counted Album (2020)')
    os.makedirs(album)
    first, second = os.path.join(album, '01 - First Song.wav'), os.path.join(album, '02 - Second Song.wav')
    shutil.copy(files['count6'], first)
    shutil.copy(files['count6'], second)
    db = os.path.join(inst.work, 'library.db')
    made = subprocess.run([tool, '--db', db, 'add', music], env=inst.env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    t.note(made.stdout.decode('utf-8', 'replace').strip().splitlines()[0] if made.stdout.strip() else 'no output from the scan')
    t.expect(made.returncode == 0, 'the scan ended with %s' % made.returncode)

    def counts():
        with sqlite3.connect(db) as con:
            return [tuple(row) for row in con.execute('select title, play_count, skip_count from tracks order by track')]

    t.expect(counts() == [('First Song', 0, 0), ('Second Song', 0, 0)], 'the library holds %r' % (counts(),))
    # By words: the album is found, both tracks play, both are counted.
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--library', db, '--album', 'count alb', '--target', SINK])
    code = player.finish(40)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('First Song') and player.said('Second Song') and player.said('[2/2]'), 'the two tracks were not announced')
    t.expect(player.said('Test Band') and player.said('Counted Album'), 'artist and album from the folder\'s name are not shown')
    segments, strange = counter_segments(pcm)
    t.expect(len(segments) == 2 and strange == 0, 'heard %d pieces, %d strange frames' % (len(segments), strange))
    t.expect(counts() == [('First Song', 1, 0), ('Second Song', 1, 0)], 'after playing the album: %r' % (counts(),))
    # The first track left at once for the next: a skip for it, a play for the other.
    player = Player(inst, exe, ['--library', db, '--album', 'counted', '--target', SINK])
    time.sleep(1.2)
    player.key(b'n')
    code = player.finish(40)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(counts() == [('First Song', 1, 1), ('Second Song', 2, 0)], 'after skipping the first track: %r' % (counts(),))
    # A file played by its name is counted too, if the library knows it.
    env_before = inst.env.get('ARIETTA_LIBRARY')
    inst.env['ARIETTA_LIBRARY'] = db
    try:
        player = Player(inst, exe, ['--target', SINK, first])
        code = player.finish(40)
    finally:
        inst.env['ARIETTA_LIBRARY'] = env_before
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(counts() == [('First Song', 2, 1), ('Second Song', 2, 0)], 'after playing the file by its name: %r' % (counts(),))
    # A playlist: taken in from a file that names the second song first, played in that order, counted.
    listed = os.path.join(music, 'backwards.m3u')
    with open(listed, 'w') as f:
        f.write('#EXTM3U\nTest Band - Counted Album (2020)/02 - Second Song.wav\nTest Band - Counted Album (2020)/01 - First Song.wav\n')
    taken = subprocess.run([tool, '--db', db, 'import', listed, 'Back to Front'], env=inst.env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    t.expect(taken.returncode == 0 and b'2 entries, 2 of them tracks of the library' in taken.stdout, 'taking the playlist in: %s' % taken.stdout.decode('utf-8', 'replace').strip())

    def order(player):
        named = [line for line in player.lines if 'First Song' in line or 'Second Song' in line]
        return ['second' if 'Second Song' in line else 'first' for line in named]

    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--library', db, '--playlist', 'back to FRONT', '--target', SINK])
    code = player.finish(40)
    pcm = rec.stop()
    t.expect(code == 0, 'the playlist ended with exit code %s' % code)
    t.expect(order(player)[:2] == ['second', 'first'], 'the playlist played in the order %r' % (order(player),))
    segments, strange = counter_segments(pcm)
    t.expect(len(segments) == 2 and strange == 0, 'of the playlist, %d pieces and %d strange frames were heard' % (len(segments), strange))
    t.expect(counts() == [('First Song', 3, 1), ('Second Song', 3, 0)], 'after the playlist: %r' % (counts(),))
    # The playlist file itself, named to the player like any file.
    player = Player(inst, exe, ['--library', db, '--target', SINK, listed])
    code = player.finish(40)
    t.expect(code == 0 and order(player)[:2] == ['second', 'first'], 'the playlist file: exit code %s, order %r' % (code, order(player)))
    player = Player(inst, exe, ['--library', db, '--playlist', 'no such list', '--target', SINK])
    code = player.finish(10)
    t.expect(code == 1 and player.said('there is no playlist called'), 'exit code %s for a playlist that is not there' % code)
    # Words that find nothing, and an album that is not there: said, and nothing plays.
    player = Player(inst, exe, ['--library', db, '--album', 'no such thing', '--target', SINK])
    code = player.finish(10)
    t.expect(code == 1 and player.said('no album in the library'), 'exit code %s for an album that is not there' % code)
    player = Player(inst, exe, ['--library', os.path.join(inst.work, 'not-there.db'), '--find', 'song', '--target', SINK])
    code = player.finish(10)
    t.expect(code == 1 and player.said('there is no library yet'), 'exit code %s without a library' % code)


@scenario
def everything_is_played_equally_loud(t, inst, exe, files):
    """--loudness: the library measures two albums of different loudness, and each reaches the sink at the level that makes them alike; a file nobody measured arrives untouched"""
    tool = os.path.join(os.path.dirname(os.path.abspath(exe)), 'arietta-library')
    if not t.expect(os.path.exists(tool), 'arietta-library is not beside the player'):
        return
    music = os.path.join(inst.work, 'loud-music')
    loud, soft = os.path.join(music, 'Level Band - Loud Album (2020)'), os.path.join(music, 'Level Band - Soft Album (2021)')
    os.makedirs(loud)
    os.makedirs(soft)
    # One tone of 1 kHz in both channels: its loudness is its level, by the definition of the measure.
    write_tone_wav(os.path.join(loud, '01 - Loud Song.wav'), 8, tones=(1000,), amplitude=0.5)         # -6.0 LUFS
    write_tone_wav(os.path.join(soft, '01 - Soft Song.wav'), 8, tones=(1000,), amplitude=0.0625)      # -24.1 LUFS
    db = os.path.join(inst.work, 'loud-library.db')
    run = lambda *args: subprocess.run([tool, '--db', db] + list(args), env=inst.env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    t.expect(run('add', music).returncode == 0, 'the scan failed')
    measured = run('loudness')
    said = measured.stdout.decode('utf-8', 'replace').strip()
    t.note(said.splitlines()[0] if said else 'no output from the measuring')
    t.expect(measured.returncode == 0 and '2 tracks on 2 albums measured' in said, 'the measuring said: ' + said)
    t.expect('measured for 2 of 2 tracks' in run('status').stdout.decode('utf-8', 'replace'), 'the library does not say that it has the loudness')

    def played(words, *more):
        rec = Recorder(inst, 44100)
        player = Player(inst, exe, ['--library', db, '--album', words, '--target', SINK] + list(more))
        code = player.finish(40)
        level, _ = tone_level(rec.stop(), 44100, 1000)
        t.expect(code == 0, 'exit code %s' % code)
        return level, player.last_path()

    # Without the option: as the files are, 18 dB apart, and nothing is said to be done to them.
    plain_loud, path = played('loud album')
    t.expect(plain_loud is not None and abs(plain_loud - 20 * math.log10(0.5)) < 0.01, 'the loud album as it is arrives at %s dB' % plain_loud)
    t.expect('by Arietta' not in path, 'without levelling the path is: ' + path)
    # With it: the loud one 12 dB down, the soft one 6 dB up (it has room for that: its highest sample is at a sixteenth).
    level_loud, path_loud = played('loud album', '--loudness', 'album')
    level_soft, path_soft = played('soft album', '--loudness', 'album')
    t.note(path_loud)
    t.note(path_soft)
    if t.expect(level_loud is not None and level_soft is not None, 'no tone in the recordings'):
        t.note('levelled: the loud album at %.2f dB, the soft one at %.2f dB' % (level_loud, level_soft))
        t.expect(abs(level_loud - level_soft) < 0.15, 'the two albums arrive %.2f dB apart' % abs(level_loud - level_soft))
        t.expect(abs(level_loud - (-18.0)) < 0.15, 'the tone that is as loud as the reference should arrive at -18 dB, not %.2f' % level_loud)
    t.expect('12.0 dB lower by Arietta (the album\'s loudness)' in path_loud, 'the path line of the loud album: ' + path_loud)
    t.expect('dB higher by Arietta (the album\'s loudness)' in path_soft, 'the path line of the soft album: ' + path_soft)
    # A file the library has not measured and whose tags say nothing: untouched, though levelling is on.
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--target', SINK, '--loudness', 'track', files['count6']])
    code = player.finish(30)
    segments, strange = counter_segments(rec.stop())
    t.expect(code == 0 and len(segments) == 1 and strange == 0, 'the unmeasured file: exit code %s, %d pieces, %d strange frames' % (code, len(segments), strange))
    t.expect('by Arietta' not in player.last_path(), 'the unmeasured file\'s path: ' + player.last_path())


def eq_response_db(bands, hz, rate):
    """What a profile does to a tone, worked out here from the textbook formulas of its filters (not by asking the player)."""
    total = 0.0
    for kind, f0, gain, q in bands:
        a = 10 ** (gain / 40.0)
        w0 = 2 * math.pi * f0 / rate
        cw, alpha = math.cos(w0), math.sin(w0) / (2 * q)
        if kind == 'PK':
            b = (1 + alpha * a, -2 * cw, 1 - alpha * a)
            d = (1 + alpha / a, -2 * cw, 1 - alpha / a)
        elif kind == 'LSC':
            r = 2 * math.sqrt(a) * alpha
            b = (a * ((a + 1) - (a - 1) * cw + r), 2 * a * ((a - 1) - (a + 1) * cw), a * ((a + 1) - (a - 1) * cw - r))
            d = ((a + 1) + (a - 1) * cw + r, -2 * ((a - 1) + (a + 1) * cw), (a + 1) + (a - 1) * cw - r)
        else:
            r = 2 * math.sqrt(a) * alpha
            b = (a * ((a + 1) + (a - 1) * cw + r), -2 * a * ((a - 1) + (a + 1) * cw), a * ((a + 1) + (a - 1) * cw - r))
            d = ((a + 1) - (a - 1) * cw + r, 2 * ((a - 1) - (a + 1) * cw), (a + 1) - (a - 1) * cw - r)
        w = 2 * math.pi * hz / rate
        z1, z2 = complex(math.cos(w), -math.sin(w)), complex(math.cos(2 * w), -math.sin(2 * w))
        total += 20 * math.log10(abs((b[0] + b[1] * z1 + b[2] * z2) / (d[0] + d[1] * z1 + d[2] * z2)))
    return total


@scenario
def the_equaliser_does_what_its_profile_says(t, inst, exe, files):
    """--eq: three tones through a profile of three filters arrive each at the level the profile's curve gives, lowered by what the profile says, and nothing else is changed"""
    bands = [('LSC', 105, 5.5, 0.70), ('PK', 1000, -3.2, 1.41), ('HSC', 10000, -4.0, 0.70)]
    profile = os.path.join(inst.work, 'Test Phones ParametricEQ.txt')
    with open(profile, 'w') as f:
        f.write('Preamp: -6.1 dB\n' + ''.join('Filter %d: ON %s Fc %g Hz Gain %g dB Q %g\n' % (i + 1, k, hz, g, q) for i, (k, hz, g, q) in enumerate(bands)))
    tones = (60, 1000, 12000)
    tone_file = os.path.join(inst.work, 'eq-tones.wav')
    write_tone_wav(tone_file, 8, tones=tones, amplitude=0.2)

    def levels(*more):
        rec = Recorder(inst, 44100)
        player = Player(inst, exe, ['--target', SINK] + list(more) + [tone_file])
        code = player.finish(30)
        pcm = rec.stop()
        t.expect(code == 0, 'exit code %s' % code)
        return [tone_level(pcm, 44100, hz)[0] for hz in tones], player.last_path()

    plain, _ = levels()
    shaped, path = levels('--eq', profile)
    t.note(path)
    t.expect('equalised by Arietta ("Test Phones", 3 filters, 6.1 dB lower so that what it raises cannot clip)' in path, 'the path line does not tell: ' + path)
    if t.expect(all(v is not None for v in plain + shaped), 'tones are missing from a recording'):
        for hz, before, after in zip(tones, plain, shaped):
            expected = eq_response_db(bands, hz, 44100) - 6.1
            t.note('%5d Hz: %.3f dB (the profile says %.3f)' % (hz, after - before, expected))
            t.expect(abs((after - before) - expected) < 0.02, 'the tone at %d Hz changed by %.3f dB, the profile says %.3f' % (hz, after - before, expected))
    # A file that is no profile: said, and nothing plays.
    bad = os.path.join(inst.work, 'not-a-profile.txt')
    with open(bad, 'w') as f:
        f.write('nothing of the kind\n')
    player = Player(inst, exe, ['--target', SINK, '--eq', bad, tone_file])
    code = player.finish(10)
    t.expect(code == 2 and player.said('no filters'), 'exit code %s for a file without filters' % code)


@scenario
def speed_and_pitch_each_without_the_other(t, inst, exe, files):
    """--speed 1.5: a tone keeps its pitch and its level, and nine seconds take six; --pitch 12: the tone an octave higher, and nine seconds take nine"""
    tone_file = os.path.join(inst.work, 'speed-tone.wav')
    write_tone_wav(tone_file, 9, tones=(1000,), amplitude=0.25)

    def play(*more):
        rec = Recorder(inst, 44100)
        player = Player(inst, exe, ['--target', SINK] + list(more) + [tone_file])
        code = player.finish(30)
        pcm = rec.stop()
        values = array.array('i')
        values.frombytes(pcm)
        if sys.byteorder == 'big':
            values.byteswap()
        left = values[0::2]
        sounding = [i for i in range(len(left)) if abs(left[i]) > 2 ** 24]
        span = (sounding[-1] - sounding[0]) / 44100 if sounding else 0
        return code, pcm, span, player

    code, plain, plain_span, _ = play()
    t.expect(code == 0, 'exit code %s' % code)
    code, faster, span, player = play('--speed', '1.5')
    if code == 2 and player.said('needs Rubber Band'):
        t.note('this build has no Rubber Band: nothing to try')
        return
    t.expect(code == 0, 'exit code %s' % code)
    path = player.last_path()
    t.note(path)
    t.expect('played at 1.5 times its speed, at its own pitch (Rubber Band)' in path, 'the path line does not tell: ' + path)
    t.note('nine seconds took %.3f s as recorded, %.3f s at 1.5 times the speed' % (plain_span, span))
    t.expect(abs(plain_span - 9) < 0.02, 'as recorded, the tone sounded for %.3f s' % plain_span)
    t.expect(abs(span - 6) < 0.03, 'at 1.5 times the speed, nine seconds of the tone sounded for %.3f s, not 6' % span)
    before = tone_level(plain, 44100, 1000)[0]
    kept = tone_level(faster, 44100, 1000)[0]
    moved = tone_level(faster, 44100, 1500)[0]
    if t.expect(None not in (before, kept, moved), 'the tone is missing from a recording'):
        t.note('1000 Hz: %.2f dB as recorded, %.2f dB faster; 1500 Hz faster: %.1f dB' % (before, kept, moved))
        t.expect(abs(kept - before) < 0.5, 'faster, the tone came out at %.2f dB instead of %.2f' % (kept, before))
        t.expect(moved < before - 60, 'faster, there is a tone at 1.5 times the pitch (%.1f dB)' % moved)
    code, higher, span, player = play('--pitch', '12')
    t.expect(code == 0, 'exit code %s' % code)
    t.expect('12 semitones higher, at its own speed' in player.last_path(), 'the path line does not tell: ' + player.last_path())
    t.expect(abs(span - 9) < 0.03, 'an octave higher, nine seconds of the tone sounded for %.3f s' % span)
    octave = tone_level(higher, 44100, 2000)[0]
    left_over = tone_level(higher, 44100, 1000)[0]
    if t.expect(None not in (octave, left_over), 'the tone is missing from a recording'):
        t.note('an octave higher: 2000 Hz at %.2f dB, 1000 Hz at %.1f dB' % (octave, left_over))
        t.expect(abs(octave - before) < 1.0, 'an octave higher, the tone came out at %.2f dB instead of %.2f' % (octave, before))
        t.expect(left_over < before - 60, 'an octave higher, the tone is still there at its own pitch (%.1f dB)' % left_over)


@scenario
def pre_emphasis_is_undone_where_the_sheet_says_so(t, inst, exe, files):
    """a track whose cue sheet says "FLAGS PRE": four tones arrive lowered as the CD standard's de-emphasis curve says (50 and 15 microseconds); --deemphasis off leaves them as they are"""
    tones = (60, 1000, 5000, 15000)
    folder = os.path.join(inst.work, 'emphasised')
    os.makedirs(folder, exist_ok=True)
    tone_file = os.path.join(folder, 'boosted.wav')
    write_tone_wav(tone_file, 8, tones=tones, amplitude=0.15)
    with open(os.path.join(folder, 'boosted.cue'), 'w') as f:
        f.write('FILE "boosted.wav" WAVE\n  TRACK 01 AUDIO\n    FLAGS PRE\n    INDEX 01 00:00:00\n')

    def levels(*more):
        rec = Recorder(inst, 44100)
        player = Player(inst, exe, ['--target', SINK] + list(more) + [tone_file])
        code = player.finish(30)
        pcm = rec.stop()
        t.expect(code == 0, 'exit code %s' % code)
        return [tone_level(pcm, 44100, hz)[0] for hz in tones], player.last_path()

    plain, plain_path = levels('--deemphasis', 'off')
    t.expect('de-emphasis' not in plain_path, 'switched off, the path still names it: ' + plain_path)
    undone, path = levels()
    t.note(path)
    t.expect('de-emphasis by Arietta' in path, 'the path line does not tell: ' + path)
    if t.expect(all(v is not None for v in plain + undone), 'tones are missing from a recording'):
        for hz, before, after in zip(tones, plain, undone):
            w = 2 * math.pi * hz
            curve = 10 * math.log10((1 + (w * 15e-6) ** 2) / (1 + (w * 50e-6) ** 2))
            t.note('%5d Hz: %.3f dB (the curve says %.3f)' % (hz, after - before, curve))
            t.expect(abs((after - before) - curve) < 0.08, 'the tone at %d Hz changed by %.3f dB, the curve says %.3f' % (hz, after - before, curve))


def tone_level_in(pcm, rate, hz, channel, seconds=4):
    """Level in dB of the tone at `hz` in one channel of a stereo recording, over whole seconds from the middle."""
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    one = values[channel::2]
    other = values[1 - channel::2]
    nonzero = [i for i in range(0, min(len(one), len(other)), 16) if one[i] or other[i]]
    count = rate * seconds
    if not nonzero or nonzero[-1] - nonzero[0] < count:
        return None
    start = (nonzero[0] + nonzero[-1]) // 2 - count // 2
    w = 2 * math.pi * hz / rate
    c = sum(one[start + i] * math.cos(w * i) for i in range(count)) * 2 / count / 2147483648.0
    s_ = sum(one[start + i] * math.sin(w * i) for i in range(count)) * 2 / count / 2147483648.0
    return 20 * math.log10(max(math.hypot(c, s_), 1e-30))


def write_stereo_wav(path, seconds, left, right, rate=44100):
    """24-bit stereo; `left` and `right` are lists of (hz, amplitude) for the tones of each channel."""
    data = bytearray()
    for i in range(int(seconds * rate)):
        for tones in (left, right):
            v = sum(a * math.sin(2 * math.pi * hz * i / rate) for hz, a in tones)
            data += int(round(v * 8388607)).to_bytes(3, 'little', signed=True)
    header = (b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ' +
              struct.pack('<IHHIIHH', 16, 1, 2, rate, rate * 6, 6, 24) + b'data' + struct.pack('<I', len(data)))
    with open(path, 'wb') as f:
        f.write(header + data)


def write_filter_wav(path, rate, channels):
    """An impulse response as measuring programs write it: 32-bit float, one list of points per channel."""
    frames = max(len(c) for c in channels)
    data = bytearray()
    for i in range(frames):
        for c in channels:
            data += struct.pack('<f', c[i] if i < len(c) else 0.0)
    header = (b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ' +
              struct.pack('<IHHIIHH', 16, 3, len(channels), rate, rate * 4 * len(channels), 4 * len(channels), 32) + b'data' + struct.pack('<I', len(data)))
    with open(path, 'wb') as f:
        f.write(header + data)


@scenario
def crossfeed_gives_each_ear_some_of_the_other_channel(t, inst, exe, files):
    """--crossfeed: a low and a high tone in the left channel only reach the right one as the form says (softer, the high one hardly), and a tone in the middle is not changed"""
    rate, hz, between_db = 44100, 700.0, 6.0
    low, high, middle = 80, 6000, 1000
    tone_file = os.path.join(inst.work, 'crossfeed-tones.wav')
    write_stereo_wav(tone_file, 8, [(low, 0.2), (high, 0.2), (middle, 0.2)], [(middle, 0.2)])

    def levels(*more):
        rec = Recorder(inst, rate)
        player = Player(inst, exe, ['--target', SINK] + list(more) + [tone_file])
        code = player.finish(30)
        pcm = rec.stop()
        t.expect(code == 0, 'exit code %s' % code)
        return {(tone, ch): tone_level_in(pcm, rate, tone, ch) for tone in (low, high, middle) for ch in (0, 1)}, player.last_path()

    plain, _ = levels()
    fed, path = levels('--crossfeed', 'medium')
    t.note(path)
    t.expect('crossfeed by Arietta (medium: 700 Hz, 6.0 dB; played 0.' in path, 'the path line does not tell: ' + path)
    # What the form says, worked out here: the difference of the channels through a first-order
    # low-pass (made for the sample rate by the usual substitution) with gain g at the bottom,
    # added to the left and taken from the right; all of it lower by the most a tone can gain.
    g = 1 / (1 + 10 ** (between_db / 20))
    k = math.tan(math.pi * hz / rate)

    def across(tone):
        z = complex(math.cos(2 * math.pi * tone / rate), -math.sin(2 * math.pi * tone / rate))
        return g * k * (1 + z) / ((1 + k) + (k - 1) * z)

    most = max((math.sqrt((1 - g) ** 2 + x * x) + g) / math.sqrt(1 + x * x) for x in (10 ** (i / 100.0) for i in range(-300, 301)))
    lowering = -20 * math.log10(most)
    if t.expect(all(v is not None for v in list(plain.values()) + list(fed.values())), 'tones are missing from a recording'):
        for tone in (low, high):
            c = across(tone)
            # The tone was in the left channel only: its level there before is the measure.
            own = fed[(tone, 0)] - plain[(tone, 0)]
            other = fed[(tone, 1)] - plain[(tone, 0)]
            want_own, want_other = 20 * math.log10(abs(1 - c)) + lowering, 20 * math.log10(abs(c)) + lowering
            t.note('%5d Hz, left only: left %.3f dB (the form says %.3f), right %.3f dB (%.3f)' % (tone, own, want_own, other, want_other))
            t.expect(abs(own - want_own) < 0.02, 'the tone at %d Hz stayed on its side at %.3f dB, the form says %.3f' % (tone, own, want_own))
            t.expect(abs(other - want_other) < 0.05, 'the tone at %d Hz crossed over at %.3f dB, the form says %.3f' % (tone, other, want_other))
        for ch in (0, 1):
            change = fed[(middle, ch)] - plain[(middle, ch)]
            t.note('%5d Hz, in the middle: channel %d changed by %.4f dB (the lowering is %.4f)' % (middle, ch, change, lowering))
            t.expect(abs(change - lowering) < 0.005, 'the tone in the middle changed by %.4f dB in channel %d; only the lowering of %.4f was due' % (change, ch, lowering))

    player = Player(inst, exe, ['--target', SINK, '--crossfeed', 'loud', tone_file])
    code = player.finish(10)
    t.expect(code == 2 and player.said('--crossfeed takes'), 'exit code %s for a setting that is none' % code)


@scenario
def a_correction_filter_does_what_its_response_says(t, inst, exe, files):
    """--convolve: tones through a filter made for another sample rate arrive at the levels its response gives; a file per channel goes to its channel"""
    rate = 44100
    tones = (60, 1000, 12000)
    tone_file = os.path.join(inst.work, 'convolve-tones.wav')
    write_tone_wav(tone_file, 8, tones=tones, amplitude=0.2)

    def levels(*more):
        rec = Recorder(inst, rate)
        player = Player(inst, exe, ['--target', SINK] + list(more) + [tone_file])
        code = player.finish(30)
        pcm = rec.stop()
        t.expect(code == 0, 'exit code %s: %s' % (code, ' '.join(player.lines)[-300:]))
        return {(tone, ch): tone_level_in(pcm, rate, tone, ch) for tone in tones for ch in (0, 1)}, player.last_path()

    plain, _ = levels()
    # A filter of three points at 48 kHz. Its response is the sum of three turning pointers; it
    # never rises above the line (0.5 + 0.25 + 0.125 at most), so nothing is lowered.
    made_for = 48000
    points = [0.0] * 46
    points[0], points[20], points[45] = 0.5, 0.25, -0.125
    room = os.path.join(inst.work, 'Test room.wav')
    write_filter_wav(room, made_for, [points])
    shaped, path = levels('--convolve', room)
    t.note(path)
    # (Brought down from a higher rate, its edge lies below the new rate's half: said since 2026-12-12.)
    t.expect('correction filter applied by Arietta ("Test room", ' in path and 'made for 48.0 kHz and brought to 44.1 kHz, which lowers what lies above 20.0 kHz)' in path,
             'the path line does not tell: ' + path)
    t.expect('lower so that' not in path, 'nothing was to be lowered: ' + path)
    if t.expect(all(v is not None for v in list(plain.values()) + list(shaped.values())), 'tones are missing from a recording'):
        for tone in tones:
            w = 2 * math.pi * tone / made_for
            response = sum(v * complex(math.cos(w * n), -math.sin(w * n)) for n, v in enumerate(points) if v)
            expected = 20 * math.log10(abs(response))
            for ch in (0, 1):
                change = shaped[(tone, ch)] - plain[(tone, ch)]
                if ch == 0:
                    t.note('%5d Hz: %.3f dB (the filter\'s response says %.3f)' % (tone, change, expected))
                t.expect(abs(change - expected) < 0.02, 'the tone at %d Hz changed by %.3f dB in channel %d, the response says %.3f' % (tone, change, ch, expected))
    # A file per channel, at the audio's own rate, named the wrong way round on the command line.
    folder = os.path.join(inst.work, 'pair')
    os.makedirs(folder)
    write_filter_wav(os.path.join(folder, 'Desk R.wav'), rate, [[0.25]])
    write_filter_wav(os.path.join(folder, 'Desk L.wav'), rate, [[0.5]])
    paired, path = levels('--convolve', os.path.join(folder, 'Desk R.wav'), '--convolve', os.path.join(folder, 'Desk L.wav'))
    t.note(path)
    t.expect('correction filter applied by Arietta ("Desk", 1 point)' in path, 'the path line of the pair: ' + path)
    if t.expect(all(v is not None for v in paired.values()), 'tones are missing from the recording of the pair'):
        left, right = paired[(1000, 0)] - plain[(1000, 0)], paired[(1000, 1)] - plain[(1000, 1)]
        t.note('a file per channel: left %.3f dB, right %.3f dB' % (left, right))
        t.expect(abs(left - 20 * math.log10(0.5)) < 0.01 and abs(right - 20 * math.log10(0.25)) < 0.01, 'left %.3f dB and right %.3f dB; -6.02 and -12.04 were due' % (left, right))
    # The same by naming the folder.
    by_folder, path = levels('--convolve', folder)
    if t.expect(all(v is not None for v in by_folder.values()), 'tones are missing from the recording by folder'):
        t.expect(abs((by_folder[(1000, 1)] - plain[(1000, 1)]) - 20 * math.log10(0.25)) < 0.01, 'naming the folder did not give the same')
    # A file that is no filter: said, and nothing plays.
    player = Player(inst, exe, ['--target', SINK, '--convolve', files['count6'], '--convolve', room, tone_file])
    code = player.finish(10)
    t.expect(code == 2 and player.said('--convolve'), 'exit code %s for files that do not go together' % code)


@scenario
def pcm_is_made_into_dsd(t, inst, exe, files):
    """--to-dsd: a tone in a PCM file reaches the sink as DSD (inside PCM, the only way a sink without hardware takes it), at the level a disc would have it; a sink that takes no DSD gets the PCM as it is"""
    hz, amplitude = 1000, 0.5
    tone_file = os.path.join(inst.work, 'to-dsd-tone.wav')
    write_tone_wav(tone_file, 6, tones=(hz,), amplitude=amplitude)
    rec = Recorder(inst, DOP_RATE)
    player = Player(inst, exe, ['--target', SINK, '--to-dsd', '64', '--dop', tone_file], trust_virtual=True)
    code = player.finish(40)
    pcm = rec.stop()
    path = player.last_path()
    t.note(path)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect('44.1 kHz PCM made into DSD64 by Arietta' in path, 'the path line does not say what was made of the PCM: ' + path)
    t.expect('DSD over PCM (DoP, 176.4 kHz) to ' + SINK_TEXT in path, 'the path line does not name DoP: ' + path)
    # The words that carry DSD: a marker in the top byte of both channels, alternating, and two
    # bytes of DSD under it (the earlier one higher up).
    frames = len(pcm) // 8
    carried = []                                # the left channel's DSD bytes, in order
    faults, last_marker, others = 0, None, 0
    for f in range(frames):
        w = pcm[f * 8:f * 8 + 8]
        if w[3] == w[7] and w[3] in (0x05, 0xFA) and w[0] == 0 and w[4] == 0:
            if last_marker == w[3]:
                faults += 1
            last_marker = w[3]
            carried.append(w[2])
            carried.append(w[1])
        elif w != bytes(8):
            others += 1
    t.expect(others == 0, '%d frames arrived that are neither silence nor DSD inside PCM' % others)
    t.expect(faults == 0, '%d times the marker did not alternate' % faults)
    seconds = len(carried) / (DOP_RATE * 2)
    if not t.expect(5.5 < seconds < 8.0, '%.2f s of DSD arrived, about 6.3 were due (the file and the silence around it)' % seconds):
        return
    # The tone in the bits: each byte counted as one sample of eight bits (more bits up than down
    # is a positive sample); two seconds from the middle of what arrived.
    ones = [bin(v).count('1') for v in range(256)]
    rate = DOP_RATE * 2                         # bytes of DSD a second, for one channel
    start, count = len(carried) // 2 - rate, rate * 2
    w = 2 * math.pi * hz / rate
    c = s_ = 0.0
    for i in range(count):
        v = (2 * ones[carried[start + i]] - 8) / 8.0
        c += v * math.cos(w * i)
        s_ += v * math.sin(w * i)
    level = 20 * math.log10(max(math.hypot(c, s_) * 2 / count, 1e-30))
    expected = 20 * math.log10(amplitude * 0.5)
    t.note('the tone in the DSD: %.3f dB against "every bit up"; PCM full scale is the reference level of DSD, so %.3f was due' % (level, expected))
    t.expect(abs(level - expected) < 0.02, 'the tone arrived at %.3f dB, %.3f was due' % (level, expected))
    # A sink that takes no DSD at all (no DoP asked for): said, and the PCM arrives as it is.
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--target', SINK, '--to-dsd', '64', files['count6']])
    code = player.finish(30)
    segments, strange = counter_segments(rec.stop())
    t.expect(code == 0 and len(segments) == 1 and strange == 0, 'without DSD: exit code %s, %d pieces, %d strange frames' % (code, len(segments), strange))
    t.expect(player.said('does not take DSD64 now') and player.said('playing PCM instead'), 'nothing said about playing PCM instead')
    t.expect('made into DSD' not in player.last_path(), 'the path line claims DSD: ' + player.last_path())


@scenario
def dsd_stays_dsd_with_the_volume_down(t, inst, exe, files):
    """--dsd-stays: DSD with the volume at -6 dB reaches the sink as DSD (inside PCM), made anew 6 dB lower; at full volume it is the file's own"""
    hz = 1000
    dff = os.path.join(inst.work, 'stays-tone.dff')
    audio = write_tone_dff(dff, 3, hz, 0.25)

    def play(more):
        rec = Recorder(inst, DOP_RATE)
        player = Player(inst, exe, ['--target', SINK, '--dop', '--dsd-stays'] + more + [dff], trust_virtual=True)
        code = player.finish(40)
        return code, rec.stop(), player

    def carried_in(pcm):
        """The left channel's DSD bytes inside PCM, in order, and frames that were neither that nor silence."""
        carried, others = bytearray(), 0
        for f in range(len(pcm) // 8):
            w = pcm[f * 8:f * 8 + 8]
            if w[3] == w[7] and w[3] in (0x05, 0xFA) and w[0] == 0 and w[4] == 0:
                carried.append(w[2])
                carried.append(w[1])
            elif w != bytes(8):
                others += 1
        return bytes(carried), others

    ones = [bin(v).count('1') for v in range(256)]

    def level_of(carried):
        """The tone's level in dB against every bit up, over a second from the middle."""
        rate = DOP_RATE * 2
        start = len(carried) // 2 - rate // 2
        w = 2 * math.pi * hz / rate
        c = s_ = 0.0
        for i in range(rate):
            v = (2 * ones[carried[start + i]] - 8) / 8.0
            c += v * math.cos(w * i)
            s_ += v * math.sin(w * i)
        return 20 * math.log10(max(math.hypot(c, s_) * 2 / rate, 1e-30))

    code, pcm, player = play([])
    full, others = carried_in(pcm)
    t.note(player.last_path())
    t.expect(code == 0 and others == 0, 'at full volume: exit code %s, %d frames neither DSD nor silence' % (code, others))
    left = audio[0::2]
    if not t.expect(len(full) > 2 * DOP_RATE * 2 and left[100000:104000] in full, 'at full volume the DSD that arrived is not the file\'s own'):
        return
    code, pcm, player = play(['--volume', '-6'])
    path = player.last_path()
    t.note(path)
    lowered, others = carried_in(pcm)
    t.expect(code == 0 and others == 0, 'at -6 dB: exit code %s, %d frames neither DSD nor silence' % (code, others))
    t.expect('made into DSD64 by Arietta' in path and 'the volume at -6.0 dB by Arietta' in path, 'the path line does not say the DSD was made anew at -6 dB: ' + path)
    if not t.expect(len(lowered) > 2 * DOP_RATE * 2, 'at -6 dB only %.2f s of DSD arrived' % (len(lowered) / (DOP_RATE * 2))):
        return
    a, b = level_of(full), level_of(lowered)
    t.note('the tone: %.3f dB at full volume, %.3f dB at -6 dB' % (a, b))
    t.expect(abs((b - a) + 6.0) < 0.1, 'the DSD made anew is %.3f dB from the file\'s own, -6.0 was due' % (b - a))


def kept_queue(state):
    """The queue the app wrote down: in a file of its own beside its state file, written only
    when the queue is another one (the state file is written three times a minute)."""
    try:
        with open(state + '.queue') as f:
            return json.load(f)
    except (OSError, ValueError):
        return []


def quiet_bus_config(inst):
    """A configuration for a session bus of the test's own on which a call starts nothing: the usual one
    reads the system's service files and starts whatever service a call names, with the test's
    surroundings (on 2026-12-09 a call to the file managers' interface on such a bus opened the
    desktop's file manager on the screen of the computer the tests ran on). It names no place for
    services: a call to a name nobody holds is refused at once."""
    path = os.path.join(inst.work, 'quiet-bus.conf')
    with open(path, 'w') as f:
        f.write('<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"\n'
                ' "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">\n'
                '<busconfig><type>session</type><listen>unix:dir=%s</listen><auth>EXTERNAL</auth>\n'
                '<policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy>'
                '</busconfig>\n' % inst.work)
    return path


def app_env(inst):
    """The surroundings for the desktop app in a test: no screen, and a folder of the test's own for what
    programs keep while they run (the app's lock and socket: see src/app/instance.h), so that a test
    neither meets an Arietta someone has open on the machine nor leaves anything in their folder."""
    env = dict(inst.env)
    env['QT_QPA_PLATFORM'] = 'offscreen'
    run = os.path.join(inst.work, 'app-run')
    os.makedirs(run, mode=0o700, exist_ok=True)
    env['XDG_RUNTIME_DIR'] = run
    env['XDG_CACHE_HOME'] = os.path.join(inst.work, 'app-cache')
    env.pop('XDG_ACTIVATION_TOKEN', None)
    # No optical drive: the app would read a disc in the computer's own (and wait for it when it
    # quits: with a disc in the drive, the app played two seconds longer than it was asked to).
    env['ARIETTA_CD_DRIVES'] = ''
    return env


@scenario
def the_app_plays_what_the_library_holds(t, inst, exe, files):
    """the desktop app, without a screen: it shows a library, plays an album from it, and the samples arrive unchanged"""
    import shutil
    here = os.path.dirname(os.path.abspath(exe))
    app, tool = os.path.join(here, 'arietta'), os.path.join(here, 'arietta-library')
    if not os.path.exists(app):
        t.note('the app is not built (no Qt): nothing to test')
        return
    music = os.path.join(inst.work, 'app-music')
    album = os.path.join(music, 'App Band - App Album (2021)')
    os.makedirs(album)
    shutil.copy(files['count6'], os.path.join(album, '01 - Counted.wav'))
    db = os.path.join(inst.work, 'app-library.db')
    made = subprocess.run([tool, '--db', db, 'add', music], env=inst.env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    t.expect(made.returncode == 0, 'the scan ended with %s' % made.returncode)
    picture = os.path.join(inst.work, 'app.png')
    env = app_env(inst)
    rec = Recorder(inst, 48000)
    done = subprocess.run([app, '--library', db, '--target', SINK, '--play-album', '1', '--page', 'queue', '--shot', picture], env=env, stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    time.sleep(0.5)
    pcm = rec.stop()
    said = done.stdout.decode('utf-8', 'replace').strip()
    t.expect(done.returncode == 0, 'the app ended with %s: %s' % (done.returncode, said[-300:]))
    t.expect(os.path.exists(picture) and os.path.getsize(picture) > 20000, 'no picture of the window was written')
    # It played for about three and a half seconds and was then closed in the middle of the track.
    segments, strange = counter_segments(pcm)
    t.note('heard: ' + ', '.join('%d..%d' % (s[0], s[1]) for s in segments) + '; %d other frames' % strange)
    if t.expect(len(segments) == 1, 'the recording has %d pieces, expected 1' % len(segments)):
        t.expect(segments[0][0] == 1, 'the track did not start at its first sample')
        t.expect(2.0 * 48000 < segments[0][1] < 4.5 * 48000, 'about 3.5 s should have been heard, not %.2f s' % (segments[0][1] / 48000))
    t.expect(strange <= FADE, '%d recorded frames are not samples of the file' % strange)
    with __import__('sqlite3').connect(db) as con:
        counts = list(con.execute('select play_count, skip_count from tracks'))
    t.expect(counts == [(1, 0)], 'half of the track was heard, so it counts as played once: %r' % (counts,))


@scenario
def the_app_answers_the_desktop_and_remembers(t, inst, exe, files):
    """the app as a media player on the session bus (media keys, the desktop's widget), and its queue kept between starts"""
    import shutil
    here = os.path.dirname(os.path.abspath(exe))
    app, tool = os.path.join(here, 'arietta'), os.path.join(here, 'arietta-library')
    if not os.path.exists(app) or not shutil.which('dbus-run-session') or not shutil.which('busctl'):
        t.note('the app, dbus-run-session or busctl is not there: nothing to test')
        return
    music = os.path.join(inst.work, 'desk-music')
    album = os.path.join(music, 'Desk Band - Desk Album (2022)')
    os.makedirs(album)
    shutil.copy(files['count30'], os.path.join(album, '01 - First Desk Song.wav'))
    # (Long enough that "play" in the second run does not reach its end however slowly the app starts.)
    shutil.copy(files['count30'], os.path.join(album, '02 - Second Desk Song.wav'))
    # The first song has words, in a file beside it; the second has none.
    with open(os.path.join(album, '01 - First Desk Song.lrc'), 'w') as f:
        f.write('[00:01.00]a line for the desk\n[00:04.00]and one more\n')
    db, state = os.path.join(inst.work, 'desk-library.db'), os.path.join(inst.work, 'desk-state.json')
    subprocess.run([tool, '--db', db, 'add', music], env=inst.env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60)
    env = app_env(inst)
    env.pop('DBUS_SESSION_BUS_ADDRESS', None)
    name = 'org.mpris.MediaPlayer2.arietta /org/mpris/MediaPlayer2'
    get = 'busctl --user get-property %s org.mpris.MediaPlayer2.Player' % name
    call = 'busctl --user call %s org.mpris.MediaPlayer2.Player' % name

    def session(script, *app_args):
        """Runs the app on a session bus of its own and a script of questions beside it; returns the answers by label."""
        lines = ['"%s" --library "%s" --state "%s" --target %s %s &' % (app, db, state, SINK, ' '.join(app_args)), 'APP=$!', 'sleep 2.5']
        for step in script:
            # printf, not echo: where sh is dash (Debian, Ubuntu), echo makes busctl's "\n" a line break.
            lines.append('printf "%%s\\n" "@%s $(%s 2>&1)"' % (step[0], step[1]) if step[0] else step[1])
        lines += ['wait $APP', 'echo "@exit $?"']
        done = subprocess.run(['dbus-run-session', '--config-file=' + quiet_bus_config(inst), '--', 'sh', '-c', '\n'.join(lines)], env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=90)
        answers = {}
        for line in done.stdout.decode('utf-8', 'replace').splitlines():
            if line.startswith('@'):
                label, _, rest = line[1:].partition(' ')
                answers[label] = rest
        return answers

    a = session([('status', get + ' PlaybackStatus'), ('meta', get + ' Metadata'), ('identity', 'busctl --user get-property %s org.mpris.MediaPlayer2 Identity' % name),
                 ('', call + ' PlayPause'), ('', 'sleep 0.8'), ('paused', get + ' PlaybackStatus'),
                 ('', call + ' Play'), ('', 'sleep 0.8'), ('again', get + ' PlaybackStatus'),
                 ('', 'busctl --user set-property %s org.mpris.MediaPlayer2.Player Volume d 0.5' % name), ('', 'sleep 0.6'), ('volume', get + ' Volume'),
                 ('', call + ' Next'), ('', 'sleep 1.2'), ('second', get + ' Metadata'), ('position', get + ' Position')],
                '--play-album', '1', '--quit-after', '9')
    t.note('first run: ' + ', '.join('%s=%s' % (k, v[:60]) for k, v in sorted(a.items()) if k not in ('meta', 'second')))
    t.expect(a.get('identity') == 's "Arietta"', 'the program is not on the bus as Arietta: %r' % a.get('identity'))
    t.expect(a.get('status') == 's "Playing"', 'status while playing: %r' % a.get('status'))
    t.expect('First Desk Song' in a.get('meta', '') and 'Desk Band' in a.get('meta', '') and 'Desk Album' in a.get('meta', ''), 'the track is not described: %r' % a.get('meta'))
    t.expect(a.get('paused') == 's "Paused"', 'status after the pause key: %r' % a.get('paused'))
    t.expect(a.get('again') == 's "Playing"', 'status after the play key: %r' % a.get('again'))
    t.expect(a.get('volume', '').startswith('d 0.5'), 'the volume set by the desktop reads back as %r' % a.get('volume'))
    t.expect('a line for the desk' in a.get('meta', '') and 'and one more' in a.get('meta', '') and '[00:' not in a.get('meta', ''),
             'the words of the song are not told to the desktop as text: %r' % a.get('meta'))
    t.expect('Second Desk Song' in a.get('second', ''), 'after "next" the track is: %r' % a.get('second'))
    t.expect('a line for the desk' not in a.get('second', ''), 'the words of the song before are still told: %r' % a.get('second'))
    t.expect(a.get('exit') == '0', 'the app ended with %r' % a.get('exit'))

    # Started again: nothing plays (no device is opened), the queue and the place are there, and "play" goes on from it.
    b = session([('status', get + ' PlaybackStatus'), ('meta', get + ' Metadata'), ('volume', get + ' Volume'),
                 ('', call + ' Play'), ('', 'sleep 1.5'), ('playing', get + ' PlaybackStatus'), ('position', get + ' Position'),
                 ('', call + ' Stop'), ('', 'sleep 0.8'), ('stopped', get + ' PlaybackStatus')],
                '--quit-after', '8')
    t.note('second run: ' + ', '.join('%s=%s' % (k, v[:60]) for k, v in sorted(b.items()) if k != 'meta'))
    t.expect(b.get('status') == 's "Stopped"', 'a fresh start plays by itself: %r' % b.get('status'))
    t.expect('Second Desk Song' in b.get('meta', ''), 'the track the listener was at is not shown: %r' % b.get('meta'))
    t.expect(b.get('volume', '').startswith('d 0.5'), 'the volume was not kept: %r' % b.get('volume'))
    t.expect(b.get('playing') == 's "Playing"', '"play" did not go on: %r' % b.get('playing'))
    try:
        micro = int(b.get('position', 'x 0').split()[1])
    except (ValueError, IndexError):
        micro = -1
    # It was left about three seconds into the second track, and has played a second and a half since.
    t.expect(3.0e6 < micro < 8.0e6, 'after going on, the place in the track is %.2f s' % (micro / 1e6))
    t.expect(b.get('stopped') == 's "Stopped"', 'status after "stop": %r' % b.get('stopped'))


@scenario
def the_app_closes_properly_when_it_is_told_to_go(t, inst, exe, files):
    """Ctrl+C or the end of the session: the app writes down where the listener was and leaves its library in one file"""
    import shutil
    import signal
    here = os.path.dirname(os.path.abspath(exe))
    app, tool = os.path.join(here, 'arietta'), os.path.join(here, 'arietta-library')
    if not os.path.exists(app):
        t.note('the app is not built (no Qt): nothing to test')
        return
    music = os.path.join(inst.work, 'going-music')
    album = os.path.join(music, 'Going Band - Going Album (2023)')
    os.makedirs(album)
    shutil.copy(files['count30'], os.path.join(album, '01 - Long Enough.wav'))
    db, state = os.path.join(inst.work, 'going-library.db'), os.path.join(inst.work, 'going-state.json')
    subprocess.run([tool, '--db', db, 'add', music], env=inst.env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60)
    env = app_env(inst)
    for name, number in (('interrupt', signal.SIGINT), ('terminate', signal.SIGTERM)):
        for left in (state, state + '.queue'):    # (the round before wrote both)
            if os.path.exists(left):
                os.remove(left)
        running = subprocess.Popen([app, '--library', db, '--state', state, '--target', SINK, '--no-mpris', '--play-album', '1'], env=env, stdin=subprocess.DEVNULL,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        time.sleep(3.0)
        t.expect(os.path.exists(db + '-wal'), 'while the app runs, the library is expected to have its file of late changes beside it')
        running.send_signal(number)
        try:
            code = running.wait(timeout=10)
        except subprocess.TimeoutExpired:
            running.kill()
            code = 'no end within ten seconds'
        t.expect(code == 0, 'told to %s, the app ended with %s' % (name, code))
        kept = {}
        if t.expect(os.path.exists(state), 'told to %s, the app did not write down its queue' % name):
            with open(state) as f:
                kept = json.load(f)
        t.expect(len(kept_queue(state)) == 1 and 1.5 < kept.get('position', 0) < 6, 'what was written down: %d entries, at %.2f s' % (len(kept_queue(state)), kept.get('position', 0)))
        t.expect(not os.path.exists(db + '-wal'), 'told to %s, the app left changes to the library lying beside its file' % name)


@scenario
def a_second_start_hands_over_to_the_app_that_runs(t, inst, exe, files):
    """one Arietta per listener: a file opened while the app runs plays in the app that runs, sample for sample, and commands from a terminal reach it"""
    import shutil
    here = os.path.dirname(os.path.abspath(exe))
    app = os.path.join(here, 'arietta')
    if not os.path.exists(app):
        t.note('the app is not built (no Qt): nothing to test')
        return
    env = app_env(inst)
    db, state = os.path.join(inst.work, 'second-library.db'), os.path.join(inst.work, 'second-state.json')
    # A file no library knows, in a folder that names it.
    folder = os.path.join(inst.work, 'handed over', 'Counting Band - Numbers (2024)')
    os.makedirs(folder)
    song = os.path.join(folder, '03 - Up to Six.wav')
    shutil.copy(files['count6'], song)
    base = [app, '--library', db, '--state', state]

    def tell(*args):
        done = subprocess.run(base + list(args), env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
        return done.returncode, done.stdout.decode('utf-8', 'replace').strip()

    code, said = tell('--next')
    t.expect(code == 1 and 'not running' in said, 'a command with no Arietta running: %s, %r' % (code, said))
    running = subprocess.Popen(base + ['--target', SINK, '--no-mpris', '--quit-after', '40'], env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        # Until the program that was just begun has got as far as being Arietta, nothing runs, and that is the answer.
        end = time.monotonic() + 15
        code, said = tell('--what')
        while code != 0 and time.monotonic() < end:
            time.sleep(0.2)
            code, said = tell('--what')
        t.expect(code == 0 and said == 'Nothing plays.', 'asked what plays at the start: %s, %r' % (code, said))
        rec = Recorder(inst, 48000)
        started = time.monotonic()
        code, said = tell(song)
        t.expect(code == 0 and said == '', 'handing a file over: %s, %r' % (code, said))
        t.expect(time.monotonic() - started < 3, 'handing a file over took %.1f s' % (time.monotonic() - started))
        time.sleep(2.0)
        code, said = tell('--what')
        t.note('what plays: ' + ' / '.join(said.splitlines()))
        t.expect(said.startswith('Playing: Up to Six') and 'Counting Band · Numbers' in said, 'the file is not what plays, or not named by its place: %r' % said)
        t.expect('Arietta test sink' in said, 'the way to the device is not told: %r' % said)
        code, said = tell('--pause')
        time.sleep(1.0)
        t.expect(tell('--what')[1].startswith('Paused: Up to Six'), 'after --pause: %r' % tell('--what')[1])
        tell('--play-pause')
        time.sleep(0.5)
        t.expect(tell('--what')[1].startswith('Playing: Up to Six'), 'after --play-pause: %r' % tell('--what')[1])
        # To the end of the queue: what plays is not interrupted, and the queue grows.
        tell('--queue', folder)
        time.sleep(1.0)
        t.expect('track 1 of 2 in the queue' in tell('--what')[1], 'after --queue: %r' % tell('--what')[1])
        code, said = tell('--list-queue')
        lines = said.splitlines()
        t.expect(code == 0 and len(lines) == 2 and lines[0].startswith('\u25b6 1. Up to Six \u00b7 Counting Band \u00b7 Numbers'), '--list-queue: %s, %r' % (code, said))
        # What is not understood changes nothing and says why (nothing that changes the sound here:
        # the recording is checked below).
        code, said = tell('--seek', 'soon')
        t.expect(code == 1 and 'is no place' in said, '--seek soon: %s, %r' % (code, said))
        tell('--stop')
        time.sleep(0.8)
        pcm = rec.stop()
        segments, strange = counter_segments(pcm)
        t.note('heard: ' + ', '.join('%d..%d' % (g[0], g[1]) for g in segments) + '; %d other frames' % strange)
        if t.expect(len(segments) == 2, 'the recording has %d pieces, expected 2 (one before the pause, one after)' % len(segments)):
            t.expect(segments[0][0] == 1, 'the file did not start at its first sample')
            # Between the pieces lie the samples that fade out at the pause and fade in again after it
            # (pcm_pause_loses_nothing looks at those closely): no more than a fade's worth.
            gap = segments[1][0] - segments[0][1] - 1
            t.expect(0 < gap <= FADE, 'around the pause %d samples are not there exactly' % gap)
            t.expect(segments[1][1] > 3.0 * 48000, 'only %.2f s were heard' % (segments[1][1] / 48000))
        t.expect(strange <= 3 * FADE, '%d recorded frames are not samples of the file' % strange)
        # A plain second start: no second player, and the one that runs goes on.
        code, said = tell()
        t.expect(code == 0 and running.poll() is None, 'a second plain start: %s, %r; the first one %s' % (code, said, 'runs' if running.poll() is None else 'is gone'))
        # The queue for programs (docs/control.md), and changed from outside.
        code, said = tell('--list-queue', '--json')
        try:
            answer = json.loads(said)
        except ValueError:
            answer = {}
        ids = [e.get('id') for e in answer.get('entries', [])]
        t.expect(code == 0 and answer.get('version') == 1 and len(ids) == 2 and ids[0] != ids[1], '--list-queue --json: %s, %r' % (code, said))
        code, said = tell('--move', '2,1')
        t.expect(code == 0, '--move 2,1: %s, %r' % (code, said))
        code, said = tell('--list-queue', '--json')
        try:
            moved = [e.get('id') for e in json.loads(said).get('entries', [])]
        except ValueError:
            moved = []
        t.expect(moved == ids[::-1], 'after --move 2,1 the ids are %r, were %r' % (moved, ids))
        code, said = tell('--remove', '3')
        t.expect(code == 1 and 'entries 1 to 2' in said, '--remove 3: %s, %r' % (code, said))
        code, said = tell('--play-entry', 'first')
        t.expect(code == 1 and 'takes a place' in said, '--play-entry first: %s, %r' % (code, said))
        code, said = tell('--quit')
        t.expect(code == 0, '--quit: %s, %r' % (code, said))
        try:
            ended = running.wait(timeout=10)
        except subprocess.TimeoutExpired:
            ended = 'no end within ten seconds'
        t.expect(ended == 0, 'told to quit, the app ended with %s' % ended)
    finally:
        if running.poll() is None:
            running.kill()
            running.wait()
    left = sorted(os.listdir(env['XDG_RUNTIME_DIR']))
    t.expect(not [name for name in left if name.startswith('arietta-')], 'left behind for the next start to trip over: %r' % left)
    kept = {}
    if t.expect(os.path.exists(state), 'the app did not write down its queue'):
        with open(state) as f:
            kept = json.load(f)
    t.expect(os.path.exists(state) and 'queue' not in kept, 'the state file holds the queue itself: %r' % sorted(kept))
    t.expect([e.get('path') for e in kept_queue(state)] == [song, song], 'the queue that was kept: %r' % [e.get('path') for e in kept_queue(state)])

    # Music dropped on the window, as a file manager drops it (the app sends itself those events:
    # --drop). Onto a queue that holds something it goes to the end and nothing starts ...
    def dropped(state_file):
        running = subprocess.Popen([app, '--library', db, '--state', state_file, '--silent', '--no-mpris', '--quit-after', '6', '--drop', folder], env=env,
                                   stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        time.sleep(3.0)
        done = subprocess.run([app, '--library', db, '--state', state_file, '--what'], env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
        said = done.stdout.decode('utf-8', 'replace').strip()
        try:
            running.wait(timeout=15)
        except subprocess.TimeoutExpired:
            running.kill()
            running.wait()
        return said, running.stdout.read().decode('utf-8', 'replace').strip()

    said, complaints = dropped(state)
    t.expect(said.startswith('Stopped at: Up to Six') and 'of 3 in the queue' in said, 'after a drop onto a queue of two: %r (the app said: %r)' % (said, complaints[-300:]))
    # ... and into an empty queue it plays at once.
    said, complaints = dropped(os.path.join(inst.work, 'second-state-empty.json'))
    t.expect(said.startswith('Playing: Up to Six') and 'track 1 of 1 in the queue' in said, 'after a drop into an empty queue: %r (the app said: %r)' % (said, complaints[-300:]))


@scenario
def a_start_while_the_last_one_ends_becomes_the_app(t, inst, exe, files):
    """Arietta told to quit waits a moment for a server of the listener's own to take the last play: a file opened meanwhile is not handed to the one that ends, but played by the start that opened it"""
    import http.server
    here = os.path.dirname(os.path.abspath(exe))
    app = os.path.join(here, 'arietta')
    if not os.path.exists(app):
        t.note('the app is not built (no Qt): nothing to test')
        return
    env = app_env(inst)
    song = open(files['count6'], 'rb').read()
    asked = []

    class Server(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            what = self.path.split('?')[0]
            asked.append(what)
            if what == '/rest/scrobble.view':
                time.sleep(1.7)
            body = song if what == '/rest/stream.view' else b'{"subsonic-response": {"status": "ok", "version": "1.16.1"}}'
            try:
                self.send_response(200)
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            except OSError:
                pass

    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Server)
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    db, state = os.path.join(inst.work, 'ending-library.db'), os.path.join(inst.work, 'ending-state.json')
    with open(state, 'w') as f:
        json.dump({'version': 1, 'index': 0, 'settings': {'releasesAsked': True, 'servers': [
            {'key': 'k1', 'product': 'navidrome', 'address': 'http://127.0.0.1:%d' % server.server_port, 'user': 'me', 'salt': 's', 'token': 't'}]}}, f)
    with open(state + '.queue', 'w') as f:
        json.dump([{'path': 'server:k1/so-1', 'subtrack': -1, 'from': 0, 'to': -1, 'track': 0, 'title': 'Song', 'artist': 'Band', 'album': 'Album', 'seconds': 6}], f)
    base = [app, '--library', db, '--state', state, '--silent', '--no-mpris']

    def tell(*args):
        done = subprocess.run(base + list(args), env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
        return done.returncode, done.stdout.decode('utf-8', 'replace').strip()

    def place():
        code, said = tell('--what', '--json')
        try:
            answer = json.loads(said)
        except ValueError:
            return 0
        return answer.get('position', 0) if answer.get('playing') else 0

    first = subprocess.Popen(base + ['--play', '--quit-after', '40'], env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    second = None
    try:
        end = time.monotonic() + 20
        while place() < 3.4 and time.monotonic() < end:
            time.sleep(0.1)
        code, said = tell('--quit')
        t.expect(code == 0, '--quit: %s, %r' % (code, said))
        end = time.monotonic() + 5
        while '/rest/scrobble.view' not in asked and time.monotonic() < end:
            time.sleep(0.02)
        t.expect('/rest/scrobble.view' in asked, 'the server was not told of the play: %r' % asked)
        t.expect(first.poll() is None, 'the first one did not wait for the server: nothing is tried here')
        second = subprocess.Popen(base + [files['count6'], '--quit-after', '40'], env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        first.wait(20)
        end = time.monotonic() + 10
        while place() <= 0 and second.poll() is None and time.monotonic() < end:
            time.sleep(0.1)
        t.expect(second.poll() is None, 'the start that opened a file ended with %s: it was handed to the one that was ending' % second.poll())
        code, said = tell('--what')
        t.expect(code == 0 and said.startswith('Playing: '), 'the file opened is not played: %s, %r' % (code, said))
        t.note('after the first one had gone: ' + ' / '.join(said.splitlines()[:2]))
        tell('--quit')
        second.wait(20)
    finally:
        for p in (first, second):
            if p and p.poll() is None:
                p.kill()
                p.wait()
        server.shutdown()


@scenario
def next_while_paused(t, inst, exe, files):
    """"next" during a pause: the next track is shown at once, nothing plays until the pause ends"""
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--target', SINK, files['count30'], files['count6']])
    time.sleep(1.5)
    player.key(b' ')
    time.sleep(1.0)
    player.key(b'n')
    shown, end = False, time.monotonic() + 2
    while not shown and time.monotonic() < end:
        time.sleep(0.05)
        shown = player.says_now('[2/2]')
    t.expect(shown, 'the next track is not shown during the pause')
    time.sleep(1.0)
    player.key(b' ')
    code = player.finish(20)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    segments, strange = counter_segments(pcm)
    # the first track fades into the pause; the second starts at its first sample, as it is
    t.expect(strange <= FADE, '%d recorded frames are not samples of the files' % strange)
    t.note('pieces: ' + ', '.join('%d..%d' % (s[0], s[1]) for s in segments))
    if t.expect(len(segments) == 2, 'the recording has %d pieces, expected 2' % len(segments)):
        t.expect(segments[0][0] == 1 and 48000 < segments[0][1] < 2 * 48000, 'the first track was not heard for about 1.5 s')
        t.expect(segments[1][0] == 1 and segments[1][1] == files['count6_frames'], 'the second track was not heard whole')
        gap = (segments[1][2] - segments[0][3]) / 48000
        t.note('silent for %.2f s between the tracks' % gap)
        t.expect(gap > 1.8, 'the second track started %.2f s after the first stopped: during the pause' % gap)


def frames_of(pcm, channels):
    """A recording as a list of frames (tuples of 32-bit values), silence left out."""
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    frames = [tuple(values[i:i + channels]) for i in range(0, len(values) - channels + 1, channels)]
    return [f for f in frames if any(f)]


@scenario
def one_channel_goes_to_both_loudspeakers(t, inst, exe, files):
    """a file with one channel on a stereo output: the same samples left and right, nothing else"""
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--target', SINK, files['mono3']])
    code = player.finish(20)
    heard = frames_of(rec.stop(), 2)
    t.expect(code == 0, 'exit code %s' % code)
    wanted = [((n + 1) << 8, (n + 1) << 8) for n in range(files['mono3_frames'])]
    t.expect(heard == wanted, '%d frames recorded, %d expected, or other samples' % (len(heard), len(wanted)))
    t.note(player.last_path())
    t.expect('left and the right loudspeaker alike' in player.last_path(), 'the path line does not tell: ' + player.last_path())
    t.expect('mixed' not in player.last_path(), 'the path line speaks of mixing: ' + player.last_path())


@scenario
def stereo_is_placed_on_a_surround_output(t, inst, exe, files):
    """stereo on an output with six channels: left and right get the samples, four channels stay silent"""
    inst.make_sink(SURROUND, SURROUND_TEXT, 'FL FR FC LFE RL RR')
    try:
        listed = inst.tool(exe, '--outputs').stdout.decode('utf-8', 'replace')
        t.expect('Loudspeakers  5.1' in listed, '--outputs does not show the loudspeakers of the surround sink')
        rec = Recorder(inst, 48000, target=SURROUND, channels=6, channel_map='FL,FR,FC,LFE,RL,RR')
        player = Player(inst, exe, ['--target', SURROUND, files['count6']])
        code = player.finish(20)
        heard = frames_of(rec.stop(), 6)
    finally:
        inst.remove_sink(SURROUND)
    t.expect(code == 0, 'exit code %s' % code)
    wanted = [((n + 1) << 8, -((n + 1) << 8), 0, 0, 0, 0) for n in range(files['count6_frames'])]
    t.expect(heard == wanted, '%d frames recorded, %d expected, or other samples' % (len(heard), len(wanted)))
    t.note(player.last_path())
    t.expect("placed among the device's 6 channels" in player.last_path(), 'the path line does not tell: ' + player.last_path())
    t.expect('mixed' not in player.last_path() and 'mixes' not in player.last_path(), 'the path line speaks of mixing: ' + player.last_path())


@scenario
def surround_reaches_the_right_loudspeakers(t, inst, exe, files):
    """5.1 with side surrounds on an output that calls them rear: every channel arrives on its loudspeaker, unchanged"""
    inst.make_sink(SURROUND, SURROUND_TEXT, 'FL FR FC LFE RL RR')
    try:
        rec = Recorder(inst, 48000, target=SURROUND, channels=6, channel_map='FL,FR,FC,LFE,RL,RR')
        player = Player(inst, exe, ['--target', SURROUND, files['six3']])
        code = player.finish(20)
        heard = frames_of(rec.stop(), 6)
    finally:
        inst.remove_sink(SURROUND)
    t.expect(code == 0, 'exit code %s' % code)
    wanted = [tuple(((n + 1) * 8 + c) << 8 for c in range(6)) for n in range(files['six3_frames'])]
    t.expect(heard == wanted, '%d frames recorded, %d expected, or other samples' % (len(heard), len(wanted)))
    t.expect(player.said('6 ch (5.1)'), 'the source line does not name the layout')
    t.note(player.last_path())
    t.expect('mixed' not in player.last_path() and 'mixes' not in player.last_path(), 'the path line speaks of mixing: ' + player.last_path())


CARD = 'arietta-test-card'                   # a card with four outputs, offered in two parts of two
CARD_PARTS = {'a': ('arietta-test-card-line-a', 'Test card Line A', 'AUX0', 'AUX1'),
              'b': ('arietta-test-card-line-b', 'Test card Line B', 'AUX2', 'AUX3')}


class CardInParts:
    """A stand-in for a sound card whose outputs the sound system offers as several sinks, built
    the way PipeWire builds it (seen on a card with four outputs, 2026-12-02): the card's own node
    with all its channels, kept from other programs, and for each pair of outputs a relay: a sink
    of two channels and a stream that leads from it into the card's node. The nodes say of
    themselves what PipeWire's say ("api.alsa.split..."), also that they are of a sound device
    (which lets the path be judged as a sound card's is): they are null sinks all the same, and
    nothing here can reach a device."""

    def __init__(self, inst, parts='a'):
        self.inst = inst
        self.relays = []
        inst.tool('pw-cli', 'create-node', 'adapter',
                  '{ factory.name=support.null-audio-sink node.name=%s node.description="Test card" media.class=Audio/Sink/Internal '
                  'object.linger=true audio.position=[AUX0 AUX1 AUX2 AUX3] api.alsa.split.parent=true api.alsa.split.name=%s '
                  'api.alsa.path="test-card" device.api=alsa }' % (CARD, CARD))
        wait_for(lambda: inst.node_id(CARD) is not None, 5, 'the test card did not appear')
        for part in parts:
            name, text, first, second = CARD_PARTS[part]
            self.relays.append(inst.spawn(
                ['pw-loopback', '--channels', '2',
                 '--capture-props', '{ media.class=Audio/Sink node.name=%s node.description="%s" audio.position=[FL FR] api.alsa.split.name=%s '
                 'api.alsa.split.position=[%s,%s] api.alsa.split.hw-position=[AUX0,AUX1,AUX2,AUX3] api.alsa.path="test-card" device.api=alsa }'
                 % (name, text, CARD, first, second),
                 '--playback-props', '{ node.name=%s.split node.description="Split %s" media.class=Stream/Output/Audio/Internal '
                 'audio.position=[%s %s] target.object=%s stream.dont-remix=true node.passive=true node.dont-fallback=true }'
                 % (name, text, first, second, CARD)], 'relay-%s.log' % part))
            wait_for(lambda: inst.node_id(name) is not None, 5, 'a part of the test card did not appear')
        time.sleep(1.0)

    def remove(self):
        for relay in self.relays:
            relay.terminate()
            relay.wait()
        self.inst.remove_sink(CARD)
        time.sleep(0.3)


class StandInCards:
    """Sound cards as the sound system plays to them, without a card: PipeWire's own ALSA sinks on
    the stand-in ALSA device (fake_alsa_device.cpp), in a private sound system of their own whose
    ALSA configuration names nothing else. What a card is given, behind everything PipeWire does to
    the samples, is in a file (`given`). They are sound devices to whoever looks, so DSD over PCM
    needs no leave to go to them."""

    def __init__(self, t, inst, files, cards=('card_a', 'card_b'), rates='44100 48000 88200 96000 176400 192000'):
        self.work = tempfile.mkdtemp(prefix='cards-', dir=inst.work)
        plugin = os.path.join(files['native_build'], 'libasound_module_pcm_arietta_fake.so')
        if not t.expect(os.path.isfile(plugin), 'build asound_module_pcm_arietta_fake or set --native-build'):
            raise RuntimeError('no stand-in device')
        config = os.path.join(self.work, 'alsa.conf')
        with open(config, 'w') as f:
            f.write('pcm_type.arietta_fake { lib "%s" }\n' % plugin)
            for card in cards:
                f.write('pcm.%s { type arietta_fake rates [ %s ] formats [ S32_LE ] record "%s" }\n' % (card, rates, self.file(card)))
        self.inst = Instance(self.work)
        self.inst.env['ALSA_CONFIG_PATH'] = config

    def __enter__(self):
        try:
            self.inst.start()
        except BaseException:
            self.inst.stop()
            raise
        return self

    def __exit__(self, *_):
        self.inst.stop()

    def file(self, card):
        return os.path.join(self.work, card + '.raw')

    def add(self, card, text, more=''):
        r = self.inst.tool('pw-cli', 'create-node', 'adapter',
                           '{ factory.name=api.alsa.pcm.sink node.name=%s node.description="%s" media.class=Audio/Sink object.linger=true '
                           'api.alsa.path=%s device.api=alsa %s }' % (card, text, card, more))
        wait_for(lambda: self.inst.node_id(card) is not None, 5, 'no %s: %s' % (card, r.stderr))
        time.sleep(0.5)

    def default(self, card):
        self.inst.tool('wpctl', 'set-default', str(self.inst.node_id(card)))
        time.sleep(0.5)

    def move_arietta(self, exe, music, card):
        """Plays to the default output and moves the stream to `card`, as the listener does it in the
        desktop's volume mixer. The session manager keeps that: Arietta's streams go there from now on."""
        player = Player(self.inst, exe, [music])
        wait_for(lambda: player.path_now(), 10, 'nothing plays')
        self.inst.tool('pw-metadata', str(self.inst.node_id('arietta')), 'target.object', str(self.props(card)['object.serial']), 'Spa:Id')
        time.sleep(2.0)
        player.key(b'q')
        player.finish(10)

    def lead(self, card, leader, on=True):
        """What plays to `card` is recorded from its monitor for `leader`, as a program that takes an
        echo away does it (or no longer): the two then run in one graph, which one of them leads."""
        for side in ('FL', 'FR'):
            self.inst.tool('pw-link', *([] if on else ['-d']), '%s:monitor_%s' % (card, side), '%s:playback_%s' % (leader, side))

    def props(self, card):
        for o in self.inst.dump():
            if o.get('type') == 'PipeWire:Interface:Node' and o['info'].get('props', {}).get('node.name') == card:
                return o['info']['props']
        return {}

    def forget(self, card):
        """Empties what the card was given so far. Where the card stays open it goes on writing at its
        place, and what was there before reads as silence."""
        time.sleep(0.3)
        if os.path.exists(self.file(card)):
            os.truncate(self.file(card), 0)

    def given(self, card):
        if not os.path.exists(self.file(card)):
            return b''
        with open(self.file(card), 'rb') as f:
            data = f.read()
        return data[:len(data) // 8 * 8]


@scenario
def a_sound_card_offered_in_parts(t, inst, exe, files):
    """a card with four outputs that the sound system offers as two outputs of two: the samples reach its first two outputs unchanged, and the way is judged by the card, not by the relay in front of it"""
    if not shutil.which('pw-loopback'):
        t.note('skipped: no pw-loopback program to make the relays with')
        return
    part = CARD_PARTS['a'][0]
    card = CardInParts(inst)
    try:
        listed = inst.tool(exe, '--outputs').stdout.decode('utf-8', 'replace')
        t.expect('Test card Line A' in listed and 'outputs 1 and 2 of 4' in listed, '--outputs does not say which part of the card the sink is')
        t.expect('--target ' + CARD + '\n' not in listed, "the card's own node, which programs do not play to, is listed as an output")
        rec = Recorder(inst, 48000, target=CARD, channels=4, channel_map='AUX0,AUX1,AUX2,AUX3')
        player = Player(inst, exe, ['--target', part, files['count6']])
        code = player.finish(20)
        heard = frames_of(rec.stop(), 4)
    finally:
        card.remove()
    t.expect(code == 0, 'exit code %s' % code)
    wanted = [((n + 1) << 8, -((n + 1) << 8), 0, 0) for n in range(files['count6_frames'])]
    t.expect(heard == wanted, '%d frames recorded, %d expected, or other samples' % (len(heard), len(wanted)))
    path = player.last_path()
    t.note(path)
    t.expect('bit-perfect to Test card Line A' in path, 'the path line does not say bit-perfect: ' + path)
    t.expect(not player.said('0.0 kHz') and not player.said('resampl'), 'a path line speaks of a rate of zero or of resampling')


@scenario
def a_part_of_a_card_turned_down_and_its_other_part_in_use(t, inst, exe, files):
    """a card offered in parts: a volume set on the part is seen (it is applied in software); what another program plays on the other part is not mixed with ours and is not said to be"""
    if not shutil.which('pw-loopback'):
        t.note('skipped: no pw-loopback program to make the relays with')
        return
    part, other_part = CARD_PARTS['a'][0], CARD_PARTS['b'][0]
    card = CardInParts(inst, 'ab')
    try:
        rec = Recorder(inst, 48000, target=CARD, channels=4, channel_map='AUX0,AUX1,AUX2,AUX3')
        player = Player(inst, exe, ['--target', part, files['count30']])
        time.sleep(2.0)
        # Another program on the card's other two outputs.
        other = subprocess.Popen(['pw-cat', '--playback', '--target', other_part, files['count6']], env=inst.env,
                                 stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(3.0)
        clean_with_other = player_lines_so_far(player)
        other.terminate()
        other.wait()
        time.sleep(1.0)
        heard = frames_of(rec.stop(), 4)
        # The part turned down by the sound system's own control.
        inst.set_volume(part, 0.5)
        time.sleep(2.0)
        inst.set_volume(part, 1.0)
        time.sleep(1.5)
        player.key(b'q')
        code = player.finish(10)
    finally:
        card.remove()
    t.notes += [line for line in player.lines if line.startswith('output:')]
    t.expect(code == 0, 'exit code %s' % code)
    # Ours on the first two outputs, sample for sample, whatever played on the other two meanwhile.
    ours = [f[:2] for f in heard if f[0] or f[1]]
    t.expect(len(ours) > 48000 and all(f == ((n + 1) << 8, -((n + 1) << 8)) for n, f in enumerate(ours)),
             'the samples on the first two outputs are not the file\'s (%d frames)' % len(ours))
    t.expect(any(f[2] or f[3] for f in heard), 'nothing arrived on the other two outputs: the other program was not heard there')
    t.expect(not any('shared with' in line for line in clean_with_other), 'what plays on the other part is said to be mixed with ours')
    t.expect(player.said('device volume -18.1 dB applied in software'), 'the volume set on the part is not in the path line')
    t.expect('bit-perfect to Test card Line A' in player.last_path(), 'the last path line is not clean again: ' + player.last_path())


@scenario
def a_volume_set_on_an_output_that_is_no_sound_card_is_seen(t, inst, exe, files):
    """a volume set on a virtual output (a filter, an equaliser's sink) is applied to the samples there, and the path line says so"""
    player = Player(inst, exe, ['--target', SINK, files['count30']])
    time.sleep(2.0)
    inst.set_volume(SINK, 0.5)
    time.sleep(2.0)
    inst.set_volume(SINK, 1.0)
    time.sleep(1.5)
    player.key(b'q')
    code = player.finish(10)
    t.notes += [line for line in player.lines if line.startswith('output:')]
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('device volume -18.1 dB applied in software'), 'the volume set on the sink is not in the path line')
    t.expect('volume' not in player.last_path(), 'the last path line is not clean again: ' + player.last_path())


@scenario
def noise_the_sound_system_adds_is_seen(t, inst, exe, files):
    """noise that an output's converter is set to add is said in the path line"""
    player = Player(inst, exe, ['--target', SINK, files['count30']])
    time.sleep(2.0)
    node = str(inst.node_id(SINK))
    inst.tool('pw-cli', 'set-param', node, 'Props', '{ params = [ "dither.noise" 2 ] }')
    time.sleep(2.0)
    inst.tool('pw-cli', 'set-param', node, 'Props', '{ params = [ "dither.noise" 0 ] }')
    time.sleep(1.5)
    player.key(b'q')
    code = player.finish(10)
    t.notes += [line for line in player.lines if line.startswith('output:')]
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('adds noise to the lowest bits'), 'the noise set on the sink is not in the path line')
    t.expect('noise' not in player.last_path(), 'the last path line is not clean again: ' + player.last_path())


def player_lines_so_far(player):
    """The path lines a running player has printed up to now."""
    # Opened anew by its place among this program's open files: the player writes through the
    # same open file, and a look that moved its position would move the player's.
    with open('/proc/self/fd/%d' % player.out.fileno(), 'rb') as f:
        text = re.sub(r'\x1b\[K', '', f.read().decode('utf-8', 'replace')).replace('\r', '\n')
    return [line for line in text.split('\n') if line.startswith('output:')]


def tone_in(samples, rate, hz, seconds=3):
    """Level in dB (full scale = 0) of a tone in a list of 32-bit samples, measured over the middle of it."""
    count = rate * seconds
    sounding = [i for i in range(0, len(samples), 64) if samples[i]]
    if not sounding or sounding[-1] - sounding[0] < count:
        return None
    start = (sounding[0] + sounding[-1]) // 2 - count // 2
    w = 2 * math.pi * hz / rate
    c = sum(samples[start + i] * math.cos(w * i) for i in range(count)) * 2 / count / 2147483648.0
    q = sum(samples[start + i] * math.sin(w * i) for i in range(count)) * 2 / count / 2147483648.0
    return 20 * math.log10(max(math.hypot(c, q), 1e-30))


@scenario
def surround_is_mixed_down_by_arietta(t, inst, exe, files):
    """5.1 on a stereo output: Arietta mixes it down by the usual rules, each channel at its level, the bass effects channel left out"""
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--target', SINK, files['tones6']])
    code = player.finish(20)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    t.note(player.last_path())
    t.expect('5.1 mixed down to stereo by Arietta (without the bass effects channel, 7.7 dB lower so that it cannot clip)' in player.last_path(),
             'the path line does not tell: ' + player.last_path())
    t.expect('channels are mixed to' not in player.last_path(), 'the sound system still mixes: ' + player.last_path())
    t.expect(player.said('Arietta mixes it down to stereo itself'), 'no notice about the mixing')
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    left, right = values[0::2], values[1::2]
    lowered = 1 / (1 + 2 * math.sqrt(0.5))
    own, shared = 20 * math.log10(0.2 * lowered), 20 * math.log10(0.2 * math.sqrt(0.5) * lowered)
    # FL 500 Hz, FR 700, FC 1100, bass effects 60, SL 1700, SR 2300, each at 0.2 of full scale
    wanted = {'left': {500: own, 1100: shared, 1700: shared, 700: None, 2300: None, 60: None},
              'right': {700: own, 1100: shared, 2300: shared, 500: None, 1700: None, 60: None}}
    for side, samples in (('left', left), ('right', right)):
        found = []
        for hz, level in sorted(wanted[side].items()):
            got = tone_in(samples, 48000, hz)
            if not t.expect(got is not None, 'no audio on the %s' % side):
                break
            found.append('%d Hz %.2f dB' % (hz, got))
            if level is None:
                t.expect(got < -110, 'the tone of %d Hz is on the %s at %.1f dB, where it does not belong' % (hz, side, got))
            else:
                t.expect(abs(got - level) < 0.01, 'the tone of %d Hz is on the %s at %.3f dB, expected %.3f' % (hz, side, got, level))
        t.note('%s: %s' % (side, ', '.join(found)))
    # Told not to mix: the sound system does it, and the path line says that.
    player = Player(inst, exe, ['--target', SINK, '--downmix', 'off', files['six3']])
    code = player.finish(20)
    t.expect(code == 0, 'exit code %s with --downmix off' % code)
    t.expect('6 channels are mixed to 2' in player.last_path(), 'with --downmix off the path line is: ' + player.last_path())


@scenario
def surround_is_mixed_down_at_the_levels_chosen(t, inst, exe, files):
    """--mix-levels -6,off,lfe: the centre at half, the surrounds left out, the bass effects channel in at -3 dB, each tone where it belongs at its level"""
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--target', SINK, '--mix-levels', '-6,off,lfe', files['tones6']])
    code = player.finish(20)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    t.note(player.last_path())
    t.expect('5.1 mixed down to stereo by Arietta (with the bass effects channel, the centre at -6.0 dB, the surrounds left out' in player.last_path(),
             'the path line does not tell: ' + player.last_path())
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    left, right = values[0::2], values[1::2]
    lowered = 1 / (1 + 0.5 + math.sqrt(0.5))
    own, centre, bass = (20 * math.log10(0.2 * g * lowered) for g in (1, 0.5, math.sqrt(0.5)))
    # FL 500 Hz, FR 700, FC 1100, bass effects 60, SL 1700, SR 2300, each at 0.2 of full scale
    wanted = {'left': {500: own, 1100: centre, 60: bass, 700: None, 1700: None, 2300: None},
              'right': {700: own, 1100: centre, 60: bass, 500: None, 1700: None, 2300: None}}
    for side, samples in (('left', left), ('right', right)):
        found = []
        for hz, level in sorted(wanted[side].items()):
            got = tone_in(samples, 48000, hz)
            if not t.expect(got is not None, 'no audio on the %s' % side):
                break
            found.append('%d Hz %.2f dB' % (hz, got))
            if level is None:
                t.expect(got < -110, 'the tone of %d Hz is on the %s at %.1f dB, where it does not belong' % (hz, side, got))
            else:
                t.expect(abs(got - level) < 0.01, 'the tone of %d Hz is on the %s at %.3f dB, expected %.3f' % (hz, side, got, level))
        t.note('%s: %s' % (side, ', '.join(found)))


def reached_as_sent(pcm, frames):
    """Whether a counter file reached a card with its samples unchanged: (yes or no, in words). On a busy
    machine the private sound system, which has no real-time priority, now and then loses a block or puts
    a silent one in its place; what changes the samples changes nearly all of them."""
    pieces, strange = counter_segments(pcm)
    came = sum(last - first + 1 for first, last, _, _ in pieces)
    return strange < 0.01 * frames and came > 0.9 * frames, '%d of %d frames as sent, %d changed' % (came, frames, strange)


@scenario
def a_card_without_a_route_is_turned_down_by_the_sound_system(t, inst, exe, files):
    """the Pro Audio profile: the card's volume is applied to the samples, said so, and DoP is refused"""
    wave_file, frames = files['count6'], files['count6_frames']
    with StandInCards(t, inst, files) as cards:
        # As PipeWire has them: a card in the Pro Audio profile has no route (nobody to set its own
        # volume control), one in an ordinary profile has.
        cards.add('card_a', 'Pro card', 'device.id=4242 device.routes=0')
        cards.add('card_b', 'Card with a route', 'device.id=4243 device.routes=1')

        def play(card, *args):
            cards.forget(card)
            player = Player(cards.inst, exe, ['--target', card] + list(args))
            code = player.finish(30)
            t.note('%s: %s' % (card, player.last_path() or player.lines[-1:]))
            return player, code, cards.given(card)

        player, code, pcm = play('card_a', wave_file)
        t.expect(code == 0 and player.last_path() == 'output: bit-perfect to Pro card (48.0 kHz, S32LE)', 'at full volume: ' + player.last_path())
        same, words = reached_as_sent(pcm, frames)
        t.expect(same, 'at full volume: ' + words)

        cards.inst.set_volume('card_a', 0.7937005)            # half, as a desktop's volume control does it
        player, code, pcm = play('card_a', wave_file)
        t.expect(not reached_as_sent(pcm, frames)[0], 'the volume left the samples alone: this test says nothing')
        t.expect('not bit-perfect: device volume -6.0 dB applied in software' in player.last_path(), 'turned down: ' + player.last_path())
        t.expect('own volume control' not in player.last_path(), 'put down to the card itself: ' + player.last_path())
        player, code, pcm = play('card_a', '--dsd', 'dop', files['rand6'])
        t.expect(code == 1 and player.said('DSD over PCM is not possible: device volume -6.0 dB applied in software'), 'DoP not refused: %s' % player.lines[-2:])
        t.expect(not any(pcm), 'DoP words went through a volume')

        # The same numbers from a card whose route has its own control do it: nothing touches the samples.
        cards.inst.tool('pw-cli', 'set-param', str(cards.inst.node_id('card_b')), 'Props', '{ channelVolumes: [ 0.5, 0.5 ], softVolumes: [ 1.0, 1.0 ] }')
        player, code, pcm = play('card_b', wave_file)
        same, words = reached_as_sent(pcm, frames)
        t.expect(same, 'with a route: ' + words)
        t.expect(player.last_path() == "output: bit-perfect to Card with a route (48.0 kHz, S32LE); then the device's own volume control at -6.0 dB",
                 'with a route: ' + player.last_path())
        cards.inst.tool('pw-cli', 'set-param', str(cards.inst.node_id('card_b')), 'Props',
                        '{ mute: true, softMute: false, channelVolumes: [ 1.0, 1.0 ], softVolumes: [ 1.0, 1.0 ] }')
        player, code, pcm = play('card_b', wave_file)
        same, words = reached_as_sent(pcm, frames)
        t.expect(same, 'muted by its own control: ' + words)
        t.expect(player.last_path() == "output: bit-perfect to Card with a route (48.0 kHz, S32LE); then the device's own volume control is muted",
                 'muted by its own control: ' + player.last_path())


@scenario
def a_card_on_the_clock_of_another_is_resampled(t, inst, exe, files):
    """a card that follows another device's clock: PipeWire resamples for it, the path says so, DoP is refused"""
    wave_file, frames = files['count6'], files['count6_frames']
    one_graph = 'node.group=together'
    for kind, a, b, own in (('two cards', 'api.alsa.pcm.card=7', 'api.alsa.pcm.card=8', False),
                            ('clocks with names', 'clock.name=clock.one', 'clock.name=clock.two', False),
                            ('two outputs of one card', 'api.alsa.pcm.card=7', 'api.alsa.pcm.card=7', True),
                            ('one clock for both', 'clock.name=word.clock', 'clock.name=word.clock', True),
                            ('a virtual output leads', 'api.alsa.pcm.card=7', None, False)):
        with StandInCards(t, inst, files) as cards:
            cards.add('card_a', 'Listening card', 'device.id=4242 device.routes=1 priority.driver=1000 %s %s' % (one_graph, a))
            if b:
                cards.add('card_b', 'Leading card', 'device.id=4243 device.routes=1 priority.driver=2000 %s %s' % (one_graph, b))
            else:
                cards.inst.tool('pw-cli', 'create-node', 'adapter',
                                '{ factory.name=support.null-audio-sink node.name=card_b node.description="Leading card" media.class=Audio/Sink '
                                'object.linger=true audio.position=[FL FR] priority.driver=2000 %s }' % one_graph)
                wait_for(lambda: cards.inst.node_id('card_b') is not None, 5, 'no virtual output')
                time.sleep(0.5)
            player = Player(cards.inst, exe, ['--target', 'card_a', wave_file])
            time.sleep(2.0)
            t.expect(cards.props('card_a').get('node.driver-id') == cards.inst.node_id('card_b'), kind + ': the other card does not lead the graph')
            code = player.finish(30)
            same, words = reached_as_sent(cards.given('card_a'), frames)
            t.note('%s: %s; %s' % (kind, words, player.last_path()))
            t.expect(code == 0, '%s: exit code %s' % (kind, code))
            if own:
                t.expect(same, '%s: %s' % (kind, words))
                t.expect(player.last_path() == 'output: bit-perfect to Listening card (48.0 kHz, S32LE)', '%s: %s' % (kind, player.last_path()))
                continue
            t.expect(not same, kind + ': nothing was resampled, this test says nothing')
            t.expect(player.said('resampled by the sound system to follow the clock of "Leading card"'), '%s: %s' % (kind, player.last_path()))
            t.expect(not player.said('bit-perfect to'), kind + ': called bit-perfect')
            cards.forget('card_a')
            player = Player(cards.inst, exe, ['--target', 'card_a', '--dsd', 'dop', files['rand6']])
            code = player.finish(30)
            t.expect(code == 1 and player.said('DSD over PCM is not possible: resampled by the sound system to follow the clock'),
                     '%s: DoP not refused: %s' % (kind, player.lines[-2:]))
            t.expect(not any(cards.given('card_a')), kind + ': DoP words went through a resampler')


@scenario
def another_device_takes_the_clock_while_music_plays(t, inst, exe, files):
    """the clock changes hands in mid-music at one and the same rate, which no node's properties tell: the path says so at once, DoP stops, and what has gone counts no more"""
    wave_file = os.path.join(inst.work, 'count96.wav')
    write_counter_wav(wave_file, 40, rate=96000)
    led = 'resampled by the sound system to follow the clock of "Other card"'
    exact = 'output: bit-perfect to My DAC (96.0 kHz, S32LE)'

    def two(cards):
        cards.add('card_a', 'My DAC', 'device.id=4242 device.routes=1 priority.driver=1000 api.alsa.pcm.card=7')
        cards.add('card_b', 'Other card', 'device.id=4243 device.routes=1 priority.driver=2000 api.alsa.pcm.card=8')

    def came(cards, begin, end):
        """The frames the DAC was given between two moments, as reached_as_sent() has them."""
        pcm = cards.given('card_a')[begin // 8 * 8:end // 8 * 8]
        return reached_as_sent(pcm, len(pcm) // 8)

    with StandInCards(t, inst, files) as cards:
        cards.inst.force_rate(96000)                  # one rate before and after, whatever the system's own is
        two(cards)
        player = Player(cards.inst, exe, ['--target', 'card_a', wave_file])

        def path_becomes(what, when):
            try:
                wait_for(lambda: what(player.path_now()), 4, '')
            except RuntimeError:
                pass
            t.expect(what(player.path_now()), '%s: %s' % (when, player.path_now()))

        def stretch(seconds):
            """That much from now on, past what was on its way."""
            time.sleep(1.0)
            begin = os.path.getsize(cards.file('card_a'))
            time.sleep(seconds)
            return came(cards, begin, os.path.getsize(cards.file('card_a')))

        path_becomes(lambda p: p == exact, 'alone')
        same, words = stretch(1.5)
        t.expect(same, 'alone: ' + words)
        cards.lead('card_a', 'card_b')
        path_becomes(lambda p: led in p, 'another device leads')
        same, words = stretch(1.5)
        t.note('another device leads: %s; %s' % (words, player.path_now()))
        t.expect(not same, 'nothing was resampled, this test says nothing')
        # The other device leads no more, though it is still there.
        cards.lead('card_a', 'card_b', on=False)
        path_becomes(lambda p: p == exact, 'it leads no more')
        same, words = stretch(1.5)
        t.expect(same, 'it leads no more: ' + words)
        # It goes away while it leads, another output is given its number, and the DAC says
        # something of itself again (its volume was moved).
        cards.lead('card_a', 'card_b')
        path_becomes(lambda p: led in p, 'another device leads again')
        number = cards.inst.node_id('card_b')
        cards.inst.remove_sink('card_b')
        path_becomes(lambda p: p == exact, 'the other device has gone')
        cards.inst.make_sink('unrelated', 'Unrelated sink')
        t.note('the number of the one that led, %s, is now that of %s' % (number, 'an unrelated output' if cards.inst.node_id('unrelated') == number else 'nobody'))
        for volume in (0.5, 1.0):
            cards.inst.tool('pw-cli', 'set-param', str(cards.inst.node_id('card_a')), 'Props', '{ channelVolumes: [ %s, %s ], softVolumes: [ 1.0, 1.0 ] }' % (volume, volume))
            time.sleep(1.0)
        path_becomes(lambda p: p == exact, 'the volume was moved and put back')
        same, words = stretch(1.5)
        t.expect(same, 'the other device has gone: ' + words)
        player.key(b'q')
        code = player.finish(15)
        t.expect(code == 0, 'exit code %s' % code)
        t.expect(not player.said('Unrelated sink'), 'an output that has nothing to do with it is named')

    # DSD over PCM: no words through the resampler, and the music goes on as PCM.
    with StandInCards(t, inst, files) as cards:
        cards.inst.force_rate(DOP_RATE)               # one rate before and after
        two(cards)
        player = Player(cards.inst, exe, ['--target', 'card_a', '--dop', files['rand20']])
        time.sleep(4.0)
        t.expect(player.path_now() == 'output: DSD over PCM (DoP, 176.4 kHz) to My DAC', 'no DoP to begin with: ' + player.path_now())
        begin = max(0, os.path.getsize(cards.file('card_a')) // 8 * 8 - DOP_RATE)
        cards.lead('card_a', 'card_b')
        time.sleep(4.0)
        player.key(b'q')
        code = player.finish(15)
        runs = dop_runs(cards.given('card_a')[begin:], files['rand20_audio'])
        silence = next((i for i, run in enumerate(runs) if run['kind'] == 'zero' and run['seconds'] > 0.2), len(runs))
        spoilt = sum(run['seconds'] for run in runs[:silence] if run['kind'] == 'other')
        t.note('DoP: %.0f ms of words came changed; then %s' % (spoilt * 1000, [(run['kind'], round(run['seconds'], 2)) for run in runs[silence:silence + 3]]))
        t.expect(code == 0, 'exit code %s' % code)
        t.expect(spoilt < 0.1, '%.2f s of DoP words went through a resampler' % spoilt)
        t.expect(not any(run['kind'] == 'dop' for run in runs[silence:]), 'DoP words went out again while the other device led')
        t.expect(player.said('DSD over PCM had to stop: ' + led), 'not said: %s' % player.lines[-3:])
        t.expect(led in player.last_path() and 'converted to' in player.last_path(), 'the music did not go on as PCM: ' + player.last_path())


@scenario
def dop_stays_with_the_output_it_was_allowed_for(t, inst, exe, files):
    """--dop on the default output: the default becomes another device, which is never given DoP"""
    def dop_frames(pcm):
        return sum(run['end'] - run['start'] for run in dop_runs(pcm, files['rand20_audio']) if run['kind'] == 'dop')

    def two(cards):
        cards.inst.remove_sink()
        cards.add('card_a', 'My DoP DAC', 'device.id=4242 device.routes=1')
        cards.add('card_b', 'Another device', 'device.id=4243 device.routes=1')
        cards.default('card_a')

    for how in ('chosen', 'unplugged'):
        with StandInCards(t, inst, files) as cards:
            two(cards)
            player = Player(cards.inst, exe, ['--dop', files['rand20']])
            time.sleep(5.0)
            t.expect(player.says_now('DSD over PCM (DoP, 176.4 kHz) to My DoP DAC'), how + ': DoP did not go to the DAC it was allowed for')
            if how == 'chosen':
                cards.default('card_b')
            else:
                cards.inst.remove_sink('card_a')
            time.sleep(5.0)
            player.key(b'q')
            code = player.finish(20)
            first, second = cards.given('card_a'), cards.given('card_b')
            t.note('%s: %.2f s of DoP to the first, %d frames to the second; %s' % (how, dop_frames(first) / DOP_RATE, dop_frames(second), player.last_path()))
            t.expect(code == 0, '%s: exit code %s' % (how, code))
            t.expect(dop_frames(first) > 3 * DOP_RATE, how + ': the DAC was given too little DoP')
            t.expect(dop_frames(second) == 0, '%s: %d frames of DoP went to another device' % (how, dop_frames(second)))
            t.expect(player.said('DSD over PCM had to stop: it is allowed for another output, not for "Another device"'), '%s: not said: %s' % (how, player.lines[-3:]))
            t.expect(player.said('converting DSD to PCM instead'), how + ': the music did not go on as PCM')
            t.expect(any(run['kind'] == 'other' for run in dop_runs(second, files['rand20_audio'])), how + ': no music on the second device')
    # The default moves during a track of PCM, before the first DSD: what was meant is the output there was.
    with StandInCards(t, inst, files) as cards:
        two(cards)
        player = Player(cards.inst, exe, ['--dop', files['count6'], files['rand6']])
        time.sleep(3.0)
        cards.default('card_b')
        code = player.finish(30)
        second = cards.given('card_b')
        t.note('before the first DSD: ' + player.last_path())
        t.expect(code == 0, 'exit code %s' % code)
        t.expect(dop_frames(second) == 0, 'the next track went to another device as DoP')
        t.expect(player.said('converting DSD to PCM instead'), 'the next track was not converted')
    # The default is elsewhere for a moment and then the DAC again: the track that was made into PCM
    # meanwhile plays on so, and the next is DSD again.
    with StandInCards(t, inst, files) as cards:
        two(cards)
        first, then = os.path.join(inst.work, 'rand10.dff'), files['rand6']
        write_random_dff(first, 10, 77)
        player = Player(cards.inst, exe, ['--dop', first, then])
        time.sleep(3.0)
        cards.default('card_b')
        time.sleep(3.0)
        cards.default('card_a')
        code = player.finish(40)
        t.expect(code == 0, 'and back: exit code %s' % code)
        t.expect(player.said('unprocessed to My DoP DAC'), 'and back: the track did not go on as PCM on the DAC')
        t.expect(player.last_path() == 'output: DSD over PCM (DoP, 176.4 kHz) to My DoP DAC', 'and back: the next track is no DSD: ' + player.last_path())
        sent = sum(part[2] - part[1] for run in dop_runs(cards.given('card_a'), files['rand6_audio']) if run['kind'] == 'dop' for part in run['parts'] if part[0] == 'source')
        t.note('and back: %d of %d bytes of the next track as DoP; %s' % (sent, len(files['rand6_audio']), player.last_path()))
        t.expect(sent > 0.9 * len(files['rand6_audio']), 'and back: the next track did not reach the DAC as DSD')
        t.expect(dop_frames(cards.given('card_b')) == 0, 'and back: DoP went to another device')


@scenario
def dop_that_never_gets_through_is_no_silence_for_ever(t, inst, exe, files):
    """DSD over PCM, and a second output is linked and taken off again and again, never for as long as DoP is given up after: the music is not waited for without an end"""
    with StandInCards(t, inst, files) as cards:
        cards.inst.remove_sink()
        cards.add('card_a', 'My DoP DAC', 'device.id=4242 device.routes=1')
        cards.add('card_b', 'Another device', 'device.id=4243 device.routes=1')
        cards.default('card_a')
        player = Player(cards.inst, exe, ['--dop', '--target', 'card_a', files['rand20']])
        time.sleep(3.0)
        t.expect(player.says_now('DSD over PCM (DoP, 176.4 kHz) to My DoP DAC'), 'DoP did not go to the DAC: ' + player.last_path())
        since = time.time()
        while time.time() - since < 12:
            for off, wait in ((False, 0.25), (True, 0.04)):
                cards.inst.tool('pw-link', *(['-d'] if off else []), 'arietta:output_FL', 'card_b:playback_FL')
                time.sleep(wait)
        player.key(b'q')
        player.finish(20)
        t.note('said: %s' % [line for line in player.lines if not line.startswith('output:')][-3:])
        t.expect(player.said('the output stopped taking audio') or player.said('DSD over PCM had to stop'), 'nothing said in twelve seconds: %s' % player.lines[-4:])


@scenario
def dop_goes_to_no_second_output(t, inst, exe, files):
    """DSD over PCM, and a second output is linked to the stream in a patch bay, beside the DAC or in its place: it is given no DoP, whether the DAC was named or is the default"""
    def loud(pcm):
        return len(pcm) // 8 - sum(1 for k in range(0, len(pcm), 8) if pcm[k:k + 8] == bytes(8))

    for named in (False, True):
        for beside in (True, False):
            with StandInCards(t, inst, files) as cards:
                cards.inst.remove_sink()
                cards.add('card_a', 'My DoP DAC', 'device.id=4242 device.routes=1')
                cards.add('card_b', 'Another device', 'device.id=4243 device.routes=1')
                cards.default('card_a')
                how = ('named' if named else 'default') + (', beside' if beside else ', instead')
                player = Player(cards.inst, exe, ['--dop'] + (['--target', 'card_a'] if named else []) + [files['rand20']])
                time.sleep(4.0)
                t.expect(player.says_now('DSD over PCM (DoP, 176.4 kHz) to My DoP DAC'), how + ': DoP did not go to the DAC: ' + player.last_path())
                for side in ('FL', 'FR'):
                    cards.inst.tool('pw-link', 'arietta:output_' + side, 'card_b:playback_' + side)
                    if not beside:
                        cards.inst.tool('pw-link', '-d', 'arietta:output_' + side, 'card_a:playback_' + side)
                time.sleep(4.0)
                now = player.last_path()
                player.key(b'q')
                code = player.finish(20)
                given = cards.given('card_b')
                frames = loud(given)
                dop = sum(run['end'] - run['start'] for run in dop_runs(given, files['rand20_audio']) if run['kind'] == 'dop')
                t.note('%s: the second was given %d frames that are not silence (%d of DoP); %s' % (how, frames, dop, now))
                t.expect(code == 0, '%s: exit code %s' % (how, code))
                # (A link of somebody else's works from the moment the sound system says that it is there.)
                t.expect(frames < DOP_RATE // 20, '%s: %.2f s of DSD over PCM went to an output it was never allowed for' % (how, frames / DOP_RATE))
                t.expect(player.said('DSD over PCM had to stop'), '%s: not said: %s' % (how, player.lines[-3:]))


@scenario
def dop_goes_to_no_output_behind_a_filter(t, inst, exe, files):
    """DSD over PCM, and a program takes what the DAC is given and plays it on another output (a loopback, a filter: two streams of one program): nothing of the words comes out there"""
    if not shutil.which('pw-loopback'):
        t.note('skipped: no pw-loopback program')
        return
    with StandInCards(t, inst, files) as cards:
        cards.inst.remove_sink()
        cards.add('card_a', 'My DoP DAC', 'device.id=4242 device.routes=1')
        cards.add('card_b', 'Another device', 'device.id=4243 device.routes=1')
        cards.default('card_a')
        player = Player(cards.inst, exe, ['--dop', files['rand20']])
        time.sleep(4.0)
        t.expect(player.says_now('DSD over PCM (DoP, 176.4 kHz) to My DoP DAC'), 'DoP did not go to the DAC: ' + player.path_now())
        loop = subprocess.Popen(['pw-loopback', '--name', 'afilter', '--channels', '2', '--capture', 'card_a', '--playback', 'card_b', '--capture-props', '{ stream.capture.sink = true }'],
                                env=cards.inst.env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            time.sleep(4.0)
            now = player.path_now()
            player.key(b'q')
            code = player.finish(20)
        finally:
            loop.terminate()
            loop.wait(5)
        given = cards.given('card_b')
        dop = sum(run['end'] - run['start'] for run in dop_runs(given, files['rand20_audio']) if run['kind'] == 'dop')
        t.note('the other output was given %d frames of DoP; %s' % (dop, now))
        t.expect(code == 0, 'exit code %s' % code)
        t.expect(dop < DOP_RATE // 20, '%.2f s of DSD over PCM went to an output it was never allowed for' % (dop / DOP_RATE))
        t.expect(player.said('DSD over PCM had to stop') and player.said('"Another device" is given what'), 'not said: %s' % player.lines[-3:])


@scenario
def every_channel_by_a_link_of_its_own(t, inst, exe, files):
    """the links between Arietta and the output are changed in a patch bay: a channel taken off, or both led to one side, is neither bit-perfect nor DSD over PCM any more, and put right it is again"""
    def link(cards, out, to, on=True):
        cards.inst.tool('pw-link', *([] if on else ['-d']), 'arietta:output_' + out, 'card_a:playback_' + to)
        time.sleep(1.5)

    for dsd in (False, True):
        with StandInCards(t, inst, files) as cards:
            cards.inst.remove_sink()
            cards.add('card_a', 'My DoP DAC', 'device.id=4242 device.routes=1')
            cards.default('card_a')
            player = Player(cards.inst, exe, ['--dop', files['rand20']] if dsd else [files['count30']])
            time.sleep(4.0)
            good = 'DSD over PCM (DoP, 176.4 kHz) to My DoP DAC' if dsd else 'bit-perfect to My DoP DAC'
            t.expect((good in player.path_now()), 'before: ' + player.path_now())
            link(cards, 'FR', 'FR', on=False)
            off = player.path_now()
            link(cards, 'FR', 'FL')
            both = player.path_now()
            t.note('%s: one taken off: %s; both to one side: %s' % ('DoP' if dsd else 'PCM', off, both))
            if not dsd:
                t.expect('bit-perfect to' not in off and 'the links of all 2 channels' in off, 'one channel taken off: ' + off)
                t.expect('bit-perfect to' not in both and 'its channels are not linked one to one' in both, 'both to one side: ' + both)
                link(cards, 'FR', 'FL', on=False)
                link(cards, 'FR', 'FR')
                t.expect((good in player.path_now()), 'put right: ' + player.path_now())
            player.key(b'q')
            player.finish(20)
            # (Given up, the stream is opened again, and the session manager links that as it should be.)
            if dsd:
                t.expect(player.said('DSD over PCM had to stop'), 'DoP went on with its channels led to one side: %s' % player.lines[-6:])


@scenario
def dop_is_looked_at_again_as_it_begins(t, inst, exe, files):
    """a second output is linked to the stream in the moment between the look at the path and the first word of DoP"""
    tests = os.path.join(os.path.dirname(exe), 'arietta-tests')
    if not os.path.isfile(tests):
        t.note('arietta-tests is not built: nothing to test')
        return
    inst.make_sink('arietta-test-other', 'a second one')
    try:
        result = subprocess.run([tests, '--gtest_filter=PwOutput.DopIsLookedAtAgainAsItBegins'],
                                env=dict(inst.env, ARIETTA_PRIVATE_PW_TEST='1'), timeout=30,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    finally:
        inst.remove_sink('arietta-test-other')
    t.expect(result.returncode == 0, result.stdout[-1500:])


@scenario
def the_app_keeps_dop_to_the_device_it_was_switched_on_for(t, inst, exe, files):
    """the app on the default output: DoP goes to the device it was allowed for, also after a start, and to no other default"""
    app = os.path.join(os.path.dirname(os.path.abspath(exe)), 'arietta')
    if not os.path.exists(app):
        t.note('the app is not built (no Qt): nothing to test')
        return
    with StandInCards(t, inst, files) as cards:
        cards.inst.remove_sink()
        cards.add('card_a', 'My DoP DAC', 'device.id=4242 device.routes=1')
        cards.add('card_b', 'Another device', 'device.id=4243 device.routes=1')
        state = os.path.join(cards.work, 'state.json')

        def play(card, *args, default=None):
            """What `card` is given while it is the default output (or `default` is): seconds of DoP and of other audio."""
            cards.default(default or card)
            cards.forget(card)
            done = subprocess.run([app, '--library', os.path.join(cards.work, 'library.db'), '--state', state, '--no-mpris', '--quit-after', '5'] +
                                  list(args) + [files['rand20']], env=app_env(cards.inst), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
            t.expect(done.returncode == 0, 'the app ended with %s: %s' % (done.returncode, done.stdout.decode('utf-8', 'replace')[-300:]))
            runs = dop_runs(cards.given(card), files['rand20_audio'])
            heard = [sum(run['end'] - run['start'] for run in runs if run['kind'] == kind) / DOP_RATE for kind in ('dop', 'other')]
            with open(state) as f:
                kept = json.load(f)['output']
            t.note('%s %s: %.2f s of DoP, %.2f s of PCM; kept: %s for %r' % (card, ' '.join(args), heard[0], heard[1], kept.get('dop'), kept.get('dopName')))
            return heard, kept

        heard, kept = play('card_a', '--dop')
        t.expect(heard[0] > 2, 'switched on: no DoP to the default output of that moment')
        # (Named on the command line it is for that run.)
        t.expect(not kept.get('dop'), 'an option of the command line was kept')
        with open(state) as f:
            whole = json.load(f)
        # As the settings keep it.
        whole['output'] = {'kind': 'default', 'id': '', 'name': '', 'dop': True, 'dopFor': 'card_a', 'dopName': 'My DoP DAC'}
        with open(state, 'w') as f:
            json.dump(whole, f)
        heard, kept = play('card_b')
        t.expect(heard[0] == 0, '%.2f s of DoP went to another device' % heard[0])
        t.expect(heard[1] > 2, 'the music did not go to the other device as PCM')
        t.expect(kept.get('dop') and kept.get('dopFor') == 'card_a', 'the word about the DAC was not kept')
        heard, kept = play('card_a')
        t.expect(heard[0] > 2, 'back on its DAC there is no DoP')

    # The listener has moved Arietta to the DAC in the desktop's mixer: the music goes there, whatever
    # the system's default output is, and the DAC is the device meant.
    with StandInCards(t, inst, files) as cards:
        cards.inst.remove_sink()
        cards.add('card_a', 'My DoP DAC', 'device.id=4242 device.routes=1')
        cards.add('card_b', 'Loudspeakers', 'device.id=4243 device.routes=1')
        state = os.path.join(cards.work, 'state.json')
        cards.default('card_b')
        cards.move_arietta(exe, files['rand20'], 'card_a')
        cards.forget('card_b')
        heard, kept = play('card_a', '--dop', default='card_b')
        t.expect(heard[0] > 2, 'moved to the DAC: no DoP there')
        # "On" in the settings, while the music plays there.
        tests = os.path.join(os.path.dirname(os.path.abspath(exe)), 'arietta-app-tests')
        if os.path.exists(tests):
            cards.forget('card_a')
            done = subprocess.run([tests, '--gtest_filter=App.DsdOverPcmIsForTheDeviceTheMusicPlaysOn'], env=dict(app_env(cards.inst), ARIETTA_PRIVATE_PW_DSD=files['rand20']),
                                  stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
            t.expect(done.returncode == 0 and b'1 test' in done.stdout and b'SKIPPED' not in done.stdout, 'switched on while it plays: ' + done.stdout.decode('utf-8', 'replace')[-900:])
            seconds = sum(run['seconds'] for run in dop_runs(cards.given('card_a'), files['rand20_audio']) if run['kind'] == 'dop')
            t.note('switched on while it plays: %.2f s of DoP to the DAC' % seconds)
            t.expect(seconds > 1.5, 'switched on while it plays: %.2f s of DoP to the DAC' % seconds)
        t.expect(not any(run['kind'] == 'dop' for run in dop_runs(cards.given('card_b'), files['rand20_audio'])), 'DoP went to the loudspeakers')
        cards.inst.remove_sink('card_a')
        heard, kept = play('card_b')
        t.expect(heard[0] == 0, 'the DAC unplugged: %.2f s of DoP went to the loudspeakers' % heard[0])
        t.expect(heard[1] > 2, 'the DAC unplugged: the music did not go to the loudspeakers as PCM')


@scenario
def an_endpoint_keeps_dop_to_the_device_it_plays_to(t, inst, exe, files):
    """arietta-endpoint --dop with no output named: DoP is for the device the music is led to first, not for what the system calls its default, and for no other later"""
    endpoint_exe = os.path.join(os.path.dirname(os.path.abspath(exe)), 'arietta-endpoint')
    if not os.path.exists(endpoint_exe):
        t.note('no arietta-endpoint beside the player: nothing to try')
        return
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
    with StandInCards(t, inst, files) as cards:
        cards.inst.remove_sink()
        cards.add('card_a', 'My DoP DAC', 'device.id=4242 device.routes=1')
        cards.add('card_b', 'Loudspeakers', 'device.id=4243 device.routes=1')
        cards.default('card_b')
        cards.move_arietta(exe, files['rand20'], 'card_a')
        log_path = os.path.join(cards.work, 'endpoint.log')

        def said():
            with open(log_path, 'rb') as f:
                return f.read().decode('utf-8', 'replace')

        def play(card, *args):
            """Seconds of DoP and of other audio the card is given."""
            cards.forget(card)
            player = Player(cards.inst, exe, ['--endpoint', '127.0.0.1:%d' % port] + list(args) + [files['rand6']])
            code = player.finish(40)
            t.expect(code == 0, '%s: exit code %s: %s' % (card, code, player.lines[-2:]))
            runs = dop_runs(cards.given(card), files['rand6_audio'])
            heard = [sum(run['seconds'] for run in runs if run['kind'] == kind) for kind in ('dop', 'other')]
            t.note('%s: %.2f s of DoP, %.2f s of PCM; %s' % (card, heard[0], heard[1], player.last_path()))
            return heard

        with open(log_path, 'wb') as log:
            endpoint = subprocess.Popen([endpoint_exe, '--dop', '--name', 'Test endpoint', '--port', str(port), '--keys', os.path.join(cards.work, 'endpoint-keys')],
                                        env=cards.inst.env, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
        try:
            wait_for(lambda: 'type these figures in Arietta: ' in said(), 10, 'the endpoint did not say its figures')
            heard = play('card_a', '--pair', said().split('type these figures in Arietta: ')[1].split()[0])
            t.expect(heard[0] > 4, 'no DoP to the device the music is led to')
            cards.inst.remove_sink('card_a')
            heard = play('card_b')
            t.expect(heard[0] == 0, '%.2f s of DoP went to another device' % heard[0])
            t.expect(heard[1] > 4, 'the music did not go to the other device as PCM')
        finally:
            endpoint.send_signal(signal.SIGINT)
            try:
                endpoint.wait(10)
            except subprocess.TimeoutExpired:
                endpoint.kill()
                endpoint.wait()


@scenario
def volume_is_exact_and_said(t, inst, exe, files):
    """--volume -20: the tones arrive exactly 20 dB lower with nothing added but the dither, and the path line says so"""
    rec = Recorder(inst, 44100)
    player = Player(inst, exe, ['--target', SINK, '--volume', '-20', files['tones']])
    code = player.finish(20)
    purity = tone_purity(rec.stop(), 44100)
    t.expect(code == 0, 'exit code %s' % code)
    t.note(player.last_path())
    t.expect('volume -20.0 dB by Arietta, with dither to 24 bits' in player.last_path(), 'the path line does not tell: ' + player.last_path())
    if t.expect(purity is not None, 'no tones in the recording'):
        levels, rest = purity
        expected = 20 * math.log10(0.25) - 20
        t.note('tones at %.3f and %.3f dB (expected %.3f), everything else at %.1f dB' % (levels[0], levels[1], expected, rest))
        t.expect(all(abs(level - expected) < 0.005 for level in levels), 'tone levels %.4f and %.4f dB, expected %.4f' % (levels[0], levels[1], expected))
        t.expect(rest < -125, 'what the volume stage added is at %.1f dB' % rest)


@scenario
def volume_is_heard_at_once(t, inst, exe, files):
    """the volume key while playing: bit-exact before, 10 dB lower right away, not after the two seconds of audio that wait in the queue"""
    rec = Recorder(inst, 48000)
    started = time.monotonic()
    player = Player(inst, exe, ['--target', SINK, files['count30']])
    time.sleep(2.5)
    player.key(b'----------')
    pressed = time.monotonic() - started
    time.sleep(1.5)
    player.key(b'q')
    code = player.finish(10)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    left = values[0::2]
    first = next((i for i, v in enumerate(left) if v), None)
    if not t.expect(first is not None and left[first] == 1 << 8, 'the recording does not start with the first sample'):
        return
    exact = 0                                 # how many samples came through untouched
    while first + exact < len(left) and left[first + exact] == (exact + 1) << 8:
        exact += 1
    untouched = exact / 48000
    t.note('keys pressed %.2f s after the player was started; the audio was untouched for its first %.2f s' % (pressed, untouched))
    t.expect(pressed - 1.6 < untouched < pressed + 0.3,
             'the volume changed at %.2f s of the audio, the keys came %.2f s after the start' % (untouched, pressed))
    later = exact + 24000                     # half a second on: the glide is long over
    if t.expect(first + later < len(left), 'the recording ends too early'):
        ratio = left[first + later] / float((later + 1) << 8)
        t.note('half a second later the samples are at %.4f of their value (10 dB down is 0.3162)' % ratio)
        t.expect(abs(ratio - 10 ** (-10 / 20)) < 0.001, 'the level after the change is %.4f of full' % ratio)
    t.expect('volume -10.0 dB by Arietta' in player.last_path(), 'the path line does not tell: ' + player.last_path())


@scenario
def no_clicks_when_the_listener_cuts_the_sound(t, inst, exe, files):
    """pause, resume, seek, skip and quit in the middle of a loud low tone: the wave never jumps"""
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--target', SINK, files['low'], files['low']])
    time.sleep(2.0)
    player.key(b' ')
    time.sleep(1.2)
    player.key(b' ')
    time.sleep(1.5)
    player.key(RIGHT)                         # ten seconds on
    time.sleep(1.5)
    player.key(b'n')                          # to the next track
    time.sleep(1.5)
    player.key(b'q')
    code = player.finish(10)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    left = values[0::2]
    natural = 0.5 * 2 * math.pi * 220 / 48000 * 2147483648.0     # the steepest the tone itself gets, per sample
    worst, at = 0, 0
    for i in range(1, len(left)):
        d = abs(left[i] - left[i - 1])
        if d > worst:
            worst, at = d, i
    silences = len(re.findall(b'\x01\x00{4800,}', bytes(1 if v else 0 for v in left)))
    t.note('largest step from one sample to the next: %.2f times the steepest part of the tone' % (worst / natural))
    t.expect(worst < 1.3 * natural, 'the wave jumps by %.1f times its steepest slope, %.2f s into the recording' % (worst / natural, at / 48000))
    t.expect(silences >= 2, 'the pause and the end are not in the recording (%d silences)' % silences)


@scenario
def dsd_is_converted_for_a_sink_without_dsd(t, inst, exe, files):
    """DSD to an output that takes no DSD: said so, then converted to PCM"""
    player = Player(inst, exe, ['--target', SINK, files['rand6']])
    time.sleep(3.0)
    player.key(b'q')
    code = player.finish(10)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('converting DSD to PCM instead'), 'no notice about the conversion')
    t.expect(player.said(SINK_TEXT + ' does not take DSD64 as DSD'), 'the notice does not say what stands in the way')
    t.expect('converted to 176.4 kHz PCM by Arietta' in player.last_path(), 'the path line does not name the conversion: ' + player.last_path())


@scenario
def dop_is_refused_on_a_virtual_sink(t, inst, exe, files):
    """DoP is not sent to something that is not a sound device"""
    rec = Recorder(inst, DOP_RATE)
    player = Player(inst, exe, ['--target', SINK, '--dsd', 'dop', files['rand6']])
    code = player.finish(15)
    runs = dop_runs(rec.stop(), files['rand6_audio'])
    t.expect(code == 1, 'exit code %s, expected 1' % code)
    t.expect(player.said('DSD over PCM is not possible') and player.said('is not a sound device'), 'the reason is not given: %s' % player.lines[-1:])
    t.expect(all(run['kind'] == 'zero' for run in runs), 'something other than silence reached the sink')


@scenario
def dop_is_bit_exact(t, inst, exe, files):
    """DoP: every DSD byte arrives, markers alternate, DSD silence before and after"""
    source = files['rand6_audio']
    rec = Recorder(inst, DOP_RATE)
    player = Player(inst, exe, ['--target', SINK, '--dsd', 'dop', files['rand6']], trust_virtual=True)
    code = player.finish(20)
    runs = dop_runs(rec.stop(), source)
    t.notes += describe_runs(runs)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('DSD over PCM (DoP, 176.4 kHz) to ' + SINK_TEXT), 'the path line does not name DoP')
    dop = [run for run in runs if run['kind'] == 'dop']
    t.expect(all(run['kind'] != 'other' for run in runs), 'the sink received something that is neither silence nor DoP')
    if not t.expect(len(dop) == 1, '%d runs of DoP words, expected 1' % len(dop)):
        return
    run = dop[0]
    t.expect(run['marker_faults'] == 0, '%d marker faults' % run['marker_faults'])
    parts = run['parts']
    if t.expect([p[0] for p in parts] == ['idle', 'source', 'idle'], 'the DoP run is not silence, the file, silence: %s' % [p[0] for p in parts]):
        t.expect(0.24 < parts[0][1] < 0.30, 'the lead-in of DSD silence is %.3f s' % parts[0][1])
        t.expect(parts[1][1] == 0 and parts[1][2] == len(source), 'file bytes %d..%d of %d arrived' % (parts[1][1], parts[1][2], len(source)))


@scenario
def dop_pause_and_seek(t, inst, exe, files):
    """DoP across a pause and a seek: nothing lost, the DAC keeps getting DSD silence, markers never break"""
    source = files['rand20_audio']
    rec = Recorder(inst, DOP_RATE)
    player = Player(inst, exe, ['--target', SINK, '--dsd', 'dop', files['rand20']], trust_virtual=True)
    time.sleep(2.5)
    player.key(b' ')
    time.sleep(7.0)                         # longer than the session manager waits before closing an idle device
    player.key(b' ')
    time.sleep(2.0)
    player.key(RIGHT)
    time.sleep(2.0)
    player.key(b'q')
    code = player.finish(10)
    runs = dop_runs(rec.stop(), source)
    t.notes += describe_runs(runs)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(not player.said('had to stop'), 'DoP was given up: %s' % [line for line in player.lines if 'had to stop' in line])
    t.expect(sum(1 for line in player.lines if line.startswith('▶')) == 1, 'the track was announced more than once')
    t.expect(all(run['kind'] != 'other' for run in runs), 'the sink received something that is neither silence nor DoP')
    dop = [run for run in runs if run['kind'] == 'dop']
    t.expect(all(run['marker_faults'] == 0 for run in dop), 'marker faults: %s' % [run['marker_faults'] for run in dop])
    pieces = [p for run in dop for p in run['parts'] if p[0] == 'source']
    t.expect(not any(p[0] == 'unknown' for run in dop for p in run['parts']), 'DoP words carried bytes that are not in the file')
    # One unbroken run of DoP words: the pause is DSD silence with markers, so the DAC stays in DSD mode.
    if t.expect(len(dop) == 1 and len(pieces) == 3, '%d DoP runs with %d pieces of the file, expected 1 and 3' % (len(dop), len(pieces))):
        t.expect(pieces[0][1] == 0, 'the first piece starts at byte %d' % pieces[0][1])
        t.expect(pieces[1][1] == pieces[0][2], 'at the pause: byte %d follows byte %d' % (pieces[1][1], pieces[0][2]))
        jump = (pieces[2][1] - pieces[1][2]) / DSD_BYTES_PER_SECOND
        t.expect(9.9 < jump < 10.1, 'the seek jumped %.3f s' % jump)
        parts = dop[0]['parts']
        pause = parts[2] if len(parts) > 2 else ('none', 0)
        t.expect(pause[0] == 'idle' and 6.8 < pause[1] < 7.5, 'the pause is not about 7 s of DSD silence: %s' % (pause,))


@scenario
def dop_path_touched_during_a_pause(t, inst, exe, files):
    """another program plays while DoP is paused: no DoP words meanwhile, and DoP resumes afterwards"""
    source = files['rand6_audio']
    rec = Recorder(inst, DOP_RATE)
    player = Player(inst, exe, ['--target', SINK, '--dsd', 'dop', files['rand6']], trust_virtual=True)
    time.sleep(2.5)
    player.key(b' ')
    time.sleep(1.0)
    other = subprocess.Popen(['pw-cat', '--playback', '--target', SINK, files['count6']], env=inst.env,
                             stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(2.0)
    other.terminate()
    other.wait()
    time.sleep(1.5)
    player.key(b' ')
    code = player.finish(20)
    runs = dop_runs(rec.stop(), source)
    t.notes += describe_runs(runs)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(not player.said('had to stop'), 'DoP was given up: %s' % [line for line in player.lines if 'had to stop' in line])
    dop = [run for run in runs if run['kind'] == 'dop']
    t.expect(all(run['marker_faults'] == 0 for run in dop), 'marker faults: %s' % [run['marker_faults'] for run in dop])
    pieces = [p for run in dop for p in run['parts'] if p[0] == 'source']
    if t.expect(len(pieces) == 2, '%d pieces of the file, expected 2' % len(pieces)):
        t.expect(pieces[0][1] == 0 and pieces[1][1] == pieces[0][2] and pieces[1][2] == len(source),
                 'the file did not arrive whole and in order: %s' % (pieces,))
    t.expect(any(run['kind'] == 'other' and run['seconds'] > 1.0 for run in runs), 'the other program is not in the recording')


@scenario
def volume_switches_dsd_to_pcm_and_back(t, inst, exe, files):
    """the volume key while DSD plays (here as DoP): PCM while it is down, DSD again at full volume, and how long each switch is silent"""
    source = files['rand20_audio']
    rec = Recorder(inst, DOP_RATE)
    player = Player(inst, exe, ['--target', SINK, '--dop', files['rand20']], trust_virtual=True)
    time.sleep(4.0)
    player.key(b'-')
    time.sleep(3.0)
    player.key(b'+')
    time.sleep(3.0)
    player.key(b'q')
    code = player.finish(10)
    runs = dop_runs(rec.stop(), source)
    t.notes += describe_runs(runs)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('converting DSD to PCM meanwhile'), 'no notice about the conversion')
    kinds = [run['kind'] for run in runs]
    if not t.expect(kinds == ['zero', 'dop', 'zero', 'other', 'zero', 'dop', 'zero'], 'the recording is %s' % kinds):
        return
    first, back = runs[1], runs[5]
    t.expect(first['marker_faults'] == 0 and back['marker_faults'] == 0, 'marker faults')
    pieces = [p for p in first['parts'] if p[0] == 'source'] + [p for p in back['parts'] if p[0] == 'source']
    if t.expect(len(pieces) == 2, 'the DoP runs do not each carry one piece of the file'):
        # Nothing is skipped or repeated across the two switches: the second DSD piece starts where
        # the first ended plus what was played as PCM (to within the lengths of the switches).
        pcm_seconds = runs[3]['seconds']
        jump = (pieces[1][1] - pieces[0][2]) / DSD_BYTES_PER_SECOND
        t.note('DSD until %.3f s, PCM for %.3f s, DSD again from %.3f s of the file' %
               (pieces[0][2] / DSD_BYTES_PER_SECOND, pcm_seconds, pieces[1][1] / DSD_BYTES_PER_SECOND))
        t.expect(abs(jump - pcm_seconds) < 0.1, 'between the DSD pieces %.3f s of the file went by, %.3f s were played as PCM' % (jump, pcm_seconds))
    down = runs[2]['seconds']
    idle = sum(p[1] for p in back['parts'] if p[0] == 'idle')
    up = runs[4]['seconds'] + idle
    t.note('silent for %.3f s on the way to PCM and %.3f s on the way back to DSD (of which %.3f s is the lead-in a DAC needs)' % (down, up, idle))
    t.expect(down < 0.45, 'the switch to PCM is silent for %.3f s' % down)
    t.expect(up < 0.75, 'the switch back to DSD is silent for %.3f s' % up)


@scenario
def dop_stops_when_the_volume_is_touched(t, inst, exe, files):
    """a volume change during DoP: the DoP words stop, the track carries on converted to PCM"""
    source = files['rand6_audio']
    rec = Recorder(inst, DOP_RATE)
    player = Player(inst, exe, ['--target', SINK, '--dop', files['rand6']], trust_virtual=True)
    time.sleep(3.0)
    inst.set_volume('arietta', 0.5)
    code = player.finish(20)
    runs = dop_runs(rec.stop(), source)
    StreamVolume(inst, exe, files, 1.0).leave()    # for the scenarios to come
    t.notes += describe_runs(runs)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('DSD over PCM had to stop: stream volume -18.1 dB'), 'no notice that DoP stopped')
    t.expect(player.said('converting DSD to PCM instead'), 'no notice about the conversion')
    kinds = [run['kind'] for run in runs]
    if not t.expect(kinds == ['zero', 'dop', 'zero', 'other', 'zero'] or kinds == ['zero', 'dop', 'other', 'zero', 'other', 'zero'],
                    'the recording is %s' % kinds):
        return
    dop = runs[1]
    pieces = [p for p in dop['parts'] if p[0] == 'source']
    t.expect(dop['marker_faults'] == 0, '%d marker faults' % dop['marker_faults'])
    if t.expect(len(pieces) == 1 and pieces[0][1] == 0, 'the DoP run does not carry the start of the file in one piece'):
        played = pieces[0][2] / DSD_BYTES_PER_SECOND
        rest = runs[-2]['seconds']
        t.note('DoP carried %.3f s, the conversion %.3f s' % (played, rest))
        t.expect(abs(played + rest - 6.0) < 0.1, 'DoP carried %.3f s and the conversion %.3f s of a 6 s track' % (played, rest))
    if len(kinds) == 6:
        # DoP words that left before the change was known and were scaled on the way.
        t.expect(runs[2]['seconds'] < 0.05, '%.3f s of damaged DoP words reached the sink' % runs[2]['seconds'])
        t.note('%.1f ms of damaged DoP words reached the sink' % (runs[2]['seconds'] * 1000))
    gap = sum(run['seconds'] for run in runs[2:-2])
    t.expect(gap < 2.0, 'the switch to PCM took %.2f s' % gap)


@scenario
def a_volume_a_hair_below_full_is_a_volume(t, inst, exe, files):
    """0.003 % off the samples is off: such a stream is not called bit-perfect and carries no DSD over PCM"""
    with StreamVolume(inst, exe, files, 0.99999):
        player = Player(inst, exe, ['--target', SINK, files['count6']])
        code = player.finish(15)
        t.expect(code == 0, 'exit code %s' % code)
        t.note(player.last_path())
        t.expect('not bit-perfect' in player.last_path() and 'stream volume just below full' in player.last_path(), 'said: ' + player.last_path())
        rec = Recorder(inst, DOP_RATE)
        player = Player(inst, exe, ['--target', SINK, '--dsd', 'dop', files['rand6']], trust_virtual=True)
        code = player.finish(15)
        runs = dop_runs(rec.stop(), files['rand6_audio'])
    t.expect(code == 1, 'exit code %s, expected 1' % code)
    t.expect(player.said('DSD over PCM is not possible: stream volume just below full'), 'the reason is not given: %s' % player.lines[-1:])
    t.expect(all(run['kind'] == 'zero' for run in runs), 'something other than silence reached the sink')


@scenario
def dop_is_refused_while_a_volume_is_set(t, inst, exe, files):
    """the session manager restores the volume the stream before had: DoP is refused from the start"""
    with StreamVolume(inst, exe, files, 0.5):
        rec = Recorder(inst, DOP_RATE)
        player = Player(inst, exe, ['--target', SINK, '--dsd', 'dop', files['rand6']], trust_virtual=True)
        code = player.finish(15)
        runs = dop_runs(rec.stop(), files['rand6_audio'])
    t.expect(code == 1, 'exit code %s, expected 1' % code)
    t.expect(player.said('DSD over PCM is not possible: stream volume -18.1 dB'), 'the reason is not given: %s' % player.lines[-1:])
    t.expect(all(run['kind'] == 'zero' for run in runs), 'something other than silence reached the sink')


@scenario
def signal_path_follows_the_graph(t, inst, exe, files):
    """the path line tells of stream volume, mute and another program on the same output"""
    StreamVolume(inst, exe, files, 0.5).leave()
    player = Player(inst, exe, ['--target', SINK, files['count30']])
    time.sleep(1.5)
    # The player prints a changed path line once it has stood for 0.7 s: every state is left longer.
    inst.set_volume('arietta', 1.0)          # (what the streams to come begin with, too)
    time.sleep(1.5)
    inst.set_mute('arietta', True)
    time.sleep(1.5)
    inst.set_mute('arietta', False)
    time.sleep(1.5)
    other = subprocess.Popen(['pw-cat', '--playback', '--target', SINK, files['count6']], env=inst.env,
                             stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(2.0)
    other.terminate()
    other.wait()
    time.sleep(1.5)
    player.key(b'q')
    code = player.finish(10)
    t.notes += [line for line in player.lines if line.startswith('output:')]
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('stream volume -18.1 dB'), 'the restored stream volume is not in the path line')
    t.expect(player.said('the stream is muted'), 'mute is not in the path line')
    t.expect(player.said('shared with pw-cat'), 'the other program is not in the path line')
    last = player.last_path()
    t.expect('volume' not in last and 'muted' not in last and 'shared' not in last, 'the last path line is not clean again: ' + last)


@scenario
def resampling_is_done_by_arietta(t, inst, exe, files):
    """a sound system fixed at 48 kHz: Arietta resamples 44.1 kHz itself; tone levels exact, nothing added"""
    inst.force_rate(48000)
    try:
        results = {}
        for mode in ('auto', 'off'):
            rec = Recorder(inst, 48000)
            player = Player(inst, exe, ['--target', SINK, '--resample', mode, files['tones']])
            code = player.finish(20)
            results[mode] = (code, player, tone_purity(rec.stop(), 48000))
    finally:
        inst.force_rate(0)
    code, player, purity = results['auto']
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('Arietta resamples to 48.0 kHz') or player.said('Arietta does it instead'), 'no notice that Arietta resamples')
    t.expect('44.1 kHz resampled to 48.0 kHz by Arietta' in player.last_path(), 'the path line does not name the resampling: ' + player.last_path())
    t.expect('resampled by the sound system' not in player.last_path(), 'the sound system still resamples: ' + player.last_path())
    if t.expect(purity is not None, 'no tones in the recording'):
        levels, rest = purity
        t.note('resampled by Arietta: tones at %.3f and %.3f dB, everything else at %.1f dB' % (levels[0], levels[1], rest))
        expected = 20 * math.log10(0.25)
        t.expect(all(abs(level - expected) < 0.002 for level in levels), 'tone levels %.4f and %.4f dB, expected %.4f' % (levels[0], levels[1], expected))
        t.expect(rest < -125, 'what the conversion added is at %.1f dB' % rest)
    code, player, purity = results['off']
    t.expect(code == 0, 'exit code %s with --resample off' % code)
    t.expect('resampled by the sound system, 44.1 kHz to 48.0 kHz' in player.last_path(), 'with --resample off the path line is: ' + player.last_path())
    if purity is not None:
        levels, rest = purity
        t.note('resampled by the sound system: tones at %.3f and %.3f dB, everything else at %.1f dB' % (levels[0], levels[1], rest))


@scenario
def upsampling_goes_to_the_highest_rate_through_the_filter_chosen(t, inst, exe, files):
    """--upsample: 44.1 kHz leaves at 352.8 kHz, the highest rate the sink has that is a power of two times it; the tones keep their levels, and nothing is added by the sharp filters, the one halfway or the apodizing one (flat to 19 kHz); --upsample-to 2x and 96k,any go where they say"""
    expected = 20 * math.log10(0.25)
    for name in ('sharp', 'sharp-minimum', 'gentle', 'sharp-intermediate', 'apodizing'):
        rec = Recorder(inst, 352800, realtime=True)      # (at this rate it loses blocks otherwise, now and then)
        player = Player(inst, exe, ['--target', SINK, '--upsample'] + ([] if name == 'sharp' else ['--filter', name]) + [files['tones']])
        code = player.finish(30)
        purity = tone_purity(rec.stop(), 352800)
        path = player.last_path()
        t.expect(code == 0, '%s: exit code %s' % (name, code))
        t.expect('44.1 kHz resampled to 352.8 kHz by Arietta' in path, '%s: the path line does not name the upsampling: %s' % (name, path))
        t.expect(('no ringing before a sound' in path) == (name in ('sharp-minimum', 'apodizing')), '%s: the path line on the ringing: %s' % (name, path))
        t.expect(('little ringing before a sound' in path) == (name == 'sharp-intermediate'), '%s: the path line on the ringing: %s' % (name, path))
        t.expect('resampled by the sound system' not in path, '%s: the sound system resamples: %s' % (name, path))
        t.expect(not player.said('cannot run at'), '%s: a notice about a device that cannot run at the rate, though this was asked for' % name)
        if not t.expect(purity is not None, '%s: no tones in the recording' % name):
            continue
        levels, rest = purity
        t.note('%-14s tones at %.3f and %.3f dB, everything else at %.1f dB' % (name + ':', levels[0], levels[1], rest))
        t.expect(abs(levels[0] - expected) < 0.002, '%s: the tone at 1 kHz is at %.4f dB, expected %.4f' % (name, levels[0], expected))
        if name == 'gentle':
            # It lets go from 16 kHz on: the tone at 19 kHz is a little lower (-0.03 dB since the filters are
            # designed for 220 dB, -0.33 at 20 kHz), and its copy above 22 kHz is not all gone.
            t.expect(-0.6 < levels[1] - expected < -0.01, 'gentle: the tone at 19 kHz changed by %.3f dB' % (levels[1] - expected))
        else:
            t.expect(abs(levels[1] - expected) < 0.002, '%s: the tone at 19 kHz is at %.4f dB, expected %.4f' % (name, levels[1], expected))
            t.expect(rest < -125, '%s: what the conversion added is at %.1f dB' % (name, rest))
    # The rate chosen: at most twice the file's, and at most 96 kHz of either family.
    for rule, rate in (('2x', 88200), ('96k,any', 96000)):
        rec = Recorder(inst, rate)
        player = Player(inst, exe, ['--target', SINK, '--upsample-to', rule, files['tones']])
        code = player.finish(30)
        purity = tone_purity(rec.stop(), rate)
        path = player.last_path()
        t.expect(code == 0, '%s: exit code %s' % (rule, code))
        t.expect('44.1 kHz resampled to %.1f kHz by Arietta' % (rate / 1000.0) in path, '%s: the path line does not name the upsampling: %s' % (rule, path))
        if t.expect(purity is not None, '%s: no tones in the recording' % rule):
            levels, rest = purity
            t.note('%-14s tones at %.3f and %.3f dB, everything else at %.1f dB' % (rule + ':', levels[0], levels[1], rest))
            t.expect(abs(levels[0] - expected) < 0.002 and abs(levels[1] - expected) < 0.002, '%s: the tones are at %.4f and %.4f dB, expected %.4f' % (rule, levels[0], levels[1], expected))
    player = Player(inst, exe, ['--target', SINK, '--upsample-to', '3x', files['tones']])
    code = player.finish(10)
    t.expect(code == 2 and player.said('--upsample-to takes'), 'exit code %s for a rule that is none' % code)
    player = Player(inst, exe, ['--target', SINK, '--filter', 'soft', files['tones']])
    code = player.finish(10)
    t.expect(code == 2 and player.said('--filter takes'), 'exit code %s for a filter that is none' % code)


def hiss_db(pcm, rate, hz, blocks=120, n=1024):
    """The power in dB of what lies around `hz` in the left channel (a Hann-windowed bin, averaged over
    blocks from the middle of the recording), relative to anything: for comparing two recordings."""
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    left = values[0::2]
    start = max(0, len(left) // 2 - blocks * n // 2)
    k = round(hz * n / rate)
    cos = [math.cos(2 * math.pi * k * i / n) * (0.5 - 0.5 * math.cos(2 * math.pi * i / n)) for i in range(n)]
    sin = [math.sin(2 * math.pi * k * i / n) * (0.5 - 0.5 * math.cos(2 * math.pi * i / n)) for i in range(n)]
    power = 0.0
    for b in range(blocks):
        block = left[start + b * n:start + (b + 1) * n]
        if len(block) < n:
            break
        re_ = sum(v * c for v, c in zip(block, cos)) / 65536.0
        im = sum(v * c for v, c in zip(block, sin)) / 65536.0
        power += re_ * re_ + im * im
    return 10 * math.log10(max(power, 1e-30))


@scenario
def dither_keeps_what_lies_below_the_last_bit(t, inst, exe, files):
    """--bits 16: only 16-bit samples go out, and a tone a third of a step high is still there; the hiss noise-shaped unless asked otherwise"""
    tilt = {}
    for shaping in ('on', 'off'):
        rec = Recorder(inst, 44100)
        player = Player(inst, exe, ['--target', SINK, '--bits', '16', '--noise-shaping', shaping, files['quiet']])
        code = player.finish(20)
        pcm = rec.stop()
        level, sixteen = tone_level(pcm, 44100, 1000.0)
        t.expect(code == 0, 'exit code %s' % code)
        words = '24-bit audio reduced to 16 bits with %sdither by Arietta' % ('noise-shaped ' if shaping == 'on' else '')
        t.expect(words in player.last_path(), 'the path line does not say "%s": %s' % (words, player.last_path()))
        if t.expect(level is not None, 'no audio in the recording (noise shaping %s)' % shaping):
            t.note('noise shaping %s: the -100 dB tone is at %.2f dB in the 16-bit output' % (shaping, level))
            t.expect(sixteen, 'the recording holds samples that are not 16-bit')
            t.expect(abs(level + 100.0) < 1.0, 'the tone is at %.2f dB, expected -100' % level)
            # Where the ear hears best against where it hears least.
            tilt[shaping] = hiss_db(pcm, 44100, 3500.0) - hiss_db(pcm, 44100, 19500.0)
    if 'on' in tilt and 'off' in tilt:
        t.note('the hiss at 3.5 kHz against 19.5 kHz: %.1f dB shaped, %.1f dB plain' % (tilt['on'], tilt['off']))
        t.expect(abs(tilt['off']) < 3.0, 'plain dither is not even: %.1f dB between 3.5 and 19.5 kHz' % tilt['off'])
        t.expect(tilt['on'] < tilt['off'] - 35.0, 'shaped, the hiss at 3.5 kHz is only %.1f dB lower against 19.5 kHz than plain' % (tilt['off'] - tilt['on']))


@scenario
def crossfade_lays_the_end_of_a_track_under_the_next(t, inst, exe, files):
    """--crossfade 2: a 1 kHz track of one album fades out under the beginning of a 3 kHz track of another, each at half its level in the middle of the fade; both bit-perfect outside it, the whole two seconds shorter, and the path says so while it is heard"""
    rate, amplitude = 44100, 0.4
    tracks = []
    for folder, hz in (('fade-one', 1000), ('fade-two', 3000)):
        os.makedirs(os.path.join(inst.work, folder), exist_ok=True)
        path = os.path.join(inst.work, folder, 'tone.wav')
        write_stereo_wav(path, 5, [(hz, amplitude)], [(hz, amplitude)], rate)
        tracks.append(path)

    def sample(hz, i):
        return int(round(amplitude * math.sin(2 * math.pi * hz * i / rate) * 8388607)) << 8

    rec = Recorder(inst, rate)
    player = Player(inst, exe, ['--target', SINK, '--crossfade', '2'] + tracks)
    code = player.finish(40)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    left = values[0::2]
    # Where the first track begins in the recording: its first samples, exactly.
    head = [sample(1000, i) for i in range(1, 200)]
    begins = next((i - 1 for i in range(1, len(left) - 200) if left[i] == head[0] and list(left[i:i + 199]) == head), None)
    if not t.expect(begins is not None, 'the first track is not in the recording as it is'):
        return
    last = max(i for i in range(0, len(left), 1) if left[i])
    length = (last - begins + 1) / rate
    t.note('%.3f s from the first sample to the last (two tracks of 5 s, a fade of 2)' % length)
    t.expect(abs(length - 8.0) < 0.01, 'the whole is %.3f s long, expected 8' % length)
    before = list(left[begins:begins + 3 * rate]) == [sample(1000, i) for i in range(3 * rate)]
    after = list(left[begins + 5 * rate:begins + 8 * rate]) == [sample(3000, i) for i in range(2 * rate, 5 * rate)]
    t.expect(before, 'before the fade the first track is not as it is')
    t.expect(after, 'after the fade the second track is not as it is')

    def level(hz, at, n=4410):
        start = begins + int(at * rate) - n // 2
        w = 2 * math.pi * hz / rate
        c = sum(left[start + i] * math.cos(w * i) for i in range(n)) * 2 / n / 2147483648.0
        s_ = sum(left[start + i] * math.sin(w * i) for i in range(n)) * 2 / n / 2147483648.0
        return 20 * math.log10(max(math.hypot(c, s_), 1e-30))

    alone = 20 * math.log10(amplitude)
    for hz in (1000, 3000):
        middle = level(hz, 4.0) - alone
        t.note('%d Hz in the middle of the fade: %.2f dB against the track alone' % (hz, middle))
        t.expect(abs(middle + 6.02) < 0.1, 'in the middle of the fade the tone at %d Hz is %.2f dB from its own level, expected -6.02' % (hz, middle))
    t.expect(player.said('a crossfade of 2.0 s'), 'the path never named the crossfade')
    t.expect('crossfade' not in player.last_path(), 'after the fade the path still names it: ' + player.last_path())


def write_stereo_wav16(path, seconds, hz, amplitude, rate=44100):
    """16-bit stereo, the same tone in both channels."""
    data = bytearray()
    for i in range(int(seconds * rate)):
        v = int(round(amplitude * math.sin(2 * math.pi * hz * i / rate) * 32767)).to_bytes(2, 'little', signed=True)
        data += v + v
    header = (b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVEfmt ' +
              struct.pack('<IHHIIHH', 16, 1, 2, rate, rate * 4, 4, 16) + b'data' + struct.pack('<I', len(data)))
    with open(path, 'wb') as f:
        f.write(header + data)


@scenario
def a_crossfade_between_sixteen_bit_tracks_is_as_long_as_asked(t, inst, exe, files):
    """--crossfade 2 between two 16-bit tracks: the whole two seconds shorter, each tone at half its level in the middle, the path naming a fade of 2.0 s (16-bit audio goes out in 32-bit samples, and the fade was laid by counts of the wrong size)"""
    rate, amplitude = 44100, 0.4
    tracks = []
    for folder, hz in (('fade16-one', 1000), ('fade16-two', 3000)):
        os.makedirs(os.path.join(inst.work, folder), exist_ok=True)
        path = os.path.join(inst.work, folder, 'tone.wav')
        write_stereo_wav16(path, 5, hz, amplitude, rate)
        tracks.append(path)

    def sample(hz, i):
        return int(round(amplitude * math.sin(2 * math.pi * hz * i / rate) * 32767)) << 16

    rec = Recorder(inst, rate)
    player = Player(inst, exe, ['--target', SINK, '--crossfade', '2'] + tracks)
    code = player.finish(40)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    left = values[0::2]
    head = [sample(1000, i) for i in range(1, 200)]
    begins = next((i - 1 for i in range(1, len(left) - 200) if left[i] == head[0] and list(left[i:i + 199]) == head), None)
    if not t.expect(begins is not None, 'the first track is not in the recording as it is'):
        return
    last = max(i for i in range(0, len(left), 1) if left[i])
    length = (last - begins + 1) / rate
    t.note('%.3f s from the first sample to the last (two tracks of 5 s, a fade of 2)' % length)
    t.expect(abs(length - 8.0) < 0.01, 'the whole is %.3f s long, expected 8' % length)

    def level(hz, at, n=4410):
        start = begins + int(at * rate) - n // 2
        w = 2 * math.pi * hz / rate
        c = sum(left[start + i] * math.cos(w * i) for i in range(n)) * 2 / n / 2147483648.0
        s_ = sum(left[start + i] * math.sin(w * i) for i in range(n)) * 2 / n / 2147483648.0
        return 20 * math.log10(max(math.hypot(c, s_), 1e-30))

    alone = 20 * math.log10(amplitude)
    for hz in (1000, 3000):
        middle = level(hz, 4.0) - alone
        t.note('%d Hz in the middle of the fade: %.2f dB against the track alone' % (hz, middle))
        t.expect(abs(middle + 6.02) < 0.15, 'in the middle of the fade the tone at %d Hz is %.2f dB from its own level, expected -6.02' % (hz, middle))
    t.expect(player.said('a crossfade of 2.0 s'), 'the path never named a crossfade of 2.0 s')


@scenario
def direct_output_keeps_a_receivers_signal(t, inst, exe, files):
    """the direct output with a lead-in (as for a receiver behind HDMI): silence first, then every sample; a pause and a jump keep the device running, so neither waits for the lead-in again"""
    # PipeWire's own ALSA device stands in for a sound card (it runs on the sink's clock); the
    # test switch makes the output treat it as one in matters of time. It reaches the private
    # sound system only: the whole script runs with that system's runtime folder.
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--alsa', 'pipewire:NODE=%s' % SINK, '--lead-in', '0.5', files['count30']],
                    extra_env={'ARIETTA_ALSA_TRUST_CLOCK': '1', 'ARIETTA_ALSA_DEBUG': '1'})
    time.sleep(2.0)
    player.key(b' ')
    time.sleep(1.0)
    player.key(b' ')
    time.sleep(1.5)
    # (The output's notes share lines with the player's status line, so they are looked for in all it said.)
    t.expect(player.says_now('[alsa] resume after a faded pause; device state RUNNING'), 'the device did not run on through the pause')
    player.key(RIGHT)
    time.sleep(1.5)
    t.expect(player.says_now('[alsa] jump: the device runs on with silence'), 'the jump stopped the device')
    player.key(b'q')
    code = player.finish(20)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    debug = [line[line.index('[alsa]'):] for line in player.lines if '[alsa]' in line]
    t.notes += debug[:12]
    t.expect(any('silence before the audio: 0.50 s' in line for line in debug), 'the output did not plan the lead-in')
    segments, strange = counter_segments(pcm)
    t.expect(strange <= 4 * FADE, '%d recorded frames are not samples of the file' % strange)
    if not t.expect(len(segments) == 3, 'the recording has %d pieces, expected 3' % len(segments)):
        t.note('pieces: ' + ', '.join('%d..%d at %.3f s' % (s[0], s[1], s[2] / 48000) for s in segments))
        return
    t.expect(segments[0][0] == 1, 'the recording does not start with the first sample')
    paused = (segments[1][2] - segments[0][3]) / 48000
    gap = segments[1][0] - segments[0][1] - 1
    t.expect(0 < gap <= FADE, 'after the pause %d samples are not there exactly' % gap)
    t.expect(0.8 < paused < 1.3, 'the pause lasted %.3f s in the recording, for 1 s asked (with a lead-in again it would be 1.5)' % paused)
    jump = (segments[2][0] - segments[1][1]) / 48000
    still = (segments[2][2] - segments[1][3]) / 48000
    t.expect(9.9 < jump < 10.1, 'the jump is %.3f s' % jump)
    t.expect(still < 0.3, 'the jump left %.3f s of silence (with a lead-in again it would be over 0.5)' % still)
    t.note('pause %.3f s, silence at the jump %.3f s' % (paused, still))


def pulse_missing():
    """Why the scenarios of a system with PulseAudio cannot be run here, or None: they need
    PipeWire's PulseAudio server and ALSA's plugin for PulseAudio (packages that a system with
    PipeWire need not have)."""
    if not shutil.which('pipewire-pulse'):
        return 'no pipewire-pulse program to be the PulseAudio server'
    if not (glob.glob('/usr/lib*/alsa-lib/libasound_module_pcm_pulse.so') or glob.glob('/usr/lib*/*/alsa-lib/libasound_module_pcm_pulse.so')):
        return "no ALSA plugin for PulseAudio (libasound_module_pcm_pulse.so)"
    return None


@contextlib.contextmanager
def pulse_without_pipewire(inst):
    """The surroundings of a program on a system with PulseAudio and no PipeWire (the private
    PulseAudio server, reached only through ALSA's plugin); the server ends with the block."""
    socket_path = inst.start_pulse()
    env = inst.without_pipewire('{ type pulse }')
    env.update(PULSE_SERVER='unix:' + socket_path, PULSE_RUNTIME_PATH=os.path.dirname(socket_path))
    try:
        yield env
    finally:
        inst.stop_pulse()


def largest_step(pcm):
    """The largest step from one sample to the next of the left channel, and where (frame)."""
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    left = values[0::2]
    worst, at = 0, 0
    for i in range(1, len(left)):
        d = abs(left[i] - left[i - 1])
        if d > worst:
            worst, at = d, i
    return worst, at, left


@scenario
def without_pipewire_the_shared_way_is_pulseaudio(t, inst, exe, files):
    """a system with PulseAudio and no PipeWire: the default output is ALSA's default device, PulseAudio's plugin; every sample arrives, and the path names PulseAudio as not checked"""
    if pulse_missing():
        t.note('skipped: ' + pulse_missing())
        return
    with pulse_without_pipewire(inst) as env:
        listing = subprocess.run([exe, '--outputs'], env=dict(inst.env, **env), stdin=subprocess.DEVNULL, capture_output=True, timeout=15).stdout.decode('utf-8', 'replace')
        t.notes += listing.strip().split('\n')[:2]
        t.expect("Through ALSA's default device, which leads to PulseAudio" in listing, 'the listing does not say that the shared way is PulseAudio through ALSA')
        t.expect('--target default' in listing, 'the default device is not listed as the way to choose it')
        rec = Recorder(inst, 48000)
        player = Player(inst, exe, [files['count6']], extra_env=env)
        code = player.finish(20)
        pcm = rec.stop()
        t.expect(code == 0, 'exit code %s' % code)
        expect_whole_counter(t, pcm, files['count6_frames'], pieces=1)
        path = player.last_path()
        t.note(path)
        t.expect('to PulseAudio' in path, 'the path line does not name PulseAudio: ' + path)
        t.expect('what PulseAudio does with the samples' in path, 'the path line does not say that PulseAudio is not checked: ' + path)
        t.expect('bit-perfect' not in path, 'the path line claims bit-perfect through PulseAudio: ' + path)


@scenario
def without_pipewire_a_pause_loses_nothing(t, inst, exe, files):
    """through PulseAudio's ALSA plugin: a pause fades out behind what the device holds and the same audio fades in again; nothing is lost"""
    if pulse_missing():
        t.note('skipped: ' + pulse_missing())
        return
    with pulse_without_pipewire(inst) as env:
        rec = Recorder(inst, 48000)
        player = Player(inst, exe, [files['count6']], extra_env=env)
        time.sleep(2.0)
        player.key(b' ')
        time.sleep(1.5)
        player.key(b' ')
        code = player.finish(20)
        pcm = rec.stop()
        t.expect(code == 0, 'exit code %s' % code)
        expect_whole_counter(t, pcm, files['count6_frames'], pieces=2, pauses=True)


@scenario
def without_pipewire_nothing_clicks(t, inst, exe, files):
    """through PulseAudio's ALSA plugin: pause, resume, seek, skip and quit in the middle of a loud low tone, and the wave never jumps"""
    if pulse_missing():
        t.note('skipped: ' + pulse_missing())
        return
    with pulse_without_pipewire(inst) as env:
        rec = Recorder(inst, 48000)
        player = Player(inst, exe, [files['low'], files['low']], extra_env=env)
        time.sleep(2.0)
        player.key(b' ')
        time.sleep(1.2)
        player.key(b' ')
        time.sleep(1.5)
        player.key(RIGHT)
        time.sleep(1.5)
        player.key(b'n')
        time.sleep(1.5)
        player.key(b'q')
        code = player.finish(10)
        pcm = rec.stop()
        t.expect(code == 0, 'exit code %s' % code)
        worst, at, left = largest_step(pcm)
        natural = 0.5 * 2 * math.pi * 220 / 48000 * 2147483648.0
        t.note('largest step from one sample to the next: %.2f times the steepest part of the tone' % (worst / natural))
        t.expect(worst < 1.3 * natural, 'the wave jumps by %.1f times its steepest slope, %.2f s into the recording' % (worst / natural, at / 48000))
        silences = len(re.findall(b'\x01\x00{4800,}', bytes(1 if v else 0 for v in left)))
        t.expect(silences >= 2, 'the pause and the end are not in the recording (%d silences)' % silences)


@scenario
def direct_output_writes_the_files_samples(t, inst, exe, files):
    """--alsa to ALSA's file device (no sound system involved): the samples of the file, nothing else"""
    raw = os.path.join(inst.work, 'direct.raw')
    result = inst.tool(exe, '--alsa', 'file:FILE=%s,FORMAT=raw' % raw, files['count6'])
    text = result.stdout.decode('utf-8', 'replace')
    t.expect(result.returncode == 0, 'exit code %s: %s' % (result.returncode, text[-200:]))
    t.expect('ran out of audio' not in text, 'the player says it ran out of audio')
    with open(raw, 'rb') as f:
        got = f.read()
    os.unlink(raw)
    # 24-bit samples at the top of 32-bit words: left n, right -n.
    frames = files['count6_frames']
    if t.expect(len(got) == frames * 8, '%d bytes written, expected %d' % (len(got), frames * 8)):
        values = array.array('i')
        values.frombytes(got)
        if sys.byteorder == 'big':
            values.byteswap()
        wrong = sum(1 for i in range(frames) if values[2 * i] != (i + 1) << 8 or values[2 * i + 1] != -((i + 1) << 8))
        t.expect(wrong == 0, '%d frames differ from the file' % wrong)


def alsa_capture(t, inst, files, fmt):
    plugin = os.path.join(files['native_build'], 'libasound_module_pcm_arietta_fake.so')
    if not t.expect(os.path.isfile(plugin), 'build asound_module_pcm_arietta_fake or set --native-build'):
        return
    config = os.path.join(inst.work, fmt + '.conf')
    capture = os.path.join(inst.work, fmt + '.raw')
    # Do not include the system configuration. The player can open only this test PCM.
    with open(config, 'w') as f:
        f.write('pcm_type.arietta_fake { lib "%s" }\n' % plugin)
        f.write('pcm.arietta_test { type arietta_fake rates [ 96000 ] formats [ %s ] record "%s" }\n' % (fmt, capture))
    return ['--alsa', 'arietta_test'], {'ALSA_CONFIG_PATH': config}, capture


@scenario
def alsa_resampling_exact_s32(t, inst, exe, files):
    """Linux, direct ALSA: 44.1 and 176.4 to 96 kHz, every output word equals the double resampler rounded once"""
    device = alsa_capture(t, inst, files, 'S32_LE')
    if not device:
        return
    output, env, capture = device
    for rate in SWEEP_RATES:
        reference = play_s32_sweep(t, inst, exe, files, output, env, rate)
        if reference is None:
            continue
        with open(capture, 'rb') as f:
            raw = f.read()
        # AlsaOutput adds up to 60 ms of silence to drain a plugin. No lead-in was requested.
        if not t.expect(not raw.startswith(bytes(8)), 'unexpected silence before the ALSA sweep'):
            continue
        extra = len(raw) // 8 - len(reference[0])
        if not t.expect(extra <= 96000 * 60 // 1000, 'ALSA tail exceeds 60 ms (%d frames)' % extra):
            continue
        expect_s32_sweep(t, raw, reference)


@scenario
def alsa_resampling_exact_s24(t, inst, exe, files):
    """Linux, direct ALSA: packed 24-bit samples match the double resampler dithered once"""
    check_s24_sweep(t, inst, exe, files, alsa_capture(t, inst, files, 'S24_3LE'))


@scenario
def alsa_s24_dither(t, inst, exe, files):
    """Linux, direct ALSA: packed and sign-extended 24-bit audio is dithered only when attenuated"""
    for fmt, width, order in [('S24_3LE', 3, 'little'), ('S24_3BE', 3, 'big'), ('S24_LE', 4, 'little')]:
        device = alsa_capture(t, inst, files, fmt)
        if not device:
            return
        check_s24(t, inst, exe, device, fmt, width, order)


def check_s24(t, inst, exe, device, fmt, width=3, order='little', planar=False):
    output, env, capture = device
    # Full scale of both signs, then a different pair each frame. At half gain
    # each channel alternates between whole and half steps of the 24-bit grid.
    left = [(i * 104729) % (1 << 24) - (1 << 23) for i in range(96000)]
    source = (left, [~x for x in left])
    path = os.path.join(inst.work, 'steps24.wav')
    with wave.open(path, 'wb') as wav:
        wav.setparams((2, 3, 96000, 0, 'NONE', 'not compressed'))
        wav.writeframes(b''.join(x.to_bytes(3, 'little', signed=True) for pair in zip(*source) for x in pair))
    for half in (False, True):
        gain = ['--volume', str(20 * math.log10(0.5))] if half else []
        player = Player(inst, exe, output + gain + [path], extra_env=env)
        code = player.finish(90)
        if not t.expect(code == 0, '%s: exit %s, %s' % (fmt, code, player.lines[-4:])):
            return
        channels = []
        for filename in ([capture + '.0', capture + '.1'] if planar else [capture]):
            with open(filename, 'rb') as f:
                data = f.read()
            # ASIO appends on the next open. Keep both captures for --keep.
            os.replace(filename, filename + ('.half' if half else '.unity'))
            if not t.expect(len(data) % (width if planar else 2 * width) == 0, fmt + ': partial frame'):
                return
            words = [int.from_bytes(data[i:i + width], order, signed=True) for i in range(0, len(data), width)]
            channels.extend([words] if planar else [words[::2], words[1::2]])
        if not t.expect(len(channels[0]) == len(channels[1]), fmt + ': unequal channel lengths'):
            return
        first = next((i for i, pair in enumerate(zip(*channels)) if pair != (0, 0)), len(channels[0]))
        end = first + len(left)
        if not t.expect(end <= len(channels[0]) and not any(any(c[end:]) for c in channels), fmt + ': missing or extra audio'):
            return
        actual = tuple(c[first:end] for c in channels)
        if half:
            expect_s24_dither(t, fmt, source, actual)
        else:
            t.expect(actual == source, fmt + ': samples changed at full volume')


def expect_s24_dither(t, fmt, source, actual):
    # With triangular dither, integer targets stay put 3/4 of the time,
    # moving one step either way 1/8 each. Half steps round either way equally.
    # Measure in half steps. Each channel has equal numbers of both targets.
    errors = []
    for ch in range(2):
        e = [2 * y - x for x, y in zip(source[ch], actual[ch])]
        errors.append(e)
        counts = [e.count(k) for k in range(-2, 3)]
        if not t.expect(sum(counts) == len(e), '%s channel %d: error exceeds one step' % (fmt, ch)):
            return
        expected = (1/16, 1/4, 3/8, 1/4, 1/16)
        if not t.expect(all(abs(n / len(e) - p) < 0.01 for n, p in zip(counts, expected)),
                        '%s channel %d: unexpected dither distribution %s' % (fmt, ch, counts)):
            return
    cross = statistics.correlation(*errors)
    t.expect(abs(cross) < 0.02, '%s: correlated channel errors %.4f' % (fmt, cross))
    t.note('%s: half-gain error correlation %.4f' % (fmt, cross))


@scenario
def chosen_output_disappears(t, inst, exe, files):
    """the chosen output goes away mid-track: reported at once, nothing else is played to"""
    spare = 'arietta-test-spare'
    inst.make_sink(spare, 'Spare output')
    rec = Recorder(inst, 48000, target=spare, pin=True)
    try:
        player = Player(inst, exe, ['--target', SINK, files['count30']])
        time.sleep(2.0)
        t.expect(player.says_now(SINK_TEXT), 'the player did not start on the chosen output')
        began = time.monotonic()
        inst.remove_sink()
        code = player.finish(10)
        took = time.monotonic() - began
        # A known signal at the end proves the spare monitor really was listening.
        probe = os.path.join(inst.work, 'spare-check.wav')
        frames = write_counter_wav(probe, 0.25)
        check = inst.tool(exe, '--target', spare, probe)
        t.expect(check.returncode == 0, 'could not check the spare output')
    finally:
        pcm = rec.stop()
        inst.remove_sink(spare)
        if inst.node_id(SINK) is None:
            inst.make_sink()
    t.expect(code == 1, 'exit code %s, expected 1' % code)
    t.expect(player.said('the chosen output (%s) is no longer there' % SINK), 'the loss is not reported: %s' % player.lines[-1:])
    t.expect(took < 3, 'it took %.1f s to notice' % took)
    expect_whole_counter(t, pcm, frames, pieces=1)


ROUTE_NOTICE = 'the sound system changed outputs during playback'


def replace_default(t, inst, exe, files, seconds, surround=False, follow=False):
    spare = 'arietta-test-spare'
    positions = 'FL FR FC LFE RL RR' if surround else 'FL FR'
    inst.make_sink(spare, 'Spare output', positions)
    try:
        # Fix the size of one graph cycle so the boundary can be measured in frames.
        quantum = 512
        inst.tool('pw-metadata', '-n', 'settings', '0', 'clock.force-quantum', str(quantum))
        inst.tool('wpctl', 'set-default', str(inst.node_id(SINK)))
        first = Recorder(inst, 48000, name='first', pin=True)
        second = Recorder(inst, 48000, name='second', target=spare, pin=True,
                          channels=len(positions.split()), channel_map=positions.replace(' ', ','))
        player = Player(inst, exe, [files['count6']] * (2 if follow else 1))
        time.sleep(seconds)
        t.expect(not player.says_now(ROUTE_NOTICE), 'a route change was reported before the move')
        t.expect(player.says_now(SINK_TEXT), 'the player did not start on the original output')
        inst.remove_sink()
        before = first.stop()
        code = player.finish(20)
        after = second.stop()
    finally:
        inst.remove_sink(spare)
        if inst.node_id(SINK) is None:
            inst.make_sink()
        inst.tool('wpctl', 'clear-default')
        inst.tool('pw-metadata', '-n', 'settings', '0', 'clock.force-quantum', '0')
    t.expect(code == 0, 'exit code %s: %s' % (code, player.lines[-3:]))
    notices = [line for line in player.lines if ROUTE_NOTICE in line]
    t.expect(len(notices) == 1, 'expected one output change notice, got %r' % notices)
    a, bad_a = counter_segments(before)
    if surround:
        t.note(player.last_path())
        t.expect('2 channels sent to a 6-channel output' in player.last_path(), 'the new layout was not reported')
    b, bad_b = counter_segments(after, len(positions.split()))
    t.expect(bad_a + bad_b == 0, '%d frames differ from the recording' % (bad_a + bad_b))
    if follow and t.expect(len(b) == 2, 'expected the end of one track and the whole next track'):
        next_track = b.pop()
        t.expect(next_track[:2] == [1, files['count6_frames']], 'the next track is incomplete')
        t.expect(next_track[2] == b[0][3] + 1, 'a gap before the next track on the same layout')
    if t.expect(len(a) == len(b) == 1, 'unexpected pieces on the two outputs: %s and %s' % (a[:3], b[:3])):
        gap = b[0][0] - a[0][1] - 1
        t.note('first: %d..%d, replacement: %d..%d, missing at disconnect: %d frames' %
               (a[0][0], a[0][1], b[0][0], b[0][1], gap))
        t.expect(a[0][0] == 1 and b[0][1] == files['count6_frames'], 'the beginning or end was lost')
        t.expect(gap >= 0, '%d frames were repeated' % -gap)
        # One cycle can be queued at the old sink and one in progress as it disappears.
        t.expect(gap <= 2 * quantum, 'more than two graph cycles missing at disconnect: %d frames' % gap)


@scenario
def default_output_returns_on_another_sink(t, inst, exe, files):
    """the default output disappears mid-track: continue on stereo and keep the next track gapless"""
    replace_default(t, inst, exe, files, 2.0, follow=True)


@scenario
def default_output_returns_while_draining(t, inst, exe, files):
    """the output moves after the decoder has queued the final two seconds"""
    replace_default(t, inst, exe, files, 5.0)


@scenario
def default_output_returns_on_surround(t, inst, exe, files):
    """a stereo stream moves to 5.1 with the samples intact and the other four speakers silent"""
    replace_default(t, inst, exe, files, 2.0, surround=True)


@scenario
def default_output_returns_on_stereo(t, inst, exe, files):
    """a move to stereo preserves the centre and the next 5.1 track uses Arietta's downmix"""
    check_surround_to_stereo(t, inst, exe, files)


@scenario
def surround_to_stereo_large_quantum(t, inst, exe, files):
    """the final 4800 frames survive a 4096-frame graph cycle at 48 kHz"""
    quantum = 4096
    inst.tool('pw-metadata', '-n', 'settings', '0', 'clock.force-quantum', str(quantum))
    try:
        check_surround_to_stereo(t, inst, exe, files, quantum=quantum)
    finally:
        inst.tool('pw-metadata', '-n', 'settings', '0', 'clock.force-quantum', '0')


def check_surround_to_stereo(t, inst, exe, files, quantum=None):
    # Same format, distinct centre tone. Reusing the old stream would leave both tracks to PipeWire.
    # A constant centre-only tail makes even a partial cut at the end
    # measurable. Work on a copy of the generated 24-bit 5.1 WAV.
    first_track = os.path.join(inst.work, 'surround-tail.wav')
    shutil.copyfile(files['tones6'], first_track)
    tail_frames = 4800
    marker = bytes(6) + (1 << 20).to_bytes(3, 'little') + bytes(9)
    with open(first_track, 'r+b') as f:
        f.seek(-len(marker) * tail_frames, os.SEEK_END)
        f.write(marker * tail_frames)
    second = os.path.join(inst.work, 'next-surround.wav')
    write_channel_tones_wav(second, 5, (0, 0, 1300, 0, 0, 0), mask=0x60F)
    inst.make_sink(SURROUND, SURROUND_TEXT, 'FL FR FC LFE SL SR')
    try:
        inst.tool('wpctl', 'set-default', str(inst.node_id(SURROUND)))
        rec = Recorder(inst, 48000, target=SINK, pin=True)
        try:
            player = Player(inst, exe, [first_track, second])
            try:
                wait_for(lambda: player.says_now(SURROUND_TEXT), 3, 'did not start on surround')
                time.sleep(1)
                inst.remove_sink(SURROUND)
                if quantum:
                    # The settings metadata echoes the request even if the server clamps it.
                    # pw-top's second sample gives the running sink's quantum and rate.
                    rows = inst.tool('pw-top', '-b', '-n', '2').stdout.decode('utf-8', 'replace').splitlines()
                    active = [row[2:4] for row in map(str.split, rows)
                              if len(row) >= 5 and row[0] == 'R' and row[-1] == SINK]
                    timing = ' frames at '.join(active[-1]) + ' Hz' if active else 'no running sink'
                    t.note('stereo sink: ' + timing)
                    t.expect(active and active[-1] == [str(quantum), '48000'],
                             'expected %d frames at 48000 Hz, got %s' % (quantum, timing))
            finally:
                code = player.finish(15)
        finally:
            pcm = rec.stop()
    finally:
        if inst.node_id(SURROUND) is not None:
            inst.remove_sink(SURROUND)
        inst.tool('wpctl', 'clear-default')
    t.expect(code == 0, 'exit code %s' % code)
    t.note(player.last_path())
    t.expect(SINK_TEXT in player.last_path(), 'the new stereo output was not named')
    t.expect(player.said('6 channels are mixed to 2'), 'the system downmix was not reported')
    t.expect('5.1 mixed down to stereo by Arietta' in player.last_path(), 'old downmix kept for the next track')
    t.expect(sum(ROUTE_NOTICE in line for line in player.lines) == 1, 'expected one output change notice')
    values = array.array('i')
    values.frombytes(pcm)
    if sys.byteorder == 'big':
        values.byteswap()
    # Only the centre of tones6 carries 1100 Hz. Check both sides after the move.
    left, right = values[0::2], values[1::2]
    sounding = [i for i in range(0, len(left), 64) if left[i] or right[i]]
    if not t.expect(sounding and sounding[-1] - sounding[0] > 6 * 48000, 'expected both tracks on stereo'):
        return
    # Count the steady samples on both sides, independent of the system's
    # centre gain. Ignore isolated matches elsewhere in the tones.
    runs = []
    start = 0
    for i in range(1, len(left)):
        if left[i] != left[start] or right[i] != right[start]:
            if i - start > 100 and left[start] > 0 and right[start] > 0:
                runs.append((start, i))
            start = i
    if t.expect(len(runs) == 1, 'expected one continuous centre marker, got %s' % runs[:3]):
        begin, end = runs[0]
        t.expect(end - begin == tail_frames, 'only %d of %d tail frames arrived' % (end - begin, tail_frames))
        onset = next((i for i in range(end, len(left)) if left[i] or right[i]), len(left))
        t.note('tail: %d frames, silence before next tone: %.2f ms' % (end - begin, (onset - end) / 48))
    first = slice(sounding[0], sounding[0] + 3 * 48000)
    last = slice(sounding[-1] - 3 * 48000, sounding[-1])
    expected = 20 * math.log10(0.2 * math.sqrt(0.5) / (1 + 2 * math.sqrt(0.5)))
    for side in (left, right):
        level = tone_in(side[last], 48000, 1300, seconds=2)
        t.note('next centre (dBFS): %s' % level)
        t.expect(level is not None and abs(level - expected) < 0.01, 'wrong centre gain on next track')
    left, right = left[first], right[first]
    mono = [(a + b) / 2 for a, b in zip(left, right)]
    levels = [tone_in(samples, 48000, 1100, seconds=2) for samples in (left, right, mono)]
    t.note('centre in left, right and mono (dBFS): %s' % levels)
    # Allow different mixer gains, but the centre must survive a mono fold-down.
    if t.expect(all(v is not None and v > -40 for v in levels), 'centre missing or too quiet'):
        t.expect(max(levels) - min(levels) < 0.1, 'centre is off balance or cancels in mono')


@scenario
def default_output_returns_at_another_rate(t, inst, exe, files):
    """a new default and a 48 to 44.1 kHz graph change: the path names the conversion and clears it on return"""
    spare = 'arietta-test-rate'
    inst.force_rate(48000)
    inst.make_sink(spare, 'Rate test output')
    try:
        inst.tool('wpctl', 'set-default', str(inst.node_id(SINK)))
        player = Player(inst, exe, [files['count30']])
        try:
            wait_for(lambda: player.says_now(SINK_TEXT), 5, 'the original output was not named')
            inst.remove_sink()
            inst.force_rate(44100)
            conversion = 'resampled by the sound system, 48.0 kHz to 44.1 kHz'
            wait_for(lambda: player.says_now(conversion), 5, 'the rate change was not reported')
            inst.force_rate(48000)
            time.sleep(1)
        finally:
            player.key(b'q')
            code = player.finish(5)
        paths = [line for line in player.lines if line.startswith('output:')]
        t.notes += paths[-3:]
        t.expect(code == 0, 'exit code %s' % code)
        t.expect(any('Rate test output' in path and conversion in path for path in paths), 'wrong output for conversion')
        t.expect('Rate test output' in player.last_path() and 'resampled' not in player.last_path(), 'stale path after rate recovery')
    finally:
        inst.remove_sink(spare)
        if inst.node_id(SINK) is None:
            inst.make_sink()
        inst.tool('wpctl', 'clear-default')
        inst.force_rate(0)


@scenario
def default_output_returns_during_pause(t, inst, exe, files):
    """the default output goes away during a pause and returns: resume at the same sample"""
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, [files['count6']])
    time.sleep(2.0)
    player.key(b' ')
    before = rec.stop()
    inst.remove_sink()
    wait_for(lambda: inst.node_id(SINK) is None, 3, 'the old output did not go away')
    inst.make_sink()
    rec = Recorder(inst, 48000)
    player.key(b' ')
    code = player.finish(15)
    after = rec.stop()
    t.expect(code == 0, 'exit code %s: %s' % (code, player.lines[-3:]))
    t.expect(not player.said(ROUTE_NOTICE), 'a switch during a pause was reported as an interruption')
    t.expect(any(before) and any(after), 'both instances of the output must have played audio')
    expect_whole_counter(t, before + after, files['count6_frames'], pieces=2, pauses=True)


@scenario
def output_stops_taking_audio(t, inst, exe, files):
    """the default output goes away and nothing takes its place: reported after eight seconds"""
    player = Player(inst, exe, [files['count30']])
    time.sleep(2.0)
    began = time.monotonic()
    inst.remove_sink()
    code = player.finish(20)
    took = time.monotonic() - began
    inst.make_sink()
    t.expect(code == 1, 'exit code %s, expected 1' % code)
    t.expect(player.said('the output stopped taking audio'), 'the stall is not reported: %s' % player.lines[-1:])
    t.expect(7 < took < 12, 'it took %.1f s' % took)


def starved(player):
    return [line for line in player.lines if 'ran out of audio' in line]


@load_scenario
def load_library(t, inst, exe, files):
    """search and rescan 100,000 files in the offscreen window while capturing every PCM sample"""
    tests = os.path.join(files['native_build'], 'arietta-app-tests')
    if not os.path.isfile(tests):
        t.note('arietta-app-tests is not built: nothing to test')
        return
    env = dict(inst.env, ARIETTA_TEST_TYPING='5', ARIETTA_CD_DRIVES='', QT_QPA_PLATFORM='offscreen')
    with tempfile.TemporaryFile(dir=inst.work) as log:
        def progress():
            return os.pread(log.fileno(), os.fstat(log.fileno()).st_size, 0).decode('utf-8', 'replace')

        with subprocess.Popen([tests, '--gtest_filter=Window.TypingDuringALargeRescan'], env=env,
                              stdout=log, stderr=subprocess.STDOUT) as window:
            try:
                # The first result means the fixture has finished building.
                wait_for(lambda: 'ms to results' in progress() or window.poll() is not None, 180,
                         'building the large library timed out')
                if window.poll() is not None:
                    raise RuntimeError(progress())
                rec = Recorder(inst, 48000, realtime=True)
                player = Player(inst, exe, ['--target', SINK, files['count6']])
                before = progress().count('ms to results')
                code = player.finish(20)
                after = progress().count('ms to results')
                pcm = rec.stop()
                t.expect(code == 0, 'exit code %s' % code)
                t.expect(after > before, 'no scan finished during playback')
                t.expect(not starved(player), 'the player says: %s' % starved(player))
                expect_whole_counter(t, pcm, files['count6_frames'], pieces=1)
                t.expect(window.wait(180) == 0, progress())
                for line in progress().splitlines():
                    if 'ms to results' in line:
                        t.note(line.strip())
            finally:
                if window.poll() is None:
                    window.kill()


@load_scenario
def load_pcm(t, inst, exe, files):
    """30 s of PCM with every processor busy: every sample on time"""
    rec = Recorder(inst, 48000, realtime=True)
    load = Load()
    try:
        player = Player(inst, exe, ['--target', SINK, files['count30']])
        code = player.finish(60)
    finally:
        load.stop()
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(not starved(player), 'the player says: %s' % starved(player))
    expect_whole_counter(t, pcm, files['count30_frames'], pieces=1)


@load_scenario
def load_dop(t, inst, exe, files):
    """20 s of DoP with every processor busy: every byte on time, no DSD silence slipped in"""
    source = files['rand20_audio']
    rec = Recorder(inst, DOP_RATE, realtime=True)
    load = Load()
    try:
        player = Player(inst, exe, ['--target', SINK, '--dsd', 'dop', files['rand20']], trust_virtual=True)
        code = player.finish(60)
    finally:
        load.stop()
    runs = dop_runs(rec.stop(), source)
    t.notes += describe_runs(runs)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(not starved(player), 'the player says: %s' % starved(player))
    dop = [run for run in runs if run['kind'] == 'dop']
    if t.expect(len(dop) == 1, '%d runs of DoP words, expected 1' % len(dop)):
        parts = dop[0]['parts']
        t.expect(dop[0]['marker_faults'] == 0, '%d marker faults' % dop[0]['marker_faults'])
        t.expect([p[0] for p in parts] == ['idle', 'source', 'idle'] and parts[1][1] == 0 and parts[1][2] == len(source),
                 'the DoP run is not silence, the whole file, silence: %s' % (parts,))


@load_scenario
def load_dsd_to_pcm(t, inst, exe, files):
    """20 s of DSD converted to PCM with every processor busy: no gap"""
    rec = Recorder(inst, DOP_RATE, realtime=True)
    load = Load()
    try:
        player = Player(inst, exe, ['--target', SINK, '--dsd', 'pcm', files['rand20']])
        code = player.finish(60)
    finally:
        load.stop()
    runs = dop_runs(rec.stop(), b'')
    t.notes += describe_runs(runs)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(not starved(player), 'the player says: %s' % starved(player))
    audio = [run for run in runs if run['kind'] != 'zero']
    if t.expect(len(audio) == 1, 'the audio arrived in %d pieces' % len(audio)):
        t.expect(19.9 < audio[0]['seconds'] < 20.1, '%.3f s of audio for a 20 s track' % audio[0]['seconds'])


@load_scenario
def load_real_dst(t, inst, exe, files):
    """30 s of a DST-compressed file (ARIETTA_TEST_DFF) with every processor busy: never out of audio"""
    path = os.environ.get('ARIETTA_TEST_DFF')
    if not path or not os.path.exists(path):
        t.note('skipped: ARIETTA_TEST_DFF is not set')
        return
    load = Load()
    try:
        player = Player(inst, exe, ['--target', SINK, '--dsd', 'dop', path], trust_virtual=True)
        time.sleep(30.0)
        player.key(b'q')
        code = player.finish(20)
    finally:
        load.stop()
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('DSD over PCM (DoP'), 'it did not play as DoP: %s' % player.last_path())
    t.expect(not starved(player), 'the player says: %s' % starved(player))


def wasapi_outputs(inst, exe, extra_env=None):
    """What the Windows arietta-play lists, its exit code, and the ids it gives for the exclusive way."""
    result = subprocess.run([exe, '--outputs'], env=dict(inst.env, **(extra_env or {})), stdin=subprocess.DEVNULL,
                            capture_output=True, timeout=180)
    text = result.stdout.decode('utf-8', 'replace') + result.stderr.decode('utf-8', 'replace')
    return text, result.returncode, re.findall(r'--direct "?([^"\r\n]+?)"?\s*$', text, re.M)


def wait_until_playing(t, player, seconds=60):
    """Wine takes its time to start: keys are pressed once the player says what it plays."""
    end = time.time() + seconds
    while time.time() < end and not player.says_now('output:'):
        time.sleep(0.1)
    return t.expect(player.says_now('output:'), 'the player did not start playing within %d s' % seconds)


@windows_scenario
def wasapi_outputs_are_listed(t, inst, exe, files):
    """Windows: --outputs names the private system's device in both ways, with the rates it takes alone"""
    text, code, direct = wasapi_outputs(inst, exe)
    t.notes += [line for line in text.strip().split('\n') if line.strip()][:16]
    t.expect(code == 0, 'exit code %s' % code)
    t.expect('--target ' in text, 'no output to share is listed')
    t.expect(len(direct) >= 1, 'no output to have alone is listed')
    alone = text.split('exclusively', 1)[-1]
    t.expect('44.1, 48, 88.2, 96, 176.4, 192' in alone, 'the rates the device takes alone are not listed')


@windows_scenario
def wasapi_shared_plays_every_sample(t, inst, exe, files):
    """Windows, shared: every sample of a 24-bit file arrives, through the engine, in order and once"""
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, [files['count6']])
    code = player.finish(90)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    t.notes += [line for line in player.lines if line.startswith('output:')][:2]
    t.expect(any("through Windows' audio engine, shared" in line for line in player.lines if line.startswith('output:')), 'the path line does not say the way')
    expect_whole_counter(t, pcm, files['count6_frames'], pieces=1)


@windows_scenario
def wasapi_exclusive_plays_every_sample(t, inst, exe, files):
    """Windows, exclusive: every sample of a 24-bit file arrives, in order and once"""
    text, code, direct = wasapi_outputs(inst, exe)
    if not t.expect(direct, 'no output to have alone is listed'):
        return
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--direct', direct[0], files['count6']])
    code = player.finish(90)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    t.notes += [line for line in player.lines if line.startswith('output:')][:2]
    expect_whole_counter(t, pcm, files['count6_frames'], pieces=1)


def play_with_a_fault(t, inst, exe, songs, fault):
    """Plays in the exclusive way on a driver that misbehaves so; what was recorded, and what the output said it did."""
    text, code, direct = wasapi_outputs(inst, exe)
    if not t.expect(direct, 'no output to have alone is listed'):
        return None, ''
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--direct', direct[0]] + songs, extra_env={'ARIETTA_WASAPI_FAULT': fault, 'ARIETTA_WASAPI_DEBUG': '1'})
    code = player.finish(90)
    pcm = rec.stop()
    said = '\n'.join(player.lines)
    t.expect(code == 0, 'exit code %s' % code)
    if code != 0:
        t.note(said[-1500:])
    return pcm, said


def expect_both_songs(t, pcm, files):
    """The counter file and then the mono one, each whole, in order and once."""
    first = [((n + 1) << 8, -((n + 1) << 8)) for n in range(files['count6_frames'])]
    second = [((n + 1) << 8, (n + 1) << 8) for n in range(files['mono3_frames'])]
    heard = frames_of(pcm, 2)
    t.expect(heard == first + second, '%d frames were heard, expected %d and %d, every one as in the files' % (len(heard), len(first), len(second)))


@windows_scenario
def wasapi_a_device_that_never_wakes_is_played_to_by_the_clock(t, inst, exe, files):
    """Windows, exclusive: a driver that never asks for a buffer is opened again by the clock; every sample arrives, once"""
    pcm, said = play_with_a_fault(t, inst, exe, [files['count6'], files['mono3']], 'silent')
    if pcm is not None:
        expect_both_songs(t, pcm, files)
        t.expect(said.count('opened again by the clock') == 1, 'it was opened again %d times: the second song should have known' % said.count('opened again by the clock'))


@windows_scenario
def wasapi_a_device_still_busy_from_arietta_itself_is_waited_for(t, inst, exe, files):
    """Windows, exclusive: a device that says for a moment after its close that it is in use is waited for between two songs"""
    pcm, said = play_with_a_fault(t, inst, exe, [files['count6'], files['mono3']], 'busy')
    if pcm is not None:
        expect_both_songs(t, pcm, files)
        t.expect('in use just after Arietta closed it' in said, 'it was never in use')


@windows_scenario
def wasapi_a_format_taken_and_then_refused_gives_way_to_the_next(t, inst, exe, files):
    """Windows, exclusive: a format the driver says it takes and then refuses gives way to the next; every sample arrives, once"""
    pcm, said = play_with_a_fault(t, inst, exe, [files['count6']], 'format')
    if pcm is not None:
        expect_whole_counter(t, pcm, files['count6_frames'], pieces=1)
        t.expect('refused, 0x88890008' in said, 'nothing was refused')


@windows_scenario
def wasapi_pause_and_seek(t, inst, exe, files):
    """Windows, shared: a pause loses nothing and fades both ways; a seek lands 10 s on with nothing else in between"""
    pause_and_seek_on_windows(t, inst, exe, files, [])


@windows_scenario
def wasapi_exclusive_pause_and_seek(t, inst, exe, files):
    """Windows, exclusive: the same"""
    text, code, direct = wasapi_outputs(inst, exe)
    if t.expect(direct, 'no output to have alone is listed'):
        pause_and_seek_on_windows(t, inst, exe, files, ['--direct', direct[0]])


def pause_and_seek_on_windows(t, inst, exe, files, args):
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, args + [files['count30']])
    if not wait_until_playing(t, player):
        player.finish(5)
        rec.stop()
        return
    time.sleep(2.0)
    player.key(b' ')
    time.sleep(1.5)
    player.key(b' ')
    time.sleep(2.0)
    player.key(RIGHT)
    time.sleep(2.0)
    player.key(b'q')
    code = player.finish(30)
    pcm = rec.stop()
    t.expect(code == 0, 'exit code %s' % code)
    segments, strange = counter_segments(pcm)
    t.expect(strange <= 4 * FADE, '%d recorded frames are not samples of the file' % strange)
    if not t.expect(len(segments) == 3, 'the recording has %d pieces, expected 3' % len(segments)):
        t.note('pieces: ' + ', '.join('%d..%d at %.3f s' % (g[0], g[1], g[2] / 48000) for g in segments))
        return
    t.expect(segments[0][0] == 1, 'the recording does not start with the first sample')
    gap = segments[1][0] - segments[0][1] - 1
    t.expect(0 < gap <= FADE, 'after the pause %d samples are not there exactly' % gap)
    out_run, in_run = faded_runs(pcm, segments[0][3], segments[1][2])
    t.expect(abs(len(out_run) - gap) <= 4 and abs(len(in_run) - gap) <= 4, 'the pause: %d frames fade out and %d fade in, %d are missing between the exact pieces' % (len(out_run), len(in_run), gap))
    jump = (segments[2][0] - segments[1][1]) / 48000
    t.expect(9.9 < jump < 10.1, 'the jump is %.3f s' % jump)
    t.note('pause %.3f s in the recording, silence at the jump %.3f s' % ((segments[1][2] - segments[0][3]) / 48000, (segments[2][2] - segments[1][3]) / 48000))


@windows_scenario
def wasapi_resampling_is_done_by_arietta(t, inst, exe, files):
    """Windows, shared: 44.1 kHz into an engine at 48 kHz is resampled by Arietta; tone levels exact, nothing added"""
    check_wasapi_resampling(t, inst, exe, files, [])


@windows_scenario
def wasapi_resampling_exclusive(t, inst, exe, files):
    """Windows, exclusive: doubles from the resampler reach the device at the intended level and rate"""
    _, _, direct = wasapi_outputs(inst, exe)
    if t.expect(direct, 'no output to have alone is listed'):
        check_wasapi_resampling(t, inst, exe, files, ['--direct', direct[0], '--upsample-to', '=48000'])


def wasapi_capture(t, inst, exe, files, bits):
    build = files['native_build']
    plugin = 'libasound_module_pcm_arietta_fake.so'
    if not t.expect(os.path.isfile(os.path.join(build, plugin)),
                    'build asound_module_pcm_arietta_fake in ' + build + ' or set --native-build'):
        return
    folder = os.path.join(inst.work, 'wasapi-%d' % bits)
    if not os.path.isdir(folder):
        os.mkdir(folder)
        os.symlink(os.path.join(build, plugin), os.path.join(folder, plugin))
    env = {'ARIETTA_WINE_S%d' % bits: folder}
    listed, code, direct = wasapi_outputs(inst, exe, env)
    if not t.expect(code == 0 and len(direct) == 1, 'expected one stand-in output: ' + listed[-800:]):
        return
    return ['--direct', direct[0]], env, os.path.join(folder, 'wasapi.raw')


@windows_scenario
def wasapi_s24_dither(t, inst, exe, files):
    """Windows, exclusive: packed 24-bit samples are exact at unity and dithered at half gain"""
    device = wasapi_capture(t, inst, exe, files, 24)
    if device:
        check_s24(t, inst, exe, device, 'WASAPI S24_3LE')


@windows_scenario
def wasapi_resampling_exact_s24(t, inst, exe, files):
    """Windows, exclusive: packed 24-bit samples match the double resampler dithered once"""
    check_s24_sweep(t, inst, exe, files, wasapi_capture(t, inst, exe, files, 24))


@windows_scenario
def wasapi_resampling_exact_s32(t, inst, exe, files):
    """Windows, exclusive: 44.1 and 176.4 to 96 kHz, every output word equals the double resampler rounded once"""
    device = wasapi_capture(t, inst, exe, files, 32)
    if not device:
        return
    output, env, capture = device
    for rate in SWEEP_RATES:
        reference = play_s32_sweep(t, inst, exe, files, output, env, rate)
        if reference is not None:
            with open(capture, 'rb') as f:
                expect_s32_sweep(t, f.read(), reference)


def asio_capture(inst, fmt):
    name = "Arietta's stand-in"
    settings = os.path.join(inst.work, fmt + '.txt')
    record = os.path.join(inst.work, fmt + '.raw')
    with open(settings, 'w') as f:
        f.write('name %s\ntype %s\nrates 96000\nrecord Z:%s\n' % (name, fmt, record))
    return ['--asio', name], {'ARIETTA_WINE_ASIO': settings}, record


@windows_scenario
def asio_s24_dither(t, inst, exe, files):
    """Windows, ASIO: packed and sign-extended 24-bit samples are exact at unity and dithered at half gain"""
    for fmt, width in [('Int24LSB', 3), ('Int32LSB24', 4)]:
        check_s24(t, inst, exe, asio_capture(inst, fmt), fmt, width, planar=True)


@windows_scenario
def asio_resampling_exact_s24(t, inst, exe, files):
    """Windows, ASIO: both Int24LSB channels match the double resampler dithered once"""
    check_s24_sweep(t, inst, exe, files, asio_capture(inst, 'Int24LSB'))


@windows_scenario
def asio_resampling_exact_s32(t, inst, exe, files):
    """Windows, ASIO: both Int32LSB outputs match the double resampler rounded once at 96 kHz"""
    output, env, record = asio_capture(inst, 'Int32LSB')
    # This prefix has no Windows audio endpoints. The ASIO driver must still be discoverable.
    listed, code, direct = wasapi_outputs(inst, exe, env)
    if not t.expect(code == 0 and not direct and '--asio "%s"' % output[1] in listed,
                    'expected an ASIO-only output: ' + listed[-800:]):
        return
    for rate in SWEEP_RATES:
        reference = play_s32_sweep(t, inst, exe, files, output, env, rate)
        if reference is None:
            continue
        # ASIO gives the driver a separate buffer for each channel. Interleave without
        # trimming or aligning them independently, so a one-frame skew fails too.
        a, b = read_asio_sweep(record, rate)
        if not t.expect(len(a) == len(b) and len(a) % 4 == 0, 'unequal or incomplete ASIO channel buffers'):
            continue
        stereo = array.array('i', [0]) * (len(a) // 2)
        stereo[0::2] = array.array('i', a)
        stereo[1::2] = array.array('i', b)
        expect_s32_sweep(t, stereo.tobytes(), reference)


# Cross rate families in both directions. The second sweep continues well
# beyond the output Nyquist frequency, through the rejection band.
SWEEP_RATES = (44100, 176400)


def read_asio_sweep(record, rate):
    # The driver appends on reopen. Keep each rate separately for --keep.
    channels = []
    for filename in (record + '.0', record + '.1'):
        with open(filename, 'rb') as f:
            channels.append(f.read())
        os.replace(filename, filename + '.%d' % rate)
    return channels


def s32_sweep(t, inst, build, rate):
    measure = os.path.join(build, 'arietta-measure')
    if not t.expect(os.access(measure, os.X_OK), 'build arietta-measure in ' + build + ' or set --native-build'):
        return
    # Sweep to Nyquist. Reduce the phase in whole numbers before taking the sine.
    # Cosine on the right makes frame zero distinct from Wine's silent padding.
    n = 8 * rate
    frames = 8 * 96000
    samples = array.array('i')
    for i in range(n):
        phase = math.tau * ((i * i) % (4 * n)) / (4 * n)
        samples.extend((round(math.sin(phase) * 2**30), round(math.cos(phase) * 2**30)))
    path = os.path.join(inst.work, 'sweep-%d.wav' % rate)
    with wave.open(path, 'wb') as wav:
        wav.setparams((2, 4, rate, 0, 'NONE', 'not compressed'))
        wav.writeframes(samples.tobytes())

    # Feed the exact integers in the WAV to the standalone stage, one channel at a time.
    reference, doubles = [], []
    for ch in range(2):
        source = os.path.join(inst.work, 'sweep-%d-%d.f64' % (rate, ch))
        dest = source + '.out'
        doubles.append(dest)
        values = array.array('d', (x / 2**31 for x in samples[ch::2]))
        if sys.byteorder == 'big':
            values.byteswap()
        with open(source, 'wb') as f:
            values.tofile(f)
        subprocess.run([measure, 'resample', str(rate), '96000', 'sharp', source, dest],
                       env=inst.env, capture_output=True, check=True, timeout=90)
        with open(dest, 'rb') as f:
            channel = array.array('i', (round(x * 2**31) for (x,) in struct.iter_unpack('<d', f.read())))
        if not t.expect(len(channel) == frames, 'reference has %d frames, expected %d' % (len(channel), frames)):
            return
        reference.append(channel)

    return path, reference, doubles


def play_s32_sweep(t, inst, exe, files, output, env, rate):
    if ('s32_sweep', rate) not in files:
        sweep = s32_sweep(t, inst, files['native_build'], rate)
        if sweep is None:
            return
        files[('s32_sweep', rate)] = sweep
    path, reference, _ = files[('s32_sweep', rate)]
    player = Player(inst, exe, output + ['--filter', 'sharp', path], extra_env=env)
    code = player.finish(90)
    t.note(player.last_path())
    if not t.expect(code == 0 and '%.1f kHz resampled to 96.0 kHz by Arietta' % (rate / 1000) in player.last_path(),
                    'expected direct resampling to 96 kHz, exit %s: %s' % (code, player.lines[-4:])):
        return
    return reference


def check_s24_sweep(t, inst, exe, files, device):
    if not device:
        return
    for rate in SWEEP_RATES:
        check_s24_rate(t, inst, exe, files, device, rate)


def check_s24_rate(t, inst, exe, files, device, rate):
    output, env, capture = device
    if play_s32_sweep(t, inst, exe, files, output, env, rate) is None:
        return
    if ('s24_reference', rate) not in files:
        # Start from the unrounded mono files, never the S32 comparison words.
        _, _, doubles = files[('s32_sweep', rate)]
        measure = os.path.join(files['native_build'], 'arietta-measure')
        dest = os.path.join(inst.work, 'reference-%d.s24' % rate)
        subprocess.run([measure, 'dither24', *doubles, dest], env=inst.env, check=True, timeout=30)
        with open(dest, 'rb') as f:
            files[('s24_reference', rate)] = f.read()
    expected = files[('s24_reference', rate)]
    if not t.expect(len(expected) == 768000 * 6, 'wrong 24-bit reference length'):
        return
    if output[0] == '--asio':
        a, b = read_asio_sweep(capture, rate)
        if not t.expect(len(a) == len(b) and len(a) % 3 == 0, 'unequal or incomplete ASIO channel buffers'):
            return
        raw = bytearray(len(a) * 2)
        for i in range(3):
            raw[i::6], raw[i + 3::6] = a[i::3], b[i::3]
    else:
        with open(capture, 'rb') as f:
            raw = f.read()
    if not t.expect(len(raw) % 6 == 0, 'partial 24-bit stereo frame'):
        return
    # The right channel starts at a cosine peak, so only device padding can precede it.
    start = next((i for i in range(0, len(raw), 6) if any(raw[i:i + 6])), len(raw))
    end = start + len(expected)
    if not t.expect(end <= len(raw) and not any(raw[end:]), 'missing or extra audio in 24-bit capture'):
        return
    if output[0] == '--alsa':
        t.expect(start == 0 and len(raw) - end <= 5760 * 6, 'unexpected ALSA padding')
    if raw[start:end] != expected:
        i = next(i for i, x in enumerate(expected) if x != raw[start + i])
        t.expect(False, '24-bit mismatch at frame %d, channel %d' % (i // 6, i % 6 // 3))
        return
    t.note('all 768000 stereo frames matched after %d silent frames' % (start // 6))


def expect_s32_sweep(t, raw, reference):
    """Only whole, silent stereo frames may surround the exact S32 signal."""
    frames = len(reference[0])
    if not t.expect(len(raw) % 8 == 0, 'partial stereo frame in capture'):
        return
    data = struct.iter_unpack('<ii', raw)
    first = next((i for i, pair in enumerate(data) if pair != (0, 0)), len(raw) // 8)
    if not t.expect(len(raw) // 8 >= first + frames, 'short capture after %d leading silent frames' % first):
        return
    for i, expected in enumerate(zip(*reference)):
        actual = struct.unpack_from('<ii', raw, (first + i) * 8)
        if actual != expected:
            t.expect(False, 'frame %d: device %s, expected %s' % (i, actual, expected))
            return
    if t.expect(not any(raw[(first + frames) * 8:]), 'extra audio after the sweep'):
        t.note('all %d stereo frames matched after %d silent frames' % (frames, first))


@windows_scenario
def wasapi_resampling_headroom(t, inst, exe, files):
    """Windows, exclusive: volume is applied to intersample peaks before rounding to device words"""
    _, _, direct = wasapi_outputs(inst, exe)
    if not t.expect(direct, 'no output to have alone is listed'):
        return
    path = os.path.join(inst.work, 'peaks.wav')
    # Two positive then two negative frames. Doubling the rate reconstructs
    # a 6 kHz tone with peaks sqrt(2) times the original sample values.
    with wave.open(path, 'wb') as wav:
        wav.setparams((2, 2, 24000, 0, 'NONE', 'not compressed'))
        wav.writeframes(struct.pack('<8h', *([32767] * 4 + [-32767] * 4)) * 30000)
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, ['--direct', direct[0], '--upsample-to', '=48000', '--volume', '-6', path])
    code = player.finish(90)
    values = array.array('i')
    values.frombytes(rec.stop())
    if sys.byteorder == 'big':
        values.byteswap()
    t.expect(code == 0, 'exit code %s' % code)
    t.note(player.last_path())
    t.expect('24.0 kHz resampled to 48.0 kHz by Arietta' in player.last_path(), 'the expected resampler was not active')
    expected = 20 * math.log10(math.sqrt(2) * 32767 / 32768) - 6
    for ch in range(2):
        level = tone_in(values[ch::2], 48000, 6000)
        t.note('channel %d level (dBFS): %s' % (ch, level))
        t.expect(level is not None and abs(level - expected) < 0.01, 'wrong gain on the reconstructed tone')


def check_wasapi_resampling(t, inst, exe, files, args):
    rec = Recorder(inst, 48000)
    player = Player(inst, exe, args + [files['tones']])
    code = player.finish(90)
    purity = tone_purity(rec.stop(), 48000)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect('44.1 kHz resampled to 48.0 kHz by Arietta' in player.last_path(), 'the path line does not name the resampling: ' + player.last_path())
    t.expect('resampled by the sound system' not in player.last_path(), 'Windows still resamples: ' + player.last_path())
    if t.expect(purity is not None, 'no tones in the recording'):
        levels, rest = purity
        t.note('tones at %.3f and %.3f dB, everything else at %.1f dB' % (levels[0], levels[1], rest))
        expected = 20 * math.log10(0.25)
        t.expect(all(abs(level - expected) < 0.002 for level in levels), 'tone levels %.4f and %.4f dB, expected %.4f' % (levels[0], levels[1], expected))
        t.expect(rest < -125, 'what the conversion added is at %.1f dB' % rest)


@windows_scenario
def wasapi_follows_the_default_output_when_it_changes(t, inst, exe, files):
    """Windows, the default output: when Windows makes another device its default, mid-song or paused, the music fades and goes on there from where it was heard"""
    sinks = {'ariettaA': 'arietta-sink-a', 'ariettaB': 'arietta-sink-b'}
    env = {'ARIETTA_WINE_ALSA_DEVICES': ' '.join('%s=%s' % kv for kv in sinks.items())}
    for node in sinks.values():
        inst.make_sink(node, node)
    try:
        r = wine_reg(inst, exe, env, 'add', WINE_AUDIO_KEY, '/v', 'ALSAOutputDevices', '/t', 'REG_MULTI_SZ', '/d', '\\0'.join(sinks), '/f')
        if not t.expect(r.returncode == 0, 'the devices could not be listed for Wine: %s' % r.stderr[-300:]):
            return
        result = subprocess.run([exe, '--outputs'], env=dict(inst.env, **env), stdin=subprocess.DEVNULL, capture_output=True, timeout=180)
        text = result.stdout.decode('utf-8', 'replace')
        ids = {}
        for name, ident in re.findall(r'^[ *] (.+?)(?:  \(.*)?\r?\n\s+--target "?([^"\s]+)"?', text, re.M):
            for device in sinks:
                if device in name:
                    ids[device] = ident
        if not t.expect(all(n in ids for n in sinks), 'Wine does not list both devices: %s' % sorted(ids)):
            t.notes += text.strip().split('\n')[:12]
            return
        r = wine_reg(inst, exe, env, 'add', WINE_AUDIO_KEY, '/v', 'DefaultOutput', '/t', 'REG_SZ', '/d', ids['ariettaA'], '/f')
        t.expect(r.returncode == 0, 'the default could not be set')
        rec_a = Recorder(inst, 48000, target=sinks['ariettaA'], name='capture-a')
        rec_b = Recorder(inst, 48000, target=sinks['ariettaB'], name='capture-b')
        player = Player(inst, exe, [files['count30']], extra_env=env)
        if not wait_until_playing(t, player):
            player.finish(5)
            rec_a.stop()
            rec_b.stop()
            return
        time.sleep(3.0)
        wine_reg(inst, exe, env, 'add', WINE_AUDIO_KEY, '/v', 'DefaultOutput', '/t', 'REG_SZ', '/d', ids['ariettaB'], '/f')
        time.sleep(3.0)
        # Then back during a pause long enough that the device was stopped: the music resumes there.
        player.key(b' ')
        time.sleep(1.5)
        wine_reg(inst, exe, env, 'add', WINE_AUDIO_KEY, '/v', 'DefaultOutput', '/t', 'REG_SZ', '/d', ids['ariettaA'], '/f')
        time.sleep(1.5)
        player.key(b' ')
        time.sleep(3.0)
        player.key(b'q')
        code = player.finish(30)
        a, b = rec_a.stop(), rec_b.stop()
        t.expect(code == 0, 'exit code %s' % code)
        t.expect(player.said("Windows' default output is now Speakers (Out: ariettaB); the music goes on there"), 'the move is not said: %s' % player.lines[-4:])
        t.expect(player.said("Windows' default output is now Speakers (Out: ariettaA); the music goes on there"), 'the move back is not said: %s' % player.lines[-4:])
        t.notes += [line for line in player.lines if line.startswith('output:')][:3]
        first, strange_a = counter_segments(a)
        second, strange_b = counter_segments(b)
        if not t.expect(len(first) == 2 and len(second) == 1, 'pieces: %d in the first device, %d in the second' % (len(first), len(second))):
            t.note('first: ' + ', '.join('%d..%d' % (g[0], g[1]) for g in first) + '; second: ' + ', '.join('%d..%d' % (g[0], g[1]) for g in second))
            return
        t.expect(first[0][0] == 1, 'the first device does not begin with the first sample')
        t.expect(strange_a <= 2 * FADE and strange_b <= 2 * FADE, '%d and %d recorded frames are not samples of the file' % (strange_a, strange_b))
        # What faded out on one device comes again on the next, fading in: nothing lost.
        gap = second[0][0] - first[0][1] - 1
        t.expect(0 <= gap <= FADE, 'between the first device and the second %d samples are not there exactly' % gap)
        back = first[1][0] - second[0][1] - 1
        t.expect(0 <= back <= FADE, 'between the second device and the first again %d samples are not there exactly' % back)
        out_run, _ = faded_runs(a, first[0][3], first[1][2])
        _, in_run = faded_runs(b, -1, second[0][2])
        t.expect(len(out_run) > 100 and len(in_run) > 100, 'no fade: %d frames out, %d in' % (len(out_run), len(in_run)))
        t.note('the first device to sample %d (%.2f s), the second from %d to %d, the first again from %d; fades of %d and %d frames'
               % (first[0][1], first[0][1] / 48000, second[0][0], second[0][1], first[1][0], len(out_run), len(in_run)))
    finally:
        wine_reg(inst, exe, env, 'delete', WINE_AUDIO_KEY, '/v', 'DefaultOutput', '/f')
        wine_reg(inst, exe, env, 'delete', WINE_AUDIO_KEY, '/v', 'ALSAOutputDevices', '/f')
        for node in sinks.values():
            inst.remove_sink(node)


@windows_scenario
def wasapi_dop_is_refused_on_what_is_no_sound_device(t, inst, exe, files):
    """Windows: DoP is not sent where the device does not say it is hardware, nor through the engine"""
    text, code, direct = wasapi_outputs(inst, exe)
    if not t.expect(direct, 'no output to have alone is listed'):
        return
    for args, why in ((['--direct', direct[0]], 'is not a sound device'), ([], 'needs the device to itself')):
        rec = Recorder(inst, DOP_RATE)
        player = Player(inst, exe, args + ['--dsd', 'dop', files['rand6']])
        code = player.finish(90)
        runs = dop_runs(rec.stop(), files['rand6_audio'])
        t.expect(code == 1, 'exit code %s, expected 1 (%s)' % (code, ' '.join(args) or 'shared'))
        t.expect(player.said(why), 'the reason "%s" is not given: %s' % (why, player.lines[-2:]))
        t.expect(all(run['kind'] == 'zero' for run in runs), 'something other than silence reached the sink')


@windows_scenario
def wasapi_dop_is_bit_exact(t, inst, exe, files):
    """Windows, exclusive: DoP carries every DSD byte, markers alternate, DSD silence before and after"""
    text, code, direct = wasapi_outputs(inst, exe)
    if not t.expect(direct, 'no output to have alone is listed'):
        return
    source = files['rand6_audio']
    rec = Recorder(inst, DOP_RATE)
    player = Player(inst, exe, ['--direct', direct[0], '--dsd', 'dop', files['rand6']], trust_virtual=True)
    code = player.finish(90)
    runs = dop_runs(rec.stop(), source)
    t.notes += describe_runs(runs)
    t.expect(code == 0, 'exit code %s' % code)
    t.expect(player.said('DSD over PCM (DoP, 176.4 kHz)'), 'the path line does not name DoP')
    dop = [run for run in runs if run['kind'] == 'dop']
    t.expect(all(run['kind'] != 'other' for run in runs), 'the sink received something that is neither silence nor DoP')
    if not t.expect(len(dop) == 1, '%d runs of DoP words, expected 1' % len(dop)):
        return
    run = dop[0]
    t.expect(run['marker_faults'] == 0, '%d marker faults' % run['marker_faults'])
    parts = run['parts']
    if t.expect([p[0] for p in parts] == ['idle', 'source', 'idle'], 'the DoP run is not silence, the file, silence: %s' % [p[0] for p in parts]):
        t.expect(parts[1][1] == 0 and parts[1][2] == len(source), 'file bytes %d..%d of %d arrived' % (parts[1][1], parts[1][2], len(source)))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('player', nargs='?', default='build/arietta-play', help='the arietta-play to test')
    parser.add_argument('-k', metavar='WORD', help='run only the tests whose name contains WORD, or one of several WORDS,WORDS (some tests build on the one before)')
    parser.add_argument('-v', action='store_true', help='show details of passed tests too')
    parser.add_argument('--keep', action='store_true', help='keep the working directory (logs of the private sound system)')
    parser.add_argument('--load', action='store_true', help='run the tests under load instead (makes the machine slow)')
    parser.add_argument('--wine', nargs=2, metavar=('BUILD', 'ROOT'),
                        help='test the Windows output instead: arietta-play of the Windows build BUILD (libraries in ROOT) under Wine')
    parser.add_argument('--native-build', help='Linux build with the ALSA stand-in and reference (default: player directory, or build for --wine)')
    args = parser.parse_args()
    exe = os.path.abspath(args.player)
    if args.wine:
        if not os.path.exists(os.path.join(args.wine[0], 'arietta-play.exe')):
            sys.exit('no arietta-play.exe in ' + args.wine[0])
    elif not os.access(exe, os.X_OK):
        sys.exit('no player at ' + exe)
    missing = [tool for tool in TOOLS if not shutil.which(tool)]
    if missing:
        sys.exit('needs ' + ', '.join(missing))

    work = tempfile.mkdtemp(prefix='arietta-pwtest-')
    inst = Instance(work)
    failed = 0
    try:
        files = {name: os.path.join(work, name + ext) for name, ext in
                 (('count6', '.wav'), ('count30', '.wav'), ('tones', '.wav'), ('quiet', '.wav'), ('rand6', '.dff'), ('rand20', '.dff'),
                  ('mono3', '.wav'), ('six3', '.wav'), ('low', '.wav'), ('tones6', '.wav'))}
        write_channel_tones_wav(files['tones6'], 5, (500.0, 700.0, 1100.0, 60.0, 1700.0, 2300.0), mask=0x60F)
        write_tone_wav(files['low'], 30, rate=48000, tones=(220.0,), amplitude=0.5)
        files['mono3_frames'] = write_channels_wav(files['mono3'], 3, 1)
        files['six3_frames'] = write_channels_wav(files['six3'], 3, 6, mask=0x60F)     # FL FR FC LFE SL SR
        write_tone_wav(files['tones'], 6)
        write_tone_wav(files['quiet'], 7, tones=(1000.0,), amplitude=1e-5)   # -100 dB: a third of a 16-bit step
        files['count6_frames'] = write_counter_wav(files['count6'], 6)
        files['count30_frames'] = write_counter_wav(files['count30'], 30)
        files['rand6_audio'] = write_random_dff(files['rand6'], 6, 1234)
        files['rand20_audio'] = write_random_dff(files['rand20'], 20, 99)
        inst.start()
        files['native_build'] = os.path.abspath(args.native_build or ('build' if args.wine else os.path.dirname(exe)))
        if args.wine:
            exe = wine_player(work, os.path.abspath(args.wine[0]), os.path.abspath(args.wine[1]), inst.env['PIPEWIRE_RUNTIME_DIR'])
        for fn in (WINDOWS_SCENARIOS if args.wine else LOAD_SCENARIOS if args.load else SCENARIOS):
            if args.k and not any(word in fn.__name__ for word in args.k.split(',')):
                continue
            t = Test()
            try:
                fn(t, inst, exe, files)
            except Exception as error:             # a broken test is a failed test
                t.failures.append('the test itself broke: %r' % (error,))
            print('%s  %-40s %s' % ('FAIL' if t.failures else 'ok  ', fn.__name__, fn.__doc__.strip()), flush=True)
            for line in t.failures:
                print('        ' + line)
            if t.failures or args.v:
                for line in t.notes:
                    print('          ' + line)
            failed += bool(t.failures)
            time.sleep(0.5)
    finally:
        inst.stop()
        if args.keep:
            print('kept: ' + work)
        else:
            shutil.rmtree(work, ignore_errors=True)
    print('%d failed' % failed if failed else 'all passed')
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
