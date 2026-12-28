// SPDX-License-Identifier: Apache-2.0
#pragma once

// The intermediate representation's verifier: whether a function is well-formed SSA. It reads nothing it
// has not first checked to lie within the function, so it may be given any function a pass or a hostile
// test built, and it walks with explicit worklists only.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>

namespace isoline::compiler::intermediate
{

/// Why a function is not well-formed: the rows of VerifierErrorTable, by the phase verify() checks them in:
/// the structure of each block, then each instruction against its row, then dominance.
enum class VerifierErrorCode : uint8_t
{
    NoBlocks,               ///< The function has no entry block.
    UnknownType,            ///< A value's type is no Type enumerator.
    RangeOutOfBounds,       ///< A block's or instruction's range leaves its pool.
    UnknownHotness,         ///< A block's hotness is no Hotness enumerator.
    InstructionOutOfBounds, ///< A block lists an instruction index past the function's.
    InstructionListedTwice, ///< An instruction is listed twice, in one block or two.
    UnknownOperation,       ///< An instruction's operation is no Operations.def row.
    UndefinedValue,         ///< A value is used, or defined, that the function does not define.
    RedefinedValue,         ///< A value is defined twice.
    MissingTerminator,      ///< A block does not end with a terminator.
    TerminatorNotLast,      ///< A terminator is followed by another instruction.
    ImmediateCount,         ///< An instruction's immediates do not fit its row's schema.
    ImmediateValue,         ///< An immediate lies outside its field's values.
    TargetOutOfBounds,      ///< A branch target is past the function's blocks.
    TargetIsEntry,          ///< A branch targets the entry block, whose parameters are the function's.
    OperandCount,           ///< An instruction's operands do not number what its row and targets say.
    OperandType,            ///< An operand's type is not its row's.
    ResultCount,            ///< An instruction's results do not number what its row says.
    ResultType,             ///< A result's type, or the instruction's type, is not its row's.
    ArgumentCount,          ///< A target is passed more or fewer arguments than it has parameters.
    ArgumentType,           ///< An argument's type is not its parameter's.
    ReturnsDisagree,        ///< Two returns differ in their values' count or types.
    UseNotDominated,        ///< A value is used where its definition does not dominate the use.
    UnguardedAddress,       ///< A pointer is used that its GuardedUseTable row's guards did not define, an
                            ///< inBoundsAddress reaches past its memory's declared minimum, or a memory
                            ///< guard's base is not its memory's (GuardRow::baseOperand).
    CountdownNotStored,     ///< A trap site is reached on a path where the live step countdown is not stored.
    /// A guarded pointer is used in another stretch than its guard ran in (MemoryStretches): an operation
    /// that may grow or move a memory or table lies between, which may have left the pointer dangling.
    AddressAcrossMemoryMotion,
    /// A tail call's terminator does not come right after leaveFrame: its frame must be released after
    /// every check and before it leaves, as the reference's tailCall releases it (P5b Decision D7).
    FrameNotReleased,
    /// A call with exception edges is followed by anything but its block's jump (P5b Decision D15).
    EdgesNotBeforeJump,
    /// A handler record's parent is not below its own index, or its clauses leave the catch records.
    HandlerOutOfOrder,
    /// A safepoint's exception edges do not number the clauses of its handler and the handlers around it.
    EdgeCountMismatch,
    /// A caughtValue is not at the start of a landing pad (a target of exception edges), before anything
    /// else.
    CaughtValueOutsidePad,
    /// An exception edge's landing pad has another predecessor: each (site, clause) has its own (P5b D15).
    PadNotAlone,
    /// The GC heap's base is used where a collection site (CollectionSiteTable) may have run since heapBase
    /// loaded it, or is passed to a block parameter: it is re-materialized after every safepoint (P20b).
    HeapBaseAcrossSafepoint,
    /// An address derived from the heap base (checkArrayIndex's) is used where a collection site may have run
    /// since it was derived, or is passed to a block parameter (P20b, D12).
    DerivedAddressAcrossSafepoint,
    /// A storeField of a Ref without a writeBarrier of its object before it in its block, no collection site
    /// between (P20b, D4).
    StoreWithoutBarrier,
    /// A value translation recorded as a traced reference (Function::tracedValues()) is live past a safepoint
    /// that does not list it among its roots: a collection there would leave it pointing where its object no
    /// longer is (P20 D6), or let an exception it names be swept (P5b D16).
    ReferenceNotRooted,
};

/// The last VerifierErrorCode enumerator.
inline constexpr auto LastVerifierErrorCode = VerifierErrorCode::ReferenceNotRooted;

/// How many VerifierErrorCode enumerators there are.
inline constexpr auto VerifierErrorCodeCount = std::size_t { std::to_underlying(LastVerifierErrorCode) } + 1;

/// One VerifierErrorCode: what describe() says of it.
struct VerifierErrorRow
{
    VerifierErrorCode code; ///< The code; equal to the row's index.
    std::string_view text;  ///< What describe() says of it.
};

/// Every VerifierErrorCode's row, in enumerator order.
inline constexpr auto VerifierErrorTable = std::to_array<VerifierErrorRow>({
    { .code = VerifierErrorCode::NoBlocks, .text = "function has no blocks" },
    { .code = VerifierErrorCode::UnknownType, .text = "value of unknown type" },
    { .code = VerifierErrorCode::RangeOutOfBounds, .text = "range out of its pool" },
    { .code = VerifierErrorCode::UnknownHotness, .text = "block of unknown hotness" },
    { .code = VerifierErrorCode::InstructionOutOfBounds, .text = "instruction index out of bounds" },
    { .code = VerifierErrorCode::InstructionListedTwice, .text = "instruction listed twice" },
    { .code = VerifierErrorCode::UnknownOperation, .text = "unknown operation" },
    { .code = VerifierErrorCode::UndefinedValue, .text = "undefined value" },
    { .code = VerifierErrorCode::RedefinedValue, .text = "value defined twice" },
    { .code = VerifierErrorCode::MissingTerminator, .text = "block does not end with a terminator" },
    { .code = VerifierErrorCode::TerminatorNotLast, .text = "terminator before the end of its block" },
    { .code = VerifierErrorCode::ImmediateCount, .text = "immediate count mismatch" },
    { .code = VerifierErrorCode::ImmediateValue, .text = "immediate out of range" },
    { .code = VerifierErrorCode::TargetOutOfBounds, .text = "branch target out of bounds" },
    { .code = VerifierErrorCode::TargetIsEntry, .text = "branch to the entry block" },
    { .code = VerifierErrorCode::OperandCount, .text = "operand count mismatch" },
    { .code = VerifierErrorCode::OperandType, .text = "operand type mismatch" },
    { .code = VerifierErrorCode::ResultCount, .text = "result count mismatch" },
    { .code = VerifierErrorCode::ResultType, .text = "result type mismatch" },
    { .code = VerifierErrorCode::ArgumentCount, .text = "branch argument count mismatch" },
    { .code = VerifierErrorCode::ArgumentType, .text = "branch argument type mismatch" },
    { .code = VerifierErrorCode::ReturnsDisagree, .text = "returns disagree" },
    { .code = VerifierErrorCode::UseNotDominated, .text = "use not dominated by its definition" },
    { .code = VerifierErrorCode::UnguardedAddress, .text = "address not defined by its guard" },
    { .code = VerifierErrorCode::CountdownNotStored, .text = "trap site with the countdown not stored" },
    { .code = VerifierErrorCode::AddressAcrossMemoryMotion,
      .text = "guarded address used across memory motion" },
    { .code = VerifierErrorCode::FrameNotReleased, .text = "tail call not right after leave_frame" },
    { .code = VerifierErrorCode::EdgesNotBeforeJump,
      .text = "call with exception edges not followed only by its block's jump" },
    { .code = VerifierErrorCode::HandlerOutOfOrder, .text = "handler record out of order or out of bounds" },
    { .code = VerifierErrorCode::EdgeCountMismatch,
      .text = "exception edges do not match the clauses around the safepoint" },
    { .code = VerifierErrorCode::CaughtValueOutsidePad,
      .text = "caught value outside the start of a landing pad" },
    { .code = VerifierErrorCode::PadNotAlone, .text = "landing pad entered by another edge" },
    { .code = VerifierErrorCode::HeapBaseAcrossSafepoint, .text = "heap base used across a safepoint" },
    { .code = VerifierErrorCode::DerivedAddressAcrossSafepoint,
      .text = "derived heap address used across a safepoint" },
    { .code = VerifierErrorCode::StoreWithoutBarrier, .text = "reference store without its write barrier" },
    { .code = VerifierErrorCode::ReferenceNotRooted,
      .text = "traced reference live past a safepoint that does not root it" },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: VerifierErrorTable)
            if (std::to_underlying(row.code) != index++)
                return false;
        return index == VerifierErrorCodeCount;
    }(),
    "VerifierErrorTable must hold one row per VerifierErrorCode, at the index of its enumerator");

