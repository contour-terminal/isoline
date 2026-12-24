// SPDX-License-Identifier: Apache-2.0
// arm64's entry code (P6 Decision "The trampoline and entry adapters"): the module's entry trampoline with
// its trap exit, written as rows (TrampolineEntryRows, TrapExitRows, TrampolineReturnRows), P7's shadow-stack
// sequences among them (FEAT_GCS: the save into a slot at entryStackPointer, the trap exit's unwind back to
// it, both emitted as machine::ShadowStackTable's arm64 row encodes them); and the entry adapters, which
// place what assignCall() places under the internal convention.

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
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/runtime/RawValue.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using intermediate::Type;
    using machine::MachineOperand;
    using machine::MemoryOperand;
    using machine::PhysicalRegister;
    using machine::RegisterClass;
    using machine::RegisterName;
    using machine::RegisterOperand;

    constexpr auto WordBytes = int64_t { 8 };

    /// arm64's shadow-stack row (FEAT_GCS): the save and the unwind, emitted as the row encodes them.
    constexpr auto const& ShadowStack = machine::shadowStackRow(machine::Architecture::Arm64);

    /// The saved shadow-stack pointer's slot below the saves, at entryStackPointer, where the row's sequences
    /// address it ([sp]); 16 bytes, so that sp stays aligned.
    constexpr auto ShadowStackSlotBytes = int64_t { 16 };
    static_assert(machine::SavedShadowStackPointerOffset == 0
                      && machine::SavedShadowStackPointerBytes <= ShadowStackSlotBytes,
                  "the trampoline keeps the saved shadow-stack pointer in the word at entryStackPointer");

    /// Where the adapter finds the function's code and the RawValue cells: EntryTrampoline's fourth and fifth
    /// arguments, which the trampoline leaves where the host convention passed them.
    constexpr auto AdapterFunction = GeneralRegister::X3;
    constexpr auto AdapterValues = GeneralRegister::X4;

    /// The adapter's register for the cells' address while it loads the arguments, and after the call: no
    /// argument or result register of the internal convention.
    constexpr auto Cells = GeneralRegister::X9;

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

    /// The bytes of one instruction.
    constexpr auto InstructionBytes = int64_t { 4 };

    [[nodiscard]] MachineOperand stateAt(ExecutionStateField field, int64_t within = 0) noexcept
    {
        return at(ExecutionStateRegister, static_cast<int64_t>(layoutOf(field).offset) + within);
    }

    void emit(IAssembler& assembler, Mnemonic mnemonic, std::initializer_list<MachineOperand> operands)
    {
        assembler.emit(mnemonic, std::span { operands.begin(), operands.size() });
    }

    void moveGeneral(IAssembler& assembler, GeneralRegister destination, GeneralRegister source)
    {
        emit(assembler, Mnemonic::OrrX, { reg(destination), reg(GeneralRegister::Zero), reg(source) });
    }

    void moveStack(IAssembler& assembler, GeneralRegister destination, GeneralRegister source)
    {
        emit(assembler,
             Mnemonic::AddImmediateX,
             { reg(destination), reg(source), immediate(0), immediate(0) });
    }

    [[nodiscard]] constexpr int64_t roundUp(int64_t bytes) noexcept
    {
        return (bytes + 15) / 16 * 16;
    }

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

    /// One step of the entry trampoline or its trap exit.
    enum class TrampolineStep : uint8_t
    {
        EnterCallTarget,         ///< The OS row's call-target placement: bti c, paciasp, or nothing.
        Synchronize,             ///< isb: the context-synchronizing event after acquiring code (F5).
        PushFrameRecord,         ///< stp x29, x30, [sp, #-frame]!.
        SaveRegisters,           ///< The host's callee-saved registers, in pairs.
        SetFramePointer,         ///< mov x29, sp: after the saves, as a function's (setFramePointer()).
        AllocateShadowStackSlot, ///< sub sp, sp, #16: the saved shadow-stack pointer's slot.
        SaveShadowStackPointer,  ///< The row's save: gcspr_el0, or 0 where GCS is off, into [sp].
        SetPinnedRegisters,      ///< x28 and x27 from x0 and x1.
        RecordEntryStackPointer, ///< sp to ExecutionState::entryStackPointer, through x16.
        RecordFaultResume,       ///< adr x16 of the call's return site, to ExecutionState::faultResume.
        CallAdapter,             ///< blr x2, the function in x3 and the cells in x4.
        LeaveOnPending,          ///< The return site: to the trap exit when a trap is pending.
        Returned,                ///< w0 = EntryStatus::Returned.
        ResetStackPointer,       ///< sp from ExecutionState::entryStackPointer, through x16.
        UnwindShadowStack,       ///< The row's unwind: gcspopm back to the slot's pointer.
        ReleaseShadowStackSlot,  ///< add sp, sp, #16.
        Pending,                 ///< w0 = EntryStatus::Pending.
        RestoreRegisters,        ///< The saves, reloaded.
        PopFrameRecord,          ///< ldp x29, x30, [sp], #frame.
        LeaveFrame,              ///< The OS row's placement before a return: autiasp, or nothing.
        Return,                  ///< ret.
    };

    /// The entry, up to the adapter's return.
    constexpr auto TrampolineEntryRows = std::to_array<TrampolineStep>({
        TrampolineStep::EnterCallTarget,
        TrampolineStep::Synchronize,
        TrampolineStep::PushFrameRecord,
        TrampolineStep::SaveRegisters,
        TrampolineStep::SetFramePointer,
        TrampolineStep::AllocateShadowStackSlot,
        TrampolineStep::SaveShadowStackPointer,
        TrampolineStep::SetPinnedRegisters,
        TrampolineStep::RecordEntryStackPointer,
        TrampolineStep::RecordFaultResume,
        TrampolineStep::CallAdapter,
        TrampolineStep::LeaveOnPending,
        TrampolineStep::Returned,
    });

    /// The trap exit, up to the shared return: only generated frames lie between it and the trampoline, so
    /// resetting sp skips no C++ frame (P5 Decision "Traps never skip a C++ frame"); x28 is pinned, so it
    /// still points at the state.
    constexpr auto TrapExitRows = std::to_array<TrampolineStep>({
        TrampolineStep::ResetStackPointer,
        TrampolineStep::UnwindShadowStack,
        TrampolineStep::Pending,
    });

    /// What both ways out share: the restores and the return, from the layout the entry built. The trap exit
    /// reset sp to the entry's, so that sp is the host's again after the frame record, as the entry signed
    /// against.
    constexpr auto TrampolineReturnRows = std::to_array<TrampolineStep>({
        TrampolineStep::ReleaseShadowStackSlot,
        TrampolineStep::RestoreRegisters,
        TrampolineStep::PopFrameRecord,
        TrampolineStep::LeaveFrame,
        TrampolineStep::Return,
    });

    /// The saves at [sp, #16] up, paired.
    [[nodiscard]] std::pmr::vector<SavedRegister> savedAt(std::span<PhysicalRegister const> saves,
                                                          std::pmr::memory_resource& memory)
    {
        auto placed = std::pmr::vector<SavedRegister> { &memory };
        for (auto const [index, saved]: core::views::enumerate(saves))
            placed.push_back(SavedRegister { .reg = saved,
                                             .offset = static_cast<int64_t>(FrameRecordBytes)
                                                       + (WordBytes * static_cast<int64_t>(index)) });
        return placed;
    }

    /// Emits @p step of a trampoline of frame @p frame saving @p saves, hardened as @p hardening asks, whose
    /// trap exit is @p trapExit.
    void emitStep(IAssembler& assembler,
                  TrampolineStep step,
                  LocalLabel trapExit,
                  int64_t frame,
                  std::span<SavedRegister const> saves,
                  OsHardeningRow const& hardening,
                  std::pmr::memory_resource& memory)
    {
        switch (step)
        {
            case TrampolineStep::EnterCallTarget: enterCallTarget(assembler, hardening); return;
            case TrampolineStep::Synchronize: emit(assembler, Mnemonic::Isb, {}); return;
            case TrampolineStep::PushFrameRecord:
                pushFrameRecord(assembler, static_cast<uint64_t>(frame));
                return;
            case TrampolineStep::SaveRegisters:
                transferSaves(assembler,
                              saves,
                              GeneralRegister::StackPointer,
                              SaveTransfer::Save,
                              UnwindRecording::Recorded);
                return;
            case TrampolineStep::SetFramePointer: setFramePointer(assembler); return;
            case TrampolineStep::AllocateShadowStackSlot:
                emit(assembler,
                     Mnemonic::SubImmediateX,
                     { reg(GeneralRegister::StackPointer),
                       reg(GeneralRegister::StackPointer),
                       immediate(ShadowStackSlotBytes),
                       immediate(0) });
                assembler.recordUnwind(
                    UnwindOperation::AllocateStack, 0, static_cast<uint32_t>(ShadowStackSlotBytes));
                return;
            case TrampolineStep::SaveShadowStackPointer: assembler.emitCode(ShadowStack.saveCode); return;
            case TrampolineStep::UnwindShadowStack: assembler.emitCode(ShadowStack.unwindCode); return;
            case TrampolineStep::ReleaseShadowStackSlot:
                emit(assembler,
                     Mnemonic::AddImmediateX,
                     { reg(GeneralRegister::StackPointer),
                       reg(GeneralRegister::StackPointer),
                       immediate(ShadowStackSlotBytes),
                       immediate(0) });
                return;
            case TrampolineStep::SetPinnedRegisters:
                moveGeneral(assembler, ExecutionStateRegister, GeneralRegister::X0);
                moveGeneral(assembler, InstanceContextRegister, GeneralRegister::X1);
                return;
            case TrampolineStep::RecordEntryStackPointer:
                moveStack(assembler, FirstScratch, GeneralRegister::StackPointer);
                emit(assembler,
                     Mnemonic::StrX,
                     { reg(FirstScratch), stateAt(ExecutionStateField::EntryStackPointer) });
                return;
            case TrampolineStep::RecordFaultResume:
                // Where a fault at a site resumes (ExecutionState::faultResume): the call's return site,
                // three instructions on (this adr, the store, the blr), which the shadow stack holds while
                // generated code runs.
                emit(assembler, Mnemonic::Adr, { reg(FirstScratch), immediate(3 * InstructionBytes) });
                emit(assembler,
                     Mnemonic::StrX,
                     { reg(FirstScratch), stateAt(ExecutionStateField::FaultResume) });
                return;
            case TrampolineStep::CallAdapter:
                emit(assembler, Mnemonic::Blr, { reg(GeneralRegister::X2) });
                return;
            case TrampolineStep::LeaveOnPending: {
                // The return site: a normal return, or a fault resumed here with a trap pending (the fault
                // handler wrote it before resuming; nothing else is pending on a return, which every entry
                // begins with none), which leaves through the trap exit. x28 is pinned, so it still points at
                // the state either way.
                static_assert(std::to_underlying(PendingKind::None) == 0);
                emit(assembler,
                     Mnemonic::LdrB,
                     { reg(FirstScratch),
                       stateAt(ExecutionStateField::Pending,
                               static_cast<int64_t>(layoutOf(PendingAbruptField::Kind).offset)) });
                auto const pending =
                    std::to_array({ reg(FirstScratch), MachineOperand { machine::LabelOperand {} } });
                assembler.branchTo(Mnemonic::CbnzW, pending, trapExit);
            }
                return;
            case TrampolineStep::Returned:
                expandConstant(assembler,
                               GeneralRegister::X0,
                               std::to_underlying(EntryStatus::Returned),
                               OperandWidth::W32,
                               memory);
                return;
            case TrampolineStep::ResetStackPointer:
                emit(assembler,
                     Mnemonic::LdrX,
                     { reg(FirstScratch), stateAt(ExecutionStateField::EntryStackPointer) });
                moveStack(assembler, GeneralRegister::StackPointer, FirstScratch);
                return;
            case TrampolineStep::Pending:
                expandConstant(assembler,
                               GeneralRegister::X0,
                               std::to_underlying(EntryStatus::Pending),
                               OperandWidth::W32,
                               memory);
                return;
            case TrampolineStep::RestoreRegisters:
                transferSaves(assembler,
                              saves,
                              GeneralRegister::StackPointer,
                              SaveTransfer::Restore,
                              UnwindRecording::Omitted);
                return;
            case TrampolineStep::PopFrameRecord:
                emit(assembler,
                     Mnemonic::LdpXPostIndex,
                     { reg(GeneralRegister::FramePointer),
                       reg(GeneralRegister::LinkRegister),
                       at(GeneralRegister::StackPointer, frame) });
                return;
            case TrampolineStep::LeaveFrame:
                placeHardening(assembler, hardening, HardeningSite::BeforeReturn);
                return;
            case TrampolineStep::Return: emit(assembler, Mnemonic::Ret, {}); return;
        }
    }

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
} // namespace

