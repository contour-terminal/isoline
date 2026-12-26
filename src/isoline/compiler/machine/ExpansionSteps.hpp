// SPDX-License-Identifier: Apache-2.0
#pragma once

// #528's E8: the post-allocation step dialect. A pseudo-instruction that the register allocator sees as one
// instruction, with its operand constraints, and that expands into several after allocation (arm64's
// exclusive retry loops) states its body as ExpansionSteps: instructions over its allocated operands, the
// target's fixed scratch registers and immediates, and local labels bound and branched to. The steps name no
// virtual register, so no spill or reload can fall between two of them; isWellFormedExpansion() checks at
// build time that nothing else that touches memory stands between a load-exclusive and the store-exclusive
// that closes its pair, where it could clear the exclusive monitor and the loop never succeed. Each target
// interprets the steps (its expandSteps(), over runExpansion() and ExpansionInterpreter.hpp's operands).
//
// #541's E20 grows it into the one way code is emitted after allocation: role registers (ExpansionRole),
// frame quantities (FrameQuantity) and execution-state fields that C++ computes and steps read, physical
// registers, a variadic operand tail, steps present only under expansion facts (ExpansionFact: `when`,
// `unless`), and loops over a list (ExpansionIteration: ForEach, EndForEach), each body checked once, since
// every iteration begins as the first.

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

namespace isoline::compiler::machine
{

/// What an ExpansionStep does.
enum class ExpansionStepKind : uint8_t
{
    Instruction, ///< A target instruction of `form` (expansionTableForm(): one its pseudo's operands choose).
    Bind,        ///< Binds the local label `label` here; emits nothing.
    BranchTo, ///< A branch instruction of `form` to the local label `label`: an ExpansionSlot::Label operand.
    /// Opens a loop over the elements of `iteration`: the steps up to its EndForEach, once per element, each
    /// with ExpansionSlot::Element that element. Emits nothing itself.
    ForEach,
    EndForEach, ///< Closes the open ForEach.
};

/// A value an ExpansionStep's operand names.
enum class ExpansionSlot : uint8_t
{
    Operand0,  ///< The pseudo-instruction's first operand, as the register allocator left it.
    Operand1,  ///< Its second operand.
    Operand2,  ///< Its third operand.
    Operand3,  ///< Its fourth operand.
    Operand4,  ///< Its fifth operand.
    Operand5,  ///< Its sixth operand.
    Scratch0,  ///< The target's first scratch register, which no allocated value holds.
    Scratch1,  ///< Its second scratch register.
    Zero,      ///< The zero register, read (or written, the value discarded).
    Immediate, ///< The immediate `value`.
    /// An immediate of the target's table, `value` which, chosen by the pseudo's operands as its table forms
    /// are (a narrow compare's zero-extension's top bit): no number of the row's.
    TableImmediate,
    Label, ///< The branch's local label, the step's `label`.
    /// Operand `value` of the pseudo-instruction's operands, counted from its first: a variadic tail's, past
    /// the six Operand slots.
    OperandList,
    Role,       ///< The register of the role `value` (ExpansionRole), its `index`th (a stub's argument k).
    FrameValue, ///< The frame quantity `value` (FrameQuantity), an immediate the target computes.
    StateField, ///< The displacement of the execution-state or context field `value`, the target's own.
    Physical,   ///< The physical register numbered `value` in the target's General register file.
    Element,    ///< The element of the enclosing ForEach's iteration (only inside one).
    None,       ///< No value: an unused operand.
};

/// A register a role names (ExpansionSlot::Role): the target says which it is, by its RegisterRoles, its
/// conventions and the pseudo's call.
enum class ExpansionRole : uint8_t
{
    ExecutionState,  ///< The register holding the invocation's ExecutionState*.
    InstanceContext, ///< The register holding the running function's InstanceContext*.
    Countdown,       ///< The register holding the live step countdown, where one does.
    StackPointer,    ///< The stack pointer.
    FramePointer,    ///< The frame pointer.
    Link,            ///< The link register, where the target has one.
    Scratch,         ///< The target's scratch register `index`, which no allocated value holds.
    StubArgument,    ///< The host convention's argument register `index` of a stub call.
    Result,          ///< The convention's result register `index`.
};

/// A quantity of the function's frame (ExpansionSlot::FrameValue), computed by the target's C++ from the
/// frame's layout and read by steps as an immediate.
enum class FrameQuantity : uint8_t
{
    FrameBytes,    ///< The frame's bytes below its record.
    SavesOffset,   ///< Where the callee-saved registers' saves start.
    OutgoingBytes, ///< The outgoing argument area's bytes.
    PoppedBytes,   ///< The bytes a return pops (a callee-cleanup convention's arguments).
    PushedBytes,   ///< The bytes the prologue pushes.
    KeptBytes,     ///< The bytes a slow path keeps its live registers in.
    ProbePages,    ///< The pages a large frame's probe touches.
};

/// A fact of the function, its target or its OS ABI that selects an expansion's steps (`when`, `unless`):
/// a space of its own, apart from the selection dialect's machine::Fact.
enum class ExpansionFact : uint8_t
{
    HasFrame,      ///< The function sets up a frame.
    Leaf,          ///< It calls nothing.
    Probes,        ///< Its frame is large enough to probe.
    LargeFrame,    ///< Its frame's bytes exceed one adjustment's immediate.
    IntelCet,      ///< Code for Intel CET: endbr64 at indirect-branch targets, a shadow stack.
    ArmBti,        ///< Code for Arm BTI: landing pads at indirect-branch targets.
    ArmPac,        ///< Code that signs its return addresses (Arm PAC).
    ArmGcs,        ///< Code under Arm's guarded control stack.
    RecordsExits,  ///< It records an exit frame where it leaves for the runtime.
    Charged,       ///< It charges the step countdown at its entry.
    CalleeCleanup, ///< Its convention pops its stack arguments in the callee.
    WindowsAbi,    ///< Its OS ABI is Windows x64's or Arm64's.
};

/// How many ExpansionFacts there are.
inline constexpr auto ExpansionFactCount = std::size_t { std::to_underlying(ExpansionFact::WindowsAbi) + 1 };

static_assert(ExpansionFactCount <= 64, "ExpansionFacts holds the facts in one 64-bit word");

/// A set of ExpansionFacts.
class ExpansionFacts
{
  public:
    constexpr ExpansionFacts() noexcept = default;

