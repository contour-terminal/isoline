#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# docs/embedding.md's "Generating bindings for a world": the generator's command line for a world of the
# embedder's own. Checked (scripts/check-site-pages.py), not run.
set -eu
# --8<-- [start:wit-generate]
isoline-wit-generator --world my:app/host@1.0.0 --namespace my::bindings --include-prefix my/bindings \
                      --output out/my/bindings wit/my-app wit/deps/wasi-random
# --8<-- [end:wit-generate]
