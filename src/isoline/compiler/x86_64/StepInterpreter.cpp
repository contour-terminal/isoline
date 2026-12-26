// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/StepInterpreter.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <utility>

#include <isoline/Inline.hpp>
#include <isoline/compiler/GcSelection.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/machine/ConstantDivision.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/validate/Subtyping.hpp>

namespace isoline::compiler::x86_64
{

using machine::MachineOperand;
using machine::Role;
using machine::Slot;
using machine::Step;
using machine::StepKind;
using machine::StepOperand;
using machine::VirtualRegister;

IStepSelection::~IStepSelection() = default;

namespace
{
    /// The largest displacement x86-64 encodes.
    constexpr auto Int32Maximum = uint64_t { std::numeric_limits<int32_t>::max() };

    /// The most explicit operands an instruction step passes to the Writer: one more than a step holds, of an
    /// immediate pair spread into two (ImmediateTransform::Pair).
    /// A bulk memory operation's head and its clobbers spread further (#541's L7): its two memories, zero and
    /// span, and two Defs past the clobbers.
    constexpr auto MaxInstructionOperands = machine::MaxStepOperands + 5;

    /// The Writer's operand role of a step operand's @p role, a register's.
    [[nodiscard]] constexpr machine::OperandRole operandRoleOf(Role role) noexcept
    {
        switch (role)
        {
            case Role::Def: return machine::OperandRole::Def;
            case Role::UseDef: return machine::OperandRole::UseDef;
            case Role::Early: return machine::OperandRole::Early;
            case Role::Use:
            case Role::Value: break;
        }
        return machine::OperandRole::Use;
    }

    /// Interprets one row's steps: its slots' registers as the steps bind them.
    class StepRun
    {
      public:
        StepRun(Writer const& writer, StepInputs const& inputs, StepBindings& bindings) noexcept:
            _writer { writer }, _inputs { inputs }, _bindings { bindings }
        {
            for (auto const position: std::views::iota(std::size_t { 0 }, inputs.operands.size()))
                _bindings.registers.bind(static_cast<Slot>(std::to_underlying(Slot::Operand0) + position),
                                         inputs.operands[position]);
        }

        /// Emits @p step.
        ISOLINE_ALWAYS_INLINE void run(Step const& step)
        {
            auto const operands = std::span(step.operands).first(step.count);
            switch (step.kind)
            {
                case StepKind::Instruction: emitForm(formOf(step.form), operands); return;
                case StepKind::Trap: emitTrap(step); return;
                case StepKind::Constant: {
                    Require(operands.size() == 2);
                    auto const width = static_cast<IntegerWidth>(step.form);
                    auto const value = operands[1].slot == Slot::Immediate
                                           ? static_cast<uint64_t>(rowImmediateOf(operands[1]))
                                           : immediateValueOf(operands[1]);
                    bindTo(operands[0], materializeInteger(_writer, width, value));
                }
                    return;
                case StepKind::Derive: derive(static_cast<StepProvider>(step.derive), operands); return;
                case StepKind::Bind: bind(operands); return;
                case StepKind::Pseudo: emitForm(static_cast<Pseudo>(step.form), operands); return;
                case StepKind::ForEach:
                case StepKind::EndForEach:
                    // emitSteps() runs a loop by loop(), its body by run().
                    Require(false); // uncovered(exhaustive-switch)
                    return;         // uncovered(exhaustive-switch)
                case StepKind::Copy:
                    // No row of x86-64's is spelled with one yet: Instruction steps copy.
                    Require(false); // uncovered(step-form-no-row-uses)
                    return;         // uncovered(step-form-no-row-uses)
                case StepKind::SetEdges:
                    // A block of no successor (a trap's): the edges a terminator names, edgesOf() set.
                    Require(operands.empty());
                    _writer.function().setEdges(_writer.block(), {});
                    return;
                case StepKind::StubCall: callStub(step, operands); return;
                case StepKind::EntryOperand:
                    Require(operands.size() == 1 && _inputs.selection != nullptr);
                    _inputs.selection->setEntryOperand(step.form, operandOf(operands[0]));
                    return;
            }
        }

        /// run() of @p step, a step the interpreter reads at run time: one copy of what run() inlines, which
        /// the interpreter's walks and its loops call, apart from the compiled rows' copies of their steps.
        void interpret(Step const& step);

        /// Runs the ForEach @p step over @p body, its steps up to its EndForEach: each iteration of its
        /// source the body's steps that apply under the instruction's facts and the iteration's, the carry
        /// then the register its next one holds where the iteration defined it.
        void loop(Step const& step, std::span<Step const> body)
        {
            if (machine::iteratesOverSpread(step))
            {
                loopOverSpread(step, body);
                return;
            }
            auto const source = static_cast<IterationSource>(step.form);
            auto const count = iterationCountOf(source);
            Require(step.count >= 1 && count <= step.operands[0].value);
            auto const carries = step.count == 3;
            auto const carry = step.operands[1].slot;
            auto const next = step.operands[2].slot;
            for (auto const iteration: std::views::iota(std::size_t { 0 }, static_cast<std::size_t>(count)))
            {
                _iteration = iteration;
                auto const facts = _inputs.facts.unitedWith(
                    iterationFactsOf(source, _inputs.immediates, _inputs.facts, iteration));
                if (carries)
                    _bindings.registers.unbind(next);
                for (auto const& inner: body)
                    if (machine::appliesUnder(inner, facts))
                        interpret(inner);
                if (carries && _bindings.registers.contains(next))
                    _bindings.registers.bind(carry, _bindings.registers[std::to_underlying(next)]);
            }
        }

        /// Runs the ForEach @p step over a spread (machine::forEachOperand()) over @p body: each element of
        /// its list from its first on the body's steps that apply under the instruction's facts and the
        /// element's, its register Slot::IterationOperand's and its stack offset Slot::IterationLocation's.
        void loopOverSpread(Step const& step, std::span<Step const> body)
        {
            auto const rule = machine::spreadRuleOf(step.operands[0]);
            auto* const list = callListOf(rule);
            Require(list != nullptr || _inputs.selection != nullptr);
            auto const size = list != nullptr ? list->size() : _inputs.selection->spreadSizeOf(rule);
            auto const carries = step.count == 3;
            auto const carry = step.operands[1].slot;
            auto const next = step.operands[2].slot;
            for (auto const element: std::views::iota(std::size_t { step.operands[0].a }, size))
            {
                // A call's list is the selector's own, whose elements a step may define (#541's L4).
                auto const taken =
                    list != nullptr ? (*list)[element] : _inputs.selection->spreadElementOf(rule, element);
                _element = list != nullptr ? &(*list)[element] : nullptr;
                _iteration = element;
                _location = taken.location;
                _bindings.registers.bind(Slot::IterationOperand, taken.reg);
                auto const facts = _inputs.facts.unitedWith(taken.facts);
                if (carries)
                    _bindings.registers.unbind(next);
                for (auto const& inner: body)
                    if (machine::appliesUnder(inner, facts))
                        interpret(inner);
                if (carries && _bindings.registers.contains(next))
                    _bindings.registers.bind(carry, _bindings.registers[std::to_underlying(next)]);
            }
            _element = nullptr;
            _bindings.registers.unbind(Slot::IterationOperand);
        }

