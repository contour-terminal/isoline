#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""`isoline run` for wasi:cli/command components (P14a Task 17) and `isoline serve` for wasi:http/service components
(P14b Task 15), end to end in real processes.

    component_run.py --isoline PROGRAM --scratch DIRECTORY [--suite DIRECTORY] CASE
    component_run.py --list-cases

Every case writes its guests as component text (`isoline run` takes text as it takes a binary) from one template,
and runs the real `isoline` binary with the user's directories (XDG_*, APPDATA, LOCALAPPDATA, HOME) pointed into a
fresh directory below SCRATCH, each process under a timeout. The exit status is 0 when the case passed, 77 when it
skipped (CTest's SKIP_RETURN_CODE), else 1. The cases named RunComponent.* run `run`, those named Serve.* `serve`:
these take their guests from the pinned wasi-testsuite (SUITE, filled by the target wasi-testsuite-fetch) and skip
without it, signal the `serve` child they started (never this process), and kill it by its PID when a case fails.
Python standard library only.
"""

import argparse
import http.client
import http.server
import os
import re
import select
import socket
import threading
import time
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

    def __init__(self, isoline, scratch, suite=None):
        self.isoline = isoline
        self.scratch = scratch
        self.suite = suite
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

    def run(self, *arguments, stdin=b"", verb="run"):
        process = subprocess.run([self.isoline, verb, *map(str, arguments)], input=stdin, capture_output=True,
                                 env=self.environment, timeout=TIMEOUT_SECONDS, check=False)
        return Result(process.returncode, process.stdout, process.stderr.decode("utf-8", "replace"))

    def suite_guest(self, name):
        """The pinned wasi-testsuite's guest NAME (`http-service`), or Skip without the suite."""
        path = None if self.suite is None else self.suite / "prebuilt" / f"{name}.wasm"
        if path is None or not path.is_file():
            raise Skip("wasi-testsuite not fetched (target wasi-testsuite-fetch)")
        return path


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
    text = guest("hi", imports='(import "wasi:nonesuch/types@0.3.2" (instance (export "f" (func))))')
    expect(context.run(context.write_guest("nonesuch", text)), 126, stdout=b"",
           stderr_contains=("unsatisfied import `wasi:nonesuch/types@0.3.2`",))


# A component that exports wasi:http/handler and no wasi:cli/run: a service, which `run` refuses for `serve`.
HANDLER_ONLY = """(component
  (core module $m (func (export "f")))
  (core instance $i (instantiate $m))
  (func $f (canon lift (core func $i "f")))
  (instance $h (export "handle" (func $f)))
  (export "wasi:http/handler@0.3.2" (instance $h)))
"""


def case_handler_only_is_126(context):
    expect(context.run(context.write_guest("service", HANDLER_ONLY)), 126, stdout=b"",
           stderr_contains=("not a wasi:cli/command component", "use `isoline serve`"))


def case_default_denies_network(context):
    # The suite's TCP bind test binds and listens on loopback: denied without a network flag (P14b D2), so the
    # guest sees access-denied and fails its own assertion; with --inherit-network it passes.
    path = context.suite_guest("sockets-tcp-bind")
    denied = context.run(path)
    require(denied.status not in (0, 125, 126, 127), f"exit {denied.status} without a grant; {denied.stderr!r}")
    expect(context.run("--inherit-network", path), 0)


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

# `isoline serve` (P14b Task 15). POSIX only: the cases signal the child they started.
SERVING = re.compile(r"^isoline: serving http://127\.0\.0\.1:(\d+)/$")


class Served:
    """An `isoline serve` child: started, its URL read from the first line of its standard error, stopped by SIGINT
    or killed by its PID."""

    def __init__(self, context, *arguments):
        if os.name != "posix":
            raise Skip("the serve cases signal their child, which is POSIX's")
        self.process = subprocess.Popen([context.isoline, "serve", "--listen", "127.0.0.1:0", *map(str, arguments)],
                                        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                        env=context.environment)
        self.first_line = self._line(TIMEOUT_SECONDS)
        match = SERVING.match(self.first_line)
        if not match:
            self.kill()
            raise Failure(f"first stderr line {self.first_line!r}; rest {self.process.stderr.read()!r}")
        self.port = int(match.group(1))

    def _line(self, timeout):
        deadline = time.monotonic() + timeout
        line = b""
        while not line.endswith(b"\n"):
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([self.process.stderr], [], [], left)[0]:
                self.kill()
                raise Failure(f"no stderr line within {timeout} s")
            # Unbuffered, a byte at a time: a buffered read would take more than the line, and select() would then
            # wait for bytes already read.
            byte = os.read(self.process.stderr.fileno(), 1)
            if not byte:
                break
            line += byte
        return line.decode("utf-8", "replace").rstrip("\n")

    def request(self, method, path, body=None):
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=TIMEOUT_SECONDS)
        try:
            connection.request(method, path, body=body)
            response = connection.getresponse()
            return response.status, response.read()
        finally:
            connection.close()

    def interrupt(self):
        """Sends SIGINT and waits for the exit: its status and the rest of its standard error."""
        self.process.send_signal(signal.SIGINT)
        return self.wait()

    def wait(self):
        try:
            _, stderr = self.process.communicate(timeout=TIMEOUT_SECONDS)
        except subprocess.TimeoutExpired:
            self.kill()
            raise
        return self.process.returncode, stderr.decode("utf-8", "replace")

    def kill(self):
        if self.process.poll() is None:
            os.kill(self.process.pid, signal.SIGKILL)
            self.process.wait()


