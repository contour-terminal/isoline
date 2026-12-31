# Embedding Isoline

This is the contract between Isoline and the program that runs WebAssembly on it, the *embedder*:
what to construct in which order, which thread may touch what, what every limit is and where a running
guest can be stopped, and how each failure is reported. Every name below is spelled in `isoline::api`
(`#include <isoline/api/Store.hpp>` brings in all of them); the feature vocabulary (`FeatureSet`,
`Feature`, `Standard`, `UnmetPrerequisite`) is defined in `isoline::` (`isoline/Features.hpp`), shared
with the decoder and validator, and re-exported there. The names the API re-exports from the lower
layers (`api/Types.hpp`) are the public subset of those layers; everything else under `runtime/`,
`binary/` and `validate/` is internal.

Fallible calls return `std::expected`, and a handle of another store, or of a store that is gone, is
one of their error values wherever it is given. A violated precondition (a null implementation, a host
function type `Imports` cannot hold, a reference read from a handle whose store is gone) is a
programming error of the embedder and aborts. Four functions allocate while the
embedder sets up, and may throw `std::bad_alloc` (or `std::length_error` for a container asked past its
`max_size()`), leaving nothing half-built: the `Store` constructor, `makeHostFunction()` (which also
throws what moving the callable throws), and `Imports::define()` and `Imports::resolve()`, of which a
throwing `define()` leaves the definitions as they were. Every other function of the API is `noexcept`;
see *Out of memory* below for what it does when the host runs out of memory.

A C program, or a binding to another language, embeds Isoline through its C API instead, the standard `wasm.h` and
`isoline.h` over this contract: [c-api.md](c-api.md). It reaches components, their stores' loops, asynchronous host
functions, streams and WASI 0.3 too, each store driven by the embedder's thread through `tick` and `run_until`, and
an event loop woken by the store's wake callback rather than polling.

## Life cycle

<!-- example: examples/website/life_cycle.cpp#life-cycle -->
```cpp
auto const engine = Engine { EngineConfig { .features = FeatureSet::wasm3() } };
auto const module = engine.load(bytes); // std::expected<Module, LoadError>
if (!module)
    return fail(describe(module.error()));
auto allocator = HeapMemoryAllocator {};
auto store = Store { engine, allocator }; // the limits of engine.config().store
auto imports = Imports {};
auto const i32 = ValueType { .kind = ValueKind::I32 };
imports.define("env",
               "log",
               FuncType { .params = { i32 }, .results = {} },
               makeTypedHostFunction<void(int32_t)>(&logValue)); // logValue: void(int32_t) noexcept
auto const instance = store.instantiate(*module, imports); // std::expected<Instance, InstantiateError>
if (!instance)
    return fail("cannot instantiate the guest");
// std::expected<TypedCall<int32_t(int32_t)>, TypedCallError>: the signature checked once
auto const run = instance->typed<int32_t(int32_t)>("run");
if (!run)
    return fail("the guest has no run(i32) -> i32");
auto const result = run->call(store, 42); // std::expected<int32_t, CallError>
```

**A reactor is initialized first.** A module that exports `_initialize` and no `_start` (WASI's reactor, what a C++
module built without a `main` is) needs `_initialize` called once before any other export of the instance, else its
global constructors never run. That is the embedder's to do; `isoline run --invoke` does it for itself:

<!-- example: examples/website/typed_calls.cpp#reactor -->
```cpp
if (auto const initialize = instance.typed<void()>("_initialize"); initialize && !initialize->call(store))
{
    std::println(stderr, "_initialize trapped");
    return EXIT_FAILURE;
}
```

1. **`Engine`** holds an `EngineConfig`, and the memory its lowered code comes from: the features modules
   are decoded and validated with, the execution engine and mode, the interpreter's `Dispatch`, the
   `LoadLimits`, and the `StoreLimits` every store made for it keeps to unless it overrides them
   (`StoreOptions`). The feature set must be closed over its prerequisites (checked);
   `FeatureSet::withPrerequisites()` closes one. The engine is the interpreter by default
   (`ExecutionEngine::Interpreter`), under the fastest dispatch the build compiled (`bestDispatch()`; an interpreter
   of a dispatch outside `availableDispatches()` is a programming error, checked);
   `ExecutionEngine::Reference` runs the reference interpreter instead. The interpreter's code is
   allocated from `EngineConfig::loweringMemory`, a `std::shared_ptr<std::pmr::memory_resource>` (the
   global heap when null), which the code keeps alive for as long as any module or instance holds it.
   `ExecutionEngine::Compiled` compiles modules to native code on hosts with a backend (x86-64 and arm64;
   elsewhere every load is refused `EngineUnavailable{NoBackendForHost}`) whose build pins the
   floating-point control register (*Floating point*, below; a build that cannot, MSVC on arm64, is refused
   `EngineUnavailable{FloatEnvironmentUnpinned}`). A universal macOS build, compiled for several architectures
   at once, names no host architecture, so it is refused `NoBackendForHost` before its float row is asked
   about. Its features must lie within
   `compiledFeatures()` (checked), and it needs `EngineConfig::cpuFeatures`, the CPU features its code may
   use, which the embedder names and a load checks against the running CPU (`cpuProbe`, CPUID by default):
   none given is `EngineUnavailable{CpuFeaturesNotGiven}`, one the CPU lacks `MissingCpuFeatures`. A load
   compiles within `LoadLimits::maxCompileBytes` and the caps of `EngineConfig::compile`
   (`CompileRefused` past one), and seals the code once through `EngineConfig::codeMemory` (mapped pages
   by default; `CodeMemoryRefused` when the system refuses them). `spectre` clamps checked addresses
   (on by default), `speculationBarrier` follows each clamp with arm64's `csdb` (off by default:
   [the ruling](design/rulings/p5b/2026-12-12-arm64-clamp-without-csdb.md)), `rowContextEntry` says
   whether a call through a dispatch row keeps the context across a same-instance call (`SameInstanceKept`, the
   default) or loads the callee's always (`AlwaysLoaded`:
   [the ruling](design/rulings/p5b/2026-12-17-same-instance-context-kept-by-default.md)). **A host that runs
   untrusted code in several instances of one process sets `speculationBarrier` to
   `SpeculationBarrier::AfterClamp`,** on x86-64 as on arm64: it overrides `rowContextEntry`, so that no
   mispredicted call runs one instance's code with another's context. `nativeStackBytes` is the native stack an
   outermost invocation may take (under *Deterministic mode*).
2. **`Module`** is what `Engine::load()` makes of a module's bytes: decoded, validated, described
   (`imports()`, `exports()`) and, by the interpreter, lowered once, or by the compiled engine compiled and
   sealed once (`code()`), never linked. Every store that instantiates it runs that one code. A module
   loads whatever it imports. It carries the engine's `EngineIdentity` (engine, mode, features, the
   dispatch of an interpreter's code, and a compiled engine's target (architecture, ABI and CPU features),
   Spectre guard, compile limits and guard-page layout), and only a store of an engine of the same identity
   instantiates it (`EngineMismatch` otherwise): two reference engines that differ only in
   `EngineConfig::dispatch` share their modules. `identityOf()` (`isoline/api/IdentityOf.hpp`) is the one
   computation of it, which `EngineConfig::identity()` calls too: an embedder that never constructs an engine
   links `isoline::identity`, a standard-library-only library, and computes the same identity from its own
   settings, `hostTarget()` (the host's architecture and ABI, with the CPU features of its
   `HostCpuFeatureProbe`) and `runtime::layoutOf(hostLayoutRow(), ...)`, sized by its `HostPageSizeProbe`.
3. **`Store`** is where instances live, with their memories, tables, globals, tags and host functions,
   under one `StoreLimits`: its engine's, or its own (`StoreOptions`, under *Limits*). Every limit caps
   the whole store, all its instances together.
4. **`Instance`** is a handle to one module instance of a store; `Function`, `Table`, `Memory`,
   `Global` and `Tag` (`api/Extern.hpp`) are handles to its exports, and `Extern` is any one of them, a
   `std::variant` with one alternative per `ExternKind`, in that order. All are cheap to copy; what they
   do once their store is gone is under *Lifetimes*.

`Imports` is a plain value holding definitions by module and field name: host functions
(`define(module, name, type, implementation)`), another instance's export (`define(module, name,
instance, exportName)`) and an entity of a store (`define(module, name, extern)`, for any `Extern`: an
exported one, or one the store made with `define()`, `defineMemory()`, `defineTable()` or
`defineGlobal()`). `Imports::resolve()` answers, without a store, whether each import of a module has a
definition of its name, kind and type.

`Store::instantiateByPosition(module, externs)` binds the imports by position instead, as `wasm.h`'s
`wasm_instance_new()` does: one `Extern` of the store per import, in import order. Names play no part,
so a module importing `("m", "x")` twice, as a function and as a global, links both, which one `Imports`
definition of `("m", "x")` cannot. The module's engine is checked first (`EngineMismatch`), then the count
(`ImportCountMismatch { expected, given }`), then each extern's store (`ForeignImport { index }`, its
position as index), and linking checks kinds and types as it does for named definitions. Both forms
share one linking path, so the limits, the nested-instantiation budget and the errors after the lookup
are the same.

## Engines and dispatches

An engine is chosen once, at construction (`EngineConfig::engine`), and never swapped behind the embedder's back:

- **`ExecutionEngine::Interpreter`**, the default, is the production engine on every platform: modules are
  lowered once, at load, into register-based code every store shares ([interpreter.md](interpreter.md)). It runs
  under a `Dispatch`, also chosen at construction (`EngineConfig::dispatch`), by default `bestDispatch()`, the
  fastest the build compiled. `availableDispatches()` lists them, in the order `switch`, `threaded`, `tailcall`
  (`switch` is always compiled; `threaded` where the compiler has labels as values; `tailcall` where it guarantees
  a tail call: Clang, GCC 15 and later without sanitizers), and `isAvailable()` answers for one; an engine of a
  dispatch outside them is a programming error (checked). Every dispatch runs every module alike, with the same
  traps, steps, polls and limits; they differ only in speed. The dispatch is part of an interpreter's
  `EngineIdentity`, since lowered code is written for it.
- **`ExecutionEngine::Reference`** is the reference interpreter: written for fidelity to the specification, not
  for speed, it decodes nothing ahead and lowers nothing, so it ignores `dispatch` and `maxCompileBytes`. It is
  the oracle of the differential harness and of Isoline's own tests. **It is not a production engine**: it runs
  guests about twenty times slower (the geometric mean of its instructions over the interpreter's on the 19
  shootout guests, `benchmarks/baseline-instructions.json`), and nothing about its speed is a contract.

**Lowering has a budget.** The interpreter holds at most `LoadLimits::maxCompileBytes` (256 MiB by default) while
it lowers a module, its code included, and refuses a module that needs more with `CompileLimitExceeded` at the
first byte past it, never after its peak (*Errors*, below). What a module needs is linear in it; the densest valid
shapes, bodies of call sites among exnref locals, need up to about 56 bytes per body byte, so the default refuses
such a body above about 4.6 MB, and every less dense one loads. [interpreter.md](interpreter.md) publishes the
bound (`interpreter::loweringPeakBound()`) and the measurements. An embedder that loads larger modules raises the
limit; one that shares a process with others lowers it. Debug code (`EngineConfig::debugCode`) needs more
(*Debugging a guest*, below).

**Production and deterministic agree, for now.** `EngineConfig::mode` is part of the identity, and fixed when a
module is lowered. Today both modes compute the same results: the interpreter lowers every float operation to the
reference's canonical-NaN kernels, and relaxed SIMD to its deterministic profile, in either mode, and both modes
charge the same steps and stack. So nothing an interpreter's guest observes depends on the mode yet. The mode
exists for engines whose production code may take the host's own float results (NaN payloads, relaxed SIMD's
hardware choices), as the compiler will; an embedder that needs bit-identical results across hosts asks for
`ExecutionMode::Deterministic` now, and keeps them when such an engine arrives (*Deterministic mode*, below).

## Threads

- `Engine` and `Module` are immutable: share them, load and instantiate on any number of threads at
  once.
- A `Store` and every handle of it (its `Instance`s, and every `Function`, `Memory`, `Global`, `Table`
  and `Tag`) are one unit, used by one thread at a time. The unit may move to another thread between
  calls. Destroying the store on one thread while another thread holds or uses one of its handles is a
  contract violation: a handle's alive-token check (see *Lifetimes*) catches a store destroyed before
  the use, on the unit's thread, and synchronizes nothing.
- The store's `Interrupter` (`Store::interrupter()`) is the one thing another thread may use while the
  store runs, and `Debugger::requestPause()` of its debugger, if it has one (*Debugging a guest*).
- A host function implementation defined in an `Imports` that several stores use is called on each of
  their threads at once, so it must be thread-safe.
- A `SharedMemory` (see *Shared memories*) belongs to no store: any thread may use it at any time, while
  the stores that import it run.
- A thread calls `Engine::prepareThread()` before its first call into guest code and keeps the
  `ThreadPreparation` token while it runs any. Interpreters need nothing of a thread: their token holds
  nothing and the call cannot fail. Tokens nest: a thread may hold any number at once, of one engine
  and of several, destroyed in any order, and stays prepared while any of them lives; a compiling
  engine releases a resource only when the last token needing it goes. Destroy a token on the thread it
  prepared, after that thread's last call into guest code.
- `maxNestedInvocations` bounds the host-to-guest nesting on one stack; on a fiber (P12) each fiber has its
  own count, while `maxCallDepth` and `maxStackValues` count the frames of every stack, suspended ones
  included. A fiber's nesting is also fitted to its host reserve: in `Production` to what the reserve holds,
  `(reserve − base) / bytesPerHop` hops, where `bytesPerHop` and `base` are the build's measured hop cost
  (`Calls.stackPerHop`, `Typed.stackPerDirectReentryHop`) times 2; in `Deterministic` it is never fitted, so
  that every host nests alike, and the fiber's host part grows to hold the limit instead. A fiber suspended in
  a host function may be resumed on another thread, which must be prepared (`Engine::prepareThread()`) as
  for any call.

## Lifetimes

- A `Store` copies its engine's configuration: the `Engine` may be destroyed first.
- The `IMemoryAllocator`, the `IPollObserver` (`StoreOptions::observer`) and the `debug::Debugger`
  (`StoreOptions::debugger`) given to a `Store` must outlive it.
- A `Module` keeps its validated module alive; its descriptions (`ImportDescription`,
  `ExportDescription`, `EngineIdentity`) point into it and are valid while any copy of the module lives.
  The `const&&` overloads are deleted, so a temporary module's descriptions do not compile.
- `Imports::define(module, name, instance, exportName)` copies the export's address, and
  `define(module, name, extern)` the extern's, each with the entity's type as the store holds it then:
  the store must be alive when the definition is made, and only that store links it (`ForeignImport`
  from any other). The definition keeps the store's identity (`StoreId`), never the store, so it may
  outlive the store safely.
- Handles name their store's entities for as long as the store lives, and are safe to keep after it is
  destroyed between calls (destroying it from inside one of its own host functions, while a call into it
  runs, is a contract violation nothing catches: the call still uses the store):
  each one holds the store's *alive-token*, a `std::weak_ptr` to a token the store owns and destroys
  first, and checks it before it reads the store. Nothing dereferences a store that is gone:
  - An `Instance` whose store is gone reports it: `call()` fails with a `CallError` whose `detail` is
    `StoreDeleted` (`CallFailure::StoreDeleted`), `memoryRange()`, `memorySize()` and `exportAt()` fail
    with `StoreDeleted`, and the by-name lookups (`function()`, `memory()`, `global()`, `table()`,
    `tag()`) find nothing: a deleted store names no export.
  - A `MemoryBytes` (`Store::memoryBytes()`) keeps the token too: its `view()` fails with
    `StoreDeleted` once the store is gone.
  - `Function::type()`, `Tag::type()` and every handle's `store()` return a reference into the store, so
    they check that it is alive and abort when it is not (a checked precondition violation, never
    undefined behaviour); `Imports::define()` of an instance or an extern reads the store and checks it
    the same way. `address()` and `isOf()` read nothing of the store and answer at any time.
  - A handle is never taken for one of a later store: every `StoreId` has a serial number unique within
    the process, which handles copy and `isOf()` compares. Every operation given a handle of another
    store, a deleted one included, refuses it with `ForeignHandle` and reads nothing: the `Store`
    accessors (`call()`, `globalValue()`, `tableGet()`, `memoryRange()`, `growMemory()`, …) and the
    `Instance` ones (`call()`, `memoryRange()`, `memorySize()`) alike; `instantiateByPosition()`
    refuses it as `ForeignImport`. The only checks that abort on a handle's store are those above: the
    accessors returning a reference into it (`Function::type()`, `Tag::type()`, `store()`), and
    `Imports::define()` of an instance or an extern, a builder the C API does not reach.
- A memory view (`Store::memoryRange()`, `Store::memoryView()`, `Instance::memoryRange()`, a
  `MemoryBytes::view()`) is valid until the next call into the store or grow of the memory, either of
  which may move it.

## Memory provision

The store allocates every linear memory through the `IMemoryAllocator` it was given; the seam is how an
embedder places guest memory in storage of its own.

- `MemoryRequest` names the memory's type, its `initialBytes`, the `maximumBytes` it may grow to (its
  maximum, capped by its address type's reach and by `StoreLimits::maxMemoryBytes`, in whole pages), and
  what the memory's code relies on: the `requiredGuardBytes` of inaccessible guard past the end, and the
  `requiredReachBytes` from the memory's base that `bytes().size() + guardBytes()` must reach. Both are
  `runtime::memoryRequirementsFor()` of the memory's type under the store's guard-page layout
  (`StoreServices::guardPageLayout`; none in explicit mode, the default of every engine, which needs
  neither): `{0, 0}` for memory64 and custom page sizes, which stay explicitly checked; the layout's guard
  where the index is checked and the offset folded; and the guard plus a reach of the reservation and the
  guard where every check is elided (the Wasmtime-parity layout of a 4 GiB reservation). A memory that
  provides less is refused with `Refusal::Guard`; the guard must hold after every grow, as long as the
  memory lives.
- A memory of `size` bytes must keep `MaxAccessWidth − min(size, MaxAccessWidth)` bytes past its end
  (`requiredTailBytesOf()`), readable (`ILinearMemory::tailBytes()`: storage the memory owns, never the guest's or
  another object's) or guarded (`guardBytes()`), together, whatever its page size: a memory of no pages needs
  `MaxAccessWidth`. The interpreter's Spectre mask sends an access that fails its bounds check to the
  memory's base, and code running ahead of the check reads the access's width there, past the end of a memory
  smaller than it. The store checks `MemoryRequest::requiredTailBytes` when the memory is allocated, refusing it
  with `Refusal::Guard`. A grow asks for the new size's tail the same way: `ILinearMemory::grow()` takes a
  `GrowRequest { newBytes, requiredTailBytes }`, and a memory that cannot keep that tail refuses with
  `Refusal::Guard`, unchanged, so `memory.grow` returns -1 and the refusal is recorded. The store checks the rule
  again after every grow it was granted, where a memory that grew without the tail lied: a contract violation,
  since the grow cannot be undone. A fixed buffer, whose tail shrinks by what each grow adds, keeps the rule
  once it holds `MaxAccessWidth` bytes with its guard.
- Growth is the embedder's decision. The store calls `ILinearMemory::grow()` only within the request's
  maximum and the store's budget, and charges the budget only when it succeeds. A memory that declines
  returns `Refusal::Embedder` (`HostMemory` when the host has none, `Guard` when it cannot keep the tail), and
  `memory.grow` returns -1. Any other refusal an allocator invents is reported as `Embedder`. A grow that
  succeeds leaves exactly the bytes asked for, and one that is refused leaves `bytes()` where and as large as
  they were: the store keeps a view of every memory for compiled code, which trusts it while
  `Store::memoryGeneration()` is unchanged, so a memory that breaks either rule is a contract violation, not a
  refusal.
- `bytes()` may move on every granted grow; whoever holds a span re-fetches it after every grow and every host
  call. A view of size 0 is valid at any address, even past the end, and views nothing.
- `HeapMemoryAllocator`, the default, keeps each memory in a `std::vector` without a guard, and
  `MaxAccessWidth` zeroed bytes past its end; a store that requires a guard refuses it.
- An allocator modelled on Contour's provision (the test double `ProvidedMemoryAllocator` is one) hands
  out exactly one memory, in a fixed buffer, and refuses every further request with `Embedder`. A store
  on such an allocator can hold one memory in all: a second instance with a memory, a module of several
  memories, or a component whose core instances each define one, fails to instantiate with
  `AllocationFailure { Memory, Embedder }`. Such an embedder gives each store its own allocator, or one
  that can provide several memories.

## Bounds checks: explicit or guard pages

The compiled engine checks every memory access explicitly unless the embedder asks otherwise: explicit mode
is the default on every platform, installs no signal handler and needs nothing of a thread. Guard pages are
opt-in (`EngineConfig::guardPages`, a `GuardPageMode`): every linear memory is reserved with an inaccessible
guard past it, the code leaves the checks the layout covers to the guard, and a fault in the guard becomes the
trap the check would have raised. Interpreters always check explicitly, and an interpreter engine given a
`GuardPageMode` is a contract failure. A guard-mode engine on a host whose backend generates no guard-page code
is refused before any compile, `EngineUnavailable{GuardPagesWithheld}` (every backend offers it today).

**Choosing.** Take explicit checks under sanitizers (ASan, TSan, coverage tools that intercept faults),
where signal handlers are forbidden, in a process that cannot reserve gigabytes of address space, and
wherever a fault handler would fight the host's own (crash reporters, below). Take guard pages for speed:
they remove the per-access compare and branch (`docs/performance.md` measures both). The trap and the
result are the same in both modes; the spec suite runs in both (`docs/conformance.md`).

**Turning them on.**

<!-- example: examples/website/guard_pages.cpp#guard-pages -->
```cpp
using namespace isoline::api; // every name below is isoline::api's, so `import isoline;` reaches them too
auto const handler = FaultHandler::install(FaultHandlerConfig {}, systemFaultInterception());
if (!handler)
    return fail("cannot install the fault handler");