      private:
        /// The call's list of @p rule a ForEach visits and a spread places (CallSpreads, #541's L4): its
        /// arguments, a stub's words or its results; none of another rule.
        [[nodiscard]] std::pmr::vector<SpreadElement>* callListOf(machine::SpreadRule rule) const noexcept
        {
            switch (rule)
            {
                case machine::SpreadRule::WasmArguments:
                case machine::SpreadRule::StubArguments:
                    ISOLINE_PRECONDITION(_inputs.call != nullptr); // the selector makes a call row's lists
                    return &_inputs.call->arguments;
                case machine::SpreadRule::Results:
                    ISOLINE_PRECONDITION(_inputs.call != nullptr);
                    return &_inputs.call->results;
                case machine::SpreadRule::Payload:
                    ISOLINE_PRECONDITION(_inputs.call != nullptr);
                    return &_inputs.call->payload;
                default: return nullptr;
            }
        }

        /// How many elements the instruction's list of @p rule has: its edges (SpreadRule::Edges), or a
        /// call's arguments, words, results or their types (TrailingTypes).
        [[nodiscard]] std::size_t spreadSizeOf(machine::SpreadRule rule) const
        {
            if (rule == machine::SpreadRule::Edges)
                return _inputs.edges.size();
            if (rule == machine::SpreadRule::TailAreas)
                return std::tuple_size_v<decltype(CallSpreads::tailAreas)>;
            if (auto const* const list = callListOf(rule))
                return list->size();
            Require(rule == machine::SpreadRule::TrailingTypes && _inputs.call != nullptr);
            return _inputs.call->arguments.size() + _inputs.call->results.size();
        }

        /// How many operands @p rule's list spreads into: one per element, but one per register position of
        /// a call's layout for its arguments (the result area's pointer and a stub's pointers at theirs) and
        /// its results (#541's L4).
        [[nodiscard]] std::size_t positionsOf(machine::SpreadRule rule) const
        {
            switch (rule)
            {
                case machine::SpreadRule::WasmArguments:
                case machine::SpreadRule::StubArguments:
                    Require(_inputs.call != nullptr);
                    return _inputs.call->argumentPositions;
                case machine::SpreadRule::Results:
                    Require(_inputs.call != nullptr);
                    return _inputs.call->resultPositions;
                default: return spreadSizeOf(rule);
            }
        }

        /// The element of a call's list a step defines (an IterationOperand Def): a register of its type,
        /// which the element and the iteration then hold (#541's L4).
        [[nodiscard]] MachineOperand definedElement()
        {
            Require(_element != nullptr);
            // An element whose register a step reserved (StepProvider::ElementReserved) is defined into it.
            auto const reg = _reservedElement ? *std::exchange(_reservedElement, std::nullopt)
                                              : _writer.create(_element->type);
            _element->reg = reg;
            _bindings.registers.bind(Slot::IterationOperand, reg);
            return _writer.def(reg);
        }

        /// The register of @p element, created of its type where a call's result has none yet.
        [[nodiscard]] VirtualRegister registerOf(SpreadElement& element) const
        {
            if (!element.reg)
                element.reg = _writer.create(element.type);
            return *element.reg;
        }

        /// Appends the operands @p operand, a spread from its element `a` on, stands for to @p operands.
        void appendSpread(StepOperand const& operand, std::pmr::vector<MachineOperand>& operands)
        {
            auto const rule = machine::spreadRuleOf(operand);
            auto* const list = callListOf(rule);
            if (list == nullptr)
            {
                if (rule == machine::SpreadRule::Edges)
                {
                    for (auto const successor:
                         std::views::iota(std::size_t { operand.a }, spreadSizeOf(rule)))
                        operands.push_back(labelOf(successor));
                    return;
                }
                if (rule == machine::SpreadRule::TailAreas)
                {
                    Require(_inputs.call != nullptr && operand.a == 0);
                    for (auto const bytes: _inputs.call->tailAreas)
                        operands.push_back(immediate(bytes));
                    return;
                }
                // The parameters' types, then the results' (a dispatched call's host-call path).
                Require(rule == machine::SpreadRule::TrailingTypes && operand.a == 0);
                for (auto const* const types: { &_inputs.call->arguments, &_inputs.call->results })
                    for (auto const& element: *types)
                        operands.push_back(immediate(std::to_underlying(element.type)));
                return;
            }
            // Each passed in a register at its position, in the elements' order, which the registers'
            // creation is: a result's created here, as the pseudo-instruction defines it.
            Require(operand.a == 0);
            auto const isResults = rule == machine::SpreadRule::Results;
            auto const first = operands.size();
            operands.resize(first + positionsOf(rule), immediate(0));
            auto const place = [&](SpreadElement& element) {
                if (!element.position)
                    return;
                auto const isDefined = !element.reg.has_value();
                Require(isResults || !isDefined); // an argument has its register
                auto const reg = registerOf(element);
                operands[first + *element.position] = isDefined ? _writer.def(reg) : _writer.use(reg);
            };
            if (rule == machine::SpreadRule::StubArguments)
                for (auto& pointer: _inputs.call->pointers)
                    place(pointer);
            for (auto& element: *list)
                place(element);
            if (!isResults && _inputs.call->resultArea)
            {
                Require(_inputs.call->pointerPosition.has_value()); // the convention passes it in a register
                operands[first + *_inputs.call->pointerPosition] = _writer.use(*_inputs.call->resultArea);
            }
        }

        /// The label of the instruction's successor @p successor.
        [[nodiscard]] MachineOperand labelOf(std::size_t successor) const
        {
            Require(successor < _inputs.edges.size());
            return machine::LabelOperand { .block = _inputs.edges[successor] };
        }

        /// Calls the StubCall @p step's stub of its @p operands' words, each a register, and binds its value
        /// to its last operand where that defines one.
        void callStub(Step const& step, std::span<StepOperand const> operands)
        {
            Require(_inputs.selection != nullptr);
            auto const hasValue = !operands.empty() && operands.back().role == Role::Def;
            auto const words = operands.first(operands.size() - (hasValue ? 1 : 0));
            auto registers = std::array<VirtualRegister, machine::MaxStepOperands> {};
            for (auto const position: std::views::iota(std::size_t { 0 }, words.size()))
            {
                Require(words[position].role == Role::Use);
                registers[position] = registerOf(words[position].slot);
            }
            auto const value =
                _inputs.selection->callStub(static_cast<RuntimeStub>(step.form),
                                            std::span<VirtualRegister const>(registers).first(words.size()));
            if (hasValue)
                bindTo(operands.back(), value);
        }

        /// The register @p slot is bound to; Require: bound.
        [[nodiscard]] VirtualRegister registerOf(Slot slot) const
        {
            auto const& reg = _bindings.registers[std::to_underlying(slot)];
            Require(reg.has_value());
            return *reg;
        }

