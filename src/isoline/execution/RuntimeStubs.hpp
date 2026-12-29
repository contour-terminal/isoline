// SPDX-License-Identifier: Apache-2.0
#pragma once

// The runtime stubs: what generated code calls for work it does not inline (compiler::RuntimeStub), through
// ExecutionState::stubs. Each is a non-member, noexcept function of the host convention taking the execution
// state, the instance context and its operands as 64-bit words, and returning a compiler::StubResult: its
// status and its value (P5 Decision "Calling conventions are rows", I8). None traps or jumps: a stub that
// fails records its Abrupt in the executor's record and returns StubStatus::Pending, and generated code
// leaves through the trampoline's trap exit (Decision "Traps never skip a C++ frame"). A stub whose exception
// a compiled frame catches (Throw, ThrowReference, CallHost of a host that threw: unwind()) writes
// ExecutionState::resume and returns StubStatus::Resume, and generated code jumps there itself (P5b D15).
//
// RuntimeStubTable holds one row per stub, in RuntimeStub's order: its name, whether it settles the execution
// budget around its work, and its entry. A stub that Settles gives the lease generated code counts down back
// to the store before it polls, charges or calls out (PollGate::settle()), and lends it again before it
// returns, whatever it returns (Decision "The execution budget is lent through P4's PollGate").

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/SharedBulk.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::execution
{

class CompiledModuleCode;

/// What a stub returns as StubResult::status, zero-extended to the 64-bit word generated code tests whole: no
/// narrower part of the word is left unspecified at the boundary (I8).
enum class StubStatus : uint8_t
{
    Continue, ///< The stub did its work; generated code goes on.
    Pending,  ///< ExecutionState::pending holds PendingKind::StubAbrupt; the Abrupt is in the ExecutorRecord.
    /// A compiled frame catches the stub's exception: generated code is to go on where
    /// ExecutionState::resume says (compiler::ResumeTarget), never past the stub's call. Returned only by the
    /// stubs that unwind, where a frame's try_table catches: both targets' lowerings take it (P5b Tasks 14
    /// and 15).
    Resume,
};

static_assert(std::to_underlying(StubStatus::Continue) == compiler::StubSucceeded,
              "generated code takes StubSucceeded for a stub that did its work");
static_assert(std::to_underlying(StubStatus::Resume) == compiler::StubResumed,
              "generated code takes StubResumed for a stub whose exception a compiled frame catches");

/// The Ref a word of generated code holds: kind | heap.kind << 8 | address << 32 (P5 Decision "Types"), as a
/// table element, a stub's operand or a root cell (CompiledRoots) holds it.
/// @param word The word.
/// @return The Ref.
[[nodiscard]] runtime::Ref decodeReferenceWord(uint64_t word) noexcept;

/// The word generated code holds @p ref in: decodeReferenceWord()'s inverse.
/// @param ref The Ref.
/// @return Its word.
[[nodiscard]] uint64_t encodeReferenceWord(runtime::Ref const& ref) noexcept;

/// Whether a stub settles the execution budget around its work.
enum class Settles : uint8_t
{
    No,  ///< A leaf: it neither polls nor charges, so the lease stays lent.
    Yes, ///< It settles the lease first and lends it again before it returns.
    /// It polls, but charges nothing else and calls nothing that polls, and it may suspend its stack's fiber
    /// on a store whose waits suspend (runtime::WaitPolicy::Suspend): it settles only on an observed store,
    /// whose polls go through Store::poll(), and on one whose waits suspend, as only a settled budget is
    /// switched. On any other the poll counts down the lent countdown itself, as generated code's own polls
    /// do (PollGate's Direct path), so the lease stays lent. A wait.
    WhenObservedOrSuspends,
};

/// Whether a stub may switch the store's stack (P12 D6): run a host function that suspends the fiber it runs
/// on, or resumes another, so that other stacks' compiled invocations run, and sit suspended, while it waits.
enum class StackSwitch : uint8_t
{
    Never, ///< It runs to its end on the stack that called it, and nothing else runs meanwhile.
    /// It may: its call keeps the stack's per-stack state of ExecutionState on its own frame and restores it
    /// before it returns (StubCall). Only a stub that Settles::Yes may, as only a settled budget is switched.
    MayYield,
    /// It may only on a store whose waits suspend (runtime::WaitPolicy::Suspend), as MayYield there, and
    /// never elsewhere: a wait, which keeps its fast path on every other store. Only a stub that
    /// Settles::WhenObservedOrSuspends may, which settles on exactly such a store.
    WhenSuspends,
};

/// The executor's per-store record, which ExecutionState::executorState points at: what the stubs reach the
/// store through. One per store and executor, shared by the invocations host functions nest.
struct ExecutorRecord
{
    runtime::Store* store = nullptr;            ///< The store.
    runtime::ICodeExecutor* executor = nullptr; ///< What runs the guest a host function invokes again.
    runtime::PollGate* gate = nullptr;          ///< The store's poll gate, which lends and settles.
    /// Every module's code the executor runs, which the stubs that unwind walk compiled frames by (unwind()).
    CompiledCodeIndex const* codeIndex = nullptr;
    /// The alternate signal stacks a thread resuming the store's compiled code must have prepared
    /// (CompiledExecutorConfig::preparedThreads); null where no thread needs preparing.
    platform::IAlternateStack const* preparedThreads = nullptr;
    /// The executor's stack bounds, whose thread key tells a call that may switch stacks that it came back on
    /// the thread it left (StubCall::mayYield()); null where none is known.
    IStackBounds const* stackBounds = nullptr;
    /// Per instance address, the code of each instance the executor prepared; null for the others. What the
    /// thread a StackSwitch::MayYield call returns on synchronizes itself through before the calling code
    /// goes on (CompiledModuleCode::synchronizeThisThread()): it may have come back on another thread, a
    /// fiber resumed there, and go on to call code sealed while it was away.
    std::vector<CompiledModuleCode const*> instanceCode {};
    runtime::Lease lent {};                   ///< The lease outstanding: what the gate last lent.
    std::optional<runtime::Abrupt> abrupt {}; ///< The Abrupt of the stub that returned Pending last.
    /// What ExecutionState::hostScratch points at: max(params, results) cells of the widest host function of
    /// the store seen so far, and the params of its widest tag plus one, which a throw's payload crosses in
    /// and a landing pad's payload and exnref (coverHostScratch(), compiler::caughtScratchCellsOf()).
    std::vector<runtime::RawValue> hostScratch {};
    /// How many of the store's functions coverHostScratch() has looked at: the store only adds functions,
    /// so each is looked at once.
    std::size_t functionsCovered = 0;
    /// How many of the store's tags coverHostScratch() has looked at: the store only adds tags.
    std::size_t tagsCovered = 0;
    /// The widest operands a GC instruction of an instance the executor prepared hands the AllocateObject and
    /// BulkArray stubs through the scratch (compiler::aggregateScratchCellsOf()), which coverHostScratch()
    /// covers too (P20b).
    std::size_t aggregateCells = 0;
};

/// What generated code left pending, as the invocation's Abrupt; takes the record's where a stub left it.
/// @param pending What is pending: a trap or a stub's Abrupt (Require).
/// @param record The executor's record.
/// @return How the invocation ended.
[[nodiscard]] runtime::Abrupt abruptOf(compiler::PendingAbrupt const& pending, ExecutorRecord& record);

/// What is left of a store-wide count an entry started from with @p atEntry left, once other stacks gained
/// @p foreign of it (or gave it back, negative) while this one waited in host calls (P12 D6).
/// @param atEntry What was left at the entry.
/// @param foreign What other stacks gained since.
/// @param limit The count's limit: what is left never exceeds it.
/// @return What is left now.
[[nodiscard]] uint64_t leftAfterOthers(uint64_t atEntry, int64_t foreign, uint64_t limit) noexcept;

/// Grows @p record's host-call scratch to cover every host function and every tag its store holds, looking
/// only at those added since the last call, and points @p state at it. What an entry into generated code
/// calls before it lends, and the CallHost stub after its host returns: the only ways a store gains a host
/// function or a tag while generated code runs, so that the scratch is never narrower than a host function
/// generated code can reach, nor than a payload it can throw (P5b D15). Growing moves the scratch; generated
/// code and the stubs read ExecutionState::hostScratch again after every call into the runtime, so none holds
/// the old one.
/// @param state The execution state.
/// @param record Its record.
/// @throws std::bad_alloc when the host has no memory for a wider scratch; the scratch is left as it was.
void coverHostScratch(compiler::ExecutionState& state, ExecutorRecord& record);

/// Whether @p record's store holds a function or a tag coverHostScratch() has not looked at yet: the question
/// every entry into generated code asks, inline, so that only an entry after the store grew pays for the call
/// (a host-to-guest call otherwise paid 36 instructions more for coverHostScratch() and Store::tagCount()).
/// The answer is never stale: the store only adds functions and tags, and coverHostScratch() is the only
/// writer of ExecutionState::hostScratch, so a store that has not grown leaves the scratch as it last was.
/// @param record The record.
/// @return Whether the store has outgrown what the scratch was last sized for.
[[nodiscard]] inline bool storeOutgrewHostScratch(ExecutorRecord const& record) noexcept
{
    return record.functionsCovered != record.store->functionCount()
           || record.tagsCovered != record.store->tagCount()
           || record.aggregateCells > record.hostScratch.size();
}

namespace detail
{
    /// One operand word of a stub.
    template <std::size_t>
    using StubWord = uint64_t;

    template <typename Indices>
    struct StubFunctionOf;

    template <std::size_t... Indices>
    struct StubFunctionOf<std::index_sequence<Indices...>>
    {
        using Type = compiler::StubResult (*)(compiler::ExecutionState*,
                                              compiler::InstanceContext const*,
                                              StubWord<Indices>...) noexcept;
    };
} // namespace detail

/// The type of a stub of @p Operands operand words.
template <std::size_t Operands>
using StubFunction = detail::StubFunctionOf<std::make_index_sequence<Operands>>::Type;

/// A stub's entry, typed by how many operand words it takes: what RuntimeStubTable holds, so that the table
/// is a constant and each stub keeps its own signature.
using StubEntry = std::variant<StubFunction<0>,
                               StubFunction<1>,
                               StubFunction<2>,
                               StubFunction<3>,
                               StubFunction<4>,
                               StubFunction<5>>;

/// How many operand words @p entry's stub takes.
[[nodiscard]] constexpr std::size_t operandCountOf(StubEntry const& entry) noexcept
{
    return entry.index();
}

/// The address generated code calls @p entry's stub at.
[[nodiscard]] void const* entryAddress(StubEntry const& entry) noexcept;

/// One runtime stub.
struct RuntimeStubRow
{
    compiler::RuntimeStub stub; ///< The stub; equal to the row's index.
    std::string_view name;      ///< Its name.
    Settles settles;            ///< Whether it settles the budget around its work.
    StackSwitch stackSwitch;    ///< Whether it may switch the store's stack while it works.
    StubEntry entry;            ///< Its function.
};

// The stubs, each with the operands compiler::RuntimeStub's documentation lists, in that order.

/// PollSlow: a poll's slow path at PollSite @p site, through the gate (Store::poll() on an observed
/// store).
compiler::StubResult pollSlow(compiler::ExecutionState* state,
                              compiler::InstanceContext const* context,
                              uint64_t site) noexcept;

/// MemoryGrow: grows memory @p memory by @p delta pages (Store::growMemory()); its value is the old size
/// in pages, or all ones once refused.
compiler::StubResult memoryGrow(compiler::ExecutionState* state,
                                compiler::InstanceContext const* context,
                                uint64_t memory,
                                uint64_t delta) noexcept;

/// MemoryFill: memory.fill (runtime::fillItems()).
compiler::StubResult memoryFill(compiler::ExecutionState* state,
                                compiler::InstanceContext const* context,
                                uint64_t memory,
                                uint64_t destination,
                                uint64_t value,
                                uint64_t count) noexcept;

/// MemoryCopy: memory.copy (runtime::copyItems()). A copy of one granule at most (1 to BulkPollBytes bytes),
/// within both memories, with a step left in the lease and no interrupt raised, takes its granule's step
/// from the lease in place and copies without settling it (copyOneGranule()): the same check, poll and copy
/// in the same order, as a loop's poll takes its step inline. Every other copy settles and copies by
/// copyItems().
compiler::StubResult memoryCopy(compiler::ExecutionState* state,
                                compiler::InstanceContext const* context,
                                uint64_t destinationMemory,
                                uint64_t sourceMemory,
                                uint64_t destination,
                                uint64_t source,
                                uint64_t count) noexcept;

/// ExecutionState::copyBytes: memmove, the copy memory.copy's fast path in generated code makes once its
/// checks passed inline (memoryCopy()'s one-granule path, the same checks in the same order).
/// @param to Where the bytes go.
/// @param from Where they come from; the ranges may overlap.
/// @param count How many.
/// @return @p to.
void* copyBytes(void* to, void const* from, std::size_t count) noexcept;

/// ExecutionState::copyStored: memoryCopy() on the five operands ExecutionState::stubOperands holds, which
/// generated code stores where its inline checks send the copy out of line.
/// @return The stub's status alone (StubResult::status): StubSucceeded, or its Abrupt left pending.
uint64_t memoryCopyStored(compiler::ExecutionState* state, compiler::InstanceContext const* context) noexcept;

/// MemoryInit: memory.init (runtime::copySegment()); a dropped segment is empty.
compiler::StubResult memoryInit(compiler::ExecutionState* state,
                                compiler::InstanceContext const* context,
                                uint64_t segment,
                                uint64_t memory,
                                uint64_t destination,
                                uint64_t source,
                                uint64_t count) noexcept;

/// DataDrop: data.drop.
compiler::StubResult dataDrop(compiler::ExecutionState* state,
                              compiler::InstanceContext const* context,
                              uint64_t segment) noexcept;

/// TableGrow: grows table @p table by @p delta slots of @p initial, a Ref's word (Store::growTable());
/// its value is the old size, or all ones once refused.
compiler::StubResult tableGrow(compiler::ExecutionState* state,
                               compiler::InstanceContext const* context,
                               uint64_t table,
                               uint64_t initial,
                               uint64_t delta) noexcept;

/// TableFill: table.fill of @p value, a Ref's word (runtime::fillItems()).
compiler::StubResult tableFill(compiler::ExecutionState* state,
                               compiler::InstanceContext const* context,
                               uint64_t table,
                               uint64_t destination,
                               uint64_t value,
                               uint64_t count) noexcept;

/// TableCopy: table.copy (runtime::copyItems()).
compiler::StubResult tableCopy(compiler::ExecutionState* state,
                               compiler::InstanceContext const* context,
                               uint64_t destinationTable,
                               uint64_t sourceTable,
                               uint64_t destination,
                               uint64_t source,
                               uint64_t count) noexcept;

/// TableInit: table.init (runtime::copySegment()); a dropped segment is empty.
compiler::StubResult tableInit(compiler::ExecutionState* state,
                               compiler::InstanceContext const* context,
                               uint64_t segment,
                               uint64_t table,
                               uint64_t destination,
                               uint64_t source,
                               uint64_t count) noexcept;

/// ElementDrop: elem.drop.
compiler::StubResult elementDrop(compiler::ExecutionState* state,
                                 compiler::InstanceContext const* context,
                                 uint64_t segment) noexcept;

/// TableGet: table.get of an imported table; its value is the element's word.
compiler::StubResult tableGet(compiler::ExecutionState* state,
                              compiler::InstanceContext const* context,
                              uint64_t table,
                              uint64_t index) noexcept;

/// TableSet: table.set of an imported table, @p value a Ref's word.
compiler::StubResult tableSet(compiler::ExecutionState* state,
                              compiler::InstanceContext const* context,
                              uint64_t table,
                              uint64_t index,
                              uint64_t value) noexcept;

/// The executor's frame around a typed context callable's call (runtime::TypedHostFrame::runContext):
/// CallHost's, the budget settled, runtime::callTypedHost() run as a call that may switch stacks, a thrown
/// exception unwound from the exit frame the host-call path recorded, and the host scratch covered after.
/// @return runtime::TypedHostContextReturned, TypedHostPending or TypedHostResumed.
runtime::TypedHostResult runTypedContext(runtime::TypedHostFrame* frame,
                                         uint64_t cost,
                                         runtime::TypedHostBody body,
                                         void* data) noexcept;

/// TypedHostFailed: a typed leaf host function's abrupt end, which its thunk left in the executor's record
/// (ExecutionState::typedHostFrame's abrupt slot, ExecutorRecord::abrupt), pending. Generated code calls it
/// after the call's HostReturn poll, whose own trap, if any, has replaced it.
compiler::StubResult typedHostFailed(compiler::ExecutionState* state,
                                     compiler::InstanceContext const* context) noexcept;

/// CallHost: the FunctionEntry poll, then host function @p function through runtime::callHostFunction()
/// (but a `context.get` or `context.set` is made by runtime::callContextSlot(), with no poll and no frame),
/// its arguments decoded from ExecutionState::hostScratch, its results encoded back into it once the scratch
/// covers whatever host function the host added (coverHostScratch()). The arguments and results live in a
/// buffer of the call's own, never shared with the calls a host nests; the host memory that takes past its
/// inline cells, or a wider scratch, is refused with Trap{CallStackExhausted} (a resource exhausted, as the
/// spec allows), never by terminating. An exception the host throws (runtime::Thrown) unwinds from the exit
/// frame, the dispatched call's site that took the host path, as Throw's does.
compiler::StubResult callHost(compiler::ExecutionState* state,
                              compiler::InstanceContext const* context,
                              uint64_t function) noexcept;

/// FloatRound: the rounding @p operation (a compiler::FloatRoundOperation) of the float bits @p bits, by
/// numerics::, as both interpreters round; its value is the rounded bits.
compiler::StubResult floatRound(compiler::ExecutionState* state,
                                compiler::InstanceContext const* context,
                                uint64_t operation,
                                uint64_t bits) noexcept;

/// VectorFusedMultiplyAdd: the fused multiply-add @p operation (a compiler::FusedMultiplyAddOperation) of one
/// 64-bit half @p a, @p b and @p c of its three vectors, by numerics:: (relaxed madd's choice 0, fused); its
/// value is that half of the result.
compiler::StubResult vectorFusedMultiplyAdd(compiler::ExecutionState* state,
                                            compiler::InstanceContext const* context,
                                            uint64_t operation,
                                            uint64_t a,
                                            uint64_t b,
                                            uint64_t c) noexcept;

/// VectorSwizzle: i8x16.swizzle of the vector of low and high halves @p low and @p high by the eight indices
/// of @p indices, by numerics::; its value is the eight bytes those indices select (0 for one of 16 or more).
compiler::StubResult vectorSwizzle(compiler::ExecutionState* state,
                                   compiler::InstanceContext const* context,
                                   uint64_t low,
                                   uint64_t high,
                                   uint64_t indices) noexcept;

/// AtomicWait32: memory.atomic.wait32 at @p address + @p offset of memory @p memory: its checks in
/// runtime::AtomicTrapOrderTable's order (an unshared memory traps ExpectedSharedMemory), its AtomicWait
/// poll, then the store's wait for @p expected's low 32 bits (Store::atomicWait()); its value is the result
/// code (runtime::WaitOutcomeTable).
compiler::StubResult atomicWait32(compiler::ExecutionState* state,
                                  compiler::InstanceContext const* context,
                                  uint64_t memory,
                                  uint64_t address,
                                  uint64_t offset,
                                  uint64_t expected,
                                  uint64_t timeout) noexcept;

/// AtomicWait64: memory.atomic.wait64, as atomicWait32() of a 64-bit @p expected.
compiler::StubResult atomicWait64(compiler::ExecutionState* state,
                                  compiler::InstanceContext const* context,
                                  uint64_t memory,
                                  uint64_t address,
                                  uint64_t offset,
                                  uint64_t expected,
                                  uint64_t timeout) noexcept;

/// AtomicNotify: memory.atomic.notify at @p address + @p offset of memory @p memory: its checks in
/// runtime::AtomicTrapOrderTable's order, then the wake of up to @p count waiters in FIFO order; its value is
/// how many it woke, 0 on an unshared memory, which has none. Its Atomic poll is generated code's, before it.
compiler::StubResult atomicNotify(compiler::ExecutionState* state,
                                  compiler::InstanceContext const* context,
                                  uint64_t memory,
                                  uint64_t address,
                                  uint64_t offset,
                                  uint64_t count) noexcept;

/// SharedMemoryFill: memory.fill of a shared memory (runtime::fillSharedBytes()), its length read now.
compiler::StubResult sharedMemoryFill(compiler::ExecutionState* state,
                                      compiler::InstanceContext const* context,
                                      uint64_t memory,
                                      uint64_t destination,
                                      uint64_t value,
                                      uint64_t count) noexcept;

/// SharedMemoryCopy: memory.copy of which either memory is shared (runtime::copySharedBytes()), both
/// lengths read now.
compiler::StubResult sharedMemoryCopy(compiler::ExecutionState* state,
                                      compiler::InstanceContext const* context,
                                      uint64_t destinationMemory,
                                      uint64_t sourceMemory,
                                      uint64_t destination,
                                      uint64_t source,
                                      uint64_t count) noexcept;

/// ExecutionState::sharedCopyStored: sharedMemoryCopy() on the five operands ExecutionState::stubOperands
/// holds, as memoryCopyStored() calls memoryCopy(): where a shared copy's inline checks send it out of line.
/// @return The stub's status alone (StubResult::status): StubSucceeded, or its Abrupt left pending.
uint64_t sharedMemoryCopyStored(compiler::ExecutionState* state,
                                compiler::InstanceContext const* context) noexcept;

/// ExecutionState::fillStored: memoryFill() on the four operands ExecutionState::stubOperands holds (memory,
/// destination, value, count), which generated code stores where its inline checks send the fill out of line.
/// @return The stub's status alone (StubResult::status): StubSucceeded, or its Abrupt left pending.
uint64_t memoryFillStored(compiler::ExecutionState* state, compiler::InstanceContext const* context) noexcept;

/// ExecutionState::sharedFillStored: sharedMemoryFill() on the stored operands, as memoryFillStored().
/// @return The stub's status alone (StubResult::status): StubSucceeded, or its Abrupt left pending.
uint64_t sharedMemoryFillStored(compiler::ExecutionState* state,
                                compiler::InstanceContext const* context) noexcept;

/// SharedMemoryInit: memory.init of a shared memory (runtime::copySegmentToShared()); a dropped segment is
/// empty.
compiler::StubResult sharedMemoryInit(compiler::ExecutionState* state,
                                      compiler::InstanceContext const* context,
                                      uint64_t segment,
                                      uint64_t memory,
                                      uint64_t destination,
                                      uint64_t source,
                                      uint64_t count) noexcept;

/// Throw: throw of the tag at index @p tag of the calling instance (InstanceContext::tags): allocates its
/// exception (Store::addException(), whose sweep may poll), its payload decoded from
/// ExecutionState::hostScratch by the tag's params, which coverHostScratch() made wide enough. A full arena,
/// or a sweep's poll, leaves its trap pending; the host memory the payload or the arena takes, refused,
/// leaves Trap{CallStackExhausted} pending, as CallHost's does, never terminating. The sweep reads the
/// invocation's compiled frames' roots (CompiledRoots). The exception then unwinds from the exit frame
/// (unwind()): StubStatus::Resume where a frame catches it, else its Abrupt pending, Thrown where none does.
compiler::StubResult throwException(compiler::ExecutionState* state,
                                    compiler::InstanceContext const* context,
                                    uint64_t tag) noexcept;

/// ThrowReference: throw_ref of the exnref whose word is @p reference: a null leaves
/// Trap{NullExceptionReference} pending; otherwise its exception, live (checked), unwinds as Throw's does.
compiler::StubResult throwReference(compiler::ExecutionState* state,
                                    compiler::InstanceContext const* context,
                                    uint64_t reference) noexcept;

/// AllocateObject: the GC allocation @p opcode (a binary::Opcode: struct.new, struct.new_default or an
/// array.new form) of immediates @p a and @p b, executed as the reference interpreter executes it
/// (reference::executeAggregate()) on its operands, decoded from ExecutionState::hostScratch by the types the
/// instruction takes and rooted while it runs (a garbagecollection::VectorRoots); its value is the new
/// object's Ref word. Its exit frame recorded, a collection it runs reads the compiled frames' roots.
compiler::StubResult allocateObject(compiler::ExecutionState* state,
                                    compiler::InstanceContext const* context,
                                    uint64_t opcode,
                                    uint64_t a,
                                    uint64_t b) noexcept;

/// BulkArray: the bulk array instruction @p opcode (array.fill, array.copy, array.init_data or
/// array.init_elem) of immediates @p a and @p b, on the operands ExecutionState::hostScratch holds, as
/// allocateObject() executes an allocation.
compiler::StubResult bulkArray(compiler::ExecutionState* state,
                               compiler::InstanceContext const* context,
                               uint64_t opcode,
                               uint64_t a,
                               uint64_t b) noexcept;

/// CastSlow: whether the TypeId @p sub is the TypeId @p super or declared below it
/// (runtime::Store::isTypeSubtype()); its value is 1 or 0.
compiler::StubResult castSlow(compiler::ExecutionState* state,
                              compiler::InstanceContext const* context,
                              uint64_t sub,
                              uint64_t super) noexcept;

/// CopyElements: memmove of @p bytes from the heap's offset @p source to its offset @p destination, an
/// array.copy's copy whose checks and step the code took inline; it never fails.
compiler::StubResult copyElements(compiler::ExecutionState* state,
                                  compiler::InstanceContext const* context,
                                  uint64_t destination,
                                  uint64_t source,
                                  uint64_t bytes) noexcept;

/// Every runtime stub, in compiler::RuntimeStub's order.
inline constexpr auto RuntimeStubTable = std::to_array<RuntimeStubRow>({
    { compiler::RuntimeStub::PollSlow, "PollSlow", Settles::Yes, StackSwitch::Never, &pollSlow },
    { compiler::RuntimeStub::MemoryGrow, "MemoryGrow", Settles::No, StackSwitch::Never, &memoryGrow },
    { compiler::RuntimeStub::MemoryFill, "MemoryFill", Settles::Yes, StackSwitch::Never, &memoryFill },
    { compiler::RuntimeStub::MemoryCopy, "MemoryCopy", Settles::Yes, StackSwitch::Never, &memoryCopy },
    { compiler::RuntimeStub::MemoryInit, "MemoryInit", Settles::Yes, StackSwitch::Never, &memoryInit },
    { compiler::RuntimeStub::DataDrop, "DataDrop", Settles::No, StackSwitch::Never, &dataDrop },
    { compiler::RuntimeStub::TableGrow, "TableGrow", Settles::No, StackSwitch::Never, &tableGrow },
    { compiler::RuntimeStub::TableFill, "TableFill", Settles::Yes, StackSwitch::Never, &tableFill },
    { compiler::RuntimeStub::TableCopy, "TableCopy", Settles::Yes, StackSwitch::Never, &tableCopy },
    { compiler::RuntimeStub::TableInit, "TableInit", Settles::Yes, StackSwitch::Never, &tableInit },
    { compiler::RuntimeStub::ElementDrop, "ElementDrop", Settles::No, StackSwitch::Never, &elementDrop },
    { compiler::RuntimeStub::TableGet, "TableGet", Settles::No, StackSwitch::Never, &tableGet },
    { compiler::RuntimeStub::TableSet, "TableSet", Settles::No, StackSwitch::Never, &tableSet },
    { compiler::RuntimeStub::CallHost, "CallHost", Settles::Yes, StackSwitch::MayYield, &callHost },
    { compiler::RuntimeStub::FloatRound, "FloatRound", Settles::No, StackSwitch::Never, &floatRound },
    { compiler::RuntimeStub::AtomicWait32,
      "AtomicWait32",
      Settles::WhenObservedOrSuspends,
      StackSwitch::WhenSuspends,
      &atomicWait32 },
    { compiler::RuntimeStub::AtomicWait64,
      "AtomicWait64",
      Settles::WhenObservedOrSuspends,
      StackSwitch::WhenSuspends,
      &atomicWait64 },
    { compiler::RuntimeStub::AtomicNotify, "AtomicNotify", Settles::No, StackSwitch::Never, &atomicNotify },
    { compiler::RuntimeStub::SharedMemoryFill,
      "SharedMemoryFill",
      Settles::Yes,
      StackSwitch::Never,
      &sharedMemoryFill },
    { compiler::RuntimeStub::SharedMemoryCopy,
      "SharedMemoryCopy",
      Settles::Yes,
      StackSwitch::Never,
      &sharedMemoryCopy },
    { compiler::RuntimeStub::SharedMemoryInit,
      "SharedMemoryInit",
      Settles::Yes,
      StackSwitch::Never,
      &sharedMemoryInit },
    { compiler::RuntimeStub::Throw, "Throw", Settles::Yes, StackSwitch::Never, &throwException },
    { compiler::RuntimeStub::ThrowReference,
      "ThrowReference",
      Settles::Yes,
      StackSwitch::Never,
      &throwReference },
    { compiler::RuntimeStub::VectorFusedMultiplyAdd,
      "VectorFusedMultiplyAdd",
      Settles::No,
      StackSwitch::Never,
      &vectorFusedMultiplyAdd },
    { compiler::RuntimeStub::VectorSwizzle,
      "VectorSwizzle",
      Settles::No,
      StackSwitch::Never,
      &vectorSwizzle },
    { compiler::RuntimeStub::TypedHostFailed,
      "TypedHostFailed",
      Settles::No,
      StackSwitch::Never,
      &typedHostFailed },
    { compiler::RuntimeStub::AllocateObject,
      "AllocateObject",
      Settles::Yes,
      StackSwitch::Never,
      &allocateObject },
    { compiler::RuntimeStub::BulkArray, "BulkArray", Settles::Yes, StackSwitch::Never, &bulkArray },
    { compiler::RuntimeStub::CastSlow, "CastSlow", Settles::No, StackSwitch::Never, &castSlow },
    { compiler::RuntimeStub::CopyElements, "CopyElements", Settles::No, StackSwitch::Never, &copyElements },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: RuntimeStubTable)
            if (static_cast<std::size_t>(row.stub) != index++)
                return false;
        return index == static_cast<std::size_t>(compiler::LastRuntimeStub) + 1;
    }(),
    "RuntimeStubTable must hold one row per RuntimeStub, at the index of its enumerator");

