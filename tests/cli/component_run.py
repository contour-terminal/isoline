#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""`isoline run` for wasi:cli/command components (P14a Task 17), end to end in real processes.

    component_run.py --isoline PROGRAM --scratch DIRECTORY CASE
    component_run.py --list-cases

Every case writes its guests as component text (`isoline run` takes text as it takes a binary) from one template,
and runs the real `isoline` binary with the user's directories (XDG_*, APPDATA, LOCALAPPDATA, HOME) pointed into a
fresh directory below SCRATCH, each process under a timeout. The exit status is 0 when the case passed, 77 when it
skipped (CTest's SKIP_RETURN_CODE), else 1. Python standard library only.
"""

import argparse
import os
import shutil
import signal
import stat
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

TIMEOUT_SECONDS = 120
SKIPPED = 77
MEBIBYTE = 1024 * 1024

# The guest's actions after it wrote its bytes, one row each: what `run` does last.
ACTIONS = {
    "ok": "(call $return (i32.const 0))",
    "err": "(call $return (i32.const 1))",
    "exit-ok": "(call $exit (i32.const 0)) (call $return (i32.const 0))",
    "exit-err": "(call $exit (i32.const 1)) (call $return (i32.const 0))",
    "trap": "unreachable",
}

# A command that writes BYTES bytes of memory (TEXT at address 0, zeros after it) to standard output through one
# stream, waiting for each write, then does ACTION. Its scratch for waits lies above the 1 MiB it may write.
GUEST = r"""(component
  (type $s (stream u8))
  (type $ec (enum "io" "illegal-byte-sequence" "pipe"))
  @IMPORTS@
  (import "wasi:cli/stdout@0.3.2" (instance $stdout
    (export "error-code" (type $e (eq $ec)))
    (type $fe (future (result (error $e))))
    (export "write-via-stream" (func (param "data" (stream u8)) (result $fe)))))
  (import "wasi:cli/exit@0.3.2" (instance $exit
    (export "exit" (func (param "status" (result))))
    (export "exit-with-code" (func (param "status-code" u8)))))
  (alias export $stdout "write-via-stream" (func $write-via-stream))
  (alias export $exit "exit" (func $exit))
  (alias export $exit "exit-with-code" (func $exit-with-code))
  (core module $libc (memory (export "mem") 18))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $write-via-stream-l (canon lower (func $write-via-stream)))
  (core func $exit-l (canon lower (func $exit)))
  (core func $exit-with-code-l (canon lower (func $exit-with-code)))
  (core func $new (canon stream.new $s))
  (core func $write (canon stream.write $s async (memory $mem)))
  (core func $drop-writable (canon stream.drop-writable $s))
  (core func $return (canon task.return (result (result))))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "mem" (memory 18))
    (import "" "return" (func $return (param i32)))
    (import "" "write-via-stream" (func $write-via-stream (param i32) (result i32)))
    (import "" "exit" (func $exit (param i32)))
    (import "" "exit-with-code" (func $exit-with-code (param i32)))
    (import "" "new" (func $new (result i64)))
    (import "" "write" (func $write (param i32 i32 i32) (result i32)))
    (import "" "drop-writable" (func $drop-writable (param i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (data (i32.const 0) "@TEXT@")
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 1100000)))
      (call $join (local.get $end) (i32.const 0))
      (i32.load (i32.const 1100004)))
    (func (export "run")
      (local $pair i64) (local $out i32) (local $left i32) (local $at i32) (local $payload i32) (local $count i32)
      (local.set $left (i32.const @BYTES@))
      (if (local.get $left) (then
        (local.set $pair (call $new))
        (local.set $out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
        (drop (call $write-via-stream (i32.wrap_i64 (local.get $pair))))
        (block $done
          (loop $more
            (local.set $payload
              (call $await (local.get $out) (call $write (local.get $out) (local.get $at) (local.get $left))))
            (local.set $count (i32.shr_u (local.get $payload) (i32.const 4)))
            (local.set $at (i32.add (local.get $at) (local.get $count)))
            (local.set $left (i32.sub (local.get $left) (local.get $count)))
            (br_if $done (i32.eqz (local.get $left)))
            (br_if $done (i32.ne (i32.and (local.get $payload) (i32.const 15)) (i32.const 0)))
            (br $more)))
        (call $drop-writable (local.get $out))))
      @ACTION@))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "return" (func $return))
    (export "write-via-stream" (func $write-via-stream-l))
    (export "exit" (func $exit-l))
    (export "exit-with-code" (func $exit-with-code-l))
    (export "new" (func $new))
    (export "write" (func $write))
    (export "drop-writable" (func $drop-writable))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance)))
