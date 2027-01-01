# The component model

Isoline runs WebAssembly components: it decodes, validates, loads, instantiates and calls them, lifts and
lowers values through the canonical ABI, and keeps handle tables, resource types, tasks, streams and futures
as the component model's `definitions.py` does. This note records how the layer is built and why: the
decisions made, how a component becomes plans, and how the asynchronous half (P12) sits on it. How
an embedder uses it is in [`docs/embedding.md`](../embedding.md); what the conformance suites run is in
[`docs/conformance.md`](../conformance.md).

## Layers

The component layer is the library `isoline_component`, which links `isoline_core` and nothing else;
`isoline_core` links no component code. Each directory is a namespace, lowest first:

| Directory | Namespace | Holds |
|---|---|---|
| `component/` | `isoline::component` | the feature table (`Features.hpp`) and the limit table (`Limits.hpp`) |
| `binary/` | `component::binary` | the decoded AST, the decoder, the encoder and canonical form, and a test builder |
| `types/` | `component::types` | the type arena: interned value, function, component and instance types |
| `validate/` | `component::validate` | names and semver, subtyping, core type matching, the validator |
| `canonical/` | `component::canonical` | layouts, values, traps, guest memory, lift and lower, strings |
| `runtime/` | `component::runtime` | handle tables, resources, plans, calls, built-ins, the runtime store |
| `api/` | `component::api` | `Component`, `Linker`, `ComponentStore`, call errors, the typed bindings |
| `text/` | `component::text` | the component text format: reader, writer and its forms (`isoline_component_text`) |

`isoline_component_text` links `isoline_text` and `isoline_component`; `isoline_text` never links a
component (D13). The `isoline` tool links all of them.

Three rules hold across every layer. **Nothing recurses on guest or user input**: nesting, outer aliases,
subtyping, lift, lower, value destruction, instantiation, and the text reader and writer each loop over an
explicit stack. **Memory is linear in the input, and every guest-growable resource is capped**: each cap is
a row of `component::LimitTable`, listed in the embedding guide, and passing one is a refusal at load or a
trap at run time, never the host running out of memory. **Spec messages win**: a refusal reads as
wasm-tools words it, and a trap as the component model's suite does.

## Decisions

Each was made before the code was written, with the alternatives weighed in the plan; the rulings taken
while building it are folded in.

- **D1, a decoded AST, then one plan per component definition.** `binary::Component` mirrors the binary
  grammar; nested components are indices into one flat pool, never recursive members. `runtime::buildPlans`
  makes one `ComponentPlan` per pool entry: linear steps with every alias resolved to a slot of that
  definition's index spaces, and a nested instantiation as one step. Instantiation runs the plans on an
  explicit frame stack, counting component instances, core instances and steps before what each counts is
  created. Plans are immutable and shared by every store and thread; interpreting the AST anew per
  instantiation, or inlining the whole tree at load, were the alternatives (the second makes load memory
  follow the step cap instead of the input).
- **D2, one core store per component store.** Every core instance of every component instance lives in one
  `isoline::api::Store`, wired through `api::Imports`, so engine choice, embedder memory, caps and the
  interrupt carry over unchanged. The layer uses only the core's public API.
- **D3, an interpretive canonical ABI.** Each interned value type has a `Layout` (size, alignment, flat
  types up to one past the flat-parameter limit, discriminant width, offsets), computed bottom-up. Lift and
  lower are one work-stack loop switching on the value kind, driven by the destination's types. Fused
  adapters are faster but a second form of every rule: that is the proposed P5c, with this interpreter as
  its fuzzing oracle.
- **D4, strings keep their source encoding.** A string value is `definitions.py`'s (text, encoding, code
  units); lowering follows its ten-case `store_string_into_range`, so component-to-component calls make the
  reference's `realloc` calls. Host strings are UTF-8, and a host string is validated while it is copied.
- **D5, handle tables as `definitions.py`'s, resource types generative.** One table per component instance
  (slot 0 reserved, last-freed first, at most 2^28 − 1 indices), a store-wide handle budget counting slots
  and lends, and chunked storage, so no entry moves. Every misuse is checked before anything changes, with
  the reference's trap codes. Resource identity is per instantiation: each executed resource definition
  creates a runtime type, and an import binds its supplier's.
