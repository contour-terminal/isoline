// SPDX-License-Identifier: Apache-2.0
#pragma once

// What both targets' expansion interpreters share (#541's E20, E21): the machine operand each ExpansionSlot
// names, through the target's trait, and the walk itself (interpretExpansion()): a target's expandSteps()
// hands it its sink, which emits each step with its own assembler. The trait says what the slots are for the
// pseudo-instruction at hand. A trait is a class, not a set of std::functions, so that the interpreter, a
// template over it, inlines it. It provides what its bodies read, each member optional:
//
//     std::span<MachineOperand const> operands() const;        Operand0 to Operand5, OperandList
//     ExpansionFacts facts() const;                            `when`, `unless` (none without the member)
//     std::size_t countOf(ExpansionIteration) const;           ForEach
//     MachineOperand element(ExpansionElement) const;          Element (its part the operand's value)
//     MachineOperand elementAddress(ExpansionElement) const;   ElementAddress
//     ExpansionFacts elementFacts(ExpansionElement) const;     a ForEach body's facts, united with facts()
//     uint16_t elementForm(uint16_t, ExpansionElement) const;  a table form inside a ForEach, per element
//     MachineOperand role(ExpansionRole, uint8_t) const;       Role, Scratch0 and Scratch1, StateAddress's
//     and
//                                                              FrameAddress's base
//     MachineOperand zero() const;                             Zero
//     int64_t tableImmediate(int32_t) const;                   TableImmediate
//     MachineOperand tableOperand(int32_t) const;              TableOperand
//     int64_t frameValue(FrameQuantity) const;                 FrameValue, FrameAddress's displacement
//     MachineOperand physical(int32_t) const;                  Physical
//     Label functionLabel(FunctionLabel, uint8_t) const;       a BranchTo's or Bind's FunctionLabel
//                                                              (but Resume, Rejoin)
//     void defer(DeferredSection<Label> const&) const;         Defer: the section, for the target to place
//     uint32_t instruction() const;                            Record ReturnAddress: the pseudo's instruction
//     void record(ExpansionRecord, std::span<MachineOperand const>) const;
//                                                              Record FaultSite, Safepoint, ExceptionSite
//     void stubCall(uint16_t, std::span<MachineOperand const>) const;
//                                                              StubCall
//
// A slot whose member the trait lacks is one its pseudo's bodies do not name (Require). A StateField's
// displacement is the runtime layout's (stateFieldDisplacement()), the same on every target.

#include <core/Assert.hpp>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>

#include <isoline/Inline.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::machine
{

/// One execution-state field a step names (StateField): the ExecutionState field it lies in, and the
/// PendingAbrupt field within that, where it is one.
struct StateFieldRow
{
    StateField field;                             ///< The field; equal to the row's index.
    ExecutionStateField state;                    ///< The ExecutionState field it lies in.
    std::optional<PendingAbruptField> pending {}; ///< Within PendingAbrupt (state Pending): its field.
    std::optional<ResumeTargetField> resume {};   ///< Within ResumeTarget (state Resume): its field.
};

/// Every StateField, at its index.
inline constexpr auto StateFieldTable = std::to_array<StateFieldRow>({
    { .field = StateField::StepsLeft, .state = ExecutionStateField::StepsLeft },
    { .field = StateField::Pending, .state = ExecutionStateField::Pending },
    { .field = StateField::PendingSubject,
      .state = ExecutionStateField::Pending,
      .pending = PendingAbruptField::SubjectBits },
    { .field = StateField::InterruptFlag, .state = ExecutionStateField::InterruptFlag },
    { .field = StateField::FaultResume, .state = ExecutionStateField::FaultResume },
    { .field = StateField::EntryStackPointer, .state = ExecutionStateField::EntryStackPointer },
    { .field = StateField::PendingKind,
      .state = ExecutionStateField::Pending,
      .pending = PendingAbruptField::Kind },
    { .field = StateField::ShadowStackSave, .state = ExecutionStateField::ShadowStackSave },
    { .field = StateField::StackValuesLeft, .state = ExecutionStateField::StackValuesLeft },
    { .field = StateField::Stubs, .state = ExecutionStateField::Stubs },
    { .field = StateField::TypedHostFrame, .state = ExecutionStateField::TypedHostFrame },
    { .field = StateField::NativeStackFloor, .state = ExecutionStateField::NativeStackFloor },
    { .field = StateField::CallDepthLeft, .state = ExecutionStateField::CallDepthLeft },
    { .field = StateField::ExitFramePointer, .state = ExecutionStateField::ExitFramePointer },
    { .field = StateField::HostScratch, .state = ExecutionStateField::HostScratch },
    { .field = StateField::ExitReturnAddress, .state = ExecutionStateField::ExitReturnAddress },
    { .field = StateField::ResumePhysicalFrames,
      .state = ExecutionStateField::Resume,
      .resume = ResumeTargetField::PhysicalFrames },
    { .field = StateField::ResumeStackPointer,
      .state = ExecutionStateField::Resume,
      .resume = ResumeTargetField::StackPointer },
    { .field = StateField::ResumeFramePointer,
      .state = ExecutionStateField::Resume,
      .resume = ResumeTargetField::FramePointer },
    { .field = StateField::ResumeLandingPad,
      .state = ExecutionStateField::Resume,
      .resume = ResumeTargetField::LandingPad },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: StateFieldTable)
            if (std::to_underlying(row.field) != index++)
                return false;
        return index == std::size_t { std::to_underlying(StateField::ResumeLandingPad) } + 1;
    }(),
    "StateFieldTable holds one row per StateField, at its index");

