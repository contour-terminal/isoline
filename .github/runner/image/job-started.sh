#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# The self-hosted runner's trust rule (docs/ci.md, "Self-hosted runners"), checked before any step of a job: a
# fork's pull request runs the fork's workflow file, which could name this runner's labels itself, so the rule is
# enforced here, in the image, and not only by scripts/ci-plan.py's routing. Trusted: a push to master or a
# train/* branch, a dispatch, the schedule, a merge group, and a pull request whose head is a branch of this
# repository. Anything else ends the runner before it runs anything; so does an event that cannot be read.
#
# Failing the hook is not enough: the runner runs it as an ordinary pre-job step, so a failed hook only fails the job,
# and every later step with `if: always()` or `failure()`, and every action's `pre:` (whose pre-if defaults to
# always()), still runs. So a refusal kills every process this user may signal, the runner's Listener and Worker among
# them, with SIGKILL, which none can catch: in the container that ends the container, whose init is the one process
# spared. Nothing of the job runs after it. The runner's environment for the hook starts empty, with GITHUB_* from
# the job's github context, so a workflow can neither forge the event nor replace `stop`.
set -euo pipefail

# Only the installed hook kills (the image's path, and the Mac's): the repository's copy, run by hand or by a test,
# would otherwise end every process of whoever ran it.
readonly INSTALLED=/usr/local/libexec/isoline-runner/job-started.sh

stop() {
  if [ "$(readlink -f "${BASH_SOURCE[0]}")" = "$INSTALLED" ]; then kill -KILL -1 2>/dev/null || true; fi
  exit 1
}

refuse() {
  echo "::error title=self-hosted runner::$*: this runner takes trusted runs only (docs/ci.md); ending the runner"
  stop
}

main() {
  [ -n "${GITHUB_REPOSITORY:-}" ] && [ -r "${GITHUB_EVENT_PATH:-}" ] || refuse "the job's event cannot be read"
  case "${GITHUB_EVENT_NAME:-}" in
    workflow_dispatch | schedule | merge_group) ;;
    push)
      case "${GITHUB_REF:-}" in
        refs/heads/master | refs/heads/train/*) ;;
        *) refuse "a push to ${GITHUB_REF:-an unknown ref}" ;;
      esac ;;
    pull_request)
      local head
      head=$(jq -r '.pull_request.head.repo.full_name // ""' "$GITHUB_EVENT_PATH") || refuse "the event does not parse"
      [ "$head" = "$GITHUB_REPOSITORY" ] || refuse "a pull request from ${head:-a deleted repository}" ;;
    *) refuse "the event ${GITHUB_EVENT_NAME:-(none)}" ;;
  esac
  echo "self-hosted runner: ${GITHUB_EVENT_NAME} of ${GITHUB_REPOSITORY} is trusted"
}

# Run, not sourced: ci-plan_test.py sources it to replace `stop`, which would end every process of its own user.
if [ "${BASH_SOURCE[0]}" = "$0" ]; then main; fi
