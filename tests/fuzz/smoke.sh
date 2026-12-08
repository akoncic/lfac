#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
# A short run of every fuzz target.
#
#   tests/fuzz/smoke.sh <build-dir> [seconds-per-target] [work-dir]
#
# <build-dir> is a tree configured with LFAC_FUZZ=ON, for example
# build/fuzz. Seeds come from tests/gen/fuzzseeds.py. Each target's corpus
# and any crash file it leaves are kept under <work-dir>, default
# <build-dir>/fuzz-work. Exits non-zero if any target reports a crash, a
# leak or a sanitizer error.
set -u
build=${1:?usage: smoke.sh <build-dir> [seconds] [work-dir]}
seconds=${2:-60}
work=${3:-$build/fuzz-work}
here=$(cd "$(dirname "$0")" && pwd)
python=${LFAC_GEN_PYTHON:-$here/../../.venv/bin/python}

mkdir -p "$work/seeds" || exit 3
# Absolute, because the seed script runs from another directory.
work=$(cd "$work" && pwd)
build=$(cd "$build" && pwd)
(cd "$here/../gen" && "$python" fuzzseeds.py --write "$work/seeds") || exit 3

# No allocation stacks in ASan reports, as in the nightly run: recording
# them makes memory grow for as long as a target runs (README.md, "Memory").
# Set ASAN_OPTIONS yourself to get them back.
ASAN_OPTIONS=${ASAN_OPTIONS:-malloc_context_size=0}
export ASAN_OPTIONS

failed=0
pids=""
for t in header meta nav text_dirs chunk_streams footer; do
    mkdir -p "$work/corpus/$t" "$work/crashes/$t"
    # -max_len keeps inputs to the size the parsers are interesting at.
    # The header target takes whole files, so it gets more room.
    max_len=4096
    [ "$t" = header ] && max_len=65536
    "$build/tests/fuzz/fuzz_$t" -max_total_time="$seconds" -max_len=$max_len \
        -timeout=20 -rss_limit_mb=2048 -print_final_stats=1 \
        -artifact_prefix="$work/crashes/$t/" \
        "$work/corpus/$t" "$work/seeds/$t" > "$work/$t.log" 2>&1 &
    pids="$pids $!:$t"
done
for entry in $pids; do
    pid=${entry%%:*}
    t=${entry##*:}
    if wait "$pid"; then
        execs=$(grep -a "stat::number_of_executed_units" "$work/$t.log" | awk '{print $2}')
        echo "ok    $t  $execs runs"
    else
        echo "FAIL  $t  see $work/$t.log and $work/crashes/$t/"
        failed=1
    fi
done
exit $failed
