#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Removes the apt sources GitHub's Ubuntu runners come with and no job of ours installs from. `apt-get update` fails
# when any one source does, so a server we never use could end a job: packages.microsoft.com answered 403 twice in
# the night to 2026-12-17, and each time the LLVM install gave up with it.
#
# Usage: scripts/drop-unused-apt-sources.sh [<directory>], before the job's first `apt-get update`. The directory is
# /etc/apt/sources.list.d, or a test's. Does nothing but on a GitHub-hosted runner, a machine thrown away after its job.

set -eu

# The servers no job of ours installs from, one per line.
hosts='packages.microsoft.com
dl.google.com'

[ "${RUNNER_ENVIRONMENT:-}" = github-hosted ] || exit 0
directory="${1:-/etc/apt/sources.list.d}"
for file in "$directory"/*; do
    [ -f "$file" ] || continue
    for host in $hosts; do
        if grep -qF "://$host/" "$file"; then
            echo "dropping the apt source $file ($host)"
            if [ -w "$directory" ]; then rm -f "$file"; else sudo rm -f "$file"; fi
            break
        fi
    done
done
