#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A client of `isoline debug` that shares no code with it: the Debug Adapter Protocol over the process's two
pipes, and the sessions of the end-to-end test (CTest `dap-end-to-end`, label `e2e`).

    client.py --isoline PATH --source-root PATH [--emulator CMD] [--timeout SECONDS] [--trace FILE]
              [--only NAME]

Every wait has a bound, and nothing sleeps. A session ends with `disconnect` while this client keeps both pipes
open: the server must end by itself. Lines of the guests are found by their text, so that no number is written
here. The standard library only, so that it runs wherever CMake finds a Python, Windows included.
"""

import argparse
import json
import os
import queue
import subprocess
import sys
import threading
import time


class Failed(Exception):
    """What a session expected and did not get."""


def check(condition, what):
    if not condition:
        raise Failed(what)


class Server:
    """One `isoline debug` process and the messages that go to it and come from it."""

    def __init__(self, command, timeout, trace):
        self._timeout = timeout
        self._trace = trace
        self._sequence = 0
        self._received = queue.Queue()  # Messages; then None, or the Failed that ended the reading.
        self._waiting = []  # Messages read that nobody has asked for yet.
        self._diagnostics = []
        self.output = {}  # The text of the `output` events, by category.
        self._process = subprocess.Popen(
            command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE
        )
        # Threads, because a pipe cannot be waited for with a bound on every system.
        self._readers = [
            threading.Thread(target=self._read, daemon=True),
            threading.Thread(target=self._drain, daemon=True),
        ]
        for reader in self._readers:
            reader.start()

    def _read(self):
        stream = self._process.stdout
        try:
            while True:
                header = b""
                while not header.endswith(b"\r\n\r\n"):
                    byte = stream.read(1)
                    if not byte:
                        check(not header, "the server's output ended inside a header: %r" % header)
                        self._received.put(None)
                        return
                    header += byte
                    check(len(header) <= 256, "no frame on the server's output: %r" % header)
                name, _, value = header[:-4].partition(b":")
                check(name == b"Content-Length", "an unknown header: %r" % header)
                length = int(value)
                body = stream.read(length)
                check(len(body) == length, "the server's output ended inside a message")
                self._received.put(json.loads(body.decode("utf-8")))
        except Exception as error:  # Every fault of the framing is the waiting side's to report.
            self._received.put(Failed("reading the server's output: %s" % error))

    def _drain(self):
        for line in self._process.stderr:
            self._diagnostics.append(line.decode("utf-8", "replace"))

    def _note(self, direction, message):
        if self._trace is not None:
            self._trace.write("%s %s\n" % (direction, json.dumps(message, sort_keys=True)))
            self._trace.flush()

    def request(self, command, arguments=None):
        """Sends a request. @return Its sequence number."""
        self._sequence += 1
        message = {"seq": self._sequence, "type": "request", "command": command}
        if arguments is not None:
            message["arguments"] = arguments
        self._note("->", message)
        body = json.dumps(message).encode("utf-8")
        self._process.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self._process.stdin.flush()
        return self._sequence

    def _wait(self, wanted, what):
        """The first message not yet taken that `wanted` takes."""
        for index, message in enumerate(self._waiting):
            if wanted(message):
                return self._waiting.pop(index)
        deadline = time.monotonic() + self._timeout
        while True:
            try:
                message = self._received.get(timeout=max(0.0, deadline - time.monotonic()))
            except queue.Empty:
                raise Failed("no %s within %s s" % (what, self._timeout)) from None
            if isinstance(message, Failed):
                raise message
            check(message is not None, "the server's output ended while this client waited for %s" % what)
            self._note("<-", message)
            if message.get("type") == "event" and message.get("event") == "output":
                body = message["body"]
                category = body.get("category", "console")
                self.output[category] = self.output.get(category, "") + body["output"]
                continue
            if wanted(message):
                return message
            self._waiting.append(message)

    def answer(self, sequence, command):
        """The response to a request, which must be a success. @return Its body."""
        response = self._wait(
            lambda message: message.get("type") == "response" and message.get("request_seq") == sequence,
            "response to `%s`" % command,
        )
        check(response["success"], "`%s` failed: %s" % (command, json.dumps(response)))
        return response.get("body", {})

    def call(self, command, arguments=None):
        return self.answer(self.request(command, arguments), command)

    def event(self, name):
        """The next event of a name. @return Its body."""
        message = self._wait(
            lambda candidate: candidate.get("type") == "event" and candidate.get("event") == name,
            "`%s` event" % name,
        )
        return message.get("body", {})

    def untaken_events(self, name):
        return [m for m in self._waiting if m.get("type") == "event" and m.get("event") == name]

    def end_by_itself(self):
        """Waits for the process to exit while both of its pipes stay open. @return Its exit status."""
        try:
            status = self._process.wait(timeout=self._timeout)
        except subprocess.TimeoutExpired:
            raise Failed("the server did not end by itself within %s s" % self._timeout) from None
        for reader in self._readers:
            reader.join(self._timeout)
            check(not reader.is_alive(), "a pipe of the server is still open after it ended")
        return status

    def close(self):
        """Ends the process where a session failed, and frees the pipes."""
        if self._process.poll() is None:
            self._process.kill()
            self._process.wait(self._timeout)
        for reader in self._readers:
            reader.join(self._timeout)
        for pipe in (self._process.stdin, self._process.stdout, self._process.stderr):
            try:
                pipe.close()
            except OSError:  # A request the server never read is still in the buffer.
                pass

    def diagnostics(self):
        return "".join(self._diagnostics)


class Source:
    """A guest's source file, as the client has it."""

    def __init__(self, path):
        self.path = os.path.abspath(path)
        with open(path, encoding="utf-8") as file:
            self._lines = file.read().split("\n")

    def line_of(self, text, after=0):
        """The number of the first line behind line `after` that holds `text`, counted from 1."""
        for number, line in enumerate(self._lines[after:], after + 1):
            if text in line:
                return number
        raise Failed("no line of %s holds %r" % (self.path, text))


