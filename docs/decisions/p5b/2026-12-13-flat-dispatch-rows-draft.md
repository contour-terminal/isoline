# D-amendment draft: flat dispatch rows, and a table slot that carries its row

Status: design for review (P5b-a, gate cells `callref-dispatch` and `tailcall-threaded-interpreter`, #81).
Base: master 539e7cef9. Nothing here is measured: every instruction count was worked out from the lowering
source (`compiler/x86_64/Lowering.cpp`, `compiler/arm64/LoweringMemory.cpp`), and Task T0 replaces those counts
with measured ones before T1 lands.

## 1. What exists today

### The value

- `runtime::Ref` (`runtime/Value.hpp:104`) is `{RefKind kind; binary::HeapType heap; uint32_t address}`.
  Its host layout is 16 bytes: kind @0, heap.kind @4, heap.typeIndex @8, address @12
  (`tests/determinism/context-layout.golden`, `RefLayoutOfRef` in `runtime/RawValue.hpp:67`).
- `address` is a store address: a `FuncAddr` (`runtime/Store.hpp:46`, `uint32_t`), an extern address the embedder
  assigns, or an exception address. It is 32 bits because every store index space is `uint32_t`. That is the
  spec's abstract "address", which the interpreter, the reference interpreter and the differential harness all
  compare directly. Store-issued means `address < functionCount()`. The host boundary enforces that:
  `api/Store.cpp:803` returns `FunctionRefError::UnknownAddress`, and `checkValues` runs before anything else.
- The stored form (`isStoredForm`, `normalizedNull`) makes a null its hierarchy's bottom. A non-null reference's
  heap depends only on its kind (P5b D3), so **`heap.typeIndex` is 0 in every stored Ref**.
- In compiled code a Ref is one word: `kind | heap.kind << 8 | address << 32` (`RefWordHeapKindShift`,
  `RefWordAddressShift`, `compiler/intermediate/Guards.hpp:87`). `loadRef`/`storeRef` assemble it from the
  16-byte element field by field: 7 instructions in, 6 out on x86-64 (`Lowering.cpp:1250`).
- A global cell (`RawValue`, 2 words) holds a Ref as `words[0] = kind | heap.kind << 8 | typeIndex << 32`,
  `words[1] = address` (`runtime/ValueWords.cpp`).

### The rows

- `FunctionDispatch` is `{code, context, typeId}`: 24 bytes, stride 24 (`Store.hpp:78`). The store adds a row with
  every function (`Store::addFunction`, `Store.cpp:380`). The compiled executor binds code and context in
  `prepareInstance` (`CompiledExecutor.cpp:239`). A null `code` marks the host path.
- The rows live in chunks of 4096 (`DispatchChunkRows`), so they never move. `DispatchView {chunks, rows}` sits at a
  fixed address in the store, and generated code reaches it as `ExecutionState::dispatch` (r15+56 / x28+56).
- Only compiled-engine stores keep rows. `DispatchRows::Kept` comes from the engine row
  (`api/ExecutionEngines.cpp:306`); interpreter stores are `Omitted`. One engine per store.

### Who reads them

| Consumer | What it uses |
|---|---|
| x86-64 / arm64 lowering | `dispatchRowOf`, `checkDispatch`, `checkFunctionReference`, `importRowOf`, `callDispatched`, `tailCall`; `loadRef`/`storeRef` for table and global elements |
| IR | `CheckDispatch`, `LoadDispatchType`, `CheckFunctionReference`, `CallIndirect`, `ReturnCallIndirect`/`Reference` (`Operations.def:250`); `GuardEdges.hpp` edge rows |
| Runtime | `Store` (add, bind, table ops), `Instantiate`, `ConstantExpression` (ref.func), `ValueWords`, `ValueCheck` |
| Interpreters | `Ref` structs only (2 interpreter slots per Ref, `interpreter/SlotCodec.hpp`); tables through `TableInstance::elements()` (≈43 call sites across api, c, execution, interpreter, reference, runtime, differential) |
| Execution | `RuntimeStubs` (TableGet returns the word, TableSet/Fill take it), `Unwinder` (exn payloads), `CompiledExecutor` (wires `ExecutionState::dispatch`) |
| C API / api | Func handle ↔ Ref (`api/Store.cpp`), `c/detail/Convert.cpp`, `c/detail/Vector.hpp` |
| Component model | No Ref use of its own; it goes through the api Store |
| AOT cache | No Ref and no row pointer in any object. Code addresses everything through r14/r15 at the offsets the golden layout pins. Objects are keyed by `BuildIdentity`, a SHA-256 over every engine source file (`cache/BuildIdentity.hpp`), so a layout change invalidates them by itself. `ObjectFormatVersion` (6, `cache/Envelope.hpp`) changes only with a payload section, and none of these steps changes one. |
| Differential fuzzing | Compares `Ref` values and tables of Refs across a reference store and a compiled store (`tests/differential/Comparison.cpp`) |

### The cost (x86-64, Spectre on, master)

`return_call_indirect` worked out from source, excluding argument moves and frame restores:

- Table check: 9 instructions.
- `loadRef`: 7.
- Null test (`movzx/test/je`): 3.
- `checkDispatch`: 18. That is: view load, rows load, `mov+shr` address, `cmp/jae` (dead, see §3.2), clamp
  `mov+cmovae`, the walk `mov, shr 12, ld chunks, ld chunk, mov, and 4095, imul 24, lea`, and the second
  `cmp+cmovae`.
- Type check: 5.
- The `mov+shr` address into rax for the host path: 2.
- `mov r11,[r10]; test; je host; mov r14,[r10+8]; jmp r11`: 5.

That totals ≈ 49. The planned code-generation fixes in the brief remove about 8 of them.

## 2. Options

**(A) Flat rows, address kept.** Row = `base + address * 24`, where `base` is fixed for the store's life.
- Contiguous and never moving means one virtual reservation, committed as functions are added. A `std::vector`
  that reallocates would force code to reload the base after every call, and it would break (C) below.
- The walk becomes `lea t,[a+a*2]` plus a base load from r15. The view indirection goes too.
- Saves ≈ 6 per dispatch.
- Small and local: Store, ContextLayout, both lowerings, GuardEdges, the golden layout.

**(B) The funcref word is the row pointer** (Wasmtime's VMFuncRef shape).
- The best case for a register-held `call_ref`: no shift, no clamp, no `lea`.
- It needs a per-hierarchy word in the IR. Func values become a pointer, while extern and exn values keep the
  kind/address word, because only funcs have rows.
- That rewrite reaches every Ref-typed operation: `ref.null`, `ref.is_null`, `br_on_null`, table and global load
  and store, block parameters, every stub that takes or returns a word, host-call and entry marshalling, and the
  unwinder's payloads.
- `heap.kind` leaves the word, so marshalling must take it from static types everywhere.
- Spectre: a pointer held in a register under type-confusion speculation is unbounded. The clamp then has to be a
  range check, `p - base < cap*24`, 3–4 instructions, which costs most of the gain back.
- On top of (A) + (C) it would save ≈ 4–5 instructions per register-held `call_ref`, and nothing more for
  `call_indirect`.
- **Rejected for P5b-a.** (A) keeps it open: row and address are a bijection, so (B) can come later without
  another data change.

**(C) Recommended: (A), plus the row stored beside the word in the table slot.**
- A table element becomes a `RefSlot {uint64_t word; FunctionDispatch const* row}`: still 16 bytes, with the word
  at offset 0, so `loadRef` is one load.
- `call_indirect` and `return_call_indirect` never touch the word. They load `row` from the clamped slot, test it
  for null, compare its `typeId` and call through it. That is Wasmtime's shape: one load from the table, a null
  test, a type compare, and code and vmctx loads.
- `call_ref` on a register-held word uses (A)'s flat lookup.
- The runtime `Ref` value type is untouched (no pointer in `Value`, no API change). Only storage changes.

**(D) Later, optional:** host rows point `code` at a store-level host thunk that reads the signature through
`typeId`. That deletes `test r11,r11; je host` from every dispatch, 2 instructions. It is not needed for either
cell.

## 3. The design

### 3.1 Data

```cpp
// runtime/Store.hpp
struct FunctionDispatch {            // still 24 bytes, still stride 24
    void const* code = nullptr;      // @0
    void const* context = nullptr;   // @8
    TypeId typeId = 0;               // @16
    FuncAddr address = 0;            // @20, new: the row's own function address (was padding)
};

/// The dispatch rows of a compiled-engine store: one reservation of capacity rows, committed as functions
/// are added, never moved. Rows past the count read as zero.
class DispatchRowTable {
  public:
    static std::expected<DispatchRowTable, Refusal> reserve(platform::IVirtualMemory&, uint32_t capacity);
    std::expected<FuncAddr, LimitExceeded> append(TypeId);  // commits a page when needed
    FunctionDispatch const* rows() const noexcept;           // fixed for the table's life
    uint32_t capacity() const noexcept;                      // fixed; the Spectre bound
    uint32_t count() const noexcept;
};
```

- `StoreServices::dispatchRows` changes from the `DispatchRows` enum to `std::optional<DispatchRowTable>`. The api
  layer reserves the table through the injected `IVirtualMemory` when the engine row says Kept, and turns a
  refusal into the store creation's `HostMemory`. That is a fallible factory, not a half-built store.
- `DispatchView`, `DispatchChunkRows` and the chunk vectors are deleted.
- **New limit:** `Limit::Functions` / `StoreLimits::maxFunctionInstances`, default 4'194'304. That reserves 96 MiB of
  address space per compiled store and commits a page per 170 rows (4 KiB pages). The limit is one row in the
  limits table and is published like the others.
- Instantiation checks it before adding functions, as it checks Types. A refused commit is `HostMemory`.
- Today the store has no function cap at all: 10'000 instances × 1'000'000 functions overflows `FuncAddr`. This
  cap fixes that as a side effect.
- The reservation is **not** clamped to `reservableBytes()` (finding 5): that is the process's cap, and a clamp would make the limit host-dependent. It counts against `RLIMIT_AS` whole; `docs/embedding.md` says so, and the fuzz harness caps it.

```cpp
// compiler/ContextLayout.hpp, ExecutionState: the DispatchView pointer at +56 becomes
FunctionDispatch const* dispatchRows = nullptr;  // +56, the table's rows(), fixed for the store's life
uint32_t dispatchCapacity = 0;                   // a free 4-byte slot, the table's capacity()
```

Both are values fixed when the executor binds the store, so nothing reloads them after a call. A loop leaves them
with its constants (`HoistLoopConstants`).

```cpp
// runtime/Value.hpp (the word moves here from compiler/intermediate/Guards.hpp)
/// A reference as tables hold it: its word, and its function's dispatch row.
struct RefSlot {
    uint64_t word = 0;                      // kind | heap.kind << 8 | address << 32, padding bytes zero
    FunctionDispatch const* row = nullptr;  // &rows[address] for a Func of a store with rows; else null
};
static_assert(sizeof(RefSlot) == 16);
[[nodiscard]] constexpr uint64_t wordOf(Ref const&) noexcept;  // Precondition: stored form, typeIndex 0
[[nodiscard]] constexpr Ref refOf(uint64_t word) noexcept;
```

- `TableInstance` stores `RefSlot`, and `TableView::data` becomes `RefSlot*`. Its readers get `Ref`
  (`element(i)`); its writers go through `Store::setElement(table, i, Ref)`, which fills `row`.
- Copy, fill, grow and init move whole slots, so rows travel with the words.
- Passive element segments are converted to slots once, at instantiation.
- No other code builds a `RefSlot` from a word except the compiled `storeRef` (§3.3). A host's `Ref` is checked
  (`UnknownAddress`) and given its row by the store. That means no row from outside a store, and no row from
  another store, can enter a table. Cross-instance use is fine because rows are store-wide.
- `Ref::operator==` is unchanged (Ref has no row). The differential harness compares Refs across a store with rows
  and one without, and stays correct.
- **Global cells, optional (T3b):** `RawValue` of a ref becomes the same `{word, row}`. `words[0]` loses
  `typeIndex << 32`, which is always 0, and gains `address << 32`. A compiled `global.get` of a ref is then one
  load. It is worth 1/16 of `callref-dispatch` steps. Do it if T5 shows a thin margin.

### 3.2 Checks that go

- **`checkDispatch`'s `cmp address, rows; jae UndefinedElement` is dead.** A non-null element is store-issued.
  The null was trapped before it (`UninitializedElement`), and the host boundary refuses unknown addresses.
  `call_ref` already relies on that (D8). It goes, together with the trap's `TrapIfSubject`.
- **The second Spectre clamp** (after the walk) has no walk left to protect against.

### 3.3 Lowering (Spectre on; under `SpectreGuard::Disabled` the `cmov`/`csel`+`csdb` lines go)

Correction (review finding 2): `compiler::SpeculationBarrier` exists (`SpeculationBarrier.hpp`, in
`EngineIdentity`). x86-64 ignores it (its clamp is a `cmov`). On arm64, `None` (the default, the one D20 gates) is
the `csel` alone at every clamp, with the row-context skip (`ldr x17, [row, #8]; cmp x17, x27; b.eq; mov x27, x17`);
`AfterClamp` follows each `csel` with `csdb` and loads `x27` from the row unconditionally; `SpectreGuard::Disabled`
has no clamp. Every listing below that shows `csdb` shows `AfterClamp`. The base's table 0 view is a
`TableView const*` in the instance context (6f676a05), one load more than the inline view these listings assume.

**`call_indirect` / `return_call_indirect`, x86-64.** `i` is the zero-extended index; table 0's view is inline
in the context (planned).

```asm
mov   p, i
shl   p, 4
add   p, [r14 + table0.data]
cmp   i, [r14 + table0.size]
jae   trap.UndefinedElement            ; names i
cmovae p, zero                         ; Spectre: slot pointer 0
mov   r10, [p + 8]                     ; RefSlot::row
test  r10, r10
je    trap.UninitializedElement        ; names i
mov   e, [r14 + typeIds]               ; hoistable
mov   e, [e + 4*k]
cmp   [r10 + 16], e
jne   trap.IndirectCallTypeMismatch
mov   r11, [r10]
test  r11, r11
je    host                             ; host path: mov eax, [r10 + 20] out of line
mov   r14, [r10 + 8]
call  r11        ; tail form: restore callee-saved, lea rsp,[rbp]; pop rbp; rex.w jmp r11
```

That is 18 instructions, against ≈ 49 on master.
- Spectre: the slot pointer is clamped to 0, so a misspeculated bound reads `[8]` and faults. Nothing is loaded.
- `row` comes from memory that only the store and its compiled `storeRef` write, so it is a real row or 0.
- A mispredicted null test reads `[0+…]` and faults.
- A mispredicted type test calls a real function of another type. That is exactly master's exposure, and
  Wasmtime's.

**arm64**, with x27 the instance context and x28 the execution state:

```asm
ldp   xD, xS, [x27, #table0]           ; planned inline view
cmp   xI, xS
b.hs  trap.UndefinedElement
add   xP, xD, xI, lsl #4
csel  xP, xP, xzr, lo
csdb
ldr   xR, [xP, #8]
cbz   xR, trap.UninitializedElement
ldr   wT, [xR, #16]
cmp   wT, wE
b.ne  trap.IndirectCallTypeMismatch
ldr   x16, [xR]
cbz   x16, host
ldr   x27, [xR, #8]
blr   x16                              ; tail form: br x16 after the restores
```

**`call_ref` / `return_call_ref`** (the word in a register, non-null proven or tested), x86-64:

```asm
mov   a, w
shr   a, 32
cmp   a, [r15 + dispatchCapacity]
cmovae a, zero                         ; Spectre: row 0
lea   t, [a + a*2]
mov   r10, [r15 + dispatchRows]        ; hoistable
lea   r10, [r10 + t*8]
mov   r11, [r10]
test  r11, r11
je    host
mov   r14, [r10 + 8]
call  r11
```

On arm64:

```asm
lsr   xA, xW, #32
ldr   wC, [x28, #cap]                  ; hoistable
cmp   xA, xC
csel  xA, xA, xzr, lo
csdb
ldr   xB, [x28, #rows]                 ; hoistable
add   xT, xA, xA, lsl #1
add   xR, xB, xT, lsl #3
; then the call as above
```

- The clamp compares against `capacity`, not the count. Committed rows past the count are zeroed, and uncommitted
  pages are inaccessible, so an address in `[count, capacity)` reads zeros or faults. Above capacity it reads
  row 0, which is today's guarantee.
- The imported-function row (`importRowOf`) uses the same flat lookup on `functions[i]`.

**`loadRef` / `storeRef` of a table slot:**
- `loadRef` is `mov w, [p]` (x86-64) or `ldr xW, [xP]` (arm64).
- `storeRef` writes the word in one store, then the row. For a func-hierarchy table (the table type is static) it
  computes `row = kind ? base + addr*24 : 0`: `mov a,w; shr a,32; lea t,[a+a*2]; add t*8 to base; test wl,wl;
  cmove row,zero` (≈ 6–7 instructions). For other tables the row is 0, one `mov [p+8], 0`.
- `table.set` is cold in both cells.

**The type check, the null check and the trap codes** stay as they are: UndefinedElement, UninitializedElement
and IndirectCallTypeMismatch, each naming its subject as today. The reference engine and lane 2 compare codes.

### 3.4 Object format, cache keys, identity

- No row pointer or store-specific value appears in generated code. The base and the capacity come from r15/x28
  at run time, so objects stay position- and store-independent.
- `BuildIdentity` changes with the sources and invalidates old objects. `ObjectFormatVersion` stays 6, since no
  payload section changes. `EngineIdentity` is unchanged.
- `tests/determinism/context-layout.golden` changes:
  - `FunctionDispatch address 20 4` is added.
  - The `DispatchView` lines go.
  - `ExecutionState dispatch 56 8` becomes `dispatchRows 56 8`, and `dispatchCapacity` takes a free 4-byte slot,
    for example after `hostScratchCapacity` at 92.
  - The `Ref` lines become `RefSlot word 0 8` and `RefSlot row 8 8`.
- `maxFunctionInstances` is new embedder surface: `docs/embedding.md`, and the C API's limits if they mirror
  `StoreLimits` (a minor ABI bump if so).

## 4. Estimates (x86-64, instructions per step or dispatch)

Base is the brief's estimate after every planned fix: callref ≈ 77.2 (1.05 × 73.5), threaded ≈ 107.1
(1.08 × 99.2).

| Step | callref-dispatch | tailcall-threaded-interpreter |
|---|---|---|
| T1: row carries its address; the host path loads it out of line | −2 | −2 |
| T2: flat rows (walk → `lea`+base; view indirection and dead trap gone) | −5…−6 | −5…−6 |
| T3: `RefSlot`, `loadRef` 5 → 1 (15/16 of callref steps go through table.get) | −3.75 | −4 |
| T4: `call_indirect` reads the row (no shift, clamp, lookup or word) | 0 | −7…−9 |
| **Result** | **≈ 65–67 → 0.89–0.91** | **≈ 86–90 → 0.87–0.91** |

- T2 alone gives ≈ 0.98 for callref and ≈ 1.03 for threaded. Threaded fails on T2 alone, so T3 and T4 are needed
  for it.
- Charge/release and the budget counters (#42 item 1, PR #204) are untouched here. They are margin, not a
  prerequisite.
- arm64 drops the same instructions: 7 on the walk (`ldr view, ldr chunks, lsr, ldr chunk, ubfx, mov 24, madd`,
  replaced by `ldr base, add, add`), and the second `cmp/csel/csdb`.
- These are counts reconstructed from source. T0 measures them.

## 5. Migration (one PR per task, each TDD; both targets in each)

**T0: measure.** Pin the current per-dispatch sequences.
- Add golden instruction-sequence tests for `call_indirect`, `return_call_indirect` and `call_ref` (Spectre on and
  off) in `x86_64/Lowering_test.cpp` and `arm64/LoweringMemory_test.cpp`. Every later task shows its delta as a
  diff of these.
- Record the callgrind counts for both cells.

**T1: `FunctionDispatch::address`.**
- Tests first:
  - Store_test: every row's `address` is its FuncAddr, for host and module functions.
  - The golden layout.
  - Lowering tests: CallDispatched and TailCallDispatched lose the address lead operand
    (`TailDispatchedLead` 4 → 3), and the host path loads `[row+20]`.
  - LoweringExecuted: `call_indirect`, `return_call_indirect` and `call_ref` to a host function through a table,
    to an imported host function, and to a cross-instance Wasm function.
- Then the change.

**T2: flat rows.**
- (a) `DispatchRowTable` with a fake `IVirtualMemory`. Its tests:
  - It reserves `capacity × 24` rounded to the granularity.
  - It commits a page only when a row crosses into it, and rows read zero.
  - `rows()` never changes.
  - `append` past capacity returns `LimitExceeded{Functions}`.
  - A refused reserve or commit is HostMemory.
- (b) `Limit::Functions`, with rows in the limits table, PublishedLimits_test, and an Instantiate_test that
  refuses past the cap atomically: no partial functions.
- (c) `StoreServices` and the api factory, with an ExecutionEngines test that an interpreter store reserves
  nothing.
- (d) ExecutionState fields and the golden layout.
- (e) Lowering:
  - `dispatchRowOf` becomes flat, and the dead `jae` and the second clamp are dropped (`CheckDispatch` loses its
    trap; `Operations.def`, Translator and GuardedUseTable are updated).
  - `GuardEdges.hpp` loses its chunk-boundary edges and gains capacity edges: `capacity − 1`, `capacity`,
    `2^32 − 1`.
  - `Arm64Memory.guardsHoldOnEveryEdgeRow` and its x86 twin check that the clamp selects row 0.
- (f) Docs: `docs/compiler.md` (The Ref word, the arm64 Spectre section) and `docs/embedding.md`.

**T3: `RefSlot` storage.**
- (a) `wordOf`/`refOf`, moved to runtime and constexpr, with round-trip tests over every kind, every hierarchy's
  bottom null, and addresses 0, 2^31 and 2^32−1. `wordOf` refuses a non-zero `typeIndex`.
- (b) `TableInstance` becomes RefSlot with `element()`/`setElement()`. Sweep the ≈ 43 `.elements()` sites.
  Store_test checks that set, fill, copy (both directions, overlapping), grow and init leave
  `row == &rows[address]` for funcs and `row == nullptr` for nulls, externs and stores without rows.
- (c) API and C: a forged host Ref gets `UnknownAddress`, and a good one gets its row.
- (d) Compiled `loadRef` (1 load) and `storeRef` (word plus computed row), with Lowering sequence tests and
  LoweringExecuted tests:
  - `table.set` then `call_indirect` through the slot.
  - `table.set` of null then `call_indirect` traps UninitializedElement naming the index.
  - `table.copy` from a host-filled table, then a call.
- (e) The golden layout, and the spec and differential suites.
- (T3b, optional) `RawValue` refs as `{word, row}`, through `ValueWords` tests.

**T4: `call_indirect` through the slot's row.**
- (a) IR: `LoadTableRow(slot) → Pointer`, with the null test on it (`trapIfSubject`, UninitializedElement), then
  `loadDispatchType`, the compare and `callIndirect(row)`. `CheckDispatch` remains only for words, that is
  `call_ref`'s `CheckFunctionReference`.
- (b) A translation golden for `call_indirect`, verifier rules and the Spectre edge tests (the slot pointer clamp
  as `checkTable` has it).
- (c) Both lowerings, with sequence tests matching §3.3.
- (d) The spec suite (`call_indirect`, `return_call_indirect`, `table_*`), D21 fuzz hours on both lanes and both
  targets, and the lane-2 trap-code comparison.

**T5: re-measure** both cells (callgrind on the Zen 5 machine, wall clock on Linux arm64 CI), then turn this file
into the D-amendment with the numbers.

Order: T1 can go anywhere. T2 comes before T3's `storeRef` (which uses the flat lookup), and T3 before T4. T3 is
the largest diff, a mechanical sweep. T4 is the one that moves the threaded cell.

## 6. Risks

- **The reservation per compiled store** is 96 MiB of address space by default. ASan, RLIMIT_AS and Windows reserve
  semantics all go through `IVirtualMemory`, as guard-page memories already do. A test covers a host whose
  reservable bytes are below the default (clamped capacity).
- **`maxFunctionInstances` is a new limit.** The spec runner and fuzz harnesses must stay under it; the spec scripts create
  far fewer than 4M functions.
- **Dropping `typeIndex` from storage** depends on D3's invariant, which `wordOf`'s precondition checks.
- **Table storage changes type for the interpreters too.** Their cost is one shift on read, and their stores keep
  rows null.


## 7. Review (macOS session, against master 8cc03ce8): approve with changes, and what was decided

1. **Every address→row step stays clamped.** The inline `storeRef` of §3.3 formed `row = base + addr*24` from a
   register word unclamped; after a mispredicted `call_indirect` type check that word can be attacker-chosen, and
   the next `call_indirect` would jump through it. `storeRef` clamps the address against `dispatchCapacity`
   (`cmovae`/`csel[, csdb]`) like every other step, with an edge-row test; T3b likewise.
2. **SpeculationBarrier** as corrected in §3.3; the goldens of T0 and of every later step cover x86-64 in both
   Spectre modes and arm64 in all three combinations.
3. **`typeIndex` is not 0 in every stored Ref** for host input: the boundary checks a non-null reference's address,
   not its heap. Non-null host references are canonicalised at the boundary (`heap` from the kind), with a test,
   before T3's `wordOf` relies on the word's shape.
4. **`RefSlot.row` is duplicated state that becomes a jump target.** Only the store (and the compiled `storeRef`,
   which computes it clamped) writes a slot; every writer is covered: `table.set`, `fill`, `copy`, `grow`, `init`,
   the table stubs on imported tables (`RuntimeStubs.cpp`), active segments, host functions' references. The
   differential harness sweeps `row == rowOf(word)` over every table after each run, and each writer has a
   mutation check followed by a `call_indirect`.
5. **Reservation and limit**, as built in T2: rows committed in `prepare()`, so adding a function is infallible;
   `StoreError::HostMemory` from `Store::create()` (the constructor's precondition); no `reservableBytes()` clamp;
   the limit in the store for every engine, `addHostFunction` included; the field named `maxFunctionInstances`,
   apart from `binary::DecodeLimits::maxFunctions`; the `RLIMIT_AS` cost documented; `FuzzLimits` caps it at 65,536.
6. **Gains and choice.** T0 measured callref 1.359 and threaded 1.355 (x86-64 callgrind; 50,000 `call_ref` a
   callref iteration, about 70,020 `return_call_indirect` a threaded one). Counted from the sequences:
   {T1,T2,T3} callref ≈ 1.12, threaded ≈ 1.17; {T1,T3,T4} ≈ 1.26 and 1.06; {T1..T4} ≈ 1.12 and 1.06. No variant
   reaches 1.00 alone; arm64 needs every cut. **Decision: T1..T4**, with finding 4's safeguards.
7. **Cache:** `ObjectFormatVersion` is 6 and needs no bump; every codegen step regenerates the five cross-host
   determinism goldens.

## 8. T3 site checklist (on 9d789f5e + T2)

`TableInstance` stores `RefSlot {word, row}`; `elements()` becomes a read view of `Ref` (`element(i)`, `size()`),
and every write goes through the store, the slot's only writer: `Store::setElement(table, i, Ref)`,
`fillElements`, `copyElements` and `growTable` fill `row` (`rows + address` for a non-null func of a store with
rows, null otherwise). Lines are 9d789f5e + T2's.

**Writers (each gets a mutation test, then a `call_indirect` through the slot):**

- [x] `runtime/Store.cpp:1045–1047` `growTable` (`growElements(instance._elements, …)`): the init value's slot.
- [x] `runtime/Store.cpp:254/259/267/275` `TableInstance` construct/move: the slots and `viewOf()`; `addTable`'s
      init value.
- [x] `runtime/Instantiate.cpp:453` defined tables' initial values (`fillInitializedTables`).
- [x] `runtime/Instantiate.cpp:552` active element segments (review finding 4).
- [x] `execution/RuntimeStubs.cpp:610` table.fill, `:630–632` table.copy, `:653` table.init, `:672` table.get,
      `:685` table.set: the stubs on imported tables (finding 4); get reads, set writes.
- [x] `interpreter/Operations.hpp:1077` fill, `:1090–1092` copy, `:1107` init, `:1203` table.set.
- [x] `reference/ReferenceInterpreter.cpp:1038` table.set, `:1066` fill, `:1080–1082` copy, `:1100` init.
- [x] `api/Store.cpp:804` the embedder's `setTable` (after `checkValues`; canonicalise a non-null host Ref's heap
      from its kind first, finding 3).
- [x] `runtime/copyItems`/`fillItems` (`runtime/Bulk*`): templated over the item, so slots move whole; one
      instantiation for `RefSlot`, the Ref-valued source of `table.init` converted per item through the store.
- [x] Compiled `storeRef` (both backends): word in one store, then `row = kind ? rows + clamp(addr)*24 : 0`, the
      address clamped against `dispatchCapacity` (finding 1, `cmovae`/`csel[, csdb]`), with an edge-row test.

**Readers (word → `Ref` through `refOf`, or `element(i)`):**

- [x] `api/Store.cpp:777` size, `:784` table get, `:799` bound, `:829` type.
- [x] `c/detail/Convert.cpp:124`, `c/detail/Vector.hpp:265/292`: these are `wasm_*_vec` arrays, not tables —
      check, likely untouched.
- [x] `interpreter/Interpreter.cpp:817/821` call_indirect, `interpreter/Operations.hpp:1178` size, `:1197/1201`
      table.get.
- [x] `reference/ReferenceInterpreter.cpp:446/448` call_indirect, `:1025/1027` table.get, `:1045` size.
- [x] `runtime/Instantiate.cpp:70` limits; `runtime/Store.cpp:664` the exception sweep's `scan` (a slot's word),
      `:944` release, `:984` forwarders.
- [x] `tests/differential/DifferentialRunner.cpp:247` observation of tables: compares `Ref`s, and gains the
      `row == rowOf(word)` sweep over every table after each run (finding 4).
- [x] Compiled `loadRef` (both backends): one 8-byte load of `RefSlot::word`.

**Layout:** `runtime/RawValue.hpp` (`RefLayoutOf`, 4), `compiler/ContextLayout.hpp` (`RefFieldLayout`, `RefLayout`,
`TableViewField::Data`; 12), `compiler/intermediate/Operation.hpp` (4, the TableElement immediates),
`compiler/intermediate/Guards.hpp` (1), `compiler/translation/Translator.cpp` (1, `tableElementImmediates`), the
selectors (x86-64 1, arm64 1, plus `arm64/Lowering.hpp` 1); `tests/determinism/context-layout.golden`
(`Ref …` lines become `RefSlot word 0 8`, `RefSlot row 8 8`); `TableView::data` becomes `RefSlot*`.

**Tests that index tables directly:** `runtime/Instantiate_test.cpp` (7), `reference/ReferenceInterpreter_test.cpp`
(5), `runtime/Store_test.cpp` (3), `tests/differential/DifferentialRunner_test.cpp` (2),
`interpreter/NullNormalization_test.cpp` (2), `execution/CompiledExecutor_test.cpp` (2), `runtime/Views_test.cpp`,
`interpreter/Tables_test.cpp`, `execution/RuntimeStubs_test.cpp` (1 each).

**Boundary (finding 3):** `runtime/ValueCheck.cpp:58–86` `checkReference` reads no non-null heap; canonicalise
there or in `api/Store.cpp`'s entry points (`setTable`, `call` arguments, global sets, host results), with a test
that a host Ref with a non-zero `heap.typeIndex` comes back canonical.

**T4 then:** `LoadTableRow(slot) → Pointer` with the null trap on it, replacing `loadTableElement` +
`refIsNull` + `checkDispatch` in `Translator.cpp:1683`'s `call_indirect`; the slot pointer is already clamped by
`checkTable`, so no new clamp. arm64 goldens in all three Spectre/barrier combinations.

## 9. As built (T3, T4)

- **T3.** `RefSlot` (`runtime/RefSlot.hpp`) is a class whose only constructor is private to `Store`: a slot is
  made by `Store::slotOf(Ref)` or by compiled `table.set` (`slotRowOf()`), and everything else copies slots.
  Writers take `TableInstance::slots()` and assign store-made slots; readers take `element(i)` or the
  read-only `elements()` view. `storedFormOf()` (`runtime/ValueCheckTables.hpp`) canonicalises a host's
  non-null reference (heap from its kind, type index 0) where it enters a slot, so `wordOf()` needs no
  precondition. Passive element segments stay `Ref`s; `table.init` and active segments convert per item
  through `copySegment()`'s projection. The row's kind select is a `csel` of the zero register too, so on
  arm64 it takes the barrier under `AfterClamp` like every such select (`Arm64Memory.speculationBarrierOnlyWhereAskedFor`).
  The differential harness's `staleSlots` field sweeps every table after each run.
- **T4.** `call_indirect` and `return_call_indirect` are `checkTable`, `loadTableRow(slot, index)` (MayTrap:
  `UninitializedElement` naming the index where the row is null), `loadDispatchType`, the compare, the call.
  `checkDispatch` had no user left and is gone; `checkFunctionReference` is the root guard of every dispatch
  row's use (`GuardedUseTable`), and `loadTableRow`'s `GuardRow` (`GuardBound::StoredRow`) serves it.

**Measured** (callgrind on the Zen 5 host, Isoline compiled vs Wasmtime 50.0.3, `(count(N) − count(0)) / N`
per kernel iteration; release `benchmark-clang` builds of each commit on master ce2c4b5e):

| Step | `callref-dispatch` | ratio | `tailcall-threaded-interpreter` | ratio |
|---|---|---|---|---|
| master | 4,890,466 | 1.332 | 9,412,795 | 1.355 |
| T1 | 4,787,338 | 1.304 | 9,192,707 | 1.323 |
| T2 | 4,337,341 | 1.181 | 8,422,483 | 1.213 |
| T3 | 4,056,289 | 1.104 | 8,002,357 | 1.152 |
| T4 | 4,056,292 | 1.105 | 7,302,161 | 1.052 |

Per dispatch: `call_ref` 97.8 → 81.1 instructions (Wasmtime 73.4); `return_call_indirect` 134.4 → 104.3
(Wasmtime 99.2). T4 leaves `callref-dispatch` as it was: its `call_ref`s take no table slot.
