# Platform layer

`src/isoline/platform/` (`isoline::platform`) reaches every operating-system resource through an
interface, and says per (operating system, architecture) which implementation a build has: one row of
`PlatformTable` (`PlatformTable.hpp`), and one CMake-selected file per seam (`cmake/IsolinePlatform.cmake`).
This page records the decisions the rows carry that the code alone does not explain.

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
`scripts/check-encodings.py --architecture arm64` has llvm-mc (`-mattr=+gcs`) read them back
(`encoding-oracle-arm64`, label `oracle`; `tests/encoding/arm64.golden` is the cached agreement the unit tests
check offline). Until the backend emits them, `execution/testing/ShadowStackCode.hpp` runs them as a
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

**The installed package is CET-marked.** On Linux x86-64, wherever the toolchain delivers it, every object
Isoline builds carries IBT and SHSTK in its `.note.gnu.property` (`ISOLINE_CET_MARKING`, on by default). The
loader runs a process on a shadow stack only where every object is marked, so an unmarked library would
silently strip a consumer's shadow stack. A consumer that links unmarked objects loses nothing it had. The
`install-cet-marked` test installs the package and reads every installed object's note with `readelf -n`.

A shared library's note is the AND of all its inputs, the toolchain's own among them (`crti.o`, `crtn.o`,
`crtbeginS.o`, libgcc). Taking `-fcf-protection=full` is therefore not enough: configure links a one-function
shared library and reads its note. Where it comes out unmarked, marking is off, and configure says so
(`CET marking off, unmarked by toolchain: …`, naming the inputs `-z cet-report` reports). `install-cet-marked`
is then a skip with the same reason, and `ISOLINE_SHADOW_STACK` refuses to configure. Debian's glibc ships
`crti.o` and `crtn.o` without the note, so the `gcc:15.2.0` image behind the GCC modules lane is such a
toolchain. The `cet-note-reader` test holds the note reader to a library compiled `-fcf-protection=none`,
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
  arm64 host, qemu's `cortex-a53` included: the slot holds 0 and the unwind is skipped.