/// What an operation does to the step countdown's place in the execution state, which every trap site reads:
/// a trap exits with the countdown the state holds, so the live one must be stored there before it.
enum class CountdownRule : uint8_t
{
    Neutral, ///< Nothing.
    /// May trap: the live countdown must be stored, or named to the block's trap paths (TrapsStore). Also
    /// every load and store through a pointer a guard-page guard returns (GuardRow::faultMode MayFault),
    /// though its operation's rule is Neutral: it may fault, and the fault handler reads the named countdown
    /// from the register its fault site records, else the stored one (FaultSite::stepCountdown).
    TrapSite,
    /// A trap site. The callee leaves the state holding its countdown, which the caller reloads: the state
    /// stays stored, and the caller's countdown from before the call is stale.
    Call,
    Changes, ///< Defines a new live countdown that is not stored (poll).
    Stores,  ///< Stores the live countdown, when its `field` is the step countdown (storeContext).
    Reloads, ///< Loads the stored countdown as the live one, when its `field` is it (loadContext).
    /// Names the live countdown to the block's trap sites after it, which store it as they trap
    /// (trapCountdown): a trap site there exits with the right countdown, a call or a read of the state not.
    TrapsStore,
    /// Reads the stored countdown as its own (pollStored): a trap site whose countdown must be stored.
    ReadsStored,
    /// Names the countdown a call left stored as the live one, derived from the one before the call
    /// (countdownPastEntry): the state must hold the live countdown, and still does.
    FollowsStored,
};