/// @return The displacement of @p field from the execution state's start.
[[nodiscard]] constexpr int64_t stateFieldDisplacement(StateField field) noexcept
{
    auto const& row = StateFieldTable[std::to_underlying(field)];
    auto displacement = static_cast<int64_t>(layoutOf(row.state).offset);
    if (row.pending)
        displacement += static_cast<int64_t>(layoutOf(*row.pending).offset);
    if (row.resume)
        displacement += static_cast<int64_t>(layoutOf(*row.resume).offset);
    return displacement;
}

/// @return The pending abrupt's first word a trap site of @p code stores (StateField::Pending): its kind, its
///         code and whether it names a subject, one byte each, in one 32-bit store.
[[nodiscard]] constexpr uint32_t pendingTrapWord(runtime::TrapCode code, SubjectPresence presence) noexcept
{
    constexpr auto KindAt = layoutOf(PendingAbruptField::Kind).offset;
    constexpr auto CodeAt = layoutOf(PendingAbruptField::Code).offset;
    constexpr auto SubjectAt = layoutOf(PendingAbruptField::Subject).offset;
    static_assert(KindAt < 4 && CodeAt < 4 && SubjectAt < 4 && layoutOf(PendingAbruptField::Kind).size == 1
                      && layoutOf(PendingAbruptField::Code).size == 1
                      && layoutOf(PendingAbruptField::Subject).size == 1,
                  "a trap site writes kind, code and subject in one 32-bit store");
    return (uint32_t { std::to_underlying(PendingKind::Trap) } << (8 * KindAt))
           | (uint32_t { std::to_underlying(code) } << (8 * CodeAt))
           | (uint32_t { std::to_underlying(presence) } << (8 * SubjectAt));
}

/// @return The code row @p code of @p architecture's table (ShadowStackTable): empty where its encoder
/// renders
///         the sequence instead.
[[nodiscard]] constexpr std::span<std::byte const> expansionCodeOf(Architecture architecture,
                                                                   ExpansionCode code) noexcept
{
    auto const& row = shadowStackRow(architecture);
    switch (code)
    {
        case ExpansionCode::ShadowStackSave: return row.saveCode;
        case ExpansionCode::ShadowStackUnwind: return row.unwindCode;
        case ExpansionCode::ShadowStackPop: return row.popCode;
    }
    return {}; // uncovered(exhaustive-switch)
}

/// An out-of-line section a body deferred (ExpansionStepKind::Defer), for its target to place where its order
/// says and emit there (interpretExpansion() of the section).
template <typename Label>
struct DeferredSection
{
    DeferredOrder order = DeferredOrder::Body; ///< Where it is placed.
    uint8_t entry = 0;                         ///< Its Defer's label: which section of its body it is.
    Label label {};                            ///< Where it starts.
    /// Where it returns to (FunctionLabel::Resume), bound past the in-line steps of the body; none where the
    /// section names none.
    std::optional<Label> resume {};
    /// The body's labels it rejoins (FunctionLabel::Rejoin), by its Defer's operands; none past them.
    std::array<std::optional<Label>, MaxSectionRejoins> rejoins {};
};

/// How far a branch reaches, for a target whose short branches reach only so far (arm64's).
enum class ExpansionReach : uint8_t
{
    Local, ///< A label of the same run of steps, nearby.
    /// A label anywhere in the function: an out-of-line section's entry, a function label, a section's
    /// branch back.
    Function,
};

// The optional members of a trait that interpretExpansion() asks for within a lambda. Each is a concept,
// since MSVC 19.52 took such a requires-expression, written as the condition of an `if constexpr` in a
// lambda, for false though the trait has the member: the steps then lost it without a diagnostic. Outside a
// lambda the condition is written in place.

/// Whether a trait gives the pseudo-instruction's own operands.
template <typename Trait>
concept GivesOperands = requires(Trait const& trait) { trait.operands(); };

/// Whether a trait gives the registers of roles.
template <typename Trait>
concept GivesRoles =
    requires(Trait const& trait, ExpansionRole role, uint8_t index) { trait.role(role, index); };

/// Whether a trait gives an element's facts.
template <typename Trait>
concept GivesElementFacts =
    requires(Trait const& trait, ExpansionElement const& element) { trait.elementFacts(element); };

