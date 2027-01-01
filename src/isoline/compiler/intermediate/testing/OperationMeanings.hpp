// SPDX-License-Identifier: Apache-2.0
#pragma once

// What each IR operation computes, and where it traps, as a meaning (machine/Meaning.hpp): the specification
// a lowering's steps are checked against (#528, #531). The rows are OperationMeanings.def's; an operation
// without a row has no meaning yet. A guard's meaning is built from its definition in Guards.hpp, term by
// term, and its test holds the two equal, so that the guard's semantics are stated once.

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/FrameAccounting.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/TruncationBounds.hpp>
#include <isoline/compiler/machine/LaneMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/testing/FloatMeaning.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/GcHeapView.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/TypeId.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheckTables.hpp>
#include <isoline/validate/Subtyping.hpp>

namespace isoline::compiler::intermediate
{

/// Where the TrapCode an operation traps with where its trap condition holds comes from.
enum class TrapCodeSource : uint8_t
{
    Row,           ///< Its row's: OperationMeaning::trap.
    TrapImmediate, ///< Its instruction's `trap` immediate (ImmediateField::Trap): a guard's.
};

/// Where a guard's lowering selects under SpectreGuard::Enabled, so that an access run ahead of a
/// mispredicted trap branch reaches nothing the guest chose: its pointer, or the index it forms it from
/// (#536).
enum class ClampRule : uint8_t
{
    /// It selects nothing of its own: it is no guard, its pointer needs no select (needsNoSelect()), or
    /// another guard's select clamps what it forms (clampAddress's dominating check, loadTableRow's slot).
    None,
    /// It selects exactly where its trap condition (OperationMeaning::trapsWhen) holds, bit for bit: the
    /// clamp is the trap's condition, so a target's clamp is checked against the meaning's trap.
    OnTrapCondition,
    /// It selects under a condition of its own, which no trap of it shares: guardAddress's address 0, kept 0;
    /// checkFunctionReference's address at or past the store's dispatch capacity, which never traps.
    OwnCondition,
};

/// What an operation may have written where it traps (OperationMeaning::effects).
enum class TrapWrites : uint8_t
{
    /// Nothing: where it traps, it writes nothing, every write of it ordered after its checks.
    Nothing,
    /// The execution state's frame counts (ExecutionStateField::CallDepthLeft, StackValuesLeft), any value:
    /// its lowering may write them before a check that traps, as x86-64's enter_frame subs each count in
    /// memory before the borrow it traps on. No reader sees what it wrote: a trap leaves through the trap
    /// exit, which ends the invocation, and the invocation sets both counts back to its own
    /// (execution::CompiledExecutor's EntryStatus::Pending path); nothing runs in between.
    ResetByTrapExit,
};

/// What an operation whose effect is a call or a runtime transition does beside its result (#541's E19).
enum class ContractEffect : uint8_t
{
    ClobbersMemory, ///< It may write memory no MemoryEffect lists: the heap, the store's records.
    Countdown,      ///< It charges the step countdown: a poll, a granule's step.
    Traps,          ///< It may trap: an Abrupt its callee leaves pending, or a check of its own.
    Collects,       ///< It may run a collection: a safepoint, whose roots its caller records.
    /// It may throw: an exception its callee raises unwinds through it to a handler (P5b Decision D15; a
    /// call's, #541's L4).
    Throws,
    /// It leaves its function by its call: a terminator whose callee returns to its function's caller, its
    /// results the function's, no code of the function running after it (a tail call, #541's L5). A lowering
    /// that calls and falls through computes something else.
    LeavesFunction,
};

/// The last ContractEffect enumerator.
inline constexpr auto LastContractEffect = ContractEffect::LeavesFunction;

static_assert(std::to_underlying(LastContractEffect) < 8, "ContractEffects holds one bit per ContractEffect");

/// A set of ContractEffects.
class ContractEffects
{
  public:
    /// The empty set.
    constexpr ContractEffects() noexcept = default;

    /// The set of @p effects.
    constexpr ContractEffects(std::initializer_list<ContractEffect> effects) noexcept
    {
        for (auto const effect: effects)
            _bits = static_cast<uint8_t>(_bits | bitOf(effect));
    }

    /// @return Whether it holds @p effect.
    [[nodiscard]] constexpr bool contains(ContractEffect effect) const noexcept
    {
        return (_bits & bitOf(effect)) != 0;
    }

    /// Whether both hold the same effects.
    [[nodiscard]] constexpr bool operator==(ContractEffects const&) const noexcept = default;

  private:
    [[nodiscard]] static constexpr uint8_t bitOf(ContractEffect effect) noexcept
    {
        return static_cast<uint8_t>(1U << std::to_underlying(effect));
    }

    uint8_t _bits = 0;
};

/// Whether a contract meaning's call names every operand that decides it (statesItsContract() checks which).
enum class CallOperands : uint8_t
{
    /// Some are left out: a variadic operation's values, which cross the host scratch (P20b D18) and which no
    /// fixed variable names. A verifier must not take such a call for all that decides it.
    Omitted,
    /// Every operand of its operation, whose operand list is fixed, beside the immediates that decide it.
    Stated,
};

/// What a contract meaning's call calls (#541's L4): a runtime stub its contract names, or a callee its
/// operation's operands and immediates name, which its call reads first (CalleeKindTable).
enum class CalleeKind : uint8_t
{
    Stub,              ///< The runtime stub its contract names (OperationContract::callee).
    StubFromImmediate, ///< The runtime stub its immediate `stub` names: call_stub's.
    Function,          ///< The module's function its immediate `function` names: call's.
    Import,            ///< The imported function its immediate `function` names: call_import's.
    /// The function of a table's row, its operand 0 (loadTableRow's), of its immediates `type_index` and
    /// `table`: call_indirect's.
    Table,
    /// The function of a reference's row, its operand 0 (checkFunctionReference's), of its immediate
    /// `type_index`: call_reference's.
    Reference,
};

/// The last CalleeKind enumerator.
inline constexpr auto LastCalleeKind = CalleeKind::Reference;

/// The contract of an operation whose effect is a call or a runtime transition (#541's E19): the callee its
/// meaning's result applies (MeaningOp::Call), and what else it does, which no term of its meaning states.
struct OperationContract
{
    RuntimeStub callee = RuntimeStub::PollSlow;    ///< The runtime stub it calls, where calleeKind is Stub.
    ContractEffects effects {};                    ///< What it does beside its result.
    CallOperands operands = CallOperands::Omitted; ///< Whether its call names every operand that decides it.
    CalleeKind calleeKind = CalleeKind::Stub;      ///< What names its callee (#541's L4).

