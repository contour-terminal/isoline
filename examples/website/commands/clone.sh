#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# How the website's "Get started" fetches the source. Checked (scripts/check-site-pages.py), not run: the gate
# (scripts/site-gate.sh) builds the checkout it runs in.
set -eu
# --8<-- [start:clone]
git clone https://github.com/contour-terminal/isoline.git
# --8<-- [end:clone]
