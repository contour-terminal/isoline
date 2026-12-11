#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# The runner half of every runner image of ours (docs/ci.md, "Self-hosted runners"), whatever its distribution: the
# hosted image's user, runner (uid 1001), with passwordless sudo, and actions/runner, checked against its SHA-256. Its
# jobs run in /home/runner/work, as on a hosted runner (the supervisor's work_folder): a build tree one job compiles
# holds absolute paths, which a job on the other kind of runner tests. Root in the container is the unprivileged
# gh-runner user on the host (rootless podman), so sudo here reaches nothing of the host's.
set -euo pipefail
version=${1:?runner version} sha256=${2:?its SHA-256}
useradd --create-home --uid 1001 --shell /bin/bash runner
echo 'runner ALL=(ALL) NOPASSWD: ALL' > /etc/sudoers.d/runner
chmod 0440 /etc/sudoers.d/runner
mkdir -p /opt/actions-runner /opt/hostedtoolcache /home/runner/work
curl -fsSL -o /tmp/runner.tgz \
  "https://github.com/actions/runner/releases/download/v$version/actions-runner-linux-x64-$version.tar.gz"
echo "$sha256  /tmp/runner.tgz" | sha256sum --check --strict -
tar -xzf /tmp/runner.tgz -C /opt/actions-runner
rm /tmp/runner.tgz
# The runner's own libraries (ICU, Kerberos, ...): runtime packages alone, no header a compiler's include tree holds.
/opt/actions-runner/bin/installdependencies.sh
chown -R runner:runner /opt/actions-runner /opt/hostedtoolcache /home/runner/work