    /// The set of exactly @p facts.
    /// @param facts The facts it holds.
    template <std::same_as<ExpansionFact>... Members>
    constexpr explicit ExpansionFacts(Members... facts) noexcept:
        _bits { (uint64_t { 0 } | ... | bitOf(facts)) }
    {
    }

    /// @return This set and @p fact.
    [[nodiscard]] constexpr ExpansionFacts with(ExpansionFact fact) const noexcept
    {
        return fromBits(_bits | bitOf(fact));
    }

    /// @return Whether the set holds @p fact.
    [[nodiscard]] constexpr bool contains(ExpansionFact fact) const noexcept
    {
        return (_bits & bitOf(fact)) != 0;
    }

    /// @return Whether the set holds every fact of @p facts.
    [[nodiscard]] constexpr bool containsAll(ExpansionFacts facts) const noexcept
    {
        return (_bits & facts._bits) == facts._bits;
    }

    /// @return Whether the set holds any fact of @p facts.
    [[nodiscard]] constexpr bool intersects(ExpansionFacts facts) const noexcept
    {
        return (_bits & facts._bits) != 0;
    }

    /// @return Whether the set holds no fact.
    [[nodiscard]] constexpr bool empty() const noexcept { return _bits == 0; }

    /// @return The set's bits, fact k at bit k.
    [[nodiscard]] constexpr uint64_t bits() const noexcept { return _bits; }

    /// @return The set of @p bits, fact k at bit k.
    [[nodiscard]] static constexpr ExpansionFacts fromBits(uint64_t bits) noexcept
    {
        auto facts = ExpansionFacts {};
        facts._bits = bits;
        return facts;
    }

    /// Whether both hold the same facts.
    [[nodiscard]] constexpr bool operator==(ExpansionFacts const&) const noexcept = default;

  private:
    [[nodiscard]] static constexpr uint64_t bitOf(ExpansionFact fact) noexcept
    {
        return uint64_t { 1 } << std::to_underlying(fact);
    }

