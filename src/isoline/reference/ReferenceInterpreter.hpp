// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/ListCapacity.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/SaturatedArithmetic.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{
class IDebuggedInvocation;
} // namespace isoline::runtime

namespace isoline::reference
{

/// The bytes a value the stack budget charges (runtime::StoreLimits::maxStackValues) takes on the reference
/// interpreter's operand and locals stacks: one runtime::Value, whose size is the standard library's
/// variant's (it differs between libstdc++, libc++ and the MSVC STL), beside what the vectors hold in
/// reserve.
inline constexpr auto ValueBytes = sizeof(runtime::Value);

/// The most bytes a label on the reference interpreter's label stack takes.
inline constexpr auto LabelBytes = uint64_t { 32 };

/// The most bytes the record of an active frame takes on its frame stack.
inline constexpr auto FrameRecordBytes = uint64_t { 72 };

/// What bounds the memory of a store's invocations on the reference interpreter (heapBytesBound()).
struct HeapBoundInputs
{
    uint64_t maxStackValues = 0; ///< The store's StoreLimits::maxStackValues.
    uint64_t maxCallDepth = 0;   ///< The store's StoreLimits::maxCallDepth.
    /// The invocations of the store that may be in progress at once: over every stack, nested ones included
    /// (StoreLimits::maxNestedInvocations of each).
    uint64_t invocations = 1;
};

/// The most heap bytes the stacks of a store's invocations in progress hold together on the reference
/// interpreter, at any moment (docs/interpreter.md, "What an invocation holds"). It excludes the allocator's
/// own overhead, and the guest's entities.
///
/// Each stack is a vector, which has room for at most twice the most it held since its invocation was last
/// away from its code (runtime::dropSpareCapacity()), and holds its old storage beside while it grows: three
/// times what the stack budget charges. The operands and the locals may each have held the whole budget, one
/// after the other.
/// @param inputs The store's limits and invocations.
/// @return The bound, in bytes, saturated at the largest uint64_t.
[[nodiscard]] constexpr uint64_t heapBytesBound(HeapBoundInputs const& inputs) noexcept
{
    // The values no charge counts: the arguments and the results of one call, as a frame ends or enters.
    constexpr auto Uncharged =
        uint64_t { binary::DecodeLimits {}.maxParams } + binary::DecodeLimits {}.maxResults;
    auto const values = runtime::multiplyAdd(2, inputs.maxStackValues, 2 * Uncharged);
    auto const frames = std::min(inputs.maxCallDepth, inputs.maxStackValues);
    constexpr auto SpareBytes =
        runtime::SpareListCapacity * ((2 * ValueBytes) + LabelBytes + FrameRecordBytes);
    auto bytes = runtime::multiplyAdd(values, ValueBytes, 0);
    bytes = runtime::multiplyAdd(inputs.maxStackValues, LabelBytes, bytes);
    bytes = runtime::multiplyAdd(frames, FrameRecordBytes, bytes);
    bytes = runtime::multiplyAdd(inputs.invocations, SpareBytes, bytes);
    return runtime::multiplyAdd(3, bytes, 0);
}

/// What bytes a memory write put in place, as an IMemoryWriteObserver is told.
enum class MemoryWriteKind : uint8_t
{
    Bytes, ///< Anything but a float's bits: an integer or vector store, memory.fill, memory.init.
    Float, ///< A float's bits: an f32.store or an f64.store.
};

/// A run of a memory's bytes.
struct MemoryRange
{
    runtime::MemAddr memory = 0; ///< The memory.
    uint64_t offset = 0;         ///< Where the run starts.
    uint64_t bytes = 0;          ///< How long it is.
};

/// Told of every write the reference interpreter makes to a memory: a test-only seam (dependency injection),
/// through which a differential capture learns which words float stores wrote, the only words whose NaN bits
/// lane 2 tolerates (tests/differential). An interpreter without one pays one null test per write.
class IMemoryWriteObserver
{
  public:
    IMemoryWriteObserver() = default;
    IMemoryWriteObserver(IMemoryWriteObserver const&) = delete;
    IMemoryWriteObserver(IMemoryWriteObserver&&) = delete;
    IMemoryWriteObserver& operator=(IMemoryWriteObserver const&) = delete;
    IMemoryWriteObserver& operator=(IMemoryWriteObserver&&) = delete;
    virtual ~IMemoryWriteObserver() = default;

