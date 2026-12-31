// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <span>

#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/ListCapacity.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/SaturatedArithmetic.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::interpreter
{

/// The fewest slots an invocation's first slot chunk holds: what each nested invocation costs at least
/// (docs/interpreter.md, "Calls, frames and the slot stack"). A frame that needs more gets a chunk of
/// its own size.
inline constexpr auto FirstChunkSlots = uint64_t { 256 };

/// The most slots a slot chunk grows to by doubling the one before it: each later chunk holds at least twice
/// its predecessor's slots, up to this, and at least its first frame's.
inline constexpr auto MaximumGrownChunkSlots = uint64_t { 65'536 };

/// The bytes a value the stack budget charges (StoreLimits::maxStackValues) takes in a frame's slots at the
/// most: two slots, for a vector or a reference; a number takes one.
inline constexpr auto SlotBytesPerValue = uint64_t { 2 * sizeof(Slot) };

/// The most slots of the chunk past its newest frame's that an invocation keeps while it is away from its
/// code: that of a small frame, so that a guest which calls such a function and the host in turn does not
/// allocate a chunk each time.
inline constexpr auto SpareChunkSlots = 2 * FirstChunkSlots;

/// The records of active frames one block holds, the unit an invocation allocates them in; it holds one block
/// at least.
inline constexpr auto FrameBlockRecords = uint64_t { 128 };

/// The most bytes the record of an active frame takes.
inline constexpr auto FrameRecordBytes = uint64_t { 64 };

/// The most bytes a slot chunk's entry in its invocation's list, or a block of frame records' in its, takes.
inline constexpr auto ChunkListBytes = uint64_t { 32 };

/// What bounds the memory of a store's invocations on the interpreter (heapBytesBound()).
struct HeapBoundInputs
{
    uint64_t maxStackValues = 0; ///< The store's StoreLimits::maxStackValues.
    uint64_t maxCallDepth = 0;   ///< The store's StoreLimits::maxCallDepth.
    /// The invocations of the store that may be in progress at once: over every stack, nested ones included
    /// (StoreLimits::maxNestedInvocations of each).
    uint64_t invocations = 1;
    /// The most results a function invoked from outside the guest has: what its frame holds uncharged.
    uint64_t resultsPerInvocation = binary::DecodeLimits {}.maxResults;
};

/// The most heap bytes the invocations of a store in progress hold together on one interpreter, at any
/// moment, with what the interpreter keeps between them: slot chunks, frame records, host-call buffers and
/// the lists of them (docs/interpreter.md, "What an invocation holds"). It excludes the allocator's own
/// overhead, and the guest's entities (memories, tables, the GC heap).
/// @param inputs The store's limits and invocations.
/// @return The bound, in bytes, saturated at the largest uint64_t.
[[nodiscard]] constexpr uint64_t heapBytesBound(HeapBoundInputs const& inputs) noexcept
{
    // One more than in progress: the storage kept for the next (Interpreter::_spare).
    auto const holders = runtime::multiplyAdd(1, inputs.invocations, 1);
    // Slots per value charged (docs/interpreter.md derives them): 6 in the chunks below each invocation's
    // last, 4 in the last where its first frame's size made it, and 2 in the chunk a tail callee's arguments
    // are copied to while the one it replaces is held.
    constexpr auto SlotsPerValue = uint64_t { 6 + 4 + 2 };
    static_assert(3 * sizeof(runtime::Value) <= SlotsPerValue * sizeof(Slot),
                  "a value a host call holds, and one its buffer has room for, take no more than a frame's");
    // A last chunk grown by doubling holds at most twice MaximumGrownChunkSlots, and four times the chunk
    // before.
    auto const grown = std::min(runtime::multiplyAdd(16, inputs.maxStackValues, 0),
                                runtime::multiplyAdd(2 * MaximumGrownChunkSlots, inputs.invocations, 0));
    auto const uncharged = runtime::multiplyAdd(6, inputs.resultsPerInvocation, 0);
    auto slots = runtime::multiplyAdd(SlotsPerValue, inputs.maxStackValues, MaximumGrownChunkSlots);
    slots = runtime::multiplyAdd(1, grown, slots);
    slots = runtime::multiplyAdd(uncharged, inputs.invocations, slots);
    slots = runtime::multiplyAdd((2 * FirstChunkSlots) + SpareChunkSlots, holders, slots);
    // Every frame costs at least one value; a block is allocated whole.
    auto const records = runtime::multiplyAdd(
        FrameBlockRecords, holders, std::min(inputs.maxCallDepth, inputs.maxStackValues));
    // A list holds twice its elements and runtime::SpareListCapacity at most, and its old storage while it
    // grows. A chunk but an invocation's first few, which double, holds MaximumGrownChunkSlots at least.
    auto const doublings = static_cast<uint64_t>(std::bit_width(MaximumGrownChunkSlots / FirstChunkSlots));
    auto const entries =
        runtime::multiplyAdd(doublings + 1 + (2 * runtime::SpareListCapacity),
                             holders,
                             (slots / MaximumGrownChunkSlots) + (records / FrameBlockRecords));
    // The host-call buffers of a call in progress are charged (runtime::hostFrameCost()), for less a value
    // than slots are; beyond that the spare room of each, and one set whose call was refused or has returned.
    auto const hostValues = runtime::multiplyAdd(
        2 * runtime::SpareListCapacity, holders, 3 * uint64_t { 2 } * binary::DecodeLimits {}.maxResults);
    auto bytes = runtime::multiplyAdd(slots, sizeof(Slot), 0);
    bytes = runtime::multiplyAdd(records, FrameRecordBytes, bytes);
    bytes = runtime::multiplyAdd(entries, 3 * ChunkListBytes, bytes);
    return runtime::multiplyAdd(hostValues, sizeof(runtime::Value), bytes);
}

/// The registers of running code, and how it ended (Context.hpp).
struct State;
enum class Exit : uint8_t;

/// What an invocation's frame records and slot-chunk list are kept in between invocations (Interpreter.cpp).
class InvocationStorage;

/// Destroys an InvocationStorage, which only Interpreter.cpp defines.
struct InvocationStorageDeleter
{
    /// Destroys @p storage.
    /// @param storage The storage; may be null.
    void operator()(InvocationStorage* storage) const noexcept;
};

/// Runs code lowered once, at load (lower()), through one dispatch: the interpreter.
///
/// It honours the embedding contract as the reference interpreter does, at the same points: it polls at
/// every PollSiteTable site the reference polls at, through a runtime::PollGate whose countdown it commits
/// to the store on every way out of running code; it enters every frame through one routine, which polls at
/// FunctionEntry, checks StoreLimits::maxCallDepth (one count across every invocation in progress) and
/// charges the frame's static cost (Store::chargeFrame()), which it gives back however the frame ends.
///
/// Calls never recurse on the host stack: a call pushes a frame record of the invocation and the same
/// dispatch runs on in the callee, a return pops it. A call within the module goes by code index; an
/// imported, indirect or referenced callee goes through the store, a table element or a reference checked
/// (and trapping) before the FunctionEntry poll. A host callee runs through runtime::callHostFunction(), the
/// one host-frame routine of every engine, the countdown committed before and reloaded after; a host that
/// invokes the guest again nests an invocation of its own, within the same depth count and step budget. A
/// tail call ends its caller's frame, its charge given back, before the callee enters.
///
/// A frame's slots live in a slot chunk of the invocation, so a frame of any size runs: a callee's frame
/// begins at its arguments where it fits in its caller's chunk, and starts the next chunk otherwise, its
/// arguments copied there once; a tail callee left alone in its chunk goes back to its caller's chunk where
/// it fits, and takes that chunk otherwise. Chunks grow from FirstChunkSlots by doubling up to
/// MaximumGrownChunkSlots, or to the frame's size. They come from an injected memory resource, only once the
/// frame's entry checks passed. An invocation away from its code (in a host call, or waiting) holds only its
/// active frames' memory, so that heapBytesBound() bounds all of a store's invocations. Its declared locals
/// start as their type's default: zero, or the null of their heap, which a concrete heap names by the running
/// instance's TypeId, never by an index baked into the shared code. Running out of host memory for a frame's
/// slots terminates, as running out of it does in runtime::invokeChecked().
///
/// An instance is not thread-safe: its depth counter belongs to one thread at a time. Threads that execute
/// concurrently each use an interpreter of their own.
class Interpreter final: public runtime::ICodeExecutor
{
  public:
    /// An interpreter running production or debug code lowered for @p dispatch, its slot chunks from
    /// @p slotMemory. Precondition (checked): @p dispatch is available (isAvailable()).
    /// @param dispatch The dispatch.
    /// @param debugCode Whether the code it runs is debug code.
    /// @param slotMemory What every invocation's slot chunks come from, the global heap by default; must
    ///        outlive the interpreter.
    explicit Interpreter(Dispatch dispatch,
                         runtime::DebugCode debugCode = runtime::DebugCode::Omitted,
                         std::pmr::memory_resource& slotMemory = *std::pmr::new_delete_resource());

    /// The interpreter, whose instances hold their module's LoweredModule.
    /// @return ExecutionEngine::Interpreter.
    [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override;

    /// The dispatch it runs code lowered for.
    /// @return The dispatch.
    [[nodiscard]] Dispatch dispatch() const noexcept;

    /// How many times it read a memory 0 again because some memory of its store grew while code it ran was
    /// out of its sight (Store::memoryGeneration()): after a call or a host function returned, and after a
    /// memory.grow. Reading memory 0 when a call enters, or returns to, another instance is not counted.
    /// @return The count, over every invocation it ran.
    [[nodiscard]] uint64_t memoryRefreshes() const noexcept;

    /// Invokes a function, as the spec's invocation does (4.5.5).
    ///
    /// A host function runs through runtime::callHostFunction() after the FunctionEntry poll, the embedder
    /// its caller (runtime::HostContext::callerInstance() is nullopt).
    ///
    /// Precondition (checked): an invocation is open on @p store (runtime::InvocationScope); @p function is a
    /// host function, or a module function whose instance holds a LoweredModule lowered for this
    /// interpreter's dispatch and debug code, as is every module function it reaches; @p args are of its
    /// parameter types and
    /// @p results has room for exactly its results. runtime::invokeChecked() checks the last two first.
    /// @param store The store holding it.
    /// @param function Its address.
    /// @param args Its arguments.
    /// @param results Receives its results.
    /// @return Nothing, or the trap it ended with.
    [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
        runtime::Store& store,
        runtime::FuncAddr function,
        std::span<runtime::Value const> const& args,
        std::span<runtime::Value> const& results) override;

    /// Gives the instance what its debug stops read (runtime::ModuleInstance::debug), where @p store has a
    /// debugger (runtime::Store::debugHook()); prepares nothing otherwise.
    /// @param store The store holding the instance.
    /// @param moduleInstance The instance's address.
    void prepareInstance(runtime::Store& store, uint32_t moduleInstance) noexcept override;

  private:
    /// An invocation reaches what it shares with the others through one pointer to the interpreter.
    friend class Invocation;

    Dispatch _dispatch;
    CodeKind _codeKind; ///< What code it runs: its dispatch, and production or debug code.
    /// What runs the code: chosen once, for the dispatch and for production or debug code.
    Exit (*_runner)(State const&) noexcept;
    std::pmr::memory_resource* _slotMemory;

    /// The Wasm frames live across every invocation in progress: a host function that invokes Wasm again
    /// nests within the depth of the call that reached it.
    uint32_t _depth = 0;

    /// What memoryRefreshes() reports.
    uint64_t _memoryRefreshes = 0;

    /// The storage the last invocation that ended left for the next: its first block of frame records and the
    /// capacity of its slot-chunk list, so that a host-to-guest call allocates neither. An invocation takes
    /// it while it runs; one nested in it (a host function's re-entry) finds none and allocates its own, and
    /// gives nothing back. Of the slot chunks, at most the first, where it is of FirstChunkSlots: every other
    /// chunk an invocation frees when it ends.
    std::unique_ptr<InvocationStorage, InvocationStorageDeleter> _spare;
};

} // namespace isoline::interpreter
