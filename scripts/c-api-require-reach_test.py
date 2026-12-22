#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The self-test of scripts/c-api-require-reach.py: fixture IR, written in the shapes Clang emits at -O0 under
-fsanitize=cfi-icall and -fwhole-program-vtables, in which each rule of the scan is broken once and kept once.

Usage: c-api-require-reach_test.py
"""

import importlib.util
import pathlib
import sys
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "c-api-require-reach.py"
spec = importlib.util.spec_from_file_location("requireReach", SCRIPT)
requireReach = importlib.util.module_from_spec(spec)
spec.loader.exec_module(requireReach)

FAIL = "_ZN4core6detail4failENSt3__117basic_string_viewIcNS1_11char_traitsIcEEEES5_S5_i"

# The names the fixtures use, demangled as llvm-cxxfilt --no-params would.
NAMES = {
    FAIL: "core::detail::fail",
    "_ZN3api5Store4callEv": "api::Store::call",
    "_ZN1c12callFunctionEv": "c::callFunction",
    "_ZN3api8Override3runEv": "api::Override::run",
    "_ZN3api6Unseen3runEv": "api::Unseen::run",
    "_ZN3api8callbackEPv": "api::callback",
    "_ZN3api9untouchedEPv": "api::untouched",
    "_ZN3api5checkEv": "api::check",
}


def demangle(symbols):
    return {symbol: NAMES.get(symbol, symbol) for symbol in symbols}


# The C layer: wasm_func_call() checks in c::callFunction(), which calls the site api::Store::call(), whose
# Require fails. wasm_store_new() reaches api::check() directly, which also calls fail. A virtual call on
# api::Base slot 0 and an indirect call of type void(void*) are made by wasm_func_new().
C_LAYER = f"""
define void @wasm_func_call() #0 {{
  call void @_ZN1c12callFunctionEv()
  ret void
}}

define internal void @_ZN1c12callFunctionEv() #0 {{
  call void @_ZN3api5Store4callEv()
  ret void
}}

define void @wasm_store_new() #0 {{
  call void @_ZN3api5checkEv()
  ret void
}}

define void @wasm_func_new(ptr %0, ptr %1) #0 !type !5 {{
  %3 = load ptr, ptr %0, align 8
  %4 = call i1 @llvm.public.type.test(ptr %3, metadata !"_ZTSN3api4BaseE")
  call void @llvm.assume(i1 %4)
  %5 = getelementptr inbounds ptr, ptr %3, i64 0
  %6 = load ptr, ptr %5, align 8
  call void %6(ptr noundef %0)
  %7 = call i1 @llvm.type.test(ptr %1, metadata !"_ZTSFvPvE"), !nosanitize !9
  br i1 %7, label %8, label %9
8:
  call void %1(ptr noundef null)
  ret void
9:
  call void @llvm.ubsantrap(i8 2)
  unreachable
}}

declare i1 @llvm.type.test(ptr, metadata)
!5 = !{{i64 0, !"_ZTSFvPvS_E"}}
"""

API = f"""
@_ZTVN3api8OverrideE = linkonce_odr unnamed_addr constant {{ [3 x ptr] }} {{ [3 x ptr] [ptr null, ptr @_ZTIN3api8OverrideE, ptr @_ZN3api8Override3runEv] }}, align 8, !type !1, !type !2
@table = internal constant [1 x ptr] [ptr @_ZN3api8callbackEPv], align 8

define void @_ZN3api5Store4callEv() #0 {{
  call void @{FAIL}(ptr null, ptr null, ptr null, i32 1)
  ret void
}}

define linkonce_odr void @_ZN3api8Override3runEv(ptr %0) #0 {{
  ret void
}}

define void @_ZN3api8callbackEPv(ptr %0) #0 !type !3 {{
  ret void
}}

define void @_ZN3api9untouchedEPv(ptr %0) #0 !type !3 {{
  call void @{FAIL}(ptr null, ptr null, ptr null, i32 2)
  ret void
}}

define void @_ZN3api5checkEv() #0 {{
  ret void
}}

define linkonce_odr void @{FAIL}(ptr %0, ptr %1, ptr %2, i32 %3) #0 {{
  call void @abort()
  unreachable
}}

