#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Runs a build with the room a GitHub-hosted Linux runner can give it, and says in the build's own log how much of it
# is left (docs/ci.md, "Room for a hosted build"). A runner out of memory or disk is shut down in the middle of a step:
# no later step of the job runs, so only what the build itself has printed can say why.
#
# Usage: scripts/hosted-build.sh [--tests] <command> [<argument>...], the workflow's build command. Its exit status is
# the command's. On any machine but a GitHub-hosted runner, which is thrown away after its job, it only runs the command.
# On one, a `cmake --build` command with no `--` of its own gets `-- -k 0`: Ninja then reports every error in one run.
# There the build also yields to the runner's own processes: it runs at a lower priority, is the kernel's first choice
# to kill, and, outside a container, has a cgroup whose memory limit leaves the runner some. A build that outgrows its
# memory then loses a compiler or a linker, with an error in this log, rather than its runner.
#
# With --tests before it, the command is a job's test run, which gets none of that: neither the priority, the limits
# nor the room made. The script logs the room alone, and stops the command, as a failure, when the disk is nearly full:
# a runner whose disk fills is lost with its log. After it, the log says what in out/ takes the most.
#
# With --make-room, and no command, the script only removes the preinstalled trees, waits until they are gone, and logs
# the room before and after: for a job that unpacks a build tree rather than making one. Elsewhere it does nothing.
#
# ISOLINE_HOSTED_ROOT, a test's, stands in for / where files are removed and for the cgroup, and for the cgroup's limit
# where it holds a proc/meminfo; it also turns the swap off.

set -u

usage() {
    echo "usage: scripts/hosted-build.sh [--tests] <command> [<argument>...] | --make-room" >&2
    exit 2
}

mode=build
case "${1:-}" in
    --tests) mode=tests; shift ;;
    --make-room) mode=room; shift ;;
esac
if [ "$mode" = room ]; then
    [ $# -eq 0 ] || usage
    [ "${RUNNER_ENVIRONMENT:-}" = github-hosted ] || exit 0
else
    [ $# -gt 0 ] || usage
    [ "${RUNNER_ENVIRONMENT:-}" = github-hosted ] || exec "$@"
fi

# The preinstalled trees no job running this script uses (codeql.yml does, so does not run it), about 18 GB, one a line.
# A container job reaches those its `volumes` mount under /host.
unused='/usr/share/dotnet
/usr/local/lib/android
/opt/ghc
/opt/hostedtoolcache/CodeQL
/host/dotnet
/host/android
/host/ghc
/host/codeql'
swapFile=/mnt/isoline.swap
swapSize=8G
reserveMib=2048 # the memory the build's cgroup leaves the runner, its agent and the system
floorMib=4096   # the least the cgroup's limit is, however little is available: less only sends one compile to the swap
interval="${ISOLINE_HOSTED_INTERVAL:-30}" # seconds between two lines of the log
root="${ISOLINE_HOSTED_ROOT:-}"
checksPerLine=6 # with --tests, how often the disk is looked at between two lines: a test can write gigabytes in seconds
# With --tests, the disk left at which the command is stopped. Not measured: about what a test can write between two
# looks, and room for the log.
diskFloorKib=$((2 * 1024 * 1024))

asRoot() { if [ "$(id -u)" = 0 ] || [ -n "$root" ]; then "$@"; else sudo "$@"; fi; }

# One line: the memory available, the swap used, and the disk the build tree has left.
room() {
    awk -v disk="$(df -Pk . | awk 'NR == 2 { print $4 }')" '
        { kb[$1] = $2 }
        END { printf "[room] memory available %.1f of %.1f GiB, swap used %.1f of %.1f GiB, disk free %.1f GiB\n",
                     kb["MemAvailable:"] / 1048576, kb["MemTotal:"] / 1048576,
                     (kb["SwapTotal:"] - kb["SwapFree:"]) / 1048576, kb["SwapTotal:"] / 1048576, disk / 1048576 }
        ' /proc/meminfo
}

# Empties the unused trees. A file that cannot be removed stays, and fails nothing.
removeUnused() {
    local tree
    while IFS= read -r tree; do
        # What a tree holds, not the tree: a mount point cannot be removed.
        if [ -d "$root$tree" ]; then asRoot find "$root$tree" -mindepth 1 -delete; fi
    done <<< "$unused" > /dev/null 2>&1
}

# Runs the tests' command beside a watch on the disk, and returns its status.
runTests() {
    local command watch status
    room
    # Job control gives the command a process group of its own, which the watch can stop whole.
    set -m
    "$@" &
    command=$!
    set +m
    (
        pause=$(awk -v interval="$interval" -v checks="$checksPerLine" 'BEGIN { print interval / checks }')
        checks=0
        while sleep "$pause" > /dev/null 2>&1; do
            checks=$((checks + 1))
            [ $((checks % checksPerLine)) -ne 0 ] || room
            if [ "$(df -Pk . | awk 'NR == 2 { print $4 }')" -lt "$diskFloorKib" ]; then
                room
                echo "::error title=Hosted build::the disk is nearly full: the tests are stopped"
                kill -TERM -- "-$command"
                break
            fi
        done
    ) &
    watch=$!
    # The command's group is not the script's, so a signal to the script alone, or a terminal's interrupt, misses it.
    trap 'kill -TERM -- "-$command"; kill "$watch"; exit 130' INT
    trap 'kill -TERM -- "-$command"; kill "$watch"; exit 143' TERM
    wait "$command"
    status=$?
    trap - INT TERM
    kill "$watch" 2> /dev/null
    wait "$watch" 2> /dev/null
    echo "[room] after the tests, which ended with exit $status:"
    room
    if [ -d out ]; then
        echo "[room] the largest directories of out/, in MiB:"
        du -xm --max-depth=4 out 2> /dev/null | sort -rn | head -n 25
    fi
    return "$status"
}

addSwap() {
    asRoot fallocate -l "$swapSize" "$swapFile" && asRoot chmod 600 "$swapFile" &&
        asRoot mkswap "$swapFile" > /dev/null && asRoot swapon "$swapFile"
}

# Makes the build's cgroup (v2), @p 1, with the memory available now but the reserve. Not all the machine's: what runs
# already, the compile cache's daemon above all, is outside the cgroup. A limit the build cannot reach before the
# machine runs out neither sends the build's memory to the swap nor protects the runner.
makeCgroup() {
    local meminfo=/proc/meminfo limitKib
    if [ -n "$root" ] && [ -f "$root/proc/meminfo" ]; then meminfo="$root/proc/meminfo"; fi
    limitKib=$(($(awk '$1 == "MemAvailable:" { print $2 }' "$meminfo") - reserveMib * 1024))
    if [ "$limitKib" -lt $((floorMib * 1024)) ]; then limitKib=$((floorMib * 1024)); fi
    asRoot mkdir -p "$1" && echo "${limitKib}K" | asRoot tee "$1/memory.max" > /dev/null
}

# Runs the command in the build's cgroup, if it has one, behind every other process. A subshell: it moves itself, and
# the sampler stays outside.
yielding() (
    self=$BASHPID
    if [ -n "$cgroup" ]; then
        echo "$self" | asRoot tee "$cgroup/cgroup.procs" > /dev/null ||
            echo "::warning title=Hosted build::the build runs outside its cgroup, without a memory limit"
    fi
    { echo 1000 > "/proc/$self/oom_score_adj"; } 2> /dev/null ||
        echo "::warning title=Hosted build::the build is not the kernel's first choice to kill"
    exec nice -n 10 "$@"
)

case "$mode" in
    tests)
        runTests "$@"
        exit
        ;;
    room)
        room
        removeUnused
        room
        exit 0
        ;;