        /// A new register for @p slot: the result's of its class (StepInputs::result), a temporary of the
        /// slot's (a Float slot's a scalar float's, a Vector slot's a V128's), the second result a General
        /// one; or the one a Reserve step created for it.
        [[nodiscard]] VirtualRegister created(Slot slot)
        {
            if (_reserved && _reserved->contains(slot))
            {
                auto const reserved = *(*_reserved)[std::to_underlying(slot)];
                _reserved->unbind(slot);
                return reserved;
            }
            if (slot == Slot::Result)
                switch (_inputs.result)
                {
                    case ResultClass::General: return _writer.general();
                    case ResultClass::Float: return _writer.vector();
                    case ResultClass::Wide: return _writer.wide();
                }
            switch (machine::slotKindOf(slot))
            {
                case machine::SlotKind::Float: return _writer.vector();
                case machine::SlotKind::Vector: return _writer.wide();
                case machine::SlotKind::General: return _writer.general();
                case machine::SlotKind::Result:
                case machine::SlotKind::Operand:
                case machine::SlotKind::Entry:
                case machine::SlotKind::Value: break;
            }
            Require(false); // uncovered(exhaustive-switch)
            return _writer.general();
        }

        /// Binds @p operand's slot, a definition, to @p reg.
        void bindTo(StepOperand const& operand, VirtualRegister reg)
        {
            Require(operand.role == Role::Def && machine::isRegisterSlot(operand.slot));
            _bindings.registers.bind(operand.slot, reg);
        }

        /// The value of the Immediate @p operand: its own, or the WideConstant it names.
        [[nodiscard]] static int64_t rowImmediateOf(StepOperand const& operand) noexcept
        {
            if (operand.a == WideImmediate)
                return static_cast<int64_t>(WideConstantValues[static_cast<std::size_t>(operand.value)]);
            return operand.value;
        }

        /// The value of the InstructionImmediate @p operand.
        [[nodiscard]] uint64_t immediateValueOf(StepOperand const& operand) const
        {
            Require(operand.slot == Slot::InstructionImmediate);
            return immediateValueOf(operand.a, static_cast<ImmediateTransform>(operand.b));
        }

        /// The Mnemonic @p form names: its own, or the selection row's (RowFormValue, RowAlternateValue).
        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
        {
            if (form >= ChosenFormFirst && form < ChosenFormFirst + ChosenFormCount)
                return _inputs.chosen[form - ChosenFormFirst];
            return machine::resolveRowForm(form, _inputs.form, _inputs.alternate);
        }

        /// The instruction's immediate @p which, or its row's constant operand (ConstantOperandIndex).
        [[nodiscard]] uint64_t sourceOf(uint8_t which) const
        {
            if (which != ConstantOperandIndex)
                return _inputs.immediates[which];
            Require(_inputs.constant.has_value());
            return static_cast<uint64_t>(*_inputs.constant);
        }

        /// The instruction's immediate after @p which: the second of the pair PlusNext, SaturatedEnd and
        /// LowBits read (an offset and its size or span).
        [[nodiscard]] uint64_t pairedImmediateOf(uint8_t which) const noexcept
        {
            ISOLINE_PRECONDITION(std::size_t { which } + 1U < _inputs.immediates.size());
            return _inputs.immediates[which + 1U];
        }

        /// The instruction's immediate @p which through @p transform.
        [[nodiscard]] uint64_t immediateValueOf(uint8_t which, ImmediateTransform transform) const
        {
            // A stub call's stub is its lists', whatever the instruction's immediates are (#541's L6).
            if (transform == ImmediateTransform::CallStub)
            {
                Require(_inputs.call != nullptr);
                return std::to_underlying(_inputs.call->stub);
            }
            auto const value = sourceOf(which);
            auto const countMask = _inputs.width == IntegerWidth::Bits32 ? uint64_t { 31 } : uint64_t { 63 };
            switch (transform)
            {
                case ImmediateTransform::Itself: return value;
                case ImmediateTransform::PlusNext: return value + pairedImmediateOf(which);
                case ImmediateTransform::SaturatedEnd:
                    return intermediate::staticEndOverflows(value, pairedImmediateOf(which))
                               ? ~uint64_t { 0 }
                               : value + pairedImmediateOf(which);
                case ImmediateTransform::ShiftCount: return value & countMask;
                case ImmediateTransform::DivisorLessOne:
                case ImmediateTransform::DivisionShift:
                case ImmediateTransform::DivisionMultiplier:
                case ImmediateTransform::DivisionMultiplierBits:
                case ImmediateTransform::Divisor:
                    return divisionValueOf(static_cast<uint32_t>(value), transform);
                case ImmediateTransform::PlusArrayHeader: return value + garbagecollection::ArrayHeaderBytes;
                case ImmediateTransform::LowBits:
                case ImmediateTransform::LessOne: {
                    auto const span =
                        transform == ImmediateTransform::LowBits ? pairedImmediateOf(which) : value;
                    Require(std::has_single_bit(span) && span <= 8);
                    return transform == ImmediateTransform::LowBits ? value & (span - 1) : span - 1;
                }
                case ImmediateTransform::RotateLeftAsRight:
                    return (countMask + 1 - (value & countMask)) & countMask;
                case ImmediateTransform::WordOfLane: return (value % 16) / 2;
                case ImmediateTransform::TimesPointer: return value * sizeof(void*);
                case ImmediateTransform::AllocationSteps:
                    return runtime::stepsCharged(runtime::StepCharge::PerAllocationUnit, value);
                case ImmediateTransform::KindsAccepted:
                    return kindsAcceptedBy(static_cast<binary::AbstractHeapType>(value),
                                           static_cast<binary::Nullable>(_inputs.immediates[which + 2U]));
                case ImmediateTransform::TypeValue:
                    Require(_inputs.typeValue.has_value());
                    return *_inputs.typeValue;
                case ImmediateTransform::ElementShift:
                case ImmediateTransform::GranuleElementsLessOne: {
                    Require(_inputs.typeValue.has_value() && std::has_single_bit(*_inputs.typeValue));
                    auto const bytes = *_inputs.typeValue;
                    return transform == ImmediateTransform::ElementShift
                               ? static_cast<uint64_t>(std::countr_zero(bytes))
                               : (runtime::BulkPollBytes / bytes) - 1;
                }
                case ImmediateTransform::Pair: break; // emitForm() spreads it into two operands
                case ImmediateTransform::TimesTypeId: return value * sizeof(runtime::TypeId);
                case ImmediateTransform::TimesFunctionAddress: return value * sizeof(runtime::FuncAddr);
                case ImmediateTransform::NullReference:
                    return uint64_t { std::to_underlying(runtime::RefKind::Null) }
                           | (value << intermediate::RefWordHeapKindShift);
                case ImmediateTransform::HeapKindBits: return value << intermediate::RefWordHeapKindShift;
                case ImmediateTransform::Negated: return uint64_t { 0 } - value;
                case ImmediateTransform::BottomHeapKindBits:
                    return uint64_t {
                        std::to_underlying(validate::HeapTable[static_cast<std::size_t>(value)].bottom)
                    } << intermediate::RefWordHeapKindShift;
                case ImmediateTransform::CallCodeIndex:
                    Require(_inputs.call != nullptr);
                    return _inputs.call->codeIndex;
                case ImmediateTransform::CallPoppedBytes:
                    Require(_inputs.call != nullptr);
                    return _inputs.call->poppedBytes;
                case ImmediateTransform::CallContextOnReturn:
                    Require(_inputs.call != nullptr);
                    return std::to_underlying(_inputs.call->onReturn);
                case ImmediateTransform::TailCallJump:
                    Require(_inputs.call != nullptr);
                    return std::to_underlying(_inputs.call->tailJump);
                case ImmediateTransform::CallStub: break; // above
            }
            Require(false); // uncovered(exhaustive-switch)
            return value;   // uncovered(exhaustive-switch)
        }

