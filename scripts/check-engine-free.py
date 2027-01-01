#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Checks that a linked program holds nothing of the engine (P8, spec §14 rule 0): the cache's link probe
(src/isoline/cache/testing/LinkProbe.cpp), linked against isoline_cache alone and statically against
core-cpp, so that every symbol the engine-free half can pull in is in it.

The symbols are read with nm (-C, demangled) or dumpbin (/symbols, whose lines carry the demangled name).
A finding is
  - a function that maps executable memory or installs a fault handler (ForbiddenFunctions), defined or
    referenced, by its C name (a leading underscore, an __imp_ prefix and an @version suffix ignored);
    unless a sanitizer's runtime defines it beside its __interceptor_ twin, where the program's calls of it
    leave no reference to see: that half of the check is blind under a sanitizer, and says so;
  - a symbol whose own name lies in one of the engine's namespaces (ForbiddenNamespaces), unless an
    AllowedOwners row names it: isoline_identity's probes and published layouts, and the vocabulary its
    header set defines.
A symbol's own name is the qualified name a function or variable is declared with, return type and
parameters aside, so that an engine type named in a cache template's arguments is no finding.

The check refuses to run (exit 2) on a build where a library the probe links is shared: nm would read the
probe alone and miss the symbols inside the library.

Usage:
  check-engine-free.py --tool <nm or dumpbin> [--format nm|dumpbin] [--library <name>=<TYPE>]... <program>
  check-engine-free.py --symbols <file> [--format nm|dumpbin] [--library <name>=<TYPE>]...