/// Whether a trait gives an element's form of a table form.
template <typename Trait>
concept GivesElementForms = requires(Trait const& trait, uint16_t form, ExpansionElement element) {
    trait.elementForm(form, element);
};

/// Whether a trait places the sections a body defers.
template <typename Trait, typename Label>
concept PlacesSections =
    requires(Trait const& trait, DeferredSection<Label>& section) { trait.defer(section); };

/// Whether a trait makes a body's stub calls.
template <typename Trait>
concept MakesStubCalls =
    requires(Trait const& trait, uint16_t form, std::span<MachineOperand const> operands) {
        trait.stubCall(form, operands);
    };

/// @return The facts @p trait gives its bodies' steps: its facts(), none where it has no such member.
template <typename Trait>
[[nodiscard]] ExpansionFacts expansionFactsOf(Trait const& trait)
{
    if constexpr (requires { trait.facts(); })
        return trait.facts();
    else
        return {};
}

/// @return How many elements @p iteration has, by @p trait's countOf() (Require: it has one).
template <typename Trait>
[[nodiscard]] std::size_t expansionCountOf(Trait const& trait, ExpansionIteration iteration)
{
    if constexpr (requires { trait.countOf(iteration); })
        return trait.countOf(iteration);
    else
    {                   // uncovered(slot-its-trait-does-not-give)
        Require(false); // uncovered(slot-its-trait-does-not-give): a trait of a body with a ForEach provides
                        // its lists
        return 0;       // uncovered(slot-its-trait-does-not-give)
    } // uncovered(slot-its-trait-does-not-give)
}

/// @return The machine operand @p operand names, through @p trait.
/// @param operand A step's operand.
/// @param trait The target's trait for the pseudo-instruction (the members above).
/// @param element The ForEach element the step is emitted for; none outside a ForEach's body.
template <typename Trait>
ISOLINE_ALWAYS_INLINE [[nodiscard]] inline MachineOperand expansionOperandOf(
    ExpansionOperand const& operand,
    Trait const& trait,
    [[maybe_unused]] std::optional<ExpansionElement> element)
{
    // What the trait gives for the slot, or a refusal where it has no member that gives it.
    auto const operandAt = [&]([[maybe_unused]] std::size_t position) -> MachineOperand {
        if constexpr (GivesOperands<Trait>)
        {
            auto const operands = trait.operands();
            Require(position < operands.size());
            return operands[position];
        }
        else
        {                   // uncovered(slot-its-trait-does-not-give)
            Require(false); // uncovered(slot-its-trait-does-not-give)
            return {};      // uncovered(slot-its-trait-does-not-give)
        } // uncovered(slot-its-trait-does-not-give)
    };
    auto const roleOf = [&]([[maybe_unused]] ExpansionRole role,
                            [[maybe_unused]] uint8_t index) -> MachineOperand {
        if constexpr (GivesRoles<Trait>)
            return trait.role(role, index);
        else
        {                   // uncovered(slot-its-trait-does-not-give)
            Require(false); // uncovered(slot-its-trait-does-not-give)
            return {};      // uncovered(slot-its-trait-does-not-give)
        } // uncovered(slot-its-trait-does-not-give)
    };
    // The memory operand at the register of a role and a displacement.
    auto const addressOf = [&](ExpansionRole base, int64_t displacement) -> MachineOperand {
        auto const reg = roleOf(base, 0);
        auto const* named = std::get_if<RegisterOperand>(&reg);
        Require(named != nullptr); // a role names a register
        return MemoryOperand { .base = named->name, .displacement = displacement };
    };
    switch (operand.slot)
    {
        case ExpansionSlot::Operand0:
        case ExpansionSlot::Operand1:
        case ExpansionSlot::Operand2:
        case ExpansionSlot::Operand3:
        case ExpansionSlot::Operand4:
        case ExpansionSlot::Operand5:
            return operandAt(static_cast<std::size_t>(std::to_underlying(operand.slot)));
        case ExpansionSlot::OperandList: return operandAt(static_cast<std::size_t>(operand.value));
        case ExpansionSlot::Scratch0: return roleOf(ExpansionRole::Scratch, 0);
        case ExpansionSlot::Scratch1: return roleOf(ExpansionRole::Scratch, 1);
        case ExpansionSlot::Role: return roleOf(static_cast<ExpansionRole>(operand.value), operand.index);
        case ExpansionSlot::Immediate: return Immediate { .value = operand.value };
        case ExpansionSlot::Label:
        case ExpansionSlot::FunctionLabel: return LabelOperand {};
        case ExpansionSlot::StateField:
            return Immediate { .value = stateFieldDisplacement(static_cast<StateField>(operand.value)) };
        case ExpansionSlot::StateAddress:
            return addressOf(ExpansionRole::ExecutionState,
                             stateFieldDisplacement(static_cast<StateField>(operand.value)));
        case ExpansionSlot::Zero:
            if constexpr (requires { trait.zero(); })
                return trait.zero();
            break; // uncovered(slot-its-trait-does-not-give)
        case ExpansionSlot::TableImmediate:
            if constexpr (requires { trait.tableImmediate(operand.value); })
                return Immediate { .value = trait.tableImmediate(operand.value) };
            break; // uncovered(slot-its-trait-does-not-give)
        case ExpansionSlot::ElementAddress:
            if constexpr (requires { trait.elementAddress(ExpansionElement {}); })
            {
                Require(element.has_value()); // isWellFormedExpansion(): only inside a ForEach
                return trait.elementAddress(*element);
            }
            break; // uncovered(slot-its-trait-does-not-give)
        case ExpansionSlot::TableOperand:
            if constexpr (requires { trait.tableOperand(operand.value); })
                return trait.tableOperand(operand.value);
            break; // uncovered(slot-its-trait-does-not-give)
        case ExpansionSlot::FrameValue:
            if constexpr (requires { trait.frameValue(FrameQuantity {}); })
                return Immediate { .value = trait.frameValue(static_cast<FrameQuantity>(operand.value)) };
            break; // uncovered(slot-its-trait-does-not-give)
        case ExpansionSlot::FrameAddress:
            if constexpr (requires { trait.frameValue(FrameQuantity {}); })
                return addressOf(static_cast<ExpansionRole>(operand.index),
                                 trait.frameValue(static_cast<FrameQuantity>(operand.value)));
            break; // uncovered(slot-its-trait-does-not-give)
        case ExpansionSlot::Physical:
            if constexpr (requires { trait.physical(operand.value); })
                return trait.physical(operand.value);
            break; // uncovered(slot-its-trait-does-not-give)
        case ExpansionSlot::Element:
            if constexpr (requires { trait.element(ExpansionElement {}); })
            {
                Require(element.has_value()); // isWellFormedExpansion(): only inside a ForEach
                return trait.element(ExpansionElement {
                    .iteration = element->iteration, .index = element->index, .part = operand.value });
            }
            break;                       // uncovered(slot-its-trait-does-not-give)
        case ExpansionSlot::None: break; // uncovered(slot-its-trait-does-not-give)
    }
    Require(false); // a slot the trait gives nothing for, which a
                    // well-formed body of its pseudo names not
    return {};      // uncovered(slot-its-trait-does-not-give)
}