def served(context, *arguments):
    try:
        return Served(context, *arguments)
    except OSError as error:
        raise Failure(f"cannot start isoline serve: {error}") from error


def case_serve_first_line_is_the_url(context):
    server = served(context, context.suite_guest("http-service"))
    try:
        status, body = server.request("GET", "/")
        require((status, body) == (200, b"hey\n"), f"GET / answered {status} {body!r}")
        require(server.request("GET", "/whatever")[0] == 404, "GET /whatever is not 404")
    finally:
        code, stderr = server.interrupt()
    require(code == 0, f"exit {code}; stderr {stderr!r}")


def raw_request(port, text):
    connection = socket.create_connection(("127.0.0.1", port), timeout=TIMEOUT_SECONDS)
    connection.sendall(text)
    return connection


def read_response(connection):
    """One response with a Content-Length, read to its end: its status and body."""
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = connection.recv(4096)
        require(chunk, f"the connection ended within a head: {data!r}")
        data += chunk
    head, _, body = data.partition(b"\r\n\r\n")
    length = 0
    for line in head.split(b"\r\n")[1:]:
        name, _, value = line.partition(b":")
        if name.strip().lower() == b"content-length":
            length = int(value.strip())
    while len(body) < length:
        chunk = connection.recv(4096)
        require(chunk, "the connection ended within a body")
        body += chunk
    return int(head.split(b" ")[1]), body[:length]


def case_serve_sigint_drains_and_exits_zero(context):
    server = served(context, "--drain-timeout", "10s", context.suite_guest("http-service-echo"))
    try:
        # A request in flight: its body arrives in two halves, the second after SIGINT.
        connection = raw_request(server.port, b"POST /echo HTTP/1.1\r\nHost: t\r\nContent-Length: 10\r\n\r\nhello")
        time.sleep(0.5)
        server.process.send_signal(signal.SIGINT)
        time.sleep(0.5)
        require(server.process.poll() is None, "serve exited with a request in flight")
        connection.sendall(b"world")
        status, body = read_response(connection)
        require((status, body) == (200, b"helloworld"), f"answered {status} {body!r}")
        connection.close()
        code, stderr = server.wait()
    finally:
        server.kill()
    require(code == 0, f"exit {code}; stderr {stderr!r}")
    require("interrupt requested" in stderr, f"stderr {stderr!r}")


