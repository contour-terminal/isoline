#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Installs (or updates) the self-hosted Isoline runners on this Linux machine (docs/ci.md, "Self-hosted runners").
# Run as root from this directory, with the machine's row and the registration credential on stdin:
#   gh auth token | sudo MACHINE=desktop ALLOWED_CPUS=0-5,7-21,23-31 SLICE_MEMORY_MAX=32G \
#     PACE_CACHE=host.containers.internal:6675 RUNNERS=2 ./install.sh
# The credential needs Administration: read & write on contour-terminal/isoline; it is stored as
# /etc/isoline-runner/github-auth, root:root 0600, and never printed. An empty stdin keeps the stored one.
set -euo pipefail
: "${MACHINE:?}" "${RUNNERS:=2}" "${ALLOWED_CPUS:=}" "${SLICE_MEMORY_MAX:=32G}" "${PACE_CACHE:=}" "${BUILD_PARALLEL:=12}"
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
(cd /usr/local/share/isoline-runner/image && runuser -u "$user" -- env -i HOME="$home" XDG_RUNTIME_DIR="/run/$user" \
  PATH=/usr/bin:/bin podman build --pull=missing -t "$tag" -f Containerfile .)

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
install -m 0644 "$here/isoline-runner@.service" /etc/systemd/system/isoline-runner@.service
{
  echo "# Every Isoline runner of this machine together (written by install.sh): below the owner's work."
  echo "[Slice]"
  [ -z "$ALLOWED_CPUS" ] || echo "AllowedCPUs=$ALLOWED_CPUS"
  echo "CPUWeight=20"
  echo "IOWeight=20"
  echo "MemoryHigh=${SLICE_MEMORY_HIGH:-$SLICE_MEMORY_MAX}"
  echo "MemoryMax=$SLICE_MEMORY_MAX"
  echo "MemorySwapMax=0"
} > /etc/systemd/system/isoline-runner.slice
chmod 0644 /etc/systemd/system/isoline-runner.slice /etc/systemd/system/isoline-runner@.service
systemctl daemon-reload
for slot in $(seq 1 "$RUNNERS"); do systemctl enable "isoline-runner@$slot.service"; systemctl restart "isoline-runner@$slot.service"; done
echo "installed: $RUNNERS runners on $MACHINE"
