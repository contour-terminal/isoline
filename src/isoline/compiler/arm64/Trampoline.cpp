// SPDX-License-Identifier: Apache-2.0
// arm64's generated routines (P6 Decision "The trampoline and entry adapters"): the module's entry trampoline
// with its trap exit, the entry adapters, the typed entries and the typed leaf host adapters. Each is a row
// of Routines.def (#541's Task L8): this file computes only what the row reads from the convention rows (the
// saves the host convention preserves, what assignCall() places under the internal one, the frames' sizes and
// slots), element by element as the row's loops ask for it, and emits the row through its trait.

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/TypedEntry.hpp>
#include <isoline/compiler/arm64/BranchLayout.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Routines.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/TypedHostFrame.hpp>
#include <isoline/runtime/TypedHostFunction.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using intermediate::Type;
    using machine::ExpansionElement;
    using machine::ExpansionFact;
    using machine::ExpansionFacts;
    using machine::ExpansionIteration;
    using machine::MachineOperand;
    using machine::MemoryOperand;
    using machine::PhysicalRegister;
    using machine::RegisterClass;
    using machine::RegisterName;
    using machine::RegisterOperand;

    constexpr auto WordBytes = int64_t { 8 };

    /// Where the adapter finds the function's code and the RawValue cells: EntryTrampoline's fourth and fifth
    /// arguments, which the trampoline leaves where the host convention passed them.
    constexpr auto AdapterFunction = GeneralRegister::X3;
    constexpr auto AdapterValues = GeneralRegister::X4;

    /// The cells' base, and a typed entry's record while it runs its own code: no argument or result register
    /// of the internal convention (Routines.def's CellBase).
    constexpr auto Cells = GeneralRegister::X9;

    /// The farthest one access of a word reaches from sp: its 12-bit offset scaled by 8.
    constexpr auto ScaledUnits = uint64_t { 4095 };

    [[nodiscard]] MachineOperand operandOf(PhysicalRegister reg) noexcept
    {
        return RegisterOperand { .name = RegisterName::of(reg) };
    }

    [[nodiscard]] MachineOperand reg(GeneralRegister general) noexcept
    {
        return operandOf(physical(general));
    }

    [[nodiscard]] MachineOperand immediate(int64_t value) noexcept
    {
        return machine::Immediate { .value = value };
    }

    [[nodiscard]] MachineOperand at(GeneralRegister base, int64_t displacement = 0) noexcept
    {
        return MemoryOperand { .base = RegisterName::of(physical(base)), .displacement = displacement };
    }

    [[nodiscard]] MachineOperand stateAt(ExecutionStateField field, int64_t within = 0) noexcept
    {
        return at(ExecutionStateRegister, static_cast<int64_t>(layoutOf(field).offset) + within);
    }

    [[nodiscard]] constexpr int64_t roundUp(int64_t bytes) noexcept
    {
        return (bytes + 15) / 16 * 16;
    }

    [[nodiscard]] bool isFloatType(Type type) noexcept
    {
        return machine::registerClassOf(type) == RegisterClass::Float;
    }

    /// The load or store of @p type's stack slot: a word's, or a v128's 16 bytes.
    [[nodiscard]] Mnemonic slotForm(CallForm form, Type type) noexcept
    {
        auto const isLoad = form == CallForm::LoadSlot;
        if (type == Type::V128)
            return isLoad ? Mnemonic::LdrQ : Mnemonic::StrQ;
        if (isFloatType(type))
            return isLoad ? Mnemonic::LdrD : Mnemonic::StrD;
        return isLoad ? Mnemonic::LdrX : Mnemonic::StrX;
    }

    /// A value and, where it is on the stack, its slot's offset from sp (#541's L8): one element of a
    /// routine's list.
    struct PlacedValue
    {
        PhysicalRegister reg;              ///< Its register, or the one it goes through to or from its slot.
        Type type = Type::I64;             ///< Its type: how wide its slot is.
        std::optional<uint64_t> offset {}; ///< Its slot's; none where it stays in its register.

        /// @return Its type's facts, whether it is in place, and how its slot is addressed.
        [[nodiscard]] ExpansionFacts facts() const noexcept
        {
            auto facts = ExpansionFacts {};
            if (type == Type::Ref)
                facts = facts.with(ExpansionFact::ElementReference);
            if (type == Type::V128)
                facts = facts.with(ExpansionFact::ElementVector);
            if (!offset)
                return facts.with(ExpansionFact::ElementInRegister);
            if (isNear())
                return facts;
            return facts.with(isWhole() ? ExpansionFact::SlotAddressWhole : ExpansionFact::SlotPastReach);
        }

        /// @return Its part @p part: its register, its slot or how that is addressed.
        [[nodiscard]] MachineOperand operand(CallElement part) const noexcept
        {
            ISOLINE_PRECONDITION(part == CallElement::Value || offset.has_value());
            switch (part)
            {
                case CallElement::Value: return operandOf(reg);
                case CallElement::Slot:
                    if (isNear())
                        return at(GeneralRegister::StackPointer, static_cast<int64_t>(*offset));
                    return at(FirstScratch, isWhole() ? 0 : static_cast<int64_t>(*offset & 0xFFFU));
                case CallElement::SlotHigh:
                    return immediate(static_cast<int64_t>(*offset >> (isWhole() ? 16U : 12U)));
                case CallElement::SlotLow: return immediate(static_cast<int64_t>(*offset & 0xFFFFU));
                default: break; // uncovered(frame-operand-of-no-row)
            }
            ISOLINE_INVARIANT(false); // uncovered(frame-operand-of-no-row): a cell is its routine's to place
            return {};                // uncovered(frame-operand-of-no-row)
        }

      private:
        /// @return What its access scales its 12-bit offset by.
        [[nodiscard]] uint64_t scale() const noexcept { return type == Type::V128 ? 16 : 8; }

        [[nodiscard]] bool isNear() const noexcept
        {
            return *offset % scale() == 0 && *offset <= ScaledUnits * scale();
        }

        [[nodiscard]] bool isWhole() const noexcept
        {
            return *offset % scale() != 0 || *offset >= NumberParts::ImmediateReach;
        }
    };

    /// @return The value of @p type at @p location, whose slots start @p base past sp; one on the stack goes
    /// through
    ///         @p general, or v16 for a float.
    [[nodiscard]] PlacedValue placedAt(Type type,
                                       machine::ValueLocation const& location,
                                       uint64_t base,
                                       GeneralRegister general)
    {
        if (auto const* passed = std::get_if<PhysicalRegister>(&location))
            return PlacedValue { .reg = *passed, .type = type };
        return PlacedValue { .reg = isFloatType(type) ? physical(FloatRegister::V16) : physical(general),
                             .type = type,
                             .offset = base + std::get<machine::StackOffset>(location).bytes };
    }

    /// @return Word @p word of the RawValue cell @p index, from the cells' base as the row moves it on
    ///         (ElementAdvances).
    [[nodiscard]] MachineOperand cellAt(std::size_t index, int64_t word = 0) noexcept
    {
        return at(Cells, (static_cast<int64_t>(index % CellWindow) * CellBytes) + (word * WordBytes));
    }

    /// @return ElementAdvances where cell @p index opens a window of cells past the first.
    [[nodiscard]] ExpansionFacts cellFacts(std::size_t index) noexcept
    {
        return index != 0 && index % CellWindow == 0 ? ExpansionFacts { ExpansionFact::ElementAdvances }
                                                     : ExpansionFacts {};
    }

    /// What every routine's row reads: its roles, its frame record and body, its hardening, and the stack
    /// arguments its callee pops. A routine's own trait derives from it, gives its lists and reads the
    /// rest here.
    class RoutineFrame
    {
      public:
        /// The trait of a routine hardened as @p hardening asks, its frame record pushed with @p frameBytes,
        /// a body of
        /// @p bodyBytes below it, whose callee pops @p poppedBytes, @p facts holding of it.
        RoutineFrame(OsHardeningRow const& hardening,
                     int64_t frameBytes,
                     uint64_t bodyBytes,
                     uint64_t poppedBytes,
                     ExpansionFacts facts,
                     std::pmr::memory_resource& memory):
            _hardening { &hardening },
            _frameBytes { frameBytes },
            _popped { poppedBytes },
            _body { bodyBytes, memory },
            _facts { facts.unitedWith(hardeningFactsOf(hardening)).unitedWith(_body.facts()) }
        {
            Require(poppedBytes <= UINT32_MAX);
            if (poppedBytes < NumberParts::ImmediateReach)
                _poppedParts = NumberParts::ofImmediates(poppedBytes);
            else
                _facts = _facts.with(ExpansionFact::LargeCleanup);
        }

        [[nodiscard]] ExpansionFacts facts() const noexcept { return _facts; }

        [[nodiscard]] Mnemonic frameFormOf(uint16_t form) const noexcept
        {
            return machine::isExpansionTableForm(form) ? _body.formOf(form) : static_cast<Mnemonic>(form);
        }

        [[nodiscard]] static MachineOperand role(machine::ExpansionRole role, uint8_t index) noexcept
        {
            switch (role)
            {
                case machine::ExpansionRole::ExecutionState: return reg(ExecutionStateRegister);
                case machine::ExpansionRole::InstanceContext: return reg(InstanceContextRegister);
                case machine::ExpansionRole::StackPointer: return reg(GeneralRegister::StackPointer);
                case machine::ExpansionRole::FramePointer: return reg(GeneralRegister::FramePointer);
                case machine::ExpansionRole::Link: return reg(GeneralRegister::LinkRegister);
                default: break;
            }
            ISOLINE_PRECONDITION(role == machine::ExpansionRole::Scratch && index < 2);
            return reg(index == 0 ? FirstScratch : SecondScratch);
        }

        [[nodiscard]] static MachineOperand zero() noexcept { return reg(GeneralRegister::Zero); }

        [[nodiscard]] static MachineOperand physical(int32_t number) noexcept
        {
            return reg(static_cast<GeneralRegister>(number));
        }

        [[nodiscard]] int64_t frameValue(machine::FrameQuantity quantity) const noexcept
        {
            if (quantity == machine::FrameQuantity::PushedBytes)
                return _frameBytes;
            ISOLINE_PRECONDITION(quantity == machine::FrameQuantity::AllocatedBytes);
            return static_cast<int64_t>(_body.allocatedBytes());
        }

        [[nodiscard]] int64_t frameImmediate(int32_t which) const noexcept
        {
            switch (static_cast<FrameImmediate>(which))
            {
                case FrameImmediate::Signing: return std::to_underlying(_hardening->signing);
                case FrameImmediate::PoppedLow: return static_cast<int64_t>(_popped & 0xFFFFU);
                case FrameImmediate::PoppedHigh: return static_cast<int64_t>(_popped >> 16U);
                default: break; // uncovered(frame-immediate-of-no-row)
            }
            ISOLINE_INVARIANT(false); // uncovered(frame-immediate-of-no-row): no routine names another
            return 0;                 // uncovered(frame-immediate-of-no-row)
        }

        [[nodiscard]] MachineOperand frameOperand(int32_t which) const noexcept
        {
            switch (static_cast<FrameOperand>(which))
            {
                case FrameOperand::PushRecord: return at(GeneralRegister::StackPointer, -_frameBytes);
                case FrameOperand::PushedRecord: return at(GeneralRegister::StackPointer, _frameBytes);
                case FrameOperand::AtInterruptByte:
                    return at(FirstScratch, runtime::Interrupter::InterruptByteOffset);
                default: return _body.tableOperand(which);
            }
        }

        [[nodiscard]] std::size_t partCountOf(ExpansionIteration iteration) const noexcept
        {
            return partsOf(iteration).size();
        }

        [[nodiscard]] MachineOperand partOperand(ExpansionElement element) const noexcept
        {
            return partsOf(element.iteration).element(element);
        }

      private:
        [[nodiscard]] NumberParts const& partsOf(ExpansionIteration iteration) const noexcept
        {
            return iteration == ExpansionIteration::PoppedParts ? _poppedParts : _body.partsOf(iteration);
        }

        OsHardeningRow const* _hardening;
        int64_t _frameBytes;
        uint64_t _popped;
        NumberParts _poppedParts {};
        StackAllocation _body;
        ExpansionFacts _facts;
    };

    /// What the trampoline saves of the host's registers, from its convention row: every General register it
    /// preserves but x29 (the frame record's), then every Float one, in register order; one word each.
    [[nodiscard]] std::pmr::vector<PhysicalRegister> hostSavesOf(std::pmr::memory_resource& memory)
    {
        auto const& host = pseudoRows::Host;
        auto saves = std::pmr::vector<PhysicalRegister> { &memory };
        for (auto const registerClass: { RegisterClass::General, RegisterClass::Float })
            for (auto const number: std::views::iota(uint8_t { 0 }, uint8_t { RegistersPerFile }))
                if (auto const saved = PhysicalRegister { .registerClass = registerClass, .number = number };
                    saved != physical(GeneralRegister::FramePointer) && host.calleeSaved.contains(saved))
                    saves.push_back(saved);
        return saves;
    }

    /// The trampoline's frame: the record, then the saves, a multiple of 16 (x19–x28 and d8–d15 are 18
    /// words: 160 bytes in all).
    [[nodiscard]] int64_t trampolineFrameBytes(std::span<PhysicalRegister const> saves) noexcept
    {
        return roundUp(static_cast<int64_t>(FrameRecordBytes)
                       + (WordBytes * static_cast<int64_t>(saves.size())));
    }

    /// A run of the host's registers the trampoline's frame saves by one instruction: two adjacent ones of
    /// one file, or one alone.
    struct HostSaveRun
    {
        PhysicalRegister first; ///< The first, or only, one.
        bool isPaired = false;  ///< Whether the next one is with it.
        int64_t offset = 0;     ///< The first one's slot, from the frame record.
    };

    /// The runs of @p saves in the trampoline's frame, those alone that @p isWanted takes: a word each past
    /// the frame record, in order.
    template <typename Wanted>
    [[nodiscard]] std::pmr::vector<HostSaveRun> saveRunsOf(std::span<PhysicalRegister const> saves,
                                                           Wanted const& isWanted,
                                                           std::pmr::memory_resource& memory)
    {
        auto runs = std::pmr::vector<HostSaveRun> { &memory };
        for (auto const [index, saved]: core::views::enumerate(saves))
        {
            if (!isWanted(saved))
                continue;
            auto const offset =
                static_cast<int64_t>(FrameRecordBytes) + (WordBytes * static_cast<int64_t>(index));
            if (!runs.empty())
                if (auto& last = runs.back();
                    !last.isPaired && last.first.registerClass == saved.registerClass
                    && last.first.number + 1 == saved.number && last.offset + WordBytes == offset)
                {
                    last.isPaired = true;
                    continue;
                }
            runs.push_back(HostSaveRun { .first = saved, .offset = offset });
        }
        return runs;
    }

    /// The labels a routine that enters a function names: the module's trap exit, and the return both ways
    /// out of the trampoline share.
    struct EntryLabels
    {
        LocalLabel trapExit {};         ///< FunctionLabel::TrapExit.
        LocalLabel trampolineReturn {}; ///< FunctionLabel::TrampolineReturn.
    };

    /// What the entry trampoline and its trap exit read: the trampoline's frame with its saves, and their
    /// labels.
    class TrampolineFrame: public RoutineFrame
    {
      public:
        /// The trampoline's frame, or that of a routine of its shape with @p bodyBytes below it.
        TrampolineFrame(OsHardeningRow const& hardening,
                        std::span<PhysicalRegister const> saves,
                        EntryLabels labels,
                        std::pmr::memory_resource& memory,
                        uint64_t bodyBytes = 0,
                        uint64_t poppedBytes = 0,
                        ExpansionFacts facts = {}):
            RoutineFrame { hardening, trampolineFrameBytes(saves), bodyBytes, poppedBytes, facts, memory },
            _labels { labels },
            _saved { saveRunsOf(
                saves, [](PhysicalRegister) { return true; }, memory) },
            _restored { _saved, &memory }
        {
        }

        [[nodiscard]] std::size_t saveCountOf(ExpansionIteration iteration) const noexcept
        {
            return walksSaves(iteration) ? runsOf(iteration).size() : partCountOf(iteration);
        }

        [[nodiscard]] ExpansionFacts saveFacts(ExpansionElement element) const noexcept
        {
            auto facts = ExpansionFacts {};
            if (!walksSaves(element.iteration))
                return facts;
            auto const& run = runsOf(element.iteration)[element.index];
            if (run.isPaired)
                facts = facts.with(ExpansionFact::PairedElement);
            if (run.first.registerClass == RegisterClass::Float)
                facts = facts.with(ExpansionFact::FloatElement);
            return facts;
        }

        /// @return Of a run of saves its first register, its second (part 1) or its slot's offset (part 2).
        [[nodiscard]] MachineOperand saveOperand(ExpansionElement element) const noexcept
        {
            if (!walksSaves(element.iteration))
                return partOperand(element);
            auto const& run = runsOf(element.iteration)[element.index];
            if (element.part == 2)
                return immediate(run.offset);
            return operandOf(
                PhysicalRegister { .registerClass = run.first.registerClass,
                                   .number = static_cast<uint8_t>(run.first.number + element.part) });
        }

        [[nodiscard]] MachineOperand elementAddress(ExpansionElement element) const noexcept
        {
            return at(GeneralRegister::StackPointer, runsOf(element.iteration)[element.index].offset);
        }

        [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t /*index*/) const noexcept
        {
            ISOLINE_PRECONDITION(label == machine::FunctionLabel::TrapExit
                                 || label == machine::FunctionLabel::TrampolineReturn);
            return label == machine::FunctionLabel::TrapExit ? _labels.trapExit : _labels.trampolineReturn;
        }

      protected:
        /// Restores only @p runs on the way out.
        void restoreOnly(std::pmr::vector<HostSaveRun> runs) { _restored = std::move(runs); }

        [[nodiscard]] static constexpr bool walksSaves(ExpansionIteration iteration) noexcept
        {
            return iteration == ExpansionIteration::SavedRegisters
                   || iteration == ExpansionIteration::RestoredRegisters;
        }

      private:
        [[nodiscard]] std::span<HostSaveRun const> runsOf(ExpansionIteration iteration) const noexcept
        {
            return iteration == ExpansionIteration::SavedRegisters ? _saved : _restored;
        }

        EntryLabels _labels;
        std::pmr::vector<HostSaveRun> _saved;
        std::pmr::vector<HostSaveRun> _restored;
    };

    /// What the entry trampoline and its trap exit read: the trampoline's frame alone.
    class TrampolineTrait: public TrampolineFrame
    {
      public:
        using TrampolineFrame::TrampolineFrame;

        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept { return frameFormOf(form); }

        [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept { return frameImmediate(which); }

        [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
        {
            return frameOperand(which);
        }

        [[nodiscard]] std::size_t countOf(ExpansionIteration iteration) const noexcept
        {
            return saveCountOf(iteration);
        }

        [[nodiscard]] ExpansionFacts elementFacts(ExpansionElement element) const noexcept
        {
            return saveFacts(element);
        }

        [[nodiscard]] MachineOperand element(ExpansionElement element) const noexcept
        {
            return saveOperand(element);
        }
    };

    /// Where an entry adapter keeps what it passes and receives, from sp up: the stack arguments, the result
    /// area, the cells' address, the function's code.
    struct AdapterLayout
    {
        machine::CallAssignment assignment; ///< The internal convention's placement of the type.
        std::pmr::vector<Type> parameters;  ///< The parameters' types.
        std::pmr::vector<Type> results;     ///< The results' types.
        int64_t resultArea = 0;             ///< Where the result area begins: past the stack arguments.
        int64_t valuesSlot = 0;             ///< The cells' address's slot.
        int64_t functionSlot = 0;           ///< The function's code's slot.
        int64_t frameBytes = 0;             ///< The whole body, below the frame record, aligned.

        /// The stack arguments and the result area, aligned: what the frame takes beyond its two slots.
        [[nodiscard]] int64_t areaBytes() const noexcept
        {
            return roundUp(resultArea + static_cast<int64_t>(assignment.results.memoryBytes));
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
        auto assignment = machine::assignCall(pseudoRows::Internal, parameters, results, memory);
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

    /// What an entry adapter's row reads: its signature's values between their cells and where the internal
    /// convention puts them, and its frame's two slots.
    class EntryAdapterTrait: public RoutineFrame
    {
      public:
        EntryAdapterTrait(OsHardeningRow const& hardening,
                          AdapterLayout const& layout,
                          std::pmr::memory_resource& memory):
            RoutineFrame { hardening,
                           static_cast<int64_t>(FrameRecordBytes),
                           static_cast<uint64_t>(layout.frameBytes),
                           layout.assignment.arguments.memoryBytes,
                           {},
                           memory },
            _layout { &layout },
            _hidden { layout.assignment.arguments.locations.size() - layout.parameters.size() }
        {
        }

        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept { return frameFormOf(form); }

        [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept { return frameImmediate(which); }

        [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
        {
            return frameOperand(which);
        }

        [[nodiscard]] std::size_t countOf(ExpansionIteration iteration) const noexcept
        {
            switch (iteration)
            {
                case ExpansionIteration::RoutineInputs: return 2;
                case ExpansionIteration::RoutineFunction:
                case ExpansionIteration::RoutineCells: return 1;
                case ExpansionIteration::ResultAreaBase:
                    return _layout->assignment.resultPointer.has_value() ? 1 : 0;
                case ExpansionIteration::Parameters: return _layout->parameters.size();
                case ExpansionIteration::ResultCells: return _layout->results.size();
                default: return partCountOf(iteration);
            }
        }

        [[nodiscard]] ExpansionFacts elementFacts(ExpansionElement element) const
        {
            if (element.iteration == ExpansionIteration::ResultAreaBase)
                return resultArea().facts();
            if (!isPlaced(element.iteration))
                return {};
            auto const facts = placed(element).facts();
            return hasCell(element.iteration) ? facts.unitedWith(cellFacts(element.index)) : facts;
        }

        [[nodiscard]] uint16_t elementForm(uint16_t form, ExpansionElement element) const
        {
            auto const type = placed(element).type;
            auto const which = static_cast<CallForm>(form - machine::ExpansionTableFormBase);
            switch (which)
            {
                case CallForm::LoadCell: return std::to_underlying(valueFormOf(type).load);
                case CallForm::StoreCell: return std::to_underlying(valueFormOf(type).store);
                default: return std::to_underlying(slotForm(which, type));
            }
        }

        [[nodiscard]] MachineOperand element(ExpansionElement element) const
        {
            if (element.iteration == ExpansionIteration::ResultAreaBase)
                return resultArea().operandOf(static_cast<AddressPart>(element.part));
            if (!isPlaced(element.iteration))
                return partOperand(element);
            switch (auto const part = static_cast<CallElement>(element.part))
            {
                case CallElement::Cell: return cellAt(element.index);
                case CallElement::CellHigh: return cellAt(element.index, 1);
                default: return placed(element).operand(part);
            }
        }

      private:
        [[nodiscard]] static constexpr bool hasCell(ExpansionIteration iteration) noexcept
        {
            return iteration == ExpansionIteration::Parameters
                   || iteration == ExpansionIteration::ResultCells;
        }

        [[nodiscard]] static constexpr bool isPlaced(ExpansionIteration iteration) noexcept
        {
            return hasCell(iteration) || iteration == ExpansionIteration::RoutineInputs
                   || iteration == ExpansionIteration::RoutineFunction
                   || iteration == ExpansionIteration::RoutineCells;
        }

        /// @return The value @p element is. An argument on the stack goes through x17: not x16, which its
        /// slot's address
        ///         past an access's reach is made in.
        [[nodiscard]] PlacedValue placed(ExpansionElement element) const
        {
            auto const kept = [](GeneralRegister value, int64_t slot) {
                return PlacedValue { .reg = arm64::physical(value), .offset = static_cast<uint64_t>(slot) };
            };
            auto const& assignment = _layout->assignment;
            switch (element.iteration)
            {
                case ExpansionIteration::RoutineInputs:
                    return element.index == 0 ? kept(AdapterValues, _layout->valuesSlot)
                                              : kept(AdapterFunction, _layout->functionSlot);
                case ExpansionIteration::RoutineFunction: return kept(FirstScratch, _layout->functionSlot);
                case ExpansionIteration::RoutineCells: return kept(Cells, _layout->valuesSlot);
                case ExpansionIteration::Parameters:
                    return placedAt(_layout->parameters[element.index],
                                    assignment.arguments.locations[_hidden + element.index],
                                    0,
                                    SecondScratch);
                default: break;
            }
            Require(element.iteration == ExpansionIteration::ResultCells);
            return placedAt(_layout->results[element.index],
                            assignment.results.locations[element.index],
                            static_cast<uint64_t>(_layout->resultArea),
                            FirstScratch);
        }

        [[nodiscard]] OffsetAddress resultArea() const
        {
            return OffsetAddress { GeneralRegister::X8,
                                   GeneralRegister::StackPointer,
                                   static_cast<uint64_t>(_layout->resultArea) };
        }

        AdapterLayout const* _layout;
        std::size_t
            _hidden; ///< The arguments' locations before the first parameter's: the result area's pointer's.
    };

    /// Checks the trampoline or an entry adapter, emitted into @p buffer from @p start with the labels at
    /// @p bound, against @p row, as encode() checks a function: its entry is a target of @p kind. The
    /// trampoline is the same for every module, and an adapter varies only by its FuncType, while where their
    /// hardening is placed (the entry, before the one ret) depends on neither: a failure is the backend's own
    /// bug, never the input's, so a Require, not a refusal.
    void verifyFixedHardening(machine::CodeBuffer const& buffer,
                              uint64_t start,
                              IndirectTarget kind,
                              std::span<uint64_t const> bound,
                              OsHardeningRow const& row,
                              std::pmr::memory_resource& memory)
    {
        auto const entry = std::to_array({ std::pair { start, kind } });
        Require(verifyEmittedHardening(buffer, start, entry, bound, row, memory).has_value());
    }

    [[nodiscard]] std::optional<TypedEntryLayout> typedLayoutOf(binary::FuncType const& type,
                                                                std::pmr::memory_resource& memory)
    {
        auto const typesOf = [&](std::span<binary::ValueType const> values) {
            auto types = std::pmr::vector<Type> { &memory };
            for (auto const& value: values)
                types.push_back(typeOf(value));
            return types;
        };
        return typedEntryLayoutOf(
            typesOf(type.params), typesOf(type.results), pseudoRows::Internal, pseudoRows::Host, memory);
    }

    /// What a typed entry's row reads: the trampoline's frame, its record's fields, and its arguments from
    /// the host's registers to the function's, straight or through its area.
    class TypedEntryTrait: public TrampolineFrame
    {
      public:
        TypedEntryTrait(OsHardeningRow const& hardening,
                        std::span<PhysicalRegister const> saves,
                        LocalLabel trapExit,
                        TypedEntryLayout const& layout,
                        std::pmr::memory_resource& memory):
            TypedEntryTrait { hardening, saves, trapExit, layout, movesInRegisters(layout), memory }
        {
        }

        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept { return frameFormOf(form); }

        [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept { return frameImmediate(which); }

        [[nodiscard]] std::size_t countOf(ExpansionIteration iteration) const noexcept
        {
            switch (iteration)
            {
                case ExpansionIteration::RegisterMoves: return _moves.size();
                case ExpansionIteration::HostArguments: return _isDirect ? 0 : _layout->host.locations.size();
                case ExpansionIteration::Parameters: return _isDirect ? 0 : _layout->parameters.size();
                case ExpansionIteration::ResultAreaBase:
                    return !_isDirect && _layout->internal.resultPointer.has_value() ? 1 : 0;
                case ExpansionIteration::ResultCells:
                    return _layout->result == TypedEntryResult::Cells ? _layout->results.size() : 0;
                default: return saveCountOf(iteration);
            }
        }

        [[nodiscard]] ExpansionFacts elementFacts(ExpansionElement element) const
        {
            switch (element.iteration)
            {
                case ExpansionIteration::HostArguments: {
                    auto const isPassed =
                        element.index == 0
                        || std::holds_alternative<PhysicalRegister>(_layout->host.locations[element.index]);
                    return isPassed ? ExpansionFacts { ExpansionFact::ElementInRegister } : ExpansionFacts {};
                } // uncovered(case-return-brace)
                case ExpansionIteration::Parameters: return parameter(element.index).facts();
                case ExpansionIteration::ResultCells:
                    return result(element.index).facts().unitedWith(cellFacts(element.index));
                case ExpansionIteration::ResultAreaBase: return resultArea().facts();
                default: return saveFacts(element);
            }
        }

        /// @return The form of @p form for @p element: a slot's or an area's word's by its register, a result
        /// cell's by its
        ///         type.
        [[nodiscard]] uint16_t elementForm(uint16_t form, ExpansionElement element) const
        {
            auto const which = static_cast<CallForm>(form - machine::ExpansionTableFormBase);
            if (element.iteration == ExpansionIteration::HostArguments)
                return std::to_underlying(slotForm(which, hostArgument(element.index).type));
            auto const isResult = element.iteration == ExpansionIteration::ResultCells;
            auto const type = isResult ? result(element.index).type : parameter(element.index).type;
            if (which == CallForm::StoreCell)
                return std::to_underlying(valueFormOf(type).store);
            return std::to_underlying(
                slotForm(which == CallForm::LoadCell ? CallForm::LoadSlot : which, type));
        }

        [[nodiscard]] MachineOperand element(ExpansionElement element) const
        {
            auto const part = static_cast<CallElement>(element.part);
            auto const isCell = part == CallElement::Cell || part == CallElement::CellHigh;
            switch (element.iteration)
            {
                case ExpansionIteration::RegisterMoves:
                    return reg(part == CallElement::Value ? _moves[element.index].to
                                                          : _moves[element.index].from);
                case ExpansionIteration::HostArguments:
                    return isCell ? callersSlot(element.index) : hostArgument(element.index).operand(part);
                case ExpansionIteration::Parameters:
                    return isCell ? at(GeneralRegister::StackPointer, wordAt(element.index + 1))
                                  : parameter(element.index).operand(part);
                case ExpansionIteration::ResultCells:
                    return isCell ? cellAt(element.index, part == CallElement::CellHigh ? 1 : 0)
                                  : result(element.index).operand(part);
                case ExpansionIteration::ResultAreaBase:
                    return resultArea().operandOf(static_cast<AddressPart>(element.part));
                default: return saveOperand(element);
            }
        }

        [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
        {
            auto const recordAt = [](std::size_t offset) {
                return at(Cells, static_cast<int64_t>(offset));
            };
            switch (static_cast<RoutineOperand>(which))
            {
                case RoutineOperand::RecordState: return recordAt(offsetof(TypedEntryRecord, state));
                case RoutineOperand::RecordContext: return recordAt(offsetof(TypedEntryRecord, context));
                case RoutineOperand::RecordFunction: return recordAt(offsetof(TypedEntryRecord, function));
                case RoutineOperand::RecordResults: return recordAt(offsetof(TypedEntryRecord, results));
                case RoutineOperand::RecordWord: return at(GeneralRegister::StackPointer, wordAt(0));
                default: return frameOperand(which);
            }
        }

      private:
        /// One argument moved from the host's register for it to the function's.
        struct ArgumentMove
        {
            GeneralRegister to;
            GeneralRegister from;
        };

        TypedEntryTrait(OsHardeningRow const& hardening,
                        std::span<PhysicalRegister const> saves,
                        LocalLabel trapExit,
                        TypedEntryLayout const& layout,
                        bool isDirect,
                        std::pmr::memory_resource& memory):
            TrampolineFrame { hardening,
                              saves,
                              EntryLabels { .trapExit = trapExit },
                              memory,
                              isDirect ? 0 : layout.areaBytes,
                              isDirect ? 0 : layout.internal.arguments.memoryBytes,
                              layout.result == TypedEntryResult::Cells
                                  ? ExpansionFacts { ExpansionFact::ResultsInCells }
                                  : ExpansionFacts {} },
            _layout { &layout },
            _isDirect { isDirect },
            _frameBytes { trampolineFrameBytes(saves) },
            _hidden { layout.internal.arguments.locations.size() - layout.parameters.size() },
            _moves { &memory }
        {
            // The record's register is the one the row reads it from.
            auto const* record = std::get_if<PhysicalRegister>(layout.host.locations.data());
            Require(record != nullptr && *record == arm64::physical(GeneralRegister::X0));
            // What the function's return did not give back: the pinned registers, which this entry set. The
            // internal convention preserves every other one the host's does.
            auto const isPinned = [](PhysicalRegister saved) {
                return saved == arm64::physical(ExecutionStateRegister)
                       || saved == arm64::physical(InstanceContextRegister);
            };
            for (auto const saved: saves)
                Require(isPinned(saved) || pseudoRows::Internal.calleeSaved.contains(saved));
            restoreOnly(saveRunsOf(saves, isPinned, memory));
            if (isDirect)
                addMoves();
        }

        /// Notes each argument's move straight to the function's register for it, but those in place already.
        void addMoves()
        {
            for (auto const [index, type]: core::views::enumerate(_layout->parameters))
            {
                auto const position = static_cast<std::size_t>(index);
                auto const from = std::get<PhysicalRegister>(_layout->host.locations[position + 1]);
                auto const to = std::get<PhysicalRegister>(_layout->internal.arguments.locations[position]);
                if (from == to)
                    continue;
                // Both conventions number their float registers alike and no general argument takes one.
                Require(!isFloatType(type));
                _moves.push_back(ArgumentMove { .to = static_cast<GeneralRegister>(to.number),
                                                .from = static_cast<GeneralRegister>(from.number) });
            }
        }

        /// @return The offset from sp of the area's word the host's argument @p index is kept in, the
        /// record's first.
        [[nodiscard]] int64_t wordAt(std::size_t index) const noexcept
        {
            return static_cast<int64_t>(_layout->wordsAt) + (WordBytes * static_cast<int64_t>(index));
        }

        /// @return The host's argument @p index, to its word: the record in x9 by now, one on the stack
        /// through x16.
        [[nodiscard]] PlacedValue hostArgument(std::size_t index) const noexcept
        {
            auto const* passed = std::get_if<PhysicalRegister>(&_layout->host.locations[index]);
            auto const source = passed != nullptr ? *passed : arm64::physical(FirstScratch);
            auto const value = index == 0 ? arm64::physical(Cells) : source;
            return PlacedValue { .reg = value,
                                 .type = value.registerClass == RegisterClass::Float ? Type::F64 : Type::I64,
                                 .offset = static_cast<uint64_t>(wordAt(index)) };
        }

        /// @return Where the caller's stack holds the host's argument @p index: past this frame, its record
        /// and saves.
        [[nodiscard]] MachineOperand callersSlot(std::size_t index) const
        {
            auto const offset = std::get<machine::StackOffset>(_layout->host.locations[index]).bytes;
            return at(GeneralRegister::FramePointer, _frameBytes + static_cast<int64_t>(offset));
        }

        [[nodiscard]] PlacedValue parameter(std::size_t index) const
        {
            return placedAt(_layout->parameters[index],
                            _layout->internal.arguments.locations[_hidden + index],
                            0,
                            SecondScratch);
        }

        [[nodiscard]] PlacedValue result(std::size_t index) const
        {
            return placedAt(_layout->results[index],
                            _layout->internal.results.locations[index],
                            _layout->resultArea,
                            FirstScratch);
        }

        [[nodiscard]] OffsetAddress resultArea() const
        {
            return OffsetAddress { GeneralRegister::X8, GeneralRegister::StackPointer, _layout->resultArea };
        }

        TypedEntryLayout const* _layout;
        bool _isDirect; ///< Whether every argument moves from register to register (movesInRegisters()).
        int64_t _frameBytes;
        std::size_t
            _hidden; ///< The arguments' locations before the first parameter's: the result area's pointer's.
        std::pmr::vector<ArgumentMove> _moves;
    };

    /// Where a host adapter keeps x8 beside its frame record, and a v128 result above the outcome's pair.
    constexpr auto PairBytes = int64_t { 16 };

    /// What a host adapter's row reads: its cost, its arguments' moves into the thunk's places, and its
    /// record's and the typed host frame's fields.
    class HostAdapterTrait: public RoutineFrame
    {
      public:
        /// The trait of the adapter of @p parameters to @p results, which @p assignment places under the
        /// internal convention and @p host as the thunk takes them, @p contextEntry its context callable's
        /// entry (FunctionLabel::ContextEntry), @p generic its way out to the generic path
        /// (FunctionLabel::HostGeneric).
        HostAdapterTrait(OsHardeningRow const& hardening,
                         std::span<Type const> parameters,
                         std::span<Type const> results,
                         machine::CallAssignment const& assignment,
                         machine::CallAssignment const& host,
                         LocalLabel contextEntry,
                         LocalLabel generic,
                         std::pmr::memory_resource& memory):
            RoutineFrame { hardening,
                           assignment.resultPointer.has_value() ? 2 * PairBytes : PairBytes,
                           0,
                           host.arguments.memoryBytes,
                           factsOf(parameters, results, assignment),
                           memory },
            _cost { parameters.size() + results.size() + 1 },
            _contextEntry { contextEntry },
            _generic { generic },
            _moves { &memory }
        {
            if (_cost >= WideCost)
                _costParts = NumberParts::synthesized(_cost, OperandWidth::X64, memory);
            auto const shift = uint64_t { host.arguments.memoryBytes }
                               + static_cast<uint64_t>(frameValue(machine::FrameQuantity::PushedBytes));
            addMoves(parameters, assignment, host, shift);
            if (results.size() != 1)
                return;
            auto const target = std::get<PhysicalRegister>(assignment.results.locations[0]);
            if (results[0] == Type::V128)
                // Both conventions return it in v0.
                Require(target == arm64::physical(FloatRegister::V0)
                        && std::get<PhysicalRegister>(host.results.locations[0]) == target);
            else
                _result = PlacedValue { .reg = target, .type = results[0] };
        }

        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
        {
            return form == routineRows::routineTable(RoutineForm::CostFirst) ? _costParts.firstForm()
                                                                             : frameFormOf(form);
        }

        [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept
        {
            switch (static_cast<RoutineImmediate>(which))
            {
                case RoutineImmediate::HostCost: return static_cast<int64_t>(_cost);
                case RoutineImmediate::OutcomeBytes: return outcomeBytes();
            }
            return frameImmediate(which);
        }

        [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
        {
            constexpr auto Stack = GeneralRegister::StackPointer;
            auto const frameAt = [](std::size_t offset) {
                return stateAt(ExecutionStateField::TypedHostFrame, static_cast<int64_t>(offset));
            };
            auto const recordAt = [](std::size_t offset) {
                return at(HostAdapterRecord, static_cast<int64_t>(offset));
            };
            auto const entryOf = [](RuntimeStub stub) {
                return at(FirstScratch,
                          static_cast<int64_t>(std::to_underlying(stub))
                              * static_cast<int64_t>(sizeof(void const*)));
            };
            switch (static_cast<RoutineOperand>(which))
            {
                case RoutineOperand::KeptAreaPointer: return at(Stack, PairBytes);
                case RoutineOperand::HostCostValue: return _costParts.firstOperand(1);
                case RoutineOperand::HostCostShift: return _costParts.firstOperand(2);
                case RoutineOperand::HostStatus:
                    return reg(returnsVector() ? GeneralRegister::X2 : GeneralRegister::X0);
                case RoutineOperand::HostCaller: return frameAt(offsetof(runtime::TypedHostFrame, caller));
                case RoutineOperand::HostVectorStatus:
                    return frameAt(offsetof(runtime::TypedHostFrame, vectorStatus));
                case RoutineOperand::RecordCallable:
                    return recordAt(offsetof(runtime::TypedHostRecord, callable));
                case RoutineOperand::RecordThunk: return recordAt(offsetof(runtime::TypedHostRecord, thunk));
                case RoutineOperand::PushOutcome: return at(Stack, -outcomeBytes());
                case RoutineOperand::PoppedOutcome: return at(Stack, outcomeBytes());
                case RoutineOperand::KeptVector: return at(Stack, PairBytes);
                case RoutineOperand::VectorZero: return operandOf(arm64::physical(FloatRegister::V0));
                case RoutineOperand::PollSlowEntry: return entryOf(RuntimeStub::PollSlow);
                case RoutineOperand::TypedHostFailedEntry: return entryOf(RuntimeStub::TypedHostFailed);
                default: return frameOperand(which);
            }
        }

        [[nodiscard]] std::size_t countOf(ExpansionIteration iteration) const noexcept
        {
            switch (iteration)
            {
                case ExpansionIteration::RegisterMoves: return _moves.size();
                case ExpansionIteration::ResultCells: return _result ? 1 : 0;
                case ExpansionIteration::ConstantParts: return _costParts.size();
                default: return partCountOf(iteration);
            }
        }

        [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t /*index*/) const noexcept
        {
            ISOLINE_PRECONDITION(label == machine::FunctionLabel::ContextEntry
                                 || label == machine::FunctionLabel::HostGeneric);
            return label == machine::FunctionLabel::ContextEntry ? _contextEntry : _generic;
        }

        [[nodiscard]] ExpansionFacts elementFacts(ExpansionElement element) const
        {
            if (element.iteration == ExpansionIteration::ResultCells)
                return _result->reg.registerClass == RegisterClass::General
                           ? ExpansionFacts { ExpansionFact::ElementGeneral }
                           : ExpansionFacts {};
            return element.iteration == ExpansionIteration::RegisterMoves ? _moves[element.index].facts()
                                                                          : ExpansionFacts {};
        }

        /// @return The form of @p form for @p element: a stack word's by its register, or the fmov of a
        /// float's bits, from
        ///         its register to a word or, for the result, back.
        [[nodiscard]] uint16_t elementForm(uint16_t form, ExpansionElement element) const
        {
            if (form == routineRows::routineTable(RoutineForm::MoveBits))
            {
                if (element.iteration == ExpansionIteration::ResultCells)
                    return std::to_underlying(_result->type == Type::F32 ? Mnemonic::FmovSW
                                                                         : Mnemonic::FmovDX);
                return std::to_underlying(_moves[element.index].type == Type::F32 ? Mnemonic::FmovWS
                                                                                  : Mnemonic::FmovXD);
            }
            return std::to_underlying(
                slotForm(static_cast<CallForm>(form - machine::ExpansionTableFormBase),
                         _moves[element.index].type == Type::V128 ? Type::V128 : Type::I64));
        }

        [[nodiscard]] MachineOperand element(ExpansionElement element) const
        {
            if (element.iteration == ExpansionIteration::ConstantParts)
                return _costParts.element(element);
            if (element.iteration == ExpansionIteration::ResultCells)
                return operandOf(_result->reg);
            if (element.iteration != ExpansionIteration::RegisterMoves)
                return partOperand(element);
            return _moves[element.index].operand(element.part);
        }

      private:
        /// The first cost past a compare's immediate.
        static constexpr auto WideCost = uint64_t { 4096 };

        /// One of the moves that pass the thunk its arguments: a register's from another or from a stack
        /// word, or to a stack word.
        struct HostMove
        {
            Type type;            ///< The parameter's.
            PhysicalRegister reg; ///< The register written, or stored.
            std::optional<PhysicalRegister>
                source {};        ///< The register it is from; none from or to the stack.
            uint64_t offset = 0;  ///< The stack word's offset from sp.
            bool isStore = false; ///< Whether it is to the stack.

            [[nodiscard]] ExpansionFacts facts() const
            {
                auto facts = ExpansionFacts {};
                if (type == Type::V128)
                    facts = facts.with(ExpansionFact::ElementVector);
                if (source)
                {
                    facts = facts.with(ExpansionFact::ElementInRegister);
                    return source->registerClass == RegisterClass::General
                               ? facts.with(ExpansionFact::ElementGeneral)
                               : facts;
                }
                if (isStore)
                    facts = facts.with(ExpansionFact::ElementStored);
                return isAddressed() ? facts.unitedWith(address().facts()) : facts;
            }

            [[nodiscard]] MachineOperand operand(int32_t part) const
            {
                if (part >= int32_t { std::to_underlying(AddressPart::Target) })
                    return address().operandOf(static_cast<AddressPart>(part));
                switch (static_cast<CallElement>(part))
                {
                    case CallElement::Value: return operandOf(reg);
                    case CallElement::Cell: Require(source.has_value()); return operandOf(*source);
                    default: break;
                }
                Require(static_cast<CallElement>(part) == CallElement::Slot);
                return isAddressed() ? at(SecondScratch)
                                     : at(GeneralRegister::StackPointer, static_cast<int64_t>(offset));
            }

            /// @return Whether its address is made in x17: a v128's always, a word's past an access's reach.
            [[nodiscard]] bool isAddressed() const noexcept
            {
                return type == Type::V128 || offset > ScaledUnits * 8;
            }

            [[nodiscard]] OffsetAddress address() const
            {
                return OffsetAddress { SecondScratch, GeneralRegister::StackPointer, offset };
            }
        };

        [[nodiscard]] static ExpansionFacts factsOf(std::span<Type const> parameters,
                                                    std::span<Type const> results,
                                                    machine::CallAssignment const& assignment) noexcept
        {
            auto facts = ExpansionFacts {};
            if (assignment.resultPointer)
                facts = facts.with(ExpansionFact::HiddenResult);
            if (results.size() == 1 && results[0] == Type::V128)
                facts = facts.with(ExpansionFact::VectorResult);
            if (parameters.size() + results.size() + 1 >= WideCost)
                facts = facts.with(ExpansionFact::LargeFrameCost);
            return facts;
        }

        [[nodiscard]] bool returnsVector() const noexcept
        {
            return facts().contains(ExpansionFact::VectorResult);
        }

        /// @return The bytes the thunk's outcome is kept in around a poll: x0 and x1, and a v128 result,
        /// which waits in v0,
        ///         which PollSlow may clobber.
        [[nodiscard]] int64_t outcomeBytes() const noexcept
        {
            return returnsVector() ? 2 * PairBytes : PairBytes;
        }

        /// Notes the moves of the arguments of @p parameters, from where @p assignment has them, its stack
        /// arguments
        /// @p shift above sp, to the thunk's places by @p host, past the callable and the frame, in an order
        /// in which none overwrites a source yet to be read.
        void addMoves(std::span<Type const> parameters,
                      machine::CallAssignment const& assignment,
                      machine::CallAssignment const& host,
                      uint64_t shift)
        {
            auto const hidden = assignment.arguments.locations.size() - parameters.size();
            auto const sourceOf = [&](std::size_t index) -> machine::ValueLocation const& {
                return assignment.arguments.locations[hidden + index];
            };
            auto const targetOf = [&](std::size_t index) -> machine::ValueLocation const& {
                return host.arguments.locations[index + 2];
            };
            auto const isGeneral = [](machine::ValueLocation const& location) {
                auto const* const passed = std::get_if<PhysicalRegister>(&location);
                return passed != nullptr && passed->registerClass == RegisterClass::General;
            };
            // Argument @p index into @p target from its source.
            auto const load = [&](PhysicalRegister target, std::size_t index) {
                auto move = HostMove { .type = parameters[index], .reg = target };
                if (auto const* const passed = std::get_if<PhysicalRegister>(&sourceOf(index)))
                {
                    if (parameters[index] == Type::V128 && *passed == target)
                        return;
                    move.source = *passed;
                }
                else
                    move.offset = shift + std::get<machine::StackOffset>(sourceOf(index)).bytes;
                _moves.push_back(move);
            };
            auto const indices = std::views::iota(std::size_t { 0 }, parameters.size());
            // The words the thunk takes on the stack, every source still in place: through x16, or v16.
            for (auto const index: indices)
                if (auto const* const slot = std::get_if<machine::StackOffset>(&targetOf(index)))
                {
                    auto const through = parameters[index] == Type::V128 ? arm64::physical(FloatRegister::V16)
                                                                         : arm64::physical(FirstScratch);
                    load(through, index);
                    _moves.push_back(HostMove {
                        .type = parameters[index], .reg = through, .offset = slot->bytes, .isStore = true });
                }
            // General registers to general registers, the highest first: a word's register is past its
            // parameter's, which the two words in front (callable, frame) and every earlier word push up, so
            // none is overwritten before it is read.
            for (auto const index: indices | std::views::reverse)
                if (isGeneral(sourceOf(index)) && isGeneral(targetOf(index)))
                {
                    auto const target = std::get<PhysicalRegister>(targetOf(index));
                    Require(target.number > std::get<PhysicalRegister>(sourceOf(index)).number);
                    load(target, index);
                }
            // Floats and stack arguments into the general registers left: their sources are no general
            // register.
            for (auto const index: indices)
                if (isGeneral(targetOf(index)) && !isGeneral(sourceOf(index)))
                    load(std::get<PhysicalRegister>(targetOf(index)), index);
            // V128s into their vector registers, the lowest first: a V128's register is at or below its
            // parameter's, which every float before it pushes up in the internal convention and not in the
            // thunk's, so none is overwritten before it is read; the floats left for words above.
            for (auto const index: indices)
            {
                auto const* const target = std::get_if<PhysicalRegister>(&targetOf(index));
                if (parameters[index] != Type::V128 || target == nullptr)
                    continue;
                if (auto const* const source = std::get_if<PhysicalRegister>(&sourceOf(index)))
                    Require(target->number <= source->number);
                load(*target, index);
            }
        }

        uint64_t _cost;            ///< Its call's cost in stack values: its parameters, results and frame.
        NumberParts _costParts {}; ///< The cost, where it is past an immediate.
        LocalLabel _contextEntry;  ///< Its context callable's entry, out of line.
        LocalLabel _generic;       ///< Its way out to the generic path, out of line.
        std::pmr::vector<HostMove> _moves;
        std::optional<PlacedValue> _result {}; ///< The one number it returns.
    };
} // namespace

void Arm64Target::emitEntryTrampoline(machine::CodeBuffer& buffer, machine::CodeLabel trapExit) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto const start = buffer.offset();
    auto assembler = BufferAssembler { buffer, {}, memory };
    auto const saves = hostSavesOf(memory);
    auto const labels = EntryLabels { .trapExit = localOf(trapExit), .trampolineReturn = assembler.label() };
    auto const trait = TrampolineTrait { hardeningFor(_description.abi), saves, labels, memory };
    expandCompiled<machine::ExpansionArraySteps<routineRows::EntryTrampolineRoutine>>(assembler, trait);
    assembler.bind(labels.trapExit);
    expandCompiled<machine::ExpansionArraySteps<routineRows::TrapExitRoutine>>(assembler, trait);
    buffer.closeFrame();
    verifyFixedHardening(
        buffer, start, IndirectTarget::Trampoline, assembler.boundOffsets(), _hardening, memory);
}

std::expected<void, CompileError> Arm64Target::emitEntryAdapter(binary::FuncType const& type,
                                                                machine::CodeBuffer& buffer) const
{
    // The adapter's frame keeps the largest frame a function's may take (Windows' alloc_l): a wide enough
    // signature under raised DecodeLimits passes it.
    if (auto checked = machine::checkLargestFrame(frameRule(), entryAdapterFrameBytes(type)); !checked)
        return checked;
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto const layout = adapterLayoutOf(type, memory);
    auto const start = buffer.offset();
    auto assembler = BufferAssembler { buffer, {}, memory };
    expandCompiled<machine::ExpansionArraySteps<routineRows::EntryAdapterRoutine>>(
        assembler, EntryAdapterTrait { hardeningFor(_description.abi), layout, memory });
    buffer.closeFrame();
    verifyFixedHardening(
        buffer, start, IndirectTarget::EntryAdapter, assembler.boundOffsets(), _hardening, memory);
    return {};
}

uint64_t Arm64Target::entryAdapterAreaBytes(binary::FuncType const& type) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    return static_cast<uint64_t>(adapterLayoutOf(type, memory).areaBytes());
}

uint64_t Arm64Target::entryAdapterFrameBytes(binary::FuncType const& type)
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    return FrameRecordBytes + static_cast<uint64_t>(adapterLayoutOf(type, memory).frameBytes);
}

void emitHostAdapter(IAssembler& assembler,
                     std::span<Type const> parameters,
                     std::span<Type const> results,
                     LocalLabel entry,
                     OsHardeningRow const& hardening,
                     std::pmr::memory_resource& memory)
{
    auto const assignment = machine::assignCall(pseudoRows::Internal, parameters, results, memory);
    // thunk(callable, frame, arguments...), each number a 64-bit word, each V128 a native vector
    // (runtime::typed::NativeVector); a V128 result comes back in v0 (ISOLINE_TYPED_HOST_NATIVE_VECTORS).
    auto thunkTypes = std::pmr::vector<Type>(2, Type::I64, &memory);
    for (auto const type: parameters)
        thunkTypes.push_back(type == Type::V128 ? Type::V128 : Type::I64);
    auto const vectorResult = results.size() == 1 && results[0] == Type::V128;
    auto const thunkResults = vectorResult ? std::pmr::vector<Type>({ Type::V128 }, &memory)
                                           : std::pmr::vector<Type>({ Type::I64, Type::I64 }, &memory);
    auto const host = machine::assignCall(pseudoRows::Host, thunkTypes, thunkResults, memory);
    // The frame starts at the entry, before its signing.
    assembler.bind(entry);
    auto const contextEntry = assembler.label();
    auto const generic = assembler.label();
    expandCompiled<machine::ExpansionArraySteps<routineRows::HostAdapterRoutine>>(
        assembler,
        HostAdapterTrait { hardening, parameters, results, assignment, host, contextEntry, generic, memory });
}

void Arm64Target::emitHostAdapter(std::span<intermediate::Type const> parameters,
                                  std::span<intermediate::Type const> results,
                                  machine::CodeBuffer& buffer,
                                  machine::CodeLabel label) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto const& hardening = hardeningFor(_description.abi);
    auto const emitAdapter = [&](IAssembler& assembler, LocalLabel entry) {
        arm64::emitHostAdapter(assembler, parameters, results, entry, hardening, memory);
    };
    // Its out-of-line paths lie past the arguments' and results' moves, which grow with the signature: a
    // branch to one is relaxed where a large adapter puts it past the branch's reach (tbnz's 32 KiB).
    auto const farForms = layoutStubBranches(emitAdapter, memory);
    auto buffered = BufferAssembler { buffer, {}, memory };
    auto assembler = FarBranchAssembler { buffered, farForms, nullptr };
    emitAdapter(assembler, localOf(label));
}

bool Arm64Target::hasTypedEntry(binary::FuncType const& type) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    return typedLayoutOf(type, memory).has_value();
}

void Arm64Target::emitTypedEntry(binary::FuncType const& type,
                                 machine::CodeBuffer& buffer,
                                 machine::CodeLabel trapExit) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto const layout = typedLayoutOf(type, memory);
    Require(layout.has_value()); // hasTypedEntry()
    auto const start = buffer.offset();
    auto assembler = BufferAssembler { buffer, {}, memory };
    auto const saves = hostSavesOf(memory);
    expandCompiled<machine::ExpansionArraySteps<routineRows::TypedEntryRoutine>>(
        assembler,
        TypedEntryTrait { hardeningFor(_description.abi), saves, localOf(trapExit), *layout, memory });
    buffer.closeFrame();
    verifyFixedHardening(
        buffer, start, IndirectTarget::Trampoline, assembler.boundOffsets(), _hardening, memory);
}

} // namespace isoline::compiler::arm64
