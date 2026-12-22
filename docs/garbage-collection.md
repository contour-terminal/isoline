# Garbage collection

Isoline runs WebAssembly 3.0's garbage-collected types and instructions (the [GC
proposal](https://github.com/WebAssembly/gc), as the `wg-3.0` tag finished it): structs and arrays with packed
`i8` and `i16` fields, `i31ref`, the `any`, `func`, `extern` and `exn` hierarchies with declared subtyping and
iso-recursive type groups, and `ref.eq`, `ref.test`, `ref.cast`, `br_on_cast`, `br_on_cast_fail`,
`any.convert_extern` and `extern.convert_any`. This page says what runs where today, how an object is laid out,
how the collector finds and moves what is live, what a store's limits charge, how an interrupt meets a collection,
how a host holds a GC reference, and what keeps every engine's results equal. The embedder's calls are in
[embedding.md](embedding.md#garbage-collection); the interpreter's lowering is in
[interpreter.md](interpreter.md#garbage-collection).

The code is in `src/isoline/garbagecollection/` (namespace `isoline::garbagecollection`): the object layout and
its storage-type table, the `Heap`, the root model, and the collectors behind `ICollector`. The store
(`runtime/Store.cpp`) owns a heap and a collector each, and the engines reach objects through it.

## What runs today

`Feature::GarbageCollection` is a `Standard::Wasm3` row whose prerequisites are reference types and typed function
references, so `FeatureSet::wasm3()`, an `EngineConfig`'s default, has it.

| Engine | Garbage collection |
|---|---|
| Reference interpreter | Runs it: every GC instruction is a row of `reference/Aggregates.cpp`'s `AggregateTable` |
| Fast interpreter, every dispatch (switch, threaded, tail call) | Runs it: 24 operations of the `Aggregates` family, and the casts and cast branches (`interpreter/AggregateTable.hpp`) |
| Compiled engine (x86-64, arm64), both modes | Runs it since P20b: inline allocation and field access, stub calls for the rest, stack maps at every safepoint, below |

The pinned spec suite's GC files (`core/gc/*`, `ref_null`, `type-canon`, `type-rec`, `type-equivalence`) run with
no command skipped or pending on both interpreters, under the copying collector and again under the stress
collector (`spec.reference-stress.*`, `spec.interpreter-stress.<dispatch>.*`), which moves every object at every
safepoint ([conformance.md](conformance.md)).

**The compiled engine runs GC since P20b.** Its row of `compiler::CompilerFeatureTable` is `Compiled` on both
targets, so `compiler::compiledFeatures()` holds it and the engine's row leaves no proposal unrunnable. Compiled
code reads the heap through the store's `runtime::GcHeapView` (its base, bound, bump pointer and type displays,
rewritten at every safepoint that moves, flips or grows the heap), allocates inline up to the view's limit, and
records a stack map at every safepoint, so a collection finds and updates the references of compiled frames as it
does the interpreters'. Its root policy follows the mode (the abstract stack in Deterministic, the live references
in Production), every field access is checked against the heap's bound, and every reference store carries the
write-barrier hook ([compiler.md](compiler.md#garbage-collection-p20b)). Every command of the suite runs on compiled code in both
modes, and again under the stress collector (`spec.compiled-stress.<mode>.*`).

**Every engine's store holds objects.** An object the host made reaches guest code as a handle, and as an
externref when the host views it by extern (`any.convert_extern` takes it back), so a frame that held it unrooted
across a collection would keep a stale offset. Before P20b compiled frames rooted exnref alone, and
`Store::defineStructType()` and `defineArrayType()` refused in a store whose engine runs no GC
(`api::engines::runsObjects()`, from the engine row's unrunnable set) as `InvalidType { ObjectsUnrooted }`. P20b's
stack maps root every GC reference a compiled frame holds, its row runs GC, and compiled stores define object
types (`ApiAggregates.everyEngineDefinesObjectTypes`; `ApiAggregates.externalizedObjectStaysRootedInAGuestFrame`
keeps the review's case: an externalized object held across two collections, read and stored into a table).
The refusal stays for an engine row that runs no GC; none does.

**The C API refuses GC values until P17b.** GC's heaps have rows (`ISOLINE_HEAP_ANY`, `_EQ`, `_I31`, `_STRUCT`,
`_ARRAY`, `_NONE`), so a type naming one reads in C, but no constructor makes one: `isoline_tabletype_new()`
refuses it with `ISOLINE_INVALID_TYPE_GARBAGE_COLLECTION_HEAP`, `wasm_globaltype_new()` and `wasm_functype_new()`
return `NULL` ([c-api.md](c-api.md)).

Out of scope, each a `docs/conformance.md` row with its reason: shared GC types (shared-everything threads),
custom descriptors, stringref, the JS string builtins, weak references and finalization (the standard has none),
GC in the component model's canonical ABI, and the pre-standard opcode numberings.

## Types

`binary::` holds the type model: a `SubType` is a `CompositeType` (a `FuncType`, `StructType` or `ArrayType`)
with its `Finality` and its declared supertype, and a module's types come in `RecursionGroup`s. A field or an
element is a `StorageType`: a value type, or the packed `i8` or `i16`.

**Canonical types.** Two modules that declare the same recursion group get equal `TypeId`s in a store, position
by position (`binary/TypeCanon.cpp`); groups that differ in a type's finality, its supertype, a field's
mutability or a type's position in the group do not. The comparison is iterative and O(n log n) on hostile
input: no recursion on the input and no adversarial hashing. Every store canonicalizes every module's types it
holds, so a type a module imports or a host defines is the one a guest's objects carry.

**Subtyping is a display lookup.** When a type is interned, the store gives it its depth (at most
`binary::MaxSubtypeDepth`, 63) and its display, the ancestor at each depth with itself last
(`runtime::TypeDisplay`). `isTypeSubtype(t, s)` is then `depth(s) ≤ depth(t) && display(t)[depth(s)] == s`, one
compare and one load, never a walk up the chain. Casts to an abstract heap (`any`, `eq`, `i31`, `struct`, `array`,
`none` and the other hierarchies' tops and bottoms) are decided by `runtime::CastTable`, one row per reference
kind and target. The displays are store-wide and live in a `runtime::StableVector`, so a display never moves once
interned; its index may reallocate when a host function instantiates a module mid-call, which is why the
interpreter reads it again at every safepoint ([Safepoints](#safepoints)).

`call_indirect` is a subtype check now, not a `TypeId` equality: a table slot holding a function of a declared
subtype of the expected type is callable, a supertype traps `IndirectCallTypeMismatch`. Every engine compares the
`TypeId`s first and reads the display only when they differ, so a final type's call costs what it did. Imports
match by subtype too.

## References

A GC reference is a `runtime::Ref` like every other: `RefKind` gains `Struct`, `Array` and `I31`.

- A struct's or an array's address is its byte offset into the store's GC heap. Offset 0 is reserved, so no
  object is ever at 0. An `i31`'s address is its 31-bit payload; it refers to no object.
- `Ref::kind` says what the referent is, `Ref::heap.kind` which hierarchy views it: a non-null object's heap is
  its view's top, `Any` or `Extern`, never a concrete type. Casts never rewrite it. The static type lives in the
  validator and the dynamic type in the object's header.
- `extern.convert_any` and `any.convert_extern` rewrite the view only and never allocate: an object externalized
  is `{Struct, heap Extern}`, a host `externref` internalized is `{Extern, heap Any}`, and converting back
  restores the reference exactly. The collector traces by `kind`, whatever the view.
- Hierarchy checks read the view (`runtime::ViewTable`, one row per legal pair of kind and view), so an
  externalized struct checks as an `externref`.
- `ref.eq` is `runtime::referencesEqual()`: both null, both `i31` of one payload, or both the same object. It never
  uses `Ref ==`, which compares views and stays exact identity for tests.

Object addresses are never observable to a guest or a host: a guest has no instruction that reads one, and a host
sees a handle, never an offset ([Host roots](#host-roots-and-handles)).

**Nulls are bottoms.** A null's static type is erased at run time, so every engine stores a null as the bottom of
its hierarchy, with type index 0: `None` for the `any` hierarchy, `NoExtern`, `NoFunc` and `NoExn` for the others.
`ref.null $t`, a defaulted field or element, a cleared table slot and a host's null all carry it, and a null read
back from a field is exactly what was stored: no engine rebuilds a null from a field's declared type. So a null
`(ref null $point)` reads back with heap `None`, as a null funcref reads back as `NoFunc`
([embedding.md](embedding.md#globals-tables-memories-and-exports)).

## The object layout

One layout serves every engine and host (`garbagecollection/ObjectLayout.hpp`, `StorageTypes.hpp`):

- **The header** is 8 bytes: the object's `TypeId` (u32) and an auxiliary u32, the collector's forwarding word,
  0 between collections. An array adds its u32 length, padded to 16 bytes of header.
- **Fields** follow in declaration order at natural alignment capped at 8, by `StorageTypeTable`'s rows: `i8` 1
  byte, `i16` 2, `i32` and `f32` 4, `i64` and `f64` 8, `v128` 16 bytes aligned to 8, a reference 8: a `RefWord`,
  `kind | heap.kind << 8 | address << 32`. An array's elements follow its header, each its storage size.
- **Sizes** round up to 8, and every object starts 8-aligned. An array's size is computed in u64, so
  2^32 − 1 elements of 16 bytes never wrap.

Declaration order is what makes a subtype's layout its supertype's with fields appended, so a `struct.get` at a
supertype's field offset is right for every subtype; reordering fields to save padding would break that. A `v128`
is aligned to 8, not 16, for the same reason: 16-alignment inside an 8-aligned object means nothing, and aligning
only some objects to 16 would make padding differ between a type and its subtype. The interpreters read `v128`
fields with `memcpy`.

Fields are stored in host byte order. `array.new_data` and `array.init_data` convert from the segment's
little-endian bytes, and the host's bulk copies (`Store::newArrayFromBytes()`, `arrayReadBytes()`,
`arrayWriteBytes()`) from and to little-endian bytes too: the only places bytes become elements or elements bytes,
so an `i16` array reads the same on s390x as on x86-64. A packed field reads back sign- or zero-extended by its instruction's `_s` or `_u`
(`garbagecollection::unpack()`).

Because this is the real heap layout, the heap limit charges real bytes, and those bytes are equal on every
engine and host.

## The heap

A store's `garbagecollection::Heap` is two semispaces sharing one u32 offset range, split by bit 31: half A is
offsets `[8, 2^31)`, half B `[2^31 + 8, 2^32)` (`HeapHalfTable`). Each half is backed by a region of its current
size from an `IHeapMemory`; an offset is translated by subtracting its half's start. "Is this offset in to-space" is
therefore one compare of bit 31, which the root visitor and a paused collection rely on.

Between collections one half holds every object and the other holds no region. Allocation is a bump of the active
half's pointer (`Heap::tryBump()`); when the region is full, the half moves to a region twice its size, at least
64 KiB (`MinimumHalfBytes`), copying the used bytes, so every offset stays and only the base changes
(`Heap::grow()`). An engine reaches objects through a `HeapWindow`, the active half's base, first offset and bound,
which is valid until the next safepoint.

`IHeapMemory` is the seam the regions come through: `hostHeapMemory()`, the default, takes them from the host's
allocator, so pages are touched only as objects land in them; a test injects another through
`runtime::StoreServices::heapMemory`. A refusal (`HeapRefusal::HostMemory`, `Embedder`) leaves the heap as it was.

## The collectors

A store's collector is fixed at its construction by `EngineConfig::collector`, one row of
`garbagecollection::CollectorTable`:

| `CollectorKind` | Collector | Moves objects | Reclaims |
|---|---|---|---|
| `Copying` (the default) | Cheney semispace (`CopyingCollector`) | yes, every survivor at every collection | objects and exceptions |
| `None` | the null collector | no | exceptions only, as P3's sweep did |

**The copying collector** is precise, compacting and deterministic, O(live), with bump allocation and no write
barrier. A collection reserves to-space as large as from-space, so every survivor has room, and copies first what
the roots refer to, in root order, then breadth-first what the copies refer to. It moves every live object at every
collection: that is what keeps the `ICollector` seam honest about moving, since a design that only claims to move
would never be tested. When it completes it gives from-space back and, when the survivors fill more than half of
to-space, grows the heap by doubling, within the limit. A collection whose to-space `IHeapMemory::reserve()`
refuses returns `CollectionStop::ReservationRefused` before it copies anything: every root and every object is as
it was, and the allocation that wanted the room traps `AllocationLimitExceeded`. The host's allocator never fails
through it.

**The null collector** never reclaims an object, Wasmtime's null collector's analogue: the benchmark floor, and
what a short-lived store may choose. An allocation the heap has no room for traps. The exception arena is
reclaimed all the same, so a guest that throws and catches without GC runs without bound under it as it did before
GC: its collection marks without moving (the roots, every object's reference fields, since every object stays, and
each exception's payload), never pauses, and a poll that stops it abandons it, nothing reclaimed.

**The stress collector** (`garbagecollection::testing::StressCollector`) is a test-only decorator over a copying
collector that poisons from-space: the store asks it to collect at every safepoint, not only when the trigger is due,
with `CollectionCause::Stress`. From-space is filled with `0xDEADBEEF` words and given back, so a stale offset reads
the pattern or, under ASan, aborts; and each to-space's survivors start past every offset its half held before, so an
offset held across two flips names no object either. A stress collection leaves the trigger alone, so a stress run
meets the same real collections as a plain one. The spec suite, the GC unit tests and the fuzz lanes run under it.

**The write barrier hook.** `ICollector::traits()` names a `BarrierKind`, `None` for every production collector.
Every engine calls the hook at each reference store (`struct.set`, `array.set`, `array.fill`, `array.copy`,
`array.init_elem`) through `runtime::Store::recordReferenceStore()` when the kind is not `None`, so a later
generational collector needs no engine redesign; the test-only `RecordingBarrier` shows the hook fires at every such
site on every engine. Generational, incremental and mark-sweep collectors were rejected for 1.0: the first two need
barriers on the hot path, and the last never moves, which would leave the seam's moving promise untested.

**Exceptions are a non-moving space of the same collection.** One collection traces the GC heap and the exception
arena together, since fields may hold `exnref` and payloads `anyref`. Exceptions never move: they keep their
`ExnAddr`, `markEscaped()`, `maxExceptions` and `maxExceptionValues`, and only the references in their payloads are
rewritten. A full arena starts a full collection.

## Roots

A root is a mutable cell: the collector reads the reference in it and, when the object moves, writes the new
offset back in place. A cell's shape is a row of `garbagecollection::RootEncodingTable`: a `runtime::Value`, a
`RawValue`, an interpreter slot pair, a compiled `RefWord`, P5b's two-word spill form, a `Ref` (an element
segment's item), and a table slot. What a collection does with a reference is a row of `TracingTable` by its kind:
it forwards a struct or an array, reaches an exception, and leaves a null, an `i31`, a function and a host object
alone.

A collection visits its root sources in `RootOrderTable`'s order, which is part of what makes the heap after a
collection the same on every engine:

1. the escaped exceptions, each one root (their one owner is the exception space);
2. **store**: each global, each slot of each table whose elements can refer to an object or an exception (the
   `any`, `extern` and `exn` hierarchies; a `func` table is skipped whole), each item of each element segment not
   dropped;
3. **registrations**: every `garbagecollection::RootSourceRegistration` alive, in registration order: each
   invocation of each engine (every operand and local of every active frame), a constant expression's operand
   stack, a segment's items while instantiation evaluates them;
4. **host**: every slot of the store's host root table ([Host roots](#host-roots-and-handles));
5. **pending**: the values of the object or the exception payload being allocated, which belong to no frame any
   more and to no object yet.

**One cell, one update**. A cell may legitimately be reported more than once in a collection: a
fast-interpreter operand may be its local's own slot, and a spill slot may back two operands. `RootVisitor::visit()`
counts every logical root, so poll positions follow the logical root set, and forwards a cell only while it holds a
from-space offset, so the object moves and the cell is written once. The spans an engine hands an allocation are
mutable and must alias no registered source (`IRootSource::holdsCellIn()`, checked by a `Require` in
`Store::reserveObject()`): the reference interpreter copies its operands into a scratch span it owns, and the fast
interpreter keeps them in frame slots the allocation's site roots.

**The root set is the abstract stack**. Both interpreters report every reference-typed local and operand of
every active frame, none pruned as dead, P3's exception-roots contract extended to every safepoint. So the same
module, inputs and limits reach `AllocationLimitExceeded` at the same allocation on both, which the differential
fuzz lanes compare. P20b's compiled code follows the same rule in `ExecutionMode::Deterministic`, and may keep only
live references in Production.

**Fibers are roots.** A component's async call runs on a fiber, and a guest suspended in `memory.atomic.wait32` or
`wait64` under `WaitPolicy::Suspend` leaves its invocation on the fiber's stack. Its `RootSourceRegistration` is a
member of the invocation, so it stays registered while the fiber is suspended, and `RootSourceList` is a doubly
linked list that unlinks from any position, so fibers interleaved on one store register and unregister in any order.
The wait is a safepoint of the fast interpreter, whose frames are materialized there, and the heap window and the
display index are read again when it returns. A cancelled fiber is unwound by a trap, and its invocation's
destructor unregisters it. Compiled code's invocation registers its `CompiledRoots` the same way, and a
collection walks its frames on a suspended fiber by their stack maps from the exit frame the wait parked.
`component/runtime/FiberRoots_test.cpp` holds each of these to the stress collector on both interpreters and on
the compiled engine in both modes.

## Safepoints

A collection starts only at a safepoint:

- an allocation: `struct.new*`, `array.new*`, a constant expression's at instantiation;
- a throw (`Store::addException()`), whose exception may find the arena full;
- a host function: `api::Store::collect()`, or an allocation it makes (`newStruct()`, a re-entry into the guest);
- under the stress collector, also a host function's return (`Store::hostReturnSafepoint()`).

So the only Wasm sites that need root records are calls (the callee may collect), allocations, throws, and the
atomic wait that may suspend a fiber. Loop back-edges and function-entry polls check the interrupt but never
collect. A collection may move the heap to another region or flip it, so the heap base changes at every safepoint,
as a memory's base does after `memory.grow`: the fast interpreter reads its heap window and display index again
after every allocation, host call, throw and wait (`interpreter::reloadHeap()`).

**The trigger** is the bytes allocated since the last *real* collection: once they reach the bytes live after it, 1
MiB at the least (`GcTriggerMinimumBytes`), the next allocation collects first (`CollectionTrigger`). An allocation
the active half has no room for, after it has grown as far as the limit lets it, collects too
(`CollectionCause::HeapFull`), as does an exception on a full arena. Only those collections restart the count
(`CollectionCauseTable`): a stress collection, a host's `collect()` and a resumed one leave it alone, so stress runs
reach the same real collections as plain runs.

## Limits

Two rows of `runtime::LimitTable` bound a store's GC, each fixed at its construction:

- **`maxGcHeapBytes`** (default 1 GiB, at most 4 GiB − 16, two halves of the u32 offset range): the bytes reserved
  from `IHeapMemory` at any instant, **both semispaces included**, and a half's next larger region while it grows.
  A collection's peak therefore never exceeds it, and the active half never holds more than half of it:
  **a guest holds at most half of `maxGcHeapBytes` live**, 512 MiB by default. From-space is given back when a
  collection completes, so between collections a store holds one half. An allocation that no collection made room
  for traps `AllocationLimitExceeded`, never the host's out-of-memory.
- **`maxHostRoots`** (default 65,536, at most 2^20): the slots of the host root table held at once, scoped and owned
  together.

`maxTypes` weighs a type by its display: each type charges its display's depth + 1 units, so displays cost a
bounded, charged amount. The decoder's limits (`binary::DecodeLimits`) follow wasm-tools 1.263.0's: 1,000,000 types
over every recursion group, 10,000 fields per struct, and a subtype depth of 63 (`maxSubtypeDepth`, which an
embedder may lower and never raise). `array.new_fixed` has no operand limit, as wasm-tools has none.

**Steps.** GC work is charged at allocation, never at collection: every allocation polls at
`PollSite::Allocation` before it bumps, charging a step per 64 bytes of the object (`AllocationStepBytes`), rounded
up, whether or not it then collects. A collection polls at `PollSite::Collection`, which charges nothing. Object
sizes are layout functions, so the charge is equal in every engine, mode and collector, and where a collection
happens never changes a step count. The bulk array instructions (`array.new` and `array.new_default` past one
granule, `array.new_data`, `array.new_elem`, `array.fill`, `array.copy`, `array.init_data`, `array.init_elem`)
allocate first, then poll at `PollSite::BulkGranule` before every 65,536 bytes of numbers or 4,096 references they
fill, backwards when `array.copy` copies down, as `memory.copy` does
([embedding.md](embedding.md#interrupts-and-poll-sites)).

## Interrupts inside a collection

A collection polls at `PollSite::Collection` before every `CollectionPollItems` (4,096) units of its work: one
unit per logical root visited, and one per 64 bytes of an object scanned (`CollectionGranuleBytes`). Forwarding an
object copies its header only; the scan copies each 64-byte granule just before it traces it, so the work between
two polls is bounded by 4,096 granules and as many headers, whatever the objects' sizes.

**An interrupted collection pauses; it is never finished first**. When a poll returns `Interrupted`, the
copying collector keeps its state in the store, the root cursor (the category and the roots of it visited), the
scan cursor, the exceptions reached and the to-space half, and the allocation, throw or `collect()` that started
it returns the trap. The interrupt's latency is therefore bounded by `CollectionPollItems` units, independently of
the heap's size. Rolling back would cost as much as finishing; finishing first would bound the latency only by the
live heap, which breaks spec §7's p99 ≤ 10 ms for a heap of a few hundred MiB.

**Any next access to the heap completes the paused collection first**, so the heap is never observed half
collected: a guest entry (`Store::call()`, a component's lowered call, an instantiation), a host function's return
into guest code (whose frames still hold from-space offsets), every `api::Store` accessor, `own()`, a `RootScope`'s
end, `define*()` and `growTable()`, and `collect()`. A resume continues where the collection stopped, from its
cursors, and walks no root again; that is sound only because nothing the mutator does comes between two slices,
which a `Require` at every guest entry and every root writer checks. A resume from a host accessor has no trap
channel and completes without polling; its cost falls on that call, not on the interrupt's latency. A resume at a
guest entry polls, and since an interrupt is final, it advances at least `CollectionPollItems` units, pauses again,
and the call traps `Interrupted` before any guest code runs; each slice does work no slice did before, so a
collection interrupted at every poll still completes. The null collector abandons its pass instead, nothing
reclaimed, as P3's sweep did.

**The measured latency.** `CollectionLatency.interruptP99` (`benchmarks/CollectionLatency_test.cpp`) raises
interrupts at random points of collections over a large live heap, `gc-large-retained-heap`'s shape, each in a
store of its own, on both interpreters and, where the host runs compiled code, the compiled engine (P20b), and
measures the time from `interrupt()` to the call's return; the bar is
p99 ≤ 10 ms. A smoke run on an M1 Max (Release, 31 MiB live in a 128 MiB heap, 100 interrupts per interpreter, a
collection taking 1.8 ms on the reference interpreter and 3.4 ms on the fast one) measured p50 11.5 µs and 10.9 µs,
p99 10.5 ms and 12.8 ms: the machine ran other builds at a load of 87 on 10 cores, and its tail is the scheduler's
10 ms quantum, not the collector's work between polls. It shows the test works, not the bar.

**Measured on the reference machine** (AMD Ryzen 9 9950X3D, Linux, Release, alone on one core): with 512 MiB
live and `maxGcHeapBytes` 2 GiB, a full collection takes about 250 ms, and the p99 from `interrupt()` to the
call's return is **4.2 ms** on the reference interpreter and **4.1 ms** on the fast one, under half the 10 ms bar
(1,000 interrupts per interpreter at `7bc458f4`; the P20a gate ruled 1,000 rather than 10,000 samples, since
each sample needs a fresh 512 MiB store).

> **Placeholder, filled by the P20b gate:** the same run's `compiled` row (P20 Task 27 repeats Task 19's
> measurement on the compiled engine), to be measured.

## Host roots and handles

A host never holds a heap offset: a collection moves objects, and an offset would dangle at the next one. At the
public API, and at `runtime::HostCall` for host functions, a GC reference becomes a **handle**, a slot of the store's
root table (`runtime::HostRootTable`), which the collector rewrites in place:

- the handle's address is `slotIndex | storeTag << 20`, its `heap.typeIndex` the slot's 32-bit generation, a field
  no non-null object uses;
- a handle whose slot is free or retired, or whose generation differs, is refused `RefError::Released`; one whose
  tag is another store's `RefError::WrongStore`, before any lookup. Neither is ever read;
- a slot whose generation reaches 2^32 − 1 is retired and never reused, so no generation wraps onto a live slot;
- store tags (12 bits, never 0) are leased from a process-wide pool, lowest free first, and shared once 4,095
  stores live: a shared tag only stops a foreign handle being told apart, since its generation and its object's
  kind are still checked.

Nulls, `i31`s, functions, host objects and exceptions are no objects a collector moves, so they cross as
themselves.

**Scopes.** Every handle the store hands out, a call's result, a `globalValue()` or `tableGet()`, a field read, a
new object, is rooted in the innermost open `api::RootScope`, released when the scope ends. Scopes are RAII and
LIFO per stack (each fiber's host calls nest on their own), checked. A handle taken while no scope is open lives as
long as the store, as Wasmtime's roots outside a scope do; an embedder that never opens one fills `maxHostRoots`.
`api::OwnedRoot` (`Store::own()`) holds a handle past every scope, move-only, until it is destroyed.

**Host functions.** Every object argument a host function receives is a handle rooted for the call's duration, in a
scope of the call's own. Its results are resolved to offsets only past the host-return safepoint, after any
collection its return runs. An exception it borrows (`HostContext::addException()`'s, `invoke()`'s results or
`Thrown`) is pinned in the call's scope while the call is in progress, since collections now run under host
functions. A typed host function (`makeTypedHostFunction`) refuses reference types at compile time, so no GC
reference crosses the typed lane; a `TypedCall` whose signature holds a `Ref` takes the checked path.

**Handles are resolved at the moment of use.** `Store::newStruct()` allocates first, its fields copied into a rooted
span of handles, and reads each handle's object from the root table after the allocation, which may have collected;
`ApiAggregates.stress.newStructResolvesHandlesAfterAllocating` catches the reverse order. The api's calls are in
[embedding.md](embedding.md#garbage-collection).

## Determinism

In `ExecutionMode::Deterministic` and on every interpreter, the GC is a function of Wasm-level state only:

- **the root set** is the abstract stack (every reference local and operand, none pruned), in `RootOrderTable`'s
  order;
- **the layout** is `StorageTypeTable`'s, equal on every host, so sizes, the trigger and the limit are too;
- **copy order** is root order, then breadth-first: the heap after a collection is the same object graph, laid out
  alike, on every engine that reports the same roots;
- **the trigger** counts bytes allocated since the last real collection, which stress and host collections do not
  reset;
- **steps** are charged at allocation, never at collection: where a collection happens never changes a step count,
  and `PollSite::Collection` charges nothing.

So every engine reaches the same `AllocationLimitExceeded` and `StepLimitExceeded` points. Object addresses are
never observable, so the interpreters may root an allocation's operands differently (the reference interpreter
copies them, the fast one keeps them in its frame) and place objects at other offsets without any result
differing. The differential fuzz lanes compare results, traps, steps and polls (Collection polls aside), the live
heap bytes after every call and every reference by kind, view and a digest of the object graph it reaches, never
by offset ([fuzzing.md](fuzzing.md#gc-modules)).
