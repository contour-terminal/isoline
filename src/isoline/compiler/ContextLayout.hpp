// SPDX-License-Identifier: Apache-2.0
#pragma once

// The code-to-runtime layout: the two records generated code reaches the runtime through, at fixed
// offsets from its two pinned registers, and a row table per record that names every field's offset
// and size. Generated code addresses a field by its row, never by a literal, so the tables are the
// one place the layout is spelled; every CI host compares them against one checked-in golden
// (tests/determinism/context-layout.golden), so that generated code is the same on every host and
// standard library (I9). Every field is a fixed-width scalar, a pointer, or a record of those.
//
// Pure data: the executor (P5 Task 15) fills the records, generated code reads and writes them.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <utility>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/GcHeapView.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/TypedHostFrame.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::compiler
{

/// What a store's execution has pending when generated code leaves through the trap exit.
enum class PendingKind : uint8_t
{
    None,       ///< Nothing: a normal return.
    Trap,       ///< Generated code trapped with PendingAbrupt::code.
    StubAbrupt, ///< A runtime stub failed; its full Abrupt is in the executor's per-store record.
};

/// Whether a pending trap names a subject (PendingAbrupt::subjectBits).
enum class SubjectPresence : uint8_t
{
    Absent,  ///< No subject.
    Present, ///< subjectBits holds it: the element index of an UndefinedElement or UninitializedElement.
};

/// How generated code leaves abruptly: what a trap site writes before it jumps to the trampoline's
/// trap exit, and what the executor turns into the invocation's Abrupt. Every field is fixed-width and
/// trivially copyable, so that the word is the same for every engine that writes it (P7's trap code).
struct PendingAbrupt
{
    PendingKind kind = PendingKind::None;                    ///< What is pending.
    runtime::TrapCode code = runtime::TrapCode::Unreachable; ///< The trap, for PendingKind::Trap.
    SubjectPresence subject = SubjectPresence::Absent; ///< Whether subjectBits names the trap's subject.
    uint64_t subjectBits = 0; ///< The subject, zero-extended: an element index, for one.
};

/// Where an exception's unwinding resumes generated code (P5b D15): the catching frame's registers and its
/// clause's landing pad, and the frames left on the way. The unwinder writes it to ExecutionState::resume and
/// its stub returns StubStatus::Resume; generated code then pops physicalFrames return addresses off the
/// shadow stack, sets the frame and stack pointers, and jumps to the landing pad.
struct ResumeTarget
{
    std::uintptr_t framePointer = 0; ///< The catching frame's frame pointer.
    std::uintptr_t stackPointer = 0; ///< Its stack pointer at the landing pad.
    std::uintptr_t landingPad = 0;   ///< The landing pad's address.
    /// The native frames left, a Discarded site's among them: how many return addresses the shadow stack
    /// pops (CET's incssp, GCS's gcspopm).
    uint32_t physicalFrames = 0;
    uint32_t logicalFrames = 0; ///< The Wasm frames left, whose depth and stack charge were released.
};

struct InstanceContext;

/// Whether a typed entry reads the shadow-stack pointer into its frame's slot
/// (ExecutionState::shadowStackSave, x86-64's typed entries; the entry trampoline always reads it).
enum class ShadowStackSave : uint8_t
{
    /// The process runs on no shadow stack: the slot holds 0, which is what rdsspq would read there, without
    /// rdsspq, which Zen 5 microcodes (about two cycles) even where shadow stacks are off.
    Skipped,
    /// It may run on one: rdsspq reads the pointer into the slot, as the trampoline's save does.
    Read,
};

/// How many operand words a stub that generated code calls out of line reads from
/// ExecutionState::stubOperands: memory.copy's (destination memory, source memory, destination, source,
/// count).
inline constexpr auto StubOperandWords = std::size_t { 5 };

/// A store's execution as generated code sees it: one per store and executor, shared by the
/// invocations host functions nest, pointed at by a pinned register (r15 on x86-64).
///
/// Kept where a cache line starts (execution::lineAlignedState()), so that no pair of fields one access
/// writes (the exit frame pointer and return address, one 16-byte store) straddles two lines: one that did
/// cost each typed call some 27 cycles on Zen 5, as every later load waited on the split store (#385). Not by
/// alignas, of which MSVC warns (C4324) in every type that holds it.
struct ExecutionState
{
    /// The store's interrupt, its step word (runtime::Interrupter::stepWordForGeneratedCode()), which every
    /// poll's fast path loads, whole or its interrupt byte, as a hint.
    std::atomic<uint64_t> const* interruptFlag = nullptr;
    uint64_t stepsLeft = 0;       ///< The steps the lease left (runtime::Lease::steps).
    uint64_t stackValuesLeft = 0; ///< The stack values the lease left (runtime::Lease::stackValues).
    uint32_t callDepthLeft = 0;   ///< The calls that may still nest, across every invocation in progress.
    /// Padding, named so that nothing is laid here: arm64's frame charge stores the stack values and the
    /// call depth as one pair of words (arm64::FrameCountPair), these four bytes with them.
    uint32_t callDepthPadding = 0;
    /// The native stack limit with the stub reserve folded in: limit + machine::StubReserveBytes, the lowest
    /// address a frame may reach, so that a prologue's check adds its frame's bytes alone and compares sp.
    std::uintptr_t nativeStackFloor = 0;
    std::uintptr_t entryStackPointer = 0; ///< The stack pointer the trap exit restores.
    void const* const* stubs = nullptr;   ///< The runtime stubs' entries, by their table's row.
    /// The store's dispatch rows (runtime::Store::dispatchRows()), fixed as long as the store: function
    /// address a's row is dispatchRows + a.
    runtime::FunctionDispatch const* dispatchRows = nullptr;
    PendingAbrupt pending {}; ///< What a trap exit leaves pending.
    /// The host-call scratch: max(params, results) of the widest host function of the store, and the params
    /// of its widest tag plus one (execution::coverHostScratch()), which the CallHost and Throw stubs require
    /// and the unwinder writes a landing pad's caught values to.
    runtime::RawValue* hostScratch = nullptr;
    uint32_t hostScratchCapacity = 0; ///< How many values hostScratch holds.
    /// How many rows dispatchRows has room for (runtime::Store::dispatchCapacity()), fixed as long as the
    /// store: under SpectreGuard::Enabled a function address at or past it selects a row pointer of 0.
    uint32_t dispatchCapacity = 0;
    /// The executor's per-store record: the store, the executor, the poll gate, a stub's full Abrupt,
    /// the lease and the per-invocation saves. Stubs reach the store only through it.
    void* executorState = nullptr;
    /// memmove, which memory.copy's fast path in generated code calls with the copy's checks passed inline:
    /// one granule of memory 0-style memories, the step taken from the lease, no interrupt pending.
    void* (*copyBytes)(void*, void const*, std::size_t) noexcept = nullptr;
    /// memory.copy's out-of-line path: the MemoryCopy stub on the operands stubOperands holds, its status
    /// returned alone (StubResult::status), so that its result is one word under every host convention.
    uint64_t (*copyStored)(ExecutionState*, InstanceContext const*) noexcept = nullptr;
    /// The operands of a stub generated code calls out of line (copyStored), each one word, in the stub's
    /// RuntimeStub order.
    std::array<uint64_t, StubOperandWords> stubOperands {};
    /// Where a fault at a site resumes: the return site of the trampoline's call into generated code, which
    /// the trampoline records at every entry and the executor restores with entryStackPointer. A return
    /// address the shadow stack holds, so that a fault's continuation there is one Windows' context-IP
    /// validation admits under enforced CET (it admits a target found on the shadow stack, and pops past it).
    std::uintptr_t faultResume = 0;
    /// memory.copy's out-of-line path of a shared memory: the SharedMemoryCopy stub on the operands
    /// stubOperands holds, as copyStored; its fast path copies inline (rep movsb on x86-64). After every
    /// field before the threads proposal, so that no offset before it moved.
    uint64_t (*sharedCopyStored)(ExecutionState*, InstanceContext const*) noexcept = nullptr;
    /// The shared memory's copy kernel at the host's tier (runtime::hostSharedCopyEntry(), a
    /// runtime::SharedCopyEntry), which a shared memory.copy's fast path in generated code calls, as
    /// copyBytes, where its destination overlaps its source's end: it copies from the end down in vector
    /// steps, which a backward rep movsb, without fast-string microcode, cannot. The kernel itself, not a C++
    /// wrapper around it: the call costs one indirect call, as memmove's does.
    void (*sharedCopyBytes)(std::byte*, std::byte const*, uint64_t) noexcept = nullptr;
    /// memory.fill's out-of-line path of an unshared memory: the MemoryFill stub on the operands
    /// stubOperands holds (memory, destination, value, count), as copyStored.
    uint64_t (*fillStored)(ExecutionState*, InstanceContext const*) noexcept = nullptr;
    /// memory.fill's out-of-line path of a shared memory: the SharedMemoryFill stub, as fillStored.
    uint64_t (*sharedFillStored)(ExecutionState*, InstanceContext const*) noexcept = nullptr;
    /// The unshared memory's fill at the host's tier (runtime::hostUnsharedFillEntry()), which a
    /// memory.fill's fast path in generated code calls once its checks passed inline, with the byte
    /// zero-extended.
    void (*fillBytes)(std::byte*, uint8_t, uint64_t) noexcept = nullptr;
    /// The shared memory's fill kernel at the host's tier (runtime::hostSharedFillEntry()), as fillBytes.
    void (*sharedFillBytes)(std::byte*, uint8_t, uint64_t) noexcept = nullptr;
    /// The frame pointer of the generated code that called a stub that may walk its frames last (Throw,
    /// ThrowReference, CallHost; P5b D17): where the unwinder's walk of the frame-pointer chain starts. Code
    /// that records sites writes it before each such call (both targets since P5b Tasks 14 and 15), and the
    /// executor's ExitFrameScope saves the outer one and restores it on every exit, so that a walk after a
    /// nested invocation returned still starts at the outer exit.
    std::uintptr_t exitFramePointer = 0;
    /// The return address of that call's site, written with exitFramePointer: the first site the walk looks
    /// up.
    std::uintptr_t exitReturnAddress = 0;
    ResumeTarget resume {}; ///< Where a stub that returned StubStatus::Resume sends generated code.
    /// What a typed host function's thunk is given (docs/design/typed-host-functions.md): its results' cells,
    /// hostScratch's (coverHostScratch()), and the slot an abrupt end is left in, the executor's.
    runtime::TypedHostFrame typedHostFrame {};
    /// The store's GC heap and type displays (runtime::Store::gcHeapView(), P20b), at a stable address for
    /// the store's life: what heapBase, the heap-bound checks (D12) and the casts' displays (D11) read, every
    /// field of it again after every call and allocation (the safepoint-reload set). After every field before
    /// garbage collection, so that no offset before it moved.
    runtime::GcHeapView const* gcHeap = nullptr;
    /// Whether x86-64's typed entries read the shadow-stack pointer (ShadowStackSave): Read unless the
    /// executor knows that the process runs on no shadow stack
    /// (execution::CompiledExecutorConfig::shadowStacks). Read by default, which is right in every process.
    /// After every field before it, so that no offset moved.
    ShadowStackSave shadowStackSave = ShadowStackSave::Read;
    /// Padding, named so that nothing is laid here unseen: the record ends on a row (ExecutionStateLayout).
    std::array<uint8_t, 7> shadowStackSavePadding {};
    /// The context slots of the component thread whose code runs (runtime::ContextSlotLease), in the state
    /// itself, so that an access of a listed import (CompiledCode::contextSlots) is one load or store. After
    /// every field before it, so that no offset moved.
    std::array<uint64_t, runtime::ContextSlotCount> contextSlots {};
};

static_assert(offsetof(ExecutionState, callDepthPadding) == offsetof(ExecutionState, callDepthLeft) + 4
                  && offsetof(ExecutionState, nativeStackFloor)
                         == offsetof(ExecutionState, callDepthPadding) + 4,
              "the call depth's padding must fill the word after it, which arm64's frame charge stores");

/// One instance as generated code sees it, pointed at by a pinned register (r14 on x86-64) and by its
/// functions' dispatch rows. Every pointer leads into the store's own records, so every grow path and
/// every executor stays coherent with it.
struct InstanceContext
{
    runtime::MemoryView const* memory0 = nullptr;         ///< Memory 0's view; null without one.
    runtime::MemoryView const* const* memories = nullptr; ///< Every memory's view, by memory index.
    runtime::TableView const* const* tables = nullptr;    ///< Every table's view, by table index.
    runtime::RawValue* const* globals = nullptr;          ///< Every global's cell, by global index.
    runtime::TypeId const* typeIds = nullptr;             ///< Every type's TypeId, by type index.
    runtime::FuncAddr const* functions = nullptr;         ///< Every function's address, by function index.
    uint32_t moduleInstance = 0;                          ///< The instance's address in its store.
    /// Every tag's address, by tag index: what a throw allocates by, and what the unwinder matches a catch
    /// clause's tag through, each frame through its own instance's (P5b D15).
    runtime::TagAddr const* tags = nullptr;
    /// Table 0's view, as `tables[0]` holds it; null without a table. A table access of table 0, which
    /// call_indirect's most often is, reads its view one load from the context instead of two, as memory 0's
    /// accesses read memory0.
    runtime::TableView const* table0 = nullptr;
};

/// A runtime routine generated code calls (callStub's `stub` immediate), by its row in the execution
/// layer's RuntimeStubTable (rows filled in P5 Task 14), which reaches it through ExecutionState::stubs.
/// There is no trap stub: a trap is code that leaves through the trampoline's trap exit.
///
/// Translation passes a stub its instruction's indices first, each an I32 constant (a memory, a table, a
/// segment, in the instruction's immediate order), then its WebAssembly operands, every I32 among them
/// zero-extended to an I64, so that one signature serves 32- and 64-bit memories and tables alike.
/// memory.grow and table.grow return their old size, or -1, as an I64, which translation narrows for a
/// 32-bit memory or table; table.get returns the Ref's word. The bulk stubs poll their granules.
enum class RuntimeStub : uint8_t
{
    PollSlow,    ///< A poll's slow path: an interrupt, the step budget, or an observer.
    MemoryGrow,  ///< memory.grow: (memory, delta) → old size or -1.
    MemoryFill,  ///< memory.fill: (memory, destination, value, count).
    MemoryCopy,  ///< memory.copy: (destination memory, source memory, destination, source, count).
    MemoryInit,  ///< memory.init: (segment, memory, destination, source, count).
    DataDrop,    ///< data.drop: (segment).
    TableGrow,   ///< table.grow: (table, initial, delta) → old size or -1.
    TableFill,   ///< table.fill: (table, destination, value, count).
    TableCopy,   ///< table.copy: (destination table, source table, destination, source, count).
    TableInit,   ///< table.init: (segment, table, destination, source, count).
    ElementDrop, ///< elem.drop: (segment).
    TableGet,    ///< table.get of an imported table: (table, index) → the element.
    TableSet,    ///< table.set of an imported table: (table, index, value).
    CallHost,    ///< A call of a host function, through ExecutionState::hostScratch.
    FloatRound,  ///< A rounding the CPU cannot do inline (no SSE4.1): numerics:: on the host.
    /// memory.atomic.wait32: (memory, address, offset, expected, timeout) → its result code. Its checks in
    /// runtime::AtomicTrapOrderTable's order, its AtomicWait poll, then the store's wait (D7). The offset is
    /// an I64 constant after the address, so that the effective address is the stub's to form, overflow
    /// included.
    AtomicWait32,
    AtomicWait64, ///< memory.atomic.wait64: as AtomicWait32, of an I64 expected value.
    /// memory.atomic.notify: (memory, address, offset, count) → the waiters woken; 0 on an unshared memory.
    AtomicNotify,
    /// memory.fill of a shared memory: MemoryFill's operands, each granule through the fill kernel at the
    /// host's tier (x86-64's or arm64's), or in relaxed steps where the build has none
    /// (runtime::sharedFill(), D5).
    SharedMemoryFill,
    /// memory.copy of which either memory is shared: MemoryCopy's operands, each granule through the copy
    /// kernel at the host's tier (x86-64's or arm64's), or in relaxed steps where the build has none
    /// (runtime::sharedCopy(), D5). No target's inline memory.copy takes it: that would memmove shared bytes.
    SharedMemoryCopy,
    SharedMemoryInit, ///< memory.init of a shared memory: MemoryInit's operands, in relaxed steps (D5).
    /// throw: (tag) → an exception of the tag, its payload read from ExecutionState::hostScratch, unwound.
    Throw,
    ThrowReference, ///< throw_ref: (the exnref's word) → its exception unwound; a null traps.
    /// A relaxed fused multiply-add the CPU cannot do inline (x86-64 without FMA): (a
    /// FusedMultiplyAddOperation, a's, b's and c's 64-bit half) → the result's half, by numerics::.
    VectorFusedMultiplyAdd,
    /// i8x16.swizzle the CPU cannot do inline (x86-64 without SSSE3): (the vector's low and high 64 bits, a
    /// 64-bit half of the indices) → that half of the result, by numerics::.
    VectorSwizzle,
    /// A typed leaf host function's abrupt end (docs/design/typed-host-functions.md): () → the Abrupt its
    /// thunk left in ExecutionState::typedHostFrame, pending.
    TypedHostFailed,
    /// A GC allocation (P20b; D5): (opcode, a, b) → the new object's Ref word. The instruction is the
    /// allocation's own (struct.new, struct.new_default or an array.new form, its immediates a and b); its
    /// operands are in ExecutionState::hostScratch, one value per cell, rooted while it runs. It polls at
    /// PollSite::Allocation, charging its steps, and may collect: a safepoint, whose exit frame it records.
    AllocateObject,
    /// A bulk array instruction (P20b; D5): (opcode, a, b), its operands in ExecutionState::hostScratch as
    /// AllocateObject's: array.fill, array.copy, array.init_data or array.init_elem. It traps, polls at
    /// PollSite::BulkGranule and writes the heap, but never collects.
    BulkArray,
    /// The supertype display check out of line (D11): (sub TypeId, super TypeId) → 1 where sub is super or
    /// declared below it, 0 otherwise (runtime::Store::isTypeSubtype()). call_indirect's, where the callee's
    /// type is not the expected one and the expected one is not final.
    CastSlow,
    /// A numeric or packed array.copy's copy once its inline checks passed (P20b): (destination offset,
    /// source offset, bytes), each offset the heap's (base + offset is its byte), copied as memmove copies.
    /// It neither traps nor polls: the code charged the granule's step itself.
    CopyElements,
};

/// The last RuntimeStub enumerator, for checking RuntimeStubTable's size.
inline constexpr auto LastRuntimeStub = RuntimeStub::CopyElements;

/// The stubs an exception starts unwinding from (P5b Decision D16): a throw's site is its call of one, keyed
/// by that call's return address.
inline constexpr auto ThrowingStubs = std::to_array({ RuntimeStub::Throw, RuntimeStub::ThrowReference });

/// The stubs whose call records the exit frame before it (P5b Decision D17), its own return address the
/// walk's start: a throw's (ThrowingStubs), a wait's, which may suspend its fiber while another of the
/// store sweeps the exceptions from every stack's frames (WaitPolicy::Suspend), and an allocation's, which
/// may collect (P20b).
inline constexpr auto ExitRecordingStubs = std::to_array({ RuntimeStub::Throw,
                                                           RuntimeStub::ThrowReference,
                                                           RuntimeStub::AtomicWait32,
                                                           RuntimeStub::AtomicWait64,
                                                           RuntimeStub::AllocateObject });

/// Whether a call of stub @p stub records the exit frame before it (ExitRecordingStubs).
/// @param stub A RuntimeStub row, as a call's immediate names it.
[[nodiscard]] constexpr bool recordsExitFrame(uint64_t stub) noexcept
{
    return std::ranges::any_of(ExitRecordingStubs,
                               [stub](RuntimeStub row) { return std::to_underlying(row) == stub; });
}

static_assert(std::ranges::all_of(ThrowingStubs,
                                  [](RuntimeStub stub) {
                                      return recordsExitFrame(std::to_underlying(stub));
                                  }),
              "every throw's stub call records the exit frame");

/// What every runtime stub returns: its status, and its value for a stub that has one (memory.grow's old
/// size, table.get's element, FloatRound's bits); 0 when it has none. A stub is a non-member function
/// `StubResult stub(ExecutionState*, InstanceContext*, uint64_t...)`, its operands each one 64-bit word
/// (RuntimeStub's order), so that one host-call shape serves every stub (P5 Decision "Calling conventions
/// are rows", I8): two words, which System V returns in rax:rdx and Microsoft x64 through a hidden pointer.
/// A status other than StubSucceeded means that the stub left PendingKind::StubAbrupt pending, and generated
/// code leaves through the trap exit without writing pending itself: every lowering takes any status but
/// StubSucceeded so, except after a stub that may unwind (Throw, ThrowReference, CallHost), whose
/// StubResumed (execution::StubStatus::Resume, an exception caught in a compiled frame) goes to the
/// function's resume sequence instead (P5b Decision D15).
struct StubResult
{
    /// StubSucceeded; anything else is the trap exit (execution::StubStatus::Pending), or the resume
    /// sequence for StubResumed after a stub that may unwind.
    uint64_t status = 0;
    uint64_t value = 0; ///< The stub's value; 0 when it has none.
};

/// The status of a stub that succeeded.
inline constexpr auto StubSucceeded = uint64_t { 0 };

/// The status of a stub whose exception a compiled frame catches (execution::StubStatus::Resume, P5b Decision
/// D15): generated code goes on where ExecutionState::resume says.
inline constexpr auto StubResumed = uint64_t { 2 };

/// How a call through the entry trampoline ended. The trampoline returns it zero-extended to a uint32_t, the
/// width of every status at the host-call boundary (P5 Decision "Calling conventions are rows", I8).
enum class EntryStatus : uint8_t
{
    Returned, ///< The function returned; its results are in the values the trampoline was given.
    Pending,  ///< It left through the trap exit: ExecutionState::pending says what is pending.
};

/// The module's entry trampoline as the host calls it: a non-member function of the host convention, taking
/// only pointers (I8). It saves the host's callee-saved registers, points the pinned registers at @p state
/// and @p context, records ExecutionState::entryStackPointer and ExecutionState::faultResume, and calls
/// @p adapter, the entry adapter of
/// @p function's type, which takes @p function's arguments from @p values and writes its results there
/// (RawValue cells, max(params, results) of them). It returns an EntryStatus: Returned once @p function
/// returned, Pending when it left through the trap exit, with every callee-saved register restored either
/// way. The caller saves and restores entryStackPointer and faultResume around it, so that invocations may
/// nest.
/// @param state The store's execution state; its lease lent, its native stack limit set.
/// @param context The instance @p function belongs to.
/// @param adapter The entry adapter of @p function's type.
/// @param function The function's code.
/// @param values Its arguments in, its results out.
/// @return std::to_underlying() of the EntryStatus.
using EntryTrampoline = uint32_t (*)(ExecutionState* state,
                                     InstanceContext const* context,
                                     void const* adapter,
                                     void const* function,
                                     runtime::RawValue* values) noexcept;

/// The rounding FloatRound performs: its first operand. FloatRound's second is the value's bits (an F32's
/// zero-extended), and its value the rounded bits, computed by numerics:: as both interpreters do.
enum class FloatRoundOperation : uint8_t
{
    F32Ceil,    ///< f32.ceil.
    F32Floor,   ///< f32.floor.
    F32Trunc,   ///< f32.trunc.
    F32Nearest, ///< f32.nearest.
    F64Ceil,    ///< f64.ceil.
    F64Floor,   ///< f64.floor.
    F64Trunc,   ///< f64.trunc.
    F64Nearest, ///< f64.nearest.
};

/// The fused multiply-add VectorFusedMultiplyAdd computes (P5b Decision D14, ruled 2026-12-11: production
/// relaxed_madd and relaxed_nmadd are fused on every target, through this stub below x86-64's FMA tier): its
/// first operand. Its others are one 64-bit half each of a, b and c, two f32 lanes or one f64 lane, and its
/// value that half of a × b + c (nmadd: −a × b + c) rounded once: relaxed madd's choice 0, by numerics::.
enum class FusedMultiplyAddOperation : uint8_t
{
    F32x4Madd,  ///< f32x4.relaxed_madd.
    F32x4Nmadd, ///< f32x4.relaxed_nmadd.
    F64x2Madd,  ///< f64x2.relaxed_madd.
    F64x2Nmadd, ///< f64x2.relaxed_nmadd.
};

/// The last FusedMultiplyAddOperation enumerator.
inline constexpr auto LastFusedMultiplyAddOperation = FusedMultiplyAddOperation::F64x2Nmadd;

/// A field of PendingAbrupt, in declaration order.
enum class PendingAbruptField : uint8_t
{
    Kind,
    Code,
    Subject,
    SubjectBits,
};

/// The last PendingAbruptField enumerator.
inline constexpr auto LastPendingAbruptField = PendingAbruptField::SubjectBits;

/// A field of ResumeTarget, in declaration order.
enum class ResumeTargetField : uint8_t
{
    FramePointer,
    StackPointer,
    LandingPad,
    PhysicalFrames,
    LogicalFrames,
};

/// The last ResumeTargetField enumerator.
inline constexpr auto LastResumeTargetField = ResumeTargetField::LogicalFrames;

/// A field of ExecutionState, in declaration order.
enum class ExecutionStateField : uint8_t
{
    InterruptFlag,
    StepsLeft,
    StackValuesLeft,
    CallDepthLeft,
    CallDepthPadding,
    NativeStackFloor,
    EntryStackPointer,
    Stubs,
    DispatchRows,
    Pending,
    HostScratch,
    HostScratchCapacity,
    DispatchCapacity,
    ExecutorState,
    CopyBytes,
    CopyStored,
    StubOperands,
    FaultResume,
    SharedCopyStored,
    SharedCopyBytes,
    FillStored,
    SharedFillStored,
    FillBytes,
    SharedFillBytes,
    ExitFramePointer,
    ExitReturnAddress,
    Resume,
    TypedHostFrame,
    GcHeap,
    ShadowStackSave,
    ShadowStackSavePadding,
    ContextSlots,
};

/// The last ExecutionStateField enumerator.
inline constexpr auto LastExecutionStateField = ExecutionStateField::ContextSlots;

/// A field of InstanceContext, in declaration order.
enum class InstanceContextField : uint8_t
{
    Memory0,
    Memories,
    Tables,
    Globals,
    TypeIds,
    Functions,
    ModuleInstance,
    Tags,
    Table0,
};

/// The last InstanceContextField enumerator.
inline constexpr auto LastInstanceContextField = InstanceContextField::Table0;

/// A field of runtime::MemoryView, in declaration order.
enum class MemoryViewField : uint8_t
{
    Base,
    Bytes,
};

/// The last MemoryViewField enumerator.
inline constexpr auto LastMemoryViewField = MemoryViewField::Bytes;

/// A field of runtime::TableView, in declaration order.
enum class TableViewField : uint8_t
{
    Data,
    Size,
};

/// The last TableViewField enumerator.
inline constexpr auto LastTableViewField = TableViewField::Size;

/// A field of runtime::GcHeapView, in declaration order.
enum class GcHeapViewField : uint8_t
{
    Base,
    ActiveHalfStart,
    Padding,
    Bound,
    Bump,
    Limit,
    Displays,
    Zero,
};

/// The last GcHeapViewField enumerator.
inline constexpr auto LastGcHeapViewField = GcHeapViewField::Zero;

/// A field of runtime::DisplayEntry, in declaration order.
enum class DisplayEntryField : uint8_t
{
    Ancestors,
    Depth,
    Padding,
};

/// The last DisplayEntryField enumerator.
inline constexpr auto LastDisplayEntryField = DisplayEntryField::Padding;

/// A field of runtime::FunctionDispatch, in declaration order.
enum class FunctionDispatchField : uint8_t
{
    Code,
    Context,
    TypeId,
    Address,
    TailCode,
};

/// The last FunctionDispatchField enumerator.
inline constexpr auto LastFunctionDispatchField = FunctionDispatchField::TailCode;

/// A field of a table slot (runtime::RefSlot) as generated code reads and writes it in place
/// (runtime::RefSlotLayout), in the order of its offsets.
enum class RefSlotField : uint8_t
{
    Word, ///< The reference's word.
    Row,  ///< Its function's dispatch row, or null.
};

/// The last RefSlotField enumerator.
inline constexpr auto LastRefSlotField = RefSlotField::Row;

/// Where a field of a record lies.
template <typename Field>
struct ContextLayoutRow
{
    Field field {};            ///< The field; equal to the row's index.
    std::string_view name;     ///< Its member's name, as the golden spells it.
    std::size_t offset = 0;    ///< offsetof its member.
    std::size_t size = 0;      ///< sizeof its member's type.
    std::size_t alignment = 0; ///< alignof its member's type.
};

/// PendingAbrupt's fields.
inline constexpr auto PendingAbruptLayout = std::to_array<ContextLayoutRow<PendingAbruptField>>({
    { .field = PendingAbruptField::Kind,
      .name = "kind",
      .offset = offsetof(PendingAbrupt, kind),
      .size = sizeof(decltype(PendingAbrupt::kind)),
      .alignment = alignof(decltype(PendingAbrupt::kind)) },
    { .field = PendingAbruptField::Code,
      .name = "code",
      .offset = offsetof(PendingAbrupt, code),
      .size = sizeof(decltype(PendingAbrupt::code)),
      .alignment = alignof(decltype(PendingAbrupt::code)) },
    { .field = PendingAbruptField::Subject,
      .name = "subject",
      .offset = offsetof(PendingAbrupt, subject),
      .size = sizeof(decltype(PendingAbrupt::subject)),
      .alignment = alignof(decltype(PendingAbrupt::subject)) },
    { .field = PendingAbruptField::SubjectBits,
      .name = "subjectBits",
      .offset = offsetof(PendingAbrupt, subjectBits),
      .size = sizeof(decltype(PendingAbrupt::subjectBits)),
      .alignment = alignof(decltype(PendingAbrupt::subjectBits)) },
});

/// ResumeTarget's fields: what generated code reads of ExecutionState::resume where a stub returned
/// StubStatus::Resume.
inline constexpr auto ResumeTargetLayout = std::to_array<ContextLayoutRow<ResumeTargetField>>({
    { .field = ResumeTargetField::FramePointer,
      .name = "framePointer",
      .offset = offsetof(ResumeTarget, framePointer),
      .size = sizeof(decltype(ResumeTarget::framePointer)),
      .alignment = alignof(decltype(ResumeTarget::framePointer)) },
    { .field = ResumeTargetField::StackPointer,
      .name = "stackPointer",
      .offset = offsetof(ResumeTarget, stackPointer),
      .size = sizeof(decltype(ResumeTarget::stackPointer)),
      .alignment = alignof(decltype(ResumeTarget::stackPointer)) },
    { .field = ResumeTargetField::LandingPad,
      .name = "landingPad",
      .offset = offsetof(ResumeTarget, landingPad),
      .size = sizeof(decltype(ResumeTarget::landingPad)),
      .alignment = alignof(decltype(ResumeTarget::landingPad)) },
    { .field = ResumeTargetField::PhysicalFrames,
      .name = "physicalFrames",
      .offset = offsetof(ResumeTarget, physicalFrames),
      .size = sizeof(decltype(ResumeTarget::physicalFrames)),
      .alignment = alignof(decltype(ResumeTarget::physicalFrames)) },
    { .field = ResumeTargetField::LogicalFrames,
      .name = "logicalFrames",
      .offset = offsetof(ResumeTarget, logicalFrames),
      .size = sizeof(decltype(ResumeTarget::logicalFrames)),
      .alignment = alignof(decltype(ResumeTarget::logicalFrames)) },
});

/// ExecutionState's fields.
inline constexpr auto ExecutionStateLayout = std::to_array<ContextLayoutRow<ExecutionStateField>>({
    { .field = ExecutionStateField::InterruptFlag,
      .name = "interruptFlag",
      .offset = offsetof(ExecutionState, interruptFlag),
      .size = sizeof(decltype(ExecutionState::interruptFlag)),
      .alignment = alignof(decltype(ExecutionState::interruptFlag)) },
    { .field = ExecutionStateField::StepsLeft,
      .name = "stepsLeft",
      .offset = offsetof(ExecutionState, stepsLeft),
      .size = sizeof(decltype(ExecutionState::stepsLeft)),
      .alignment = alignof(decltype(ExecutionState::stepsLeft)) },
    { .field = ExecutionStateField::StackValuesLeft,
      .name = "stackValuesLeft",
      .offset = offsetof(ExecutionState, stackValuesLeft),
      .size = sizeof(decltype(ExecutionState::stackValuesLeft)),
      .alignment = alignof(decltype(ExecutionState::stackValuesLeft)) },
    { .field = ExecutionStateField::CallDepthLeft,
      .name = "callDepthLeft",
      .offset = offsetof(ExecutionState, callDepthLeft),
      .size = sizeof(decltype(ExecutionState::callDepthLeft)),
      .alignment = alignof(decltype(ExecutionState::callDepthLeft)) },
    { .field = ExecutionStateField::CallDepthPadding,
      .name = "callDepthPadding",
      .offset = offsetof(ExecutionState, callDepthPadding),
      .size = sizeof(decltype(ExecutionState::callDepthPadding)),
      .alignment = alignof(decltype(ExecutionState::callDepthPadding)) },
    { .field = ExecutionStateField::NativeStackFloor,
      .name = "nativeStackFloor",
      .offset = offsetof(ExecutionState, nativeStackFloor),
      .size = sizeof(decltype(ExecutionState::nativeStackFloor)),
      .alignment = alignof(decltype(ExecutionState::nativeStackFloor)) },
    { .field = ExecutionStateField::EntryStackPointer,
      .name = "entryStackPointer",
      .offset = offsetof(ExecutionState, entryStackPointer),
      .size = sizeof(decltype(ExecutionState::entryStackPointer)),
      .alignment = alignof(decltype(ExecutionState::entryStackPointer)) },
    { .field = ExecutionStateField::Stubs,
      .name = "stubs",
      .offset = offsetof(ExecutionState, stubs),
      .size = sizeof(decltype(ExecutionState::stubs)),
      .alignment = alignof(decltype(ExecutionState::stubs)) },
    { .field = ExecutionStateField::DispatchRows,
      .name = "dispatchRows",
      .offset = offsetof(ExecutionState, dispatchRows),
      .size = sizeof(decltype(ExecutionState::dispatchRows)),
      .alignment = alignof(decltype(ExecutionState::dispatchRows)) },
    { .field = ExecutionStateField::Pending,
      .name = "pending",
      .offset = offsetof(ExecutionState, pending),
      .size = sizeof(decltype(ExecutionState::pending)),
      .alignment = alignof(decltype(ExecutionState::pending)) },
    { .field = ExecutionStateField::HostScratch,
      .name = "hostScratch",
      .offset = offsetof(ExecutionState, hostScratch),
      .size = sizeof(decltype(ExecutionState::hostScratch)),
      .alignment = alignof(decltype(ExecutionState::hostScratch)) },
    { .field = ExecutionStateField::HostScratchCapacity,
      .name = "hostScratchCapacity",
      .offset = offsetof(ExecutionState, hostScratchCapacity),
      .size = sizeof(decltype(ExecutionState::hostScratchCapacity)),
      .alignment = alignof(decltype(ExecutionState::hostScratchCapacity)) },
    { .field = ExecutionStateField::DispatchCapacity,
      .name = "dispatchCapacity",
      .offset = offsetof(ExecutionState, dispatchCapacity),
      .size = sizeof(decltype(ExecutionState::dispatchCapacity)),
      .alignment = alignof(decltype(ExecutionState::dispatchCapacity)) },
    { .field = ExecutionStateField::ExecutorState,
      .name = "executorState",
      .offset = offsetof(ExecutionState, executorState),
      .size = sizeof(decltype(ExecutionState::executorState)),
      .alignment = alignof(decltype(ExecutionState::executorState)) },
    { .field = ExecutionStateField::CopyBytes,
      .name = "copyBytes",
      .offset = offsetof(ExecutionState, copyBytes),
      .size = sizeof(decltype(ExecutionState::copyBytes)),
      .alignment = alignof(decltype(ExecutionState::copyBytes)) },
    { .field = ExecutionStateField::CopyStored,
      .name = "copyStored",
      .offset = offsetof(ExecutionState, copyStored),
      .size = sizeof(decltype(ExecutionState::copyStored)),
      .alignment = alignof(decltype(ExecutionState::copyStored)) },
    { .field = ExecutionStateField::StubOperands,
      .name = "stubOperands",
      .offset = offsetof(ExecutionState, stubOperands),
      .size = sizeof(decltype(ExecutionState::stubOperands)),
      .alignment = alignof(decltype(ExecutionState::stubOperands)) },
    { .field = ExecutionStateField::FaultResume,
      .name = "faultResume",
      .offset = offsetof(ExecutionState, faultResume),
      .size = sizeof(decltype(ExecutionState::faultResume)),
      .alignment = alignof(decltype(ExecutionState::faultResume)) },
    { .field = ExecutionStateField::SharedCopyStored,
      .name = "sharedCopyStored",
      .offset = offsetof(ExecutionState, sharedCopyStored),
      .size = sizeof(decltype(ExecutionState::sharedCopyStored)),
      .alignment = alignof(decltype(ExecutionState::sharedCopyStored)) },
    { .field = ExecutionStateField::SharedCopyBytes,
      .name = "sharedCopyBytes",
      .offset = offsetof(ExecutionState, sharedCopyBytes),
      .size = sizeof(decltype(ExecutionState::sharedCopyBytes)),
      .alignment = alignof(decltype(ExecutionState::sharedCopyBytes)) },
    { .field = ExecutionStateField::FillStored,
      .name = "fillStored",
      .offset = offsetof(ExecutionState, fillStored),
      .size = sizeof(decltype(ExecutionState::fillStored)),
      .alignment = alignof(decltype(ExecutionState::fillStored)) },
    { .field = ExecutionStateField::SharedFillStored,
      .name = "sharedFillStored",
      .offset = offsetof(ExecutionState, sharedFillStored),
      .size = sizeof(decltype(ExecutionState::sharedFillStored)),
      .alignment = alignof(decltype(ExecutionState::sharedFillStored)) },
    { .field = ExecutionStateField::FillBytes,
      .name = "fillBytes",
      .offset = offsetof(ExecutionState, fillBytes),
      .size = sizeof(decltype(ExecutionState::fillBytes)),
      .alignment = alignof(decltype(ExecutionState::fillBytes)) },
    { .field = ExecutionStateField::SharedFillBytes,
      .name = "sharedFillBytes",
      .offset = offsetof(ExecutionState, sharedFillBytes),
      .size = sizeof(decltype(ExecutionState::sharedFillBytes)),
      .alignment = alignof(decltype(ExecutionState::sharedFillBytes)) },
    { .field = ExecutionStateField::ExitFramePointer,
      .name = "exitFramePointer",
      .offset = offsetof(ExecutionState, exitFramePointer),
      .size = sizeof(decltype(ExecutionState::exitFramePointer)),
      .alignment = alignof(decltype(ExecutionState::exitFramePointer)) },
    { .field = ExecutionStateField::ExitReturnAddress,
      .name = "exitReturnAddress",
      .offset = offsetof(ExecutionState, exitReturnAddress),
      .size = sizeof(decltype(ExecutionState::exitReturnAddress)),
      .alignment = alignof(decltype(ExecutionState::exitReturnAddress)) },
    { .field = ExecutionStateField::Resume,
      .name = "resume",
      .offset = offsetof(ExecutionState, resume),
      .size = sizeof(decltype(ExecutionState::resume)),
      .alignment = alignof(decltype(ExecutionState::resume)) },
    { .field = ExecutionStateField::TypedHostFrame,
      .name = "typedHostFrame",
      .offset = offsetof(ExecutionState, typedHostFrame),
      .size = sizeof(decltype(ExecutionState::typedHostFrame)),
      .alignment = alignof(decltype(ExecutionState::typedHostFrame)) },
    { .field = ExecutionStateField::GcHeap,
      .name = "gcHeap",
      .offset = offsetof(ExecutionState, gcHeap),
      .size = sizeof(decltype(ExecutionState::gcHeap)),
      .alignment = alignof(decltype(ExecutionState::gcHeap)) },
    { .field = ExecutionStateField::ShadowStackSave,
      .name = "shadowStackSave",
      .offset = offsetof(ExecutionState, shadowStackSave),
      .size = sizeof(decltype(ExecutionState::shadowStackSave)),
      .alignment = alignof(decltype(ExecutionState::shadowStackSave)) },
    { .field = ExecutionStateField::ShadowStackSavePadding,
      .name = "shadowStackSavePadding",
      .offset = offsetof(ExecutionState, shadowStackSavePadding),
      .size = sizeof(decltype(ExecutionState::shadowStackSavePadding)),
      .alignment = alignof(decltype(ExecutionState::shadowStackSavePadding)) },
    { .field = ExecutionStateField::ContextSlots,
      .name = "contextSlots",
      .offset = offsetof(ExecutionState, contextSlots),
      .size = sizeof(decltype(ExecutionState::contextSlots)),
      .alignment = alignof(decltype(ExecutionState::contextSlots)) },
});

/// InstanceContext's fields.
inline constexpr auto InstanceContextLayout = std::to_array<ContextLayoutRow<InstanceContextField>>({
    { .field = InstanceContextField::Memory0,
      .name = "memory0",
      .offset = offsetof(InstanceContext, memory0),
      .size = sizeof(decltype(InstanceContext::memory0)),
      .alignment = alignof(decltype(InstanceContext::memory0)) },
    { .field = InstanceContextField::Memories,
      .name = "memories",
      .offset = offsetof(InstanceContext, memories),
      .size = sizeof(decltype(InstanceContext::memories)),
      .alignment = alignof(decltype(InstanceContext::memories)) },
    { .field = InstanceContextField::Tables,
      .name = "tables",
      .offset = offsetof(InstanceContext, tables),
      .size = sizeof(decltype(InstanceContext::tables)),
      .alignment = alignof(decltype(InstanceContext::tables)) },
    { .field = InstanceContextField::Globals,
      .name = "globals",
      .offset = offsetof(InstanceContext, globals),
      .size = sizeof(decltype(InstanceContext::globals)),
      .alignment = alignof(decltype(InstanceContext::globals)) },
    { .field = InstanceContextField::TypeIds,
      .name = "typeIds",
      .offset = offsetof(InstanceContext, typeIds),
      .size = sizeof(decltype(InstanceContext::typeIds)),
      .alignment = alignof(decltype(InstanceContext::typeIds)) },
    { .field = InstanceContextField::Functions,
      .name = "functions",
      .offset = offsetof(InstanceContext, functions),
      .size = sizeof(decltype(InstanceContext::functions)),
      .alignment = alignof(decltype(InstanceContext::functions)) },
    { .field = InstanceContextField::ModuleInstance,
      .name = "moduleInstance",
      .offset = offsetof(InstanceContext, moduleInstance),
      .size = sizeof(decltype(InstanceContext::moduleInstance)),
      .alignment = alignof(decltype(InstanceContext::moduleInstance)) },
    { .field = InstanceContextField::Tags,
      .name = "tags",
      .offset = offsetof(InstanceContext, tags),
      .size = sizeof(decltype(InstanceContext::tags)),
      .alignment = alignof(decltype(InstanceContext::tags)) },
    { .field = InstanceContextField::Table0,
      .name = "table0",
      .offset = offsetof(InstanceContext, table0),
      .size = sizeof(decltype(InstanceContext::table0)),
      .alignment = alignof(decltype(InstanceContext::table0)) },
});

/// runtime::MemoryView's fields: what memoryBase, memoryBound and memory 0's context values load.
inline constexpr auto MemoryViewLayout = std::to_array<ContextLayoutRow<MemoryViewField>>({
    { .field = MemoryViewField::Base,
      .name = "base",
      .offset = offsetof(runtime::MemoryView, base),
      .size = sizeof(decltype(runtime::MemoryView::base)),
      .alignment = alignof(decltype(runtime::MemoryView::base)) },
    { .field = MemoryViewField::Bytes,
      .name = "bytes",
      .offset = offsetof(runtime::MemoryView, bytes),
      .size = sizeof(decltype(runtime::MemoryView::bytes)),
      .alignment = alignof(decltype(runtime::MemoryView::bytes)) },
});

/// runtime::TableView's fields: what checkTable and tableSize load.
inline constexpr auto TableViewLayout = std::to_array<ContextLayoutRow<TableViewField>>({
    { .field = TableViewField::Data,
      .name = "data",
      .offset = offsetof(runtime::TableView, data),
      .size = sizeof(decltype(runtime::TableView::data)),
      .alignment = alignof(decltype(runtime::TableView::data)) },
    { .field = TableViewField::Size,
      .name = "size",
      .offset = offsetof(runtime::TableView, size),
      .size = sizeof(decltype(runtime::TableView::size)),
      .alignment = alignof(decltype(runtime::TableView::size)) },
});

/// runtime::GcHeapView's fields: what heapBase, the heap-bound checks and the casts load (P20b).
inline constexpr auto GcHeapViewLayout = std::to_array<ContextLayoutRow<GcHeapViewField>>({
    { .field = GcHeapViewField::Base,
      .name = "base",
      .offset = offsetof(runtime::GcHeapView, base),
      .size = sizeof(decltype(runtime::GcHeapView::base)),
      .alignment = alignof(decltype(runtime::GcHeapView::base)) },
    { .field = GcHeapViewField::ActiveHalfStart,
      .name = "activeHalfStart",
      .offset = offsetof(runtime::GcHeapView, activeHalfStart),
      .size = sizeof(decltype(runtime::GcHeapView::activeHalfStart)),
      .alignment = alignof(decltype(runtime::GcHeapView::activeHalfStart)) },
    { .field = GcHeapViewField::Padding,
      .name = "padding",
      .offset = offsetof(runtime::GcHeapView, padding),
      .size = sizeof(decltype(runtime::GcHeapView::padding)),
      .alignment = alignof(decltype(runtime::GcHeapView::padding)) },
    { .field = GcHeapViewField::Bound,
      .name = "bound",
      .offset = offsetof(runtime::GcHeapView, bound),
      .size = sizeof(decltype(runtime::GcHeapView::bound)),
      .alignment = alignof(decltype(runtime::GcHeapView::bound)) },
    { .field = GcHeapViewField::Bump,
      .name = "bump",
      .offset = offsetof(runtime::GcHeapView, bump),
      .size = sizeof(decltype(runtime::GcHeapView::bump)),
      .alignment = alignof(decltype(runtime::GcHeapView::bump)) },
    { .field = GcHeapViewField::Limit,
      .name = "limit",
      .offset = offsetof(runtime::GcHeapView, limit),
      .size = sizeof(decltype(runtime::GcHeapView::limit)),
      .alignment = alignof(decltype(runtime::GcHeapView::limit)) },
    { .field = GcHeapViewField::Displays,
      .name = "displays",
      .offset = offsetof(runtime::GcHeapView, displays),
      .size = sizeof(decltype(runtime::GcHeapView::displays)),
      .alignment = alignof(decltype(runtime::GcHeapView::displays)) },
    { .field = GcHeapViewField::Zero,
      .name = "zero",
      .offset = offsetof(runtime::GcHeapView, zero),
      .size = sizeof(decltype(runtime::GcHeapView::zero)),
      .alignment = alignof(decltype(runtime::GcHeapView::zero)) },
});

/// runtime::DisplayEntry's fields: what a cast's display check loads (D11).
inline constexpr auto DisplayEntryLayout = std::to_array<ContextLayoutRow<DisplayEntryField>>({
    { .field = DisplayEntryField::Ancestors,
      .name = "ancestors",
      .offset = offsetof(runtime::DisplayEntry, ancestors),
      .size = sizeof(decltype(runtime::DisplayEntry::ancestors)),
      .alignment = alignof(decltype(runtime::DisplayEntry::ancestors)) },
    { .field = DisplayEntryField::Depth,
      .name = "depth",
      .offset = offsetof(runtime::DisplayEntry, depth),
      .size = sizeof(decltype(runtime::DisplayEntry::depth)),
      .alignment = alignof(decltype(runtime::DisplayEntry::depth)) },
    { .field = DisplayEntryField::Padding,
      .name = "padding",
      .offset = offsetof(runtime::DisplayEntry, padding),
      .size = sizeof(decltype(runtime::DisplayEntry::padding)),
      .alignment = alignof(decltype(runtime::DisplayEntry::padding)) },
});

/// runtime::FunctionDispatch's fields: what a call through a dispatch row, its host-call path and
/// loadDispatchType load.
inline constexpr auto FunctionDispatchLayout = std::to_array<ContextLayoutRow<FunctionDispatchField>>({
    { .field = FunctionDispatchField::Code,
      .name = "code",
      .offset = offsetof(runtime::FunctionDispatch, code),
      .size = sizeof(decltype(runtime::FunctionDispatch::code)),
      .alignment = alignof(decltype(runtime::FunctionDispatch::code)) },
    { .field = FunctionDispatchField::Context,
      .name = "context",
      .offset = offsetof(runtime::FunctionDispatch, context),
      .size = sizeof(decltype(runtime::FunctionDispatch::context)),
      .alignment = alignof(decltype(runtime::FunctionDispatch::context)) },
    { .field = FunctionDispatchField::TypeId,
      .name = "typeId",
      .offset = offsetof(runtime::FunctionDispatch, typeId),
      .size = sizeof(decltype(runtime::FunctionDispatch::typeId)),
      .alignment = alignof(decltype(runtime::FunctionDispatch::typeId)) },
    { .field = FunctionDispatchField::Address,
      .name = "address",
      .offset = offsetof(runtime::FunctionDispatch, address),
      .size = sizeof(decltype(runtime::FunctionDispatch::address)),
      .alignment = alignof(decltype(runtime::FunctionDispatch::address)) },
    { .field = FunctionDispatchField::TailCode,
      .name = "tailCode",
      .offset = offsetof(runtime::FunctionDispatch, tailCode),
      .size = sizeof(decltype(runtime::FunctionDispatch::tailCode)),
      .alignment = alignof(decltype(runtime::FunctionDispatch::tailCode)) },
});

/// runtime::RefSlot's fields as runtime::RefSlot::layout() places them: what a table element is read and
/// written by. The fields are private, so their rows come from the slot's own layout rather than from
/// offsetof here (rowsCoverEveryMember() does not apply); the golden pins them all the same.
inline constexpr auto RefSlotFieldLayout = std::to_array<ContextLayoutRow<RefSlotField>>({
    { .field = RefSlotField::Word,
      .name = "word",
      .offset = runtime::RefSlot::layout().wordOffset,
      .size = sizeof(uint64_t),
      .alignment = alignof(uint64_t) },
    { .field = RefSlotField::Row,
      .name = "row",
      .offset = runtime::RefSlot::layout().rowOffset,
      .size = sizeof(runtime::FunctionDispatch const*),
      .alignment = alignof(runtime::FunctionDispatch const*) },
});

/// The size of a runtime::RefSlot: a table's stride, which generated code scales an index by.
inline constexpr auto RefSlotBytes = runtime::RefSlot::layout().size;

/// Where a function of a module that reloads its context (machine::ContextReload::AfterEveryCall, P5b
/// Decision D7) keeps its InstanceContext*: a fixed offset from its frame pointer, on one architecture. The
/// function stores the pinned register there at its entry and reloads it from there after every call, since a
/// cross-instance tail call may return to it with another instance's context in the register.
struct ContextSlotRow
{
    machine::Architecture architecture; ///< The architecture; equal to the row's index.
    std::string_view name;              ///< Its name, as the golden spells it.
    int32_t frameOffset;                ///< The slot's offset from the frame pointer, in bytes.
    std::size_t size;                   ///< The slot's size: one InstanceContext*.
};

/// Every architecture's context slot, in Architecture order. The slot is the first word of the save area past
/// the frame link, so that its offset depends on no frame's size or saves: x86-64's just below the saved rbp,
/// [rbp − 8], with the callee-saved registers pushed below it; arm64's just above the frame record x29/x30,
/// [x29 + 16], with the callee-saved registers above it.
inline constexpr auto ContextSlotTable = std::to_array<ContextSlotRow>({
    { .architecture = machine::Architecture::X64,
      .name = "x64",
      .frameOffset = -8,
      .size = sizeof(InstanceContext*) },
    { .architecture = machine::Architecture::Arm64,
      .name = "arm64",
      .frameOffset = 16,
      .size = sizeof(InstanceContext*) },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ContextSlotTable)
            if (static_cast<std::size_t>(row.architecture) != index++ || row.size != machine::ContextSlotBytes
                || row.frameOffset % static_cast<int32_t>(row.size) != 0)
                return false;
        return index == machine::ArchitectureCount;
    }(),
    "ContextSlotTable must hold one row per Architecture, at its enumerator's index, each slot one aligned "
    "ContextSlotBytes word");