auto config = EngineConfig {};
config.engine = ExecutionEngine::Compiled;
config.features = compiledFeatures();
config.cpuFeatures = HostCpuFeatureProbe {}.features(); // the features the code may use
config.guardPages = GuardPageMode {
    .layout = layoutOf(
        LayoutRow::WasmtimeParity, StoreLimits {}.maxMemoryBytes, SystemVirtualMemory {}.pageSize()),
    .faultHandler = *handler,
};
auto const engine = Engine { config };
```

- **One handler per process.** `FaultHandler::install()` refuses a second while one lives
  (`AlreadyInstalled`). The embedder owns it and shares it with every guard-mode engine; every module
  registered with it co-owns it, so it outlives them. Its destructor uninstalls and waits until no fault on
  any thread is inside it.
- **Chaining.** A fault that is not a guest's (a host bug, another library's guard page) goes to whatever was
  installed before Isoline: a handler is called with its own `sa_mask`; `SIG_DFL` dies of the same signal; a
  sent `SIGSEGV` under `SIG_IGN` stays ignored (`docs/platform.md`, "Fault handling"). Under AddressSanitizer,
  whose handler is installed before `main`, run with `ASAN_OPTIONS=allow_user_segv_handler=1` so that Isoline
  may install over it and chain host faults to it.
- **Crash reporters go first.** Install a crash reporter's signal handler **before** Isoline's, so that Isoline
  chains to it; one installed after replaces Isoline's and sees every guest out-of-bounds access as a crash.
  On macOS a Mach-exception-port reporter (Sentry, PLCrashReporter, Crashpad) sees `EXC_BAD_ACCESS` before any
  signal handler runs, so it reports every guest out-of-bounds access in guard mode whatever the order; take
  explicit checks with such a reporter, or have it ignore faults in guard regions.
- **Debuggers.** Every guest out-of-bounds access is a real fault, which stops a debugger by default. In gdb:
  `handle SIGSEGV nostop noprint pass` (and `handle SIGBUS nostop noprint pass` on macOS and FreeBSD, which
  raise `SIGBUS` too). In lldb on macOS: `settings set platform.plugin.darwin.ignored-exceptions
  EXC_BAD_ACCESS`. On Windows, continue first-chance access violations (Visual Studio's exception settings,
  or WinDbg's `sxd av`).
- **Threads.** Every thread that runs guest code calls `Engine::prepareThread()` first and keeps the token
  while it does (see *Threads*). In guard mode on POSIX the token gives the thread an alternate signal stack
  (`EngineConfig::alternateSignalStackBytes`, with a guard below), on which the fault handler runs; a thread that has one large enough keeps its own. Destroy the token **on the
  thread it prepared** (a contract failure elsewhere), after that thread's last call into guest code. Windows
  needs no alternate stack.

**Layouts and their address-space cost.** A layout is a reservation and a guard per memory
(`runtime::MemoryLayoutTable`): `wasmtime-parity` reserves 4 GiB plus a 32 MiB guard, which elides every check
of a 32-bit memory; `capped` reserves only the memory cap (`StoreLimits::maxMemoryBytes`, in whole pages) plus
a 32 MiB guard, which checks the index and leaves the constant offset to the guard. Reservations are address
space, not memory: only the pages a memory's size spans are committed. A 64-bit Linux, macOS or Windows
process holds tens of thousands of `wasmtime-parity` memories. Take `capped` under an address-space cap
(`RLIMIT_AS`), and always on FreeBSD, where Contour's helper runs under `RLIMIT_AS` = 2 × its data limit +
256 MiB and cannot hold one 4 GiB reservation. Linux's `RLIMIT_DATA` and a Windows job's
`ProcessMemoryLimit` count committed pages only, so they do not see the reservation. A memory64 or
custom-page-size memory is reserved by the same rule but checked explicitly. A memory whose reservation the
system refuses is `Refusal::HostMemory`.

**Provided memory.** `Engine::defaultMemoryAllocator()` reserves every memory with the engine's layout. An
embedder that provides its own memories asks `Engine::memoryRequirements(type)` for each: the guard it must
keep past the end at every size, and how far from the base every address must stay inaccessible
(`requiredReachBytes`). A memory that provides less is refused with `Refusal::Guard` (see *Memory
provision*).

**Executable memory.** The compiled engine maps its code read-write, copies it in, and makes it read-execute;
nothing is ever writable and executable at once (`docs/platform.md`, "Sealing"). On macOS it maps `MAP_JIT`,
so a hardened-runtime application needs the `com.apple.security.cs.allow-jit` entitlement, and no other. On
Windows the process must not enable Arbitrary Code Guard (`ProcessDynamicCodePolicy`), which forbids
executable pages made at run time; Control Flow Guard is supported (the trampoline is the one valid call
target), and so is CET's user shadow stack (`/CETCOMPAT`): a guard-page fault resumes at a return address
the shadow stack holds. On Linux x86-64 the installed package is CET-marked, so linking Isoline never takes a
process off its shadow stack.

## Globals, tables, memories and exports

An instance's exports are reached by name, of one kind (`Instance::function()`, `memory()`, `global()`,
`table()`, `tag()`), or by index, of any kind: `Instance::exportAt(index)` returns the export at
`index` in the module's export order (`Module::exports()`) as an `Extern`, or `OutOfRange`.

The store reads and writes a global, table or memory of any of its instances, or one it defined itself,
without an instance:

| Call | Returns | Refusals |
|---|---|---|
| `globalValue(global)` | its value | `ForeignHandle` |
| `setGlobal(global, value)` | nothing | `ForeignHandle`, `Immutable` (a const global), `ValueMismatch` |
| `globalType(global)` | its `GlobalType` | `ForeignHandle` |
| `tableSize(table)` | its size in elements | `ForeignHandle` |
| `tableGet(table, index)` | the `Ref` at `index` | `ForeignHandle`, `OutOfBounds` |
| `tableSet(table, index, ref)` | nothing | `ForeignHandle`, `OutOfBounds`, `ValueMismatch` |
| `growTable(table, delta, init)` | the old size | `TableGrowthError`: `ForeignHandle`, `InitValueMismatch`, or a `Refusal` |
| `tableType(table)` | its `TableType`, its minimum the current size | `ForeignHandle` |
| `memorySize(memory)` | its `MemorySize`, in pages and bytes | `ForeignHandle` |
| `memoryType(memory)` | its `MemoryType`, its minimum the current size in pages | `ForeignHandle` |
| `memoryRange(memory, offset, length)` | a view of its bytes | `ForeignHandle`, `Shared`, `OutOfBounds` |
| `memoryView(memory)` | a view of all its bytes, empty for an empty memory | `ForeignHandle`, `Shared` |
| `memoryBytes(memory)` | a `MemoryBytes`: where its whole view is renewed from, with no look-up | `ForeignHandle`, `Shared` |
| `growMemory(memory, deltaPages)` | the old size in pages | `MemoryGrowthError`: `ForeignHandle`, or a `Refusal` |

A refused call changes nothing. A value is checked as a call's arguments are: of the global's type, or
of the table's element type, a reference of another heap or one naming what the store does not hold
included (`ValueMismatch`; `InitValueMismatch` for `growTable()`'s `init`). `growTable()` goes through
the guest's own path: it is charged against `maxTableElements` and refused as `table.grow` would be
(`TypeMaximum`, `Limit`, `HostMemory`). A refusal while a call into the store runs (a host function
growing a table) belongs to that call: it is recorded in the call's `refusedGrowth.table()`, as a refused
`table.grow` of the guest's is, and a `CallError` the call ends with reports it. Types are in their
store's form, as `Function::type()` is: a concrete heap names a type of the store. An `exnref` that
`globalValue()` or `tableGet()` returns is escaped (see *Exceptions*).

**A null reference is its hierarchy's bottom.** A null's static type is erased at run time, so every engine
stores a null as the bottom of its hierarchy, with type index 0: `NoFunc` for a function reference,
`NoExtern` for an external one, `NoExn` for an exception reference, `None` for one of GC's any hierarchy (a
struct's, an array's, an `i31ref`'s). A null funcref therefore reads back
with heap `NoFunc`, whether a guest made it (`ref.null func`, `ref.null $t`, a default) or a host passed
it, from `globalValue()`, `tableGet()`, a call's results and an exception's payload alike. A null a host
passes in, an argument, a host function's result, a table's, global's or payload's value, may name any
heap of its hierarchy, `Func` or a concrete type included: it is checked as above, then stored as the
bottom. Compare a null by its `kind` (`RefKind::Null`), or by `heap` against the bottom, never against the
heap the host passed in. Beware `Ref {}`: its kind is `Null`, but its heap defaults to `Func`, so it is a null a
host may pass, not a stored one, and it never equals what comes back; the stored null funcref is
`Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeapType::NoFunc } }`.

`growMemory()` is `memory.grow`'s path, as `growTable()` is `table.grow`'s: charged against
`maxMemoryBytes`, refused alike (`TypeMaximum` past the memory's maximum or its address type's reach,
`Limit`, or the memory's own `Embedder` or `HostMemory`), and a refusal during a call is recorded in its
`refusedGrowth.memory()`. Each growth error is a variant of what its call can produce, so a `Refusal`
alternative always means the guest's own refusal: `MemoryGrowthError` is `ForeignHandle` or a `Refusal`,
`TableGrowthError` adds `InitValueMismatch`. A view of a memory (`memoryRange()`, `memoryView()`, or
`Instance::memoryRange()`) is valid until the next call into the store or grow of that memory; a view
of length 0 is valid at any offset.

`memoryView()` is `memoryRange()` of the whole memory, one look-up for a caller that reads and writes many
times before it next calls into the store. `memoryBytes()` goes one further, for a caller that renews a view
of the same memory on every call (a component's direct call, below): its `MemoryBytes` is looked up once and
gives the memory's current view with `view()`, which follows the memory as it grows and moves. It is
copyable and may outlive the store, keeping the store's alive-token as a handle does: once the store is gone,
`view()` fails with `StoreDeleted` and reads nothing of it.

`Store::function(ref)` names the function a funcref refers to, one read from a table or a global,
returned by a call or passed to a host function, as a `Function` to call or to ask the type of, an
element-segment function no instance exports included. It refuses a null reference
(`FunctionRefError::Null`), a reference to a host object or an exception (`NotFunction`), and an
address at which the store holds no function (`UnknownAddress`). A reference names no store, only an
address, so one of another store at an address this store holds a function at names this store's
function: pass a reference of this store.

The store also defines entities without an instance, to bind to an import or share between instances:

| Call | Returns | Refusals (`DefineError`) |
|---|---|---|
| `define(type, function)` | a `Function` | `InvalidType`, `LimitExceeded` (`Types`), `HostMemoryExhausted` |
| `defineMemory(type)` | a `Memory` of `type.limits.min` zeroed pages | `InvalidType`, `LimitExceeded` (`Memories`, `MemoryBytes`), `AllocationFailure`, `HostMemoryExhausted` |
| `defineTable(type, init)` | a `Table` of `type.limits.min` elements, each `init` | `InvalidType` (`NonReferenceElement` too), `ValueMismatch`, `LimitExceeded` (`Tables`, `TableElements`), `AllocationFailure`, `HostMemoryExhausted` |
| `defineGlobal(type, value)` | a `Global` of `value` | `InvalidType`, `ValueMismatch`, `HostMemoryExhausted` |

A defined memory or table takes a module's own path: the same charges against the store's limits and
the same refusals, every size checked before a byte or element is allocated. A minimum above its
maximum, or past what its type reaches, is `AllocationFailure { …, TypeMaximum }`; a maximum
past that reach is clamped to it, and to the store's limit, not allocated. An initial value is checked
as `setGlobal()`'s and `tableSet()`'s are, before anything is charged. A global charges no limit, as a
module's does not: its globals are bounded only by the decoder's limits, so an embedder that defines
globals on a guest's behalf bounds them itself. Types are in store form. A type the host may not
define is refused, with nothing added, as `InvalidType`: `ConcreteTypeIndex` when it names a concrete
type index (only a module's own types may), `BottomHeap` when it names the bot heap (the validator's
own type, which no module may declare), `GarbageCollectionHeap`, the C API's alone, whose type constructors
refuse a heap of GC's any hierarchy (any, eq, i31, struct, array, none) until P17b while the C++ api defines such
entities (*Garbage collection*), `ObjectsUnrooted` for a struct or an array type in a store whose engine runs no
garbage collection (no engine since P20b: the compiled one's frames root no object before it), `PageSize` for a memory whose page size custom-page-sizes
does not admit (1 byte and 64 KiB are the two it does). Each define adds its entity in one step that
leaves the store unchanged when the host runs out of memory, which is then `HostMemoryExhausted`; a
memory's bytes and a table's elements are allocated before that step, and their exhaustion is
`AllocationFailure { …, HostMemory }`. A shared memory belongs to no store, so `defineMemory()` refuses a
shared type as `InvalidType { Shared }`: see *Shared memories*.

## Shared memories

With `Feature::Threads` enabled, a module may declare or import a shared memory (`(memory 1 16 shared)`) and
use atomics, `memory.atomic.wait32`/`wait64` and `memory.atomic.notify` on it. Every engine runs them: the
reference interpreter, the fast interpreter under every dispatch, and the compiled engine on x86-64 and arm64,
in explicit and guard-page mode. A store with a poll observer needs a compiled engine built with
`EngineConfig::observerPolls` set to `ObserverPolls::Emitted` for a module that has atomics
([threads.md, Observer polls in compiled code](threads.md#interrupts-and-the-slice)). [threads.md](threads.md)
has the memory model, waiting and notifying, the determinism lanes and what is left.

**One store per thread.** A store stays one unit used by one thread at a time (see *Threads*); what several
threads share is a memory, never a store. Each agent is a store of its own on its own thread, instantiating its
module there, and every store that binds one shared memory holds that memory itself.

A shared memory belongs to no store. `SharedMemory::create(engine, type, options)` makes one for the stores of
an engine; `Imports::define(module, name, sharedMemory)` binds it to an import, and every store that
instantiates with it imports the memory itself, once, on whatever thread that store runs. A module's own shared
memory is reached with `Instance::sharedMemory(name)`, which binds into another store's imports the same way. A
`SharedMemory` is a copyable handle that keeps the memory alive: the memory outlives every store that holds it.

| Call | Returns | Refusals |
|---|---|---|
| `SharedMemory::create(engine, type, options)` | the memory, `type.limits.min` zeroed pages | `InvalidSharedMemory` (`ThreadsDisabled`, `Unshared`, `NoMaximum`, `PageSize`), `AllocationFailure` |
| `sizeBytes()`, `effectiveMaximumPages()` | its size now; the most pages it may reach | none |
| `grow(deltaPages)` | the old size in pages | `MemoryGrowthError`: a `Refusal` |
| `read(offset, into)`, `write(offset, from)` | nothing | `OutOfBounds` |
| `atomicLoad<T>(offset)`, `atomicStore<T>(offset, value)` | the value; nothing | `Unaligned`, then `OutOfBounds` |
| `notify(offset, count)` | how many waiters it woke | `Unaligned`, then `OutOfBounds` |

A shared memory reserves its *effective maximum* once and never moves: its declared maximum, clamped to
`SharedMemoryOptions::maxBytes` (4 GiB by default) for one the host creates, or to what is left of the store's
`maxMemoryBytes` for a module's own, and to the address space the host can reserve. A grow past it fails, as
`memory.grow` may; `effectiveMaximumPages()` reports it, and a module's own memory notes the clamp in its
defining store's `GrowthRecord` (`sharedMaximum()`). `SharedMemoryOptions::maxWaiters` (65,536) caps the agents
waiting on it at once; one more traps `WaiterLimitExceeded`.

**Accounting** happens once, when the memory is created. The store whose module defines it charges one memory
against `maxMemories` and its effective maximum's bytes against `maxMemoryBytes`; a store that imports it
charges one memory and no bytes; one the host creates is charged to no store, `SharedMemoryOptions::maxBytes`
capping it instead. A grow, by any agent or by `SharedMemory::grow()`, charges nothing more: grows arrive from
many stores' threads, and charging one would change a store's counters from another store's thread. A refused
grow is recorded in the growing store's `GrowthRecord`.

Its bytes are never a span, which the agents' writes would race with: `Store::memoryRange()`, `memoryView()`
and `memoryBytes()` refuse a shared memory with `MemoryAccessError::Shared`, and `Memory::sharing()`
tells a handle's kind before asking. `read()` and `write()` copy in relaxed steps, as a guest's plain accesses
do; `atomicLoad()` and `atomicStore()` (1, 2, 4 or 8 bytes) are sequentially consistent, as the guest's atomics
are. A host function reaches its caller's shared memory as a handle with `callerSharedMemory(context, index)`;
`callerMemory()` answers `std::nullopt` for one. An unshared memory stays bound to its store: another store's
import of it is `ForeignImport`.

**Waiting.** `StoreOptions::waitPolicy` decides what a guest's wait does: `Block` (the default) parks the
thread until a `notify`, its timeout or an interrupt; `Trap` traps `WaitNotAllowed` before it compares, for a
thread that must never park. `StoreOptions::waitEnvironment` is what the store parks through and measures
deadlines on: by default the store's own `SystemWaitEnvironment`, which parks on the futex where the host has
it (Linux), so that `interrupt()` ends a parked wait at once, and elsewhere in slices of
`EngineConfig::waitInterruptSlice` (1 ms), so that it ends within one slice; an embedder may pass one that
parks on another wake seam (`SystemWaitEnvironment::create(ParkWake::Pipe)`), or a test's clock. An
environment parking on a seam serves one store at a time: a second thread parking on it is a contract
violation. The host's `notify()` wakes each waiter through the
environment of the store that parked it. *Interrupts and poll sites* has how an interrupt ends a parked wait,
and what each environment's latency is.

## Calls and re-entrancy

**Typed calls.** A host calls a guest function whose signature it knows as a C++ function: a `TypedCall`, which checks
the function's type once:

<!-- example: examples/website/typed_calls.cpp#typed-call -->
```cpp
auto const step = instance.typed<int32_t(int64_t, double)>("step"); // or store.typed<...>(function)
if (!step)
    return report(step.error());               // TypedCallError: no such function, or another signature
auto const result = step->call(store, 7, 0.5); // std::expected<int32_t, CallError>
```

The C++ types are `int32_t`/`uint32_t`, `int64_t`/`uint64_t`, `float`, `double`, `V128` and `Ref`; a function of no
result is `void(...)`, one of several returns a `std::tuple`. `TypedCall::call()` does what `Store::call()` does, with
the same limits, polls, traps and errors, and copies freely. On the compiled engine the outermost call of a thread
runs straight into the function, some twenty times faster ([performance.md](performance.md)). These calls take
`Store::call()`'s path inside, and its time:

- the first on a thread, and the first after the store gained code, a host function or a tag;
- one made from a host function through the store, while an `InvocationScope` is open, or on a fiber (a re-entry
  callable's call back takes a lane of its own: "Calling back from a host function", below);
- one of a signature with a `Ref`, whose store is checked;
- every one in a store with a poll observer, on an interpreter, or on the main thread of FreeBSD.

Unlike `Store::call()`, which runs the guest under the IEEE defaults whatever the host set, a typed call that runs
straight into the function finds the calling thread's floating-point control as the host left it, as Wasmtime's calls
do: a host that changes the rounding mode, or flushes subnormals to zero, restores the defaults before a typed call, or
its guest computes under its setting. (The owner's decision on #385, 2026-12-18: the check cost 1.4 ns of a call on
x86-64, where reading MXCSR is slow.)

A thread that calls compiled code by turns with another pays the first-call price at each turn: one store's lane serves
one thread at a time.

**Generic calls.** `Store::call(function, args, results)` takes and returns `Value`s, for a signature known only
at run time. It is the one checked entry into the guest, which
`Instance::call()` (once it found its store alive) and a host function's `HostContext::invoke()`
share. It needs no instance: it calls a host function `Store::define()` added as readily as an exported
one. Arguments are checked against the function's params, and the result
slots against its results, before any guest code runs (`ArgumentMismatch` otherwise). Calls are
re-entrant: a host function may call back into this or another instance of the store, within the call
that called it. A failure in a nested call stays nested unless the host function returns it, and an
instance stays callable after a trap.

Every call and every instantiation is an *invocation*, and so is every `HostContext::invoke()` within
one. `StoreLimits::maxNestedInvocations` bounds how many are in progress at once; one more traps with
`CallStackExhausted`. A component-model call that crosses from one core instance to another through a
host adapter takes one invocation per crossing (the adapter's `invoke()`), so a chain of N crossings
nests N + 1 invocations, within the same limit. The frames of every invocation in progress share one
stack budget (`maxStackValues`), one call depth (`maxCallDepth`: a Wasm frame a host function's
`invoke()` reaches is one deeper than the frame that called the host) and one step budget (`maxSteps`,
opened by the outermost).

**One invocation across calls.** A component call is several core calls: `realloc`, the callee and
`post-return`. `Store::openInvocation()` returns an `InvocationScope` (move-only) that holds one
invocation open across them until it is destroyed: every call made through the store with no other
call running shares its step budget and one `GrowthRecord` (read with `refusedGrowth()`, and reported
as each failed call's `refusedGrowth`), and is the one outermost invocation for `maxNestedInvocations`,
counted while it runs, the scope counting none of its own. Each hop a host function makes back into the
guest counts one more, as ever. A scope opened from a host function while a call runs holds a record of
its own for the calls the host function makes in it, while the budget stays the call's; the outer
call's refusals stay in the outer record. A scope opened while another is open at the same depth joins
it and changes nothing. An instantiation made in a scope shares its step budget, its start function
included, but keeps its refused grows to itself. Destroying a scope while a call made in it still runs
is a contract violation (checked); destroying it after its store is fine, and does nothing.

`Store::openBoundInvocation(key)` opens the same invocation as a `BoundInvocationScope`, for a caller the
store is known to outlive, one that opens and closes it within one call of its own: it keeps no alive-token,
so opening and closing it counts no reference, and it is neither copied nor moved. Its `BoundInvocationKey`
is a passkey only the component runtime makes: `ComponentRuntimeAccess`'s factory is private to
`runtime::DirectCall`, which `ComponentInstance::callDirect()` constructs once it has refused a store that is
gone, so no embedder holds one past its store; an embedder opens an `InvocationScope`.

**Polling host work.** Host work done on a call's behalf (a component call's copies and transcodes)
polls with `Store::poll(BulkGranule { bytes })` at least every `BulkPollBytes` (65536) bytes, from a
host function or inside an `InvocationScope`: it notifies the observer at `PollSite::HostBulk`, checks
the interrupter, and charges `max(1, bytes / BulkPollBytes)` steps against the invocation's budget,
whole or not at all (`stepsCharged()`, the `host bulk` row below). It fails as a call would: with
`Trap { Interrupted }`, else `Trap { StepLimitExceeded }`.

**Typed host functions.** A host function whose signature is known when it is written is a `makeTypedHostFunction()`
([typed-host-functions.md](design/typed-host-functions.md)): its C++ signature is its type, and compiled code calls it
natively, its arguments in registers, with none of the generic path's tagged values, virtual call or result check.

<!-- example: examples/website/typed_calls.cpp#typed-host-function -->
```cpp
imports.define("env",
               "add",
               FuncType { .params = { i32, i32 }, .results = { i32 } },
               makeTypedHostFunction<int32_t(int32_t, int32_t)>(
                   [](int32_t a, int32_t b) noexcept { return a + b; }));
```

- Its types are 32- and 64-bit integers of either sign, `float`, `double` and `V128`; a result is `void`, one of them,
  or a `std::tuple` of them. A signature with a reference does not compile: such a host function is a
  `makeHostFunction()`.
- A callable that takes the arguments alone is a **leaf**: it cannot reach the store, so its call settles nothing and
  costs about as much as a C++ call through a pointer. One that takes a `HostContext&` first is a **context
  callable**, with `invoke()`, `addException()`, `callerMemory()` and the rest; its call settles the budget and opens
  the host call's scope, as a generic one does.
- Either may return its result, or a `std::expected<Result, Abrupt>` to end the call abruptly, as a generic one does
  (below). A context callable's `Thrown` must name an exception the store holds, as a generic one's must; a leaf,
  which cannot add one, throws none: its `Thrown` is a `HostFailure` of `ResultMismatch`.
- Every engine runs it: an interpreter through its generic call. Its type is checked against the import's at
  instantiation, as any host function's.
- A leaf's call leaves the floating-point control as the host left it, as a typed call into the guest does
  (the owner's ruling for #385 and #416); a context callable's scope restores the defaults, as a generic one's does.

**Calling back from a host function.** A host function that calls back into its guest at a typed call's price is a
**re-entry callable**: a typed host function whose callable takes a `ReentryContext&` first. The context offers typed
calls back into the store and the caller's memory (`callerMemory()`), nothing else, so its call, like a leaf's, settles
nothing: the budget stays lent to the compiled code that called it, and a call back runs straight on it, through the
re-entry lane, with none of the checked call's bookkeeping. On x86-64 a hop, guest to host to guest, costs fewer
instructions and less time than Wasmtime's `wasmtime_func_new_unchecked()` host function calling back through
`wasmtime_func_call_unchecked()` ([performance.md](performance.md), `nested-calls`).

<!-- example: examples/website/typed_calls.cpp#reentry-callable -->
```cpp
auto ping = std::optional<TypedCall<int32_t(int32_t)>> {}; // made once the guest is instantiated
imports.define(
    "env",
    "pong",
    FuncType { .params = { i32 }, .results = { i32 } },
    makeTypedHostFunction<int32_t(int32_t)>(
        [&ping](ReentryContext& context, int32_t value) noexcept -> std::expected<int32_t, Abrupt> {
            return ping->call(context, value + 1); // std::expected<int32_t, Abrupt>
        }));
