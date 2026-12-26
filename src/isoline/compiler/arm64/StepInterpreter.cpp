// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/StepInterpreter.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>

#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using machine::MachineOperand;
    using machine::Role;
    using machine::Slot;
    using machine::Step;
    using machine::StepKind;
    using machine::StepOperand;
    using machine::VirtualRegister;

    /// The Writer's operand role of a register operand's step role.
    [[nodiscard]] machine::OperandRole operandRoleOf(Role role) noexcept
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

    /// One row's emission: its slots' registers, created as the step that defines each runs.
    class StepEmission
    {
      public:
        StepEmission(Writer const& writer, StepInputs const& inputs, StepBindings& bindings) noexcept:
            _writer { writer },
            _inputs { inputs },
            _bindings { bindings },
            _bits { inputs.operandType.value_or(inputs.resultType) == intermediate::Type::I64 ? 64U : 32U }
        {
            for (auto const position: std::views::iota(std::size_t { 0 }, inputs.operands.size()))
            {
                Require(position < 4);
                _bindings.registers.bind(static_cast<Slot>(std::to_underlying(Slot::Operand0) + position),
                                         inputs.operands[position]);
            }
            for (auto const position: std::views::iota(std::size_t { 0 }, inputs.folded.size()))
            {
                Require(position < 2);
                _bindings.registers.bind(static_cast<Slot>(std::to_underlying(Slot::Folded0) + position),
                                         inputs.folded[position]);
            }
        }

        /// Emits @p step.
        void emit(Step const& step)
        {
            switch (step.kind)
            {
                case StepKind::Instruction: {
                    // Its own form, or the selection row's (a row form).
                    auto const form = machine::resolveRowForm(step.form, _inputs.form, _inputs.alternate);
                    if (spreads(step))
                        emitSpread(form, step);
                    else
                        _writer.emit(form, operandsOf(step, 0));
                    return;
                }
                case StepKind::Pseudo:
                    if (spreads(step))
                        emitSpread(static_cast<Pseudo>(step.form), step);
                    else
                        _writer.emit(static_cast<Pseudo>(step.form), operandsOf(step, 0));
                    return;
                case StepKind::Trap: {
                    if (carriesItsTrapCode(step))
                    {
                        // Its operands as written, the code the instruction carries second.
                        _writer.emitTrap(static_cast<Pseudo>(step.form), operandsOf(step, 0));
                        return;
                    }
                    // Its condition, then its code, then the rest: the order of Pseudo::TrapIf and
                    // TrapIfSubject.
                    Require(step.count >= 1);
                    auto operands = std::array<MachineOperand, machine::MaxStepOperands + 1> {};
                    operands[0] = operandOf(step.operands[0]);
                    operands[1] = machine::Immediate { .value = std::to_underlying(step.trap) };
                    for (auto const position: std::views::iota(std::size_t { 1 }, std::size_t { step.count }))
                        operands[position + 1] = operandOf(step.operands[position]);
                    _writer.emitTrap(static_cast<Pseudo>(step.form),
                                     std::span { operands }.first(step.count + 1U));
                    return;
                }
                case StepKind::Bind: bind(step); return;
                case StepKind::Constant: {
                    // A constant the register allocator may materialize again rather than spill (its value).
                    Require(step.count == 3 && step.operands[0].role == Role::Def);
                    auto const reg = registerOf(step.operands[0].slot, Role::Def);
                    auto const value = operandOf(step.operands[1]);
                    _writer.noteRegisterConstant(
                        reg, static_cast<uint64_t>(std::get<machine::Immediate>(value).value));
                    _writer.emit(static_cast<Pseudo>(step.form),
                                 { _writer.def(reg), value, operandOf(step.operands[2]) });
                    return;
                }
                case StepKind::Derive: derive(step); return;
                case StepKind::StubCall: callStub(step); return;
                case StepKind::EntryOperand:
                    Require(step.count == 1 && _inputs.providers != nullptr);
                    _inputs.providers->setEntryOperand(step.form, operandOf(step.operands[0]));
                    return;
                case StepKind::SetEdges:
                    // A block of no successor (a trap's): the edges a terminator names, edgesOf() set.
                    Require(step.count == 0);
                    _writer.function().setEdges(_writer.block(), {});
                    return;
                case StepKind::Copy:
                case StepKind::ForEach:
                case StepKind::EndForEach: break;
            }
            Require(
                false); // no arm64 row has a Copy or ForEach step yet (StepRows.hpp: appliesEveryStepOf())
        }

      private:
        /// @return Whether one of @p step's operands spreads (machine::isSpread()).
        [[nodiscard]] static bool spreads(Step const& step) noexcept
        {
            return std::ranges::any_of(std::span { step.operands }.first(step.count), machine::isSpread);
        }

        /// How many elements the instruction's list of @p rule has: its edges (SpreadRule::Edges), the one
        /// list a row of arm64's spreads yet.
        [[nodiscard]] std::size_t spreadSizeOf(machine::SpreadRule rule) const
        {
            Require(rule == machine::SpreadRule::Edges);
            return _inputs.edges.size();
        }

        /// The label of the instruction's successor @p successor.
        [[nodiscard]] MachineOperand labelOf(std::size_t successor) const
        {
            Require(successor < _inputs.edges.size());
            return machine::LabelOperand { .block = _inputs.edges[successor] };
        }

        /// Emits @p form of @p step's operands, a spread among them, each spread as its elements in order
        /// (machine::forEachExpandedOperand()), into a list of exactly their count on the function's arena.
        template <typename Form>
        void emitSpread(Form form, Step const& step)
        {
            auto const operands = std::span { step.operands }.first(step.count);
            auto const sizeOf = [this](machine::SpreadRule rule) {
                return spreadSizeOf(rule);
            };
            auto machineOperands = std::pmr::vector<MachineOperand> { &_writer.function().memory() };
            machineOperands.reserve(machine::expandedCountOf(operands, sizeOf));
            machine::forEachExpandedOperand(
                operands, sizeOf, [&](StepOperand const& operand, std::optional<std::size_t> element) {
                    machineOperands.push_back(element ? labelOf(*element) : operandOf(operand));
                });
            _writer.emit(form, machineOperands);
        }

        /// Calls the StubCall @p step's stub of its words, each a register, and binds its value to its last
        /// operand where that defines one.
        void callStub(Step const& step)
        {
            Require(_inputs.providers != nullptr);
            auto const operands = std::span { step.operands }.first(step.count);
            auto const hasValue = !operands.empty() && operands.back().role == Role::Def;
            auto const words = operands.first(operands.size() - (hasValue ? 1 : 0));
            auto registers = std::array<VirtualRegister, machine::MaxStepOperands> {};
            for (auto const position: std::views::iota(std::size_t { 0 }, words.size()))
            {
                Require(words[position].role == Role::Use);
                registers[position] = registerOf(words[position].slot, Role::Use);
            }
            auto const value =
                _inputs.providers->callStub(static_cast<RuntimeStub>(step.form),
                                            std::span<VirtualRegister const>(registers).first(words.size()));
            if (hasValue)
                _bindings.registers.bind(operands.back().slot, value);
        }

        /// The register of @p slot: created here where @p role defines it anew, else the one defined before.
        [[nodiscard]] VirtualRegister registerOf(Slot slot, Role role)
        {
            if ((role == Role::Def || role == Role::Early) && !_bindings.registers.contains(slot))
                _bindings.registers.bind(slot, created(slot));
            auto const bound = _bindings.registers[std::to_underlying(slot)];
            Require(bound.has_value()); // isWellFormed(): defined before it is read
            return *bound;
        }

        /// A new register for @p slot: the result's of its type, or a temporary of the slot's class.
        [[nodiscard]] VirtualRegister created(Slot slot) const
        {
            if (slot == Slot::Result)
                return _writer.create(machine::registerClassOf(_inputs.resultType),
                                      machine::valueWidthOf(_inputs.resultType));
            switch (machine::slotKindOf(slot))
            {
                case machine::SlotKind::Vector: return _writer.createVector();
                case machine::SlotKind::Float: return _writer.create(machine::RegisterClass::Float);
                case machine::SlotKind::General: return _writer.create(machine::RegisterClass::General);
                case machine::SlotKind::Result:
                case machine::SlotKind::Operand:
                case machine::SlotKind::Entry:
                case machine::SlotKind::Value: break;
            }
            Require(false); // uncovered(exhaustive-switch)
            return _writer.create(machine::RegisterClass::General);
        }

        /// The machine operand of @p operand.
        /// The values an InstructionImmediate of @p source reads: the instruction's immediates, its operands'
        /// constants or the selector's values.
        [[nodiscard]] std::span<uint64_t const> valuesOf(ImmediateSource source) const noexcept
        {
            switch (source)
            {
                case ImmediateSource::OperandConstant: return _inputs.constants;
                case ImmediateSource::Selected: return _inputs.selected;
                case ImmediateSource::Immediate: break;
            }
            return _inputs.immediates;
        }

        [[nodiscard]] MachineOperand operandOf(StepOperand const& operand)
        {
            switch (operand.slot)
            {
                case Slot::Immediate: return machine::Immediate { .value = operand.value };
                case Slot::Condition: return machine::Immediate { .value = conditionOf(operand) };
                case Slot::InstructionImmediate: {
                    auto const transform = static_cast<ImmediateTransform>(operand.b);
                    auto const source = static_cast<ImmediateSource>(operand.value);
                    auto const values = valuesOf(source);
                    Require(operand.a < values.size());
                    if (readsTwoImmediates(transform))
                    {
                        Require(operand.a + 1U < values.size()); // the size or span follows the offset
                        return machine::Immediate {
                            .value = pairedImmediate(transform, values[operand.a], values[operand.a + 1U])
                        };
                    }
                    if (readsFoldedShift(transform))
                    {
                        Require(_inputs.foldedOperation.has_value()); // the row folds a shift
                        return machine::Immediate { .value = foldedShiftImmediate(transform,
                                                                                  *_inputs.foldedOperation,
                                                                                  values[operand.a],
                                                                                  _bits) };
                    }
                    // A lane amount is masked to the selection row's lane bits, every other to the width.
                    auto const bits =
                        transform == ImmediateTransform::LaneAmount ? uint64_t { _inputs.laneBits } : _bits;
                    return machine::Immediate { .value = transformedImmediate(
                                                    transform, values[operand.a], bits) };
                }
                case ZeroSlot:
                    return machine::RegisterOperand { .name = machine::RegisterName::of(
                                                          physical(GeneralRegister::Zero)),
                                                      .role = operandRoleOf(operand.role) };
                case Slot::Memory: return memoryOf(operand);
                case Slot::Pool: // a row constant (RowConstantTable)
                    return machine::Immediate {
                        .value =
                            static_cast<int64_t>(RowConstantTable[static_cast<std::size_t>(operand.value)])
                    };
                case Slot::Edge: return labelOf(operand.a);
                case Slot::Clobber:
                    return machine::ClobberOperand { .convention =
                                                         static_cast<machine::Convention>(operand.value) };
                case Slot::SpreadCount: {
                    auto const size = spreadSizeOf(machine::spreadRuleOf(operand));
                    Require(operand.a <= size);
                    return machine::Immediate { .value = static_cast<int64_t>(size - operand.a) };
                }
                case Slot::None: Require(false); return {}; // no arm64 row names one yet
                default: break;
            }
            auto const reg = registerOf(operand.slot, operand.role);
            switch (operand.role)
            {
                case Role::Def: return _writer.def(reg);
                case Role::UseDef: return _writer.useDef(reg);
                case Role::Early: return _writer.early(reg);
                case Role::Use:
                case Role::Value: break;
            }
            return _writer.use(reg);
        }

        /// The memory operand of the Memory step operand @p operand: a pinned register's field (contextAt(),
        /// stateAt()); [base, index] (indexedAt(), indexedAtWord()); or [base, #displacement], a constant
        /// (memoryAtOffset()), an immediate of the instruction (memoryAt()) or a selector's value of it
        /// (memoryAtSelected()). A fault site (faultSite()) names the memory the instruction's immediate 0
        /// does and the block's countdown (Writer::trapCountdownName()), as a guard-page access's.
        [[nodiscard]] MachineOperand memoryOf(StepOperand const& operand)
        {
            if ((operand.value & (PinnedContextMemory | PinnedStateMemory)) != 0)
            {
                auto const pinned = (operand.value & PinnedStateMemory) != 0 ? ExecutionStateRegister
                                                                             : InstanceContextRegister;
                return machine::MemoryOperand { .base = machine::RegisterName::of(physical(pinned)),
                                                .displacement = static_cast<int64_t>(
                                                    operand.value & PinnedDisplacementMask) };
            }
            auto const base = registerOf(static_cast<Slot>(operand.a), Role::Use);
            auto memory = machine::MemoryOperand {};
            if (static_cast<Slot>(operand.b) != Slot::None)
            {
                // An index's scale, where stepRows::indexedAt() gave one (#541's L0), else 1.
                auto const scale = static_cast<uint8_t>(operand.value & ~MemoryFlags);
                memory = std::get<machine::MemoryOperand>(_writer.indexed(
                    base, registerOf(static_cast<Slot>(operand.b), Role::Use), scale == 0 ? 1 : scale));
                if ((operand.value & IndexZeroExtended) != 0)
                    memory.extension = machine::IndexExtension::ZeroExtend32;
            }
            else
                memory = std::get<machine::MemoryOperand>(_writer.at(base, displacementOf(operand)));
            if ((operand.value & FaultSiteMemory) != 0)
            {
                Require(!_inputs.immediates.empty());
                memory.faultMode = FaultMode::MayFault;
                memory.memory = static_cast<uint32_t>(_inputs.immediates[0]);
                memory.countdown = _writer.trapCountdownName();
            }
            return memory;
        }

        /// The displacement of the Memory step operand @p operand, which has no index.
        [[nodiscard]] int64_t displacementOf(StepOperand const& operand) const
        {
            auto const fromImmediate = (operand.value & DisplacementFromImmediate) != 0;
            if (!fromImmediate && (operand.value & DisplacementFromSelected) == 0)
                return static_cast<int64_t>(operand.value & ~MemoryFlags);
            auto const values = fromImmediate ? _inputs.immediates : _inputs.selected;
            auto const which = static_cast<std::size_t>(operand.value & 0xFF);
            auto const transform =
                static_cast<ImmediateTransform>((operand.value & ~MemoryFlags) >> DisplacementTransformShift);
            Require(which < values.size());
            return transformedImmediate(transform, values[which], 64);
        }

        /// The code of the Condition operand @p operand: its own, or the folded comparison's
        /// (ConditionSource).
        [[nodiscard]] int64_t conditionOf(StepOperand const& operand) const
        {
            auto const source = static_cast<ConditionSource>(operand.a);
            if (source == ConditionSource::AsWritten)
                return operand.value;
            Require(_inputs.foldedCondition.has_value()); // the selector set the folded comparison's flags
            auto const condition = source == ConditionSource::Folded ? _inputs.foldedCondition
                                                                     : inverse(*_inputs.foldedCondition);
            Require(condition.has_value()); // no comparison's condition is al or nv
            return std::to_underlying(*condition);
        }

        /// The machine operands of @p step's operands from @p first on.
        [[nodiscard]] std::span<MachineOperand const> operandsOf(Step const& step, std::size_t first)
        {
            for (auto const position: std::views::iota(first, std::size_t { step.count }))
                _operands[position - first] = operandOf(step.operands[position]);
            return std::span { _operands }.first(step.count - first);
        }

        /// A Derive step: its first operand's slot given the register its provider names, which already holds
        /// it, nothing emitted and nothing created; or a Reserved slot's register, created and nothing
        /// emitted.
        void derive(Step const& step)
        {
            auto const derivation = static_cast<Derivation>(step.derive);
            // Every provider is the interpreter's: each names a register the selector passes (#541's L9).
            Require(effectOf(derivation) == machine::ProviderEffect::EmitsNothing);
            if (auto const reg = passedRegisterOf(step, derivation))
            {
                Require(step.count == 1 + namesSourceArray(step) && step.operands[0].role == Role::Def);
                _bindings.registers.bind(step.operands[0].slot, reg);
                return;
            }
            if (derivation == Derivation::SameAs)
            {
                Require(step.count == 2 && step.operands[0].role == Role::Def);
                _bindings.registers.bind(step.operands[0].slot, registerOf(step.operands[1].slot, Role::Use));
                return;
            }
            if (derivation == Derivation::Reserved)
            {
                // A new register, created now, for the slot a later step defines.
                Require(step.count == 1 && step.operands[0].slot == Slot::Immediate);
                auto const slot = static_cast<Slot>(step.operands[0].value);
                _bindings.registers.bind(slot, created(slot));
                return;
            }
            if (derivation == Derivation::TrapsStore)
            {
                // The countdown named to the block's trap sites after it: no register defined.
                Require(step.count == 1 && step.operands[0].role == Role::Use
                        && _inputs.providers != nullptr);
                _inputs.providers->trapsStore(registerOf(step.operands[0].slot, Role::Use));
                return;
            }
            if (derivation == Derivation::PollCallSite)
            {
                Require(step.count == 0 && _inputs.providers != nullptr);
                _inputs.providers->addPollCallSite();
                return;
            }
            if (derivation == Derivation::OperandRegister)
            {
                // An operand past the four slots, its register made here where the selector has not.
                Require(step.count == 2 && step.operands[0].role == Role::Def
                        && step.operands[1].slot == Slot::Immediate && _inputs.providers != nullptr);
                _bindings.registers.bind(
                    step.operands[0].slot,
                    _inputs.providers->operandRegisterOf(static_cast<std::size_t>(step.operands[1].value)));
                return;
            }
            if (derivation == Derivation::HeapOf)
            {
                // The heap's view, base, active half's start and bound, which heapBase's row loaded.
                Require(step.count == 4 && _inputs.heap != nullptr);
                auto const registers = std::array {
                    _inputs.heap->view, _inputs.heap->base, _inputs.heap->start, _inputs.heap->bound
                };
                for (auto const [operand, reg]:
                     std::views::zip(std::span { step.operands }.first(4), registers))
                    _bindings.registers.bind(operand.slot, reg);
                return;
            }
            if (derivation == Derivation::CheckedObject)
            {
                // The block's check: the object's offset and half-relative offset, and its pointer where
                // named.
                auto const* const checked = checkedOf(step);
                auto const named = step.count - namesSourceArray(step);
                Require((named == 2 || named == 3) && checked != nullptr);
                _bindings.registers.bind(step.operands[0].slot, checked->offset);
                _bindings.registers.bind(step.operands[1].slot, checked->relative);
                if (named == 3)
                {
                    Require(checked->pointer.has_value()); // made with the check
                    _bindings.registers.bind(step.operands[2].slot, checked->pointer);
                }
                return;
            }
            Require(step.count == 2 && step.operands[0].role == Role::Def
                    && (derivation == Derivation::GuardedIndex || derivation == Derivation::GuardedBase));
            auto const operand = static_cast<std::size_t>(std::to_underlying(step.operands[1].slot)
                                                          - std::to_underlying(Slot::Operand0));
            Require(operand < _inputs.guarded.size() && _inputs.guarded[operand].has_value());
            _bindings.registers.bind(step.operands[0].slot,
                                     derivation == Derivation::GuardedBase ? _inputs.guarded[operand]->base
                                                                           : _inputs.guarded[operand]->index);
        }

        /// @return 1 where a Derive step's last operand is the Immediate 3 that names operand 3's array,
        /// array.copy's source (StepInputs::sourceChecked, #541's L0), else 0.
        [[nodiscard]] static uint8_t namesSourceArray(Step const& step) noexcept
        {
            return step.count > 1 && step.operands[step.count - 1U].slot == Slot::Immediate
                           && std::cmp_equal(step.operands[step.count - 1U].value, SourceArrayOperand)
                       ? uint8_t { 1 }
                       : uint8_t { 0 };
        }

        /// The block's check of the array a Derive step names: operand 3's where its last operand names it
        /// (namesSourceArray()), else the instruction's object's.
        [[nodiscard]] CheckedObject const* checkedOf(Step const& step) const noexcept
        {
            return namesSourceArray(step) != 0 ? _inputs.sourceChecked : _inputs.checked;
        }

        /// The register a derivation of one Def names among those the selector passes (StepInputs): the
        /// heap's base and bound, a checked array's length and half-relative offset, a memory check's limit
        /// and its widened index; none for the derivations of other operands.
        [[nodiscard]] std::optional<machine::VirtualRegister> passedRegisterOf(Step const& step,
                                                                               Derivation derivation) const
        {
            switch (derivation)
            {
                case Derivation::BitTested: Require(_inputs.tested.has_value()); return _inputs.tested;
                case Derivation::HeapBase:
                case Derivation::HeapBound:
                    Require(_inputs.heap != nullptr);
                    return derivation == Derivation::HeapBase ? _inputs.heap->base : _inputs.heap->bound;
                case Derivation::ArrayLength:
                    Require(checkedOf(step) != nullptr && checkedOf(step)->length.has_value());
                    return checkedOf(step)->length;
                case Derivation::ArrayRelative:
                    Require(checkedOf(step) != nullptr);
                    return checkedOf(step)->relative;
                case Derivation::BoundLess: Require(_inputs.limit.has_value()); return _inputs.limit;
                case Derivation::WidenedIndex: Require(_inputs.widened.has_value()); return _inputs.widened;
                case Derivation::GuardedIndex:
                case Derivation::Reserved:
                case Derivation::SameAs:
                case Derivation::GuardedBase:
                case Derivation::HeapOf:
                case Derivation::CheckedObject:
                case Derivation::OperandRegister:
                case Derivation::TrapsStore:
                case Derivation::PollCallSite: break;
            }
            return std::nullopt;
        }

        /// A Bind step: the result as the guarded address of its base, its index and its offset, or the
        /// instruction's results as the registers of its other operands.
        void bind(Step const& step)
        {
            Require(step.count >= 1 && step.operands[0].slot == Slot::Result);
            if (step.count == 1)
                return; // noResult(): an instruction without one
            if (!bindsGuardedAddress(step))
            {
                Require(step.count - 1U <= MaxStepResults);
                for (auto const position: std::views::iota(std::size_t { 1 }, std::size_t { step.count }))
                    _bindings.results[position - 1] = registerOf(step.operands[position].slot, Role::Use);
                _bindings.resultCount = static_cast<uint8_t>(step.count - 1U);
                _bindings.registers.bind(Slot::Result, _bindings.results[0]);
                return;
            }
            auto const offset = step.operands[3].a;
            Require(offset < _inputs.immediates.size());
            _bindings.address = IndexedAddress { .base = registerOf(step.operands[1].slot, Role::Use),
                                                 .index = registerOf(step.operands[2].slot, Role::Use),
                                                 .offset = _inputs.immediates[offset] };
        }

        Writer const& _writer;
        StepInputs const& _inputs;
        StepBindings& _bindings; ///< What the steps left: emitSteps()'s result, written in place.
        std::array<MachineOperand, machine::MaxStepOperands> _operands {};
        uint64_t _bits =
            32; ///< The width of its operands (else its result), which an immediate's transform reads.
    };
} // namespace

