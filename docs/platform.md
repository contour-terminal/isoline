# Platform layer

`src/isoline/platform/` (`isoline::platform`) reaches every operating-system resource through an
interface, and says per (operating system, architecture) which implementation a build has: one row of
`PlatformTable` (`PlatformTable.hpp`), and one CMake-selected file per seam (`cmake/IsolinePlatform.cmake`).
This page records the decisions the rows carry that the code alone does not explain.

The tables below marked as generated are checked against the code by `PublishedLimits.platformTablesMatchDocs`:
a row changed in one place and not the other fails the suite, and the failure prints the block to paste.

## The platform table

`PlatformTable`, one row per (system, architecture), generated:

<!-- platform-table:begin -->
| System | Architecture | Code memory | Faults | Instruction cache | CFG | Unwind registration | Branch targets | Decommit | Alternate-stack guard |
|---|---|---|---|---|---|---|---|---|---|
| Linux | x86-64 | `ReserveWriteThenExecute` | `PosixSignals` | `Coherent` | `None` | `None` | `None` | `MadviseDontNeed` | 64 KiB |
| Linux | arm64 | `ReserveWriteThenExecute` | `PosixSignals` | `LinuxArm64` | `None` | `None` | `LinuxProtBti` | `MadviseDontNeed` | 128 KiB |
| Linux | other | `Unavailable` | `PosixSignals` | `Coherent` | `None` | `None` | `None` | `MadviseDontNeed` | 128 KiB |
| macOS | x86-64 | `MapJitWithProtection` | `PosixSignals` | `Coherent` | `None` | `None` | `None` | `MapFixedAnonymous` | 64 KiB |
| macOS | arm64 | `MapJitWithThreadToggle` | `PosixSignals` | `MacOSArm64` | `None` | `None` | `None` | `MapFixedAnonymous` | 128 KiB |
| macOS | other | `Unavailable` | `PosixSignals` | `Coherent` | `None` | `None` | `None` | `MapFixedAnonymous` | 128 KiB |
| FreeBSD | x86-64 | `ReserveWriteThenExecute` | `PosixSignals` | `Coherent` | `None` | `None` | `None` | `MapFixedAnonymous` | 64 KiB |
| FreeBSD | arm64 | `ReserveWriteThenExecute` | `PosixSignals` | `FreeBSDArm64` | `None` | `None` | `None` | `MapFixedAnonymous` | 128 KiB |
| FreeBSD | other | `Unavailable` | `PosixSignals` | `Coherent` | `None` | `None` | `None` | `MapFixedAnonymous` | 128 KiB |
| Windows | x86-64 | `ReserveWriteThenExecute` | `VectoredExceptions` | `Coherent` | `Windows` | `WindowsFunctionTableX64` | `None` | `VirtualFreeDecommit` | none |
| Windows | arm64 | `ReserveWriteThenExecute` | `VectoredExceptions` | `WindowsArm64` | `Windows` | `WindowsFunctionTableArm64` | `None` | `VirtualFreeDecommit` | none |
| Windows | other | `Unavailable` | `VectoredExceptions` | `Coherent` | `None` | `None` | `None` | `VirtualFreeDecommit` | none |
<!-- platform-table:end -->

`Other` is every architecture without a backend: it maps no code, so a compiled engine there refuses every
load (`EngineUnavailable{NoBackendForHost}`), while the interpreters run. An operating system without a row
fails the configure with a named message (`platform.unknownPlatformFailsTheConfigure`).

