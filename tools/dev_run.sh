#!/bin/bash
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Runs a command, as a rule a development build of the app, with everything through which it
# could reach the Arietta you use yourself pointed at a scratch folder: the library, the queue
# kept between starts, the lock and the socket of the running app, the cache; and with no
# session bus and no screen, so that it is neither a media player on your desktop nor a window;
# and no optical drive unless ARIETTA_CD_DRIVES names one (a disc being played must not be read
# by a second program).
#
#   tools/dev_run.sh SCRATCH_DIR build/arietta --silent --quit-after 10
#   tools/dev_run.sh SCRATCH_DIR build/arietta --what
#
# With --hidden-screen in front, the command gets a screen that nobody sees (Xvfb, a display
# server that draws into memory) and draws on it the way a window is drawn, through OpenGL
# worked out by the processor: for pictures of what a graphics card would draw.
#
#   tools/dev_run.sh --hidden-screen SCRATCH_DIR build/arietta --shot out.png --page visuals ...
#
# The app starts itself for files, --play, --play-pause and --show when none runs, so any
# hand-typed line with the program's name in it may be a start of the app. This makes such a
# line harmless whatever is missing from it.
set -eu
hidden_screen=no
if [ "${1:-}" = "--hidden-screen" ]; then
	hidden_screen=yes
	shift
fi
if [ $# -lt 2 ]; then
	echo "usage: $0 [--hidden-screen] SCRATCH_DIR command [arguments...]" >&2
	exit 2
fi
scratch=$(realpath -- "$1")
shift
if [ ! -d "$scratch" ]; then
	echo "$0: no such folder: $scratch" >&2
	exit 2
fi
case "$scratch" in
	"$HOME"/.local/* | "$HOME"/.cache | "$HOME"/.cache/* | "$HOME"/.config/* | "$HOME" | /)
		echo "$0: $scratch is not a scratch folder" >&2
		exit 2
		;;
esac
mkdir -p -m 700 "$scratch/run"
export XDG_RUNTIME_DIR="$scratch/run" XDG_STATE_HOME="$scratch/state" XDG_CACHE_HOME="$scratch/cache" XDG_DATA_HOME="$scratch/data"
export ARIETTA_LIBRARY="$scratch/library.db"
# Other players' records are looked for there, not in the real home folder.
export ARIETTA_OTHER_PLAYERS_HOME="${ARIETTA_OTHER_PLAYERS_HOME-$scratch/home}"
# No optical drive unless one is named: a disc the listener plays must not be read by a second
# program (the drive goes back and forth and the music stops).
export ARIETTA_CD_DRIVES="${ARIETTA_CD_DRIVES-}"
export QT_QPA_PLATFORM=offscreen QT_FORCE_STDERR_LOGGING=1
unset DBUS_SESSION_BUS_ADDRESS XDG_ACTIVATION_TOKEN WAYLAND_DISPLAY DISPLAY
if [ "$hidden_screen" = yes ]; then
	# A display server of the command's own, with its own key file, gone when the command ends.
	# The graphics are Mesa's, worked out by the processor, whatever card the computer has.
	export QT_QPA_PLATFORM=xcb QSG_RHI_BACKEND=opengl ARIETTA_SHOT_CARD=1
	export LIBGL_ALWAYS_SOFTWARE=1 __GLX_VENDOR_LIBRARY_NAME=mesa
	exec xvfb-run -a -s "-screen 0 1920x1200x24 -nolisten tcp" "$@"
fi
exec "$@"