"""

import argparse
import re
import subprocess
import sys

# The functions that make memory executable or install a handler for faults: what only the engine does.
ForbiddenFunctions = (
    "mprotect",
    "pthread_jit_write_protect_np",
    "VirtualProtect",
    "sigaction",
    "signal",
    "AddVectoredExceptionHandler",
    "RtlAddFunctionTable",
)

# The engine's namespaces, below isoline::.
ForbiddenNamespaces = ("compiler", "execution", "platform", "interpreter", "runtime")

# The names in those namespaces that isoline_identity holds: each row a qualified name, whose own symbols
# and members are allowed, and why.
AllowedOwners = (
    ("isoline::execution::ICpuFeatureProbe", "isoline_identity's CPU feature probe (P8 D1)"),
    ("isoline::execution::HostCpuFeatureProbe", "isoline_identity's CPU feature probe (P8 D1)"),
    ("isoline::execution::UncappedHostCpuFeatureProbe", "the CPU feature probe, as the CPU reports itself"),
    ("isoline::execution::CappedCpuFeatureProbe", "the CPU feature probe within a test build's cap (#178)"),
    ("isoline::execution::cpuFeatureCapInForce", "the CPU feature probe's test-build cap (#178)"),
    ("isoline::execution::cpuFeatureCapOrAbort", "the CPU feature probe's test-build cap (#178)"),
    ("isoline::execution::cpuFeatureCapRefusal", "the CPU feature probe's test-build cap (#178)"),
    ("isoline::execution::CpuFeatureCapTable", "the CPU feature probe's test-build caps (#178)"),
    ("isoline::execution::CpuFeatureCapVariable", "the CPU feature probe's test-build cap's variable (#178)"),
    ("isoline::execution::cappedFeaturesOf", "the CPU feature probe's test-build cap, a constexpr mask"),
    ("isoline::execution::cpuFeatureCapNamed", "the CPU feature probe's test-build cap, a constexpr lookup"),
    ("isoline::execution::environmentValueOf", "the CPU feature probe's test-build cap: its environment reader"),
    ("isoline::execution::CpuidRegisters", "the CPU feature probe's x86-64 seam (execution/CpuFeatureProbe.hpp)"),
    ("isoline::execution::cpuid", "the CPU feature probe's x86-64 seam (execution/CpuFeatureProbe.hpp)"),
    ("isoline::execution::readXcr0", "the CPU feature probe's x86-64 seam (XGETBV: the OS's saved state)"),
    ("isoline::execution::cpuidFeaturesOf", "the CPU feature probe's x86-64 table reader"),
    ("isoline::execution::cpuidVendorOf", "the CPU feature probe's x86-64 vendor reader"),
    ("isoline::execution::hostCpuVendor", "the CPU feature probe's x86-64 vendor reader"),
    ("isoline::execution::zmmFrequencyOf", "the CPU feature probe's zmm rule, a constexpr reader"),
    ("isoline::execution::CpuidFeatureTable", "the CPU feature probe's x86-64 table"),
    ("isoline::execution::OsStateTable", "the CPU feature probe's x86-64 table of the state the OS saves"),
    ("isoline::execution::arm64FeaturesOf", "the CPU feature probe's arm64 table reader"),
    ("isoline::execution::Arm64FeatureTable", "the CPU feature probe's arm64 table"),
    ("isoline::execution::operatingSystemFeaturesOf", "the CPU feature probe's arm64 reader"),
    ("isoline::execution::readHardwareCapabilityWord", "the CPU feature probe's arm64 seam (auxiliary vector)"),
    ("isoline::execution::readSysctlFlag", "the CPU feature probe's arm64 seam (sysctl)"),
    ("isoline::execution::readProcessorFeature",
     "the CPU feature probe's arm64 seam (Windows IsProcessorFeaturePresent)"),
    ("isoline::execution::@anonymous::auxiliaryVectorTypeOf",
     "the CPU feature probe's arm64 seam (auxiliary vector), a constexpr helper a debug build emits"),
    ("isoline::execution::IPageSizeProbe", "isoline_identity's page-size probe (P8 D1)"),
    ("isoline::execution::HostPageSizeProbe", "isoline_identity's page-size probe (P8 D1)"),
    ("isoline::runtime::layoutOf", "isoline_identity's published layouts (P8 D1)"),
    ("isoline::runtime::MemoryLayoutTable", "isoline_identity's published layouts (P8 D1)"),
    ("isoline::runtime::MemoryLayout", "isoline_identity's layout vocabulary, data only"),
    ("isoline::runtime::isWellFormed", "isoline_identity's layout vocabulary, a constexpr check"),
    ("isoline::runtime::ContextSlotAccess", "isoline_identity's context slot vocabulary, data only"),
    ("isoline::runtime::ContextSlotImport", "isoline_identity's context slot vocabulary, data only"),
    ("isoline::compiler::CompileLimits", "isoline_identity's compile-limits vocabulary, data only"),
    ("isoline::compiler::machine::TargetDescription", "isoline_identity's target vocabulary, data only"),
    ("isoline::compiler::machine::CpuFeatures", "isoline_identity's CPU feature set, data only"),
    ("isoline::compiler::machine::featuresOf", "isoline_identity's CPU feature table, a constexpr lookup"),
    ("isoline::compiler::machine::CpuFeatureTable", "isoline_identity's CPU feature table, which extendsOnly reads"),
    ("isoline::compiler::machine::extendsOnly", "isoline_identity's CPU feature table, a constexpr lookup"),
    ("isoline::compiler::machine::readByLowering", "isoline_identity's CPU feature table, a constexpr lookup"),
    ("isoline::compiler::CompilerFeatureTable", "isoline_identity's compiler feature table, which compiledPart reads"),
    ("isoline::compiler::compiledFeatures", "isoline_identity's compiler feature table, a constexpr lookup"),
    ("isoline::compiler::compiledPartOf", "isoline_identity's compiler feature table, a constexpr narrowing"),
    ("isoline::compiler::ModeRootPolicyTable", "isoline_identity's root policy per execution mode (P20b Task 25)"),
    ("isoline::compiler::rootPolicyOf", "isoline_identity's root policy per execution mode, a constexpr lookup"),
)

# What a symbol's line may say before its name: the kinds of symbol a compiler emits for a name.
SymbolPrefixes = (
    "vtable for ",
    "VTT for ",
    "construction vtable for ",
    "typeinfo for ",
    "typeinfo name for ",
    "guard variable for ",
    "non-virtual thunk to ",
    "virtual thunk to ",
    "covariant return thunk to ",
    "TLS init function for ",
    "TLS wrapper function for ",
    "reference temporary #0 for ",
)

# The exit code the ctest registers as its SKIP_RETURN_CODE (tests/CMakeLists.txt): the run could not look at
# everything, so it shows as skipped, never as passed.
SkipExitCode = 77

# A run that found nothing but could not look at the C functions (a sanitizer's interceptors hide their
# calls) is skipped alike.
BlindExitCode = SkipExitCode

# The library types the check runs over; a shared one is refused.
SharedLibraryTypes = ("SHARED_LIBRARY", "MODULE_LIBRARY")


def isLinkedPortableExecutable(path):
    """Whether the file at path is a PE image (starts with the DOS header's MZ)."""
    try:
        with open(path, "rb") as file:
            return file.read(2) == b"MZ"
    except OSError:
        return False


def namesOfNm(text):
    """The symbol names of nm's output: the text after the address and the type letter."""
    names = []
    for line in text.splitlines():
        match = re.match(r"^\s*(?:[0-9a-fA-F]+\s+)?[A-Za-z?-]\s+(.+)$", line)
        if match:
            names.append(match.group(1).strip())
    return names


def namesOfDumpbin(text):
    """The symbol names of dumpbin /symbols' output: the demangled name in parentheses where there is
    one, else the name after the bar."""
    names = []
    for line in text.splitlines():
        if "|" not in line:
            continue
        name = line.split("|", 1)[1].strip()
        demangled = re.match(r"^\S+\s+\((.*)\)\s*$", name)
        names.append(demangled.group(1).strip() if demangled else name)
    return names


def cName(name):
    """@return @p name as a C function's name: without an __imp_ prefix, a leading underscore or an
    @version suffix."""
    name = name.split("@", 1)[0] if not name.startswith("?") else name
    if name.startswith("__imp_"):
        name = name[len("__imp_"):]
    if name.startswith("_") and name[1:] in ForbiddenFunctions:
        name = name[1:]
    return name


def ownName(symbol):
    """@return The qualified name @p symbol is declared with: its kind's prefix, its return type, its
    parameters and every template argument list aside."""
    for prefix in SymbolPrefixes:
        if symbol.startswith(prefix):
            symbol = symbol[len(prefix):]
            break
    symbol = symbol.replace("(anonymous namespace)", "@anonymous").replace("`anonymous namespace'", "@anonymous")
    # Template arguments and lambdas' bodies hold anything, engine names among them: drop them.
    flattened = []
    depth = 0
    for character in symbol:
        if character in "<{[":
            depth += 1
        elif character in ">}]" and depth > 0:
            depth -= 1
        elif depth == 0:
            flattened.append(character)
    flattened = "".join(flattened)
    # The parameters start at the first parenthesis; the name is the last word before them. An operator's
    # own name may hold spaces (`operator new`, `operator bool`, `operator"" _x`): the name ends at it.
    head = flattened.split("(", 1)[0]
    head = head.split("::operator", 1)[0].strip()
    return head.split()[-1] if head else ""


def interceptedFunctions(names):
    """@return The forbidden functions a sanitizer's runtime defines in @p names: each beside its
    __interceptor_ twin, which the sanitizer links into every program it instruments."""
    present = {cName(name) for name in names}
    return {function for function in ForbiddenFunctions
            if "__interceptor_" + function in present or "___interceptor_" + function in present}


def findingsOf(names):
    """@return One line per symbol of @p names that is the engine's."""
    findings = []
    engineName = re.compile(r"^isoline::(" + "|".join(ForbiddenNamespaces) + r")::")
    intercepted = interceptedFunctions(names)
    for name in names:
        function = cName(name)
        if function in ForbiddenFunctions and function not in intercepted:
            findings.append(f"{name}: maps executable memory or installs a fault handler")
            continue
        own = ownName(name)
        if not engineName.match(own):
            continue
        if any(own == allowed or own.startswith(allowed + "::") for allowed, _ in AllowedOwners):
            continue
        findings.append(f"{name}: in the engine's namespace ({own})")
    return sorted(set(findings))


def sharedLibraries(libraries):
    """@return The names of @p libraries, `name=TYPE` each, whose type is shared."""
    shared = []
    for library in libraries:
        name, _, kind = library.partition("=")
        if kind in SharedLibraryTypes:
            shared.append(name)
    return shared


def main(arguments):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    parser.add_argument("--tool", help="nm or dumpbin")
    parser.add_argument("--format", choices=("nm", "dumpbin"), default="nm")
    parser.add_argument("--library", action="append", default=[], help="a linked library, name=TYPE")
    parser.add_argument("--symbols", help="a file holding the tool's output, read instead of running it")
    parser.add_argument("program", nargs="?")
    options = parser.parse_args(arguments)

    shared = sharedLibraries(options.library)
    if shared:
        print("check-engine-free: refuses to run on a shared build: " + ", ".join(shared)
              + " would keep its symbols from the probe", file=sys.stderr)
        return 2

    if options.program and isLinkedPortableExecutable(options.program):
        # A linked PE image carries no COFF symbol table (its symbols live in the PDB), so neither nm nor
        # dumpbin /symbols reads anything from it, on any host. The property checked is source-level (the link
        # closure of the cache holds no engine code) and is proven on the ELF and Mach-O hosts; here the run is
        # skipped, never passed (CTest's SKIP_RETURN_CODE).
        print("check-engine-free: skipped: a linked PE image carries no symbol table; the link-closure property is "
              "proven on the ELF and Mach-O hosts", file=sys.stderr)
        return SkipExitCode

    if options.symbols:
        with open(options.symbols, encoding="utf-8") as file:
            text = file.read()
    else:
        if not options.tool or not options.program:
            parser.error("--tool and a program, or --symbols")
        command = [options.tool, "/symbols", options.program] if options.format == "dumpbin" \
            else [options.tool, "-C", options.program]
        result = subprocess.run(command, capture_output=True, text=True, check=False)
        if result.returncode != 0:
            print(f"check-engine-free: {' '.join(command)} failed:\n{result.stderr}", file=sys.stderr)
            return 2
        text = result.stdout

    names = namesOfDumpbin(text) if options.format == "dumpbin" else namesOfNm(text)
    if not names:
        print("check-engine-free: no symbols read", file=sys.stderr)
        return 2
    findings = findingsOf(names)
    intercepted = interceptedFunctions(names)
    if intercepted:
        # The program's calls of them resolve to the interceptors, so no reference shows: the half of the
        # check that reads the C functions is blind here, and runs on the unsanitized builds.
        print("check-engine-free: note: " + ", ".join(sorted(intercepted)) + " are a sanitizer's interceptors"
              " here; the C functions are checked on unsanitized builds (exit code "
              + str(BlindExitCode) + " when nothing else is found)")
    if findings:
        print(f"check-engine-free: {len(findings)} engine symbol(s):", file=sys.stderr)
        for finding in findings:
            print("  " + finding, file=sys.stderr)
        return 1
    if intercepted:
        print(f"check-engine-free: {len(names)} symbols, none of the engine's; the C functions went unchecked")
        return BlindExitCode
    print(f"check-engine-free: {len(names)} symbols, none of the engine's")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