    /// @p range was written, with bytes of @p kind.
    /// @param range Where.
    /// @param kind What the bytes were.
    virtual void written(MemoryRange const& range, MemoryWriteKind kind) = 0;

    /// @p source was copied to @p destination, as memory.copy does (the ranges may overlap).
    /// @param destination Where to; as long as @p source.
    /// @param source Where from.
    virtual void copied(MemoryRange const& destination, MemoryRange const& source) = 0;
};

/// Told of every instruction the reference interpreter executes, before it does: a test-only seam (dependency
/// injection), through which a debugger's stops are checked against the spec's states (tests/spec). It is
/// told of `block`, `loop`, `else` and `end` too, wherever execution comes to one: a branch out of a block
/// passes over its `end`, and an `if` whose condition is false over its `else`. An interpreter without one
/// pays nothing per instruction: its loop tests one flag, for its end and for the observer.
class IInstructionObserver
{
  public:
    IInstructionObserver() = default;
    IInstructionObserver(IInstructionObserver const&) = delete;
    IInstructionObserver(IInstructionObserver&&) = delete;
    IInstructionObserver& operator=(IInstructionObserver const&) = delete;
    IInstructionObserver& operator=(IInstructionObserver&&) = delete;
    virtual ~IInstructionObserver() = default;

    /// The newest frame of @p invocation executes its next instruction once this returns.
    /// @param invocation The invocation, the same object at each of its instructions; it may be read until it
    ///        ends, from here and, while a host function it called runs, from an invocation nested in it.
    /// @param depth The guest's frames, over every invocation in progress.
    virtual void before(runtime::IDebuggedInvocation& invocation, uint32_t depth) = 0;

    /// @p invocation ended, however it did, and is gone after the call: one of which no instruction was told,
    /// such as a host function's that the embedder called, among them.
    /// @param invocation The invocation, not to be read any more.
    virtual void ended(runtime::IDebuggedInvocation const& invocation) noexcept = 0;
};

/// Executes Wasm by the spec's small-step semantics, for clarity. Never a production engine.
///
/// It is the oracle later engines are checked against, so it follows the spec's execution rules
/// (WebAssembly 3.0, chapter 4, for the proposals the decoder and validator accept) one instruction at a
/// time, over a validated module, and favours being obviously right over being fast. Operands, locals, labels
/// and call frames live in heap vectors: a Wasm call never recurses on the host stack, and a call deeper than
/// the store's StoreLimits::maxCallDepth frames traps with CallStackExhausted. So does a call whose frame's
/// static cost (validate::ValidatedModule::frameCost(), runtime::hostFrameCost()) would take the store's
/// charged sum (runtime::Store::chargeFrame()) past StoreLimits::maxStackValues: a cost from validation, the
/// same in every engine. A host function runs synchronously, on the host stack, and may invoke Wasm again
/// through its runtime::HostContext; each such nested invocation does recurse on the host stack, and
/// runtime::invokeChecked() lets at most StoreLimits::maxNestedInvocations be in progress at once. The
/// charged sum is the store's, so nested invocations share the stack cap rather than multiply it.
///
/// An instance is not thread-safe: its depth counter belongs to one thread at a time. Threads that
/// execute concurrently each use an interpreter of their own.
///
/// An exception unwinds the label and frame stacks in a loop, never recursing on the host stack, to
/// the innermost try_table that catches it. One no try_table of the invocation catches ends it with
/// Thrown; a host function that returns it to a Wasm caller throws it on there. Exceptions stay in
/// the store (Store::addException), within its StoreLimits.
///
/// Floats follow Numerics: where the spec allows a set of NaNs, the result is the canonical NaN.
/// Float results assume the default floating-point environment: round-to-nearest, with subnormals
/// neither flushed to zero nor treated as zero (no FTZ or DAZ). The embedder need not provide it: every
/// invocation pins it (runtime::InvocationScope's FloatEnvironmentScope, on a fiber the switch onto it,
/// runtime::ExecutionContextSwitch) and restores the embedder's on exit, and every return from a host
/// function re-establishes it (runtime::HostCallScope). Debug builds check the rounding mode on entry.
class ReferenceInterpreter final: public runtime::ICodeExecutor
{
  public:
    /// An interpreter whose relaxed SIMD operators compute the text's deterministic profile
    /// (RelaxedChoicePolicy::deterministic()): what numerics' kernels and so the interpreter compute, which
    /// lane 1 compares exactly.
    ReferenceInterpreter() = default;