- **D6, lockdown.** Any trap of a component call or instantiation (an interrupt, the step limit, an
  uncaught core exception, a host failure, a nested trap a host swallowed, any failure after an
  instantiation's first step) locks the whole component store: no guest code of it runs again. Core
  instances keep the core contract, callable after a trap. An embedder drops the store and instantiates
  afresh.
- **D7, a dynamic API, typed on top.** `component::api` works on `canonical::Values`; `api::typed` maps C++
  types to component types by one `TypeOf<T>` row each, and lowers and lifts those without handles straight
  between C++ and the callee's core values and memory ("The direct route" below). A WIT generator is P14's.
- **D8, linking by name and semver.** An import matches a definition of its exact name; else the highest
  semver-compatible version (the major from 1.0.0, the major and minor for 0.M.x, `0.0.N` only itself,
  pre-releases exactly, build metadata ignored); else an interface its instance import `implements`. An
  import of types only needs no definition. Types match by subtyping, host resources by identity. A host
  function's parameter labels are part of its type unless it is defined `ParameterNames::Unnamed`.
- **D9, values as flat arenas.** A `Values` is a pre-order run of nodes and one byte pool, tagged with its
  type arena, charged to the store's live-bytes budget before it grows and released when destroyed, so
  destroying one never recurses.
- **D10, core modules validated decode-only, loaded after, keyed by hash and ordinal.** Validation never
  compiles; only a component that validated reaches `ICoreModuleLoader::load(CoreModuleKey, bytes, contextSlots)`,
  so a cache (P8) serves compiled modules by the component's SHA-256 and the module's ordinal, and by the
  engine's identity, which load checks, as it checks the context slot imports the module was loaded with (#576).
- **D11, async decoded, refused, its seams reserved.** Superseded by P12: the asynchronous half is built on
  those seams and turned on (below).
- **D12, conformance.** The component model's, wasm-tools' and a curated list of Wasmtime's suites run
  natively; every file runs, and every skip is per command, for a named reason.
- **D13, the text format.** `text::compileText` takes the table of top-level forms, so the core text
  library stays free of components.
- **D14, the memory's pointer type** (P12's D16, [p12-component-model-async.md](p12-component-model-async.md)).
  The canonical ABI's layouts, flattenings and bound checks are parameterized on the memory's pointer type,
  and `cm64` is implemented.

Rulings made while building, each binding for what follows:

- **Stage fidelity.** Every refusal happens at the stage wasm-tools reports it (decode or validation),
  because the suites assert the stage.
- **No memo keyed by attacker-chosen pairs.** Type interning is an ordered structural comparison, core type
  matching a joint canonicalisation, never a hash or pair memo that a crafted input makes quadratic.
- **Charge before allocate.** Every host allocation a guest can cause is charged to its cap first; a
  refusal leaves no partial value.
- **The host's owns are tracked.** The store keeps a table of the owns the host holds, as Wasmtime does:
  each own is dropped or passed on once, the table is capped by `maxHostOwns` and charged to the live-bytes
  budget, and the store's end destroys whatever the host forgot.