```

- `TypedCall::call(ReentryContext&, …)` returns `std::expected<R, Abrupt>`, ending as `HostContext::invoke()` does,
  so the host may return its error as its own: a `Trap` or `HostFailure` as it is, and a `Thrown` as the store's live
  exception, pinned for the host's call, which throws it on into the outer guest by returning it, with no copy. A
  `TypedCall` of another store is `HostFailure` of `ArgumentMismatch`, and nothing runs.
- Every signature a `TypedCall` takes calls back so, but one with a `Ref`, which takes the checked path. So does a call
  back the lane does not admit, unchanged in its result and its limits: on an interpreter; at the nesting limit; with
  the step budget held by an `InvocationScope`; on a store with a poll observer or a paused collection; on a stack that
  unwinds; where the entry no longer fits on the native stack; and the first after the store gained code, a host
  function or a tag. Which way a call back went shows in nothing but the time.
- A call back runs under the floating-point control the host left, as every typed call does (the owner's ruling for
  #385 and #416), on the stack the host was called on, a fiber's included.
- The callable may capture anything but the store: a call into the store from a re-entry callable, other than through
  its context, is refused, as a leaf's is (below).

The general form is `TypedCall::call(HostContext&, …)`, for a context callable or a generic host function: it calls as
`HostContext::invoke()` does, the arguments and results converted, with the same `std::expected<R, Abrupt>`. A host
that needs more of the store than calls back and its caller's memory (`addException()`, a `RootScope`, `used()`) is a
context callable and calls back this way, at the checked call's price. `TypedCall::call(Store&, …)` of a captured store
works from a context callable too, ending as `Store::call()` does with a `CallError`: an uncaught exception is copied
out, and a host that throws it on adds it again (`HostContext::addException()`).

A leaf takes no context, and its call leaves the budget lent too: a leaf that captured the store and calls into it
(`Store::call()`, `TypedCall::call(Store&, …)`) is refused before anything runs or is charged, with a `HostFailure` of
`LeafReentry` (`CallFailure::HostFailure` through the store), the owner's ruling for #416. It is refused on every
engine: an interpreter, which lends no budget, closes the store to calls while a leaf or a re-entry callable runs. The
store goes on.

**Generic host functions.** Host functions are `IHostFunction`s; a typed one (above) takes and returns C++
numbers. The generic `makeHostFunction()` of a `noexcept` callable is for the rest: a signature known only at run
time, or one with a reference. A generic host function reads its arguments, writes its results, or ends the call
abruptly; a typed one returns its results, or ends the call abruptly the same way:

- `Trap`: ends the call as a trap. `Trap { TrapCode::HostTrap, subject }` is reserved for the
  embedder (WASI's `proc_exit`, say, with the exit code as subject): every engine hands it back
  unchanged, subject included.
- `HostFailure { HostFailureKind::Embedder, code }`: the host function failed on its own account.
- `Thrown`: throws an exception of the store into its Wasm caller, whose handlers may catch it.

Results not of their types, a thrown exception the store never allocated, or a host write of the wrong
type is a `HostFailure` of `ResultMismatch` or `ArgumentMismatch`. `HostContext` reaches the store
read-only (`store()`); a host writes only through its checked members: `invoke()`, `addException()`,
`callerMemory()` (valid until the next grow or invoke) and `markEscaped()`.

**Out of memory.** Where the host runs out of memory before anything is added to the store
(`Engine::load()`, `Store::instantiate()` while it prepares, `Store::define()` while it reserves, and
`defineMemory()`, `defineTable()` and `defineGlobal()` wholly, as each adds its entity in one step that
leaves the store unchanged when it fails), the call is refused with `HostMemoryExhausted`. Once the store is being changed (an instantiation
committing, a host function being added, a call running) the calls are `noexcept`, and running out of
memory terminates the process: the store is not exception-safe midway through a change. That holds on
a component thread's fiber too (P12): the scheduler catches what escapes a thread's entry on its fiber and
rethrows it on the thread's resumer, never across the switch, but every resumer in production (`liftCall()`
and `canonLift()`) is `noexcept`, so the process terminates one frame later there. The rethrow keeps a fiber
switch free of an unwinding exception; it makes no call exception-safe.

MSVC's debug STL (Debug builds with MSVC or clang-cl) allocates a container proxy inside container
constructors that are `noexcept`, so there even a refusal before the store changes is an allocation
failure in a `noexcept` frame: the process terminates instead of returning `HostMemoryExhausted`. Release
builds with MSVC, and every other standard library, refuse as described; the memory suite's
`[host-memory]` cases check it everywhere but on MSVC Debug.

## Errors

`Engine::load()` fails with a `LoadError`: `ModuleTooLarge` (before a byte is decoded),
`HostMemoryExhausted`, a `DecodeError`, a `ValidationError`, `ContextSlotImportsRefused` for a list of context slot
imports that does not fit the module, or `CompileLimitExceeded` when lowering it
for the interpreter would exceed one of its limits (`CompileLimit`). That refusal names the limit, the
function it came at (its index in the code section, or `ModuleLevel`), and what was asked for and allowed,
in the limit's unit:

<!-- compile-limits:begin -->
- **compile budget** (bytes): what lowering a module holds at once, its code included; LoadLimits::maxCompileBytes, and raising it lifts the refusal.
- **frame slots** (slots): the slots of one function's frame, at most 2^32 - 1; only decode limits raised far past their defaults admit a function past it.
- **code words** (words): the code words of one function, which 32-bit branch targets reach; only a body limit raised past a gigabyte admits a function past it.
<!-- compile-limits:end -->

The block is generated from `api::CompileLimitTable`, which the `isoline` tool's messages read too.
`isImplementationLimit()` tells a refusal that raised `LoadLimits` would lift; of the compile limits, only
the budget is one. A module that uses a proposal the engine does not enable is refused
with the error the spec suite expects of an engine without it (an unknown opcode, a malformed section
id, a second memory), and `requiredFeature()` names the proposal; the message appends it:
`illegal opcode 0c (simd not enabled)`. Enabling it, closed over its prerequisites, gets the module past
that point, where another proposal may be named.

A failed call is a `CallError`: its `detail` says how it ended, `failure()` reduces it to the
`CallFailure` an embedder branches on, and `refusedGrowth` holds this call's own first refused
`memory.grow` and `table.grow` (never a nested call's):

| `CallFailure` | `detail` |
|---|---|
| `Trap` | a `Trap` of any code but `Interrupted` |
| `Interrupted` | `Trap { TrapCode::Interrupted }`: the interrupter stopped the call, or had before it began |
| `HostFailure` | a `HostFailure` a host function the guest called returned |
| `UncaughtException` | an `UncaughtException`: the exception's tag and payload, copied out of the store |
| `ArgumentMismatch` | a `ValueMismatch`: the call was refused before it entered the guest |
| `ForeignHandle` | a `ForeignHandle`: the function is another store's, or a store's that is gone; nothing ran |
| `StoreDeleted` | a `StoreDeleted`: the instance's store is gone; nothing ran |

`Store::instantiate()` fails with an `InstantiateError`: `EngineMismatch`, `ImportCountMismatch
{ expected, given }` (`instantiateByPosition()` only), `ForeignImport { index }`,
`LinkError` (`UnknownImport` for an import with no definition, `IncompatibleImportType` for one of
another kind or type, `ContextSlotMismatch` where the module's code makes a component's `context.get` or
`context.set` itself and its import is given any other function), `LimitExceeded { limit }` (the instance would
exceed one of the store's limits, checked before anything is allocated), `AllocationFailure { kind, reason }`,
`HostMemoryExhausted`, or a `CallError` when initializing it (a segment, the start function) failed as a call
does; that error's `refusedGrowth` is the start function's.

Contour's `IWasmBackend` contract maps onto these as follows:

| Contour | Isoline |
|---|---|
| `CallFailure::Trap` | `CallFailure::Trap`, or `UncaughtException` |
| `CallFailure::Interrupted` | `CallFailure::Interrupted` |
| `CallFailure::MemoryGrowthRefused` | `CallFailure::Trap` with `refusedGrowth.memory()` `Limit` or `Embedder` (a hosted memory refuses as `Embedder`) |
| `CallFailure::HostFailure` | `CallFailure::HostFailure` |
| `OutOfMemory` at instantiation | `LimitExceeded { Limit::MemoryBytes }`, or `{ Limit::TableElements }` for a table |

### Failed checks

A precondition the embedder breaks (a handle used after its store is gone, an engine configured with a
feature set not closed over its prerequisites) is a programmer error, not an error value: the check
reports it and ends the process. Host misuse that C input can reach stays an error value. A check
reports through one of two channels:

- `Require()` reports through core-cpp's `core::setFailHandler()`, whose handler an embedder may
  replace, then aborts.
- Where the compiler has C++26 contracts (GCC 16.2 and later; `docs/language-features.md`), the checks
  of `noexcept` functions are contracts, and some declarations carry a `pre` or `post` of their own
  (`Engine`'s constructor, the handles' `type()` and store accessors). They report through the compiler's
  contract violation handler instead (GCC's default prints the condition to standard error), then
  terminate. An embedder's fail handler does not see them.

A program linking the C++ API (`isoline::core`) may install its own `handle_contract_violation`. Through the
C API's shared library it cannot: `libisoline_c.so` exports `wasm_*` and `isoline_*` alone (`isoline_c.map`,
`local: *`), so it binds its contract checks to the copy of GCC's default handler it links from
`libstdc++exp`, and a handler the program defines is never called there (measured on GCC 16.2.1: a check
failing in such a library prints GCC's report and terminates, the program's handler unseen). A static link of
the C API (`pkg-config --static isoline-c`) is the C++ API's case. A handler that throws is unsupported: every
contract Isoline compiles sits in a `noexcept` function, so the exception terminates the process where
the check failed, and never reaches the embedder. Isoline compiles its contracts under the `enforce`
semantic only, and refuses at configure time a build that would check them under another.

A package built with native contracts links `libstdc++exp`, so its consumer compiles with the GCC release
that built it (16.2 or later) over libstdc++: libstdc++exp's ABI is that release's alone, and a libc++ or
MSVC consumer cannot link it at all. `find_package(isoline)` refuses any other toolchain at configure
time, naming both compilers. Its headers' declarations carry those contracts, so every file that
includes one compiles as C++26, with contracts enabled (GCC 16.2's default there): `isoline::core` asks
a CMake consumer for it, and `isoline/Contracts.hpp` stops a file compiled without contracts with an
`#error`. A consumer that does not use CMake passes `-std=c++26` itself, and adds `-lstdc++exp` after the
library. A program cannot mix a native and a fallback package's objects: each mode's
headers reference a symbol only that mode's library defines, so the link fails.

A consumer may compile with GCC's `-fcontracts-client-check=pre` (or `=all`), which checks a declaration's
`pre` at the call site too. Measured on GCC 16.2.1 with a violation handler that throws, called from inside a
`try` block: the caller-side check runs in a `noexcept` clone of the callee (`<function> [clone
.contract_wrapper]`), so the exception terminates there, and the caller's `catch` never sees it. That holds
with the callee's own check switched off (`-fcontracts-definition-check=off`). A caller-side check under the
consumer's `observe` semantic reports and continues, and Isoline's callee-side check, under its pinned
`enforce`, then terminates. So the flag can add a report, never let a violated precondition through, and
Isoline does not refuse it. A native-lane canary pins this: `isoline_require_canary_client_check` is the
throwing-handler canary with its calls compiled with `-fcontracts-client-check=all`, and every `pre` and
`post` case must end the process from inside the canary's `try`, so a GCC whose caller-side check lets the
exception escape fails CI. No macro tells a translation unit compiled with it from one without (measured),
so `isoline/Contracts.hpp` cannot name it in its `#error`. A
package built on the fallback has none of these requirements (`docs/language-features.md`, "The consumer
side of a native package").

## Limits

A store keeps to the `StoreLimits` of its engine's configuration, or to those its `StoreOptions`
override them with, fixed at construction:

<!-- example: examples/website/store_limits.cpp#override -->
```cpp
auto limits = engine.config().store; // start from the engine's, change what differs
limits.maxMemoryBytes = uint64_t { 2 } << 20;
auto store = Store { engine, allocator, StoreOptions { .limits = limits, .observer = nullptr } };
```

`StoreOptions::limits` replaces the engine's limits whole; `std::nullopt` (the default) keeps them.
An override binds that store alone, and may raise a limit above the engine's as well as lower it.
Limits are no part of `EngineIdentity`, so every store of an engine, whatever its overrides,
instantiates the engine's modules.

A limit set past what the host can hold turns the guest's trap at the limit into the process's
termination (`std::bad_alloc` midway through a call, or a stack overflow). Above all,
`maxNestedInvocations` bounds recursion on the calling thread's stack in every engine, the interpreters
included: each Wasm → host → Wasm nesting takes host stack, so its value must fit that thread's stack.
`Store::create(engine, allocator, options)` checks the store's effective limits (its own, else its
engine's) against the creating thread and reports a refusal as a `StoreError` value: `NativeStackTooSmall`
when the thread's stack cannot hold `maxNestedInvocations` nestings of an interpreter (the measured bytes
per nesting, `runtime::nestedInvocationBytes()`), or when a Deterministic compiled store's grant does not
cover `requiredNativeStack()` of its limits or exceeds what the thread has left; `StackBoundsUnavailable`
when the compiled engine cannot learn where the thread's stack ends (an interpreter's store is then not
checked); `NoBackendForHost` for the compiled engine on a host without a backend; `HostMemory` when the host
refuses the address space of a compiled store's dispatch rows (`maxFunctionInstances`). An embedder whose limits
come from its input calls it. Mind a small main thread: Windows gives its main thread 1 MiB, which the default
`maxNestedInvocations` of 100 does not fit on a debug or MSVC build's interpreters (13 KB a nesting), so
`Store::create` refuses default limits there with `NativeStackTooSmall`. Ask it to fit them instead:

<!-- example: examples/website/stack_fit.cpp#stack-fit -->
```cpp
auto options = StoreOptions {};
options.stackFit = StackFit::FitToThisThread;
auto store = Store::create(engine, allocator, options);
```

With `StackFit::FitToThisThread`, `create` sets `StoreOptions::reservedStackBytes` aside below its own frame
and lowers `maxNestedInvocations` to the most nestings the rest of the thread's stack holds; it refuses
(`NativeStackTooSmall`) only a thread that holds not one nesting after the reserve, or, for a Deterministic
compiled store, not its grant. The grant is the embedder's to choose, is never lowered, and is no nesting's:
it is checked against the thread's whole stack, the reserve not set aside for it, as without the fit. `Store::limits()` reads the depth it chose.
Fewer nestings only make a deep Wasm → host → Wasm recursion trap sooner (`CallStackExhausted`). Where the
thread's bounds are unknown, the fit does nothing: `create` behaves exactly as without it (an interpreter's
store unchecked, the compiled engine refused with `StackBoundsUnavailable`). The default `StackFit::AsGiven`
keeps the limits as given and refuses them where they do not fit; the constructor fits nothing and requires
it.

The reserve, `DefaultReservedStackBytes` (64 KiB) unless set, is the stack no nesting's measurement counts:
the embedder's frames between `create` and its calls into the store (an event loop, a toolkit's dispatch),
however much deeper those calls are made, and the frame of the deepest host function on top of the last
nesting. Raise it for deep call stacks or host functions with large buffers on the stack: the interpreters
have no runtime stack guard, so a frame the reserve does not cover overflows the thread's stack, which is a
crash, not a trap.

The fitted depth is measured on the creating thread: it holds on any thread that calls into the store with
at least as much stack left. A store may move between threads between calls, but one that does is created on
the thread with the least stack. Isoline sets no `/STACK` or other link option for its consumers: an
executable's stack is its own, and a linked size serves only the main thread, where the fit serves every
thread. Otherwise, create and run the store on a thread of a larger stack. The constructor checks only what
its executor cannot be made without, and treats a refusal as a contract violation.

Each count or size caps the whole store; each refusal names its `Limit`. `Store::used(limit)` reads
what the store holds of one: the counts and sizes of its entities; the frames' stack values and the
invocations in progress (0 between calls); and for `Steps`, the steps the latest outermost call or
instantiation took, the invocations nested in it included, kept after it ended. `CallDepth` reads 0, as
the executor counts it while it runs. A limit the guest reaches at run time traps (`CallStackExhausted`,
`ExceptionLimitExceeded`, `StepLimitExceeded`) or makes a `grow` return -1 (`Refusal::Limit`); one an
instantiation would exceed refuses it with `LimitExceeded`. The defaults:

<!-- limits:begin -->
- `maxCallDepth` (call depth): 10000 frames
- `maxStackValues` (stack values): 4194304 values
- `maxNestedInvocations` (nested invocations): 100 invocations
- `maxMemoryBytes` (memory bytes): 4294967296 bytes
- `maxTableElements` (table elements): 10000000 elements
- `maxMemories` (memories): 10000 memories
- `maxTables` (tables): 100000 tables
- `maxInstances` (instances): 10000 module instances
- `maxExceptions` (exceptions): 65536 exceptions
- `maxExceptionValues` (exception values): 1048576 values
- `maxTypes` (types): 1000000 type units
- `maxTags` (tags): 1000000 tags
- `maxSteps` (steps): unlimited
- `maxFunctionInstances` (functions): 4194304 functions
- `maxGcHeapBytes` (GC heap bytes): 1073741824 bytes
- `maxHostRoots` (host roots): 65536 roots
<!-- limits:end -->

The block is generated from `runtime::LimitTable` and `StoreLimits {}`; `PublishedLimits.docsMatchTables`
fails, printing the block as it should read, when the two part. A frame costs its static size against
`maxStackValues` (params, locals, its most operands, its deepest label nesting, and 1; a host frame its
params, results and 1), so the call that exhausts the stack is the same in every engine. `maxSteps`
counts the steps each poll site charges (below); every outermost call and every outermost
instantiation outside any `InvocationScope` starts a fresh budget, while one made inside a scope shares
the scope's, its start function included, and an instantiation a host function makes shares the budget
of the call that reached it. The default is no limit.

`maxFunctionInstances` caps the host functions a store defines and every instance's own together; an
instantiation past what is left is refused `LimitExceeded{Functions}` before it changes the store, and a
host function past it likewise. A store of the compiled engine reserves address space for that many
dispatch rows when it is made (24 bytes a function: 96 MiB by default, through `EngineConfig::virtualMemory`),
and commits it a page at a time as functions are added; `Store::create()` refuses `StoreError::HostMemory`
where the host will not reserve it, and a page the host will not commit refuses the instantiation or host
function that needed it `AllocationFailure{Func, HostMemory}`, before the store changes. The reservation is
never clamped to the host, so the limit means the same everywhere; it counts against an address-space limit
(`RLIMIT_AS`) whole, so a process of many compiled stores under such a limit lowers `maxFunctionInstances`. A
store of an interpreter reserves nothing.

`LoadLimits` bound loading: `maxModuleBytes` (64 MiB), and the decode limits of
`binary::DecodeLimits` (function body size, locals, operand height and the rest), so that what loading
holds is linear in the module's size.

A type's units against `maxTypes` are what it holds (its params and results, its fields, or an array's one
element type) plus its supertype display: depth + 1 TypeIds, where a type without a declared supertype is at
depth 0 and a sub type one deeper than its supertype. `DecodeLimits::maxSubtypeDepth` (63, wasm-tools'
limit) refuses a deeper chain with `SubtypeHierarchyTooDeep`; an embedder may lower it but never raise it,
as a larger value reads as the ceiling `binary::MaxSubtypeDepth` (63). So a type's display costs at most 64
units, and the store's displays together at most `maxTypes`.

Validating a body takes time linear in its size times the widest signature it names: an instruction that
takes or gives a whole signature's operands (a call, a block's params, a branch) costs time in its arity,
which `maxParams` and `maxResults` bound. Branches check their label's operands in place, never popping
and pushing them. `br_if`, `br_on_null` and `br_on_non_null` leave the label's types in the operands'
slots, as the spec's pop and push would, and the validator remembers one thing: which label type list the
top was last checked against, at which height. A branch through that same type list at that height costs
O(1) until an operand beneath the top is popped; any other type list is checked in full, and becomes the
one remembered. So the cost is one check per change of label type list: `br_if 0` and `br_if 1`
alternating over two equally wide labels check each time. A `br_table` checks all its labels against one
run of operands, and checks each block its labels name at most once, however the labels alternate; a
label whose block carries the same type list (the same block type) as the label checked before it is
skipped as well.

The refusal order, which a fuzzer comparing engines must expect: `br` and `br_if` look their label up
first, then (`br_if`) pop the condition, then check the label's operands; `br_on_non_null` looks its
label up, requires the label's last type to be a reference, pops the reference, then checks the rest;
`br_on_null` peeks the reference first (only a top that is no reference fails there), then looks its
label up, then pops. `br_table` runs in Isoline's own order: the default label's lookup, the condition,
then each label's lookup, arity and types in turn, and the default label's types last. That differs from
the reference interpreter's, which checks the default label's types first and pops the condition last:
`block (result i32) i64.const 0 i32.const 0 br_table 5 0` is `unknown label` in Isoline and `type
mismatch` there. Every way the operands themselves fail is one `type mismatch`, so which of them fails
first is not observable.

A component is decoded under `component::ComponentLimits`: `maxComponentBytes` (256 MiB), `maxNesting`
(100 scopes, the outermost component counted), `maxDefinitions` (1000000 per component), `maxNameBytes`
(100000) and `maxDecodedItems` (1000000), which counts every definition, nested component and element
of a definition's vectors of the component and all components nested in it, each before it is read.
The decoded pool then holds at most about `maxDecodedItems` × the largest item's size × 2 (vector
growth), plus its copy of the input and the names copied out of it, each at most `maxComponentBytes`.
The largest item is a nested component, its definition and its pool entry: 112 bytes with libstdc++ on
x86-64, so the defaults bound the pool at about 1000000 × 112 × 2 = 224 MB beyond 2 × 256 MiB. The
sizes differ with libc++ and the MSVC STL. Component and instance types are scopes too: `maxNesting` counts them together
with the components around them, the outermost component included, where wasm-tools caps the nesting
of component types (100) apart from that of components, so a type nested 100 deep inside the outermost
component is refused here and accepted there.

Loading a component (`component::api::Component::load`) takes time linear in its bytes, bounded by
the same caps: one decode pass, one validation pass, each charged as it goes (the type caps,
`maxSubtypingSteps`, `maxCoreMatchingSteps`), one SHA-256 pass over the bytes, then each embedded core
module validated decode-only, then one plan step per definition and, only once the whole component
validated and is planned, each module loaded once through the `ICoreModuleLoader` (each within the engine's
`LoadLimits::maxModuleBytes`). Nothing in it is interruptible but the loader, which may refuse a module and so end the
load; an embedder that loads untrusted components lowers `maxComponentBytes` to bound the time, as
Contour's extension host (P9) does for extensions. The loaded modules must be the engine's: a module
of another engine identity, or a validator whose core features are not the engine's, is refused at
load (`CoreModuleEngineMismatch`, `CoreFeaturesMismatch`), so a module cache keys by the engine
identity as well as by the component hash and ordinal. A loader must hand back the module the bytes it
is given hold: each module's imports and exports are checked against what validation found for its
ordinal, names, kinds and types (concrete type indices aside), and a module of another shape is refused
(`CoreModuleShapeMismatch`), the mark of a cache keyed too coarsely.

**A loader passes the context slot imports on.** A program built for `wasm32-wasip3` keeps its stack pointer in the
component thread's context slot 0, which it reaches through imports that the component binds to `canon context.get`
and `context.set`. `ICoreModuleLoader::load()` is given the module's list of such imports (`runtime::ContextSlotImport`:
the import's function index, and what it reads or writes), so that the compiled engine makes each of their calls one
load or store instead of a call. The loader hands the list to `Engine::load(bytes, contextSlots, cancellation)`, or, with
a cache, to `precompileWithProof(bytes, contextSlots)` and `loadPrecompiled(..., contextSlots)`. Most modules have an
empty one.

- The same bytes wired differently are different code. A cache keyed by the component's hash and the ordinal
  (`CoreModuleKey`) tells them apart already. One keyed by the module's bytes adds the list to its key, as
  `cache::CoreModuleSource { .moduleHash, .contextSlots }` does; with the empty list, a component's module shares its
  entry with the same module loaded alone.
- The engine checks the list against the module on every engine: one that is out of order, or names anything but a
  function import of the access's type, is refused `ContextSlotImportsRefused`. A cache that hands out another module's
  bytes meets this, or `CoreModuleShapeMismatch`.
- `Module::contextSlots()` is the list a module was loaded with, on every engine; only the compiled engine's code
  depends on it. `Component::load()` refuses a module of another list, or of none where the component gives one
  (`CoreModuleContextSlotsMismatch`): the first would be wrong, and the second right but slow.
- A compiled module from `Component::coreModules()` that is instantiated by hand needs those imports bound to the same
  context accesses; any other binding is refused (`LinkErrorCode::ContextSlotMismatch`). Such an instance runs under no
  component thread, so it has no slots: a call that reaches one of the accesses ends the process on the interpreters.
  On the compiled engine, a debug build ends it as such an instance is entered; in a release build the accesses read
  and write scratch cells that belong to no thread and hold zero until they are written.

A component store's handles are capped by `maxHandles` (1000000), where the component model's
`definitions.py` caps only each table's indices (2^28 − 1) and has no store-wide cap at all. The cap
counts handle *slots*, every table's together, plus the handles lent to calls in progress: a table
keeps a slot it grew by once the handle in it is gone (`definitions.py`'s array never shrinks, and its
free list hands the slot out again), and gives it back only when the store locks down or goes. So the store's handle
memory is bounded however handles move, at a price the reference does not have: moving handles from
one instance's table to another's can trap `Handles` at a full budget although fewer handles are live,
and a call passing a `list<borrow<r>>` of N handles to another instance costs about 3N: the caller's N
handles, N lends while the call runs, and N slots in the callee's table, which the callee keeps.

A component store (`component::runtime::ComponentStore`) holds every core instance of every component
instance in one core `Store`, of its engine's limits, allocator and interrupter. Instantiating runs the
component's plans on an explicit stack, so nesting takes no host stack, and counts each component
instance (`maxComponentInstances`), core instance (`maxCoreInstances`) and plan step, a frame's slots
included (`maxInstantiationSteps`), before what it counts is created. For the functions that pass a
`stream` or a `future` it also gives each type those ends carry its identity in the store, which calls
then compare: a step per type, inner type and label (and per 64 bytes of a longer label), an interrupt
poll every 1024 of them, and the host bytes of the identities held in `maxLiveValueBytes` until the store
goes. All core instantiations of one
`instantiate` share one invocation, so one step budget, start functions included. A refusal before the
first step (a store already instantiating or calling, code of another engine, imports that do not fit,
no instance left) changes nothing; **any failure after it locks the store down**, as does any failure of
a component call: a trap, an interrupt, the step limit, an uncaught core exception, a host function's
failure, and a nested trap even when a host function swallowed it. A locked-down store runs no guest code
again (`CannotEnter`); core instances alone keep the core contract, staying callable after a trap. The
embedder drops the store and instantiates afresh. **Lockdown gives back at the trap** (P12 D13): as the
outermost entry that locked the store down returns, the store unwinds every component thread still blocked or
suspended in it and releases what they held, rather than at its end; the caller still gets the trap that locked
it down. *Lockdown and core modules* below says what is released, what is not, and what later entries get. One
component call runs in one invocation scope, so the argument `realloc`s, the callee and `post-return` share
one step budget; synchronous re-entrance, a host function calling back into the store, is allowed, and each
such hop is one more nested invocation of the store's core store. Arguments a call lifts are destroyed once
lowered into the callee, so a chain of hops holds one copy of them live at a time. The host running out of
memory during a call (`canonLift`, `callComponentFunction`, a lowered function) terminates the process, as it
does in a core call; `instantiate` reports it as `HostMemoryExhausted`. The one exception is a host call's
records, an asynchronous call's and the list of the stream and future ends among any host call's arguments:
running out of memory for them traps `out of host memory for a host call` (`TrapCode::HostCallOutOfMemory`),
which, unlike the core API's `HostMemoryExhausted` refusal, locks the store down; the host function is never
started.