/// @return The integer @p operand holds: an Immediate's value, a register's number.
[[nodiscard]] inline int64_t expansionIntegerOf(MachineOperand const& operand)
{
    if (auto const* value = std::get_if<Immediate>(&operand))
        return value->value;
    auto const* reg = std::get_if<RegisterOperand>(&operand);
    Require(reg != nullptr); // a record's operand is an immediate or a register
    return reg->name.number;
}

/// Makes the record of @p step (ExpansionStepKind::Record) with @p operands: the sink's where it keeps it (a
/// return address, a frame, an unwind step), the trait's otherwise.
template <typename Trait, typename Sink>
void expansionRecordOf(ExpansionStep const& step,
                       std::span<MachineOperand const> operands,
                       Trait const& trait,
                       Sink& sink)
{
    auto const record = static_cast<ExpansionRecord>(step.form);
    switch (record)
    {
        case ExpansionRecord::ReturnAddress:
            if constexpr (requires { trait.instruction(); })
                sink.recordReturnAddress(trait.instruction());
            else
                Require(false); // a trait of a body recording a return address names its instruction
            return;
        case ExpansionRecord::FrameRecord:
            Require(operands.size() == 1);
            sink.recordFrame(static_cast<ReturnAddressSigning>(expansionIntegerOf(operands[0])));
            return;
        case ExpansionRecord::UnwindStep:
            Require(operands.size() == 3);
            sink.recordUnwind(static_cast<UnwindOperation>(expansionIntegerOf(operands[0])),
                              static_cast<uint8_t>(expansionIntegerOf(operands[1])),
                              static_cast<uint32_t>(expansionIntegerOf(operands[2])));
            return;
        case ExpansionRecord::FaultSite:
        case ExpansionRecord::Safepoint:
        case ExpansionRecord::ExceptionSite:
            if constexpr (requires { trait.record(record, operands); })
                trait.record(record, operands);
            else
                Require(false); // a trait of a body making such a record makes it
            return;
    }
}

/// @return Whether @p sink takes @p step without its operands: an instruction it only counts, or a record it
/// keeps
///         none of (its readsOperands() is false; a sink without the member reads them all). What a branch, a
///         stub call or a label names is read whatever the sink.
template <typename Sink>
[[nodiscard]] constexpr bool isSizedAlone([[maybe_unused]] ExpansionStep const& step,
                                          [[maybe_unused]] Sink const& sink) noexcept
{
    if constexpr (requires { sink.readsOperands(); })
        return !sink.readsOperands()
               && (step.kind == ExpansionStepKind::Instruction || step.kind == ExpansionStepKind::Record);
    else
        return false;
}

