#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""A Python ctypes binding of the C API, as a binding author would write one (plan P17a, D11, Task 22): the
structs declared by hand and their sizes held to the headers', the library's ABI held to the header's, and
the calls a binding makes first: a module run, a trap's message, an error's code and message, an engine of
keyed options, an interrupt from another thread, a finalizer, and a Python exception in a callback, which a
binding must turn into a trap (D4, M8): ctypes would otherwise return NULL from the callback, which reads as
success.

Usage: python3 -I smoke.py --library <isoline_c shared library> --header-dir <the C API's include directory>
"""

import argparse
import ctypes
import os
import pathlib
import re
import sys
import threading
import time

# --- what the headers say ------------------------------------------------------

ENUM_BLOCK = re.compile(r"enum\s+(\w+)\s*\{(.*?)\};", re.S)
ENUMERATOR = re.compile(r"^\s*(ISOLINE_[A-Z0-9_]+|WASM_[A-Z0-9_]+)\s*(?:=\s*([^,/]+))?\s*,?", re.M)


def constants(headerDir):
    """Every enumerator of the C API's headers, by name: its explicit value or the one after the last."""
    values = {}
    for header in sorted((headerDir / "isoline" / "c").glob("*.h")):
        text = re.sub(r"/\*.*?\*/", "", header.read_text(encoding="utf-8"), flags=re.S)
        for _, body in ENUM_BLOCK.findall(text):
            following = 0
            for name, value in ENUMERATOR.findall(body):
                if value.strip():
                    expression = value.strip()
                    for known, number in values.items():
                        expression = re.sub(rf"\b{known}\b", str(number), expression)
                    following = int(eval(expression, {"__builtins__": {}}))  # numbers and operators only
                values[name] = following
                following += 1
    return values


def headerAbiVersion(headerDir):
    text = (headerDir / "isoline" / "c" / "abi.h").read_text(encoding="utf-8")
    major = int(re.search(r"#define ISOLINE_ABI_VERSION_MAJOR (\d+)", text).group(1))
    minor = int(re.search(r"#define ISOLINE_ABI_VERSION_MINOR (\d+)", text).group(1))
    return (major << 16) | minor


# --- the binding -----------------------------------------------------------------

class ByteVec(ctypes.Structure):
    _fields_ = [("size", ctypes.c_size_t), ("data", ctypes.POINTER(ctypes.c_char))]


class ValUnion(ctypes.Union):
    _fields_ = [("i32", ctypes.c_int32), ("i64", ctypes.c_int64), ("f32", ctypes.c_float),
                ("f64", ctypes.c_double), ("ref", ctypes.c_void_p)]


class Val(ctypes.Structure):
    """wasm_val_t: 16 bytes."""
    _fields_ = [("kind", ctypes.c_uint8), ("of", ValUnion)]


class IsolineValUnion(ctypes.Union):
    _fields_ = [("i32", ctypes.c_int32), ("i64", ctypes.c_int64), ("f32", ctypes.c_float),
                ("f64", ctypes.c_double), ("ref", ctypes.c_void_p), ("v128", ctypes.c_uint8 * 16)]


class IsolineVal(ctypes.Structure):
    """isoline_val_t: 24 bytes."""
    _fields_ = [("kind", ctypes.c_uint8), ("reserved", ctypes.c_uint8 * 7), ("of", IsolineValUnion)]


class ValVec(ctypes.Structure):
    _fields_ = [("size", ctypes.c_size_t), ("data", ctypes.POINTER(Val))]


class ExternVec(ctypes.Structure):
    _fields_ = [("size", ctypes.c_size_t), ("data", ctypes.POINTER(ctypes.c_void_p))]


# wasm_func_callback_t and wasm_func_callback_with_env_t, and a finalizer.
Callback = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.POINTER(ValVec), ctypes.POINTER(ValVec))
CallbackWithEnv = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(ValVec), ctypes.POINTER(ValVec))
Finalizer = ctypes.CFUNCTYPE(None, ctypes.c_void_p)

