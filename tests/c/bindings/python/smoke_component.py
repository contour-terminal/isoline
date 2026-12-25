#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The Python ctypes binding of the C API's components, async and WASI (plan P17b Task 13, as amended): what a
binding author writes over component.h, component_value.h, async.h and wasi.h. A component loaded and called; a
host interface defined from WIT text with an asynchronous function, whose completion a Python thread settles; a
store driven from asyncio through its wake callback, both ways an asyncio loop integrates it (call_soon_threadsafe
to the loop's thread, and add_reader on a pipe the callback writes), the store ticked and run on the loop's thread
alone; a Python tree read from the value reader; a wasi:cli/command run with a standard output callback; and every
callback wrapped, so that a Python exception becomes the error or the failure the C API takes (P17a D4).

Usage: python3 -I smoke_component.py --library <isoline_c shared library> --header-dir <the C API's include
       directory> --components <the compiled test components (tests/c/data/components/*.wasm)>
"""

import argparse
import asyncio
import ctypes
import importlib.util
import os
import pathlib
import sys
import threading
import time

# The P17a binding's header reading and shared structs (smoke.py beside this file), loaded by path: -I puts no
# script directory on sys.path. No bytecode is written beside it: the source tree stays as it is.
sys.dont_write_bytecode = True
_spec = importlib.util.spec_from_file_location("isoline_smoke", pathlib.Path(__file__).with_name("smoke.py"))
smoke = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(smoke)

P = ctypes.c_void_p
PP = ctypes.POINTER(P)
ByteVec = smoke.ByteVec


class ComponentValue(ctypes.Structure):
    """isoline_component_value_t: 8 bytes, taken and given by value."""
    _fields_ = [("node", ctypes.c_uint32), ("element", ctypes.c_uint32)]


class CommandOutcome(ctypes.Structure):
    """isoline_command_outcome_t: size first."""
    _fields_ = [("struct_size", ctypes.c_size_t), ("end", ctypes.c_uint8), ("exit_code", ctypes.c_uint8),
                ("reserved", ctypes.c_uint8 * 6)]


Finalizer = ctypes.CFUNCTYPE(None, P)
Wake = ctypes.CFUNCTYPE(None, P)
AsyncStart = ctypes.CFUNCTYPE(None, P, P, P, P)       # context, caller, arguments, completion
ResultProducer = ctypes.CFUNCTYPE(P, P, P)            # context, results builder -> error
StdioWrite = ctypes.CFUNCTYPE(None, P, ctypes.c_uint8, ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t)
StdioRead = ctypes.CFUNCTYPE(ctypes.c_uint8, P, ctypes.POINTER(ctypes.c_uint8), ctypes.c_size_t,
                             ctypes.POINTER(ctypes.c_size_t))

U8, U32, U64, SIZE = ctypes.c_uint8, ctypes.c_uint32, ctypes.c_uint64, ctypes.c_size_t
CHARS = ctypes.c_char_p
SIGNATURES = {
    "isoline_error_code": (U32, [P]),
    "isoline_error_message": (CHARS, [P]),
    "isoline_error_new": (P, [U32, CHARS, SIZE]),
    "isoline_error_delete": (None, [P]),
    "isoline_error_trap": (ctypes.c_bool, [P, PP]),
    "wasm_engine_new": (P, []),
    "wasm_engine_delete": (None, [P]),
    "wasm_trap_message": (None, [P, ctypes.POINTER(ByteVec)]),
    "wasm_trap_delete": (None, [P]),
    "wasm_byte_vec_delete": (None, [ctypes.POINTER(ByteVec)]),
    "isoline_trap_failure": (U8, [P]),
    "isoline_component_options_new": (P, [PP]),
    "isoline_component_options_set_feature": (P, [P, U32, U8]),
    "isoline_component_options_delete": (None, [P]),
    "isoline_component_new": (P, [P, P, CHARS, SIZE, PP]),
    "isoline_component_delete": (None, [P]),
    "isoline_component_linker_new": (P, [P, PP]),
    "isoline_component_linker_define_interface": (P, [P, P]),
    "isoline_component_linker_delete": (None, [P]),
    "isoline_component_store_options_new": (P, [PP]),
    "isoline_component_store_options_set_wake_callback": (P, [P, Wake, P, Finalizer]),
    "isoline_component_store_options_delete": (None, [P]),
    "isoline_component_store_new": (P, [P, P, PP]),
    "isoline_component_store_delete": (None, [P]),
    "isoline_component_store_tick": (P, [P, ctypes.POINTER(U8)]),
    "isoline_component_store_run_until": (P, [P, P, U64, ctypes.POINTER(U8)]),
    "isoline_component_instantiate": (P, [P, P, P, PP]),
    "isoline_component_instance_delete": (None, [P]),
    "isoline_component_instance_func": (P, [P, CHARS, SIZE, PP]),
    "isoline_component_func_delete": (None, [P]),
    "isoline_component_func_arguments": (P, [P, PP]),
    "isoline_component_func_call": (P, [P, P, PP, PP]),
    "isoline_component_func_call_async": (P, [P, P, PP, PP]),
    "isoline_component_interface_new": (P, [CHARS, SIZE, CHARS, SIZE, PP]),
    "isoline_component_interface_bind_async_func": (P, [P, CHARS, SIZE, AsyncStart, P, Finalizer]),
    "isoline_component_interface_delete": (None, [P]),
    "isoline_component_value_builder_scalar": (P, [P, U64]),
    "isoline_component_value_builder_string": (P, [P, CHARS, SIZE]),
    "isoline_component_value_builder_begin": (P, [P, U32]),
    "isoline_component_value_builder_end": (P, [P]),
    "isoline_component_value_builder_finish": (P, [P, PP]),
    "isoline_component_value_builder_delete": (None, [P]),
    "isoline_component_values_root": (P, [P, SIZE, ctypes.POINTER(ComponentValue)]),
    "isoline_component_values_delete": (None, [P]),
    "isoline_component_value_kind": (U8, [P, ComponentValue]),
    "isoline_component_value_scalar_bits": (U64, [P, ComponentValue]),
    "isoline_component_value_string_utf8": (P, [P, ComponentValue, ctypes.POINTER(ByteVec)]),
    "isoline_component_value_first_child": (ctypes.c_bool, [P, ComponentValue, ctypes.POINTER(ComponentValue)]),
    "isoline_component_value_next_sibling":
        (ctypes.c_bool, [P, ComponentValue, ComponentValue, ctypes.POINTER(ComponentValue)]),
    "isoline_component_value_case_index": (U32, [P, ComponentValue]),
    "isoline_component_value_flag_bits": (U32, [P, ComponentValue]),
    "isoline_call_state": (U8, [P]),
    "isoline_call_take_results": (P, [P, PP, PP]),
    "isoline_call_delete": (None, [P]),
    "isoline_host_completion_resolve": (P, [P, ResultProducer, P, Finalizer]),
    "isoline_host_completion_fail": (P, [P, U32]),
    "isoline_host_completion_release": (None, [P]),
    "isoline_wasi_options_new": (P, [PP]),
    "isoline_wasi_options_set_stdio_mode": (P, [P, U8, U8]),
    "isoline_wasi_options_set_stdio_callbacks": (P, [P, StdioRead, StdioWrite, P, Finalizer]),
    "isoline_wasi_options_delete": (None, [P]),
    "isoline_wasi_host_new": (P, [P, PP]),
    "isoline_wasi_host_define": (P, [P, P]),
    "isoline_wasi_host_delete": (None, [P]),
    "isoline_component_store_new_wasi": (P, [P, P, P, P, PP]),
    "isoline_wasi_run_command": (P, [P, P, P, U64, ctypes.POINTER(CommandOutcome), PP]),
}

SECOND = 1_000_000_000

SLOW_WIT = b"package local:host;\ninterface api {\n  slow: async func(x: u32) -> u32;\n}\n"

# The features a wasi:cli/command of WASI 0.3 uses (wasi.h's tests enable the same).
COMMAND_FEATURES = ("ASYNC", "MAP", "IMPLEMENTS", "MORE_ASYNC_BUILTINS", "STACKFUL_ASYNC", "ERROR_CONTEXT")


def bind(path):
    library = ctypes.CDLL(str(path))
    for name, (result, parameters) in SIGNATURES.items():
        function = getattr(library, name)
        function.restype = result
        function.argtypes = parameters
    return library


class Binding:
    """The C API's component surface, each error raised as a RuntimeError, each callback guarded."""

    def __init__(self, library, values, components):
        self.c = library
        self.values = values
        self.components = components
        self.kinds = {number: name[len("ISOLINE_COMPONENT_KIND_"):].lower()
                      for name, number in values.items() if name.startswith("ISOLINE_COMPONENT_KIND_")}

    def checked(self, error):
        if error:
            message = self.c.isoline_error_message(error).decode()
            self.c.isoline_error_delete(error)
            raise RuntimeError(message)

    def out(self, function, *arguments):
        """Calls @p function with @p arguments and an out-pointer last; what it wrote."""
        made = P()
        self.checked(function(*arguments, ctypes.byref(made)))
        return made

    def errorOf(self, exception):
        """The C error a Python exception in a callback becomes (D4): code EMBEDDER, its text the message."""
        text = f"python: {exception}".encode()
        return self.c.isoline_error_new(self.values["ISOLINE_ERROR_EMBEDDER"], text, len(text))

    def producer(self, function):
        """@p function(builder) as a result producer: an exception becomes the error it returns."""
        def produce(context, builder):
            try:
                function(builder)
                return None
            except Exception as exception:  # noqa: BLE001 -- every exception becomes the call's error
                return self.errorOf(exception)
        return ResultProducer(produce)

    def asyncStart(self, function):
        """@p function(arguments, completion) as an async start: an exception fails the call it was given."""
        def start(context, caller, arguments, completion):
            try:
                function(arguments, completion)
            except Exception:  # noqa: BLE001 -- the call fails, as a C host's would
                self.c.isoline_error_delete(self.c.isoline_host_completion_fail(completion, 1))
                self.c.isoline_host_completion_release(completion)
        return AsyncStart(start)

    def component(self, name, options=None):
        binary = (self.components / f"{name}.wasm").read_bytes()
        return self.out(self.c.isoline_component_new, self.engine, options, binary, len(binary))

    def features(self, names):
        options = self.out(self.c.isoline_component_options_new)
        for name in names:
            self.checked(self.c.isoline_component_options_set_feature(
                options, self.values[f"ISOLINE_COMPONENT_FEATURE_{name}"], self.values["ISOLINE_FEATURE_ENABLED"]))
        return options

    def func(self, instance, path):
        encoded = path.encode()
        return self.out(self.c.isoline_component_instance_func, instance, encoded, len(encoded))

    def build(self, builder, steps):
        """Builds @p steps, each ("scalar", bits), ("string", text), ("begin", n) or ("end",)."""
        for step in steps:
            if step[0] == "scalar":
                self.checked(self.c.isoline_component_value_builder_scalar(builder, step[1]))
            elif step[0] == "string":
                text = step[1].encode()
                self.checked(self.c.isoline_component_value_builder_string(builder, text, len(text)))
            elif step[0] == "begin":
                self.checked(self.c.isoline_component_value_builder_begin(builder, step[1]))
            else:
                self.checked(self.c.isoline_component_value_builder_end(builder))

    def arguments(self, func, steps=()):
        builder = self.out(self.c.isoline_component_func_arguments, func)
        self.build(builder, steps)
        values = self.out(self.c.isoline_component_value_builder_finish, builder)
        self.c.isoline_component_value_builder_delete(builder)
        return values

    def text(self, values, position):
        vector = ByteVec()
        self.checked(self.c.isoline_component_value_string_utf8(values, position, ctypes.byref(vector)))
        text = ctypes.string_at(vector.data, vector.size).decode()
        self.c.wasm_byte_vec_delete(ctypes.byref(vector))
        return text

    def tree(self, values, root):
        """The value at @p root as a Python tree, walked with an explicit stack as the C API's readers are."""
        made = {}
        pending = [(root, None)]
        while pending:
            position, parent = pending.pop()
            kind = self.kinds[self.c.isoline_component_value_kind(values, position)]
            if kind == "string":
                node = self.text(values, position)
            elif kind in ("list", "fixed_list", "record", "tuple", "map"):
                node = []
            elif kind in ("variant", "option", "result"):
                node = {"case": self.c.isoline_component_value_case_index(values, position), "payload": []}
            elif kind == "enum":
                node = {"case": self.c.isoline_component_value_case_index(values, position)}
            elif kind == "flags":
                node = {"flags": self.c.isoline_component_value_flag_bits(values, position)}
            else:
                node = self.c.isoline_component_value_scalar_bits(values, position)
            if parent is None:
                made["root"] = node
            elif isinstance(parent, list):
                parent.append(node)
            else:
                parent["payload"].append(node)
            if isinstance(node, (list, dict)) and not (isinstance(node, dict) and "payload" not in node):
                children = []
                child = ComponentValue()
                has = self.c.isoline_component_value_first_child(values, position, ctypes.byref(child))
                while has:
                    children.append(ComponentValue(child.node, child.element))
                    has = self.c.isoline_component_value_next_sibling(values, position, child, ctypes.byref(child))
                pending.extend((each, node) for each in reversed(children))
        return made["root"]

    def root(self, values):
        position = ComponentValue()
        self.checked(self.c.isoline_component_values_root(values, 0, ctypes.byref(position)))
        return position

    def takeResults(self, call):
        """The results of a returned call, or the trap of a failed one: (values, trap)."""
        results, trap = P(), P()
        self.checked(self.c.isoline_call_take_results(call, ctypes.byref(results), ctypes.byref(trap)))
        return results, trap

    def trapMessage(self, trap):
        vector = ByteVec()
        self.c.wasm_trap_message(trap, ctypes.byref(vector))
        text = ctypes.string_at(vector.data, vector.size).rstrip(b"\0").decode()
        self.c.wasm_byte_vec_delete(ctypes.byref(vector))
        return text


class SlowHost:
    """slow.wasm in a store whose `local:host/api#slow` a Python thread settles, the store waking through @p wake."""

    def __init__(self, b, wake, start=None, produce=None):
        self.b = b
        self.completion = None
        self.argument = None
        self.settler = None
        self.produce = b.producer(produce or (lambda builder: b.checked(
            b.c.isoline_component_value_builder_scalar(builder, self.argument + 1))))
        self.start = b.asyncStart(start or self.keep)
        self.wake = Wake(lambda context: wake())
        self.finalized = []
        self.finalize = Finalizer(lambda context: self.finalized.append(True))
        c = b.c
        self.component = b.component("slow")
        self.api = b.out(c.isoline_component_interface_new, SLOW_WIT, len(SLOW_WIT), b"local:host/api", 14)
        b.checked(c.isoline_component_interface_bind_async_func(self.api, b"slow", 4, self.start, None,
                                                                 ctypes.cast(None, Finalizer)))
        self.linker = b.out(c.isoline_component_linker_new, None)
        b.checked(c.isoline_component_linker_define_interface(self.linker, self.api))
        self.options = b.out(c.isoline_component_store_options_new)
        b.checked(c.isoline_component_store_options_set_wake_callback(self.options, self.wake, None, self.finalize))
        self.store = b.out(c.isoline_component_store_new, b.engine, self.options)
        self.instance = b.out(c.isoline_component_instantiate, self.store, self.component, self.linker)
        self.slow = b.func(self.instance, "slow")

    def keep(self, arguments, completion):
        """The start: reads its argument and hands the completion to a thread that settles it 20 ms later."""
        self.argument = self.b.c.isoline_component_value_scalar_bits(arguments, self.b.root(arguments))
        self.completion = completion
        self.settler = threading.Thread(target=self.settle)
        self.settler.start()

    def settle(self):
        time.sleep(0.02)
        self.b.checked(self.b.c.isoline_host_completion_resolve(self.completion, self.produce, None,
                                                                ctypes.cast(None, Finalizer)))
        self.b.c.isoline_host_completion_release(self.completion)

    def call(self, x):
        arguments = self.b.arguments(self.slow, [("scalar", x)])
        call, trap = P(), P()
        self.b.checked(self.b.c.isoline_component_func_call_async(self.slow, arguments, ctypes.byref(call),
                                                                  ctypes.byref(trap)))
        assert not trap.value
        self.b.c.isoline_component_values_delete(arguments)
        return call

    def runReady(self, call):
        """Runs what is ready, never waiting (a wake-up is a hint); whether @p call ended."""
        outcome = U8()
        self.b.checked(self.b.c.isoline_component_store_run_until(self.store, call, 0, ctypes.byref(outcome)))
        return self.b.c.isoline_call_state(call) != self.b.values["ISOLINE_CALL_RUNNING"]

    def close(self):
        c = self.b.c
        if self.settler is not None:
            self.settler.join(10)
        c.isoline_component_func_delete(self.slow)
        c.isoline_component_instance_delete(self.instance)
        c.isoline_component_store_delete(self.store)
        c.isoline_component_store_options_delete(self.options)
        c.isoline_component_linker_delete(self.linker)
        c.isoline_component_interface_delete(self.api)
        c.isoline_component_delete(self.component)
        assert self.finalized == [True], "the wake callback's finalizer did not run once"


# --- the cases --------------------------------------------------------------------

def componentHello(b):
    c = b.c
    component = b.component("hello")
    linker = b.out(c.isoline_component_linker_new, None)
    store = b.out(c.isoline_component_store_new, b.engine, None)
    instance = b.out(c.isoline_component_instantiate, store, component, linker)
    hello = b.func(instance, "hello")
    arguments = b.arguments(hello)
    results, trap = P(), P()
    b.checked(c.isoline_component_func_call(hello, arguments, ctypes.byref(results), ctypes.byref(trap)))
    assert not trap.value
    assert b.tree(results, b.root(results)) == "Hello, World!"
    for each in (results, arguments):
        c.isoline_component_values_delete(each)
    c.isoline_component_func_delete(hello)
    c.isoline_component_instance_delete(instance)
    c.isoline_component_store_delete(store)
    c.isoline_component_linker_delete(linker)
    c.isoline_component_delete(component)


def valueTree(b):
    """echo-kinds of echo.wasm: a record of every kind, built step by step and read back as a Python tree."""
    c = b.c
    component = b.component("echo")
    linker = b.out(c.isoline_component_linker_new, None)
    store = b.out(c.isoline_component_store_new, b.engine, None)
    instance = b.out(c.isoline_component_instantiate, store, component, linker)
    echo = b.func(instance, "echo-kinds")
    scalars = [1, 0xFF, 200, 0x8000, 65535, 0xFFFFFFFE, 4000000000, 1 << 63, (1 << 64) - 1, 0x3F800000,
               0x3FF0000000000000, 0x1F600]
    steps = [("begin", 21)] + [("scalar", bits) for bits in scalars] + [
        ("string", "text"),
        ("begin", 3), ("scalar", 10), ("scalar", 11), ("scalar", 12), ("end",),
        ("begin", 2), ("string", "one"), ("string", "two"), ("end",),
        ("begin", 2), ("scalar", 7), ("string", "seven"), ("end",),
        ("begin", 2), ("string", "named"), ("end",),
        ("scalar", 2),
        ("begin", 1), ("scalar", 99), ("end",),
        ("begin", 1), ("string", "bad"), ("end",),
        ("scalar", 5),
        ("end",)]
    arguments = b.arguments(echo, steps)
    results, trap = P(), P()
    b.checked(c.isoline_component_func_call(echo, arguments, ctypes.byref(results), ctypes.byref(trap)))
    tree = b.tree(results, b.root(results))
    assert tree[:12] == scalars, tree[:12]
    assert tree[12:16] == ["text", [10, 11, 12], ["one", "two"], [7, "seven"]], tree[12:16]
    assert tree[16:] == [{"case": 2, "payload": ["named"]}, {"case": 2}, {"case": 1, "payload": [99]},
                         {"case": 1, "payload": ["bad"]}, {"flags": 5}], tree[16:]
    for each in (results, arguments):
        c.isoline_component_values_delete(each)
    c.isoline_component_func_delete(echo)
    c.isoline_component_instance_delete(instance)
    c.isoline_component_store_delete(store)
    c.isoline_component_linker_delete(linker)
    c.isoline_component_delete(component)


async def _drive(b, host, wire):
    """Calls slow(41) on @p host, wired to the running loop by @p wire(loop, onWake); its result."""
    loop = asyncio.get_running_loop()
    loopThread = threading.get_ident()
    ended = loop.create_future()
    call = host.call(41)

    def onWake():
        assert threading.get_ident() == loopThread, "the store ran off the loop's thread"
        if not ended.done() and host.runReady(call):
            ended.set_result(True)

    unwire = wire(loop, onWake)
    onWake()  # what the call's start left ready
    await asyncio.wait_for(ended, 10)
    unwire()
    assert b.c.isoline_call_state(call) == b.values["ISOLINE_CALL_RETURNED"]
    results, trap = b.takeResults(call)
    assert not trap.value
    value = b.c.isoline_component_value_scalar_bits(results, b.root(results))
    b.c.isoline_component_values_delete(results)
    b.c.isoline_call_delete(call)
    return value


def asyncioCallSoonThreadsafe(b):
    """The wake callback hands the drive to the loop's thread with call_soon_threadsafe."""
    state = {}

    def wake():
        # Any thread, a hint: before the loop is wired, or once it closed, nothing waits for it.
        if "loop" in state:
            try:
                state["loop"].call_soon_threadsafe(state["onWake"])
            except RuntimeError:
                pass

    host = SlowHost(b, wake=wake)

    def wire(loop, onWake):
        state.update(loop=loop, onWake=onWake)
        return lambda: None

    try:
        assert asyncio.run(_drive(b, host, wire)) == 42
    finally:
        host.close()


def asyncioAddReader(b):
    """The wake callback writes a byte to a pipe the loop watches with add_reader, as a selector loop would."""
    readEnd, writeEnd = os.pipe()
    os.set_blocking(readEnd, False)
    os.set_blocking(writeEnd, False)

    def wake():
        try:
            os.write(writeEnd, b"\1")
        except BlockingIOError:
            pass  # a full pipe is already a wake-up

    host = SlowHost(b, wake=wake)

    def wire(loop, onWake):
        def onReadable():
            try:
                while os.read(readEnd, 64):
                    pass
            except BlockingIOError:
                pass
            onWake()
        loop.add_reader(readEnd, onReadable)
        return lambda: loop.remove_reader(readEnd)

    try:
        assert asyncio.run(_drive(b, host, wire)) == 42
    finally:
        host.close()
        os.close(readEnd)
        os.close(writeEnd)


def _failedCall(b, host):
    """Runs slow(1) on @p host until it fails, on this thread: (the trap's failure, its message). The trap comes
    where the C API gives it: from the call's start (out_trap), or held by the CALL error of the run that the
    failure locked the store down in."""
    c = b.c
    arguments = b.arguments(host.slow, [("scalar", 1)])
    call, trap = P(), P()
    b.checked(c.isoline_component_func_call_async(host.slow, arguments, ctypes.byref(call), ctypes.byref(trap)))
    c.isoline_component_values_delete(arguments)
    deadline = time.monotonic() + 10
    while not trap.value:
        assert time.monotonic() < deadline, "the call did not end"
        outcome = U8()
        error = c.isoline_component_store_run_until(host.store, call, 0, ctypes.byref(outcome))
        if error:
            held = P()
            assert c.isoline_error_code(error) == b.values["ISOLINE_ERROR_CALL"], c.isoline_error_message(error)
            assert c.isoline_error_trap(error, ctypes.byref(held))
            failure, message = c.isoline_trap_failure(held), b.trapMessage(held)
            c.isoline_error_delete(error)
            break
        time.sleep(0.005)
    else:
        failure, message = c.isoline_trap_failure(trap), b.trapMessage(trap)
        c.wasm_trap_delete(trap)
    if call.value:
        assert c.isoline_call_state(call) == b.values["ISOLINE_CALL_FAILED"]
        c.isoline_call_delete(call)
    return failure, message


def exceptionInProducerIsAnError(b):
    def failing(builder):
        raise ValueError("no result for you")

    host = SlowHost(b, wake=lambda: None, produce=failing)
    try:
        failure, message = _failedCall(b, host)
        assert failure == b.values["ISOLINE_CALL_FAILURE_HOST_FAILURE"], failure
        assert "python: no result for you" in message, message
    finally:
        host.close()


def exceptionInStartFailsTheCall(b):
    def failing(arguments, completion):
        raise ValueError("cannot start")

    host = SlowHost(b, wake=lambda: None, start=failing)
    try:
        failure, message = _failedCall(b, host)
        assert failure == b.values["ISOLINE_CALL_FAILURE_HOST_FAILURE"], (failure, message)
    finally:
        host.close()


def wasiCommand(b):
    c = b.c
    written = []
    write = StdioWrite(lambda context, stream, data, length: written.append(
        (stream, ctypes.string_at(data, length))))
    features = b.features(COMMAND_FEATURES)
    component = b.component("command-hello", features)
    options = b.out(c.isoline_wasi_options_new)
    b.checked(c.isoline_wasi_options_set_stdio_mode(options, b.values["ISOLINE_STDIO_OUTPUT"],
                                                    b.values["ISOLINE_STDIO_CALLBACK"]))
    b.checked(c.isoline_wasi_options_set_stdio_callbacks(options, ctypes.cast(None, StdioRead), write, None,
                                                         ctypes.cast(None, Finalizer)))
    host = b.out(c.isoline_wasi_host_new, options)
    c.isoline_wasi_options_delete(options)
    linker = b.out(c.isoline_component_linker_new, features)
    b.checked(c.isoline_wasi_host_define(host, linker))
    store = b.out(c.isoline_component_store_new_wasi, b.engine, None, host, None)
    instance = b.out(c.isoline_component_instantiate, store, component, linker)
    outcome = CommandOutcome()
    outcome.struct_size = ctypes.sizeof(CommandOutcome)
    trap = P()
    b.checked(c.isoline_wasi_run_command(host, store, instance, 10 * SECOND, ctypes.byref(outcome),
                                         ctypes.byref(trap)))
    assert outcome.end == b.values["ISOLINE_COMMAND_RETURNED"] and outcome.exit_code == 0, (outcome.end,
                                                                                         outcome.exit_code)
    assert not trap.value
    output = b"".join(data for stream, data in written if stream == b.values["ISOLINE_STDIO_OUTPUT"])
    assert output == b"hello\n", written
    c.isoline_component_instance_delete(instance)
    c.isoline_component_store_delete(store)
    c.isoline_component_linker_delete(linker)
    c.isoline_wasi_host_delete(host)
    c.isoline_component_delete(component)
    c.isoline_component_options_delete(features)


CASES = [componentHello, valueTree, asyncioCallSoonThreadsafe, asyncioAddReader, exceptionInProducerIsAnError,
         exceptionInStartFailsTheCall, wasiCommand]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--library", required=True, type=pathlib.Path)
    parser.add_argument("--header-dir", required=True, type=pathlib.Path)
    parser.add_argument("--components", required=True, type=pathlib.Path)
    arguments = parser.parse_args()
    # A call that never returns ends the run, rather than the CTest timeout.
    threading.Timer(60, lambda: (print("smoke_component: no end within 60 s", flush=True), os._exit(1))).start()
    binding = Binding(bind(arguments.library), smoke.constants(arguments.header_dir), arguments.components)
    binding.engine = binding.c.wasm_engine_new()
    failures = 0
    for case in CASES:
        try:
            case(binding)
            print(f"passed bindings.python_component.{case.__name__}")
        except Exception as exception:  # noqa: BLE001 -- a case's failure is reported, and the run goes on
            failures += 1
            print(f"FAILED bindings.python_component.{case.__name__}: {exception!r}")
    binding.c.wasm_engine_delete(binding.engine)
    print(f"bindings.python_component: {len(CASES)} case(s) ran, {failures} failed", flush=True)
    os._exit(1 if failures else 0)


if __name__ == "__main__":
    main()