def same_file(one, other):
    return os.path.normcase(os.path.normpath(one)) == os.path.normcase(os.path.normpath(other))


def start(server, program, source, wanted, more):
    """Initializes, launches `program` and sets breakpoints, pairs of a line and a condition or None, up to the
    first stop. @return The thread."""
    capabilities = server.call(
        "initialize", {"adapterID": "isoline", "linesStartAt1": True, "columnsStartAt1": True}
    )
    check(capabilities.get("supportsSetVariable"), "the server does not set variables")
    arguments = {"program": program, "sourceMap": [["/guest", os.path.dirname(source.path)]]}
    arguments.update(more)
    launch = server.request("launch", arguments)
    server.event("initialized")
    requested = [{"line": line} if condition is None else {"line": line, "condition": condition}
                 for line, condition in wanted]
    breakpoints = server.call("setBreakpoints", {"source": {"path": source.path}, "breakpoints": requested})[
        "breakpoints"
    ]
    check(len(breakpoints) == len(wanted), "not one breakpoint each: %s" % breakpoints)
    for given, (line, _) in zip(breakpoints, wanted):
        check(given["verified"] and given["line"] == line, "no breakpoint on line %s: %s" % (line, given))
    server.call("configurationDone")
    server.answer(launch, "launch")
    stopped = server.event("stopped")
    check(stopped["reason"] == "breakpoint", "stopped for %s" % stopped)
    return stopped["threadId"]


def top_frame(server, thread, source, line):
    """The innermost frame of a stopped thread, which must stand on `line` of `source`."""
    threads = server.call("threads")["threads"]
    check(any(entry["id"] == thread for entry in threads), "thread %s is not in %s" % (thread, threads))
    frame = server.call("stackTrace", {"threadId": thread})["stackFrames"][0]
    check(same_file(frame["source"]["path"], source.path), "the frame is in %s" % frame)
    check(frame["line"] == line, "stopped on line %s, not %s" % (frame["line"], line))
    return frame


def evaluate(server, frame, expression):
    return server.call("evaluate", {"expression": expression, "frameId": frame["id"], "context": "watch"})


def children(server, reference):
    check(reference > 0, "a value without children")
    return {v["name"]: v for v in server.call("variables", {"variablesReference": reference})["variables"]}


def scope_with(server, frame, name):
    """The reference of the scope of a frame that has a variable `name`."""
    scopes = server.call("scopes", {"frameId": frame["id"]})["scopes"]
    for scope in scopes:
        if not scope.get("expensive") and name in children(server, scope["variablesReference"]):
            return scope["variablesReference"]
    raise Failed("no scope has %r: %s" % (name, scopes))


def step_over(server, thread):
    server.call("next", {"threadId": thread})
    stopped = server.event("stopped")
    check(stopped["reason"] == "step", "stopped for %s" % stopped)


def finish(server, thread, expected_exit):
    """Lets the program run to its end, disconnects, and waits for the server to end by itself."""
    server.call("continue", {"threadId": thread})
    exited = server.event("exited")
    server.event("terminated")
    check(exited["exitCode"] == expected_exit, "the program exited with %s" % exited["exitCode"])
    check(not server.untaken_events("stopped"), "a stop nobody expected")
    server.call("disconnect")
    status = server.end_by_itself()
    check(status == 0, "the server exited with %s" % status)