/// One operation whose CountdownRule its effect does not give.
struct CountdownRuleRow
{
    Operation operation; ///< The operation.
    CountdownRule rule;  ///< What it does to the countdown.
};

/// The operations whose rule is not their effect's: every MayTrap operation is a TrapSite and every Call one
/// a Call; of the rest, these. An operation's rule, not an instruction's: the verifier also holds an access
/// through a MayFault guard to TrapSite, whatever its operation's row (CountdownRule::TrapSite).
inline constexpr auto CountdownRuleTable = std::to_array<CountdownRuleRow>({
    { .operation = Operation::LoadContext, .rule = CountdownRule::Reloads },
    { .operation = Operation::StoreContext, .rule = CountdownRule::Stores },
    { .operation = Operation::TrapCountdown, .rule = CountdownRule::TrapsStore },
    { .operation = Operation::CountdownPastEntry, .rule = CountdownRule::FollowsStored },
    { .operation = Operation::Poll, .rule = CountdownRule::Changes },
    { .operation = Operation::PollCountdown, .rule = CountdownRule::Changes },
    { .operation = Operation::PollStored, .rule = CountdownRule::ReadsStored },
    { .operation = Operation::EnterFrame, .rule = CountdownRule::TrapSite },
    // A tail call's callee reads the countdown its caller stored, at its FunctionEntry poll.
    { .operation = Operation::ReturnCall, .rule = CountdownRule::ReadsStored },
    { .operation = Operation::ReturnCallImport, .rule = CountdownRule::ReadsStored },
    { .operation = Operation::ReturnCallIndirect, .rule = CountdownRule::ReadsStored },
    { .operation = Operation::ReturnCallReference, .rule = CountdownRule::ReadsStored },
    // A throw's stub reads the countdown its sweep charges and its unwinding leaves for the landing pad,
    // which reloads it (P5b Decision D15).
    { .operation = Operation::Throw, .rule = CountdownRule::ReadsStored },
    { .operation = Operation::ThrowReference, .rule = CountdownRule::ReadsStored },
    { .operation = Operation::Trap, .rule = CountdownRule::TrapSite },
});