        /// @p transform, one of an unsigned division's, of the division by @p divisor.
        [[nodiscard]] static uint64_t divisionValueOf(uint32_t divisor, ImmediateTransform transform)
        {
            auto const plan = machine::unsignedDivision32(divisor);
            Require(plan.has_value()); // the row's pattern (RhsNonZeroConst) matched a nonzero divisor
            // A 32-bit immediate field's value, sign-extended as the encoder reads it.
            auto const field = [](uint32_t bits) {
                return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(bits)));
            };
            switch (transform)
            {
                case ImmediateTransform::DivisorLessOne: return field(plan->divisor - 1);
                case ImmediateTransform::DivisionShift: return plan->shift;
                case ImmediateTransform::DivisionMultiplier: return field(plan->multiplier);
                case ImmediateTransform::DivisionMultiplierBits: return plan->multiplier;
                default: return field(plan->divisor);
            }
        }

        /// The displacement of a Memory operand's @p value, at most a signed 32-bit one.
        [[nodiscard]] int64_t displacementOf(int32_t value) const
        {
            auto const displacement = rowSteps::displacementOfValue(value);
            if (displacement.fixed != FixedOffset::None)
            {
                if (displacement.fixed == FixedOffset::IterationLocation)
                    return _location;
                if (displacement.fixed == FixedOffset::IterationLocationHigh)
                    return _location + static_cast<int64_t>(sizeof(uint64_t));
                if (displacement.fixed != FixedOffset::CallResultArea)
                    return FixedOffsetValues[std::to_underlying(displacement.fixed)];
                Require(_inputs.call != nullptr && _inputs.call->resultAreaOffset.has_value());
                return *_inputs.call->resultAreaOffset;
            }
            if (displacement.source == 0)
                return 0;
            auto const which = static_cast<uint8_t>(displacement.source - 1U);
            auto const bits = immediateValueOf(which, displacement.transform);
            if (displacement.transform == ImmediateTransform::Negated)
            {
                // A displacement below its base: the immediate at most a signed 32-bit one's reach.
                Require(sourceOf(which) <= Int32Maximum);
                return -static_cast<int64_t>(sourceOf(which));
            }
            if (which == ConstantOperandIndex)
            {
                // The constant operand is signed: its pattern (AddressAddConst) held it to 32 bits.
                auto const value = static_cast<int64_t>(bits);
                Require(value >= std::numeric_limits<int32_t>::min()
                        && value <= std::numeric_limits<int32_t>::max());
                return value;
            }
            Require(bits <= Int32Maximum);
            return static_cast<int64_t>(bits);
        }

        /// The scale of a Memory operand's @p value: its own, the pattern's (PatternScale) or the
        /// instruction's immediate 0 (ImmediateScale).
        [[nodiscard]] uint8_t scaleOf(int32_t value) const
        {
            auto const scale = rowSteps::scaleOf(value);
            if (scale == PatternScale)
                return _inputs.scale;
            if (scale == TypeValueScale)
            {
                Require(_inputs.typeValue == 1 || _inputs.typeValue == 2 || _inputs.typeValue == 4
                        || _inputs.typeValue == 8);
                return static_cast<uint8_t>(*_inputs.typeValue);
            }
            if (scale != ImmediateScale)
                return scale;
            auto const width = _inputs.immediates[0];
            Require(width == 1 || width == 2 || width == 4 || width == 8);
            return static_cast<uint8_t>(width);
        }

        /// The machine operand of @p operand, creating the register of a definition.
        ISOLINE_ALWAYS_INLINE [[nodiscard]] MachineOperand operandOf(StepOperand const& operand)
        {
            if (operand.slot == Slot::Physical)
                return machine::RegisterOperand { .name = machine::RegisterName::of(
                                                      physical(static_cast<Gpr>(operand.value))),
                                                  .role = operandRoleOf(operand.role) };
            switch (operand.role)
            {
                case Role::Def:
                case Role::Early: {
                    if (operand.slot == Slot::IterationOperand)
                        return definedElement();
                    auto const reg = created(operand.slot);
                    _bindings.registers.bind(operand.slot, reg);
                    return operand.role == Role::Def ? _writer.def(reg) : _writer.early(reg);
                }
                case Role::Use: return _writer.use(registerOf(operand.slot));
                case Role::UseDef: return _writer.useDef(registerOf(operand.slot));
                case Role::Value: break;
            }
            switch (operand.slot)
            {
                case Slot::Condition: return conditionOperand(conditionOf(operand.value));
                case Slot::Clobber: {
                    // A call's clobbers by its scope (#541's L4); the host convention's, a stub call's or a
                    // bulk memory operation's (#541's L7).
                    auto const scope =
                        _inputs.call != nullptr ? _inputs.call->clobbers : machine::ClobberOperand {}.scope;
                    if (operand.a != HostClobber)
                        return machine::ClobberOperand { .convention =
                                                             static_cast<machine::Convention>(operand.value),
                                                         .scope = scope };
                    if (_inputs.call != nullptr)
                        return machine::ClobberOperand { .convention = _inputs.call->host, .scope = scope };
                    Require(_inputs.selection != nullptr);
                    return machine::ClobberOperand { .convention = _inputs.selection->hostConvention() };
                }
                case Slot::FoldedLoad:
                    Require(_inputs.selection != nullptr);
                    return _inputs.selection->foldedLoadAt(operand.a);
                case Slot::Immediate:
                    if (operand.a == ChosenFormImmediate)
                    {
                        Require(std::cmp_less(operand.value, ChosenFormCount));
                        return immediate(
                            std::to_underlying(_inputs.chosen[static_cast<std::size_t>(operand.value)]));
                    }
                    return immediate(rowImmediateOf(operand));
                case Slot::InstructionImmediate:
                    return immediate(static_cast<int64_t>(immediateValueOf(operand)));
                case Slot::Iteration: return immediate(static_cast<int64_t>(_iteration));
                case Slot::IterationLocation: return immediate(_location);
                case Slot::ResultRegister:
                    Require(_inputs.selection != nullptr);
                    return _inputs.selection->resultRegisterOperand(operand.a);
                case Slot::PoppedBytes:
                    Require(_inputs.selection != nullptr);
                    return immediate(_inputs.selection->poppedBytes());
                case Slot::Edge: return labelOf(operand.a);
                case Slot::SpreadCount: {
                    auto const size = spreadSizeOf(machine::spreadRuleOf(operand));
                    Require(operand.a <= size);
                    return immediate(static_cast<int64_t>(size - operand.a));
                }
                case Slot::IterationImmediate: {
                    auto const which = static_cast<std::size_t>(operand.a)
                                       + (static_cast<std::size_t>(operand.value) * _iteration);
                    Require(which < _inputs.immediates.size());
                    return immediate(static_cast<int64_t>(immediateValueOf(
                        static_cast<uint8_t>(which), static_cast<ImmediateTransform>(operand.b))));
                }
                case Slot::ClampZero: return MachineOperand { _writer.clampZero() };
                case Slot::Pool:
                    if (operand.b == VectorPoolEntry)
                    {
                        auto const half = WideConstantValues[static_cast<std::size_t>(operand.value)];
                        return MachineOperand { _writer.function().addVectorConstant(
                            machine::VectorConstant { .low = half, .high = half }) };
                    }
                    if (operand.b == ImmediatePoolEntry)
                        return MachineOperand { _writer.function().addConstant(
                            immediateValueOf(operand.a, ImmediateTransform::Itself)) };
                    Require(_inputs.selection != nullptr);
                    return _inputs.selection->floatConstantAt(operand.a);
                case Slot::OperandAddress:
                    Require(operand.b == AccessThroughAddress && _inputs.selection != nullptr);
                    return _inputs.selection->accessAt(operand.a);
                case Slot::Memory: {
                    auto const displacement = displacementOf(operand.value);
                    if (operand.a == ExecutionStateBase || operand.a == InstanceContextBase
                        || operand.a == StackPointerBase)
                    {
                        Require(static_cast<Slot>(operand.b) == Slot::None);
                        if (operand.a == StackPointerBase)
                            return at(Gpr::Rsp, displacement);
                        return at(operand.a == ExecutionStateBase ? Gpr::R15 : Gpr::R14, displacement);
                    }
                    // An index without a base: [index × scale].
                    if (static_cast<Slot>(operand.a) == Slot::None)
                    {
                        Require(displacement == 0);
                        return _writer.scaled(registerOf(static_cast<Slot>(operand.b)),
                                              scaleOf(operand.value));
                    }
                    auto const base = registerOf(static_cast<Slot>(operand.a));
                    if (static_cast<Slot>(operand.b) == Slot::None)
                        return _writer.at(base, displacement);
                    return _writer.indexed(
                        base, registerOf(static_cast<Slot>(operand.b)), scaleOf(operand.value), displacement);
                }
                default: break;
            }
            Require(false);      // uncovered(step-form-no-row-uses)
            return immediate(0); // uncovered(step-form-no-row-uses)
        }

