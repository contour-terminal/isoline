#!/bin/bash
# Installs the ephemeral Isoline runner on this Mac (docs/ci.md, "Self-hosted runners"). Run with sudo, the
# credential on stdin; an empty stdin keeps the stored one. XCODE= the Xcode the jobs use (default Xcode-16.4.0.app,
# installed side by side; the owner's selected Xcode is never changed). The supervisor runs under caffeinate -i -s,
# so the Mac does not idle-sleep while the runner waits for or runs a job.
set -euo pipefail
[ "$(id -u)" -eq 0 ] || { echo "run with sudo" >&2; exit 1; }
umask 077
XCODE=${XCODE:-/Applications/Xcode-16.4.0.app}
# The Mac's own node of the developers' Pace fleet, and the pace built for it (docs/ci.md, "Self-hosted runners"): the
# jobs compile through it, sharing the cache of the Mac's local builds. PACE_BIN= the directory of the fleet's pace-cc,
# run in place by the runner user (the Mac's /opt/pace/bin, root:wheel 0755); empty, the jobs compile uncached.
PACE_BIN=${PACE_BIN-/opt/pace/bin}
PACE_NODE=${PACE_NODE:-127.0.0.1:6674}
[ -d "$XCODE/Contents/Developer" ] || { echo "no Xcode at $XCODE" >&2; exit 1; }
VERSION=2.339.0
SHA256=663c02b9a236af59c56083952e19e0e8a92db6118f6dd6bb57f65bb40085d1a0   # actions/runner release page, osx-arm64
etc="/Library/Application Support/isoline-runner"
lib=/usr/local/libexec/isoline-runner

# The credential, root-only; never printed.
install -d -m 0700 -o root -g wheel "$etc"
token=$(cat)
if [ -n "$token" ]; then
  printf 'Authorization: Bearer %s\n' "$token" > "$etc/github-auth.new"
  chmod 0600 "$etc/github-auth.new"; chown root:wheel "$etc/github-auth.new"
  mv -f "$etc/github-auth.new" "$etc/github-auth"
fi
unset token
[ -s "$etc/github-auth" ] || { echo "no credential stored: pipe one in" >&2; exit 1; }

# The user: standard (not admin), hidden, no login shell, home /Users/runner (the hosted image's path), in a group
# of its own: never staff, whose members can read the owner's home (drwxr-x---+ staff).
if ! dscl . read /Groups/runner >/dev/null 2>&1; then dseditgroup -o create -r "Isoline CI runner" runner; fi
gid=$(dscl . read /Groups/runner PrimaryGroupID | awk '{print $2}')
if ! id runner >/dev/null 2>&1; then
  sysadminctl -addUser runner -fullName "Isoline CI runner" -shell /usr/bin/false \
    -password "$(openssl rand -base64 30)" -home /Users/runner
  dscl . create /Users/runner IsHidden 1
fi
dscl . create /Users/runner PrimaryGroupID "$gid"
dseditgroup -o edit -d runner -t user staff 2>/dev/null || true
# com.apple.sharepoint.group.1 lists runner too, as every account: its one member is the nested group everyone. It
# grants SMB access to the owner's Public folder alone, and runner has a random password and no login shell.
# Directory Services caches the old primary group (staff): the checks below would read it.
dscacheutil -flushcache; sleep 2
dseditgroup -o checkmember -m runner admin >/dev/null 2>&1 && { echo "runner must not be an admin" >&2; exit 1; }
dseditgroup -o checkmember -m runner staff >/dev/null 2>&1 && { echo "runner must not be in staff" >&2; exit 1; }
install -d -m 0700 -o runner -g runner /Users/runner

# The pristine runner tree, root-owned; each job gets an APFS clone of it.
# Every directory on the hook's path readable by the runner user, created explicitly: under this script's umask
# 077 a missing /usr/local/libexec came out 0700, the runner could not reach the hook, and it never ran.
[ -d /usr/local/libexec ] || install -d -m 0755 /usr/local/libexec
chmod a+rx /usr/local/libexec
install -d -m 0755 "$lib"
work=$(mktemp -d)
curl -fsSL -o "$work/runner.tgz" \
  "https://github.com/actions/runner/releases/download/v$VERSION/actions-runner-osx-arm64-$VERSION.tar.gz"