/// The context slot of @p architecture.
/// @param architecture The architecture.
/// @return Its ContextSlotTable row.
[[nodiscard]] constexpr ContextSlotRow const& contextSlot(machine::Architecture architecture) noexcept
{
    return ContextSlotTable[static_cast<std::size_t>(architecture)];
}

namespace detail
{
    /// Converts to any member type, in unevaluated brace initialization only: what counts a record's
    /// members (memberCount()).
    struct AnyMember
    {
        template <typename Member>
        // Declared, never defined: only asked whether the conversion exists.
        constexpr operator Member() const noexcept;
    };

    /// AnyMember, once per index of a pack.
    template <std::size_t>
    using AnyMemberAt = AnyMember;

    /// Whether @p Record brace-initializes from as many values as @p Indices has.
    template <typename Record, std::size_t... Indices>
    [[nodiscard]] consteval bool initializesFrom(std::index_sequence<Indices...> /*indices*/) noexcept
    {
        return requires { Record { AnyMemberAt<Indices> {}... }; };
    }
} // namespace detail

/// How many members @p Record, an aggregate of pointers, scalars and records of those, has: the most
/// values it brace-initializes from, each initializing one member whole.
/// @return The count.
template <typename Record, std::size_t Known = 0>
[[nodiscard]] consteval std::size_t memberCount() noexcept
{
    if constexpr (detail::initializesFrom<Record>(std::make_index_sequence<Known + 1> {}))
        return memberCount<Record, Known + 1>();
    else
        return Known;
}