    uint64_t _bits = 0;
};

/// What a ForEach iterates over: a list its target computes for the function or the pseudo-instruction.
enum class ExpansionIteration : uint8_t
{
    SavedRegisters,     ///< The callee-saved registers the frame saves.
    KeptRegisters,      ///< The registers a slow path keeps across its call.
    StackArgumentWords, ///< A call's argument words on the stack.
    TailWords,          ///< The words a tail call moves into the caller's frame.
    Parameters,         ///< The function's parameters.
    ResultCells,        ///< The cells of its results.
};

/// What an ExpansionStep does to memory: what isWellFormedExpansion() judges a body by.
enum class ExpansionAccess : uint8_t
{
    None,           ///< No access: a register operation, a compare, a branch, clrex.
    LoadExclusive,  ///< A load-exclusive, which opens an exclusive pair (arm64's ldaxr).
    StoreExclusive, ///< A store-exclusive, which closes it (arm64's stlxr).
    Memory,         ///< Any other load or store.
    Spill,          ///< A spill or a reload.
};

/// One operand of an ExpansionStep.
struct ExpansionOperand
{
    ExpansionSlot slot = ExpansionSlot::None; ///< The value it names.
    /// Immediate: the value; TableImmediate: which; OperandList: the operand's position; Role: the
    /// ExpansionRole; FrameValue: the FrameQuantity; StateField: the field; Physical: the register's number.
    int32_t value = 0;
    uint8_t index = 0; ///< Role: which register of the role (a stub's argument k).
};

/// The most operands an ExpansionStep takes.
inline constexpr auto MaxExpansionOperands = std::size_t { 6 };

/// The most local labels one body binds.
inline constexpr auto MaxExpansionLabels = std::size_t { 16 };

/// The most steps one body has, a ForEach's body counted once.
inline constexpr auto MaxExpansionSteps = std::size_t { 64 };

/// The first form value that names a form of the target's table rather than an instruction of its own: the
/// form the pseudo's operands choose (the access's width, the operation), expansionTableForm()'s.
inline constexpr auto ExpansionTableFormBase = uint16_t { 0xFF00 };

/// The form value of the target's table form @p which.
[[nodiscard]] constexpr uint16_t expansionTableForm(uint8_t which) noexcept
{
    return static_cast<uint16_t>(ExpansionTableFormBase + which);
}

/// @return Whether @p form names a form of the target's table (expansionTableForm()).
[[nodiscard]] constexpr bool isExpansionTableForm(uint16_t form) noexcept
{
    return form >= ExpansionTableFormBase;
}

/// One step of an expanded pseudo-instruction's body.
struct ExpansionStep
{
    ExpansionStepKind kind = ExpansionStepKind::Instruction;        ///< What it does.
    uint16_t form = 0;                                              ///< Its target form.
    std::array<ExpansionOperand, MaxExpansionOperands> operands {}; ///< Its operands; the first `count`.
    uint8_t count = 0;                                              ///< How many operands it takes.
    uint8_t label = 0;                                              ///< Bind's and BranchTo's label.
    ExpansionAccess access = ExpansionAccess::None;                 ///< What it does to memory.
    ExpansionFacts when {};   ///< The facts that must all hold for the step to be emitted.
    ExpansionFacts unless {}; ///< The facts none of which may hold for it to be emitted.
    ExpansionIteration iteration = ExpansionIteration::SavedRegisters; ///< ForEach's list.

