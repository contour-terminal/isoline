// SPDX-License-Identifier: Apache-2.0
// x86-64's generated routines: the module's entry trampoline with its trap exit, the entry adapters, the
// typed entries and the typed leaf host adapters (P5 Decisions "Calling conventions are rows" and "Traps
// never skip a C++ frame"). Each is a row of Routines.def (#541's Task L8): this file computes only the
// values its row reads from the convention rows (the saves the host convention's row preserves, what
// assignCall() places under the internal one, the frames' sizes and slots) and emits the row through its
// trait, so that a new host ABI is a row, not new code here.

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/TypedEntry.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/HostBoundary.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/registerallocation/ParallelMoves.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Routines.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/TypedHostFrame.hpp>
#include <isoline/runtime/TypedHostFunction.hpp>

namespace isoline::compiler::x86_64
{

namespace
{
    using intermediate::Type;
    using machine::MachineOperand;
    using machine::PhysicalRegister;
    using machine::RegisterClass;

    /// Where the trampoline puts each of EntryTrampoline's parameters, in their order: the execution state
    /// and the instance context in their pinned registers, the adapter in rax (called at once), the function
    /// in r11 and the cells in r10 (the adapter's two inputs). None is an argument register of either host
    /// convention, so the moves cannot overwrite a parameter not yet read.
    constexpr auto EntryParameterTargets =
        std::to_array<Gpr>({ Gpr::R15, Gpr::R14, Gpr::Rax, Gpr::R11, Gpr::R10 });

    /// The register the adapter finds the RawValue cells in (EntryParameterTargets' fifth; the function's
    /// code in the fourth, r11, which Routines.def's EntryAdapter row names).
    constexpr auto AdapterValues = Gpr::R10;

    /// A RawValue cell's bytes, and a word's.
    constexpr auto CellBytes = static_cast<int64_t>(sizeof(runtime::RawValue));
    constexpr auto WordBytes = int64_t { 8 };

    /// The bytes an XMM register's save takes, whole: Microsoft x64 preserves all 128 bits of xmm6–15.
    constexpr auto FloatSaveBytes = int64_t { 16 };

    /// The stack's alignment at every call.
    constexpr auto Alignment = static_cast<int64_t>(X64StackRule.alignment);

    /// The saved shadow-stack pointer's slot: the frame's lowest word, at entryStackPointer.
    constexpr auto SlotBytes = static_cast<int64_t>(machine::SavedShadowStackPointerBytes);
    static_assert(machine::SavedShadowStackPointerOffset == 0,
                  "the trampoline keeps the saved shadow-stack pointer in its frame's lowest word");

    [[nodiscard]] constexpr MachineOperand gpr(Gpr reg) noexcept
    {
        return physicalOperand(reg);
    }

    [[nodiscard]] constexpr MachineOperand xmm(Xmm reg) noexcept
    {
        return physicalOperand(reg);
    }

    [[nodiscard]] constexpr MachineOperand operandOf(PhysicalRegister reg) noexcept
    {
        return machine::RegisterOperand { .name = machine::RegisterName::of(reg),
                                          .role = machine::OperandRole::Use };
    }

    [[nodiscard]] constexpr int64_t roundUp(int64_t bytes) noexcept
    {
        return (bytes + Alignment - 1) / Alignment * Alignment;
    }

    /// What the trampoline saves of the host's registers, from its convention row: every General register
    /// it preserves but rbp (pushed first, as the frame pointer), in register order; and every Float one.
    struct HostSaves
    {
        std::pmr::vector<Gpr> general;
        std::pmr::vector<Xmm> floats;

        /// Where the Float saves start above rsp: past the saved shadow-stack pointer's slot at rsp itself,
        /// on the 16-byte boundary movaps needs.
        [[nodiscard]] int64_t floatSavesOffset() const noexcept
        {
            return floats.empty() ? SlotBytes : roundUp(SlotBytes);
        }

        /// The bytes below the pushes: the shadow-stack slot, the Float saves, then what keeps rsp 16-aligned
        /// at the adapter's call (the call into the trampoline pushed 8 bytes, rbp 8 more, each General save
        /// 8).
        [[nodiscard]] int64_t floatAreaBytes() const noexcept
        {
            auto const pushed = WordBytes * static_cast<int64_t>(general.size());
            return roundUp(pushed + floatSavesOffset()
                           + (FloatSaveBytes * static_cast<int64_t>(floats.size())))
                   - pushed;
        }

        /// The XMM save of the @p index th Float register: its offset above rsp.
        [[nodiscard]] int64_t floatSaveOffset(std::size_t index) const noexcept
        {
            return floatSavesOffset() + (FloatSaveBytes * static_cast<int64_t>(index));
        }
    };

    [[nodiscard]] HostSaves hostSavesOf(machine::ConventionRow const& host, std::pmr::memory_resource& memory)
    {
        auto saves = HostSaves { .general = std::pmr::vector<Gpr> { &memory },
                                 .floats = std::pmr::vector<Xmm> { &memory } };
        for (auto const number: std::views::iota(std::size_t { 0 }, RegistersPerFile))
        {
            auto const general = static_cast<Gpr>(number);
            if (general != Gpr::Rbp && host.calleeSaved.contains(physical(general)))
                saves.general.push_back(general);
            auto const floating = static_cast<Xmm>(number);
            if (host.calleeSaved.contains(physical(floating)))
                saves.floats.push_back(floating);
        }
        return saves;
    }

    /// Where an entry adapter keeps what it passes and receives, from rsp up: the stack arguments, the result
    /// area, the cells' address, the function's code.
    struct AdapterLayout
    {
        machine::CallAssignment assignment; ///< The internal convention's placement of the type.
        std::pmr::vector<Type> parameters;  ///< The parameters' types.
        std::pmr::vector<Type> results;     ///< The results' types.
        int64_t resultArea = 0;             ///< Where the result area begins: past the stack arguments.
        int64_t valuesSlot = 0;             ///< The cells' address's slot.
        int64_t functionSlot = 0;           ///< The function's code's slot.
        int64_t frameBytes = 0;             ///< The whole frame, aligned.

        /// The stack arguments and the result area, aligned: what the frame takes beyond its two slots.
        [[nodiscard]] int64_t areaBytes() const noexcept { return roundUp(resultArea + resultBytes()); }

        /// The result area's bytes.
        [[nodiscard]] int64_t resultBytes() const noexcept
        {
            return static_cast<int64_t>(assignment.results.memoryBytes);
        }
    };