P = ctypes.c_void_p
SIGNATURES = {
    "isoline_abi_version": (ctypes.c_uint32, []),
    "isoline_abi_compatible": (ctypes.c_bool, [ctypes.c_uint32]),
    "isoline_error_code": (ctypes.c_uint32, [P]),
    "isoline_error_message": (ctypes.c_char_p, [P]),
    "isoline_error_delete": (None, [P]),
    "isoline_engine_options_new": (P, [ctypes.POINTER(P)]),
    "isoline_engine_options_set_engine": (P, [P, ctypes.c_uint8]),
    "isoline_engine_options_set_limit": (P, [P, ctypes.c_uint32, ctypes.c_uint64]),
    "isoline_engine_options_delete": (None, [P]),
    "isoline_engine_new": (P, [P, ctypes.POINTER(P)]),
    "isoline_engine_execution_engine": (ctypes.c_uint8, [P]),
    "isoline_engine_limit": (P, [P, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint64)]),
    "isoline_module_new": (P, [P, ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(P)]),
    "isoline_store_interrupt_handle": (P, [P]),
    "isoline_interrupt_handle_interrupt": (None, [P]),
    "isoline_interrupt_handle_delete": (None, [P]),
    "isoline_trap_failure": (ctypes.c_uint8, [P]),
    "wasm_engine_new": (P, []),
    "wasm_engine_delete": (None, [P]),
    "wasm_store_new": (P, [P]),
    "wasm_store_delete": (None, [P]),
    "wasm_module_new": (P, [P, ctypes.POINTER(ByteVec)]),
    "wasm_module_delete": (None, [P]),
    "wasm_byte_vec_new": (None, [ctypes.POINTER(ByteVec), ctypes.c_size_t, ctypes.c_char_p]),
    "wasm_byte_vec_delete": (None, [ctypes.POINTER(ByteVec)]),
    "wasm_functype_new": (P, [ctypes.POINTER(ExternVec), ctypes.POINTER(ExternVec)]),
    "wasm_functype_delete": (None, [P]),
    "wasm_func_new": (P, [P, P, Callback]),
    "wasm_func_new_with_env": (P, [P, P, CallbackWithEnv, P, Finalizer]),
    "wasm_func_delete": (None, [P]),
    "wasm_func_as_extern": (P, [P]),
    "wasm_func_call": (P, [P, ctypes.POINTER(ValVec), ctypes.POINTER(ValVec)]),
    "wasm_instance_new": (P, [P, P, ctypes.POINTER(ExternVec), ctypes.POINTER(P)]),
    "wasm_instance_delete": (None, [P]),
    "wasm_instance_exports": (None, [P, ctypes.POINTER(ExternVec)]),
    "wasm_extern_vec_delete": (None, [ctypes.POINTER(ExternVec)]),
    "wasm_extern_as_func": (P, [P]),
    "wasm_trap_new": (P, [P, ctypes.POINTER(ByteVec)]),
    "wasm_trap_message": (None, [P, ctypes.POINTER(ByteVec)]),
    "wasm_trap_delete": (None, [P]),
}


def bind(path):
    library = ctypes.CDLL(str(path))
    for name, (result, parameters) in SIGNATURES.items():
        function = getattr(library, name)
        function.restype = result
        function.argtypes = parameters
    return library


# --- the modules ------------------------------------------------------------------

HEADER = b"\x00asm\x01\x00\x00\x00"
# (module (import "" "h" (func)) (func (export "run") call 0))
CALLING = HEADER + bytes.fromhex("0104016000000206010001680000030201000707010372756e00010a0601040010000b")
# (module (func (export "run") unreachable))
UNREACHABLE = HEADER + bytes.fromhex("010401600000030201000707010372756e00000a05010300000b")
# (module (func (export "run") (loop (br 0))))
LOOPING = HEADER + bytes.fromhex("010401600000030201000707010372756e00000a090107000340" "0c000b0b")


