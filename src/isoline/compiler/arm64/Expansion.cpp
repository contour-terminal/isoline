// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/Expansion.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <span>
#include <utility>
#include <variant>

#include <isoline/compiler/arm64/FrameRows.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using machine::Location;
    using machine::LocationKind;
    using machine::MachineOperand;
    using machine::MemoryOperand;
    using machine::RegisterClass;
    using machine::RegisterName;
    using machine::RegisterOperand;

    /// The register a scratch row of the expansions names.
    MachineOperand reg(GeneralRegister general)
    {
        return RegisterOperand { .name = RegisterName::of(physical(general)) };
    }

    MachineOperand immediate(int64_t value)
    {
        return machine::Immediate { .value = value };
    }

    /// The slot address scratch: a slot's address past the scaled offset's reach.
    constexpr auto AddressScratch = GeneralRegister::X16;

    /// The value scratch: a slot-to-slot move's word, the probe loop's page count.
    constexpr auto ValueScratch = GeneralRegister::X17;

    /// The bytes of a slot's word: what a slot's scaled 12-bit offset counts in.
    constexpr auto SlotBytes = uint32_t { 8 };

    /// The most units a scaled 12-bit offset counts: a slot's word, or a vector slot's 16 bytes.
    constexpr auto ScaledUnits = uint32_t { 4095 };

    /// One move of a slot's word, by its register's file and its direction: the row it is.
    struct SlotAccessRow
    {
        RegisterClass registerClass; ///< The register's file.
        Mnemonic load;               ///< ldr of it.
        Mnemonic store;              ///< str of it.
    };

    constexpr auto SlotAccessTable = std::to_array<SlotAccessRow>({
        { .registerClass = RegisterClass::General, .load = Mnemonic::LdrX, .store = Mnemonic::StrX },
        { .registerClass = RegisterClass::Float, .load = Mnemonic::LdrD, .store = Mnemonic::StrD },
    });

    SlotAccessRow const& slotAccessOf(RegisterClass registerClass)
    {
        auto const found = std::ranges::find(SlotAccessTable, registerClass, &SlotAccessRow::registerClass);
        Require(found != SlotAccessTable.end());
        return *found;
    }

    /// The memory operand of slot @p offset: [sp, #offset]; past the scaled reach [x16, #low] after
    /// `add x16, sp, #high, lsl #12`; and past 16 MiB, which that add's 12 bits shifted by 12 reach, [x16]
    /// after the offset's halfwords in w16 (movz, movk) and `add x16, sp, w16, uxtw`.
    MachineOperand slotAddress(IAssembler& assembler,
                               uint32_t offset,
                               machine::ValueWidth width = machine::ValueWidth::Word)
    {
        Require(offset % SlotBytes == 0); // slots are whole words
        // A vector's ldr q and str q scale their offset by 16: an offset that is no multiple of it (a value
        // the entry adapter moves from a result area at a word's offset) is addressed whole through x16.
        auto const scale = machine::bytesOf(width);
        auto const scaled = offset % scale == 0;
        auto const stackPointer = RegisterName::of(physical(GeneralRegister::StackPointer));
        if (scaled && offset <= ScaledUnits * scale)
            return MemoryOperand { .base = stackPointer, .displacement = offset };
        auto const address = RegisterName::of(physical(AddressScratch));
        auto const high = offset >> 12;
        if (high <= 0xFFF && scaled)
        {
            auto const add = std::to_array(
                { reg(AddressScratch), reg(GeneralRegister::StackPointer), immediate(high), immediate(1) });
            assembler.emit(Mnemonic::AddImmediateX, add);
            return MemoryOperand { .base = address, .displacement = offset & 0xFFF };
        }
        auto const low = std::to_array({ reg(AddressScratch), immediate(offset & 0xFFFF), immediate(0) });
        assembler.emit(Mnemonic::MovzW, low);
        auto const upper = std::to_array({ reg(AddressScratch), immediate(offset >> 16), immediate(1) });
        assembler.emit(Mnemonic::MovkW, upper);
        auto const add = std::to_array({ reg(AddressScratch),
                                         reg(GeneralRegister::StackPointer),
                                         reg(AddressScratch),
                                         immediate(UnsignedExtendWord) });
        assembler.emit(Mnemonic::AddExtendedX, add);
        return MemoryOperand { .base = address };
    }

    /// The register operand of register location @p location.
    MachineOperand registerOf(Location const& location)
    {
        Require(location.kind == LocationKind::Register);
        return RegisterOperand { .name = RegisterName::of(location.physicalRegister()) };
    }

    /// Loads slot @p offset into @p target, of @p registerClass.
    void load(IAssembler& assembler,
              MachineOperand const& target,
              RegisterClass registerClass,
              uint32_t offset)
    {
        auto const operands = std::to_array({ target, slotAddress(assembler, offset) });
        assembler.emit(slotAccessOf(registerClass).load, operands);
    }

    /// Loads the vector slot @p offset (16 bytes) into Float register @p target: ldr q.
    void loadVector(IAssembler& assembler, MachineOperand const& target, uint32_t offset)
    {
        auto const operands =
            std::to_array({ target, slotAddress(assembler, offset, machine::ValueWidth::Vector) });
        assembler.emit(Mnemonic::LdrQ, operands);
    }

    /// Stores Float register @p source's 16 bytes into the vector slot @p offset: str q.
    void storeVector(IAssembler& assembler, MachineOperand const& source, uint32_t offset)
    {
        auto const operands =
            std::to_array({ source, slotAddress(assembler, offset, machine::ValueWidth::Vector) });
        assembler.emit(Mnemonic::StrQ, operands);
    }

    /// Stores @p source, of @p registerClass, into slot @p offset.
    void store(IAssembler& assembler,
               MachineOperand const& source,
               RegisterClass registerClass,
               uint32_t offset)
    {
        auto const operands = std::to_array({ source, slotAddress(assembler, offset) });
        assembler.emit(slotAccessOf(registerClass).store, operands);
    }

    /// The Immediate of @p operand (Require: one).
    int64_t immediateOf(MachineOperand const& operand)
    {
        auto const* value = std::get_if<machine::Immediate>(&operand);
        Require(value != nullptr);
        return value->value;
    }

    /// What a constant's slots are (Pseudo::MoveConstant's row, #541's L3): its operands (register, value,
    /// width) and the instructions synthesizeConstant() gives of its value at its width.
    class ConstantTrait
    {
      public:
        ConstantTrait(std::span<MachineOperand const> operands, std::pmr::memory_resource& memory):
            _operands { operands },
            _width { static_cast<OperandWidth>(immediateOf(operands[2])) },
            _parts { NumberParts::synthesized(
                static_cast<uint64_t>(immediateOf(operands[1])) & maskOf(_width), _width, memory) }
        {
        }

        [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

        /// @return Its first instruction's Mnemonic, or movk at its width.
        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
        {
            if (form == expansionRows::table(ConstantForm::First))
                return _parts.firstForm();
            ISOLINE_PRECONDITION(form == expansionRows::table(ConstantForm::Rest));
            return _width == OperandWidth::W32 ? Mnemonic::MovkW : Mnemonic::MovkX;
        }

        /// @return An operand of its first instruction.
        [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
        {
            return _parts.firstOperand(
                static_cast<ConstantOperand>(which) == ConstantOperand::FirstValue ? 1 : 2);
        }

        /// @return How many movk follow the first instruction.
        [[nodiscard]] std::size_t countOf(machine::ExpansionIteration iteration) const noexcept
        {
            ISOLINE_PRECONDITION(iteration == machine::ExpansionIteration::ConstantParts);
            return _parts.size();
        }

        /// @return A movk's halfword or shift.
        [[nodiscard]] MachineOperand element(machine::ExpansionElement element) const noexcept
        {
            return _parts.element(element);
        }

      private:
        std::span<MachineOperand const> _operands;
        OperandWidth _width;
        NumberParts _parts;
    };

    /// What a stack allocation's slots are (Pseudo::AllocateStack's row and FrameRows.def's Allocation,
    /// #541's L3): the allocation's, sp, x16, x17 and the zero register.
    class AllocationTrait
    {
      public:
        explicit AllocationTrait(StackAllocation const& allocation) noexcept: _allocation { &allocation } {}

        [[nodiscard]] machine::ExpansionFacts facts() const noexcept { return _allocation->facts(); }

        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
        {
            return machine::isExpansionTableForm(form) ? _allocation->formOf(form)
                                                       : static_cast<Mnemonic>(form);
        }

        /// @return sp, x16 (Scratch 0) or x17 (Scratch 1).
        [[nodiscard]] static MachineOperand role(machine::ExpansionRole role, uint8_t index) noexcept
        {
            if (role == machine::ExpansionRole::StackPointer)
                return reg(GeneralRegister::StackPointer);
            ISOLINE_PRECONDITION(role == machine::ExpansionRole::Scratch && index < 2);
            return reg(index == 0 ? AddressScratch : ValueScratch);
        }

        [[nodiscard]] static MachineOperand zero() noexcept { return reg(GeneralRegister::Zero); }

        /// @return Its bytes.
        [[nodiscard]] int64_t frameValue(machine::FrameQuantity quantity) const noexcept
        {
            ISOLINE_PRECONDITION(quantity == machine::FrameQuantity::AllocatedBytes);
            return static_cast<int64_t>(_allocation->allocatedBytes());
        }

        [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
        {
            return _allocation->tableOperand(which);
        }

        [[nodiscard]] std::size_t countOf(machine::ExpansionIteration iteration) const noexcept
        {
            return _allocation->partsOf(iteration).size();
        }

        [[nodiscard]] MachineOperand element(machine::ExpansionElement element) const noexcept
        {
            return _allocation->partsOf(element.iteration).element(element);
        }

      private:
        StackAllocation const* _allocation;
    };

    /// Emits pseudo-instruction @p pseudo of instruction @p instruction with @p operands: a frame-free one
    /// here, every other through @p lowering.
    void expandPseudo(IAssembler& assembler,
                      uint32_t instruction,
                      Pseudo pseudo,
                      std::span<MachineOperand const> operands,
                      std::pmr::memory_resource& memory,
                      IPseudoExpander* lowering)
    {
        switch (pseudo)
        {
            case Pseudo::MoveConstant:
                Require(operands.size() == 3);
                expandCompiled<ExpansionRowSteps<Pseudo::MoveConstant>>(assembler,
                                                                        ConstantTrait { operands, memory });
                return;
            case Pseudo::AllocateStack:
                Require(operands.size() == 1);
                allocateStack(assembler,
                              static_cast<uint64_t>(immediateOf(operands[0])),
                              memory,
                              UnwindRecording::Omitted);
                return;
            case Pseudo::ExclusiveReadModifyWrite:
            case Pseudo::ExclusiveCompareExchange: expandExclusiveLoop(assembler, pseudo, operands); return;
            case Pseudo::Entry:
            case Pseudo::LoadIncomingGeneral:
            case Pseudo::LoadIncomingFloat:
            case Pseudo::LoadIncomingVector:
            case Pseudo::LoadVectorConstant:
            case Pseudo::Poll:
            case Pseudo::PollCountdown:
            case Pseudo::PollStored:
            case Pseudo::TrapIf:
            case Pseudo::TrapIfSubject:
            case Pseudo::TrapIfPending:
            case Pseudo::TrapIfZero:
            case Pseudo::TrapIfZeroSubject:
            case Pseudo::Trap:
            case Pseudo::Switch:
            case Pseudo::Return:
            case Pseudo::CallDirect:
            case Pseudo::CallDispatched:
            case Pseudo::TailCallDirect:
            case Pseudo::TailCallDispatched:
            case Pseudo::CallStub:
            case Pseudo::RestoreInstanceContext:
            case Pseudo::ThrowExit:
                Require(lowering
                        != nullptr); // a function of the frame's pseudo-instructions has its lowering
                lowering->expand(assembler, instruction, pseudo, operands);
                return;
        }
    }

    /// The block a relaxable branch's LabelOperand names.
    machine::BlockId targetOf(std::span<MachineOperand const> operands)
    {
        for (auto const& operand: operands)
            if (auto const* label = std::get_if<machine::LabelOperand>(&operand))
                return label->block;
        Require(false); // RelaxationTable's static_assert holds every relaxable row to a label field
        return {};      // uncovered(relaxable-without-label)
    }
} // namespace

void SizingAssembler::emit(Mnemonic /*mnemonic*/, std::span<machine::MachineOperand const> /*operands*/)
{
    _offset += 4;
}

void SizingAssembler::emitCode(std::span<std::byte const> code)
{
    Require(code.size() % 4 == 0);
    _offset += code.size();
}

void SizingAssembler::branchTo(Mnemonic /*mnemonic*/,
                               std::span<machine::MachineOperand const> /*operands*/,
                               LocalLabel /*target*/)
{
    _offset += 4;
}

void SizingAssembler::farBranchTo(Mnemonic mnemonic,
                                  std::span<machine::MachineOperand const> operands,
                                  LocalLabel target)
{
    branchTo(mnemonic, operands, target);
}

LocalLabel SizingAssembler::label()
{
    return LocalLabel { _labels++ };
}

void SizingAssembler::bind(LocalLabel /*label*/)
{
}

void SizingAssembler::bindBlock(machine::BlockId /*block*/)
{
}

void SizingAssembler::tableEntryTo(machine::BlockId /*block*/, LocalLabel /*anchor*/)
{
    _offset += 4;
}

void SizingAssembler::recordFrame(ReturnAddressSigning /*signing*/)
{
}

void SizingAssembler::recordUnwind(UnwindOperation /*operation*/,
                                   uint8_t /*registerNumber*/,
                                   uint32_t /*size*/)
{
}

void SizingAssembler::recordReturnAddress(uint32_t /*instruction*/)
{
}

BufferAssembler::BufferAssembler(machine::CodeBuffer& buffer,
                                 std::span<machine::CodeLabel const> blockLabels,
                                 std::pmr::memory_resource& memory) noexcept:
    BufferAssembler { buffer, blockLabels, {}, memory }
{
}

BufferAssembler::BufferAssembler(machine::CodeBuffer& buffer,
                                 std::span<machine::CodeLabel const> blockLabels,
                                 std::span<uint32_t const> blockOffsets,
                                 std::pmr::memory_resource& memory) noexcept:
    _buffer { &buffer },
    _blockLabels { blockLabels },
    _blockOffsets { blockOffsets },
    _boundOffsets { &memory }
{
}

void BufferAssembler::emit(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands)
{
    auto const encoded = encode(mnemonic, operands, EncodeLabels { .blocks = _blockLabels }, *_buffer);
    Require(encoded.has_value()); // what the expansions emit, the encoder takes
}

void BufferAssembler::emitCode(std::span<std::byte const> code)
{
    Require(code.size() % 4 == 0);
    for (auto const byte: code)
        _buffer->emitLittleEndian(std::to_integer<uint64_t>(byte), 1);
}

void BufferAssembler::branchTo(Mnemonic mnemonic,
                               std::span<machine::MachineOperand const> operands,
                               LocalLabel target)
{
    // The local label is the only one encode() is given, so the LabelOperand standing in names it as block 0.
    auto const label = std::to_array({ machine::CodeLabel { std::to_underlying(target) } });
    auto rewritten = std::array<MachineOperand, MaximumExplicitOperands> {};
    Require(operands.size() <= rewritten.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, operands.size()))
        rewritten[index] = std::holds_alternative<machine::LabelOperand>(operands[index])
                               ? MachineOperand { machine::LabelOperand {} }
                               : operands[index];
    auto const encoded = encode(
        mnemonic, std::span { rewritten }.first(operands.size()), EncodeLabels { .blocks = label }, *_buffer);
    Require(encoded.has_value());
}

void BufferAssembler::farBranchTo(Mnemonic mnemonic,
                                  std::span<machine::MachineOperand const> operands,
                                  LocalLabel target)
{
    branchTo(mnemonic, operands, target);
}

LocalLabel BufferAssembler::label()
{
    return LocalLabel { std::to_underlying(_buffer->createLabel()) };
}

void BufferAssembler::bind(LocalLabel label)
{
    _boundOffsets.push_back(_buffer->offset());
    _buffer->bind(machine::CodeLabel { std::to_underlying(label) });
}

void BufferAssembler::bindBlock(machine::BlockId block)
{
    if (!_blockOffsets.empty())
    {
        // The body starts where its first block's offset says; every block after it where the layout put it,
        // which the resolved table entries rely on.
        auto const laidOut = _blockOffsets[std::to_underlying(block)];
        if (!_bodyStart)
            _bodyStart = _buffer->offset() - laidOut;
        Require(_buffer->offset() == *_bodyStart + laidOut);
    }
    _boundOffsets.push_back(_buffer->offset());
    _buffer->bind(_blockLabels[std::to_underlying(block)]);
}

uint64_t BufferAssembler::offset() const noexcept
{
    return _buffer->offset();
}

void BufferAssembler::tableEntryTo(machine::BlockId block, LocalLabel anchor)
{
    // Resolved from the layout rather than a fixup per entry: a table of 65'520 entries would otherwise hold
    // as many fixups (40 bytes each) in a list that grows by doubling, past the label's compile weight.
    Require(_bodyStart.has_value()); // a table lies in a block, and its function was laid out
    auto const table = _buffer->labelOffset(machine::CodeLabel { std::to_underlying(anchor) });
    Require(table.has_value()); // bound before its entries
    auto const target = *_bodyStart + _blockOffsets[std::to_underlying(block)];
    auto const displacement = static_cast<int64_t>(target) - static_cast<int64_t>(*table);
    Require(displacement >= std::numeric_limits<int32_t>::min()
            && displacement <= std::numeric_limits<int32_t>::max());
    _buffer->emitData(static_cast<uint32_t>(static_cast<int32_t>(displacement)), 4);
}

void BufferAssembler::recordFrame(ReturnAddressSigning signing)
{
    _buffer->recordFrame(signing);
}

void BufferAssembler::recordReturnAddress(uint32_t instruction)
{
    _buffer->recordReturnAddress(instruction);
}

void BufferAssembler::recordUnwind(UnwindOperation operation, uint8_t registerNumber, uint32_t size)
{
    _buffer->recordUnwind(operation, registerNumber, size);
}

namespace
{
    /// The inverse of relaxable branch @p mnemonic with @p operands, to a label: the row and its operands,
    /// the condition inverted for a b.cond.
    struct InverseBranch
    {
        Mnemonic mnemonic;
        std::array<MachineOperand, MaximumExplicitOperands> operands;
        std::size_t count;

        [[nodiscard]] std::span<MachineOperand const> explicitOperands() const noexcept
        {
            return std::span { operands }.first(count);
        }
    };

    InverseBranch inverseOf(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands)
    {
        auto const relaxation = relaxationOf(mnemonic);
        Require(relaxation.has_value());
        auto inverted =
            InverseBranch { .mnemonic = relaxation->inverse, .operands = {}, .count = operands.size() };
        Require(operands.size() <= inverted.operands.size());
        std::ranges::copy(operands, inverted.operands.begin());
        if (relaxation->inversion == Inversion::Condition)
        {
            // al and nv have no inverse that does not branch (layoutBranches refuses them).
            auto const condition = inverse(static_cast<ConditionCode>(immediateOf(operands[0])));
            Require(condition.has_value());
            inverted.operands[0] = immediate(std::to_underlying(*condition));
        }
        return inverted;
    }

    /// Whether @p mnemonic with @p operands copies a whole register onto itself: orr xd, xzr, xd or
    /// fmov dd, dd, which change nothing (a W copy clears the upper word, so it is never one).
    [[nodiscard]] bool isSelfCopy(Mnemonic mnemonic, std::span<MachineOperand const> operands) noexcept
    {
        auto const nameAt = [&](std::size_t position) -> std::optional<machine::RegisterName> {
            if (position >= operands.size()
                || !std::holds_alternative<machine::RegisterOperand>(operands[position]))
                return std::nullopt; // uncovered(self-copy-of-a-non-register)
            return std::get<machine::RegisterOperand>(operands[position]).name;
        };
        if (mnemonic == Mnemonic::FmovD)
            return nameAt(0) && nameAt(0) == nameAt(1);
        if (mnemonic != Mnemonic::OrrX)
            return false;
        auto const zero = machine::RegisterName::of(physical(GeneralRegister::Zero));
        return nameAt(1) == zero && nameAt(0) && nameAt(0) == nameAt(2);
    }

    /// Whether relaxable @p mnemonic with @p operands branches whatever the flags: a b.cond on al or nv.
    bool alwaysBranches(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands)
    {
        auto const relaxation = relaxationOf(mnemonic);
        Require(relaxation.has_value());
        return relaxation->inversion == Inversion::Condition
               && !inverse(static_cast<ConditionCode>(immediateOf(operands[0]))).has_value();
    }
} // namespace

void expandBranch(IAssembler& assembler,
                  Mnemonic mnemonic,
                  std::span<machine::MachineOperand const> operands,
                  BranchForm form)
{
    if (form == BranchForm::Short)
    {
        Require(relaxationOf(mnemonic).has_value());
        assembler.emit(mnemonic, operands);
        return;
    }
    // The inverse skips the b when the branch would not be taken; the b reaches the block.
    auto const inverted = inverseOf(mnemonic, operands);
    auto const skip = assembler.label();
    assembler.branchTo(inverted.mnemonic, inverted.explicitOperands(), skip);
    auto const jump =
        std::to_array({ MachineOperand { machine::LabelOperand { .block = targetOf(operands) } } });
    assembler.emit(Mnemonic::B, jump);
    assembler.bind(skip);
}

FarBranchAssembler::FarBranchAssembler(IAssembler& inner,
                                       std::span<BranchForm const> forms,
                                       IBodyObserver* observer) noexcept:
    _inner { &inner }, _forms { forms }, _observer { observer }
{
}

void FarBranchAssembler::emit(Mnemonic mnemonic, std::span<machine::MachineOperand const> operands)
{
    _inner->emit(mnemonic, operands);
}

void FarBranchAssembler::emitCode(std::span<std::byte const> code)
{
    _inner->emitCode(code);
}

void FarBranchAssembler::branchTo(Mnemonic mnemonic,
                                  std::span<machine::MachineOperand const> operands,
                                  LocalLabel target)
{
    _inner->branchTo(mnemonic, operands, target);
}

void FarBranchAssembler::farBranchTo(Mnemonic mnemonic,
                                     std::span<machine::MachineOperand const> operands,
                                     LocalLabel target)
{
    auto const site = _farBranches++;
    // Only a layout's pass, which observes, may run past the forms it has so far: its first knows none.
    Require(_observer != nullptr || site < _forms.size());
    if (_observer != nullptr)
        _observer->farBranchAt(mnemonic, target, _inner->offset());
    if (site >= _forms.size() || _forms[site] == BranchForm::Short)
    {
        Require(relaxationOf(mnemonic).has_value());
        _inner->branchTo(mnemonic, operands, target);
        return;
    }
    auto const jump = std::to_array({ MachineOperand { machine::LabelOperand {} } });
    if (alwaysBranches(mnemonic, operands))
    {
        // b.al and b.nv (which A64 executes as al) have no inverse, and need none: relaxed, they are the b.
        _inner->branchTo(Mnemonic::B, jump, target);
        return;
    }
    // The inverse skips the b when the branch would not be taken; the b reaches the label.
    auto const inverted = inverseOf(mnemonic, operands);
    auto const skip = _inner->label();
    _inner->branchTo(inverted.mnemonic, inverted.explicitOperands(), skip);
    _inner->branchTo(Mnemonic::B, jump, target);
    _inner->bind(skip);
}

LocalLabel FarBranchAssembler::label()
{
    return _inner->label();
}

void FarBranchAssembler::bind(LocalLabel label)
{
    if (_observer != nullptr)
        _observer->labelAt(label, _inner->offset());
    _inner->bind(label);
}

void FarBranchAssembler::bindBlock(machine::BlockId block)
{
    _inner->bindBlock(block);
}

uint64_t FarBranchAssembler::offset() const noexcept
{
    return _inner->offset();
}

void FarBranchAssembler::tableEntryTo(machine::BlockId block, LocalLabel anchor)
{
    _inner->tableEntryTo(block, anchor);
}

void FarBranchAssembler::recordFrame(ReturnAddressSigning signing)
{
    _inner->recordFrame(signing);
}

void FarBranchAssembler::recordReturnAddress(uint32_t instruction)
{
    _inner->recordReturnAddress(instruction);
}

void FarBranchAssembler::recordUnwind(UnwindOperation operation, uint8_t registerNumber, uint32_t size)
{
    _inner->recordUnwind(operation, registerNumber, size);
}

void expandConstant(IAssembler& assembler,
                    GeneralRegister destination,
                    uint64_t value,
                    OperandWidth width,
                    std::pmr::memory_resource& memory)
{
    for (auto const& step: synthesizeConstant(value, width, memory))
        assembler.emit(mnemonicOf(step), synthesisOperands(step, destination));
}

namespace
{
    /// expandMove() of a V128 (P5b Decision D4): all 16 bytes, q to q (orr of the register with itself), by
    /// ldr q and str q to and from a slot, and a slot to a slot as two words through x17.
    void expandVectorMove(IAssembler& assembler, machine::Move const& move)
    {
        auto const fromSlot = move.from.kind == LocationKind::Slot;
        auto const toSlot = move.to.kind == LocationKind::Slot;
        if (fromSlot && toSlot)
        {
            for (auto const half: { uint32_t { 0 }, SlotBytes })
            {
                load(assembler, reg(ValueScratch), RegisterClass::General, move.from.index + half);
                store(assembler, reg(ValueScratch), RegisterClass::General, move.to.index + half);
            }
            return;
        }
        Require((fromSlot || move.from.registerClass == RegisterClass::Float)
                && (toSlot || move.to.registerClass == RegisterClass::Float));
        if (fromSlot)
        {
            loadVector(assembler, registerOf(move.to), move.from.index);
            return;
        }
        if (toSlot)
        {
            storeVector(assembler, registerOf(move.from), move.to.index);
            return;
        }
        auto const operands =
            std::to_array({ registerOf(move.to), registerOf(move.from), registerOf(move.from) });
        assembler.emit(Mnemonic::OrrSixteenBytes, operands);
    }
} // namespace

void expandMove(IAssembler& assembler, machine::Move const& move)
{
    // A move keeps its width: a vector's moves its 16 bytes (P5b Decision D4).
    Require(move.from.width == move.to.width);
    if (move.from.width == machine::ValueWidth::Vector)
    {
        expandVectorMove(assembler, move);
        return;
    }
    auto const fromSlot = move.from.kind == LocationKind::Slot;
    auto const toSlot = move.to.kind == LocationKind::Slot;
    if (fromSlot && toSlot)
    {
        // The word travels through x17, whatever it holds; each address may need x16.
        load(assembler, reg(ValueScratch), RegisterClass::General, move.from.index);
        store(assembler, reg(ValueScratch), RegisterClass::General, move.to.index);
        return;
    }
    if (fromSlot)
    {
        load(assembler, registerOf(move.to), move.to.registerClass, move.from.index);
        return;
    }
    if (toSlot)
    {
        store(assembler, registerOf(move.from), move.from.registerClass, move.to.index);
        return;
    }
    Require(move.from.registerClass == move.to.registerClass);
    if (move.from.registerClass == RegisterClass::Float)
    {
        auto const operands = std::to_array({ registerOf(move.to), registerOf(move.from) });
        assembler.emit(Mnemonic::FmovD, operands);
        return;
    }
    auto const operands =
        std::to_array({ registerOf(move.to), reg(GeneralRegister::Zero), registerOf(move.from) });
    assembler.emit(Mnemonic::OrrX, operands);
}

void expandConstantMove(IAssembler& assembler,
                        uint64_t bits,
                        machine::Location const& to,
                        std::pmr::memory_resource& memory)
{
    auto const width = bits <= std::numeric_limits<uint32_t>::max() ? OperandWidth::W32 : OperandWidth::X64;
    if (to.kind == LocationKind::Slot)
    {
        // The word travels through x17, as a slot-to-slot move's does; the address may need x16.
        expandConstant(assembler, ValueScratch, bits, width, memory);
        store(assembler, reg(ValueScratch), RegisterClass::General, to.index);
        return;
    }
    Require(to.kind == LocationKind::Register && to.registerClass == RegisterClass::General);
    expandConstant(assembler, static_cast<GeneralRegister>(to.index), bits, width, memory);
}

NumberParts NumberParts::ofImmediates(uint64_t value)
{
    Require(value < ImmediateReach);
    auto parts = NumberParts {};
    for (auto const& [shift, part]: { std::pair { 1, value >> 12 }, std::pair { 0, value & 0xFFF } })
        if (part != 0)
            parts._parts[parts._count++] =
                NumberPart { .immediate = immediate(static_cast<int64_t>(part)),
                             .shift = immediate(shift),
                             .bytes = static_cast<uint32_t>(part << (12 * shift)) };
    return parts;
}

NumberParts NumberParts::synthesized(uint64_t value, OperandWidth width, std::pmr::memory_resource& memory)
{
    auto parts = NumberParts {};
    auto const steps = synthesizeConstant(value, width, memory);
    Require(!steps.empty() && steps.size() <= MostParts + 1);
    parts._first = steps.front();
    for (auto const& step: std::span { steps }.subspan(1))
    {
        Require(step.operation == SynthesisOperation::Movk); // every instruction past the first
        auto const operands = synthesisOperands(step, ValueScratch);
        parts._parts[parts._count++] = NumberPart { .immediate = operands[1], .shift = operands[2] };
    }
    return parts;
}

MachineOperand NumberParts::element(machine::ExpansionElement element) const noexcept
{
    ISOLINE_PRECONDITION(element.index < _count && element.part < 3);
    auto const& part = _parts[element.index];
    if (element.part == 2)
        return immediate(part.bytes);
    return element.part == 0 ? part.immediate : part.shift;
}

Mnemonic NumberParts::firstForm() const noexcept
{
    ISOLINE_PRECONDITION(_first.has_value());
    return mnemonicOf(*_first);
}

MachineOperand NumberParts::firstOperand(std::size_t position) const noexcept
{
    ISOLINE_PRECONDITION(_first.has_value());
    return synthesisOperands(*_first, ValueScratch)[position];
}

StackAllocation::StackAllocation(uint64_t bytes, std::pmr::memory_resource& memory): _bytes { bytes }
{
    Require(bytes % 16 == 0 && bytes <= UINT32_MAX); // sp stays 16-byte aligned at every instruction boundary
    if (bytes != 0)
        _facts = _facts.with(machine::ExpansionFact::Allocates);
    if (bytes > ProbePageBytes)
    {
        _facts = _facts.with(machine::ExpansionFact::Probes);
        _pages = NumberParts::synthesized(bytes / ProbePageBytes, OperandWidth::X64, memory);
    }
    auto const isLarge = bytes >= NumberParts::ImmediateReach;
    if (isLarge)
        _facts = _facts.with(machine::ExpansionFact::LargeAllocation);
    _parts = NumberParts::ofImmediates(isLarge ? bytes % ProbePageBytes : bytes);
}

NumberParts const& StackAllocation::partsOf(machine::ExpansionIteration iteration) const noexcept
{
    return iteration == machine::ExpansionIteration::ProbePageParts ? _pages : _parts;
}

Mnemonic StackAllocation::formOf(uint16_t form) const noexcept
{
    ISOLINE_PRECONDITION(form == expansionRows::allocationTable(AllocationForm::PagesFirst));
    return _pages.firstForm();
}

MachineOperand StackAllocation::tableOperand(int32_t which) const noexcept
{
    switch (static_cast<AllocationOperand>(which))
    {
        case AllocationOperand::PagesFirstValue: return _pages.firstOperand(1);
        case AllocationOperand::PagesFirstShift: return _pages.firstOperand(2);
        case AllocationOperand::AtAddress:
            return MemoryOperand { .base = RegisterName::of(physical(AddressScratch)) };
    }
    ISOLINE_INVARIANT(false); // uncovered(exhaustive-switch)
    return {};                // uncovered(exhaustive-switch)
}

void allocateStack(IAssembler& assembler,
                   uint64_t bytes,
                   std::pmr::memory_resource& memory,
                   UnwindRecording recording)
{
    auto const allocation = StackAllocation { bytes, memory };
    if (recording == UnwindRecording::Recorded)
        expandCompiled<machine::ExpansionArraySteps<frameRows::AllocationSteps>>(
            assembler, AllocationTrait { allocation });
    else
        expandCompiled<ExpansionRowSteps<Pseudo::AllocateStack>>(assembler, AllocationTrait { allocation });
}

namespace
{
    /// Which general registers hold the same value within a block, as its register moves made them: a move
    /// into a register that already holds its source's value is left out (a call's argument moved back from
    /// the callee-saved register it was copied to, say). Only the X moves count (orr from the zero register,
    /// which the allocator's register moves and the selection's copies are); any other write of a register
    /// gives it a value of its own. Forgotten at every block's start and after every pseudo-instruction,
    /// whose expansion may write registers its operands do not name, and after an access that writes its base
    /// back.
    class RegisterCopies
    {
      public:
        RegisterCopies() noexcept { forget(); }

        /// Forgets every equality.
        void forget() noexcept
        {
            for (auto const [number, value]: core::views::enumerate(_values))
                value = static_cast<uint32_t>(number);
            _next = static_cast<uint32_t>(_values.size());
        }

        /// Whether @p to already holds @p from's value.
        [[nodiscard]] bool holds(uint32_t to, uint32_t from) const noexcept
        {
            return to < _values.size() && from < _values.size() && _values[to] == _values[from];
        }

        /// @p to now holds @p from's value.
        void copied(uint32_t to, uint32_t from) noexcept
        {
            if (to < _values.size() && from < _values.size())
                _values[to] = _values[from];
        }

        /// @p reg now holds a value of its own.
        void wrote(uint32_t reg) noexcept
        {
            if (reg < _values.size())
                _values[reg] = _next++;
        }

        /// Whether instruction @p mnemonic with @p operands need not be emitted: a copy of a register into
        /// itself, or an X move into a register that holds its source's value already.
        [[nodiscard]] bool redundant(Mnemonic mnemonic,
                                     std::span<MachineOperand const> operands) const noexcept
        {
            if (isSelfCopy(mnemonic, operands))
                return true;
            auto const copy = copyOf(mnemonic, operands);
            return copy && holds(copy->first, copy->second);
        }

        /// What instruction @p mnemonic with @p operands, emitted, does to the equalities: an X move copies,
        /// an access writing its base back forgets them all, any other write gives its register its own
        /// value.
        void emitted(Mnemonic mnemonic, std::span<MachineOperand const> operands) noexcept
        {
            auto const& row = encodingRow(mnemonic);
            if (std::ranges::any_of(row.slots, [](OperandSlot const& slot) {
                    return slot.role == OperandRole::Memory
                           && (slot.addressForm == AddressForm::PreIndex
                               || slot.addressForm == AddressForm::PostIndex);
                }))
            // uncovered-begin(no-write-back-in-a-body)
            {
                forget();
                return;
            }
            // uncovered-end(no-write-back-in-a-body)
            if (auto const copy = copyOf(mnemonic, operands))
            {
                copied(copy->first, copy->second);
                return;
            }
            for (auto const& operand: operands)
                if (auto const* const reg = std::get_if<machine::RegisterOperand>(&operand);
                    reg != nullptr && reg->role != machine::OperandRole::Use)
                    if (auto const number = generalNumberOf(reg->name))
                        wrote(*number);
        }

        /// The (to, from) general registers of an X move (orr to, xzr, from), if @p mnemonic with @p operands
        /// is one.
        [[nodiscard]] static std::optional<std::pair<uint32_t, uint32_t>> copyOf(
            Mnemonic mnemonic, std::span<MachineOperand const> operands) noexcept
        {
            if (mnemonic != Mnemonic::OrrX || operands.size() < 3)
                return std::nullopt;
            auto const nameAt = [&](std::size_t position) -> std::optional<machine::RegisterName> {
                if (auto const* const reg = std::get_if<machine::RegisterOperand>(&operands[position]))
                    return reg->name;
                return std::nullopt; // uncovered(a-move-names-registers)
            };
            auto const to = nameAt(0);
            auto const zero = nameAt(1);
            auto const from = nameAt(2);
            if (!to || !zero || !from || *zero != machine::RegisterName::of(physical(GeneralRegister::Zero)))
                return std::nullopt;
            auto const toNumber = generalNumberOf(*to);
            auto const fromNumber = generalNumberOf(*from);
            if (!toNumber || !fromNumber)
                return std::nullopt; // uncovered(a-move-names-registers)
            return std::pair { *toNumber, *fromNumber };
        }

      private:
        /// The number of an allocatable-range general register @p name names (x0 … x30), if it does.
        [[nodiscard]] static std::optional<uint32_t> generalNumberOf(machine::RegisterName name) noexcept
        {
            if (name.kind != machine::RegisterKind::Physical || name.registerClass != RegisterClass::General
                || name.number >= GeneralCount)
                return std::nullopt;
            return name.number;
        }

        static constexpr auto GeneralCount = uint32_t { 31 }; ///< x0 … x30: the zero register and sp are not.
        std::array<uint32_t, GeneralCount> _values {};        ///< Per register, the id of the value it holds.
        uint32_t _next = 0;                                   ///< The next fresh id.
    };

    /// The conditional branch at @p held of @p function inverted, to @p target: a b's, which then falls
    /// through to the block the branch named.
    [[nodiscard]] InverseBranch invertedTowards(machine::MachineFunction const& function,
                                                uint32_t held,
                                                MachineOperand const& target)
    {
        auto inverted = inverseOf(*mnemonicOf(function.instruction(held).opcode), function.operands(held));
        for (auto& operand: std::span { inverted.operands }.first(inverted.count))
            if (std::holds_alternative<machine::LabelOperand>(operand))
                operand = target;
        return inverted;
    }

    /// Per block, the one block whose edges are its only ways in, if one is; Several where none or more are.
    /// An exceptional edge counts as a second way in: unwinding leaves no register as it was.
    [[nodiscard]] std::pmr::vector<machine::BlockId> soleWaysIn(machine::MachineFunction const& function,
                                                                std::pmr::memory_resource& memory)
    {
        constexpr auto None = machine::BlockId { std::numeric_limits<uint32_t>::max() - 1 };
        constexpr auto Several = machine::BlockId { std::numeric_limits<uint32_t>::max() };
        auto onlyFrom = std::pmr::vector<machine::BlockId>(function.blockCount(), None, &memory);
        for (auto const from: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const& edge: function.edges(machine::BlockId { from }))
            {
                auto& source = onlyFrom[std::to_underlying(edge.target)];
                source = source == None && edge.kind == machine::EdgeKind::Normal ? machine::BlockId { from }
                                                                                  : Several;
            }
        return onlyFrom;
    }

    /// Emits @p move, unless it moves a general register into one that holds its value already (@p copies),
    /// and notes what it does to them: a register's move copies, a load from a slot or a constant's move
    /// (one of @p constants, MachineFunction::registerConstants(), by expandConstantMove()) gives its
    /// register a value of its own, and a slot-to-slot move through x17 (no allocatable register) changes
    /// nothing they track.
    void expandTrackedMove(IAssembler& assembler,
                           machine::Move const& move,
                           RegisterCopies& copies,
                           std::span<uint64_t const> constants,
                           std::pmr::memory_resource& memory)
    {
        auto const isGeneralRegister = [](machine::Location const& location) {
            return location.kind == LocationKind::Register
                   && location.registerClass == RegisterClass::General;
        };
        if (move.from.kind == LocationKind::Constant)
        {
            Require(move.from.index < constants.size());
            expandConstantMove(assembler, constants[move.from.index], move.to, memory);
            if (isGeneralRegister(move.to))
                copies.wrote(move.to.index);
            return;
        }
        if (isGeneralRegister(move.from) && isGeneralRegister(move.to))
        {
            if (copies.holds(move.to.index, move.from.index))
                return;
            expandMove(assembler, move);
            copies.copied(move.to.index, move.from.index);
            return;
        }
        expandMove(assembler, move);
        if (isGeneralRegister(move.to))
            copies.wrote(move.to.index);
    }

    /// Emits @p moves, each as expandTrackedMove() does.
    void expandTrackedMoves(IAssembler& assembler,
                            std::span<machine::Move const> moves,
                            RegisterCopies& copies,
                            std::span<uint64_t const> constants,
                            std::pmr::memory_resource& memory)
    {
        for (auto const& move: moves)
            expandTrackedMove(assembler, move, copies, constants, memory);
    }

    /// The most blocks a branch falls through past (FallThrough::reaches()): a bound that keeps each
    /// question constant-time, so that a chain of forwarding blocks costs linear time, not quadratic.
    constexpr auto MaximumSilentBlocks = std::size_t { 8 };

    /// Which branches of a layout fall through: to the next block, or past forwarding blocks to the block
    /// they all forward to. A forwarding block enters without a landing pad and is a single b, without
    /// moves, to that same block, so that its own b falls through as well and emitBody() drops it: the
    /// blocks between emit nothing. Decided from the layout alone, so that every pass of BranchLayout and
    /// the encoding agree, and allocating nothing.
    class FallThrough
    {
      public:
        FallThrough(machine::MachineFunction const& function,
                    machine::BlockOrder const& order,
                    IPseudoExpander const* lowering) noexcept:
            _function { &function }, _order { &order }, _lowering { lowering }
        {
        }

        /// Whether a branch from the block at @p from to @p target falls through to it.
        [[nodiscard]] bool reaches(std::size_t from, machine::BlockId target) const noexcept
        {
            auto const at = _order->position(target);
            if (!at || *at <= from || *at - from > MaximumSilentBlocks + 1)
                return false;
            for (auto const between: std::views::iota(from + 1, std::size_t { *at }))
                if (!forwardsTo(between, target))
                    return false;
            return true;
        }

      private:
        /// Whether the block at @p position is a forwarding block to @p target.
        [[nodiscard]] bool forwardsTo(std::size_t position, machine::BlockId target) const noexcept
        {
            auto const block = _order->blocks()[position];
            if (_lowering != nullptr && _lowering->entersWithCode(block))
                return false;
            auto const instructions = _function->instructions(block);
            if (std::ranges::distance(instructions) != 1)
                return false;
            auto const only = *std::ranges::begin(instructions);
            if (mnemonicOf(_function->instruction(only).opcode) != Mnemonic::B
                || !_function->movesBefore(only).empty())
                return false;
            return std::get<machine::LabelOperand>(_function->operands(only)[0]).block == target;
        }

        machine::MachineFunction const* _function;
        machine::BlockOrder const* _order;
        IPseudoExpander const* _lowering;
    };
} // namespace

void emitBody(machine::MachineFunction const& function,
              machine::BlockOrder const& order,
              std::span<BranchForm const> forms,
              IAssembler& assembler,
              IBodyObserver* observer,
              std::pmr::memory_resource& memory,
              IPseudoExpander* lowering)
{
    Require(forms.size() == function.instructionCount());
    if (lowering != nullptr)
        lowering->beginBody();
    auto const blocks = order.blocks();
    auto const fallThrough = FallThrough { function, order, lowering };
    auto copies = RegisterCopies {};
    auto const onlyFrom = soleWaysIn(function, memory);
    for (auto const [position, block]: core::views::enumerate(blocks))
    {
        auto const at = static_cast<std::size_t>(position);
        auto const fallsThroughTo = [&](machine::BlockId target) {
            return fallThrough.reaches(at, target);
        };
        assembler.bindBlock(block);
        // A block whose only way in is the block laid out before it keeps that block's equalities.
        if (position == 0 || onlyFrom[std::to_underlying(block)] != blocks[at - 1])
            copies.forget();
        if (observer != nullptr)
            observer->blockAt(block, assembler.offset());
        if (lowering != nullptr)
            lowering->enterBlock(assembler, block);
        // A conditional branch to the next block, held back to see whether a b follows it: then the pair is
        // the inverted branch to the b's block, falling through to the next one (b.cond next; b other; next:
        // is b.!cond other; next:).
        auto held = std::optional<uint32_t> {};
        auto const emitConditional =
            [&](uint32_t index, Mnemonic mnemonic, std::span<MachineOperand const> operands) {
                if (observer != nullptr)
                    observer->branchAt(index, targetOf(operands), assembler.offset());
                expandBranch(assembler, mnemonic, operands, forms[index]);
            };
        auto const emitHeld = [&] {
            if (!held)
                return;
            emitConditional(*held, *mnemonicOf(function.instruction(*held).opcode), function.operands(*held));
            held.reset();
        };
        for (auto const index: function.instructions(block))
        {
            auto const opcode = function.instruction(index).opcode;
            auto const operands = function.operands(index);
            auto const mnemonic = mnemonicOf(opcode);
            if (held && mnemonic == Mnemonic::B && function.movesBefore(index).empty())
            {
                auto const inverted = invertedTowards(function, *held, operands[0]);
                emitConditional(*held, inverted.mnemonic, inverted.explicitOperands());
                held.reset();
                continue;
            }
            emitHeld();
            expandTrackedMoves(
                assembler, function.movesBefore(index), copies, function.registerConstants(), memory);
            if (auto const pseudo = pseudoOf(opcode))
            {
                expandPseudo(assembler, index, *pseudo, operands, memory, lowering);
                copies.forget();
                continue;
            }
            if (copies.redundant(*mnemonic, operands))
                continue;
            // A b to the next block in the layout, or past blocks that emit nothing, falls through.
            if (*mnemonic == Mnemonic::B
                && fallsThroughTo(std::get<machine::LabelOperand>(operands[0]).block))
                continue;
            if (relaxationOf(*mnemonic).has_value())
            {
                if (fallsThroughTo(targetOf(operands)) && !alwaysBranches(*mnemonic, operands))
                {
                    held = index;
                    continue;
                }
                emitConditional(index, *mnemonic, operands);
                continue;
            }
            // A register list's further registers are operands the word does not name (constraintsOf()).
            assembler.emit(*mnemonic, operands.first(encodingRow(*mnemonic).slots.size()));
            copies.emitted(*mnemonic, operands);
        }
        emitHeld();
    }
}

BodyExtent emitFunctionWith(machine::MachineFunction const& function,
                            machine::BlockOrder const& order,
                            std::span<BranchForm const> forms,
                            std::span<BranchForm const> farForms,
                            IAssembler& assembler,
                            IBodyObserver* observer,
                            std::pmr::memory_resource& memory,
                            IPseudoExpander* lowering)
{
    auto far = FarBranchAssembler { assembler, farForms, observer };
    auto const functionStart = far.offset();
    if (lowering != nullptr)
        lowering->prologue(far);
    auto const bodyStart = far.offset();
    emitBody(function, order, forms, far, observer, memory, lowering);
    auto const extent = BodyExtent { .start = bodyStart - functionStart, .bytes = far.offset() - bodyStart };
    if (lowering != nullptr)
        lowering->finish(far);
    // Every far branch had its form: a layout's are as many as its last pass counted.
    Require(observer != nullptr || far.farBranches() == farForms.size());
    return extent;
}

} // namespace isoline::compiler::arm64
