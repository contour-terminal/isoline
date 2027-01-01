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
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Inline.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/CompiledSteps.hpp>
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
        ISOLINE_ALWAYS_INLINE void emit(Step const& step)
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
                } // uncovered(case-return-brace)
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
                case StepKind::Copy:              // uncovered(exhaustive-switch)
                case StepKind::ForEach:           // uncovered(exhaustive-switch)
                case StepKind::EndForEach: break; // uncovered(exhaustive-switch)
            }
            // No arm64 row has a Copy step yet (StepRows.hpp: appliesEveryStepOf()); emitSteps() runs a loop
            // by loop().
            Require(false);
        } // uncovered(exhaustive-switch)

        /// emit() of @p step, a step the interpreter reads at run time: one copy of what emit() inlines,
        /// which the interpreter's walk and its loops call, apart from the compiled rows' copies of their
        /// steps.
        void interpret(Step const& step);

        /// emit() of the Instruction or Pseudo step @p Source's step @p Position, no spread among its
        /// operands, compiled: its operands a fold of constants, the operand array as long as they are
        /// (#541's stage 7).
        template <machine::StepSource Source, std::size_t Position>
        ISOLINE_ALWAYS_INLINE void emitCompiled()
        {
            constexpr auto const& Current = Source::steps()[Position];
            auto const operands = compiledOperands<Source, Position>(
                std::make_index_sequence<std::size_t { Current.count }> {});
            if constexpr (Current.kind == StepKind::Pseudo)
                _writer.emit(static_cast<Pseudo>(Current.form), std::span<MachineOperand const> { operands });
            else
                _writer.emit(machine::resolveRowForm(Current.form, _inputs.form, _inputs.alternate),
                             std::span<MachineOperand const> { operands });
        }

        /// Runs the ForEach @p step over @p body, its steps up to its EndForEach, once per element of its
        /// spread
        /// (#541's E15): the steps that apply under @p facts and the element's.
        void loop(Step const& step, std::span<Step const> body, machine::Facts facts)
        {
            Require(machine::iteratesOverSpread(step) && step.count == 1); // no arm64 row carries a register
            auto const rule = machine::spreadRuleOf(step.operands[0]);
            auto& elements = elementsOf(rule);
            for (auto& element: std::span { elements }.subspan(step.operands[0].a))
            {
                _element = &element;
                auto const held = facts.unitedWith(factsOf(element, rule));
                for (auto const& inner: body)
                {
                    // A temporary of the body is the iteration's own.
                    if (machine::appliesUnder(inner, held))
                        interpret(inner);
                }
                for (auto const slot: { Slot::General0, Slot::General1, Slot::General2, Slot::General3 })
                    _bindings.registers.unbind(slot);
            }
            _element = nullptr;
        }

      private:
        /// @return The machine operands of the operands @p Index of @p Source's step @p Position, in order,
        ///         each a constant (operandOf()).
        template <machine::StepSource Source, std::size_t Position, std::size_t... Index>
        ISOLINE_ALWAYS_INLINE std::array<MachineOperand, sizeof...(Index)> compiledOperands(
            std::index_sequence<Index...> /*operands*/)
        {
            // A braced list: its elements made in order, as operandsOf() makes them.
            return { operandOf(Source::steps()[Position].operands[Index])... };
        }

        /// @return Whether one of @p step's operands spreads (machine::isSpread()).
        [[nodiscard]] static bool spreads(Step const& step) noexcept
        {
            return std::ranges::any_of(std::span { step.operands }.first(step.count), machine::isSpread);
        }

        /// The call's or return's arguments or results, which a ForEach over @p rule visits.
        [[nodiscard]] std::pmr::vector<SpreadElement>& elementsOf(machine::SpreadRule rule) const
        {
            Require(_inputs.call != nullptr); // the selector makes the lists of a row that names them
            if (rule == machine::SpreadRule::Results)
                return _inputs.call->results;
            if (rule == machine::SpreadRule::Payload)
                return _inputs.call->payload;
            Require(rule == machine::SpreadRule::WasmArguments || rule == machine::SpreadRule::StubArguments);
            return _inputs.call->arguments;
        }

        /// The iteration facts of @p element: in a register or on the stack, a scalar float's or a v128's,
        /// and how far its slot lies.
        [[nodiscard]] static machine::Facts factsOf(SpreadElement const& element,
                                                    machine::SpreadRule rule) noexcept
        {
            // An access scales its 12-bit offset by a word's bytes; two adds' immediates reach 24 bits.
            constexpr auto AccessReach = uint32_t { 4095 } * 8;
            constexpr auto AddressReach = (uint32_t { 1 } << 24) - 1;
            auto facts = machine::Facts {};
            if (element.type == intermediate::Type::V128)
                facts = facts.with(machine::Fact::IsVector);
            else if (machine::registerClassOf(element.type) == machine::RegisterClass::Float)
                facts = facts.with(machine::Fact::IsFloat);
            if (element.type == intermediate::Type::Ref)
                facts = facts.with(machine::Fact::IsReference);
            if (rule == machine::SpreadRule::Payload)
            {
                // Both words of a cell within 4 KiB of the cells' base, or its address made of a constant.
                constexpr auto CellReach = uint32_t { 4096 } - static_cast<uint32_t>(CellBytes);
                if (element.type == intermediate::Type::I32 || element.type == intermediate::Type::F32)
                    facts = facts.with(machine::Fact::IsNarrow);
                facts = facts.with(machine::Fact::OnStack);
                return element.stackOffset > CellReach ? facts.with(machine::Fact::LocationPastReach) : facts;
            }
            if (element.position)
                return facts.with(machine::Fact::InRegister);
            facts = facts.with(machine::Fact::OnStack);
            if (element.stackOffset > AccessReach)
                facts = facts.with(machine::Fact::LocationPastReach);
            if (element.stackOffset > AddressReach)
                facts = facts.with(machine::Fact::LocationPastAddress);
            return facts;
        }

        /// The register of @p element, created where a call's result has none yet.
        [[nodiscard]] VirtualRegister registerOf(SpreadElement& element) const
        {
            if (!element.reg)
                element.reg = _writer.create(machine::registerClassOf(element.type),
                                             machine::valueWidthOf(element.type));
            return *element.reg;
        }

        /// How many elements the instruction's list of @p rule has: its edges, or a call's arguments,
        /// results, types or stack arguments' bytes (one element where it has any).
        [[nodiscard]] std::size_t spreadSizeOf(machine::SpreadRule rule) const
        {
            if (rule == machine::SpreadRule::Edges)
                return _inputs.edges.size();
            Require(_inputs.call != nullptr);
            if (rule == machine::SpreadRule::StackBytes)
                return _inputs.call->stackBytes != 0 ? 1 : 0;
            if (rule == machine::SpreadRule::TailRelease)
                return _inputs.call->calleeCost ? 3 : 2;
            if (rule == machine::SpreadRule::TrailingTypes)
                return _inputs.call->arguments.size() + _inputs.call->results.size();
            return elementsOf(rule).size();
        }

        /// How many operands @p rule's list spreads into: one per element, but one per register position of
        /// its layout for a call's arguments, with the result area's pointer after them, and its results.
        [[nodiscard]] std::size_t positionsOf(machine::SpreadRule rule) const
        {
            switch (rule)
            {
                case machine::SpreadRule::WasmArguments:
                case machine::SpreadRule::StubArguments:
                    Require(_inputs.call != nullptr);
                    return _inputs.call->argumentPositions + (_inputs.call->hasPointerPosition ? 1U : 0U);
                case machine::SpreadRule::Results:
                    Require(_inputs.call != nullptr);
                    return _inputs.call->resultPositions;
                default: return spreadSizeOf(rule);
            }
        }

        /// Appends the operands @p operand, a spread, stands for to @p operands.
        void appendSpread(StepOperand const& operand, std::pmr::vector<MachineOperand>& operands) const
        {
            auto const rule = machine::spreadRuleOf(operand);
            auto const immediate = [](int64_t value) {
                return MachineOperand { machine::Immediate { .value = value } };
            };
            switch (rule)
            {
                case machine::SpreadRule::Edges:
                    for (auto const edge: _inputs.edges.subspan(operand.a))
                        operands.emplace_back(machine::LabelOperand { .block = edge });
                    return;
                case machine::SpreadRule::StackBytes:
                    if (_inputs.call->stackBytes != 0)
                        operands.push_back(immediate(_inputs.call->stackBytes));
                    return;
                case machine::SpreadRule::TailRelease:
                    operands.push_back(immediate(_inputs.call->pendingRelease));
                    if (_inputs.call->calleeCost)
                        operands.push_back(immediate(static_cast<int64_t>(*_inputs.call->calleeCost)));
                    // LoadTailCountdown loaded it where the selector had none.
                    Require(_inputs.call->pendingRelease == NoPendingRelease || _inputs.call->countdown);
                    operands.push_back(_inputs.call->countdown ? _writer.use(*_inputs.call->countdown)
                                                               : immediate(0));
                    return;
                case machine::SpreadRule::TrailingTypes:
                    for (auto const* list: { &_inputs.call->arguments, &_inputs.call->results })
                        for (auto const& element: *list)
                            operands.push_back(immediate(std::to_underlying(element.type)));
                    return;
                default: break;
            }
            // Each passed in a register at its position, in the elements' order, which the registers'
            // creation is.
            auto const isResults = rule == machine::SpreadRule::Results;
            auto const first = operands.size();
            operands.resize(first + positionsOf(rule), immediate(0));
            for (auto& element: elementsOf(rule))
                if (element.position)
                {
                    auto const isDefined = !element.reg.has_value();
                    auto const reg = registerOf(element);
                    Require(isResults || !isDefined); // an argument has its register
                    operands[first + *element.position] = isDefined ? _writer.def(reg) : _writer.use(reg);
                }
            if (!isResults && _inputs.call->resultArea)
            {
                Require(_inputs.call->hasPointerPosition); // the layout has x8's position
                operands[first + _inputs.call->argumentPositions] = _writer.use(*_inputs.call->resultArea);
            }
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
                case machine::SlotKind::Result:       // uncovered(exhaustive-switch)
                case machine::SlotKind::Operand:      // uncovered(exhaustive-switch)
                case machine::SlotKind::Entry:        // uncovered(exhaustive-switch)
                case machine::SlotKind::Value: break; // uncovered(exhaustive-switch)
            }
            Require(false);
            return _writer.create(machine::RegisterClass::General); // uncovered(exhaustive-switch)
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

        ISOLINE_ALWAYS_INLINE [[nodiscard]] MachineOperand operandOf(StepOperand const& operand)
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
                                                         static_cast<machine::Convention>(operand.value),
                                                     .scope = _inputs.call != nullptr
                                                                  ? _inputs.call->clobbers
                                                                  : machine::ClobberScope::Unpreserved };
                case Slot::Physical:
                    return machine::RegisterOperand { .name = machine::RegisterName::of(physical(
                                                          static_cast<GeneralRegister>(operand.value))),
                                                      .role = operandRoleOf(operand.role) };
                case Slot::IterationOperand: {
                    Require(_element != nullptr); // isWellFormed(): only inside a ForEach
                    auto const element = registerOf(*_element);
                    return operand.role == Role::Def ? _writer.def(element) : _writer.use(element);
                }
                case Slot::IterationLocation:
                    Require(_element != nullptr);
                    return machine::Immediate {
                        .value = transformedImmediate(
                            static_cast<ImmediateTransform>(operand.b), _element->stackOffset, 64)
                    };
                case Slot::SpreadCount: {
                    auto const size = spreadSizeOf(machine::spreadRuleOf(operand));
                    Require(operand.a <= size);
                    return machine::Immediate { .value = static_cast<int64_t>(size - operand.a) };
                }
                // No arm64 row names one yet.
                case Slot::None: Require(false); return {}; // uncovered(step-form-no-row-uses)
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
        /// stateAt(), contextSlotAt()); [base, index] (indexedAt(), indexedAtWord()); or [base,
        /// #displacement], a constant (memoryAtOffset()), an immediate of the instruction (memoryAt()) or a
        /// selector's value of it (memoryAtSelected()). A fault site (faultSite()) names the memory the
        /// instruction's immediate 0 does and the block's countdown (Writer::trapCountdownName()), as a
        /// guard-page access's.
        [[nodiscard]] MachineOperand memoryOf(StepOperand const& operand)
        {
            if ((operand.value & (PinnedContextMemory | PinnedStateMemory)) != 0)
            {
                auto const pinned = (operand.value & PinnedStateMemory) != 0 ? ExecutionStateRegister
                                                                             : InstanceContextRegister;
                auto const displacement = (operand.value & DisplacementFromImmediate) != 0
                                              ? displacementOf(operand)
                                              : int64_t { operand.value & PinnedDisplacementMask };
                return machine::MemoryOperand { .base = machine::RegisterName::of(physical(pinned)),
                                                .displacement = displacement };
            }
            if (static_cast<Slot>(operand.b) == Slot::IterationLocation)
            {
                // The iteration's element's slot, from the stack pointer or a base of its own (#541's L4).
                Require(_element != nullptr);
                auto const at =
                    static_cast<int64_t>(_element->stackOffset) + static_cast<int64_t>(operand.value);
                if (static_cast<Slot>(operand.a) != Slot::None)
                    return _writer.at(registerOf(static_cast<Slot>(operand.a), Role::Use), at);
                return machine::MemoryOperand { .base = machine::RegisterName::of(
                                                    physical(GeneralRegister::StackPointer)),
                                                .displacement = at };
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

        /// operandOf() of @p operand, read at run time: one copy, for the spread operands' lists.
        [[nodiscard]] MachineOperand interpretedOperandOf(StepOperand const& operand);

        /// The machine operands of @p step's operands from @p first on.
        ISOLINE_ALWAYS_INLINE [[nodiscard]] std::span<MachineOperand const> operandsOf(Step const& step,
                                                                                       std::size_t first)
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
            if (derivation == Derivation::CallSite)
            {
                Require(step.count == 0 && _inputs.providers != nullptr && _inputs.call != nullptr);
                _inputs.providers->addCallSite(_inputs.call->outgoingBytes);
                return;
            }
            if (derivation == Derivation::DiscardedSite)
            {
                Require(step.count == 0 && _inputs.providers != nullptr);
                _inputs.providers->addDiscardedSite();
                return;
            }
            if (derivation == Derivation::StubWord)
            {
                Require(step.count == 1 && _inputs.call != nullptr && _inputs.call->arguments.size() == 1);
                _inputs.call->arguments[0].reg = registerOf(step.operands[0].slot, Role::Use);
                return;
            }
            if (derivation == Derivation::ExceptionEdges)
            {
                Require(step.count == 0 && _inputs.providers != nullptr);
                _inputs.providers->setExceptionEdges();
                return;
            }
            if (derivation == Derivation::ElementReserved)
            {
                Require(step.count == 0 && _element != nullptr);
                std::ignore = registerOf(*_element);
                return;
            }
            if (derivation == Derivation::StubResult)
            {
                Require(step.count == 2 && _inputs.call != nullptr && _inputs.call->results.size() == 2);
                for (auto const position: { std::size_t { 0 }, std::size_t { 1 } })
                    _bindings.registers.bind(step.operands[position].slot,
                                             registerOf(_inputs.call->results[position]));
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
                case Derivation::CallRow:
                    Require(_inputs.call != nullptr && _inputs.call->row.has_value());
                    return _inputs.call->row;
                case Derivation::CallContext:
                    Require(_inputs.call != nullptr && _inputs.call->context.has_value());
                    return _inputs.call->context;
                case Derivation::ReturnArea:
                    // The caller passed its area where the results need one.
                    Require(_inputs.call != nullptr && _inputs.call->returnArea.has_value());
                    return _inputs.call->returnArea;
                case Derivation::GuardedIndex:
                case Derivation::Reserved:
                case Derivation::SameAs:
                case Derivation::GuardedBase:
                case Derivation::HeapOf:
                case Derivation::CheckedObject:
                case Derivation::OperandRegister:
                case Derivation::TrapsStore:
                case Derivation::ElementReserved:
                case Derivation::StubResult:
                case Derivation::CallSite:
                case Derivation::DiscardedSite:
                case Derivation::StubWord:
                case Derivation::ExceptionEdges:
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
                return; // resultInNoRegister(): bound to no register of its own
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
        SpreadElement* _element =
            nullptr; ///< The element of the ForEach iteration that runs, in a loop's body.
        std::array<MachineOperand, machine::MaxStepOperands> _operands {};
        uint64_t _bits =
            32; ///< The width of its operands (else its result), which an immediate's transform reads.
    };

    void StepEmission::interpret(Step const& step)
    {
        emit(step);
    }

    MachineOperand StepEmission::interpretedOperandOf(StepOperand const& operand)
    {
        return operandOf(operand);
    }

    /// Emits the step at @p Position of @p Source where it applies under @p facts, as emitSteps() does: a
    /// constant of the instantiation, so that its kind, its facts and its operands fold (#541's stage 7).
    template <machine::StepSource Source, std::size_t Position>
    ISOLINE_ALWAYS_INLINE inline void emitCompiledStep(StepEmission& emission, machine::Facts facts)
    {
        constexpr auto const& Current = Source::steps()[Position];
        if constexpr (Current.kind == StepKind::ForEach)
            emission.loop(Current, machine::forEachBodyOf(Source::steps(), Position), facts);
        else
        {
            if constexpr (!Current.when.empty() || !Current.unless.empty())
            {
                if (!machine::appliesUnder(Current, facts))
                    return;
            }
            if constexpr (machine::emitsItsOperands(Current))
                emission.template emitCompiled<Source, Position>();
            else
                emission.emit(Current);
        }
    }

    /// Emits the steps of @p Source at machine::WalkedStepsOf's positions @p Index.
    template <machine::StepSource Source, std::size_t... Index>
    ISOLINE_ALWAYS_INLINE inline void emitCompiledSteps(StepEmission& emission,
                                                        machine::Facts facts,
                                                        std::index_sequence<Index...> /*positions*/)
    {
        (emitCompiledStep<Source, machine::WalkedStepsOf<Source>[Index]>(emission, facts), ...);
    }

    /// The steps of @p Source emitted as emitSteps() emits them, compiled: each step a constant of the
    /// instantiation. Its emission is set up by emitStepRow(), once for every row.
    template <machine::StepSource Source>
    void compiledSteps(StepEmission& emission, machine::Facts facts)
    {
        emitCompiledSteps<Source>(
            emission, facts, std::make_index_sequence<machine::WalkedStepsOf<Source>.size()> {});
    }

    /// The steps of StepRowTable's row @p Row, a source of a compiled row: the table's, which the selector
    /// reads too, so that a step a compiled row passes on by reference is the table's, not a copy's.
    template <std::size_t Row>
    struct TableRowSource
    {
        /// @return The row's steps.
        [[nodiscard]] static constexpr std::span<Step const> steps() noexcept
        {
            return StepRowTable[Row].used();
        }
    };

    /// The steps of the comparison row StepRowTable[@p Row] that set its flags, all but its cset
    /// (comparisonFlagSteps()), a source of a compiled row.
    template <std::size_t Row>
    struct FlagStepSource
    {
        /// @return The row's steps but its last.
        [[nodiscard]] static constexpr std::span<Step const> steps() noexcept
        {
            return comparisonFlagSteps(static_cast<StepRowId>(Row));
        }
    };

    /// A row's compiled steps (compiledSteps()).
    using CompiledStepRow = void (*)(StepEmission&, machine::Facts);

    /// The compiled steps of the row @p Row, all of them (StepRowPart::Whole) and, where it is a comparison
    /// (comparisonConditionOf()), its flag steps (ComparisonFlags); none for another row's flags.
    template <std::size_t Row>
    [[nodiscard]] consteval std::array<CompiledStepRow, 2> compiledRowOf() noexcept
    {
        if constexpr (comparisonConditionOf(static_cast<StepRowId>(Row)).has_value())
            return { &compiledSteps<TableRowSource<Row>>, &compiledSteps<FlagStepSource<Row>> };
        else
            return { &compiledSteps<TableRowSource<Row>>, nullptr };
    }

    /// Every row's compiled steps, at the index of its StepRowId, by StepRowPart.
    constexpr auto CompiledStepRows = std::to_array<std::array<CompiledStepRow, 2>>({
#define ISOLINE_ARM64_STEP_ROW(name, ...) compiledRowOf<std::to_underlying(StepRowId::name)>(),
#include <isoline/compiler/arm64/StepRows.def>
#undef ISOLINE_ARM64_STEP_ROW
    });

    static_assert(CompiledStepRows.size() == StepRowTable.size(), "every row has its compiled steps");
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
        } // uncovered(case-return-brace)
        case FormTable::GlobalLoad:          // uncovered(exhaustive-switch)
        case FormTable::GlobalStore:         // uncovered(exhaustive-switch)
        case FormTable::Load:                // uncovered(exhaustive-switch)
        case FormTable::Store:               // uncovered(exhaustive-switch)
        case FormTable::LoadRegisterOffset:  // uncovered(exhaustive-switch)
        case FormTable::StoreRegisterOffset: // uncovered(exhaustive-switch)
        case FormTable::VectorLoad:          // uncovered(exhaustive-switch)
        case FormTable::LaneLoad:            // uncovered(exhaustive-switch)
        case FormTable::LaneStore:           // uncovered(exhaustive-switch)
        case FormTable::FieldLoad:           // uncovered(exhaustive-switch)
        case FormTable::FieldStore:          // uncovered(exhaustive-switch)
        case FormTable::BitTestBranch:       // uncovered(exhaustive-switch)
        case FormTable::ZeroTestBranch:      // uncovered(exhaustive-switch)
        case FormTable::None: break;         // uncovered(exhaustive-switch)
    }
    ISOLINE_INVARIANT(false); // uncovered(exhaustive-switch): a row of its own forms reads no table
    return {};                // uncovered(exhaustive-switch)
}