    /// @return Whether the step is emitted under @p facts: all its `when`, none of its `unless`.
    [[nodiscard]] constexpr bool holdsUnder(ExpansionFacts facts) const noexcept
    {
        return facts.containsAll(when) && !facts.intersects(unless);
    }
};

/// Whether a body is well formed, or what is wrong with it.
enum class ExpansionWellFormedness : uint8_t
{
    Ok,                         ///< Well formed.
    MemoryBetweenExclusivePair, ///< A memory or spill step stands between a load-exclusive and its store.
    UnpairedExclusive, ///< A load-exclusive in an open pair, a store-exclusive outside one, or one open.
    LabelOutOfRange,   ///< A label at or past MaxExpansionLabels.
    LabelBoundTwice,   ///< A label bound twice.
    LabelNeverBound,   ///< A branch to a label no step binds.
    TooManyOperands,   ///< A step of more than MaxExpansionOperands operands.
    TooManySteps,      ///< A body of more than MaxExpansionSteps steps.
    /// A label whose bind and branches are present under different facts (`when`, `unless`), or exclusive
    /// accesses of one pair that are.
    LabelConditionsDiffer,
    LabelBoundInForEach, ///< A label bound inside a ForEach's body: it would be bound once per iteration.
    /// A ForEach inside another, one never closed, an EndForEach without one, or either under facts.
    MalformedForEach,
    ElementOutsideForEach, ///< An ExpansionSlot::Element outside a ForEach's body.
};

namespace detail
{
    /// isWellFormedExpansion()'s walk: what it has seen of a body so far, a step at a time.
    class ExpansionCheck
    {
      public:
        /// @return What is wrong with @p step after the steps before it; none where nothing is.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> step(
            ExpansionStep const& step) noexcept
        {
            if (step.count > MaxExpansionOperands)
                return ExpansionWellFormedness::TooManyOperands;
            if (!_loopOpenedPair.has_value()
                && std::ranges::any_of(
                    std::span { step.operands }.first(step.count),
                    [](ExpansionOperand const& operand) { return operand.slot == ExpansionSlot::Element; }))
                return ExpansionWellFormedness::ElementOutsideForEach;
            if (auto const structure = structureOf(step))
                return structure;
            return accessOf(step);
        }

        /// @return What is wrong with the body once its last step is seen; none where nothing is.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> finish() const noexcept
        {
            if (_open.has_value())
                return ExpansionWellFormedness::UnpairedExclusive;
            if (_loopOpenedPair.has_value())
                return ExpansionWellFormedness::MalformedForEach;
            for (auto const label: std::views::iota(std::size_t { 0 }, MaxExpansionLabels))
            {
                if (!_branched[label].has_value())
                    continue;
                if (!_bound[label].has_value())
                    return ExpansionWellFormedness::LabelNeverBound;
                if (!sameFacts(*_bound[label], *_branched[label]))
                    return ExpansionWellFormedness::LabelConditionsDiffer;
            }
            return std::nullopt;
        }

      private:
        /// @return Whether @p first and @p second are emitted under the same facts.
        [[nodiscard]] static constexpr bool sameFacts(ExpansionStep const& first,
                                                      ExpansionStep const& second) noexcept
        {
            return first.when == second.when && first.unless == second.unless;
        }

        /// @return What is wrong with @p step's loop or label.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> structureOf(
            ExpansionStep const& step) noexcept
        {
            auto const isConditional = !step.when.empty() || !step.unless.empty();
            switch (step.kind)
            {
                case ExpansionStepKind::Instruction: return std::nullopt;
                case ExpansionStepKind::ForEach:
                    if (_loopOpenedPair.has_value() || isConditional)
                        return ExpansionWellFormedness::MalformedForEach;
                    _loopOpenedPair = _open.has_value();
                    return std::nullopt;
                case ExpansionStepKind::EndForEach:
                    if (!_loopOpenedPair.has_value() || isConditional)
                        return ExpansionWellFormedness::MalformedForEach;
                    if (*_loopOpenedPair != _open.has_value())
                        return ExpansionWellFormedness::UnpairedExclusive;
                    _loopOpenedPair.reset();
                    return std::nullopt;
                case ExpansionStepKind::Bind:
                case ExpansionStepKind::BranchTo: return labelOf(step);
            }
            return std::nullopt;
        }