    [[nodiscard]] AdapterLayout adapterLayoutOf(binary::FuncType const& type,
                                                std::pmr::memory_resource& memory)
    {
        auto parameters = std::pmr::vector<Type> { &memory };
        for (auto const& parameter: type.params)
            parameters.push_back(typeOf(parameter));
        auto results = std::pmr::vector<Type> { &memory };
        for (auto const& result: type.results)
            results.push_back(typeOf(result));
        auto assignment = machine::assignCall(WasmInternalConvention, parameters, results, memory);
        auto const resultArea = static_cast<int64_t>(assignment.arguments.memoryBytes);
        auto const valuesSlot = resultArea + static_cast<int64_t>(assignment.results.memoryBytes);
        auto const functionSlot = valuesSlot + WordBytes;
        return AdapterLayout { .assignment = std::move(assignment),
                               .parameters = std::move(parameters),
                               .results = std::move(results),
                               .resultArea = resultArea,
                               .valuesSlot = valuesSlot,
                               .functionSlot = functionSlot,
                               .frameBytes = roundUp(functionSlot + WordBytes) };
    }

    /// One element of a list a routine's row iterates (machine::ExpansionIteration): each part a step names
    /// of it (RoutineElement), the facts that select its steps and its type's forms (RoutineForm), computed
    /// by the routine's C++.
    struct ElementRow
    {
        std::array<MachineOperand, RoutineElementCount> parts {}; ///< Each part, at its index.
        machine::ExpansionFacts facts {};                         ///< Its facts (ExpansionFact::Element…).
        std::array<Mnemonic, RoutineFormCount> forms {};          ///< Each form of its type, at its index.

        /// Sets the part @p which to @p operand.
        void set(RoutineElement which, MachineOperand operand) { parts[std::to_underlying(which)] = operand; }

        /// Sets the form @p which to @p mnemonic.
        void set(RoutineForm which, Mnemonic mnemonic) { forms[std::to_underlying(which)] = mnemonic; }

        /// Adds @p fact to its facts.
        void add(machine::ExpansionFact fact) { facts = facts.with(fact); }
    };

    /// The lists a routine's row iterates, each computed by its C++: the frame's General and Float saves, the
    /// signature's parameters and result cells.
    struct RoutineLists
    {
        std::pmr::vector<ElementRow> saved;       ///< ExpansionIteration::SavedRegisters.
        std::pmr::vector<ElementRow> savedFloats; ///< ExpansionIteration::SavedFloatRegisters.
        std::pmr::vector<ElementRow> parameters;  ///< ExpansionIteration::Parameters.
        std::pmr::vector<ElementRow> results;     ///< ExpansionIteration::ResultCells.
        std::pmr::vector<ElementRow> moves;       ///< ExpansionIteration::RegisterMoves.

        /// Empty lists in @p memory.
        explicit RoutineLists(std::pmr::memory_resource& memory):
            saved { &memory },
            savedFloats { &memory },
            parameters { &memory },
            results { &memory },
            moves { &memory }
        {
        }

        /// @return The list @p iteration names.
        [[nodiscard]] std::span<ElementRow const> of(machine::ExpansionIteration iteration) const noexcept
        {
            switch (iteration)
            {
                case machine::ExpansionIteration::SavedRegisters: return saved;
                case machine::ExpansionIteration::SavedFloatRegisters: return savedFloats;
                case machine::ExpansionIteration::Parameters: return parameters;
                case machine::ExpansionIteration::ResultCells: return results;
                case machine::ExpansionIteration::RegisterMoves: return moves;
                default: break; // uncovered(frame-operand-of-no-row)
            }
            // No routine row iterates another list.
            ISOLINE_INVARIANT(false); // uncovered(frame-operand-of-no-row)
            return {};                // uncovered(frame-operand-of-no-row)
        }
    };

    /// The values a routine's row reads (RoutineValue), at their indices.
    class RoutineValues
    {
      public:
        /// Sets @p which to @p operand.
        void set(RoutineValue which, MachineOperand operand) { _values[std::to_underlying(which)] = operand; }

        /// @return Every value, at its index.
        [[nodiscard]] std::span<MachineOperand const> all() const noexcept { return _values; }

      private:
        std::array<MachineOperand, RoutineValueCount> _values {};
    };

    /// How a host adapter calls a runtime stub (its rows' ExpansionStepKind::StubCall): from an rsp a
    /// multiple of 16, under the host convention, with the state, the context and the step's operand, if any;
    /// the stub's status in eax.
    class HostStubCall
    {
      public:
        /// The stub calls of a host adapter emitted into @p assembler under @p host.
        HostStubCall(Assembler& assembler, machine::ConventionRow const& host) noexcept:
            _assembler { &assembler }, _host { &host }
        {
        }

        /// Calls the stub @p stub (a RuntimeStub) with @p operands: none, or one immediate.
        void operator()(uint16_t stub, std::span<MachineOperand const> operands) const
        {
            Require(operands.size() <= 1);
            auto memory = std::pmr::unsynchronized_pool_resource {};
            auto const types = std::pmr::vector<Type>(2 + operands.size(), Type::I64, &memory);
            auto const call = machine::assignCall(*_host, types, std::array { Type::I64, Type::I64 }, memory);
            auto const lead = call.resultPointer.has_value() ? std::size_t { 1 } : 0;
            auto const area = static_cast<int64_t>(call.arguments.memoryBytes);
            auto const bytes = roundUp(area + (lead != 0 ? 16 : 0));
            auto const registerOf = [&](std::size_t position) {
                return operandOf(std::get<PhysicalRegister>(call.arguments.locations[position]));
            };
            auto& assembler = *_assembler;
            assembler.emit(Mnemonic::Sub64RI, { gpr(Gpr::Rsp), immediate(bytes) });
            if (lead != 0)
                assembler.emit(Mnemonic::Lea64RM, { registerOf(0), at(Gpr::Rsp, area) });
            assembler.emit(Mnemonic::Mov64RR, { registerOf(lead), gpr(Gpr::R15) });
            assembler.emit(Mnemonic::Mov64RR, { registerOf(lead + 1), gpr(Gpr::R14) });
            if (!operands.empty())
                assembler.emit(Mnemonic::Mov64RI, { registerOf(lead + 2), operands[0] });
            assembler.emit(
                Mnemonic::Mov64RM,
                { gpr(Gpr::Rax),
                  at(Gpr::R15, static_cast<int64_t>(layoutOf(ExecutionStateField::Stubs).offset)) });
            assembler.emit(
                Mnemonic::Call64M,
                { at(Gpr::Rax, static_cast<int64_t>(stub) * static_cast<int64_t>(sizeof(void const*))) });
            if (lead != 0)
                assembler.emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(Gpr::Rsp, area) });
            assembler.emit(Mnemonic::Add64RI, { gpr(Gpr::Rsp), immediate(bytes) });
        }

