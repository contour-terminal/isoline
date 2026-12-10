#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Installs the runners' compile cache on this machine (one machine serves all; docs/ci.md). Run as root.
set -euo pipefail
version=0.8.0 sha256=bff7e1a2cd638d6e861b78c546698785e524277d9b7c4e8582a4714d09db2e56
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
curl -fsSL -o "$work/pace.tgz" "https://github.com/LASTRADA-Software/pace/releases/download/v$version/pace-$version-Linux-x86_64.tar.gz"
echo "$sha256  $work/pace.tgz" | sha256sum --check --strict -
tar -xzf "$work/pace.tgz" -C "$work"
install -d -m 0755 /usr/local/libexec/isoline-runner/pace
install -m 0755 "$work/pace-$version-Linux-x86_64/usr/bin/pace-kv" /usr/local/libexec/isoline-runner/pace/pace-kv
install -m 0644 "$here/isoline-ci-cache.service" /etc/systemd/system/isoline-ci-cache.service
# The CI caches' slice: below the owner's work as the runners are, on the same CPUs, capped at the services' sum.
cpus=$(sed -n 's/^AllowedCPUs=//p' /etc/systemd/system/isoline-runner.slice 2>/dev/null || true)
{
  echo "# The CI compile caches of this machine together (written by install-cache.sh)."
  echo "[Slice]"
  [ -z "$cpus" ] || echo "AllowedCPUs=$cpus"
  echo "CPUWeight=100"
  echo "IOWeight=100"
  echo "MemoryMax=6G"
  echo "MemorySwapMax=0"
} > /etc/systemd/system/isoline-cache.slice
chmod 0644 /etc/systemd/system/isoline-cache.slice
# Who may reach it: this machine and the LAN its runners are on (CACHE_ALLOW), never another interface's network (a
# VPN's): a client that can write it can store objects under keys a trusted run later hits. pace-kv takes no client
# credential that pace-cc 0.8.0 could present without its jobs' command lines showing it, so the network is the gate.
allow=${CACHE_ALLOW:-192.168.86.0/24}
if command -v firewall-cmd >/dev/null && firewall-cmd --state >/dev/null 2>&1; then
  for rule in "rule priority=\"-10\" family=\"ipv4\" source address=\"$allow\" port port=\"6675\" protocol=\"tcp\" accept" \
              "rule priority=\"-9\" port port=\"6675\" protocol=\"tcp\" reject"; do
    firewall-cmd --permanent --query-rich-rule="$rule" >/dev/null || firewall-cmd --permanent --add-rich-rule="$rule"
  done
  firewall-cmd --reload
else
  echo "no firewalld: restrict port 6675 to $allow by hand" >&2
fi
systemctl daemon-reload
systemctl enable isoline-ci-cache.service
systemctl restart isoline-ci-cache.service