FreeBSD's rows stay, but FreeBSD is deferred as a supported platform (2026-12-10): its code is kept, not built or
tested in CI unless a pull request asks for it ([docs/ci.md](ci.md#job-groups)).

## JIT memory

Executable memory is never writable and executable at once for any thread. `platform::Protection` has no
writable-and-executable enumerator. The one mapping whose page tables are both is macOS arm64's `MAP_JIT`
region (`CodeMemoryKind::MapJitWithThreadToggle`), where `pthread_jit_write_protect_np` gives each thread
its own view: every thread starts with the region executable, and only a thread inside a `JitWriteScope`
sees it writable. A scope must end on the thread that opened it, and the process ends if it does not:
ended elsewhere, it could restore only that thread's view. Scopes cannot nest. Their constructor takes a
passkey that only the code memory's seal and the test helpers can make.

macOS x86-64 (`MapJitWithProtection`) maps `MAP_JIT` read-write and makes it read-execute with
`mprotect`. Every other platform never maps `MAP_JIT`.

### Sealing

`execution::PlatformCodeMemory` seals code by interpreting its kind's row of `SealStepTable`: the steps in
order, generated:

<!-- seal-steps:begin -->
| Code memory | Steps, in order | Without the per-thread toggle |
|---|---|---|
| `ReserveWriteThenExecute` | `Reserve`, `PrepareCallTargets`, `MakeWritable`, `Copy`, `SynchronizeInstructionCache`, `MakeExecutable`, `MarkCallTargets`, `RegisterUnwindTable` | `ReserveWriteThenExecute` |
| `MapJitWithProtection` | `MapJitReadWrite`, `Copy`, `SynchronizeInstructionCache`, `MakeExecutable` | `MapJitWithProtection` |
| `MapJitWithThreadToggle` | `MapJitReadWriteExecute`, `OpenJitWrite`, `Copy`, `CloseJitWrite`, `SynchronizeInstructionCache` | `MapJitWithProtection` |
| `Unavailable` | none | `Unavailable` |
<!-- seal-steps:end -->

A row is well formed only if it maps once, first, makes the pages writable before the copy and executable
after the instruction-cache synchronization, and toggles a per-thread write scope around the copy only where
the kind does (`isWellFormed()`, a `static_assert` over every row). A macOS process without the per-thread
toggle (a virtual machine) seals the toggling kind by page protection instead, the last column. Every
sealed region is proved unwritable on every row by a write-to-sealed-code probe (`fault.writeToSealedCodeFaults`).

The final protection of sealed code, per (platform's branch-target protection, the code's landing pads, the
processor's BTI), is `FinalProtectionTable`, generated:

<!-- final-protection:begin -->
| Branch targets | Landing pads | BTI | Sealed as | Reports | When refused |
|---|---|---|---|---|---|
| `None` | `None` | Unsupported | `ReadExecute` | `NotRequested` | `None` |
| `None` | `None` | Supported | `ReadExecute` | `NotRequested` | `None` |
| `None` | `ArmBti` | Unsupported | `ReadExecute` | `Unenforced` | `None` |
| `None` | `ArmBti` | Supported | `ReadExecute` | `Unenforced` | `None` |
| `LinuxProtBti` | `None` | Unsupported | `ReadExecute` | `NotRequested` | `None` |
| `LinuxProtBti` | `None` | Supported | `ReadExecute` | `NotRequested` | `None` |
| `LinuxProtBti` | `ArmBti` | Unsupported | `ReadExecute` | `Unenforced` | `None` |
| `LinuxProtBti` | `ArmBti` | Supported | `ReadExecuteBranchTargets` | `Enforced` | `RetryReadExecute` |
<!-- final-protection:end -->

`PROT_BTI` is asked for only where the code has pads, the platform has `PROT_BTI` and the processor BTI. A
kernel that refuses it with `EINVAL` still seals the code once more as `ReadExecute`, whose pads the code then
reports `Unenforced`. No row is writable and executable (a `static_assert`).

**macOS needs `com.apple.security.cs.allow-jit` and nothing else**, on both architectures: arm64 maps `MAP_JIT`
and toggles per thread; x86-64, which has no toggle, maps `MAP_JIT` read-write and makes it read-execute with
`mprotect`. Both legs of the `macos-hardened-jit` job sign the test binary with the hardened runtime and
`allow-jit` alone and run the sealing and fault cases there. Code is always copied in, never mapped from a
file.

**Windows** seals with Control Flow Guard where the process enforces it (`ControlFlowGuardSealTable`): the
pages are committed executable with no valid call target first, stay so through the writable phase
(`PAGE_TARGETS_NO_UPDATE`), and then exactly the trampoline entry, 16-byte aligned, is marked a valid
call target. Arbitrary Code Guard must be off in a process that compiles (it forbids making pages
executable). The code is CET-compatible (`/CETCOMPAT`): a guard-page fault resumes at a return address the
shadow stack holds (below).

## Guard-page memories

`runtime::ReservedMemoryAllocator` serves the linear memories of a guard-page engine through the injected
`IVirtualMemory`. Each memory reserves, inaccessible, the larger of the layout's reservation and the
request's maximum in whole pages, then the layout's guard, the sum rounded up to the allocation
granularity (64 KiB on Windows). It commits the pages its bytes span with `protect(ReadWrite)` and commits
more in place on every grow, so its base never moves and `guardBytes()`, the reservation past the committed
pages, is at least the layout's guard at every size up to the maximum. A maximum whose reservation is no
u64, a refused reservation and a refused commit are each `Refusal::HostMemory`, and a refused grow leaves the
memory as it was. Because `mprotect` may change part of a range before it fails, a refused commit is undone
whole with `protect(None)`, which decommits by the platform row's `DecommitKind` (madvise, a `MAP_FIXED`
remap, or `VirtualFree`): no page past the committed ones stays accessible. The process ends if that undo is
refused too. Memory64 and custom-page memories, which rely on no guard, are reserved by the same rule.
So an unbounded memory64 under a raised `StoreLimits::maxMemoryBytes` reserves that much in guard mode,
and is refused with `HostMemory` where the system cannot reserve it, though explicit mode would run it.

## Bounds strategies and layouts

Every memory access of the compiled engine takes one bounds strategy, decided per access as pure data
(`runtime::StrategyTable`) shared by the compiler and the store: the first rule that holds, generated:

<!-- bounds-strategies:begin -->
| Rule, first that holds | Strategy | Relies on the memory for |
|---|---|---|
| `ExplicitMode` | `Explicit` | nothing |
| `Memory64` | `Explicit` | nothing |
| `CustomPageSize` | `Explicit` | nothing |
| `BeyondTheGuard` | `Explicit` | nothing |
| `ContainedTearingStore` | `Contained` | the guard and the reach |
| `TearingStore` | `Explicit` | nothing |
| `WholeIndexRange` | `Elided` | the guard and the reach |
| `FoldedOffset` | `IndexOnly` | the guard |

`MaximumGuardBytes`: 2 GiB (2147483648 bytes).
<!-- bounds-strategies:end -->

`Explicit` checks the access in code, as explicit mode does everywhere. `IndexOnly` checks the index and
leaves the constant offset to the guard; it clamps the **whole** address (`base + index + offset`) under
misspeculation and accesses it with no displacement, the Spectre posture of Wasmtime's dynamic heaps.
`Elided` checks nothing: the reservation plus the guard covers every 32-bit index and offset. A memory64 or
custom-page memory is always explicit, and so is an access whose offset ends past the guard. On arm64 a store
wider than a byte may write its low bytes before it faults (`StoreFaultAtomicity::MayTear`), so it is
checked explicitly, and a store past the end traps before it writes any byte. Where the layout contains every
address the store can form (`ContainedTearingStore`: a 32-bit index whose `WholeIndexRange` holds, the
offset and size within the guard; Wasmtime parity, never a capped reservation), its check is `Contained`:
it compares and traps but does not clamp, since the clamp exists to stop a misspeculated **load** from
reading outside the sandbox, and the reservation plus the guard already holds every address it can form.
Elsewhere it keeps the clamp (`TearingStore`). x86-64's stores fault before they write, so they take the
guard strategies and are never checked under guard pages at all: dropping the store's clamp keeps the two
targets consistent, arm64 merely keeping the compare. The guard is at most `MaximumGuardBytes` so that every offset folded
into an x86-64 address stays a positive signed 32-bit displacement.

The published layouts (`runtime::MemoryLayoutTable`), generated:

<!-- memory-layouts:begin -->
| Layout | Reservation | Guard |
|---|---|---|
| `wasmtime-parity` | 4 GiB | 32 MiB |
| `capped` | the memory cap, in whole pages | 32 MiB |
<!-- memory-layouts:end -->

`wasmtime-parity` is Wasmtime's own default, so the comparison with it is like for like; it costs 4 GiB plus
32 MiB of address space per memory, which a 64-bit Linux, macOS or Windows process has plenty of (47 bits,
about 30'000 such memories). `capped` reserves only the memory cap and is for any process under an
address-space cap, FreeBSD's in particular: Contour's helper there runs under `RLIMIT_AS` = 2 × its data limit
+ 256 MiB, which cannot hold even one 4 GiB reservation. **Fit with Contour's helper limits.** Linux's
`RLIMIT_DATA` (1 GiB in the helper) counts private writable mappings, not the inaccessible reservations, so
only committed pages count against it; Windows' job `ProcessMemoryLimit` counts commit, not `MEM_RESERVE`;
macOS has no cap. So both rows fit everywhere they are meant for, and `capped` is the one row for FreeBSD.

## Fault handling

Guard mode installs one process-wide fault handler, `execution::FaultHandler::install()`, which the
embedder owns and every guard-mode engine shares. It intercepts these signals, generated from
`FaultSignalTable`:

<!-- fault-signals:begin -->
| System | Signals | sigaction flags | SA_RESETHAND read back |
|---|---|---|---|
| Linux | 11 | 0x48000004 | Reported |
| macOS | 11, 10 | 0x51 | Hidden |
| FreeBSD | 11, 10 | 0x51 | Reported |
| Windows | none (vectored exceptions) | none | none |
<!-- fault-signals:end -->

The flags are `SA_SIGINFO | SA_ONSTACK | SA_NODEFER`: the handler gets the context, runs on the thread's
alternate stack, and a previous handler it chains to may leave by `longjmp` without the signal staying
blocked. Linux takes `SIGSEGV` alone, because its `SIGBUS` also reports hardware memory errors and truncated
shared mappings, which must never become a guest's trap. A (signal, code) is a fault the handler classifies
only where `FaultCodeTable` names it, generated:

<!-- fault-codes:begin -->
| System | Signal or exception | Code | Kind |
|---|---|---|---|
| Linux | 11 | 1 | `AccessViolation` |
| Linux | 11 | 2 | `AccessViolation` |
| macOS | 11 | 1 | `AccessViolation` |
| macOS | 11 | 2 | `AccessViolation` |
| macOS | 10 | 1 | `BusError` |
| macOS | 10 | 2 | `BusError` |
| FreeBSD | 11 | 1 | `AccessViolation` |
| FreeBSD | 11 | 2 | `AccessViolation` |
| FreeBSD | 10 | 12 | `BusError` |
| Windows | 0xc0000005 | 0 | `AccessViolation` |
| Windows | 0xc0000005 | 1 | `AccessViolation` |
<!-- fault-codes:end -->

Windows' second column is `EXCEPTION_ACCESS_VIOLATION` and the code its `ExceptionInformation[0]` (read 0,
write 1); an execute violation and `EXCEPTION_IN_PAGE_ERROR` are not the handler's. A signal another process
or thread sent (`si_code` in `SentCodeTable`'s ranges) is never a guest's fault.

A fault at a registered fault site of guard-page code becomes the trap the explicit check would have raised.
Every other fault is chained to whatever was installed before, by `ChainActionTable`, generated:

<!-- chain-actions:begin -->
| Previous disposition | Raised by | Chaining |
|---|---|---|
| SIG_DFL | the kernel | `RestoreDefaultAndReraise` |
| SIG_DFL | sent | `RestoreDefaultAndReraise` |
| SIG_IGN | the kernel | `RestoreDefaultAndReraise` |
| SIG_IGN | sent | `ReturnIgnored` |
| sa_handler | the kernel | `CallPlainHandler` |
| sa_handler | sent | `CallPlainHandler` |
| sa_sigaction | the kernel | `CallSigInfoHandler` |
| sa_sigaction | sent | `CallSigInfoHandler` |
<!-- chain-actions:end -->

A handler is called with its own `sa_mask` applied, and the mask restored after. `SIG_DFL` restores the
default and raises the signal again on the thread (`tgkill` on its own process), so the process dies of the
signal it would have died of without Isoline. Uninstalling restores the previous disposition only where
Isoline's is still installed; otherwise the interception stays in place, passing every fault through, so a
handler that chained to Isoline's is never cut off.

**The registry is async-signal-safe.** The handler finds the faulting code in `execution::CodeRegistry`,
a table of fixed capacity (`FaultHandlerConfig::maxCodeRegions`) allocated when the handler is installed.
Writers (a module sealed or destroyed) serialize on a mutex; the handler takes no lock and allocates nothing.
Each slot is a seqlock of atomics: the handler reads its sequence, the fields, the sequence again, and takes
the fields only from two equal even reads, at most `MaximumSlotReads` times; a slot still torn after that is
skipped and the search goes on. Skipping is safe because a torn slot belongs to a module being loaded or
destroyed, and no thread runs either: a module is registered before any executor can run it, and no thread
runs it once its removal starts. The handler writes only trivially copyable fields of the faulting thread's
`ExecutionState`, found through the pinned register in the faulting context, so no `thread_local` is read
in the signal handler. Every registration holds a `std::shared_ptr` to the handler, so the handler outlives
every module registered with it, and its destructor waits until no fault on any thread is inside it.

## Sandboxes

P7 asks for no new system call. What Contour's seccomp rows for the `Compiled` engine must allow, on Linux,
guard mode included:

- `mmap` without `PROT_EXEC`, ever: code is reserved inaccessible and mapped read-write, never executable.
- `mprotect` to read-write, read-execute and `PROT_NONE`, and never to writable and executable. `PROT_BTI`
  joins `PROT_READ | PROT_EXEC` on arm64; a filter that masks only `PROT_WRITE | PROT_EXEC` admits it.
- `madvise(MADV_DONTNEED)`, to decommit a reserved memory's pages.
- `rt_sigaction` and `rt_sigprocmask` (installing the handler, chaining with a previous handler's mask), and
  `rt_sigreturn`, the return from every handled fault.
- `tgkill` on its own process only: chaining to `SIG_DFL` raises the signal again on the faulting thread.
- `sigaltstack`, in `Engine::prepareThread()`, which a thread calls before the sandbox locks down.
- `membarrier` on AArch64 (`MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE`), registered when the instruction
  cache is built, before the lock-down, and issued at every seal.

No thread is created and no file is mapped executable.

## Instruction-cache synchronization

`IInstructionCache` is the one seam through which code that was just written becomes executable by every
thread. `InstructionCacheTable` (`InstructionCache.hpp`) names each row's steps:

| Kind | Invalidation | Other threads | Calling thread |
|---|---|---|---|
| `Coherent` (x86-64) | none | none | none |
| `LinuxArm64` | `__builtin___clear_cache` | `membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE)` | `isb` |
| `FreeBSDArm64` | `__builtin___clear_cache` | none (FreeBSD has no such command) | `isb` |
| `MacOSArm64` | `sys_icache_invalidate` | none | `isb` |
| `WindowsArm64` | `FlushInstructionCache` (documented to cover every processor) | none | `isb` |

Linux arm64 registers `SYNC_CORE` once per cache, when the cache is built, which is before any sandbox
lock-down. Every refusal is an error value carrying the system's code: a registration refused with
`ENOSYS`, `EINVAL` (no `SYNC_CORE` on this kernel) or `EPERM` (a sandbox), a synchronization refused, or an
invalidation refused (`FlushInstructionCache` can fail). None of them is ever taken for success.

**x86-64 does nothing (`Coherent`).** Instruction fetch on x86-64 is coherent with stores, so a write is
visible to the instruction fetch of every processor without a flush. The architecture asks the processor
that runs cross-modified code to execute a serializing instruction first. Isoline does not issue one: no
generated code is ever modified while it may run. Code is sealed by `mprotect`/`VirtualProtect` from
read-write to read-execute before any thread may run it, and the operating system's TLB shootdown for that
change interrupts every other processor running the process. Returning from that interrupt serializes. This
is the same reliance Wasmtime and V8 have on x86-64.

**Valgrind.** Valgrind 3.22.0 on arm64 (`ubuntu-24.04-arm`) passes `membarrier`'s `SYNC_CORE` commands
through to the kernel. `InstructionCache.sealedOnOneThreadRunsOnEight` passes under
`valgrind --tool=callgrind` (the `linux-arm64-clang` CI job), so a callgrind run can execute compiled code
on arm64.

## Unwind tables

Windows is the one system whose unwinders need a table for generated code: every other row walks the
frame-pointer chain. `compiler::encodeWindowsUnwindInfo` turns each `FrameDescription` and its records into
`RUNTIME_FUNCTION` entries and unwind blobs, which `RtlAddFunctionTable` registers. On arm64 the blob is a
full `.xdata` record, never packed `.pdata`, with these properties:

- **Prologue only, no epilogue scopes.** A `FrameDescription` records the prologue, so every `.xdata`
  record has Epilog Count 0. An unwind that starts at a call, a fault in the body or an exception is exact.
  An asynchronous one that stops *inside an epilogue* is not: a debugger that breaks there, or a sampling
  profiler whose sample lands there, sees a wrong caller frame, because the unwinder replays the whole
  prologue over a frame that is already half undone. Exact epilogue unwinding needs epilogue records,
  which P6's prologue and epilogue emitter owns.
- **`sp` never moves in the body.** The codes describe the frame as the prologue leaves it. A push, a
  dynamic allocation or any other change of `sp` between the prologue and the epilogue would make every
  unwind from there wrong.
- **Stack probes go through a call.** A frame of a page (4 KiB) or more touches each page, top down, before
  it moves `sp`, so that no store skips Windows' guard page. The prologue does it as Microsoft's own
  compilers do, with `mov x15, #bytes / 16; bl <probe>` before the `sub sp`: two instructions the codes
  describe as `nop`s. An inline probe loop in the prologue cannot be described.
- **Frames past 2^18 instructions are split.** An `.xdata` header counts at most 2^18 − 1 instructions, so a
  longer range takes one entry per fragment: the first holds the prologue, each later one starts with
  `end_c` and the same codes as a phantom prologue.
- **Signed return addresses.** A frame that signs its return address has a `SignReturnAddress` record
  exactly when its `FrameDescription::signing` says so, and the encoder refuses a mismatch. The record
  becomes `pac_sign_lr`, after which the unwinder strips the reloaded `lr` with `xpaclri`. That works for
  either key. Windows signs with key B (`pacibsp`/`autibsp`, `ReturnAddressSigning::KeyBSpModifier`),
  which is what Microsoft documents for `pac_sign_lr`. Every frame-pointer walker on the other systems
  strips the saved `lr` the same way before it uses it.

## Shadow stacks and landing pads

A trap leaves generated code through the trampoline's trap exit, which resets the stack pointer past every
generated frame. On a shadow stack (Intel CET on x86-64, Arm GCS on arm64) the return addresses of those
frames are still on it, and the trampoline's own `ret` would then not match. That ends the process. So the
trampoline reads the shadow-stack pointer once, after its frame is built and before it calls the adapter,
into its frame's lowest word, the slot `ExecutionState::entryStackPointer` points at. The trap exit, once it
has reset the stack pointer, reads the slot. When the slot is not zero it pops the shadow stack back to it,
before the restores and the `ret`. There is no per-invocation state outside that frame, so a nested
invocation's trap exit pops back to its own entry and the outer one to its own.

**A fault resumes at a return, not a jump.** A guard-page fault becomes a trap in the fault handler, which
writes the trap into `ExecutionState::pending` and resumes the thread. It resumes at
`ExecutionState::faultResume`: the return site of the trampoline's call of the adapter, which the trampoline
records at every entry (and the executor restores around a nested one, with `entryStackPointer`). That site
checks `pending` and, with a trap pending, jumps to the trap exit; a normal return finds none pending, as
every entry begins with none. The address is a return address the shadow stack holds, and that is the
point: under enforced Windows CET, `NtContinue` validates the new instruction pointer. Its check admits a
target found on the shadow stack, searching from the context's shadow-stack pointer towards its base, and
pops past it; a target that is not there it refuses with a fail-fast (`0xC0000409`), and generated code,
which is in no image, has no EH-continuation table to be found in. Resuming at a return keeps strict mode
enforced: no policy is relaxed (`SetContextIpValidationRelaxedMode`), no dynamic range is declared, and
`SetProcessDynamicEHContinuationTargets` (refused in process under `CetDynamicApisOutOfProcOnly`) is not
needed. The record is per state, not per module: a guest calls another instance's functions directly, so the
code that faults need not be the module whose trampoline is on the stack. Linux restores the shadow-stack
pointer through `sigreturn` instead, and admits any instruction pointer; the trap exit's unwind covers both,
as it pops from wherever the shadow stack is back to the saved pointer.

`compiler::machine::ShadowStackTable` holds one row per architecture, with the sequences as text that the
shape tests (`ShadowStack_test`) read the emitted code against:

| Architecture | Kind | Save | Unwind |
|---|---|---|---|
| x86-64 | `IntelCet` | `xor eax, eax; rdsspq rax; mov [rsp], rax` | `xor ecx, ecx; rdsspq rcx`, nothing more for a 0 `rcx`; (saved − rcx) / 8 entries popped by `incsspq`, at most 255 each |
| arm64 | `ArmGcs` | `chkfeat x16`; `mrs x17, gcspr_el0` where GCS is on, else 0; `str x17, [sp]` | `chkfeat x16` again, nothing more where GCS is off now; `gcspopm` until `gcspr_el0` reaches the saved pointer |

Where shadow stacks are off, the read is a no-op (`rdsspq` and `chkfeat` are hint-space instructions), the
slot holds 0 and the unwind is skipped. That matters, because `incsspq` faults where shadow stacks are off.
Shadow stacks can also go off between the save and the trap: glibc's permissive mode turns them off on a
`dlopen` of an unmarked object, which a host call may do. The slot then holds a pointer, but `rdsspq` leaves
`rcx` as it was, so the unwind clears `rcx` before the read and stops on a 0 pointer.

arm64's row also carries both sequences encoded (`ArmGcsSaveCode`, `ArmGcsUnwindCode`), one instruction word
per line of text, which the arm64 backend emits as they are. The encoding oracle holds the words to the text:
`isoline_arm64_samples` prints them with each branch's label resolved to its distance, and
`scripts/check-encodings.py --architecture arm64-sequences` has llvm-mc (`+gcs`) read them back
(`encoding-oracle.arm64-sequences`, label `oracle`; `tests/encoding/arm64-sequences.golden` is the cached
agreement the unit tests check offline). Until the backend emits them, `execution/testing/ShadowStackCode.hpp` runs them as a
trampoline and its trap exit would, 40 frames deep.

**Landing pads.** Every address reached indirectly starts with `endbr64`: the trampoline (the host calls it
through a pointer), the trap exit (so that an indirect jump may enter it), each adapter (the trampoline calls it
through a register) and each function (`call_indirect` targets). Where IBT is off, `endbr64` is a 4-byte
`nop`. One rule keeps the code the same on every x86-64 system. A `br_table` jumps through its table with
`notrack jmp`, as GCC's `-fcf-protection` switch tables do, so its targets carry no pad. No shipping
operating system enforces user-mode IBT, so the pads are proved by shape tests only.

**The proof: probe first, then require.** `platform::IShadowStackStatus` answers whether the runner can
enforce shadow stacks (processor, kernel and, on Linux, the C library) and whether this process runs on one.
An interface that answers is not enough, so each requirement is decided from every observation of it
(`ShadowStackEvidenceTable`):

| Requirement | Linux x86-64 | Linux arm64 | Windows x64 |
|---|---|---|---|
| Processor | CPUID's CET_SS | `AT_HWCAP`'s `HWCAP_GCS` | CPUID's CET_SS |
| Kernel | `arch_prctl(ARCH_SHSTK_STATUS)` answers, **and** `/proc/cpuinfo` lists `user_shstk` (the kernel clears it where XSAVES lacks CET_U, as in some VMs, and under `nousershstk`, while the query still answers) | `prctl(PR_GET_SHADOW_STACK_STATUS)` answers (Linux 6.13, `CONFIG_ARM64_GCS`), **and** `HWCAP_GCS` | the user shadow-stack policy query answers, **and** `IsUserCetAvailableInEnvironment` says user CET is on |
| Library | glibc 2.39 or later, **and** libc and the dynamic loader marked SHSTK (a glibc built with `--enable-cet`) | glibc 2.41 or later, **and** libc and the dynamic loader marked GCS (`GNU_PROPERTY_AARCH64_FEATURE_1_GCS`) | none |

On arm64 the kernel sets `HWCAP_GCS` only where the processor has FEAT_GCS and it gives user space a GCS, so
one bit stands for both. Linux arm64's readings are decided by `platform::gcsStatusOf()`, which every host's
tests drive with any combination; the process runs on GCS where the status has `PR_SHADOW_STACK_ENABLE`.

A process that runs on a shadow stack meets every requirement, whatever an observation missed.

**The installed package is control-flow marked.** On Linux, wherever the toolchain delivers it, every object
Isoline builds carries its architecture's features in its `.note.gnu.property` (`ISOLINE_CONTROL_FLOW_MARKING`,
on by default): IBT and SHSTK on x86-64 (`-fcf-protection=full`), BTI and PAC on arm64
(`-mbranch-protection=standard`, which also asks GCS; the note keeps GCS where every input has it, and no
shipping glibc's `crtbeginS.o` does yet, so GCS is not required). The loader runs a process on a shadow stack
only where every object is marked, and maps a library's code `PROT_BTI` only where it is marked, so an unmarked
library would silently strip a consumer's shadow stack or landing pads. A consumer that links unmarked objects
loses nothing it had. The `install-control-flow-marked` test installs the package and reads every installed
object's note with `readelf -n`. The rows live in `cmake/IsolineControlFlowNotes.cmake`.

A shared library's note is the AND of all its inputs, the toolchain's own among them (`crti.o`, `crtn.o`,
`crtbeginS.o`, libgcc). Taking the flag is therefore not enough: configure links a one-function
shared library and reads its note. Where it comes out unmarked, marking is off, and configure says so
(`X86Cet marking off, unmarked by toolchain: …`, naming the inputs `-z cet-report` or `-z bti-report` reports).
`install-control-flow-marked`
is then a skip with the same reason, and `ISOLINE_SHADOW_STACK` refuses to configure. Debian's glibc ships
`crti.o` and `crtn.o` without the note, so the `gcc:15.2.0` image behind the GCC modules lane is such a
toolchain. The `control-flow-note-reader` test holds the note reader to a library compiled unmarked (`-fcf-protection=none`,
`-mbranch-protection=none`),
which it must name unmarked.

A build with `ISOLINE_SHADOW_STACK` (the `clang-cet` preset: `-fcf-protection=full`, an unmarked
input refused at link; `/CETCOMPAT` on Windows) registers two ctests:

- `platform.shadowStackEnforceable` passes where the runner can enforce. Where it cannot, it is a visible
  skip, and its reason is printed and shown in the CI job's summary.
- `platform.shadowStackEnforced` fails where the runner can enforce but the tests ran without a shadow
  stack.

The `[shadow-stack]` cases run where the process runs on a shadow stack. They fail where the build asks for
shadow stacks and the runner could give them but did not. They skip, with the reason, everywhere else. The
development box (`user_shstk`, glibc 2.43) enforces CET locally with `GLIBC_TUNABLES=glibc.cpu.hwcaps=SHSTK`,
which the `clang-cet` test preset sets. glibc leaves CET inactive by default since 2.39:
`glibc.cpu.x86_shstk=on` alone does not turn the shadow stack on, `glibc.cpu.hwcaps=SHSTK` does, for a binary
marked throughout.

- **Linux** restores the shadow-stack pointer through `sigreturn`, the fault's own, so a fault handler's
  redirect to the return site lands with the generated frames' entries still on it, which the trap exit pops.
  `ShadowStack.faultTrapUnwindsTheShadowStack` traps by a guard-page fault 200 and 300 frames deep, beside
  the jump exits of the other cases.
- **Windows** resumes through `NtContinue`, whose context-IP validation admits the return site because the
  shadow stack holds it (above), and pops past it. Generated code is not declared CET-compatible:
  `SetProcessDynamicEnforcedCetCompatibleRanges` is not called. Windows CET has no local fallback; only
  `windows-cfg-cet` runs it, and only where the runner enforces it. The hand-encoded faulting code of the
  platform tests (`platform/testing/FaultingCode.hpp`) resumes the same way on x86-64: each function calls
  its faulting body, and a fault resumes at the call's return site, which pops the shadow stack back to the
  entry's own pointer as the trap exit does.
- **GCS** has no local hardware, and qemu does not stand in for the kernel's enforcement. It is checked only
  where an arm64 runner enforces it: the `linux-arm64-clang` job asks `isoline_shadow_stack_enforcement
  enforceable` without the tunable (under `glibc.cpu.aarch64_gcs=1` glibc refuses to start a binary not marked
  for GCS at all, which is the next step's failure to report), and where the runner can, requires `enforced`
  and runs the `[gcs]` cases (`ShadowStack.gcsUnwindBalances`) under `GLIBC_TUNABLES=glibc.cpu.aarch64_gcs=1`;
  today's hosted arm64 runners (no FEAT_GCS, glibc 2.39) show the visible skip. That `enforced` call is the
  whole "require" half on arm64: `ISOLINE_SHADOW_STACK` is an x86-64 build option, so an arm64 build never
  asks for shadow stacks and its `[gcs]` cases can only run or skip, never fail on a runner that could
  enforce. Where GCS is off, `ShadowStack.gcsSaveIsAHintWithoutGcs` runs on every
  arm64 host, qemu's `cortex-a53` included: the slot holds 0 and the unwind is skipped. **C++ exceptions need
  a GCS-aware unwinder:** a thrown exception's unwind returns past the frames it leaves, which the guarded
  control stack does not hold, unless the unwinder pops it as it goes; libgcc's does from GCC 15 on. Under
  enforcement with an older `libgcc_s` (Ubuntu 24.04's GCC 14, the hosted runners'), the first exception
  thrown across a frame crashes the process, Catch2's own assertion and skip exceptions included. So the
  qemu step runs its GCS cases in Fedora 44's container, whose GCC 16 `libgcc_s` is GCS-aware, and an
  embedder that enables GCS runs against such a `libgcc_s`.

## Fibers

`isoline::fiber` (`src/isoline/fiber/`, P12 D3 to D5 and D7 of
[the design](design/p12-component-model-async.md)) runs code on stacks of its own: a `Fiber` runs its entry on
its first `resume()`, `suspend()`s back to whoever resumed it, and finishes when its entry returns.

**Backends.** One `IFiberBackend` seam, a backend per row of `FiberBackendTable` (`FiberBackend.hpp`). The
configure picks the default by `cmake/IsolineFiberBackend.cmake`'s rows, from the compiler's target
architecture, operating system and front end, and writes it into `FiberBackendChoice.hpp` as
`hostFiberBackend()`, with `compiledFiberBackends()` (the host's first, `None` always among them).
`Fiber::create()` takes the host's by default, or an injected one (`backendOf()`); `fiber-backend-selftest`
drives the decision row by row.

| Backend | Where it is the default | What it keeps |
|---|---|---|
| `Switch` | Linux, macOS, FreeBSD on x86-64 and arm64 | System V: rbx, rbp, r12 to r15, rsp; AAPCS64: x19 to x30, d8 to d15, sp; the CET shadow stack or the GCS |
| `WindowsFiber` | Windows on every architecture | the OS's `CreateFiberEx`/`SwitchToFiber`: the TIB's stack bounds, the SEH chain, CET; the FP environment carried across it |
| `UContext` | Linux and FreeBSD on every other architecture (s390x, ...); compiled beside `Switch` there too, unless the C library lacks it, as musl does | `makecontext`/`swapcontext`: a signal-mask system call per switch; the FP environment carried across it |
| `None` | every target the rows above do not name | nothing: `Fiber::create()` refuses with `FiberError::Unsupported` |

A row that hands the `Switch` assembly to a Windows target is refused at configure: it keeps no TIB, SEH chain
or stack bounds. **No FP control state is switched** (MXCSR, the x87 control word, FPCR): the FP environment is
the thread's, which the host entry pins, and saving the whole MXCSR would roll back the sticky flags another
fiber raised. Where the OS or the C library saves it per fiber anyway (`SwitchToFiber` with
`FIBER_FLAG_FLOAT_SWITCH`, `swapcontext`), the backend carries the environment across the switch, so that the
switch still leaves it alone. `Fiber.leavesFpControlStateAlone` holds every backend to that.

**WindowsFiber** (`FiberWindows.cpp`). The OS places the stack (`StackPlacement::System`, the row's
`stackPlacement` column, which configures `SystemFiberStackAllocator`): `CreateFiberEx` reserves the usable
size asked for, rounded by the OS, with its own guard page, and keeps the TIB's stack bounds, the SEH chain,
`DeallocationStack` and the CET shadow stack consistent across `SwitchToFiber`. It passes
`FIBER_FLAG_FLOAT_SWITCH`, as Wasmtime does, so the OS saves and loads the FP state (MXCSR and the x87 control
word on x86-64) with each fiber's context; the switcher therefore carries the whole FP environment across each
switch as UContext does (`fegetenv` before, `fesetenv` after, and at the fiber's first frame), and the switch
leaves it alone whatever the OS saves (`Fiber.windowsCarriesTheFpEnvironment`; wine ignores the flag, so only a
real Windows run decides it). A thread that is no fiber is **converted on demand**: the
first switch in from it calls `ConvertThreadToFiber`, and `ConvertFiberToThread` when the fiber switches back,
so the caller's thread is left a thread (`Fiber.windowsThreadIsLeftAThread`); `DeleteFiber` runs on a
converted thread too, as Wasmtime's does, so that the fiber-local storage destructors see a fiber; a refused
conversion is a failed precondition, as Wasmtime asserts it. A fiber's
`runsTheCaller()` is `GetCurrentFiber()`. The callee-saved probe (`testing/CalleeSavedProbeX86_64.asm`, MASM)
covers the Win64 nonvolatile registers, xmm6 to xmm15 included.

**UContext** (`FiberUContext.cpp`). `getcontext`, `makecontext` (the switcher's address passed as two 32-bit
`int` halves) and `swapcontext`, on an Isoline-placed stack. Each switch sets the signal mask, a system call.
`swapcontext` also restores the FP environment it saved when the side switched out, which would undo what the
other side did meanwhile, so the switcher carries the whole environment instead (`fegetenv` before the switch,
`fesetenv` after): each side sees the raised flags and control modes the other left with
(`Fiber.ucontextKeepsRaisedFlags`, `Fiber.leavesFpControlStateAlone`). **The fiber's last switch is its
own**, `Fiber::run`'s `switchOutForGood()` through `switchOut()`, as on every backend: the trampoline never
returns from `main`, so the context has no `uc_link`, and a return would be a failed precondition
(`Fiber.ucontextFinishesWithItsLastSwitchOut`). No link releases anything the C library's `makecontext` set
up for the context (glibc's shadow stack, where the process runs on one), so lifting the refusal below would
take more than the refusal itself. **It is refused while the process runs on a shadow stack**: the C
library's contexts do not switch the fiber's, so the row's `underShadowStack` column is `Refused` and
`Fiber::create()` answers `Unsupported` for a stack that carries one; its test rows skip with that reason.

**Stacks.** A fiber stack (`FiberStack.hpp`) is one reservation through the injected
`platform::IVirtualMemory`: `FiberGuardBytes` (64 KiB) of guard region below, inaccessible, and the usable
stack above, rounded up to the page size and made `ReadWrite`, which the OS commits as it is touched; the
whole rounded up to the allocation granularity. 64 KiB is more than the largest host frame (lift and lower's
~10 KiB scratch frame), so no frame steps over the guard and a host-frame overflow faults on it, on the
alternate signal stack (`Fiber.overflowFaultsOnTheGuardPage`). A refused reservation is
`FiberError::OutOfAddressSpace`, a refused commit `CommitRefused` (the reservation released), and the tests
inject both through `RecordingVirtualMemory`. `StackPlacement::System` marks a stack the OS places
(`WindowsFiber`), of which only the size is known.

**Shadow stacks.** Where the process runs on one (`IShadowStackStatus::enforcement()`), each fiber stack gets
its own from the injected `IShadowStackAllocator`: on Linux `map_shadow_stack(2)` with
`SHADOW_STACK_SET_TOKEN`, which puts a restore token (x86-64) or a cap token (arm64) in its top 8 bytes. It is
**as large as the usable stack**, page-rounded, as the kernel sizes a thread's: every frame pushes at least the
8 bytes of its return address on it, and a signal frame lands on it too. A refused map is
`ShadowStackUnavailable`.

- **x86-64 (CET).** The switch saves the callee-saved registers on the stack it leaves and its stack pointer,
  then reads the shadow-stack pointer with `rdsspq`, a NOP that leaves 0 without a shadow stack, which skips
  the rest. With one, `rstorssp` consumes the restore token 8 bytes below the target's saved SSP (a fresh
  stack's SSP is its top), and `saveprevssp` leaves a restore token below the SSP it left, which it saves for
  the switch back. A suspended execution's shadow stack ends in the return address of its call into the
  switch, which the switch's `ret` consumes.
- **arm64 (GCS).** `chkfeat x16` clears bit 0 of x16 where GCS is enabled, and is a NOP elsewhere. With GCS,
  `gcsss1` takes the target's cap token (a fresh stack's is at its top − 8) and marks it in progress, and
  `gcsss2` leaves a valid cap token on the stack it left and returns its address, which it saves. The link
  register is saved raw and the switch returns with a plain `ret`; the switch routines begin with `bti c`, as
  the backend seam reaches them through `blr`. x18 is never touched.
- **First entry without a `ret`.** A fresh fiber's shadow stack holds no return address, so it is never
  entered by a `ret`: `isolineFiberStart` switches to it and reaches the start routine, `isolineFiberEntry`,
  by an indirect jump (`jmp *%rax`) or `br x16`, which `endbr64` or `bti c` admits; the start routine calls
  `isolineFiberMain`, which pushes the first return address, and never returns. Its return address is
  undefined in its unwind information, so an unwinder stops at the fiber's bottom.
- **The ELF objects** carry the GNU property note: x86-64 IBT and SHSTK, arm64 BTI, PAC and GCS.

`Fiber.switchesShadowStacks` and `Fiber.pooledStackReusedUnderShadowStacks` (`[shadow-stack]`) run under the
`clang-cet` preset, CI's Linux arm64 GCS step and its Windows `/CETCOMPAT` job. The backend's row says who keeps
the fibers' shadow stacks (`underShadowStack`): `SwitchedByBackend` (switch), whose stacks carry the region
Isoline mapped and the cases check the shadow-stack pointer within it, inside the fiber, and outside it, in the
resumer; or `SwitchedByOs` (windows-fiber: `SwitchToFiber` switches the shadow stack the OS keeps), whose stacks
carry none, the cases requiring that and running every switch under the shadow stack all the same.

**The pool.** `PooledFiberStackAllocator` keeps released stacks for reuse in front of another allocator
(`FiberPoolConfig`: capacity 16, resident limit 4). An allocation takes the most recently released stack of
exactly the size asked for (its usable size rounded to the page size), otherwise goes upstream; a release past
the capacity goes upstream. A stack pooled beyond the resident limit is decommitted first (`protect(None)` then
`protect(ReadWrite)`): a stack's committed pages are its high-water mark. **A reused stack gets a fresh shadow
stack** (`FiberStack::renewShadowStack()`: the old one unmapped, a new one mapped), since its last fiber's
first entry consumed the old token; a refused renewal hands the stack upstream and returns the error. Pooled
stacks are never zeroed: no guest sees them.

**Sanitizer hooks** (`FiberSanitizer.hpp`, one file per `ISOLINE_SANITIZE`). AddressSanitizer: the resumer
announces the fiber's stack with `__sanitizer_start_switch_fiber` before switching in and restores its fake
stack with `__sanitizer_finish_switch_fiber` after; the fiber records its resumer's stack on every arrival and
announces it before switching out, passing no fake-stack slot on its final switch, which frees its fake stack. A
fiber's final switch is its own (`Fiber::switchOutForGood()`), never a return into the backend, so that no frame
runs after the hooks were told it left. ThreadSanitizer's hooks are not instrumented themselves, so that none
records its return on the other context's call stack.
ThreadSanitizer: `__tsan_create_fiber` with the fiber, `__tsan_get_current_fiber` and `__tsan_switch_to_fiber`
before a resume, `__tsan_switch_to_fiber` back to the resumer before a suspend, `__tsan_destroy_fiber` when the
fiber goes. `Fiber.exceptionsStayInsideTheFiber` proves the ASan hooks, and `Fiber.resumesOnAnotherThread` the
TSan ones across threads.

**Nothing thread-affine across a switch (D7).** A fiber may resume on another OS thread, and the compiler may
cache a thread-local address across any call. So the library has no `thread_local`, and the switch sites are a
few functions marked `ISOLINE_FIBER_SWITCH_SITE` (never inlined): `Fiber::switchIntoFiber()`,
`Fiber::switchOutOfFiber()`, `Fiber::switchOutForGood()`, the Switch backend's `switchIn()`, `switchOut()` and `isolineFiberMain`, the UContext switcher's `switchIn()` and `switchOut()`, and the WindowsFiber switcher's `switchIn()`, `switchOut()` and `fiberProc`. No
`errno` is read after their switch and no `JitWriteScope` is alive in them. A call of `suspend()` or `resume()` is a
switch too: code that suspends or resumes a fiber is a listed site of its own, under the same rules. `scripts/check-thread-local.py`
(the lint `check-thread-local`) enforces all of it. The hazard is real: `std::this_thread::get_id()` is glibc's
`pthread_self()`, declared `const`, and the first `-O2` build of `Fiber.resumesOnAnotherThread` reused the id it
read before a `suspend()` after it, on another thread; the test now reads it through a volatile function pointer.

**Cost.** `isoline-benchmark-fiber-switch` (`benchmarks/FiberSwitch.cpp`) times round trips on the host backend
(10 M per run after 100 k of warm-up; `--iterations` changes it) and prints the median of five runs per row, as
`fiber-switch <backend> <row> <shadow stack> <ns>`. The `fiber` row is `Fiber::resume()` into a fiber that
`suspend()`s right back, with its checked preconditions and the build's sanitizer hooks: what a caller pays. The
`raw` row is the Switch backend's assembly alone, two `isolineFiberSwitch` calls ping-ponging between two stacks
(`SwitchFiberAbi.hpp`): the floor under the fiber row. `--row fiber|raw` runs one row alone, for a counter tool.
The shadow stack is the process's, so one binary gives both columns: glibc puts a CET build on the shadow stack
with `GLIBC_TUNABLES=glibc.cpu.hwcaps=SHSTK`.

Recipe: `cmake --preset clang-release -DISOLINE_BENCHMARKS=ON`, `cmake --build out/clang-release --target
isoline-benchmark-fiber-switch` (clang 22, -O3, `-fcf-protection=full`, no sanitizer), then
`taskset -c 2 out/clang-release/benchmarks/isoline-benchmark-fiber-switch`, with and without the tunable, seven
times each once the 1-minute load average is at most 12 with nothing else pinned to the core. Machine: i9-14900HX (Raptor Lake, CPU 2 a
P-core), Linux 7.2. The machine never got quiet (load 18 to 34 throughout, other builds sharing the cores), so
these are **loaded** figures, lower clocks included; the counters below are the steadier comparison.

| Row | Shadow stack | Before (65128797) | After | Cycles per round trip, before / after |
|---|---|---|---|---|
| `fiber` | none | 74 (62 to 79) | 30 (29 to 31) | 261¹ / 106 |
| `raw` | none | 24 (21 to 25) | 24 (22 to 26) | 83 / 83 |
| `fiber` | CET | 134 (125 to 143) | 103 | 490¹ / 347 |
| `raw` | CET | 88 (78 to 92) | 90 | 322 / 322 |

¹ Derived: the before binary had no `--row`, so the two rows were counted together and the raw row's count
taken off (a fiber-only count of the original code, before the raw row existed, read 218).
The after column is not the full recipe: six runs of the `fiber` row and single runs of the others, under the
same load, before the machine went to quiet mode; Task 10 re-measures on a quiet machine.

The switch returns into the other stack's call chain, so every `ret` above it mispredicts once per switch: the
counters (`BR_MISP_RETIRED.RET`) read 6 per fiber round trip before, 2 after, as for the raw row. Before, a
switch sat four calls deep (`Fiber::resume`, the switch site, the backend's switcher, the assembly) with the
no-sanitizer hooks out-of-line calls around it; now `resume()` and `suspend()` are inline, the hooks compile to
nothing without a sanitizer (`FiberSanitizerChoice.hpp`), and the switch site and the switcher tail-call the
assembly, so the caller's call into the switch site is the only return above the switch. What is left over the
raw row, some 20 cycles, is the checked preconditions (`runsTheCaller()` included: removing it changed no cycle
count), the virtual switcher's indirect jump and the `std::function` around the fiber's loop. Two mispredicted
returns per round trip are the floor of a switch that returns with `ret`; jumping instead would need a landing
pad at every return site under IBT and BTI. The shadow stack's `rstorssp` and `saveprevssp` cost some 120 cycles
per switch, in the assembly alone. The 9950X3D and M1 figures, against D20's 20 ns bar, are Task 10's; at this
i9's unloaded 5+ GHz, 106 cycles are about 20 ns.

## P6 obligations (what P6 must produce against P7's seams)

Each item names the P7 seam, the task that defines it, and the test P6 must pass. Published here, verbatim from the P7 plan.

1. **Instruction cache** (Tasks 1, 2). P6 has no instruction-cache files of its own; code memory calls `platform::IInstructionCache::synchronize`, and `CompiledExecutor::prepareInstance` calls `synchronizeThisThread()` (P7's). `CodeMemoryError::InstructionCacheSyncRefused` is P7's row. P6 emits only the trampoline's `isb` (after the landing pad, before the first branch into generated code) and keeps the arm64 CPU-feature probes.
2. **Frame description** (Tasks 4, 5). For every function, adapter and the trampoline: one `compiler::FrameDescription` and its `UnwindRecord`s in prologue order through `CodeBuffer::recordUnwind` / `recordFrame`, using the arm64 operations (`SaveFramePointerPair`, `SetFramePointer`, `SaveRegisterPair`, `SaveFloatPair`, `AllocateStack`, `SignReturnAddress`) and `ReturnAddressSigning` from its `OsHardeningRow`. P6's `FrameShape` (F6) is dropped; `CompiledCode::frames` replaces it. Epilogues canonical (`ldp`… `add sp`, `autiasp`, `ret`). Test: Task 5's `FrameDescription.arm64PrologueMatchesRecords` row run over P6's encoder output, and on `windows-11-arm` `UnwindExecuted.arm64CompiledFramesUnwind`, the system's unwinder walking P6-compiled frames (`$inner`, `$outer`, the adapter, the trampoline) by their registered tables, gated on `hostRuns(Arm64)` rather than on the engine (withheld there while MSVC's arm64 float row is portable), beside the hand-assembled probe's `UnwindExecuted.arm64*` cases.
3. **BTI landing pads** (Task 3). `bti c` (or `paciasp`) at every function entry, adapter and the trampoline; `bti j` at every `br_table` target; `SealRequest::branchTargets = BranchTargetEnforcement::ArmBti` on rows whose `OsHardeningRow` has `LandingPads::Bti`. P6's test-only `BtiCodeMemory` retires: `Arm64Hardening.landingPadsHoldUnderPlatformSealing` seals through `PlatformCodeMemory`.
4. **PAC flags** (Task 5). Signed frames record `SignReturnAddress` and `ReturnAddressSigning::KeyASpModifier` in their `FrameDescription`. POSIX registers no DWARF (Decisions "Unwind info"), so on Linux/FreeBSD the record is data only (hashed by P8, unencoded); Windows arm64 encodes it as `pac_sign_lr` when a row asks for signing (today none does).
5. **GCS** (Task 7). The trampoline and trap exit emit exactly `ShadowStackRow`'s arm64 sequences (save after the frame is built, into the trampoline's `SavedShadowStackPointer` slot; unwind with `gcspopm` before the restores). Test: Task 7's `ShadowStack.arm64TrampolineEmitsTheRow` run over P6's trampoline.
6. **Guard-mode rows P6 fills** (Tasks 8, 10, 11, 12): `TargetFaultRow` for arm64 = `{ StoreFaultAtomicity::MayTear, RegisterRoles { x28, x27, x29 } }`; the `IndexOnly` lowering clamps the **index** (owner decision 2026-12-02): `mov wA, wIdx` (zero-extends); `cmp xA, xBound`; `b.hs trap`; `csel xA, xA, xzr, lo`; `csdb`; access `[xBase, xA]` plus the offset (an `add` of the offset into a scratch base where the form takes no displacement), and `clampAddress` reuses the dominating `xA`; `Elided` uses `uxtw` and never the raw X register; `recordFaultSite` at the instruction carrying the memory operand, with the countdown location taken from `MemoryOperand::countdown` through `machine::memoryAccessFault()` (a physical register: `Register` and its number in the general file, which `IFaultContext::generalRegister` reads on arm64 as x0–x30; none: `ExecutionState`), as the x86-64 `Assembler::emit` does — the translation, verifier, selector field, liveness, allocator and assignment-checker parts are target-independent and already in place; the arm64 selector sets `countdown` from its `trapsStore` name in its `accessAt`, and the entry countdown it keeps in x15 is just the named value's register there; a `FrameSlot` location (frame-pointer-relative, the encoder converting `sp`-relative spills) only if the allocator gains `AllowsMemory` for the phantom use; folding through `machine::canFoldLoadAcross` only. Tests: P7's `Lowering.indexOnlyClampsTheIndex`, `FaultSites.*` and `FaultSites.faultingLoadsFoldOnlyAcrossPure` gain arm64 `GENERATE` rows.
7. **Call-target alignment** (Task 3): every `CompiledCode::callTargets` offset 16-byte aligned (`seal` `Require`s it; the Compiler pads before the trampoline). P6's `Arm64Target` publishes the trampoline entry as the only call target and never assumes an unpadded `trampolineOffset`.
8. **Spec rows**: if P6 lands second, it registers `spec.compiled-guard.*` for arm64.
9. **The fault resume site** (Task 6, fix round 2): the arm64 trampoline records `ExecutionState::faultResume` at every entry, as the return site of its call of the adapter (the executor restores it around a nested invocation, with `entryStackPointer`), and that site checks `pending` and takes the trap exit when a trap is pending. The fault handler resumes every guard-page fault there; without it every arm64 guard fault resumes at address 0 and the process crashes. Test: `Engine.nestedInvocationRestoresTheFaultResume` and the `[guardpages]` cases on arm64.