    /// Whether both state the same.
    [[nodiscard]] constexpr bool operator==(OperationContract const&) const noexcept = default;
};

/// The callee byte of a MeaningOp::Call whose callee no fixed stub is: past every RuntimeStub, one per
/// CalleeKind, so that a solver sees one uninterpreted function per kind, of the callee its operands name.
inline constexpr auto CalleeKindLiteralBase = uint8_t { 0xF0 };

static_assert(std::to_underlying(LastRuntimeStub) < CalleeKindLiteralBase
                  && std::to_underlying(LastCalleeKind) < 0x100 - CalleeKindLiteralBase,
              "a callee kind's byte must name no RuntimeStub, and fit its byte");

/// The callee byte (machine::calleeOf()) of a call of the callee kind @p kind, not Stub.
[[nodiscard]] constexpr uint8_t calleeLiteralOf(CalleeKind kind) noexcept
{
    return static_cast<uint8_t>(CalleeKindLiteralBase + std::to_underlying(kind));
}

/// The callee byte (machine::calleeOf()) of @p contract's call: its stub's, or its callee kind's.
[[nodiscard]] constexpr uint8_t calleeLiteralOf(OperationContract const& contract) noexcept
{
    return contract.calleeKind == CalleeKind::Stub ? std::to_underlying(contract.callee)
                                                   : calleeLiteralOf(contract.calleeKind);
}

/// The contract of an operation that calls @p callee with @p effects.
[[nodiscard]] constexpr OperationContract contractOf(RuntimeStub callee,
                                                     std::initializer_list<ContractEffect> effects) noexcept
{
    return OperationContract { .callee = callee, .effects = ContractEffects { effects } };
}

/// The contract of an operation that calls @p callee with @p effects, its call naming @p operands.
[[nodiscard]] constexpr OperationContract contractOf(RuntimeStub callee,
                                                     std::initializer_list<ContractEffect> effects,
                                                     CallOperands operands) noexcept
{
    return OperationContract { .callee = callee,
                               .effects = ContractEffects { effects },
                               .operands = operands };
}

/// What a call of a function or of the stub its immediate names may do (#541's L4): its callee runs any code,
/// which may write memory, charge the countdown, trap, collect (a call is a safepoint) and throw.
inline constexpr auto CallEffects = ContractEffects { ContractEffect::ClobbersMemory,
                                                      ContractEffect::Countdown,
                                                      ContractEffect::Traps,
                                                      ContractEffect::Collects,
                                                      ContractEffect::Throws };

/// What a tail call may do (#541's L5): what its callee may do (CallEffects), and it leaves its function.
inline constexpr auto TailCallEffects =
    ContractEffects { ContractEffect::ClobbersMemory, ContractEffect::Countdown,
                      ContractEffect::Traps,          ContractEffect::Collects,
                      ContractEffect::Throws,         ContractEffect::LeavesFunction };

/// The contract of an operation that calls the callee its operands name, of @p kind (not Stub), with
/// @p effects, its call naming @p operands (#541's L4).
[[nodiscard]] constexpr OperationContract contractOf(CalleeKind kind,
                                                     ContractEffects effects,
                                                     CallOperands operands) noexcept
{
    return OperationContract { .effects = effects, .operands = operands, .calleeKind = kind };
}

/// The callee of @p kind (not Stub) called on @p first and @p rest, the callee's identity first
/// (CalleeKindTable), @p width bits wide: a call's meaning's call (#541's L4).
template <std::size_t N, std::same_as<machine::MeaningTerm<N>>... Rest>
[[nodiscard]] constexpr machine::MeaningTerm<N> callOf(CalleeKind kind,
                                                       uint8_t width,
                                                       machine::MeaningTerm<N> first,
                                                       Rest... rest)
{
    return machine::meaning::call(calleeLiteralOf(kind), width, first, rest...);
}

/// The callee @p callee called on @p first and @p rest, @p width bits wide: a contract meaning's result.
/// @param callee The stub its contract names.
/// @param width The result's width.
/// @param first Its first operand.
/// @param rest Its other operands, at most machine::MaxCallOperands - 1.
/// @return Its term.
template <std::size_t N, std::same_as<machine::MeaningTerm<N>>... Rest>
[[nodiscard]] constexpr machine::MeaningTerm<N> callOf(RuntimeStub callee,
                                                       uint8_t width,
                                                       machine::MeaningTerm<N> first,
                                                       Rest... rest)
{
    return machine::meaning::call(std::to_underlying(callee), width, first, rest...);
}

/// The meaning of one operation.
struct OperationMeaning
{
    Operation operation = Operation::Removed;    ///< The operation.
    std::span<machine::MeaningNode const> nodes; ///< Its meaning's nodes.
    std::optional<uint16_t> result;              ///< The node of its result; none if it has none.
    std::optional<uint16_t> trapsWhen; ///< The 1-bit node of its trap condition; none if it never traps.
    runtime::TrapCode trap = runtime::TrapCode::Unreachable; ///< What it traps with where trapsWhen holds.
    TrapCodeSource trapSource = TrapCodeSource::Row;         ///< Where that code comes from.
    /// The 1-bit node of a second trap condition, which counts where trapsWhen does not hold (div_s's
    /// overflow after its zero divisor); none if it has no second one.
    std::optional<uint16_t> secondTrapsWhen;
    runtime::TrapCode secondTrap = runtime::TrapCode::Unreachable; ///< What it traps with there.
    ClampRule clamp = ClampRule::None; ///< Where its lowering selects under SpectreGuard::Enabled.
    /// The node of what it gives where it clamps (its pointer 0, or the address of an index 0); none where it
    /// clamps nothing.
    std::optional<uint16_t> clampedResult;
    /// The 1-bit node of where it clamps, of a ClampRule::OwnCondition guard; none for any other, which
    /// clamps where trapsWhen holds or nowhere.
    std::optional<uint16_t> clampWhen;
    /// How its NaN results bind a lowering (#538): Exact for every operation but a float one's column says.
    machine::NanRule nanRule = machine::NanRule::Exact;
    /// Under NanRule::AnyNan, the 1-bit node of whether operationResultVariable() holds a result it allows
    /// (machine::meaning::isAllowedUnderAnyNan()); none under every other rule.
    std::optional<uint16_t> accepts;
    /// What it writes, in order (#528's E7), each term over the memory before its first write; none for an
    /// operation that writes nothing. Where it traps, it writes nothing, unless trapWrites says otherwise.
    std::span<machine::MemoryEffect const> effects {};
    machine::MemoryOrder order = machine::MemoryOrder::Plain; ///< The order its access gives (E7's label).
    TrapWrites trapWrites = TrapWrites::Nothing;              ///< What it may have written where it traps.
    /// The contract of an operation whose effect is a call or a runtime transition (#541's E19): its result
    /// is a MeaningOp::Call of the contract's callee, and what it writes, charges, traps with and collects is
    /// the contract's effects, not its effects and trapsWhen; none for every other operation.
    std::optional<OperationContract> contract {};
    /// A contract meaning's call (MeaningOp::Call): its result's node, or where it has none its root's; none
    /// for every other operation.
    std::optional<uint16_t> call {};
};

/// The number of an operation's operands that its meaning's variables reserve: its operands are variables 0
/// to 5, as many as the longest fixed operand list (copy_array_inline's).
inline constexpr auto OperationOperandVariables = uint16_t { 6 };

/// The variable of an operation's meaning that holds its operand @p operand.
/// @param operand The operand's index, below OperationOperandVariables.
/// @return The variable's index.
[[nodiscard]] constexpr uint16_t operationVariableOf(unsigned operand) noexcept
{
    return static_cast<uint16_t>(operand);
}

/// The variable of an operation's meaning that holds its immediate @p field: one per ImmediateField, after
/// the operands.
/// @param field The immediate.
/// @return The variable's index.
[[nodiscard]] constexpr uint16_t operationVariableOf(ImmediateField field) noexcept
{
    return static_cast<uint16_t>(OperationOperandVariables + std::to_underlying(field));
}

/// What names the callee of one CalleeKind: the variables of its operation's meaning its call must read.
struct CalleeKindRow
{
    CalleeKind kind;                     ///< The kind; equal to the row's index.
    std::array<uint16_t, 3> identity {}; ///< The variables that name its callee; the first `count`.
    uint8_t count = 0;                   ///< How many.

