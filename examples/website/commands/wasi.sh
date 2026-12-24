#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The commands of website/wasi/permissions.md that a transcript cannot show: each needs the network, or runs until it
# is stopped. Checked (scripts/check-site-pages.py), not run: every preset, script, option and label they name must
# exist, and each block of the page must be its section.
set -eu
# --8<-- [start:network]
# A client that may look up example.com and connect to it on port 443, and to nothing else:
isoline run client.wasm --allow-lookup example.com --allow-connect '*:443'
# A server that may bind and listen on port 8080 of the loopback address, and do nothing else on the network:
isoline run server.wasm --allow-bind 127.0.0.1:8080 --allow-listen 127.0.0.1:8080
# A guest that may reach the network as the tool itself could (everything):
isoline run tool.wasm --inherit-network
# --8<-- [end:network]
# --8<-- [start:serve]
# Serve a wasi:http/service component on port 8080 of the loopback address, one fresh store per request, with a
# read-only directory and the network rows its handler needs to call one upstream service:
isoline serve app.wasm --listen 127.0.0.1:8080 --read-only-dir static \
    --allow-lookup api.example.com --allow-connect '*:443'
# Stop it with Ctrl-C (SIGINT) or SIGTERM: the requests in flight finish within --drain-timeout, then it exits 0.
# --8<-- [end:serve]