static_assert(isInOperationOrder(CountdownRuleTable, &CountdownRuleRow::operation),
              "CountdownRuleTable must name each operation once, in Operation order");

/// The terminators that leave with their function's frame already released: the tail calls (P5b Decision D7).
/// Each must come right after leaveFrame in its block (VerifierErrorCode::FrameNotReleased), so that every
/// check of its callee traps with the frame still charged, and nothing runs between the release and the jump.
inline constexpr auto FrameReleasingTerminators = std::to_array({
    Operation::ReturnCall,
    Operation::ReturnCallImport,
    Operation::ReturnCallIndirect,
    Operation::ReturnCallReference,
});

static_assert(isInOperationOrder(FrameReleasingTerminators, std::identity {})
                  && std::ranges::all_of(FrameReleasingTerminators, isTerminator),
              "FrameReleasingTerminators must name terminators, each once, in Operation order");

/// Whether @p operation leaves with its function's frame already released (FrameReleasingTerminators).
[[nodiscard]] constexpr bool releasesFrameFirst(Operation operation) noexcept
{
    return std::ranges::contains(FrameReleasingTerminators, operation);
}

namespace detail
{
    /// Each operation's CountdownRule, by its index: its CountdownRuleTable row's, else its effect's.
    /// countdownRuleOf() reads it, made at build time rather than searched for each instruction.
    inline constexpr auto CountdownRules = [] {
        auto rules = std::array<CountdownRule, OperationCount> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, OperationCount))
            switch (effectOf(static_cast<Operation>(index)))
            {
                case Effect::MayTrap: rules[index] = CountdownRule::TrapSite; break;
                case Effect::Call: rules[index] = CountdownRule::Call; break;
                default: rules[index] = CountdownRule::Neutral; break;
            }
        for (auto const& row: CountdownRuleTable)
            rules[std::to_underlying(row.operation)] = row.rule;
        return rules;
    }();
} // namespace detail

/// What @p operation does to the step countdown's place.
[[nodiscard]] constexpr CountdownRule countdownRuleOf(Operation operation) noexcept
{
    return detail::CountdownRules[std::to_underlying(operation)];
}

/// Why a function is not well-formed, and where.
struct VerifierError
{
    VerifierErrorCode code = VerifierErrorCode::NoBlocks; ///< Why.
    std::optional<BlockId> block {};        ///< The block it is in; none for the function as a whole.
    std::optional<uint32_t> instruction {}; ///< The instruction's index; none for a block's own fault.

    /// Whether both describe the same fault at the same place.
    [[nodiscard]] bool operator==(VerifierError const&) const = default;
};

/// A one-line description of @p error: its row's text, then the block and instruction it names.
[[nodiscard]] std::string describe(VerifierError const& error);