      private:
        Assembler* _assembler;
        machine::ConventionRow const* _host;
    };

    /// The labels a routine's row may name (FunctionLabel::TrapExit, FunctionLabel::TrampolineReturn); none
    /// where it names none.
    struct RoutineLabels
    {
        std::optional<machine::CodeLabel> trapExit {};         ///< The module's trap exit.
        std::optional<machine::CodeLabel> trampolineReturn {}; ///< The trampoline's return sequence.
    };

    /// What a routine's row reads (machine/ExpansionInterpreter.hpp's trait): its values as its operands, its
    /// facts, its lists' elements by part with their facts and forms, the General registers, the execution
    /// state's register (r15), and the module's trap exit and the trampoline's return as function labels.
    class RoutineTrait
    {
      public:
        /// The trait of a routine of @p values, @p facts and @p lists, naming @p labels.
        /// Its stub calls through @p stubCall, where it makes any.
        RoutineTrait(RoutineValues const& values,
                     machine::ExpansionFacts facts,
                     RoutineLists const& lists,
                     RoutineLabels labels = {},
                     std::optional<HostStubCall> stubCall = std::nullopt) noexcept:
            _values { &values },
            _facts { facts },
            _lists { &lists },
            _labels { labels },
            _stubCall { stubCall }
        {
        }

        void stubCall(uint16_t stub, std::span<MachineOperand const> operands) const
        {
            Require(_stubCall.has_value()); // a routine that calls stubs was given their call
            (*_stubCall)(stub, operands);
        }

        [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _values->all(); }

        [[nodiscard]] machine::ExpansionFacts facts() const noexcept { return _facts; }

        [[nodiscard]] std::size_t countOf(machine::ExpansionIteration iteration) const
        {
            return _lists->of(iteration).size();
        }

        [[nodiscard]] MachineOperand element(machine::ExpansionElement element) const
        {
            return rowOf(element).parts[static_cast<std::size_t>(element.part)];
        }

        [[nodiscard]] machine::ExpansionFacts elementFacts(machine::ExpansionElement element) const
        {
            return rowOf(element).facts;
        }

        [[nodiscard]] uint16_t elementForm(uint16_t form, machine::ExpansionElement element) const
        {
            return std::to_underlying(rowOf(element).forms[form - machine::ExpansionTableFormBase]);
        }

        [[nodiscard]] MachineOperand physical(int32_t number) const noexcept
        {
            return gpr(static_cast<Gpr>(number));
        }

        [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t /*index*/) const noexcept
        {
            ISOLINE_PRECONDITION(role
                                 == machine::ExpansionRole::ExecutionState); // a routine names no other role
            return gpr(Gpr::R15);
        }

        [[nodiscard]] machine::CodeLabel functionLabel(machine::FunctionLabel label,
                                                       uint8_t /*index*/) const noexcept
        {
            ISOLINE_PRECONDITION(label == machine::FunctionLabel::TrapExit
                                 || label == machine::FunctionLabel::TrampolineReturn);
            auto const& named =
                label == machine::FunctionLabel::TrapExit ? _labels.trapExit : _labels.trampolineReturn;
            ISOLINE_PRECONDITION(named.has_value()); // a label its routine was given
            return *named;
        }

        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
        {
            // An element's form, which elementForm() resolved.
            ISOLINE_PRECONDITION(!machine::isExpansionTableForm(form));
            return static_cast<Mnemonic>(form);
        }

      private:
        [[nodiscard]] ElementRow const& rowOf(machine::ExpansionElement element) const noexcept
        {
            auto const list = _lists->of(element.iteration);
            ISOLINE_PRECONDITION(element.index < list.size());
            return list[element.index];
        }

        RoutineValues const* _values;
        machine::ExpansionFacts _facts;
        RoutineLists const* _lists;
        RoutineLabels _labels;
        std::optional<HostStubCall> _stubCall;
    };

    /// Fills @p values and @p lists with the trampoline frame of @p saves (Routines.def's
    /// ISOLINE_X86_64_TRAMPOLINE_FRAME): its sizes, its frame pointer's address, its shadow-stack slot, and
    /// its saves; each save ElementClobbered where @p clobbered says.
    template <typename Clobbered>
    void describeTrampolineFrame(RoutineValues& values,
                                 RoutineLists& lists,
                                 HostSaves const& saves,
                                 Clobbered const& clobbered)
    {
        auto const floatArea = saves.floatAreaBytes();
        auto const pushed = WordBytes * static_cast<int64_t>(saves.general.size());
        auto const frameOffset = pushed + floatArea;
        values.set(RoutineValue::FloatArea, immediate(floatArea));
        values.set(RoutineValue::FloatAreaUnwind,
                   immediate(std::to_underlying(x86AllocationOf(static_cast<uint64_t>(floatArea)))));
        values.set(RoutineValue::FrameOffset, immediate(frameOffset));
        values.set(RoutineValue::FrameBase, at(Gpr::Rsp, frameOffset));
        values.set(RoutineValue::TrapFrameBase, at(Gpr::R11, frameOffset));
        values.set(RoutineValue::ShadowSlot,
                   at(Gpr::Rsp, static_cast<int64_t>(machine::SavedShadowStackPointerOffset)));
        values.set(RoutineValue::FrameTop, at(Gpr::Rbp));
        for (auto const [index, reg]: core::views::enumerate(saves.general))
        {
            auto row = ElementRow {};
            row.set(RoutineElement::Register, gpr(reg));
            row.set(RoutineElement::Number, immediate(std::to_underlying(reg)));
            row.set(RoutineElement::Popped,
                    gpr(saves.general[saves.general.size() - 1 - static_cast<std::size_t>(index)]));
            row.set(RoutineElement::SaveByFrame,
                    at(Gpr::Rbp, -(WordBytes * (static_cast<int64_t>(index) + 1))));
            if (clobbered(physical(reg)))
                row.add(machine::ExpansionFact::ElementClobbered);
            lists.saved.push_back(row);
        }
        for (auto const [index, reg]: core::views::enumerate(saves.floats))
        {
            auto const offset = saves.floatSaveOffset(static_cast<std::size_t>(index));
            auto row = ElementRow {};
            row.set(RoutineElement::Register, xmm(reg));
            row.set(RoutineElement::Number, immediate(std::to_underlying(reg)));
            row.set(RoutineElement::Save, at(Gpr::Rsp, offset));
            row.set(RoutineElement::Offset, immediate(offset));
            row.set(RoutineElement::SaveByFrame, at(Gpr::Rbp, offset - frameOffset));
            if (clobbered(physical(reg)))
                row.add(machine::ExpansionFact::ElementClobbered);
            lists.savedFloats.push_back(row);
        }
    }

    /// Emits @p kind's row of Routines.def through @p trait, compiled at build time (expandCompiled()): an
    /// entry adapter is emitted per signature, a typed entry and a host adapter per function that needs one.
    void emitRoutine(Assembler& assembler, RoutineKind kind, RoutineTrait const& trait)
    {
        auto const row = std::ranges::find(RoutineTable, kind, &machine::RoutineRow<RoutineKind>::kind);
        machine::visitIndexed<RoutineTable.size()>(
            static_cast<std::size_t>(row - RoutineTable.begin()), [&]<std::size_t Row>() {
                expandCompiled<machine::TableRowSteps<RoutineTable, Row>>(assembler, trait);
            });
    }
} // namespace