        /// Emits the instruction or pseudo-instruction @p form of @p operands as an instruction
        /// (Writer::emit()), its registers created at their definitions in operand order.
        template <typename Form>
        ISOLINE_ALWAYS_INLINE void emitForm(Form form, std::span<StepOperand const> operands)
        {
            if (std::ranges::any_of(operands, machine::isSpread))
            {
                emitSpread(form, operands);
                return;
            }
            auto machineOperands = std::array<MachineOperand, MaxInstructionOperands> {};
            auto count = std::size_t { 0 };
            for (auto const& operand: operands)
                appendOperand(machineOperands, count, operand);
            _writer.emit(form, std::span<MachineOperand const>(machineOperands).first(count));
        }

      public:
        /// emitForm() of the Instruction or Pseudo step @p Steps[@p Position], no spread among its operands,
        /// compiled: its operands a fold of constants, the operand array as long as they make (#541's stage
        /// 7).
        template <auto const& Steps, std::size_t Position>
        ISOLINE_ALWAYS_INLINE void emitCompiled()
        {
            constexpr auto const& step = Steps[Position];
            constexpr auto Capacity = machineOperandCountOf(step);
            auto machineOperands = std::array<MachineOperand, Capacity> {};
            auto count = std::size_t { 0 };
            appendCompiled<Steps, Position>(machineOperands, count, std::make_index_sequence<step.count> {});
            auto const operands = std::span<MachineOperand const>(machineOperands).first(count);
            if constexpr (step.kind == StepKind::Pseudo)
                _writer.emit(static_cast<Pseudo>(step.form), operands);
            else
                _writer.emit(formOf(step.form), operands);
        }

      private:
        /// Appends the machine operands of the operands @p Index of the step @p Steps[@p Position]
        /// (appendOperand()), each a constant.
        template <auto const& Steps, std::size_t Position, std::size_t... Index>
        ISOLINE_ALWAYS_INLINE void appendCompiled(std::span<MachineOperand> machineOperands,
                                                  std::size_t& count,
                                                  std::index_sequence<Index...> /*operands*/)
        {
            (appendOperand(machineOperands, count, Steps[Position].operands[Index]), ...);
        }

        /// @return The most machine operands the operands of @p step make: one each, an immediate pair's two,
        ///         a bulk memory operation's head its memories, zero and span, the host's clobbers their
        ///         Defs.
        [[nodiscard]] static constexpr std::size_t machineOperandCountOf(Step const& step) noexcept
        {
            auto count = std::size_t { 0 };
            for (auto const& operand: std::span(step.operands).first(step.count))
            {
                if (operand.slot == Slot::InstructionImmediate
                    && static_cast<ImmediateTransform>(operand.b) == ImmediateTransform::Pair)
                    count += 2;
                else if (operand.slot == Slot::Immediate && operand.a == BulkHeadImmediate)
                    count += static_cast<std::size_t>(operand.value & 0xFF) + 2;
                else if (operand.slot == Slot::Clobber && operand.a == HostClobber)
                    count += 1U + operand.b;
                else
                    ++count;
            }
            return count;
        }

        /// Appends the machine operands of @p operand to @p machineOperands, past their first @p count, and
        /// counts them: its own, an immediate pair's two, a bulk memory operation's memories, zero and span,
        /// the host's clobbers and the fresh Defs past them.
        ISOLINE_ALWAYS_INLINE void appendOperand(std::span<MachineOperand> machineOperands,
                                                 std::size_t& count,
                                                 StepOperand const& operand)
        {
            if (operand.slot == Slot::InstructionImmediate
                && static_cast<ImmediateTransform>(operand.b) == ImmediateTransform::Pair)
            {
                // At most one pair per step: a step's operands and the pair's second fit the array.
                Require(count + 2 <= machineOperands.size());
                machineOperands[count++] = immediate(static_cast<int64_t>(sourceOf(operand.a)));
                machineOperands[count++] =
                    immediate(static_cast<int64_t>(sourceOf(static_cast<uint8_t>(operand.value))));
                return;
            }
            if (operand.slot == Slot::Immediate && operand.a == BulkHeadImmediate)
            {
                // A bulk memory operation's memories, zero and span (#541's L7).
                Require(_inputs.selection != nullptr && _inputs.constant.has_value());
                auto const memories = static_cast<std::size_t>(operand.value & 0xFF);
                Require(count + memories + 2 <= machineOperands.size());
                for (auto const position: std::views::iota(std::size_t { 0 }, memories))
                    machineOperands[count++] = immediate(_inputs.selection->operandConstantOf(position));
                machineOperands[count++] = (operand.value & BulkClampedZero) != 0
                                               ? MachineOperand { _writer.clampZero() }
                                               : immediate(0);
                machineOperands[count++] = immediate(*_inputs.constant);
                return;
            }
            Require(count < machineOperands.size());
            machineOperands[count++] = operandOf(operand);
            if (operand.slot == Slot::Clobber && operand.a == HostClobber)
            {
                // The fresh Defs past the host's clobbers (#541's L7).
                Require(count + operand.b <= machineOperands.size());
                for ([[maybe_unused]] auto const extra: std::views::iota(uint8_t { 0 }, operand.b))
                    machineOperands[count++] = _writer.def(_writer.general());
            }
        }