echo "$SHA256  $work/runner.tgz" | shasum -a 256 -c -
rm -rf "$lib/actions-runner"; mkdir -p "$lib/actions-runner"
tar -xzf "$work/runner.tgz" -C "$lib/actions-runner"
rm -rf "$work"
chown -R root:wheel "$lib/actions-runner"; chmod -R a+rX "$lib/actions-runner"

paceEnv=""
if [ -n "$PACE_BIN" ]; then
  [ -x "$PACE_BIN/pace-cc" ] || { echo "no pace-cc in $PACE_BIN" >&2; exit 1; }
  paceEnv="ISOLINE_PACE_BIN=$PACE_BIN ISOLINE_PACE_NODE=$PACE_NODE"
fi

# The trust hook: .github/runner/image/job-started.sh, but jq's absolute path; installed at the path whose hook
# alone kills the runner on a refusal.
cat > "$lib/job-started.sh" <<'HOOK'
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
      head=$(/usr/bin/jq -r '.pull_request.head.repo.full_name // ""' "$GITHUB_EVENT_PATH") || refuse "the event does not parse"
      [ "$head" = "$GITHUB_REPOSITORY" ] || refuse "a pull request from ${head:-a deleted repository}" ;;
    *) refuse "the event ${GITHUB_EVENT_NAME:-(none)}" ;;
  esac
  echo "self-hosted runner: ${GITHUB_EVENT_NAME} of ${GITHUB_REPOSITORY} is trusted"
}

# Run, not sourced: ci-plan_test.py sources it to replace `stop`, which would end every process of its own user.
if [ "${BASH_SOURCE[0]}" = "$0" ]; then main; fi
HOOK
chmod 0755 "$lib/job-started.sh"
# The runner resolves and runs the hook as its own user: check that it can, and that the path is the one whose hook
# alone ends the runner on a refusal.
[ "$(sudo -u runner /bin/bash -c "readlink -f '$lib/job-started.sh'")" = "$lib/job-started.sh" ] \
  && sudo -u runner test -r "$lib/job-started.sh" -a -x "$lib/job-started.sh" \
  || { echo "the runner user cannot run $lib/job-started.sh" >&2; exit 1; }