        /// @return What is wrong with @p step's label: a Bind's or a BranchTo's.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> labelOf(
            ExpansionStep const& step) noexcept
        {
            if (step.label >= MaxExpansionLabels)
                return ExpansionWellFormedness::LabelOutOfRange;
            if (step.kind == ExpansionStepKind::BranchTo)
            {
                auto& branched = _branched[step.label];
                if (branched.has_value() && !sameFacts(*branched, step))
                    return ExpansionWellFormedness::LabelConditionsDiffer;
                branched = step;
                return std::nullopt;
            }
            if (_bound[step.label].has_value())
                return ExpansionWellFormedness::LabelBoundTwice;
            if (_loopOpenedPair.has_value())
                return ExpansionWellFormedness::LabelBoundInForEach;
            _bound[step.label] = step;
            return std::nullopt;
        }

        /// @return What is wrong with @p step's access to memory.
        [[nodiscard]] constexpr std::optional<ExpansionWellFormedness> accessOf(
            ExpansionStep const& step) noexcept
        {
            switch (step.access)
            {
                case ExpansionAccess::LoadExclusive:
                    if (_open.has_value())
                        return ExpansionWellFormedness::UnpairedExclusive;
                    _open = step;
                    return std::nullopt;
                case ExpansionAccess::StoreExclusive:
                    if (!_open.has_value())
                        return ExpansionWellFormedness::UnpairedExclusive;
                    if (!sameFacts(*_open, step))
                        return ExpansionWellFormedness::LabelConditionsDiffer;
                    _open.reset();
                    return std::nullopt;
                case ExpansionAccess::Memory:
                case ExpansionAccess::Spill:
                    if (_open.has_value())
                        return ExpansionWellFormedness::MemoryBetweenExclusivePair;
                    return std::nullopt;
                case ExpansionAccess::None: return std::nullopt;
            }
            return std::nullopt;
        }

        std::optional<ExpansionStep> _open {};  ///< The open pair's load-exclusive, if any.
        std::optional<bool> _loopOpenedPair {}; ///< In a ForEach: whether a pair was open at it.
        std::array<std::optional<ExpansionStep>, MaxExpansionLabels> _bound {};    ///< Each label's Bind.
        std::array<std::optional<ExpansionStep>, MaxExpansionLabels> _branched {}; ///< A BranchTo to it.
    };
} // namespace detail

/// @return Whether @p steps are a well-formed body: no memory or spill step between a load-exclusive and the
/// store-exclusive that closes its pair, every pair closed, no pair opened in another, the two under the same
/// facts; each label bound once, outside any loop, and bound where a branch names it, under the branch's
/// facts; each ForEach closed, none inside another and neither end under facts, its body checked once (every
/// iteration begins as the first: a pair open at its EndForEach that was not at its ForEach is unpaired); an
/// element named only inside a loop.
[[nodiscard]] constexpr ExpansionWellFormedness isWellFormedExpansion(
    std::span<ExpansionStep const> steps) noexcept
{
    if (steps.size() > MaxExpansionSteps)
        return ExpansionWellFormedness::TooManySteps;
    auto check = detail::ExpansionCheck {};
    for (auto const& step: steps)
        if (auto const failure = check.step(step))
            return *failure;
    return check.finish().value_or(ExpansionWellFormedness::Ok);
}

/// The element of a ForEach's iteration a step of its body is emitted for.
struct ExpansionElement
{
    ExpansionIteration iteration; ///< The list.
    std::size_t index = 0;        ///< Which of its elements.
};

/// Walks a well-formed body (isWellFormedExpansion()) as a target's expandSteps() emits it: each step that
/// holds under @p facts (ExpansionStep::holdsUnder()), in order, and each ForEach's body once per element of
/// its list, @p countOf's count of them. ForEach and EndForEach themselves are not visited.
/// @param steps The body.
/// @param facts The facts of the function, its target and its OS ABI.
/// @param countOf How many elements an ExpansionIteration has: `std::size_t(ExpansionIteration)`.
/// @param visit What emits a step: `void(ExpansionStep const&, std::optional<ExpansionElement>)`, the
///        element only inside a ForEach's body.
template <typename CountOf, typename Visit>
constexpr void runExpansion(std::span<ExpansionStep const> steps,
                            ExpansionFacts facts,
                            CountOf const& countOf,
                            Visit const& visit)
{
    // Past a ForEach's EndForEach, where the walk resumes; its body runs at the ForEach.
    auto resume = std::size_t { 0 };
    for (auto const position: std::views::iota(std::size_t { 0 }, steps.size()))
    {
        if (position < resume)
            continue;
        auto const& step = steps[position];
        if (step.kind != ExpansionStepKind::ForEach)
        {
            if (step.holdsUnder(facts))
                visit(step, std::optional<ExpansionElement> {});
            continue;
        }
        auto const rest = steps.subspan(position + 1);
        auto const body = rest.first(static_cast<std::size_t>(
            std::ranges::find(rest, ExpansionStepKind::EndForEach, &ExpansionStep::kind) - rest.begin()));
        resume = position + body.size() + 2;
        for (auto const index:
             std::views::iota(std::size_t { 0 }, static_cast<std::size_t>(countOf(step.iteration))))
            for (auto const& inner: body)
                if (inner.holdsUnder(facts))
                    visit(inner,
                          std::optional { ExpansionElement { .iteration = step.iteration, .index = index } });
    }
}