!1 = !{{i64 16, !"_ZTSN3api4BaseE"}}
!2 = !{{i64 16, !"_ZTSN3api8OverrideE"}}
!3 = !{{i64 0, !"_ZTSFvPvE"}}
"""

ROOTS = ["wasm_func_call", "wasm_store_new", "wasm_func_new"]


def graphOf(*texts):
    return requireReach.Graph([requireReach.parseModule(text, f"m{index}") for index, text in enumerate(texts)])


def findings(graph, rows, roots=ROOTS):
    return requireReach.analyze(graph, roots, rows, demangle)


class RequireReachTest(unittest.TestCase):
    def test_guardedPathPasses(self):
        result = findings(graphOf(C_LAYER, API), [("api::Store::call", "c::callFunction")])
        self.assertEqual(result, [], "\n".join(result))

    def test_unguardedPathReported(self):
        # api::check() calls fail now: nothing guards it.
        broken = API.replace("define void @_ZN3api5checkEv() #0 {\n  ret void",
                             f"define void @_ZN3api5checkEv() #0 {{\n  call void @{FAIL}(ptr null, ptr null, ptr null, i32 3)\n  ret void")
        result = findings(graphOf(C_LAYER, broken), [("api::Store::call", "c::callFunction")])
        self.assertEqual(len(result), 1, result)
        self.assertIn("unguarded precondition: api::check", result[0])
        self.assertIn("wasm_store_new", result[0])

    def test_virtualCallReachingSiteWithoutGuardReported(self):
        # The override reached through api::Base's slot calls the site, bypassing the row's guard.
        broken = API.replace("define linkonce_odr void @_ZN3api8Override3runEv(ptr %0) #0 {\n  ret void",
                             "define linkonce_odr void @_ZN3api8Override3runEv(ptr %0) #0 {\n  call void @_ZN3api5Store4callEv()\n  ret void")
        result = findings(graphOf(C_LAYER, broken), [("api::Store::call", "c::callFunction")])
        self.assertEqual(len(result), 1, result)
        self.assertIn("reached without its guard c::callFunction", result[0])
        self.assertIn("api::Override::run", result[0])

    def test_virtualCallReachingUnlistedSiteReported(self):
        # The override calls fail itself: the virtual call reaches a precondition no row lists.
        broken = API.replace("define linkonce_odr void @_ZN3api8Override3runEv(ptr %0) #0 {\n  ret void",
                             f"define linkonce_odr void @_ZN3api8Override3runEv(ptr %0) #0 {{\n  call void @{FAIL}(ptr null, ptr null, ptr null, i32 4)\n  ret void")
        result = findings(graphOf(C_LAYER, broken), [("api::Store::call", "c::callFunction")])
        self.assertTrue(any("unguarded precondition: api::Override::run" in line for line in result), result)

    def test_indirectCallReachesAddressTakenFunctionsOfItsType(self):
        # api::untouched() has the type but no taken address: the call cannot reach it. Taking its address
        # makes the indirect call reach its fail.
        self.assertEqual(findings(graphOf(C_LAYER, API), [("api::Store::call", "c::callFunction")]), [])
        taken = API.replace("[ptr @_ZN3api8callbackEPv]", "[ptr @_ZN3api9untouchedEPv]")
        result = findings(graphOf(C_LAYER, taken), [("api::Store::call", "c::callFunction")])
        self.assertTrue(any("unguarded precondition: api::untouched" in line for line in result), result)

    def test_untypedIndirectCallReported(self):
        broken = C_LAYER.replace('%7 = call i1 @llvm.type.test(ptr %1, metadata !"_ZTSFvPvE"), !nosanitize !9',
                                 "%7 = icmp ne ptr %1, null")
        result = findings(graphOf(broken, API), [("api::Store::call", "c::callFunction")])
        self.assertTrue(any("indirect call of no known type in wasm_func_new" in line for line in result), result)

    def test_coroutinePartsAreReachedThroughTheirRamp(self):
        # wasm_store_new() starts the coroutine api::task; its continuation, split off as api::task.resume, calls
        # fail, and a coroutine handle's resume() (an untyped call through the frame) resumes it.
        coroutine = f"""
define void @wasm_store_new() #0 {{
  call void @_ZN3api4taskEv()
  call void @_ZNKSt3__116coroutine_handleIvE6resumeEv(ptr null)
  ret void
}}

define void @_ZN3api4taskEv() #0 {{
  ret void
}}

define internal fastcc void @"_ZN3api4taskEv.resume"(ptr %0) #0 {{
  call void @{FAIL}(ptr null, ptr null, ptr null, i32 3)
  ret void
}}

