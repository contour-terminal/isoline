// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <memory_resource>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::interpreter
{

/// The most abstract operand stack entries lowering touches per decoded body unit (bodyUnits()),
/// amortized over the function: LoweringStats::work is at most this many times its bodyUnits.
///
/// Work is counted per touch: each push, each pop of one value, each removal or shrink of an entry when
/// dead code is cut away, each materialization, and each look-up of a label (the control stack) and
/// binding of a branch's target to it. An instruction pushes at most one entry, a run of a block's values
/// included, and that entry is materialized and removed at most once each: 3, charged to the instruction
/// that pushed it. It also pops at most three values one by one (select, the ternary operations), which
/// may come from a run no single push paid for: 3 more. A branch pops at most its condition and looks its
/// label up at most twice (once more where a comparison before it does not fuse) and binds it once: 4,
/// within the 6 of an instruction, since only br_on_null, br_on_cast and br_on_cast_fail of the branches also
/// push, and each looks up and binds once. A br_table's label is a body unit of its own and costs its look-up
/// and binding: 2. A block's else or end shrinks at most one run, within the end's own 3. Laying out a frame,
/// O(params + local runs + results) per function, and a type's slots, once per module, are not counted: local
/// runs are body units, and the params and results are bounded by the type section's limits
/// (binary::DecodeLimits::maxParams, maxResults). Neither are the visits of the index list and the
/// forwarding chains, at most one per push, each chain's head an O(1) look-up in a table indexed by local
/// (whatever locals the body forwards: no hash a module could cluster), nor that table's initialization,
/// O(locals) once per function, which the frame's own slots for the locals bound
/// (binary::DecodeLimits::maxLocals).
inline constexpr auto WorkPerBodyUnit = uint64_t { 6 };

/// The most abstract operand stack entries lowering touches per decoded body unit of debug code
/// (runtime::DebugCode::Emitted), amortized over the function: WorkPerBodyUnit's twin, where every stop is a
/// site of the whole operand stack, whose new entries get their nodes there.
///
/// An entry pushed costs its push and its node; a local.get's or a constant's its materialization too: 3, and
/// those instructions pop nothing. A stop makes one more node at most, of a run the instruction before it
/// shrank (one instruction leaves one run shrunk). So wide arithmetic, which pops at most four values and
/// pushes two entries, costs 4 + 2 × 2 + 1 = 9, and any other instruction at most 6: select and the ternary
/// operations, 3 pops, a push, its node and a run's; br_on_null and the cast branches, a pop, a look-up and a
/// binding, and the same 3; array.copy, 5 pops and a run's node. What cuts entries away at once (a call, a
/// throw, an allocation, an else or an end) removes each for 1 more, charged to the instruction that pushed
/// it: 7 at most for any but wide arithmetic, and its own shrinking of a run is within its share. Wide
/// arithmetic whose results are cut away, 11, is followed by the instruction that covers them or cuts them,
/// which is no wide arithmetic, as that pops them: the two together cost at most 18. A br_table's label costs
/// 2, as in production code. The bound is tight: wide arithmetic over a call's results, again and again,
/// comes as near to 9 as the call's results are many.
inline constexpr auto WorkPerDebugBodyUnit = uint64_t { 9 };

/// The most slots a frame may have: slot operands are 32 bits wide.
inline constexpr auto MaxFrameSlots = uint64_t { std::numeric_limits<uint32_t>::max() };

/// The codeIndex of a LoweringError refused outside any function: lowering the module's own tables.
inline constexpr auto NoFunction = std::numeric_limits<uint32_t>::max();

/// Why a module was not lowered.
enum class LoweringFailure : uint8_t
{
    /// The module needs more than the compile budget, which is the module's to answer for.
    Budget,
    /// The host had no memory to give, which is not the module's to answer for.
    HostMemory,
    /// A function's frame needs more slots than MaxFrameSlots, which only decode limits raised past
    /// their defaults admit.
    FrameSlots,
    /// A function's code may need more words than a 32-bit branch target reaches, which only a body
    /// limit raised past a gigabyte admits (binary::DecodeLimits::maxFunctionBodySize).
    CodeWords,
};

/// How a module is lowered: fixed for its code, which records both.
struct LoweringConfig
{
    runtime::ExecutionMode mode = runtime::ExecutionMode::Production; ///< The execution mode.
    Dispatch dispatch = Dispatch::Switch; ///< The dispatch the code is for; one of availableDispatches().
    /// Whether each function is lowered to a debug body, in place of its production and observed bodies.
    runtime::DebugCode debugCode = runtime::DebugCode::Omitted;
};

/// Why a module was not lowered, and where.
struct LoweringError
{
    /// The function lowering was refused at, by its index in the code section, or NoFunction.
    uint32_t codeIndex = 0;
    /// What the refused reservation or allocation asked for, in bytes; for FrameSlots, the slots.
    uint64_t requested = 0;
    /// The arena's budget, the compile budget; for FrameSlots, MaxFrameSlots.
    uint64_t limit = 0;
    LoweringFailure reason = LoweringFailure::Budget; ///< Why.

    /// Whether both record the same refusal.
    [[nodiscard]] bool operator==(LoweringError const&) const = default;
};

/// Which form of a function's body lowering makes.
enum class BodyForm : uint8_t
{
    Production, ///< Its own body in production code.
    Observed,   ///< Its observed body (D10): an AtomicPoll before every threads instruction but a wait.
    Debug,      ///< Its one body in debug code: a DebugStop before every reachable instruction, and nothing
                ///< merged across one.
};

/// The form of the body every function has in code of @p debugCode.
/// @param debugCode Whether it is debug code.
/// @return Debug or Production.
[[nodiscard]] constexpr BodyForm ownBodyForm(runtime::DebugCode debugCode) noexcept
{
    return debugCode == runtime::DebugCode::Emitted ? BodyForm::Debug : BodyForm::Production;
}

/// The most code words lowering emits for one function's production body: MaxWordsPerBodyUnit per body unit,
/// and FunctionOverheadWords.
/// @param function A decoded function.
/// @return The bound, in code words.
[[nodiscard]] constexpr uint64_t codeBoundWords(binary::Function const& function) noexcept
{
    return (bodyUnits(function) * MaxWordsPerBodyUnit) + FunctionOverheadWords;
}

/// The Atomic poll sites of @p function (binary::pollsAtomic()): where it has any, it has an observed body.
/// @param function A decoded function.
/// @return How many of its instructions have the Atomic poll before them.
[[nodiscard]] constexpr uint64_t atomicPollSites(binary::Function const& function) noexcept
{
    return static_cast<uint64_t>(
        std::ranges::count_if(function.body, [](binary::Instruction const& instruction) {
            return binary::pollsAtomic(instruction.opcode);
        }));
}

/// The functions of @p module that have an observed body (atomicPollSites()).
/// @param module A decoded module.
/// @return How many.
[[nodiscard]] constexpr uint64_t observedBodyCount(binary::Module const& module) noexcept
{
    return static_cast<uint64_t>(std::ranges::count_if(
        module.code, [](binary::Function const& function) { return atomicPollSites(function) > 0; }));
}

/// The most code words lowering emits for the body of @p form of @p function: codeBoundWords(), and for an
/// observed body one AtomicPoll per Atomic poll site; for a debug body MaxWordsPerDebugBodyUnit per body
/// unit, and FunctionOverheadWords.
/// @param function A decoded function.
/// @param form Which form of its body.
/// @return The bound, in code words.
[[nodiscard]] constexpr uint64_t codeBoundWords(binary::Function const& function, BodyForm form) noexcept
{
    if (form == BodyForm::Debug)
        return (bodyUnits(function) * MaxWordsPerDebugBodyUnit) + FunctionOverheadWords;
    auto const polls = form == BodyForm::Observed ? atomicPollSites(function) : uint64_t { 0 };
    return codeBoundWords(function) + (polls * operationRow(OperationId::AtomicPoll).words);
}

/// The most records lowering makes for one function (LoweredFunction), counted from its body before it is
/// lowered: its exception records are linear in it.
struct RecordBounds
{
    /// Its calls (call, call_indirect, call_ref), throws, throw_refs, waits and GC allocations; in a debug
    /// body every instruction's stop too.
    uint64_t sites = 0;
    uint64_t handlers = 0; ///< Its try_tables.
    uint64_t catches = 0;  ///< Their catch clauses.
    /// Its operand nodes: none without a site, else one per instruction (each pushes one entry at most, which
    /// gets one node) and one per site (a run it found shrunk). In a debug body, whose stop makes nodes after
    /// every single instruction, one more per wide-arithmetic instruction, which pushes two entries.
    uint64_t operands = 0;

    /// Whether both bound alike.
    [[nodiscard]] bool operator==(RecordBounds const&) const = default;
};

/// The records lowering may make for @p function, from one pass over its instructions.
/// @param function A decoded function.
/// @param form Which form of its body; an observed body's records are the production body's.
/// @return The bounds.
[[nodiscard]] RecordBounds recordBounds(binary::Function const& function,
                                        BodyForm form = BodyForm::Production) noexcept;

/// What lowering reserves from its arena before it lowers one of @p module's functions, and refuses the
/// module with when the budget cannot hold it: the function's code bound, its local-initialization runs and
/// its exception records (recordBounds()), and with the first function the records of all of them, in debug
/// code the set of its stops (LoweredModule::debugStops()) too.
///
/// The temporaries of lowering (the abstract operand stack, the forwarding chains, the slots of the
/// locals) are not reserved, but charged as they are allocated, so a refusal still comes at the first
/// allocation past the budget.
/// @param module A decoded module.
/// @param codeIndex The function's index in the code section (checked).
/// @param debugCode Whether it is lowered to debug code.
/// @return The bytes.
[[nodiscard]] uint64_t loweringReservation(binary::Module const& module,
                                           uint32_t codeIndex,
                                           runtime::DebugCode debugCode = runtime::DebugCode::Omitted);

/// The most bytes lowering @p module charges its arena at once, its peak: every function's reservation
/// (loweringReservation()), which bounds what it keeps; the module's own tables; and, for the function whose
/// lowering holds the most, its temporaries (the abstract operand stack, its index list, the open blocks, the
/// local runs, the chains it starts), each reserved to its bound before its body is lowered, and the copies
/// that fit its code and records to their size. Linear in the module: a module whose peak passes
/// LoadLimits::maxCompileBytes is refused at the first byte past it.
/// @param module A validated module.
/// @param debugCode Whether it is lowered to debug code.
/// @return The bytes.
[[nodiscard]] uint64_t loweringPeakBound(validate::ValidatedModule const& module,
                                         runtime::DebugCode debugCode = runtime::DebugCode::Omitted);

/// Lowers every function of @p module into slot operations, once, for every instance of it in every store.
///
/// Each function is reserved its loweringReservation() before it is lowered, and every allocation is
/// charged to @p arena, so the module is refused at the first byte past the arena's budget, never after its
/// peak. The pass is iterative and linear: at most MaxWordsPerBodyUnit code words and WorkPerBodyUnit
/// entries of work per body unit (LoweredModule::stats()), MaxWordsPerDebugBodyUnit and WorkPerDebugBodyUnit
/// in debug code. A function whose frame needs more than MaxFrameSlots slots is refused before anything is
/// reserved for it. Its header words are those of
/// @p config's dispatch (headerWord()): OperationIds under Switch, handler addresses under TailCall.
///
/// Precondition (checked): @p arena is not null; @p config's dispatch is available.
/// @param module The validated module; the lowered module refers to nothing of it.
/// @param config The execution mode and dispatch to lower for, and whether to debug code.
/// @param arena The arena every container of the code allocates from; the lowered module keeps it.
/// @param recordMemory What the module's own record and its control block are allocated from: the global
///                     heap by default. Never @p arena or its upstream, which the record keeps alive and
///                     would free before the record's own storage is returned; it must outlive the module.
/// @return The lowered module, or why and where it was refused.
/// @throws std::bad_alloc when @p recordMemory cannot hold the module's record.
[[nodiscard]] std::expected<std::shared_ptr<LoweredModule const>, LoweringError> lower(
    validate::ValidatedModule const& module,
    LoweringConfig const& config,
    std::shared_ptr<runtime::ICountingArena> arena,
    std::pmr::memory_resource& recordMemory = *std::pmr::new_delete_resource());

} // namespace isoline::interpreter