    /// @return Its variables.
    [[nodiscard]] constexpr std::span<uint16_t const> variables() const noexcept
    {
        return std::span { identity }.first(count);
    }
};

/// Every CalleeKind's identity, in CalleeKind order: a stub's none (its byte names it).
inline constexpr auto CalleeKindTable = std::to_array<CalleeKindRow>({
    { .kind = CalleeKind::Stub },
    { .kind = CalleeKind::StubFromImmediate,
      .identity = { operationVariableOf(ImmediateField::Stub) },
      .count = 1 },
    { .kind = CalleeKind::Function,
      .identity = { operationVariableOf(ImmediateField::Function) },
      .count = 1 },
    { .kind = CalleeKind::Import, .identity = { operationVariableOf(ImmediateField::Function) }, .count = 1 },
    { .kind = CalleeKind::Table,
      .identity = { operationVariableOf(0U),
                    operationVariableOf(ImmediateField::TypeIndex),
                    operationVariableOf(ImmediateField::Table) },
      .count = 3 },
    { .kind = CalleeKind::Reference,
      .identity = { operationVariableOf(0U), operationVariableOf(ImmediateField::TypeIndex) },
      .count = 2 },
});

static_assert(CalleeKindTable.size() == std::size_t { std::to_underlying(LastCalleeKind) } + 1
                  && std::ranges::all_of(std::views::iota(std::size_t { 0 }, CalleeKindTable.size()),
                                         [](std::size_t index) {
                                             return std::to_underlying(CalleeKindTable[index].kind) == index;
                                         }),
              "CalleeKindTable holds one row per CalleeKind, at its index");

/// The number of variables of an operation's meaning that its immediates reserve, one per ImmediateField.
inline constexpr auto OperationImmediateVariables =
    static_cast<uint16_t>(std::to_underlying(LastImmediateField) + 1);

/// The variable of an operation's meaning that holds the Type of its operand @p operand, its enumerator, 8
/// bits: what a meaning reads whose operand may be of more than one type (an index, I32 or I64), so that one
/// meaning states both. One per operand, after the immediates.
/// @param operand The operand's index, below OperationOperandVariables.
/// @return The variable's index.
[[nodiscard]] constexpr uint16_t operationTypeVariableOf(unsigned operand) noexcept
{
    return static_cast<uint16_t>(OperationOperandVariables + OperationImmediateVariables + operand);
}

/// What an operation's meaning may read that is neither an operand nor an immediate: the addresses of the
/// records the runtime keeps, which its Load nodes read fields of (ContextLayout.hpp).
enum class OperationContext : uint8_t
{
    InstanceContext, ///< The instance's context (InstanceContextField).
    ExecutionState,  ///< The store's execution state (ExecutionStateField).
    /// No record: the memory's declared minimum in bytes (minimumBytesOf()), 0 where unknown, which a memory
    /// check's clamp form reads (memoryClampOf()).
    MemoryMinimum,
    /// No record: the reference kind of the type the instruction's TypeIndex immediate names in the module's
    /// type section (#540), a runtime::RefKind: Struct, Array or Func. What an allocation's word and a cast
    /// to a defined type read of the module, which no operand or immediate holds.
    TypeKind,
    /// No record: that type's supertype depth, its declared supertypes (D11, supertypeDepthOf()).
    TypeDepth,
    /// No record: how the function accounts for its frame (FrameAccounting.hpp), the enumerator, 8 bits:
    /// whether enter_frame keeps its charge (Charged) or gives it back at once, after its checks, and
    /// leave_frame then has nothing to give back (CheckedOnly). What a target selects by (its
    /// CheckedOnlyFrame rows), which no operand or immediate holds.
    FrameAccounting,
    /// No record: whether the target moves a leave_frame's give-back into the tail call right after it, 1
    /// bit: arm64's LeaveFrameIntoTailCall emits nothing, and the callee's tail entry gives the frame back
    /// with its own charge (its pending release), or, through a dispatch row without one, the tail call
    /// itself; the tail call's contract covers that write (ClobbersMemory). 0 where leave_frame gives back
    /// on its own.
    ReleaseIntoTailCall,
    /// No record: the number of a switch's targets past its fallback, 32 bits: what its bound check or clamp
    /// compares its index with, a count its immediates' length holds and no variable does.
    SwitchTargets,
};

/// The last OperationContext enumerator, which operationResultVariable() follows.
inline constexpr auto LastOperationContext = OperationContext::SwitchTargets;

/// The variable of an operation's meaning that holds the address @p context names, 64 bits: after the
/// operands' types.
/// @param context The record.
/// @return The variable's index.
[[nodiscard]] constexpr uint16_t operationVariableOf(OperationContext context) noexcept
{
    return static_cast<uint16_t>(operationTypeVariableOf(OperationOperandVariables)
                                 + std::to_underlying(context));
}

/// The variable of an operation's meaning that holds a result a lowering computed, of its result's width,
/// after the contexts': what a NanRule::AnyNan row's OperationMeaning::accepts reads.
/// @return Its index.
[[nodiscard]] constexpr uint16_t operationResultVariable() noexcept
{
    return static_cast<uint16_t>(operationVariableOf(LastOperationContext) + 1);
}

// Each kind of variable follows the one before it, so that operationResultVariable() is no variable that a
// meaning reads for anything else.
static_assert(operationVariableOf(OperationOperandVariables - 1U)
              < operationVariableOf(ImmediateField::Value));
static_assert(operationVariableOf(LastImmediateField) < operationTypeVariableOf(0));
static_assert(operationTypeVariableOf(OperationOperandVariables - 1U)
              < operationVariableOf(OperationContext::InstanceContext));
static_assert(operationVariableOf(LastOperationContext) < operationResultVariable());

/// What a row of OperationMeanings.def builds: its result and, where it traps, its trap condition.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct OperationTerms
{
    std::optional<machine::MeaningTerm<N>> result;    ///< The result; none for an operation without one.
    std::optional<machine::MeaningTerm<N>> trapsWhen; ///< The 1-bit trap condition; none if it never traps.
    std::optional<machine::MeaningTerm<N>> secondTrapsWhen; ///< The 1-bit second trap condition, if any.
    runtime::TrapCode secondTrap = runtime::TrapCode::Unreachable; ///< What it traps with there.
    ClampRule clamp = ClampRule::None; ///< Where its lowering selects under SpectreGuard::Enabled.
    std::optional<machine::MeaningTerm<N>> clampedResult {}; ///< What it gives where it clamps, if it does.
    std::optional<machine::MeaningTerm<N>> clampWhen {}; ///< The 1-bit condition of an OwnCondition clamp.
    /// A NanRule::AnyNan row's 1-bit predicate over operationResultVariable(); none for any other row.
    std::optional<machine::MeaningTerm<N>> accepts = std::nullopt;
    machine::EffectTerms<N> effects {};                       ///< What it writes, in order (#528's E7).
    machine::MemoryOrder order = machine::MemoryOrder::Plain; ///< The order its access gives.
    TrapWrites trapWrites = TrapWrites::Nothing;              ///< What it may have written where it traps.
    /// A contract meaning's call where the operation has no result (#541's E19): its meaning's root.
    std::optional<machine::MeaningTerm<N>> transition = std::nullopt;
};

/// The terms of a row that never traps.
/// @param result Its result.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> operationTerms(machine::MeaningTerm<N> result) noexcept
{
    return { .result = result,
             .trapsWhen = std::nullopt,
             .secondTrapsWhen = std::nullopt,
             .secondTrap = runtime::TrapCode::Unreachable,
             .clamp = ClampRule::None };
}

/// The terms of a contract meaning without a result (#541's E19): its call, its meaning's root.
/// @param call The call of its contract's callee (callOf()).
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> transitionTerms(machine::MeaningTerm<N> call) noexcept
{
    return { .result = std::nullopt,
             .trapsWhen = std::nullopt,
             .secondTrapsWhen = std::nullopt,
             .secondTrap = runtime::TrapCode::Unreachable,
             .clamp = ClampRule::None,
             .transition = call };
}

/// The terms of a row that traps.
/// @param result Its result, where it does not trap.
/// @param trapsWhen The 1-bit condition under which it traps.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> trappingTerms(machine::MeaningTerm<N> result,
                                                        machine::MeaningTerm<N> trapsWhen) noexcept
{
    return { .result = result,
             .trapsWhen = trapsWhen,
             .secondTrapsWhen = std::nullopt,
             .secondTrap = runtime::TrapCode::Unreachable,
             .clamp = ClampRule::None };
}

/// The terms of a row that has no result and traps.
/// @param trapsWhen The 1-bit condition under which it traps.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> resultlessTerms(machine::MeaningTerm<N> trapsWhen) noexcept
{
    return { .result = std::nullopt,
             .trapsWhen = trapsWhen,
             .secondTrapsWhen = std::nullopt,
             .secondTrap = runtime::TrapCode::Unreachable,
             .clamp = ClampRule::None };
}

/// The terms of a row that traps two ways: with the row's Trap where @p trapsWhen holds, else with
/// @p secondTrap where @p secondTrapsWhen does.
/// @param result Its result, where it does not trap.
/// @param trapsWhen The 1-bit condition of its first trap.
/// @param secondTrapsWhen The 1-bit condition of its second.
/// @param secondTrap What the second traps with.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> doublyTrappingTerms(machine::MeaningTerm<N> result,
                                                              machine::MeaningTerm<N> trapsWhen,
                                                              machine::MeaningTerm<N> secondTrapsWhen,
                                                              runtime::TrapCode secondTrap) noexcept
{
    return { .result = result,
             .trapsWhen = trapsWhen,
             .secondTrapsWhen = secondTrapsWhen,
             .secondTrap = secondTrap,
             .clamp = ClampRule::None };
}

/// The terms @p terms of a guard whose lowering selects exactly where its trap condition holds, giving
/// @p clampedResult there: the guard's clamp is part of its meaning, bit for bit (#536).
/// @param terms A guard's terms, which trap.
/// @param clampedResult What it gives where it clamps, at its result's width.
/// @return The same terms, clamped on their trap condition (ClampRule::OnTrapCondition).
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> clampedOnTrap(OperationTerms<N> terms,
                                                        machine::MeaningTerm<N> clampedResult)
{
    Require(terms.trapsWhen.has_value() && terms.result.has_value()
            && terms.result->width == clampedResult.width);
    terms.clamp = ClampRule::OnTrapCondition;
    terms.clampedResult = clampedResult;
    return terms;
}

/// The terms @p terms of a guard whose lowering selects where @p clampWhen holds, a condition of its own
/// (ClampRule::OwnCondition), giving @p clampedResult there.
/// @param terms A guard's terms.
/// @param clampWhen The 1-bit condition of its clamp.
/// @param clampedResult What it gives there, at its result's width.
/// @return The same terms, so clamped.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> clampedOnItsOwnCondition(OperationTerms<N> terms,
                                                                   machine::MeaningTerm<N> clampWhen,
                                                                   machine::MeaningTerm<N> clampedResult)
{
    Require(clampWhen.width == 1 && terms.result.has_value() && terms.result->width == clampedResult.width);
    terms.clamp = ClampRule::OwnCondition;
    terms.clampWhen = clampWhen;
    terms.clampedResult = clampedResult;
    return terms;
}

/// A row's meaning, built at build time.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct BuiltOperationMeaning
{
    machine::Meaning<N> meaning;       ///< Its nodes, its root its result's (else its trap condition's).
    std::optional<uint16_t> result;    ///< The node of its result, if any.
    std::optional<uint16_t> trapsWhen; ///< The node of its trap condition, if any.
    std::optional<uint16_t> secondTrapsWhen;                       ///< The node of its second, if any.
    runtime::TrapCode secondTrap = runtime::TrapCode::Unreachable; ///< What the second traps with.
    ClampRule clamp = ClampRule::None;                             ///< Where its lowering selects.
    std::optional<uint16_t> clampedResult;                         ///< What it gives where it clamps.
    std::optional<uint16_t> clampWhen; ///< Where it clamps, of an OwnCondition clamp.
    std::optional<uint16_t> accepts;   ///< The node of its NanRule::AnyNan predicate, if any.
    machine::BuiltEffects effects {};  ///< What it writes, in order.
    machine::MemoryOrder order = machine::MemoryOrder::Plain; ///< The order its access gives.
    TrapWrites trapWrites = TrapWrites::Nothing;              ///< What it may have written where it traps.
};

