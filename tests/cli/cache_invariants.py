#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The cache invariants of spec section 14, proved end to end in real processes.

    cache_invariants.py --isoline PROGRAM [--emulator PROGRAM[|ARG...]] [--windows-paths] --add add.wasm
                        [--start start.wasm] --scratch DIRECTORY CASE
    cache_invariants.py --list-cases

--windows-paths: the tool is a Windows program run by an emulator (wine) on a host that is not Windows, so every
path handed to it (environment and arguments) is spelled Z:\\... (wine maps Z: to the host's root).
--list-cases prints the case names, one per line: CMake registers one CTest per name, so CASES below is the
only place a case is listed.

Every case runs the real `isoline` binary with the user's directories (XDG_*, APPDATA, LOCALAPPDATA, HOME)
pointed into a fresh directory below SCRATCH and with CONTOUR_* unset, each process under a 60 s timeout.
The exit status is 0 when the case passed, 77 when it skipped (CTest's SKIP_RETURN_CODE), else 1.
Python standard library only.
"""

import argparse
import os
import posixpath
import re
import shutil
import stat
import struct
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

TIMEOUT_SECONDS = 60
SKIPPED = 77
ENVELOPE_HEADER_BYTES = 152  # src/isoline/cache/Envelope.hpp:73-88, EnvelopeFields
IDENTITY_LENGTH_OFFSET = 128  # u32, little-endian
MODULE_LENGTH_OFFSET = 136  # u64, little-endian
KEY_FILE_NAMES = ("cache.key", "key")  # POSIX, Windows (UserDirectories)
CODE_SECTION_ID = 2  # SectionId::Code, src/isoline/object/Sections.hpp


class Skip(Exception):
    """A case that cannot run here, with the reason."""


class Failure(Exception):
    """An invariant that does not hold."""


@dataclass(frozen=True)
class Result:
    status: int
    stdout: str
    stderr: str


def windows_path(path):
    """The spelling a Windows program under wine gives a POSIX path: drive Z: (wine's root), backslashes.

    Pure text: whatever host this runs on, an absolute POSIX path maps to the same string (a Windows host's
    abspath would put its own drive in front; a drive letter such as a Windows host's temp directory carries is
    dropped, as wine's root has none). Only a relative path is anchored, at the working directory."""
    text = re.sub(r"^[A-Za-z]:", "", os.fspath(path)).replace("\\", "/")
    if not posixpath.isabs(text):
        text = Path.cwd().as_posix() + "/" + text
    return "Z:" + posixpath.normpath(text).replace("/", "\\")


# What cmd.exe splits or interprets in the command line `cmd /c` is given (a space, & ( ) ^ < > | and the
# expansions % and !). Quoting a word does not help under wine, which escapes every quote it is handed as \",
# and cmd does not read that; so a word with one is refused, naming it, instead of running another command.
CMD_UNSAFE = frozenset(' &()^%!"<>|')


def cmd_word(word):
    """@p word, which `cmd /c` takes literally, or a Failure naming what it would not."""
    found = sorted(CMD_UNSAFE.intersection(word))
    require(not found, f"{word!r} holds {found}, which cmd /c would not take literally: "
                       "build and run these cases in a directory without them")
    return word


@dataclass
class Tool:
    """The isoline binary, run in one home directory."""

    program: list
    home: Path
    windows_paths: bool = False
    environment: dict = field(init=False)

    def native(self, value):
        """A path as the tool must be given it; anything else as text."""
        if self.windows_paths and isinstance(value, Path):
            return windows_path(value)
        return str(value)

    def __post_init__(self):
        self.home.mkdir(parents=True, exist_ok=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith("CONTOUR_")}
        config, cache = self.home / "config", self.home / "cache"
        config.mkdir(exist_ok=True)
        cache.mkdir(exist_ok=True)
        (self.home / "local").mkdir(exist_ok=True)
        env.update(HOME=self.native(self.home), USERPROFILE=self.native(self.home),
                   XDG_CONFIG_HOME=self.native(config), XDG_CACHE_HOME=self.native(cache),
                   APPDATA=self.native(config), LOCALAPPDATA=self.native(self.home / "local"))
        if self.windows_paths:  # a console tool needs no display or menu entries: keep wine's own noise off stderr
            env.update(WINEDEBUG="-all", WINEDLLOVERRIDES="winemenubuilder.exe=d;winex11.drv=;winewayland.drv=")
        self.environment = env

    def command(self, arguments):
        """The command line to run. Wine replaces the user-directory variables of the environment it is given
        (LOCALAPPDATA, APPDATA, USERPROFILE) with the ones of its prefix, so there the tool is started by
        `cmd /c`, which sets them again inside the Windows process, in the home of this case."""
        words = [*map(self.native, arguments)]
        if not self.windows_paths:
            return [*self.program, *words]
        *emulator, program = self.program
        names = ("LOCALAPPDATA", "APPDATA", "USERPROFILE")
        settings = "".join(f"set {name}={cmd_word(self.environment[name])}&& " for name in names)
        return [*emulator, "cmd", "/c", settings + " ".join(map(cmd_word, [windows_path(program), *words]))]

    def start(self, *arguments, **kwargs):
        return subprocess.Popen(self.command(arguments), env=self.environment,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, **kwargs)

    def run(self, *arguments):
        process = self.start(*arguments)
        return finish(process)

    def key_file(self):
        found = [p for p in self.home.rglob("*") if p.is_file() and p.name in KEY_FILE_NAMES]
        require(len(found) == 1, f"expected one key file below {self.home}, found {found}")
        return found[0]

    def objects(self):
        found = [p for p in self.home.rglob("objects") if p.is_dir()]
        require(len(found) == 1, f"expected one objects directory below {self.home}, found {found}")
        return found[0]

    def tmp(self):
        return self.objects().parent / "tmp"


def finish(process):
    try:
        out, err = process.communicate(timeout=TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired:
        process.kill()
        process.communicate()
        raise Failure(f"{process.args} did not end within {TIMEOUT_SECONDS} s")
    return Result(process.returncode, out.replace("\r\n", "\n"), err.replace("\r\n", "\n"))


def require(condition, message):
    if not condition:
        raise Failure(message)


def describe(result):
    return f"exit {result.status}, stdout {result.stdout!r}, stderr {result.stderr!r}"


def expect(result, status, stdout=None, stderr_contains=None, stderr=None):
    require(result.status == status, f"expected exit {status}: {describe(result)}")
    if stdout is not None:
        require(result.stdout == stdout, f"expected stdout {stdout!r}: {describe(result)}")
    if stderr is not None:
        require(result.stderr == stderr, f"expected stderr {stderr!r}: {describe(result)}")
    if stderr_contains is not None:
        require(stderr_contains in result.stderr, f"expected {stderr_contains!r} on stderr: {describe(result)}")


def warning_lines(result):
    return [line for line in result.stderr.splitlines() if line.strip()]


def read_leb(data, offset):
    """An unsigned LEB128 at offset: (value, offset after it)."""
    value = shift = 0
    while True:
        byte = data[offset]
        offset += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if not byte & 0x80:
            return value, offset


def payload_offset(entry):
    """Where the payload starts: the header, the identity, then the module."""
    identity = struct.unpack_from("<I", entry, IDENTITY_LENGTH_OFFSET)[0]
    module = struct.unpack_from("<Q", entry, MODULE_LENGTH_OFFSET)[0]
    return ENVELOPE_HEADER_BYTES + identity + module


def code_section_offset(entry):
    """Where the first byte of the Code section's contents lies: walk the payload's section table (a LEB128
    count, then per section an id byte, a LEB128 length and the contents). A byte flipped there leaves the
    payload's structure valid, so only the MAC keeps the changed machine code from running."""
    offset = payload_offset(entry)
    count, offset = read_leb(entry, offset)
    for _ in range(count):
        identifier = entry[offset]
        length, offset = read_leb(entry, offset + 1)
        if identifier == CODE_SECTION_ID:
            require(length > 0, "the Code section is empty")
            return offset
        offset += length
    raise Failure("the payload has no Code section")


def only_entry(tool):
    entries = sorted(tool.objects().iterdir())
    require(len(entries) == 1, f"expected one entry in {tool.objects()}, found {entries}")
    return entries[0]


def skip_unless_posix_permissions(context):
    """Mode bits and FIFOs are the tool's own only when the tool is a POSIX program (not a Windows one under wine)."""
    if os.name != "posix" or context.windows_paths:
        raise Skip("mode bits do not exist on this platform")
    if os.geteuid() == 0:
        raise Skip("root ignores mode bits")


def make_wasm(index, padding=0):
    """A distinct module per index: one function returning index, exported as `f`, after `padding` pairs of
    constant and drop (three bytes each), so that the module and its entry are as large as a case needs."""
    def leb(value):
        out = bytearray()
        while True:
            byte = value & 0x7F
            value >>= 7
            if value:
                out.append(byte | 0x80)
            else:
                out.append(byte)
                return bytes(out)
    def sleb(value):
        out = bytearray()
        while True:
            byte = value & 0x7F
            value >>= 7
            if (value == 0 and not byte & 0x40) or (value == -1 and byte & 0x40):
                out.append(byte)
                return bytes(out)
            out.append(byte | 0x80)
    def section(identifier, content):
        return bytes([identifier]) + leb(len(content)) + content
    body = b"\x00" + b"\x41\x00\x1a" * padding + b"\x41" + sleb(index) + b"\x0b"
    return (b"\0asm\x01\0\0\0" + section(1, b"\x01\x60\x00\x01\x7f") + section(3, b"\x01\x00")
            + section(7, b"\x01\x01f\x00\x00") + section(10, b"\x01" + leb(len(body)) + body))


class Context:
    def __init__(self, arguments):
        emulator = [part for part in arguments.emulator.split("|") if part] if arguments.emulator else []
        self.program = [*emulator, arguments.isoline]
        self.add = Path(arguments.add)
        self.start = Path(arguments.start) if arguments.start else None
        self.scratch = Path(arguments.scratch).absolute()
        self.windows_paths = arguments.windows_paths

    def tool(self, name):
        return Tool(self.program, self.scratch / name, self.windows_paths)


def case_tampered_entry_never_executes(context):
    tool = context.tool("home")
    first = tool.run("run", context.add, "--invoke", "add", 2, 3)
    expect(first, 0, stdout="5\n", stderr="")
    entry = only_entry(tool)
    original = entry.read_bytes()
    tampered = bytearray(original)
    tampered[code_section_offset(original)] ^= 0xFF
    entry.write_bytes(tampered)
    second = tool.run("run", context.add, "--invoke", "add", 2, 3)
    expect(second, 0, stdout="5\n")
    require(only_entry(tool) == entry, "the entry's name changed")
    require(entry.read_bytes() == original, "the tampered entry was not replaced by the first run's bytes")


def case_foreign_object_refused(context):
    maker, other = context.tool("a"), context.tool("b")
    object_path = context.scratch / "add.isoline"
    expect(maker.run("aot", context.add, "--output", object_path), 0)
    result = other.run("run", object_path, "--invoke", "add", 2, 3)
    expect(result, 126, stdout="", stderr_contains="made with another key")


def case_concurrent_runs(context):
    tool = context.tool("home")
    processes = [tool.start("run", context.add, "--invoke", "add", 2, 3) for _ in range(8)]
    results = [finish(process) for process in processes]
    for result in results:
        expect(result, 0, stdout="5\n", stderr="")  # a lost race is no warning: the entry is there already
    require(len(list(tool.objects().iterdir())) == 1, f"expected one entry, found {list(tool.objects().iterdir())}")
    require(not list(tool.tmp().iterdir()), f"tmp/ is not empty: {list(tool.tmp().iterdir())}")


def case_read_only_cache_directory(context):
    skip_unless_posix_permissions(context)
    tool = context.tool("home")
    expect(tool.run("run", context.add, "--invoke", "add", 2, 3), 0, stdout="5\n")
    objects_parent = tool.objects().parent
    shutil.rmtree(tool.objects())
    objects_parent.chmod(0o500)
    try:
        result = tool.run("run", context.add, "--invoke", "add", 2, 3)
        # The default entry (`_start`) takes the same path, still read-only: one warning, no output.
        started = tool.run("run", context.start) if context.start else None
    finally:
        objects_parent.chmod(0o700)
    expect(result, 0, stdout="5\n")
    require(len(warning_lines(result)) == 1, f"expected one warning line: {describe(result)}")
    require("warning" in result.stderr, f"expected a warning: {describe(result)}")
    if started is not None:
        expect(started, 0, stdout="")
        require(len(warning_lines(started)) == 1 and "warning" in started.stderr,
                f"expected one warning line: {describe(started)}")


def case_exposed_key_refused(context):
    skip_unless_posix_permissions(context)
    tool = context.tool("home")
    expect(tool.run("run", context.add, "--invoke", "add", 2, 3), 0, stdout="5\n")
    object_path = context.scratch / "add.isoline"
    expect(tool.run("aot", context.add, "--output", object_path), 0)
    key = tool.key_file()
    key.chmod(0o644)
    before = key.read_bytes()
    expect(tool.run("aot", context.add, "--output", context.scratch / "other.isoline"), 125)
    uncached = tool.run("run", context.add, "--invoke", "add", 2, 3)
    expect(uncached, 0, stdout="5\n")
    require(len(warning_lines(uncached)) == 1 and "warning" in uncached.stderr,
            f"expected one warning line: {describe(uncached)}")
    expect(tool.run("run", object_path), 125)
    require(key.read_bytes() == before, "the key file changed")
    require(stat.S_IMODE(key.stat().st_mode) == 0o644, "the key file's mode was repaired")


def case_fifo_entry_is_a_miss(context):
    """A FIFO in an entry's place is a miss, never read from. The FIFO holds a complete, valid entry (the
    original's bytes), so a reader that did read it would hit and leave the FIFO there; a miss compiles again and
    the store replaces the FIFO by a regular file with those same bytes."""
    skip_unless_posix_permissions(context)
    tool = context.tool("home")
    expect(tool.run("run", context.add, "--invoke", "add", 2, 3), 0, stdout="5\n")
    entry = only_entry(tool)
    original = entry.read_bytes()
    require(len(original) < 32768, "the entry does not fit a pipe's buffer")
    entry.unlink()
    os.mkfifo(entry)
    descriptor = os.open(entry, os.O_RDWR)  # a holder: nothing blocks in open(), and the bytes wait to be read
    try:
        os.write(descriptor, original)
        result = tool.run("run", context.add, "--invoke", "add", 2, 3)
    finally:
        os.close(descriptor)
    expect(result, 0, stdout="5\n")
    require(len(warning_lines(result)) <= 1, f"expected at most one warning line: {describe(result)}")
    require(stat.S_ISREG(entry.stat().st_mode), "the FIFO was read as an entry and left in place")
    require(entry.read_bytes() == original, "the entry that replaced the FIFO differs from the original")


def case_missing_input_is_127(context):
    tool = context.tool("home")
    expect(tool.run("run", context.scratch / "nothing.wasm"), 127, stdout="")


def case_eviction_keeps_the_cap(context):
    cap = 65536
    padding = 2000  # 6 KiB of module per entry: twenty of them are far over the cap
    tool = context.tool("home")
    directory = context.scratch / "evict-cache"
    for index in range(20):
        module = context.scratch / f"m{index}.wasm"
        module.write_bytes(make_wasm(index, padding))
        expect(tool.run("run", "--cache-dir", directory, "--cache-max-bytes", cap, module, "--invoke", "f"), 0,
               stdout=f"{index}\n")
    objects = [p for p in directory.rglob("objects") if p.is_dir()]
    require(len(objects) == 1, f"expected one objects directory below {directory}")
    entries = list(objects[0].iterdir())
    total = sum(p.stat().st_size for p in entries)
    require(0 < total <= cap, f"objects/ holds {total} bytes, the cap is {cap}")
    # The case proves eviction only if twenty entries would not have fitted.
    require(20 * len(make_wasm(0, padding)) > cap, "the modules are too small for the cap to bind")
    require(len(entries) < 20, "no entry was evicted")


CASES = {
    "tamperedEntryNeverExecutes": case_tampered_entry_never_executes,
    "foreignObjectRefused": case_foreign_object_refused,
    "concurrentRuns": case_concurrent_runs,
    "readOnlyCacheDirectory": case_read_only_cache_directory,
    "exposedKeyRefused": case_exposed_key_refused,
    "fifoEntryIsAMiss": case_fifo_entry_is_a_miss,
    "missingInputIs127": case_missing_input_is_127,
    "evictionKeepsTheCap": case_eviction_keeps_the_cap,
}


def main(argv):
    if argv == ["--list-cases"]:
        print("\n".join(CASES))
        return 0
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--isoline", required=True)
    parser.add_argument("--emulator", default="")
    parser.add_argument("--windows-paths", action="store_true")
    parser.add_argument("--add", required=True)
    parser.add_argument("--start")
    parser.add_argument("--scratch", required=True)
    parser.add_argument("case", choices=sorted(CASES))
    arguments = parser.parse_args(argv)
    shutil.rmtree(arguments.scratch, ignore_errors=True)
    Path(arguments.scratch).mkdir(parents=True)
    try:
        CASES[arguments.case](Context(arguments))
    except Skip as skip:
        print(f"{arguments.case}: skipped: {skip}")
        return SKIPPED
    except Failure as failure:
        print(f"{arguments.case}: FAILED: {failure}", file=sys.stderr)
        return 1
    print(f"{arguments.case}: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