/// The spelling of a body's steps.
namespace expansion
{
    /// The operand @p slot.
    constexpr ExpansionOperand slot(ExpansionSlot slot) noexcept
    {
        return { .slot = slot };
    }

    /// The immediate @p value.
    constexpr ExpansionOperand imm(int32_t value) noexcept
    {
        return { .slot = ExpansionSlot::Immediate, .value = value };
    }

    /// The target's table immediate @p which.
    constexpr ExpansionOperand tableImmediate(int32_t which) noexcept
    {
        return { .slot = ExpansionSlot::TableImmediate, .value = which };
    }

    /// The branch's label.
    constexpr ExpansionOperand label() noexcept
    {
        return { .slot = ExpansionSlot::Label };
    }

    /// Operand @p position of the pseudo-instruction's operands (a variadic tail's).
    constexpr ExpansionOperand operandList(int32_t position) noexcept
    {
        return { .slot = ExpansionSlot::OperandList, .value = position };
    }

    /// The register of @p role, its @p index th.
    constexpr ExpansionOperand role(ExpansionRole role, uint8_t index = 0) noexcept
    {
        return { .slot = ExpansionSlot::Role, .value = std::to_underlying(role), .index = index };
    }

    /// The frame quantity @p quantity.
    constexpr ExpansionOperand frameValue(FrameQuantity quantity) noexcept
    {
        return { .slot = ExpansionSlot::FrameValue, .value = std::to_underlying(quantity) };
    }

    /// The displacement of the target's execution-state or context field @p field.
    constexpr ExpansionOperand stateField(int32_t field) noexcept
    {
        return { .slot = ExpansionSlot::StateField, .value = field };
    }

    /// The physical General register numbered @p number.
    constexpr ExpansionOperand physical(int32_t number) noexcept
    {
        return { .slot = ExpansionSlot::Physical, .value = number };
    }

    /// The enclosing ForEach's element.
    constexpr ExpansionOperand element() noexcept
    {
        return { .slot = ExpansionSlot::Element };
    }

    /// The instruction @p form of @p operands, doing @p access to memory.
    constexpr ExpansionStep instruction(uint16_t form,
                                        std::initializer_list<ExpansionOperand> operands,
                                        ExpansionAccess access = ExpansionAccess::None) noexcept
    {
        auto step = ExpansionStep { .kind = ExpansionStepKind::Instruction,
                                    .form = form,
                                    .count = static_cast<uint8_t>(operands.size()),
                                    .access = access };
        auto position = std::size_t { 0 };
        for (auto const& operand: operands)
            if (position < MaxExpansionOperands)
                step.operands[position++] = operand;
        return step;
    }

    /// The branch @p form of @p operands (label() among them) to the local label @p target.
    constexpr ExpansionStep branchTo(uint16_t form,
                                     std::initializer_list<ExpansionOperand> operands,
                                     uint8_t target) noexcept
    {
        auto step = instruction(form, operands);
        step.kind = ExpansionStepKind::BranchTo;
        step.label = target;
        return step;
    }

    /// The local label @p target bound here.
    constexpr ExpansionStep bind(uint8_t target) noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::Bind, .label = target };
    }

    /// A loop over @p iteration's elements, up to the next endForEach().
    constexpr ExpansionStep forEach(ExpansionIteration iteration) noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::ForEach, .iteration = iteration };
    }

    /// The end of the open forEach().
    constexpr ExpansionStep endForEach() noexcept
    {
        return ExpansionStep { .kind = ExpansionStepKind::EndForEach };
    }

    /// @p step, emitted only where every fact of @p facts holds (and its own `when`).
    constexpr ExpansionStep when(ExpansionFacts facts, ExpansionStep step) noexcept
    {
        step.when = ExpansionFacts::fromBits(step.when.bits() | facts.bits());
        return step;
    }

    /// @p step, emitted only where no fact of @p facts holds (nor of its own `unless`).
    constexpr ExpansionStep unless(ExpansionFacts facts, ExpansionStep step) noexcept
    {
        step.unless = ExpansionFacts::fromBits(step.unless.bits() | facts.bits());
        return step;
    }
} // namespace expansion

} // namespace isoline::compiler::machine