esac

# A container may not add swap, and its host's cannot be reached from it.
if [ -z "$root" ] && [ ! -e /.dockerenv ] && [ ! -e "$swapFile" ]; then
    addSwap || echo "::warning title=Hosted build::no swap could be added: the build runs without it"
fi

# Nor may a container make a cgroup: its build has the priority and the kernel's choice alone.
cgroup=
if [ -n "$root" ] || [ ! -e /.dockerenv ]; then
    cgroup="$root/sys/fs/cgroup/isoline-build"
    makeCgroup "$cgroup" 2> /dev/null || {
        cgroup=
        echo "::warning title=Hosted build::no cgroup could be made: the build runs without a memory limit"
    }
fi

# Beside the build, which needs the space only near its end: the removal takes about two minutes.
removeUnused &
removal=$!

# Ninja, every preset's generator, stops at the first failing step unless told otherwise.
if [ "$1" = cmake ] && [ "${2:-}" = --build ]; then
    case " $* " in
        *" -- "*) ;;
        *) set -- "$@" -- -k 0 ;;
    esac
fi

room
# The sleep holds none of the step's output: it outlives the loop by up to one interval.
while sleep "$interval" > /dev/null 2>&1; do room; done &
sampler=$!

yielding "$@"
status=$?

kill "$sampler" 2> /dev/null
wait "$removal"
echo "[room] after the build, which ended with exit $status:"
# A killed compiler says no more than "Killed", and one that Ninja's other errors follow is easily missed.
if [ -n "$cgroup" ]; then
    killed=$(awk '$1 == "oom_kill" { print $2 }' "$cgroup/memory.events" 2> /dev/null)
    [ "${killed:-0}" = 0 ] ||
        echo "::error title=Hosted build::out of memory: the kernel killed $killed of the build's processes"
fi
free -h
df -h .
exit "$status"