        /// operandOf() of @p operand, read at run time: one copy, for the spread operands' lists.
        [[nodiscard]] MachineOperand interpretedOperandOf(StepOperand const& operand);

        /// Emits the instruction or pseudo-instruction @p form of @p operands, a spread among them, each
        /// spread as its elements in order (machine::forEachExpandedOperand()), into a list of exactly their
        /// count on the function's arena.
        template <typename Form>
        void emitSpread(Form form, std::span<StepOperand const> operands)
        {
            auto count = std::size_t { 0 };
            for (auto const& operand: operands)
                count += machine::isSpread(operand) ? positionsOf(machine::spreadRuleOf(operand)) - operand.a
                                                    : std::size_t { 1 };
            auto machineOperands = std::pmr::vector<MachineOperand> { &_writer.function().memory() };
            machineOperands.reserve(count);
            for (auto const& operand: operands)
                if (machine::isSpread(operand))
                    appendSpread(operand, machineOperands);
                else
                    machineOperands.push_back(interpretedOperandOf(operand));
            Require(machineOperands.size() == count);
            _writer.emit(form, machineOperands);
        }

        /// The condition a Condition operand's @p value names: its own, the selection row's, or the folded
        /// comparison's.
        [[nodiscard]] ConditionCode conditionOf(int32_t value) const
        {
            if (value == RowConditionValue)
                return _inputs.condition;
            if (value == FoldedConditionValue)
            {
                Require(_foldedCondition.has_value());
                return *_foldedCondition;
            }
            return static_cast<ConditionCode>(value);
        }

        /// Emits the trap site of @p step: TrapIf on its condition, of its code, or of the instruction's
        /// immediate its second operand names.
        ISOLINE_ALWAYS_INLINE void emitTrap(Step const& step) const
        {
            // A trap of no condition (rowSteps::trapAlways()): Pseudo::Trap of its code.
            if (step.count == 1 && step.operands[0].slot != Slot::Condition)
            {
                _writer.emitTrap(Pseudo::Trap,
                                 { immediate(static_cast<int64_t>(immediateValueOf(step.operands[0]))) });
                return;
            }
            Require((step.count == 1 || step.count == 2) && step.operands[0].slot == Slot::Condition);
            auto const code = step.count == 2 ? immediateValueOf(step.operands[1])
                                              : uint64_t { std::to_underlying(step.trap) };
            _writer.emitTrap(Pseudo::TrapIf,
                             { conditionOperand(conditionOf(step.operands[0].value)),
                               immediate(static_cast<int64_t>(code)) });
        }

        /// Defines @p operands' first by @p provider from the rest.
        ISOLINE_ALWAYS_INLINE void derive(StepProvider provider, std::span<StepOperand const> operands)
        {
            switch (provider)
            {
                case StepProvider::ZeroExtended: {
                    // Fact::ZeroExtensionKnown: the operand or the block's copy of it; of a Use first, the
                    // copy the row's mov r32 just made, kept as the block's.
                    Require(operands.size() == 2);
                    auto const source = registerOf(operands[1].slot);
                    if (operands[0].role == Role::Use)
                    {
                        _writer.zeroExtendedInto(source, registerOf(operands[0].slot));
                        return;
                    }
                    if (_writer.highHalfOf(source) == HighHalf::Zero)
                    {
                        bindTo(operands[0], source);
                        return;
                    }
                    auto const copy = _writer.zeroExtensionOf(source);
                    Require(copy.has_value());
                    bindTo(operands[0], *copy);
                }
                    return;
                case StepProvider::BoundLess: {
                    // Fact::LimitKnown: the bound's shared limit or the block's; of a Use first, the limit
                    // the row's lea just made, kept as the block's.
                    Require(operands.size() == 3);
                    auto const bound = registerOf(operands[1].slot);
                    auto const size = immediateValueOf(operands[2]);
                    if (operands[0].role == Role::Use)
                    {
                        _writer.keepBoundLess(bound, size, registerOf(operands[0].slot));
                        return;
                    }
                    auto const limit =
                        _inputs.sharedLimit ? _inputs.sharedLimit : _writer.boundLessOf(bound, size);
                    Require(limit.has_value());
                    bindTo(operands[0], *limit);
                }
                    return;
                case StepProvider::Reserve: {
                    Require(operands.size() == 1 && operands[0].slot == Slot::Immediate);
                    auto const slot = static_cast<Slot>(operands[0].value);
                    auto const reg = created(slot);
                    if (!_reserved)
                        _reserved.emplace();
                    _reserved->bind(slot, reg);
                }
                    return;
                case StepProvider::Unused:
                    Require(operands.size() == 1);
                    bindTo(operands[0], created(operands[0].slot));
                    return;
                case StepProvider::AddressIndex: {
                    Require(operands.size() == 2 && operands[1].slot == Slot::Immediate);
                    auto const& address = addressAt(static_cast<std::size_t>(operands[1].value));
                    Require(address.index.has_value()); // an index-clamped guard's, which folds its index
                    bindTo(operands[0], *address.index);
                }
                    return;
                case StepProvider::CheckedArray: checkedArray(operands); return;
                case StepProvider::TrapsStore:
                    Require(operands.size() == 1 && _inputs.selection != nullptr);
                    _inputs.selection->trapsStore(registerOf(operands[0].slot));
                    return;
                case StepProvider::MemoryView:
                    Require(operands.size() == 1 && _inputs.selection != nullptr);
                    bindTo(operands[0], _inputs.selection->memoryView());
                    return;
                case StepProvider::ResultArea:
                    Require(operands.size() == 1 && _inputs.selection != nullptr);
                    bindTo(operands[0], _inputs.selection->resultArea());
                    return;
                case StepProvider::PollCallSite:
                    Require(operands.empty() && _inputs.selection != nullptr);
                    _inputs.selection->addPollCallSite();
                    return;
                case StepProvider::NarrowedOperand:
                    Require(operands.size() == 2 && operands[1].slot == Slot::Immediate
                            && _inputs.selection != nullptr);
                    bindTo(
                        operands[0],
                        _inputs.selection->narrowedRegisterOf(static_cast<std::size_t>(operands[1].value)));
                    return;
                case StepProvider::CallRow:
                    Require(operands.size() == 1 && _inputs.call != nullptr && _inputs.call->row.has_value());
                    bindTo(operands[0], *_inputs.call->row);
                    return;
                case StepProvider::CallContext:
                    Require(operands.size() == 1 && _inputs.call != nullptr
                            && _inputs.call->context.has_value());
                    bindTo(operands[0], *_inputs.call->context);
                    return;
                case StepProvider::CallSite:
                    Require(operands.empty() && _inputs.call != nullptr && _inputs.selection != nullptr);
                    _inputs.selection->addCallSite(_inputs.call->outgoingBytes);
                    return;
                case StepProvider::DiscardedSite:
                    Require(operands.empty() && _inputs.selection != nullptr);
                    _inputs.selection->addDiscardedSite();
                    return;
                case StepProvider::StubPointers:
                    Require(operands.size() == 2 && _inputs.call != nullptr);
                    for (auto const position: { std::size_t { 0 }, std::size_t { 1 } })
                        _inputs.call->pointers[position].reg = registerOf(operands[position].slot);
                    return;
                case StepProvider::StubWord:
                    Require(operands.size() == 2 && operands[1].slot == Slot::Immediate
                            && _inputs.call != nullptr && _inputs.call->arguments.size() == 1);
                    _inputs.call->arguments[0].reg = registerOf(operands[0].slot);
                    _inputs.call->stub = static_cast<RuntimeStub>(operands[1].value);
                    return;
                case StepProvider::ExceptionEdges:
                    Require(operands.empty() && _inputs.selection != nullptr);
                    _inputs.selection->setExceptionEdges();
                    return;
                case StepProvider::ElementReserved:
                    Require(operands.empty() && _element != nullptr && !_reservedElement);
                    _reservedElement = _writer.create(_element->type);
                    return;
                case StepProvider::StubResult:
                    Require(operands.size() == 2 && _inputs.call != nullptr
                            && _inputs.call->results.size() == 2);
                    for (auto const position: { std::size_t { 0 }, std::size_t { 1 } })
                        bindTo(operands[position], registerOf(_inputs.call->results[position]));
                    return;
                case StepProvider::OperandRegister:
                    Require(operands.size() == 2 && operands[1].slot == Slot::Immediate
                            && _inputs.selection != nullptr);
                    bindTo(operands[0],
                           _inputs.selection->operandRegisterOf(static_cast<std::size_t>(operands[1].value)));
                    return;
                case StepProvider::HeapOf: {
                    // The active half's start and the bound; of a third Def, the heap's base (#541's L9).
                    Require((operands.size() == 2 || operands.size() == 3) && _inputs.selection != nullptr);
                    auto const heap = _inputs.selection->heapOf();
                    bindTo(operands[0], heap.start);
                    bindTo(operands[1], heap.bound);
                    if (operands.size() == 3)
                        bindTo(operands[2], heap.base);
                }
                    return;
                case StepProvider::HeapView: {
                    Require(operands.size() == 2 && _inputs.selection != nullptr);
                    auto const heap = _inputs.selection->heapOf();
                    bindTo(operands[0], heap.view);
                    bindTo(operands[1], heap.base);
                }
                    return;
                case StepProvider::CheckedObject: {
                    Require(operands.size() == 2 && _inputs.selection != nullptr);
                    auto const object = _inputs.selection->checkedObjectOf();
                    bindTo(operands[0], object.offset);
                    bindTo(operands[1], object.relative);
                }
                    return;
                case StepProvider::FoldedComparison: {
                    // The folded comparison's registers, the right one where a second Def names it, and its
                    // condition; the row's step emits it.
                    Require((operands.size() == 2 || operands.size() == 3)
                            && operands.back().slot == Slot::Immediate && _inputs.selection != nullptr);
                    auto const folded = _inputs.selection->foldedComparisonAt(
                        static_cast<std::size_t>(operands.back().value));
                    bindTo(operands[0], folded.left);
                    if (operands.size() == 3)
                    {
                        Require(folded.right.has_value());
                        bindTo(operands[1], *folded.right);
                    }
                    _foldedCondition = folded.condition;
                }
                    return;
            }
            Require(false); // uncovered(exhaustive-switch)
        }

