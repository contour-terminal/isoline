# The C API

Isoline's C API is the standard WebAssembly C API, `wasm.h` at wasm-c-api revision `9d6b937` (the
revision Wasmtime v48 LTS through v51 vendor), and `isoline.h`, the `isoline_` functions for what
`wasm.h` cannot say: the engine's choice, limits and deterministic budgets, the interrupt, thread
preparation, 64-bit limits and v128 values, error values with codes, and the AOT cache. A C program includes
`<isoline/c/isoline.h>`, which includes `wasm.h` after giving its functions the library's export annotation,
and links `isoline_c` (the shared library) or `isoline_c_static`.

The C API is a library of its own, `isoline_c`, over the C++ API (`docs/embedding.md`): every `wasm.h` object is a
thin owner of a C++ one, and every refusal of the C++ API arrives as a value, never as an abort or an exception.
It covers core modules: all 293 functions `wasm.h` declares, none of which aborts, and the `isoline_` functions
below. Components, async and WASI 0.3 come with its second part (P17b).

## Quick start

An engine of chosen options, a store, a module, an instance and a call; every fallible `isoline_` function
returns NULL or an error the caller deletes (`examples/website/c_quickstart.c`, run as the test
`docs-example-website-c_quickstart`, which prints `add(6, 7) = 13` and `a truncated module: decode`):

<!-- example: examples/website/c_quickstart.c#program -->
```c
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include <isoline/c/isoline.h>

/* (module (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1)))) */
static uint8_t const Guest[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,                   /* magic and version */
    0x01, 0x07, 0x01, 0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f,             /* type: (i32 i32) -> i32 */
    0x03, 0x02, 0x01, 0x00,                                           /* function 0 of type 0 */
    0x07, 0x07, 0x01, 0x03, 'a',  'd',  'd',  0x00, 0x00,             /* export "add" */
    0x0a, 0x09, 0x01, 0x07, 0x00, 0x20, 0x00, 0x20, 0x01, 0x6a, 0x0b, /* its code */
};

/* Prints an error and deletes it; a fallible isoline_ function returns NULL on success. */
static int failed(char const* what, isoline_error_t* error)
{
    if (error == NULL)
        return 0;
    fprintf(stderr,
            "%s: %s (%s)\n",
            what,
            isoline_error_message(error),
            isoline_error_code_name(isoline_error_code(error)));
    isoline_error_delete(error);
    return 1;
}

int main(void)
{
    /* The engine: options set key by key, then made into an engine. */
    isoline_engine_options_t* options = NULL;
    if (failed("options", isoline_engine_options_new(&options)))
        return EXIT_FAILURE;
    isoline_error_t* error = isoline_engine_options_set_limit(options, ISOLINE_LIMIT_MEMORY_BYTES, 1u << 20);
    wasm_engine_t* engine = NULL;
    if (error == NULL)
        error = isoline_engine_new(options, &engine);
    isoline_engine_options_delete(options);
    if (failed("engine", error))
        return EXIT_FAILURE;

    wasm_store_t* store = wasm_store_new(engine);
    wasm_module_t* module = NULL;
    wasm_instance_t* instance = NULL;
    if (failed("module", isoline_module_new(engine, Guest, sizeof Guest, &module))
        || failed("instance", isoline_instance_new(store, module, NULL, 0, &instance, NULL)))
    {
        wasm_module_delete(module);
        wasm_store_delete(store);
        wasm_engine_delete(engine);
        return EXIT_FAILURE;
    }

    /* The call, through wasm.h: the export is the instance's first. */
    wasm_extern_vec_t exports;
    wasm_instance_exports(instance, &exports);
    wasm_func_t const* add = wasm_extern_as_func_const(exports.data[0]);
    wasm_val_t arguments[2] = { WASM_I32_VAL(6), WASM_I32_VAL(7) };
    wasm_val_t results[1] = { WASM_INIT_VAL };
    wasm_val_vec_t argumentVector = WASM_ARRAY_VEC(arguments);
    wasm_val_vec_t resultVector = WASM_ARRAY_VEC(results);
    wasm_trap_t* trap = wasm_func_call(add, &argumentVector, &resultVector);
    int const status = trap == NULL ? EXIT_SUCCESS : EXIT_FAILURE;
    if (trap == NULL)
        printf("add(6, 7) = %" PRId32 "\n", results[0].of.i32);
    wasm_trap_delete(trap);

    /* A module that is not WebAssembly is an error value, never an abort. */
    wasm_module_t* broken = NULL;
    error = isoline_module_new(engine, Guest, 4, &broken);
    printf("a truncated module: %s\n", isoline_error_code_name(isoline_error_code(error)));
    isoline_error_delete(error);

    wasm_extern_vec_delete(&exports);
    wasm_instance_delete(instance);
    wasm_module_delete(module);
    wasm_store_delete(store);
    wasm_engine_delete(engine);
    return status;
}
```

The guest is binary: the C API reads no text format. `wasm_engine_new()` alone makes an engine of the defaults,
and a program written for `wasm.h` alone runs unchanged (*The upstream examples*, below).

## Building and linking

Build the C API (`ISOLINE_C_API`, on wherever Isoline is the top-level project) and install its component,
`isoline-c`: the shared and the static library, every header beneath `<prefix>/include/isoline/`, a pkg-config
file and the component `c` of the CMake package.

<!-- command: examples/website/commands/c-api.sh#install -->
```sh
cmake -S . -B build/isoline -G Ninja -DCMAKE_BUILD_TYPE=Release -DISOLINE_C_API=ON
cmake --build build/isoline
cmake --install build/isoline --prefix <prefix> --component isoline-c
```

Then compile through pkg-config (`isoline-c`):

<!-- command: examples/website/commands/c-api.sh#pkg-config -->
```sh
export PKG_CONFIG_PATH=<prefix>/lib/pkgconfig
cc -std=c11 quickstart.c $(pkg-config --cflags --libs isoline-c) -o quickstart
```

or, from CMake, `find_package(isoline REQUIRED COMPONENTS c)` and link `isoline::c`. Both give the include directory
`<prefix>/include/isoline`, so that `#include <wasm.h>` and `#include <isoline/c/isoline.h>` both work, and an
Isoline `wasm.h` never collides with another runtime's `include/wasm.h` (Wasmtime's and Wasmer's packages install
one). The CTest `c-install-layout` installs the component into a scratch prefix and builds and runs a consumer each
way.

