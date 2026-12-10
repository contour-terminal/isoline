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
systemctl daemon-reload
systemctl enable isoline-ci-cache.service
systemctl restart isoline-ci-cache.service
