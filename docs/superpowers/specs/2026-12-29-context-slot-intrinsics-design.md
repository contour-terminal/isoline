# Component context slots, read and written inline

Issue [#576](https://github.com/contour-terminal/isoline/issues/576). Status: approved by the owner, 2026-12-29.
All three steps of its order of work are built and measured (`docs/performance.md`, 2026-12-30). The third, the back-edge
poll, has [a design of its own](2026-12-30-back-edge-poll-design.md).

"Owner" marks what the owner decided. "Our call" marks what the author filled in, which the owner may overturn.

## Intent

A game server written in C++ and compiled to WebAssembly runs very slowly on Isoline compared with its native build
(the owner, 2026-12-29). It is not on the development machine yet, so it has not been profiled. #576 describes a cause
that fits it: code that wasi-sdk 34 and 35 build for `wasm32-wasip3` keeps its stack pointer in the component's context
slot 0, so every function with a frame in linear memory calls `context.get` once and `context.set` about twice. Each is
a generic host call today.

Measured on an M1 Max, release build of `528d4166f`, Wasmtime 50.0.3, the issue's program, default settings of both,
ns per call, on a busy machine (three rounds agreed):

| | native | Isoline, core module | Isoline, component | Wasmtime, component |
|---|---:|---:|---:|---:|
| `sqrt` (no frame) | 5.1 | 5.1 | 5.1 | 5.1 |
| `sin` | 3.1 | 11.8 | 332 | 7.7 |
| `malloc` + `free` | 17.5 | 16.7 | 381 | 9.0 |

## Goals

- In compiled code, a direct call of an import bound to `canon context.get` or `context.set` becomes a load or a store,
  with no call left.
- The component runs `sin` and `malloc` + `free` within 10 % of the same source as a core module, on x86-64 and arm64
  (our call for "about the same", #576).
- One get and one set each beat Wasmtime 50.0.3's, by time and by instruction count, on both architectures (our call,
  the bar of #385 and #416).
- Every thread of a component sees its own two slots, also after a switch, a trap and an unwind.
- A benchmark of a `wasm32-wasip3` program guards the result.

## Non-goals

- The direct route into a component that uses these built-ins (#250). It is the next candidate if the server makes many
  calls into the guest.
- `thread.index` and every other canonical built-in: they stay host calls.
- The gap between Isoline's and Wasmtime's *core module* code on `sin` and `malloc` (11.8 against 7.7 ns, 16.7 against
  about 7.7 ns). This work cannot close it, and it gets no issue (amended 2026-12-30): Wasmtime's figures are at its
  defaults, which cannot interrupt a guest. With epoch interruption and explicit bounds checks in Wasmtime as well,
  `sin` takes 11.9 ns on Isoline against 11.7, and `malloc` + `free` 16.7 against 24.7.
- Speeding up the interpreters beyond what the new semantics give them.

## What would make it a failure

- A thread reads or writes another thread's slot, in any engine, once.
- Engines disagree on a result, a trap or a step count.
- Compiled code that assumes a binding runs with another one.
- Core modules outside components change: their code must stay byte-identical (the cross-host goldens).

## Constraints

- AGENT.md: no `thread_local` in fiber-reachable code, no new dependency, no `NOLINT`, `enum class` over `bool`,
  tables over scattered logic.
- x86-64 (System V and Windows) and arm64 (Linux, macOS, Windows).
- `ExecutionState` grows only at its end, so that no offset moves.

## Approaches

| | How | Trade-off |
|---|---|---|
| A | The built-ins become typed leaf host functions (#416) | Smallest. About 3 ns per access, so `sin` would stay near 20 ns (estimate) |
| B | The import's dispatch row points at a small generated stub | No change to how modules compile. Still an indirect call (estimate for `sin`: 15 ns) |
| **C** | **The compiler is told which imports are these built-ins and emits the access inline** | **Fastest (estimate for `sin`: 12 to 13 ns) and the largest change** |

**The owner chose C** (2026-12-29), because it gives the largest speedup.

## The design

### 1. Which imports qualify

`Component::load()` builds the plans before it loads the core modules, not after: `buildPlans()` needs only the
validated component. A new pure function over the plans gives, for each core module ordinal, a list of *import
bindings*: import function index, access (`Get` or `Set`), slot (0 or 1), type (`i32` or `i64`).

An import is listed only if **every** place that can instantiate the module is known and binds that import to the same
built-in, slot and type. A module that leaves the analysis is listed with nothing: one that is exported from its
component, or passed to a component instantiation or received from one. The analysis follows a built-in through a core
instance of inline exports, which is how `wit-component` wires it (`(core instance $env (export
"__wasm_get_stack_pointer" (func $"context.get 0")) …)`, passed to `$main` as `env`; checked on the program above).
Whatever is not listed is an ordinary import and still correct.

### 2. How the compiler learns of them

`ICoreModuleLoader::load()` and the `Engine::load()` path below it take the list; it reaches the translator with the
module. The module records the list it was loaded with, and the compiled object records it too, so
`ObjectFormatVersion` goes up by one. An engine that does not compile only records it.

**The list becomes part of the cache key** (our call). The C API's `CachedCoreModuleLoader` ignores the component's hash
and keys a module by its own bytes, sharing entries with the same module loaded alone (`src/isoline/c/Component.cpp`,
`src/isoline/c/Cache.cpp`). The same bytes wired differently are different code, so `deriveKey()` hashes the list beside
the source, and `CacheKeyDomain` goes to `v2`. A module loaded alone has the empty list. Modules that use no context
built-in keep sharing one entry, as today. Every load of a precompiled object also compares the recorded list with the
one asked for; a difference is a miss, and the module is compiled again.

`Component::load()` checks what a loader returns against the list it passed, as it checks the engine and the shape
today. A difference is a new `ComponentLoadError`, also where the loader returned a module with no list at all: that one
would be correct but silently slow, which is this very defect (our call). An embedder with a loader of its own must
pass the list on and add it to its key; `docs/embedding.md` says so.

### 3. Safety at instantiation

Before a module compiled with a list runs, instantiation checks each listed import: the function supplied must be the
context built-in of that access, slot and type, of this store. The component runtime always passes this check. An
embedder who takes a module from `Component::coreModules()` and instantiates it with other imports gets a link error
that names the import. (Our call. It is a visible change; in the tree, that accessor serves only debugging and tests.
The other choice, a check at every access, costs a load, a compare and a branch each time.)

### 4. Where the slots live

Each component thread keeps its two 64-bit slots (`Thread::_storage`), as today. `ExecutionState` gets the innermost
current thread's two slots themselves at its end, `std::array<uint64_t, 2> contextSlots`. So an access is one memory
instruction, and that is binding:

```
get:  value = [state + contextSlots + 8 * slot]     ; i32: the low 32 bits
set:  [state + contextSlots + 8 * slot] = value     ; i32: zero-extended to 64 bits
```

Every store writes the whole 64-bit slot, so that a load after it can be forwarded. The prototype chose this layout over
an address in the state: getset takes 0.58 against 2.25 ns, `sin` 12.1 against 12.9, `malloc` + `free` 17.6 against 20.0.

While a thread is the innermost one on the compiled engine, the state holds its slots and `Thread::_storage` is stale. A
change of the innermost thread copies 16 bytes out to the old thread's storage and 16 in from the new one's. The old
storage must therefore still be alive at that moment. The interpreters work on the thread's storage directly.

`Scheduler` cannot reach `ExecutionState`, which is private to the compiled executor. So the core store is told of each
change (`Store::setContextSlots()`) and copies the slots through the lease that its executor holds on it
(`runtime::ContextSlotLease`, amended 2026-12-30: first planned as a call of `ICodeExecutor`). The host-call path must
read and write the live copy in every engine, never a stale one. An executor bound later takes over the current slots,
and one that is unbound or destroyed before its store first writes them back.

The innermost thread changes in two places: the resume loop, around `_switcher->resume()`, and `exchangeInnermost()`,
which `TaskInProgress` calls as it begins and ends. Both go through one function, so that a third place cannot forget
it. Traps and unwinds leave through these same scopes. With no thread, no guest can reach the slots: an instance that
uses these built-ins runs only under a thread (`ThreadUse::Reads`), and debug builds assert it.

A callee may switch threads, so generated code never keeps a slot's value across a call. Within a stretch without calls
the compiler may reuse it.

### 5. Steps and limits

A host call today polls twice (two steps) and charges a frame. An inline access does neither, and all engines must
agree, so **`context.get` and `context.set` cost no step and no frame in any engine** (our call). A guest stays
interruptible, because loops and function entries still poll. What changes for an embedder: a component under a step
limit gets a little further than before, and a poll observer no longer sees these two calls.

### 6. The other ways to reach them

The two built-ins stay importable functions. The interpreters, `call_indirect`, `call_ref`, tail calls and unlisted
imports reach them through the host-call path, which recognises them by a record of their own, reads or writes the same
slots, and charges nothing. Which case a direct tail call of a listed import takes (inline and return, or this path) is
left to the builder.

## Testing

- **Analysis:** a table of small components: the `wit-component` wiring; two instantiations that agree; two that
  differ in the slot, the type or the function; a module exported, passed to and received from a nested component.
- **Generated code:** goldens on both architectures for each access, slot and type; no call remains.
- **Engines agree:** the same component on every engine: results, traps and step totals, at every step limit.
- **Threads:** two threads interleave sets and gets through `thread.yield`, a switch, a trap in one of them, an unwind,
  a nested inline call, a guest destructor and a `realloc`; each sees its own values. Also on a fiber resumed on
  another OS thread.
- **Binding check:** a listed module instantiated with another function, slot, type or another store's built-in is
  refused.
- **Cache:** the same module bytes alone and in two components that wire them differently get an entry each, through the
  C API too; an object with another list is compiled again; a loader that returns a module with another list, or none,
  is refused.
- **Unchanged:** the cross-host goldens of core modules, with one deliberate exception (2026-12-30): on arm64 the
  out-of-line trap site of an indirect call through a null element zero-extends its i32 index, so that the trap names
  the right one. The defect was there before; a context slot's 64-bit load made it reachable.

## Measuring

A new cell in the component benchmarks: the issue's three loops plus one of bare get and set, built with the pinned
wasi-sdk 34 for `wasm32-wasip3` and as a core module, against Wasmtime 50.0.3 with like-for-like flags. Times come from
the M1 Max and the x86-64 reference machine (`needs:x86-64`), instruction counts from callgrind. The counts enter the
baseline that CI holds. The guests are committed as `.wasm`, so no build needs the SDK.

How the result is judged (our call):

- Against Wasmtime, one get and one set: less time, and no more instructions. A tie in instructions passes, since both
  may already be at two.
- Against the core module, `sin` and `malloc` + `free`: within 10 %. The estimate for `sin` (12 to 13 ns against 11.8)
  is close to that limit, so it is tested early: the compiler's pull request starts with a throwaway prototype of
  `context.get i32 0` and `context.set i32 0` on one architecture, timed against both.
- **Result of the prototype** (arm64, 2026-12-30): `sin` (0.966 of the core module) and `malloc` + `free` (0.993) hold.
  Bare get and getset miss: 0.51 and 0.58 ns against Wasmtime's 0.34, 8 and 9 instructions against 7 and 8. The access
  is one instruction in both engines; the excess is Isoline's loop back-edge poll, 4 instructions against 3.
- **The owner asked for the best performance possible** (2026-12-30). So the bars against Wasmtime stay, and the
  back-edge poll is worked on as well, in a pull request of its own, since it changes the code of every loop. The inline
  access reports the two bars until then and does not enforce them.
- **With that poll the loops tie with Wasmtime's on arm64** (2026-12-30): 7 and 8 instructions in both engines, and the
  same time. Two equal times differ by the measurement's spread either way, so the bars are now: no more instructions than
  Wasmtime's, which `measure.py check` enforces, and at most Wasmtime's time plus the measured spread, which `measure.py
  run` reports. On x86-64, get takes 8 instructions in both, and get and set 9 against Wasmtime's 7, so that bar is only
  reported there ([why](2026-12-30-back-edge-poll-design.md#bars)). No CI job judges these two bars yet, as none fetches
  Wasmtime for `check`, and no count is pinned.

## Order of work

1. The benchmark, the new charging rule and its tests (every engine; compiled code still calls).
2. The analysis, the compiler and the instantiation check, on both architectures.

3. The back-edge poll: a short design of its own, then the change, on both architectures. Steps, interruption and
   traps stay as they are.

Each is one pull request. The second is "Part of #576" and the third closes it. Afterwards: profile the game server
when it is here.

## Left to the builder

- Names, the exact shape of the list and of the store's record, and how the host-call path recognises the built-ins.
- Whether the access is a new IR operation or two existing memory operations, as long as a call ends its lifetime.
- Which refusal type the instantiation check reports.