/// @return The label of the function that @p named, an ExpansionSlot::FunctionLabel operand, names: the way
///         back of @p section for FunctionLabel::Resume, else @p trait's.
template <typename Label, typename Trait>
[[nodiscard]] Label expansionFunctionLabelOf(ExpansionOperand const& named,
                                             Trait const& trait,
                                             std::optional<DeferredSection<Label>> const& section)
{
    auto const label = static_cast<FunctionLabel>(named.value);
    if (label == FunctionLabel::Resume)
    {
        Require(section.has_value() && section->resume.has_value()); // a section's way back
        return *section->resume;
    }
    if (label == FunctionLabel::Rejoin)
    {
        // A label of the body that deferred the section (#541's L7).
        Require(section.has_value() && named.index < MaxSectionRejoins
                && section->rejoins[named.index].has_value());
        return *section->rejoins[named.index];
    }
    if constexpr (requires { trait.functionLabel(label, named.index); })
        return trait.functionLabel(label, named.index);
    else
    {                   // uncovered(slot-its-trait-does-not-give)
        Require(false); // uncovered(slot-its-trait-does-not-give): a trait of a body naming a function label
                        // provides it
        return {};      // uncovered(slot-its-trait-does-not-give)
    } // uncovered(slot-its-trait-does-not-give)
}

/// One walk of a body or a section's steps: what interpretExpansion() and compiledExpansion() share, the
/// labels it made, the Resume labels of the sections it deferred and the operands of the step at hand. Its
/// visit() is the meaning of one step; the walks differ only in how they reach the steps: the interpreter
/// reads each from its span at run time, the compiled walk names each as a constant of its table, so that
/// the compiler folds everything visit() decides of the step alone (#541's stage 7).
template <typename Label, typename Trait, typename Sink>
class ExpansionWalk
{
  public:
    /// A walk of @p steps through @p sink, as @p trait says their slots are: a body, or the section
    /// @p section of one, whose label it binds first.
    ExpansionWalk(std::span<ExpansionStep const> steps,
                  Trait const& trait,
                  Sink& sink,
                  std::optional<DeferredSection<Label>> const& section):
        _steps { steps }, _trait { trait }, _sink { sink }, _section { section }
    {
        if (section)
        {
            _labels[section->entry] = section->label;
            _made |= bitOf(section->entry);
            _entries |= bitOf(section->entry);
            sink.bind(section->label);
        }
    }

    /// @return The facts the trait gives its body's steps.
    [[nodiscard]] ExpansionFacts facts() const { return expansionFactsOf(_trait); }

    /// @return How many elements @p iteration has.
    [[nodiscard]] std::size_t countOf(ExpansionIteration iteration) const
    {
        return expansionCountOf(_trait, iteration);
    }

    /// @return The facts of @p element, where the trait gives them.
    [[nodiscard]] ExpansionFacts elementFactsOf([[maybe_unused]] ExpansionElement const& element) const
    {
        if constexpr (GivesElementFacts<Trait>)
            return _trait.elementFacts(element);
        else
            return ExpansionFacts {};
    }