void X64Target::emitEntryTrampoline(machine::CodeBuffer& buffer, machine::CodeLabel trapExit) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto assembler = Assembler { buffer, {}, nullptr };
    auto const& host = x86_64::conventionRow(_host);
    auto const saves = hostSavesOf(host, memory);
    auto values = RoutineValues {};
    auto lists = RoutineLists { memory };
    describeTrampolineFrame(values, lists, saves, [](PhysicalRegister /*reg*/) { return false; });
    // The parameters, where the host convention passed them: a register, or the caller's stack above the
    // return address and the saved rbp; each into its EntryParameterTargets register, none an argument
    // register of the host convention, so that no move overwrites a parameter not yet read.
    auto const parameters = std::pmr::vector<Type>(EntryParameterTargets.size(), Type::Pointer, &memory);
    auto const result = std::array { Type::I32 };
    auto const assignment = machine::assignCall(host, parameters, result, memory);
    Require(!assignment.resultPointer.has_value());
    for (auto const [index, target]: core::views::enumerate(EntryParameterTargets))
    {
        Require(!std::ranges::contains(host.integerArguments, physical(target)));
        auto const& location = assignment.arguments.locations[static_cast<std::size_t>(index)];
        auto row = ElementRow {};
        row.set(RoutineElement::Target, gpr(target));
        if (auto const* reg = std::get_if<PhysicalRegister>(&location))
        {
            row.set(RoutineElement::Source, operandOf(*reg));
            row.add(machine::ExpansionFact::ElementInRegister);
        }
        else
        {
            auto const above = static_cast<int64_t>(X64StackRule.returnAddressBytes)
                               + static_cast<int64_t>(X64StackRule.framePointerBytes);
            row.set(
                RoutineElement::Source,
                at(Gpr::Rbp, above + static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)));
        }
        lists.parameters.push_back(row);
    }
    values.set(RoutineValue::Status, operandOf(host.integerResults[0]));
    // The trap exit's scratch registers hold nothing of the host's.
    for (auto const scratch: { Gpr::R11, Gpr::Rax, Gpr::Rcx })
        Require(!host.calleeSaved.contains(physical(scratch)));
    auto const trait = RoutineTrait {
        values, {}, lists, RoutineLabels { .trapExit = trapExit, .trampolineReturn = assembler.label() }
    };
    emitRoutine(assembler, RoutineKind::EntryTrampoline, trait);
    emitRoutine(assembler, RoutineKind::TrapExit, trait);
    buffer.closeFrame();
    Require(!assembler.failure().has_value());
}

std::expected<void, CompileError> X64Target::emitEntryAdapter(binary::FuncType const& type,
                                                              machine::CodeBuffer& buffer) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto assembler = Assembler { buffer, {}, nullptr };
    auto const layout = adapterLayoutOf(type, memory);
    auto const& assignment = layout.assignment;
    auto const hidden = assignment.resultPointer.has_value() ? std::size_t { 1 } : 0;
    auto const frameBytes = static_cast<uint64_t>(layout.frameBytes);
    // Past a page, every page is touched first; then the new rsp too where the rest and the return address
    // of the call into the function below it reach past a page (the prologue's rule, FrameRows.def): of these
    // frames, multiples of 16 bytes, the one of exactly a page.
    Require(frameBytes <= static_cast<uint64_t>(std::numeric_limits<int32_t>::max()));
    auto const pages = frameBytes > ProbePageBytes ? frameBytes / ProbePageBytes : 0;
    auto const rest = frameBytes - (pages * ProbePageBytes);
    auto facts = machine::ExpansionFacts {};
    if (pages != 0)
        facts = facts.with(machine::ExpansionFact::Probes);
    if (rest != 0 && rest + X64StackRule.returnAddressBytes > ProbePageBytes)
        facts = facts.with(machine::ExpansionFact::TouchesBottom);
    auto values = RoutineValues {};
    values.set(RoutineValue::FrameBytes, immediate(layout.frameBytes));
    values.set(RoutineValue::FrameBytesUnwind, immediate(std::to_underlying(x86AllocationOf(frameBytes))));
    values.set(RoutineValue::ProbePages, immediate(static_cast<int64_t>(pages)));
    values.set(RoutineValue::StackTop, at(Gpr::Rsp));
    values.set(RoutineValue::CursorTop, at(Gpr::Rcx));
    values.set(RoutineValue::ValuesSlot, at(Gpr::Rsp, layout.valuesSlot));
    values.set(RoutineValue::FunctionSlot, at(Gpr::Rsp, layout.functionSlot));
    values.set(RoutineValue::ResultArea, at(Gpr::Rsp, layout.resultArea));
    if (hidden != 0)
    {
        // The internal convention passes the result area's pointer first, in its first argument register.
        auto const* pointer = std::get_if<PhysicalRegister>(&*assignment.resultPointer);
        Require(pointer != nullptr);
        values.set(RoutineValue::ResultPointer, operandOf(*pointer));
        facts = facts.with(machine::ExpansionFact::HiddenResult);
    }
    // The callee pops its stack arguments (callee-pop, P5b Decision D7).
    if (auto const popped = poppedBytesOf(WasmInternalConvention, layout.parameters, layout.results, memory);
        popped != 0)
    {
        values.set(RoutineValue::Popped, immediate(popped));
        facts = facts.with(machine::ExpansionFact::PopsArguments);
    }
    auto lists = RoutineLists { memory };
    // The arguments, each from its cell. rax and r11 are no argument register of the internal convention, nor
    // is xmm15, so they carry what goes to the stack.
    for (auto const [index, parameter]: core::views::enumerate(layout.parameters))
    {
        auto const cell = CellBytes * static_cast<int64_t>(index);
        auto const& location = assignment.arguments.locations[hidden + static_cast<std::size_t>(index)];
        auto row = ElementRow {};
        row.set(RoutineElement::Cell, at(AdapterValues, cell));
        row.set(RoutineElement::CellHigh, at(AdapterValues, cell + WordBytes));
        row.set(RoutineElement::Through, xmm(Xmm::Xmm15));
        row.set(RoutineForm::Load, valueFormOf(parameter).load);
        row.set(RoutineForm::LoadWhole, valueFormOf(Type::V128).load);
        row.set(RoutineForm::StoreWhole, valueFormOf(Type::V128).store);
        if (auto const* reg = std::get_if<PhysicalRegister>(&location))
        {
            row.set(RoutineElement::Register, operandOf(*reg));
            row.set(RoutineElement::Word, operandOf(*reg));
            row.add(machine::ExpansionFact::ElementInRegister);
        }
        else
        {
            row.set(RoutineElement::Word, gpr(Gpr::Rax));
            row.set(RoutineElement::Slot,
                    at(Gpr::Rsp, static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)));
        }
        if (parameter == Type::Ref)
            row.add(machine::ExpansionFact::ElementReference);
        else if (machine::hostCellFormOf(parameter) == machine::HostCellForm::TwoWords)
            row.add(machine::ExpansionFact::ElementVector);
        lists.parameters.push_back(row);
    }
    // The results, each into its cell as it is read, so that a register it came in is free once written. r9
    // and r11 return no result of the internal convention, nor does xmm15.
    for (auto const [index, location]: core::views::enumerate(assignment.results.locations))
    {
        auto const result = layout.results[static_cast<std::size_t>(index)];
        auto const cell = CellBytes * static_cast<int64_t>(index);
        auto row = ElementRow {};
        row.set(RoutineElement::Cell, at(AdapterValues, cell));
        row.set(RoutineElement::CellHigh, at(AdapterValues, cell + WordBytes));
        row.set(RoutineForm::Load, valueFormOf(result).load);
        row.set(RoutineForm::Store, valueFormOf(result).store);
        if (auto const* reg = std::get_if<PhysicalRegister>(&location))
        {
            row.set(RoutineElement::Register, operandOf(*reg));
            row.add(machine::ExpansionFact::ElementInRegister);
        }
        else
        {
            row.set(RoutineElement::Register,
                    machine::registerClassOf(result) == RegisterClass::Float ? xmm(Xmm::Xmm15)
                                                                             : gpr(Gpr::R11));
            row.set(
                RoutineElement::ResultSlot,
                at(Gpr::Rsp,
                   layout.resultArea + static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)));
        }
        if (result == Type::Ref)
            row.add(machine::ExpansionFact::ElementReference);
        lists.results.push_back(row);
    }
    emitRoutine(assembler, RoutineKind::EntryAdapter, RoutineTrait { values, facts, lists });
    buffer.closeFrame();
    Require(!assembler.failure().has_value());
    return {};
}

