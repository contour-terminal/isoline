#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# The self-hosted runner's trust rule (docs/ci.md, "Self-hosted runners"), checked before any step of a job: a
# fork's pull request runs the fork's workflow file, which could name this runner's labels itself, so the rule is
# enforced here, in the image, and not only by scripts/ci-plan.py's routing. Trusted: a push to master or a
# train/* branch, a dispatch, the schedule, a merge group, and a pull request whose head is a branch of this
# repository. Anything else fails the job before it runs anything; so does an event that cannot be read.
set -euo pipefail
refuse() { echo "::error title=self-hosted runner::$*: this runner takes trusted runs only (docs/ci.md)"; exit 1; }
[ -n "${GITHUB_REPOSITORY:-}" ] && [ -r "${GITHUB_EVENT_PATH:-}" ] || refuse "the job's event cannot be read"
case "${GITHUB_EVENT_NAME:-}" in
  workflow_dispatch | schedule | merge_group) ;;
  push)
    case "${GITHUB_REF:-}" in
      refs/heads/master | refs/heads/train/*) ;;
      *) refuse "a push to ${GITHUB_REF:-an unknown ref}" ;;
    esac ;;
  pull_request)
    head=$(jq -r '.pull_request.head.repo.full_name // ""' "$GITHUB_EVENT_PATH")
    [ "$head" = "$GITHUB_REPOSITORY" ] || refuse "a pull request from ${head:-a deleted repository}" ;;
  *) refuse "the event ${GITHUB_EVENT_NAME:-(none)}" ;;
esac
echo "self-hosted runner: ${GITHUB_EVENT_NAME} of ${GITHUB_REPOSITORY} is trusted"