/// Whether @p rows name every member of @p Record exactly: one row per field in enumerator order and
/// one per member; sorted by offset and disjoint; every gap before a row smaller than its field's
/// alignment, so no member hides in one; and the last row ending where the record does, but for the
/// padding up to the record's own alignment. A member added without a row, a row out of place and a
/// row of the wrong size each fail it.
/// @param rows The record's layout table.
/// @return Whether they cover it.
template <typename Record, typename Field, std::size_t Count>
[[nodiscard]] constexpr bool rowsCoverEveryMember(
    std::array<ContextLayoutRow<Field>, Count> const& rows) noexcept
{
    // The rest in an else: MSVC finds it unreachable (C4702) where the count differs.
    if constexpr (Count != memberCount<Record>())
        return false;
    else
    {
        auto end = std::size_t { 0 };
        auto index = std::size_t { 0 };
        for (auto const& row: rows)
        {
            if (static_cast<std::size_t>(row.field) != index || row.offset < end
                || row.offset - end >= row.alignment)
                return false;
            end = row.offset + row.size;
            ++index;
        }
        return end <= sizeof(Record) && sizeof(Record) - end < alignof(Record);
    }
}

static_assert(std::is_standard_layout_v<PendingAbrupt> && std::is_trivially_copyable_v<PendingAbrupt>);
static_assert(std::is_standard_layout_v<ResumeTarget> && std::is_trivially_copyable_v<ResumeTarget>);
static_assert(std::is_standard_layout_v<ExecutionState> && std::is_trivially_copyable_v<ExecutionState>);
/// A cache line's bytes: where execution::lineAlignedState() keeps the ExecutionState.
inline constexpr auto ExecutionStateAlignment = std::size_t { 64 };
static_assert(
    offsetof(ExecutionState, exitFramePointer) / ExecutionStateAlignment
        == (offsetof(ExecutionState, exitReturnAddress) + sizeof(std::uintptr_t) - 1)
               / ExecutionStateAlignment,
    "the exit frame pointer and return address, which one 16-byte store writes, share a cache line");