def core_module(server, root):
    """A C++ core module, a reactor: a std::map is
    read, an element of a std::vector is changed, and the guest's own check of that element then gives another
    result."""
    guests = os.path.join(root, "tests", "debug-guests")
    source = Source(os.path.join(guests, "containers.cpp"))
    first = source.line_of("// stop: globals")
    line = source.line_of("EXPECT(", first)
    program = os.path.join(guests, "containers-o0-v4.wasm")
    wanted = [(line, None)]
    thread = start(server, program, source, wanted, {"invoke": "run"})
    frame = top_frame(server, thread, source, line)

    entries = children(server, evaluate(server, frame, "globalMap")["variablesReference"])
    values = {name: entry["value"] for name, entry in entries.items() if name.startswith("[") and name[1].isdigit()}
    check(values == {"[1]": '"a"', "[2]": '"b"', "[3]": '"c"'}, "globalMap shows %s" % values)

    vector = evaluate(server, frame, "globalVector")["variablesReference"]
    check(children(server, vector)["[2]"]["value"] == "3", "globalVector[2] is not 3")
    server.call("setVariable", {"variablesReference": vector, "name": "[2]", "value": "30"})
    check(evaluate(server, frame, "globalVector[2]")["result"] == "30", "the change is not seen")

    step_over(server, thread)
    top_frame(server, thread, source, source.line_of("EXPECT(", line))

    # The guest returns the line of the first check that fails, negated: the one that reads the changed element.
    finish(server, thread, 0)
    failed = "-%d" % source.line_of("globalVector[2] == 3", line)
    printed = server.output.get("stdout", "")
    check(failed in printed, "run() should have returned %s, and printed %r" % (failed, printed))


def component(server, root):
    """A wasip3 command: a local is changed, and the program prints the changed value."""
    components = os.path.join(root, "tests", "debug-components")
    source = Source(os.path.join(components, "command.c"))
    line = source.line_of('printf("sum %d\\n", sum)')
    program = os.path.join(components, "command-o0-v4.wasm")
    thread = start(server, program, source, [(line, None)], {})
    frame = top_frame(server, thread, source, line)

    check(evaluate(server, frame, "sum")["result"] == "6", "sum is not 6")
    server.call(
        "setVariable", {"variablesReference": scope_with(server, frame, "sum"), "name": "sum", "value": "40"}
    )
    check(evaluate(server, frame, "sum")["result"] == "40", "the change is not seen")

    step_over(server, thread)
    top_frame(server, thread, source, source.line_of("return 0;", line))

    finish(server, thread, 0)
    printed = server.output.get("stdout", "")
    check(printed == "sum 40\n", "the program printed %r" % printed)


def failing_component(server, root):
    """A wasip3 command that ends with another exit code than 0, which the client is told."""
    components = os.path.join(root, "tests", "debug-components")
    source = Source(os.path.join(components, "command.c"))
    line = source.line_of("exit(5);")
    program = os.path.join(components, "command-o0-v4.wasm")
    thread = start(server, program, source, [(line, None)], {"args": ["e"]})
    top_frame(server, thread, source, line)
    finish(server, thread, 5)


SESSIONS = {"core-module": core_module, "component": component, "failing-component": failing_component}


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--isoline", required=True, help="the built `isoline`")
    parser.add_argument("--source-root", required=True, help="the source tree, which has tests/debug-guests")
    parser.add_argument("--emulator", action="append", default=[], help="a word before PATH, repeatable")
    parser.add_argument("--timeout", type=float, default=60.0, help="the bound of every wait, in seconds")
    parser.add_argument("--trace", help="write every message to this file")
    parser.add_argument("--only", choices=sorted(SESSIONS), help="run one session")
    options = parser.parse_args()

    trace = open(options.trace, "w", encoding="utf-8") if options.trace else None
    failures = 0
    for name, session in SESSIONS.items():
        if options.only not in (None, name):
            continue
        if trace is not None:
            trace.write("== %s\n" % name)
        server = Server(options.emulator + [options.isoline, "debug"], options.timeout, trace)
        try:
            session(server, os.path.abspath(options.source_root))
            print("%s: passed" % name)
        except Exception as error:  # A missing member of a message is a failure of the session too.
            failures += 1
            print("%s: FAILED: %s: %s" % (name, type(error).__name__, error))
            for category, text in server.output.items():
                print("  output (%s): %r" % (category, text[-2000:]))
            print("  the server's standard error: %r" % server.diagnostics()[-2000:])
        finally:
            server.close()
    if trace is not None:
        trace.close()
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