uint64_t X64Target::entryAdapterAreaBytes(binary::FuncType const& type) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    return static_cast<uint64_t>(adapterLayoutOf(type, memory).areaBytes());
}

namespace
{
    [[nodiscard]] std::optional<TypedEntryLayout> typedLayoutOf(binary::FuncType const& type,
                                                                machine::ConventionRow const& host,
                                                                std::pmr::memory_resource& memory)
    {
        auto const typesOf = [&](std::span<binary::ValueType const> values) {
            auto types = std::pmr::vector<Type> { &memory };
            for (auto const& value: values)
                types.push_back(typeOf(value));
            return types;
        };
        return typedEntryLayoutOf(
            typesOf(type.params), typesOf(type.results), WasmInternalConvention, host, memory);
    }

    /// The record's register while a typed entry runs its own code (r11 the function's, which Routines.def's
    /// TypedEntry row names): argument registers of neither host convention, nor of the internal one.
    constexpr auto EntryRecord = Gpr::R10;

    [[nodiscard]] MachineOperand recordAt(std::size_t offset) noexcept
    {
        return at(EntryRecord, static_cast<int64_t>(offset));
    }

    /// A typed entry's area, reached from the frame pointer, which the function's pop of its stack arguments
    /// does not move.
    struct TypedEntryArea
    {
        TypedEntryLayout const* layout = nullptr; ///< The entry's layout.
        int64_t below = 0;                        ///< How far below the frame pointer the area's bottom lies.

        /// The operand at @p offset from the area's bottom.
        [[nodiscard]] MachineOperand at(int64_t offset) const noexcept
        {
            return x86_64::at(Gpr::Rbp, offset - below);
        }

        /// The word the host's argument @p index is kept in, the record's first.
        [[nodiscard]] MachineOperand wordAt(std::size_t index) const noexcept
        {
            return at(static_cast<int64_t>(layout->wordsAt) + (WordBytes * static_cast<int64_t>(index)));
        }
    };

    /// Where a typed entry that moves its arguments in registers keeps the record across the call, when its
    /// results come back in cells: a register the host's conventions and the internal one both preserve,
    /// which the entry's frame saves and restores.
    constexpr auto KeptRecord = Gpr::Rbx;

    /// Whether every argument of @p layout moves straight from the host's register to the function's, as
    /// movesInRegisters() asks and wider: a v128, which the host passes by pointer, is loaded from it before
    /// any other move, so onto no register a host argument is in; and results in cells are stored from the
    /// function's registers through the record kept in KeptRecord. Only a function argument or result in
    /// memory takes the area.
    [[nodiscard]] bool x64MovesInRegisters(TypedEntryLayout const& layout) noexcept
    {
        if (layout.internal.arguments.memoryBytes != 0
            || layout.internal.arguments.locations.size() != layout.parameters.size()
            || !std::ranges::all_of(layout.internal.results.locations, [](auto const& location) {
                   return std::holds_alternative<PhysicalRegister>(location);
               }))
            return false;
        for (auto const [index, parameter]: core::views::enumerate(layout.parameters))
        {
            auto const position = static_cast<std::size_t>(index);
            auto const& target = layout.internal.arguments.locations[position];
            if (!std::holds_alternative<PhysicalRegister>(layout.host.locations[position + 1])
                || !std::holds_alternative<PhysicalRegister>(target))
                return false;
            auto const later = parameter == Type::V128
                                   ? std::span { layout.host.locations }
                                   : std::span { layout.host.locations }.subspan(position + 2);
            if (std::ranges::contains(later, target))
                return false;
        }
        return true;
    }

    /// How the host convention passes a thunk a v128 (ISOLINE_TYPED_HOST_NATIVE_VECTORS).
    enum class VectorPassing : uint8_t
    {
        InWords, ///< As two 64-bit words, Microsoft x64's by-reference vector taken apart.
        Native,  ///< As a native vector in an xmm register (System V's).
    };

    /// What a host adapter's signature returns, as its thunk hands it back.
    enum class AdapterResult : uint8_t
    {
        Words,  ///< Nothing, a number, or several: the thunk's two words.
        Vector, ///< One v128.
    };

    /// What one word a host adapter passes its thunk is.
    enum class ThunkWord : uint8_t
    {
        Number,       ///< A 64-bit word: a number, or half of a v128 passed in words.
        NativeVector, ///< A v128 passed whole (VectorPassing::Native).
    };

    /// A host adapter's call of its thunk: where the internal convention has the arguments and results and
    /// the host's takes them, and the stack it allocates.
    struct HostAdapterCall
    {
        machine::CallAssignment internal; ///< The internal convention's placement of the signature.
        machine::CallAssignment host;     ///< The thunk's: the callable, the frame, then its words.
        VectorPassing vectors = VectorPassing::InWords; ///< How the host passes a v128.
        AdapterResult result = AdapterResult::Words;    ///< What its signature returns.
        std::size_t lead = 0; ///< Microsoft x64's hidden result pointer's argument, 1 where it has one.
        /// Its one allocation, the thunk's outgoing area (and Microsoft x64's result area), made first and
        /// released last.
        int64_t bytes = 0;

        /// @return The register the thunk takes its argument @p position in.
        [[nodiscard]] PhysicalRegister registerOf(std::size_t position) const
        {
            return std::get<PhysicalRegister>(host.arguments.locations[position]);
        }
    };