static_assert(
    [] {
        for (auto const& row: RuntimeStubTable)
            if ((row.stackSwitch == StackSwitch::MayYield && row.settles != Settles::Yes)
                || (row.stackSwitch == StackSwitch::WhenSuspends
                    && row.settles != Settles::WhenObservedOrSuspends))
                return false;
        return true;
    }(),
    "a stub that may switch the store's stack settles the budget: only a settled budget is switched");

/// The row of @p stub.
[[nodiscard]] constexpr RuntimeStubRow const& rowOf(compiler::RuntimeStub stub) noexcept
{
    return RuntimeStubTable[static_cast<std::size_t>(stub)];
}

/// A helper generated code calls through a field of ExecutionState of its own, outside the stubs' shape:
/// memory.copy's fast path calls memmove, and its slow path a stub whose operands it stored. Each runs on the
/// stub reserve as a stub does (StackBounds.stubReserveCoversEveryStub measures them too). A shared memory's
/// fast path calls the shared copy kernel where it copies backward. memory.fill's fast path calls the fill
/// at the host's tier, and its slow path a stub whose operands it stored, alike.
enum class RuntimeHelper : uint8_t
{
    CopyBytes,        ///< ExecutionState::copyBytes: copyBytes().
    CopyStored,       ///< ExecutionState::copyStored: memoryCopyStored().
    SharedCopyStored, ///< ExecutionState::sharedCopyStored: sharedMemoryCopyStored().
    SharedCopyBytes,  ///< ExecutionState::sharedCopyBytes: runtime::sharedCopy(), which runs the kernel entry
                      ///< the state holds (runtime::hostSharedCopyEntry()).
    FillStored,       ///< ExecutionState::fillStored: memoryFillStored().
    SharedFillStored, ///< ExecutionState::sharedFillStored: sharedMemoryFillStored().
    FillBytes,        ///< ExecutionState::fillBytes: runtime::unsharedFill(), which runs the entry the state
                      ///< holds (runtime::hostUnsharedFillEntry()).
    SharedFillBytes,  ///< ExecutionState::sharedFillBytes: runtime::sharedFill(), likewise
                      ///< (runtime::hostSharedFillEntry()).
};

