#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Runs one ephemeral runner: its JIT configuration arrives on stdin (the host's supervisor mints it and pipes it
# here, so it is on no disk and in no argument list), and reaches the runner as ACTIONS_RUNNER_INPUT_JITCONFIG,
# which the runner reads and removes from the environment its jobs inherit. The runner takes one job and exits.
set -euo pipefail
IFS= read -r ACTIONS_RUNNER_INPUT_JITCONFIG
export ACTIONS_RUNNER_INPUT_JITCONFIG
exec /opt/actions-runner/run.sh