/// Builds a row's meaning with @p build.
/// @tparam N The builder's capacity.
/// @param build From a MeaningBuilder<N>& to the row's OperationTerms.
/// @return Its meaning.
template <std::size_t N, typename Build>
[[nodiscard]] constexpr BuiltOperationMeaning<N> buildOperationMeaning(Build build)
{
    auto builder = machine::MeaningBuilder<N> {};
    auto const terms = build(builder);
    if (terms.trapsWhen.has_value())
        Require(terms.trapsWhen->width == 1);
    if (terms.secondTrapsWhen.has_value())
        Require(terms.trapsWhen.has_value() && terms.secondTrapsWhen->width == 1);
    if (terms.accepts.has_value())
        Require(terms.result.has_value() && terms.accepts->width == 1);
    auto const indexOf = [](auto const& term) {
        return term.index;
    };
    // The root: its result, else its trap condition, else its first write's value, else a contract meaning's
    // call, else (a fence, or a meaning that computes and writes nothing: a write barrier's) a 1-bit 0.
    auto const root = [&] {
        if (terms.result.has_value())
            return *terms.result;
        if (terms.trapsWhen.has_value())
            return *terms.trapsWhen;
        if (terms.effects.count > 0)
            return terms.effects.terms[0].value;
        if (terms.transition.has_value())
            return *terms.transition;
        return builder.constant(0, 1);
    }();
    return { .meaning = builder.finish(root),
             .result = terms.result.transform(indexOf),
             .trapsWhen = terms.trapsWhen.transform(indexOf),
             .secondTrapsWhen = terms.secondTrapsWhen.transform(indexOf),
             .secondTrap = terms.secondTrap,
             .clamp = terms.clamp,
             .clampedResult = terms.clampedResult.transform(indexOf),
             .clampWhen = terms.clampWhen.transform(indexOf),
             .accepts = terms.accepts.transform(indexOf),
             .effects = machine::builtEffectsOf(terms.effects),
             .order = terms.order,
             .trapWrites = terms.trapWrites };
}

// The integer operations' building blocks (Task 8 of #536): what Wasm's integer instructions share.

/// Operand @p operand of an integer operation, @p width bits of its register.
/// @param build The row's builder.
/// @param operand The operand's index.
/// @param width 32 for an I32 operand, 64 for an I64 one.
/// @return Its term.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> integerOperand(machine::MeaningBuilder<N>& build,
                                                               unsigned operand,
                                                               uint8_t width)
{
    return build.variable(operationVariableOf(operand), width);
}

/// A comparison's 1-bit @p holds as Wasm's i32 result: 1 or 0.
/// @return Its term, 32 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> truthOf(machine::MeaningTerm<N> holds)
{
    return machine::meaning::zeroExtend(holds, 32);
}

/// A shift or rotate count as Wasm takes it: @p count modulo the width of @p value.
/// @return Its term, at @p count's width.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> wasmCountOf(machine::MeaningTerm<N> count)
{
    return machine::meaning::bitAnd(count, count.builder->constant(count.width - 1U, count.width));
}

/// Whether @p value is zero, 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> isZero(machine::MeaningTerm<N> value)
{
    return machine::meaning::equal(value, value.builder->constant(0, value.width));
}

/// Whether @p dividend / @p divisor overflows in two's complement: the least value divided by -1, 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> signedDivisionOverflows(machine::MeaningTerm<N> dividend,
                                                                        machine::MeaningTerm<N> divisor)
{
    namespace meaning = machine::meaning;
    auto const width = dividend.width;
    auto const least = dividend.builder->constant(uint64_t { 1 } << (width - 1U), width);
    auto const minusOne = meaning::bitNot(dividend.builder->constant(0, width));
    return meaning::bitAnd(meaning::equal(dividend, least), meaning::equal(divisor, minusOne));
}

/// The 128-bit value of the operands @p low and @p high of a wide operation: @p high above @p low.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> wideOperand(machine::MeaningBuilder<N>& build,
                                                            unsigned low,
                                                            unsigned high)
{
    return machine::meaning::concat(integerOperand(build, high, 64), integerOperand(build, low, 64));
}

// The vector operations' building blocks (#537).

/// Operand @p operand of a vector operation: its register's 128 bits.
/// @param build The row's builder.
/// @param operand The operand's index.
/// @return Its term, 128 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> vectorOperand(machine::MeaningBuilder<N>& build,
                                                              unsigned operand)
{
    return build.variable(operationVariableOf(operand), 128);
}

/// The 128-bit immediates of a vector operation: v128.const's Value (its two 64-bit immediates, the high one
/// above), i8x16.shuffle's ShuffleLane (its sixteen lane indices, lane i's in byte i), each one variable.
/// @param build The row's builder.
/// @param field The immediate.
/// @return Its term, 128 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> vectorImmediate(machine::MeaningBuilder<N>& build,
                                                                ImmediateField field)
{
    return build.variable(operationVariableOf(field), 128);
}

// The guards' building blocks (#536): what Guards.hpp's functions share.

/// guardedIndexOf(type, bits) of operand @p operand, its type its type variable's: an I32's low 32 bits,
/// zero-extended, an I64's 64.
/// @return Its term, 64 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> guardedIndexOperand(machine::MeaningBuilder<N>& build,
                                                                    unsigned operand)
{
    namespace meaning = machine::meaning;
    auto const bits = build.variable(operationVariableOf(operand), 64);
    auto const isI64 = meaning::equal(build.variable(operationTypeVariableOf(operand), 8),
                                      build.constant(std::to_underlying(Type::I64), 8));
    return meaning::ifThenElse(isI64, bits, meaning::zeroExtend(meaning::extract(bits, 31, 0), 64));
}

/// The 64-bit field at @p offset of the record @p record points at.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> wordAt(machine::MeaningTerm<N> record, std::size_t offset)
{
    return machine::meaning::load(machine::meaning::add(record, record.builder->constant(offset, 64)), 8);
}

/// The address of the context slot the `slot` immediate names, in the execution state
/// (ExecutionState::contextSlots, #576).
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> contextSlotAddress(machine::MeaningBuilder<N>& build)
{
    namespace meaning = machine::meaning;
    auto const state = build.variable(operationVariableOf(OperationContext::ExecutionState), 64);
    auto const slot = build.variable(operationVariableOf(ImmediateField::ContextSlot), 64);
    auto const slots = build.constant(layoutOf(ExecutionStateField::ContextSlots).offset, 64);
    return meaning::add(meaning::add(state, slots), meaning::mul(slot, build.constant(sizeof(uint64_t), 64)));
}

// The float operations' building blocks (#538): what Wasm's float instructions share.

/// Float operand @p operand, @p width bits of its register: an F32's low 32 bits, an F64's 64, a V128's 128.
/// @return Its term.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> floatOperand(machine::MeaningBuilder<N>& build,
                                                             unsigned operand,
                                                             uint8_t width)
{
    return build.variable(operationVariableOf(operand), width);
}

/// The terms of a NanRule::AnyNan row that never traps: @p result, and the predicate that a result a lowering
/// computes (operationResultVariable()) is one it allows, a NaN of any payload where a lane of @p result is a
/// NaN (machine::meaning::isAllowedUnderAnyNan()).
/// @param result Its result.
/// @param laneBits Its float lanes' width: 32 or 64, a scalar's whole width.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> anyNanTerms(machine::MeaningTerm<N> result, uint8_t laneBits)
{
    auto terms = operationTerms(result);
    terms.accepts = machine::meaning::isAllowedUnderAnyNan(
        result, result.builder->variable(operationResultVariable(), result.width), laneBits);
    return terms;
}

/// The terms of the checked truncation @p operation of a float of @p width bits: where it does not trap, the
/// saturating truncation @p kernel computes (which agrees with it there); it traps InvalidConversionToInteger
/// (its row's Trap) where the operand is a NaN, else IntegerOverflow where it lies outside the open interval
/// of TruncationBoundTable. Both conditions are exact predicates on the operand's bits, which a solver checks
/// without the kernel.
/// @return Its terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> checkedTruncationTerms(machine::MeaningBuilder<N>& build,
                                                                 Operation operation,
                                                                 uint8_t width,
                                                                 numerics::NumericKernel kernel)
{
    namespace meaning = machine::meaning;
    auto const bounds = truncationBoundsOf(operation);
    Require(bounds.has_value());
    auto const value = floatOperand(build, 0, width);
    return doublyTrappingTerms(
        meaning::apply(kernel, value),
        meaning::isNan(value),
        meaning::bitNot(meaning::isInsideOpenInterval(value, bounds->lower, bounds->upper)),
        runtime::TrapCode::IntegerOverflow);
}

/// What a relaxed min or max gives, where its choices differ (numerics/RelaxedResults.hpp's ExtremumRules).
enum class ExtremumPick : uint8_t
{
    First,   ///< The first operand's bits.
    Second,  ///< The second operand's bits.
    Ordered, ///< The zero ordered by sign: -0 for min, +0 for max.
};

/// One choice of relaxed min and max, from 1: what it picks where the first operand is a NaN, else where the
/// second is, else for zeros of opposite signs; elsewhere it is Wasm's min or max.
struct ExtremumChoice
{
    ExtremumPick firstNan;  ///< The first operand is a NaN.
    ExtremumPick secondNan; ///< The second is, the first not.
    ExtremumPick zeros;     ///< Zeros of opposite signs.
};

/// Relaxed min and max's choices 1 to 3, at index choice - 1, as RelaxedResults.hpp states them.
inline constexpr auto ExtremumChoices = std::to_array<ExtremumChoice>({
    { .firstNan = ExtremumPick::First, .secondNan = ExtremumPick::First, .zeros = ExtremumPick::First },
    { .firstNan = ExtremumPick::Second, .secondNan = ExtremumPick::Second, .zeros = ExtremumPick::Second },
    { .firstNan = ExtremumPick::Second, .secondNan = ExtremumPick::First, .zeros = ExtremumPick::Ordered },
});