    /// The call of the host adapter of @p parameters to @p results under @p conventions.
    [[nodiscard]] HostAdapterCall hostAdapterCallOf(std::span<Type const> parameters,
                                                    std::span<Type const> results,
                                                    machine::ConventionRow const& internal,
                                                    machine::ConventionRow const& hostRow,
                                                    std::pmr::memory_resource& memory)
    {
        // The thunk's words: each number a 64-bit word; each V128 a native vector under System V (its thunk
        // takes it so, ISOLINE_TYPED_HOST_NATIVE_VECTORS) and two words under Microsoft x64, which passes a
        // vector by reference. A V128 result comes back in xmm0 under System V, in both words else.
        auto const vectors = hostRow.convention == machine::Convention::SystemV ? VectorPassing::Native
                                                                                : VectorPassing::InWords;
        auto const result =
            results.size() == 1 && results[0] == Type::V128 ? AdapterResult::Vector : AdapterResult::Words;
        auto const native = vectors == VectorPassing::Native;
        auto const vector = result == AdapterResult::Vector;
        auto thunkTypes = std::pmr::vector<Type>(2, Type::I64, &memory);
        for (auto const type: parameters)
        {
            thunkTypes.push_back(type == Type::V128 && native ? Type::V128 : Type::I64);
            if (type == Type::V128 && !native)
                thunkTypes.push_back(Type::I64);
        }
        auto const thunkResults = vector && native
                                      ? std::pmr::vector<Type>({ Type::V128 }, &memory)
                                      : std::pmr::vector<Type>({ Type::I64, Type::I64 }, &memory);
        auto host = machine::assignCall(hostRow, thunkTypes, thunkResults, memory);
        auto const lead = host.resultPointer.has_value() ? std::size_t { 1 } : 0;
        auto const bytes = roundUp(static_cast<int64_t>(host.arguments.memoryBytes) + (lead != 0 ? 16 : 0));
        return HostAdapterCall { .internal = machine::assignCall(internal, parameters, results, memory),
                                 .host = std::move(host),
                                 .vectors = vectors,
                                 .result = result,
                                 .lead = lead,
                                 .bytes = bytes };
    }

    /// What holds of a host adapter that makes @p call.
    [[nodiscard]] machine::ExpansionFacts hostAdapterFactsOf(HostAdapterCall const& call) noexcept
    {
        auto facts = machine::ExpansionFacts {};
        if (call.bytes != 0)
            facts = facts.with(machine::ExpansionFact::AllocatesStack);
        if (call.lead != 0)
            facts = facts.with(machine::ExpansionFact::HiddenResult);
        if (call.result == AdapterResult::Vector)
            facts = facts.with(machine::ExpansionFact::VectorResult);
        if (call.vectors == VectorPassing::Native)
            facts = facts.with(machine::ExpansionFact::NativeVectors);
        return facts;
    }

    /// The values a host adapter that makes @p call of @p cost stack values reads.
    [[nodiscard]] RoutineValues hostAdapterValuesOf(HostAdapterCall const& call, int64_t cost)
    {
        auto const resultArea = static_cast<int64_t>(call.host.arguments.memoryBytes);
        auto values = RoutineValues {};
        values.set(RoutineValue::FrameBytes, immediate(call.bytes));
        values.set(RoutineValue::FrameBytesUnwind,
                   immediate(std::to_underlying(x86AllocationOf(static_cast<uint64_t>(call.bytes)))));
        // The call's cost against the host frame's stack values left: its parameters, results and frame.
        values.set(RoutineValue::Cost, immediate(cost));
        values.set(RoutineValue::RaxInterruptByte, at(Gpr::Rax, runtime::Interrupter::InterruptByteOffset));
        values.set(RoutineValue::R11InterruptByte,
                   at(HostAdapterRecord, runtime::Interrupter::InterruptByteOffset));
        values.set(RoutineValue::StackTop, at(Gpr::Rsp));
        values.set(RoutineValue::VectorScratch, xmm(Xmm::Xmm15));
        values.set(RoutineValue::VectorReturn, xmm(Xmm::Xmm0));
        if (call.lead != 0)
        {
            values.set(RoutineValue::ResultPointer, operandOf(call.registerOf(0)));
            values.set(RoutineValue::ResultArea, at(Gpr::Rsp, resultArea));
            values.set(RoutineValue::ResultAreaHigh, at(Gpr::Rsp, resultArea + WordBytes));
        }
        values.set(RoutineValue::Callable, operandOf(call.registerOf(call.lead)));
        values.set(RoutineValue::FrameArgument, operandOf(call.registerOf(call.lead + 1)));
        values.set(RoutineValue::CallableAt,
                   at(HostAdapterRecord, static_cast<int64_t>(offsetof(runtime::TypedHostRecord, callable))));
        values.set(RoutineValue::ThunkAt,
                   at(HostAdapterRecord, static_cast<int64_t>(offsetof(runtime::TypedHostRecord, thunk))));
        auto const typedHostFrame =
            static_cast<int64_t>(layoutOf(ExecutionStateField::TypedHostFrame).offset);
        values.set(
            RoutineValue::TypedHostCaller,
            at(Gpr::R15, typedHostFrame + static_cast<int64_t>(offsetof(runtime::TypedHostFrame, caller))));
        values.set(
            RoutineValue::VectorStatus,
            at(Gpr::R15,
               typedHostFrame + static_cast<int64_t>(offsetof(runtime::TypedHostFrame, vectorStatus))));
        // A V128 result's status apart in the frame, read into r10; every other's in rax.
        auto const vector = call.result == AdapterResult::Vector;
        values.set(RoutineValue::Status, gpr(vector ? Gpr::R10 : Gpr::Rax));
        // The outcome kept around PollSlow: rax and rdx, and a native V128 result's xmm0 16 bytes more.
        values.set(RoutineValue::KeptBytes,
                   immediate(vector && call.vectors == VectorPassing::Native ? 32 : 16));
        return values;
    }

    /// Whether @p location is a General register.
    [[nodiscard]] bool isGeneral(machine::ValueLocation const& location) noexcept
    {
        auto const* const inRegister = std::get_if<PhysicalRegister>(&location);
        return inRegister != nullptr && inRegister->registerClass == RegisterClass::General;
    }

    /// Sets where @p row, a thunk's word, comes from: the register @p source is, or its stack slot, @p shift
    /// above rsp.
    void setWordSource(ElementRow& row, machine::ValueLocation const& source, int64_t shift)
    {
        if (auto const* const inRegister = std::get_if<PhysicalRegister>(&source))
        {
            row.set(RoutineElement::Source, operandOf(*inRegister));
            row.add(machine::ExpansionFact::ElementInRegister);
            if (isGeneral(source))
                row.add(machine::ExpansionFact::ElementGeneral);
            return;
        }
        row.set(RoutineElement::Source,
                at(Gpr::Rsp, shift + static_cast<int64_t>(std::get<machine::StackOffset>(source).bytes)));
    }