static_assert(std::is_standard_layout_v<InstanceContext> && std::is_trivially_copyable_v<InstanceContext>);
static_assert(rowsCoverEveryMember<PendingAbrupt>(PendingAbruptLayout));
static_assert(rowsCoverEveryMember<ResumeTarget>(ResumeTargetLayout));
static_assert(rowsCoverEveryMember<ExecutionState>(ExecutionStateLayout));
static_assert(rowsCoverEveryMember<InstanceContext>(InstanceContextLayout));
static_assert(rowsCoverEveryMember<runtime::MemoryView>(MemoryViewLayout));
static_assert(rowsCoverEveryMember<runtime::TableView>(TableViewLayout));
static_assert(rowsCoverEveryMember<runtime::FunctionDispatch>(FunctionDispatchLayout));
static_assert(rowsCoverEveryMember<runtime::GcHeapView>(GcHeapViewLayout));
static_assert(rowsCoverEveryMember<runtime::DisplayEntry>(DisplayEntryLayout));
static_assert(
    [] {
        auto index = std::size_t { 0 };
        auto end = std::size_t { 0 };
        for (auto const& row: RefSlotFieldLayout)
        {
            if (static_cast<std::size_t>(row.field) != index++ || row.offset < end)
                return false;
            end = row.offset + row.size;
        }
        return end == RefSlotBytes;
    }(),
    "RefSlotFieldLayout must hold one row per RefSlotField, in order of the disjoint offsets that fill a "
    "slot");

