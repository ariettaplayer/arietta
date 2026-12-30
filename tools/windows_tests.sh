#!/bin/bash
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Runs a program of a Windows build of Arietta under Wine, kept away from the desktop:
#   tools/windows_tests.sh BUILD ROOT [PROGRAM [ARGUMENTS...]]     (PROGRAM: arietta-tests by default)
# BUILD: the Windows build folder; ROOT: the libraries' folder (tools/msys2_fetch.py).
# Wine gets a home and a prefix of its own under BUILD/wine (made the first time), no screen (no
# window or dialog can come up), no sound, and no menu entries (Wine's menu builder, which writes
# into the desktop's menus, is switched off).
# No sound: Wine's list of sound drivers is empty in the prefix's registry (since Wine 9 they are
# part of its audio module, so switching their DLLs off does nothing), ALSA gets a configuration
# that names no device, and PulseAudio a server that is not there. Nothing can reach a device.
# No optical drive either: the program runs under bubblewrap with every /dev/sr* and /dev/cdrom*
# replaced by /dev/null (links to them lead there), and without the system bus, from which Wine learns of drives (udisks)
# and would give them letters; so no test can read a disc in this computer's drive.
# ARIETTA_WINE_PIPEWIRE=RUNTIME_DIR is for tests of the Windows output only: Wine's ALSA driver,
# in a prefix of its own (BUILD/wine-audio), gets a configuration that names one device, PipeWire's
# ALSA plugin, which speaks to the PipeWire at RUNTIME_DIR (tests/pw_integration.py --wine gives
# it the private sound system's); and the program runs where /dev/snd is empty (bubblewrap), so
# no sound card of the computer can be reached whatever the configuration says. (Wine's PulseAudio
# driver has no exclusive mode; its ALSA driver has.)
# ARIETTA_WINE_ALSA_DEVICES="NAME=NODE ..." adds devices beside it, each PipeWire's ALSA plugin
# to one node of that system (the test lists them for Wine in its registry: ALSAOutputDevices).
# ARIETTA_WINE_S32=DIR or ARIETTA_WINE_S24=DIR selects a separate prefix for WASAPI tests.
# DIR contains the stand-in ALSA plugin and receives its S32_LE or S24_3LE recording at 96 kHz.
# ARIETTA_WINE_ASIO=FILE gives the stand-in ASIO driver its settings. Only the wine-asio
# prefix registers the test DLL. Wine's own sound drivers stay disabled there.
# A PROGRAM given as a path (with a slash in it) is run as it is, without ROOT's libraries on the
# search path: so a folder made by tools/windows_package.py is tried with only what it brings.
# PROGRAM --builtin COMMAND ARGS runs one of Wine's own (reg) in the same prefix and sandbox, and
# leaves Wine's background processes running: a test changes the registry under a program that
# plays meanwhile.
# GTEST_TOTAL_SHARDS and GTEST_SHARD_INDEX reach the program: a suite in parts beside each other, each in a
# BUILD folder of its own (one program at a time in a prefix).
# ARIETTA_WINE_QT_LOG=1 lets the app's own complaints through (a program with a window sends
# them to the debugger otherwise).
set -eu
build=$(realpath "$1")
root=$(realpath "$2")
shift 2
program=${1:-arietta-tests}
[ $# -gt 0 ] && shift
dos() { printf 'Z:%s' "$(printf '%s' "$1" | tr / '\\')"; }
libraries="$(dos /usr/x86_64-w64-mingw32/bin);$(dos "$root/ucrt64/bin")"
builtin=""
case "$program" in
  --builtin) exe=$1; shift; libraries=""; builtin=1 ;;
  */*) exe=$(realpath "$program"); libraries="" ;;
  *) exe="$build/$program.exe" ;;
esac
qt_log=${ARIETTA_WINE_QT_LOG:+1}
pipewire=${ARIETTA_WINE_PIPEWIRE:-}
capture=${ARIETTA_WINE_S24:-${ARIETTA_WINE_S32:-}}
asio=${ARIETTA_WINE_ASIO:-}
command -v bwrap >/dev/null || { echo "bubblewrap (bwrap) is needed, to keep the computer's optical drives (and sound cards) out of reach" >&2; exit 1; }
sandbox=(bwrap --dev-bind / / --die-with-parent)
for d in /dev/sr* /dev/cdrom* /dev/dvd*; do
  [ -e "$d" ] && [ ! -L "$d" ] && sandbox+=(--ro-bind /dev/null "$d")   # a link leads to one of them
done
if [ -n "$asio" ]; then
  [ -f "$build/fake_asio_driver.dll" ] || { echo "Build fake_asio_driver in $build first" >&2; exit 1; }
  place="$build/wine-asio"; drivers=""; pipewire=""; capture=""
  sandbox+=(--tmpfs /dev/snd)
elif [ -n "$capture" ]; then
  place="$build/wine-s32"; format=S32_LE; drivers=alsa
  if [ -n "${ARIETTA_WINE_S24:-}" ]; then place="$build/wine-s24"; format=S24_3LE; fi
  sandbox+=(--tmpfs /dev/snd)
  pipewire="$place/runtime/no-pipewire"
elif [ -n "$pipewire" ]; then
  place="$build/wine-audio"; drivers=alsa
  sandbox+=(--tmpfs /dev/snd)
  plugin=""
  for d in /usr/lib/alsa-lib /usr/lib64/alsa-lib /usr/lib/x86_64-linux-gnu/alsa-lib; do
    [ -e "$d/libasound_module_pcm_pipewire.so" ] && plugin=$d && break
  done
  [ -n "$plugin" ] || { echo "PipeWire's ALSA plugin is not installed" >&2; exit 1; }
else
  place="$build/wine"; drivers=""
fi
mkdir -p "$place/home" "$place/runtime"
chmod 700 "$place/runtime"
if [ -n "$capture" ]; then
  cat > "$place/alsa.conf" <<CONF
pcm_type.arietta_fake { lib "$capture/libasound_module_pcm_arietta_fake.so" }
pcm.!default { type arietta_fake rates [ 96000 ] formats [ $format ] record "$capture/wasapi.raw" }
CONF
elif [ -n "$pipewire" ]; then
  cat > "$place/alsa.conf" <<CONF
pcm_type.pipewire { lib "$plugin/libasound_module_pcm_pipewire.so" }
ctl_type.pipewire { lib "$plugin/libasound_module_ctl_pipewire.so" }
pcm.!default { type pipewire hint { show on description "PipeWire (the test's own)" } }
ctl.!default { type pipewire }
CONF
  for d in ${ARIETTA_WINE_ALSA_DEVICES:-}; do
    printf 'pcm.%s { type pipewire playback_node "%s" }\n' "${d%%=*}" "${d#*=}" >> "$place/alsa.conf"
  done
else
  : > "$place/alsa.conf"
fi
wine_env() {
  env -i PATH=/usr/bin:/bin HOME="$place/home" \
    XDG_RUNTIME_DIR="$place/runtime" XDG_DATA_HOME="$place/home/data" XDG_CONFIG_HOME="$place/home/config" XDG_CACHE_HOME="$place/home/cache" \
    WINEPREFIX="$place/prefix" WINEARCH=win64 WINEDEBUG=-all \
    WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d;winepulse.drv,winealsa.drv,wineoss.drv,winecoreaudio.drv=d" \
    ALSA_CONFIG_PATH="$place/alsa.conf" PULSE_SERVER=none PULSE_RUNTIME_PATH="$place/runtime/pulse" \
    DBUS_SYSTEM_BUS_ADDRESS="unix:path=$place/runtime/no-system-bus" \
    ${pipewire:+PIPEWIRE_RUNTIME_DIR="$pipewire"} \
    LANG=C.UTF-8 "${sandbox[@]}" env "$@"
}
# The prefix's list of sound drivers, set before anything runs in it (and again if it is not what it should be).
if [ "$(cat "$place/drivers" 2>/dev/null || echo unset)" != "drivers=$drivers" ]; then
  wine_env wine reg add 'HKCU\Software\Wine\Drivers' /v Audio /t REG_SZ /d "$drivers" /f >/dev/null 2>&1
  wine_env wineserver -w
  echo "drivers=$drivers" > "$place/drivers"
fi
if [ -z "$builtin" ]; then
  # One program at a time in a prefix: the first to end takes Wine's background processes with it,
  # and with them every other program there, which then ends in the middle, without a word and with 0
  # (a run of the app's tests on 2026-12-23, and most likely one of 2026-12-16).
  exec 9> "$place/lock"
  flock 9
fi
if [ -n "$builtin" ]; then
  wine_env wine "$exe" "$@"
  exit $?
fi
# Wine's own background processes end with the program (they would hold its output open).
trap 'env -i PATH=/usr/bin:/bin WINEPREFIX="$place/prefix" wineserver -k 2>/dev/null || true' EXIT
if [ -n "$asio" ]; then
  # Same COM class as tests/test_asio.cpp. Refresh the DLL path if the build moved.
  clsid='{3F2E2F77-DD7F-4FF0-BA7F-6563E036D3E7}'
  server="HKLM\\SOFTWARE\\Classes\\CLSID\\$clsid\\InprocServer32"
  driver="HKLM\\SOFTWARE\\ASIO\\Arietta's stand-in"
  wine_env wine reg add "$server" /ve /d "$(dos "$build/fake_asio_driver.dll")" /f >/dev/null
  wine_env wine reg add "$server" /v ThreadingModel /d Apartment /f >/dev/null
  wine_env wine reg add "$driver" /v CLSID /d "$clsid" /f >/dev/null
  wine_env wine reg add "$driver" /v Description /d "Arietta's stand-in" /f >/dev/null
fi
wine_env WINEPATH="$libraries" ${GTEST_TOTAL_SHARDS:+GTEST_TOTAL_SHARDS=$GTEST_TOTAL_SHARDS GTEST_SHARD_INDEX=$GTEST_SHARD_INDEX} ${qt_log:+QT_FORCE_STDERR_LOGGING=1} ${ARIETTA_WASAPI_DEBUG:+ARIETTA_WASAPI_DEBUG=1} \
  ${ARIETTA_PLAYER_LOG:+ARIETTA_PLAYER_LOG="$(dos "$ARIETTA_PLAYER_LOG")"} \
  ${asio:+ARIETTA_FAKE_ASIO="$(dos "$asio")"} \
  ${ARIETTA_WASAPI_FAULT:+ARIETTA_WASAPI_FAULT="$ARIETTA_WASAPI_FAULT"} \
  ${ARIETTA_DOP_TRUST_VIRTUAL:+ARIETTA_DOP_TRUST_VIRTUAL=$ARIETTA_DOP_TRUST_VIRTUAL} \
  wine "$exe" "$@"
