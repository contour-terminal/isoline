#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Waits until pace-kv serves the store it was given, for .github/actions/pace: a step of its own before the configure,
# whose single probe decides whether the build uses the cache.
#
# It compiles a file through pace-cc, with the 2-second exchange of the configure's probe
# (cmake/portable/CompileCache.cmake), until three compiles in a row were answered. One answer says too little: pace-kv
# sends the first hit's before it reads the rest of the store, and serves nothing until that is done. Three, since the
# first may be a miss, which stores the entry, and the second then that first hit.
#
# Environment: PACE_BIN, pace-cc's directory; STORE, the store's name; RUNNER_TEMP, RUNNER_OS and GITHUB_ENV, the
# runner's. ISOLINE_PACE_WAIT and ISOLINE_PACE_PAUSE, a test's: the seconds to wait at most, and between two attempts.
# When the time runs out it warns, and the job compiles uncached. It exits with 0 either way.

set -u

waitSeconds="${ISOLINE_PACE_WAIT:-120}"
pause="${ISOLINE_PACE_PAUSE:-3}"
answersWanted=3

dir="$RUNNER_TEMP/pace-ready"
mkdir -p "$dir" && cd "$dir" || exit 1
printf 'int paceReady(void) { return 0; }\n' > ready.c
# cl's switches with a dash: Git Bash rewrites an argument that starts with `/` into a Windows path (`/nologo` reached
# cl as `C:/Program Files/Git/nologo`, LNK1181), so the probe never saw a hit or a miss and every MSVC build compiled
# uncached.
if [ "${RUNNER_OS:-}" = Windows ]; then
    compile=(cl -nologo -c ready.c -Foready.obj)
else
    compile=(cc -c ready.c -o ready.o)
fi

start=$SECONDS
attempts=0
answers=0
while :; do
    attempts=$((attempts + 1))
    # Kept out of the statistics, as the configure's probe is.
    output=$(PACE_VERBOSE=1 PACE_NO_STATS=1 PACE_TIMEOUT=2s PACE_SCHEDULER= PACE_SOURCE_DIR="$dir" \
        PACE_BINARY_DIR="$dir" "$PACE_BIN/pace-cc" "${compile[@]}" 2>&1) || true
    if grep -qE 'pace-cc: (HIT|MISS) key=' <<< "$output"; then
        answers=$((answers + 1))
        if [ "$answers" -ge "$answersWanted" ]; then
            echo "pace-cc answered $answers times in a row through pace-kv after $((SECONDS - start)) s ($attempts attempts)"
            exit 0
        fi
        continue
    fi
    answers=0
    if [ $((SECONDS - start)) -ge "$waitSeconds" ]; then
        echo "::warning title=Compile cache::$STORE: pace-kv did not serve its store through pace-cc within $waitSeconds s ($attempts attempts): this job compiles uncached and saves no store"
        echo "$output"
        echo "--- pace-kv.log"
        cat "$RUNNER_TEMP/pace-kv.log" 2>/dev/null || true
        echo "PACE_ADDR=" >> "$GITHUB_ENV"
        echo "PACE_UNUSED=1" >> "$GITHUB_ENV"
        exit 0
    fi
    sleep "$pause"
done