/// The last RuntimeHelper enumerator, for checking RuntimeHelperTable's size.
inline constexpr auto LastRuntimeHelper = RuntimeHelper::SharedFillBytes;

/// A helper's entry: the type of its ExecutionState field, at the index of its RuntimeHelper (two fields of
/// one type are two alternatives, so a row names its alternative by index).
using HelperEntry = std::variant<decltype(compiler::ExecutionState::copyBytes),
                                 decltype(compiler::ExecutionState::copyStored),
                                 decltype(compiler::ExecutionState::sharedCopyStored),
                                 decltype(compiler::ExecutionState::sharedCopyBytes),
                                 decltype(compiler::ExecutionState::fillStored),
                                 decltype(compiler::ExecutionState::sharedFillStored),
                                 decltype(compiler::ExecutionState::fillBytes),
                                 decltype(compiler::ExecutionState::sharedFillBytes)>;

/// One runtime helper.
struct RuntimeHelperRow
{
    RuntimeHelper helper;  ///< The helper; equal to the row's index.
    std::string_view name; ///< Its name, its ExecutionState field's.
    HelperEntry entry;     ///< Its function.
};

/// Every runtime helper, in RuntimeHelper's order.
inline constexpr auto RuntimeHelperTable = std::to_array<RuntimeHelperRow>({
    { RuntimeHelper::CopyBytes, "copyBytes", HelperEntry { std::in_place_index<0>, &copyBytes } },
    { RuntimeHelper::CopyStored, "copyStored", HelperEntry { std::in_place_index<1>, &memoryCopyStored } },
    { RuntimeHelper::SharedCopyStored,
      "sharedCopyStored",
      HelperEntry { std::in_place_index<2>, &sharedMemoryCopyStored } },
    { RuntimeHelper::SharedCopyBytes,
      "sharedCopyBytes",
      HelperEntry { std::in_place_index<3>, &runtime::sharedCopy } },
    { RuntimeHelper::FillStored, "fillStored", HelperEntry { std::in_place_index<4>, &memoryFillStored } },
    { RuntimeHelper::SharedFillStored,
      "sharedFillStored",
      HelperEntry { std::in_place_index<5>, &sharedMemoryFillStored } },
    { RuntimeHelper::FillBytes, "fillBytes", HelperEntry { std::in_place_index<6>, &runtime::unsharedFill } },
    { RuntimeHelper::SharedFillBytes,
      "sharedFillBytes",
      HelperEntry { std::in_place_index<7>, &runtime::sharedFill } },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: RuntimeHelperTable)
            if (static_cast<std::size_t>(row.helper) != index++)
                return false;
        return index == static_cast<std::size_t>(LastRuntimeHelper) + 1;
    }(),
    "RuntimeHelperTable must hold one row per RuntimeHelper, at the index of its enumerator");