TableForms tableFormsOf(FormTable table,
                        std::span<uint64_t const> immediates,
                        intermediate::Type value,
                        machine::Facts facts) noexcept
{
    // A branch test's forms are the selector's, of the instructions it folds (#541's L1).
    ISOLINE_PRECONDITION(table != FormTable::BitTestBranch && table != FormTable::ZeroTestBranch);
    // A global's value at its own width in word 0 of its cell (a Ref's row takes neither form).
    if (table == FormTable::GlobalLoad)
        return { .form = valueFormOf(value).load };
    if (table == FormTable::GlobalStore)
        return { .form = valueFormOf(value).store };
    if (table == FormTable::VectorLoad)
    {
        ISOLINE_PRECONDITION(immediates.size() > 2 && immediates[2] < VectorLoadFormTable.size());
        auto const& row = VectorLoadFormTable[static_cast<std::size_t>(immediates[2])];
        return { .form = row.form, .alternate = row.extension };
    }
    if (table == FormTable::LaneLoad || table == FormTable::LaneStore)
    {
        // A lane of 1, 2, 4 or 8 bytes.
        ISOLINE_PRECONDITION(immediates.size() > 1 && std::has_single_bit(immediates[1])
                             && immediates[1] <= 8);
        auto const at = static_cast<std::size_t>(std::countr_zero(immediates[1]));
        return { .form = table == FormTable::LaneLoad ? LaneLoadForms[at] : LaneStoreForms[at] };
    }
    if (table == FormTable::FieldLoad || table == FormTable::FieldStore)
    {
        // A displacement past an unscaled access's reach that a scaled one reaches (a multiple of the size,
        // at most 4095 of it) is the scaled form's; any other the unscaled form's, added to the pointer first
        // where neither reaches it.
        ISOLINE_PRECONDITION(immediates.size() > 1 && std::has_single_bit(immediates[1])
                             && immediates[1] <= 16);
        constexpr auto UnscaledHighest = uint64_t { 255 };
        constexpr auto ScaledUnits = uint64_t { 4095 };
        auto const displacement = immediates[0];
        auto const size = static_cast<uint8_t>(immediates[1]);
        auto const column =
            displacement > UnscaledHighest && displacement % size == 0 && displacement / size <= ScaledUnits
                ? AccessForm::Scaled
                : AccessForm::Unscaled;
        // A Ref is its word, an I64's.
        auto const wordOf = [](intermediate::Type type) {
            return type == intermediate::Type::Ref ? intermediate::Type::I64 : type;
        };
        if (table == FormTable::FieldStore)
            return { .form = mnemonicOf(storeFormOf(wordOf(value), size), column) };
        ISOLINE_PRECONDITION(immediates.size() > 3);
        auto const loaded = static_cast<intermediate::Type>(immediates[3]);
        if (loaded == intermediate::Type::V128)
            return { .form = column == AccessForm::Scaled ? Mnemonic::LdrQ : Mnemonic::LdurQ };
        // A full-width field, a float's among them, has nothing to extend.
        auto const type = wordOf(loaded);
        auto const extension = size == intermediate::typeRow(type).bytes
                                   ? intermediate::Extension::Zero
                                   : static_cast<intermediate::Extension>(immediates[2]);
        return { .form = mnemonicOf(loadFormOf(type, size, extension), column) };
    }
    if (table == FormTable::Load || table == FormTable::LoadRegisterOffset || table == FormTable::Store
        || table == FormTable::StoreRegisterOffset)
    {
        // A guard-page address at offset 0 is [base, index]; one of an offset a scaled access reaches
        // [sum, #offset] scaled; any other address unscaled.
        auto const column = [&] {
            if (table == FormTable::LoadRegisterOffset || table == FormTable::StoreRegisterOffset
                || facts.containsAll(
                    machine::Facts { machine::Fact::OperandGuarded, machine::Fact::GuardedOffsetIsZero }))
                return AccessForm::RegisterOffset;
            return facts.contains(machine::Fact::GuardedOffsetScaled) ? AccessForm::Scaled
                                                                      : AccessForm::Unscaled;
        }();
        ISOLINE_PRECONDITION(immediates.size() > 1);
        auto const size = static_cast<uint8_t>(immediates[1]);
        if (table == FormTable::Load || table == FormTable::LoadRegisterOffset)
        {
            ISOLINE_PRECONDITION(immediates.size() > 3);
            return { .form = mnemonicOf(loadFormOf(static_cast<intermediate::Type>(immediates[3]),
                                                   size,
                                                   static_cast<intermediate::Extension>(immediates[2])),
                                        column) };
        }
        return { .form = mnemonicOf(storeFormOf(value, size), column) };
    }
    ISOLINE_PRECONDITION(immediates.size() > 1);
    auto const& width = atomicWidthForms(immediates[1]);
    switch (table)
    {
        case FormTable::AtomicAcquireLoad: return { .form = width.acquireLoad };
        case FormTable::AtomicReleaseStore: return { .form = width.releaseStore };
        case FormTable::AtomicCompareAndSwap: return { .form = width.compareAndSwap };
        case FormTable::AtomicReadModifyWrite: {
            ISOLINE_PRECONDITION(immediates.size() > 2);
            auto const& row = atomicOperationForms(static_cast<binary::AtomicOperation>(immediates[2]));
            auto const isDoubleword = width.registers == OperandWidth::X64 ? 1U : 0U;
            return { .form = row.lse[static_cast<std::size_t>(std::countr_zero(immediates[1]))],
                     .alternate = row.lseTransform ? (*row.lseTransform)[isDoubleword] : Mnemonic::Brk };
        }
        case FormTable::GlobalLoad:
        case FormTable::GlobalStore:
        case FormTable::Load:
        case FormTable::Store:
        case FormTable::LoadRegisterOffset:
        case FormTable::StoreRegisterOffset:
        case FormTable::VectorLoad:
        case FormTable::LaneLoad:
        case FormTable::LaneStore:
        case FormTable::FieldLoad:
        case FormTable::FieldStore:
        case FormTable::BitTestBranch:
        case FormTable::ZeroTestBranch:
        case FormTable::None: break;
    }
    ISOLINE_INVARIANT(false); // a row of its own forms reads no table
    return {};
}

bool transformsItsOperand(binary::AtomicOperation operation) noexcept
{
    return atomicOperationForms(operation).lseTransform.has_value();
}

StepBindings emitSteps(Writer const& writer,
                       std::span<machine::Step const> steps,
                       machine::Facts facts,
                       StepInputs const& inputs)
{
    auto bindings = StepBindings {};
    auto emission = StepEmission { writer, inputs, bindings };
    // A Single row (machine::StepRowShape): its one plain instruction, without the loop's fact tests.
    if (machine::shapeOf(steps) == machine::StepRowShape::Single)
    {
        emission.emit(steps.front());
        return bindings;
    }
    for (auto const& step: steps)
        if (machine::appliesUnder(step, facts))
            emission.emit(step);
    return bindings;
}

} // namespace isoline::compiler::arm64