/// The row of @p field in its record's layout table.
/// @param field The field.
/// @return Its row: where generated code finds it.
[[nodiscard]] constexpr ContextLayoutRow<PendingAbruptField> const& layoutOf(
    PendingAbruptField field) noexcept
{
    return PendingAbruptLayout[static_cast<std::size_t>(field)];
}

/// @copydoc layoutOf(PendingAbruptField)
[[nodiscard]] constexpr ContextLayoutRow<ResumeTargetField> const& layoutOf(ResumeTargetField field) noexcept
{
    return ResumeTargetLayout[static_cast<std::size_t>(field)];
}

/// @copydoc layoutOf(PendingAbruptField)
[[nodiscard]] constexpr ContextLayoutRow<ExecutionStateField> const& layoutOf(
    ExecutionStateField field) noexcept
{
    return ExecutionStateLayout[static_cast<std::size_t>(field)];
}

/// Where in the execution state the component thread's context slot @p slot lies
/// (ExecutionState::contextSlots).
/// @param slot The slot, below runtime::ContextSlotCount.
/// @return Its offset in bytes.
[[nodiscard]] constexpr uint64_t contextSlotOffsetOf(uint64_t slot) noexcept
{
    return layoutOf(ExecutionStateField::ContextSlots).offset + (slot * sizeof(uint64_t));
}