void Arm64Target::emitEntryTrampoline(machine::CodeBuffer& buffer, machine::CodeLabel trapExit) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto const start = buffer.offset();
    auto assembler = BufferAssembler { buffer, {}, memory };
    auto const hostSaves = hostSavesOf(memory);
    auto const saves = savedAt(hostSaves, memory);
    auto const frame = trampolineFrameBytes(hostSaves);
    auto const& hardening = hardeningFor(_description.abi);
    for (auto const step: TrampolineEntryRows)
        emitStep(assembler, step, localOf(trapExit), frame, saves, hardening, memory);
    auto const restore = assembler.label();
    assembler.bind(restore);
    for (auto const step: TrampolineReturnRows)
        emitStep(assembler, step, localOf(trapExit), frame, saves, hardening, memory);
    assembler.bind(localOf(trapExit));
    for (auto const step: TrapExitRows)
        emitStep(assembler, step, localOf(trapExit), frame, saves, hardening, memory);
    auto const jump = std::to_array({ MachineOperand { machine::LabelOperand {} } });
    assembler.branchTo(Mnemonic::B, jump, restore);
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
    auto const& assignment = layout.assignment;
    auto const hidden = assignment.arguments.locations.size() - layout.parameters.size();
    auto const& hardening = hardeningFor(_description.abi);
    // The trampoline's blr lands here; a signed frame signs against the trampoline's sp.
    enterCallTarget(assembler, hardening);
    pushFrameRecord(assembler, FrameRecordBytes);
    setFramePointer(assembler);
    // The probe loop counts in x17, no input of the adapter's.
    allocateStack(assembler, static_cast<uint64_t>(layout.frameBytes), memory, UnwindRecording::Recorded);
    transferSlot(
        assembler, physical(AdapterValues), layout.valuesSlot, SaveTransfer::Save, machine::ValueWidth::Word);
    transferSlot(assembler,
                 physical(AdapterFunction),
                 layout.functionSlot,
                 SaveTransfer::Save,
                 machine::ValueWidth::Word);
    moveGeneral(assembler, Cells, AdapterValues);
    // The arguments, each from its cell: x17 (v16 for a float) carries one that goes to the stack, x16 a
    // Ref's temporary. Not x16 for the value: a stack slot past ldr's scaled reach is addressed through x16
    // (transferSlot()), which would overwrite it before the store.
    auto arguments = CellCursor { Cells };
    for (auto const [index, parameter]: core::views::enumerate(layout.parameters))
    {
        auto const cell = arguments.displacementOf(assembler, static_cast<std::size_t>(index));
        auto const& location = assignment.arguments.locations[hidden + static_cast<std::size_t>(index)];
        auto const* inRegister = std::get_if<PhysicalRegister>(&location);
        auto const scratch = machine::registerClassOf(parameter) == RegisterClass::Float
                                 ? physical(FloatRegister::V16)
                                 : physical(SecondScratch);
        auto const target = inRegister != nullptr ? *inRegister : scratch;
        if (parameter == Type::Ref)
            refWordFromCell(
                assembler, static_cast<GeneralRegister>(target.number), Cells, cell, FirstScratch);
        else
            emit(assembler, valueFormOf(parameter).load, { operandOf(target), at(Cells, cell) });
        if (inRegister == nullptr)
            transferSlot(assembler,
                         target,
                         static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes),
                         SaveTransfer::Save,
                         machine::valueWidthOf(parameter));
    }
    if (assignment.resultPointer)
    {
        // The internal convention passes the result area's pointer in x8.
        // The area lies past the outgoing arguments, which a signature of many parameters puts beyond an
        // add's 12 bits: the high part shifted by 12 first, then the low part; and past 16 MiB, beyond the
        // shifted add's reach too, the offset's halfwords in w8 (movz, movk), added to sp zero-extended. The
        // frame check above keeps it within 32 bits.
        auto const* pointer = std::get_if<PhysicalRegister>(&*assignment.resultPointer);
        Require(pointer != nullptr);
        auto const area = static_cast<uint64_t>(layout.resultArea);
        auto const target = operandOf(*pointer);
        auto const stackPointer = reg(GeneralRegister::StackPointer);
        if (area > 0xFF'FFFF)
        {
            Require(area <= UINT32_MAX);
            emit(assembler,
                 Mnemonic::MovzW,
                 { target, immediate(static_cast<int64_t>(area & 0xFFFF)), immediate(0) });
            emit(assembler,
                 Mnemonic::MovkW,
                 { target, immediate(static_cast<int64_t>(area >> 16)), immediate(1) });
            emit(assembler,
                 Mnemonic::AddExtendedX,
                 { target, stackPointer, target, immediate(UnsignedExtendWord) });
        }
        else
        {
            auto base = stackPointer;
            if (auto const high = area >> 12; high != 0)
            {
                emit(assembler,
                     Mnemonic::AddImmediateX,
                     { target, base, immediate(static_cast<int64_t>(high)), immediate(1) });
                base = target;
            }
            emit(assembler,
                 Mnemonic::AddImmediateX,
                 { target, base, immediate(static_cast<int64_t>(area & 0xFFF)), immediate(0) });
        }
    }
    transferSlot(assembler,
                 physical(FirstScratch),
                 layout.functionSlot,
                 SaveTransfer::Restore,
                 machine::ValueWidth::Word);
    emit(assembler, Mnemonic::Blr, { reg(FirstScratch) });
    // The function popped its stack arguments (StackArgumentCleanup::Callee): sp moves back to the frame's
    // bottom, which the slots below are addressed from (through w17 past 2^24 bytes, which the blr no longer
    // needs).
    adjustStackPointer(assembler, assignment.arguments.memoryBytes, StackDirection::Down);
    // The results, each into its cell as it is read: x16 (v16) carries one from the result area, x10 and x11
    // a Ref's temporaries.
    transferSlot(
        assembler, physical(Cells), layout.valuesSlot, SaveTransfer::Restore, machine::ValueWidth::Word);
    auto resultCells = CellCursor { Cells };
    for (auto const [index, location]: core::views::enumerate(assignment.results.locations))
    {
        auto const result = layout.results[static_cast<std::size_t>(index)];
        auto const cell = resultCells.displacementOf(assembler, static_cast<std::size_t>(index));
        auto const* inRegister = std::get_if<PhysicalRegister>(&location);
        auto const scratch = machine::registerClassOf(result) == RegisterClass::Float
                                 ? physical(FloatRegister::V16)
                                 : physical(FirstScratch);
        auto const source = inRegister != nullptr ? *inRegister : scratch;
        if (inRegister == nullptr)
            transferSlot(assembler,
                         source,
                         layout.resultArea
                             + static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes),
                         SaveTransfer::Restore,
                         machine::valueWidthOf(result));
        if (result == Type::Ref)
        {
            refWordToCell(assembler,
                          static_cast<GeneralRegister>(source.number),
                          Cells,
                          cell,
                          GeneralRegister::X10,
                          GeneralRegister::X11);
            continue;
        }
        emit(assembler,
             Mnemonic::StpX,
             { reg(GeneralRegister::Zero), reg(GeneralRegister::Zero), at(Cells, cell) });
        emit(assembler, valueFormOf(result).store, { operandOf(source), at(Cells, cell) });
    }
    moveStack(assembler, GeneralRegister::StackPointer, GeneralRegister::FramePointer);
    emit(assembler,
         Mnemonic::LdpXPostIndex,
         { reg(GeneralRegister::FramePointer),
           reg(GeneralRegister::LinkRegister),
           at(GeneralRegister::StackPointer, static_cast<int64_t>(FrameRecordBytes)) });
    placeHardening(assembler, hardening, HardeningSite::BeforeReturn);
    emit(assembler, Mnemonic::Ret, {});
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

