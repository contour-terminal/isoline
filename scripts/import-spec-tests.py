#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Imports WebAssembly spec test suites into tests/spec/.

Each row of tests/spec/files.txt names a suite source and a path in it, `<source> <path> <skips>`. The
importer reads test/<path>.wast of the source's repository, at the commit scripts/tools.lock pins as
`source.<source>.repository` and `source.<source>.commit`, with the pinned `wasm-tools json-from-wast`.
The output is committed, so neither a build nor ctest needs wasm-tools. A row
`<source> <path> exclude <reason…>` names a file that is deliberately not imported.

A row is imported into tests/spec/<source>/<path>/:
- `<name>.wast`, the file verbatim (or as selected, below), which the runner reads itself;
- `<name>.oracle`, the manifest keyed by command ordinal, the index of the JSON's command: `commands
  <n>`, then `<ordinal> <line> <kind> <value>` lines, the line the JSON's;
- `<name>.<ordinal>.wasm`, the oracle's binary of every module-bearing command (MODULE_BEARING) whose
  module the script gives as text, `quote` included, named by a `wasm` entry. A module given as bytes
  (`module binary`) gets none: the runner reads its bytes from the script. The JSON alone cannot tell
  the two apart, so scanScript() reads each command's form from the script, and the two must agree
  command for command.
- `skip` entries, which are data, not a code path:
  - the GC cut, for every source: the pinned oracle, `wasm-tools validate --features=<cut.features>`,
    validates the module of every command in CUT_EXPECTATIONS, a quote module's included. One it
    rejects with a message of GC_REJECTIONS (the innermost cause of the oracle's error) becomes a skip
    `gc: <message>`, and a `module` or `module_definition` so cut is the root of a poisoning. Where the
    suite expects the module valid, any other rejection fails the import; where it expects it invalid
    or malformed, any other rejection keeps the assertion, and an acceptance fails the import. The cut
    never hides a difference that is not GC's.
  - every command that uses a poisoned module: an action or a `register` naming it, or naming no
    module while it is the current one; a `module_instance` of a poisoned definition; a module that
    imports from a name a poisoned module was registered under. A poisoned module, instance or
    registration poisons in turn, and a module command that is not poisoned makes its name (and, as
    the current module, the unnamed actions) clean again.
  A skipped root's reason is `<reason> (wast line M)`, a poisoned command's names its root,
  `<root's reason> (root wast line N; wast line M)`. Nothing else is skipped.
  - every command that uses a module the suite expects valid that needs a proposal the cut admits but
    Isoline's engines do not run yet (UNRUNNABLE): the cut without the proposal's feature rejects it. The
    module itself is no skip but an `unrunnable` entry, `<feature>: runs from <task>: <message>`: it is loaded
    only (its parity checked, decoded, typed, and refused as an unsupported proposal), never instantiated, and
    it poisons its uses as a cut module does. A module such a chain poisons (in a thread that shares the root,
    or importing from its registration) is loaded only as well when it is itself unrunnable, with its own
    reason; every other use stays a skip.
  A thread (the threads proposal's `thread`) is read with its own commands after it, in pre-order
  (flattenCommands), and they see only the modules it shares, as the spec interpreter runs them; a skipped
  thread skips its own commands and its `wait`, all but its `unrunnable` modules, which the runner loads only
  there too, as loading needs no agent.
- `message` and `parity` entries, the divergences tests/spec/divergences.txt records for the file,
  each checked against the command it names (DIVERGENCE_KINDS); a stale one fails the import.
- A file tests/spec/selections.txt names is imported in part: only its commands that start on the lines
  selected, the others blanked with their newlines kept (selectCommands), so that a proposal's file that
  forks an older core file contributes its own cases only.
Each row pins how many skips its file has; the import fails when a file's count differs, and so does
the spec runner, which CTest passes the pinned count.

Usage: python3 -I scripts/import-spec-tests.py [--source <name>=<checkout>]… [--wasm-tools <path>]
                                               [--out <tests/spec>]
       python3 -I scripts/import-spec-tests.py [--wasm-tools <path>] --list-commands <wast>
       python3 -I scripts/import-spec-tests.py [--wasm-tools <path>] --ordinals [<directory>]

--ordinals regenerates the offline fixture of the command ordinals, tests/spec/ordinals by default, from
its ordinals.wast: ordinals.json, `wasm-tools json-from-wast ordinals.wast` (which the self-tests read
instead of running wasm-tools), and ordinals.commands, its `--list-commands` listing (which
WastReader.ordinalsMatchWasmTools reads). Run it after editing ordinals.wast or bumping wasm-tools.
"""

import argparse
import enum
import importlib.util
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent
LOCK = SCRIPTS / "tools.lock"


def loadFetchTools():
    """Loads fetch-tools.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("fetch_tools", SCRIPTS / "fetch-tools.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def hexOf(text):
    """Hex-encodes a reason, message or divergence as UTF-8, as an .oracle manifest spells every one."""
    return text.encode("utf-8").hex()


class Unsupported(Exception):
    """What the importer cannot read, in a script or a module: the import fails on it."""


# The module commands that name a module: a skipped one poisons the name, and every command using it.
MODULE_COMMANDS = {"module", "module_definition"}

# The commands that link a module against the registered ones: a module among them that imports
# from a poisoned registration is skipped too.
LINKING_COMMANDS = {"module", "module_definition", "assert_unlinkable", "assert_uninstantiable"}

# The commands whose action uses a module, by name or as the current one.
ACTION_COMMANDS = {"action", "assert_return", "assert_trap", "assert_exhaustion", "assert_exception"}

# What the suite expects of the binary module of a command the cut validates.
VALID = "valid"
REJECTED = "rejected"

# The commands whose binary module the cut validates, and what the suite expects of it.
CUT_EXPECTATIONS = {
    "module": VALID,
    "module_definition": VALID,
    "assert_unlinkable": VALID,
    "assert_uninstantiable": VALID,
    "assert_trap": VALID,  # the module form
    "assert_invalid_custom": VALID,
    "assert_invalid": REJECTED,
    "assert_malformed": REJECTED,
}

# The oracle's messages for a construct of the GC proposal: a module it rejects with one is cut.
GC_REJECTIONS = (
    "requires `gc`",
    "without the gc feature",
    "because the GC proposal is disabled",
    "gc proposal must be enabled",
    "gc support is not enabled",
    "global.get of locally defined global",
)


def isGcRejection(message):
    return any(rejection in message for rejection in GC_REJECTIONS)


def definitionOf(command):
    """The definition a module_instance instantiates. Whether it is poisoned is known only by its name, so
    it must be named."""
    if "module" not in command:
        raise Unsupported("module_instance of the latest definition, without its name")
    return command["module"]


def readLeb(data, position):
    """Reads an unsigned LEB128 number at position; returns it and the position after it."""
    value = 0
    shift = 0
    while True:
        if position >= len(data):
            raise Unsupported("a truncated LEB128 number in an import section")
        byte = data[position]
        position += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if not byte & 0x80:
            return value, position


def skipReferenceOrValueType(data, position):
    """Skips a value type or a reference type: one byte, or 0x63/0x64 and a heap type."""
    kind = data[position]
    if kind in (0x63, 0x64):
        return readLeb(data, position + 1)[1]
    return position + 1


def skipLimits(data, position):
    flags = data[position]
    position = readLeb(data, position + 1)[1]
    if flags & 0x01:  # a maximum
        position = readLeb(data, position)[1]
    if flags & 0x08:  # a custom page size
        position = readLeb(data, position)[1]
    return position


# An import's kind byte -> how its descriptor is skipped to reach the next import.
IMPORT_DESCRIPTORS = {
    0x00: lambda data, position: readLeb(data, position)[1],  # func: a type index
    0x01: lambda data, position: skipLimits(data, skipReferenceOrValueType(data, position)),  # table
    0x02: skipLimits,  # memory
    0x03: lambda data, position: skipReferenceOrValueType(data, position) + 1,  # global: type, mutability
    0x04: lambda data, position: readLeb(data, position + 1)[1],  # tag: attribute, type index
}

# The byte after an empty field name that introduces a compact import group.
COMPACT_NAMES_THEN_TYPES = 0x7F  # a list of (name, type)
COMPACT_TYPE_THEN_NAMES = 0x7E  # one type, then a list of names


def readName(data, position):
    length, position = readLeb(data, position)
    return data[position:position + length].decode("utf-8"), position + length


def skipDescriptor(data, position):
    kind = data[position]
    if kind not in IMPORT_DESCRIPTORS:
        raise Unsupported(f"import kind 0x{kind:02x}")
    return IMPORT_DESCRIPTORS[kind](data, position + 1)


def importModuleNames(data):
    """The module names a binary module's import section imports from, in order."""
    try:
        return readImportModuleNames(data)
    except (IndexError, UnicodeDecodeError) as error:
        raise Unsupported(f"an import section that does not decode ({error})") from None


def readImportModuleNames(data):
    if data[:4] != b"\0asm":
        raise Unsupported("a module without the wasm magic")
    position = 8
    while position < len(data):
        section = data[position]
        size, position = readLeb(data, position + 1)
        end = position + size
        if section != 2:
            position = end
            continue
        names = []
        count, position = readLeb(data, position)
        for _ in range(count):
            module, position = readName(data, position)
            field, position = readName(data, position)
            group = data[position] if position < end else None
            if field == "" and group == COMPACT_NAMES_THEN_TYPES:
                entries, position = readLeb(data, position + 1)
                for _ in range(entries):
                    position = skipDescriptor(data, readName(data, position)[1])
            elif field == "" and group == COMPACT_TYPE_THEN_NAMES:
                position = skipDescriptor(data, position + 1)
                entries, position = readLeb(data, position)
                for _ in range(entries):
                    position = readName(data, position)[1]
            else:
                position = skipDescriptor(data, position)
            names.append(module)
        return names
    return []


def binaryModuleOf(command):
    """The binary module file of a command the JSON gives one of: a module wasm-tools encoded, from
    text or as bytes; None for a module given as text it could not encode (`module_type: text`)."""
    return command["filename"] if command.get("module_type") == "binary" else None


def encodedModuleOf(command):
    """The binary module file of a command that has a module wasm-tools encoded: that of a binary
    module, or a quote module's `binary_filename`; None for one it could not encode."""
    return binaryModuleOf(command) or command.get("binary_filename")


class Poison:
    """Why a module is skipped: the reason of the command it was rooted at, that command's line, and the kind
    of the root's own entry: `skip` for a module the cut removes, `unrunnable` for one that is loaded only
    because no engine runs its proposal yet. The commands it poisons are skips either way, except a module an
    `unrunnable` chain poisons that is unrunnable itself, which is loaded only with its own reason."""

    def __init__(self, reason, line, rootKind="skip"):
        self.reason = reason
        self.line = line
        self.rootKind = rootKind

    def rootReason(self):
        return f"{self.reason} (wast line {self.line})"

    def dependentReason(self, line):
        return f"{self.reason} (root wast line {self.line}; wast line {line})"


class Context:
    """What the commands of one agent see, as the spec interpreter keeps it per thread: the current module,
    the module names, the registrations and the threads, each with its Poison or None. A thread starts
    from the modules it shares, and sees nothing else of its parent's."""

    def __init__(self, names=None, poison=None):
        self.current = None  # the Poison of the current module, or None while it is usable
        self.names = names or {}  # module, definition and instance name -> its Poison, or None
        self.registered = {}  # registered name -> the Poison of the module registered under it, or None
        self.threads = {}  # thread name ("" the latest) -> the Poison of the thread, or None
        self.poison = poison  # the Poison of the thread whose commands these are, which poisons every one


class Poisoning:
    """Which modules of one .wast file are skipped, command by command in order: those the GC cut removes,
    those that need a proposal Isoline cannot run yet (UNRUNNABLE), and those that use a skipped one.

    readImports(filename) returns the module names a binary module file imports from, and
    validate(filename) the cut's message for a binary module file, or None when the cut accepts it;
    validate is None for a source the cut does not apply to. unrunnable(filename) is the reason a binary
    module file the cut accepts cannot run yet, or None; None for no such check. The commands are a script's
    flattened ones (flattenCommands), and ends maps each thread's ordinal to the ordinal after its own."""

    def __init__(self, source, readImports, validate, unrunnable=None, ends=None):
        self.source = source
        self.readImports = readImports
        self.validate = validate
        self.unrunnable = unrunnable
        self.ends = ends or {}
        self.contexts = [Context()]  # the agents whose commands are being read, innermost last
        self.closing = []  # the ordinal after each open thread's own commands, innermost last
        self.ordinal = 0

    @property
    def context(self):
        return self.contexts[-1]

    def entryOf(self, command):
        """The (kind, reason) of the next command's entry, `skip` or `unrunnable` (a module loaded only), or
        None when it runs; records what it defines. Fails the import on what the importer cannot read, and on
        a module the cut and the suite disagree on."""
        while self.closing and self.closing[-1] == self.ordinal:
            self.closing.pop()
            self.contexts.pop()
        where = command["line"]
        try:
            poison = self.context.poison or self.poisonOf(command)
            entry = ("skip", poison.dependentReason(where)) if poison else None
            if poison is not None and poison.rootKind == "unrunnable":
                own = self.cutOf(command)
                if own is not None and own.rootKind == "unrunnable":
                    entry = (own.rootKind, own.rootReason())
            if poison is None:
                poison = self.cutOf(command)
                entry = (poison.rootKind, poison.rootReason()) if poison else None
        except Unsupported as unsupported:
            raise SystemExit(f"{self.source}:{where}: {unsupported}") from None
        self.update(command, poison)
        self.ordinal += 1
        return entry

    def poisonOf(self, command):
        """The poison of the module command uses, or None when it uses none that is poisoned."""
        kind = command["type"]
        context = self.context
        if kind in ACTION_COMMANDS or kind == "register":
            name = command["action"].get("module") if kind in ACTION_COMMANDS else command.get("name")
            return context.current if name is None else context.names.get(name)
        if kind == "module_instance":
            return context.names.get(definitionOf(command))
        if kind == THREAD:
            return next(filter(None, (context.names.get(name) for name in sharedModulesOf(command))), None)
        if kind == "wait":
            return context.threads.get(command.get("thread", ""))
        filename = encodedModuleOf(command)
        if kind in LINKING_COMMANDS and filename is not None and any(context.registered.values()):
            for module in self.readImports(filename):
                if context.registered.get(module):
                    return context.registered[module]
        return None

    def update(self, command, poison):
        """Records what command defines: poisoned with poison, or usable when it is None. A thread opens the
        context its own commands are read in."""
        kind = command["type"]
        context = self.context
        if kind in ("module", "module_instance"):
            context.current = poison
        name = command.get("instance" if kind == "module_instance" else "name")
        if kind in MODULE_COMMANDS | {"module_instance"} and name is not None:
            context.names[name] = poison
        if kind == "register":
            context.registered[command["as"]] = poison
        if kind == THREAD:
            context.threads[""] = poison
            if name is not None:
                context.threads[name] = poison
            shared = {module: context.names.get(module) for module in sharedModulesOf(command)}
            self.contexts.append(Context(shared, poison))
            self.closing.append(self.ends[self.ordinal])

    def cutOf(self, command):
        """The Poison of a module the cut removes, or that cannot run yet, or None when it is kept. Fails the
        import when the oracle disagrees with the suite on anything but GC."""
        kind = command["type"]
        filename = encodedModuleOf(command)
        if self.validate is None or kind not in CUT_EXPECTATIONS or filename is None:
            return None
        where = command["line"]
        message = self.validate(filename)
        if message is not None and isGcRejection(message):
            return Poison(f"gc: {message}", where)
        if CUT_EXPECTATIONS[kind] == VALID and message is not None:
            raise SystemExit(f"{self.source}:{where}: {kind}: the cut rejects a module the suite expects "
                             f"valid, and not for GC: {message}")
        if CUT_EXPECTATIONS[kind] == REJECTED and message is None:
            raise SystemExit(f"{self.source}:{where}: {kind}: the cut accepts a module the suite expects "
                             "rejected")
        if CUT_EXPECTATIONS[kind] == VALID and self.unrunnable is not None:
            reason = self.unrunnable(filename)
            if reason is not None:
                return Poison(reason, where, "unrunnable")
        return None


def sharedModulesOf(command):
    """The modules a thread command shares: wasm-tools gives one optional `shared_module`, which the grammar
    allows to be several."""
    shared = command.get("shared_module")
    if shared is None:
        return []
    return [shared] if isinstance(shared, str) else list(shared)


class Unrunnable:
    """A proposal Isoline validates but cannot run yet: a module the suite expects valid that needs it is
    skipped, with the commands that use it, until the task named lifts the row."""

    def __init__(self, feature, until):
        self.feature = feature  # the wasm-tools feature that the module needs when the cut without it rejects it
        self.until = until  # the task that makes it run, and removes the row

    def prefix(self):
        """How each of its skip reasons starts, as docs/conformance.md counts them."""
        return f"{self.feature}: runs from {self.until}"


# The proposals the cut admits that Isoline's engines do not run yet, each with the task that makes them run. Empty
# since P21 Task 9: the reference interpreter runs threads, the only engine the threads suite runs on until Task 12.
# Lifting a row turns its skips into commands that run, and its files' pinned skip counts drop with it.
UNRUNNABLE = ()


def unrunnableReason(wasmTools, cutFeatures, path):
    """Why a binary module file the cut accepts cannot run yet: the reason of the first UNRUNNABLE row whose
    feature the cut without it rejects the module for, or None."""
    for row in UNRUNNABLE:
        message = oracleMessage(wasmTools, f"{cutFeatures},-{row.feature}", path)
        if message is not None:
            return f"{row.prefix()}: {message}"
    return None


class Row:
    """One row of files.txt: a suite source's .wast file, imported or excluded."""

    def __init__(self, source, path, skips=None, exclude=None):
        self.source = source
        self.path = path
        self.skips = skips  # the pinned skip count of an imported file
        self.exclude = exclude  # why an excluded file is not imported

    def __eq__(self, other):
        return vars(self) == vars(other)

    def __repr__(self):
        return f"Row({self.source!r}, {self.path!r}, {self.skips!r}, {self.exclude!r})"

    def directory(self, root):
        """Where the import of the file lives under root, the tests/spec directory."""
        return root / self.source / self.path


def readFiles(path):
    """The rows of files.txt, in order."""
    rows = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split()
        if len(fields) == 3 and fields[2].isdigit():
            rows.append(Row(fields[0], fields[1], skips=int(fields[2])))
        elif len(fields) >= 4 and fields[2] == "exclude":
            rows.append(Row(fields[0], fields[1], exclude=" ".join(fields[3:])))
        else:
            raise SystemExit(f"{path}:{number}: expected '<source> <path> <skips>' or "
                             f"'<source> <path> exclude <reason>', got '{line}'")
    return rows


def oracleMessage(wasmTools, features, path):
    """What the cut, `wasm-tools validate --features=<features>`, says of a binary module: None when
    it accepts it, else its message without the `error: ` prefix and the `(at offset …)` suffix."""
    result = subprocess.run([str(wasmTools), "validate", f"--features={features}", str(path)],
                            capture_output=True, text=True, check=False)
    if result.returncode == 0:
        return None
    message = rejectionMessage(result.stderr)
    if message is None:
        raise SystemExit(f"{path.name}: wasm-tools validate failed without a message")
    return message


# A cause in the chain wasm-tools prints after `Caused by:`, the innermost one last.
CAUSE = re.compile(r"^\s*\d+: (?P<message>.*)$")
OFFSET_SUFFIX = re.compile(r" \(at offset 0x[0-9a-f]+\)$")


def rejectionMessage(stderr):
    """The reason in what `wasm-tools validate` prints on a rejection: the innermost cause of a
    `Caused by:` chain (a function body's error comes as `func N failed to validate` first), else
    the error line itself; without the `error: ` prefix and the `(at offset …)` suffix. None when
    stderr holds no message."""
    lines = [line for line in stderr.strip().splitlines() if line.strip()]
    if not lines:
        return None
    causes = [cause["message"] for cause in map(CAUSE.match, lines) if cause]
    message = causes[-1] if causes else lines[0].removeprefix("error: ")
    return OFFSET_SUFFIX.sub("", message)


# An import: the verbatim .wast and its oracle manifest, `<name>.oracle`.

# The forms a script gives a module in, as WastReader reads them: its text, its bytes
# (`module binary`), or strings of its text (`module quote`).
TEXT = "text"
BINARY = "binary"
QUOTE = "quote"

# The keywords of the lists that give a module: a core module, or a component (D12), which the JSON gives
# the same command types.
LAYER_KEYWORDS = {"module", "component"}

# The token after `module` (and its name) that gives a form other than text.
MODULE_FORMS = {"binary": BINARY, "quote": QUOTE}

# The tokens after `module` that say which module command it is, and the JSON command type of each; a
# `module` with neither is a `module`.
MODULE_VARIANTS = {"definition": "module_definition", "instance": "module_instance"}

# The script keywords whose JSON command type is another word; every other keyword is its own type.
SCRIPT_TYPES = {"invoke": "action", "get": "action"}

# The keywords of script commands. A script whose first list starts with another is an inline module:
# bare module fields, one `module` command of the whole text.
SCRIPT_KEYWORDS = {"module", "component", "register", "invoke", "get", "assert_return", "assert_trap", "assert_exhaustion",
                   "assert_exception", "assert_invalid", "assert_malformed", "assert_unlinkable",
                   "assert_uninstantiable", "assert_invalid_custom", "assert_malformed_custom", "thread", "wait"}

# The command whose list holds commands of its own (the threads proposal's), and the list inside it that
# names a module it shares, which is no command.
THREAD = "thread"
SHARED = "shared"

# The JSON types of the commands that carry a module of their own: one given as text gets the oracle's
# binary of it as a `wasm` entry. assert_trap of a module is the JSON's assert_uninstantiable.
MODULE_BEARING = {"module", "module_definition", "assert_invalid", "assert_malformed", "assert_unlinkable",
                  "assert_uninstantiable", "assert_invalid_custom", "assert_malformed_custom"}


class ScriptCommand:
    """One top-level command of a .wast script as scanScript() reads it: its keyword, the line of its
    `(`, and the module it carries, if any."""

    def __init__(self, line, depth=1, start=0):
        self.keyword = None
        self.line = line
        self.depth = depth  # the depth of its list: 1 at the top level, more inside a thread
        self.start = start  # the offset of its `(`
        self.end = None  # the offset after its `)`
        self.variant = None  # `definition` or `instance` after a `module` command's keyword
        self.hasModule = False  # whether it is, or holds, a `(module …)`
        self.form = None  # its module's form, TEXT, BINARY or QUOTE; None without one

    def jsonType(self):
        """The command type wasm-tools json-from-wast gives the command."""
        if self.keyword in LAYER_KEYWORDS:
            return MODULE_VARIANTS.get(self.variant, "module")
        if self.keyword == "assert_trap" and self.hasModule:
            return "assert_uninstantiable"
        return SCRIPT_TYPES.get(self.keyword, self.keyword)


def skipBlockComment(text, position, line):
    """Skips the block comment `(; … ;)` at position, nested ones included; returns the position after
    it and the line it ends on."""
    depth = 0
    while position < len(text):
        if text.startswith("(;", position):
            depth += 1
            position += 2
        elif text.startswith(";)", position):
            depth -= 1
            position += 2
            if depth == 0:
                return position, line
        else:
            line += text[position] == "\n"
            position += 1
    raise Unsupported(f"line {line}: an unterminated block comment")


def skipString(text, position, line):
    """Skips the string at position, its escapes included; returns the position after it and the line it
    ends on."""
    position += 1
    while position < len(text):
        character = text[position]
        if character == '"':
            return position + 1, line
        line += character == "\n"
        position += 2 if character == "\\" else 1
    raise Unsupported(f"line {line}: an unterminated string")


def skipAnnotation(text, position, line):
    """Skips the annotation `(@…)` at position, which a script reads as whitespace wherever it is, with
    the lists, strings and comments inside it; returns the position after it and the line it ends on."""
    depth = 0
    while position < len(text):
        character = text[position]
        if text.startswith(";;", position):
            end = text.find("\n", position)
            position = len(text) if end < 0 else end
        elif text.startswith("(;", position):
            position, line = skipBlockComment(text, position, line)
        elif character == '"':
            position, line = skipString(text, position, line)
        else:
            depth += (character == "(") - (character == ")")
            line += character == "\n"
            position += 1
            if depth == 0:
                return position, line
    raise Unsupported(f"line {line}: an unclosed annotation")


# The characters that end an atom: a string continues it, as in a quoted identifier `$"…"`.
DELIMITERS = set(" \t\r\n();")


def readToken(text, position, line):
    """Reads the atom or string at position; returns it, the position after it and the line it ends on."""
    start = position
    if text[position] == ";":  # a lone `;`, which is no comment
        return ";", position + 1, line
    while position < len(text) and text[position] not in DELIMITERS:
        if text[position] == '"':
            position, line = skipString(text, position, line)
        else:
            position += 1
    return text[start:position], position, line


def scanScript(text):
    """The commands of a .wast script, in order, with the form of each one's module: one per directive, as
    wasm-tools json-from-wast counts them once flattenCommands() lists a thread's own commands after it. A
    loop over the text, whatever its nesting."""
    commands = []
    depth = 0
    line = 1
    position = 0
    awaitingKeyword = False  # whether the next token is a list's keyword
    moduleDepth = None  # the depth of the `(module` whose form is not yet known
    current = None
    threads = []  # the open thread commands, innermost last: their lists hold commands of their own
    while position < len(text):
        character = text[position]
        if character == "\n":
            line += 1
            position += 1
        elif character in " \t\r":
            position += 1
        elif text.startswith(";;", position):
            end = text.find("\n", position)
            position = len(text) if end < 0 else end
        elif text.startswith("(;", position):
            position, line = skipBlockComment(text, position, line)
        elif text.startswith("(@", position):
            position, line = skipAnnotation(text, position, line)
        elif character in "()":
            if depth == moduleDepth:  # a field, or the end of an empty module: either is text
                current.form = TEXT
                moduleDepth = None
            if character == "(":
                depth += 1
                awaitingKeyword = True
                if depth == 1 or (threads and depth == threads[-1].depth + 1):
                    current = ScriptCommand(line, depth, position)
                    commands.append(current)
            elif depth == 0:
                raise Unsupported(f"line {line}: an unbalanced ')'")
            else:
                if current is not None and depth == current.depth:
                    current.end = position + 1
                if threads and depth == threads[-1].depth:
                    threads[-1].end = position + 1
                    threads.pop()
                depth -= 1
                awaitingKeyword = False
            position += 1
        else:
            token, position, line = readToken(text, position, line)
            if depth == 0:
                raise Unsupported(f"line {line}: '{token}' outside a command")
            if awaitingKeyword:
                awaitingKeyword = False
                if depth == current.depth and current.keyword is None:
                    if token == SHARED and threads and depth == threads[-1].depth + 1:
                        # A thread's `(shared (module $M))`: no command, but part of the thread's.
                        commands.pop()
                        current = threads[-1]
                        continue
                    current.keyword = token
                    if token == THREAD:
                        threads.append(current)
                if token in LAYER_KEYWORDS and depth <= current.depth + 1 and not current.hasModule:
                    current.hasModule = True
                    moduleDepth = depth
            elif depth == moduleDepth:
                if token in MODULE_VARIANTS:
                    current.variant = token
                    if token == "instance":  # it instantiates a definition, and carries no module
                        current.hasModule = False
                        moduleDepth = None
                elif not token.startswith("$"):  # a name comes before the form
                    current.form = MODULE_FORMS.get(token, TEXT)
                    moduleDepth = None
    if depth != 0:
        raise Unsupported(f"line {line}: an unclosed '('")
    if commands and commands[0].keyword not in SCRIPT_KEYWORDS:
        inline = ScriptCommand(commands[0].line)
        inline.keyword = "module"
        inline.hasModule = True
        inline.form = TEXT
        return [inline]
    return commands


def flattenCommands(commands):
    """The JSON commands of a script in pre-order: a thread's own commands (its `commands`) right after it,
    nested threads' included, as the runner reads a script and keys its ordinals."""
    flat = []
    pending = list(reversed(commands))
    while pending:
        command = pending.pop()
        flat.append(command)
        pending.extend(reversed(command.get("commands", [])))
    return flat


def threadEnds(commands):
    """For each flattened thread command, by ordinal, the ordinal after its last own command."""
    ends = {}
    for ordinal, command in enumerate(commands):
        if command["type"] == THREAD:
            ends[ordinal] = ordinal + 1 + len(flattenCommands(command.get("commands", [])))
    return ends


def moduleForms(source, script, commands):
    """The form of each JSON command's module, or None, from the script's own commands, which must be
    the JSON's one for one: the JSON alone cannot tell a module given as text from one given as bytes."""
    if len(script) != len(commands):
        raise SystemExit(f"{source}: the script reads as {len(script)} commands, but wasm-tools counts "
                         f"{len(commands)}")
    for ordinal, (scanned, command) in enumerate(zip(script, commands)):
        if scanned.jsonType() != command["type"]:
            raise SystemExit(f"{source}:{scanned.line}: command {ordinal} reads as {scanned.jsonType()}, but "
                             f"wasm-tools gives {command['type']} (line {command['line']})")
    return [scanned.form for scanned in script]


def listCommands(commands):
    """The `<ordinal> <type>` lines of JSON commands, flattened (flattenCommands), as
    tests/spec/ordinals/ordinals.commands lists them."""
    return "".join(f"{ordinal} {command['type']}\n" for ordinal, command in enumerate(flattenCommands(commands)))


class Divergence:
    """A recorded divergence from the oracle, for one command of an imported file: an entry the
    importer writes into its .oracle, as the runner checks it (docs/conformance.md)."""

    def __init__(self, ordinal, line, kind, value):
        self.ordinal = ordinal
        self.line = line  # the line wasm-tools gives the command, so a moved command fails the import
        self.kind = kind
        self.value = value

    def __eq__(self, other):
        return vars(self) == vars(other)

    def __repr__(self):
        return f"Divergence({self.ordinal!r}, {self.line!r}, {self.kind!r}, {self.value!r})"


# A parity divergence's value: the first canonical offset the encodings differ at, as the runner prints it
# (lower-case hex, no leading zeros), the SHA-256 of Isoline's canonical encoding, then why.
PARITY_VALUE = re.compile(r"^0x(0|[1-9a-f][0-9a-f]*) sha256:[0-9a-f]{64} \S.*$")


# The module forms whose malformed modules a `message` divergence may name, by assertion: Isoline's text
# error for malformed text, or its decode error for a malformed binary module.
MESSAGE_FORMS = {"assert_malformed": (TEXT, QUOTE, BINARY), "assert_malformed_custom": (TEXT, QUOTE)}


def fitsMessage(divergence, command, form, entries):
    """Why a `message` divergence does not fit a command, or None: it is Isoline's message for an
    assert_malformed of a module of any form or an assert_malformed_custom of a module given as text, and
    not the script's own."""
    if form not in MESSAGE_FORMS.get(command["type"], ()):
        module = f" of a {form} module" if form else ""
        return f"is no assert_malformed of a module Isoline refuses with its own message, but {command['type']}{module}"
    if divergence.value == command.get("text"):
        return "expects that very message: it is the script's own, so no divergence"
    return None


def fitsParity(divergence, command, form, entries):
    """Why a `parity` divergence does not fit a command, or None: the oracle gives a binary of its module."""
    if "wasm" not in entries:
        return "has no oracle binary"
    return None


# The kinds of recorded divergence: how its value is checked, and whether a command fits it.
DIVERGENCE_KINDS = {
    "message": {"value": re.compile(r"^\S.*$"), "fits": fitsMessage},
    "parity": {"value": PARITY_VALUE, "fits": fitsParity},
}


def readDivergences(path):
    """The recorded divergences of tests/spec/divergences.txt, by (source, path). A row is
    `<source> <path> <ordinal> <line> message <Isoline's message…>` or
    `<source> <path> <ordinal> <line> parity 0x<offset> sha256:<digest> <reason…>`."""
    divergences = {}
    if not path.exists():
        return divergences
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split(None, 5)
        kind = DIVERGENCE_KINDS.get(fields[4]) if len(fields) == 6 else None
        if kind is None or not fields[2].isdigit() or not fields[3].isdigit() or not kind["value"].match(fields[5]):
            raise SystemExit(f"{path}:{number}: expected '<source> <path> <ordinal> <line> message <message>' or "
                             f"'<source> <path> <ordinal> <line> parity 0x<offset> sha256:<digest> <reason>', got '{line}'")
        divergences.setdefault((fields[0], fields[1]), []).append(
            Divergence(int(fields[2]), int(fields[3]), fields[4], fields[5]))
    return divergences


# The order of a command's entries in the manifest.
ENTRY_ORDER = ("wasm", "skip", "unrunnable", "message", "parity")


def applyDivergences(source, commands, forms, entries, divergences):
    """Adds the recorded divergences of a file to its manifest entries, each checked against the command it
    names; fails the import on one that is stale, of a skipped command, repeated, or does not fit."""
    for divergence in divergences:
        ordinal = divergence.ordinal
        what = f"{source}: the {divergence.kind} divergence of command {ordinal} (line {divergence.line})"
        if ordinal >= len(commands):
            raise SystemExit(f"{what}: the script has {len(commands)} commands")
        command = commands[ordinal]
        if command["line"] != divergence.line:
            raise SystemExit(f"{what}: the command is on line {command['line']}; the record is stale")
        if "skip" in entries[ordinal]:
            raise SystemExit(f"{what}: the command is skipped, so it is never checked")
        if divergence.kind in entries[ordinal]:
            raise SystemExit(f"{what}: a second one for the command")
        misfit = DIVERGENCE_KINDS[divergence.kind]["fits"](divergence, command, forms[ordinal], entries[ordinal])
        if misfit is not None:
            raise SystemExit(f"{what}: the command {misfit}")
        entries[ordinal][divergence.kind] = hexOf(divergence.value)


def oracleManifest(name, source, commands, forms, readImports, validate, divergences=(), unrunnable=None):
    """The .oracle manifest of an imported file, and the binaries it names.

    commands are its JSON commands, flattened (flattenCommands), forms the form of each one's module
    (moduleForms), readImports, validate and unrunnable as for Poisoning, and divergences the file's recorded
    ones. Returns the manifest's text, the binaries to copy as {its file name: the JSON's file}, and how many
    commands it skips."""
    poisoning = Poisoning(source, readImports, validate, unrunnable, threadEnds(commands))
    entries = [{} for _ in commands]
    binaries = {}
    for ordinal, (command, form) in enumerate(zip(commands, forms)):
        kind = command["type"]
        where = command["line"]
        encoded = encodedModuleOf(command)
        if kind in MODULE_BEARING and form in (TEXT, QUOTE) and encoded is not None:
            target = f"{name}.{ordinal}.wasm"
            binaries[target] = encoded
            entries[ordinal]["wasm"] = target
        if kind in MODULE_BEARING and encoded is None and CUT_EXPECTATIONS.get(kind) == VALID:
            raise SystemExit(f"{source}:{where}: {kind}: wasm-tools gives no binary of a module the suite "
                             "expects valid, so the cut cannot check it")
        entry = poisoning.entryOf(command)
        if entry is not None:
            entries[ordinal][entry[0]] = hexOf(entry[1])
    applyDivergences(source, commands, forms, entries, divergences)
    lines = [f"commands {len(commands)}"]
    for ordinal, (command, entry) in enumerate(zip(commands, entries)):
        lines.extend(f"{ordinal} {command['line']} {kind} {entry[kind]}" for kind in ENTRY_ORDER if kind in entry)
    skipped = sum("skip" in entry for entry in entries)
    return "\n".join(lines) + "\n", binaries, skipped


def jsonFromWast(wasmTools, wast, work, cwd=None):
    """Runs `wasm-tools json-from-wast` on wast into the new directory work, from cwd if given (the JSON's
    source_filename is wast as given); returns its JSON commands."""
    work.mkdir(parents=True)
    jsonPath = work / f"{wast.stem}.json"
    result = subprocess.run(
        [str(wasmTools), "json-from-wast", str(wast), "-o", str(jsonPath), "--wasm-dir", str(work)],
        capture_output=True,
        text=True,
        check=False,
        cwd=cwd,
    )
    if result.returncode != 0:
        raise SystemExit(f"{wast.name}: wasm-tools json-from-wast failed:\n{result.stderr}")
    return json.loads(jsonPath.read_text(encoding="utf-8"))["commands"]


def selectCommands(text, lines):
    """The script text with only its top-level commands that start on one of lines: every other one is
    blanked, its newlines kept, so that each selected command keeps its line. Fails unless every line
    starts a command."""
    commands = scanScript(text)
    starts = {command.line for command in commands if command.depth == 1}
    missing = sorted(set(lines) - starts)
    if missing:
        raise SystemExit(f"no command starts on the selected lines {missing}")
    pieces = []
    position = 0
    for command in commands:
        if command.depth != 1 or command.line in lines:
            continue
        pieces.append(text[position:command.start])
        pieces.append("\n" * text.count("\n", command.start, command.end))
        position = command.end
    pieces.append(text[position:])
    return "".join(pieces)


def convert(wasmTools, cutFeatures, wast, outDir, work, divergences, selection=None):
    """Imports one .wast file into outDir: the verbatim <name>.wast (only the commands of selection's lines
    when it names some, selectCommands), its <name>.oracle manifest and the oracle's binaries of its modules
    given as text, as <name>.<ordinal>.wasm; using work as scratch, cutting what the oracle run with
    cutFeatures rejects as GC, and skipping what needs a proposal Isoline cannot run yet (UNRUNNABLE)."""
    name = wast.stem
    script = wast.read_text(encoding="utf-8")
    if selection is not None:
        try:
            script = selectCommands(script, selection)
        except Unsupported as unsupported:
            raise SystemExit(f"{wast.name}: {unsupported}") from None
        work.mkdir(parents=True)
        selected = work / wast.name
        selected.write_text(script, encoding="utf-8", newline="\n")
        wast = selected
        work = work / "json"
    commands = flattenCommands(jsonFromWast(wasmTools, wast, work))
    try:
        forms = moduleForms(wast.name, scanScript(script), commands)
    except Unsupported as unsupported:
        raise SystemExit(f"{wast.name}: {unsupported}") from None
    manifest, binaries, skipped = oracleManifest(
        name, wast.name, commands, forms, lambda filename: importModuleNames((work / filename).read_bytes()),
        lambda filename: oracleMessage(wasmTools, cutFeatures, work / filename), divergences,
        lambda filename: unrunnableReason(wasmTools, cutFeatures, work / filename))

    if outDir.exists():
        shutil.rmtree(outDir)
    outDir.mkdir(parents=True)
    shutil.copyfile(wast, outDir / f"{name}.wast")
    for target, filename in binaries.items():
        shutil.copyfile(work / filename, outDir / target)
    (outDir / f"{name}.oracle").write_text(manifest, encoding="utf-8", newline="\n")
    return len(commands), skipped


# The recorded divergences from the oracle, beside files.txt.
DIVERGENCES = "divergences.txt"


def oracleDivergences(manifest):
    """The divergences an .oracle manifest carries, its entries of a kind in DIVERGENCE_KINDS, in manifest
    order: what oracleManifest() wrote of the recorded ones."""
    divergences = []
    for line in manifest.splitlines()[1:]:
        fields = line.split(" ")
        if len(fields) == 4 and fields[2] in DIVERGENCE_KINDS:
            divergences.append(Divergence(int(fields[0]), int(fields[1]), fields[2],
                                          bytes.fromhex(fields[3]).decode("utf-8")))
    return divergences


def checkOracleDivergences(spec, divergences, rows):
    """Fails unless the .oracle of every imported row under spec, the tests/spec directory,
    carries exactly the divergences recorded for it: an edit of divergences.txt not re-imported, or of an
    .oracle by hand, would otherwise go unseen until the next import."""
    def order(divergence):
        return divergence.ordinal, divergence.kind

    for row in rows:
        if row.exclude is not None:
            continue
        oracle = (row.directory(spec) / pathlib.PurePosixPath(row.path).name).with_suffix(".oracle")
        carried = sorted(oracleDivergences(oracle.read_text(encoding="utf-8")), key=order)
        recorded = sorted(divergences.get((row.source, row.path), []), key=order)
        if carried != recorded:
            raise SystemExit(f"{oracle}: carries the divergences {carried}, but {DIVERGENCES} records {recorded}; "
                             "re-import the file")


def checkDivergenceRows(divergences, rows):
    """Fails unless every recorded divergence names an imported row: an excluded or unlisted one is never
    imported, so its divergences would be stale unseen."""
    imported = {(row.source, row.path) for row in rows if row.exclude is None}
    for source, path in divergences:
        if (source, path) not in imported:
            raise SystemExit(f"{DIVERGENCES}: {source} {path} is not imported, so its divergences "
                             "are never checked")


# The selected commands of the imported files that are imported in part, beside files.txt.
SELECTIONS = "selections.txt"


def readSelections(path):
    """The selected commands of tests/spec/selections.txt, by (source, path): the lines their commands start
    on. A row is `<source> <path> <line>…`."""
    selections = {}
    if not path.exists():
        return selections
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split()
        if len(fields) < 3 or not all(field.isdigit() for field in fields[2:]) or (fields[0], fields[1]) in selections:
            raise SystemExit(f"{path}:{number}: expected '<source> <path> <line>…', once per file, got '{line}'")
        selections[(fields[0], fields[1])] = {int(field) for field in fields[2:]}
    return selections


def checkSelectionRows(selections, rows):
    """Fails unless every selection names an imported row: an excluded or unlisted one is never imported."""
    imported = {(row.source, row.path) for row in rows if row.exclude is None}
    for source, path in selections:
        if (source, path) not in imported:
            raise SystemExit(f"{SELECTIONS}: {source} {path} is not imported, so its selection is never used")


def fetchSpec(repository, commit, target):
    """Fetches the spec repository at exactly commit into target."""
    def git(*arguments):
        subprocess.run(["git", "-C", str(target), *arguments], check=True)

    target.mkdir(parents=True)
    git("init", "-q")
    git("fetch", "-q", "--depth", "1", repository, commit)
    git("checkout", "-q", "FETCH_HEAD")


def checkout(source, lock, given, temporary):
    """A checkout of source at its pinned commit: the one given, or a fresh fetch into temporary."""
    commit = lock.get(f"source.{source}.commit")
    repository = lock.get(f"source.{source}.repository")
    if commit is None or repository is None:
        raise SystemExit(f"{LOCK.name} pins no suite source '{source}'")
    path = given.get(source)
    if path is None:
        path = temporary / "sources" / source
        fetchSpec(repository, commit, path)
    head = subprocess.run(["git", "-C", str(path), "rev-parse", "HEAD"], capture_output=True, text=True,
                          check=True).stdout.strip()
    if head != commit:
        raise SystemExit(f"{path} is at {head}, not the pinned {commit} of source '{source}'")
    dirty = subprocess.run(["git", "-C", str(path), "status", "--porcelain"], capture_output=True, text=True,
                           check=True).stdout
    if dirty:
        print(f"warning: {path} has uncommitted changes; the import may differ from the pinned commit",
              file=sys.stderr)
    return path


# The offline fixture of the command ordinals (--ordinals).
ORDINALS = ROOT / "tests" / "spec" / "ordinals"


def ordinalsFixture(rawJson):
    """The files of the ordinals fixture, {name: text}, from the JSON `wasm-tools json-from-wast
    ordinals.wast` writes: that JSON with a final newline, and its `--list-commands` listing."""
    return {"ordinals.json": rawJson.rstrip("\n") + "\n",
            "ordinals.commands": listCommands(json.loads(rawJson)["commands"])}


# The component suites (D12): the component model's own tests, wasm-tools' and a curated list of Wasmtime's,
# imported into tests/<source>/<path>/ as the core suites are, under the rows of tests/component-files.txt.

COMPONENT_FILES = ROOT / "tests" / "component-files.txt"

# The skips tests/component-skips.txt records, beside component-files.txt: those no oracle derives.
COMPONENT_SKIPS = "component-skips.txt"

# The divergences from the oracle tests/component-divergences.txt records, in divergences.txt's format.
COMPONENT_DIVERGENCES = "component-divergences.txt"

# Where the component feature table lives, whose rows say which gate Isoline implements.
FEATURE_TABLE = ROOT / "src" / "isoline" / "component" / "Features.hpp"

# Where the skip reasons a component suite's oracle may give are defined, as the runner checks them.
SKIP_REASON_TABLE = ROOT / "tests" / "spec" / "SpecCheck.hpp"

# The component feature row of Features.hpp: its emoji, its wasm-tools name and how far Isoline implements it.
FEATURE_ROW = re.compile(r'\.gate = "(?P<gate>[^"]+)",\s*\.name = "(?P<name>[^"]+)",\s*'
                         r'\.p11 = Implementation::(?P<implementation>\w+)')


class Staging(enum.Enum):
    """Whether a component file runs with the gates Features.hpp stages (Implementation::Staged), as the runner's
    ComponentFeatureSet::admittingStaged() admits them: STAGED_FILES lists the files that do."""
    REFUSED = "refused"
    ADMITTED = "admitted"


class Gate:
    """A gated component feature, a row of Features.hpp's ComponentFeatureTable."""

    def __init__(self, gate, name, implementation):
        self.gate = gate
        self.name = name  # as wasm-tools' --features spells it
        self.implementation = implementation

    def implemented(self):
        return self.implementation == "Implemented"

    def staged(self):
        """Whether Isoline stages the gate: it validates the gate's forms for a file STAGED_FILES lists only."""
        return self.implementation == "Staged"

    def admitted(self, staging):
        """Whether a file of the given Staging runs with the gate: it is implemented, or staged for a staged file."""
        return self.implemented() or (self.staged() and staging is Staging.ADMITTED)

    def reason(self):
        """The skip reason of a command that needs the gate while Isoline refuses it."""
        return "async (P12)" if self.name == "cm-async" else f"gated {self.gate}"


def readGates(text):
    """The gates of Features.hpp's text, in table order."""
    gates = [Gate(**row.groupdict()) for row in FEATURE_ROW.finditer(text)]
    if not gates:
        raise SystemExit(f"{FEATURE_TABLE}: no ComponentFeatureTable rows")
    return gates


# A SkipReasons row of SpecCheck.hpp: its prefix, what follows it, its suffix and its use.
SKIP_REASON_ROW = re.compile(r'\.prefix = "(?P<prefix>[^"]*)",\s*\.argument = SkipArgument::(?P<argument>\w+),\s*'
                             r'\.suffix = "(?P<suffix>[^"]*)",\s*\.use = ReasonUse::(?P<use>\w+)')

# What each SkipArgument admits, as reasonRowOf() checks it.
SKIP_ARGUMENTS = {
    "None": lambda text, gates: text == "",
    "Gate": lambda text, gates: text in {gate.gate for gate in gates},
    "Name": lambda text, gates: text != "" and " " not in text,
    "Line": lambda text, gates: text.isdigit(),
}


def readSkipReasons(text):
    """The skip reasons of SpecCheck.hpp's text: (prefix, argument, suffix) of each row of use Skip."""
    rows = [row.groupdict() for row in SKIP_REASON_ROW.finditer(text)]
    if not rows:
        raise SystemExit(f"{SKIP_REASON_TABLE}: no SkipReasons rows")
    return [(row["prefix"], row["argument"], row["suffix"]) for row in rows if row["use"] == "Skip"]


def isSkipReason(reason, reasons, gates):
    """Whether reason is of a SkipReasons row, as the runner requires of every skip of a component suite."""
    for prefix, argument, suffix in reasons:
        if reason.startswith(prefix) and reason.endswith(suffix) and len(reason) >= len(prefix) + len(suffix):
            if SKIP_ARGUMENTS[argument](reason[len(prefix):len(reason) - len(suffix)], gates):
                return True
    return False


# The wasm-tools features of a Wasmtime `;;!` directive, by its name: None for one that says nothing of the
# language (a hint to Wasmtime's runner).
WASMTIME_DIRECTIVES = {
    "bulk_memory": "bulk-memory",
    "component_model_async": "cm-async",
    "component_model_error_context": "cm-error-context",
    "component_model_fixed_length_lists": "cm-fixed-length-lists",
    "component_model_implements": "cm-implements",
    "component_model_map": "cm-map",
    "component_model_memory64": "cm64",
    "exceptions": "exceptions",
    "function_references": "function-references",
    "gc": "gc",
    "hogs_memory": None,
    "memory64": "memory64",
    "multi_memory": "multi-memory",
    "reference_types": "reference-types",
    "tail_call": "tail-call",
}

DIRECTIVE = re.compile(r"^;;! (?P<name>\w+) = (?P<value>true|false)$")

# A wasm-tools test's RUN line: the environment it sets, then the `wast` subcommand's arguments.
RUN_LINE = re.compile(r"^;; RUN: (?P<environment>(?:\w+=\S+ )*)wast (?P<arguments>.*)$")


def runLineFeatures(text):
    """What a wasm-tools test's `;; RUN:` line gives `wast`: the environment it sets ({name: value}) and its
    features, every `-f`/`--features` value in order, split at commas."""
    for line in text.splitlines():
        match = RUN_LINE.match(line)
        if match is None:
            continue
        environment = dict(item.split("=", 1) for item in match["environment"].split())
        features = []
        arguments = match["arguments"].split()
        for index, argument in enumerate(arguments):
            if argument in ("-f", "--features") and index + 1 < len(arguments):
                features.extend(arguments[index + 1].split(","))
            elif argument.startswith("--features="):
                features.extend(argument.removeprefix("--features=").split(","))
        return environment, [feature for feature in features if feature]
    raise Unsupported("no `;; RUN:` line running `wast`")


def directiveFeatures(text):
    """The features a Wasmtime test's `;;!` directives switch, as wasm-tools spells them: `x` for one on,
    `-x` for one off."""
    features = []
    for line in text.splitlines():
        if not line.startswith(";;!"):
            continue
        match = DIRECTIVE.match(line)
        if match is None or match["name"] not in WASMTIME_DIRECTIVES:
            raise Unsupported(f"the directive `{line}`, which WASMTIME_DIRECTIVES does not map")
        feature = WASMTIME_DIRECTIVES[match["name"]]
        if feature is not None:
            features.append(feature if match["value"] == "true" else f"-{feature}")
    return {}, features


# How a source says which features a file of it runs with: (environment, features) from its text and its
# lock entry `source.<name>.features`.
FEATURE_SOURCES = {
    "run-line": lambda text, locked: runLineFeatures(text),
    "directives": lambda text, locked: directiveFeatures(text),
    "lock": lambda text, locked: ({}, [feature for feature in locked.split(",") if feature]),
}

# The component features wasmparser 0.263.0 enables by default (src/features.rs), of those Isoline implements or
# stages: what a file runs with unless its features switch one off. A staged one (cm-async) is on only for a file
# STAGED_FILES lists.
DEFAULT_COMPONENT_FEATURES = ("cm-async", "cm-map", "cm-implements")

# The files that run with the gates Features.hpp stages, while P12 builds their runtime: (source, path). Such a
# file is skipped by no `async (P12)` rule of FILE_SKIPS, runs with the staged gates its features enable, and
# the cut gives it those gates. Adding a file is adding a row.
STAGED_FILES = (
    ("component-model", "async/async-calls-sync"),
    ("component-model", "async/big-interleaving-test"),
    ("component-model", "async/builtin-trap-poisons-instance"),
    ("component-model", "async/cancel-and-exclusive-lock"),
    ("component-model", "async/cancel-delivery"),
    ("component-model", "async/cancel-not-delivered"),
    ("component-model", "async/cancel-resumed-callback-switch"),
    ("component-model", "async/cancel-stream"),
    ("component-model", "async/cancel-subtask"),
    ("component-model", "async/cancel-targeted-resume"),
    ("component-model", "async/closed-stream"),
    ("component-model", "async/cross-abi-calls"),
    ("component-model", "async/cross-task-future"),
    ("component-model", "async/deadlock"),
    ("component-model", "async/dont-block-start"),
    ("component-model", "async/drop-cross-task-borrow"),
    ("component-model", "async/drop-stream"),
    ("component-model", "async/drop-subtask"),
    ("component-model", "async/drop-waitable-set"),
    ("component-model", "async/during-sync-call-exclusive-resume"),
    ("component-model", "async/during-sync-call-may-block-if-other-ready-threads"),
    ("component-model", "async/during-sync-call-no-sibling-resume"),
    ("component-model", "async/during-sync-scheduling-candidates"),
    ("component-model", "async/empty-wait"),
    ("component-model", "async/forward"),
    ("component-model", "async/future-completion-order"),
    ("component-model", "async/futures-must-write"),
    ("component-model", "async/idle-drop"),
    ("component-model", "async/partial-stream-copies"),
    ("component-model", "async/passing-resources"),
    ("component-model", "async/reentrance"),
    ("component-model", "async/same-component-stream-future"),
    ("component-model", "async/self-switch-traps"),
    ("component-model", "async/switch-to-ready-callback"),
    ("component-model", "async/sync-barges-in"),
    ("component-model", "async/sync-streams"),
    ("component-model", "async/trap-if-block-and-sync"),
    ("component-model", "async/trap-if-done"),
    ("component-model", "async/trap-if-sync-and-waitable-set"),
    ("component-model", "async/trap-if-transfer-in-waitable-set"),
    ("component-model", "async/validate-no-async-abi-for-sync-type"),
    ("component-model", "async/validate-no-stream-char"),
    ("component-model", "async/validate-task-return"),
    ("component-model", "async/wait-during-callback"),
    ("component-model", "async/zero-length"),
    ("component-model", "values/variants"),
    ("component-wasm-tools", "async/abi"),
    ("component-wasm-tools", "async/async-builtins"),
    ("component-wasm-tools", "async/futures"),
    ("component-wasm-tools", "async/lift"),
    ("component-wasm-tools", "async/lower"),
    ("component-wasm-tools", "async/names"),
    ("component-wasm-tools", "async/stackful"),
    ("component-wasm-tools", "async/streams"),
    ("component-wasm-tools", "async/threading"),
    ("component-wasm-tools", "async/threading-and-memory64"),
    ("component-wasm-tools", "map"),
    ("component-wasm-tools", "naming"),
    ("component-wasmtime", "resources"),
)

# The reason FILE_SKIPS skips the files of a staged gate's directory for, which a file STAGED_FILES lists escapes.
STAGED_SKIP = "async (P12)"

# Isoline's names of the core features a file may switch off, by wasm-tools' name.
CORE_FEATURE_NAMES = {"exceptions": "exception-handling"}

# The files a rule skips whole, every command for one reason: (source, a path or a directory ending in `/`,
# the reason). A file's own commands are not looked at.
FILE_SKIPS = (
    ("component-model", "async/", STAGED_SKIP),
    ("component-wasm-tools", "async/", STAGED_SKIP),
    ("component-wasm-tools", "shared-everything-threads/", "gated 🧵②"),
    ("component-wasm-tools", "error-context/", "gated 📝"),
    ("component-wasm-tools", "gc/", "core feature cut gc"),
    ("component-wasm-tools", "custom-descriptors", "core feature cut custom-descriptors"),
    ("component-wasm-tools", "values/", "gated 🪙"),
    ("component-wasm-tools", "legacy-indices", "legacy text indices"),
)


def stagingOf(source, path):
    """Whether a file runs with the staged gates: STAGED_FILES lists it."""
    return Staging.ADMITTED if (source, path) in STAGED_FILES else Staging.REFUSED


def fileSkipOf(source, path):
    """The reason a FILE_SKIPS rule skips every command of a file for, or None. A file STAGED_FILES lists escapes
    the staged gates' rules."""
    staging = stagingOf(source, path)
    for ruleSource, rulePath, reason in FILE_SKIPS:
        if reason == STAGED_SKIP and staging is Staging.ADMITTED:
            continue
        if source == ruleSource and (path == rulePath or (rulePath.endswith("/") and path.startswith(rulePath))):
            return reason
    return None


class ComponentRow:
    """One row of component-files.txt: a file imported with its pinned skip count and the features it runs
    with (the runner's `--features` and `--component-features`), or one excluded."""

    def __init__(self, source, path, skips=None, features=None, componentFeatures=None, exclude=None):
        self.source = source
        self.path = path
        self.skips = skips
        self.features = features
        self.componentFeatures = componentFeatures
        self.exclude = exclude

    def __eq__(self, other):
        return vars(self) == vars(other)

    def __repr__(self):
        return f"ComponentRow({vars(self)!r})"

    def directory(self, root):
        return root / self.source / self.path


def readComponentFiles(path):
    """The rows of component-files.txt, in order: `<source> <path> <skips> <features> <component features>`
    or `<source> <path> exclude <reason…>`."""
    rows = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split()
        if len(fields) == 5 and fields[2].isdigit():
            rows.append(ComponentRow(fields[0], fields[1], skips=int(fields[2]), features=fields[3],
                                     componentFeatures=fields[4]))
        elif len(fields) >= 4 and fields[2] == "exclude":
            rows.append(ComponentRow(fields[0], fields[1], exclude=" ".join(fields[3:])))
        else:
            raise SystemExit(f"{path}:{number}: expected '<source> <path> <skips> <features> <component features>' "
                             f"or '<source> <path> exclude <reason>', got '{line}'")
    return rows


class RecordedSkip:
    """A skip tests/component-skips.txt records for one command: one no oracle derives."""

    def __init__(self, ordinal, line, reason):
        self.ordinal = ordinal
        self.line = line
        self.reason = reason

    def __eq__(self, other):
        return vars(self) == vars(other)

    def __repr__(self):
        return f"RecordedSkip({self.ordinal!r}, {self.line!r}, {self.reason!r})"


# The reasons a recorded skip may give, each with what proves it: the pinned wasm-tools failing the command
# (one it cannot be the oracle of); the line of Wasmtime's restrictions.wast that asserts the same refusal, a
# restriction of Wasmtime's the component model does not make; or the line of definitions.py the pinned
# canonical ABI does otherwise at.
ORACLE_UNAVAILABLE = re.compile(r"^oracle unavailable since [0-9a-f]{8,40}$")
WASMTIME_RESTRICTION = re.compile(r"^wasmtime restriction \(restrictions\.wast:(?P<line>[1-9][0-9]*)\)$")
DEFINITIONS_DIVERGENCE = re.compile(r"^diverges from CM pin \(definitions\.py:(?P<line>[1-9][0-9]*)\)$")
RECORDED_REASONS = (ORACLE_UNAVAILABLE, WASMTIME_RESTRICTION, DEFINITIONS_DIVERGENCE)
# The recorded reasons the pinned wasm-tools must fail the command for: a record it passes is stale.
ORACLE_FAILING_REASONS = (ORACLE_UNAVAILABLE, WASMTIME_RESTRICTION)
WASMTIME_SOURCE = "component-wasmtime"
RESTRICTIONS_WAST = "restrictions.wast"
# A directive's expected message, closing it: `  "<message>")`.
CLOSING_MESSAGE = re.compile(r'^\s*"(?P<message>[^"]*)"\)\s*$')
# A name a message quotes, which another script's same refusal quotes for its own definition.
QUOTED_NAME = re.compile(r"`[^`]*`")


def readComponentSkips(path):
    """The recorded skips of component-skips.txt, by (source, path): `<source> <path> <ordinal> <line> <reason…>`
    with a reason of RECORDED_REASONS."""
    skips = {}
    if not path.exists():
        return skips
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split(None, 4)
        if (len(fields) != 5 or not fields[2].isdigit() or not fields[3].isdigit()
                or not any(reason.match(fields[4]) for reason in RECORDED_REASONS)):
            raise SystemExit(f"{path}:{number}: expected '<source> <path> <ordinal> <line> <reason>' with the reason "
                             f"'oracle unavailable since <commit>', 'wasmtime restriction (restrictions.wast:<line>)' "
                             f"or 'diverges from CM pin (definitions.py:<line>)', got '{line}'")
        skips.setdefault((fields[0], fields[1]), []).append(RecordedSkip(int(fields[2]), int(fields[3]), fields[4]))
    return skips


def checkDefinitionsLine(reason, definitions):
    """Fails unless a definitions.py divergence names a line the pinned definitions.py has: definitions is its
    line count."""
    match = DEFINITIONS_DIVERGENCE.match(reason)
    if match is not None and int(match["line"]) > definitions:
        raise SystemExit(f"'{reason}': definitions.py has {definitions} lines at the pin")


def checkRestriction(where, source, reason, command, restrictions):
    """Fails unless a Wasmtime restriction names, in Wasmtime's own restrictions.wast (its lines), an assert_invalid
    that expects the refusal the skipped command does, whatever names the messages quote: the same restriction,
    asserted where Wasmtime keeps them."""
    match = WASMTIME_RESTRICTION.match(reason)
    if match is None:
        return
    if source != WASMTIME_SOURCE:
        raise SystemExit(f"{where}: '{reason}': only {WASMTIME_SOURCE} has Wasmtime's restrictions")
    start = int(match["line"]) - 1
    if start >= len(restrictions) or restrictions[start].strip() != "(assert_invalid":
        raise SystemExit(f"{where}: '{reason}': {RESTRICTIONS_WAST} has no assert_invalid on that line")
    message = next((found["message"] for found in map(CLOSING_MESSAGE.match, restrictions[start + 1:]) if found), None)
    def refusal(text):
        return None if text is None else QUOTED_NAME.sub("``", text)
    if command["type"] != "assert_invalid" or refusal(command.get("text")) != refusal(message):
        raise SystemExit(f"{where}: '{reason}': the command expects '{command.get('text')}', "
                         f"{RESTRICTIONS_WAST} there '{message}'")


class ComponentOracle:
    """What the pinned wasm-tools says of one component file: validate(binary, features) is its message for a
    binary under features (None when it accepts it), and failures the ordinals of the commands its `wast`
    fails with the file's own features."""

    def __init__(self, validate, failures):
        self.validate = validate
        self.failures = failures


class ComponentPoisoning(Poisoning):
    """The skips of one component file, command by command, in order: those no Isoline run can pass (a gate
    it refuses, a core feature it cuts, an oracle the pinned wasm-tools cannot give), and those that use a
    skipped module, which give their root's reason, a SkipReasons form with no line."""

    def __init__(self, source, oracle, fileFeatures, cutFeatures, candidates, nyi):
        super().__init__(source, lambda filename: [], None)
        self.oracle = oracle
        self.fileFeatures = fileFeatures  # the file's features, wasm-tools' `--features` value
        self.cutFeatures = cutFeatures  # Isoline's, the cut with the file's own disabled features
        self.candidates = candidates  # (wasm-tools feature, reason) of what the cut takes away
        self.nyi = nyi  # whether the suite's nyi.txt lists the file

    def skipOf(self, ordinal, command, recorded=None):
        where = command["line"]
        poison = self.poisonOf(command)
        if poison is not None and recorded is not None:
            raise SystemExit(f"{self.source}:{where}: a recorded skip of a command that uses a skipped module")
        if poison is None:
            reason = recorded or self.failureOf(ordinal, command) or self.cutReasonOf(command)
            poison = Poison(reason, where) if reason else None
        self.update(command, poison)
        return poison.reason if poison else None

    def failureOf(self, ordinal, command):
        """The reason of a command the pinned wasm-tools fails: the suite's nyi.txt names its file, or else it
        must be recorded, which the caller has checked."""
        if ordinal not in self.oracle.failures:
            return None
        if self.nyi:
            return "upstream nyi.txt"
        raise SystemExit(f"{self.source}:{command['line']}: the pinned wasm-tools fails the directive; record it in "
                         f"{COMPONENT_SKIPS} as 'oracle unavailable since <commit>'")

    def cutReasonOf(self, command):
        """The reason of a command whose module Isoline's cut changes the verdict on, or None."""
        kind = command["type"]
        filename = encodedModuleOf(command)
        if kind not in CUT_EXPECTATIONS or filename is None:
            return None
        where = command["line"]
        suite = self.oracle.validate(filename, self.fileFeatures)
        if (suite is None) != (CUT_EXPECTATIONS[kind] == VALID):
            raise SystemExit(f"{self.source}:{where}: {kind}: the pinned wasm-tools disagrees with the suite "
                             f"({suite or 'valid'})")
        isoline = self.oracle.validate(filename, self.cutFeatures)
        if isoline == suite:
            return None
        reason = self.candidateOf(filename, suite)
        if reason is None and CUT_EXPECTATIONS[kind] == VALID:
            raise SystemExit(f"{self.source}:{where}: {kind}: the cut rejects a module the suite expects valid, and no "
                             f"gate it refuses explains it: {isoline}")
        return reason

    def candidateOf(self, filename, wanted):
        """The reason of the first thing the cut takes away that gives the suite's verdict back, alone or, when
        none does alone, as the first one all of them need."""
        def verdict(features):
            return self.oracle.validate(filename, ",".join([self.cutFeatures, *features]))

        for feature, reason in self.candidates:
            if verdict([feature]) == wanted:
                return reason
        everything = [feature for feature, _ in self.candidates]
        if verdict(everything) != wanted:
            return None
        for feature, reason in self.candidates:
            if verdict([other for other in everything if other != feature]) != wanted:
                return reason
        return None


def componentFeaturesOn(features):
    """The component features a file runs with in wasm-tools, from its features: the defaults, as it switches
    them, and the ones it switches on (core features among them); and the core features it switches off."""
    on = set(DEFAULT_COMPONENT_FEATURES)
    off = []
    for feature in features:
        name = feature.removeprefix("-")
        if feature.startswith("-"):
            on.discard(name)
            off.append(name)
        else:
            on.add(name)
    return on, off


def componentFeaturesOf(features, gates, staging=Staging.REFUSED):
    """What a file runs with: the runner's `--features` (all, less the core features the file switches off) and
    `--component-features` (the gates Isoline implements that are on, and the staged ones of a staged file,
    `none` when none is), from the file's wasm-tools features."""
    on, switchedOff = componentFeaturesOn(features)
    off = []
    for name in switchedOff:
        if not any(gate.name == name for gate in gates):
            if name not in CORE_FEATURE_NAMES:
                raise SystemExit(f"the core feature `{name}` is switched off, which CORE_FEATURE_NAMES does not map")
            off.append(f"-{CORE_FEATURE_NAMES[name]}")
    admitted = [gate.name for gate in gates if gate.admitted(staging) and gate.name in on]
    return ",".join(["all", *off]), ",".join(admitted) or "none"


def cutFeaturesOf(cut, features, gates, staging=Staging.REFUSED):
    """Isoline's wasm-tools features for a file: the cut, the core features the file switches off, and for a
    staged file the staged gates it runs with."""
    on, _ = componentFeaturesOn(features)
    staged = [gate.name for gate in gates if staging is Staging.ADMITTED and gate.staged() and gate.name in on]
    return ",".join([cut, *[feature for feature in features if feature.startswith("-")], *staged])


def cutCandidates(features, gates, cut, staging=Staging.REFUSED):
    """What the cut takes away from a file's features, (wasm-tools feature, reason) in order: each gate Isoline
    refuses (a staged one, unless the file is staged), then every core feature the cut switches off (GC's
    component half, cm-gc, with GC), then every core feature the file switches on beyond the cut."""
    candidates = [(gate.name, gate.reason()) for gate in gates if not gate.admitted(staging)]
    for feature in cut.split(","):
        if feature.startswith("-"):
            candidates.append((feature[1:], f"core feature cut {feature[1:]}"))
            if feature == "-gc":
                candidates.append(("cm-gc", "core feature cut gc"))
    known = {feature for feature, _ in candidates}
    for feature in features:
        if not feature.startswith("-") and feature not in known:
            candidates.append((feature, f"core feature cut {feature}"))
            known.add(feature)
    return candidates


def componentManifest(name, row, commands, forms, poisoning, fileSkip, recorded, reasons, gates, divergences=()):
    """The .oracle manifest of an imported component file, the binaries it names and how many commands it
    skips: oracleManifest()'s, with the component suites' skips (component-files.txt, docs/conformance.md)."""
    where = f"{row.source} {row.path}"
    entries = [{} for _ in commands]
    binaries = {}
    pending = {skip.ordinal: skip for skip in recorded}
    for ordinal, (command, form) in enumerate(zip(commands, forms)):
        encoded = encodedModuleOf(command)
        if command["type"] in MODULE_BEARING and form in (TEXT, QUOTE) and encoded is not None:
            target = f"{name}.{ordinal}.wasm"
            binaries[target] = encoded
            entries[ordinal]["wasm"] = target
        skip = pending.pop(ordinal, None)
        if skip is not None and skip.line != command["line"]:
            raise SystemExit(f"{where}: the recorded skip of command {ordinal} (line {skip.line}): the command is on "
                             f"line {command['line']}; the record is stale")
        if fileSkip is not None:
            if skip is not None:
                raise SystemExit(f"{where}: a recorded skip of command {ordinal} in a file FILE_SKIPS skips whole")
            reason = fileSkip
        else:
            if (skip is not None and any(reason.match(skip.reason) for reason in ORACLE_FAILING_REASONS)
                    and ordinal not in poisoning.oracle.failures):
                raise SystemExit(f"{where}: the recorded skip of command {ordinal} (line {skip.line}): the pinned "
                                 "wasm-tools passes it; the record is stale")
            reason = poisoning.skipOf(ordinal, command, skip.reason if skip else None)
        if reason is not None:
            if not isSkipReason(reason, reasons, gates):
                raise SystemExit(f"{where}: command {ordinal} (line {command['line']}): '{reason}' is no SkipReasons "
                                 "row's reason")
            entries[ordinal]["skip"] = hexOf(reason)
    if pending:
        raise SystemExit(f"{where}: recorded skips of commands the script does not have: {sorted(pending)}")
    applyDivergences(where, commands, forms, entries, divergences)
    lines = [f"commands {len(commands)}"]
    for ordinal, (command, entry) in enumerate(zip(commands, entries)):
        lines.extend(f"{ordinal} {command['line']} {kind} {entry[kind]}" for kind in ENTRY_ORDER if kind in entry)
    skipped = sum("skip" in entry for entry in entries)
    return "\n".join(lines) + "\n", binaries, skipped


# A directive `wasm-tools wast` fails: `failed directive on <file>:<line>:<column>`.
FAILED_DIRECTIVE = re.compile(r"^failed directive on .*:(?P<line>\d+):\d+$")


def wastFailures(wasmTools, wast, features, environment, script):
    """The ordinals of the commands `wasm-tools wast` fails in wast with features: script is its commands as
    scanScript() reads them, whose lines are those of the directives `wast` names."""
    arguments = [str(wasmTools), "wast", str(wast)] + ([f"--features={','.join(features)}"] if features else [])
    result = subprocess.run(arguments, capture_output=True, text=True, check=False,
                            env={**os.environ, **environment})
    lines = {int(match["line"]) for match in map(FAILED_DIRECTIVE.match, result.stderr.splitlines()) if match}
    if result.returncode != 0 and not lines:
        raise SystemExit(f"{wast.name}: wasm-tools wast failed, naming no directive:\n{result.stderr}")
    ordinals = {ordinal for ordinal, command in enumerate(script) if command.line in lines}
    if len(ordinals) != len(lines):
        raise SystemExit(f"{wast.name}: wasm-tools wast fails directives on lines {sorted(lines)}, not all of them "
                         "a command's")
    return ordinals


def validatorOf(wasmTools, work):
    """validate(filename, features) of ComponentOracle: `wasm-tools validate`'s message, memoized."""
    cache = {}

    def validate(filename, features):
        key = (filename, features)
        if key not in cache:
            cache[key] = oracleMessage(wasmTools, features, work / filename)
        return cache[key]

    return validate


def nyiFiles(checkout, testsDirectory):
    """The paths the suite's nyi.txt lists, without `.wast`, relative to its test directory; empty without one."""
    nyi = checkout / testsDirectory / "nyi.txt"
    if not nyi.exists():
        return set()
    return {line.strip().removeprefix("./").removesuffix(".wast")
            for line in nyi.read_text(encoding="utf-8").splitlines() if line.strip() and not line.startswith("#")}


def convertComponent(wasmTools, lock, row, checkout, outDir, work, recorded, reasons, gates, divergences=()):
    """Imports one component file into outDir, as convert() does a core one, and returns its command count, how
    many it skips and the features it runs with."""
    testsDirectory = lock[f"source.{row.source}.tests"]
    wast = checkout / testsDirectory / f"{row.path}.wast"
    script = wast.read_text(encoding="utf-8")
    fileSkip = fileSkipOf(row.source, row.path)
    staging = stagingOf(row.source, row.path)
    reader = FEATURE_SOURCES[lock[f"source.{row.source}.features-from"]]
    try:
        environment, features = reader(script, lock.get(f"source.{row.source}.features", ""))
    except Unsupported as unsupported:
        raise SystemExit(f"{wast.name}: {unsupported}") from None
    work.mkdir(parents=True)
    jsonPath = work / f"{wast.stem}.json"
    result = subprocess.run([str(wasmTools), "json-from-wast", str(wast), "-o", str(jsonPath), "--wasm-dir", str(work)],
                            capture_output=True, text=True, check=False, env={**os.environ, **environment})
    if result.returncode != 0:
        raise SystemExit(f"{wast.name}: wasm-tools json-from-wast failed:\n{result.stderr}")
    commands = json.loads(jsonPath.read_text(encoding="utf-8"))["commands"]
    try:
        scanned = scanScript(script)
    except Unsupported as unsupported:
        raise SystemExit(f"{wast.name}: {unsupported}") from None
    forms = moduleForms(wast.name, scanned, commands)
    restrictions = wast.with_name(RESTRICTIONS_WAST)
    for skip in recorded:
        if WASMTIME_RESTRICTION.match(skip.reason) and skip.ordinal < len(commands):
            checkRestriction(f"{row.source} {row.path}", row.source, skip.reason, commands[skip.ordinal],
                             restrictions.read_text(encoding="utf-8").splitlines() if restrictions.exists() else [])
    fileFeatures = ",".join(features)
    cutFeatures = cutFeaturesOf(lock["component.cut.features"], features, gates, staging)
    failures = set() if fileSkip else wastFailures(wasmTools, wast, features, environment, scanned)
    oracle = ComponentOracle(validatorOf(wasmTools, work), failures)
    poisoning = ComponentPoisoning(f"{row.source} {row.path}", oracle, fileFeatures, cutFeatures,
                                   cutCandidates(features, gates, lock["component.cut.features"], staging), row.path in nyiFiles(checkout, testsDirectory))
    manifest, binaries, skipped = componentManifest(wast.stem, row, commands, forms, poisoning, fileSkip, recorded,
                                                    reasons, gates, divergences)
    if outDir.exists():
        shutil.rmtree(outDir)
    outDir.mkdir(parents=True)
    shutil.copyfile(wast, outDir / f"{wast.stem}.wast")
    for target, filename in binaries.items():
        shutil.copyfile(work / filename, outDir / target)
    (outDir / f"{wast.stem}.oracle").write_text(manifest, encoding="utf-8", newline="\n")
    return len(commands), skipped, componentFeaturesOf(features, gates, staging)


def importComponents(wasmTools, lock, given, root):
    """Imports every row of component-files.txt under root, the tests directory; fails when a row's skip count or
    features differ from what the import finds."""
    rows = [row for row in readComponentFiles(root / COMPONENT_FILES.name) if row.exclude is None]
    recorded = readComponentSkips(root / COMPONENT_SKIPS)
    divergences = readDivergences(root / COMPONENT_DIVERGENCES)
    checkDivergenceRows(divergences, rows)
    imported = {(row.source, row.path) for row in rows}
    for key in recorded:
        if key not in imported:
            raise SystemExit(f"{COMPONENT_SKIPS}: {key[0]} {key[1]} is not imported, so its skips are never checked")
    gates = readGates(FEATURE_TABLE.read_text(encoding="utf-8"))
    reasons = readSkipReasons(SKIP_REASON_TABLE.read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory(prefix="isoline-component-spec-") as temporary:
        temporary = pathlib.Path(temporary)
        checkouts = {}
        mismatches = []
        for row in rows:
            if row.source not in checkouts:
                checkouts[row.source] = checkout(row.source, lock, given, temporary)
                if row.source == "component-model":
                    definitions = checkouts[row.source] / "design" / "mvp" / "canonical-abi" / "definitions.py"
                    lines = len(definitions.read_text(encoding="utf-8").splitlines())
                    for skips in recorded.values():
                        for skip in skips:
                            checkDefinitionsLine(skip.reason, lines)
            commands, skipped, (features, componentFeatures) = convertComponent(
                wasmTools, lock, row, checkouts[row.source], row.directory(root),
                temporary / "json" / row.source / row.path, recorded.get((row.source, row.path), []), reasons, gates,
                divergences.get((row.source, row.path), []))
            print(f"{row.source} {row.path}: {commands} commands, {skipped} skipped")
            pinned = (row.skips, row.features, row.componentFeatures)
            if pinned != (skipped, features, componentFeatures):
                mismatches.append(f"{row.source} {row.path} {skipped} {features} {componentFeatures} "
                                  f"(component-files.txt pins {' '.join(map(str, pinned))})")
        if mismatches:
            raise SystemExit("skip counts or features differ from component-files.txt; update it only if each "
                             "change is meant:\n  " + "\n  ".join(mismatches))


def sourceArgument(text):
    name, separator, path = text.partition("=")
    if not separator or not name or not path:
        raise argparse.ArgumentTypeError(f"expected <name>=<checkout>, got '{text}'")
    return name, pathlib.Path(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--source", type=sourceArgument, action="append", default=[], metavar="NAME=CHECKOUT",
                        help="an existing checkout of a suite source at its pinned commit (repeatable)")
    parser.add_argument("--wasm-tools", type=pathlib.Path, help="the wasm-tools to use (default: fetched)")
    parser.add_argument("--suite", choices=("core", "component"), default="core",
                        help="the core suites of tests/spec/files.txt, or the component suites of "
                             "tests/component-files.txt (default: core)")
    parser.add_argument("--out", type=pathlib.Path, help="the output root (default: tests/spec for the core "
                                                         "suites, tests for the component suites)")
    parser.add_argument("--list-commands", type=pathlib.Path, metavar="WAST",
                        help="print the `<ordinal> <type>` of each command of one .wast file, and import nothing")
    parser.add_argument("--ordinals", type=pathlib.Path, nargs="?", const=ORDINALS, metavar="DIRECTORY",
                        help="regenerate the ordinals fixture in DIRECTORY (default: tests/spec/ordinals) from "
                             "its ordinals.wast, and import nothing")
    arguments = parser.parse_args()

    fetchTools = loadFetchTools()
    lock = fetchTools.readLock(LOCK)
    wasmTools = arguments.wasm_tools or fetchTools.ensureWasmTools(LOCK)
    if arguments.wasm_tools:
        print(f"warning: {arguments.wasm_tools} is not checked against the wasm-tools hash pinned in "
              f"{LOCK.name}; the import is reproducible only with the pinned build", file=sys.stderr)
    if arguments.list_commands:
        with tempfile.TemporaryDirectory(prefix="isoline-spec-") as temporary:
            commands = jsonFromWast(wasmTools, arguments.list_commands, pathlib.Path(temporary) / "json")
        sys.stdout.write(listCommands(commands))
        return 0
    if arguments.ordinals:
        with tempfile.TemporaryDirectory(prefix="isoline-spec-") as temporary:
            work = pathlib.Path(temporary) / "json"
            # From the fixture's directory, so that the JSON names the script as the committed one does.
            jsonFromWast(wasmTools, pathlib.Path("ordinals.wast"), work, cwd=arguments.ordinals)
            rawJson = (work / "ordinals.json").read_text(encoding="utf-8")
        for name, text in ordinalsFixture(rawJson).items():
            (arguments.ordinals / name).write_text(text, encoding="utf-8", newline="\n")
        return 0
    if arguments.suite == "component":
        importComponents(wasmTools, lock, dict(arguments.source), arguments.out or COMPONENT_FILES.parent)
        return 0
    arguments.out = arguments.out or ROOT / "tests" / "spec"
    cutFeatures = lock.get("cut.features")
    if cutFeatures is None:
        raise SystemExit(f"{LOCK.name} pins no cut.features")
    rows = [row for row in readFiles(arguments.out / "files.txt") if row.exclude is None]
    divergences = readDivergences(arguments.out / DIVERGENCES)
    checkDivergenceRows(divergences, rows)
    selections = readSelections(arguments.out / SELECTIONS)
    checkSelectionRows(selections, rows)
    given = dict(arguments.source)

    with tempfile.TemporaryDirectory(prefix="isoline-spec-") as temporary:
        temporary = pathlib.Path(temporary)
        checkouts = {}
        mismatches = []
        for row in rows:
            if row.source not in checkouts:
                checkouts[row.source] = checkout(row.source, lock, given, temporary)
            work = temporary / "json" / row.source / row.path
            wast = checkouts[row.source] / "test" / f"{row.path}.wast"
            commands, skipped = convert(wasmTools, cutFeatures, wast, row.directory(arguments.out), work,
                                        divergences.get((row.source, row.path), []),
                                        selections.get((row.source, row.path)))
            print(f"{row.source} {row.path}: {commands} commands, {skipped} skipped")
            if skipped != row.skips:
                mismatches.append(f"{row.source} {row.path}: {skipped} skipped, files.txt pins {row.skips}")
        if mismatches:
            raise SystemExit("skip counts differ from files.txt; update it only if each new skip is meant:\n  "
                             + "\n  ".join(mismatches))


if __name__ == "__main__":
    sys.exit(main())