/// Choice @p choice (1 to 3) of relaxed min or max of @p first and @p second, lane by lane of @p laneBits:
/// the operand ExtremumChoices picks, or @p orderedZero, where the choices differ; elsewhere @p scalarKernel
/// (Wasm's min or max) of the two lanes, which there is exact. Bit for bit (NanRule::Exact).
/// @return Its term.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> relaxedExtremumOf(numerics::NumericKernel scalarKernel,
                                                                  uint8_t laneBits,
                                                                  uint64_t orderedZero,
                                                                  uint8_t choice,
                                                                  machine::MeaningTerm<N> first,
                                                                  machine::MeaningTerm<N> second)
{
    namespace meaning = machine::meaning;
    Require(choice >= 1 && choice <= ExtremumChoices.size());
    auto const& rule = ExtremumChoices[choice - 1U];
    return meaning::perLane(first.width, laneBits, [&](unsigned index) {
        auto const lhs = meaning::lane(first, index, laneBits);
        auto const rhs = meaning::lane(second, index, laneBits);
        auto const picked = [&](ExtremumPick pick) {
            switch (pick)
            {
                case ExtremumPick::First: return lhs;
                case ExtremumPick::Second: return rhs;
                case ExtremumPick::Ordered: break;
            }
            return first.builder->constant(orderedZero, laneBits);
        };
        auto const oppositeZeros =
            meaning::bitAnd(meaning::bitAnd(meaning::isFloatZero(lhs), meaning::isFloatZero(rhs)),
                            meaning::bitNot(meaning::equal(lhs, rhs)));
        return meaning::ifThenElse(
            meaning::isNan(lhs),
            picked(rule.firstNan),
            meaning::ifThenElse(meaning::isNan(rhs),
                                picked(rule.secondNan),
                                meaning::ifThenElse(oppositeZeros,
                                                    picked(rule.zeros),
                                                    meaning::apply(scalarKernel, lhs, rhs))));
    });
}

/// Relaxed madd's (or nmadd's) choice @p choice of @p a, @p b and @p c, lane by lane of @p laneBits: choice 0
/// fused, @p fused (a * b + c rounded once), choice 1 @p multiply then @p add, each rounded. nmadd negates
/// @p a first (@p negated): on its sign bits, exactly.
/// @return Its term.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> relaxedMultiplyAddOf(numerics::NumericKernel fused,
                                                                     numerics::NumericKernel multiply,
                                                                     numerics::NumericKernel add,
                                                                     uint64_t signMask,
                                                                     uint8_t choice,
                                                                     machine::MeaningTerm<N> a,
                                                                     machine::MeaningTerm<N> b,
                                                                     machine::MeaningTerm<N> c)
{
    namespace meaning = machine::meaning;
    Require(choice <= 1);
    auto const factor =
        signMask == 0 ? a : meaning::bitXor(a, meaning::constant128(*a.builder, signMask, signMask));
    if (choice == 0)
        return meaning::apply(fused, factor, b, c);
    return meaning::apply(add, meaning::apply(multiply, factor, b), c);
}

/// One relaxed truncation's form (numerics/RelaxedResults.hpp's relaxed_trunc): what its two choices share.
struct RelaxedTruncation
{
    numerics::NumericKernel saturating; ///< Choice 0: trunc_sat, a vector kernel.
    Operation bounds;                   ///< The checked scalar truncation whose open interval converts.
    uint8_t laneBits;                   ///< Its float lanes: 32 (f32x4, four), 64 (f64x2, two, the rest 0).
    uint32_t indefinite;                ///< Choice 1's lane for a NaN or out of range: [O]'s indefinite.
};

/// Choice @p choice (0 or 1) of the relaxed truncation @p form of @p operand: choice 0 its saturating
/// truncation; choice 1 that truncation in each lane whose float lies inside the open interval of the
/// TruncationBoundTable row of @p form's bounds, else its indefinite (cvttps2dq's 0x80000000, vcvttps2udq's
/// 0xFFFFFFFF), a NaN's included. An f64x2 form's upper two lanes are 0 either way. Bit for bit.
/// @return Its term.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> relaxedTruncationOf(RelaxedTruncation const& form,
                                                                    uint8_t choice,
                                                                    machine::MeaningTerm<N> operand)
{
    namespace meaning = machine::meaning;
    Require(choice <= 1);
    auto const saturated = meaning::apply(form.saturating, operand);
    if (choice == 0)
        return saturated;
    auto const bounds = truncationBoundsOf(form.bounds);
    Require(bounds.has_value());
    auto const converted = 128U / form.laneBits;
    return meaning::perLane(128, 32, [&](unsigned index) {
        auto const lane = meaning::lane(saturated, index, 32);
        if (index >= converted)
            return lane;
        auto const value = meaning::lane(operand, index, form.laneBits);
        return meaning::ifThenElse(meaning::isInsideOpenInterval(value, bounds->lower, bounds->upper),
                                   lane,
                                   operand.builder->constant(form.indefinite, 32));
    });
}

/// The relaxed truncations' forms, of i32x4.relaxed_trunc_f32x4_s, _f32x4_u, _f64x2_s_zero and _f64x2_u_zero.
inline constexpr auto RelaxedTruncationF32x4S = RelaxedTruncation {
    numerics::NumericKernel::I32x4TruncSatF32x4S, Operation::I32TruncF32S, 32, 0x8000'0000
};
inline constexpr auto RelaxedTruncationF32x4U = RelaxedTruncation {
    numerics::NumericKernel::I32x4TruncSatF32x4U, Operation::I32TruncF32U, 32, 0xFFFF'FFFF
};
inline constexpr auto RelaxedTruncationF64x2SZero = RelaxedTruncation {
    numerics::NumericKernel::I32x4TruncSatF64x2SZero, Operation::I32TruncF64S, 64, 0x8000'0000
};
inline constexpr auto RelaxedTruncationF64x2UZero = RelaxedTruncation {
    numerics::NumericKernel::I32x4TruncSatF64x2UZero, Operation::I32TruncF64U, 64, 0xFFFF'FFFF
};

// Memory effects and orders (#528's E7, #539, #540): what the memory, atomic, table, global and heap
// operations write, and the order an atomic access gives.

/// The terms @p terms with the write @p effect appended to theirs.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> withEffect(OperationTerms<N> terms, machine::EffectTerm<N> effect)
{
    terms.effects.add(effect);
    return terms;
}

/// The terms @p terms, their access giving @p order.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> ordered(OperationTerms<N> terms,
                                                  machine::MemoryOrder order) noexcept
{
    terms.order = order;
    return terms;
}

/// The terms of a row that has no result, never traps and writes @p effects, in order.
template <std::size_t N, std::same_as<machine::EffectTerm<N>>... Rest>
[[nodiscard]] constexpr OperationTerms<N> writingTerms(machine::EffectTerm<N> first, Rest... rest)
{
    auto terms = OperationTerms<N> {};
    for (auto const& effect: std::array { first, rest... })
        terms.effects.add(effect);
    return terms;
}

/// The terms of a row with nothing yet: no result, no trap and no write, for a row that appends its writes.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> noTerms(machine::MeaningBuilder<N>& /*build*/) noexcept
{
    return OperationTerms<N> {};
}

/// The terms of a fence: no result, no write, its order alone.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> fenceTerms(machine::MeaningBuilder<N>& /*build*/,
                                                     machine::MemoryOrder order) noexcept
{
    auto terms = OperationTerms<N> {};
    terms.order = order;
    return terms;
}

/// The widths in bytes an access's `size` immediate names (ImmediateField::Size): a scalar's, then a
/// vector's.
inline constexpr auto AccessSizes = std::to_array<uint8_t>({ 1, 2, 4, 8, VectorBytes });

/// The widths in bytes an atomic access names: a scalar's.
inline constexpr auto AtomicAccessSizes = std::span(AccessSizes).first(4);

/// The `size` immediate @p field of an access, 64 bits.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> sizeImmediate(machine::MeaningBuilder<N>& build,
                                                              ImmediateField field = ImmediateField::Size)
{
    return build.variable(operationVariableOf(field), 64);
}

/// Whether the 64-bit @p size is @p bytes, 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> sizeIs(machine::MeaningTerm<N> size, uint8_t bytes)
{
    return machine::meaning::equal(size, size.builder->constant(bytes, 64));
}

/// The bits below the width of the Type the 8-bit @p type names, all ones, at 128 bits (TypeTable's bytes).
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> typeMaskOf(machine::MeaningTerm<N> type)
{
    namespace meaning = machine::meaning;
    auto& build = *type.builder;
    auto mask = meaning::bitNot(build.constant(0, 128));
    for (auto const& row: TypeTable)
    {
        auto const bits = static_cast<unsigned>(row.bytes) * 8U;
        auto const ofRow =
            bits >= 128 ? meaning::bitNot(build.constant(0, 128))
                        : build.constant(bits == 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << bits) - 1U, 128);
        mask = meaning::ifThenElse(
            meaning::equal(type, build.constant(std::to_underlying(row.type), 8)), ofRow, mask);
    }
    return mask;
}

/// What @p bytes bytes read at @p address give in a register: zero- or sign-extended (the 8-bit @p extension,
/// an Extension) to the width of the 8-bit @p type, zero above, at 128 bits.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> extendedLoad(machine::MeaningTerm<N> address,
                                                             uint8_t bytes,
                                                             machine::MeaningTerm<N> extension,
                                                             machine::MeaningTerm<N> typeMask)
{
    namespace meaning = machine::meaning;
    auto const raw = meaning::load(address, bytes);
    if (raw.width == 128)
        return raw;
    auto const isSigned =
        meaning::equal(extension, address.builder->constant(std::to_underlying(Extension::Sign), 8));
    return meaning::ifThenElse(
        isSigned, meaning::bitAnd(meaning::signExtend(raw, 128), typeMask), meaning::zeroExtend(raw, 128));
}