define linkonce_odr void @_ZNKSt3__116coroutine_handleIvE6resumeEv(ptr %0) #0 {{
  %2 = load ptr, ptr %0, align 8
  call void %2(ptr %0)
  ret void
}}
"""
        result = findings(graphOf(coroutine, API), [], roots=["wasm_store_new"])
        self.assertEqual(len(result), 1, result)
        self.assertIn("unguarded precondition: _ZN3api4taskEv.resume calls core::detail::fail", result[0])
        self.assertIn("-> _ZN3api4taskEv\n", result[0])
        # The ramp as a site cuts the walk before its parts, and the handle's untyped resume is no finding.
        self.assertEqual(findings(graphOf(coroutine, API), [("_ZN3api4taskEv", "wasm_store_new")],
                                  roots=["wasm_store_new"]), [])

    def test_staleRowReported(self):
        result = findings(graphOf(C_LAYER, API), [("api::Store::call", "c::callFunction"),
                                                   ("api::Unseen::run", "c::callFunction")])
        self.assertEqual(result, ["stale row: site api::Unseen::run is not reachable from an exported function"])

    def test_standardLibrarysInlineNamespaceIsNotPartOfAName(self):
        # libc++ demangles std:: as std::__1::, libstdc++ some of it as std::__cxx11::: a row names std:: alone,
        # and matches either library's spelling of a site or guard that carries a std type in an enclosing
        # function's parameters.
        names = {**NAMES,
                 "_ZN3api5Store4callEv": "api::Store::call(std::__1::span)::'lambda'()::operator()",
                 "_ZN1c12callFunctionEv": "c::callFunction(std::__cxx11::basic_string const&)::$_0::operator()"}
        rows = [("api::Store::call(std::span)::'lambda'()::operator()",
                 "c::callFunction(std::basic_string const&)::$_0::operator()")]
        result = requireReach.analyze(graphOf(C_LAYER, API), ["wasm_func_call"], rows,
                                      lambda symbols: {symbol: names.get(symbol, symbol) for symbol in symbols})
        self.assertEqual(result, [], "\n".join(result))

    def test_abiTagsAndCoroutineNamespaceAreNotPartOfAName(self):
        # libstdc++ tags a function returning std::string [abi:cxx11] and puts coroutine_handle in std::__n4861::;
        # libc++ does neither. A row spelled as libc++ demangles it matches libstdc++'s spelling too.
        names = {**NAMES,
                 "_ZN3api5Store4callEv": "api::Store::call[abi:cxx11](std::__n4861::coroutine_handle)::'lambda'()"
                                         "::operator()[abi:cxx11]",
                 "_ZN1c12callFunctionEv": "c::callFunction[abi:cxx11]"}
        rows = [("api::Store::call(std::coroutine_handle)::'lambda'()::operator()", "c::callFunction")]
        result = requireReach.analyze(graphOf(C_LAYER, API), ["wasm_func_call"], rows,
                                      lambda symbols: {symbol: names.get(symbol, symbol) for symbol in symbols})
        self.assertEqual(result, [], "\n".join(result))

    def test_controlBlockFreesStopTheWalk(self):
        # A control block frees itself through the allocator it holds: neither library's spelling of that is a
        # path to the preconditions of every allocator a virtual call could reach.
        for spelling in ("std::_Sp_counted_ptr_inplace<api::Module, std::pmr::polymorphic_allocator<std::byte>, "
                         "(__gnu_cxx::_Lock_policy)2>::_M_destroy",
                         "std::__1::__shared_ptr_emplace<api::Module, std::__1::pmr::polymorphic_allocator<std::byte>>"
                         "::__on_zero_shared_weak"):
            names = {**NAMES, "_ZN1c12callFunctionEv": spelling}
            result = requireReach.analyze(graphOf(C_LAYER, API), ["wasm_func_call"], [],
                                          lambda symbols: {symbol: names.get(symbol, symbol) for symbol in symbols})
            self.assertEqual(result, [], "\n".join(result))

    def test_rowReachedThroughOneLibraryOnlyMayBeUnreached(self):
        # libstdc++'s std::call_once runs its callable from inside the shared library, where the scan cannot follow
        # it; libc++'s inline call_once is followed. A row marked SomeLibraries is no stale row where unreached,
        # and is checked like any other where reached.
        rows = [("api::Store::call", "c::callFunction"), ("api::Unseen::run", "c::callFunction", "SomeLibraries")]
        self.assertEqual(findings(graphOf(C_LAYER, API), rows), [])
        result = findings(graphOf(C_LAYER, API), [("api::Store::call", "api::check", "SomeLibraries")])
        self.assertEqual(len(result), 1, result)
        self.assertIn("row api::Store::call: reached without its guard api::check", result[0])

    def test_rowsReadWithTheirReach(self):
        text = ('{ .site = "a::b", .guard = "c::d", .code = X },\n'
                '{ .site = "e::f", .guard = "g::h", .code = 0, .reach = RowReach::SomeLibraries },')
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "PreconditionRows.hpp"
            path.write_text(text)
            self.assertEqual(requireReach.readRows(path),
                             [("a::b", "c::d", "Always"), ("e::f", "g::h", "SomeLibraries")])

    def test_internalSymbolsAreTheirModulesOwn(self):
        # Another module's internal c::callFunction calls fail; it is not the C layer's guard.
        other = f"""
define internal void @_ZN1c12callFunctionEv() #0 {{
  call void @{FAIL}(ptr null, ptr null, ptr null, i32 5)
  ret void
}}
"""
        result = findings(graphOf(C_LAYER, API, other), [("api::Store::call", "c::callFunction")])
        self.assertEqual(result, [])

    def test_rowsReadFromTheTable(self):
        text = '{ .site = "isoline::api::Store::call", .guard = "isoline::c::detail::callFunction", .code = X },'
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "PreconditionRows.hpp"
            path.write_text(text)
            self.assertEqual(requireReach.readRows(path),
                             [("isoline::api::Store::call", "isoline::c::detail::callFunction", "Always")])


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=1)