/// @copydoc layoutOf(PendingAbruptField)
[[nodiscard]] constexpr ContextLayoutRow<InstanceContextField> const& layoutOf(
    InstanceContextField field) noexcept
{
    return InstanceContextLayout[static_cast<std::size_t>(field)];
}

/// @copydoc layoutOf(PendingAbruptField)
[[nodiscard]] constexpr ContextLayoutRow<MemoryViewField> const& layoutOf(MemoryViewField field) noexcept
{
    return MemoryViewLayout[static_cast<std::size_t>(field)];
}

/// @copydoc layoutOf(PendingAbruptField)
[[nodiscard]] constexpr ContextLayoutRow<TableViewField> const& layoutOf(TableViewField field) noexcept
{
    return TableViewLayout[static_cast<std::size_t>(field)];
}

/// @copydoc layoutOf(PendingAbruptField)
[[nodiscard]] constexpr ContextLayoutRow<FunctionDispatchField> const& layoutOf(
    FunctionDispatchField field) noexcept
{
    return FunctionDispatchLayout[static_cast<std::size_t>(field)];
}

/// @copydoc layoutOf(PendingAbruptField)
[[nodiscard]] constexpr ContextLayoutRow<GcHeapViewField> const& layoutOf(GcHeapViewField field) noexcept
{
    return GcHeapViewLayout[static_cast<std::size_t>(field)];
}

/// @copydoc layoutOf(PendingAbruptField)
[[nodiscard]] constexpr ContextLayoutRow<DisplayEntryField> const& layoutOf(DisplayEntryField field) noexcept
{
    return DisplayEntryLayout[static_cast<std::size_t>(field)];
}

/// @copydoc layoutOf(PendingAbruptField)
[[nodiscard]] constexpr ContextLayoutRow<RefSlotField> const& layoutOf(RefSlotField field) noexcept
{
    return RefSlotFieldLayout[static_cast<std::size_t>(field)];
}

} // namespace isoline::compiler