/// What a load (load, atomic_load, load_field) gives at @p address: the `size` immediate's bytes, extended as
/// its `extension` and `type` immediates say, at 128 bits (extendedLoad()).
/// @param address The address, 64 bits.
/// @param sizes The widths its `size` may name.
/// @return Its term, 128 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> loadedValue(machine::MeaningTerm<N> address,
                                                            std::span<uint8_t const> sizes)
{
    namespace meaning = machine::meaning;
    auto& build = *address.builder;
    auto const size = sizeImmediate(build);
    auto const extension = build.variable(operationVariableOf(ImmediateField::Extension), 8);
    auto const typeMask = typeMaskOf(build.variable(operationVariableOf(ImmediateField::Type), 8));
    auto value = extendedLoad(address, sizes.back(), extension, typeMask);
    for (auto const bytes: sizes.first(sizes.size() - 1) | std::views::reverse)
        value = meaning::ifThenElse(
            sizeIs(size, bytes), extendedLoad(address, bytes, extension, typeMask), value);
    return value;
}

/// The writes of a store of @p value at @p address, its width the 64-bit @p size: one per width of @p sizes,
/// each where @p size names it, of @p value's low bytes, appended to @p terms.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> withSizedStore(OperationTerms<N> terms,
                                                         machine::MeaningTerm<N> size,
                                                         machine::MeaningTerm<N> address,
                                                         machine::MeaningTerm<N> value,
                                                         std::span<uint8_t const> sizes)
{
    namespace meaning = machine::meaning;
    for (auto const bytes: sizes)
        terms.effects.add(
            meaning::storeWhen(sizeIs(size, bytes),
                               address,
                               meaning::extract(value, static_cast<uint8_t>((bytes * 8U) - 1U), 0)));
    return terms;
}

/// One atomic read-modify-write's operation (binary::AtomicOperation) as the meaning's operation it computes
/// of the old bytes and the operand; Exchange's is the operand alone.
struct AtomicOperationMeaningRow
{
    binary::AtomicOperation operation = binary::AtomicOperation::Add; ///< The operation.
    machine::MeaningOp op = machine::MeaningOp::Add; ///< What it writes of old and operand (Exchange: none).
};

/// Every read-modify-write's operation, in AtomicOperation order from Add (Load, Store and CompareExchange
/// are operations of their own).
inline constexpr auto AtomicOperationMeaningTable = std::to_array<AtomicOperationMeaningRow>({
    { .operation = binary::AtomicOperation::Add, .op = machine::MeaningOp::Add },
    { .operation = binary::AtomicOperation::Sub, .op = machine::MeaningOp::Sub },
    { .operation = binary::AtomicOperation::And, .op = machine::MeaningOp::And },
    { .operation = binary::AtomicOperation::Or, .op = machine::MeaningOp::Or },
    { .operation = binary::AtomicOperation::Xor, .op = machine::MeaningOp::Xor },
    { .operation = binary::AtomicOperation::Exchange, .op = machine::MeaningOp::Constant },
});

/// What a read-modify-write of the 8-bit @p operation (its `operation` immediate) writes of the bytes' @p old
/// value and its @p operand (AtomicOperationMeaningTable).
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> readModifyWritten(machine::MeaningTerm<N> operation,
                                                                  machine::MeaningTerm<N> old,
                                                                  machine::MeaningTerm<N> operand)
{
    namespace meaning = machine::meaning;
    auto& build = *old.builder;
    auto written = operand;
    for (auto const& row: AtomicOperationMeaningTable)
    {
        if (row.op == machine::MeaningOp::Constant)
            continue;
        auto const computed =
            build.append({ .op = row.op, .width = old.width, .lhs = old.index, .rhs = operand.index });
        written = meaning::ifThenElse(
            meaning::equal(operation, build.constant(std::to_underlying(row.operation), 8)),
            computed,
            written);
    }
    return written;
}

/// The address of the record of entity @p index of a table of pointers the instance context's @p field holds
/// (InstanceContextField::Memories, Tables, Globals): the pointer at index × 8 past the table.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> contextRecordOf(machine::MeaningBuilder<N>& build,
                                                                InstanceContextField field,
                                                                machine::MeaningTerm<N> index)
{
    namespace meaning = machine::meaning;
    auto const context = build.variable(operationVariableOf(OperationContext::InstanceContext), 64);
    auto const records = wordAt(context, layoutOf(field).offset);
    return meaning::load(meaning::add(records, meaning::mul(index, build.constant(sizeof(void*), 64))), 8);
}

/// The 64-bit index immediate @p field (a memory's, a table's, a global's).
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> indexImmediate(machine::MeaningBuilder<N>& build,
                                                               ImmediateField field)
{
    return build.variable(operationVariableOf(field), 64);
}

/// The view of the table the `table` immediate names: table 0's straight from the instance context
/// (InstanceContextField::Table0), any other's through the context's tables, as checkTable reads it.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> tableViewOf(machine::MeaningBuilder<N>& build)
{
    namespace meaning = machine::meaning;
    auto const table = indexImmediate(build, ImmediateField::Table);
    auto const context = build.variable(operationVariableOf(OperationContext::InstanceContext), 64);
    return meaning::ifThenElse(isZero(table),
                               wordAt(context, layoutOf(InstanceContextField::Table0).offset),
                               contextRecordOf(build, InstanceContextField::Tables, table));
}

/// The field at @p offset, @p bytes wide, of the record @p record points at.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> fieldAt(machine::MeaningTerm<N> record,
                                                        std::size_t offset,
                                                        std::size_t bytes)
{
    return machine::meaning::load(machine::meaning::add(record, record.builder->constant(offset, 64)),
                                  static_cast<uint8_t>(bytes));
}

/// The entry @p index of the array of @p bytes-wide entries the instance context's @p field points at.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> contextEntryOf(machine::MeaningBuilder<N>& build,
                                                               InstanceContextField field,
                                                               machine::MeaningTerm<N> index,
                                                               std::size_t bytes)
{
    namespace meaning = machine::meaning;
    auto const context = build.variable(operationVariableOf(OperationContext::InstanceContext), 64);
    auto const entries = wordAt(context, layoutOf(field).offset);
    return meaning::load(meaning::add(entries, meaning::mul(index, build.constant(bytes, 64))),
                         static_cast<uint8_t>(bytes));
}

/// A Ref word's address: its bits from RefWordAddressShift, 64 bits.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> refAddressOf(machine::MeaningTerm<N> reference)
{
    return machine::meaning::lshr(reference, reference.builder->constant(RefWordAddressShift, 64));
}

/// Whether a Ref word is a null: its kind byte RefKind::Null, 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> refIsNull(machine::MeaningTerm<N> reference)
{
    return machine::meaning::equal(
        machine::meaning::extract(reference, 7, 0),
        reference.builder->constant(std::to_underlying(runtime::RefKind::Null), 8));
}

/// A Ref word without its view (heap.kind): what ref.eq compares and convertView rewrites.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> withoutView(machine::MeaningTerm<N> reference)
{
    return machine::meaning::bitAnd(
        reference, reference.builder->constant(~(uint64_t { 0xFF } << RefWordHeapKindShift), 64));
}

/// The GC heap's view (ExecutionStateField::GcHeap) and the field @p field of it, @p bytes wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> heapViewField(machine::MeaningBuilder<N>& build,
                                                              GcHeapViewField field)
{
    namespace meaning = machine::meaning;
    auto const state = build.variable(operationVariableOf(OperationContext::ExecutionState), 64);
    auto const view = wordAt(state, layoutOf(ExecutionStateField::GcHeap).offset);
    return meaning::load(meaning::add(view, build.constant(layoutOf(field).offset, 64)),
                         static_cast<uint8_t>(layoutOf(field).size));
}

/// Whether the reach @p reach past the object at heap offset @p objectOffset passes the GC heap's bound (D12,
/// HeapCorrupted): its offset less the active half's start, in 32 bits, zero-extended, plus the reach, above
/// the bound. 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> passesHeapBound(machine::MeaningTerm<N> objectOffset,
                                                                machine::MeaningTerm<N> reach)
{
    namespace meaning = machine::meaning;
    auto& build = *objectOffset.builder;
    auto const start = heapViewField(build, GcHeapViewField::ActiveHalfStart);
    auto const bound = heapViewField(build, GcHeapViewField::Bound);
    auto const relative = meaning::zeroExtend(meaning::sub(meaning::extract(objectOffset, 31, 0), start), 64);
    return meaning::unsignedLess(bound, meaning::add(relative, reach));
}