- **Shared or static.** The shared library (`libisoline_c.so.0.<minor>`, `libisoline_c.0.<minor>.dylib`,
  `isoline_c-0.<minor>.dll`) exports the `wasm_` and `isoline_` functions and nothing else. The static archive
  carries every internal C++ symbol of Isoline and core-cpp too, so a program that links it links the C++ runtime:
  `pkg-config --static` names that closure (`Libs.private`: Isoline's archives, which install beneath
  `<libdir>/isoline/`, core-cpp's, and `-lstdc++` or `-lc++` with `-lm`; core-cpp's install there too where Isoline's
  build compiled them, and are named where they are when it [used an installed core-cpp](building.md#where-core-cpp-comes-from),
  whose development package a static link then needs) and defines `ISOLINE_C_STATIC` and
  `LIBWASM_STATIC` (`Cflags.private`), which a static consumer must define in every translation unit that
  includes the headers, so that Windows declarations are not `dllimport`. A static link finds the archive only
  where no shared library of the same name stands beside it:

  <!-- command: examples/website/commands/c-api.sh#static -->
  ```sh
  cc -std=c11 quickstart.c $(pkg-config --static --cflags --libs isoline-c) -o quickstart
  ```

- **One `wasm.h` per process.** Every `wasm.h` runtime exports the same `wasm_` names. Two of them in one process
  (Isoline and Wasmtime, say) collide: link one, or load each shared library with `RTLD_LOCAL` and resolve its
  functions by `dlsym()`.
- **Calling convention.** Every `isoline_` function and callback is `ISOLINE_CALL`, `__cdecl` on Windows and the
  platform's default elsewhere. A consumer compiled with `/Gv` (vectorcall by default) is unsupported.
- **64-bit only.** `abi.h` asserts a pointer of 8 bytes and a `bool` of one.
- **Callbacks must not unwind.** A host function, a finalizer or any other callback must return: no C++ throw,
  `longjmp`, Lua `lua_error` or Rust panic through Isoline's frames. See *Calls and traps*, below.
- **Bindings.** A binding over a foreign-function interface declares the structs by hand; the Python ctypes binding
  of the tests (`tests/c/bindings/python/smoke.py`) is a worked example, which holds its struct sizes and the ABI
  version to the headers' and turns a Python exception in a callback into a trap.

## What this release provides

For core modules the C API is complete: engines, stores, modules, instances, values, references, functions,
traps, globals, tables and memories, module serialization and the AOT cache, every function `wasm.h` declares. Its
second part (P17b) adds components, async and WASI 0.3.

- **The library.** `isoline_c` (shared) and `isoline_c_static`, installed by the install component
  `isoline-c`: the headers beneath `include/isoline/`, the static library and the archives it links beneath
  `<libdir>/isoline/`, a pkg-config file (`isoline-c`), and the component `c` of the CMake package
  (`find_package(isoline COMPONENTS c)`, target `isoline::c`). The shared library's file name carries the
  ABI version.
- **Vectors.** Every `wasm_<name>_vec_*` function of `wasm.h`'s vector families: `new_empty`,
  `new_uninitialized`, `new`, `copy` and `delete`.
- **Types.** Every `wasm.h` type function: value, function, global, table, memory, tag, extern, import and
  export types, with v128, exnref and 64-bit limits through `val.h`.
- **Errors.** `isoline_error_t`, its codes and its stable detail numbers (below).
- **The foundation's `isoline_` functions:** `isoline_abi_version`, `isoline_abi_compatible`; `isoline_error_new`,
  `_delete`, `_code`, `_code_name`, `_detail`, `_message`, `_message_length`, `_cause`;
  `isoline_valtype_nullability`, `_heap`, `_concrete_index`; `isoline_memorytype_new`, `_limits64`,
  `_page_size_log2`, `_address_bits`; `isoline_tabletype_new`, `_limits64`, `_address_bits`.

- **Engines** (`engine.h`): options set key by key (`isoline_engine_options_set_limit(options,
  ISOLINE_LIMIT_..., value)`; an unknown key is `UNKNOWN_OPTION`, a value past the key's width
  `INVALID_ARGUMENT`), engines built through the same engine choice as `isoline run`, with explicit bounds
  checks and no signal handler; `wasm_config_t` holds a copy of options, `wasm_engine_new()` is the
  defaults. `ISOLINE_EXECUTION_ENGINE_DEFAULT` resolves to the host's fastest engine.
- **Stores** (`store.h`): limits overridden per store, key by key over the engine's; what a store holds
  (`isoline_store_used()`); an interrupt handle that is wait-free, signal-safe and outlives the store.
- **Modules** (`module.h`): loaded and validated by an engine, described (`wasm_module_imports()`,
  `_exports()`), shared between stores of one engine identity (another identity is `ENGINE_MISMATCH`).
- **Instances** (`instance.h`): imports bound by position, refusals that name the import
  (`isoline_error_import_index()`), an initialization's trap reported as a trap, every export in order, a
  tag among them (`isoline_extern_as_tag()`); `wasm_extern_t` and its casts.
- **Values and references** (`val.h`): `wasm_val_delete()`, `_copy()` and `isoline_val_t`, which holds a
  v128 too (`isoline_val_delete()`); every `wasm_ref_*` function and every cast between a reference type and
  `wasm_ref_t`, which gives the same object or NULL; foreign objects (`wasm_foreign_*`,
  `isoline_foreign_new()`), capped per store by `ISOLINE_LIMIT_FOREIGN_OBJECTS`; GC references (anyref,
  eqref, i31ref, structref, arrayref, of kind `ISOLINE_VALKIND_ANYREF`), each rooted while a C reference to
  it lives (*References*, below); `isoline_ref_heap()`, `isoline_ref_i31_new()`, `_i31_value()`.
- **Functions and traps** (`func.h`): `wasm_func_new()`, `_new_with_env()`, `_type()`, `_param_arity()`,
  `_result_arity()`, `_call()`; `isoline_func_new()` over `isoline_val_t` with its caller
  (`isoline_caller_invoke()`, `isoline_caller_memory()`), `isoline_func_call()`, which calls with any value and
  says why a call was refused; every `wasm_trap_*` and `wasm_frame_*` function (no origin, an empty trace),
  `isoline_trap_new_host_trap()`, `_failure()`, `_code()`, `_refused_growth()`, `_exception()`,
  `isoline_error_trap()` and `isoline_error_refusal()` (*Calls and traps*, below).
- **Globals, tables and memories** (`extern.h`): every `wasm_global_*`, `wasm_table_*` and `wasm_memory_*`
  function, with no instance (a host's own or an instance's export alike), refusing quietly as `wasm.h` does
  (`wasm_global_set()` of a const global has no effect, `wasm_table_set()` past the end is false,
  `wasm_memory_new()` past the store's limit is NULL); `isoline_global_new()`, `_get()` and `_set()` of any
  value, v128 included, `isoline_table_grow()`, `_size()`, `isoline_memory_grow()` and `_size_pages()`, at 64 bits
  and with the reason of every refusal (`isoline_error_refusal()` for a growth). `wasm_memory_data()` is valid
  until the memory next grows or the store is next called into.
- **Threads** (D6, held by `c_api.threads` and `c_api.signal`, label `threading`): an engine and a shared module
  are used from any thread (eight stores on eight threads obtain one); a store moves between threads, used by one
  at a time; `isoline_interrupt_handle_interrupt()` ends a running call from another thread and from a `SIGALRM`
  handler, and its handle outlives its store; errors are read and deleted on any thread; a thread's preparation
  is passed through, and explicit bounds need none.
- **Preconditions** (`detail/PreconditionRows.hpp`): no precondition of the C++ code is reachable from C
  input. Every C++ function the C layer calls with preconditions it must establish is a row, with the C check
  that refuses the input first and its code; `c-api-require-reach` derives the call graph of the library and
  everything it links from LLVM IR and fails while a path from an exported function reaches
  `core::detail::fail` past no row, a row's site is reached past its check, or a row is stale (*Preconditions*,
  below). NULL for every pointer of every function is refused, never followed (`hostile.nullEverywhere`, a
  table generated from the headers).

- **Serialization and the AOT cache** (`cache.h`, *Serialized modules and the AOT cache*, below):
  `wasm_module_serialize()`, `_deserialize()`, `isoline_module_serialize()` and `_deserialize()`, which say why;
  an engine's key (`isoline_engine_options_set_cache_key()`); a per-directory cache (`isoline_cache_open()`,
  `isoline_module_new_cached()`, `isoline_cache_statistics()`), usable from any thread and creating none.

The second part (P17b), *Components*, *Asynchronous calls, host functions and streams* and *WASI*, below:

- **Components** (`component.h`): loaded with keyed features and caps (and an AOT cache for their core modules),
  their imports and exports described; linkers, component stores with keyed caps, instantiation, an instance's
  functions by path, synchronous calls.
- **Component values** (`component_value.h`): a builder of one checked step per value in pre-order, and a reader
  of 8-byte positions; neither recurses, and both are bounded by the store's value budget.
- **WIT host interfaces** (`component.h`): one interface of a WIT package document the host supplies, its
  functions bound to C callbacks and its resources to C resource types.
- **Async** (`async.h`): every component store runs its own loop, ticked or run until a call resolves, with a wake
  callback for an event loop; asynchronous host functions settled from any thread through counted completions;
  byte streams and futures between C hosts and guests.
- **WASI 0.3** (`wasi.h`): grants, keyed options and standard streams, a WASI host over its own loop and blocking
  pool (or the embedder's executor), stores it serves, `wasi:cli/command` runs, and the network's rules and TLS
  trust for `wasi:sockets` and `wasi:http`'s client.

## Preconditions

A C caller's input never reaches a precondition (`Require`) of the C++ code: the C layer refuses it first, as
an error value, a NULL, `false` or a trap. That is not left to review. `scripts/c-api-require-reach.py` compiles
every translation unit of `isoline_c_static` and of the static libraries it links once more, to LLVM IR at
`-O0` with Clang's control-flow-integrity type tests, and walks the call graph from every exported function:

- a direct call is an edge; an indirect call reaches every function whose address is taken and whose type is
  the one the call is tested against; a virtual call reaches that slot of every vtable compatible with its
  class; an indirect call of no known type is itself a finding;
- every path to `core::detail::fail` must reach a row's *site* first, the C++ function whose preconditions the
  row's *guard*, the C-layer function every call of it passes through, establishes;
- every path to a site must pass through its guard, and every site must be reachable.

`detail/PreconditionRows.hpp` has 73 rows: 58 with a guard, and 15 teardown rows. A teardown row (guard `*`) is a
destructor reached through `std::shared_ptr`'s control block, one virtual call for every type it manages, which
the call graph cannot tell apart; its test ends every owner in every order instead.
`Preconditions.everyRowRefusesWithoutAbort` drives each row's violating input through the C API and checks the
row's code. The scan needs an LLVM Clang of a major the script pins (22 or 23): the build's own, or
`ISOLINE_C_REQUIRE_REACH_CLANG`. What it cannot see: calls the C++ runtime library makes, which reach Isoline only
through function pointers it already counts as taken, and inline assembly. Where a row's check lies inside its
guard is the test's to prove, not the call graph's.

## Serialized modules and the AOT cache

Compiled code is native code, so the C API follows `docs/cache.md`'s trust model: nothing runs that the library
did not seal itself, under a key it holds, and verify again before any of it is decoded.

- **Serialization.** `wasm_module_serialize()` seals the module's compiled code, its bytes and its engine's
  identity under the engine's key with HMAC-SHA256, as an `.isoline` object is sealed. The key is the engine
  options' cache key (`isoline_engine_options_set_cache_key()`, 32 bytes), else one the engine draws at random
  when it is made, so serialization round-trips within one engine, as the upstream `serialize` example does: a
  second engine of the same process draws a key of its own, and refuses the first one's objects.
  Engines of one key and one identity read each other's modules; keep the key where only the key holder reads it.
- **Deserialization verifies first.** `wasm_module_deserialize()` refuses a size past every object (256 MiB)
  before it copies a byte, verifies the MAC before it decodes anything (`verifyObject()`), and loads with no proof
  of validation, so the module is validated again (`docs/cache.md`, check 8). A tampered, truncated, random or
  foreign-key object is `ISOLINE_ERROR_OBJECT_REFUSED` (its detail the `ObjectError`), one of another identity
  or build `ISOLINE_ERROR_PRECOMPILED_REFUSED`; `wasm.h`'s functions give NULL.
- **Only the compiled engine serializes.** Its modules keep a copy of their bytes, which `wasm.h`'s
  `wasm_module_serialize()` needs and `api::Module` does not keep (a cost of the module's size per load, on that
  engine only). Elsewhere `wasm_module_serialize()` gives an empty vector and `isoline_module_serialize()`
  `PRECOMPILED_REFUSED` (`NotCompiledEngine`).
- **The cache** (`isoline_cache_open()`) keeps its key in `<directory>/key/cache.key` and its entries in
  `<directory>/entries/`, siblings, so a sandbox can be granted `entries` without the key. The key is created
  owner-only and refused, never repaired, when others may read it (`CACHE_KEY`, detail `Exposed`, the path as
  its cause). `isoline_module_new_cached()` takes P8's single path: a verified entry loads; a miss compiles once,
  seals, loads what it sealed and stores it. A store the storage refuses is a statistic (`store_failures`),
  never an error; an engine other than the compiled one loads without the cache.
- **No thread, no event loop.** Each operation of the cache is a coroutine driven to its end on the calling
  thread: its file system resumes and blocks on a queue of the cache's own, which the caller drains while it
  holds the cache's lock. One cache serves any number of threads; the lock is held around each lookup and each
  store, not around a compile, so threads that miss at once each compile, and each stores the same entry.
- **Statistics are size first.** `isoline_cache_statistics_t`'s `struct_size` is the caller's: 16 to 4096
  bytes; only whole fields within it are written, and a later minor's fields past this library's are zeroed.

## The upstream examples and a Python binding

- **The wasm-c-api examples** run verbatim from `vendor/wasm-c-api/example/` as `c_api.example.<name>.<engine>`, on
  every engine that runs here (`tests/c/examples/ExampleRows.cmake`). Each is held to a golden written by hand from
  its own source (`tests/c/examples/golden/`): its fixed strings and the values it checks itself. A force-included
  prelude gives the example's `wasm_engine_new()` the row's engine and limits, through the public
  `isoline_engine_new()`; nothing of it is in `isoline_c`. Where Isoline's answer is its own, the golden says so:
  `finalize`'s finalizers run at `wasm_store_delete()`, and its store holds 200002 instances (its row's limit);
  `trap` records the result-count trap its empty results vector earns (an upstream bug, whose fix is not sent
  upstream yet: that waits for the owner's OK). Wasmtime v50 (the pin it shares with the threads oracle) is a second
  reader of five goldens (`scripts/cross-check-wasm-c-api-goldens.py`, run on re-pinning).
- **A Python ctypes binding** (`tests/c/bindings/python/smoke.py`, `c_api.bindings.python`, label `bindings`) is
  what a binding author writes first: the structs by hand, their sizes and the ABI version held to the headers',
  a module run, a trap, an error, keyed options, an interrupt from a Python thread, a finalizer, and a Python
  exception in a callback turned into a trap. It runs on every uninstrumented Linux and macOS build.
- **Isoline's own examples** (`tests/c/examples-isoline/`, `c_api.isoline_example.<name>`), in the upstream
  examples' style and held to hand-written goldens likewise: `component_hello.c` (a component called
  synchronously, its string read), `async_host.c` (an asynchronous host function settled by a worker thread, the
  store's wake callback writing a pipe the main loop polls) and `wasi_command.c` (a `wasi:cli/command` run with a
  standard output callback).