def case_serve_idle_keep_alive_closed_at_once(context):
    server = served(context, context.suite_guest("http-service"))
    try:
        connection = raw_request(server.port, b"GET / HTTP/1.1\r\nHost: t\r\n\r\n")
        require(read_response(connection) == (200, b"hey\n"), "GET / was not answered")
        asked = time.monotonic()
        server.process.send_signal(signal.SIGINT)
        require(connection.recv(1) == b"", "the idle connection got bytes")
        closed = time.monotonic() - asked
        code, stderr = server.wait()
        exited = time.monotonic() - asked
    finally:
        server.kill()
    require(closed < 0.1, f"the idle connection closed after {closed:.3f} s")
    require(exited < 1.0, f"serve exited after {exited:.3f} s")
    require(code == 0, f"exit {code}; stderr {stderr!r}")


class EchoHandler(http.server.BaseHTTPRequestHandler):
    """The suite runner's `echo-body` endpoint: a POST's body back, 200."""

    protocol_version = "HTTP/1.1"

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("content-length", "0")))
        self.send_response(200)
        self.send_header("content-length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        del format, args


def case_serve_env_and_cli_imports(context):
    # The suite's http-client reads its server from HTTP_SERVER_MAIN through wasi:cli/environment (D9).
    guest_path = context.suite_guest("http-client")
    echo = http.server.ThreadingHTTPServer(("127.0.0.1", 0), EchoHandler)
    thread = threading.Thread(target=echo.serve_forever, daemon=True)
    thread.start()
    try:
        server = served(context, "--env", f"HTTP_SERVER_MAIN=127.0.0.1:{echo.server_address[1]}",
                        "--allow-connect", "127.0.0.1:*", guest_path)
        try:
            status, body = server.request("GET", "/")
        finally:
            code, stderr = server.interrupt()
    finally:
        echo.shutdown()
        thread.join()
    require(status == 200, f"GET / answered {status} {body!r}; stderr {stderr!r}")
    require(code == 0, f"exit {code}; stderr {stderr!r}")


def case_serve_call_log_written(context):
    log = context.scratch / "calls.log"
    server = served(context, "--wasi-call-log", log, context.suite_guest("http-service"))
    try:
        server.request("GET", "/")
    finally:
        code, stderr = server.interrupt()
    require(code == 0, f"exit {code}; stderr {stderr!r}")
    lines = log.read_text(encoding="utf-8").splitlines()
    require("wasi:http/handler#handle export" in lines, f"no handle export in {lines!r}")
    require("wasi:http/types#response.new import" in lines, f"no response.new in {lines!r}")


def case_serve_not_a_service_is_126(context):
    result = context.run(context.write_guest("hello", guest("hi")), verb="serve")
    expect(result, 126, stdout=b"", stderr_contains=("not a wasi:http/service component",))


# The wasi:http service guest of the host's own tests (src/isoline/wasi/http/testing/HttpServiceGuest.hpp), read
# from the header so that one text serves both: `/ok` answers, `/spin` loops for ever before answering, `/linger`
# waits for ever after its response.
SERVICE_GUEST_HEADER = Path(__file__).resolve().parents[2] / "src/isoline/wasi/http/testing/HttpServiceGuest.hpp"


def service_guest(context):
    text = SERVICE_GUEST_HEADER.read_text(encoding="utf-8")
    marker = 'HttpServiceGuest = std::string_view { R"('
    start = text.index(marker) + len(marker)
    return context.write_guest("service", text[start:text.index(')" };', start)])


def concurrently(*calls):
    """Runs each call on a thread of its own: their results, in order, and when each ended (monotonic)."""
    results = [None] * len(calls)
    ended = [None] * len(calls)

    def run(index, call):
        try:
            results[index] = call()
        except OSError as error:
            results[index] = error
        ended[index] = time.monotonic()

    threads = [threading.Thread(target=run, args=(index, call)) for index, call in enumerate(calls)]
    for thread in threads:
        thread.start()
        time.sleep(0.05)
    for thread in threads:
        thread.join(TIMEOUT_SECONDS)
    return results, ended


def case_serve_cpu_spinner_interrupted(context):
    server = served(context, "--request-timeout", "1s", service_guest(context))
    try:
        started = time.monotonic()
        (spin, ok), _ = concurrently(lambda: server.request("GET", "/spin"), lambda: server.request("GET", "/ok"))
        elapsed = time.monotonic() - started
    finally:
        code, stderr = server.interrupt()
    require(spin[0] == 500, f"/spin answered {spin!r}")
    require(ok == (200, b"ok\n"), f"/ok answered {ok!r}")
    require(elapsed < 3.0, f"took {elapsed:.3f} s")
    require(code == 0, f"exit {code}; stderr {stderr!r}")


def case_serve_starved_request_served(context):
    # /ok and /spin reach the loop in one turn: /ok's store is made and its deadline armed before /spin's guest
    # takes the loop's one thread until its own deadline, a little later. /ok could not run meanwhile, so that
    # time is not charged to it: it is answered whole once the spinner was interrupted.
    server = served(context, "--request-timeout", "1s", service_guest(context))
    try:
        connections = [socket.create_connection(("127.0.0.1", server.port), timeout=TIMEOUT_SECONDS)
                       for _ in range(2)]
        time.sleep(0.1)  # Both accepted: their heads now arrive in one turn of the loop.
        for connection, path in zip(connections, ("/ok", "/spin")):
            connection.sendall(f"GET {path} HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n".encode())
        answers = []
        for connection in connections:
            with connection:
                answer = b""
                while chunk := connection.recv(65536):
                    answer += chunk
                answers.append(answer)
    finally:
        code, stderr = server.interrupt()
    ok, spin = answers
    require(spin.startswith(b"HTTP/1.1 500 "), f"/spin answered {spin!r}")
    # The chunked body whole: its one chunk, then the last chunk and the end of the (empty) trailers.
    require(ok.startswith(b"HTTP/1.1 200 ") and b"\r\n\r\n3\r\nok\n\r\n0\r\n" in ok and ok.endswith(b"\r\n\r\n"),
            f"/ok answered {ok!r}")
    require(code == 0, f"exit {code}; stderr {stderr!r}")


def case_serve_sleeper_interrupted(context):
    # A handler asleep in monotonic-clock.wait-for runs no guest code: the host's loop sees the deadline itself,
    # answers 500 and releases the one slot, so the next request is served.
    server = served(context, "--request-timeout", "1s", "--max-concurrent-requests", "1", service_guest(context))
    try:
        started = time.monotonic()
        sleep = server.request("GET", "/sleep")
        elapsed = time.monotonic() - started
        ok = server.request("GET", "/ok")
    finally:
        code, stderr = server.interrupt()
    require(sleep[0] == 500, f"/sleep answered {sleep!r}")
    require(elapsed < 3.0, f"took {elapsed:.3f} s")
    require(ok == (200, b"ok\n"), f"/ok answered {ok!r}")
    require(code == 0, f"exit {code}; stderr {stderr!r}")


def case_serve_lingering_task_ended(context):
    # One store at a time: the next request gets one only once the lingering store went, after the grace.
    server = served(context, "--max-concurrent-requests", "1", "--post-response-grace", "500ms",
                    service_guest(context))
    try:
        require(server.request("GET", "/linger") == (200, b"ok\n"), "/linger was not answered")
        started = time.monotonic()
        answer = server.request("GET", "/ok")
        elapsed = time.monotonic() - started
    finally:
        code, stderr = server.interrupt()
    require(answer == (200, b"ok\n"), f"/ok answered {answer!r}")
    require(elapsed < 3.0, f"the next store came after {elapsed:.3f} s")
    require(code == 0, f"exit {code}; stderr {stderr!r}")


def case_serve_stores_freed_after_response(context):
    server = served(context, "--max-concurrent-requests", "1", "--max-queued-requests", "1", service_guest(context))
    try:
        answers = [server.request("GET", "/ok") for _ in range(50)]
    finally:
        code, stderr = server.interrupt()
    require(all(answer == (200, b"ok\n") for answer in answers), f"answers {set(answers)!r}")
    require(code == 0, f"exit {code}; stderr {stderr!r}")


def case_serve_queue_then_503(context):
    server = served(context, "--max-concurrent-requests", "1", "--max-queued-requests", "1",
                    "--post-response-grace", "1s", service_guest(context))
    try:
        results, _ = concurrently(*[lambda: server.request("GET", "/linger")] * 3)
    finally:
        code, stderr = server.interrupt()
    statuses = sorted(result[0] if isinstance(result, tuple) else 0 for result in results)
    require(statuses == [200, 200, 503], f"statuses {statuses!r}; results {results!r}")
    require(code == 0, f"exit {code}; stderr {stderr!r}")


STORE_BYTES = re.compile(r"^isoline: each request's store may take (\d+) bytes")


def case_serve_memory_budget_admits(context):
    guest_path = service_guest(context)
    probe = served(context, guest_path)
    line = probe._line(TIMEOUT_SECONDS)
    probe.interrupt()
    match = STORE_BYTES.match(line)
    require(match, f"second stderr line {line!r}")
    budget = int(match.group(1)) * 5 // 2
    server = served(context, "--memory-budget", f"{budget}B", "--post-response-grace", "1s", guest_path)
    try:
        started = time.monotonic()
        results, ended = concurrently(*[lambda: server.request("GET", "/linger")] * 3)
    finally:
        code, stderr = server.interrupt()
    require(all(result == (200, b"ok\n") for result in results), f"results {results!r}")
    times = sorted(end - started for end in ended)
    require(times[2] - times[0] >= 0.8, f"the third store was not queued: {times!r}")
    require(code == 0, f"exit {code}; stderr {stderr!r}")


def case_serve_drain_overrun_interrupts(context):
    server = served(context, "--drain-timeout", "1s", context.suite_guest("http-service-echo"))
    try:
        # A request whose body never ends: its store waits for it when the drain runs out.
        connection = raw_request(server.port, b"POST /echo HTTP/1.1\r\nHost: t\r\nContent-Length: 10\r\n\r\nhello")
        time.sleep(0.5)
        asked = time.monotonic()
        server.process.send_signal(signal.SIGINT)
        code, stderr = server.wait()
        elapsed = time.monotonic() - asked
        connection.close()
    finally:
        server.kill()
    require(code == 0, f"exit {code}; stderr {stderr!r}")
    require(elapsed < 4.0, f"exited after {elapsed:.3f} s")
    require("1 closed at the drain timeout, 1 stores interrupted" in stderr, f"stderr {stderr!r}")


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
    "handlerOnlyIs126": case_handler_only_is_126,
    "defaultDeniesNetwork": case_default_denies_network,
}

