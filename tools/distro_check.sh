#!/bin/bash
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds Arietta and runs its tests in a container of a Linux distribution, with that
# distribution's own compiler and libraries, so that "it builds there" is known and not read off
# version numbers:
#   tools/distro_check.sh DISTRO [WORK]
#     DISTRO: debian-13, ubuntu-26.04, fedora-44, or debian-13-arm64 (64-bit ARM, see below)
#     WORK:   build folders and logs, a folder per distribution (default /var/tmp/arietta-distro)
# What is built is what is committed, with any changes to tracked files not committed yet (git
# stash create, which changes nothing), never untracked files. The image with
# the distribution's packages is made once with podman (rootless) and kept as arietta-check:DISTRO;
# it is made anew when the list of packages in this script changes (delete it to have the same
# packages fetched anew). Only making the image uses the network: the build
# and the tests run without one (loopback only), without any sound device, on a session bus of
# their own (dbus-run-session). ARIETTA_TEST_INTEGRATION=1 also runs tests/pw_integration.py in
# the container (a PipeWire of its own, as always). JOBS: parallel compile jobs (default 6).
# ARIETTA_NO_WARNINGS=1 fails the check on any compiler warning but GCC 14's false
# -Wstringop-overflow inside libstdc++'s own headers, the cross compiler's too (which GCC 15 and 16
# do not give).
# debian-13-arm64: Debian's cross compiler for aarch64 and the ARM builds of the libraries;
# QEMU in user mode runs the tests (and the helper programs they start, through small scripts,
# since starting an ARM program directly would need binfmt_misc, which takes root to set up).
# Tests of speed are skipped there (ARIETTA_TEST_EMULATED: QEMU is several times slower than ARM hardware).
set -eu
distro=${1:?usage: tools/distro_check.sh DISTRO [WORK]}
work=${2:-/var/tmp/arietta-distro}
jobs=${JOBS:-6}
here=$(cd "$(dirname "$0")/.." && pwd)
image="arietta-check:$distro"