    /// Emits @p step, one that holds, the walk's step at @p position, for @p element inside a ForEach's body.
    ISOLINE_ALWAYS_INLINE void visit(ExpansionStep const& step,
                                     std::optional<ExpansionElement> element,
                                     std::size_t position)
    {
        // A sink that only counts reads no operand of an instruction or a record: none is made for it.
        if (!isSizedAlone(step, _sink))
            for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { step.count }))
                _operands[index] = expansionOperandOf(step.operands[index], _trait, element);
        auto const operandsOfStep = std::span<MachineOperand const> { _operands }.first(step.count);
        switch (step.kind)
        {
            case ExpansionStepKind::Instruction:
                // A table form inside a ForEach is the element's, where the trait gives it.
                if constexpr (GivesElementForms<Trait>)
                    if (element.has_value() && isExpansionTableForm(step.form))
                    {
                        _sink.instruction(_trait.elementForm(step.form, *element), operandsOfStep);
                        return;
                    }
                _sink.instruction(step.form, operandsOfStep);
                return;
            case ExpansionStepKind::Bind: {
                auto const named = functionLabelOf(step);
                _sink.bind(named ? expansionFunctionLabelOf<Label>(*named, _trait, _section)
                                 : labelOf(step.label));
                return;
            } // uncovered(case-return-brace)
            case ExpansionStepKind::BranchTo: {
                auto const named = functionLabelOf(step);
                if (!named)
                {
                    auto const reach = (_entries & bitOf(step.label)) != 0 ? ExpansionReach::Function
                                                                           : ExpansionReach::Local;
                    _sink.branch(step.form, operandsOfStep, labelOf(step.label), reach);
                    return;
                }
                _sink.branch(step.form,
                             operandsOfStep,
                             expansionFunctionLabelOf<Label>(*named, _trait, _section),
                             ExpansionReach::Function);
                return;
            }
            case ExpansionStepKind::Defer: defer(step, position); return;
            case ExpansionStepKind::Record:
                if (!isSizedAlone(step, _sink))
                    expansionRecordOf(step, operandsOfStep, _trait, _sink);
                return;
            case ExpansionStepKind::StubCall:
                if constexpr (MakesStubCalls<Trait>)
                    _trait.stubCall(step.form, operandsOfStep);
                else
                    Require(false); // a trait of a body with a stub call makes it
                return;
            case ExpansionStepKind::EmitCode:
                _sink.emitCode(expansionCodeOf(_sink.architecture(), static_cast<ExpansionCode>(step.form)));
                return;
            case ExpansionStepKind::BindResume: bindResumes(); return;
            case ExpansionStepKind::ForEach:         // uncovered(exhaustive-switch)
            case ExpansionStepKind::EndForEach:      // uncovered(exhaustive-switch)
            case ExpansionStepKind::EndDefer: break; // uncovered(exhaustive-switch)
        }
        Require(false); // a walk visits no loop's ends and no section's end
    } // uncovered(exhaustive-switch)

    /// Binds the Resume labels of the sections deferred since the last BindResume: past the body's last step.
    void bindResumes()
    {
        for (auto const& resume: std::span { _resumes }.first(_resumeCount))
            _sink.bind(resume);
        _resumeCount = 0;
    }

  private:
    /// @return Label @p which's bit in a mask of labels.
    [[nodiscard]] static constexpr uint32_t bitOf(uint8_t which) noexcept { return uint32_t { 1 } << which; }

    /// @return Label @p which of this run, made where a step first names it.
    [[nodiscard]] Label labelOf(uint8_t which)
    {
        if ((_made & bitOf(which)) == 0)
        {
            _labels[which] = _sink.label();
            _made |= bitOf(which);
        }
        return _labels[which];
    }

    /// Hands the section of the Defer @p step, the walk's step at @p position, to the trait.
    void defer(ExpansionStep const& step, std::size_t position)
    {
        auto deferred =
            DeferredSection<Label> { .order = step.order, .entry = step.label, .label = labelOf(step.label) };
        _entries |= bitOf(step.label);
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { step.count }))
            deferred.rejoins[index] = labelOf(static_cast<uint8_t>(step.operands[index].value));
        if (sectionResumes(_steps, position))
        {
            deferred.resume = _sink.label();
            _resumes[_resumeCount++] = *deferred.resume;
        }
        if constexpr (PlacesSections<Trait, Label>)
            _trait.defer(deferred);
        else
            Require(false); // a trait of a body with a section places it
    }

    static_assert(MaxExpansionLabels <= 32, "a label's bit fits a 32-bit mask");

    std::span<ExpansionStep const> _steps; ///< The steps walked, which a Defer's position is into.
    Trait const& _trait;                   ///< What the slots are.
    Sink& _sink;                           ///< Where the steps go.
    std::optional<DeferredSection<Label>> const& _section; ///< The section walked; none for a body.
    // The labels of this run, each made where a step first names it (bit k of `made` for label k); a
    // section's entry is the one its body made, and the sections' entries (bit k of `entries`) are reached
    // from anywhere in the function. Masks, not a std::optional and a std::bitset per label: a run is set up
    // per pseudo-instruction, and most name a label or two (#541).
    std::array<Label, MaxExpansionLabels> _labels {};
    uint32_t _made = 0;
    uint32_t _entries = 0;
    std::array<Label, MaxExpansionSections> _resumes {}; ///< The Resume labels of the sections deferred.
    std::size_t _resumeCount = 0;                        ///< How many of them are bound yet.
    std::array<MachineOperand, MaxExpansionOperands> _operands {}; ///< The operands of the step at hand.
};

