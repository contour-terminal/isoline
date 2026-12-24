#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Builds the debug components (tests/debug-components/components.txt), which the tests of a debugger on a component
store run.

A debug component is a small C program for wasm32-wasip3, committed as <name>.wasm. Neither a build nor a test runs
this to write them. The compiler and the linker are those of the wasi-sdk scripts/tools.lock pins, so the same sources
give the same bytes on every machine. As with the debug guests (build-debug-guests.py, whose tools this uses), a
component is linked against copies of the SDK's libraries without their debug information, holds no path of the machine
it was built on, and is not run through wasm-opt.

Usage: python3 -I scripts/build-debug-components.py [--check [--if-cached]] [--cache DIRECTORY]
The committed bytes are those of the SDK for x86-64 Linux; on another host the script refuses to run.
  --check      builds every component and compares the bytes with the committed ones, writing nothing
  --if-cached  exits with status 77 instead of downloading the SDK, or on another host
"""

import argparse
import importlib.util
import pathlib
import sys
import tempfile

SCRIPTS = pathlib.Path(__file__).resolve().parent
COMPONENTS = SCRIPTS.parent / "tests" / "debug-components"

TARGET = "wasm32-wasip3"
# What the driver links a command with, in its order, from the sysroot; the compiler's builtins come last.
SYSROOT_LIBRARIES = ("crt1-command.o", "libpthread.a", "libc.a")
# What the driver tells the linker for this target besides.
LINKER_FLAGS = ("-Wl,--cooperative-threading",)

# The committed components together stay below this many bytes.
MAX_TOTAL_BYTES = 500_000


def loadGuests():
    """Loads build-debug-guests.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("build_debug_guests", SCRIPTS / "build-debug-guests.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def parseComponents(text, error):
    """The rows of components.txt, (name, source, flags) each; raises @p error for a malformed one."""
    rows = []
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split("|")]
        if len(fields) != 3 or not all(fields):
            raise error(f"components.txt:{number}: expected '<name> | <source> | <flags>'")
        if any(row[0] == fields[0] for row in rows):
            raise error(f"components.txt:{number}: '{fields[0]}' is there already")
        rows.append((fields[0], fields[1], fields[2].split()))
    return rows


def buildAll(guests, clang, scratch):
    """The components, their bytes by file name."""
    tools = clang.parent
    sdk = tools.parent
    sysroot = sdk / "share" / "wasi-sysroot" / "lib" / TARGET
    builtins = pathlib.Path(guests.run([clang, f"--target={TARGET}", "--print-libgcc-file-name"]).strip())
    libraries = []
    for library in [sysroot / name for name in SYSROOT_LIBRARIES] + [builtins]:
        libraries.append(scratch / library.name)
        guests.run([tools / "llvm-objcopy", "--strip-debug", library, libraries[-1]])
    crt, *archives = libraries
    files = {}
    for name, source, flags in parseComponents((COMPONENTS / "components.txt").read_text(encoding="utf-8"),
                                               guests.GuestError):
        compiled = scratch / f"{name}.o"
        module = scratch / f"{name}.wasm"
        # In the source's directory and by its bare name, so that no path depends on where the tree lies.
        guests.run([clang, f"--target={TARGET}", *flags, "-std=gnu17", *guests.WARNINGS,
                    f"-ffile-prefix-map={sdk}=/wasi-sdk", f"-ffile-prefix-map={COMPONENTS}=/guest",
                    "-c", source, "-o", compiled], cwd=COMPONENTS)
        guests.run([clang, f"--target={TARGET}", "--no-wasm-opt", "-nostdlib", *LINKER_FLAGS, crt, compiled, *archives,
                    "-o", module])
        files[module.name] = module.read_bytes()
        if found := guests.foreignPath(files[module.name], [str(sdk), str(COMPONENTS)]):
            raise guests.GuestError(f"{module.name} holds the path {found}")
    if (total := sum(map(len, files.values()))) >= MAX_TOTAL_BYTES:
        raise guests.GuestError(f"the components are {total} bytes, and must stay below {MAX_TOTAL_BYTES}")
    return files


def differences(files, directory=COMPONENTS):
    """What differs between @p files and what @p directory has, a line each."""
    committed = {path.name for path in directory.glob("*.wasm")}
    lines = [f"{name}: no row of components.txt builds it" for name in sorted(committed - files.keys())]
    lines += [f"{name}: not committed" for name in files if name not in committed]
    lines += [f"{name}: not what its source builds" for name, data in files.items()
              if name in committed and (directory / name).read_bytes() != data]
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="compare with the committed files, writing nothing")
    parser.add_argument("--if-cached", action="store_true",
                        help="exit with status 77 where the SDK is not fetched yet")
    parser.add_argument("--cache", type=pathlib.Path, help="fetch-tools.py's cache directory")
    arguments = parser.parse_args()

    guests = loadGuests()
    fetchTools = guests.loadFetchTools()
    if not guests.isBuildPlatform(fetchTools):
        print(f"the debug components are built with the wasi-sdk for {guests.BUILD_PLATFORM} only", file=sys.stderr)
        return guests.SKIP_STATUS if arguments.if_cached else 1
    cache = arguments.cache or fetchTools.DEFAULT_CACHE
    if arguments.if_cached and fetchTools.cachedTool("wasi-sdk", cache=cache) is None:
        print("skipped: the pinned wasi-sdk is not fetched (python3 -I scripts/fetch-tools.py --tool wasi-sdk)")
        return guests.SKIP_STATUS
    try:
        with tempfile.TemporaryDirectory(prefix="isoline-debug-components-") as scratch:
            files = buildAll(guests, pathlib.Path(fetchTools.ensureTool("wasi-sdk", cache=cache)),
                             pathlib.Path(scratch))
    except guests.GuestError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    if arguments.check:
        found = differences(files)
        for line in found:
            print(f"error: {line}", file=sys.stderr)
        if found:
            print("run python3 -I scripts/build-debug-components.py and commit what it writes", file=sys.stderr)
            return 1
    else:
        for path in COMPONENTS.glob("*.wasm"):
            if path.name not in files:
                path.unlink()
        for name, data in files.items():
            (COMPONENTS / name).write_bytes(data)
    print(f"{len(files)} components, {sum(map(len, files.values()))} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