    /// Sets where @p row, a thunk's word from @p source, goes: the register @p destination is, or its stack
    /// slot; a native vector's own rules where @p word is one.
    void setWordTarget(ElementRow& row,
                       machine::ValueLocation const& source,
                       machine::ValueLocation const& destination,
                       ThunkWord word)
    {
        auto const* const vector =
            word == ThunkWord::NativeVector ? std::get_if<PhysicalRegister>(&source) : nullptr;
        if (auto const* const target = std::get_if<PhysicalRegister>(&destination))
        {
            row.set(RoutineElement::Target, operandOf(*target));
            row.add(machine::ExpansionFact::ElementTargetInRegister);
            if (vector == nullptr)
                return;
            // A V128's register is at or below its parameter's, which every float before it pushes up in the
            // internal convention and not in the thunk's, so none is overwritten before it is read.
            Require(target->number <= vector->number);
            if (*vector != *target)
                row.add(machine::ExpansionFact::ElementMoves);
            return;
        }
        row.set(RoutineElement::Slot,
                at(Gpr::Rsp, static_cast<int64_t>(std::get<machine::StackOffset>(destination).bytes)));
        Require(vector == nullptr || *vector != physical(Xmm::Xmm15)); // copied through xmm15
    }

    /// Adds to @p lists the words @p call passes its thunk for @p parameters: after Microsoft x64's hidden
    /// result pointer, the callable and the frame; each from its parameter's place, the internal stack
    /// arguments above the frame, the saved rbp and the return address; and those from General register to
    /// General register as one parallel move, rax its scratch.
    void addHostAdapterWords(RoutineLists& lists,
                             HostAdapterCall const& call,
                             std::span<Type const> parameters,
                             std::pmr::memory_resource& memory)
    {
        // Entered by call: the return address, then the saved rbp.
        auto const sourceShift = call.bytes + (2 * WordBytes);
        auto const hidden = call.internal.resultPointer.has_value() ? std::size_t { 1 } : 0;
        auto moves = std::pmr::vector<machine::Move> { &memory };
        auto word = std::size_t { 0 };
        for (auto const [index, type]: core::views::enumerate(parameters))
        {
            auto const& source = call.internal.arguments.locations[hidden + static_cast<std::size_t>(index)];
            auto const native = call.vectors == VectorPassing::Native;
            auto const kind = type == Type::V128 && native ? ThunkWord::NativeVector : ThunkWord::Number;
            // A native V128 is read whole; else each half a word, at its offset.
            for (auto const part: std::views::iota(uint32_t { 0 }, type == Type::V128 && !native ? 2U : 1U))
            {
                auto const& destination = call.host.arguments.locations[call.lead + 2 + word++];
                auto row = ElementRow {};
                if (kind == ThunkWord::NativeVector)
                    row.add(machine::ExpansionFact::ElementVector);
                if (part != 0)
                    row.add(machine::ExpansionFact::ElementHighHalf);
                setWordSource(row, source, sourceShift + (static_cast<int64_t>(part) * WordBytes));
                setWordTarget(row, source, destination, kind);
                if (isGeneral(source) && isGeneral(destination))
                    moves.push_back(machine::Move {
                        .from = machine::Location::of(std::get<PhysicalRegister>(source)),
                        .to = machine::Location::of(std::get<PhysicalRegister>(destination)) });
                lists.parameters.push_back(row);
            }
        }
        for (auto const& move: registerallocation::sequentializeParallelMoves(
                 moves, machine::Location::of(physical(Gpr::Rax)), memory))
        {
            auto row = ElementRow {};
            row.set(RoutineElement::Target, gpr(static_cast<Gpr>(move.to.index)));
            row.set(RoutineElement::Source, gpr(static_cast<Gpr>(move.from.index)));
            lists.moves.push_back(row);
        }
    }

    /// The single result of @p call where the internal convention returns it: a number from rdx (the thunk's
    /// value word), a V128 from xmm0 when passed natively, else from rax and rdx.
    [[nodiscard]] ElementRow hostAdapterResultOf(HostAdapterCall const& call)
    {
        auto const target = std::get<PhysicalRegister>(call.internal.results.locations[0]);
        auto row = ElementRow {};
        row.set(RoutineElement::Register, operandOf(target));
        row.set(RoutineForm::Move,
                target.registerClass == RegisterClass::General ? Mnemonic::Mov64RR : Mnemonic::MovqXR);
        if (call.result != AdapterResult::Vector)
            return row;
        row.add(machine::ExpansionFact::ElementVector);
        if (call.vectors != VectorPassing::Native)
            return row;
        auto const returned = std::get<PhysicalRegister>(call.host.results.locations[0]);
        row.set(RoutineElement::Source, operandOf(returned));
        if (target != returned)
            row.add(machine::ExpansionFact::ElementMoves); // uncovered(vector-result-in-xmm0)
        return row;
    }
} // namespace

bool X64Target::hasTypedEntry(binary::FuncType const& type) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    return typedLayoutOf(type, x86_64::conventionRow(_host), memory).has_value();
}

void X64Target::emitHostAdapter(std::span<intermediate::Type const> parameters,
                                std::span<intermediate::Type const> results,
                                machine::CodeBuffer& buffer,
                                machine::CodeLabel label) const
{
    // Entered by call from a host-call path, the row's record in r11 and the row in r10, the arguments where
    // the internal convention put them; its status back in r11.
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto assembler = Assembler { buffer, {}, nullptr };
    auto const conventions = this->conventions();
    auto const call = hostAdapterCallOf(parameters, results, conventions.internal, conventions.host, memory);
    auto const cost = static_cast<int64_t>(parameters.size()) + static_cast<int64_t>(results.size()) + 1;
    auto const values = hostAdapterValuesOf(call, cost);
    auto lists = RoutineLists { memory };
    addHostAdapterWords(lists, call, parameters, memory);
    // None or several are cells already.
    if (results.size() == 1)
        lists.results.push_back(hostAdapterResultOf(call));
    assembler.bind(label);
    emitRoutine(
        assembler,
        RoutineKind::HostAdapter,
        RoutineTrait {
            values, hostAdapterFactsOf(call), lists, {}, HostStubCall { assembler, conventions.host } });
    Require(!assembler.failure().has_value());
}