class Binding:
    def __init__(self, library, values):
        self.c = library
        self.values = values

    def checked(self, error):
        if error:
            message = self.c.isoline_error_message(error).decode()
            self.c.isoline_error_delete(error)
            raise RuntimeError(message)

    def nullaryType(self):
        empty = ExternVec(0, None)
        return self.c.wasm_functype_new(ctypes.byref(empty), ctypes.byref(ExternVec(0, None)))

    def module(self, store, binary):
        vector = ByteVec()
        self.c.wasm_byte_vec_new(ctypes.byref(vector), len(binary), binary)
        module = self.c.wasm_module_new(store, ctypes.byref(vector))
        self.c.wasm_byte_vec_delete(ctypes.byref(vector))
        if not module:
            raise RuntimeError("the module did not load")
        return module

    def run(self, store, binary, imports=()):
        """Instantiates @p binary with @p imports and calls its one export; the trap, or None."""
        module = self.module(store, binary)
        array = (ctypes.c_void_p * max(len(imports), 1))(*imports)
        vector = ExternVec(len(imports), ctypes.cast(array, ctypes.POINTER(ctypes.c_void_p)))
        instance = self.c.wasm_instance_new(store, module, ctypes.byref(vector), None)
        self.c.wasm_module_delete(module)
        if not instance:
            raise RuntimeError("the module did not instantiate")
        exports = ExternVec()
        self.c.wasm_instance_exports(instance, ctypes.byref(exports))
        function = self.c.wasm_extern_as_func(exports.data[0])
        none = ValVec(0, None)
        trap = self.c.wasm_func_call(function, ctypes.byref(none), ctypes.byref(ValVec(0, None)))
        self.c.wasm_extern_vec_delete(ctypes.byref(exports))
        self.c.wasm_instance_delete(instance)
        return trap

    def trapMessage(self, trap):
        message = ByteVec()
        self.c.wasm_trap_message(trap, ctypes.byref(message))
        text = ctypes.string_at(message.data, message.size).rstrip(b"\0").decode()
        self.c.wasm_byte_vec_delete(ctypes.byref(message))
        return text

    def guarded(self, store, function):
        """@p function as a callback that turns a Python exception into a trap (D4, M8)."""
        def callback(arguments, results):
            try:
                function(arguments, results)
                return None
            except Exception as exception:  # noqa: BLE001 -- every exception becomes the guest's trap
                text = f"python: {exception}".encode()
                vector = ByteVec()
                self.c.wasm_byte_vec_new(ctypes.byref(vector), len(text) + 1, text + b"\0")
                trap = self.c.wasm_trap_new(store, ctypes.byref(vector))
                self.c.wasm_byte_vec_delete(ctypes.byref(vector))
                return trap
        return Callback(callback)


# --- the cases --------------------------------------------------------------------

def abi(b, headerDir):
    assert b.c.isoline_abi_version() == headerAbiVersion(headerDir)
    assert b.c.isoline_abi_compatible(headerAbiVersion(headerDir))
    assert ctypes.sizeof(Val) == 16 and ctypes.sizeof(IsolineVal) == 24 and ctypes.sizeof(ByteVec) == 16


def hello(b, _):
    engine = b.c.wasm_engine_new()
    store = b.c.wasm_store_new(engine)
    called = []
    callback = b.guarded(store, lambda arguments, results: called.append(True))
    functype = b.nullaryType()
    function = b.c.wasm_func_new(store, functype, callback)
    b.c.wasm_functype_delete(functype)
    assert b.run(store, CALLING, [b.c.wasm_func_as_extern(function)]) is None
    assert called == [True]
    b.c.wasm_func_delete(function)
    b.c.wasm_store_delete(store)
    b.c.wasm_engine_delete(engine)


def trap(b, _):
    engine = b.c.wasm_engine_new()
    store = b.c.wasm_store_new(engine)
    caught = b.run(store, UNREACHABLE)
    assert caught, "unreachable gave no trap"
    assert "unreachable" in b.trapMessage(caught), b.trapMessage(caught)
    b.c.wasm_trap_delete(caught)
    b.c.wasm_store_delete(store)
    b.c.wasm_engine_delete(engine)


def error(b, _):
    engine = b.c.wasm_engine_new()
    module = ctypes.c_void_p()
    failure = b.c.isoline_module_new(engine, HEADER[:5], 5, ctypes.byref(module))
    assert failure and not module.value
    assert b.c.isoline_error_code(failure) == b.values["ISOLINE_ERROR_DECODE"]
    assert b.c.isoline_error_message(failure)
    b.c.isoline_error_delete(failure)
    b.c.wasm_engine_delete(engine)