**Stack per hop.** Each hop takes host stack on the calling thread, more than a core-only nesting does,
so the component store's core store nests at most the lower of `ComponentLimits::maxNestedCalls` (80)
and the engine's `maxNestedInvocations` (100): the component limit only ever tightens the engine's, and an
embedder that chose a lower one for a small stack keeps it. One more traps `CallStackExhausted` and locks
the store down. The thread that calls into a component store needs

    stack >= hops × bytes per hop + reserve

with `hops` the store's nesting limit (the lower of the two), the bytes per hop of the build below, and
a reserve for what the embedder's own frames and the outermost call take (the base column, plus the
embedder's frames).
Measured with `isoline_component_test "Calls.stackPerHop"` (a lowered import of a lifted export
calling itself) and `"Typed.stackPerDirectReentryHop"` (P9's re-entry shape: a guest calling a typed
host function that calls back into the guest on the direct route, `TypedFunction` and `callDirect()`),
each between depth 10 and 40 on every engine the build runs (the reference, the interpreter and, where the
host runs compiled code, the compiled one), each column the largest of them; the margin column takes the
larger of the two hops. The compiled engine's hop is the largest in both clang builds. The rows marked \*
were measured on the reference engine alone and have not been measured again since:

| Build                        | Bytes per hop | Base   | Direct re-entry hop | Its base | 80 hops, 2× margin |
|------------------------------|---------------|--------|---------------------|----------|--------------------|
| clang, release               | 5 712         | 6 272  | 4 592               | 4 336    | 914 KB             |
| MSVC (cl.exe), release \*    | 5 824         | 8 016  | 5 728               | 5 424    | 932 KB             |
| GCC, debug \*                | 8 128         | 10 432 | 9 392               | 8 992    | 1.50 MB            |
| MSVC (cl.exe), debug \*      | 15 760        | 19 584 | 16 160              | 15 760   | 2.59 MB            |
| clang, debug + ASan + UBSan  | 12 768        | 14 752 | 16 288              | 15 872   | 2.61 MB            |

The runtime's own reservation for a hop (`runtime::buildHopCost()`) is twice the clang rows, and
`Calls.hopCostTableCoversThisBuild` holds it to what each build measures.

So 80 hops fit the 1 MiB a Windows thread reserves by default with a 2× margin in release builds, and
fit an 8 MiB Linux or macOS main thread in every build; a debug build on Windows, or an embedder that
raises `maxNestedCalls`, runs component calls on a thread sized by the formula.