namespace
{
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

    /// The record's register while a typed entry runs its own code, and the function's: argument and result
    /// registers of neither convention, the first x9 as the adapter's Cells is.
    constexpr auto EntryRecord = Cells;
    constexpr auto EntryFunction = GeneralRegister::X10;

    /// The entry of a typed entry, up to its saves: the trampoline's, without the context synchronization.
    constexpr auto TypedEntryFrameRows = std::to_array<TrampolineStep>({
        TrampolineStep::EnterCallTarget,
        TrampolineStep::PushFrameRecord,
        TrampolineStep::SaveRegisters,
        TrampolineStep::SetFramePointer,
        TrampolineStep::AllocateShadowStackSlot,
        TrampolineStep::SaveShadowStackPointer,
    });

    /// The record's field at @p offset.
    [[nodiscard]] MachineOperand recordAt(std::size_t offset) noexcept
    {
        return at(EntryRecord, static_cast<int64_t>(offset));
    }

    /// The word of @p layout's area the host's argument @p index is kept in, the record's first.
    [[nodiscard]] int64_t typedEntryWordAt(TypedEntryLayout const& layout, std::size_t index) noexcept
    {
        return static_cast<int64_t>(layout.wordsAt) + (WordBytes * static_cast<int64_t>(index));
    }

