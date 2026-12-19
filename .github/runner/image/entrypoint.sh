#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Runs one ephemeral runner: its JIT configuration arrives on stdin (the host's supervisor mints it and pipes it
# here, so it is on no disk and in no argument list), and reaches the runner as ACTIONS_RUNNER_INPUT_JITCONFIG,
# which the runner's Listener reads and removes from its own environment. run.sh and run-helper.sh, exec'd before it,
# keep it in theirs, where the job's user could read it: it registers this one ephemeral runner, for this one job,
# and is spent once the job ends. The runner takes one job and exits.
set -euo pipefail
IFS= read -r ACTIONS_RUNNER_INPUT_JITCONFIG
export ACTIONS_RUNNER_INPUT_JITCONFIG
exec /opt/actions-runner/run.sh
