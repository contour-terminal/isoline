#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Installs (or updates) the self-hosted Isoline runners on this Linux machine (docs/ci.md, "Self-hosted runners").
# Run as root from this directory, naming the machine (a row below) and with the registration credential on stdin:
#   sudo MACHINE=desktop ./install.sh < <the credential's file>
# The credential is a fine-grained personal access token for contour-terminal/isoline alone, with Administration:
# read & write and nothing else (never `gh auth token`, the CLI's token for every repository of its account). It is
# stored as /etc/isoline-runner/github-auth, root:root 0600, and never printed. An empty stdin keeps the stored one.
set -euo pipefail
: "${MACHINE:?}"

# Each machine's row: the CPUs CI may use (the desktop's threads 6 and 22 are its owner's, always), its runner slots,
# each slot's memory (the slice's cap is their sum: no slot can take another's), the parallel compiles a job runs
# within it. Any of them may be overridden from the environment for one run; the row is what every later run keeps.
# The address the jobs reach the CI compile cache at is the desktop's own, through the container network's host; a
# machine on the LAN names it once (PACE_CACHE=<host>:6675), and every later run keeps what the config holds.
declare -A ROW_CPUS=([desktop]=0-5,7-21,23-31 [laptop]=)
declare -A ROW_RUNNERS=([desktop]=1 [laptop]=2)
declare -A ROW_SLOT_MEMORY=([desktop]=14 [laptop]=14)
# A GCC debug build's last stage is its test executables' links, a GNU ld of 1 to 2 GB each: ten at a time in 12 GB
# held the desktop's slot at its cap for 40 minutes (2026-12-10). Six fit 14 GB, with room for the compiles beside.
declare -A ROW_BUILD_PARALLEL=([desktop]=6 [laptop]=6)
declare -A ROW_PACE_CACHE=([desktop]=host.containers.internal:6675)
[ -n "${ROW_RUNNERS[$MACHINE]+set}" ] || { echo "no row for machine $MACHINE: add one to install.sh" >&2; exit 1; }
ALLOWED_CPUS=${ALLOWED_CPUS-${ROW_CPUS[$MACHINE]}}
RUNNERS=${RUNNERS:-${ROW_RUNNERS[$MACHINE]}}
SLOT_MEMORY=${SLOT_MEMORY:-${ROW_SLOT_MEMORY[$MACHINE]}}
BUILD_PARALLEL=${BUILD_PARALLEL:-${ROW_BUILD_PARALLEL[$MACHINE]}}
PACE_CACHE=${PACE_CACHE-$(sed -n 's/^PACE_CACHE=//p' /etc/isoline-runner/config 2>/dev/null)}
PACE_CACHE=${PACE_CACHE:-${ROW_PACE_CACHE[$MACHINE]-}}
here=$(cd "$(dirname "$0")" && pwd)
image=$(cd "$here/../image" && pwd)
user=gh-runner home=/var/lib/gh-runner tag=localhost/isoline-runner:2.339.0
[ "$(id -u)" -eq 0 ] || { echo "run as root" >&2; exit 1; }
umask 077

# The credential first, before anything is started that would need it.
install -d -m 0700 -o root -g root /etc/isoline-runner
token=$(cat)
if [ -n "$token" ]; then
  printf 'Authorization: Bearer %s\n' "$token" > /etc/isoline-runner/github-auth.new
  chmod 0600 /etc/isoline-runner/github-auth.new
  mv -f /etc/isoline-runner/github-auth.new /etc/isoline-runner/github-auth
fi
unset token
[ -s /etc/isoline-runner/github-auth ] || { echo "no credential stored: pipe one in" >&2; exit 1; }

# The user: unprivileged, no login, its own home for the container storage and every job's workspace.
if ! id "$user" >/dev/null 2>&1; then
  useradd --system --home-dir "$home" --create-home --shell /sbin/nologin --comment "Isoline CI runner" "$user"
fi
chmod 0700 "$home"
grep -q "^$user:" /etc/subuid || usermod --add-subuids 2000000-2065535 "$user"
grep -q "^$user:" /etc/subgid || usermod --add-subgids 2000000-2065535 "$user"
install -d -m 0700 -o "$user" -g "$user" "$home/.config" "$home/.config/containers"
install -m 0644 -o "$user" -g "$user" "$here/containers.conf" "$home/.config/containers/containers.conf"
install -m 0644 "$here/tmpfiles-gh-runner.conf" /etc/tmpfiles.d/gh-runner.conf
systemd-tmpfiles --create /etc/tmpfiles.d/gh-runner.conf