/// What an allocation's inline fast path (reserve_object, reserve_array) gives and writes for an object of
/// @p bytes (P20b, D5): where the GC heap view's bump pointer plus the bytes stays within its limit, the
/// stored step countdown holds the steps they charge (⌈bytes / runtime::AllocationStepBytes⌉,
/// runtime::stepsCharged()) and the store is not interrupted, the object's Ref word, its offset (the bump
/// pointer) above the kind of its type (OperationContext::TypeKind) viewed by any, and the bump pointer
/// advanced and the countdown less the steps are stored; elsewhere a null's word, 0, and both are stored as
/// they were.
template <std::size_t N>
[[nodiscard]] constexpr OperationTerms<N> reservationTerms(machine::MeaningBuilder<N>& build,
                                                           machine::MeaningTerm<N> bytes)
{
    namespace meaning = machine::meaning;
    static_assert(std::has_single_bit(runtime::AllocationStepBytes),
                  "an allocation step's bytes are a shift");
    auto const state = build.variable(operationVariableOf(OperationContext::ExecutionState), 64);
    auto const view = wordAt(state, layoutOf(ExecutionStateField::GcHeap).offset);
    auto const bump = wordAt(view, layoutOf(GcHeapViewField::Bump).offset);
    auto const end = meaning::add(bump, bytes);
    auto const steps = wordAt(state, layoutOf(ExecutionStateField::StepsLeft).offset);
    auto const charged = meaning::lshr(
        meaning::add(bytes, build.constant(runtime::AllocationStepBytes - 1, 64)),
        build.constant(static_cast<uint64_t>(std::countr_zero(runtime::AllocationStepBytes)), 64));
    auto const interrupted =
        meaning::load(meaning::add(wordAt(state, layoutOf(ExecutionStateField::InterruptFlag).offset),
                                   build.constant(runtime::Interrupter::InterruptByteOffset, 64)),
                      1);
    auto const fits =
        meaning::bitAnd(meaning::bitAnd(meaning::bitNot(meaning::unsignedLess(
                                            wordAt(view, layoutOf(GcHeapViewField::Limit).offset), end)),
                                        meaning::bitNot(meaning::unsignedLess(steps, charged))),
                        meaning::equal(interrupted, build.constant(0, 8)));
    auto const kind = meaning::bitOr(
        build.variable(operationVariableOf(OperationContext::TypeKind), 64),
        build.constant(uint64_t { std::to_underlying(binary::AbstractHeapType::Any) } << RefWordHeapKindShift,
                       64));
    auto const word = meaning::bitOr(meaning::shl(bump, build.constant(RefWordAddressShift, 64)), kind);
    auto terms = operationTerms(meaning::ifThenElse(fits, word, build.constant(0, 64)));
    terms = withEffect(
        terms,
        meaning::store(meaning::add(view, build.constant(layoutOf(GcHeapViewField::Bump).offset, 64)),
                       meaning::ifThenElse(fits, end, bump)));
    return withEffect(
        terms,
        meaning::store(
            meaning::add(state, build.constant(layoutOf(ExecutionStateField::StepsLeft).offset, 64)),
            meaning::ifThenElse(fits, meaning::sub(steps, charged), steps)));
}

/// The reference kinds a cast to the abstract heap @p heap passes, bit k for runtime::RefKind k, a null's
/// where @p nullable: its hierarchy's top every non-null kind, a bottom none, a heap between them the kinds
/// runtime::CastTable lists for it (D2). 0 for a defined heap, whose cast reads the referent's type.
[[nodiscard]] constexpr uint64_t kindsPassingCastTo(binary::AbstractHeapType heap,
                                                    binary::Nullable nullable) noexcept
{
    auto const bitOf = [](runtime::RefKind kind) {
        return uint64_t { 1 } << std::to_underlying(kind);
    };
    auto kinds = nullable == binary::Nullable::Yes ? bitOf(runtime::RefKind::Null) : uint64_t { 0 };
    switch (validate::HeapTable[static_cast<std::size_t>(heap)].rank)
    {
        case validate::HeapRank::Top:
            return kinds | (((bitOf(runtime::LastRefKind) << 1U) - 1U) & ~bitOf(runtime::RefKind::Null));
        case validate::HeapRank::Abstract:
            for (auto const& row: runtime::CastTable)
                if (row.heap == heap)
                    kinds |= bitOf(row.kind);
            return kinds;
        case validate::HeapRank::Bottom:
        case validate::HeapRank::BelowAll:
        case validate::HeapRank::Defined: break;
    }
    return kinds;
}

/// The countdown @p countdown less the step a poll's site charges, its `site` immediate's PollSiteTable row:
/// one where the row charges any, none where it charges nothing (an atomic poll's, #541's L2).
/// @param build The builder.
/// @param countdown The countdown before the poll, 64 bits.
/// @return The countdown after it, where it neither runs out nor finds the interrupt flag raised.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> polledCountdown(machine::MeaningBuilder<N>& build,
                                                                machine::MeaningTerm<N> countdown)
{
    auto const site = build.variable(operationVariableOf(ImmediateField::Site), 64);
    auto charge = build.constant(0, 64);
    for (auto const& row: runtime::PollSiteTable)
        if (row.charge != runtime::StepCharge::None)
            charge = machine::meaning::ifThenElse(
                machine::meaning::equal(site, build.constant(std::to_underlying(row.site), 64)),
                build.constant(1, 64),
                charge);
    return machine::meaning::sub(countdown, charge);
}

/// The variables of an operation's meaning a contract's call may read: its operands' and its immediates'.
inline constexpr auto ContractCallVariables =
    std::size_t { OperationOperandVariables } + OperationImmediateVariables;

/// @return Which of the operand and immediate variables the node @p call of @p nodes reaches (its children
///         come before their parents, so one pass down marks them).
template <std::size_t Count>
[[nodiscard]] constexpr std::array<bool, ContractCallVariables> variablesReachedBy(
    std::array<machine::MeaningNode, Count> const& nodes, uint16_t call) noexcept
{
    auto reached = std::array<bool, Count> {};
    auto reads = std::array<bool, ContractCallVariables> {};
    reached[call] = true;
    for (auto const index:
         std::views::iota(std::size_t { 0 }, std::size_t { call } + 1U) | std::views::reverse)
    {
        if (!reached[index])
            continue;
        auto const& each = nodes[index];
        if (each.op == machine::MeaningOp::Variable && each.literal < ContractCallVariables)
            reads[each.literal] = true;
        auto const children = machine::operandsOf(each);
        for (auto const child: std::span(children).first(machine::operandCountOf(each)))
            if (child < index)
                reached[child] = true;
    }
    return reads;
}

/// @return Whether @p built states @p contract (#541's E19): its result, or where it has none its root (its
///         transition), a MeaningOp::Call of the contract's callee (calleeLiteralOf()), which reads what
///         names that callee where its operands do (CalleeKindTable, #541's L4); no trap condition and no
///         write of its own, which the contract's effects state. Where the contract says
///         CallOperands::Stated, @p operation's operand list is fixed and the call reads every operand of it;
///         where it says Omitted, the list is variadic.
template <typename Built>
[[nodiscard]] constexpr bool statesItsContract(Built const& built,
                                               OperationContract const& contract,
                                               Operation operation) noexcept
{
    if (built.trapsWhen || built.secondTrapsWhen || !built.effects.view().empty())
        return false;
    auto const call = built.result.value_or(built.meaning.root);
    auto const& node = built.meaning.nodes[call];
    if (node.op != machine::MeaningOp::Call || machine::calleeOf(node.literal) != calleeLiteralOf(contract))
        return false;
    auto const reads = variablesReachedBy(built.meaning.nodes, call);
    if (!std::ranges::all_of(CalleeKindTable[std::to_underlying(contract.calleeKind)].variables(),
                             [&](uint16_t variable) { return reads[variable]; }))
        return false;
    auto const& signature = operandSignatureRow(operationRow(operation).operands);
    if (contract.operands == CallOperands::Omitted)
        return signature.tail == OperandTail::Variadic;
    if (signature.tail != OperandTail::Fixed || signature.count > OperationOperandVariables)
        return false;
    return std::ranges::all_of(std::views::iota(0U, unsigned { signature.count }),
                               [&](unsigned operand) { return reads[operand]; });
}