    /// An interpreter whose relaxed SIMD operators compute the choices @p relaxed names
    /// (numerics/RelaxedResults.hpp): what lane 2 compares a production lowering against, or the text's
    /// deterministic profile (RelaxedChoicePolicy::deterministic()).
    /// @param relaxed Each relaxed operator's choice.
    explicit ReferenceInterpreter(numerics::RelaxedChoicePolicy const& relaxed) noexcept: _relaxed { relaxed }
    {
    }

    /// An interpreter that tells @p writes of every write it makes to a memory (test-only); its relaxed SIMD
    /// operators compute the text's deterministic profile, as the default one's.
    /// @param writes The observer; must outlive the interpreter.
    explicit ReferenceInterpreter(IMemoryWriteObserver& writes) noexcept: _writes { &writes } {}

    /// An interpreter that tells @p instructions of every instruction it executes (test-only); its relaxed
    /// SIMD operators compute the text's deterministic profile, as the default one's.
    /// @param instructions The observer; must outlive the interpreter.
    explicit ReferenceInterpreter(IInstructionObserver& instructions) noexcept:
        _instructions { &instructions }
    {
    }

    /// The reference engine, which runs the validated module itself: its instances hold no code.
    /// @return ExecutionEngine::Reference.
    [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override
    {
        return runtime::ExecutionEngine::Reference;
    }

    /// Invokes a function, as the spec's invocation does (4.5.5).
    ///
    /// Precondition (checked): an invocation is open on @p store (runtime::InvocationScope), as
    /// runtime::invokeChecked() and runtime::instantiate() open one; @p function exists, @p args are of
    /// its parameter types, reference
    /// heaps and addresses included (runtime::checkValues()), and @p results has room for exactly its
    /// results. runtime::invokeChecked() checks all three first and refuses a call that fails them,
    /// so every caller but instantiation's start call goes through it. What a host function it calls
    /// ends with is checked too (runtime::checkHostOutcome()): a result not of its type, or a thrown
    /// exception the store does not hold, ends the invocation with a HostFailure.
    /// @param store The store holding it.
    /// @param function Its address.
    /// @param args Its arguments, already in stored form: every null its hierarchy's bottom
    ///             (runtime::isStoredForm()), as runtime::invokeChecked() makes them. This engine holds
    ///             values as they come, so a caller that bypasses invokeChecked() must normalize them first
    ///             (runtime::normalizeNulls()).
    /// @param results Receives its results.
    /// @return Nothing, or how execution ended abruptly: the trap; Thrown, the exception no handler
    ///         caught; or the HostFailure of a host function it called.
    [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
        runtime::Store& store,
        runtime::FuncAddr function,
        std::span<runtime::Value const> const& args,
        std::span<runtime::Value> const& results) override;

  private:
    /// The Wasm frames live across every invocation in progress: a host function that invokes
    /// Wasm again nests within the depth of the call that reached it.
    uint32_t _depth = 0;
    IMemoryWriteObserver* _writes = nullptr;       ///< Told of every memory write; none outside tests.
    IInstructionObserver* _instructions = nullptr; ///< Told of every instruction; none outside tests.
    /// The choice each relaxed SIMD operator computes.
    numerics::RelaxedChoicePolicy _relaxed = numerics::RelaxedChoicePolicy::deterministic();
};

} // namespace isoline::reference