- **The component binding** (`tests/c/bindings/python/smoke_component.py`, `c_api.bindings.python_component`):
  a component called, a record of every kind read back as a Python tree, an asynchronous host function driven from
  asyncio both ways a loop integrates the wake callback (`call_soon_threadsafe`, and `add_reader` on a pipe the
  callback writes), a Python exception in a result producer or a start becoming the call's failure, and a WASI
  command. `c_api.bindings.python_asan` runs it under AddressSanitizer in an address-sanitized build, the
  compiler's shared runtime preloaded into a plain interpreter.

## ABI stability

- `ISOLINE_ABI_VERSION` (`abi.h`) is `(major << 16) | minor`; `isoline_abi_compatible(headerVersion)` holds a
  library to a header: the same major, and before 1.0 the same minor. A release tag freezes the minor; the first
  change after it that adds or changes a symbol or a layout bumps it.
- **Library names** carry the ABI: `libisoline_c.so.0.<minor>`, `libisoline_c.0.<minor>.dylib`,
  `isoline_c-0.<minor>.dll`; from 1.0 the major alone.
- **Symbols.** `src/isoline/c/exported-symbols.txt` lists every function the headers declare (all 293 of
  `wasm.h`'s and every `isoline_` one) and the shared library exports exactly those (`c-exported-symbols`, on ELF,
  Mach-O and PE). On ELF each is versioned: the version script, generated from the list, names every symbol under
  `ISOLINE_C_0.<minor>` (`c-api-version-script`, `abi.symbolVersionsPresent`). Mach-O and PE have no symbol
  versions; there, and for a `dlopen()` or ctypes user everywhere, `isoline_abi_compatible()` is the defence.
- **Layouts.** Every struct a caller allocates or reads has its rows in `src/isoline/c/abi/layout.def`, held to the
  C and the C++ compiler (`layout.rowsMatch`); output structs are size first and only grow; an unknown option key
  or a nonzero reserved byte is refused.