"""


class Skip(Exception):
    """A case that cannot run here, with the reason."""


class Failure(Exception):
    """An expectation that does not hold."""


@dataclass(frozen=True)
class Result:
    status: int
    stdout: bytes
    stderr: str


def require(condition, message):
    if not condition:
        raise Failure(message)


def guest(text="", byte_count=None, action="ok", imports=""):
    """The text of a command writing text (or byte_count bytes) and then doing action (an ACTIONS row, or an
    `exit-with-code` status as an int)."""
    count = len(text) if byte_count is None else byte_count
    final = f"(call $exit-with-code (i32.const {action})) (call $return (i32.const 0))" \
        if isinstance(action, int) else ACTIONS[action]
    return (GUEST.replace("@IMPORTS@", imports).replace("@TEXT@", text).replace("@BYTES@", str(count))
            .replace("@ACTION@", final))


class Context:
    """The isoline binary, run in one home directory."""

    def __init__(self, isoline, scratch):
        self.isoline = isoline
        self.scratch = scratch
        self.home = scratch / "home"
        self.config = scratch / "config"
        self.environment = {name: value for name, value in os.environ.items() if not name.startswith("CONTOUR_")}
        self.environment.update({"HOME": str(self.home), "XDG_CONFIG_HOME": str(self.config),
                                 "XDG_CACHE_HOME": str(scratch / "cache"), "APPDATA": str(scratch / "appdata"),
                                 "LOCALAPPDATA": str(scratch / "localappdata")})
        self.home.mkdir(parents=True)

    @property
    def key_home(self):
        """The user directory the key directory lies in: %LOCALAPPDATA% on Windows, beside the cache, and
        $XDG_CONFIG_HOME elsewhere (src/isoline/cli/UserDirectories.hpp)."""
        return self.scratch / "localappdata" if os.name == "nt" else self.config

    @property
    def key_home_variable(self):
        return "LOCALAPPDATA" if os.name == "nt" else "XDG_CONFIG_HOME"

    @property
    def key_directory(self):
        return self.key_home / "isoline" / "key" if os.name == "nt" else self.config / "isoline"

    def write_guest(self, name, text):
        path = self.scratch / f"{name}.wat"
        path.write_text(text, encoding="utf-8")
        return path

    def run(self, *arguments, stdin=b""):
        process = subprocess.run([self.isoline, "run", *map(str, arguments)], input=stdin, capture_output=True,
                                 env=self.environment, timeout=TIMEOUT_SECONDS, check=False)
        return Result(process.returncode, process.stdout, process.stderr.decode("utf-8", "replace"))


def expect(result, status, stdout=None, stderr_contains=()):
    require(result.status == status, f"exit {result.status}, expected {status}; stderr: {result.stderr!r}")
    if stdout is not None:
        require(result.stdout == stdout, f"stdout {result.stdout[:80]!r}, expected {stdout[:80]!r}")
    # A path is compared with its separators spelled `/`: on Windows the tool reports a grant as it opened it.
    stderr = result.stderr.replace("\\", "/")
    for text in stderr_contains:
        require(text.replace("\\", "/") in stderr, f"stderr {result.stderr!r} lacks {text!r}")


def case_hello_world(context):
    expect(context.run(context.write_guest("hello", guest("hi"))), 0, stdout=b"hi")


def case_exit_status_pass_through(context):
    for code in (0, 1, 42, 125, 126, 127):
        result = context.run(context.write_guest(f"exit{code}", guest(action=code)))
        expect(result, code, stdout=b"")
        require("isoline:" not in result.stderr, f"exit {code}: stderr {result.stderr!r}")
    expect(context.run(context.write_guest("exitok", guest(action="exit-ok"))), 0)
    expect(context.run(context.write_guest("exiterr", guest(action="exit-err"))), 1)


def case_trap_is_134(context):
    expect(context.run(context.write_guest("trap", guest("before", action="trap"))), 134, stdout=b"before",
           stderr_contains=("trap:",))


def case_run_err_is_1(context):
    expect(context.run(context.write_guest("err", guest(action="err"))), 1, stdout=b"")


def case_key_directory_grant_refused(context):
    path = context.write_guest("hello", guest("hi"))
    key = context.key_directory
    for option, grant in (("--dir", context.key_home), ("--read-only-dir", key)):
        result = context.run(option, grant, path)
        expect(result, 125, stdout=b"", stderr_contains=(str(grant), str(key)))
    # A symbolic link on the key's path: the key's home variable names a link to data/config.
    data = context.scratch / "data"
    (data / "config").mkdir(parents=True)
    link = context.scratch / "linked-config"
    try:
        link.symlink_to(data / "config", target_is_directory=True)
    except OSError as error:
        raise Skip(f"no symbolic link: {error}") from error
    context.environment[context.key_home_variable] = str(link)
    expect(context.run("--read-only-dir", data, path), 125, stdout=b"", stderr_contains=(str(data),))
    require((data / "config" / "isoline").is_dir(), "the key directory was not made beneath the link")


def case_key_created_before_grants(context):
    require(not context.key_directory.exists(), "a fresh home has a key directory")
    context.key_home.mkdir(parents=True)
    result = context.run("--no-cache", "--dir", context.key_home, context.write_guest("hello", guest("hi")))
    expect(result, 125, stdout=b"", stderr_contains=(str(context.key_home),))
    require(context.key_directory.is_dir(), "the key directory was not made before the grant was checked")
    if os.name == "posix":
        mode = stat.S_IMODE(context.key_directory.stat().st_mode)
        require(mode & 0o077 == 0, f"the key directory's mode is {oct(mode)}")


def case_broken_pipe(context):
    if os.name != "posix":
        raise Skip("SIGPIPE is POSIX's")
    path = context.write_guest("writer", guest(byte_count=MEBIBYTE))
    process = subprocess.Popen([context.isoline, "run", str(path)], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               stdin=subprocess.DEVNULL, env=context.environment)
    first = process.stdout.read(1)
    process.stdout.close()
    try:
        _, stderr = process.communicate(timeout=TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired:
        process.kill()
        raise
    require(first == b"\0", f"read {first!r}")
    require(process.returncode != -signal.SIGPIPE, "isoline died by SIGPIPE")
    require(process.returncode == 0, f"exit {process.returncode}; stderr: {stderr!r}")


def case_not_a_command(context):
    expect(context.run(context.write_guest("empty", "(component)")), 126, stdout=b"",
           stderr_contains=("not a wasi:cli/command component",))


def case_unsatisfied_import_named(context):
    text = guest("hi", imports='(import "wasi:sockets/types@0.3.2" (instance (export "f" (func))))')
    expect(context.run(context.write_guest("sockets", text)), 126, stdout=b"",
           stderr_contains=("wasi:sockets/types@0.3.2", "not implemented in this build"))


def case_prepare_only(context):
    expect(context.run("--prepare-only", context.write_guest("hello", guest("hi"))), 0, stdout=b"")


def case_invoke_refused(context):
    expect(context.run(context.write_guest("hello", guest("hi")), "--invoke", "run"), 126, stdout=b"")


def case_stdout_written_before_exit(context):
    result = context.run(context.write_guest("big", guest(byte_count=MEBIBYTE, action=3)))
    expect(result, 3)
    require(len(result.stdout) == MEBIBYTE, f"{len(result.stdout)} bytes on stdout")



def case_call_log_written(context):
    log = context.scratch / "calls.log"
    expect(context.run("--wasi-call-log", log, context.write_guest("hello", guest("hi"))), 0, stdout=b"hi")
    lines = log.read_text(encoding="utf-8").splitlines()
    require("wasi:cli/run#run export" in lines, f"no run export in {lines!r}")
    require(any(line.endswith(" import") for line in lines), f"no import in {lines!r}")


def case_call_log_unwritable(context):
    log = context.scratch / "missing" / "calls.log"
    expect(context.run("--wasi-call-log", log, context.write_guest("hello", guest("hi"))), 125,
           stderr_contains=("cannot write the call log",))


def case_missing_grant_refused(context):
    missing = context.scratch / "missing"
    expect(context.run("--dir", missing, context.write_guest("hello", guest("hi"))), 125, stdout=b"",
           stderr_contains=("cannot open the granted directory", str(missing)))


def case_malformed_grant_refused(context):
    path = context.write_guest("hello", guest("hi"))
    expect(context.run("--env", "=value", path), 125, stdout=b"", stderr_contains=("names no variable",))


def case_invalid_component_refused(context):
    text = "(component (core module (func (result i32))))"
    expect(context.run(context.write_guest("invalid", text)), 126, stdout=b"")

CASES = {
    "helloWorld": case_hello_world,
    "exitStatusPassThrough": case_exit_status_pass_through,
    "trapIs134": case_trap_is_134,
    "runErrIs1": case_run_err_is_1,
    "keyDirectoryGrantRefused": case_key_directory_grant_refused,
    "keyCreatedBeforeGrants": case_key_created_before_grants,
    "brokenPipe": case_broken_pipe,
    "notACommand": case_not_a_command,
    "unsatisfiedImportNamed": case_unsatisfied_import_named,
    "prepareOnly": case_prepare_only,
    "invokeRefused": case_invoke_refused,
    "stdoutWrittenBeforeExit": case_stdout_written_before_exit,
    "callLogWritten": case_call_log_written,
    "callLogUnwritable": case_call_log_unwritable,
    "missingGrantRefused": case_missing_grant_refused,
    "malformedGrantRefused": case_malformed_grant_refused,
    "invalidComponentRefused": case_invalid_component_refused,
}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--isoline")
    parser.add_argument("--scratch", type=Path)
    parser.add_argument("--list-cases", action="store_true")
    parser.add_argument("case", nargs="?")
    options = parser.parse_args()
    if options.list_cases:
        print("\n".join(CASES))
        return 0
    if options.case not in CASES or not options.isoline or not options.scratch:
        parser.error("give --isoline, --scratch and one case of --list-cases")
    scratch = options.scratch.resolve()
    shutil.rmtree(scratch, ignore_errors=True)
    scratch.mkdir(parents=True)
    try:
        CASES[options.case](Context(options.isoline, scratch))
    except Skip as skip:
        print(f"SKIP {options.case}: {skip}")
        return SKIPPED
    except Failure as failure:
        print(f"FAIL {options.case}: {failure}")
        return 1
    print(f"PASS {options.case}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