debian_like() {   # $1: base image
	cat <<EOF
FROM $1
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \\
    build-essential cmake ninja-build pkg-config git python3 ca-certificates dbus systemd \\
    libpipewire-0.3-dev libasound2-dev libsystemd-dev libavformat-dev libavcodec-dev libavutil-dev \\
    libtag-dev libsqlite3-dev libuchardet-dev libgtest-dev libcdio-dev libgme-dev librubberband-dev libssl-dev \\
    qt6-base-dev qt6-base-private-dev qt6-declarative-dev qt6-declarative-dev-tools qt6-svg-dev qt6-svg-plugins qt6-shadertools-dev \\
    qt6-tools-dev qt6-l10n-tools \\
    qml6-module-qtquick qml6-module-qtquick-controls qml6-module-qtquick-layouts qml6-module-qtquick-window \\
    qml6-module-qtquick-dialogs qml6-module-qtquick-effects qml6-module-qtquick-shapes qml6-module-qtquick-templates qml6-module-qtqml-workerscript \\
    pipewire pipewire-bin pipewire-alsa pipewire-pulse libasound2-plugins wireplumber \\
    ffmpeg locales \\
 && localedef -i de_DE -f UTF-8 de_DE.UTF-8 && rm -rf /var/lib/apt/lists/*
EOF
}

case "$distro" in
	debian-13) containerfile=$(debian_like docker.io/library/debian:13) ;;
	ubuntu-26.04) containerfile=$(debian_like docker.io/library/ubuntu:26.04) ;;
	fedora-44)
		containerfile=$(cat <<'EOF'
FROM registry.fedoraproject.org/fedora:44
RUN dnf install -y --setopt=install_weak_deps=False \
    gcc-c++ cmake ninja-build pkgconf-pkg-config git-core python3 dbus-daemon dbus-tools systemd \
    pipewire-devel alsa-lib-devel systemd-devel ffmpeg-free-devel \
    taglib-devel sqlite-devel uchardet-devel gtest-devel libcdio-devel game-music-emu-devel rubberband-devel openssl-devel \
    qt6-qtbase-devel qt6-qtbase-private-devel qt6-qtdeclarative-devel qt6-qtsvg-devel qt6-qtshadertools-devel \
    qt6-qttools-devel qt6-linguist \
    pipewire pipewire-utils pipewire-alsa pipewire-pulseaudio alsa-plugins-pulseaudio wireplumber \
    ffmpeg-free glibc-langpack-de \
 && dnf clean all
EOF
)
		;;
	debian-13-arm64)
		containerfile=$(cat <<'EOF'
FROM docker.io/library/debian:13
ENV DEBIAN_FRONTEND=noninteractive
RUN dpkg --add-architecture arm64 && apt-get update && apt-get install -y --no-install-recommends \
    crossbuild-essential-arm64 cmake ninja-build pkg-config git python3 ca-certificates dbus qemu-user \
    libpipewire-0.3-dev:arm64 libasound2-dev:arm64 libsystemd-dev:arm64 libavformat-dev:arm64 libavcodec-dev:arm64 \
    libavutil-dev:arm64 libtag-dev:arm64 libsqlite3-dev:arm64 libuchardet-dev:arm64 libgtest-dev:arm64 \
    libcdio-dev:arm64 libgme-dev:arm64 librubberband-dev:arm64 libssl-dev:arm64 \
 && rm -rf /var/lib/apt/lists/*
ENV PKG_CONFIG_LIBDIR=/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig
EOF
)
		;;
	*) echo "unknown distribution: $distro (debian-13, ubuntu-26.04, fedora-44, debian-13-arm64)" >&2; exit 2 ;;
esac

# The image is made anew when the list of packages above has changed since it was made (its
# label holds a checksum of that list).
packages=$(printf '%s\n' "$containerfile" | sha256sum | cut -c1-16)
if podman image exists "$image" && [ "$(podman image inspect --format '{{index .Labels "arietta.packages"}}' "$image" 2>/dev/null)" != "$packages" ]; then
	echo "== the packages for $distro have changed: $image is made anew"
	podman rmi -f "$image" >/dev/null
fi
if ! podman image exists "$image"; then
	echo "== making $image (the distribution's packages)"
	printf '%s\n' "$containerfile" | nice podman build -q --label "arietta.packages=$packages" -t "$image" -f - "$here/tools" >/dev/null
fi

place="$work/$distro"
rm -rf "$place/src" "$place/build"
mkdir -p "$place/src" "$place/build"
tree=$(git -C "$here" stash create)
commit=$(git -C "$here" rev-parse --short HEAD)${tree:+ with changes not committed}
git -C "$here" archive "${tree:-HEAD}" | tar -x -C "$place/src"

cat > "$place/run.sh" <<'EOF'
#!/bin/bash
# Runs inside the container: /src is the source, /build the build folder.
set -u
cd /build
mkdir -p /build/home
extra=()
if [ "$DISTRO" = debian-13-arm64 ]; then
	cat > /build/aarch64.cmake <<'TOOLCHAIN'
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)
set(CMAKE_CROSSCOMPILING_EMULATOR /usr/bin/qemu-aarch64)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
TOOLCHAIN
	extra=(-DCMAKE_TOOLCHAIN_FILE=/build/aarch64.cmake)
fi
step() { echo "== $*"; }
step "configure"
cmake -S /src -B /build -G Ninja "${extra[@]}" > configure.log 2>&1 || { tail -30 configure.log; echo "RESULT configure FAILED"; exit 1; }
grep -E "^-- (The CXX compiler|Arietta|Found|Checking for module|  Found)" configure.log | head -30
step "build"
nice ninja -k 0 -j"$JOBS" > build.log 2>&1 || { grep -E "error:|Error " build.log | sort -u | head -40; echo "RESULT build FAILED"; exit 1; }
grep -c "warning:" build.log | sed 's/^/compiler warnings: /'
if [ "${NO_WARNINGS:-}" = 1 ] && grep "warning:" build.log | grep -v -E "^/usr/([a-z0-9_]+-linux-gnu/)?include/c\+\+/[0-9]+/[^ ]*: warning: .*\[-Wstringop-overflow=\]\$" | grep -q .; then
	grep "warning:" -A3 build.log | head -40
	echo "RESULT warnings"
	exit 1
fi
ls /build | grep -E "^arietta" | tr '\n' ' '; echo
run=()
if [ "$DISTRO" = debian-13-arm64 ]; then
	file /build/arietta-play 2>/dev/null || true
	# The helpers the tests start: ARM programs, started through QEMU by a script of the same name.
	for helper in arietta-probe arietta-test-probe arietta-play arietta-library; do
		[ -f "/build/$helper" ] || continue
		mv "/build/$helper" "/build/$helper.arm64"
		printf '#!/bin/sh\nexec /usr/bin/qemu-aarch64 /build/%s.arm64 "$@"\n' "$helper" > "/build/$helper"
		chmod +x "/build/$helper"
	done
	# Under QEMU, /proc/self/exe names QEMU, not the test program, so a helper is not found beside
	# the program and is looked for on the search path instead (on ARM hardware it is found).
	export PATH=/build:$PATH
	export ARIETTA_TEST_EMULATED=1         # tests of speed are skipped
	run=(/usr/bin/qemu-aarch64)
fi
status=0
# What a test that failed said, from its start to its end (the logs stay in the container's
# build folder, which CI does not keep), sixty lines a test at most.
said_by_failures() {
	awk '/^\[ RUN      \]/ { n = 0; keep = 1 }
	     keep && n < 60 { block[n++] = $0 }
	     /^\[       OK \]|^\[  SKIPPED \]/ { keep = 0 }
	     /^\[  FAILED  \] [A-Za-z].*\(/ { if (keep) { print "--- what it said:"; for (i = 0; i < n; ++i) print block[i] } keep = 0 }' "$1"
}
if [ "$DISTRO" != debian-13-arm64 ]; then
	step "tests/profile_backup.py"
	python3 -I /src/tests/profile_backup.py ./arietta-library > backup.log 2>&1 || { status=1; tail -40 backup.log; }
	tail -1 backup.log
fi
step "arietta-tests"
dbus-run-session -- "${run[@]}" ./arietta-tests > tests.log 2>&1 || status=1
grep -aE "^\[  (PASSED|FAILED|SKIPPED) |^\[  FAILED  \] [A-Za-z]|tests ran" tests.log
said_by_failures tests.log
if [ -x ./arietta-app-tests ]; then
	step "arietta-app-tests"
	QT_QPA_PLATFORM=offscreen dbus-run-session -- ./arietta-app-tests > app-tests.log 2>&1 || status=1
	grep -aE "^\[  (PASSED|FAILED|SKIPPED) |^\[  FAILED  \] [A-Za-z]|tests ran" app-tests.log
	said_by_failures app-tests.log
fi
if [ "${INTEGRATION:-}" = 1 ] && [ "$DISTRO" != debian-13-arm64 ]; then
	step "tests/pw_integration.py"
	dbus-run-session -- python3 -I /src/tests/pw_integration.py ./arietta-play > integration.log 2>&1 || status=1
	tail -5 integration.log
fi
[ $status = 0 ] && echo "RESULT passed" || echo "RESULT failed"
exit $status
EOF
chmod +x "$place/run.sh"

echo "== $distro, commit $commit, in $place"
nice podman run --rm --network none --userns keep-id \
	-e DISTRO="$distro" -e JOBS="$jobs" -e INTEGRATION="${ARIETTA_TEST_INTEGRATION:-}" -e NO_WARNINGS="${ARIETTA_NO_WARNINGS:-}" -e HOME=/build/home \
	-v "$place/src:/src:ro,Z" -v "$place/build:/build:Z" -v "$place/run.sh:/run.sh:ro,Z" \
	"$image" /run.sh 2>&1 | tee "$place/summary.log"
exit "${PIPESTATUS[0]}"