        /// A CheckedArray step of @p operands: the registers of the block's check of an array, under the
        /// heapBase of the instruction's operand 0. Of four Defs, operand 1's array: its half-relative
        /// offset, its length, the heap's base and bound; of five and an Immediate, the array of the operand
        /// it names, its offset fifth; of three Defs and an Immediate, its half-relative offset, length and
        /// offset: each its length read (an ArrayCheck row before, the selector's StepRowPreludes). Of two
        /// Defs and an Immediate, a check that read no length (Fact::ArrayChecked): its half-relative offset
        /// and offset. Of three Uses and an Immediate, the check the row made, kept as the block's.
        void checkedArray(std::span<StepOperand const> operands)
        {
            Require(!operands.empty() && _inputs.selection != nullptr);
            auto const named = operands.back().slot == Slot::Immediate;
            auto const position = named ? static_cast<std::size_t>(operands.back().value) : std::size_t { 1 };
            if (operands[0].role == Role::Use)
            {
                Require(operands.size() == 4 && named);
                _inputs.selection->keepCheckedArray(
                    position,
                    CheckedArrayRegisters { .offset = registerOf(operands[2].slot),
                                            .relative = registerOf(operands[0].slot),
                                            .length = registerOf(operands[1].slot) });
                return;
            }
            auto const array = _inputs.selection->checkedArrayOf(position);
            bindTo(operands[0], array.relative);
            if (operands.size() == 3)
            {
                Require(named);
                bindTo(operands[1], array.offset);
                return;
            }
            Require((operands.size() == 4 || operands.size() == 6) && array.length.has_value());
            bindTo(operands[1], *array.length);
            if (operands.size() == 6 || !named)
            {
                auto const heap = _inputs.selection->heapOf();
                bindTo(operands[2], heap.base);
                bindTo(operands[3], heap.bound);
            }
            if (named)
                bindTo(operands[operands.size() - 2], array.offset);
        }

        /// The guarded address of the instruction's operand @p position; Require: one.
        [[nodiscard]] GuardedAddress const& addressAt(std::size_t position) const
        {
            Require(position < _inputs.addresses.size() && _inputs.addresses[position].has_value());
            return *_inputs.addresses[position];
        }

        /// Binds @p operands' first to their second: a register slot to the register another names; the
        /// result to a guarded address, a Memory operand of slots or an operand's guarded address moved on
        /// (OperandAddress).
        void bind(std::span<StepOperand const> operands)
        {
            Require(operands.size() == 2);
            if (operands[1].role == Role::Use)
            {
                bindTo(operands[0], registerOf(operands[1].slot));
                return;
            }
            Require(operands[0].slot == Slot::Result
                    && (operands[1].slot == Slot::Memory || operands[1].slot == Slot::OperandAddress));
            auto const& address = operands[1];
            if (address.slot == Slot::OperandAddress)
            {
                _bindings.address =
                    movedOn(addressAt(address.a), static_cast<uint64_t>(displacementOf(address.value)));
                return;
            }
            auto const index = static_cast<Slot>(address.b);
            _bindings.address =
                GuardedAddress { .base = registerOf(static_cast<Slot>(address.a)),
                                 .index =
                                     index == Slot::None ? std::nullopt : std::optional { registerOf(index) },
                                 .displacement = displacementOf(address.value) };
        }