    /// Moves every argument of @p layout straight to the function's register for it (movesInRegisters()).
    void moveArgumentsInRegisters(BufferAssembler& assembler, TypedEntryLayout const& layout)
    {
        for (auto const [index, parameter]: core::views::enumerate(layout.parameters))
        {
            auto const position = static_cast<std::size_t>(index);
            auto const from = std::get<PhysicalRegister>(layout.host.locations[position + 1]);
            auto const to = std::get<PhysicalRegister>(layout.internal.arguments.locations[position]);
            if (from == to)
                continue;
            // Both conventions number their float registers alike and no general argument takes one.
            Require(machine::registerClassOf(parameter) == RegisterClass::General);
            moveGeneral(assembler,
                        static_cast<GeneralRegister>(to.number),
                        static_cast<GeneralRegister>(from.number));
        }
    }

    /// Passes every argument of @p layout through its area: its word first, then from there to the function's
    /// place for it, so that there is no order of moves to find, whatever the two conventions share.
    /// @param frame What the entry's frame takes from the frame pointer up to the caller's stack.
    void passArgumentsThroughArea(BufferAssembler& assembler, TypedEntryLayout const& layout, int64_t frame)
    {
        auto const hidden = layout.internal.arguments.locations.size() - layout.parameters.size();
        for (auto const [index, location]: core::views::enumerate(layout.host.locations))
        {
            auto const position = static_cast<std::size_t>(index);
            auto word = physical(FirstScratch);
            if (position == 0)
                word = physical(EntryRecord);
            else if (auto const* inRegister = std::get_if<PhysicalRegister>(&location))
                word = *inRegister;
            else
                // The caller's stack: past this frame, its record and saves.
                emit(assembler,
                     Mnemonic::LdrX,
                     { reg(FirstScratch),
                       at(GeneralRegister::FramePointer,
                          frame + static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)) });
            transferSlot(assembler,
                         word,
                         typedEntryWordAt(layout, position),
                         SaveTransfer::Save,
                         machine::ValueWidth::Word);
        }
        for (auto const [index, parameter]: core::views::enumerate(layout.parameters))
        {
            auto const position = static_cast<std::size_t>(index);
            auto const& location = layout.internal.arguments.locations[hidden + position];
            auto const* inRegister = std::get_if<PhysicalRegister>(&location);
            auto const isFloat = machine::registerClassOf(parameter) == RegisterClass::Float;
            auto const scratch = isFloat ? physical(FloatRegister::V16) : physical(SecondScratch);
            auto const target = inRegister != nullptr ? *inRegister : scratch;
            if (parameter == Type::V128)
            {
                transferSlot(assembler,
                             physical(FirstScratch),
                             typedEntryWordAt(layout, position + 1),
                             SaveTransfer::Restore,
                             machine::ValueWidth::Word);
                emit(assembler, valueFormOf(parameter).load, { operandOf(target), at(FirstScratch) });
            }
            else
                transferSlot(assembler,
                             target,
                             typedEntryWordAt(layout, position + 1),
                             SaveTransfer::Restore,
                             machine::ValueWidth::Word);
            if (inRegister == nullptr)
                transferSlot(assembler,
                             target,
                             static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes),
                             SaveTransfer::Save,
                             machine::valueWidthOf(parameter));
        }
        if (layout.internal.resultPointer)
        {
            auto const* pointer = std::get_if<PhysicalRegister>(&*layout.internal.resultPointer);
            Require(pointer != nullptr);
            emit(assembler,
                 Mnemonic::AddImmediateX,
                 { operandOf(*pointer),
                   reg(GeneralRegister::StackPointer),
                   immediate(static_cast<int64_t>(layout.resultArea)),
                   immediate(0) });
        }
    }

    /// Stores every result of the function into its cell of the record's, whose pointer the area kept.
    void storeResultCells(BufferAssembler& assembler, TypedEntryLayout const& layout)
    {
        transferSlot(assembler,
                     physical(EntryRecord),
                     typedEntryWordAt(layout, 0),
                     SaveTransfer::Restore,
                     machine::ValueWidth::Word);
        emit(assembler, Mnemonic::LdrX, { reg(EntryRecord), recordAt(offsetof(TypedEntryRecord, results)) });
        auto cells = CellCursor { EntryRecord };
        for (auto const [index, location]: core::views::enumerate(layout.internal.results.locations))
        {
            auto const result = layout.results[static_cast<std::size_t>(index)];
            auto const cell = cells.displacementOf(assembler, static_cast<std::size_t>(index));
            auto const* inRegister = std::get_if<PhysicalRegister>(&location);
            auto const isFloat = machine::registerClassOf(result) == RegisterClass::Float;
            auto const scratch = isFloat ? physical(FloatRegister::V16) : physical(FirstScratch);
            auto const source = inRegister != nullptr ? *inRegister : scratch;
            if (inRegister == nullptr)
                transferSlot(assembler,
                             source,
                             static_cast<int64_t>(layout.resultArea)
                                 + static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes),
                             SaveTransfer::Restore,
                             machine::valueWidthOf(result));
            emit(assembler,
                 Mnemonic::StpX,
                 { reg(GeneralRegister::Zero), reg(GeneralRegister::Zero), at(EntryRecord, cell) });
            emit(assembler, valueFormOf(result).store, { operandOf(source), at(EntryRecord, cell) });
        }
    }
} // namespace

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
    auto const hostSaves = hostSavesOf(memory);
    auto const saves = savedAt(hostSaves, memory);
    auto const frame = trampolineFrameBytes(hostSaves);
    auto const& hardening = hardeningFor(_description.abi);
    auto const step = [&](TrampolineStep which, std::span<SavedRegister const> saved) {
        emitStep(assembler, which, localOf(trapExit), frame, saved, hardening, memory);
    };
    for (auto const which: TypedEntryFrameRows)
        step(which, saves);
    // The record out of the argument registers, then the pinned registers from it.
    auto const* record = std::get_if<PhysicalRegister>(layout->host.locations.data());
    Require(record != nullptr);
    moveGeneral(assembler, EntryRecord, static_cast<GeneralRegister>(record->number));
    emit(assembler,
         Mnemonic::LdrX,
         { reg(ExecutionStateRegister), recordAt(offsetof(TypedEntryRecord, state)) });
    emit(assembler,
         Mnemonic::LdrX,
         { reg(InstanceContextRegister), recordAt(offsetof(TypedEntryRecord, context)) });
    step(TrampolineStep::RecordEntryStackPointer, saves);
    auto const direct = movesInRegisters(*layout);
    if (direct)
    {
        moveArgumentsInRegisters(assembler, *layout);
    }
    else
    {
        allocateStack(assembler, layout->areaBytes, memory, UnwindRecording::Recorded);
        passArgumentsThroughArea(assembler, *layout, frame);
    }
    emit(assembler, Mnemonic::LdrX, { reg(EntryFunction), recordAt(offsetof(TypedEntryRecord, function)) });
    step(TrampolineStep::RecordFaultResume, saves); // adr of the call's return site, the store, then the call
    emit(assembler, Mnemonic::Blr, { reg(EntryFunction) });
    step(TrampolineStep::LeaveOnPending, saves);
    if (!direct)
    {
        // The function popped its stack arguments: back to the area's bottom.
        adjustStackPointer(assembler, layout->internal.arguments.memoryBytes, StackDirection::Down);
        if (layout->result == TypedEntryResult::Cells)
        {
            storeResultCells(assembler, *layout);
        }
        adjustStackPointer(assembler, layout->areaBytes, StackDirection::Up);
    }
    // What the function's return did not give back: the pinned registers, which this entry set. The internal
    // convention preserves every other one the host's does.
    auto pinned = std::pmr::vector<SavedRegister> { &memory };
    for (auto const& saved: saves)
        if (saved.reg == physical(ExecutionStateRegister) || saved.reg == physical(InstanceContextRegister))
            pinned.push_back(saved);
        else
            Require(pseudoRows::Internal.calleeSaved.contains(saved.reg));
    for (auto const which: TrampolineReturnRows)
        step(which, pinned);
    buffer.closeFrame();
    verifyFixedHardening(
        buffer, start, IndirectTarget::Trampoline, assembler.boundOffsets(), _hardening, memory);
}

} // namespace isoline::compiler::arm64
