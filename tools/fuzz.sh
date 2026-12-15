#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Fuzzes Arietta's readers and parsers with libFuzzer (fuzz/README.md).
#   tools/fuzz.sh BUILD [SECONDS] [TARGET...]
# BUILD is a build folder of its own (made with clang if it is not there). Each target runs for
# SECONDS (default 300) at the lowest priority, in JOBS processes (default 2); what makes one
# crash, hang or eat memory is kept in BUILD/found/TARGET/, the inputs it found worth keeping in
# BUILD/corpus/TARGET/. Without targets: all of them.
set -euo pipefail
build=${1:?usage: tools/fuzz.sh BUILD [SECONDS] [TARGET...]}
seconds=${2:-300}
shift $(( $# >= 2 ? 2 : 1 ))
here=$(cd "$(dirname "$0")/.." && pwd)
jobs=${JOBS:-2}

if [ ! -f "$build/build.ninja" ]; then
  flags="-fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined -g -O1"
  CC=clang CXX=clang++ cmake -S "$here" -B "$build" -G Ninja -DARIETTA_FUZZ=ON -DARIETTA_APP=OFF -DARIETTA_TESTS=OFF \
    -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_FLAGS="$flags" -DCMAKE_C_FLAGS="$flags" >/dev/null
fi
if ! nice -n 19 ninja -C "$build" > "$build/last-build.log" 2>&1; then
  grep -E "error|FAILED" -A3 "$build/last-build.log" | head -40 >&2
  echo "the fuzz targets did not build: $build/last-build.log" >&2
  exit 1
fi
[ -d "$build/corpus" ] || ASAN_OPTIONS=detect_leaks=0 "$build/fuzz/fuzz-seeds" "$build/corpus" >/dev/null

targets=("$@")
if [ ${#targets[@]} -eq 0 ]; then
  for f in "$build"/fuzz/fuzz-*; do
    name=$(basename "$f"); name=${name#fuzz-}
    [ "$name" = seeds ] || targets+=("$name")
  done
fi

for t in "${targets[@]}"; do
  mkdir -p "$build/found/$t" "$build/corpus/$t"
  # Texts get room for long inputs: some faults only show in a long one (work that grows with the square of the length).
  case $t in http|xml|cue|m3u|radio|lyrics|eq|text_in|query) len=(-max_len=65536) ;; *) len=() ;; esac
  echo "== $t ($seconds s)"
  # A single allocation above 256 MB is a fault, as a crash is: otherwise a size read from the
  # input and believed is seen only where it passes the 2 GiB of all the target's memory, and
  # one of a few hundred megabytes goes by. No input of the corpora of 2026-12-12 comes near it.
  # Workers of their own (libFuzzer's -fork mode trips over itself at its end); one that stops
  # at a fault (kept in found/) begins again for the time that is left.
  end=$(( $(date +%s) + seconds ))
  : > "$build/found/$t.log"
  for ((w = 0; w < jobs; ++w)); do
    (
      while left=$(( end - $(date +%s) )); [ "$left" -gt 2 ]; do
        nice -n 19 "$build/fuzz/fuzz-$t" "${len[@]}" -max_total_time="$left" -timeout=10 -rss_limit_mb=2048 -malloc_limit_mb=256 -print_final_stats=1 \
          -artifact_prefix="$build/found/$t/" "$build/corpus/$t" >> "$build/found/$t.$w.log" 2>&1 || true
      done
    ) &
  done
  wait
  cat "$build/found/$t".*.log >> "$build/found/$t.log" && rm -f "$build/found/$t".*.log
  grep -E "stat::number_of_executed_units|cov: [0-9]+ ft" "$build/found/$t.log" | tail -2 | tr '\n' ' '; echo
  found=$(find "$build/found/$t" -type f | wc -l)
  [ "$found" -eq 0 ] || echo "   $found input(s) kept in $build/found/$t/"
done
