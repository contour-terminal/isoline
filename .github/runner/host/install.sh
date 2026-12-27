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

# Each machine's row: the CPUs CI may use (the desktop's threads 6 and 22 are its owner's, always), its runner slots by
# the image each runs (IMAGES), each slot's memory (the slice's cap is their sum: no slot can take another's), the
# parallel compiles a job runs within it. Any of them may be overridden from the environment for one run; the row is
# what every later run keeps.
declare -A ROW_CPUS=([desktop]=0-5,7-21,23-31 [laptop]=)
declare -A ROW_SLOTS=([desktop]="fedora" [laptop]="fedora gcc14")
declare -A ROW_SLOT_MEMORY=([desktop]=14 [laptop]=14)
# A GCC debug build's last stage is its test executables' links, a GNU ld of up to 8.4 GB each: ten at a time in 12 GB
# held the desktop's slot at its cap for 40 minutes (2026-12-10). BUILD_PARALLEL bounds the compiles; the links are
# bounded by the build's own link pool, sized by the slot's memory (cmake/IsolineLinkPool.cmake): one at a time in 14.
declare -A ROW_BUILD_PARALLEL=([desktop]=6 [laptop]=6)
[ -n "${ROW_SLOTS[$MACHINE]+set}" ] || { echo "no row for machine $MACHINE: add one to install.sh" >&2; exit 1; }
ALLOWED_CPUS=${ALLOWED_CPUS-${ROW_CPUS[$MACHINE]}}
read -r -a SLOTS <<< "${SLOTS:-${ROW_SLOTS[$MACHINE]}}"
RUNNERS=${#SLOTS[@]}
SLOT_MEMORY=${SLOT_MEMORY:-${ROW_SLOT_MEMORY[$MACHINE]}}
BUILD_PARALLEL=${BUILD_PARALLEL:-${ROW_BUILD_PARALLEL[$MACHINE]}}

# The runner images, by kind: the Containerfile each builds from; its runners carry the label isoline-<kind> beside
# self-hosted, linux and x64 (scripts/ci-plan.py's PLATFORMS route the jobs by it). Every machine builds
# every image: a slot runs one, and the CI node of the fleet runs gcc14's.
declare -A IMAGE_FILES=([fedora]=Containerfile.fedora [gcc14]=Containerfile.gcc14)
# The Fedora image's toolchain: these packages at this host's exact builds (Koji URLs), so that its fingerprints are
# the host's and CI and local builds share the fleet's cache. A package the host lacks is left to the repository.
# Koji's copies signed by Fedora 44's key (its short id), which the image checks every RPM against.
FEDORA_SIGNING_KEY=6d9f90a6
TOOLCHAIN_PACKAGES="clang clang-libs clang-resource-filesystem clang-tools-extra compiler-rt libomp libomp-devel lld \
  lld-libs llvm llvm-libs llvm-filesystem cpp gcc gcc-c++ libgcc libstdc++ libstdc++-devel libgomp libatomic \
  gcc-plugin-annobin cmake cmake-data cmake-filesystem ninja-build"
# The GCC 14 image's base: the image the developers check GCC 14 with locally, by its id, so that its g++-14 is theirs.
GCC14_CHECK_IMAGE=${GCC14_CHECK_IMAGE:-localhost/isoline-gcc14-check:2}
# The jobs compile through the host's own node of the Pace fleet, through the container network's host; the GCC 14
# node joins the fleet that node belongs to, through it.
PACE_NODE=${PACE_NODE:-host.containers.internal:6674}
PACE_FLEET_ID=${PACE_FLEET_ID:-$(pacectl node 2>/dev/null | awk '$1 == "fleet-id" { print $2 }')}
PACE_FLEET_SEED=${PACE_FLEET_SEED:-127.0.0.1:6674}
[ -n "$PACE_FLEET_ID" ] || { echo "this host's pace-node names no fleet (pacectl node): start it first" >&2; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
image=$(cd "$here/../image" && pwd)
user=gh-runner home=/var/lib/gh-runner version=2.339.0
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

# The images, built by the user who runs them, from the repository's Containerfiles (pinned by digests, SHA-256s,
# signatures and the host's own builds), on the slice's CPUs at a low priority, like the jobs.
podmanAs() { (cd / && runuser -u "$user" -- env -i HOME="$home" XDG_RUNTIME_DIR="/run/$user" PATH=/usr/bin:/bin podman "$@"); }
install -d -m 0755 /usr/local/share/isoline-runner
rm -rf /usr/local/share/isoline-runner/image
cp -r "$image" /usr/local/share/isoline-runner/image
chmod -R a+rX /usr/local/share/isoline-runner
# The developer's own podman, whose store holds the local check image.
podmanOfDeveloper() {
  (cd / && runuser -u "$SUDO_USER" -- env -i HOME="$(getent passwd "$SUDO_USER" | cut -d: -f6)" \
    XDG_RUNTIME_DIR="/run/user/$(id -u "$SUDO_USER")" PATH=/usr/bin:/bin podman "$@")
}
if ! podmanAs image exists "$GCC14_CHECK_IMAGE"; then
  # The local check image lives in a developer's own store: copied in, never rebuilt (a rebuild is another g++-14).
  [ -n "${SUDO_USER:-}" ] && podmanOfDeveloper image exists "$GCC14_CHECK_IMAGE" \
    || { echo "no $GCC14_CHECK_IMAGE here: podman save it on a machine that has it, and podman load it as $user" >&2; exit 1; }
  podmanOfDeveloper save "$GCC14_CHECK_IMAGE" | podmanAs load
fi
toolchainUrls=$(for name in $TOOLCHAIN_PACKAGES; do
  for arch in x86_64 noarch; do
    rpm -q "$name.$arch" >/dev/null 2>&1 || continue
    rpm -q --qf '%{NAME} %{VERSION} %{RELEASE} %{ARCH} %{SOURCERPM}\n' "$name.$arch"
    break
  done
done | while read -r name v r arch source; do
  echo "https://kojipkgs.fedoraproject.org/packages/${source%-*-*}/$v/$r/data/signed/$FEDORA_SIGNING_KEY/$arch/$name-$v-$r.$arch.rpm"
done | tr '\n' ' ')
for kind in "${!IMAGE_FILES[@]}"; do
  (cd /usr/local/share/isoline-runner/image && ${ALLOWED_CPUS:+taskset -c "$ALLOWED_CPUS"} nice -n 10 \
    runuser -u "$user" -- env -i HOME="$home" XDG_RUNTIME_DIR="/run/$user" PATH=/usr/bin:/bin \
    podman build --pull=missing -t "localhost/isoline-runner-$kind:$version" -f "${IMAGE_FILES[$kind]}" \
      --build-arg TOOLCHAIN_URLS="$toolchainUrls" --build-arg BASE="$GCC14_CHECK_IMAGE" .)
done
# The layers the builds left: a running slot's image is in use and stays (podman then exits 125, measured on the laptop
# 2026-12-11), which must not stop the install.
podmanAs image prune -f || echo "some unused images stay: a running container still uses them" >&2

# Each image's fingerprints are the ones it was built to share, or the cache is shared with nobody: the Fedora image's
# compilers are this host's, the GCC 14 image's g++-14 is the local check image's.
fingerprint() { podmanAs run --rm --pull=never --entrypoint /opt/pace/bin/pace-cc "$1" --print-toolchain-fingerprint "$2"; }
for compiler in /usr/bin/clang++ /usr/bin/g++; do
  [ "$(fingerprint "localhost/isoline-runner-fedora:$version" "$compiler")" = "$(pace-cc --print-toolchain-fingerprint "$compiler")" ] \
    || { echo "the Fedora image's $compiler is not this host's: update the host or the image's TOOLCHAIN_PACKAGES" >&2; exit 1; }
done
# In the runner user's home, owned by it: its rootless podman relabels the mount (:Z), which it cannot do to a file
# of root's (lsetxattr: operation not permitted, measured on the laptop 2026-12-11).
paceCc=$(runuser -u "$user" -- mktemp "$home/isoline-pace-cc.XXXXXX")
trap 'rm -f "$paceCc"' EXIT
podmanAs run --rm --pull=never --entrypoint cat "localhost/isoline-runner-gcc14:$version" /opt/pace/bin/pace-cc > "$paceCc"
chmod 0755 "$paceCc"
checkFingerprint=$(podmanAs run --rm --pull=never -v "$paceCc:/pace-cc:ro,Z" --entrypoint /pace-cc "$GCC14_CHECK_IMAGE" \
  --print-toolchain-fingerprint /usr/bin/g++-14)
rm -f "$paceCc"
[ "$(fingerprint "localhost/isoline-runner-gcc14:$version" /usr/bin/g++-14)" = "$checkFingerprint" ] \
  || { echo "the GCC 14 image's g++-14 is not the check image's" >&2; exit 1; }
# IMAGES_ONLY=1: the images ahead of a switch, which a later run without it makes from the same layers. The slots keep
# the images and labels they run until then, so that the workflow on master still finds runners for its labels.
if [ -n "${IMAGES_ONLY:-}" ]; then echo "images built and checked; nothing switched (IMAGES_ONLY)"; exit 0; fi

{
  echo "# isoline-runner@.service's settings on this machine (written by install.sh): a slot's image and labels by its"
  echo "# number, IMAGE_<slot> and LABELS_<slot>."
  echo "REPO=contour-terminal/isoline"
  echo "RUNNER_NAME_PREFIX=$MACHINE"
  echo "RUNNER_USER=$user"
  echo "BUILD_PARALLEL=$BUILD_PARALLEL"
  echo "SLOT_MEMORY=$SLOT_MEMORY"
  echo "PACE_NODE=$PACE_NODE"
  echo "PACE_NODE_IMAGE=localhost/isoline-runner-gcc14:$version"
  echo "PACE_FLEET_ID=$PACE_FLEET_ID"
  echo "PACE_FLEET_SEED=$PACE_FLEET_SEED"
  slot=0
  for kind in "${SLOTS[@]}"; do
    slot=$((slot + 1))
    echo "IMAGE_$slot=localhost/isoline-runner-$kind:$version"
    echo "LABELS_$slot=self-hosted,linux,x64,isoline-$kind"
  done
} > /etc/isoline-runner/config
chmod 0644 /etc/isoline-runner/config

install -d -m 0755 /usr/local/libexec/isoline-runner
install -m 0755 "$here/isoline-runner-supervise" /usr/local/libexec/isoline-runner/isoline-runner-supervise
install -m 0755 "$here/isoline-pace-node" /usr/local/libexec/isoline-runner/isoline-pace-node
install -m 0644 "$here/isoline-pace-node.service" /etc/systemd/system/isoline-pace-node.service
# The retired CI cache, a pace-kv of the pinned release on port 6675, and its slice: the fleet is the one cache now.
# KEEP_CI_CACHE=1 keeps it serving while another machine's slots still run the old image and compile through it.
if [ -z "${KEEP_CI_CACHE:-}" ] && [ -e /etc/systemd/system/isoline-ci-cache.service ]; then
  systemctl disable --now isoline-ci-cache.service
  rm -rf /etc/systemd/system/isoline-ci-cache.service /etc/systemd/system/isoline-ci-cache.service.d \
    /etc/systemd/system/isoline-cache.slice
  rm -rf /usr/local/libexec/isoline-runner/pace /var/lib/private/isoline-ci-cache /var/lib/isoline-ci-cache
fi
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
# The CI's top-level slice, isoline.slice (the runners' slice's parent), weighs what user.slice weighs,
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
# The GCC 14 node: a new one waits for the fleet to admit it (docs/ci.md); a running one takes the new image on its
# next start, which costs the fleet only the compiles it runs now (each falls back to a local compile).
systemctl enable --now isoline-pace-node.service
for unit in $(systemctl list-units --plain --no-legend 'isoline-runner@*.service' | awk '{print $1}'); do
  slot=${unit#isoline-runner@}; slot=${slot%.service}
  [ "$slot" -le "$RUNNERS" ] || { systemctl disable "$unit"; echo "$unit is beyond the row's $RUNNERS: stop it when idle"; }
done
echo "installed: $RUNNERS runners on $MACHINE, ${SLOT_MEMORY}G each, CPUs ${ALLOWED_CPUS:-all}"