void X64Target::emitTypedEntry(binary::FuncType const& type,
                               machine::CodeBuffer& buffer,
                               machine::CodeLabel trapExit) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto const& host = x86_64::conventionRow(_host);
    auto const layout = typedLayoutOf(type, host, memory);
    Require(layout.has_value()); // hasTypedEntry()
    auto assembler = Assembler { buffer, {}, nullptr };
    auto const saves = hostSavesOf(host, memory);
    auto const floatArea = saves.floatAreaBytes();
    auto const pushed = WordBytes * static_cast<int64_t>(saves.general.size());
    auto const direct = x64MovesInRegisters(*layout);
    // Where the record is kept in KeptRecord across the call, the entry's exit gives the host its own back.
    auto const keepsRecord = direct && layout->result == TypedEntryResult::Cells;
    auto const area = direct ? int64_t { 0 } : static_cast<int64_t>(layout->areaBytes);
    if (keepsRecord)
        Require(std::ranges::contains(saves.general, KeptRecord)
                && WasmInternalConvention.calleeSaved.contains(physical(KeptRecord)));
    // The area is one allocation within a page: no probe (the prologue's rule), TypedEntryAreaLimit.
    Require(direct
            || (area > 0 && static_cast<uint64_t>(area) + X64StackRule.returnAddressBytes <= ProbePageBytes));
    auto values = RoutineValues {};
    auto lists = RoutineLists { memory };
    // What the function's return does not give back: the pinned registers, which this entry sets, and those
    // the host's convention preserves and the internal one does not.
    describeTrampolineFrame(values, lists, saves, [&](PhysicalRegister reg) {
        return reg == physical(Gpr::R14) || reg == physical(Gpr::R15)
               || !WasmInternalConvention.calleeSaved.contains(reg)
               || (keepsRecord && reg == physical(KeptRecord));
    });
    auto facts = machine::ExpansionFacts {};
    if (direct)
        facts = facts.with(machine::ExpansionFact::MovesInRegisters);
    if (keepsRecord)
        facts = facts.with(machine::ExpansionFact::KeepsRecord);
    if (layout->result == TypedEntryResult::Cells)
        facts = facts.with(machine::ExpansionFact::ResultsInCells);
    // The record out of the argument registers.
    auto const* record = std::get_if<PhysicalRegister>(layout->host.locations.data());
    Require(record != nullptr);
    values.set(RoutineValue::Record, operandOf(*record));
    values.set(RoutineValue::RecordState, recordAt(offsetof(TypedEntryRecord, state)));
    values.set(RoutineValue::RecordContext, recordAt(offsetof(TypedEntryRecord, context)));
    values.set(RoutineValue::RecordFunction, recordAt(offsetof(TypedEntryRecord, function)));
    values.set(RoutineValue::RecordResults, recordAt(offsetof(TypedEntryRecord, results)));
    values.set(RoutineValue::Area, immediate(area));
    values.set(RoutineValue::AreaUnwind,
               immediate(std::to_underlying(x86AllocationOf(static_cast<uint64_t>(area)))));
    auto const frame = TypedEntryArea { .layout = &*layout, .below = pushed + floatArea + area };
    values.set(RoutineValue::RecordWord, frame.wordAt(0));
    values.set(RoutineValue::ResultArea, frame.at(static_cast<int64_t>(layout->resultArea)));
    auto const hidden = layout->internal.arguments.locations.size() - layout->parameters.size();
    if (hidden != 0)
    {
        auto const* pointer = std::get_if<PhysicalRegister>(&*layout->internal.resultPointer);
        Require(pointer != nullptr);
        values.set(RoutineValue::ResultPointer, operandOf(*pointer));
        facts = facts.with(machine::ExpansionFact::HiddenResult);
    }
    // Each argument: straight from the host's register to the function's (direct), or through its word of the
    // area (its host place, then the function's).
    for (auto const [index, parameter]: core::views::enumerate(layout->parameters))
    {
        auto const position = static_cast<std::size_t>(index);
        auto const& from = layout->host.locations[position + 1];
        auto const& to = layout->internal.arguments.locations[hidden + position];
        auto const vector = parameter == Type::V128;
        auto row = ElementRow {};
        row.set(RoutineElement::Word, frame.wordAt(position + 1));
        row.set(RoutineElement::Value, vector ? at(Gpr::Rax) : frame.wordAt(position + 1));
        row.set(RoutineElement::Through, vector ? xmm(Xmm::Xmm15) : gpr(Gpr::Rax));
        row.set(RoutineForm::Load, valueFormOf(parameter).load);
        row.set(RoutineForm::Move,
                machine::registerClassOf(parameter) == RegisterClass::Float ? Mnemonic::MovapsRR
                                                                            : Mnemonic::Mov64RR);
        row.set(RoutineForm::StoreHost, valueFormOf(layout->hostParameters[position + 1]).store);
        row.set(RoutineForm::LoadWhole, valueFormOf(vector ? Type::V128 : Type::I64).load);
        row.set(RoutineForm::StoreWhole, valueFormOf(vector ? Type::V128 : Type::I64).store);
        if (vector)
            row.add(machine::ExpansionFact::ElementVector);
        if (auto const* reg = std::get_if<PhysicalRegister>(&from))
        {
            row.set(RoutineElement::Source, operandOf(*reg));
            row.set(RoutineElement::SourceAddress, at(static_cast<Gpr>(reg->number)));
            row.add(machine::ExpansionFact::ElementInRegister);
        }
        else
        {
            auto const above = static_cast<int64_t>(X64StackRule.returnAddressBytes)
                               + static_cast<int64_t>(X64StackRule.framePointerBytes);
            row.set(RoutineElement::Source,
                    at(Gpr::Rbp, above + static_cast<int64_t>(std::get<machine::StackOffset>(from).bytes)));
        }
        if (auto const* reg = std::get_if<PhysicalRegister>(&to))
        {
            row.set(RoutineElement::Target, operandOf(*reg));
            row.add(machine::ExpansionFact::ElementTargetInRegister);
            if (from != to)
                row.add(machine::ExpansionFact::ElementMoves);
        }
        else
            row.set(RoutineElement::Slot,
                    frame.at(static_cast<int64_t>(std::get<machine::StackOffset>(to).bytes)));
        lists.parameters.push_back(row);
    }
    // Each result into its cell of the record's as it is read: r10 and r11 return no result of the internal
    // convention, nor does xmm15.
    if (layout->result == TypedEntryResult::Cells)
        for (auto const [index, location]: core::views::enumerate(layout->internal.results.locations))
        {
            auto const result = layout->results[static_cast<std::size_t>(index)];
            auto row = ElementRow {};
            row.set(RoutineElement::Cell,
                    recordAt(static_cast<std::size_t>(CellBytes * static_cast<int64_t>(index))));
            row.set(RoutineForm::Load, valueFormOf(result).load);
            row.set(RoutineForm::Store, valueFormOf(result).store);
            if (auto const* reg = std::get_if<PhysicalRegister>(&location))
            {
                row.set(RoutineElement::Register, operandOf(*reg));
                row.add(machine::ExpansionFact::ElementInRegister);
            }
            else
            {
                row.set(RoutineElement::Register,
                        machine::registerClassOf(result) == RegisterClass::Float ? xmm(Xmm::Xmm15)
                                                                                 : gpr(Gpr::R11));
                row.set(RoutineElement::ResultSlot,
                        frame.at(static_cast<int64_t>(layout->resultArea)
                                 + static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)));
            }
            lists.results.push_back(row);
        }
    emitRoutine(assembler,
                RoutineKind::TypedEntry,
                RoutineTrait { values, facts, lists, RoutineLabels { .trapExit = trapExit } });
    buffer.closeFrame();
    Require(!assembler.failure().has_value());
}

} // namespace isoline::compiler::x86_64
