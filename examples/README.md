# Examples

Programs that embed Isoline the way a project outside its tree does. Each is built inside Isoline's tree
by every developer build, and on its own against an installed Isoline.

## website

[`website/`](website) holds the programs, guests and terminal transcripts that Isoline's website shows. Its pages
include them, so a change here changes the website ([docs/ci.md](../docs/ci.md#the-website)).

## hello

[`hello/hello.wat`](hello/hello.wat) is a guest in WebAssembly's text format. It imports one host
function, `env.log(ptr: i32, len: i32)`, and exports `greet()`, which logs "Hello from WebAssembly!"
from its memory through it, and `fib(n: i32) -> i64`.

[`hello/main.cpp`](hello/main.cpp) is the host. It reads the text, compiles it to a binary module, loads
it with an `isoline::api::Engine`, defines `env.log`, instantiates the module, and calls `greet()`,
`fib(10)` and `fib(50)`.

### What this shows

- **The text format at run time.** `isoline::text::compileText()` turns a `.wat` into the bytes
  `Engine::load()` takes, so the repository keeps no binary, and a syntax error comes back as a
  `std::expected` error with its line and column.
- **Choosing an engine through the API.** Without `--engine`, the host asks `api::bestExecutionEngine()`
  for the fastest engine this host runs: the compiled one where it can run here (a backend for this
  architecture, the CPU features its code needs), else the fast interpreter, with the reason the compiled
  one was passed over. It prints which one it chose and why. `--engine` is read by
  `api::parseExecutionEngine()`, and `api::executionEngineName()` names the engine back.
- **Limits that fit the thread.** `StoreOptions::stackFit = StackFit::FitToThisThread` has `Store::create()`
  lower the store's nestings to what the creating thread's stack holds, after setting aside
  `StoreOptions::reservedStackBytes` (64 KiB by default) for the embedder's own frames and the deepest host
  function's: a main thread's stack is the system's (1 MiB on Windows, where the default 100 nestings of an
  MSVC build's interpreters do not fit), and fewer nestings only make a deep Wasm → host → Wasm recursion trap
  sooner. The fitted depth holds on threads with at least as much stack as the creating one.
- **A host function reading guest memory.** `env.log` is a plain C++ function of its signature,
  `(HostContext&, uint32_t pointer, uint32_t length)`, given to `api::makeTypedHostFunction<void(uint32_t, uint32_t)>()`;
  it reads the caller's memory through `HostContext::callerMemory()` and fails the call, rather than reading out of
  bounds, when the range is outside it.
- **Guest functions as C++ functions.** `instance->typed<int64_t(uint32_t)>("fib")` looks `fib` up and checks its
  signature once; `fib->call(store, 10)` then takes and returns C++ numbers, and on the compiled engine runs straight
  into the guest's code.
- **Errors as values.** Making the store (`Store::create()`), loading, instantiating and calling each
  return `std::expected`; a trap is a value, never an exception. `api::describe()` words a load failure,
  an exceeded store limit and an allocation refusal; the example words the rest by visiting every
  alternative, so a new one does not compile unhandled.

### Build and run inside Isoline's tree

`ISOLINE_BUILD_EXAMPLES` is on in every top-level build:

```sh
cmake --preset clang-asan
cmake --build out/clang-asan --target hello
out/clang-asan/examples/hello/hello                        # the best engine this host has
out/clang-asan/examples/hello/hello --engine reference     # or interpreter, or compiled
out/clang-asan/examples/hello/hello path/to/other.wat      # another guest with the same exports
ctest --test-dir out/clang-asan -L example                 # every engine, and every way it fails
```

On an x86-64 host it prints:

```text
engine: compiled (this host has a compiled backend)
Hello from WebAssembly!
fib(10) = 55
fib(50) = 12586269025
```

### Build against an installed Isoline

Install core-cpp and Isoline into one prefix as [docs/building.md](../docs/building.md#installing) shows, then
build the examples with the same compiler (and standard library) Isoline was built with:

```sh
cmake -S examples -B out/examples -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_PREFIX_PATH=<prefix>
cmake --build out/examples
out/examples/hello/hello
ctest --test-dir out/examples
```

The examples' CMake project finds the package with `find_package(isoline CONFIG REQUIRED COMPONENTS core
text)` and links `isoline::text`, which brings `isoline::core`. The install test `install-examples` builds and
runs them this way against the package a top-level build installs.

### Its tests

`ctest -L example` runs `hello` once per engine, and once for each way it fails: a missing file, a
directory, a malformed `.wat`, an invalid module, a guest whose import does not link, a guest that traps,
a guest that hands `env.log` bytes outside its memory (the fixtures in [`hello/fixtures/`](hello/fixtures)),
and an unknown `--engine`; and `--help`. Each checks the exit status and what is written to stdout and to
stderr ([`hello/ExpectRun.cmake`](hello/ExpectRun.cmake)).