/// Emits @p steps through @p sink, as @p trait says their slots are: a body, or one of its out-of-line
/// sections (@p section, as its body deferred it). Each step that holds under the trait's facts, in order, a
/// ForEach's body once per element (runExpansion()); labels made where a step first names them; a Defer
/// handed to the trait (DeferredSection), its section's labels its own, its Resume bound past the body's last
/// step; a record, a stub call and a code row where the step stands. The reference compiledExpansion() is
/// held to.
/// @param steps A well-formed body (isWellFormedExpansion()), or a section's steps (deferredSectionOf()).
/// @param trait What the slots are for the pseudo at hand (the members above).
/// @param sink The target's emitter: `Label label()`, `void bind(Label)`, `void instruction(uint16_t form,
///        std::span<MachineOperand const>)`, `void branch(uint16_t form, std::span<MachineOperand const>,
///        Label, ExpansionReach)`, `void emitCode(std::span<std::byte const>)`, `Architecture architecture()
///        const`, and for the records a body makes `void recordReturnAddress(uint32_t)`, `void
///        recordFrame(ReturnAddressSigning)`, `void recordUnwind(UnwindOperation, uint8_t, uint32_t)`;
///        optionally `bool readsOperands() const`, false for one that only counts (isSizedAlone()).
/// @param section The section @p steps are, entered at its label, which the sink binds first; none for a
///        body.
template <typename Label, typename Trait, typename Sink>
void interpretExpansion(std::span<ExpansionStep const> steps,
                        Trait const& trait,
                        Sink& sink,
                        std::optional<DeferredSection<Label>> const& section = std::nullopt)
{
    auto walk = ExpansionWalk<Label, Trait, Sink> { steps, trait, sink, section };
    runExpansion(
        steps,
        walk.facts(),
        [&](ExpansionIteration iteration) { return walk.countOf(iteration); },
        [&](ExpansionStep const& step, std::optional<ExpansionElement> element) {
            walk.visit(step, element, static_cast<std::size_t>(&step - steps.data()));
        },
        [&](ExpansionElement const& element) { return walk.elementFactsOf(element); });
    walk.bindResumes();
}

/// The steps a compiled walk takes (compiledExpansion()): a source of them, a class whose static constexpr
/// `steps()` gives a well-formed body of a table fixed at build time.
template <typename Source>
concept ExpansionStepSource = requires {
    { Source::steps() } -> std::convertible_to<std::span<ExpansionStep const>>;
};

/// The steps of the constexpr array @p Steps, a source of a compiled walk (compiledExpansion()).
template <auto const& Steps>
struct ExpansionArraySteps
{
    /// @return The steps.
    [[nodiscard]] static consteval std::span<ExpansionStep const> steps() noexcept { return Steps; }
};

/// The steps of row @p Row of the constexpr table @p Table, whose rows hold them as `steps` (a hardening's,
/// a routine's), a source of a compiled walk: the table a complete object, not a row of it, so that every
/// compiler takes it as a template argument.
template <auto const& Table, std::size_t Row>
struct TableRowSteps
{
    /// @return The row's steps.
    [[nodiscard]] static consteval std::span<ExpansionStep const> steps() noexcept
    {
        return Table[Row].steps;
    }
};

namespace detail
{
    /// @return The positions of @p steps from @p begin to @p end that a walk of that range reaches itself:
    ///         every step but those inside a ForEach's or a Defer's body, and no EndForEach or EndDefer.
    ///         Only the first @p Count are used; the rest are its size.
    template <std::size_t Count>
    [[nodiscard]] consteval std::array<std::size_t, Count> walkedPositions(
        std::span<ExpansionStep const> steps, std::size_t begin, std::size_t end) noexcept
    {
        auto positions = std::array<std::size_t, Count> {};
        positions.fill(steps.size());
        auto count = std::size_t { 0 };
        auto position = begin;
        while (position < end)
        {
            auto const& step = steps[position];
            positions[count++] = position;
            position += step.kind == ExpansionStepKind::ForEach || step.kind == ExpansionStepKind::Defer
                            ? bodyAt(steps, position).size() + 2
                            : 1;
        }
        return positions;
    }

    /// @return How many positions walkedPositions() finds from @p begin to @p end.
    [[nodiscard]] consteval std::size_t walkedCount(std::span<ExpansionStep const> steps,
                                                    std::size_t begin,
                                                    std::size_t end) noexcept
    {
        auto count = std::size_t { 0 };
        auto position = begin;
        while (position < end)
        {
            auto const& step = steps[position];
            ++count;
            position += step.kind == ExpansionStepKind::ForEach || step.kind == ExpansionStepKind::Defer
                            ? bodyAt(steps, position).size() + 2
                            : 1;
        }
        return count;
    }

    /// Visits the step at @p Position of @p Source's steps, where it holds under @p facts, for @p element:
    /// its facts, its kind and its operands' slots constants of the instantiation.
    template <ExpansionStepSource Source, std::size_t Position, typename Walk>
    ISOLINE_ALWAYS_INLINE inline void compiledStep(Walk& walk,
                                                   ExpansionFacts facts,
                                                   std::optional<ExpansionElement> element)
    {
        constexpr auto const& Current = Source::steps()[Position];
        if constexpr (Current.when.empty() && Current.unless.empty())
            walk.visit(Current, element, Position);
        else if (Current.holdsUnder(facts))
            walk.visit(Current, element, Position);
    }