        Writer const& _writer;
        StepInputs const& _inputs;
        StepBindings& _bindings; ///< What the steps bound: emitSteps()'s result, written in place.
        /// The registers Reserve steps created, by Slot, until the step that defines each: made at the first,
        /// as few rows have one.
        std::optional<machine::SlotRegisters<VirtualRegister>> _reserved {};
        std::optional<ConditionCode>
            _foldedCondition {};    ///< The folded comparison's condition, once emitted.
        std::size_t _iteration = 0; ///< The index of the ForEach iteration that runs, in a loop's body.
        int64_t _location =
            0; ///< The stack offset of the element a ForEach over a spread takes, in its body.
        /// The element of a call's list the ForEach iteration over it takes, which a step may define (#541's
        /// L4); none otherwise.
        SpreadElement* _element = nullptr;
        /// The register StepProvider::ElementReserved made for the element a later step defines (#541's L6).
        std::optional<VirtualRegister> _reservedElement {};
    };

    void StepRun::interpret(Step const& step)
    {
        run(step);
    }

    MachineOperand StepRun::interpretedOperandOf(StepOperand const& operand)
    {
        return operandOf(operand);
    }

    /// @return The body of the ForEach at @p position of @p steps: its steps up to its EndForEach.
    [[nodiscard]] constexpr std::span<Step const> forEachBodyOf(std::span<Step const> steps,
                                                                std::size_t position) noexcept
    {
        auto const rest = steps.subspan(position + 1);
        auto const end = std::ranges::find(rest, StepKind::EndForEach, &Step::kind);
        return rest.first(static_cast<std::size_t>(end - rest.begin()));
    }

    /// The positions of @p steps that a run reaches itself: each step but those of a ForEach's body and its
    /// EndForEach, which the ForEach's loop runs. Only the first walkedStepCount() are used.
    template <std::size_t Count>
    [[nodiscard]] consteval std::array<std::size_t, Count> walkedSteps(std::span<Step const> steps) noexcept
    {
        auto positions = std::array<std::size_t, Count> {};
        auto count = std::size_t { 0 };
        auto position = std::size_t { 0 };
        while (position < steps.size())
        {
            positions[count++] = position;
            position +=
                steps[position].kind == StepKind::ForEach ? forEachBodyOf(steps, position).size() + 2 : 1;
        }
        return positions;
    }

    /// @return How many positions walkedSteps() finds in @p steps.
    [[nodiscard]] consteval std::size_t walkedStepCount(std::span<Step const> steps) noexcept
    {
        auto count = std::size_t { 0 };
        auto position = std::size_t { 0 };
        while (position < steps.size())
        {
            ++count;
            position +=
                steps[position].kind == StepKind::ForEach ? forEachBodyOf(steps, position).size() + 2 : 1;
        }
        return count;
    }

    /// Runs the step at @p Position of @p Steps where it applies under @p facts: a constant of the
    /// instantiation, so that its kind, its facts and its operands fold (#541's stage 7).
    template <auto const& Steps, std::size_t Position>
    ISOLINE_ALWAYS_INLINE void runCompiled(StepRun& run, machine::Facts facts)
    {
        constexpr auto const& step = Steps[Position];
        constexpr auto Emits =
            (step.kind == StepKind::Instruction || step.kind == StepKind::Pseudo)
            && std::ranges::none_of(std::span(step.operands).first(step.count), machine::isSpread);
        if constexpr (step.kind == StepKind::ForEach)
            run.loop(step, forEachBodyOf(std::span<Step const> { Steps }, Position));
        else if constexpr (!step.when.empty() || !step.unless.empty())
        {
            if (!machine::appliesUnder(step, facts))
                return;
        }
        if constexpr (step.kind == StepKind::ForEach)
            return;
        else if constexpr (Emits)
            run.template emitCompiled<Steps, Position>();
        else
            run.run(step);
    }

    /// The positions of @p Steps a run reaches itself (walkedSteps()).
    template <auto const& Steps>
    constexpr auto WalkedStepsOf = walkedSteps<walkedStepCount(Steps)>(Steps);

    /// Runs the steps of @p Steps at WalkedStepsOf's positions @p Index.
    template <auto const& Steps, std::size_t... Index>
    ISOLINE_ALWAYS_INLINE void runCompiledSteps(StepRun& run,
                                                machine::Facts facts,
                                                std::index_sequence<Index...>)
    {
        (runCompiled<Steps, WalkedStepsOf<Steps>[Index]>(run, facts), ...);
    }

    /// The steps of the row @p Steps run as emitSteps() runs them, compiled: each step a constant of the
    /// instantiation. Its run is set up by emitStepRow(), once for every row.
    template <auto const& Steps>
    void compiledSteps(StepRun& run, machine::Facts facts)
    {
        runCompiledSteps<Steps>(run, facts, std::make_index_sequence<WalkedStepsOf<Steps>.size()> {});
    }

    /// A row's compiled steps (compiledSteps()).
    using CompiledStepRow = void (*)(StepRun&, machine::Facts);

    /// The compiled steps of @p Row, of @p Steps, where it is one of CompiledStepRowIds; none otherwise.
    template <StepRowId Row, auto const& Steps>
    [[nodiscard]] consteval CompiledStepRow compiledRowOf() noexcept
    {
        if constexpr (isCompiledStepRow(Row))
            return &compiledSteps<Steps>;
        else
            return nullptr;
    }

    /// Every row's compiled steps, at the index of its StepRowId; none for a row the interpreter runs.
    constexpr auto CompiledStepRows = std::to_array<CompiledStepRow>({
#define ISOLINE_X86_64_STEP_ROW(Name, ...) compiledRowOf<StepRowId::Name, rowSteps::Name##Steps>(),
#include <isoline/compiler/x86_64/StepRows.def>
#undef ISOLINE_X86_64_STEP_ROW
    });
} // namespace

StepBindings emitStepRow(Writer const& writer, StepRowId row, StepInputs const& inputs)
{
    auto const compiled = CompiledStepRows[std::to_underlying(row)];
    if (compiled == nullptr)
        return emitSteps(writer, stepsOf(row), inputs);
    auto bindings = StepBindings {};
    auto run = StepRun { writer, inputs, bindings };
    compiled(run, inputs.facts);
    return bindings;
}

bool operandHighHalfIsZero(Writer const& writer,
                           uint8_t operandsRead,
                           std::span<VirtualRegister const> registers)
{
    return (operandsRead & 1U) != 0 && !registers.empty()
           && writer.highHalfOf(registers[0]) == HighHalf::Zero;
}

StepBindings emitSteps(Writer const& writer, std::span<Step const> steps, StepInputs const& inputs)
{
    auto bindings = StepBindings {};
    auto run = StepRun { writer, inputs, bindings };
    // The steps up to the end of the last loop's body, which the loop ran.
    auto bodyEnd = std::size_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, steps.size()))
    {
        if (index < bodyEnd)
            continue;
        auto const& step = steps[index];
        if (step.kind == StepKind::ForEach)
        {
            // isWellFormed(): an EndForEach closes the body.
            auto const rest = steps.subspan(index + 1);
            auto const end = std::ranges::find(rest, StepKind::EndForEach, &Step::kind);
            auto const body = rest.first(static_cast<std::size_t>(end - rest.begin()));
            run.loop(step, body);
            bodyEnd = index + body.size() + 2;
            continue;
        }
        if (machine::appliesUnder(step, inputs.facts))
            run.interpret(step);
    }
    return bindings;
}

} // namespace isoline::compiler::x86_64