**The embedding API.** `component::api` wraps the runtime for an embedder (D7). A `Linker` holds what
components are instantiated with, each under a *path* of extern names joined by `#`: `ns:p/i@0.1.2#f` is
the function `f` of the interface instance `ns:p/i@0.1.2`, and its leading segments make the linker's
instances. It defines host functions (`defineFunction`, a `FunctionTypeSpec` of its own arena's types),
host resource types (`defineResource`), an instance of a store (`defineInstance`), an instance of no
definitions yet (`defineEmptyInstance(path)`, as Wasmtime's `Linker::instance`), a core module (`defineModule`)
and a component (`defineComponent`). Every misuse is a named `LinkerError` and leaves
the linker as it was: a path that is not extern names (`InvalidPath`), one defined already
(`Redefinition`: nothing is replaced), one inside or around another definition (`PathConflict`), a null
function, a type not of the linker's arena, a parameter label that is not kebab-case or repeats, a
resource name not in UTF-8. Once built, a linker is read by any number of stores and threads.

An export is asked for by the same paths (`ComponentInstance::function`, `module`, `resource`, and the typed
bindings over them) and found by the same rule as an import's definition: the exact name, else the highest
semver-compatible version of the interface. A host that asks for `wasi:cli/run@0.3.2#run` so runs a guest built
against 0.3.0.

An import matches the definition of its exact name; else, for an interface name, the highest
semver-compatible version (from 1.0.0 the major, `0.M.x` the major and minor, `0.0.N` only itself); else,
for an instance import that `implements` an interface, that interface. An import Wasmtime would check
against no definition needs none: a type that is no resource, a resource `eq` to one an earlier import
bound, or an instance of only such exports and of instances of them, however deep (WIT's `use
types.{…}`). A defined core module satisfies an import of a module type only as a subtype of it, checked
when the import links, as Wasmtime checks one: its type is read from the module's descriptions and its
type section (`api::Module::types()`, `recursionGroups()`). Types match by subtyping as
wasm-tools decides it, and a mismatch names the import and says why in wasm-tools' words
(`ImportTypeMismatch`); `Linker::resolve` reports every import's outcome without a store. A function's
parameter names are part of its type, as the Explainer compares them, so a host function is matched under
its labels (`ParameterNames::Named`, the default) and two guests under theirs. A host function defined with
`FunctionTypeSpec::names = ParameterNames::Unnamed` names no parameter, as a Wasmtime `func_wrap` names
none: it satisfies an import whatever the import calls its parameters, their count, their types (equal, as
value types are) and the result still compared; a mismatch is reported under the import's parameter name.
The wast runner's spectest defines its host functions so. Host resource
types match by identity: copies of one `HostResourceType` are one resource type, so two imports defined
with copies pass handles between them. `ComponentStore::instantiate` refuses a component of another
engine, an unsatisfied or mistyped import, and an instance of another store before anything runs.

`ComponentInstance::module(path)` and `ComponentInstance::resource(path)` give a core module and a
resource type an instance exports, as Wasmtime's script runner defines a named component's in its linker:
the resource type as a `HostResourceType` another store's linker defines with `defineResource`, a host's
type re-exported being that type, a guest's one identity per store and runtime type, without a host
destructor.

`ComponentInstance::function(path)` gives a function the instance lifts, and as well a host function it
re-exports from its imports (Wasmtime's `restrictions.wast` refuses such a component; the component model
does not). The host calls the latter as a guest would: its arguments are checked against, and its results
built in, the types the instance exports it with, its handles' resources bound as the instance binds them;
the owns among the arguments pass from the host to the host function, which holds them as its arguments,
and the owns it returns pass back, so `hostHolds` counts each as one call through a guest does.

`ComponentInstance::call` lends its arguments and checks them first: a function of another store
(`ForeignFunction`), a locked-down store (`LockedDown`), and arguments not of the function's arena, count
or types, or a handle of another resource type than its parameter's (`ArgumentMismatch`) are refused
without entering a guest or locking the store down. Every failure is a `ComponentCallError` whose
failure is a row of `ComponentCallFailureTable`, which names its detail and what it does to the store:

<!-- component-call-failures:begin -->
- `Trap` (`canonical::Trap`): locked down; component call trapped.
- `Interrupted` (`canonical::Trap`): locked down; component call interrupted.
- `HostFailure` (`isoline::api::HostFailure`): locked down; host function failed.
- `LockedDown` (`std::monostate`): unchanged; component store is locked down.
- `ArgumentMismatch` (`canonical::ValueError`): unchanged; arguments do not match the function.
- `ForeignFunction` (`std::monostate`): unchanged; function or resource of another component store.
- `StoreDeleted` (`std::monostate`): unchanged; component store is gone.
- `Instantiating` (`std::monostate`): unchanged; component store is instantiating.
- `ResourceExhausted` (`canonical::Trap`): locked down; component store resources exhausted.
- `LoopReentered` (`std::monostate`): unchanged; component store loop entered from inside the store.
- `NotResolved` (`std::monostate`): unchanged; component call has no results to take.
- `Cancelled` (`std::monostate`): unchanged; component call cancelled.
- `NoRoomForArguments` (`canonical::Trap`): unchanged; no room in the component store for the call's arguments.
<!-- component-call-failures:end -->

The block is generated from `api::ComponentCallFailureTable`; `CallError.docsMatchTable` fails, printing
the block as it should read, when the two part. An instance or function whose store is gone refuses with
`StoreDeleted` rather than reach it.

A host function (`IHostComponentFunction`) is `noexcept`: it fails by returning a `HostFailure`, which
ends the call and locks the store down; results not of its type are `HostFailure{ResultMismatch}`. An
own handle among its arguments is the host's (lifting removed it from the guest's table). The store keeps
a table of the owns the host holds, as Wasmtime does: lifting an own to the host, as an argument or a
call's result, and `hostResource(Own)` add one; `drop`, passing it to a call and returning it from a host
function take one, and an own the host does not hold is refused (`ArgumentMismatch`, or the host
function's `HostFailure`), so a resource is destroyed once. An own passed to a call whose callee never takes it
(it never starts, or its lowering fails) is the host's again (`hostHolds` tells): `drop` destroys one of a host type though the failure locked the store
down, and refuses one of a guest's type (`LockedDown`), which ends with the store; an own a
call returned before it failed (a trapping `post-return`, a trap after `task.return`) is destroyed as the store
locks down. The table is capped by `maxHostOwns`
(1000000), and each of its entries is charged `HostOwnEntryBytes` (64) to `maxLiveValueBytes`, so no
guest grows it without bound: an own past either cap fails the call that would hand it to the host
(`ResourceExhausted`, which locks the store down; the owns it could not hold are destroyed as it does), and
`hostResource` refuses it (`HostOwns` or `LiveValueBytes`). The store's end destroys every own
the host still holds once, by its host type's destructor (no guest destructor runs, as for the owns guest
tables hold), so an own the host forgot no longer outlives the store. A host destructor that calls back
into the store during that teardown (a parent's destructor dropping a child's own) is refused with
`StoreDeleted`: the store names no state once its teardown starts, and its instances' tokens have expired. The host hands an own back or drops it with
`ComponentStore::drop`, which runs a host type's destructor, or a guest
type's through the canonical ABI (refused in a locked-down store), and refuses a borrow. A host type's
destructor also runs once for each own a guest table still holds when the store locks down or, if it
never does, when it is destroyed. The store is move-only; its instances and functions stay valid across a move, and moving it
while a call or an instantiation of it runs is a precondition violation (`isBusy()` tells). A drop while
the store instantiates, from a host function a start function calls, is refused (`Instantiating`).

**Typed bindings.** `component::api::typed` (`Typed.hpp`) puts C++ types over the same calls, one
`TypeOf<T>` row per type: `bool`, the integers, `float`, `double`, `char32_t`, `std::string`,
`std::vector<T>` (`list`), `std::array<T, N>` (`list<T, N>`, a fixed-length list), `std::optional<T>`, `std::tuple<T…>`, `std::expected<T, E>` (`result`, with
`Unit` for a case without payload), `std::map<K, V>` (a duplicated key read from a guest keeps its last
value), records and enums and flags the embedder describes by specializing `Record`, `Enum` and `Flags`,
`std::variant` of `Case<"label", T>` alternatives, and `Own<R>` and `Borrow<R>` for the host resource type
a `ResourceTypes<R…>` binds to `R`. `functionType<Signature>(linker)` gives `defineFunction` the type of
`Result(Params…)`, its parameters labelled `p0`, `p1`, … unless named; `makeTypedHostFunction<Signature>`
takes a `noexcept` callable (with or without the `HostComponentContext&` first, returning the result or
`std::expected<Result, HostFailure>`) and refuses arguments not of their types with
`HostFailure{ArgumentMismatch}`; a callable that may throw does not compile. `TypedFunction<Signature>::bind`
finds an export of that type (labels of parameters aside) or none. Every value crosses as `Values`, one
copy. An `Own` is move-only and dropped explicitly by design, as Wasmtime's `Resource<T>` is: destroying one
runs nothing, and the store keeps the own until it is dropped or the store ends. `typed::drop` and a
call (which takes owns as non-const rvalues only) consume an own exactly when the store no longer holds
it afterwards: a drop or call that ran, the owns a failed call's lowering took, never a refusal. An
empty own is refused before the store sees it (`ArgumentMismatch`; a host body returning one fails
`HostFailure{ResultMismatch}`), so no own is dropped twice. `TypedFunction::bind(instance, path,
resources)` checks that an `Own<R>` or `Borrow<R>` of an `R` bound in `resources` names that host
resource type; a resource the guest defines, which no `HostResourceType` stands for, matches by kind. `HostResourceTable<T>` keeps the host's objects behind their reps: a rep carries its slot
and the slot's generation, so an erased object's rep finds nothing however the slot is reused, and a slot
whose generations run out is retired; a full table is a `Handles` trap.

**64-bit memories.** A component whose canonical options name a 64-bit memory (`cm64`, 🐘) passes its
pointers and lengths as `i64`, and a resource it defines with `(rep i64)` has 64-bit reps:
`canonical::ResourceValue::rep` is a `uint64_t`. A host resource type's rep stays a `uint32_t` in the
host's API (`HostResourceTable`, `HostResourceType`'s destructor, and `Own<R>::hostRep()` and
`Borrow<R>::hostRep()`); `Own<R>::rep()` and `Borrow<R>::rep()` return the whole `uint64_t`, since a guest's
resource may hold any rep it chooses. Every borrow flattens to an `i32`, as wasmparser flattens it, so a
borrow lowered into the component that implements its `(rep i64)` resource traps
(`RepresentationTooWide`) when its rep passes 32 bits, rather than arriving truncated. A typed call of a function lifted with a
64-bit memory takes the `Values` route, as the direct route is 32-bit only.

## Precompiled code and the cache

The compiled engine can hand its code out and take it back, so that a module is compiled once. The contract
of the object, the key and the threat model is [cache.md](cache.md); this is the API's side. Everything here
is in `isoline::api` and `isoline::cache` (`#include <isoline/api/Engine.hpp>`,
`#include <isoline/cache/Cache.hpp>`).

<!-- example: examples/website/precompiled_cache.cpp#key-holder -->
```cpp
// The key holder: look up, or compile and store.
auto const identity = engine.identity(); // or api::identityOf(inputs), below
auto const source = cache::CoreModuleSource { .moduleHash = cache::hashModule(bytes) };
auto found = co_await cache.lookup(cache.keyFor(source, identity)); // VerifiedObject or Miss
if (auto const* const hit = std::get_if<cache::VerifiedObject>(&found))
    if (auto module = engine.loadPrecompiled(*hit, {}); module)
        co_return std::move(*module);                 // no compile
auto precompiled = engine.precompileWithProof(bytes); // code only, and the proof it validated `bytes`
if (!precompiled)
    co_return std::unexpected { precompiled.error() };
auto contents = cache::ObjectContents { .source = source,
                                        .identity = identity,
                                        .moduleBytes = bytes,
                                        .payload = std::move(precompiled->payload) };
auto sealed = cache.seal(std::move(contents)); // the key holder's key, identity and module bytes
// Load first, without validating again; store only an object the engine accepted.
auto module = engine.loadPrecompiled(sealed, precompiled->proof, {});
if (!module)
    co_return module;
// Atomic; a failure is a value, not an exception, and costs only the cache.
if (auto const stored = co_await cache.store(std::move(sealed)); !stored)
    std::println(stderr, "not cached: {}", stored.error().describe());
co_return module;
```

Load first and store only an object the engine accepted: a refused object would otherwise be stored, refused
and rewritten by every later run. A loaded `Module` owns its decoded copy, so `store(VerifiedObject&&)` can
take the object's buffer without copying it.

- **`Engine::precompile(bytes)`** compiles as `load()` does, for the engine's identity, and returns the
  *payload*: the code and what describes it, nothing sealed and nothing run. Only the compiled engine has
  one (`PrecompiledRefused{NotCompiledEngine}` otherwise). The payload is not an object: it says nothing
  about who made it, so the key holder builds the object itself from its own key, module bytes and identity.
- **`Engine::precompileWithProof(bytes)`** is `precompile()` returning, beside the payload, an
  `api::ValidationProof` that the engine decoded and validated `bytes` (a `PrecompiledModule`). Only an
  `Engine` makes a proof. Passed to `loadPrecompiled(verifiedObject, proof, caller)` in the same process, it
  spares that load a second decode and validation of the module; every other check still runs, and a proof
  of another module, another engine identity or other load limits is refused
  (`PrecompiledRefused{ValidationProofMismatch}`). Objects from the cache or a trusted channel have no proof,
  and validate in full ([cache.md](cache.md#what-a-load-re-checks)). A second argument is the list of context slot
  imports to compile a component's core module for (`precompileWithProof(bytes, contextSlots)`), which the payload
  records.
- **`Engine::loadPrecompiled(object, CallerModuleBytes)`** takes the code of an object back, re-checking
  every assumption it rests on ([cache.md](cache.md#what-a-load-re-checks)), in a fixed order, and fails with
  a `LoadError`: a `PrecompiledRefused` naming which assumption failed (`NotCompiledEngine`, `WrongBuild`,
  `IdentityMismatch`, `UnexpectedModuleBytes`, `PayloadMalformed`, `ModuleBytesMismatch`, `ContextSlotsMismatch`,
  `ValidationProofMismatch` with a proof, `StructureInvalid`, and last `FaultHandlerMissing`), or what `load()` fails with too (`EngineUnavailable`, `ModuleTooLarge`, a
  validation error, `CompileRefused`). It does not check the object's format version: `verifyObject()` and
  `acceptFromTrustedChannel()` do, before an object exists. A last argument, empty by default, is the list of context
  slot imports the module is wanted with; code compiled for any other is `ContextSlotsMismatch`, and is compiled
  again. There are two overloads, one per way an object reaches the engine: a
  `cache::VerifiedObject`, which only `verifyObject()` and `sealObject()` make (the key holder's), and a
  `cache::TrustedChannelObject`, which only `cache::acceptFromTrustedChannel()` makes, for a process that
  received the bytes over the embedder's own verified channel and holds no key. There is no overload for
  bytes read from a file: verification comes first, by construction. The seams that turn a payload into
  sealed code pages (`sealedCodeOf`, `precompiledCodeOf`) are internal (`api/detail/PrecompiledCode.hpp`)
  and not exported by module `isoline`.
- **`CallerModuleBytes`** is the core module's bytes for an object of a component's *embedded* core module
  (the component loader has them); empty (`{}`) for the object of a core module, which carries its own.
  Bytes given for an object that carries its own are refused (`UnexpectedModuleBytes`); bytes whose hash is
  not the payload's are `ModuleBytesMismatch`.
- **`identityOf(IdentityInputs)`** is the one function that builds an `EngineIdentity`; `EngineConfig::identity()`
  calls it. A process that holds the key but no compiler builds `IdentityInputs` from its own settings:
  `target = hostTarget(features)` with the features of its own `HostCpuFeatureProbe`, and
  `guardLayout = runtime::layoutOf(hostLayoutRow(), maxMemoryBytes, pageSize)` with its own
  `HostPageSizeProbe`. `hostTarget()` and `hostLayoutRow()` live in `isoline_identity` (engine-free) and are
  what the engine itself uses, so the two sides cannot disagree about the host. The proposals may be the
  ones requested: `identityOf()` narrows a compiled engine's to what its compiler compiles (`compiledPart()`),
  as `chooseEngine()` narrows the engine's own. It gets the identity the engine in another process will
  compute. Nothing the compiler reports enters the key (rule 2).
  `api::checkIdentityRunnableHere(identity, HostFacts)` answers, as values and before any engine exists,
  whether an engine of an identity that arrived from outside (an `.isoline` file) can run on this host.
- **`isoline::cache`** is engine-free: `Cache` over an `ICacheStorage` (`DirectoryCacheStorage` for a
  directory, `InMemoryCacheStorage` for tests), a `MacKey`, an injected wall clock and a `CacheConfig`; all of
  it complete at construction. File access goes through `core::fs` descriptors, time through
  `core::platform::IWallClock`, randomness through `core::IRandom`. `lookup()`, `store()` and the storage
  calls are coroutines (`core::async::Task`); Isoline's libraries create no threads, the embedder's executors
  run them. A lookup that finds nothing usable is a `Miss` with a `MissReason`, never an error.
- **A split embedder** (key holder and guest runner in different processes) must follow
  [the hand-off contract](cache.md#engine-free-and-the-hand-off-contract): verify a private buffer, send that
  buffer by copy or sealed memfd, never a path or a descriptor.

## Components

A component is hosted in five steps: describe its world's types in C++, define the host's side in a
`Linker`, load the component once, instantiate it in a `ComponentStore` of its own, and call its exports.
`src/isoline/component/api/Extension_test.cpp` does all five for a world shaped like Contour's
extensions (`tests/component/extension/extension.wit`: Contour's status-line world, a host-owned
`surface` resource and a control-shaped interface), against two guests of it, one written by hand in the
text format and one built by the C toolchain (`wit-bindgen c` and wasi-sdk). It is written only against
`component::api` and its typed bindings, and is the template for an embedder; the excerpts below are
from it and from the status-line world's types it shares (`src/isoline/component/api/testing/StatuslineWorld.hpp`).

`tests/component/contour-clock` hosts one of Contour's own extensions the same way: its Rust clock, built for
`wasm32-wasip1` as Contour builds it and componentized with the preview-1 reactor adapter. Such a component imports a
narrow part of WASI 0.2 besides its world, which the embedder binds in its own `Linker` (Isoline ships no WASI 0.2
but D13's exception, [conformance.md](conformance.md#d13s-exception-the-wasi-02-interfaces-wasip3-toolchains-still-link));
its README lists the interfaces and what the adapter imports of each.

### Hosting an extension

**The world's types.** Each WIT type is a C++ type with a `TypeOf` row: records, enums and flags by
specializing `Record`, `Enum` and `Flags`, variants as `std::variant`s of `Case`s, `result` as
`std::expected`, `option` as `std::optional`, and a host resource as a tag type that `Own` and `Borrow`
name:

<!-- example: examples/website/component_host.cpp#types,record -->
```cpp
struct Size
{
    uint32_t cols = 0;
    uint32_t rows = 0;
};
using Event =
    std::variant<Case<"title", std::string>, Case<"timer", Unit>, Case<"reply", std::vector<uint8_t>>>;
struct Surface // host.surface
{
};

template <>
struct typed::Record<Size>
{
    static constexpr auto Fields = std::tuple { field("cols", &Size::cols), field("rows", &Size::rows) };
};
```

**The host's side.** A `Linker` holds every definition, each under the path of its interface's name and
version: `isoline-test:extension/host@0.1.0#log`. A host resource type is a `HostResourceType`, its
destructor erasing the host's object; the objects themselves sit in a `HostResourceTable`, whose reps the
handles carry. Each function is `functionType<Signature>()` and `makeTypedHostFunction<Signature>()` over a
`noexcept` body:

<!-- example: examples/website/component_host.cpp#host -->
```cpp
auto surface = HostResourceType { "surface", std::make_shared<SurfaceDestructor>(surfaces, destroyed) };
auto resources = ResourceTypes<Surface> { surface };
if (auto defined = linker.defineResource("isoline-test:extension/host@0.1.0#surface", surface); !defined)
    return fail(defined.error().message()); // a LinkerError: the linker is unchanged
// A host body fails with a HostFailure whose code says which failure it was.
auto const failure = [](HostError error) {
    return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                       .code = static_cast<uint32_t>(error),
                                       .mismatch = {} };
};
auto spec = functionType<Own<Surface>()>(linker, resources);
if (!spec)
    return fail(spec.error().message());
spec->maxCallBytes = 64 * 1024; // Contour's maxHostCallBytes
auto const opened = linker.defineFunction(
    "isoline-test:extension/host@0.1.0#open-surface",
    *spec,
    makeTypedHostFunction<Own<Surface>()>([&](HostComponentContext& context) noexcept
                                              -> std::expected<Own<Surface>, isoline::api::HostFailure> {
        auto const rep = surfaces.insert(SurfaceObject {});
        if (!rep)
            return std::unexpected { failure(HostError::SurfaceTableFull) };
        auto own = hostOwn<Surface>(context.store(), resources, *rep); // the guest's own, once returned
        if (!own)
        {
            surfaces.erase(*rep);                                      // the store holds no own of it
            return std::unexpected { failure(HostError::OwnRefused) }; // maxHostOwns or maxLiveValueBytes
        }
        return std::move(*own);
    }));
if (!opened)
    return fail(opened.error().message());
```

The functions of `host` are labelled as the WIT names their parameters (`functionType`'s third argument),
which an import must match (`ParameterNames::Named`); those of `control`, a generated catalog, are defined
`ParameterNames::Unnamed`, matching whatever the import calls them. `FunctionTypeSpec::maxCallBytes` caps
the host bytes the arguments of one call take once lifted from the guest, within the store's
`maxLiveValueBytes`: one byte more traps `HostCallBytes` before the body runs, and locks the store down. It
is no part of the type, so an import matches the function whatever it is. The `types` interface and the world's
`use` of its types are imports of types only and need no definition. A body that is given an `Own` drops
it (`typed::drop(context.store(), own)`) unless it hands it back: an own it forgets stays held, against
`maxHostOwns`, until the store ends.

**Loading.** `Component::load` decodes and validates the component, then loads each embedded core module
through the `ICoreModuleLoader` it is given, keyed by the component's SHA-256 and the module's ordinal, with the
module's context slot imports: the
hand-written guest has two core modules, the C toolchain's three (its code, and wit-component's shim and
fixup). A `Component` is immutable and shared, so it is loaded once and instantiated any number of times.

**Instantiating.** Each instance of an extension gets a store of its own, with an allocator of its own:

<!-- example: examples/website/component_host.cpp#instantiate -->
```cpp
auto store = ComponentStore { engine, allocator, ComponentConfig { .limits = limits } };
auto instance = store.instantiate(*component, linker);
```

`Linker::resolve(component)` reports how each import resolves without a store. A guest built against
`@0.1.0` links to a host that defines `@0.1.2` (0.M.x matches on the major and minor); one defining
`@0.2.0` leaves the import unsatisfied, refused before anything runs.

**Calling.** `TypedFunction<Signature>::bind(instance, "render")` finds an export of that type, or none.
Each call converts its arguments, lends them, and converts the results back:

<!-- example: examples/website/component_host.cpp#call -->
```cpp
auto render = TypedFunction<std::vector<uint8_t>(uint32_t, uint32_t)>::bind(*instance, "render");
if (!render)
    return fail("the extension has no render(u32, u32) -> list<u8>");
auto const rendered = (*render)(80, 1); // std::expected<std::vector<uint8_t>, ComponentCallError>
```

**Direct calls.** `bind` routes a signature without handles through
`ComponentInstance::callDirect()`, which an embedder of its own lowering may call too. `planDirect(function,
signature, scratchBuffers)` makes the function's `DirectPlan` once, at binding: the core signature (checked
against the function's), whether the call needs a task, the callee's `MemoryBytes`, and the scratch buffers
a call leases at most, which the store then holds. It answers none for a function whose type holds a
handle, a host function an instance re-exports, another store's function, or once the store is gone.
`callDirect(function, plan, values, lower, lift)` then calls it with no `canonical::Values` in between:
`lower` writes the arguments' core values and `lift` reads the results', each through a view of the callee's
memory. It refuses a store that is gone, a function of another store and a locked-down store before
anything runs (`StoreDeleted`, `ForeignFunction`, `LockedDown`), and any failure past them locks the store
down, as `call()`; a plan made for another function is a contract violation (checked, aborting). **`lower` and `lift` must not call into the store**: they
are the canonical ABI's lowering and lifting, run on the call's behalf, and another call from inside them
could grow and move the memory the call's view points into. Such a call is a contract violation, checked
(`runtime::CallerCode`) and aborting, never a stale read; an instantiate there is refused `Reentrant`, as
from inside any call.

A watchdog on another thread stops a call that runs past its deadline (`render`, or `load` itself) with
`store.interrupter()->interrupt()`: the call fails `Interrupted` and the store is locked down, so every
later call fails `LockedDown`. The embedder then drops the store and instantiates the component afresh in
a new one, of the same caps and with a fresh memory provision (the old store is destroyed before its
allocator). The guests' `mode` configuration makes them misbehave, each contained:

| The guest | Fails |
|---|---|
| returns a list its memory does not hold (a `list<u8>` of 2^28 − 1 bytes from one page) | `Trap` `OutOfBounds`, before the host allocates a byte of it, whatever the store's `maxLiveValueBytes` |
| returns 4 MiB its memory holds, against a `maxLiveValueBytes` of 1 MiB | `Trap` `LiveValueBytes`, charged before it is allocated |
| passes 80 KiB to a host function of a 64 KiB `maxCallBytes` | `Trap` `HostCallBytes`, before the host function runs |
| executes `unreachable` | `Trap` `Core` (`unreachable`) |
| keeps every surface it opens, until the host's 64-slot table is full | the host body's `HostFailure`, its code `SurfaceTableFull`; the lockdown destroys the 64 it kept |
| hands out memory it does not have from `cabi_realloc` while `host.state` is lowered | `Trap` `OutOfBounds`, before a byte is written |

Each locks the store down.

**Embedder memory.** Contour hands each extension one memory of 32 MiB followed by a 32 MiB guard, refusing
any further request (`ProvidedMemoryAllocator` models it). Both guests allocate exactly one memory, so
each runs there; a second instance in the same store is refused (`AllocationFailure { Memory, Embedder }`),
and so is a provision smaller than the guest's initial memory. The Reference engine needs no guard
(`Engine::requiredGuardBytes()` is 0), so no guard is too small for it; an engine that compiles will need
one, and refuse a memory with less (`Refusal::Guard`).

### Async host functions and the event loop

A host function of an async type (`FunctionTypeSpec::asyncness = Async`) is an `IAsyncHostComponentFunction`,
defined with `Linker::defineAsyncFunction` (a sync body for an async type is refused: `AsyncnessMismatch`; an
import of the other asyncness does not bind it, `ImportTypeMismatch`). An `IAsyncHostComponentFunction` may also
implement a sync type: a **blocking host function**, which the guest cannot tell from a synchronous one but by its
wait (WASI 0.2.9's `poll` and `blocking-*` methods, D13's exception). Its wait is a sync lower's of an async-typed
function: a task of an async-lifted export waits on its own fiber, and the store's turn returns meanwhile; a
sync-lifted export's call waits on its caller's stack until the host completes it. Its `start`
takes its arguments by value, the host's to keep, and an `IHostCompletion`, the host's end of the call. A
guest's sync lower of it blocks the guest's thread until the call completes; an async lower returns a subtask.
The function sees no difference. As Wasmtime 51's `func_wrap_concurrent`, which also covers its
`func_wrap_async`.

**The completion contract.** The host settles the call once, with exactly one of `resolve`, `fail` and
`cancelled`, from any thread, during `start` or at any time after it. A second settlement is a contract
violation (checked), with one exception: once the caller asked for the call's cancellation, the first
settlement wins and later ones do nothing, since the timing of the request is the guest's and the cancel
callback may answer while another thread resolves. `cancelled` is allowed only after the request (checked).

- `resolve(produce)` hands over a `ResultProducer`; the store runs it on its own thread, once, when its loop
  next drains (during `start`: before the call returns to its caller), so that every budget charge is taken
  there. A producer that fails, or builds results not of the function's type, fails the call as a host
  function's failure does: the store locks down. A call that ended first never runs it.
- `fail(failure)` ends the call in `failure`, and the store locks down, as for a synchronous host function.
- `onCancel(callback)` registers what runs on the store's thread when the caller asks for the call's
  cancellation (`subtask.cancel`, or `PendingCall::cancel`); the host answers `cancelled()`, or resolves anyway.
- **Abandonment.** A completion whose last reference ends unsettled abandons the call: it never resolves and
  no longer counts as outstanding, so that a guest only it could wake deadlocks instead of waiting for ever
  (the reference's `never-return`). A callback or producer that captures its own completion keeps the call
  outstanding until it runs, or the call ends.
- **After the store.** A completion holds the store's queue weakly: settled after its store locked down or is
  gone, it does nothing.

**The event loop.** `ComponentInstance::call` drives the store's loop itself until its call resolves, waiting
for the host's completions while no thread is ready; with nothing ready and nothing outstanding it traps
`deadlock detected: event loop cannot make further progress` and locks the store down. An embedder that
drives the loop itself uses three calls of `ComponentStore`:

- `callAsync(function, args)` starts a call and returns a `PendingCall` once the callee cannot go on at once
  (Wasmtime's `call_concurrent`). It refuses what `call` refuses, and keeps a copy of the arguments it lends:
  `NoRoomForArguments`, the store unchanged, when the store's budget has no room for the copy.
  The `PendingCall` is move-only and weak to the store: `state()` (`Running`, `Returned`, `Cancelled`,
  `Failed` once the store locked down or is gone), `takeResults()` once (`NotResolved` before and after,
  `Cancelled` for a cancelled call), and `cancel()`. What the call keeps lives in the store and ends with it;
  a `PendingCall` that ends first lets go of its call, which runs on, as Wasmtime's task runs on once its
  `call_concurrent` future is dropped. An exported guest function still starts, with the arguments the store
  keeps, and what it returns is discarded, the owns among it orphaned to the store, which destroys them at its
  end or lockdown. A call of an async host function never builds its results, still counts as outstanding, and
  a failure it settles with still locks the store down, as Wasmtime's event loop returns a host task's error
  whoever awaits it.
- `tick()` is one turn (`Store.tick`): it runs the completions and deferred work posted so far, then resumes
  one ready thread. It never waits: `Ran`, `AwaitingHost` (no thread ready, a host call or deferred work
  outstanding, or a guest's atomic wait suspended on a fiber) or `Idle`. A notify from another OS thread that
  ends a suspended wait wakes only a loop parked in `runUntil` (or a waiting call's); an embedder that drives
  the store with `tick` alone sees it at its next `tick`, which resumes the woken thread: there is no
  callback into the embedder's event loop for it.
- `runUntil(pending)` ticks until the call resolved (`Done`), waiting for completions through the waiter of
  the store's wait environment, which its interrupter ends (`Interrupted`). Where `call` traps a deadlock it
  returns `Idle`, the call still running and the store unchanged, as Wasmtime's `run_concurrent` returns
  pending.

Contour's model, one store per extension driven from its own event loop, calls `tick` whenever the
extension's completions may have arrived (a completion from another thread also wakes a waiting `runUntil`),
and `runUntil` where it must wait for one call.

**Re-entry.** A host function may call back into its store, as before, and may start calls with `callAsync`
(the reference's `Store.invoke` allows it); the outer loop runs them once it returns. It may not run the loop:
`tick` and `runUntil` from inside the store (a host function, a producer, a deferred work) are refused,
`LoopReentered`, the store unchanged, as the reference ticks only at nesting depth 0 and Wasmtime refuses a
nested event loop. A `call` from inside the store runs its callee instance's loop only, whether the export is
sync- or async-typed: if the callee needs anything else to finish (another instance's thread, a host call made
from another instance), it traps `cannot block a synchronous task before returning`. Work the host needs to do
in the store later, from a host function or a deferred work (a completion, settled from any thread, has no
`HostComponentContext`; its producer runs on the store's thread), it defers with
`HostComponentContext::deferToNextTurn(work)`: the work runs on the store's thread in the next turn, before any
thread that turn resumes, counts as outstanding until it ran, and is host code as a host function is: it
returns `std::expected<void, HostFailure>`, and a failure locks the store down, the turn returning it as
`HostFailure`.

**Typed and coroutine bodies.** `Typed.hpp` types the same calls: `asyncFunctionType<Signature>()` is
`functionType<Signature>()` made async, and `makeTypedAsyncHostFunction<Signature>(body)` reads the arguments as
`Params` (`HostFailure{ArgumentMismatch}` otherwise) and starts a `noexcept` body, `(HostComponentContext&,
Params…, TypedCompletion<Result>)` or the same without the context, returning `std::expected<void,
HostFailure>`. `TypedCompletion<R>` is the completion with the result as a C++ value: `resolve(value)` (or
`resolve()` for none) writes it on the store's thread, checked as a synchronous typed host function's result is
(an empty own, a surrogate `char` or invalid text fails the call `ResultMismatch`); its copies share the call.

Neither the body nor a deferred work may throw, and `resolve()` and `deferToNextTurn()` may (`std::bad_alloc`),
so each catches it and fails instead:

<!-- example: examples/website/async_host.cpp#out-of-memory,define -->
```cpp
// The failure of a host that ran out of memory.
[[nodiscard]] HostFailure outOfMemory() noexcept
{
    return HostFailure { .kind = HostFailureKind::Embedder, .code = 1, .mismatch = {} };
}

auto spec = typed::asyncFunctionType<uint32_t(uint32_t)>(linker);
if (!spec)
    return EXIT_FAILURE;
auto const defined = linker.defineAsyncFunction(
    "echo-slowly",
    *spec,
    typed::makeTypedAsyncHostFunction<uint32_t(uint32_t)>(
        [](HostComponentContext& context,
           uint32_t x,
           typed::TypedCompletion<uint32_t> const& done) noexcept -> std::expected<void, HostFailure> {
            try
            {
                // Resolve in the store's next turn, as Wasmtime's host yields once (yield_now).
                auto deferred = context.deferToNextTurn(
                    [x, done](HostComponentContext&) noexcept -> std::expected<void, HostFailure> {
                        try
                        {
                            done.resolve(x);
                            return {};
                        }
                        catch (std::bad_alloc const&)
                        {
                            return std::unexpected { outOfMemory() };
                        }
                    });
                if (!deferred)
                    return std::unexpected { outOfMemory() };
                return {};
            }
            catch (std::bad_alloc const&)
            {
                return std::unexpected { outOfMemory() };
            }
        }));
```

An embedder whose host code is written in `core::async` coroutines links `isoline::component_async_task`
(the component library itself does not link `core::async`) and uses `makeTaskHostFunction<Signature>(body)`
from `api/typed/AsyncTask.hpp`: the body takes the parameters and returns a `core::async::Task<Result>` (or of
`std::expected<Result, HostFailure>`). The Task runs to its first suspension inside the call's start, and the
call resolves with what it yields once it ends, on whichever thread resumes it. The call's cancellation
requests the stop of the Task's token (`co_await core::async::thisCoroStopToken()`; the awaitables of
`core::async` observe it), as Wasmtime drops a `func_wrap_concurrent` future: a Task that then throws
`OperationCancelled` cancels the call, one that returns resolves it anyway. Any other exception, or that one
unasked, fails the call `HostFailure{Embedder, TaskThrewCode}` (`0xA5`). The stop is requested whenever the call ends, not only on cancel: on its lockdown, at the store's
end (as Wasmtime drops the future with its store), and when the call settles otherwise, so a child a body
hands the token to and leaves running is stopped when the result is delivered; how the Task ends after a
stop the store requested is not heard. A Task that never ends keeps the call outstanding while its frame lives, as
Wasmtime's never-ending future does: a guest waiting on it waits, and a synchronous call blocks until it is
interrupted, rather than trapping `deadlock detected`. The body takes no
`HostComponentContext`, which would dangle across a suspension; the calls share the body, and each keeps it
while its Task runs.

### Host streams and futures

A host gives a guest a `stream<T>` or a `future<T>` it produces, and takes one a guest writes, through the
guest's own buffers (P12 D11, as Wasmtime 51's `StreamProducer`, `StreamConsumer`, `FutureProducer` and
`FutureConsumer`). All of it lives in `api/HostStreams.hpp`.

**Producers and consumers.** An `IStreamProducer<T>` serves a guest's read: `produce(context, destination,
finish, waker)` writes what it can into the `Destination<T>`, at most its `remaining()` elements, and answers a
`Progress`:

- `Completed`: it moved what it could, and the stream goes on. A `remaining()` of 0 is a readiness probe,
  answered `Completed` when elements are ready, else `Pending`; the guest's payload is then `0`. Answered to a
  non-zero `remaining()` by a copy that has moved no element over all its asks, it is
  `HostFailure{ResultMismatch}`, as in Wasmtime: the guest would ask again and spin. A copy that moved some
  elements before a `Pending` may answer `Completed` to its next ask, `Finish::Yes` included, without moving
  more.
- `Dropped`: it moved what it could, and its side is done: the guest sees `DROPPED` with the count written
  (`1 | n << 4`), and its end is `Done`.
- `Pending`: not now. The guest's buffer stays with its end, and the producer keeps the `Waker`.
- `Cancelled`: it finished a copy it was asked to finish early (`Finish::Yes`). Answered to `Finish::No`, it is
  `HostFailure{ResultMismatch}`, as in Wasmtime.

An `IStreamConsumer<T>` serves a guest's write the same way, reading out of a `Source<T>`. An `IFutureProducer<T>`
answers `produce(context, finish, waker)` with the value, `FuturePending` (keeping the waker) or, to `Finish::Yes`,
`FutureCancelled`; an `IFutureConsumer<T>` takes the value the guest wrote, or nothing when the guest cancels its
write first. `Finish::Yes` comes only after a `Pending` answer, or as the first ask of a copy that waited before the
host piped its end and that the guest cancels before the store's next turn serves it. A failure a producer or a
consumer returns, or a write or read of it that traps, is the call's: the guest's copy traps `HostEndFailed`, the
call reports the `HostFailure` or the trap, and the store locks down. Producers and consumers run on the store's
thread, inside the guest's copy, and may call back into the store as a host function may. A serve is never re-entered
for the same end, as Wasmtime never polls a producer inside its own poll: the guest's own copy, drop or forward of
the very end being served traps (`ConcurrentFutureStreamOp`, or the drop's or forward's busy trap); its `cancel-read`
or `cancel-write` of it returns `BLOCKED`, and the store asks the producer or consumer to finish once it answered; a
synchronous cancel waits for that answer, which a cancel from another thread the call resumed gets, while one from
the thread of the very call the producer is waiting for could never get it, and the loop it waits in traps
(`BlockSync` or `Deadlock`); and a wake while it serves asks again once it answered `Pending`.

**Waker.** A copyable handle on one record the end preallocated, so a wake allocates nothing. `wake()` may be
called from any thread, any number of times, and after the store too, where it does nothing; the store asks the
producer or consumer again in the next turn of its loop (`tick()`, `runUntil()`, or a waiting call's loop). An
end the host keeps pending counts as outstanding, so a sync call waits for its wake instead of trapping a
deadlock.

**Destination and Source.** `write(elements)` lowers the first `remaining()` of them into the guest and returns how
many it took; the producer keeps the rest. `read(count)` lifts up to `count` elements. For an integer `T` (one
wider than a byte on a little-endian host only) whose guest element type is the same, the guest's bytes of the `remaining()` elements are in place too, little-endian as the guest stores them:
`writeDirect(fill)` and `readDirect(take)` hand them to a callable, which answers how many elements it wrote or
read. They are valid during that call only, and cannot go stale in it: guest code may grow and move its memory,
so the store may not be entered while the callable runs, a contract violation that ends the process.
Every other `T` goes through `write` and `read`, lifted and lowered as call values are; `float` and `double`
too, whose NaNs are canonicalized as they cross, which bytes copied in place would skip.

**The handles.** `HostStream<T>` and `HostFuture<T>` are move-only handles on a readable end the host holds, weak
to the store as a `PendingCall` is:

- `create(store, producer)` makes a stream or future the producer writes, the host holding its readable end.
- `adopt(store, end)` claims an end a host function was passed (`ValueView::endValue()`).
- `pipe(handle, consumer)` has the consumer read what the guest writes; the handle is empty after it.
- `handOver()` hands the end to a value being built for a guest (`ValueBuilder::endValue()`, or a typed
  function's result); the handle is empty after it.
- `close()` drops the end now, its writer told; the handle's destruction does the same for an end it still
  holds. After the store, `close()` says `StoreDeleted` and the destruction does nothing: the store ended the
  end itself.

Each end the host holds, by a handle, as an argument not yet settled, or as a result of a guest export not yet
adopted, counts with the host's owns against `ComponentLimits::maxHostOwns`, and is charged to
`maxLiveValueBytes` as every end is; past either, `create` fails `ResourceExhausted`. The end carries the
host's hold itself: once a guest takes it, the host holds it no more, and a handle that named it before then
claims nothing even when the end comes back to the host. The ends a guest export returns (`call`, or
`takeResults` of a `callAsync`) are held for no handle, to `adopt` as a host function's arguments are; past
`maxHostOwns` the store locks down, as for the owns it returns. Piping an end whose writer has already dropped
succeeds and drops the end and the consumer at once. The store ends whatever the host still holds when it ends,
and with it each producer and consumer, once. In a typed function (`TypedFunction`, `defineTypedFunction`) `HostStream<T>` and `HostFuture<T>`
are rows that write: a result hands its end on. They do not read, since a handle is bound to its store, which a
row's read does not see: a host function passed an end takes it by the `Values` route and `adopt`.

A wrongly typed end a host passes a guest, by a host function's result or a guest export's argument (a stream
of other elements, a stale or a held end), traps the lowering `LowerWrongEnd`, and the call reports the trap: the
lowering is where the guest's type meets the end. A typed host function cannot get there, since its row's type
is checked when it is defined.

**Host to host.** A host's own stream does not reach another host's consumer. `pipe` refuses an end whose writer
is the host (`ArgumentMismatch`), and a guest's `stream.forward` or `future.forward` of two ends whose peers are
both the host's traps `ForwardHostToHost`, rather than leave both peers idle until the store ends. Wasmtime 51
moves the data itself in that case; the host can do the same by reading one stream and writing the other.

**Threads.** `HostStream`, `HostFuture`, `Destination` and `Source` are used, moved and destroyed on the store's
thread: a handle's destruction drops its end in the store. Only `Waker::wake()` may be called from any thread.

**Elements that hold owns.** `T` may hold `own` handles (`Own<R>` and compounds of it), as Wasmtime's
`StreamReader<Resource<_>>`. `Destination::write(std::span<T>)` takes the owns of the elements the guest takes
from those the host holds and leaves those elements with empty owns; when their lowering traps, the guest takes
none, and the owns stay the host's, in the elements. An element whose own is already empty traps
`HostEndFailed`. `Source::read` holds the owns it lifts, within `maxHostOwns`. Element types match by
structure: an own's resource type is checked by the lowering itself, so an own of the wrong resource type
traps at the first write. A consumer's elements are not checked so: `Source::read` reads an `own` by its kind,
so a consumer piped as `Own<R1>` onto a stream the guest declared of `own<R2>` reads owns of `R2`. The stream's
type is the guest's, and the host's `IStreamConsumer<Own<R>>` must name the resource type the guest's WIT does.

**Argument ends a host ignores.** The ends lifted into a host function's arguments are the host's to adopt
until the call settles. Those it neither adopted nor returns in its results are then dropped, their writers
told `DROPPED`: a synchronous host function's as it returns, an asynchronous one's once its completion settles
(resolved, failed, cancelled or abandoned, or its start failed). Each call settles its own, however calls nest.
The runtime hands each call's unreturned argument ends to its callee once, through
`IHostFunctionPolicy::argumentEndsSettled(store, unreturned)`, which an embedder implementing a runtime callee
directly must implement; the api layer's host functions drop those not adopted.

**Cancel with a pending host side.** A guest's `stream.cancel-read` or `cancel-write` (and the future forms) of a
copy served by the host asks the producer or consumer once more, with `Finish::Yes`: after a `Pending` answer, or
first, for a copy a pipe found waiting whose serve the store's next turn has not run yet. Whatever it answers, the
copy ends now (D9), `CANCELLED` with what was written by then, or `DROPPED` when it answered `Dropped` (the result
shape of D11: one `Progress`, not the plan's pair). A `Pending` answer to `Finish::Yes` cancels the copy at once with
the progress already written (not 0), and a later wake asks nothing more for that copy.

### Host objects and per-store state

A host resource can stand for a C++ object the store keeps on the guest's behalf (`api/HostObjects.hpp`). Make
its type with `HostResourceType::objectBacked(name)`; `ComponentStore::newObject(type, std::unique_ptr<IHostObject>)`
keeps the object and gives the host an own of it, which a host function returns to the guest. While an own lives,
`ComponentStore::object(type, rep)` finds the object (null for another store's, a dropped one, or a type that is
not object-backed); the last own's drop destroys it, as the store's end does. An own parameter the guest moves to
the host (`consume-body(this)`) is taken with `ComponentStore::release(type, rep)`: the store holds it no more and
the host owns the object. An object needing what outlives its handle (a file a stream still reads) holds a share of
it, never the reverse. One type serves any number of stores, on any threads: each store sees only its own objects.

What an embedder keeps per store (WASI's per-store context) is an `IEmbedderState` handed to the
`ComponentStore` constructor; host functions reach it through `ComponentStore::embedderState()`, and the store
destroys it last. Generated bindings (`isoline-wit-generator`) reach both through `typed::HostCall`
(`api/Bindings.hpp`): `state<T>()`, `adopt()`, `object()` and `release()`, in the typed `Own<R>` and `Borrow<R>`
handles.

### The WASI host

The WASI 0.3 host (`isoline::wasi`, library `isoline::wasi`) serves `wasi:cli`, `wasi:clocks`, `wasi:random`,
`wasi:filesystem` and `wasi:sockets` at 0.3.2, and the WASI 0.2.9 interfaces of D13's exception; `wasi:http` is its
own library (`isoline::wasi_http`, below); [wasi.md](wasi.md) says what it
implements, what a guest is granted and what it is told on failure. Serving it takes four pieces, each made once
and fully configured at construction:

- **`WasiServices`** (`wasi/WasiServices.hpp`): everything the host reaches the system through, as references the
  embedder supplies and keeps alive longer than the host and every store it serves: the `core::net::EventLoop` its
  host tasks run on (its clock is the monotonic clock), an executor for blocking calls, the descriptor file system
  that opens the grants and its path policy, the secure and insecure random sources, the wall clock, the standard
  streams and which of them are terminals, and an optional `ICallRecorder` that sees every bound call. A test
  supplies doubles; nothing in `isoline::wasi` reads the process's environment, clocks, randomness or files around
  them.
- **`makeNativeWasiServices(loop, blocking)`** (`wasi/NativeWasiServices.hpp`) makes the operating system's: the
  native file system, the system's random source (for both sources), its wall clock and the process's standard
  streams over `loop` and `blocking` (at least two threads), and the network's policed seams (below), returned as an
  owning `NativeWasiServices` whose `services()` is the struct above. Its `NativeNetworkOptions` carry the network
  policy (deny-all by default) and the process-wide lookup cap. It fails (`FileSystemFailed`) only when the native file system cannot be made.
  An overload takes a file system the caller owns, so that the key-directory guard below compares handles of one
  file system.
- **`WasiHost`** (`wasi/WasiHost.hpp`), one per process and shared by every store: `WasiHost { services, limits }`
  makes the world's resource types once, and `define(linker)` defines every interface of this build on a
  component `Linker`. Each definition holds the host's implementations by share, so the linker may outlive the
  host. An import of `wasi:http` stays unsatisfied until `WasiHttp` defines it (below); one of anything else
  this build lacks too, and instantiation refuses it, naming it.
- **`WasiContext`** (`wasi/WasiContext.hpp`), one per store: the grants (`wasi::Grants`: arguments, environment,
  directories, initial working directory), the preopens opened from them, standard input's remainder, the exit the
  guest asked for and the insecure seed. `co_await WasiContext::create(services, grants, limits, &guard)` opens each
  granted directory once, checks the limits (`WasiLimits`) and returns the context or a `WasiSetupError` naming the
  grant or limit. It is P12's per-store **embedder state**: hand the `std::unique_ptr<WasiContext>` to the
  `ComponentStore` constructor, and the host's functions reach it through `ComponentStore::embedderState()`. After
  `run` returns or fails, `exitRequest()` holds the status a guest gave `wasi:cli/exit`: a call failing with
  `WasiHostFailure::ExitRequested` is an exit, not a crash.

**`IPreopenGuard`** is the seam of the permission model: `WasiContext::create` passes each preopen, as opened, to
`guard.check()` and keeps exactly the descriptor it checked, so nothing can swap the directory between the check
and the open. `isoline run` passes `policy::KeyDirectoryGuard` (no grant may be, contain or lie beneath the
directory holding its key); an embedder with a directory of its own to protect writes its own guard, or passes
null for none. A refusal is `WasiSetupFailure::GrantRefused` with its `GrantRefusal`.

**The network's seams** (`wasi/policy/`, P14b D2, D3). The host never opens a socket or looks a name up itself: it
goes through two members of `WasiServices`, and wasi:http through a connector, each of which checks the WasiHost's
one `policy::NetworkPolicy` (connect, bind and listen rows over CIDR prefixes and port ranges, lookup rules over
ASCII names; `NetworkPolicy::denyAll()`, `allowAll()`, or rows) on the address at the moment of the operation, so
a refusal never reaches the operating system:

- **`policy::ISocketFactory`** (`WasiServices::sockets`) opens the TCP and UDP sockets; `makePolicedSocketFactory(loop,
  policy)` checks every bind, connect, listen and send to an explicit remote on the sockets it returns, the implicit
  bind of an unbound listen by `ImplicitBindRows`. A test supplies a spy.
- **The policed resolver** (`WasiServices::resolver`, `makePolicedResolver(inner, policy, gate)`) refuses names the
  lookup rules deny, drops IPv4-mapped answers, and holds each lookup to a `LookupGate`, first in, first out, that
  the process's resolvers share, so stalled lookups never take the blocking pool file I/O needs.
- **The policed connector** (`makePolicedConnector(inner, resolver, loop, policy, refusals)`) is wasi:http's: it
  resolves through the policed resolver, checks `Connect` on each address and dials admitted literals only,
  recording a denied destination in `DialRefusals`.

The lint `wasi-no-ambient-io` holds `src/isoline/wasi/` to these seams. Since the policy is fixed when the seams are
built, it is one per WasiHost: an embedder that needs two policies makes two hosts, never one per store.

**wasi:http** (`wasi/http/WasiHttp.hpp`): `WasiHttp { host, WasiHttpServices { connector, refusals, tls, client,
limits } }` shares the WasiHost's services, limits and resource types, and its one `HostClient` (one connection
pool per WasiHost, so a pooled connection never crosses policies). `define(linker)` defines `wasi:http/types` and
`wasi:http/client`; `defineForwardingHandler(linker)` defines a middleware's imported `wasi:http/handler` as the
client's `send`. `makeClientTls(settings, services)` makes the client TLS context in a build with
`ISOLINE_WITH_TLS` (null without, and an `https` request is `configuration-error`). To serve a
`wasi:http/service`, `ComponentHttpHandler` is a `core::http::IHttpHandler` that asks an `IRequestStoreFactory`
for a fresh store per request, may tie an `IRequestLease` to it (`isoline serve` ties its admission slot and
deadline), and calls the guest's `handle` export. `src/isoline/cli/ServeVerb.cpp` is the reference;
`cli::ComponentNetwork` builds the connector seam over a WasiHost's resolver.

`isoline run` (`src/isoline/cli/ComponentRun.cpp`) is the reference: native services over its loop, the key
guard, a `WasiHost` defined on a linker, a `ComponentStore` holding the context, and `callAsync` of
`wasi:cli/run@0.3.2#run`, driven by `tick()` from a task of the loop.

#### The store's thread

The host runs its host tasks on the `core::net::EventLoop` of its `WasiServices`, and some of its calls come back
to the store after a suspension: `wasi:filesystem`'s `open-at` adopts the descriptor it opened on the loop's
thread. **Drive the store on the loop's thread** (tick it from a task of that loop, as `isoline run` does, or drive
both in turn on one thread while the loop runs nowhere else): a call that suspends checks it
(`wasi::requireStoreOnLoopThread()`), and a store driven from another thread while the loop runs ends the process
there rather than race. This holds until P12 gains a hop back to the store's thread.

### Generating bindings for a world

`isoline-wit-generator` turns a WIT world into C++ host bindings: per interface a header and a source (its types,
an abstract class per resource, an `IHost` of its functions and a `define(Linker&, ResourceTypes const&,
std::shared_ptr<IHost> const&, typed::ICallObserver*)`; for an exported interface an `Exports` binder), one
`ResourceTypes` per world and the `BoundFunctions` manifest.

<!-- command: examples/website/commands/wit-generate.sh#wit-generate -->
```sh
isoline-wit-generator --world my:app/host@1.0.0 --namespace my::bindings --include-prefix my/bindings \
                      --output out/my/bindings wit/my-app wit/deps/wasi-random
```

Each trailing argument is one WIT package directory (its `.wit` files; subdirectories are not read). A WIT error
is printed `file:line:column: message: subject` and exits 1; a malformed command line exits 2. `--features a,b`
enables `@unstable` features. In CMake, `isoline_wit_generate()` (`cmake/IsolineWitGenerate.cmake`) runs the tool
at build time and compiles the bindings into a target, as Isoline's own test of it does (`GeneratorTool.cmakeFunction`,
over the toy world of `tests/wit/roundtrip/`):

<!-- example: src/isoline/wit/generator/CMakeLists.txt#wit-generate -->
```cmake
isoline_wit_generate(TARGET isoline_wit_generate_test
                     WIT "${PROJECT_SOURCE_DIR}/tests/wit/roundtrip"
                     WORLD toy:example/toy@0.1.0
                     NAMESPACE toy::generated
                     INCLUDE_PREFIX toy
                     OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/toy-generated")
```

The headers land below `OUTPUT/<INCLUDE_PREFIX>` (by default the namespace with `::` as `/`), `OUTPUT` joins the
target's include path, and the sources are compiled as one joined source (`--single-source`), as their names are
known only once the tool has run. Isoline's own WASI bindings are generated the same way and checked in
(`src/isoline/wasi/generated/`; `wasi-bindings-up-to-date` keeps them current).

### Component limits

Every cap a component, its store and its calls are held to, with its default:

<!-- component-limits:begin -->
- `maxComponentBytes` (268435456): bytes of one encoded component, refused before the decoder copies it.
- `maxNesting` (100): scopes open at once, the outermost component counted: nested components, component and instance types, nested scopes, in the binary and the text format.
- `maxTypeDepth` (100): nesting depth of one value, function, component or instance type, refused where it is defined.
- `maxTypeSize` (1000000): effective type size of one type, and the sum of the effective sizes of the types aliased into one component from outside it, as wasm-tools measures them; refused when reached.
- `maxTypes` (1000000): entries of every index space of sort type, per component.
- `maxDefinitions` (1000000): definitions of every section, custom sections included, per component.
- `maxDecodedItems` (1000000): items of one decoded component and every component nested in it: definitions, nested components, and the elements of the vectors inside definitions (arguments, inline exports, attributes), charged before each is read.
- `maxNameBytes` (100000): bytes of one name, attribute or custom section name, refused before it is copied.
- `maxCoreInstances` (10000): core instances of one ComponentStore.
- `maxComponentInstances` (10000): component instances of one ComponentStore.
- `maxInstantiationSteps` (1000000): plan steps one instantiate() executes.
- `maxResourceTypes` (100000): runtime resource types of one ComponentStore, one per resource definition executed; and the resource types one validation mints, one per resource definition and `(sub resource)` import or export.
- `maxHandles` (1000000): handle slots of every handle table of one ComponentStore together, each kept by its table for reuse once freed, plus the handles lent to calls in progress; one table hands out indices up to 2^28 - 1.
- `maxLiveValueBytes` (268435456): host bytes of every live Values of one ComponentStore, and of what a typed call lifts while it runs, counted as a Values would hold it.
- `maxSubtypingSteps` (1000000): steps of one type relation: a whole validation's subtype checks together (instantiations and ascribed exports share one relation), or one linker resolve; one per pair of types compared and per name looked up or compared, plus one per 64 bytes of the names compared; it bounds the relation's memo at as many entries.
- `maxSubstitutedTypes` (1000000): units the resource substitutions of one type arena charge, one per type created plus one per type it names: each instantiation, and each import or export of an instance type that defines resources, rewrites the types naming them, sharing their names.
- `maxModules` (1000): entries of one component's core module index space: embedded, imported, aliased and exported modules.
- `maxComponents` (1000): entries of one component's component index space: nested, imported, aliased and exported components.
- `maxInstances` (4096): entries of one component's core and component instance index spaces together.
- `maxFunctions` (1000000): entries of one component's core and component function index spaces together.
- `maxExports` (1000000): exports of one component.
- `maxCoreTables` (1000000): entries of one component's core table index space, each an alias of a core instance's export.
- `maxCoreMemories` (1000000): entries of one component's core memory index space, each an alias of a core instance's export.
- `maxCoreGlobals` (1000000): entries of one component's core global index space, each an alias of a core instance's export.
- `maxCoreTags` (1000000): entries of one component's core tag index space, each an alias of a core instance's export.
- `maxCoreMatchingSteps` (10000000): steps of all core instantiations of one validation: one per import looked up and matched, and per export or inline export measured, plus one per 64 bytes of the names its lookups compare.
- `maxNestedCalls` (80): invocations in progress at once in one ComponentStore's core store: the outermost component call and each hop back into a guest; one more traps CallStackExhausted.
- `maxHostOwns` (1000000): owns one ComponentStore's host holds at once, each lifted to a host function or a call's caller or made by hostResource(); one more fails the call ResourceExhausted.
- `maxThreads` (1024): live component threads of one ComponentStore, parked callback tasks included, which hold no fiber; one more traps `thread.new-indirect`, and refuses a task's implicit thread before it starts.
- `fiberHostReserveBytes` (1048576): host stack bytes each fiber reserves above its engine's guest part (D4), charged to maxFiberStackBytes while its stack is live or pooled.
- `maxFiberStackBytes` (1073741824): host reserves of the live and pooled fiber stacks of one ComponentStore together, each charged before its stack is mapped and released when the pool returns the stack to the OS.
<!-- component-limits:end -->

The block is generated from `component::LimitTable` and `ComponentLimits {}`; `Limits.docsMatchTable`
fails, printing the block as it should read, when the two part. The decode caps are fixed when a
component is loaded (`ComponentConfig::limits` given to `Component::load`), the store's when it is
constructed, and the linker's (`maxSubtypingSteps` for one resolve) when it is. Limits that would refuse
every thread a store made (`maxThreads` 0, or a `fiberHostReserveBytes` past `maxFiberStackBytes`) are a
precondition violation of the `ComponentStore` constructor; an embedder that takes its limits from a user
calls `component::checkStoreLimits()` (`<isoline/component/Limits.hpp>`) first, which returns the refusal's
text.

### Mapping failures

An embedder reports a failed extension in its own terms. Contour's extension host has four
(`ExtensionError`: `Trapped`, `DeadlineExceeded`, `OutputTooLarge`, `WorldMismatch`), and maps Isoline's
failures onto them by a table, the first matching row winning, as `Extension_test.cpp` does:

| `ComponentCallFailure` | Its trap | `ExtensionError` |
|---|---|---|
| `Trap` | `LiveValueBytes` (Contour's `maxRenderBytes`, the store's `maxLiveValueBytes`) | `OutputTooLarge` |
| `Trap` | `HostCallBytes` (Contour's `maxHostCallBytes`, a host function's `maxCallBytes`) | `OutputTooLarge` |
| `Trap` | any other | `Trapped` |
| `Interrupted` | | `DeadlineExceeded` |
| `ArgumentMismatch`, `ForeignFunction` | | `WorldMismatch` |
| `HostFailure`, `LockedDown`, `StoreDeleted`, `Instantiating`, `ResourceExhausted` | | `Trapped` |
| `LoopReentered`, `NotResolved` (the host's own misuse: nothing ran) | | `Trapped` |
| `Cancelled` (the host cancels a call it stopped waiting for) | | `DeadlineExceeded` |
| `NoRoomForArguments` (the store's `maxLiveValueBytes`) | | `OutputTooLarge` |

A failed instantiation (`InstantiateComponentError`) is a `WorldMismatch` when the component is of another
engine or an import is unsatisfied, mistyped or foreign (`ImportMismatch` among the runtime's failures), and
`Trapped` otherwise; an export `TypedFunction::bind` does not find at its type is a `WorldMismatch` too. A host
body's own failures are told apart by their `HostFailure::code`: the extension test's host reports a refused
own (a `HostOwns` cap breach inside a body) as `OwnRefused`, and a full table as `SurfaceTableFull`.

### Lockdown and core modules

A component store locks down whole on the first failure whose row says so (D6): a trap, an interrupt, the
step limit, a host function's failure, a nested trap even when a host swallowed it, and any failure of an
instantiation after its first step. No guest code of that store runs again. That is the component model's
rule, and it is stricter than the core's: a core `Store`'s instances stay callable after a trap, and a
store built on the core API alone keeps that contract. What lockdown leaves untouched is the `Component`:
its core modules were loaded once, are shared and immutable, and serve every new store, so re-instantiating
after a lockdown costs an instantiation, not a load (nor, with a cache behind the loader, a compile).

**What the lockdown releases.** As the outermost entry returns (a call, a drop's guest destructor, an
`instantiate`), in this order:

1. Every component thread still blocked or suspended in the store is unwound, running no guest code: the
   built-in it blocked in returns the trap `Unwound`, which ends its frames. No poll observer and no interrupt
   sees it. A host function such a thread runs in gets `Unwound` from the call it made into the store, and can
   only return: every call is refused by then, and what it returns is dropped.
2. Their tasks end, unresolved, and the borrows lent to them with it.
3. Every copy pending through a stream or a future ends, unreported, and its buffer goes. What a writer
   offered and no reader took is still the writer's: an own among it is in its handle table, so step 4 destroys
   it.
4. Every host resource a guest handle table holds, or that the host could not hold, is destroyed once by its
   host type's destructor. No guest destructor runs.
5. The handle tables are emptied, then every end of a stream or a future is destroyed, those a failed call
   lifted and did not deliver among them, and the waitables and waitable sets with them.

So the threads (`maxThreads`), the handle slots and the live value bytes of all that are free again. The store
is busy (`isBusy()`) until it is done: a host destructor it runs may not move or destroy the store.

**What stays until the store is destroyed:**

- the owns the host itself holds: `drop` them as before, else the store's end destroys them, once;
- the fiber stacks, pooled and charged to `maxFiberStackBytes`;
- the core instances with their memories and tables, and the host functions and resource types they import;
- the queue host completions are posted to: a completion posted after the lockdown resolves nothing;
- the API layer's own records: the table of the host's owns and the resource types it named.

Destroying a store that never locked down releases the same things in the same order, its blocked threads
first, then the owns the host holds. Its handles refuse (`StoreDeleted`) whatever an unwound host function or a
host destructor calls on it. A `HostComponentContext` names its store wherever that has moved to since the host
function was called.

**What later entries get:**

| Entry into a locked-down store | Outcome |
|---|---|
| `ComponentInstance::call`, a typed call | `LockedDown` |
| `ComponentStore::instantiate` | `InstantiationFailure { LockedDown }`; `Reentrant` from a host function or destructor the lockdown runs |
| `ComponentStore::drop` of a host type's own | its destructor runs, as before |
| `ComponentStore::drop` of a guest type's own | `LockedDown`: the host keeps it |
| `ComponentStore::hostResource` | as before |
| `ComponentInstance::function`, `module`, `resource` | as before |
| Moving or destroying the store | allowed once it is not busy |

### Calls, budgets and teardown

What a component store takes from the core store under it, and what it gives back:

- **Nesting.** Each component call is one invocation of the store's core store, and each hop back into a
  guest (a lowered import reaching a lifted export, a host function calling an export) one more: a chain of
  N hops nests N + 1 invocations, against the lower of `ComponentLimits::maxNestedCalls` and the engine's
  `StoreLimits::maxNestedInvocations` (Calls and re-entrancy, above; Stack per hop for the thread's stack).
- **Steps.** One component call runs in one invocation scope, so its argument `realloc`s, the callee, its
  `post-return` and every hop it nests share the one step budget (`maxSteps`) the outermost call opened. The
  guest's `context.get` and `context.set` take none of it.
  One `instantiate` is one invocation too: every core instantiation and start function in it shares one
  budget, beside `maxInstantiationSteps`, which counts the plan's own steps.
- **Memory provision.** A store on an allocator that provides one memory (Memory provision, above) holds
  one memory in all, across every core instance of every component instance: a component whose core
  instances define two fails to instantiate with `AllocationFailure { Memory, Embedder }`. Give each
  `ComponentStore` an allocator of its own.
- **Host destructors.** A host resource's destructor runs when its own handle is dropped, by the guest or the
  host; for every own a guest still holds, when the store locks down or else is destroyed; and for every own
  the host still holds, when the store is destroyed: once each. The store's destruction runs them after the
  store refuses further calls, so a destructor that calls back meets `StoreDeleted` (a call, a drop, a host
  own); one a lockdown runs finds calls refused `LockedDown`. One that instantiates is refused `Reentrant`,
  as an instantiate from inside the store is. Keep what the destructors reach alive until the store is gone.
- **No re-entrant instantiate.** `instantiate` while the store is instantiating or running a call (from a
  host function, say) is refused (`Reentrant`) before its first step, so it changes nothing and does not
  lock the store down. Instantiate before calling, or in a store of its own.

### Checklist for an embedder hosting extensions

What Contour's extension host (P9) does, each item shown by `Extension_test.cpp`:

- Load each extension's component once, through an `ICoreModuleLoader` backed by the module cache, keyed by
  the engine's identity, the component's hash and the module's ordinal (or by the module's bytes and its context
  slot imports), and pass those imports on to the engine.
- Give every instance a `ComponentStore` of its own, with an allocator of its own: Contour's provision holds
  one memory, and each guest's instantiation allocates one.
- Set the caps: a lower `maxComponentBytes` for untrusted components, `maxLiveValueBytes` (Contour's
  `maxRenderBytes`), each host function's `maxCallBytes` (Contour's `maxHostCallBytes`), `maxHostOwns`, and
  the engine's `maxSteps` as a backstop for the interrupt.
- Run component calls on a thread whose stack fits the store's nesting limit (the formula above).
- Define each interface at the host's own version; older guests link by semver. Interfaces of types only
  need no definition.
- Label host functions as the WIT does, or define a generated catalog's `ParameterNames::Unnamed`.
- Write every host body `noexcept`, failing with a `HostFailure`, never by throwing.
- Drop every `Own` a body is given and does not hand back.
- Keep the host's resource objects (the `HostResourceTable`, and what its destructors reach) alive until
  the store is gone: the store's end destroys every own the host still holds, once.
- Interrupt a call past its deadline from a watchdog thread; after any failure that locks the store down,
  drop the store and instantiate afresh.
- Refuse an extension whose exports `TypedFunction::bind` does not find at their types.
- Map every failure onto the embedder's own errors by a table (Mapping failures, above), and tell a host
  body's failures apart by their codes.

For async components (Async host functions and the event loop, Host streams and futures, above):

- Drive the store's loop from the host's own: call `tick()` whenever an extension's completions may have
  arrived, and `runUntil(pending)` where the host must wait for one call; or use `call`, which is
  `callAsync` plus that loop and traps a deadlock where `runUntil` would return `Idle`.
- Never call `tick` or `runUntil` from inside the store (a host function, a producer, a consumer or a deferred
  work): they are refused, `LoopReentered`. Defer work the store must run later with
  `HostComponentContext::deferToNextTurn`.
- Settle every `IHostCompletion` exactly once, from any thread; one whose last reference ends unsettled
  abandons its call.
- Use `HostStream`, `HostFuture`, `Destination` and `Source` on the store's thread only; only
  `Waker::wake()` may be called from another.
- Set the async caps with the rest: `maxThreads`, `fiberHostReserveBytes` and `maxFiberStackBytes`.

## Interrupts and poll sites

`Store::interrupter()` returns the store's `Interrupter`, shared. `interrupt()` is one release store to
a lock-free atomic, callable from any thread, any number of times; it is final, never cleared. It exists
before any instantiation, so instantiation and start functions are interruptible too, and a watchdog
may keep it past the store. Raising it ends the running call with `Trap { Interrupted }` at its next poll
that tests the interrupt, at most one loop iteration later in Production code
([compiler.md](compiler.md#back-edges-that-call)), and every later call and instantiation fails at its first poll, before any guest
instruction runs.

`interrupt()` is async-signal-safe, but copying the `std::shared_ptr` is not: an embedder that
interrupts from a signal handler keeps a raw `Interrupter*` (`store.interrupter().get()`) where the
handler finds it, and keeps the `shared_ptr` alive for as long as the handler may run.

A guest parked in `memory.atomic.wait32` or `wait64` on a shared memory ends on an interrupt too, with
`Trap { Interrupted }`, even when a notify woke it at the same time (the notify still counts it). How fast
depends on the store's wait environment (`runtime::StoreServices::waitEnvironment`, which pairs the waiter a
wait parks through with the clock its timeout is measured on):

- `runtime::systemWaitEnvironment()`, the default, parks on a condition variable in slices of
  `runtime::DefaultWaitInterruptSlice` (1 ms) and sees an interrupt when its slice ends.
- `runtime::SystemWaitEnvironment::create(ParkWake)` parks on a wake seam, which `interrupt()` wakes at once:
  the store's `Interrupter` shares the waiter's ownership as its `api::IInterruptWake`, called after the
  flag is raised. The seams (`ParkWakeTable`) are the futex and the eventfd on Linux and the pipe on every
  POSIX system; Windows has none yet. One store parks on such an environment.

An `api::Store` parks on a futex seam of its own where the host has the row, and elsewhere in slices of its
engine's `EngineConfig::waitInterruptSlice` (1 ms by default, positive, checked), unless
`StoreOptions::waitEnvironment` names another environment. Either way, the time from
`interrupt()` to the end of the parked wait is held to p99 ≤ 10 ms (spec §7), on each wake seam and on the
slices: `Wait.interruptLatencyP99` in [performance.md](performance.md#threads).

A wake is wait-free, allocates nothing, takes no lock and calls only async-signal-safe functions, so
`interrupt()` keeps all its guarantees with one. `runtime::StoreServices::waitPolicy` decides what a wait
does at all: `WaitPolicy::Block` (the default) parks, `WaitPolicy::Trap` traps `WaitNotAllowed` before it
compares, for a store on a thread that must never park, and `WaitPolicy::Suspend` suspends the guest's fiber,
a component store's core store's, whose wait environment parks fibers ([threads.md](threads.md)). A memory admits `SharedMemoryOptions::maxWaiters`
waiting agents at once; the next traps `WaiterLimitExceeded`.

Every engine polls at the same Wasm-level places, so a limit cuts off at the same point in each.
At one poll that tests the interrupt, the interrupt is checked before the step charge, so `Interrupted` beats
`StepLimitExceeded`; a covered back edge ([compiler.md](compiler.md#back-edges-that-call)) tests it only where
its budget runs out, in the same order:

<!-- poll-sites:begin -->
- **function entry** (one step): every callee entry, before its first instruction: call, call_indirect, call_ref, the tail calls return_call*, host callees, and the embedder's entry (but never a component's context.get or context.set, whose access every engine makes itself); before the call depth and the frame's stack charge are checked, so a call refused for its stack has cost its step, and a spent step budget traps before an exhausted stack.
- **loop back-edge** (one step): every transfer of control to a loop label, whatever the instruction: br, br_if, br_table, br_on_null, br_on_non_null, br_on_cast, br_on_cast_fail, and a try_table catch clause.
- **host return** (one step): every return from a host function, whatever it returned (a component's context.get or context.set runs none); an interrupt, and then a spent step budget, replaces its outcome.
- **bulk granule** (one step): before every 65536 bytes of memory.fill, memory.copy, memory.init and instantiation's data copies, and every 4096 elements of table.fill, table.copy, table.init and instantiation's element copies and element item evaluation; for the arrays, before every 65536 bytes of numeric or packed elements, or 4096 reference elements, of array.new and array.new_default past one granule, array.new_data, array.new_elem, array.fill, array.copy, array.init_data and array.init_elem; copies visit their granules backwards when the destination is above the source.
- **instantiation** (one step): on entry to instantiation, and before the start function when the module has one.
- **unwind** (no step): every 4096 labels, catch clauses and frames an exception unwinds past.
- **collection** (no step): before every 4096 units of a collection's work, never before its first; a collection runs at an allocation once the bytes allocated since the last real collection reach the bytes live after it (1 MiB at the least) or the heap has no room, when an exception is allocated on a full arena, and when the host asks (Store::collect), under a host function too; its units, in order: each escaped exception, each global, each slot of each table whose element type is in the any, extern or exn hierarchy, each item of each element segment not dropped, each operand and each local of every active frame of every invocation in progress, the earliest first (every one, none pruned as dead), each slot of the host's root table, each value of the object or the payload being allocated; under the null collector, each reference field of each object of the heap; then what those reach: each 64 bytes of each object copied, and each payload value of each exception reached, once per exception; it charges no step, so only an interrupt stops it, before it reclaims anything: the copying collector pauses, and the next access to the heap (an entry into guest code, a host function's return, the host's use of the store) completes it, the null collector abandons it; the allocation, throw or Store::collect ends with Interrupted.
- **host bulk** (a step per 65536 bytes, at least one): where the embedder polls its own bulk work (Store::poll), at least every 65536 bytes of a component call's copies and transcodes, and before every 65536 bytes of a larger Store::arrayReadBytes or arrayWriteBytes; it charges the step budget of the invocation in progress, which an invocation scope (Store::openInvocation) shares between the calls made directly in it, and a charge the budget cannot take whole is refused, charging nothing.
- **atomic** (no step): before every atomic instruction other than memory.atomic.wait32 and memory.atomic.wait64, memory.atomic.notify and atomic.fence included, once its operands are popped and before its bounds and alignment checks, so a trapping access polls too; only when the store has a poll observer, so it charges nothing and an unobserved run takes none.
- **atomic wait** (one step): before every memory.atomic.wait32 and memory.atomic.wait64, after its bounds, alignment and sharing checks and before its wait policy is applied: the only poll a wait takes, so a spin on a wait whose timeout is 0 is metered as a loop is.
- **allocation** (a step per 64 bytes allocated, rounded up): before every allocation of a GC object (struct.new*, array.new*, a constant expression's), before it bumps, whether or not it then collects; it charges a step per 64 bytes of the object's size, rounded up, the size its type's layout gives, the same in every engine.
<!-- poll-sites:end -->

The block is generated from `runtime::PollSiteTable`, as the limits are. An `IPollObserver` given to the
store (`StoreOptions::observer`) sees every poll, on the executing thread, before the interrupt is
checked; poll-counting tests and profilers use it.

**A component's `context.get` and `context.set` are no poll site.** They are functions a guest imports, but no
host function runs for one: every engine reads or writes the current thread's context slot itself, however the
guest reaches the function (a direct, indirect, reference or tail call) and where the host calls it. Such an access
takes no step, no observer sees it, and it charges no stack values, so it succeeds at the deepest call the limits
permit. The code around it still polls, at its loops and function entries, and so stays interruptible. Every other
canonical built-in is a host callee and polls as one.

Every poll charges its step where the list says, in every mode. In Production code compiled without observer
polls, a loop back edge that a call of a function the module defines covers on every path through the loop's
body leaves the interrupt test to that callee's entry poll ([compiler.md](compiler.md#back-edges-that-call)):
the interrupt is seen at most one iteration later, at the callee's entry, and every step limit still traps at
the same back edge.

**Callbacks under compiled code run on the stub reserve.** Under the compiled engine an observer's
`onPoll` runs inside the `PollSlow` runtime stub, and an `IMemoryAllocator`'s grow inside `MemoryGrow`:
both on the stack the generated code left, within the 16 KiB stub reserve every compiled prologue keeps
free (`execution::StubReserve`), of which the stubs' own frames take at most 8 KiB
(`StubStackBudgetBytes`). Keep such callbacks shallow: no deep recursion and no large locals. A host
function is different: it gets whatever stack is left beyond its caller's frames.

**Unpolled host operations.** A few operations are the host's work, bounded by a limit or by the
module's size but not interruptible midway:

- a `HeapMemoryAllocator` grow, resizing and zero-filling its vector (bounded by `maxMemoryBytes`); an
  embedder's own allocator decides how long its grow takes;
- allocating a table, and filling a `table.grow`'s new elements (bounded by `maxTableElements`);
- filling the array `Store::newArray()` or `newArrayFromBytes()` allocated (bounded by `maxGcHeapBytes`);
- at instantiation, by the module's size and the decode limits: interning its types (`maxTypes`),
  resolving and checking its imports, allocating its functions and its tags (`maxTags`), evaluating
  its globals' initializers and allocating the globals (up to `DecodeLimits::maxGlobals`, a million),
  re-filling each table that has an initializer with its value, and building the instance's exports.

The component layer adds its own, each bounded by a cap but not interruptible midway:

- loading a component (`Component::load()`): decoding, validating and planning, bounded by
  `maxComponentBytes` and the type caps (only the `ICoreModuleLoader` may end it, by refusing);
- the `canonical::Values` route's reads after a call: `StringValue::utf8()`, which `TypedFunction` uses
  to read a `std::string` result off that route, converts a string the guest gave in UTF-16 or Latin-1 in
  one pass, reserved once at the most it can take, bounded by `maxLiveValueBytes`; the direct route's
  typed lift converts a granule at a time and polls each (`api::BulkPollBytes`);
- building and destroying a `canonical::Values` on the host's side, bounded by `maxLiveValueBytes`;
- `ComponentInstance::call()`'s argument checks, the structural type comparison and the walk over the
  arguments' handles, bounded by the function's types and the arguments' size;
- a store's teardown, destroying the host resources its tables and the host still hold, bounded by
  `maxHandles` and `maxHostOwns` (each `destroy()` is the embedder's).

**Latency.** The specification bounds the 99th percentile of interrupt-to-return at 10 ms on the
reference machine, a fifth of the 50 ms Contour gives a guest before it kills the helper. Release builds
measure it: `ctest --preset clang-release-perf` (the other test presets leave the `perf` label out, as it
asserts wall-clock time) runs `Latency.interruptToReturnP99`, 200 trials of a spinning call that a
watchdog thread interrupts, and prints the p50, p99 and maximum.

## Debugging a guest

An embedder can stop its guest at any instruction, step it, read and change its state, and call its functions
while it is paused. The API is in `isoline::debug`, and works for every module: it knows instructions, locals and
memory, not source lines or variable names. Those come from a module's debug information through a library on top of it,
`isoline::symbols`: [debug-symbols.md](debug-symbols.md) shows a debugger for C++ source with it. Both are libraries.
The debugger for users is `isoline debug`, a server of the Debug Adapter Protocol over them:
[debugging.md](debugging.md).

Three things take part:

- an **engine that makes debug code**, `EngineConfig::debugCode = DebugCode::Emitted`, which only the interpreter
  can (checked). It is part of the engine's identity, so a module loaded by another engine cannot be debugged
  (`EngineMismatch` at instantiation, `NoDebugCode` for a breakpoint);
- a **`Debugger`**, given to a store as `StoreOptions::debugger`. It holds the breakpoints and serves one live store
  at a time. A store cannot have a poll observer beside it (`DebuggerWithObserver`);
- its client, your **`IDebugHandler`**, whose `onStop()` is called at every stop and answers how the guest goes on.

`examples/website/debug_guest.cpp` is a whole one, shown here in parts. It includes `isoline/debug/CodeMap.hpp`,
`isoline/debug/Debugger.hpp` and `isoline/debug/PausedGuest.hpp`, and writes `api` for `isoline::api` and `debug` for
`isoline::debug`. Its helpers are in `examples/website/Guest.hpp`: `website::load()` compiles the text
(`text::compileText()`) and loads it (`Engine::load()`), `website::start()` is `Store::instantiate()`, and
`website::fail()` prints a message and ends the program.

The guest calls `$square` twice:

<!-- example: examples/website/debug_guest.cpp#guest -->
```cpp
constexpr auto Guest = std::string_view { R"(
    (module
      (func $square (param $x i32) (result i32)
        (i32.mul (local.get $x) (local.get $x)))
      (func (export "sum_of_squares") (param $a i32) (param $b i32) (result i32)
        local.get $a
        call $square     ;; instruction 1: the breakpoint
        local.get $b     ;; instruction 2: where a step over the call ends
        call $square
        i32.add))
)" };
constexpr auto Square = uint32_t { 0 };       // Both functions by index,
constexpr auto SumOfSquares = uint32_t { 1 }; // which a compiler knows of the code it made.
constexpr auto LocalB = uint32_t { 1 };
```

The client goes by the reason of the stop. At the breakpoint it steps over the first call. After the step it changes
a local, asks the guest for a square, and lets it run:

<!-- example: examples/website/debug_guest.cpp#handler -->
```cpp
/// The debugger's client: it is asked at every stop how the guest goes on.
class Client final: public debug::IDebugHandler
{
  public:
    /// No exception may leave it. The output of this one throws where it cannot be written; a debugger that
    /// must outlive that catches it here.
    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override
    {
        auto const resume = answer(guest);
        if (resume)
            return *resume;
        std::println(stderr, "the debugger failed: {}", resume.error());
        return debug::Resume { .kind = debug::ResumeKind::Terminate }; // Ends the call, not the store.
    }

  private:
    using Answer = std::expected<debug::Resume, std::string_view>;

    /// Goes by why the guest stopped.
    [[nodiscard]] static Answer answer(debug::PausedGuest& guest)
    {
        switch (guest.reason())
        {
            case debug::StopReason::Breakpoint: return atBreakpoint(guest);
            case debug::StopReason::Step: return afterStep(guest);
            default: return debug::Resume { .kind = debug::ResumeKind::Continue };
        }
    }

    /// The function the guest stands in. At a trap there may be none left, or a host function's.
    /// @return Its frame; null where it is not one of the guest's.
    [[nodiscard]] static debug::FrameInfo const* newestFrame(debug::PausedGuest const& guest)
    {
        auto const frames = guest.frames();
        return frames.empty() || frames.front().kind == debug::FrameKind::Host ? nullptr : &frames.front();
    }

    /// Shows the newest frame's locals, and steps over the call the guest is before.
    [[nodiscard]] static Answer atBreakpoint(debug::PausedGuest& guest)
    {
        auto const* const frame = newestFrame(guest);
        auto const locals = guest.locals(0);
        if (frame == nullptr || !locals)
            return std::unexpected { "no locals" };
        std::println("breakpoint in function {}", frame->location.function);
        for (auto const& local: *locals)
            if (auto const* const value = std::get_if<api::Value>(&local))
                if (auto const* const number = std::get_if<api::I32>(value))
                    std::println("  a local is {}", number->bits);
        return debug::Resume { .kind = debug::ResumeKind::StepOver };
    }

    /// Makes $b 5, and asks the guest itself what the square of that is.
    [[nodiscard]] static Answer afterStep(debug::PausedGuest& guest)
    {
        auto const* const frame = newestFrame(guest);
        if (frame == nullptr)
            return std::unexpected { "no frame" };
        auto const five = api::Value { api::I32 { 5 } };
        if (!guest.setLocal(0, LocalB, five))
            return std::unexpected { "$b was not set" };

        auto const square = guest.function(frame->instance, Square); // It is not exported.
        if (!square)
            return std::unexpected { "no function $square" };
        auto result = std::array<api::Value, 1> {};
        // At most 1000 steps, so that a call that never ends does not hang the debugger.
        if (!guest.call(*square, std::span { &five, 1 }, result, debug::StepBudget { .steps = 1000 }))
            return std::unexpected { "$square failed" };
        std::println("stepped; $b is 5 now, and its square {}", std::get<api::I32>(result[0]).bits);
        return debug::Resume { .kind = debug::ResumeKind::Continue };
    }
};
```

The handler must outlive the debugger, and the debugger the store:

<!-- example: examples/website/debug_guest.cpp#attach -->
```cpp
// Only an engine that makes debug code has guests that can stop.
auto const engine = api::Engine { api::EngineConfig { .debugCode = api::DebugCode::Emitted } };
auto memory = api::HeapMemoryAllocator {};
auto client = Client {};
auto debugger = debug::Debugger { client }; // Outlives the store, as its client outlives it.
auto options = api::StoreOptions {};
options.debugger = &debugger;
options.stackFit = api::StackFit::FitToThisThread; // A Windows program's first thread has 1 MiB.
auto const created = api::Store::create(engine, memory, options);
if (!created)
    website::fail("cannot make a store");
auto& store = **created;
```

`StackFit::FitToThisThread` matters on Windows, where a program's first thread has a stack of 1 MiB: in a debug or an
MSVC build the default limits do not fit it, and `Store::create()` refuses them with `NativeStackTooSmall` (*Limits*,
above). The handler and what it calls run on the same stack, on top of the guest. If it goes deep, raise
`StoreOptions::reservedStackBytes`.

A breakpoint is set on a module, and stops every instance of it:

<!-- example: examples/website/debug_guest.cpp#breakpoint -->
```cpp
auto const module = website::load(engine, Guest);
auto const map = debug::CodeMap::of(module);
if (!map)
    website::fail("the module has no debug code");
// Set before the module is instantiated, a breakpoint stops its start function too.
auto const breakpoint = map->locationOf(SumOfSquares, 1).and_then([&](debug::CodeLocation const& where) {
    return debugger.setBreakpoint(module, where);
});
if (!breakpoint)
    website::fail("the breakpoint was refused");
```

The guest is then called as ever. The program prints what `examples/website/debug_guest.expected.txt` holds:

<!-- example: examples/website/debug_guest.cpp#run -->
```cpp
auto const instance = website::start(store, module);
auto const sumOfSquares = instance.typed<int32_t(int32_t, int32_t)>("sum_of_squares");
if (!sumOfSquares)
    website::fail("the guest has no function sum_of_squares()");
auto const sum = sumOfSquares->call(store, 3, 4); // The client is called within this call.
if (!sum)
    website::fail("sum_of_squares() failed");
std::println("sum_of_squares(3, 4) = {}", *sum); // 3 * 3 + 5 * 5, not 3 * 3 + 4 * 4.
```

### While the guest is paused

`onStop()` runs **on the guest's thread, inside the call** that runs the guest, and the guest stays paused until it
returns. There is no other way to pause: the call never returns to its caller half done. So a debugger with a user
interface takes one of two shapes:

- **Serve the interface inside the handler.** `onStop()` reads requests and answers them, until one says how to go
  on. This is the simplest shape, but nobody reads requests while the guest runs, so *Pause* needs a second thread.
- **Run the guest on a thread of its own.** The interface's thread puts requests into a queue. `onStop()` announces
  the stop, takes requests from the queue, carries them out, and returns when one resumes the guest. Create the store on
  that thread too, so that its limits are fitted to the right stack.

Prefer to carry requests out on the guest's thread. While `onStop()` waits for another thread, that one may read and
write the `PausedGuest` and set and clear breakpoints, but only the guest's thread may call the guest
(`PausedGuest::call()`) or use the store.

`onStop()` must not throw, which ends the process, and must not destroy the store or the debugger. The `PausedGuest`
ends as it returns, and so do the object handles and exceptions it gave. Keep numbers, and read the rest again at the
next stop.

**Pausing a running guest.** `Debugger::requestPause()` may be called from any thread at any time. The guest stops
before its next instruction, with `StopReason::Pause`. It does not interrupt a host function or an atomic wait the
guest is in; the stop comes after it. With no guest running, the next call stops at once. If the guest stops for another
reason first, that stop answers the request, and `PausedGuest::answersPauseRequest()` says so.

**Breakpoints from another thread.** The debugger locks nothing, so one thread at a time uses it. Another thread than
the store's may set and clear breakpoints at two times only: while there is no store or it is idle, and while its
thread waits in `onStop()`. Idle means that no call into the store runs, that nothing is being instantiated, and that
the store is neither being made nor destroyed. A component store is idle between two turns of its loop, too. It is
not enough that no guest code runs: `Store::instantiate()` and
the end of the store write the same tables, and a breakpoint set meanwhile is a data race.

A debug adapter gets this right by its order. Breakpoints usually arrive before the program starts. Load the module,
set them all, and only then let the guest's thread instantiate it: that catches the start function too. A breakpoint
that arrives later waits in the queue. Call `requestPause()`, carry the request out in the handler, and answer the
`Pause` stop with `Proceed` if the user asked for none. A mutex or a queue between the two threads gives the order.

**Watchdogs.** A paused guest takes no steps, but the clock goes on. An interrupt raised during a pause ends the
guest as soon as it goes on, and is final for the store (*Interrupts and poll sites*, above). So stop a wall-clock
watchdog when `onStop()` begins, and start it again when it returns.

### Debugging a component

A component store takes a debugger as `ComponentConfig::debugger`. Make the store with `ComponentStore::create()`,
which refuses with the `StoreError`s of `Store::create()` what the constructor takes for a broken precondition.
Breakpoints go into the component's core modules, `Component::coreModules()`. All that this section says of a call holds
then, and besides:

- **A guest that waits for the host is not stopped.** `requestPause()` stops it once it goes on. An embedder that drives
  the store with `tick()` may set and clear breakpoints between two turns, on the store's thread or while that waits.
  `ComponentStore::threads()` says there whether the guest waits for the host or only for its turn, and
  `Debugger::suspended()` gives the stacks of its threads to read, as `PausedGuest::suspended()` does at a stop.
- **A trap of the component model** is `TrapCode::HostTrap` to `PausedGuest::trap()`. `ComponentStore::trapMessage()`
  says at that stop what it is; it is empty where the core code itself trapped.
- **Every trap ends the store,** as it does without a debugger, and so does `ResumeKind::Terminate`. The threads that
  still wait are taken off their stacks then, which is no stop.
- **Every thread stops,** though a program of the wasi-sdk has but one. A component may start more, or have several
  calls in progress. `PausedGuest::frames()` is the stack of the thread that stopped, which is the one that
  `ComponentStore::threads()` lists as `GuestThreadState::Running`. The list has every thread, with an id that stays the
  same as long as the thread lives, the export whose call it belongs to, and what it waits for (`GuestWaitTable`).
  `PausedGuest::suspended()` has the stacks of the threads that wait, with frames, locals and operands to read. An
  entry's `stack` tells which is whose, as `PausedGuest::stack()` does for the one that stopped.
  A step belongs to its thread: what other threads run meanwhile does not end it, but a breakpoint there does, unless it
  is answered with `Proceed`. `requestPause()` is answered by whichever thread runs next. `Continue` lets all of them go
  on, in their turns; one cannot go on alone, as it would soon wait for another. A function lifted with a callback runs
  on a new stack at each call of it, so a step ends with the call, and does not stop in the next one.
- **`PausedGuest::call()` may not wait.** A guest function that sleeps, reads or writes is refused where it would wait,
  with `CallRefusal::WouldWait`: the thread it would suspend is the one that is stopped. What it changed until
  then stays changed, but nothing it began reaches the guest later: a call of the host may go on, its result is dropped.
  The same holds where a trap of the component model ended the call, which then ends the call alone.
  Where the guest stopped in a component that uses no `context.get` or `context.set`, a function that may reach another
  one's is refused with `CallRefusal::NoThread`, before it runs: no thread is there whose slots, and so whose stack
  pointer, it could use. Not seen is a way there through a function reference that a GC object or an exception holds, or
  through guest code that a host function calls: such a call ends the process where it reaches a slot.
- **`onStop()` runs on a fiber's stack** as a rule, the stopped thread's: `ComponentLimits::fiberHostReserveBytes`, 1 MiB
  unless set. At a breakpoint of a plain program all but some 11 KB of it is left, but a guest that nests calls through
  the host deeply takes nearly all, and past the end the process ends. So neither recurse deeply there nor keep large
  arrays. Hand work such as reading debug information to another thread, and wait for it.

### Why it stopped

`PausedGuest::reason()` says which of these it is:

| `StopReason` | When | More |
|---|---|---|
| `Breakpoint` | before an instruction with a breakpoint | `breakpoint()` |
| `Step` | where the step last asked for ended | |
| `Pause` | before the next instruction after `requestPause()` | |
| `Entry` | before the first instruction of an outermost call, with `DebuggerOptions::entry` | |
| `Throw` | before an instruction that throws, with `DebuggerOptions::throws` | `thrown()`, `thrownPayload()` |
| `Trap` | after an instruction trapped, with `DebuggerOptions::traps` | `trap()` |

To stop at the start of a program, ask for `StopAtEntry::Yes`. Every later call from the host stops too, and so does a
start function: answer those with `Proceed`.

At every reason but `Trap` the newest frame is a function of the guest. At a trap look first: `frames()` may begin
with a host function, or be empty, where a function's last act was a tail call that trapped. The sample's
`newestFrame()` does.

### Going on

`onStop()` answers with a `Resume`:

| `ResumeKind` | The guest |
|---|---|
| `Continue` | runs until something else stops it |
| `Proceed` | goes on as if it had not stopped here; a step still in progress goes on too |
| `StepIn` | stops at the next instruction, in whatever function |
| `StepOver` | stops at the next instruction of this function, or in a caller once it has returned |
| `StepOut` | stops in the caller, after its call or where it catches an exception |
| `Terminate` | ends: the outermost call fails with `Trap { Interrupted }`, and the store stays usable |

**Conditions, hit counts and log points** are the client's. Its handler evaluates the condition, counts, or prints,
and answers `Proceed` where the guest is not to stop. `Continue` would be wrong there: it ends a step in progress, so a
step over a line with a false condition in it would run away. If several breakpoints are at one instruction,
`PausedGuest::breakpoint()` names the one set first, and each `Proceed` brings the next.

**A step that was reported is over.** At a `Step` stop `Proceed` does not bring it back: the guest runs on, as after
`Continue`, unless a pause was asked for meanwhile, which `Proceed` lets it report at once. To pass over a place the
user should not see, such as code without a line, answer with a new step.

**A step may end without a stop.** It ends with the outermost call at the latest, so a `StepOut` from an exported
function runs to the end of the call. A user interface must take the call's return as an end of the step, too.

**Stepping by source line.** The API knows no lines, so the client brings a table of its own, from a compiler that
wrote down which instructions it made for which line. `CodeMap::locationOf(function, instruction)` turns an
instruction, counted within its function, into the `CodeLocation` the API uses, whose offset is in bytes from the start
of the module. A function's index counts the imported functions first, here as everywhere. An instruction the function
does not have is refused with `NoSuchInstruction`; `instructionCount(function)` says how many there are.

To step a line, put its offsets into `Resume::within`. The guest then goes on while the function is within them. A line
may have several ranges, such as the head and the tail of a loop: give them all. After a function returned, the
guest stands in the middle of its caller's line; a client that wants to stop at the start of a line steps on from there
within that line's ranges. Isoline reads no line tables, but gives the bytes of DWARF and of any other custom section
(`CodeMap::customSections()`), and the place DWARF's offsets count from (`codeSectionOffset()`).

**Just my code.** To step through a library without stopping in it, answer each stop there with a `StepIn` within the
library function's whole range. The guest then stops when that function calls another, so a callback into the user's
code is not missed, and when it returns. `PausedGuest::moduleOf()` tells whose code a frame runs. Only the frame the
step began in is held against the ranges, so one range from 0 to the largest offset covers any function.

**Breakpoints that cannot be.** Only an instruction that can run is a stop. A breakpoint elsewhere is refused with
`NotAStop`, and `BreakpointError::nextStop` offers the function's next one. A breakpoint after a block that never ends,
such as an endless loop, may be accepted all the same, and is then never hit.

### Traps and exceptions

A `Debugger` made with `DebuggerOptions { .traps = StopOnTrap::Yes }` stops where the guest traps, before its frames
are gone. Everything can be read there but the operands of the instruction that trapped. Guest functions can be called,
though after an interrupt, or with the stack used up, such a call traps as well.

Whatever the handler answers, the trap ends the call into the guest it arose in. If a host function made that call and
does not pass the trap on, the answer counts for what follows: a step stops in the guest function that goes on, or,
stepping in, in what that host function calls next, and `Terminate` ends the outermost call.

With `.throws = StopOnThrow::Yes` the guest stops at every `throw` and `throw_ref`, before anything is unwound. To stop
at some only, look at `PausedGuest::thrown()` and answer the others with `Proceed`:

- its `tag` equals `Tag::address()` of the tag to look for, which `PausedGuest::tag(instance, index)` gives, exported or
  not;
- its `instruction` is `ThrowRef` where an exception that was caught is thrown on, as clean-up code does. A client that
  reported the `throw` lets this one go.

`PausedGuest::thrownPayload()` gives the values. A host function's own throw is not reported. If the guest catches that
exception and throws it on, the `ThrowRef` is the first the client hears of it, so do not ignore every `ThrowRef`.

### Reading, writing and calling

`frames()` is the call stack, the newest first, over every nested call; a host function between two guest functions is
one frame without values. `locals(frame)` and `operands(frame)` read a frame, `setLocal()` changes it. Globals,
tables, memories and tags are reached by `FrameInfo::instance` and their index in the module, exported or not. Every
refusal is a value, a `DebugError`, so what a user typed can be passed on.

A `DebugValue` is an `api::Value`, or a `BorrowedException` for a reference to an exception, which `exception()` looks
into. A struct or an array is a handle: `structField()`, `arrayLength()` and `arrayElement()` read it, and
`Store::structSet()` and `arraySet()` change it. Reading through `PausedGuest` never changes what the guest can notice,
so use it rather than the store's own functions. Exceptions can be read but not written.

`PausedGuest::call()` runs a guest function, exported or not (`function(instance, index)`). This is how to format a
value the guest knows best, or to evaluate an expression: compile it into a module, instantiate it through
`PausedGuest::store()`, and call it. The call:

- stops nowhere, whatever breakpoints and traps it meets;
- has a step budget of its own, `StepBudget`, so that it cannot hang the debugger nor use up the guest's steps;
- returns its trap or exception as an error, and the paused guest goes on unharmed;
- really runs: what it changes in memory, globals and objects stays changed;
- ends the loan of every exception read before. An exception it returns becomes readable by `borrow()`.

Only the call has a budget of its own. The steps of instantiating a module within `onStop()` are charged to the paused
call and may end it, and an instance lives as long as the store. So make the module of a condition once, keep its
function, and call it at every stop.

A client that calls much at one stop opens a `RootScope` around each call, so that handles do not pile up.

**Modules added while the store lives** need nothing special. Load each with the same engine, set its breakpoints
before instantiating it, and compare `Module::code()` of `PausedGuest::moduleOf()` with that of your modules to find
which one a frame runs. Its start function stops like any other code, unless the instantiation happens within
`onStop()`. A breakpoint keeps its module alive, so clear the breakpoints of a module you drop.

**Starting over.** Breakpoints stay with the debugger when its store ends. Give the same debugger to a new store, and
instantiate the same `Module`s again. A pause that nobody answered ends with the old store, and does not stop the new
one.

### What it costs, and what is missing

- **Debug code is slower.** With a debugger attached and nothing to stop at, a guest takes on average about 6
  times the instructions of the production interpreter, and about 3.3 times fewer than the reference interpreter. That
  counts instructions, not time, and some guests are far from the average
  ([interpreter.md](interpreter.md#debug-bodies)). Load with an engine without debug code when
  nobody is debugging.
- **It is larger.** Lowering it takes more memory, so a large module may exceed `LoadLimits::maxCompileBytes` as debug
  code alone (`CompileLimitExceeded`). Raise that limit in the engine that debugs.
- **Stepping over a long call is slow.** Every instruction of the callee is checked meanwhile. A breakpoint after the
  call and `Continue` is much faster.
- **Only guests started for it.** The debugger is part of the store from its creation. It cannot be attached to a
  running store, nor to another process.
- **Only the interpreter.** Neither compiled code nor the reference interpreter can be debugged.
- **Threads one by one.** Each thread of a guest is a store, with a debugger of its own. Pausing one leaves the others
  running, and they may change a shared memory while you look at it.
- **A tail call hides the frame it replaced.** Where a tail call itself traps, by the step limit or an interrupt, say,
  its function's frame is gone already. `frames()` then begins with the caller, or is empty: a tail-recursive loop that
  is ended this way may show nothing at all.

## Bulk operations

`memory.fill`, `memory.copy`, `memory.init`, `table.fill`, `table.copy`, `table.init` and
instantiation's segment copies work in granules (65536 bytes, 4096 elements) and poll before each. An
`Interrupted` or `StepLimitExceeded` midway leaves the granules already written in place: a bulk
operation is not atomic, the guest sees partial writes after the trap, and so does the embedder. The
granule order is part of the cross-engine contract, and depends on the addresses alone: a copy whose
destination address is above its source address goes backwards, whether or not the two ranges overlap
and when they lie in two different memories or tables; every other copy, and every fill and init, goes
forwards. Backwards is what lets an overlapping copy read every byte before it overwrites it; applying
it by address alone keeps the visible partial writes after an interrupt the same in every engine.

## Exceptions

An exception the guest throws and nothing catches ends the call as `UncaughtException`, a copy of its
tag and payload. `UncaughtException::tag` compares with the `address()` of the `Tag` an instance
exports (`Instance::tag(name)`), whose `type()` lists the payload's types.

A store holds its exceptions in an arena capped by `maxExceptions` and `maxExceptionValues`; when it is
full, an allocation sweeps it and reclaims what no root reaches. An `exnref` handed to the embedder (in
a call's results or an uncaught exception's payload) or to a host function (as an argument) is
*escaped*: it stays valid, and its slot taken, for the store's life. An arena full of escaped
exceptions therefore traps every further throw with `ExceptionLimitExceeded` until the store is
dropped. A host function that keeps an `exnref` it only borrowed (one read through
`HostContext::store()`, or returned by `addException()` or `invoke()`) past its frame calls
`HostContext::markEscaped()`, or a later sweep may reclaim it.

**Host functions that throw.** A host function throws by returning `Thrown { exception }`: an exception it
allocated with `HostContext::addException(tag, payload)` (the payload checked against the tag's parameters, a
mismatch a `HostFailure{ArgumentMismatch}`; `Trap{ExceptionLimitExceeded}` when the arena is full), or one a guest
function it called through `invoke()` threw. It is thrown on in its Wasm caller, whose `try_table`s may catch it as
if the caller had thrown it there; a `Thrown` of an exception the store does not hold (never allocated, or reclaimed) is a
`HostFailure{ResultMismatch}`. Every engine counts the unwind alike: the labels, catch clauses and frames it passes
poll as *unwind* (*Interrupts and poll sites*), so an unwind past many frames can be interrupted, and leaving a frame
gives its depth and stack values back. The tag a clause catches is matched through the clause's own instance, so a
tag a host imports into two instances is one tag to both.

**The arena under compiled code.** The compiled engine reports the same roots to the sweep as the interpreters: every
`exnref` local and operand of every compiled frame, dead ones included, read from the frame's stack map at the call
it is stopped at, and the rest of its locals and operands counted. A full arena therefore reclaims, and refuses with
`ExceptionLimitExceeded`, at the same throw in every engine and both modes. A collection runs under a host function
too: the host's references are handles (*Garbage collection*), and an exception it borrows is kept alive for its
call, so an `addException()` on a full arena under a host collects as a guest's throw does.

**Uncaught, in compiled code.** An exception no compiled frame catches leaves the invocation through the entry
trampoline's trap exit with `Thrown` pending, and the call ends as `UncaughtException`, as it does in the
interpreters. A host function that called the guest through `invoke()` gets it back as `Thrown`, and may return it
to throw it on into its own caller. The unwinder never unwinds C++ frames: a host function's frame always returns.

**Compiled engines.** Exception handling compiles on x86-64 and arm64, and its row of the compiler's feature table
is `Compiled` since P5b-b's gate (Task 17): `compiledFeatures()` includes it, so an `ExecutionEngine::Compiled`
engine may be configured with it, and `chooseEngine()` and `identityOf()` keep a request for it. Three compile
limits bound what the compiler builds for it, each part of the engine's identity:
`CompileLimits::maxExceptionEdges` (4'000'000 per function, `TooManyExceptionEdges`), `maxRootCells` (100'000 per
function, `TooManyRootCells`) and `maxStackMapSlots` (16'000'000 per function, `TooManyStackMapSlots`), each
refused `CompileRefused` with that `CompileErrorCode`. How the compiler does it is [compiler.md](compiler.md#exception-handling-p5b-b).

**Precompiled objects.** An object compiled with exception handling carries its exception records: every call site
an exception may unwind through, the `try_table`s and their clauses, the landing pads and the stack maps, and each
frame's spill range. The object format is version 4 since these records' loader checks: an object of an earlier
version is a cache miss, never loaded, and `loadPrecompiled()` refuses records that would make the unwinder or the
sweep read outside the code, its frames or the module (`PrecompiledRefused{StructureInvalid}`, its `PayloadError`
naming the record; [cache.md](cache.md#the-payload)).

## Garbage collection

Every engine runs WebAssembly 3.0's garbage collection: both interpreters, and the compiled engine since P20b, in
both modes. How the collector works, what is a root and what keeps the engines equal is
[garbage-collection.md](garbage-collection.md); this section is what an embedder does with it.

**The collector** is chosen once, by `EngineConfig::collector`, for every store of the engine:
`CollectorKind::Copying`, the Cheney semispace collector and the default, or `CollectorKind::None`, which never
reclaims an object (exceptions it still reclaims) and suits a short-lived store. A store's objects live in its own
GC heap, which two limits bound (*Limits*):

- `maxGcHeapBytes` bounds the bytes the heap reserves at any instant, **both semispaces included**, so that a
  collection's peak never exceeds it: **a guest holds at most half of `maxGcHeapBytes` live**, 512 MiB of the
  default 1 GiB. An allocation no collection made room for traps `AllocationLimitExceeded`; the host's allocator
  never fails through the heap. The memory comes from the host's allocator, or from an `IHeapMemory`
  (`runtime::StoreServices::heapMemory`).
- `maxHostRoots` bounds the handles a host holds at once (below).

Every allocation charges a step per 64 bytes, rounded up, and a collection charges none, so step budgets are the
same under every collector (*Interrupts and poll sites*).

**Handles.** A host never sees a GC object's heap offset, which the next collection would move. Every object
reference the api hands out, a `call()` result, a `globalValue()` or `tableGet()`, a field read, a new object, is a
*handle*: a slot of the store's root table, whose address holds the slot and the store's tag and whose
`heap.typeIndex` holds the slot's generation. Pass it back as it is: every call, `setGlobal()`, `tableSet()`,
`define*()` and accessor resolves it where the object lies then. A handle of a released slot is refused
`RefError::Released`, one of another store `RefError::WrongStore`; neither is ever read, and a slot's generation
never wraps onto a live slot. Nulls, `i31`s, functions, host objects and exceptions are no objects a collector moves
and cross as themselves.

A handle is rooted in the innermost open `RootScope` (`isoline/api/Roots.hpp`), and released when the scope ends.
Scopes are RAII and nest, each ending before the one opened before it (checked; each fiber's stack has its own
nesting). A handle taken while no scope is open lives as long as the store, so a host that never opens a scope
fills `maxHostRoots`, after which a read that would make a handle is refused (`HostRootLimit` from `globalValue()`
and `tableGet()`, `AllocationLimitExceeded` from a call's results, `RefError::LimitExceeded` elsewhere).
`Store::own(handle)` makes an `OwnedRoot`, move-only, that keeps its object past every scope until it is destroyed,
charged against `maxHostRoots` meanwhile.

<!-- example: examples/website/gc_roots.cpp#roots -->
```cpp
auto const box = store.defineStructType(StructType {
    .fields = { FieldType { .storage = { .value = isoline::binary::I32 },
                            .mutability = Mutability::Var } } }); // (struct (field (mut i32)))
if (!box)
    return EXIT_FAILURE;
auto kept = std::optional<OwnedRoot> {};
{
    auto const scope = RootScope { store }; // every handle taken below is released at its end
    auto const object = store.newStruct(*box, std::array { Value { I32 { 7 } } });
    if (!object)
        return EXIT_FAILURE;
    auto const field = store.structGet(*object, 0); // I32 { 7 }
    auto owned = store.own(*object);                // survives the scope
    if (!field || !owned)
        return EXIT_FAILURE;
    kept.emplace(std::move(*owned));
}
```

**The objects' api** (`api::Store`; refusals are `RefError`):

| Call | Returns | Refusals |
|---|---|---|
| `defineStructType(type)`, `defineArrayType(type)` | a `StructTypeHandle`, `ArrayTypeHandle`: the type interned as a group of its own, final, with no supertype, so it is the type a module declares that way | `DefineError`: `InvalidType{ConcreteTypeIndex}` for a field naming a concrete heap, `LimitExceeded` (`Types`) |
| `newStruct(type, fields)`, `newArray(type, length, init)` | a handle to the new object, as `struct.new` and `array.new` make it | `WrongStore`, `TypeMismatch`, `Released`, `LimitExceeded` (the heap or the roots) |
| `structGet(object, field)`, `structSet(object, field, value)` | the field, a packed one zero-extended; nothing | `NotAnObject`, `TypeMismatch`, `Released`, `WrongStore`, `FieldIndex`, `Immutable`, `LimitExceeded` |
| `arrayLength(array)`, `arrayGet(array, index)`, `arraySet(array, index, value)` | the length; the element, as `array.get_u` reads it; nothing | as above, `OutOfBounds` for the index |
| `newArrayFromBytes(type, bytes)` | a handle to a new array whose elements are the bytes | `WrongStore`, `TypeMismatch`, `LimitExceeded` (the heap or the roots, or a poll that stopped the allocation) |
| `arrayReadBytes(array, first, destination)`, `arrayWriteBytes(array, first, source)` | nothing: the elements from `first` on copied to the buffer, or from it, whose size says how many | as `arrayLength()`, `TypeMismatch` for the elements or the buffer's size, `OutOfBounds` for the range, `Immutable` for a write, `LimitExceeded` for a poll that stopped it |
| `matches(reference, type)` | whether the reference is of the type, as `ref.test` asks | `Released`, `WrongStore` |
| `own(reference)` | an `OwnedRoot` | `NotAnObject`, `Released`, `WrongStore`, `LimitExceeded` |
| `collect()` | nothing: the heap and the exception arena collected now | the `CallError` of an interrupt that paused it |

`newStruct()` and `newArray()` allocate first and resolve the handles among their values after, so a collection the
allocation runs cannot leave them stale. Outside a call they poll nothing and charge no step. Types are in store
form: a concrete heap names a `TypeId` (`StructTypeHandle::id()`). A packed field reads back zero-extended, as
Wasmtime reads it.

**Bytes of an array.** `newArrayFromBytes()`, `arrayReadBytes()` and `arrayWriteBytes()` copy the elements of an
array of numbers or of a packed type in one call, where `arrayGet()` and `arraySet()` cross once per element.

- The bytes are **little-endian on every host**, a float as its bits, as linear memory and `array.new_data` have
  them, so a buffer may be a `memoryRange()` view. A single-byte element has no order.
- Elements that are references are refused `TypeMismatch`, and so are `v128`s, which no bulk copy carries yet, and
  a buffer whose size is no whole number of elements.
- The range is checked before anything is copied. An empty one is allowed, at the array's end too.
- Inside a call, or an open invocation, a read or a write of more than `BulkPollBytes` (65536) bytes polls before
  every `BulkPollBytes` of them (the `host bulk` row of *Interrupts and poll sites*). A poll that stops it, for an
  interrupt or a spent step budget, is `LimitExceeded`, and the bytes before it are copied. A shorter copy polls
  nothing, so a host function that makes many polls for itself (`Store::poll()`).
- `newArrayFromBytes()` polls and charges as `newArray()` does: once, at its allocation, a step per 64 bytes, and
  an interrupt or a spent step budget there is `LimitExceeded`, nothing allocated. Its copy is not interruptible
  midway; `maxGcHeapBytes` bounds it. A buffer larger than the whole of `maxGcHeapBytes` is refused before the
  allocation, so it polls nothing and charges nothing. One that only exceeds the half that can be live is refused
  by the allocation, after its poll and its charge.
- A poll observer calls none of the three (checked): it may run while a collection moves the array.

**Host functions.** Every object argument a host function receives is a handle rooted for the call, in a scope of
its own, so it may allocate, call back into the guest or `collect()`: collections run under host functions, and
the guest's frames below are roots. Its object results are handles too, resolved once it has returned. An
exception it borrows (from `addException()` or `invoke()`) is kept alive for its call. Typed host functions
(`makeTypedHostFunction`) refuse reference types at compile time, so GC references take the generic path; a
`TypedCall` whose signature holds a `Ref` takes the checked path, its objects as handles.

**An interrupted collection is paused.** A collection polls every 4,096 units of its work and, when it sees the
interrupt, pauses where it is and the call returns `Interrupted`; the interrupt's latency does not grow with the
heap. The next access to the heap completes it first: a call or an instantiation (which, the interrupt being
final, then traps `Interrupted` before any guest code runs), a host function's return, every accessor above, a
`RootScope`'s end, `define*()` and `growTable()`. A host access completes it unpolled, so the rest of the
collection's cost falls on that access, not on the interrupt. `CollectionLatency.interruptP99`
(`benchmarks/CollectionLatency_test.cpp`) measures the time from `interrupt()` to the call's return inside a
collection over a large live heap, on both interpreters; the bar is p99 ≤ 10 ms (spec §7).

**Measured on the reference machine** (AMD Ryzen 9 9950X3D, Linux, Release, alone on one core): with 512 MiB
live and `maxGcHeapBytes` 2 GiB, a full collection takes about 250 ms, and the p99 from `interrupt()` to the
call's return is **4.2 ms** on the reference interpreter and **4.1 ms** on the fast one, under half the 10 ms bar
(1,000 interrupts per interpreter at `7bc458f4`; the P20a gate ruled 1,000 rather than 10,000 samples, since
each sample needs a fresh 512 MiB store).

**Nulls** are stored as their hierarchy's bottom: a null of the any hierarchy, a struct's or an array's included,
reads back with heap `None` (*Globals, tables, memories and exports*).

**The C API** carries GC references as values of kind `ISOLINE_VALKIND_ANYREF`, each holding an owned root while a C
reference to it lives; making and reading structs and arrays from C is not in this release ([c-api.md](c-api.md),
*References*).

## Floating point

Wasm's float operations assume the IEEE 754 defaults, which a host may have changed: a rounding mode set
with `std::fesetround`, or subnormals flushed to zero. Every invocation therefore pins the calling
thread's environment to the defaults for its duration and gives the host its own back at the end; nested
invocations do the same, and the defaults are re-established whenever a host function returns. On x86-64
and on arm64 (GCC and Clang) the defaults are complete: round-to-nearest-even, no flush-to-zero or
denormals-are-zero, no float traps, so a host function that changes the environment cannot change the
guest's results. On the portable row (below) only the rounding mode is pinned: a host that flushes
subnormals there changes subnormal results.

- What is restored is the host's *control* state, its rounding mode and the bits of its control register
  the target's row governs. The sticky exception flags are status, not control: the guest's operations
  may raise them, as the host's own would, and they stay raised after the call. Where switching the
  rounding mode back (at the call's end, or when a host function returns) goes through a C library whose
  `fesetround()` rewrites the whole register, flags included (wine's ucrtbase clears them), only the
  x86-64 row carries them across: its flags are in MXCSR, which is read before the switch and written
  after it. On arm64 the flags are in FPSR, which the scopes do not touch, and the portable row has no
  register: there the flags stay raised only because the C library leaves them alone, as glibc's and
  Microsoft's do. A host that reads them clears them before the call.
- x86-64 pins MXCSR (rounding, FTZ, DAZ, exception masks), and arm64 FPCR (rounding, FZ, FZ16, default
  NaN, trap enables, and FEAT_AFP's FIZ, AH and NEP). Every other target, and a build for several architectures at once, takes the portable row,
  which pins only the rounding mode, through `<cfenv>`: flushing to zero cannot be controlled there.
- MSVC on arm64 takes the portable row too, as MSVC has no inline assembly for FPCR, so FZ, AH, FIZ and
  NEP are not pinned there yet, and nothing carries the FPSR flags across a flag-clearing C library.
  Compiled code never writes FPCR, so the compiled engine refuses every load on a build of the portable
  row (`EngineUnavailable{FloatEnvironmentUnpinned}`, chosen by CMake with the row as
  `HostFloatEnvironmentPinning`). A universal build, which takes the portable row too, is refused
  `NoBackendForHost` first: it names no host architecture, and the backend is asked before the float row.
  Windows arm64 runs the interpreters until a P3 follow-up gives MSVC an
  `_M_ARM64` row of its own, through `_ReadStatusReg(ARM64_FPCR)` and `_WriteStatusReg`.
- The environment belongs to a thread. An executor that resumes guest code on another thread (none does
  today) must establish the defaults there too.

## Deterministic mode

`ExecutionMode::Deterministic` makes every engine compute the same results on every host: canonical NaNs
where the specification allows any NaN, the deterministic profile of relaxed SIMD, and the step limit
counted alike everywhere. `maxSteps` and the static stack cost apply in both modes, by every engine.

**The compiled engine's native stack.** Compiled code runs on the calling thread's stack, so the
compiled executor bounds it: an outermost invocation may take `EngineConfig::nativeStackBytes`
(1 MiB by default) below its entry, and never runs into the thread's end. In Deterministic mode the
store's static limits must always fire before that native one, so the grant must cover
`requiredNativeStack()` of the limits: `bytesPerStackValue × maxStackValues + frameOverhead × maxCallDepth +
NestedInvocationBytes × maxNestedInvocations + StubReserve + EntryOverheadBytes` bytes, the frame rule's two
being the target's, with these constants (generated, checked by `PublishedLimits.docsMatchTables`):

<!-- native-stack:begin -->
- `bytesPerStackValue` (x86-64): 32 bytes per Wasm stack value
- `bytesPerStackValue` (arm64): 32 bytes per Wasm stack value
- `bytesPerWideStackValue` (x86-64): 64 bytes per Wasm stack value
- `bytesPerWideStackValue` (arm64): 64 bytes per Wasm stack value
- `frameOverhead` (x86-64): 256 bytes per call
- `frameOverhead` (arm64): 256 bytes per call
- `StubReserve`: 16384 bytes
- `NestedInvocationBytes`: 65536 bytes per nested invocation
- `EntryOverheadBytes`: 512 bytes
- `requiredNativeStack()` of the default limits (x86-64): 143348224 bytes
- `requiredNativeStack()` of the default limits (arm64): 143348224 bytes
- `requiredNativeStack()` of the default limits, wide (x86-64): 277565952 bytes
- `requiredNativeStack()` of the default limits, wide (arm64): 277565952 bytes
<!-- native-stack:end -->

`bytesPerStackValue` bounds the frame bytes a function spends per Wasm stack value it charges, and
`frameOverhead` what every frame may take beyond them (docs/compiler.md, "The native stack"). A module whose
code involves a `v128` takes `bytesPerWideStackValue` instead, for every value (`requiredNativeStack(rule,
limits, WideValues::Yes)`): the engine and store checks above take the narrow rate, so in Deterministic mode
`Store::instantiate` refuses such a module with `NativeGrantBelowRequired` when the grant covers only the
narrow figure, before anything is added to the store. That is the wide grant, checked per module by the executor's
`admitModule()` (P5b Decision D5), which instantiation asks before it allocates anything; an engine that admits
every module (the interpreters) never refuses it. Scalar modules keep the narrow figure, and so does wide
arithmetic, whose 128-bit values are pairs of `i64` halves: only a `v128` makes a module wide. `StubReserve` is the stack every
prologue keeps free below its frame, for a callee's entry and the deepest runtime stub that is not a host call
(`StackBounds.stubReserveCoversEveryStub` measures each). `NestedInvocationBytes` is what a host function that
invokes the guest again adds below its caller (`Store.compiledNestingStackCostIsPublished` measures it, for a
function of no parameters and of a thousand), and `EntryOverheadBytes` the entry trampoline's saves and the
entry adapter's fixed frame. An `Engine` of
the compiled engine in Deterministic mode checks it for `EngineConfig::store` at construction (a contract
violation), and `Store::create` for a store's own limits (`StoreError::NativeStackTooSmall`). An outermost
Deterministic invocation on a thread with less than the grant left traps `CallStackExhausted` before its
first poll; so does any entry, in either mode, whose trampoline and argument area would not fit above the
native limit. An entry on a thread whose stack bounds the system does not report traps
`StackBoundsUnavailable` instead, before anything runs: no limit could be set, and the thread may well have
stack enough. In Production the native limit may fire first; it traps, never crashes.
