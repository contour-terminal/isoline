#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Runs a build with the room a GitHub-hosted Linux runner can give it, and says in the build's own log how much of it
# is left (docs/ci.md, "Room for a hosted build"). A runner out of memory or disk is shut down in the middle of a step:
# no later step of the job runs, so only what the build itself has printed can say why.
#
# Usage: scripts/hosted-build.sh <command> [<argument>...], the workflow's build command. Its exit status is the
# command's. On any machine but a GitHub-hosted runner, which is thrown away after its job, it only runs the command.
# On one, a `cmake --build` command with no `--` of its own gets `-- -k 0`: Ninja then reports every error in one run.
#
# ISOLINE_HOSTED_ROOT, a test's, stands in for / where files are removed, and turns the swap off.

set -u

[ $# -gt 0 ] || { echo "usage: scripts/hosted-build.sh <command> [<argument>...]" >&2; exit 2; }
[ "${RUNNER_ENVIRONMENT:-}" = github-hosted ] || exec "$@"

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
interval="${ISOLINE_HOSTED_INTERVAL:-30}" # seconds between two lines of the log
root="${ISOLINE_HOSTED_ROOT:-}"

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

addSwap() {
    asRoot fallocate -l "$swapSize" "$swapFile" && asRoot chmod 600 "$swapFile" &&
        asRoot mkswap "$swapFile" > /dev/null && asRoot swapon "$swapFile"
}

# A container may not add swap, and its host's cannot be reached from it.
if [ -z "$root" ] && [ ! -e /.dockerenv ] && [ ! -e "$swapFile" ]; then
    addSwap || echo "::warning title=Hosted build::no swap could be added: the build runs without it"
fi

# Beside the build, which needs the space only near its end: the removal takes about two minutes.
while IFS= read -r tree; do
    # What a tree holds, not the tree: a mount point cannot be removed.
    if [ -d "$root$tree" ]; then asRoot find "$root$tree" -mindepth 1 -delete; fi
done <<< "$unused" > /dev/null 2>&1 &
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

"$@"
status=$?

kill "$sampler" 2> /dev/null
wait "$removal"
echo "[room] after the build, which ended with exit $status:"
free -h
df -h .
exit "$status"