/// Whether @p function is well-formed: every range within its pool and every index within the function;
/// each value defined once and every definition dominating its uses (a block parameter at its block's
/// entry, a result just after its instruction); each block of a known hotness and ending in one
/// terminator; each instruction's operands, results and immediates as many and of the types and values
/// its row says, a `type` immediate within its schema's types and a `field` immediate's ContextValue
/// typed as its row says, an access's `size` fitting its type (at most as wide, a float exactly as wide,
/// a sign extension only when narrower); each target a block other than the entry, passed as many
/// arguments as it has parameters, of their types; every return of the same values' types; and every trap
/// site (CountdownRule, and every load or store through a pointer a guard-page guard returns, whose fault the
/// handler raises with the countdown the state holds) reached on every path with the live step countdown
/// stored: no poll since the last
/// store or reload of it (a call leaves the callee's stored), where a block's entry is stored only when every
/// edge into it leaves it stored (the entry's always is); and every store of the countdown stores the live
/// one on every path: the result of the last poll or reload, or a block parameter every edge passed the live
/// one to, followed across blocks; never one a poll or reload since superseded, and after a call nothing
/// until a reload (the entry's countdown, before any of these, is not checked); and, in every block the entry
/// reaches, each memory guard's base is its memory's (memory 0's context value or memoryBase of it, directly
/// or through block parameters every edge passes one to), and every use of a guarded pointer runs in the
/// stretch its root guard ran in (MemoryStretches): no operation that may grow or move a memory or table
/// between. Removed instructions are skipped.
/// @param function The function, however it was built.
/// @return Nothing; or the first fault: every block's structure is checked before any instruction's row,
///         every row before the returns' agreement, that before dominance, that before the countdown, and
///         that before the guards' bases and stretches.
[[nodiscard]] std::expected<void, VerifierError> verify(Function const& function);

/// verify(), knowing each memory's declared minimum in bytes (minimumBytesOf()): what an inBoundsAddress, an
/// access bounds-check elimination proved by a constant index, is held to. verify(function) knows none, so it
/// refuses every inBoundsAddress (UnguardedAddress).
/// @param function The function, however it was built.
/// @param memoryMinimumBytes Per memory of the module's index space, imports first, its declared minimum.
/// @return As verify().
[[nodiscard]] std::expected<void, VerifierError> verify(Function const& function,
                                                        std::span<uint64_t const> memoryMinimumBytes);

/// verify(), knowing each memory's declared minimum and its page size: a guard-page guard
/// (GuardRow::faultMode MayFault) or a check the reservation contains (PointerClamp::WithinReservation:
/// checkMemoryContained) serves a memory of 64 KiB pages only, as runtime::boundsStrategyFor()
/// decides (spec §7). Without the page sizes every such guard is refused (UnguardedAddress), as every
/// inBoundsAddress is without minimums.
/// @param function The function, however it was built.
/// @param memoryMinimumBytes Per memory of the module's index space, imports first, its declared minimum.
/// @param memoryPageSizeLog2s Per memory of the module's index space, imports first, its page size's log2.
/// @return As verify().
[[nodiscard]] std::expected<void, VerifierError> verify(Function const& function,
                                                        std::span<uint64_t const> memoryMinimumBytes,
                                                        std::span<uint8_t const> memoryPageSizeLog2s);

/// verify(function, memoryMinimumBytes), asking @p interruption every InterruptionPoll::Interval instructions
/// whether to go on, so that a cancelled compile stops verifying a large function promptly.
/// @param function The function, however it was built.
/// @param memoryMinimumBytes Per memory of the module's index space, imports first, its declared minimum.
/// @param interruption Asked whether to go on.
/// @return Continue once every check passed; Stop when @p interruption stopped it first (no fault found up to
///         there, the rest unchecked); or the first fault.
[[nodiscard]] std::expected<WalkControl, VerifierError> verify(Function const& function,
                                                               std::span<uint64_t const> memoryMinimumBytes,
                                                               IInterruption const& interruption);

/// verify(function, memoryMinimumBytes, memoryPageSizeLog2s), asking @p interruption as the overload above
/// does: what a compile's passes run, knowing both the minimums and the page sizes.
/// @param function The function, however it was built.
/// @param memoryMinimumBytes Per memory of the module's index space, imports first, its declared minimum.
/// @param memoryPageSizeLog2s Per memory of the module's index space, imports first, its page size's log2.
/// @param interruption Asked whether to go on.
/// @return As the overload above.
[[nodiscard]] std::expected<WalkControl, VerifierError> verify(Function const& function,
                                                               std::span<uint64_t const> memoryMinimumBytes,
                                                               std::span<uint8_t const> memoryPageSizeLog2s,
                                                               IInterruption const& interruption);

} // namespace isoline::compiler::intermediate