- **A host function may cap its own arguments.** `FunctionTypeSpec::maxCallBytes` lifts one call's arguments
  into a budget of that cap within the store's (every charge taken from both, whole or not at all), so an
  embedder bounds what an extension passes to one host call (Contour's `maxHostCallBytes`) apart from what it
  holds in all (`maxLiveValueBytes`, Contour's `maxRenderBytes`); a breach traps `HostCallBytes`.

### Context slots are read and written inline

A program built for `wasm32-wasip3` keeps its C stack pointer in the current thread's context slot 0 and reaches it
through two imports, which its component binds to `canon context.get` and `context.set` (#576). The compiled engine
makes a direct call of such an import a load or a store ([compiler.md](../compiler.md#context-slots-inline)):

- **`Component::load()` builds its plans before it loads the core modules.** The validated component is enough for
  them, and from them `runtime::contextSlotImportsOf()` gives each core module the imports that are always the same
  built-in, slot and type. A module that leaves the analysis, exported from the component or passed between components, gets an empty
  list, and its imports stay ordinary calls, which are correct and slower.
- **The loader passes the list on** (D10), and the component refuses a module that comes back with another one.
- **Each component thread owns its two slots** (`Thread`); while it is the innermost one, the compiled engine's
  execution state holds them. The scheduler publishes every change of the innermost thread to the core store, which
  copies the slots out and in, 16 bytes each way.
- **`context.get` and `context.set` cost no step and no frame**, in any engine.

## Measured against Contour's codec

Contour's extension host speaks to an extension's core module through a hand-written canonical ABI codec
(`src/vtextension/CanonicalAbi.hpp` on its `feature/out-of-process-extension-host` branch at 54387ba81). Before
P9 moves it onto component calls, `benchmarks/component` measures what that costs: the C guest of
`tests/component/extension` (`guest.wasm`) driven through `load`, `update(title(…))` and `render(120, 1)` by
three paths over the same guest code, the component's main core module.

- **dynamic**: `ComponentInstance::call` on `canonical::Values`, the host functions `IHostComponentFunction`s.
- **typed**: `TypedFunction` and `makeTypedHostFunction`, D7's typed layer, on its direct route (below).
- **hand-written**: Contour's codec transcribed (`HandWrittenCodec.hpp`, its changes listed there) and its
  `Instance` calls, over the main core module instantiated alone in an `api::Store`.

One `HostServices` answers every host call on every path, and `ExtensionBench.allPathsAgree` holds the three to
the same answers, logs and render bytes. `benchmarks/component/measure.py` takes P4's method
(`scripts/benchmark.py`): each number is a difference of two whole-process runs, at W + N calls of the phase and
at W, so the process start, the component's load, the calls the phase follows and the phase's first W calls
cancel. What is measured is the steady state, the cost a session pays per call once it runs: a first call also
pays for what is set up once (the host allocator finding its feet, the codec's first load cost it 2 000
instructions more than its later ones), which a session pays once, not per call, so one call alone misjudges
both paths. Instruction counts (callgrind, (I(W + N) − I(W)) / N, at each phase's row of `Phases`: 1 000 loads,
updates and renders after 100 of each) are the primary result, being deterministic on a shared machine; wall
time is the median of paired t(W + N) − t(W) on one pinned core, run twice for its A/A spread.

<!-- component-benchmark:begin -->
Measured on x86_64 Linux with clang-release, callgrind valgrind-3.27.1; wall time pinned to core 6, 10 pairs per series, twice (A/A).

| engine | phase | N | dynamic | typed | hand-written | dynamic / hand-written | typed / hand-written |
|---|---|---:|---:|---:|---:|---:|---:|
| reference | load | 1,000 | 406,441 | 275,644 | 278,154 | 1.46 | 0.99 |
| reference | update | 1,000 | 39,287 | 25,856 | 26,137 | 1.50 | 0.99 |
| reference | render | 1,000 | 30,215 | 19,176 | 19,333 | 1.56 | 0.99 |
| interpreter | load | 1,000 | 207,455 | 76,282 | 78,762 | 2.63 | 0.97 |
| interpreter | update | 1,000 | 18,167 | 4,736 | 5,017 | 3.62 | 0.94 |
| interpreter | render | 1,000 | 14,531 | 3,492 | 3,649 | 3.98 | 0.96 |

Instructions per call (callgrind, W + N calls less W, over N; W the phase's warm-up).

| engine | phase | dynamic | typed | hand-written | worst A/A |
|---|---|---:|---:|---:|---:|
| reference | load | 26.86 µs | 17.08 µs | 17.04 µs | 3.20 % (not quiet) |
| reference | update | 2.68 µs | 1.53 µs | 1.48 µs | 1.67 % |
| reference | render | 2.05 µs | 1.11 µs | 1.08 µs | 1.81 % |
| interpreter | load | 18.01 µs | 6.28 µs | 6.18 µs | 6.88 % (not quiet) |
| interpreter | update | 1.56 µs | 0.37 µs | 0.35 µs | 3.65 % (not quiet) |
| interpreter | render | 1.26 µs | 0.26 µs | 0.25 µs | 11.83 % (not quiet) |

Wall time per call (median of t(W + N) − t(W) over N, N calibrated per path).

The merge bar on reference, in instructions: typed / hand-written at most 1.00; every phase within it. Cycles are judged apart (The merge bar, below).
The merge bar on interpreter, in instructions: typed / hand-written at most 1.00; every phase within it. Cycles are judged apart (The merge bar, below).

load's first call on reference (I(1) − I(0), the one-time set-up included, not judged by the bar): typed 278,258, hand-written 282,372, typed / hand-written 0.985.

load's first call on interpreter (I(1) − I(0), the one-time set-up included, not judged by the bar): typed 74,583, hand-written 78,981, typed / hand-written 0.944.
<!-- component-benchmark:end -->

The ratios are of the codec and the call machinery alone, and so an upper bound on what P9 pays: Contour's
`Instance::guarded()` arms and disarms the watchdog's deadline around every call, which P9 keeps on either path,
and neither path here does it. The reference and the fast interpreter (P4) are the rows; the Compiled engine
(P7) joins `Engines` when it lands, and `measure.py run` measures it unchanged. A faster engine shrinks the
guest's share, which is the same on every path, and makes the ratios larger: the interpreter's are the ones the
bar judges. The block's wall times were taken while a fuzz campaign held twelve other cores, so most of their
A/A spreads say the core was not quiet; the cycles the bar is judged by are window 9's (The merge bar, below).

**The direct route (Task 23b).** D7's rule triggered at 1.59 on `render`, and by the owner's ruling typed /
hand-written at most 1.00 on every phase blocks P11's merge. A typed signature whose values hold no handle
builds no `canonical::Values` either way now. Each `TypeOf` row carries its footprint, flattening and scratch
depth, computed from the C++ type at compile time (`api/TypedAbi.hpp`), and a lower, store, lift and load of
its own. `Typed.directShapesAreTheCanonicalLayouts` holds every row to `canonical::computeLayouts()`, and
`Typed.directRoutesMeetTheCanonicalOnes` holds each route to the canonical one in both directions.

- **Exports.** `TypedFunction::bind()` makes the call's plan once: a `runtime::DirectPlan` row (flat or
  indirect parameters and result, whether `post-return` runs), checked against the function's canonical
  flattening. The plan names the lifted function and its store, which each call checks it is given with (a
  precondition) and then calls without looking the function up again. The binding reserves the scratch
  buffers its values nest to. Each call runs `runtime::canonLiftDirect()`, with `canonLift()`'s task (where
  the plan needs one), invocation scope, re-checks (after the lift as before `post-return`) and lockdown, and
  it allocates nothing beyond the C++ result.
- **Host functions.** A `canon lower` asks its host callee for a direct route once
  (`IHostCallee::directFor()`). A typed host function takes callers of its own type, lifts, runs and lowers
  itself, and charges its call cap within the store's budget.
- **One unit for the caps.** A lift charges a value as a `canonical::Values` holding it would: its node, a
  string's or a list's range, a root per value of the call, and the bytes it holds (`api/TypedAbi.hpp`'s
  `NodeBytes`). So `FunctionTypeSpec::maxCallBytes` and `maxLiveValueBytes` admit the same arguments on both
  routes, which `Typed.directRouteHoldsTheCallCap` checks at each edge. A value's fixed part is counted, and
  charged once per call; strings, lists, maps and a case's payload are charged as they are lifted, before
  anything is allocated. The intended divergences: a string transcoded to UTF-8 is charged at its UTF-8 (and
  at its source and the UTF-8's bound while it is transcoded), where a `Values` keeps the guest's encoding;
  a list element or a map entry whose C++ form is larger than its `Values` form (a `std::map` node) is charged
  at the larger; the `Values` route's growth slack is charged only where a cap leaves room for it; and a host
  function's result is charged on the `Values` route, whose builder holds a copy of it, and not on the direct
  route, which lowers the host's own object and holds no copy.
- **Strings and lists** are copied once, between guest memory and the C++ object. A host string checked
  before the call is stored without decoding (`canonical::storeValidString()`), and ASCII is checked eight
  bytes at a time. Buffers come from the store's `canonical::ScratchPool`, which `BlockWriter` leases too:
  no lowered string or list allocates one. The pool keeps at most `MaxKeptBuffers` (16, 64 KiB) between
  calls, a cap rather than a charge: what it keeps follows the depth the types nest to, not what a guest
  passes, and a lease past the cap is a buffer of its own, freed as it ends.
- **Owns and borrows** keep the `Values` route, whose handle tables track them. An export's arguments on the
  direct route are the embedder's C++ objects, never lifted values, so they hold none of the store's
  live-bytes budget.

**What the direct route leaves out.** Task 23b's second round took the last 1.5 to 2.6 % of instructions by
removing work the canonical ABI does not require of this route, never a check it does:

- **The task, as data.** A plan carries `needsTask` (`runtime::needsTaskOf()`), decided from the function's
  type: a call keeps a `Task` only where something may observe it, a handle (a borrow lent to it, a handle
  naming it) or an async call's built-ins (P12's `task.return`, `context.get` and `set`, backpressure). A
  direct plan's type holds no handle and is sync, so it pushes none; the handle operations of such a call
  are a contract violation if ever asked for (`runtime::NoHandleOps`, checked by a contract test).
- **No indirect calls on render or update.** `runtime::DirectCall`'s steps are inline, and the caller's
  lower and lift are called directly, templates rather than `CallbackRef`s. Guest memory is a view of the
  whole memory (`IGuestMemoryAccess`'s, `MemoryViewing::Whole`): reads, writes and its size are inline
  copies and bounds, looked up once per call segment, renewed after each `realloc` and dropped after the
  callee or a host body, which may grow it. A host call keeps two virtual calls (the core's host function,
  then the typed one), and each `realloc` one, a guest call either way.
- **Cheaper bookkeeping.** The invocation scope of a call the store outlives keeps no alive-token
  (`api::BoundInvocationScope`); the plan names its function and its instance's state, so a call looks up
  neither; the store's re-check, a range check, a list's checks and a poll granule are inline in their
  common case; a variant's case is chosen by a chain of comparisons rather than `std::visit` or an
  outcome held aside; and the hottest few helpers and the call's own layers are inlined
  (`ISOLINE_ALWAYS_INLINE`, `isoline/Inline.hpp`, spelled per compiler).

**Forwarded imports.** The hand-written path runs one core instance where the component runs three:
wit-component's shim and fixup beside the main module. Every import that takes a memory or a realloc reaches
the host through the shim, a forwarder that calls one element of the shim's table (`runtime::forwarderOf()`),
because the function the element holds is lowered with the main module's memory and so exists only once the
main module does; the fixup fills the table afterwards. On the fast interpreter that is a frame, a poll and a
call_indirect more per host call, some 420 instructions each and 2 950 per load. A plan now proves from the
core modules' code (`component::runtime::planForwarding()`) when no core code can change such a table once the
plan has run: the module defining it writes it with no instruction (`runtime::writtenTables()`), and every
other instance the plan hands it to imports it into a module of the component that neither writes nor exports
it. The bytes are untrusted, so the proof is one forward pass over each plan with no recursion, each module's
code scanned once, and its work charged to what validation left of `maxCoreMatchingSteps`; past it, nothing
is forwarded. A bound import skips the forwarder's frame: its poll at entry (one step of `maxSteps` per call),
its call depth and stack, and a host function sees the importer as its caller.
When the plan's run ends, each such import is bound to the element's function itself
(`api::Store::bindForwarder()`, keyed to the component runtime), so a host call through the shim costs what
a direct import's does. An element left empty, or filled with a function of another type, keeps its
forwarder, which traps as it always would have; a core module the component imports or aliases from outside
has unknown code, so a table it might receive forwards nothing. Both engines see the binding, so the
reference and the interpreter agree on every call's polls and frames. Rerun with
`python3 -I benchmarks/component/measure.py run` on a `clang-release` tree, then `report --doc` to rewrite the
block above.

### The merge bar

**Status: met (window 9, fbe2009c, 2026-11-30), in instructions and in cycles on the fast interpreter.** The
owner's bar (2026-11-28) is typed / hand-written at most 1.00 on load, update and render before P11 merges, in
real performance: callgrind instructions, and cycles that agree, on the fast interpreter (ruling of
2026-11-29), in the steady state (`Phases`' warm-up, above). The pinned check (`measure.py check`) holds every
phase to 0.99 in instructions on any Release tree with valgrind, and pins the counts on Clang 22's.

| measure (fast interpreter) | load | update | render | within 1.00 |
|---|---:|---:|---:|---|
| instructions (callgrind), the six layouts | 0.968 | 0.941 | 0.957 | yes |
| cycles, the six layouts (`perf stat -e cycles:u`), window 9 | 0.890 to 0.966 | 0.891 to 0.922 | 0.946 to 0.977 | yes |

Window 9 measured all 18 cells (three phases on six layouts) at or below 1.00 in cycles, the highest render
on the plain layout at 0.977, each with an A/A spread under 2 % on core 6 (its SMT sibling idle, both 2–3 %
busy). The window's raw output is kept with the plan's ledger, not in the tree.

The layouts are one build's (-ffunction-sections, lld: plain, functions and loops aligned to 64, and four
`--shuffle-sections` seeds); a shuffle moves no instruction, the alignment a few. Cycles are measured as
instructions are, (t(W + N) − t(W)) / N, pinned to a core whose SMT sibling is idle, typed and hand-written
interleaved in the same binary, five rounds, each series twice (A/A).

Cycles follow the lines a call fetches, not only the instructions it runs. Windows 7 and 8 found update
at 1.02–1.04 on the aligned layout alone, at 0.972 in instructions: there the typed path's hot lines
oversubscribed three of the 64 sets of the L1i and the op cache (12, 9 and 9 lines in 8 ways), about 30
op-cache misses a call more than the codec's, each line decoded again. The fix was fewer and denser hot lines
(a direct call's steps in one run, its failures out of line, per-index steps as a chain of calls): about
250 hot lines a call against the codec's 210, and at most one line over a set's ways in any of the six
layouts, as the codec's.

The last window before forwarded imports (f7ad149a, one call of load) found load at 1.013 in instructions
over 10 000 calls where callgrind's one call said 0.987, and 1.047 and 1.015 in cycles on two layouts: one
call hid the steady-state gap that the shim's forwarders made, which binding the forwarded imports removed.

## From bytes to a call

1. `Component::load` decodes the bytes under the decode caps, validates the result (each embedded core
   module decode-only, under the engine's features), hashes the bytes, loads each core module through the
   injected loader, and plans every definition.
2. `Linker::resolve` matches each root import against the linker's definitions, without a store.
3. `ComponentStore::instantiate` refuses a mismatch before anything runs, then runs the root plan: each step
   creates one core instance, lowered function, resource type or nested component instance, in order.
4. `ComponentInstance::call` checks the arguments, then lowers them into the callee through its options,
   runs it, lifts its results and runs its `post-return`, all in one invocation scope, so one step budget.

## Fuzzing

Four libFuzzer targets hold the component layers to oracles rather than to expected outputs, each a function
of its input alone (`tests/fuzz/ComponentFuzzTargets.hpp`), so one source serves a campaign and the unit run:

- **component_decode**: bytes, decoded under the WASI 0.3 features. Encoding a decoded component must give
  bytes that decode to the same encoding, the canonical form being a fixed point (Encoder); a component that
  validates with the fake core validator must plan into one plan per component (Loading).
- **component_lift**: one of eight fixed signatures over 16 fuzzed core values, a fuzzed memory and string
  encoding. A lift that succeeds must charge the live-bytes budget exactly what its values hold, lower into a
  fresh memory and lift back equal, and give every byte back once destroyed: the budget (D9) and the
  lift/lower pair checked against each other on inputs no suite holds.
- **component_text**: text compiled with the component forms; a component it reads must decode under every
  feature and encode back to the same bytes. Binary forms are exempt, as compileComponent passes them through.
- **component_async**: one of six scenarios (a stream ping-pong, a future relay, a cancel race, a forward
  chain, a cooperative-thread yield, a host stream with a deferred producer) with fuzzed parameters, in a store
  whose ticks a seed orders (`SchedulingOrder::SeededRandom`, D9 of P12), on every engine the build has. The
  engines must agree on the values or the trap message, and each store must give back every live byte it
  charged when it is dropped (`tests/fuzz/ComponentAsyncTargets.cpp`).

Every target sets its own caps and allocates nothing past them, so a run that crosses libFuzzer's
`-rss_limit_mb` or `-timeout` has found a bound broken, as a crash or a sanitizer report is a finding. Only
the `clang-fuzz` presets (`ISOLINE_FUZZING`) link libFuzzer; every other build links a replay main, so
clang-tidy checks the targets and each replays its seeds and committed findings
(`tests/fuzz/regressions/<target>/`) as a `unit` test. The seeds are the imported suites' binaries for decode,
the suites' component forms extracted one per file at build time for text, and generated inputs for lift;
the campaign and its results are in docs/conformance.md (Hostile components).

## The asynchronous half

P12 ([p12-component-model-async.md](p12-component-model-async.md)) turned on `ComponentFeature::Async` with
`StackfulAsync`, `Threading`, `MoreAsyncBuiltins` and `Forward`: every gate is `Implemented`, and the
`Staged` state that admitted them to tests only is gone. `wasi03()` admits `Async`, as Wasmtime 51 enables
`cm-async` by default; the other four stay opt-in. What the synchronous layer left as seams is now built:

- **Concurrency as data** (D8). `definitions.py`'s model is transcribed: `Thread`, `Task` with its five
  states, `Subtask`, `WaitableSet`, stream and future ends, the `waiting` list and `tick`. The handle entry is
  a `std::variant` of a free slot, a resource handle, a waitable and a waitable set, so `resourceHandleAt`
  traps `WrongHandleType` on the others. The task stack became a task table: async tasks end in any order,
  and a second resolve traps as `trap_if(state == RESOLVED)` does.
- **Fibers** (D1–D7). `isoline::fiber` gives a stackful thread, and one core call of a callback-lifted task,
  a stack of its own (own assembly on POSIX, Windows Fibers on Windows), with guard pages, shadow stacks and
  a fiber budget. A component that cannot block never gets one (D2), so a synchronous call costs what it did.
  A core store's per-stack state is a `runtime::ExecutionContext` saved and loaded at every switch.
- **Built-ins.** The canonical built-ins table implements every async, stream, future, waitable, context,
  backpressure, thread and forward row; only `error-context` (📝) and the shared-everything threads
  (`thread.spawn*`, 🧵②) stay `Unimplemented`, refused at validation.
- **Flattening on the options** (D14). `flattenFunction` keys the synchronous or asynchronous ABI shape on the
  canonical options, not on the function type.
- **Scheduling** (D9, D10). Scheduling is deterministic, seeded by the store's `SchedulingOrder`; the top-level
  loop and the sync-callee loop are `definitions.py`'s, and blocking where no loop may run traps `cannot block
  a synchronous task before returning`.
- **The host's side** (D11, D12). Async host functions are a completion interface (`IAsyncHostCallee`);
  `HostStream<T>` and host futures, with `IStreamProducer<T>` and a `Waker`, are the full streaming API. The
  embedder drives the loop with `callAsync`, `tick` and `runUntil`, and `call` is `callAsync` plus a loop.
- **Cancellation and lockdown** (D13). Cancellation follows the reference.
  `runtime::ComponentStore::unwindIfLockedDown()` is the one place a lockdown unwinds blocked threads: each
  entry calls it once it took its trap and is no longer counted, and it does nothing but in the outermost.
  The scheduler resumes each live thread with `ResumeSignal::Unwind`, its blocking built-in returns
  `Unwound`, and every C++ frame is left by return; then the tasks end, the handle tables are released and the
  waitables destroyed. `api::StoreState`'s destructor takes the same path before any of its own records goes,
  as Wasmtime 51 disposes of a store's fibers while the store is whole
  (`ConcurrentState::take_fibers_and_futures`).

The suites' async files run whole on every engine (docs/conformance.md); the `component_async` fuzz target
holds the engines to one another on seeded schedules (Fuzzing, above).
