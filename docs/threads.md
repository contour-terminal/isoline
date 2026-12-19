# Threads

Isoline runs the WebAssembly [threads proposal](https://github.com/WebAssembly/threads) (phase 4): shared
linear memories, atomic loads, stores, read-modify-writes and compare-exchanges, `atomic.fence`, and
`memory.atomic.wait32`, `wait64` and `notify`. This page says what runs where today, what a guest may rely on,
how waiting and interrupts behave, what a shared memory costs a store, and how the engines are held to one
another. The embedder's calls are in [embedding.md](embedding.md#shared-memories); the interpreter's
lowering is in [interpreter.md](interpreter.md#shared-memories-and-atomics).

## What runs today

`Feature::Threads` is a proposal row (`Standard::Proposal`), so `FeatureSet::wasm3()` leaves it out and
`FeatureSet::all()` has it: an embedder enables it explicitly. It combines with memory64 (`wait64` and
`notify` then take an i64 address) and with multiple memories (an atomic's memarg names its memory).

| Engine | Shared memories and atomics |
|---|---|
| Reference interpreter | Runs them |
| Fast interpreter, every dispatch (switch, threaded, tail call) | Runs them |
| Compiled engine (x86-64, arm64) | Runs them: x86-64 with lock-prefixed instructions and `cmpxchg` loops, arm64 with LSE or its LL/SC fallback, in explicit and guard-page mode |

An agent is a store on a thread of its own. A store is still used by one thread at a time
([embedding.md, Threads](embedding.md#threads)); what several threads share is the memory, never a store.
Each agent instantiates its module in its own store, and every store that binds the same shared memory holds
that memory itself, not a copy.

Out of scope, each for its own reason:

- shared-everything threads (`shared` globals, tables, functions and heap types, `thread.spawn`, `pause`):
  not finished;
- wasi-threads: an interim proposal the WASI 0.3 line supersedes;
- the component model's threading built-ins, and the JS API's `Atomics` integration.

## The memory model

Every Wasm atomic is sequentially consistent; plain accesses are unordered. The interpreters run each atomic as a
`memory_order_seq_cst` operation (`runtime/AtomicAccess.hpp`), one row per operation and width, through
`std::atomic_ref` where the compiler has it, and the GNU `__atomic` builtins or MSVC's `_Interlocked` intrinsics
where it does not. That is the C++11 seq_cst mapping V8, SpiderMonkey and Wasmtime use too. A narrow atomic's
result is zero-extended to its value type; a narrow `cmpxchg` wraps its expected and replacement values to the
width first.

**Plain accesses to a shared memory.** A racy guest is valid Wasm, but a racy `memcpy` in the host is a data
race in C++. So on a shared memory, and only there:

- a plain load or store is a relaxed atomic when it is aligned to its width, and relaxed byte accesses
  when it is not;
- a `v128` access, and the lane, splat, zero and extending loads, split into two relaxed 8-byte accesses when
  the address is 8-aligned, and into bytes otherwise;
- `memory.copy`, `memory.fill` and `memory.init` copy in relaxed words when both sides are 8-aligned and in
  relaxed bytes otherwise, in the direction the overlap requires, or through a per-target assembly kernel
  (`runtime/SharedCopyX86_64.S`, `SharedCopyArm64.S`, `SharedCopyX86_64.asm`), which is outside the C++
  object model. Compiled x86-64 code copies one granule forward by `rep movsb` inline, and backward through
  the kernel's vector steps: a backward `rep movsb` has no fast-string microcode and moves about a byte a
  cycle.
- the x86-64 kernels (a copy and a fill) have four tiers, each a row of `runtime/SharedCopyX86_64Tiers.cpp`
  naming the CPU features it needs, and the runtime runs the best one the host has, decided once from the CPU feature probe (CPUID,
  and XGETBV for the state the operating system saves): AVX-512 in 64-byte zmm steps with opmask tails, the
  same in 32-byte EVEX steps, AVX2, and SSE2. The zmm row is passed over on a core whose clock drops under
  zmm, by glibc's rule (`execution::ZmmFrequencyTable`: Intel without AVX-VNNI, that is before Sapphire
  Rapids). The choice is the runtime's, not the compiled code's: generated code calls the kernel through
  `ExecutionState`, so an artifact compiled on one host copies at the best tier of the host it runs on.
  `memory.fill` reaches the fill kernel on a shared memory and an unshared one alike (an unshared memory takes
  `std::memset` only where the build has no fill kernel): compiled x86-64 code checks one granule inline and
  calls it through `ExecutionState::sharedFillBytes` (`fillBytes`), as a copy does; anything else, and arm64's
  code, through the stub, per granule. arm64's fill kernel (`runtime/SharedCopyArm64.S`) has the copy's one
  tier: 128-byte steps of `stp` from a broadcast Q register. [compiler.md](compiler.md#bulk-memory) has the
  tiers and the inline granule.
- every tier the host runs is checked against `memmove` and `memset`, and flush against inaccessible pages, so
  that a load or store a byte outside its range faults (`SharedBulk.*`). A hosted runner may lack AVX-512, so
  the full lane runs the GNU assembler's AVX-512 tiers under Intel SDE as Sapphire Rapids and Ice Lake server
  (`linux-avx512-sde`), and fails if one skips. The MASM twins of the EVEX bodies (`SharedCopyX86_64.asm`)
  run under no CI lane: they are verified locally only, the real `ml64.exe` under wine against `memmove` and
  `memset`.

Every access Isoline makes to shared bytes is therefore a naturally aligned, always lock-free (1, 2, 4 or 8 bytes)
relaxed or seq_cst atomic, or a kernel. For same-size accesses that is race-free C++. A guest can also mix sizes
over the same bytes (an 8-bit atomic inside a 32-bit one), which the C++ standard does not define for overlapping
atomic objects of different sizes; there Isoline relies on each target's single-copy atomicity of a naturally
aligned access, which is what the proposal requires, and does not claim the C++ standard defines it. The
`ThreadsTsan` tests run racy guests under ThreadSanitizer, which reports nothing.

**Atomics on an unshared memory** keep their alignment trap but run as plain accesses of the same width
(`binary::UnsharedLowering::Plain`): no other agent can see the memory, since an unshared memory is bound to
its store (another store's import of it is `ForeignImport`). An unshared memory's plain accesses keep their
`memcpy` paths unchanged, so a module without a shared memory pays nothing for the proposal.

**Byte order.** Wasm memory is little-endian on every host. Loads, stores, `xchg`, `cmpxchg`, `and`, `or` and
`xor` commute with a byte swap; `add` and `sub` do not, and run as a compare-exchange loop on a big-endian
host. The s390x lane runs every row.

**The length.** A shared memory never moves. Its base is fixed when it is created, and its length is one
`std::atomic<uint64_t>` the memory owns, published with a seq_cst store after a grow has committed the new
pages. The interpreters read it at every access to a shared memory (one relaxed load), so a grow by another
agent is seen by the next access. `memory.size` of a shared memory is a seq_cst load.

**Trap order.** An atomic checks alignment before bounds (`runtime::AtomicTrapOrderTable`), so an access both
unaligned and out of bounds traps `unaligned atomic` on every engine. The proposal adds four traps:

| Trap | Message | When |
|---|---|---|
| `UnalignedAtomic` | unaligned atomic | an atomic's address is not a multiple of its width |
| `ExpectedSharedMemory` | expected shared memory | a wait on an unshared memory |
| `WaiterLimitExceeded` | waiter limit exceeded | one more agent waits than `SharedMemoryOptions::maxWaiters` admits |
| `WaitNotAllowed` | wait not allowed | a wait in a store whose wait policy is `Trap` |

## Waiting and notifying

A wait ends:

| Outcome | Result | When |
|---|---|---|
| `Woken` | 0 | a `notify` woke it |
| `NotEqual` | 1 | the value read was not the one expected, so it never parked (even with a timeout of 0) |
| `TimedOut` | 2 | its timeout passed first |

The timeout is in nanoseconds, measured on the store's monotonic clock; a negative one waits forever.
`notify` on an unshared memory wakes nobody and returns 0. Every engine runs the same path: the interpreters
call it, and compiled code calls it through its `AtomicWait32`, `AtomicWait64` and `AtomicNotify` stubs
([compiler.md](compiler.md#shared-memories-and-atomics-p21b)).

**The waiter table.** Each shared memory has a `WaiterTable` of 64 stripes (`WaiterTable::StripeCount`), each a
lock and an intrusive FIFO list, chosen by a hash of the address (`stripeOf()`); a wait and a notify take one
stripe's lock, so agents waiting on unrelated addresses rarely meet. A wait reads its value under that lock with
a seq_cst load, and on a match enqueues its record (`WaitRecord`), which lives on the waiting thread's stack: a
wait allocates nothing. Agents waiting on one address are woken first come, first woken. Past
`SharedMemoryOptions::maxWaiters` records on the memory, the wait traps `WaiterLimitExceeded` instead.

**The notify order.** A record is in one of four states (`WaitState`): `Queued` on its list, `Waking`,
`Notified`, or `Removed` by its own wait. Under the stripe lock, a notify takes each matching record off the
list in FIFO order, up to its count, and for each

1. stores `Waking` (release): the notify still reads the record;
2. calls the record's waiter's `unpark`, which returns before the lock drops;
3. stores `Notified` (release), its last touch of the record.

The waiter parked the record, so a notify from any store, or from the host (`SharedMemory::notify`), wakes it
through the waiter that parked it. A wait that reads `Notified` (acquire) returns `Woken` without taking the
lock again: nothing reads its record after that store, so it may leave the stack frame at once. A wait that
reads `Waking`, or wakes still `Queued` (timed out or interrupted), takes the lock once more: `Waking` means a
notify is still in steps 1–3 and holds the lock until it is done, and a `Queued` record leaves the list under
it, so a notify racing the timeout either dequeued it first, and counted it, or finds it gone. A notify between
the wait's unlock and its park has already set `Waking` or `Notified`, so the park returns at once: no wakeup is
lost. The order is always stripe lock, then waiter, never the reverse, so the two cannot deadlock. `notify`'s
critical section is bounded by `maxWaiters`, so it is no poll site.

What a wait costs: a wait that never times out reads no clock, and one with a timeout reads it once before it
parks (and again only when it wakes with its record still queued). A woken wait takes its stripe lock once.

**The futex.** On Linux a store parks on a futex of its own (*Interrupts and the slice*, below,
`FutexParkWake`). Its word is bumped by every wake, and beside it is a count of the threads asleep on it. A
waiter counts itself a sleeper (`fetch_add`, seq_cst) before `FUTEX_WAIT` compares the word; a wake bumps the
word (seq_cst), then reads the count (seq_cst), and calls `FUTEX_WAKE` only when a thread sleeps. Either the
wake sees the sleeper, or the bump came first and the kernel's compare sees it, so a wake that finds no
sleeper makes no system call and loses nothing. The two sides form a Dekker pair: each stores, then reads the
other's. All three operations are seq_cst for that reason, and the source says so where they are: relaxing
any lets arm64 move a store after the next load and lose a wakeup, which neither x86-64 (whose locked
instructions are full fences) nor qemu-user (which runs arm64's atomics as x86's locked instructions) can show;
only native arm64 hardware can. The stress rows `WaiterTable.stressNotifyRacingWaitLosesNoWakeup` and
`Wait.futexStressWithAPausingNotifierBlocksAndLosesNoWakeup` race notifies with waiters entering the block,
and catch the wake's two steps swapped.

**The park spin** (`EngineConfig::parkSpin`, a `ParkSpin`, fixed when the engine is made) is how long a wait
spins before it first blocks, re-checking its record, the interrupt and a finite deadline after each step. It
applies to a store that parks on its own futex (no `StoreOptions::waitEnvironment`, on a host with the futex
row); an embedder that makes its own environment passes it to `SystemWaitEnvironment::create(wake, spin)`.
The unit is one spin-wait hint (x86's `pause`, arm64's `isb`), not a time: a hint lasts from a few to some
tens of nanoseconds by core, about 2-10x apart, so one count spins for different times on different hosts.
`DefaultParkSpin` is 0: a wait never spins and blocks at once, as Wasmtime's waits do (its `park_timeout` is a
futex wait). It is no part of the engine's identity, as it decides how a parked wait sleeps, not what code
runs.

To enable it, give the engine a count:

```cpp
using namespace isoline::api;
auto const engine = Engine { EngineConfig { .features = FeatureSet::all(), .parkSpin = ParkSpin { .relaxes = 256 } } };
```

What it buys, and costs: a notify that lands within the spin wakes the wait with no system call on either
side, so a tight handoff between two agents gets much faster. At 256, `wait-notify-pingpong` ran 14–15× faster
than at 0 on both architectures (2.75 ms against 41.56 ms on x86-64; 20.53 ms against 283.04 ms on arm64,
[performance.md](performance.md#threads)). A wait that is not notified that soon burns its core for the whole
spin before it blocks, which is time another thread could have run in; on an oversubscribed host, a spinning
waiter may even delay the agent that would notify it. A finite deadline caps the spin (every 32nd step,
`ParkSpinClockStride`, reads the clock, so a spin may run up to 31 steps past its deadline). A wait that blocks
without spinning measures its first block from the reading its deadline was computed from, so it may
overshoot its timeout by the time from that reading to the block (its stripe lock and enqueue); no wait ends
before its timeout.

**The wait policy** (`StoreOptions::waitPolicy`, fixed when the store is made) decides what a wait does at all:

- `WaitPolicy::Block`, the default, parks the thread;
- `WaitPolicy::Trap` traps `WaitNotAllowed` before it compares, for a store on a thread that must never park;
- `WaitPolicy::Suspend` compares, then suspends the guest's fiber, so that the thread runs the store's other
  component threads meanwhile, until a notify, its timeout or an interrupt. It is a component store's:
  `component::api::ComponentStore` makes its core store with it, and with a wait environment whose waiter
  parks a fiber (`runtime::ParkTarget::Fiber`, `component::runtime::FiberWaiter`). A store asks for it with such
  an environment only, and such an environment comes with it only (checked when the store is made): a plain
  `api::Store` has no fiber to suspend.

**Suspending a wait.** A component's core module may keep a shared memory to itself (a canonical option's
memory is never shared: "mismatch in the shared flag for memories", as wasm-tools refuses it), so its guest
waits on a component thread's fiber. The wait queues its record on the memory's stripe as every wait does, then
makes the thread wait on the record (`AtomicWaitEnded`): its fiber suspends, and the store's loop runs other
threads. A notify, from any OS thread, wakes the record as it wakes a parked one, and its `unpark` wakes the
store's loop through the completion queue (`CompletionQueue::wake()`, under the stripe's lock, then the queue's:
nothing takes them the other way round); it never resumes the fiber on the notifier's thread. The loop resumes
the fiber on the store's thread once the record left its queue, the store was interrupted, or the wait's
deadline passed. While a wait is suspended the loop is not idle (`TickOutcome::AwaitingHost`), and its park
ends at the earliest finite deadline among the suspended waits. A wait with no fiber of its own (a synchronous
export called from the host runs on the host's stack) traps `WaitNotAllowed` where it would park; one that
compares unequal, or times out at once, does not. A fiber unwound while it waits (the store's lockdown or end)
unlinks its record before its stack goes, and its guest call ends with the unwind (`HostTrap`, carrying
`Unwound`), never as if woken. Each engine gives the store its budget back around such a wait, as around a host
call: the compiled engine's wait stubs settle and keep their stack's state only on a store that suspends
(`Settles::WhenObservedOrSuspends`, `StackSwitch::WhenSuspends`), so every other store's wait keeps its fast
path. A wait is also a safepoint, as a call is: another fiber's exception sweep meanwhile reads the waiting
frames' exnrefs at the wait (the interpreter's site there, the compiled wait's stack map and recorded exit
frame), and the interpreter reads memory 0 again after it, which another fiber's `memory.grow` may have moved.

An embedder that drives a component store with `tick()` alone gets no wake-up for a suspended wait: while
`tick()` returns `AwaitingHost` with a wait suspended, a notify from another OS thread wakes only a loop parked
in `runUntil()` (or a waiting call's loop), and is otherwise seen by the next `tick()`. There is no
notification into an embedder's own event loop yet.

**The wait environment** (`StoreOptions::waitEnvironment`) is what a store parks through and the clock its
deadlines are measured on, injected as one so the two cannot be mismatched. By default the store makes its
own `SystemWaitEnvironment`; an embedder may pass another, and a test passes a virtual clock.

## Interrupts and the slice

`Store::interrupt()` ends a parked wait too: the wait traps `Interrupted`. The interrupt wins over a
concurrent notify: a record the notify dequeued still counts in its result, and the waiter still traps,
since the interrupted store is done for good anyway. How soon a parked wait sees the interrupt depends on what
it parks on:

- **Slices** (the default where the host has no futex): a `ConditionWaiter` parks on a condition variable for
  at most `EngineConfig::waitInterruptSlice` at a time (1 ms by default, `DefaultWaitInterruptSlice`;
  positive, checked), then re-checks its record, the interrupt and its deadline, and parks again. An interrupt
  is seen when the slice it falls in ends. Windows has no wake seam yet, so this is its only form.
- **A wake seam**: `SystemWaitEnvironment::create(ParkWake)` parks on one of `ParkWakeTable`'s rows, the
  futex and the eventfd on Linux and a pipe on every POSIX system. The waiter is also the store's interrupt
  wake (`api::IInterruptWake`), which `interrupt()` calls after it raises the flag, so the wait ends at once.
  Such an environment serves one store: a second thread parking on it while one is parked is a contract
  violation, as the descriptor rows would lose its wakes. An `api::Store` of no `StoreOptions::waitEnvironment`
  whose engine's features include Threads parks on its own futex seam where the host has it
  (`SystemWaitEnvironment::futexForOneStore()`): the futex costs no descriptor, which the eventfd and the pipe
  would per store, so the other hosts keep the slices. A store without Threads, which no guest can make wait,
  keeps its slices inline: it allocates nothing for them, and its `interrupt()` calls no system.

A wake is wait-free, allocates nothing, takes no lock and calls only async-signal-safe functions, so
`interrupt()` keeps every guarantee it had: it may be called from any thread, and from a signal handler.

**The requirement** (spec §7): from `interrupt()` to the end of a parked wait, p99 ≤ 10 ms, on each wake row
and on the slice fallback. The benchmark `Wait.interruptLatencyP99` measures it; its figures are in
[performance.md](performance.md#threads).

**Poll sites.** Every threads instruction but a wait polls `PollSite::Atomic`, which charges no step and is
taken only when the store has a poll observer; a run without one takes none. A wait polls
`PollSite::AtomicWait` instead, one step, before its policy is applied, so a spin on a wait whose timeout is
0 is metered as a loop is ([embedding.md, Interrupts and poll sites](embedding.md#interrupts-and-poll-sites)).

**Observer polls in compiled code.** A compiled engine emits the `Atomic` poll sites only when its
`EngineConfig::observerPolls` is `ObserverPolls::Emitted`; the default, `Omitted`, compiles none, so code that
no observer watches pays nothing for them. The choice is part of the engine's identity and of the AOT cache key:
an object compiled one way never loads into an engine of the other. A store with a poll observer refuses, with
`InstantiateError` `ObserverPollsMissing`, to instantiate a module compiled without them that has such a site
(an atomic; a module without one is the same code either way): its atomics would run past the observer unseen.
An embedder that observes polls, as a deterministic scheduler does, builds its compiled engine with
`ObserverPolls::Emitted`. The interpreters always lower both bodies, so the field does not apply to them.

**Guard pages.** In guard-page mode a shared memory reserves the memory32 index range and the guard whatever the
layout's reservation, so its accesses, atomic ones among them, leave the bounds check to their fault. Any fault
at an access site anywhere in a shared memory's reservation (`ISharedMemoryReservation::reservedBytes()` from
its `base()`) is the guest's trap: another agent may grow the
memory between the access and the handler's look. An embedder's `ISharedMemoryReservation` must therefore keep
its committed pages readable and writable for its whole life (its fault contract): a reservation that protects
or truncates committed pages would trap the guest instead of reaching the embedder's own handler. Its base must be
aligned to `SharedReservationAlignment` (4 KiB, the smallest host page), so that a guest's aligned atomic stays
aligned on the host; a reservation whose base is not is refused with `Refusal::Embedder`.

## What a shared memory costs

A shared memory reserves its **effective maximum** when it is created, and never moves: its declared maximum
(every shared memory must declare one), clamped to the smallest of

- for a module's own shared memory, what is left of its defining store's `StoreLimits::maxMemoryBytes`;
- for one the host creates (`SharedMemory::create()`), `SharedMemoryOptions::maxBytes`, 4 GiB by default;
- the address space the host can reserve (`ISharedMemoryAllocator`).

So a guest declaring 65,536 pages is not refused at creation; a grow past the effective maximum fails, as
`memory.grow` may (−1). `effectiveMaximumPages()` reports it, and the defining store notes a clamp in its
`GrowthRecord` (`sharedMaximum()`). A reservation that fails is refused at creation (`HostMemory`), never
later.

**Accounting** is charged once:

| Who | Charged |
|---|---|
| The store whose module defines the memory | one memory against `maxMemories`, and the effective maximum's bytes against `maxMemoryBytes`, at creation |
| A store that imports it | one memory against `maxMemories`, no bytes |
| A memory the host creates | no store; `SharedMemoryOptions::maxBytes` caps it |
| A grow, from any agent or the host | nothing more |

A grow arrives from many stores' threads, and charging it would change one store's counters from another
store's thread. The grow's refusal, if any, is recorded in the growing store's `GrowthRecord`. Grows of one
memory are serialized by its own mutex.

`SharedMemoryOptions::maxWaiters` (65,536 by default) caps the agents waiting on one memory at once and
bounds `notify`'s critical section; both limits are rows of `SharedMemoryLimitTable` (`runtime/Limits.hpp`).

## Determinism and the lanes

Real threads are nondeterministic, so the engines are compared in three lanes, each of which compares only
what it can compare exactly.

**The interleaving scheduler** (`tests/threads/InterleavingScheduler.hpp`) serializes the agents, each a
store on a test-created thread, through one baton. It is each store's poll observer and wait environment: at
each schedule point (a function entry, a loop back-edge, an atomic, a wait) the running agent hands the baton
to one the scheduler picks, by a PRNG of its seed or, for the litmus rows, by enumerating every schedule. Its
clock is virtual: when every agent left is parked, time jumps to the earliest deadline, and when none has one
the run is a deadlock, reported with its seed rather than hung. The same module, seed and limits give the same
interleaving on every engine.

The fast interpreter has no branch for this in production code: a function with a threads instruction other
than a wait is lowered twice, once with its `Atomic` polls (`LoweredFunction::observedBody`), and a store
picks the body set by whether it has an observer.

| Lane | Runs | Compares |
|---|---|---|
| **T1**, exact | any program, under the scheduler | everything: each agent's results or trap, wait outcomes, the final memory and the step counts |
| **T2**, real threads | race-free programs on real threads, production code, no observer; also under ThreadSanitizer | what no schedule changes: final memory, each agent's results and traps |
| **T2s**, one agent | any program, one agent, production code, no observer | everything, step counts included, across the engines and against Wasmtime |
| **T3**, litmus | the litmus rows on real threads, compiled production code, native hardware only | each outcome against the set sequential consistency allows |

Every lane runs on the reference, the fast interpreter under each dispatch, and the compiled engine
(`threadsParticipants()`) under each CPU feature set the host has (`tests/threads/CompiledFeatureSets.hpp`):
its own, and on arm64 with LSE also without it, so that the LL/SC loops run on any arm64 host. Under the
scheduler the compiled code has the observer's poll sites (`ObserverPolls::Emitted`), so it switches agents
before each atomic as the interpreters do; on real threads it is production code. A deterministic agent's
thread holds its executor's whole native grant (the default limits' deepest call).

What a lane compares is the programs' alone, never the machine's: a run that does not end by itself is ended
by its guard (`ThreadsGuard`), a budget of its agents' threads' CPU time and a wall-clock deadline for a run blocked
without spending any, and such a run is reported as that engine's hang with nothing of it compared, since
where the guard cut the agents off depends on how fast the machine ran them.

**T3** (`tests/threads/LitmusHardware_test.cpp`) runs each row through an in-guest, litmus7-style harness
(`tests/threads/LitmusHarness.wat`): every agent loops over the iterations inside the guest, each iteration on
a slot of its own, a sense-reversing spin barrier between two of them (parking once it spun long, on a loaded
host), and agent 0 counts each outcome into a histogram in the shared memory at the end of each batch, so no
host call sits between two iterations. CI runs 10^6 iterations per row and feature set wherever the tests run
natively (`isoline_threads_test.litmus-hardware`; never under qemu, whose TCG does not model weak ordering);
a campaign sets `ISOLINE_LITMUS_ITERATIONS` to 10^8, on native arm64 through `.github/workflows/litmus-campaign.yml`.
The budget's wall-clock deadline scales with the iterations (10 minutes per 10^7), so a loaded campaign host
is not cut short.

Not every row can fail on every target through the hardware; where it cannot, it guards against the compiler
alone (a seq-cst access lowered as a plain one, or two accesses reordered):

| Row | Can fail through the hardware on | Control |
|---|---|---|
| SB | x86-64 and arm64: a store buffer lets a load pass an earlier store, unless the seq-cst store drains it | `Litmus.harnessSeesRelaxedStoreBuffering` |
| MP | arm64: plain loads, and plain stores, reorder; x86-64's TSO keeps both in order | `Litmus.harnessSeesRelaxedMessagePassing` (arm64) |
| LB | in principle arm64, which allows a load to be satisfied after a later store; not observed on the cores CI runs | none: it guards the compiler |
| IRIW | arm64 only if it lost multi-copy atomicity, which ARMv8 forbids; never x86-64 | none: it guards the compiler |
| 2+2W | arm64: plain stores to two locations reorder; x86-64's TSO keeps them in order, and Apple's cores all but some 10^-6 to 10^-8 of the time ([arXiv:2611.21406](https://arxiv.org/abs/2611.21406), table 3), beyond what CI's budget sees | `Litmus.harnessSeesRelaxedTwoPlusTwoW` (arm64 but Apple's cores, where SB's and MP's controls prove the agents run together) |

Each control runs its row with plain accesses (`plainVariantOf()`), which nothing orders, and must show an
outcome sequential consistency forbids within the budget: were the agents never running together, or the
barrier ordering the bodies, the rows could not fail, and their passing would prove nothing. A value that does
not fit an outcome's two bits (a wrong offset or width) is counted apart (`outOfRange`) and fails the row, never
folded into another outcome.

A **race-free** program keeps each agent's plain accesses in its own region, makes only commutative
read-modify-writes on cells of one operation each, waits only in barriers whose timeout is infinite, and
drops every value a schedule could change: read-modify-write and `cmpxchg` old values, wait results, notify
counts and `memory.grow` results never reach memory, a branch or a result. T2 compares against Wasmtime too
where a build provides its threads runner (`ISOLINE_WASMTIME_THREADS_RUNNER`), a process of its own so no
Isoline test binary links Wasmtime. T2s covers what the race-free generator cannot write.

The lanes are run by `isoline_threads_fuzzer` ([fuzzing.md](fuzzing.md)), `ISOLINE_FUZZ_LANE=t1`, `t2` or
`t2s`, and by the `threads-t1`, `threads-t2` and `threads-t2s` runs of the fuzz workflow. The spec suite runs
each script that starts threads twice, on real threads and under the scheduler across 64 seeds, and every
litmus `either` set must hold in both ([conformance.md](conformance.md#the-runner)). `Litmus_test.cpp`
enumerates every schedule of store buffering, message passing, load buffering, IRIW and 2+2W and checks the
outcomes against the set sequential consistency allows.

## What is left

- A core executor (a plain `api::Store` driven by an executor, P21's `createConcurrent`) whose waits suspend:
  `WaitPolicy::Suspend` lives on the component store, P12's only fiber-driven store, until one exists.
- Further performance work on the threads rows, among them the rows at parity with Wasmtime and the
  documented exceptions ([performance.md](performance.md#threads)), is tracked in
  [isoline#65](https://github.com/contour-terminal/isoline/issues/65).
