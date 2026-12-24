#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""No precondition of the C++ code is reachable from C input: every path from an exported C function to
core::detail::fail (a failed Require or Guarantee) passes through a row of the precondition table, after the
C check the row names (plan P17a Task 17, I14).

The call graph is derived mechanically, from the LLVM IR of every translation unit of isoline_c_static and of the
static libraries it links (the build tree's compile_commands.json names them), compiled once more by an LLVM Clang
to textual IR at -O0, so that nothing is inlined away:

  - a direct call is an edge to its callee, merged across translation units by symbol name (an internal symbol is
    its translation unit's own);
  - an indirect call is resolved conservatively by the type Clang's control-flow-integrity instrumentation tests it
    against (-fsanitize=cfi-icall, which tests even code that never runs it): it reaches every function whose
    address is taken anywhere and whose !type is that function type;
  - a virtual call is resolved by its class (-fwhole-program-vtables): it reaches the function in that slot of
    every vtable compatible with the class, so an override in any class derived from it is reached;
  - an indirect call the scan can resolve neither way is itself a finding: a call it cannot follow is a path it
    cannot judge.

A row of src/isoline/c/detail/PreconditionRows.hpp names a site, the C++ function whose preconditions the C layer
establishes before it calls it, and a guard, the C-layer function that checks them. The scan holds that:

  1. every path from an exported function to core::detail::fail reaches a row's site first (a site is where the
     walk stops: what lies beneath it is the site's preconditions, which its guard has established);
  2. every path from an exported function to a row's site passes through the row's guard (the guard dominates the
     site in the call graph; a guard of several functions, `a|b`, through one of them), except for a teardown row
     (guard `*`): a destructor reached through std::shared_ptr's control block, one virtual call for every type it
     manages, from every release of every owner, which its test ends in every order instead; and
  3. every row's site is reachable from an exported function, so the table cannot rot.

Sites and guards are matched by their demangled names without parameters or template arguments, so a row covers
every overload and every instantiation. What
the call graph cannot see: a call made by a system library (the C++ runtime's), which reaches back into Isoline
only through a function pointer the scan already counts as taken, and inline assembly, which calls nothing.

Usage:
  c-api-require-reach.py check --build-dir <tree> --clang <clang++> --work <directory> --symbols <list>
                               --rows <PreconditionRows.hpp> [--jobs <n>] <target>...
  c-api-require-reach.py analyze --symbols <list> --rows <PreconditionRows.hpp> --cxxfilt <tool> <file.ll>...
"""

import argparse
import collections
import concurrent.futures
import hashlib
import json
import os
import pathlib
import re
import shlex
import subprocess
import sys

# The LLVM majors whose textual IR the scan reads (`llvm.type.test`, `!type`, vtable initializers); CI's Clang is
# 22 (.github/workflows/build.yml, LLVM_VERSION), a Homebrew one 23. A major outside this pin is refused, not
# guessed at: the IR's spelling is not a stable interface.
SUPPORTED_LLVM_MAJORS = (22, 23)

# The function every failed Require and Guarantee ends in (core/Assert.hpp).
FAIL_PREFIX = "_ZN4core6detail4fail"

# The flags of a build's compile command that the IR does not take: warnings (the IR is not the build), debug
# information, sanitizers, coverage and LTO (the scan sets its own), and the output.
DROPPED_FLAG = re.compile(r"^(-W.*|-pedantic.*|-g.*|-fsanitize.*|-fno-sanitize.*|-fprofile.*|-fcoverage.*|--coverage"
                          r"|-flto.*|-fdiagnostics-color.*|-fcolor-diagnostics|-O.|-fvisibility.*|-fdebug-prefix-map.*"
                          r"|-fmacro-prefix-map.*|-fmodules.*|-ftime-trace.*)$")
DROPPED_WITH_VALUE = {"-o", "-MF", "-MT", "-MQ", "--serialize-diagnostics"}
DROPPED_ALONE = {"-c", "-MD", "-MMD", "-Werror"}
SCAN_FLAGS = ["-O0", "-w", "-flto", "-fvisibility=hidden", "-fwhole-program-vtables", "-fsanitize=cfi-icall",
              "-fsanitize-trap=cfi-icall", "-fno-sanitize-ignorelist", "-S", "-emit-llvm"]
SOURCE_SUFFIXES = {".cpp", ".cc", ".cxx", ".c", ".mm", ".m"}

NAME = r'(?:"[^"]+"|[-\w.$]+)'
DEFINE = re.compile(r"^define\s+(?P<attributes>[^@]*)@(?P<name>" + NAME + r")\(")
# A type id is a string (a type of external linkage) or a metadata node (one of internal linkage, its module's own).
TYPE_TEST = re.compile(r"%(?P<result>[-\w.$]+) = (?:tail )?call i1 @llvm\.(?:public\.)?type\.test\(ptr %(?P<pointer>"
                       r"[-\w.$]+), metadata !(?:\"(?P<type>[^\"]+)\"|(?P<node>\d+))\)")
SLOT_POINTER = re.compile(r"%(?P<result>[-\w.$]+) = getelementptr (?:inbounds )?(?:nuw )?(?:nusw )?(?P<element>ptr|i8)"
                          r", ptr %(?P<base>[-\w.$]+), i64 (?P<index>\d+)")
LOAD_POINTER = re.compile(r"%(?P<result>[-\w.$]+) = load ptr, ptr %(?P<source>[-\w.$]+)")
CALL = re.compile(r"\b(?:call|invoke)\b(?P<rest>.*)$")
CALLEE = re.compile(r"(?P<kind>[@%])(?P<name>" + NAME + r")\(")
REFERENCE = re.compile(r"@(?P<name>" + NAME + r")")
TYPE_ATTACHMENT = re.compile(r"!type !(\d+)")
TYPE_NODE = re.compile(r"^!(\d+) = !\{i64 (\d+), !(?:\"([^\"]+)\"|(\d+))\}")
GLOBAL = re.compile(r"^@(?P<name>" + NAME + r") = (?P<rest>.*)$")
VTABLE_ELEMENT = re.compile(r"\bptr\s+(?P<element>null|@" + NAME + r"|inttoptr\s*\([^)]*\)|getelementptr[^)]*\))")
ROW = re.compile(r"\.site\s*=\s*\"(?P<site>[^\"]+)\"\s*,\s*\.guard\s*=\s*\"(?P<guard>[^\"]+)\""
                 r"[^}\n]*?(?:\.reach\s*=\s*RowReach::(?P<reach>\w+))?\s*\}")

# A row's reach (RowReach in PreconditionRows.hpp): Always, a site every standard library's build reaches; or
# SomeLibraries, one reached through a standard library function the scan follows under one library and not the
# other (libstdc++'s std::call_once runs its callable from inside the shared library), which is no stale row where
# it is unreached and is held to its guard wherever it is reached.
REACH_ALWAYS = "Always"
REACH_SOME_LIBRARIES = "SomeLibraries"


# The guard of a teardown row: a destructor reached from every release of a shared owner (std::shared_ptr's control
# block is one virtual call for every type it manages), which the call graph cannot tell apart; its row's test
# ends every owner in every order instead.
TEARDOWN = "*"

# Where std::shared_ptr's control block frees itself, after its object is gone: libstdc++'s _M_destroy, libc++'s
# __on_zero_shared_weak. Each is one virtual call for every control block type, so the scan reaches every
# allocator's deallocate from every release of every owner (an arena's among them, by a block its record memory
# holds, not the arena). Each returns the block to the allocator the block itself holds, the one that allocated it:
# the walk stops there, as at a teardown row, which would name each standard library's spelling and be stale under
# the other's.
CONTROL_BLOCK_FREES = frozenset({
    "std::_Sp_counted_ptr_inplace::_M_destroy",
    "std::_Sp_counted_deleter::_M_destroy",
    "std::_Sp_counted_ptr::_M_destroy",
    "std::__shared_ptr_emplace::__on_zero_shared_weak",
    "std::__shared_ptr_pointer::__on_zero_shared_weak",
})
# The parts CoroSplit splits a coroutine into, beside its ramp.
COROUTINE_PARTS = (".resume", ".destroy", ".cleanup")
# A coroutine handle's members that resume or destroy a frame (libc++'s and libstdc++'s std::coroutine_handle).
COROUTINE_HANDLE = re.compile(r"16coroutine_handle.*E(?:6resume|7destroy|clEv)")

# Separates an internal symbol's name from its module's in a node key.
LOCAL = "@@"


def unquote(name):
    return name[1:-1] if name.startswith('"') else name


class Module:
    """What one translation unit's IR says: its functions' calls, the functions whose address it takes, its
    functions' !type ids and its vtables."""

    def __init__(self, identity):
        self.identity = identity
        self.local = set()  # internal and private functions: their names are this module's own
        self.calls = collections.defaultdict(set)  # function -> direct callees (raw names)
        self.typedCalls = collections.defaultdict(set)  # function -> function type ids it calls indirectly
        self.virtualCalls = collections.defaultdict(set)  # function -> (class id, byte offset)
        self.unresolved = collections.defaultdict(int)  # function -> indirect calls of no known type
        self.taken = set()  # functions whose address is taken (raw names)
        self.functionTypes = collections.defaultdict(set)  # function -> its !type ids
        self.vtables = []  # (elements, [(address point, class id)])


def parseModule(text, identity):
    """Reads one module's textual IR."""
    module = Module(identity)
    typeNodes = {}
    for line in text.splitlines():
        match = TYPE_NODE.match(line)
        if match:
            typeId = match.group(3) or f"!{match.group(4)}{LOCAL}{identity}"
            typeNodes[match.group(1)] = (int(match.group(2)), typeId)
    pendingTypes = []  # (function, [node ids]) resolved once every node is known
    pendingVtables = []
    current = None
    vtableOf = {}  # register -> class id
    slotOf = {}  # register -> (class id, byte offset)
    functionOf = {}  # register -> (class id, byte offset): a loaded virtual function
    typeOf = {}  # register -> function type id tested
    for line in text.splitlines():
        if current is None:
            match = DEFINE.match(line)
            if match:
                current = unquote(match.group("name"))
                attributes = match.group("attributes")
                if re.search(r"\b(internal|private)\b", attributes):
                    module.local.add(current)
                module.calls[current]  # every function is a node, even one that calls nothing
                pendingTypes.append((current, TYPE_ATTACHMENT.findall(line[match.end():])))
                vtableOf, slotOf, functionOf, typeOf = {}, {}, {}, {}
                continue
            match = GLOBAL.match(line)
            if match:
                rest = match.group("rest")
                for reference in REFERENCE.finditer(rest):
                    module.taken.add(unquote(reference.group("name")))
                attached = TYPE_ATTACHMENT.findall(rest)
                if attached and "constant" in rest:
                    elements = [element.group("element") for element in VTABLE_ELEMENT.finditer(rest.split(", align")[0])]
                    pendingVtables.append((elements, attached))
            continue
        if line.startswith("}"):
            current = None
            continue
        match = TYPE_TEST.search(line)
        if match:
            typeId = match.group("type") or f"!{match.group('node')}{LOCAL}{identity}"
            if typeId.startswith("_ZTSF"):
                typeOf[match.group("pointer")] = typeId
            elif typeId.startswith("_ZTS"):
                vtableOf[match.group("pointer")] = typeId
            else:  # an internal type, a function's or a class's: what the pointer is used for tells
                typeOf[match.group("pointer")] = typeId
                vtableOf[match.group("pointer")] = typeId
            continue
        match = SLOT_POINTER.search(line)
        if match and match.group("base") in vtableOf:
            scale = 8 if match.group("element") == "ptr" else 1
            slotOf[match.group("result")] = (vtableOf[match.group("base")], int(match.group("index")) * scale)
            continue
        match = LOAD_POINTER.search(line)
        if match:
            source = match.group("source")
            if source in slotOf:
                functionOf[match.group("result")] = slotOf[source]
            elif source in vtableOf:
                functionOf[match.group("result")] = (vtableOf[source], 0)
            continue
        call = CALL.search(line)
        calleeName = None
        if call and " asm " not in call.group("rest"):
            callee = CALLEE.search(call.group("rest"))
            if callee:
                calleeName = callee.group("name")
                if callee.group("kind") == "@":
                    name = unquote(calleeName)
                    if not name.startswith("llvm."):
                        module.calls[current].add(name)
                else:
                    register = unquote(calleeName)
                    if register in functionOf:
                        module.virtualCalls[current].add(functionOf[register])
                    elif register in typeOf:
                        module.typedCalls[current].add(typeOf[register])
                    else:
                        module.unresolved[current] += 1
        # Every other function named on the line has its address taken (a callee's own name does not).
        for reference in REFERENCE.finditer(line):
            name = unquote(reference.group("name"))
            if name.startswith("llvm."):
                continue
            if calleeName is not None and reference.group("name") == calleeName and line[reference.end():].startswith("("):
                continue
            module.taken.add(name)
    for function, nodes in pendingTypes:
        for node in nodes:
            if node in typeNodes and not typeNodes[node][1].startswith(("_ZTSN", "_ZTSS", "_ZTSM")):
                module.functionTypes[function].add(typeNodes[node][1])
    for elements, nodes in pendingVtables:
        points = [typeNodes[node] for node in nodes if node in typeNodes]
        module.vtables.append((elements, points))
    return module


class Graph:
    """The program's call graph: node keys are symbol names, an internal symbol's followed by its module."""

    def __init__(self, modules):
        self.edges = collections.defaultdict(set)
        self.unresolved = collections.defaultdict(int)
        defined = set()
        for module in modules:
            for function in module.calls:
                defined.add(self.key(module, function))
        typed = collections.defaultdict(set)  # function type id -> address-taken functions of that type
        taken = set()
        for module in modules:
            for name in module.taken:
                taken.add(self.key(module, name))
        for module in modules:
            for function, types in module.functionTypes.items():
                key = self.key(module, function)
                if key in taken:
                    for typeId in types:
                        typed[typeId].add(key)
        slots = collections.defaultdict(set)  # (class id, byte offset from the address point) -> functions
        for module in modules:
            for elements, points in module.vtables:
                for point, classId in points:
                    for index, element in enumerate(elements):
                        offset = index * 8 - point
                        if offset >= 0 and element.startswith("@"):
                            slots[(classId, offset)].add(self.key(module, unquote(element[1:])))
        for module in modules:
            for function, callees in module.calls.items():
                key = self.key(module, function)
                self.edges[key].update(self.key(module, callee) for callee in callees)
                for typeId in module.typedCalls.get(function, ()):
                    self.edges[key].update(typed.get(typeId, ()))
                for slot in module.virtualCalls.get(function, ()):
                    self.edges[key].update(slots.get(slot, ()))
                if module.unresolved.get(function):
                    self.unresolved[key] += module.unresolved[function]
        self.defined = defined
        self.resolveCoroutines()

    def resolveCoroutines(self):
        """A coroutine is split into its ramp, which runs to the first suspension, and its parts, `.resume`,
        `.destroy` and `.cleanup` (CoroSplit), which only a coroutine handle's resume() or destroy() reaches,
        through the frame: an indirect call of no type (no source-level function pointer, so no CFI type test).
        A frame exists only once its ramp ran, so a reached ramp reaches its parts, and that untyped call, in a
        coroutine handle's member or in a coroutine's own ramp or parts, reaches nothing a reached ramp did not.
        """
        parts = {}
        for key in self.defined:
            symbol, _, module = key.partition(LOCAL)
            for suffix in COROUTINE_PARTS:
                if symbol.endswith(suffix):
                    # The parts are internal; the ramp is the module's own only where it is internal too.
                    ramp = symbol[: -len(suffix)]
                    if module and ramp + LOCAL + module in self.defined:
                        ramp += LOCAL + module
                    self.edges[ramp].add(key)
                    parts[key] = ramp
        ramps = set(parts.values())
        for key in list(self.unresolved):
            if key in parts or key in ramps or COROUTINE_HANDLE.search(symbolOf(key)):
                del self.unresolved[key]

    @staticmethod
    def key(module, name):
        return f"{name}{LOCAL}{module.identity}" if name in module.local else name


def symbolOf(key):
    """The symbol a node key names, without the module an internal symbol belongs to."""
    return key.split(LOCAL, 1)[0]


def demangler(cxxfilt):
    """A function from symbols to their demangled names without parameters, through llvm-cxxfilt --no-params."""
    cache = {}

    def demangle(symbols):
        missing = sorted({symbol for symbol in symbols if symbol not in cache})
        if missing:
            result = subprocess.run([cxxfilt, "--no-params"], input="\n".join(missing) + "\n", capture_output=True,
                                    text=True, check=True)
            for symbol, name in zip(missing, result.stdout.splitlines()):
                cache[symbol] = name.strip()
        return {symbol: cache.get(symbol, symbol) for symbol in symbols}

    return demangle


# The inline namespaces the standard libraries put std:: in (libc++'s std::__1::, libstdc++'s std::__cxx11:: and
# std::__n4861::, its coroutine_handle's), which a name carries where an enclosing function takes a std type, and
# the ABI tags libstdc++ gives a function returning one of its std::__cxx11 types ([abi:cxx11]): a row names std::
# alone and no tag, so one table serves both libraries.
STD_INLINE_NAMESPACE = re.compile(r"\bstd::(?:__1|__cxx11|__n4861)::")
ABI_TAG = re.compile(r"\[abi:[\w.]+\]")


def withoutTemplateArguments(name):
    """A demangled name with every template argument list removed: a guard or site names a template once. The
    standard library's inline namespace and ABI tags are dropped too (STD_INLINE_NAMESPACE, ABI_TAG)."""
    name = ABI_TAG.sub("", STD_INLINE_NAMESPACE.sub("std::", name))
    result, depth = [], 0
    for character in name:
        if character == "<":
            depth += 1
        elif character == ">" and depth:
            depth -= 1
        elif not depth:
            result.append(character)
    return "".join(result)


def readRows(path):
    rows = [(match.group("site"), match.group("guard"), match.group("reach") or REACH_ALWAYS)
            for match in ROW.finditer(pathlib.Path(path).read_text())]
    for site, _, reach in rows:
        if reach not in (REACH_ALWAYS, REACH_SOME_LIBRARIES):
            raise SystemExit(f"{path}: row {site}: no RowReach::{reach}")
    if not rows:
        raise SystemExit(f"{path}: no PreconditionRow (`.site = \"...\", .guard = \"...\"`)")
    return rows


def readSymbols(path):
    return [line.strip() for line in pathlib.Path(path).read_text().splitlines()
            if line.strip() and not line.startswith("#")]


def pathTo(parents, node):
    path = [node]
    while parents[path[-1]] is not None:
        path.append(parents[path[-1]])
    return list(reversed(path))


def walk(graph, roots, stops, avoid=frozenset()):
    """Breadth-first from the roots: a stop is reached but not entered, an avoided node is neither. Returns
    the parents of every node reached (the roots' are None)."""
    parents = {}
    queue = collections.deque()
    for root in roots:
        if root in graph.defined and root not in avoid and root not in parents:
            parents[root] = None
            queue.append(root)
    while queue:
        node = queue.popleft()
        if node in stops:
            continue
        for callee in sorted(graph.edges.get(node, ())):
            if callee not in parents and callee not in avoid:
                parents[callee] = node
                queue.append(callee)
    return parents


def analyze(graph, roots, rows, demangle):
    """The findings, each a line: the unguarded paths to core::detail::fail, the rows whose guard does not
    dominate their site, the stale rows, and the indirect calls the scan could not follow."""
    nodes = set(graph.edges) | {callee for callees in graph.edges.values() for callee in callees}
    names = demangle([symbolOf(node) for node in nodes])
    nameOf = {node: names[symbolOf(node)] for node in nodes}
    sitesByName = collections.defaultdict(set)
    for node in nodes:
        sitesByName[withoutTemplateArguments(nameOf[node])].add(node)
    rows = [(withoutTemplateArguments(row[0]), row[1], row[2] if len(row) > 2 else REACH_ALWAYS) for row in rows]
    siteNodes = {site: sitesByName.get(site, set()) for site, _, _ in rows}
    allSites = set().union(*siteNodes.values()) if siteNodes else set()
    fails = {node for node in nodes if symbolOf(node).startswith(FAIL_PREFIX)}
    controlBlockFrees = set().union(*(sitesByName.get(name, set()) for name in CONTROL_BLOCK_FREES))

    def show(path):
        return "\n      -> ".join(nameOf.get(node, node) for node in path)

    findings = []
    missingRoots = [root for root in roots if root not in graph.defined]
    for root in missingRoots:
        findings.append(f"exported function {root} has no definition in the scanned IR")
    parents = walk(graph, roots, allSites | fails | controlBlockFrees)
    callers = collections.defaultdict(list)
    for node in parents:
        if node in fails:
            continue
        if fails & graph.edges.get(node, set()) and node not in allSites:
            callers[nameOf[node]].append(node)
    for name in sorted(callers):
        node = callers[name][0]
        findings.append(f"unguarded precondition: {name} calls core::detail::fail, reached by\n      "
                        + show(pathTo(parents, node)))
    for node in sorted(parents):
        if graph.unresolved.get(node) and node not in allSites:
            findings.append(f"indirect call of no known type in {nameOf[node]}, reached by\n      "
                            + show(pathTo(parents, node)))
    for site, guard, reach in rows:
        nodesOfSite = siteNodes[site]
        if not nodesOfSite or not any(node in parents for node in nodesOfSite):
            if reach == REACH_SOME_LIBRARIES:
                continue
            findings.append(f"stale row: site {site} is not reachable from an exported function")
            continue
        if guard == TEARDOWN:
            if "::~" not in site:
                findings.append(f"row {site}: only a destructor's row may be a teardown ({TEARDOWN})")
            continue
        guards = set()
        for name in guard.split("|"):
            if not sitesByName.get(withoutTemplateArguments(name)):
                findings.append(f"row {site}: its guard {name} is no function of the scanned IR")
            guards |= sitesByName.get(withoutTemplateArguments(name), set())
        if not guards:
            continue
        bypass = walk(graph, roots, (allSites - nodesOfSite) | fails, avoid=guards)
        for node in sorted(nodesOfSite):
            if node in bypass:
                findings.append(f"row {site}: reached without its guard {guard}, by\n      "
                                + show(pathTo(bypass, node)))
                break
    return findings


def llvmMajor(clang):
    output = subprocess.run([clang, "--version"], capture_output=True, text=True, check=True).stdout
    match = re.search(r"clang version (\d+)\.", output)
    if not match or "Apple" in output:
        raise SystemExit(f"{clang}: not an LLVM Clang ({output.splitlines()[0] if output else 'no version'})")
    return int(match.group(1))


def scanCommand(entry, clang, output, depfile):
    arguments = shlex.split(entry["command"]) if "command" in entry else list(entry["arguments"])
    source = entry["file"]
    kept = []
    skip = False
    for argument in arguments[1:]:
        if skip:
            skip = False
            continue
        if argument in DROPPED_WITH_VALUE:
            skip = True
            continue
        if argument in DROPPED_ALONE or DROPPED_FLAG.match(argument) or argument == source:
            continue
        kept.append(argument)
    return [clang, *kept, *SCAN_FLAGS, "-MD", "-MF", str(depfile), "-o", str(output), source]


def isCurrent(output, depfile, stamp, command):
    if not output.exists() or not depfile.exists() or not stamp.exists() or stamp.read_text() != command:
        return False
    built = output.stat().st_mtime
    text = depfile.read_text().replace("\\\n", " ")
    dependencies = shlex.split(text.split(":", 1)[1]) if ":" in text else []
    return all(pathlib.Path(dependency).exists() and pathlib.Path(dependency).stat().st_mtime <= built
               for dependency in dependencies)


def compileUnits(buildDir, targets, clang, work, jobs):
    database = json.loads((buildDir / "compile_commands.json").read_text())
    entries = []
    for entry in database:
        output = entry.get("output", "")
        if pathlib.Path(entry["file"]).suffix not in SOURCE_SUFFIXES:
            continue
        if any(f"CMakeFiles/{target}.dir/" in output.replace("\\", "/") for target in targets):
            entries.append(entry)
    if not entries:
        raise SystemExit(f"{buildDir}: compile_commands.json has no translation unit of {', '.join(targets)}")
    work.mkdir(parents=True, exist_ok=True)

    def build(entry):
        digest = hashlib.sha1(entry.get("output", entry["file"]).encode()).hexdigest()[:16]
        stem = pathlib.Path(entry["file"]).stem
        output = work / f"{stem}-{digest}.ll"
        depfile = work / f"{stem}-{digest}.d"
        stamp = work / f"{stem}-{digest}.cmd"
        command = scanCommand(entry, clang, output, depfile)
        joined = shlex.join(command)
        if not isCurrent(output, depfile, stamp, joined):
            result = subprocess.run(command, cwd=entry["directory"], capture_output=True, text=True)
            if result.returncode != 0:
                raise SystemExit(f"{entry['file']}: the scan's compile failed:\n{joined}\n{result.stderr}")
            stamp.write_text(joined)
        return output

    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        return list(pool.map(build, entries))


def parseFiles(paths):
    return [parseModule(pathlib.Path(path).read_text(), pathlib.Path(path).stem) for path in paths]


def report(findings):
    for finding in findings:
        print(f"c-api-require-reach: {finding}")
    if findings:
        print(f"c-api-require-reach: {len(findings)} finding(s); a reachable precondition is refused by the C layer "
              "and given a row of src/isoline/c/detail/PreconditionRows.hpp")
        return 1
    print("c-api-require-reach: every precondition reachable from the C API is guarded by a row")
    return 0


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    check = commands.add_parser("check")
    check.add_argument("--build-dir", required=True, type=pathlib.Path)
    check.add_argument("--clang", required=True)
    check.add_argument("--work", required=True, type=pathlib.Path)
    check.add_argument("--symbols", required=True)
    check.add_argument("--rows", required=True)
    check.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    check.add_argument("targets", nargs="+")
    analyzeCommand = commands.add_parser("analyze")
    analyzeCommand.add_argument("--symbols", required=True)
    analyzeCommand.add_argument("--rows", required=True)
    analyzeCommand.add_argument("--cxxfilt", required=True)
    analyzeCommand.add_argument("files", nargs="+")
    arguments = parser.parse_args(argv)
    if arguments.command == "check":
        major = llvmMajor(arguments.clang)
        if major not in SUPPORTED_LLVM_MAJORS:
            raise SystemExit(f"{arguments.clang}: LLVM {major}; the scan reads the IR of LLVM "
                             f"{', '.join(map(str, SUPPORTED_LLVM_MAJORS))}")
        cxxfilt = pathlib.Path(arguments.clang).resolve().parent / "llvm-cxxfilt"
        if not cxxfilt.exists():
            cxxfilt = pathlib.Path(arguments.clang).parent / f"llvm-cxxfilt-{major}"
        files = compileUnits(arguments.build_dir, arguments.targets, arguments.clang, arguments.work, arguments.jobs)
    else:
        cxxfilt = arguments.cxxfilt
        files = arguments.files
    graph = Graph(parseFiles(files))
    findings = analyze(graph, readSymbols(arguments.symbols), readRows(arguments.rows), demangler(str(cxxfilt)))
    return report(findings)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