# The supervisor (root): mint, wipe, clone, run one job as runner, repeat.
cat > "$lib/supervise" <<SUPERVISE
#!/bin/bash
set -uo pipefail
slot=\${1:?slot}
auth="$etc/github-auth"
api=https://api.github.com/repos/contour-terminal/isoline/actions/runners
prefix="macbook-\$slot-"
github() { curl -fsS --max-time 30 -H @"\$auth" -H "Accept: application/vnd.github+json" -H "X-GitHub-Api-Version: 2022-11-28" "\$@"; }
# This slot's idle registrations a crash, a stop or a refused DELETE (a 5xx) left behind, before every registration;
# a failure here never blocks registering.
removeStale() {
  for id in \$(github "\$api?per_page=100" | /usr/bin/jq -r --arg p "\$prefix" '.runners[] | select((.name | startswith(\$p)) and (.busy | not)) | .id'); do
    github -X DELETE "\$api/\$id" >/dev/null && echo "removed stale runner \$id" || echo "stale runner \$id stays, for now"
  done
}
# The wait after a failed round (a refused mint, a runner that exited without its job: GitHub's API answering 5xx),
# doubled by each failure in a row up to 15 minutes and reset by a job done, so an outage does not pile up
# registrations at one a minute.
backoff=60
failed() {
  echo "\$1; next attempt in \$backoff s"
  sleep "\$backoff"
  backoff=\$((backoff * 2 > 900 ? 900 : backoff * 2))
}
while true; do
  removeStale
  name="\$prefix\$(date +%Y%m%d-%H%M%S)"
  body=\$(/usr/bin/jq -cn --arg name "\$name" '{name: \$name, runner_group_id: 1, labels: ["self-hosted","macos","arm64","isoline"], work_folder: "/Users/runner/work"}')
  if ! response=\$(github -X POST "\$api/generate-jitconfig" -d "\$body"); then failed "minting failed"; continue; fi
  id=\$(/usr/bin/jq -r '.runner.id' <<< "\$response")
  # A fresh home: nothing of the last job survives (workspace, caches, keychains, tool installs). Only what TCC and SIP
  # protect from root without Full Disk Access stays, and holds no build state: the sandbox containers and
  # containermanagerd's cache. Everything else of ~/Library goes too: Developer (DerivedData, module caches),
  # Caches, Logs, Preferences, Keychains. What survives is logged.
  pkill -9 -u runner 2>/dev/null; sleep 1
  find /Users/runner -mindepth 1 -maxdepth 1 ! -name Library -exec rm -rf {} + 2>/dev/null
  find /Users/runner/Library -mindepth 1 -maxdepth 1 ! -name Containers ! -name ContainerManager \\
    ! -name "Group Containers" ! -name Caches -exec rm -rf {} + 2>/dev/null
  find /Users/runner/Library/Caches -mindepth 1 -maxdepth 1 ! -name com.apple.containermanagerd \\
    -exec rm -rf {} + 2>/dev/null
  echo "kept: \$(cd /Users/runner && find . -mindepth 1 -maxdepth 3 2>/dev/null | sort | tr '\\n' ' ')"
  install -d -m 0700 -o runner -g runner /Users/runner/work
  cp -cR "$lib/actions-runner" /Users/runner/actions-runner && chown -R runner:runner /Users/runner/actions-runner
  echo "runner \$name (\$id) registered, waiting for a job"
  /usr/bin/jq -r '.encoded_jit_config' <<< "\$response" | \\
    /usr/bin/sudo -u runner -H /usr/bin/env -i HOME=/Users/runner USER=runner LOGNAME=runner \\
      PATH=/usr/local/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin LANG=en_US.UTF-8 \\
      DEVELOPER_DIR="$XCODE/Contents/Developer" ImageOS=macos15 \\
      $paceEnv \\
      ACTIONS_RUNNER_HOOK_JOB_STARTED="$lib/job-started.sh" \\
      /usr/sbin/taskpolicy -d throttle \\
      /bin/bash -c 'IFS= read -r ACTIONS_RUNNER_INPUT_JITCONFIG; export ACTIONS_RUNNER_INPUT_JITCONFIG; cd /Users/runner/actions-runner && exec ./run.sh'
  status=\$?
  echo "runner \$name exited (\$status)"
  unset response
  pkill -9 -u runner 2>/dev/null
  github -X DELETE "\$api/\$id" >/dev/null 2>&1 || true
  if [ "\$status" -eq 0 ]; then backoff=60; else failed "runner \$name failed (\$status)"; fi
done
SUPERVISE
chmod 0755 "$lib/supervise"; chown root:wheel "$lib/supervise"

plist=/Library/LaunchDaemons/org.contour-terminal.isoline-runner.1.plist
cat > "$plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>org.contour-terminal.isoline-runner.1</string>
  <key>ProgramArguments</key><array><string>/usr/bin/caffeinate</string><string>-i</string><string>-s</string><string>$lib/supervise</string><string>1</string></array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>ThrottleInterval</key><integer>15</integer>
  <key>Nice</key><integer>10</integer>
  <key>LowPriorityIO</key><true/>
  <key>StandardOutPath</key><string>/var/log/isoline-runner.1.log</string>
  <key>StandardErrorPath</key><string>/var/log/isoline-runner.1.log</string>
</dict></plist>
PLIST
chmod 0644 "$plist"; chown root:wheel "$plist"
# The supervisor's log, rotated by newsyslog: five generations of 10 MB, compressed (G: the name is a glob).
cat > /etc/newsyslog.d/isoline-runner.conf <<'ROTATE'
# logfilename                      [owner:group]  mode  count  size(KB)  when  flags
/var/log/isoline-runner.*.log      root:wheel     644   5      10240     *     GJN
ROTATE
chmod 0644 /etc/newsyslog.d/isoline-runner.conf
launchctl bootout system "$plist" 2>/dev/null || true
launchctl bootstrap system "$plist"
echo "installed; log: /var/log/isoline-runner.1.log"