/// The entry of @p Helper, typed as its ExecutionState field.
template <RuntimeHelper Helper>
[[nodiscard]] constexpr auto helperEntry() noexcept
{
    return std::get<static_cast<std::size_t>(Helper)>(
        RuntimeHelperTable[static_cast<std::size_t>(Helper)].entry);
}

static_assert(helperEntry<RuntimeHelper::CopyBytes>() == &copyBytes
                  && helperEntry<RuntimeHelper::CopyStored>() == &memoryCopyStored
                  && helperEntry<RuntimeHelper::SharedCopyStored>() == &sharedMemoryCopyStored
                  && helperEntry<RuntimeHelper::SharedCopyBytes>() == &runtime::sharedCopy
                  && helperEntry<RuntimeHelper::FillStored>() == &memoryFillStored
                  && helperEntry<RuntimeHelper::SharedFillStored>() == &sharedMemoryFillStored
                  && helperEntry<RuntimeHelper::FillBytes>() == &runtime::unsharedFill
                  && helperEntry<RuntimeHelper::SharedFillBytes>() == &runtime::sharedFill,
              "each helper's entry is its alternative of HelperEntry, in RuntimeHelper's order");

/// Every stub's entry, by RuntimeStub: what ExecutionState::stubs points at. Built once, and fixed for the
/// process's lifetime.
[[nodiscard]] std::span<void const* const> stubEntries() noexcept;

} // namespace isoline::execution