# The image, built by the user who runs it, from the repository's Containerfile (pinned by digests and SHA-256s).
install -d -m 0755 /usr/local/share/isoline-runner
rm -rf /usr/local/share/isoline-runner/image
cp -r "$image" /usr/local/share/isoline-runner/image
chmod -R a+rX /usr/local/share/isoline-runner
# On the slice's CPUs, at a low priority, like the jobs; the layers the last build left are pruned after it.
(cd /usr/local/share/isoline-runner/image && ${ALLOWED_CPUS:+taskset -c "$ALLOWED_CPUS"} nice -n 10 \
  runuser -u "$user" -- env -i HOME="$home" XDG_RUNTIME_DIR="/run/$user" PATH=/usr/bin:/bin \
  podman build --pull=missing -t "$tag" -f Containerfile .)
(cd / && runuser -u "$user" -- env -i HOME="$home" XDG_RUNTIME_DIR="/run/$user" PATH=/usr/bin:/bin podman image prune -f)

cat > /etc/isoline-runner/config <<CONFIG
# isoline-runner@.service's settings on this machine (written by install.sh).
REPO=contour-terminal/isoline
LABELS=self-hosted,linux,x64,isoline,fedora
IMAGE=$tag
RUNNER_NAME_PREFIX=$MACHINE
RUNNER_USER=$user
BUILD_PARALLEL=$BUILD_PARALLEL
PACE_CACHE=$PACE_CACHE
CONFIG
chmod 0644 /etc/isoline-runner/config

install -d -m 0755 /usr/local/libexec/isoline-runner
install -m 0755 "$here/isoline-runner-supervise" /usr/local/libexec/isoline-runner/isoline-runner-supervise
# A cap lowered under what the slots use now would OOM-kill the jobs they run (measured: two, 2026-12-10).
slice=$(systemctl show -p ControlGroup --value isoline-runner.slice 2>/dev/null || true)
used=$(cat "/sys/fs/cgroup$slice/memory.current" 2>/dev/null || echo 0)
if [ "$used" -gt $((RUNNERS * SLOT_MEMORY * 1024 * 1024 * 1024)) ]; then
  echo "the slots use $((used >> 30)) GB, over the new cap of $((RUNNERS * SLOT_MEMORY)) GB: rerun when they are idle" >&2
  exit 1
fi
install -m 0644 "$here/isoline-runner@.service" /etc/systemd/system/isoline-runner@.service
install -d -m 0755 /etc/systemd/system/isoline-runner@.service.d
{
  # No MemoryHigh: throttling a job at its cap stalled a build for 40 minutes, where an OOM kill fails it at once.
  echo "# One slot's memory (written by install.sh): the slice's cap divided among its slots."
  echo "[Service]"
  echo "MemoryMax=${SLOT_MEMORY}G"
} > /etc/systemd/system/isoline-runner@.service.d/50-memory.conf
{
  echo "# Every Isoline runner of this machine together (written by install.sh): below the owner's work."
  echo "[Slice]"
  [ -z "$ALLOWED_CPUS" ] || echo "AllowedCPUs=$ALLOWED_CPUS"
  echo "CPUWeight=100"
  echo "IOWeight=100"
  echo "MemoryMax=$((RUNNERS * SLOT_MEMORY))G"
  echo "MemorySwapMax=0"
} > /etc/systemd/system/isoline-runner.slice
# The CI's top-level slice, isoline.slice (the runners' and the CI cache's parent), weighs what user.slice weighs,
# where local development lives: under contention each gets about half of the machine, and either all of it when the
# other is idle. Weights only compare siblings, so it is this slice's that splits CI from local work; and a nice value
# only orders within a cgroup, so the runners run at no nice of their own against it.
{
  echo "# The CI's share of this machine (written by install.sh): the same as user.slice's."
  echo "[Slice]"
  echo "CPUWeight=${CI_WEIGHT:-100}"
  echo "IOWeight=${CI_WEIGHT:-100}"
} > /etc/systemd/system/isoline.slice
chmod 0644 /etc/systemd/system/isoline.slice /etc/systemd/system/isoline-runner.slice /etc/systemd/system/isoline-runner@.service \
  /etc/systemd/system/isoline-runner@.service.d/50-memory.conf
systemctl daemon-reload
# A running slot is left running: a restart would kill the job it may be running. Its supervisor reads the config and
# runs the image anew for every job, so both take effect at its next job; a changed supervisor, at its next restart
# (systemctl restart isoline-runner@<slot>, when gh api .../actions/runners shows it idle). A slot beyond the row's is
# disabled, and stopped likewise when idle.
for slot in $(seq 1 "$RUNNERS"); do systemctl enable --now "isoline-runner@$slot.service"; done
for unit in $(systemctl list-units --plain --no-legend 'isoline-runner@*.service' | awk '{print $1}'); do
  slot=${unit#isoline-runner@}; slot=${slot%.service}
  [ "$slot" -le "$RUNNERS" ] || { systemctl disable "$unit"; echo "$unit is beyond the row's $RUNNERS: stop it when idle"; }
done
echo "installed: $RUNNERS runners on $MACHINE, ${SLOT_MEMORY}G each, CPUs ${ALLOWED_CPUS:-all}"