bool transformsItsOperand(binary::AtomicOperation operation) noexcept
{
    return atomicOperationForms(operation).lseTransform.has_value();
}

StepBindings emitStepRow(
    Writer const& writer, StepRowId row, StepRowPart part, machine::Facts facts, StepInputs const& inputs)
{
    auto const compiled = CompiledStepRows[std::to_underlying(row)][std::to_underlying(part)];
    Require(compiled != nullptr); // ComparisonFlags of a comparison row only
    auto bindings = StepBindings {};
    auto emission = StepEmission { writer, inputs, bindings };
    compiled(emission, facts);
    return bindings;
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
        emission.interpret(steps.front());
        return bindings;
    }
    auto rest = steps;
    while (!rest.empty())
    {
        auto const& step = rest.front();
        rest = rest.subspan(1);
        if (step.kind == machine::StepKind::ForEach)
        {
            // isWellFormed(): an EndForEach closes the body.
            auto const end = std::ranges::find(rest, machine::StepKind::EndForEach, &machine::Step::kind);
            auto const body = rest.first(static_cast<std::size_t>(end - rest.begin()));
            emission.loop(step, body, facts);
            rest = rest.subspan(body.size() + 1);
            continue;
        }
        if (machine::appliesUnder(step, facts))
            emission.interpret(step);
    }
    return bindings;
}

} // namespace isoline::compiler::arm64