    /// Walks the step at @p Position, a ForEach's whole loop, of @p Source's steps under @p facts.
    template <ExpansionStepSource Source, std::size_t Position, typename Walk>
    ISOLINE_ALWAYS_INLINE inline void compiledAt(Walk& walk, ExpansionFacts facts)
    {
        [[maybe_unused]] constexpr auto const& Current = Source::steps()[Position];
        if constexpr (Current.kind != ExpansionStepKind::ForEach)
            compiledStep<Source, Position>(walk, facts, std::nullopt);
        else
        {
            constexpr auto Extent = bodyAt(Source::steps(), Position).size();
            for (auto const index: std::views::iota(std::size_t { 0 }, walk.countOf(Current.iteration)))
            {
                auto const element = ExpansionElement { .iteration = Current.iteration, .index = index };
                auto const held = facts.unitedWith(walk.elementFactsOf(element));
                [&]<std::size_t... Inner>(std::index_sequence<Inner...>) {
                    (compiledStep<Source, Position + 1 + Inner>(walk, held, std::optional { element }), ...);
                }(std::make_index_sequence<Extent> {});
            }
        }
    }

    /// The positions a walk of all of @p Source's steps reaches itself (walkedPositions()), a constant of
    /// the namespace rather than of a function, so that a lambda's constant expressions may read it (MSVC).
    template <ExpansionStepSource Source>
    inline constexpr auto ExpansionPositionsOf =
        walkedPositions<walkedCount(Source::steps(), 0, Source::steps().size())>(
            Source::steps(), 0, Source::steps().size());

    /// Walks @p Source's steps from @p Begin to @p End as runExpansion() does, each step and each ForEach's
    /// body named at build time.
    template <ExpansionStepSource Source, std::size_t Begin, std::size_t End, typename Walk>
    ISOLINE_ALWAYS_INLINE inline void compiledRun(Walk& walk, ExpansionFacts facts)
    {
        constexpr auto Count = walkedCount(Source::steps(), Begin, End);
        constexpr auto Positions = walkedPositions<Count>(Source::steps(), Begin, End);
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            (compiledAt<Source, Positions[Index]>(walk, facts), ...);
        }(std::make_index_sequence<Count> {});
    }

} // namespace detail

/// interpretExpansion() of the body @p Source gives, compiled: the same walk, each step a constant of the
/// instantiation, so that its kind, its facts, its operands' slots and its ForEach's extent cost nothing at
/// run time (#541's stage 7). Its emissions are interpretExpansion()'s, step for step (ExpansionSteps_test).
template <ExpansionStepSource Source, typename Label, typename Trait, typename Sink>
void compiledExpansion(Trait const& trait, Sink& sink)
{
    constexpr auto Steps = Source::steps();
    auto const section = std::optional<DeferredSection<Label>> {};
    auto walk = ExpansionWalk<Label, Trait, Sink> { Steps, trait, sink, section };
    detail::compiledRun<Source, 0, Steps.size()>(walk, walk.facts());
    walk.bindResumes();
}

/// Calls @p visit's `operator()<Index>()` for the one Index below @p Count that is @p index: the row of a
/// table at build time chosen at run time, each row walked by a compiled walk of its own (#541's stage 7).
/// @param index The row's index (below @p Count).
/// @param visit What to do with the row: its index a template argument.
template <std::size_t Count, typename Visit>
void visitIndexed(std::size_t index, Visit const& visit)
{
    auto const visited = [&]<std::size_t... Index>(std::index_sequence<Index...>) {
        return ((index == Index && (visit.template operator()<Index>(), true)) || ...);
    }(std::make_index_sequence<Count> {});
    Require(visited); // the index is a row's
}

/// interpretExpansion() of the out-of-line section @p section of the body @p Source gives, compiled as
/// compiledExpansion() is: the section its Defer's label names, chosen among the body's at run time.
template <ExpansionStepSource Source, typename Label, typename Trait, typename Sink>
void compiledSection(Trait const& trait, Sink& sink, DeferredSection<Label> const& section)
{
    constexpr auto Steps = Source::steps();
    constexpr auto Count = detail::ExpansionPositionsOf<Source>.size();
    auto const walked = std::optional { section };
    auto found = false;
    [&]<std::size_t... Index>(std::index_sequence<Index...>) {
        (
            [&] {
                // Namespace constants, not the enclosing function's: MSVC cannot read a local constant of the
                // enclosing function in this lambda's constant expressions (C2672 on compiledRun's
                // arguments).
                constexpr auto Position = detail::ExpansionPositionsOf<Source>[Index];
                [[maybe_unused]] constexpr auto const& Current = Source::steps()[Position];
                if constexpr (Current.kind == ExpansionStepKind::Defer)
                    if (!found && section.entry == Current.label)
                    {
                        found = true;
                        auto walk = ExpansionWalk<Label, Trait, Sink> { Steps, trait, sink, walked };
                        constexpr auto Begin = Position + 1;
                        constexpr auto End = Begin + bodyAt(Source::steps(), Position).size();
                        detail::compiledRun<Source, Begin, End>(walk, walk.facts());
                        walk.bindResumes();
                    }
            }(),
            ...);
    }(std::make_index_sequence<Count> {});
    Require(found); // the section is one of the body's
}

} // namespace isoline::compiler::machine