namespace detail
{
    namespace meaning = machine::meaning;

#define ISOLINE_OPERATION_MEANING(Name, Nodes, Build) \
    inline constexpr auto Name##Meaning = buildOperationMeaning<Nodes>(Build);
#define ISOLINE_TRAPPING_OPERATION_MEANING(Name, Nodes, Trap, Build) \
    ISOLINE_OPERATION_MEANING(Name, Nodes, Build)
#define ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING(Name, Nodes, Build) \
    ISOLINE_OPERATION_MEANING(Name, Nodes, Build)
#define ISOLINE_RELAXED_OPERATION_MEANING(Name, Choice, Nodes, Build) \
    inline constexpr auto Name##Relaxed##Choice##Meaning = buildOperationMeaning<Nodes>(Build);
#define ISOLINE_FLOAT_OPERATION_MEANING(Name, Nodes, Rule, Build)                                            \
    ISOLINE_OPERATION_MEANING(Name, Nodes, Build)                                                            \
    static_assert(Name##Meaning.accepts.has_value() == (machine::NanRule::Rule == machine::NanRule::AnyNan), \
                  #Name ": a NanRule::AnyNan row states its predicate (anyNanTerms()), no other row one");
#define ISOLINE_FLOAT_TRAPPING_OPERATION_MEANING(Name, Nodes, Rule, Trap, Build) \
    ISOLINE_FLOAT_OPERATION_MEANING(Name, Nodes, Rule, Build)
#define ISOLINE_RELAXED_FLOAT_OPERATION_MEANING(Name, Choice, Nodes, Rule, Build) \
    ISOLINE_RELAXED_OPERATION_MEANING(Name, Choice, Nodes, Build)                 \
    static_assert(Name##Relaxed##Choice##Meaning.accepts.has_value()              \
                      == (machine::NanRule::Rule == machine::NanRule::AnyNan),    \
                  #Name ": a NanRule::AnyNan row states its predicate (anyNanTerms()), no other row one");
#define ISOLINE_CONTRACT_OPERATION_MEANING(Name, Contract, Nodes, Build)                                 \
    ISOLINE_OPERATION_MEANING(Name, Nodes, Build)                                                        \
    inline constexpr auto Name##StatedContract = (Contract);                                             \
    static_assert(statesItsContract(Name##Meaning, Name##StatedContract, Operation::Name),               \
                  #Name                                                                                  \
                  ": a contract meaning's result is a call of its callee over every operand it states, " \
                  "and it states no trap or write of its own");
#include <isoline/compiler/intermediate/OperationMeanings.def>
#undef ISOLINE_CONTRACT_OPERATION_MEANING
#undef ISOLINE_RELAXED_FLOAT_OPERATION_MEANING
#undef ISOLINE_FLOAT_TRAPPING_OPERATION_MEANING
#undef ISOLINE_FLOAT_OPERATION_MEANING
#undef ISOLINE_RELAXED_OPERATION_MEANING
#undef ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_OPERATION_MEANING
} // namespace detail

/// Every operation's meaning, one row per row of OperationMeanings.def, keyed by its operation.
inline constexpr auto OperationMeaningTable = std::to_array<OperationMeaning>({
#define ISOLINE_OPERATION_MEANING_FIELDS(Name, Trap, Source, Rule)                                      \
    .operation = Operation::Name, .nodes = detail::Name##Meaning.meaning.nodes,                         \
    .result = detail::Name##Meaning.result, .trapsWhen = detail::Name##Meaning.trapsWhen,               \
    .trap = runtime::TrapCode::Trap, .trapSource = TrapCodeSource::Source,                              \
    .secondTrapsWhen = detail::Name##Meaning.secondTrapsWhen,                                           \
    .secondTrap = detail::Name##Meaning.secondTrap, .clamp = detail::Name##Meaning.clamp,               \
    .clampedResult = detail::Name##Meaning.clampedResult, .clampWhen = detail::Name##Meaning.clampWhen, \
    .nanRule = machine::NanRule::Rule, .accepts = detail::Name##Meaning.accepts,                        \
    .effects = detail::Name##Meaning.effects.view(), .order = detail::Name##Meaning.order,              \
    .trapWrites = detail::Name##Meaning.trapWrites
#define ISOLINE_OPERATION_MEANING_ROW(Name, Trap, Source, Rule) \
    { ISOLINE_OPERATION_MEANING_FIELDS(Name, Trap, Source, Rule) },
#define ISOLINE_CONTRACT_OPERATION_MEANING(Name, Contract, Nodes, Build) \
    { ISOLINE_OPERATION_MEANING_FIELDS(Name, Unreachable, Row, Exact),   \
      .contract = detail::Name##StatedContract,                          \
      .call = detail::Name##Meaning.result.value_or(detail::Name##Meaning.meaning.root) },
#define ISOLINE_TRAPPING_OPERATION_MEANING(Name, Nodes, Trap, Build) \
    ISOLINE_OPERATION_MEANING_ROW(Name, Trap, Row, Exact)
#define ISOLINE_OPERATION_MEANING(Name, Nodes, Build) \
    ISOLINE_OPERATION_MEANING_ROW(Name, Unreachable, Row, Exact)
#define ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING(Name, Nodes, Build) \
    ISOLINE_OPERATION_MEANING_ROW(Name, Unreachable, TrapImmediate, Exact)
#define ISOLINE_RELAXED_OPERATION_MEANING(Name, Choice, Nodes, Build)
#define ISOLINE_FLOAT_OPERATION_MEANING(Name, Nodes, Rule, Build) \
    ISOLINE_OPERATION_MEANING_ROW(Name, Unreachable, Row, Rule)
#define ISOLINE_FLOAT_TRAPPING_OPERATION_MEANING(Name, Nodes, Rule, Trap, Build) \
    ISOLINE_OPERATION_MEANING_ROW(Name, Trap, Row, Rule)
#define ISOLINE_RELAXED_FLOAT_OPERATION_MEANING(Name, Choice, Nodes, Rule, Build)
#include <isoline/compiler/intermediate/OperationMeanings.def>
#undef ISOLINE_RELAXED_FLOAT_OPERATION_MEANING
#undef ISOLINE_FLOAT_TRAPPING_OPERATION_MEANING
#undef ISOLINE_FLOAT_OPERATION_MEANING
#undef ISOLINE_RELAXED_OPERATION_MEANING
#undef ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_OPERATION_MEANING
#undef ISOLINE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_OPERATION_MEANING_ROW
#undef ISOLINE_OPERATION_MEANING_FIELDS
#undef ISOLINE_CONTRACT_OPERATION_MEANING
});

/// The meaning of a relaxed operation under one of its choices (#528's E11): what the operation computes
/// where a target's lowering takes that choice of numerics/RelaxedResults.hpp, which a target's
/// RelaxedChoices.hpp names for each of its rows.
struct RelaxedOperationMeaning
{
    OperationMeaning meaning; ///< Its meaning, of its operation.
    uint8_t choice = 0;       ///< The choice of RelaxedChoiceTable, for its operator, that it computes.
};

namespace detail
{
    /// Every relaxed row of OperationMeanings.def, then an end marker, which RelaxedOperationMeaningTable
    /// leaves out: a table of no relaxed row yet still has one.
    inline constexpr auto RelaxedOperationMeaningRows = std::to_array<RelaxedOperationMeaning>({
#define ISOLINE_OPERATION_MEANING(Name, Nodes, Build)
#define ISOLINE_TRAPPING_OPERATION_MEANING(Name, Nodes, Trap, Build)
#define ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING(Name, Nodes, Build)
#define ISOLINE_RELAXED_FLOAT_OPERATION_MEANING(Name, Choice, Nodes, Rule, Build)     \
    { .meaning = { .operation = Operation::Name,                                      \
                   .nodes = Name##Relaxed##Choice##Meaning.meaning.nodes,             \
                   .result = Name##Relaxed##Choice##Meaning.result,                   \
                   .trapsWhen = Name##Relaxed##Choice##Meaning.trapsWhen,             \
                   .trap = runtime::TrapCode::Unreachable,                            \
                   .trapSource = TrapCodeSource::Row,                                 \
                   .secondTrapsWhen = Name##Relaxed##Choice##Meaning.secondTrapsWhen, \
                   .secondTrap = Name##Relaxed##Choice##Meaning.secondTrap,           \
                   .clamp = Name##Relaxed##Choice##Meaning.clamp,                     \
                   .clampedResult = Name##Relaxed##Choice##Meaning.clampedResult,     \
                   .clampWhen = Name##Relaxed##Choice##Meaning.clampWhen,             \
                   .nanRule = machine::NanRule::Rule,                                 \
                   .accepts = Name##Relaxed##Choice##Meaning.accepts,                 \
                   .effects = Name##Relaxed##Choice##Meaning.effects.view(),          \
                   .order = Name##Relaxed##Choice##Meaning.order },                   \
      .choice = (Choice) },
#define ISOLINE_RELAXED_OPERATION_MEANING(Name, Choice, Nodes, Build) \
    ISOLINE_RELAXED_FLOAT_OPERATION_MEANING(Name, Choice, Nodes, Exact, Build)
#define ISOLINE_FLOAT_OPERATION_MEANING(Name, Nodes, Rule, Build)
#define ISOLINE_FLOAT_TRAPPING_OPERATION_MEANING(Name, Nodes, Rule, Trap, Build)
#define ISOLINE_CONTRACT_OPERATION_MEANING(Name, Contract, Nodes, Build)
#include <isoline/compiler/intermediate/OperationMeanings.def>
#undef ISOLINE_CONTRACT_OPERATION_MEANING
#undef ISOLINE_FLOAT_TRAPPING_OPERATION_MEANING
#undef ISOLINE_FLOAT_OPERATION_MEANING
#undef ISOLINE_RELAXED_FLOAT_OPERATION_MEANING
#undef ISOLINE_RELAXED_OPERATION_MEANING
#undef ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_TRAPPING_OPERATION_MEANING
#undef ISOLINE_OPERATION_MEANING
        RelaxedOperationMeaning {},
    });
} // namespace detail

/// Every relaxed operation's meaning under each choice a row of OperationMeanings.def gives it.
inline constexpr auto RelaxedOperationMeaningTable =
    std::span(detail::RelaxedOperationMeaningRows).first(detail::RelaxedOperationMeaningRows.size() - 1);

/// The meaning of the relaxed operation @p operation under its choice @p choice.
/// @param operation The relaxed operation.
/// @param choice Its choice of RelaxedChoiceTable.
/// @return Its meaning; none where no row gives that choice one yet.
[[nodiscard]] constexpr std::optional<OperationMeaning> relaxedMeaningOf(Operation operation,
                                                                         uint8_t choice) noexcept
{
    for (auto const& row: RelaxedOperationMeaningTable)
        if (row.meaning.operation == operation && row.choice == choice)
            return row.meaning;
    return std::nullopt;
}

/// The meaning of @p operation.
/// @param operation The operation.
/// @return Its meaning; none for an operation without one yet.
[[nodiscard]] constexpr std::optional<OperationMeaning> meaningOf(Operation operation) noexcept
{
    auto const row = std::ranges::find(OperationMeaningTable, operation, &OperationMeaning::operation);
    if (row == OperationMeaningTable.end())
        return std::nullopt;
    return *row;
}

} // namespace isoline::compiler::intermediate
