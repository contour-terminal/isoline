# Embedding from C

Isoline speaks C too: the standard WebAssembly C API, `wasm.h`, and `isoline.h`, its own functions for what
`wasm.h` cannot say. This page puts a guest inside a C program: it loads a module, gives the guest a host
function, calls the guest, reads its traps, and sets the limits a store keeps to. It covers core modules only.
It does not repeat the C API's rules (ownership, threads, re-entrancy, every error code): the
[C API reference](reference/c-api.md) states each one, and this page links the part it rests on. Components and
WASI from C come with the C API's second part (P17b); until then, host them from C++
([Hosting components](components.md)).

Both programs on this page are complete C11 programs that the test suite builds against the shared library
(`isoline::c`) and runs, so what you copy works:
[`c_hello.c`](https://github.com/contour-terminal/isoline/blob/master/examples/website/c_hello.c) and
[`c_limits.c`](https://github.com/contour-terminal/isoline/blob/master/examples/website/c_limits.c). How to build
and link one of your own, with CMake or pkg-config, is the reference's
[Building and linking](reference/c-api.md#building-and-linking).

## Two headers

Include `<isoline/c/isoline.h>`, not `wasm.h` alone: it includes `wasm.h` after giving its functions the library's
export annotation, so that one definition selects the static library for both. A program written for `wasm.h`
alone, for another runtime, runs unchanged; it needs `isoline.h` only for what `wasm.h` lacks: the engine's
choice, limits, the interrupt, error values with codes, and the AOT cache.

## A guest and a host function

The C API reads no text format, so a guest is its binary bytes. This one asks for a host function, `host.print`,
and exports two functions: `add`, which prints its sum through the host before it returns it, and `fail`, which
traps:

```c
--8<-- "examples/website/c_hello.c:guest"
```

A host function is a C function of `wasm.h`'s callback type. It reads its arguments from a vector of values,
writes its results into another, and returns NULL, or a trap to end the call:

```c
--8<-- "examples/website/c_hello.c:host-function"
```

An engine and a store of the defaults, and the module loaded and validated:

```c
--8<-- "examples/website/c_hello.c:load"
```

`wasm.h` binds imports by position, in the order the module declares them. The function's type must be the
import's, or instantiation fails:

```c
--8<-- "examples/website/c_hello.c:instantiate"
```

## Calling the guest

The exports come back in the module's order. A call passes its arguments and receives its results as vectors of
`wasm_val_t`, each value tagged with its kind:

```c
--8<-- "examples/website/c_hello.c:call"
```

```text
--8<-- "examples/website/c_hello.expected.txt"
```

Every call from C is this generic one. Typed calls, a guest's function bound as an ordinary function
(`TypedFunction::bind`) and a host function written as one (`makeTypedHostFunction`), are the C++ API's: they are
built from C++ templates, which C has none of. So in C:

- **Count the values.** The arguments vector holds as many values as the function has parameters
  (`wasm_func_param_arity()`), and the results vector room for exactly as many as it has results
  (`wasm_func_result_arity()`).
- **The kinds are checked at every call.** A count other than the function's, or an argument of another kind than
  its parameter, never reaches the guest: `wasm_func_call()` returns a trap that says so (failure
  `ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH`).
- **A value `wasm_val_t` cannot hold** (a v128), and a refusal you want as an error value rather than a trap, is
  `isoline_func_call()`'s, over `isoline_val_t`.

The reference's [Calls and traps](reference/c-api.md#calls-and-traps) gives every way a call ends.

## Traps

A call that ends abruptly returns a trap, which the caller owns and deletes. `wasm.h` gives its message:

```c
--8<-- "examples/website/c_hello.c:trap"
```

```c
--8<-- "examples/website/c_hello.c:fail"
```

A trap a host function returns comes back to whoever called into the guest as the same object, its message
intact. `isoline_trap_failure()` and `isoline_trap_code()` say why a trap ended the call, as the next section
shows.

## Cleaning up

Every object a `_new` function makes is the caller's, deleted with its `_delete` function, vectors included. The
example deletes in the reverse order of making: what lives in the store, then the store, then the engine. Each
object's ownership is in the reference's [Where Isoline departs from wasm.h](reference/c-api.md#where-isoline-departs-from-wasmh).

```c
--8<-- "examples/website/c_hello.c:teardown"
```

## Limits

A guest you did not write may loop forever or ask for all the memory there is. `isoline.h` sets the limits a
store keeps to, key by key, so that a new limit is a new key and never a change of a struct's layout. Every
fallible `isoline_` function returns NULL on success, or an error the caller deletes.

The engine's limits hold for every store of it:

```c
--8<-- "examples/website/c_limits.c:engine"
```

A store may override any of them, raised as well as lowered, for itself alone. This one gets a step budget:

```c
--8<-- "examples/website/c_limits.c:store"
```

A store reads back the limits it keeps to, and how much of each it holds:

```c
--8<-- "examples/website/c_limits.c:read"
```

A `memory.grow` past the store's memory does not trap: it returns -1, as the specification lets a grow fail, and
the guest decides what to do:

```c
--8<-- "examples/website/c_limits.c:grow"
```

A loop that never ends is stopped by the step budget. The trap names the limit it reached:

```c
--8<-- "examples/website/c_limits.c:spin"
```

A value a limit cannot take is an error value too, never an abort:

```c
--8<-- "examples/website/c_limits.c:refused"
```

```text
--8<-- "examples/website/c_limits.expected.txt"
```

The reference's [Limits](reference/c-api.md#limits) gives the 64-bit limits of memories and tables, and its
[Errors](reference/c-api.md#errors) every error code and detail. Stopping a guest from another thread, or from a
signal handler, is the store's interrupt handle (`isoline_store_interrupt_handle()`), in the reference's
[Threads](reference/c-api.md#threads).