- **The ABI diff** (`scripts/c-abi-diff.sh`, libabigail's `abidw` and `abidiff`) compares the library with a
  baseline. Before 1.0 the layout rows and the export check are the gates and no baseline is checked in; from the
  first 1.0 release candidate (`ISOLINE_C_ABI_GATE=ON`, and always from major 1) `c-abi-diff` holds the library to
  `src/isoline/c/abi/isoline_c.abi`. Its selftest (`c-abi-diff_test.*`) runs wherever libabigail and ELF are.

## Where Isoline departs from wasm.h

- **A wasm_ function takes its `own` arguments, also when it refuses.** `wasm.h` marks an argument the
  callee takes with `own`, and Isoline's `wasm_` functions take it whatever they return: a constructor that
  returns NULL deletes what it was given, so `wasm.h`'s inline helpers, which pass temporaries
  (`wasm_functype_new_1_1(wasm_valtype_new(WASM_I32), wasm_valtype_new(77))`), leak nothing. This holds for
  `wasm_functype_new()` (both vectors and their elements), `wasm_globaltype_new()` (the content),
  `wasm_tabletype_new()` (the element type), `wasm_tagtype_new()` (the function type),
  `wasm_importtype_new()` and `wasm_exporttype_new()` (the names and the extern type), and
  `wasm_<name>_vec_new()` (the elements). The one exception is input the function cannot walk: a vector
  whose size no vector can have, or that has a size and no data, is left untouched, and stays the caller's.
- **An isoline_ function that returns an error leaves its arguments untouched.** They stay the caller's,
  `isoline_tabletype_new()`'s element type included.
- **NULL is an argument like any other.** A type function given NULL where a type is due returns NULL,
  or a value `val.h` names for the case (`ISOLINE_VALKIND_INVALID`, `ISOLINE_EXTERNKIND_INVALID`,
  `ISOLINE_MUTABILITY_INVALID`), never aborts; deleting or copying NULL does nothing.
- **A store ends at `wasm_store_delete()`.** Every handle into it (a memory, a function, an instance, an
  export) is refused afterwards (NULL, 0, false or `ISOLINE_ERROR_STORE_DELETED`), and is deleted as usual;
  the finalizers given with host info run then, once each, in the order they were given. Wasmtime instead
  keeps a store alive while any handle refers into it, and runs its finalizers with the last owner. A handle
  used after its own `_delete`, and a borrowed pointer used past its window, remain undefined.
- **Host info is per object, kept by its store.** Copies of a store's handle share it; a module's host info
  belongs to each `wasm_module_t` (a copy has its own). A finalizer given where nothing can keep it (a NULL
  handle, a deleted store) runs at once.
- **`wasm_instance_new()` reports a refusal as a trap.** `wasm.h` has no other channel: an import of the
  wrong type, a limit or a foreign store gives NULL and a trap whose message names it;
  `isoline_instance_new()` gives the error itself. A NULL extern in the imports is an import with nothing
  given for it (`UNKNOWN_IMPORT`).
- **A type no module could declare is refused.** `wasm.h` leaves validation open; Isoline's constructors
  return NULL for an unknown kind (`wasm_valtype_new()`) or mutability (`wasm_globaltype_new()`), a table
  whose elements are no reference type (`wasm_tabletype_new()`), limits whose minimum is above their maximum
  or whose sizes pass what the address type reaches (`wasm_tabletype_new()`, `wasm_memorytype_new()`), a tag
  whose function type has results (`wasm_tagtype_new()`), a function type of a vector holding NULL
  (`wasm_functype_new()`), and an import or export of a NULL or unwalkable name or a NULL type
  (`wasm_importtype_new()`, `wasm_exporttype_new()`). A C value without a row in the library's tables is
  refused, never cast to an enumeration it may not name.

## Divergences from Wasmtime

Wasmtime is the reference user of `wasm.h` at this revision, and a program moving between the two meets these
differences; the departures from `wasm.h`'s own text are in the section above.

- **No `wasm.h` function aborts.** Wasmtime v48 aborts on every `wasm_*_same()`, `wasm_*_set_host_info*()` and
  `wasm_*_as_ref()` of its externs, and has no `wasm_foreign_new()`,
  `wasm_instance_set_host_info_with_finalizer()` or `wasm_frame_instance()`; a v128 argument to
  `wasm_func_call()` aborts it. Isoline implements all 293 functions, and refuses what it cannot do as a value:
  NULL, `false`, a trap, or an `isoline_error_t`.
- **A store ends when it is deleted.** Every Wasmtime `wasm.h` object holds a reference to its store, so
  `wasm_store_delete()` with live handles keeps the store alive, and its finalizers run with the last owner. An
  Isoline store ends at `wasm_store_delete()`: later use of its handles is refused, and its finalizers run then.
- **Foreign objects live as long as their store**, capped by `ISOLINE_LIMIT_FOREIGN_OBJECTS`; Wasmtime collects
  externrefs no one holds.
- **No backtraces.** `wasm_trap_origin()` gives NULL and `wasm_trap_trace()` an empty vector; a trap's code, failure
  and message (`isoline_trap_code()`, `isoline_trap_failure()`) say what happened.
- **Value kinds of Isoline's own** for v128, exnref and GC's any hierarchy (*Value kinds*, below); Wasmtime's
  `wasm.h` has none, and its own values are `wasmtime_val_t`.
- **Limits by default.** `wasm_engine_new()` gives the published limits (10,000 instances a store, among others),
  where Wasmtime's stores are unlimited until a limiter is set; `isoline_engine_options_set_limit()` raises them.
- **Serialized modules are sealed.** `wasm_module_serialize()` seals under the engine's key and
  `wasm_module_deserialize()` verifies before it decodes, so untrusted bytes are refused, not run; Wasmtime's
  serialized modules are trusted input. Neither runtime reads the other's.

### Bindings written for Wasmtime

Wasmtime's own bindings use `wasm.h` for its types, the engine and its configuration, and traps, and Wasmtime's
`wasmtime_` API for everything that runs: stores and their contexts, modules, instances, functions, values, memories,
globals, tables, linkers and WASI. Counted from their sources (`ffi.`, `C.` and `extern` call sites of each
repository's default branch, December 2026):

| Binding | `wasm_` functions | of them in Isoline | `wasmtime_` core functions (configuration) | `wasmtime_` component | `wasi_` |
|---|---|---|---|---|---|
| wasmtime-py (`3cb3f15`) | 54 | 54 | 141 (43) | 106 | 15 |
| wasmtime-go (`e52a490`) | 52 | 52 | 105 (34) | 22 | 13 |
| wasmtime-dotnet (`9312949`) | 40 | 40 | 147 (60) | 33 | 14 |

So none of the three runs on `wasm.h` alone. Their type layer, every `wasm_` function they call, ports unchanged.
Their runtime layer does not: each builds on `wasmtime_store_t` and `wasmtime_context_t`, by-value handles
(`wasmtime_func_t`, `wasmtime_extern_t`) and `wasmtime_val_t`, which have no `wasm.h` counterpart with the same
shape, so a port rewrites it over `wasm.h`'s owned handles and `isoline_val_t`. That is most of each binding; it
is mechanical (Wasmtime's own `wasm.h` implementation maps one onto the other), but it is a port, not a relink.
Their configuration (`wasmtime_config_*`, `wasmtime_pooling_*`) maps onto `isoline_engine_options_*` where Isoline
has the knob; fuel and epochs onto `ISOLINE_LIMIT_STEPS` and the interrupt handle; their linker has no Isoline
counterpart, and their component and WASI functions wait for the C API's second part (P17b).

## Names

`isoline_` names are spelled out (`isoline_interrupt_handle_t`, never `isoline_intr_t`), with one exception:
an `isoline_` function that extends a `wasm.h` family keeps that family's spelling, so that it sits beside
the `wasm_` functions it extends. The spellings so taken from `wasm.h`:

| Spelling | `wasm.h` family | Isoline's functions so far |
|---|---|---|
| `valtype` | `wasm_valtype_*` | `isoline_valtype_nullability`, `_heap`, `_concrete_index` |
| `memorytype` | `wasm_memorytype_*` | `isoline_memorytype_new`, `_limits64`, `_page_size_log2`, `_address_bits` |
| `tabletype` | `wasm_tabletype_*` | `isoline_tabletype_new`, `_limits64`, `_address_bits` |
| `externtype` | `wasm_externtype_*` | none yet |
| `global` | `wasm_global_*` | `isoline_global_new`, `_get`, `_set` |
| `table` | `wasm_table_*` | `isoline_table_grow`, `_size` |
| `memory` | `wasm_memory_*` | `isoline_memory_grow`, `_size_pages` |
| `func` | `wasm_func_*` | `isoline_func_new`, `_call` |
| `val` | `wasm_val_*` | `isoline_val_t`, `isoline_val_delete` |
| `ref` | `wasm_ref_*` | `isoline_ref_heap`, `_i31_new`, `_i31_value` |
| `foreign` | `wasm_foreign_*` | `isoline_foreign_new` |

## Value kinds

`wasm_valkind_t` names i32, i64, f32 and f64 (0–3), externref and funcref (128, 129), and nothing for
v128 or exnref. `wasm.h` reads a kind below 128 as a number (`wasm_valkind_is_num()`) and every other as a
reference (`wasm_valkind_is_ref()`). Isoline numbers the two it adds on the side of 128 those tests read
right, until upstream numbers them:

| Kind | Value | Origin |
|---|---|---|
| `WASM_I32` … `WASM_F64` | 0–3 | wasm.h |
| `WASM_EXTERNREF`, `WASM_FUNCREF` | 128, 129 | wasm.h |
| `ISOLINE_VALKIND_V128` | `0x7B` | Isoline: v128's byte in the binary format, a number to `wasm_valkind_is_num()` |
| `ISOLINE_VALKIND_EXNREF` | `0xF1` | Isoline: from the range `0xF0`–`0xFF` it keeps for itself, a reference |
| `ISOLINE_VALKIND_ANYREF` | `0xF2` | Isoline: from the same range, a reference: every heap of GC's any hierarchy |
| `ISOLINE_VALKIND_INVALID` | `0xFF` | Isoline: what `wasm_valtype_kind(NULL)` gives; no type has it |

`ISOLINE_VALKIND_INVALID` is `0xFF`, which `wasm_valkind_is_ref()` reports as a reference: test a kind for
it before asking `wasm.h`. `isoline_valtype_heap()` is the reliable test of a type
(`ISOLINE_HEAP_NOT_REFERENCE` for numbers and vectors).

GC's heaps (`ISOLINE_HEAP_ANY`, `_EQ`, `_I31`, `_STRUCT`, `_ARRAY`, `_NONE`) are of the any hierarchy, whose
kind is `ISOLINE_VALKIND_ANYREF`; every type constructor takes them. (`ISOLINE_INVALID_TYPE_GARBAGE_COLLECTION_HEAP`,
which refused them before their values crossed the C API, is no longer given; its number stays.)

No `wasm_` function makes a `wasm_val_t` of kind `ISOLINE_VALKIND_V128`: `wasm_val_t` has no 16-byte member
to hold one. `isoline_val_t` has (`of.v128`, the vector's bytes lowest lane byte first, as memory holds them),
and its seven `reserved` bytes must be zero.

The numbering is to be coordinated upstream (an issue on WebAssembly/wasm-c-api proposing kinds for v128
and exnref, drafted and not yet filed); until a number is agreed there, Isoline's stay where they are.

A reference type's kind names its hierarchy: `(ref func)`, `nullfuncref` and a module's `(ref $t)` all
report `WASM_FUNCREF`. `isoline_valtype_heap()`, `isoline_valtype_nullability()` and
`isoline_valtype_concrete_index()` tell them apart. `wasm_valtype_new()` makes the nullable abstract
references only.

## References

A value of a reference kind owns the `wasm_ref_t` it holds (NULL is the null of its type's hierarchy):
`wasm_val_delete()` deletes it, `wasm_val_copy()` copies it, a new handle to the same object. What a reference
may be, and what it is to the store:

| Reference | Made by | Kind | Same (`wasm_ref_same()`) | Host info |
|---|---|---|---|---|
| a function (`wasm_func_t`) | `wasm_func_new()`, an export, a funcref the guest gives | `WASM_FUNCREF` | the same function of the same store | the store's, shared by copies |
| a foreign object (`wasm_foreign_t`) | `wasm_foreign_new()`, `isoline_foreign_new()`, an externref the guest gives back | `WASM_EXTERNREF` | the same slot of the same store | the store's, shared by copies |
| an exception | the guest | `ISOLINE_VALKIND_EXNREF` | the same exception | the reference's, shared by copies |
| an i31 | `isoline_ref_i31_new()`, the guest | `ISOLINE_VALKIND_ANYREF` | the same value, in any store | the reference's, shared by copies |
| a struct or an array | the guest | `ISOLINE_VALKIND_ANYREF` (`WASM_EXTERNREF` once externalized) | the same object, as `ref.eq` finds it | the reference's, shared by copies |

- **Foreign objects** live as long as their store, whatever handles to them are deleted: an externref's
  address is the object's slot, never reused. A store holds at most `ISOLINE_LIMIT_FOREIGN_OBJECTS` of them
  (1,000,000 by default), checked before anything is allocated; `isoline_store_used()` counts them. Their
  finalizers run at `wasm_store_delete()`, with every other host info, in the order it was given, so foreign
  objects made with `isoline_foreign_new()` are finalized in slot order.
- **GC objects** move when the store collects, so a C reference to one holds what the C++ API calls an owned
  root (`docs/embedding.md`, *Garbage collection*): the object lives while the reference or a copy of it does,
  and each reference taken to an object (not each copy) is charged against `ISOLINE_LIMIT_HOST_ROOTS`; a value
  that would need one more is refused with `ISOLINE_ERROR_LIMIT_EXCEEDED`. The C layer opens a root scope
  around each entry that reads values, so nothing it reads stays rooted past the entry but what a C
  reference holds. Making and reading structs and arrays from C is not in this release.
- **Another store's reference is refused** wherever a store takes a value (`ISOLINE_ERROR_VALUE_MISMATCH`,
  or NULL, false or a trap from a `wasm_` function), never taken for an object of the store at the same
  address; a reference of a deleted store is another store's. A reference no value may hold (a trap, a
  module, an instance, a global, table or memory) is refused the same way.

## Calls and traps

A call is refused before the guest runs, or it runs and returns or ends abruptly. `isoline_func_call()`
reports a refusal as an error (`VALUE_MISMATCH` for an argument not of its type or of another store,
`INVALID_ARGUMENT` for a count not the type's, `UNSUPPORTED_VALUE`, `FOREIGN_STORE`, `STORE_DELETED`) and an
abrupt end as a trap; with no trap to take, as an error of code `CALL` holding it (`isoline_error_trap()`). A
call that returned and could not hand a result over is `RESULT_UNAVAILABLE`, its cause saying why (a GC result
past `ISOLINE_LIMIT_HOST_ROOTS` is `LIMIT_EXCEEDED`): the guest ran, and the results are untouched.
`wasm_func_call()` has only traps: a refusal, and a result it cannot hand over, is a trap of failure
`ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH` whose message says why (`"store deleted"` for a deleted store; a v128
argument, which `wasm_val_t` cannot hold, says to use `isoline_func_call()`, where Wasmtime aborts).

| Failure (`isoline_trap_failure()`) | How the call ended | `isoline_trap_code()` |
|---|---|---|
| `ISOLINE_CALL_FAILURE_TRAP` | the guest trapped, or a host function returned a host trap | its code; a host trap's subject is the embedder's own |
| `ISOLINE_CALL_FAILURE_INTERRUPTED` | the store's interrupt stopped it | `ISOLINE_TRAP_INTERRUPTED` |
| `ISOLINE_CALL_FAILURE_HOST_FAILURE` | a host function returned a trap of `wasm_trap_new()`, or results not of its type | none |
| `ISOLINE_CALL_FAILURE_UNCAUGHT_EXCEPTION` | the guest threw an exception nothing caught (`isoline_trap_exception()`) | none |
| `ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH` | refused before the guest ran, or a result it returned not handed over (`wasm_` functions only) | none |
| `ISOLINE_CALL_FAILURE_LOCKED_DOWN` | a component call refused before its guest ran: an earlier failure locked its store down | none |
| `ISOLINE_CALL_FAILURE_CANCELLED` | a component call that resolved cancelled, as its caller asked | none |
| `ISOLINE_CALL_FAILURE_STORE_DELETED` | a component call whose store was deleted before it resolved | none |

- **A host function's trap comes back by identity.** The trap a callback returns is handed to whoever called
  into the guest as the same object, its message intact, however deeply the callback ran. A nested call's
  trap stays with the nested caller (the callback that made the call) unless that callback returns it.
- **A component host function's error comes back by its message.** A callback bound to a WIT interface
  (`isoline_component_interface_bind_func()`) returns an `isoline_error_t`; the library takes it, the call ends
  with an `ISOLINE_CALL_FAILURE_HOST_FAILURE` trap whose message ends with the error's, and the store locks down.
  Its arguments and its results builder are lent for the callback; the call finishes the results.
- **`isoline_trap_refused_growth()`** names the first `memory.grow` and `table.grow` the call was refused, which
  may be why the guest gave up.
- **Results.** A callback's results start of their kinds and zero (a null reference) until it writes them; one
  of another kind ends the call as a host failure. Its arguments are borrowed for the call; a reference it
  writes as a result passes to the library.
- **Finalizers.** The environment of `wasm_func_new_with_env()` and the context of `isoline_func_new()` are
  finalized once: when the store is deleted, or at once when no function is made.
- **Binding authors.** A callback must return: it must not unwind or `longjmp` through Isoline (a C++ throw,
  Lua's `lua_error`, a Rust panic). Python's ctypes turns an exception in a callback into a NULL return, which
  reads as success: wrap callbacks so they return a trap.

### Re-entrancy

What a host function, or a finalizer, may call on the store it runs in, on the store's thread
(`src/isoline/c/detail/ReentrancyRows.hpp`, walked row by row by `tests/c/reentrancy_test.c`):

<!-- c-api-reentrancy-docs: begin (generated by scripts/c-api-reentrancy-docs.py; do not edit) -->

| Call, on the store being driven | Outcome |
|---|---|
| `wasm_func_call`, `isoline_func_call`, `isoline_caller_invoke` | allowed: a nested invocation, charged against `ISOLINE_LIMIT_NESTED_INVOCATIONS` |
| global, table and memory accessors, `*_type`, host info, `wasm_ref_*`, `wasm_foreign_new` | allowed |
| `wasm_memory_grow`, `wasm_table_grow`, `isoline_*_grow` | allowed: every engine sees the grown memory when the callback returns |
| `wasm_store_delete` | deferred: to the end of the outermost call into the store; every later call on the store is refused (`STORE_DELETED`) |
| `*_delete` of a handle, `wasm_engine_delete`, `wasm_module_delete` | allowed |
| `wasm_instance_new`, `wasm_func_new*`, `wasm_{memory,table,global}_new`, `isoline_instance_new`, `isoline_func_new` | refused: `REENTRANT_CALL`, or NULL (and a trap from `wasm_instance_new()`), so that no store grows under an activation |
| `isoline_interrupt_handle_*` | allowed |
| calls on another store | allowed: an independent unit |
| `isoline_component_store_tick`, `isoline_component_store_run_until` | refused: `REENTRANT_CALL`: only the outermost caller runs a component store's loop |
| `isoline_component_func_call_async`, `isoline_call_cancel`, `isoline_call_state`, `isoline_call_take_results`, `isoline_call_delete` | allowed: a call started inside runs on in the outer loop |
| `isoline_component_store_delete` | deferred: to the end of the outermost entry into the store; its calls end FAILED, and every later call on the store is refused (`STORE_DELETED`) |
| `isoline_component_func_call` | allowed: a synchronous call into the store (P12 D12): the component model's may-enter rule decides, a trap if not |
| `isoline_component_instantiate` on the same store | refused: `REENTRANT_CALL`, so that no store grows under a call |
| `isoline_host_completion_resolve`, `_fail`, `_cancelled`, `_on_cancel`, `_copy`, `_release` | allowed: a settlement is delivered in a later turn, or before the call returns when made during its start |
| value builders and readers, `isoline_stream_destination_*`, `isoline_stream_source_*`, `isoline_stream_waker_*` | allowed |
| any call on a component store from a callback its teardown runs | refused: `STORE_DELETED`: the store is gone for every handle into it |
| `isoline_wasi_host_run_until`, `isoline_component_store_new_wasi`, from a callback the WASI host's loop runs | refused: `REENTRANT_CALL`; from another thread while one drives the host, every call into its stores too |

<!-- c-api-reentrancy-docs: end -->

A finalizer that a store's deletion runs finds the store gone: any call on it is refused (`STORE_DELETED`).

## Threads

Isoline installs no signal handler and keeps no thread-local state, and creates no thread but a WASI host's
blocking pool (*WASI*, below), which an embedder may replace with its own executor: every other call runs on the
caller's thread. What may be shared (`tests/c/threads_test.c` and `tests/c/signal_test.c`, label `threading`):

| Object | Used from |
|---|---|
| `wasm_engine_t`, `wasm_shared_module_t`, `isoline_error_t`, `isoline_cache_t` | any thread, at once |
| `wasm_module_t` | read from any thread; its host info is its holder's, not synchronised |
| a store and every handle into it (`wasm_func_t`, `wasm_memory_t`, an instance, a trap, a reference) | one thread at a time: a unit, which may move between threads |
| `isoline_interrupt_handle_t` | any thread, and a signal handler: `isoline_interrupt_handle_interrupt()` is wait-free, lock-free and async-signal-safe, the one call allowed while the store runs on another thread; the handle outlives its store |

- **Callbacks** run on the thread that called into the store; the finalizers a store holds run on the thread that
  deletes it (or, when a callback deleted it, on the thread whose outermost call into it returns).
- **A store fits the thread that makes it.** Each Wasm -> host -> Wasm nesting takes the creating thread's
  stack, and threads differ: macOS gives a thread `pthread_create()` makes 512 KiB, Windows a main thread 1 MiB,
  which the default 100 nestings of the reference and interpreter engines do not fit. `wasm_store_new()`, and
  `isoline_store_new()` unless told otherwise, lower `ISOLINE_LIMIT_NESTED_INVOCATIONS` to as many as the
  creating thread's stack holds once 64 KiB is set aside for the embedder's own frames
  (`ISOLINE_STACK_FIT_THREAD`), so a store is made on any thread whose stack holds one nesting;
  `isoline_store_limit()` reads how many it took, and fewer only make a deep recursion trap sooner
  (`ISOLINE_TRAP_CALL_STACK_EXHAUSTED`). `isoline_store_options_set_stack_fit(options,
  ISOLINE_STACK_FIT_AS_GIVEN)` keeps the limit as given and refuses a thread that cannot hold it
  (`ISOLINE_ERROR_INVALID_ARGUMENT`). The fit is the creating thread's (`tests/c/threads_test.c`,
  `storeOnASmallStack`).
- **Sharing a module** across stores of other threads: `wasm_module_share()` on the loading thread, and
  `wasm_module_obtain()` into each store; a store of another engine identity gets NULL
  (`isoline_module_obtain()`: `ENGINE_MISMATCH`).
- **Thread preparation.** `isoline_engine_prepare_thread()` gives the engine's preparation of a thread, which the
  caller keeps while the thread runs the engine's code. The C API's engines check bounds explicitly and need none:
  their preparation is empty, and nothing checks it. Guard-page engines, which would, are a later option key.
- **The AOT cache** (`isoline_cache_t`) serialises its operations internally and drives each on the calling
  thread, so any number of threads share one cache (*Serialized modules and the AOT cache*, above).

### A component store's loop

Every component store runs its own loop (`async.h`). `isoline_component_func_call_async()` starts a call and
returns an `isoline_call_t`; `isoline_component_store_tick()` runs one turn and never waits;
`isoline_component_store_run_until(store, call, timeout, &outcome)` runs until the call resolves, parking on the
store's waiter while it awaits the host, for at most the timeout (`ISOLINE_RUN_TIMED_OUT` is an outcome, not an
error). Both run on the store's thread, and are refused from inside the store (`REENTRANT_CALL`).

The store's wake callback (`isoline_component_store_options_set_wake_callback()`) is how an event loop learns
that a store has work without polling: a host completion, from any thread, calls it. It is a hint, may come
spuriously and on any thread, and must not block or call into Isoline; its finalizer runs once the options and
every store made with them are gone, after the last wake. The interrupt never calls it: it ends a `run_until`
park itself, and the call fails `INTERRUPTED`.

Two worked integrations run as tests. An asyncio loop's wake callback calls `loop.call_soon_threadsafe(drive)`, or
writes a byte to a non-blocking pipe the loop watches with `loop.add_reader()`, and the drive runs
`isoline_component_store_run_until(store, call, 0, &outcome)` on the loop's thread
(`tests/c/bindings/python/smoke_component.py`, `asyncioCallSoonThreadsafe` and `asyncioAddReader`). A poll, epoll or
kqueue loop does the same with a pipe or an eventfd beside its other descriptors (`tests/c/examples-isoline/async_host.c`,
which waits with `poll()`, or `WaitForSingleObject()` on an event on Windows).

## Components

A component (`isoline_component_new()`) is loaded by an engine with options set key by key: the gated features
it may use (`ISOLINE_COMPONENT_FEATURE_*`) and its caps (`ISOLINE_COMPONENT_LIMIT_*`), each a row over the
component model's own tables, and optionally an AOT cache its core modules are compiled through. It is decoded and
validated whole before a core module is loaded; a refusal is `COMPONENT_DECODE`, `COMPONENT_VALIDATION` or
`CORE_MODULE_LOAD` (which names the module by its ordinal and carries its loader's refusal as its cause). A
component is immutable: any thread may read it, and any store of an engine of its identity instantiate it.

- **Stores, instances, functions.** `isoline_component_store_new()` takes keyed caps and, from `async.h`, a wake
  callback. As with core stores, every handle into a store (instance, function, call, value builder) is weak: once
  the store is deleted a handle is refused (`STORE_DELETED`); a store deleted from inside one of its callbacks ends
  when its outermost entry returns. `isoline_component_instantiate()` refuses an import nothing satisfies
  (`UNSATISFIED_IMPORT`, naming it), one of another type (`IMPORT_TYPE_MISMATCH`), an instance of another store
  (`FOREIGN_INSTANCE`), and a trap during instantiation (`INSTANTIATION_FAILURE`).
- **Calls.** `isoline_component_func_arguments()` gives a builder for one function's parameters;
  `isoline_component_func_call()` lends the arguments and returns the results as owned values. Arguments built for
  another function are `VALUE_TYPE_MISMATCH` before anything runs. An async export called synchronously runs the
  store's loop inside the call, and traps "deadlock detected" when nothing can progress. A trap locks the store
  down: later calls fail `LOCKED_DOWN`.
- **Values.** A builder takes one step per value in pre-order (`_scalar`, `_string`, `_begin`/`_end`, `_resource`,
  then `_finish`), each checked against the type its position expects; a refused step spends the builder. Counts
  are charged against the store's value budget before anything is allocated (`VALUE_BUDGET_EXCEEDED`). A reader
  walks `isoline_component_value_t` positions (`_kind`, `_scalar_bits`, `_string_utf8`, `_child_count`,
  `_first_child`, `_next_sibling`, `_case_index`, `_flag_bits`, `_resource`), each O(1) and bounds-checked: a
  position of other values reads what lies there or is refused, never out of bounds. Nothing recurses, so a value
  nested 10⁵ deep reads in constant stack.

### WIT host interfaces

The unit a C host defines is one interface of a WIT package document it supplies
(`isoline_component_interface_new(wit, ..., "local:host/api", ...)`), resolved alone: an external `use` is refused,
and a WIT error is `WIT` with its position in the host's own text (`isoline_error_source_position()`). Each function
is bound by its name in the interface (`add`, `[method]counter.get`) to a synchronous callback
(`isoline_component_interface_bind_func()`) or an asynchronous start (`_bind_async_func()`, below), and each
resource to an `isoline_component_resource_type_t` whose destroy callback runs once per resource dropped.
`isoline_component_linker_define_interface()` refuses an unbound function or resource (`WIT`, naming it) before it
defines anything, so the handles a guest passes are checked against the host's own resource types. A callback's
error reaches the caller by its message: the call fails `HOST_FAILURE` and the store locks down. Contexts are
finalized once the interface and every linker and store that defined it are gone.

## Asynchronous calls, host functions and streams

The store's loop, its wake callback and the event-loop patterns are *A component store's loop*, above.

- **Calls.** An `isoline_call_t` (`isoline_component_func_call_async()`) is `RUNNING`, `RETURNED`, `CANCELLED` or
  `FAILED` (`isoline_call_state()`). There is no completion callback: after a wake the embedder runs the store and
  reads the state. `isoline_call_take_results()` hands the results (or the trap) over once;
  `isoline_call_cancel()` asks the callee to cancel, on the store's thread; `isoline_call_delete()` lets the call
  go, and it runs on. Failures of `tick`, `run_until` and `cancel` come back as an error of code `CALL` holding the
  trap.
- **Asynchronous host functions.** A start callback (`isoline_component_interface_bind_async_func()`) receives one
  reference to an `isoline_host_completion_t`, counted (`_copy`, `_release`, any thread) and weak to its store. It
  settles the call once, from any thread: `isoline_host_completion_resolve()` with a result producer, which runs on
  the store's thread with a lent value builder (once, or never when the call ended first: its finalizer runs either
  way); `_fail(embedder_code)`, which fails the call `HOST_FAILURE`; or `_cancelled()` after a cancel request, which
  `_on_cancel()` reports. A second settlement is `INVALID_ARGUMENT`, except after a cancel request, where the first
  wins. A completion whose last reference goes unsettled is abandoned, as in C++: its call never resolves and no
  longer counts as outstanding, so a guest that only it could wake deadlocks rather than waiting for ever. After the
  store is gone every settlement does nothing and returns NULL.
- **Streams and futures** of bytes. A C producer (`isoline_component_value_builder_stream()`) serves a guest's reads
  through a lent destination, a C consumer (`isoline_component_value_stream_consume()`) a guest's writes through a
  lent source, on the store's thread and only inside the callback. Each answers `ISOLINE_STREAM_COMPLETED`,
  `PENDING`, `DROPPED` or `CANCELLED`; one that answers `PENDING` keeps a copy of the lent
  `isoline_stream_waker_t`, woken from any thread (after the store too, where it does nothing). Backpressure is the
  pull model's: a producer is asked only for what a guest's read takes. Futures (`isoline_component_value_builder_future()`,
  `isoline_component_value_future_consume()`) carry one `list<u8>` the same way.

Callbacks of every kind (synchronous host functions, starts, result producers, cancel callbacks, resource destroys,
stream producers and consumers, WASI's standard streams) run on the thread driving the store, inside
`isoline_component_store_tick()`, `_run_until()`, `isoline_component_func_call()`, `isoline_wasi_host_run_until()`,
`isoline_wasi_run_command()`, or a host call one of them made. Only the wake callback and a blocking executor's
submit run on any thread, and they must not call in. What a callback may call on its own store is the table of
*Re-entrancy*, above.

## WASI

`wasi.h` hosts WASI 0.3. A WASI host (`isoline_wasi_host_new(options, &host)`) owns its event loop, the pool its
blocking calls run on, and the native services (file system, clocks, random sources, standard streams, network). It
defines WASI's interfaces on a linker (`isoline_wasi_host_define()`; `wasi:http`'s types and client with
`isoline_wasi_host_define_http()`) and serves stores made for it, each with its own grants
(`isoline_component_store_new_wasi()`). A linker that holds a host's WASI instantiates only in that host's stores:
a plain store, or one of another host, is refused (`WASI_SETUP`), as its guest's WASI calls would find no context
of that host.

- **Grants are capabilities** (`isoline_wasi_grants_*`). A guest gets its arguments, standard streams, clocks and
  randomness, and nothing else it is not given: environment variables, directories (`_add_directory(grants,
  host_path, ..., guest_path, ..., ISOLINE_DIRECTORY_READ_ONLY)`, opened when the store is made: one that does not
  open is `WASI_SETUP`) and an initial working directory are appended one by one, UTF-8 checked. A guest reaches
  nothing outside a granted directory, by `..`, absolute paths or symbolic links, for reading or for creating
  (`wasi.preopenEscapeRefused`).
- **Options** (`isoline_wasi_options_*`) are keyed: a cap per `WasiLimits` member (`ISOLINE_WASI_LIMIT_*`), the
  blocking pool's threads (`ISOLINE_WASI_LIMIT_BLOCKING_THREADS`, 2 by default and at least), a mode per standard
  stream (`ISOLINE_STDIO_NULL` by default, `_INHERIT`, `_CALLBACK`), and the network (below). A read callback that
  has nothing answers `ISOLINE_STDIO_READ_WOULD_BLOCK` and must not block; the guest's read waits until
  `isoline_wasi_host_input_ready()`, from any thread.
- **Blocking work.** By default a host's blocking calls (file system, standard input) run on a pool of the library's
  threads. `isoline_wasi_options_set_blocking_executor(options, submit, context, finalizer)` replaces the pool with
  the embedder's: `submit` is handed each `isoline_blocking_work_t` on any thread, and the embedder runs it once with
  `isoline_blocking_work_run()` on a thread of its own, never on the store's while the store is driven. The library
  then makes no thread. As a host ends it waits for the work running then; work run after it is gone does nothing.
- **Driving.** A WASI store is driven on its host's loop: `isoline_wasi_host_run_until(host, store, call, timeout,
  &outcome)` turns the host's loop and the store's in turn, waking when either has work, and
  `isoline_component_store_run_until()` refuses a WASI store (`WASI_SETUP`). An interrupt ends the drive within
  10 ms. While one thread drives a host, every call into its stores from another is `REENTRANT_CALL`.
- **Commands.** `isoline_wasi_run_command(host, store, instance, timeout, &outcome, &trap)` runs an instance's
  `wasi:cli/run@0.3.2#run` (`NOT_A_COMMAND` when it exports none) and writes a size-first
  `isoline_command_outcome_t`: `RETURNED` (`ok` 0, `err` 1), `EXIT_REQUESTED` (the guest's code), `TRAPPED` (134,
  the trap in `out_trap`), `HOST_FAILURE`, `NO_RESULT` and `STUCK` (1, as `isoline run` exits), or `TIMED_OUT`. Ten of the pinned wasi-testsuite's
  commands run through it alone (`isoline_c_test.testsuiteSubset`, label `wasi-suite`).
- **The network** denies everything by default. `isoline_wasi_options_add_network_rule(options,
  ISOLINE_NETWORK_CONNECT, "10.0.0.0/8:80-443", ...)` admits one operation (`CONNECT`, `BIND`, `LISTEN`: a rule for
  one never admits another) on an address and port range; `_add_lookup()` admits names (IDNA-mapped, `*.SUFFIX`,
  `*`). A rule that does not parse is `NETWORK_RULE`. Every connect, bind, listen and lookup of the host's guests,
  and every dial of `wasi:http`'s client, passes them.
- **TLS trust** for outgoing HTTPS (`isoline_wasi_options_set_tls_trust()`): the system's store (the default), none
  (HTTPS is a `configuration-error`), or a PEM bundle, read when the host is made (one that cannot be read is
  `WASI_SETUP`, never an unverified connection). Verification cannot be turned off; a build without TLS refuses
  `SYSTEM` and `FILE`. Serving `wasi:http` from C is a later release.

## What the C layer costs

Each entry into a store takes its context (a `weak_ptr` lock, held for the whole call), an entry guard, a root scope
where values are read, and converts every value both ways. `isoline-benchmark-c-calls` (`benchmarks/CApiCalls.cpp`,
built with `ISOLINE_BENCHMARKS`) times it against the C++ API on one guest, `(func (result i32) i32.const 1)` and a
mutable i32 global, on the interpreter: the median of five runs of 10⁶ operations each, after a warm-up.

| Operation | ns each | over the C++ API |
|---|---|---|
| `Instance::call()` (C++, value spans) | 32 | |
| `wasm_func_call()` | 86 | +54 |
| `isoline_func_call()` | 91 | +59 |
| `Store::globalValue()` (C++) | 5.2 | |
| `wasm_global_get()` | 26.5 | +21 |

Measured on an Apple M1 Max (macOS, Apple Clang, Release, the load below 4) on 2026-12-22, three runs within 3%. The
numbers are recorded, not a target: a call that does any work in the guest dwarfs them, and a C++ embedder that
needs the last nanoseconds has the C++ API's typed calls. Run one row alone (`--row c-wasm-func-call`) under a
counter tool, such as callgrind on Linux, for instruction counts.

## Limits

`wasm_limits_t` holds 32-bit sizes. For a memory or table whose sizes need more (memory64, table64),
`wasm_memorytype_limits()` and `wasm_tabletype_limits()` report each size past `UINT32_MAX` as
`wasm_limits_max_default`, which `wasm.h` also uses for "no maximum"; the clamp goes one way only.
`isoline_memorytype_limits64()` and `isoline_tabletype_limits64()` give the sizes exactly, in an
`isoline_limits64_t`, and `isoline_memorytype_new()` and `isoline_tabletype_new()` make types of any
address width and, for memories, either page size custom-page-sizes admits (64 KiB or 1 byte).

`isoline_limits64_t` is size first: the caller sets `struct_size = sizeof(isoline_limits64_t)` of the
header it was built with. The library accepts any `struct_size` from 32, the size the struct was first
published with, up to 4096, and refuses every other with `ISOLINE_ERROR_INVALID_ARGUMENT`. It reads and
writes only the fields that fit in `struct_size`: a caller built against an older, smaller struct gets the
prefix it knows, and nothing past `struct_size` is written. Read as input, a nonzero `reserved` byte, a
nonzero `maximum` without `ISOLINE_MAXIMUM_GIVEN`, and, in a struct larger than the library's, a nonzero
byte past its fields (a later minor's field it does not know) are `ISOLINE_ERROR_INVALID_ARGUMENT`. Written
as output, every byte past the library's fields, up to `struct_size`, is zeroed.

A size-first struct is otherwise an output's shape. `isoline_memorytype_new()` and `isoline_tabletype_new()`
take one as input, because `wasm.h`'s `wasm_limits_t` cannot hold 64-bit limits; the same prefix rule holds
for them.

## Errors

A fallible `isoline_` function returns an `isoline_error_t*`, NULL on success. An error has a code, which
says what failed, and a detail, which says why: a number from its code's family of details, 0 when its
code has none or the family names no cause. Codes and details are stable: a new one is appended, and none
is renumbered. `error.h` names the codes, and the details of a refused type
(`ISOLINE_INVALID_TYPE_PAGE_SIZE` is 2, `ISOLINE_INVALID_TYPE_NON_REFERENCE_ELEMENT` is 4); the tables below
give every value.

The detail of a limit is not a limit key of `engine.h`, though many of the numbers agree: `InstanceBytes` is detail 17,
and its key `ISOLINE_LIMIT_INSTANCE_BYTES` is 18. `isoline_error_limit()` gives the key.

<!-- c-api-error-docs: begin (generated by scripts/c-api-error-docs.py; do not edit) -->

| Code | Value | Meaning | Detail |
|---|---|---|---|
| `ISOLINE_ERROR_INVALID_ARGUMENT` | 1 | An argument is not one the function accepts. | [InvalidTypeReason](#details-invalidtypereason) |
| `ISOLINE_ERROR_HOST_MEMORY_EXHAUSTED` | 2 | The host ran out of memory. | always 0 |
| `ISOLINE_ERROR_UNKNOWN_OPTION` | 3 | An option key the library does not know. | always 0 |
| `ISOLINE_ERROR_UNMET_FEATURE_PREREQUISITE` | 4 | A feature enabled without one it needs. | always 0 |
| `ISOLINE_ERROR_ENGINE_UNAVAILABLE` | 5 | No engine of the kind asked for is available. | [EngineUnavailableReason](#details-engineunavailablereason) |
| `ISOLINE_ERROR_MODULE_TOO_LARGE` | 6 | A module past the engine's size limit. | always 0 |
| `ISOLINE_ERROR_DECODE` | 7 | A module that is malformed. | [DecodeErrorCode](#details-decodeerrorcode) |
| `ISOLINE_ERROR_VALIDATION` | 8 | A module that is invalid, or valid but of a proposal not run yet (UnsupportedProposal). | [ValidationErrorCode](#details-validationerrorcode) |
| `ISOLINE_ERROR_COMPILE_LIMIT_EXCEEDED` | 9 | A module past what the engine compiles. | always 0 |
| `ISOLINE_ERROR_ENGINE_MISMATCH` | 10 | A module loaded by an engine of another identity. | always 0 |
| `ISOLINE_ERROR_FOREIGN_STORE` | 11 | An entity or a handle of another store. | always 0 |
| `ISOLINE_ERROR_STORE_DELETED` | 12 | A handle whose store is deleted. | always 0 |
| `ISOLINE_ERROR_UNKNOWN_IMPORT` | 13 | An import nothing was given for. | always 0 |
| `ISOLINE_ERROR_INCOMPATIBLE_IMPORT` | 14 | An import given an extern of another type. | always 0 |
| `ISOLINE_ERROR_IMPORT_COUNT_MISMATCH` | 15 | Not one extern per import. | always 0 |
| `ISOLINE_ERROR_LIMIT_EXCEEDED` | 16 | One of the store's limits would be exceeded. | [Limit](#details-limit) |
| `ISOLINE_ERROR_ALLOCATION_FAILURE` | 17 | A memory or table could not be allocated. | [Refusal](#details-refusal) |
| `ISOLINE_ERROR_CALL` | 18 | A call into the guest failed. | [CallFailure](#details-callfailure) |
| `ISOLINE_ERROR_THREAD_PREPARATION_UNAVAILABLE` | 19 | The thread could not be prepared. | [PrepareError](#details-prepareerror) |
| `ISOLINE_ERROR_CPU_FEATURES_MISSING` | 20 | The host CPU lacks what the engine needs. | [EngineUnavailableReason](#details-engineunavailablereason) |
| `ISOLINE_ERROR_VALUE_MISMATCH` | 21 | A value not of the type it must have. | [MismatchKind](#details-mismatchkind) |
| `ISOLINE_ERROR_OUT_OF_BOUNDS` | 22 | An index or range outside its entity. | always 0 |
| `ISOLINE_ERROR_GROWTH_REFUSED` | 23 | A memory or table was not grown. | [Refusal](#details-refusal) |
| `ISOLINE_ERROR_IMMUTABLE_GLOBAL` | 24 | A const global that was to be set. | always 0 |
| `ISOLINE_ERROR_PRECOMPILED_REFUSED` | 25 | Precompiled code that was refused. | [PrecompiledRefusal](#details-precompiledrefusal) |
| `ISOLINE_ERROR_CACHE_KEY` | 26 | A cache key that could not be opened, created or trusted. | [KeyError](#details-keyerror) |
| `ISOLINE_ERROR_CACHE_STORAGE` | 27 | The cache's storage failed. | [StorageErrorCode](#details-storageerrorcode) |
| `ISOLINE_ERROR_UNSUPPORTED_VALUE` | 28 | A value the function cannot pass. | always 0 |
| `ISOLINE_ERROR_EMBEDDER` | 29 | The embedder's own error (isoline_error_new). | always 0 |
| `ISOLINE_ERROR_REENTRANT_CALL` | 30 | A call not allowed from inside a callback. | always 0 |
| `ISOLINE_ERROR_COMPILE_REFUSED` | 31 | A module the compiled engine's compiler refused: a feature it defers, or past one of its caps. | always 0 |
| `ISOLINE_ERROR_OBSERVER_POLLS_MISSING` | 32 | A module whose code lacks the observer-only poll sites it has, instantiated in a store with a poll observer. | always 0 |
| `ISOLINE_ERROR_NATIVE_GRANT_BELOW_REQUIRED` | 33 | A Deterministic engine's native stack grant below what a module's code needs: a module that involves a v128 takes the wide frame rate. Nothing was added to the store. | always 0 |
| `ISOLINE_ERROR_OBJECT_REFUSED` | 34 | Bytes that are no object sealed under the engine's key, refused before any of them is decoded: too large, truncated, another key's, tampered with. | [ObjectError](#details-objecterror) |
| `ISOLINE_ERROR_RESULT_UNAVAILABLE` | 35 | The call ran to its end, and a result could not be handed to the caller: its cause says why (a reference past ISOLINE_LIMIT_HOST_ROOTS). Whatever the guest did, it did. | always 0 |
| `ISOLINE_ERROR_COMPONENT_DECODE` | 36 | A component that is malformed: its message names what and where. | always 0 |
| `ISOLINE_ERROR_COMPONENT_VALIDATION` | 37 | A component that is invalid, or of a gated feature its options do not admit. | always 0 |
| `ISOLINE_ERROR_CORE_MODULE_LOAD` | 38 | An embedded core module of a valid component that could not be loaded: its message names the module's ordinal, its cause what refused it. | always 0 |
| `ISOLINE_ERROR_UNSATISFIED_IMPORT` | 39 | A component's import its linker defines nothing for: the message names it. | always 0 |
| `ISOLINE_ERROR_IMPORT_TYPE_MISMATCH` | 40 | A component's import its linker defines with something of another type: the message names it and why. | always 0 |
| `ISOLINE_ERROR_FOREIGN_INSTANCE` | 41 | A component's import its linker defines with an instance of another store: the message names it. | always 0 |
| `ISOLINE_ERROR_INSTANTIATION_FAILURE` | 42 | An instantiation that failed once it ran, or that its store refused to begin. | always 0 |
| `ISOLINE_ERROR_VALUE_TYPE_MISMATCH` | 43 | A component value that is not of the type its position expects, or outside it: the message names the path. | always 0 |
| `ISOLINE_ERROR_VALUE_BUDGET_EXCEEDED` | 44 | A component value past its store's live-bytes budget, refused before it was allocated. | always 0 |
| `ISOLINE_ERROR_WASI_SETUP` | 45 | A WASI host, store or grant that could not be set up: the message names what and why. | always 0 |
| `ISOLINE_ERROR_NOT_A_COMMAND` | 46 | A component run as a WASI command that exports no wasi:cli/run. | always 0 |
| `ISOLINE_ERROR_NETWORK_RULE` | 47 | A network rule that does not parse, or names no operation: the message names it. | always 0 |
| `ISOLINE_ERROR_WIT` | 48 | WIT a host interface is read from that does not resolve, or an interface item bound wrongly or left unbound: the message names it, and isoline_error_source_position() gives where in the host's text. | always 0 |

<a id="details-invalidtypereason"></a>
### Details: InvalidTypeReason

Reported with `ISOLINE_ERROR_INVALID_ARGUMENT`.

| Detail | Cause |
|---|---|
| 1 | `ConcreteTypeIndex` |
| 2 | `PageSize` |
| 3 | `BottomHeap` |
| 4 | `NonReferenceElement` |
| 5 | `Shared` |
| 6 | `GarbageCollectionHeap` |
| 7 | `ObjectsUnrooted` |

<a id="details-engineunavailablereason"></a>
### Details: EngineUnavailableReason

Reported with `ISOLINE_ERROR_ENGINE_UNAVAILABLE`, `ISOLINE_ERROR_CPU_FEATURES_MISSING`.

| Detail | Cause |
|---|---|
| 1 | `NoBackendForHost` |
| 2 | `CpuFeaturesNotGiven` |
| 3 | `MissingCpuFeatures` |
| 4 | `CodeMemoryRefused` |
| 5 | `TargetRefused` |
| 6 | `ProfilerUnavailable` |
| 7 | `CodeRegistryFull` |
| 8 | `FloatEnvironmentUnpinned` |
| 9 | `GuardPagesWithheld` |

<a id="details-decodeerrorcode"></a>
### Details: DecodeErrorCode

Reported with `ISOLINE_ERROR_DECODE`.

| Detail | Cause |
|---|---|
| 1 | `UnexpectedEnd` |
| 2 | `MagicHeaderNotDetected` |
| 3 | `UnknownBinaryVersion` |
| 4 | `IntegerTooLarge` |
| 5 | `IntegerRepresentationTooLong` |
| 6 | `MalformedSectionId` |
| 7 | `SectionSizeMismatch` |
| 8 | `JunkAfterLastSection` |
| 9 | `MalformedUtf8Encoding` |
| 10 | `TooManyLocals` |
| 11 | `LocalCountOverflow` |
| 12 | `IllegalOpcode` |
| 13 | `MalformedReferenceType` |
| 14 | `MalformedImportKind` |
| 15 | `MalformedMutability` |
| 16 | `IntegerTooLargeForLimits` |
| 17 | `LimitsFlagTooLarge` |
| 18 | `FunctionAndCodeSectionInconsistent` |
| 19 | `DataCountAndDataSectionInconsistent` |
| 20 | `DataCountSectionRequired` |
| 21 | `UnexpectedContentAfterEnd` |
| 22 | `MalformedElementSegmentKind` |
| 23 | `ZeroByteExpected` |
| 24 | `LengthOutOfBounds` |
| 25 | `ImplementationLimitExceeded` |
| 26 | `DuplicateSection` |
| 27 | `SectionOutOfOrder` |
| 28 | `MalformedExportKind` |
| 29 | `MalformedElementKind` |
| 30 | `MalformedDataSegmentKind` |
| 31 | `MalformedFunctionType` |
| 32 | `EndOpcodeExpected` |
| 33 | `MalformedMemopFlags` |
| 34 | `MissingFeaturePrerequisite` |
| 35 | `MalformedLimitsFlags` |
| 36 | `InvalidCustomPageSize` |
| 37 | `MalformedCatchClause` |
| 38 | `NameSubsectionSizeMismatch` |
| 39 | `NameIndexOutOfOrder` |
| 40 | `MalformedCastFlags` |

<a id="details-validationerrorcode"></a>
### Details: ValidationErrorCode

Reported with `ISOLINE_ERROR_VALIDATION`.

| Detail | Cause |
|---|---|
| 1 | `TypeMismatch` |
| 2 | `UnknownLocal` |
| 3 | `UnknownGlobal` |
| 4 | `UnknownFunction` |
| 5 | `UnknownTable` |
| 6 | `UnknownMemory` |
| 7 | `UnknownType` |
| 8 | `UnknownLabel` |
| 9 | `UnknownElemSegment` |
| 10 | `UnknownDataSegment` |
| 11 | `InvalidResultArity` |
| 12 | `ImmutableGlobal` |
| 13 | `ConstantExpressionRequired` |
| 14 | `DuplicateExportName` |
| 15 | `MultipleMemories` |
| 16 | `MultipleTables` |
| 17 | `AlignmentMustNotBeLarger` |
| 18 | `MemorySizeMustBeAtMost` |
| 19 | `SizeMinimumMustNotBeGreaterThanMaximum` |
| 20 | `StartFunction` |
| 21 | `UndeclaredFunctionReference` |
| 22 | `InvalidLaneIndex` |
| 23 | `UnknownTag` |
| 24 | `OffsetOutOfRange` |
| 25 | `TableSizeMustBeAtMost` |
| 26 | `InvalidCustomPageSize` |
| 27 | `UninitializedLocal` |
| 28 | `NonEmptyTagResultType` |
| 29 | `OperandStackLimitExceeded` |
| 30 | `UnsupportedProposal` |
| 31 | `SharedMemoryMustHaveMaximum` |
| 32 | `AtomicAlignmentMustBeNatural` |
| 33 | `NonFunctionType` |
| 34 | `MultipleSupertypes` |
| 35 | `ForwardSupertype` |
| 36 | `FinalSupertype` |
| 37 | `SubtypeMismatch` |
| 38 | `SubtypeHierarchyTooDeep` |
| 39 | `NonStructType` |
| 40 | `NonArrayType` |
| 41 | `UnknownField` |
| 42 | `PackedField` |
| 43 | `UnpackedField` |
| 44 | `ImmutableField` |
| 45 | `NonDefaultableField` |
| 46 | `PackedArray` |
| 47 | `UnpackedArray` |
| 48 | `ImmutableArray` |
| 49 | `NonDefaultableArray` |
| 50 | `NonNumericArray` |
| 51 | `ArrayTypesDoNotMatch` |

<a id="details-limit"></a>
### Details: Limit

Reported with `ISOLINE_ERROR_LIMIT_EXCEEDED`.

| Detail | Cause |
|---|---|
| 1 | `CallDepth` |
| 2 | `StackValues` |
| 3 | `NestedInvocations` |
| 4 | `MemoryBytes` |
| 5 | `TableElements` |
| 6 | `Memories` |
| 7 | `Tables` |
| 8 | `Instances` |
| 9 | `Exceptions` |
| 10 | `ExceptionValues` |
| 11 | `Types` |
| 12 | `Tags` |
| 13 | `Steps` |
| 14 | `Functions` |
| 15 | `GcHeapBytes` |
| 16 | `HostRoots` |
| 17 | `InstanceBytes` |

<a id="details-refusal"></a>
### Details: Refusal

Reported with `ISOLINE_ERROR_ALLOCATION_FAILURE`, `ISOLINE_ERROR_GROWTH_REFUSED`.

| Detail | Cause |
|---|---|
| 1 | `TypeMaximum` |
| 2 | `Limit` |
| 3 | `HostMemory` |
| 4 | `Guard` |
| 5 | `Embedder` |

<a id="details-callfailure"></a>
### Details: CallFailure

Reported with `ISOLINE_ERROR_CALL`.

| Detail | Cause |
|---|---|
| 1 | `Trap` |
| 2 | `Interrupted` |
| 3 | `HostFailure` |
| 4 | `UncaughtException` |
| 5 | `ArgumentMismatch` |
| 6 | `ForeignHandle` |
| 7 | `StoreDeleted` |

<a id="details-prepareerror"></a>
### Details: PrepareError

Reported with `ISOLINE_ERROR_THREAD_PREPARATION_UNAVAILABLE`.

| Detail | Cause |
|---|---|
| 1 | `Unavailable` |
| 2 | `AlternateStackRefused` |

<a id="details-mismatchkind"></a>
### Details: MismatchKind

Reported with `ISOLINE_ERROR_VALUE_MISMATCH`.

| Detail | Cause |
|---|---|
| 1 | `Count` |
| 2 | `Kind` |
| 3 | `Heap` |
| 4 | `NotNullable` |
| 5 | `ForeignReference` |

<a id="details-precompiledrefusal"></a>
### Details: PrecompiledRefusal

Reported with `ISOLINE_ERROR_PRECOMPILED_REFUSED`.

| Detail | Cause |
|---|---|
| 1 | `NotCompiledEngine` |
| 2 | `WrongFormat` |
| 3 | `WrongBuild` |
| 4 | `IdentityMismatch` |
| 5 | `PayloadMalformed` |
| 6 | `StructureInvalid` |
| 7 | `ModuleBytesMismatch` |
| 8 | `UnexpectedModuleBytes` |
| 9 | `WrongTarget` |
| 10 | `UnsupportedFeatures` |
| 11 | `UnalignedGuard` |
| 12 | `MissingCpuFeatures` |
| 13 | `FaultHandlerMissing` |
| 14 | `ValidationProofMismatch` |

<a id="details-keyerror"></a>
### Details: KeyError

Reported with `ISOLINE_ERROR_CACHE_KEY`.

| Detail | Cause |
|---|---|
| 1 | `WrongSize` |
| 2 | `NotARegularFile` |
| 3 | `Exposed` |
| 4 | `ForeignOwner` |
| 5 | `AccessUnknown` |
| 6 | `Unreadable` |
| 7 | `Unwritable` |
| 8 | `NotADirectory` |
| 9 | `NotAName` |
| 10 | `NotAbsolute` |

<a id="details-storageerrorcode"></a>
### Details: StorageErrorCode

Reported with `ISOLINE_ERROR_CACHE_STORAGE`.

| Detail | Cause |
|---|---|
| 1 | `Unavailable` |
| 2 | `TooLarge` |
| 3 | `Io` |
| 4 | `Exposed` |
| 5 | `ForeignOwner` |
| 6 | `AccessUnknown` |
| 7 | `NotADirectory` |
| 8 | `Contended` |

<a id="details-objecterror"></a>
### Details: ObjectError

Reported with `ISOLINE_ERROR_OBJECT_REFUSED`.

| Detail | Cause |
|---|---|
| 1 | `TooLarge` |
| 2 | `Truncated` |
| 3 | `BadMagic` |
| 4 | `UnsupportedFormatVersion` |
| 5 | `ForeignKey` |
| 6 | `MacMismatch` |
| 7 | `NonZeroReserved` |
| 8 | `LengthMismatch` |
| 9 | `BadSource` |
| 10 | `BadIdentity` |
| 11 | `ModuleHashMismatch` |

<!-- c-api-error-docs: end -->