# `serve`'s cases, registered as Serve.<name>.
SERVE_CASES = {
    "firstLineIsTheUrl": case_serve_first_line_is_the_url,
    "sigintDrainsAndExitsZero": case_serve_sigint_drains_and_exits_zero,
    "idleKeepAliveClosedAtOnce": case_serve_idle_keep_alive_closed_at_once,
    "envAndCliImports": case_serve_env_and_cli_imports,
    "callLogWritten": case_serve_call_log_written,
    "notAServiceIs126": case_serve_not_a_service_is_126,
    "cpuSpinnerInterrupted": case_serve_cpu_spinner_interrupted,
    "starvedRequestServed": case_serve_starved_request_served,
    "sleeperInterrupted": case_serve_sleeper_interrupted,
    "lingeringTaskEnded": case_serve_lingering_task_ended,
    "storesFreedAfterResponse": case_serve_stores_freed_after_response,
    "queueThen503": case_serve_queue_then_503,
    "memoryBudgetAdmits": case_serve_memory_budget_admits,
    "drainOverrunInterrupts": case_serve_drain_overrun_interrupts,
}

# Every case by its CTest name.
ALL_CASES = {**{f"RunComponent.{name}": case for name, case in CASES.items()},
             **{f"Serve.{name}": case for name, case in SERVE_CASES.items()}}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--isoline")
    parser.add_argument("--scratch", type=Path)
    parser.add_argument("--suite", type=Path)
    parser.add_argument("--list-cases", action="store_true")
    parser.add_argument("case", nargs="?")
    options = parser.parse_args()
    if options.list_cases:
        print("\n".join(ALL_CASES))
        return 0
    if options.case not in ALL_CASES or not options.isoline or not options.scratch:
        parser.error("give --isoline, --scratch and one case of --list-cases")
    scratch = options.scratch.resolve()
    shutil.rmtree(scratch, ignore_errors=True)
    scratch.mkdir(parents=True)
    try:
        ALL_CASES[options.case](Context(options.isoline, scratch, options.suite))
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