def options(b, _):
    made = ctypes.c_void_p()
    b.checked(b.c.isoline_engine_options_new(ctypes.byref(made)))
    interpreter = b.values["ISOLINE_EXECUTION_ENGINE_INTERPRETER"]
    b.checked(b.c.isoline_engine_options_set_engine(made, interpreter))
    b.checked(b.c.isoline_engine_options_set_limit(made, b.values["ISOLINE_LIMIT_INSTANCES"], 7))
    unknown = b.c.isoline_engine_options_set_limit(made, 0xFFFF, 1)
    assert b.c.isoline_error_code(unknown) == b.values["ISOLINE_ERROR_UNKNOWN_OPTION"]
    b.c.isoline_error_delete(unknown)
    engine = ctypes.c_void_p()
    b.checked(b.c.isoline_engine_new(made, ctypes.byref(engine)))
    b.c.isoline_engine_options_delete(made)
    assert b.c.isoline_engine_execution_engine(engine) == interpreter
    limit = ctypes.c_uint64()
    b.checked(b.c.isoline_engine_limit(engine, b.values["ISOLINE_LIMIT_INSTANCES"], ctypes.byref(limit)))
    assert limit.value == 7
    b.c.wasm_engine_delete(engine)


def interrupt(b, _):
    engine = b.c.wasm_engine_new()
    store = b.c.wasm_store_new(engine)
    handle = b.c.isoline_store_interrupt_handle(store)
    interrupter = threading.Thread(target=lambda: (time.sleep(0.05), b.c.isoline_interrupt_handle_interrupt(handle)))
    interrupter.start()
    caught = b.run(store, LOOPING)
    interrupter.join(10)
    assert not interrupter.is_alive()
    assert caught and b.c.isoline_trap_failure(caught) == b.values["ISOLINE_CALL_FAILURE_INTERRUPTED"]
    b.c.wasm_trap_delete(caught)
    b.c.isoline_interrupt_handle_delete(handle)
    b.c.wasm_store_delete(store)
    b.c.wasm_engine_delete(engine)


def finalizer(b, _):
    engine = b.c.wasm_engine_new()
    store = b.c.wasm_store_new(engine)
    finalized = []
    finalize = Finalizer(lambda env: finalized.append(env))
    callback = CallbackWithEnv(lambda env, arguments, results: None)
    functype = b.nullaryType()
    function = b.c.wasm_func_new_with_env(store, functype, callback, 42, finalize)
    b.c.wasm_functype_delete(functype)
    b.c.wasm_func_delete(function)
    assert finalized == []
    b.c.wasm_store_delete(store)
    assert finalized == [42], finalized
    b.c.wasm_engine_delete(engine)


def exceptionInCallbackIsATrap(b, _):
    engine = b.c.wasm_engine_new()
    store = b.c.wasm_store_new(engine)

    def failing(arguments, results):
        raise ValueError("no such thing")

    callback = b.guarded(store, failing)
    functype = b.nullaryType()
    function = b.c.wasm_func_new(store, functype, callback)
    b.c.wasm_functype_delete(functype)
    caught = b.run(store, CALLING, [b.c.wasm_func_as_extern(function)])
    assert caught, "a Python exception in a callback read as success"
    assert "python: no such thing" in b.trapMessage(caught), b.trapMessage(caught)
    b.c.wasm_trap_delete(caught)
    b.c.wasm_func_delete(function)
    b.c.wasm_store_delete(store)
    b.c.wasm_engine_delete(engine)


CASES = [abi, hello, trap, error, options, interrupt, finalizer, exceptionInCallbackIsATrap]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--library", required=True, type=pathlib.Path)
    parser.add_argument("--header-dir", required=True, type=pathlib.Path)
    arguments = parser.parse_args()
    # A call that never returns ends the run, rather than the CTest timeout.
    threading.Timer(60, lambda: (print("smoke: no end within 60 s", flush=True), os._exit(1))).start()
    binding = Binding(bind(arguments.library), constants(arguments.header_dir))
    failures = 0
    for case in CASES:
        try:
            case(binding, arguments.header_dir)
            print(f"passed bindings.python.{case.__name__}")
        except Exception as exception:  # noqa: BLE001 -- a case's failure is reported, and the run goes on
            failures += 1
            print(f"FAILED bindings.python.{case.__name__}: {exception!r}")
    print(f"bindings.python: {len(CASES)} case(s) ran, {failures} failed", flush=True)
    os._exit(1 if failures else 0)


if __name__ == "__main__":
    main()
