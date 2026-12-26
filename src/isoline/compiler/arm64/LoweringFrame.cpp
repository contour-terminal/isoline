// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/arm64/ExpansionRows.hpp>
#include <isoline/compiler/arm64/FrameRows.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/HostAdapterTable.hpp>
#include <isoline/compiler/machine/HostBoundary.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/TypedHostFunction.hpp>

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
    using runtime::TrapCode;

    /// Whether a jump table names a block.
    enum class TableNaming : uint8_t
    {
        Unnamed, ///< No table names it.
        Named,   ///< A table names it, once or many times.
    };

    constexpr auto Scratch = FirstScratch;      ///< x16.
    constexpr auto SecondValue = SecondScratch; ///< x17.
    constexpr auto WordBytes = int64_t { 8 };   ///< A slot's bytes.
    /// The farthest a word's str or ldr reaches from its base: its unsigned 12-bit immediate, scaled by 8.
    constexpr auto ScaledWordReach = uint64_t { 4095 } * 8;
    /// The signature a dispatched call's or tail call's trailing Immediates give (CallDispatched's,
    /// TailCallDispatched's), past @p lead of its operands: its parameters' types, then its results'.
    struct TrailingSignature
    {
        std::pmr::vector<Type> parameters; ///< The parameters' types.
        std::pmr::vector<Type> results;    ///< The results' types.
    };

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

    [[nodiscard]] MachineOperand at(PhysicalRegister base, int64_t displacement = 0) noexcept
    {
        return MemoryOperand { .base = RegisterName::of(base), .displacement = displacement };
    }

    [[nodiscard]] MachineOperand at(GeneralRegister base, int64_t displacement = 0) noexcept
    {
        return at(physical(base), displacement);
    }

    [[nodiscard]] MachineOperand stateAt(ExecutionStateField field, int64_t past = 0) noexcept
    {
        return at(ExecutionStateRegister, static_cast<int64_t>(layoutOf(field).offset) + past);
    }

    [[nodiscard]] int64_t immediateOf(MachineOperand const& operand)
    {
        auto const* value = std::get_if<machine::Immediate>(&operand);
        Require(value != nullptr);
        return value->value;
    }

    [[nodiscard]] TrailingSignature trailingSignatureOf(std::span<MachineOperand const> operands,
                                                        std::size_t lead,
                                                        std::pmr::memory_resource& memory)
    {
        auto const trailing = operands.subspan(lead);
        Require(!trailing.empty());
        auto const parameterCount = static_cast<std::size_t>(immediateOf(trailing[0]));
        auto signature = TrailingSignature { .parameters = std::pmr::vector<Type> { &memory },
                                             .results = std::pmr::vector<Type> { &memory } };
        for (auto const [index, operand]: core::views::enumerate(trailing.subspan(1)))
            (static_cast<std::size_t>(index) < parameterCount ? signature.parameters : signature.results)
                .push_back(static_cast<Type>(immediateOf(operand)));
        return signature;
    }

    [[nodiscard]] PhysicalRegister physicalOf(MachineOperand const& operand)
    {
        auto const* named = std::get_if<RegisterOperand>(&operand);
        Require(named != nullptr && named->name.kind == machine::RegisterKind::Physical);
        return named->name.physicalRegister();
    }

    /// The step countdown a trap site's trap path stores: its operand at @p position when it has one
    /// (Writer::trapsStore()); none, the execution state holding it, when not.
    [[nodiscard]] std::optional<PhysicalRegister> trapCountdownOf(std::span<MachineOperand const> operands,
                                                                  std::size_t position)
    {
        if (operands.size() <= position)
            return std::nullopt;
        return physicalOf(operands[position]);
    }

    [[nodiscard]] GeneralRegister generalOf(PhysicalRegister physicalRegister)
    {
        Require(physicalRegister.registerClass == RegisterClass::General);
        return static_cast<GeneralRegister>(physicalRegister.number);
    }

    void emit(IAssembler& assembler, Mnemonic mnemonic, std::initializer_list<MachineOperand> operands)
    {
        assembler.emit(mnemonic, std::span { operands.begin(), operands.size() });
    }

    /// A branch of @p mnemonic to @p target: a relaxable one may reach past its short range (an out-of-line
    /// path or a trap site after the body), so it is a far branch, in the form the layout chose.
    void branch(IAssembler& assembler,
                Mnemonic mnemonic,
                std::initializer_list<MachineOperand> operands,
                LocalLabel target)
    {
        auto const explicitOperands = std::span { operands.begin(), operands.size() };
        if (relaxationOf(mnemonic).has_value())
            assembler.farBranchTo(mnemonic, explicitOperands, target);
        else
            assembler.branchTo(mnemonic, explicitOperands, target);
    }

    /// A Label operand standing in for a local label.
    [[nodiscard]] MachineOperand label() noexcept
    {
        return machine::LabelOperand {};
    }

    [[nodiscard]] MachineOperand condition(ConditionCode code) noexcept
    {
        return immediate(std::to_underlying(code));
    }

    /// mov xD, xS between General registers (orr from the zero register), sp excluded.
    void moveGeneral(IAssembler& assembler, GeneralRegister destination, GeneralRegister source)
    {
        emit(assembler, Mnemonic::OrrX, { reg(destination), reg(GeneralRegister::Zero), reg(source) });
    }

    /// mov between sp and a register: add #0, whose slots name sp.
    void moveStack(IAssembler& assembler, GeneralRegister destination, GeneralRegister source)
    {
        emit(assembler,
             Mnemonic::AddImmediateX,
             { reg(destination), reg(source), immediate(0), immediate(0) });
    }

    /// What a stack adjustment reaches with immediates alone: two add or sub immediates, the high one
    /// shifted by 12.
    constexpr auto ImmediateStackReach = uint64_t { 1 } << 24;

    /// @p destination = @p base ± @p bytes (General registers or sp; Require: below 2^32): one or two add or
    /// sub immediates within ImmediateStackReach, else the bytes in w17 (movz, movk), added or subtracted
    /// zero-extended. Only x17 is written besides @p destination, so that what x16 holds survives it.
    void offsetRegister(IAssembler& assembler,
                        GeneralRegister destination,
                        GeneralRegister base,
                        uint64_t bytes,
                        StackDirection direction)
    {
        Require(bytes <= UINT32_MAX);
        auto const up = direction == StackDirection::Up;
        if (bytes >= ImmediateStackReach)
        {
            emit(assembler,
                 Mnemonic::MovzW,
                 { reg(SecondValue), immediate(static_cast<int64_t>(bytes & 0xFFFF)), immediate(0) });
            emit(assembler,
                 Mnemonic::MovkW,
                 { reg(SecondValue), immediate(static_cast<int64_t>(bytes >> 16)), immediate(1) });
            emit(assembler,
                 up ? Mnemonic::AddExtendedX : Mnemonic::SubExtendedX,
                 { reg(destination), reg(base), reg(SecondValue), immediate(UnsignedExtendWord) });
            return;
        }
        auto source = base;
        for (auto const& [shift, part]: { std::pair { 1, bytes >> 12 }, std::pair { 0, bytes & 0xFFF } })
        {
            if (part == 0)
                continue;
            emit(assembler,
                 up ? Mnemonic::AddImmediateX : Mnemonic::SubImmediateX,
                 { reg(destination), reg(source), immediate(static_cast<int64_t>(part)), immediate(shift) });
            source = destination;
        }
        // No bytes: a copy (add #0), which names sp too.
        if (source != destination)
            moveStack(assembler, destination, base);
    }

    /// sp moved by @p bytes in @p direction (offsetRegister()): nothing for none.
    void moveStackPointer(IAssembler& assembler, uint64_t bytes, StackDirection direction)
    {
        if (bytes != 0)
            offsetRegister(
                assembler, GeneralRegister::StackPointer, GeneralRegister::StackPointer, bytes, direction);
    }

    /// The register a dispatched tail call's code is loaded into: an allocatable one, which no operand of
    /// Pseudo::TailCallDispatched names (its arguments are in x0–x8 and v0–v7, its row in x9) nor its
    /// host-call path reads the function address into (x10), so that x16 is written once, by the move right
    /// before the br (P5b Decision D7).
    constexpr auto TailTarget = GeneralRegister::X11;
    /// The source and destination cursors of a tail call's stack arguments as they move (ExpansionRows.def).
    constexpr auto TailSource = GeneralRegister::X12;
    constexpr auto TailDestination = GeneralRegister::X13; ///< @copydoc TailSource

    static_assert(
        [] {
            for (auto const general: { TailTarget, TailSource, TailDestination })
            {
                auto const reg = physical(general);
                if (std::ranges::contains(pseudoRows::Internal.integerArguments, reg)
                    || reg == *pseudoRows::Internal.resultAreaPointer || reg == DispatchRowRegister
                    || reg == DispatchAddressRegister || !std::ranges::contains(AllocatableGeneral, reg))
                    return false;
            }
            return true;
        }(),
        "a tail call's own registers must be allocatable ones that none of its operands is fixed to");

    /// The forms that save or restore a register pair, or one register, by its file.
    struct SaveForms
    {
        RegisterClass registerClass; ///< The file.
        Mnemonic pairStore;          ///< stp.
        Mnemonic pairLoad;           ///< ldp.
        Mnemonic store;              ///< str, scaled.
        Mnemonic load;               ///< ldr, scaled.
        UnwindOperation pairSaved;   ///< What a prologue's stp records.
        UnwindOperation saved;       ///< What a prologue's str records.
    };

    constexpr auto SaveFormTable = std::to_array<SaveForms>({
        { .registerClass = RegisterClass::General,
          .pairStore = Mnemonic::StpX,
          .pairLoad = Mnemonic::LdpX,
          .store = Mnemonic::StrX,
          .load = Mnemonic::LdrX,
          .pairSaved = UnwindOperation::SaveRegisterPair,
          .saved = UnwindOperation::SaveRegister },
        { .registerClass = RegisterClass::Float,
          .pairStore = Mnemonic::StpD,
          .pairLoad = Mnemonic::LdpD,
          .store = Mnemonic::StrD,
          .load = Mnemonic::LdrD,
          .pairSaved = UnwindOperation::SaveFloatPair,
          .saved = UnwindOperation::SaveFloat },
    });

    [[nodiscard]] SaveForms const& saveFormsOf(RegisterClass registerClass)
    {
        auto const found = std::ranges::find(SaveFormTable, registerClass, &SaveForms::registerClass);
        Require(found != SaveFormTable.end());
        return *found;
    }

    /// How transferSaves() moves one run of saves.
    enum class SaveRun : uint8_t
    {
        Single, ///< One register alone: str, ldr.
        Pair,   ///< Two adjacent registers of one file in adjacent slots: stp, ldp.
    };

    /// Visits @p saves as transferSaves() moves them: adjacent registers of one file in adjacent slots as a
    /// SaveRun::Pair (the first register named), any other one alone.
    template <typename Visit>
    void forEachSaveRun(std::span<SavedRegister const> saves, Visit const& visit)
    {
        auto index = std::size_t { 0 };
        while (index < saves.size())
        {
            auto const& first = saves[index];
            auto const paired = index + 1 < saves.size()
                                && saves[index + 1].reg.registerClass == first.reg.registerClass
                                && saves[index + 1].reg.number == first.reg.number + 1
                                && saves[index + 1].offset == first.offset + WordBytes;
            visit(first, paired ? SaveRun::Pair : SaveRun::Single);
            index += paired ? 2 : 1;
        }
    }

    /// The registers the entry poll's slow path keeps across PollSlow: every argument register of the
    /// internal convention and its result area's pointer, General then Float.
    [[nodiscard]] std::pmr::vector<PhysicalRegister> entryArgumentsOf(std::pmr::memory_resource& memory)
    {
        auto const& internal = pseudoRows::Internal;
        auto registers = std::pmr::vector<PhysicalRegister> { &memory };
        std::ranges::copy(internal.integerArguments, std::back_inserter(registers));
        if (internal.resultAreaPointer)
            registers.push_back(*internal.resultAreaPointer);
        std::ranges::copy(internal.floatArguments, std::back_inserter(registers));
        return registers;
    }

    /// How many registers the entry poll's slow path keeps (entryArgumentsOf()).
    [[nodiscard]] consteval std::size_t entryArgumentCount() noexcept
    {
        auto const& internal = pseudoRows::Internal;
        return internal.integerArguments.size() + (internal.resultAreaPointer ? 1U : 0U)
               + internal.floatArguments.size();
    }

    /// Visits the registers a poll's slow path keeps (pollKeptRegisters()): every allocatable register the
    /// host call clobbers that the Safepoint convention preserves, General then Float.
    template <typename Visit>
    constexpr void forEachPollKept(Visit const& visit)
    {
        machine::forEachCallerSaved(
            pseudoRows::Host, AllocatableGeneral, AllocatableFloat, [&](PhysicalRegister reg) {
                if (pseudoRows::Safepoint.calleeSaved.contains(reg))
                    visit(reg);
            });
    }

    /// @p bytes rounded up to 16.
    [[nodiscard]] constexpr uint64_t alignSixteen(uint64_t bytes) noexcept
    {
        return (bytes + 15) / 16 * 16;
    }

    /// Visits the registers a poll's slow path keeps in a function of @p wide (pollKeptRegisters()): without
    /// vectors, forEachPollKept()'s; with them, its General registers, then every allocatable Float register,
    /// v8–v15 among them, whose upper halves the host call clobbers (Safepoint's PreservedWidth::Full).
    template <typename Visit>
    constexpr void forEachPollKeptOf(machine::WideValues wide, Visit const& visit)
    {
        if (wide == machine::WideValues::No)
        {
            forEachPollKept(visit);
            return;
        }
        forEachPollKept([&](PhysicalRegister reg) {
            if (reg.registerClass == RegisterClass::General)
                visit(reg);
        });
        for (auto const reg: AllocatableFloat)
            visit(reg);
    }

    /// How many bytes a slow path of a function of @p wide keeps a register of @p registerClass in: a word,
    /// but a Float register's 16 bytes in a function of vectors (PollFloatSaveBytes).
    [[nodiscard]] constexpr int64_t keptBytesOf(RegisterClass registerClass,
                                                machine::WideValues wide) noexcept
    {
        return registerClass == RegisterClass::Float && wide == machine::WideValues::Yes
                   ? int64_t { PollFloatSaveBytes }
                   : WordBytes;
    }

    /// The slots of @p kept from @p first on: each its keptBytesOf(), the words first and the vectors after
    /// them at 16-byte offsets (the kept list holds every General register before every Float one).
    /// @return The saves; and the offset past the last, unrounded.
    [[nodiscard]] std::pair<std::pmr::vector<SavedRegister>, int64_t> keptSlotsOf(
        std::span<PhysicalRegister const> kept,
        int64_t first,
        machine::WideValues wide,
        std::pmr::memory_resource& memory)
    {
        auto saves = std::pmr::vector<SavedRegister> { &memory };
        auto offset = first;
        for (auto const reg: kept)
        {
            auto const bytes = keptBytesOf(reg.registerClass, wide);
            offset = (offset + bytes - 1) / bytes * bytes;
            saves.push_back(SavedRegister { .reg = reg, .offset = offset });
            offset += bytes;
        }
        return { std::move(saves), offset };
    }

    /// A poll's slow path's save area (pollPathBytes()) in a function of @p wide: a word per kept register,
    /// a q per Float one with vectors, rounded to 16.
    [[nodiscard]] constexpr uint64_t pollPathBytesOf(machine::WideValues wide) noexcept
    {
        auto bytes = uint64_t { 0 };
        forEachPollKeptOf(wide, [&](PhysicalRegister reg) {
            auto const size = static_cast<uint64_t>(keptBytesOf(reg.registerClass, wide));
            bytes = ((bytes + size - 1) / size * size) + size;
        });
        return alignSixteen(bytes);
    }

    /// The entry slow path's save area in a function of @p wide: the frame record and the kept registers,
    /// the float arguments as q with vectors (a v128 argument's 16 bytes: #210's review, S2), rounded to 16.
    [[nodiscard]] constexpr uint64_t entrySaveBytes(machine::WideValues wide) noexcept
    {
        auto const& internal = pseudoRows::Internal;
        auto const words =
            FrameRecordBytes + (8 * uint64_t { entryArgumentCount() - internal.floatArguments.size() });
        auto const floats =
            static_cast<uint64_t>(keptBytesOf(RegisterClass::Float, wide)) * internal.floatArguments.size();
        return alignSixteen(alignSixteen(words) + floats);
    }

} // namespace

// The callee pops its stack arguments (P5b Decision D7), which five sites lower without reading the row:
// ExpansionRows.def's epilogue (the pop before ret), its tail calls (sp straight to the callee's entry, which
// pops what this function's caller expects popped), CallDispatched and CallDirect (the caller's subtraction
// after the call) and the entry adapter (Trampoline.cpp). The row must say so.
static_assert(pseudoRows::Internal.stackArgumentCleanup == machine::StackArgumentCleanup::Callee,
              "arm64's lowering pops stack arguments in the callee: the internal row must be callee-pop");

void adjustStackPointer(IAssembler& assembler, uint64_t bytes, StackDirection direction)
{
    moveStackPointer(assembler, bytes, direction);
}

// --- The frame ------------------------------------------------------------------------------------------

Type typeOf(binary::ValueType const& type) noexcept
{
    switch (type.kind)
    {
        case binary::ValueKind::I32: return Type::I32;
        case binary::ValueKind::I64: return Type::I64;
        case binary::ValueKind::F32: return Type::F32;
        case binary::ValueKind::F64: return Type::F64;
        case binary::ValueKind::Ref: return Type::Ref;
        case binary::ValueKind::V128: return Type::V128;
    }
    core::unreachable(); // uncovered(value-kind-without-case)
} // uncovered(value-kind-without-case)

/// Saves or restores @p saves relative to @p base: adjacent registers of one file as a pair, any other one
/// alone.
void transferSaves(IAssembler& assembler,
                   std::span<SavedRegister const> saves,
                   GeneralRegister base,
                   SaveTransfer transfer,
                   UnwindRecording recording)
{
    Require(recording == UnwindRecording::Omitted
            || (base == GeneralRegister::StackPointer && transfer == SaveTransfer::Save));
    forEachSaveRun(saves, [&](SavedRegister const& first, SaveRun run) {
        auto const paired = run == SaveRun::Pair;
        auto const& forms = saveFormsOf(first.reg.registerClass);
        if (paired)
            emit(assembler,
                 transfer == SaveTransfer::Save ? forms.pairStore : forms.pairLoad,
                 { operandOf(first.reg),
                   operandOf(PhysicalRegister { .registerClass = first.reg.registerClass,
                                                .number = static_cast<uint8_t>(first.reg.number + 1) }),
                   at(base, first.offset) });
        else
            emit(assembler,
                 transfer == SaveTransfer::Save ? forms.store : forms.load,
                 { operandOf(first.reg), at(base, first.offset) });
        if (recording == UnwindRecording::Recorded)
            assembler.recordUnwind(paired ? forms.pairSaved : forms.saved,
                                   first.reg.number,
                                   static_cast<uint32_t>(first.offset));
    });
}

FrameShape frameShapeOf(machine::FrameLayout const& frame, std::pmr::memory_resource& memory)
{
    auto shape = FrameShape { .saves = std::pmr::vector<SavedRegister> { &memory } };
    for (auto const registerClass: { RegisterClass::General, RegisterClass::Float })
        for (auto const number: std::views::iota(uint8_t { 0 }, uint8_t { RegistersPerFile }))
            if (auto const saved = PhysicalRegister { .registerClass = registerClass, .number = number };
                frame.calleeSaved.contains(saved))
                shape.saves.push_back(SavedRegister { .reg = saved });
    // The context slot first, right above the frame record (contextSlot()), the saves past it.
    static_assert(contextSlot(machine::Architecture::Arm64).frameOffset
                  == static_cast<int32_t>(FrameRecordBytes));
    auto const first = FrameRecordBytes + frame.contextSlotBytes;
    static_assert(std::ranges::all_of(StackRuleRow.savedRegisterBytes,
                                      [](auto const bytes) { return bytes == uint64_t { WordBytes }; }),
                  "a save takes one word of the area in either file, as the rule counts it");
    // The allocator's rule, which sized the frame (StackRule::saveAreaBytes(): the slot and a word per save,
    // one area rounded to 16), the frame record above it: one formula for both.
    shape.saveAreaBytes =
        FrameRecordBytes + StackRuleRow.saveAreaBytes(frame.calleeSaved, frame.contextSlotBytes);
    for (auto const [index, save]: core::views::enumerate(shape.saves))
        save.offset = static_cast<int64_t>(first) + (WordBytes * static_cast<int64_t>(index));
    Require(frame.totalBytes >= shape.saveAreaBytes);
    shape.bodyBytes = frame.totalBytes - shape.saveAreaBytes;
    Require(shape.bodyBytes % 16 == 0 && shape.saveAreaBytes % 16 == 0
            && shape.bodyBytes >= frame.spillOffset + frame.spillBytes);
    return shape;
}

uint64_t entryPathBytes(machine::WideValues wide) noexcept
{
    return entrySaveBytes(wide);
}

std::pmr::vector<PhysicalRegister> pollKeptRegisters(std::pmr::memory_resource& memory,
                                                     machine::WideValues wide)
{
    auto kept = std::pmr::vector<PhysicalRegister> { &memory };
    forEachPollKeptOf(wide, [&](PhysicalRegister reg) { kept.push_back(reg); });
    return kept;
}

uint64_t pollPathBytes(machine::WideValues wide) noexcept
{
    return pollPathBytesOf(wide);
}

// --- Stubs and Refs -------------------------------------------------------------------------------------

namespace
{
    /// The stub's entry through x16 (ExecutionState::stubs, then its row), called: `ldr x16, stubs;
    /// ldr x16, [x16, #8 * stub]; blr x16`, three words, its arguments in place already.
    void callStubEntry(IAssembler& assembler, RuntimeStub stub)
    {
        emit(assembler, Mnemonic::LdrX, { reg(Scratch), stateAt(ExecutionStateField::Stubs) });
        emit(assembler,
             Mnemonic::LdrX,
             { reg(Scratch),
               at(Scratch,
                  static_cast<int64_t>(std::to_underlying(stub))
                      * static_cast<int64_t>(sizeof(void const*))) });
        emit(assembler, Mnemonic::Blr, { reg(Scratch) });
    }

    /// The stub's entry called (callStubEntry()); its status's W register tested, a failed one to @p failed.
    void callThroughStubTable(IAssembler& assembler, RuntimeStub stub, LocalLabel failed)
    {
        callStubEntry(assembler, stub);
        // StubResult's status comes back in the host's first result register.
        branch(
            assembler, Mnemonic::CbnzW, { operandOf(pseudoRows::Host.integerResults[0]), label() }, failed);
    }

    /// x0 and x1 from the pinned registers: every stub's first two arguments.
    void passContext(IAssembler& assembler)
    {
        moveGeneral(assembler, GeneralRegister::X0, ExecutionStateRegister);
        moveGeneral(assembler, GeneralRegister::X1, InstanceContextRegister);
    }
} // namespace

void callStubNow(IAssembler& assembler,
                 RuntimeStub stub,
                 std::optional<int64_t> operand,
                 LocalLabel failed,
                 std::pmr::memory_resource& memory)
{
    passContext(assembler);
    if (operand)
        expandConstant(
            assembler, GeneralRegister::X2, static_cast<uint64_t>(*operand), OperandWidth::X64, memory);
    callThroughStubTable(assembler, stub, failed);
}

void callStubWith(IAssembler& assembler, RuntimeStub stub, GeneralRegister operand, LocalLabel failed)
{
    Require(operand != GeneralRegister::X0 && operand != GeneralRegister::X1);
    moveGeneral(assembler, GeneralRegister::X2, operand);
    passContext(assembler);
    callThroughStubTable(assembler, stub, failed);
}

int64_t CellCursor::displacementOf(IAssembler& assembler, std::size_t index)
{
    Require(index >= _first);
    while (index - _first >= CellWindow)
    {
        emit(assembler,
             Mnemonic::AddImmediateX,
             { reg(_base),
               reg(_base),
               immediate(static_cast<int64_t>(CellWindow) * CellBytes),
               immediate(0) });
        _first += CellWindow;
    }
    return static_cast<int64_t>(index - _first) * CellBytes;
}

void refWordToCell(IAssembler& assembler,
                   GeneralRegister word,
                   GeneralRegister base,
                   int64_t cell,
                   GeneralRegister first,
                   GeneralRegister second)
{
    refWordToCellOf(
        [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
            emit(assembler, mnemonic, operands);
        },
        [&](RefRegister which, machine::OperandRole /*role*/) {
            return reg(std::array { word, first, second }[std::to_underlying(which)]);
        },
        at(base, cell),
        at(base, cell + WordBytes));
}

void refWordFromCell(IAssembler& assembler,
                     GeneralRegister word,
                     GeneralRegister base,
                     int64_t cell,
                     GeneralRegister temporary)
{
    // Word 0's kinds go straight into the word's own register, which the or then completes.
    refWordFromCellOf(
        [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
            emit(assembler, mnemonic, operands);
        },
        [&](RefRegister which, machine::OperandRole /*role*/) {
            return reg(std::array { word, word, temporary }[std::to_underlying(which)]);
        },
        at(base, cell),
        at(base, cell + WordBytes));
}

void transferSlot(IAssembler& assembler,
                  machine::PhysicalRegister value,
                  int64_t offset,
                  SaveTransfer transfer,
                  machine::ValueWidth width)
{
    Require(offset >= 0 && offset <= int64_t { UINT32_MAX });
    auto const slot = machine::Location::slot(value.registerClass, static_cast<uint32_t>(offset), width);
    auto const inRegister = machine::Location::of(value, width);
    expandMove(assembler,
               transfer == SaveTransfer::Save ? machine::Move { .from = inRegister, .to = slot }
                                              : machine::Move { .from = slot, .to = inRegister });
}

// --- The lowering ---------------------------------------------------------------------------------------

FunctionLowering::FunctionLowering(machine::MachineFunction const& function,
                                   machine::FrameLayout const& frame,
                                   machine::ModuleLabels const& labels,
                                   OsHardeningRow const& hardening,
                                   std::pmr::memory_resource& memory):
    _function { &function },
    _frame { &frame },
    _labels { &labels },
    _hardening { hardening },
    _memory { &memory },
    _blockEntries(function.blockCount(), BlockEntry::Direct, &memory),
    _shape { frameShapeOf(frame, memory) },
    _trapSites { &memory },
    _deferred { &memory },
    _directTailBranches { &memory }
{
    for (auto const target: jumpTableTargetsOf(function, memory))
        _blockEntries[std::to_underlying(target)] = BlockEntry::JumpTableTarget;
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const& edge: function.edges(machine::BlockId { block }))
            if (edge.kind == machine::EdgeKind::Exceptional)
                _blockEntries[std::to_underlying(edge.target)] = BlockEntry::LandingPad;
    if (function.blockCount() == 0)
        return; // uncovered(entry-opens-every-function)
    auto const instructions = function.instructions(machine::BlockId { 0 });
    if (instructions.empty() || function.instruction(instructions[0]).opcode != opcodeOf(Pseudo::Entry))
        return; // uncovered(entry-opens-every-function)
    auto const entry = function.operands(instructions[0]);
    _entry.polls = immediateOf(entry[0]) != 0;
    _entry.frame = static_cast<EntryFrame>(immediateOf(entry[1]));
    _entry.cost = static_cast<uint64_t>(immediateOf(entry[2]));
    if (entry.size() > 3)
        _incomingStackBytes = static_cast<uint64_t>(immediateOf(entry[3]));
}

std::pmr::vector<machine::BlockId> jumpTableTargetsOf(machine::MachineFunction const& function,
                                                      std::pmr::memory_resource& memory)
{
    // Marked per block first, so that a table naming a block thousands of times lists it once: the list is
    // bounded by the blocks, never by the labels. A switch's operands: the index, the count, the barrier,
    // then the fallback's and each target's label.
    auto named = std::pmr::vector<TableNaming>(function.blockCount(), TableNaming::Unnamed, &memory);
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        if (function.instruction(index).opcode == opcodeOf(Pseudo::Switch))
            for (auto const& target: function.operands(index).subspan(3))
                named[std::to_underlying(std::get<machine::LabelOperand>(target).block)] = TableNaming::Named;
    auto targets = std::pmr::vector<machine::BlockId> { &memory };
    targets.reserve(static_cast<std::size_t>(std::ranges::count(named, TableNaming::Named)));
    for (auto const [block, naming]: core::views::enumerate(named))
        if (naming == TableNaming::Named)
            targets.push_back(machine::BlockId { static_cast<uint32_t>(block) });
    return targets;
}

namespace
{
    /// What a hardening's slots are (FrameRows.def's hardening rows and a call target's opening, #541's L3):
    /// the facts of its OS row and that row's signing.
    class HardeningTrait
    {
      public:
        explicit HardeningTrait(OsHardeningRow const& row) noexcept: _row { &row } {}

        [[nodiscard]] machine::ExpansionFacts facts() const noexcept { return hardeningFactsOf(*_row); }

        /// @return The Mnemonic of @p form: the rows name no table form.
        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
        {
            ISOLINE_PRECONDITION(!machine::isExpansionTableForm(form));
            return static_cast<Mnemonic>(form);
        }

        /// @return Its signing, the frame description's.
        [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept
        {
            ISOLINE_PRECONDITION(std::cmp_equal(which, std::to_underlying(FrameImmediate::Signing)));
            return std::to_underlying(_row->signing);
        }

      private:
        OsHardeningRow const* _row;
    };
} // namespace

void placeHardening(IAssembler& assembler, OsHardeningRow const& row, HardeningSite site)
{
    auto const trait = HardeningTrait { row };
    for (auto const& hardening: HardeningTable)
        if (hardening.site == site && trait.facts().containsAll(hardening.when))
            expandSteps(assembler, hardening.steps, trait);
}

void enterCallTarget(IAssembler& assembler, OsHardeningRow const& row)
{
    expandSteps(assembler, frameRows::CallTargetSequence, HardeningTrait { row });
}

void pushFrameRecord(IAssembler& assembler, uint64_t bytes)
{
    Require(bytes % 16 == 0 && bytes <= 512);
    emit(assembler,
         Mnemonic::StpXPreIndex,
         { reg(GeneralRegister::FramePointer),
           reg(GeneralRegister::LinkRegister),
           at(GeneralRegister::StackPointer, -static_cast<int64_t>(bytes)) });
    assembler.recordUnwind(UnwindOperation::SaveFramePointerPair,
                           std::to_underlying(GeneralRegister::FramePointer),
                           static_cast<uint32_t>(bytes));
}

void setFramePointer(IAssembler& assembler)
{
    moveStack(assembler, GeneralRegister::FramePointer, GeneralRegister::StackPointer);
    assembler.recordUnwind(
        UnwindOperation::SetFramePointer, std::to_underlying(GeneralRegister::FramePointer), 0);
}

void FunctionLowering::enterBlock(IAssembler& assembler, machine::BlockId block)
{
    switch (_blockEntries[std::to_underlying(block)])
    {
        case BlockEntry::Direct: return;
        case BlockEntry::JumpTableTarget:
            placeHardening(assembler, _hardening, HardeningSite::JumpTarget);
            return;
        case BlockEntry::LandingPad:
            // The resume sequence's br x17 lands here (P5b Decision D15): its pad, then this frame's own
            // InstanceContext from its context slot, before the edge's moves and anything that reads it. The
            // frame and stack pointers are this frame's; no other register is.
            placeHardening(assembler, _hardening, HardeningSite::JumpTarget);
            Require(_frame->contextSlotBytes != 0); // a function with handlers keeps the slot
            reloadContext(assembler);
            return;
    }
}

bool FunctionLowering::entersWithCode(machine::BlockId block) const
{
    switch (_blockEntries[std::to_underlying(block)])
    {
        case BlockEntry::Direct: return false;
        case BlockEntry::JumpTableTarget:
            return placementOf(_hardening, HardeningSite::JumpTarget).has_value();
        case BlockEntry::LandingPad: return true;
    }
    return false; // uncovered(enumeration-exhausted)
}

void FunctionLowering::beginBody()
{
    // What the prologue deferred stays: its trap sites and the entry poll's slow path follow the body too.
    _trapSites.resize(_prologueTrapSites);
    _deferred.resize(_prologueDeferred);
    _pendingExit.reset();
    _unwoundExit.reset();
}

LocalLabel FunctionLowering::trapSiteOf(IAssembler& assembler,
                                        TrapCode code,
                                        std::optional<PhysicalRegister> countdown)
{
    for (auto const& site: _trapSites)
        if (site.code == code && site.countdown == countdown)
            return site.label;
    _trapSites.push_back(TrapSite { .code = code, .countdown = countdown, .label = assembler.label() });
    return _trapSites.back().label;
}

LocalLabel FunctionLowering::pendingExit(IAssembler& assembler)
{
    if (!_pendingExit)
        _pendingExit = assembler.label();
    return *_pendingExit;
}

LocalLabel FunctionLowering::unwoundExit(IAssembler& assembler)
{
    if (!_unwoundExit)
        _unwoundExit = assembler.label();
    return *_unwoundExit;
}

void FunctionLowering::resumeSequence(IAssembler& assembler)
{
    // A stub's status in w0 other than StubSucceeded: Resume to the landing pad the unwinder chose (P5b
    // Decision D15), anything else to the pending exit. The shadow stack pops exactly the native frames left
    // (physicalFrames into w17, P7's GCS row; nothing without GCS), then sp and x29 are the catching frame's
    // and br x17 enters its pad (BTYPE 01, which bti j accepts). x28 is the store's in every frame; the pad
    // reloads x27 itself.
    assembler.bind(*_unwoundExit);
    emit(assembler,
         Mnemonic::SubsImmediateW,
         { reg(GeneralRegister::Zero),
           reg(GeneralRegister::X0),
           immediate(static_cast<int64_t>(StubResumed)),
           immediate(0) });
    branch(
        assembler, Mnemonic::BCond, { condition(ConditionCode::NotEqual), label() }, pendingExit(assembler));
    auto const resume = [](ResumeTargetField field) {
        return static_cast<int64_t>(layoutOf(ExecutionStateField::Resume).offset)
               + static_cast<int64_t>(layoutOf(field).offset);
    };
    emit(assembler,
         Mnemonic::LdrW,
         { reg(SecondValue), at(ExecutionStateRegister, resume(ResumeTargetField::PhysicalFrames)) });
    placeHardening(assembler, _hardening, HardeningSite::ResumePop);
    emit(assembler,
         Mnemonic::LdrX,
         { reg(Scratch), at(ExecutionStateRegister, resume(ResumeTargetField::StackPointer)) });
    moveStack(assembler, GeneralRegister::StackPointer, Scratch);
    emit(assembler,
         Mnemonic::LdrX,
         { reg(GeneralRegister::FramePointer),
           at(ExecutionStateRegister, resume(ResumeTargetField::FramePointer)) });
    emit(assembler,
         Mnemonic::LdrX,
         { reg(SecondValue), at(ExecutionStateRegister, resume(ResumeTargetField::LandingPad)) });
    emit(assembler, Mnemonic::Br, { reg(SecondValue) });
}

void FunctionLowering::reloadContext(IAssembler& assembler)
{
    // After a call whose callee may have tail-called another instance's function, which returned here with
    // its context in x27 (P5b Decision D7).
    if (_frame->contextSlotBytes != 0)
        emit(assembler,
             Mnemonic::LdrX,
             { reg(InstanceContextRegister),
               at(GeneralRegister::FramePointer, contextSlot(machine::Architecture::Arm64).frameOffset) });
}

FunctionLowering::FrameValues const& FunctionLowering::frameValues()
{
    if (_frameValues)
        return *_frameValues;
    using machine::ExpansionFact;
    auto values = FrameValues { .body = StackAllocation { _shape.bodyBytes, *_memory },
                                .facts = hardeningFactsOf(_hardening).with(ExpansionFact::HasFrame),
                                .saves = std::pmr::vector<SavedRun> { _memory },
                                .keptGenerals = std::pmr::vector<SavedRun> { _memory },
                                .keptFloats = std::pmr::vector<SavedRun> { _memory } };
    auto const add = [&values](bool holds, ExpansionFact fact) {
        if (holds)
            values.facts = values.facts.with(fact);
    };
    // A number as its immediates within their reach, else as the instructions that make it in x17.
    auto const partsOf = [this](uint64_t number) {
        return number < NumberParts::ImmediateReach
                   ? NumberParts::ofImmediates(number)
                   : NumberParts::synthesized(number, OperandWidth::X64, *_memory);
    };
    auto const isPaired = [](SaveRun run) {
        return run == SaveRun::Pair;
    };
    values.saves.reserve(_shape.saves.size());
    forEachSaveRun(_shape.saves, [&](SavedRegister const& first, SaveRun run) {
        values.saves.push_back(SavedRun { .first = first, .isPaired = isPaired(run) });
    });
    auto const wide = _function->wideValues();
    if (_entry.polls)
    {
        values.keptBytes = entrySaveBytes(wide);
        auto const kept = entryArgumentsOf(*_memory);
        auto const saves = keptSlotsOf(kept, static_cast<int64_t>(FrameRecordBytes), wide, *_memory).first;
        auto const isFloat = [](SavedRegister const& save) {
            return save.reg.registerClass == RegisterClass::Float;
        };
        auto const floats = std::span { std::ranges::find_if(saves, isFloat), saves.end() };
        forEachSaveRun(std::span { saves }.first(saves.size() - floats.size()),
                       [&](SavedRegister const& first, SaveRun run) {
                           values.keptGenerals.push_back(
                               SavedRun { .first = first, .isPaired = isPaired(run) });
                       });
        forEachSaveRun(floats, [&](SavedRegister const& first, SaveRun run) {
            // A vector's 16 bytes each alone; the words of a function without them all in pairs.
            Require(isPaired(run) == (wide == machine::WideValues::No));
            values.keptFloats.push_back(SavedRun { .first = first, .isPaired = isPaired(run) });
        });
    }
    add(_entry.polls, ExpansionFact::Charged);
    add(wide == machine::WideValues::Yes, ExpansionFact::KeepsVectors);
    if (_entry.frame != EntryFrame::None)
    {
        add(true, ExpansionFact::AccountsFrame);
        add(_entry.frame == EntryFrame::Charge, ExpansionFact::ChargesFrame);
        add(_entry.frame == EntryFrame::Check, ExpansionFact::ChecksFrame);
        add(_entry.cost >= NumberParts::ImmediateReach, ExpansionFact::LargeFrameCost);
        values.cost = partsOf(_entry.cost);
    }
    // A frame only checked, and small, needs no check of its own (machine::UncheckedLeafFrameBytes).
    if (_entry.frame != EntryFrame::Check || _frame->totalBytes > machine::UncheckedLeafFrameBytes)
    {
        add(true, ExpansionFact::ChecksNativeStack);
        add(_frame->totalBytes >= NumberParts::ImmediateReach, ExpansionFact::LargeFrame);
        values.bytes = partsOf(_frame->totalBytes);
    }
    values.facts = values.facts.unitedWith(values.body.facts());
    add(_shape.bodyBytes == 0, ExpansionFact::EmptyFrame);
    add(_frame->contextSlotBytes != 0, ExpansionFact::KeepsContext);
    Require(_incomingStackBytes <= UINT32_MAX);
    add(_incomingStackBytes != 0, ExpansionFact::CalleeCleanup);
    add(_incomingStackBytes >= NumberParts::ImmediateReach, ExpansionFact::LargeCleanup);
    if (_incomingStackBytes < NumberParts::ImmediateReach)
        values.popped = NumberParts::ofImmediates(_incomingStackBytes);
    _frameValues = std::move(values);
    return *_frameValues;
}

/// What a frame's slots are (FrameRows.def's sequences and Pseudo::Return's row, #541's L3): the function's
/// frame values (frameValues()), the registers its roles name, its table's entries, the entry's trap site and
/// its two labels a tail entry goes on from, and its poll's slow path deferred past everything else.
class FunctionLowering::FrameTrait
{
  public:
    /// The trait of @p lowering's frame, emitted into @p assembler.
    FrameTrait(FunctionLowering& lowering, IAssembler& assembler):
        _lowering { &lowering }, _assembler { &assembler }, _values { &lowering.frameValues() }
    {
    }

    [[nodiscard]] machine::ExpansionFacts facts() const noexcept { return _values->facts; }

    /// @return The Mnemonic of @p form: the first instruction that makes the frame's cost, its bytes or its
    /// page
    ///         count, for a table form.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        if (!machine::isExpansionTableForm(form))
            return static_cast<Mnemonic>(form);
        if (form == expansionRows::frameTable(FrameForm::CostFirst))
            return _values->cost.firstForm();
        if (form == expansionRows::frameTable(FrameForm::FrameFirst))
            return _values->bytes.firstForm();
        return _values->body.formOf(form);
    }

    /// @return The register of @p role: x28, x27, x15, sp, x29, x30, or x16 and x17 (Scratch 0 and 1).
    [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t index) const noexcept
    {
        switch (role)
        {
            case machine::ExpansionRole::ExecutionState: return reg(ExecutionStateRegister);
            case machine::ExpansionRole::InstanceContext: return reg(InstanceContextRegister);
            case machine::ExpansionRole::Countdown: return reg(EntryCountdown);
            case machine::ExpansionRole::StackPointer: return reg(GeneralRegister::StackPointer);
            case machine::ExpansionRole::FramePointer: return reg(GeneralRegister::FramePointer);
            case machine::ExpansionRole::Link: return reg(GeneralRegister::LinkRegister);
            default: break;
        }
        ISOLINE_PRECONDITION(role == machine::ExpansionRole::Scratch && index < 2);
        return reg(index == 0 ? Scratch : SecondValue);
    }

    [[nodiscard]] static MachineOperand zero() noexcept { return reg(GeneralRegister::Zero); }

    /// @return The save area's bytes, the body's, or what the entry poll's slow path keeps its registers in.
    [[nodiscard]] int64_t frameValue(machine::FrameQuantity quantity) const noexcept
    {
        switch (quantity)
        {
            case machine::FrameQuantity::PushedBytes:
                return static_cast<int64_t>(_lowering->_shape.saveAreaBytes);
            case machine::FrameQuantity::AllocatedBytes:
                return static_cast<int64_t>(_lowering->_shape.bodyBytes);
            case machine::FrameQuantity::KeptBytes: return static_cast<int64_t>(_values->keptBytes);
            default: break;
        }
        ISOLINE_INVARIANT(false); // uncovered(frame-quantity-of-no-row)
        return 0;                 // uncovered(frame-quantity-of-no-row)
    }

    /// @return The frame's signing, the entry poll's site, or a halfword of the bytes a return pops.
    [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept
    {
        switch (static_cast<FrameImmediate>(which))
        {
            case FrameImmediate::Signing: return std::to_underlying(_lowering->_hardening.signing);
            case FrameImmediate::EntrySite: return std::to_underlying(runtime::PollSite::FunctionEntry);
            case FrameImmediate::PoppedLow:
                return static_cast<int64_t>(_lowering->_incomingStackBytes & 0xFFFFU);
            case FrameImmediate::PoppedHigh:
                return static_cast<int64_t>(_lowering->_incomingStackBytes >> 16U);
        }
        ISOLINE_INVARIANT(false); // uncovered(exhaustive-switch)
        return 0;                 // uncovered(exhaustive-switch)
    }

    /// @return A frame record's push or pop, [x16], the context slot, or an operand of a number's first
    /// instruction.
    [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
    {
        auto const area = static_cast<int64_t>(_lowering->_shape.saveAreaBytes);
        auto const kept = static_cast<int64_t>(_values->keptBytes);
        switch (static_cast<FrameOperand>(which))
        {
            case FrameOperand::PushRecord: return at(GeneralRegister::StackPointer, -area);
            case FrameOperand::PushedRecord: return at(GeneralRegister::StackPointer, area);
            case FrameOperand::PushKept: return at(GeneralRegister::StackPointer, -kept);
            case FrameOperand::KeptRecord: return at(GeneralRegister::StackPointer, kept);
            case FrameOperand::AtScratch: return at(Scratch);
            case FrameOperand::ContextSlot:
                return at(GeneralRegister::FramePointer,
                          contextSlot(machine::Architecture::Arm64).frameOffset);
            case FrameOperand::CostFirstValue: return _values->cost.firstOperand(1);
            case FrameOperand::CostFirstShift: return _values->cost.firstOperand(2);
            case FrameOperand::FrameFirstValue: return _values->bytes.firstOperand(1);
            case FrameOperand::FrameFirstShift: return _values->bytes.firstOperand(2);
        }
        return _values->body.tableOperand(which);
    }

    /// @return How many runs or parts @p iteration has.
    [[nodiscard]] std::size_t countOf(machine::ExpansionIteration iteration) const noexcept
    {
        return walksRuns(iteration) ? runsOf(iteration).size() : partsOf(iteration).size();
    }

    /// @return PairedElement and FloatElement of a run of saves; none of a number's part.
    [[nodiscard]] machine::ExpansionFacts elementFacts(machine::ExpansionElement element) const noexcept
    {
        auto facts = machine::ExpansionFacts {};
        if (!walksRuns(element.iteration))
            return facts;
        auto const& run = runsOf(element.iteration)[element.index];
        if (run.isPaired)
            facts = facts.with(machine::ExpansionFact::PairedElement);
        if (run.first.reg.registerClass == RegisterClass::Float)
            facts = facts.with(machine::ExpansionFact::FloatElement);
        return facts;
    }

    /// @return Of a run, its first register, its second (part 1) or its slot's offset (part 2); of a number's
    /// part,
    ///         its immediate, shift or bytes.
    [[nodiscard]] MachineOperand element(machine::ExpansionElement element) const noexcept
    {
        if (!walksRuns(element.iteration))
            return partsOf(element.iteration).element(element);
        auto const& first = runsOf(element.iteration)[element.index].first;
        if (element.part == 2)
            return immediate(first.offset);
        return operandOf(
            PhysicalRegister { .registerClass = first.reg.registerClass,
                               .number = static_cast<uint8_t>(first.reg.number + element.part) });
    }

    /// @return A run's slot, at sp: the save area's bottom, or the kept registers'.
    [[nodiscard]] MachineOperand elementAddress(machine::ExpansionElement element) const noexcept
    {
        ISOLINE_PRECONDITION(walksRuns(element.iteration)); // only a run has a slot
        return at(GeneralRegister::StackPointer, runsOf(element.iteration)[element.index].first.offset);
    }

    /// @return The trap site of CallStackExhausted, or where a tail entry goes on: past the call target's
    /// hardening, or
    ///         at the native stack check.
    [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t /*index*/) const
    {
        if (label == machine::FunctionLabel::PastSigning)
            return _lowering->_entry.pastSigning;
        if (label == machine::FunctionLabel::NativeCheck)
            return _lowering->_entry.nativeCheck;
        Require(label == machine::FunctionLabel::TrapSite);
        return _lowering->trapSiteOf(*_assembler, TrapCode::CallStackExhausted, std::nullopt);
    }

    /// Calls PollSlow of the entry's site as callStubNow() does, a failed status to the pending exit.
    void stubCall(uint16_t stub, std::span<MachineOperand const> words) const
    {
        Require(words.size() == 1);
        callStubNow(*_assembler,
                    static_cast<RuntimeStub>(stub),
                    immediateOf(words[0]),
                    _lowering->pendingExit(*_assembler),
                    *_lowering->_memory);
    }

    /// Defers the prologue's one section @p section, the entry poll's slow path, where the entry polls.
    void defer(machine::DeferredSection<LocalLabel> const& section) const
    {
        if (!_values->facts.contains(machine::ExpansionFact::Charged))
            return;
        _lowering->_deferred.push_back(OutOfLinePath { .kind = OutOfLinePath::Kind::FrameSection,
                                                       .section = section.entry,
                                                       .order = section.order,
                                                       .label = section.label,
                                                       .resume = section.resume.value_or(LocalLabel {}) });
    }

  private:
    /// @return Whether @p iteration walks runs of registers, rather than a number's parts.
    [[nodiscard]] static constexpr bool walksRuns(machine::ExpansionIteration iteration) noexcept
    {
        using enum machine::ExpansionIteration;
        return iteration == SavedRegisters || iteration == RestoredRegisters
               || iteration == KeptGeneralRegisters || iteration == KeptFloatRegisters;
    }

    /// @return The runs @p iteration walks (walksRuns()): the saves, but for the entry poll's kept registers.
    [[nodiscard]] std::span<SavedRun const> runsOf(machine::ExpansionIteration iteration) const noexcept
    {
        switch (iteration)
        {
            case machine::ExpansionIteration::KeptGeneralRegisters: return _values->keptGenerals;
            case machine::ExpansionIteration::KeptFloatRegisters: return _values->keptFloats;
            default: return _values->saves;
        }
    }

    [[nodiscard]] NumberParts const& partsOf(machine::ExpansionIteration iteration) const noexcept
    {
        switch (iteration)
        {
            case machine::ExpansionIteration::CostParts: return _values->cost;
            case machine::ExpansionIteration::FrameParts: return _values->bytes;
            case machine::ExpansionIteration::PoppedParts: return _values->popped;
            default: return _values->body.partsOf(iteration);
        }
    }

    FunctionLowering* _lowering;
    IAssembler* _assembler;
    FrameValues const* _values;
};

void FunctionLowering::prologue(IAssembler& assembler)
{
    _trapSites.clear();
    _deferred.clear();
    _directTailBranches.clear();
    _pendingExit.reset();
    _unwoundExit.reset();
    _entry.pastSigning = assembler.label();
    _entry.nativeCheck = assembler.label();
    auto const& row = frameRowOf(_hardening.abi);
    auto const trait = FrameTrait { *this, assembler };
    expandSteps(assembler, row.prologue, trait);
    expandSteps(assembler, row.bodyEntry, trait);
    _prologueTrapSites = _trapSites.size();
    _prologueDeferred = _deferred.size();
}

void FunctionLowering::leaveFrame(IAssembler& assembler)
{
    expandSteps(assembler, frameRowOf(_hardening.abi).epilogue, FrameTrait { *this, assembler });
}

void FunctionLowering::emitFrameSection(IAssembler& assembler, OutOfLinePath const& path)
{
    expandSection(
        assembler,
        frameRowOf(_hardening.abi).prologue,
        machine::DeferredSection<LocalLabel> {
            .order = path.order, .entry = path.section, .label = path.label, .resume = path.resume },
        FrameTrait { *this, assembler });
}

/// What a stack parameter's slots are (LoadIncoming*'s rows, #541's L3): its operands (register, offset among
/// the incoming arguments), its slot class's load, and its slot above the frame, [sp, #frame + offset], or in
/// x16 past the load's reach.
class FunctionLowering::IncomingTrait
{
  public:
    /// The trait of @p pseudo of @p operands in a frame of @p frameBytes.
    IncomingTrait(uint64_t frameBytes, Pseudo pseudo, std::span<MachineOperand const> operands):
        _operands { operands },
        _load { loadOf(pseudo) },
        _offset { frameBytes + static_cast<uint64_t>(immediateOf(operands[1])) }
    {
        Require(_offset <= UINT32_MAX
                && _offset % WordBytes == 0); // a frame within the frame rule, slots whole words
        // The load scales its 12-bit offset by its slot's bytes; add's immediate has 12 bits, shifted by 12.
        auto const scale = uint64_t { pseudo == Pseudo::LoadIncomingVector ? 16U : 8U };
        auto const isScaled = _offset % scale == 0;
        if (isScaled && _offset <= 4095 * scale)
            return;
        _facts = machine::ExpansionFacts { isScaled && _offset < NumberParts::ImmediateReach
                                               ? machine::ExpansionFact::SlotPastReach
                                               : machine::ExpansionFact::SlotAddressWhole };
    }

    [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

    /// @return SlotPastReach or SlotAddressWhole, as its slot's offset asks.
    [[nodiscard]] machine::ExpansionFacts facts() const noexcept { return _facts; }

    /// @return Its slot class's load, or the Mnemonic of @p form.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        return form == expansionRows::table(IncomingForm::Load) ? _load : static_cast<Mnemonic>(form);
    }

    /// @return sp, or x16 (Scratch 0).
    [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t index) const noexcept
    {
        ISOLINE_PRECONDITION(role == machine::ExpansionRole::StackPointer
                             || (role == machine::ExpansionRole::Scratch && index == 0));
        return reg(role == machine::ExpansionRole::StackPointer ? GeneralRegister::StackPointer : Scratch);
    }

    /// @return Its offset's low halfword, or what is above its load's part of it.
    [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept
    {
        if (static_cast<IncomingImmediate>(which) == IncomingImmediate::Low)
            return static_cast<int64_t>(_offset & 0xFFFFU);
        return static_cast<int64_t>(isWhole() ? _offset >> 16U : _offset >> 12U);
    }

    /// @return Its slot.
    [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
    {
        ISOLINE_PRECONDITION(std::cmp_equal(which, std::to_underlying(IncomingOperand::Slot)));
        if (_facts.empty())
            return at(GeneralRegister::StackPointer, static_cast<int64_t>(_offset));
        return at(Scratch, isWhole() ? 0 : static_cast<int64_t>(_offset & 0xFFFU));
    }

  private:
    [[nodiscard]] static Mnemonic loadOf(Pseudo pseudo) noexcept
    {
        switch (pseudo)
        {
            case Pseudo::LoadIncomingVector: return Mnemonic::LdrQ;
            case Pseudo::LoadIncomingFloat: return Mnemonic::LdrD;
            default: return Mnemonic::LdrX;
        }
    }

    [[nodiscard]] bool isWhole() const noexcept
    {
        return _facts.contains(machine::ExpansionFact::SlotAddressWhole);
    }

    std::span<MachineOperand const> _operands;
    Mnemonic _load;
    uint64_t _offset;
    machine::ExpansionFacts _facts {};
};

/// What a vector constant's slots are (LoadVectorConstant's row, #541's L3): its operands (register, low and
/// high quadwords), x16 and its entry in the module's pool.
class FunctionLowering::VectorConstantTrait
{
  public:
    /// The trait of a constant of @p operands, in the pool of @p lowering's module.
    VectorConstantTrait(FunctionLowering const& lowering, std::span<MachineOperand const> operands):
        _operands { operands }
    {
        Require(lowering._labels->vectorConstants != nullptr);
        _entry = localOf(
            lowering._labels->vectorConstants->labelOf(static_cast<uint64_t>(immediateOf(operands[1])),
                                                       static_cast<uint64_t>(immediateOf(operands[2]))));
    }

    [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

    /// @return The Mnemonic of @p form: the row names no table form.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        ISOLINE_PRECONDITION(!machine::isExpansionTableForm(form));
        return static_cast<Mnemonic>(form);
    }

    /// @return x16.
    [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t index) const noexcept
    {
        ISOLINE_PRECONDITION(role == machine::ExpansionRole::Scratch && index == 0);
        return reg(Scratch);
    }

    /// @return Its entry.
    [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t /*index*/) const noexcept
    {
        ISOLINE_PRECONDITION(label == machine::FunctionLabel::VectorConstant);
        return _entry;
    }

  private:
    std::span<MachineOperand const> _operands;
    LocalLabel _entry {};
};

namespace
{
    /// What a body over its operands, x27 and the zero register alone is given: RestoreInstanceContext's.
    class OperandTrait
    {
      public:
        explicit OperandTrait(std::span<MachineOperand const> operands) noexcept: _operands { operands } {}

        [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

        /// @return The Mnemonic of @p form: the row names no table form.
        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
        {
            ISOLINE_PRECONDITION(!machine::isExpansionTableForm(form));
            return static_cast<Mnemonic>(form);
        }

        /// @return x27, the instance context's register.
        [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t /*index*/) const noexcept
        {
            ISOLINE_PRECONDITION(role == machine::ExpansionRole::InstanceContext);
            return reg(InstanceContextRegister);
        }

        [[nodiscard]] static MachineOperand zero() noexcept { return reg(GeneralRegister::Zero); }

      private:
        std::span<MachineOperand const> _operands;
    };
} // namespace

/// What a subject trap's slots are (TrapIfSubject's and TrapIfZeroSubject's rows,
/// machine/ExpansionInterpreter.hpp's trait): its operands (condition or tested register, code, subject and,
/// where it stores one, countdown), the execution state's register and x16, its pending word's halves, the
/// module's trap exit, and its site deferred with the body's paths.
class FunctionLowering::TrapSubjectTrait
{
  public:
    /// The trait of instruction @p instruction, of @p operands, lowered by @p lowering.
    TrapSubjectTrait(FunctionLowering& lowering,
                     uint32_t instruction,
                     std::span<MachineOperand const> operands) noexcept:
        _lowering { &lowering }, _instruction { instruction }, _operands { operands }
    {
    }

    [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

    /// @return CountdownOperand where the pseudo names the step countdown, its fourth operand.
    [[nodiscard]] machine::ExpansionFacts facts() const noexcept
    {
        return _operands.size() > 3 ? machine::ExpansionFacts { machine::ExpansionFact::CountdownOperand }
                                    : machine::ExpansionFacts {};
    }

    /// @return The Mnemonic of @p form: the rows name no table form.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        ISOLINE_PRECONDITION(!machine::isExpansionTableForm(form));
        return static_cast<Mnemonic>(form);
    }

    /// @return The execution state's register, or x16, the pending word's (Scratch 0).
    [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t index) const noexcept
    {
        ISOLINE_PRECONDITION(role == machine::ExpansionRole::ExecutionState
                             || (role == machine::ExpansionRole::Scratch && index == 0));
        return reg(role == machine::ExpansionRole::ExecutionState ? ExecutionStateRegister : Scratch);
    }

    /// @return A halfword of the pending word of the trap's code, its subject present.
    [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept
    {
        auto const word = machine::pendingTrapWord(static_cast<TrapCode>(immediateOf(_operands[1])),
                                                   SubjectPresence::Present);
        switch (static_cast<TrapSiteImmediate>(which))
        {
            case TrapSiteImmediate::PendingWordLow: return word & 0xFFFFU;
            case TrapSiteImmediate::PendingWordHigh: return word >> 16U;
            case TrapSiteImmediate::PendingWordAbsent: break; // uncovered(exhaustive-switch): TrapSiteBody's
        }
        ISOLINE_INVARIANT(false); // uncovered(exhaustive-switch)
        return 0;
    }

    /// @return The module's trap exit, the one function label the rows name.
    [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t /*index*/) const noexcept
    {
        ISOLINE_PRECONDITION(label == machine::FunctionLabel::TrapExit);
        return localOf(_lowering->_labels->trapExit);
    }

    /// Defers the site @p section, with the body's paths.
    void defer(machine::DeferredSection<LocalLabel> const& section) const
    {
        _lowering->_deferred.push_back(OutOfLinePath { .kind = OutOfLinePath::Kind::Section,
                                                       .section = section.entry,
                                                       .order = section.order,
                                                       .label = section.label,
                                                       .resume = section.resume.value_or(LocalLabel {}),
                                                       .instruction = _instruction });
    }

  private:
    FunctionLowering* _lowering;
    uint32_t _instruction;
    std::span<MachineOperand const> _operands;
};

/// What a trap's slots are (Trap's, TrapIf's, TrapIfZero's and TrapIfPending's rows, #541's L1): its
/// operands, TrapIfZero's cbz at its register's width, the shared trap site of its code and the body's
/// pending exit.
class FunctionLowering::TrapTrait
{
  public:
    /// The trait of a trap @p pseudo of @p operands, lowered by @p lowering into @p assembler.
    TrapTrait(FunctionLowering& lowering,
              IAssembler& assembler,
              Pseudo pseudo,
              std::span<MachineOperand const> operands) noexcept:
        _lowering { &lowering },
        _assembler { &assembler },
        _operands { operands },
        _countdownAt { PseudoContractTable[std::to_underlying(pseudo)].operands.count - 1 }
    {
    }

    [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

    /// @return The Mnemonic of @p form: TrapIfZero's cbz w or cbz x by its width, its operand 2.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        if (!machine::isExpansionTableForm(form))
            return static_cast<Mnemonic>(form);
        ISOLINE_PRECONDITION(form == expansionRows::table(TrapForm::ZeroTest));
        return static_cast<OperandWidth>(immediateOf(_operands[2])) == OperandWidth::W32 ? Mnemonic::CbzW
                                                                                         : Mnemonic::CbzX;
    }

    /// @return The trap site of the code its operand @p index names, storing the countdown its contract's
    /// last operand names, if any (TrapSite); or the body's pending exit (PendingExit).
    [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t index) const
    {
        if (label == machine::FunctionLabel::PendingExit)
            return _lowering->pendingExit(*_assembler);
        ISOLINE_PRECONDITION(label == machine::FunctionLabel::TrapSite);
        return _lowering->trapSiteOf(*_assembler,
                                     static_cast<TrapCode>(immediateOf(_operands[index])),
                                     trapCountdownOf(_operands, _countdownAt));
    }

  private:
    FunctionLowering* _lowering;
    IAssembler* _assembler;
    std::span<MachineOperand const> _operands;
    std::size_t _countdownAt; ///< Where the countdown its site stores is named, if it is.
};

/// What a shared trap site's slots are (TrapSiteBody, #541's L1): the countdown it stores first, if any, as
/// its operand 0, its code's pending word, the execution state's register, x16 and the module's trap exit.
class FunctionLowering::TrapSiteTrait
{
  public:
    /// The trait of the site of @p code storing @p countdown first, if any, lowered by @p lowering.
    TrapSiteTrait(FunctionLowering const& lowering,
                  TrapCode code,
                  std::optional<PhysicalRegister> countdown) noexcept:
        _lowering { &lowering },
        _code { code },
        _countdown { countdown ? std::array { operandOf(*countdown) } : std::array<MachineOperand, 1> {} },
        _count { countdown ? std::size_t { 1 } : std::size_t { 0 } }
    {
    }

    TrapSiteTrait(TrapSiteTrait const&) = delete;
    TrapSiteTrait& operator=(TrapSiteTrait const&) = delete;
    TrapSiteTrait(TrapSiteTrait&&) = delete;
    TrapSiteTrait& operator=(TrapSiteTrait&&) = delete;
    ~TrapSiteTrait() = default;

    [[nodiscard]] std::span<MachineOperand const> operands() const noexcept
    {
        return std::span { _countdown }.first(_count);
    }

    /// @return CountdownOperand where the site stores the countdown first.
    [[nodiscard]] machine::ExpansionFacts facts() const noexcept
    {
        return _count != 0 ? machine::ExpansionFacts { machine::ExpansionFact::CountdownOperand }
                           : machine::ExpansionFacts {};
    }

    /// @return The Mnemonic of @p form: the body names no table form.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        ISOLINE_PRECONDITION(!machine::isExpansionTableForm(form));
        return static_cast<Mnemonic>(form);
    }

    /// @return The execution state's register, or x16, the pending word's (Scratch 0).
    [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t index) const noexcept
    {
        ISOLINE_PRECONDITION(role == machine::ExpansionRole::ExecutionState
                             || (role == machine::ExpansionRole::Scratch && index == 0));
        return reg(role == machine::ExpansionRole::ExecutionState ? ExecutionStateRegister : Scratch);
    }

    /// @return The pending word of the site's code, no subject present.
    [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept
    {
        ISOLINE_PRECONDITION(std::cmp_equal(which, std::to_underlying(TrapSiteImmediate::PendingWordAbsent)));
        return machine::pendingTrapWord(_code, SubjectPresence::Absent);
    }

    /// @return The module's trap exit, the one function label the body names.
    [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t /*index*/) const noexcept
    {
        ISOLINE_PRECONDITION(label == machine::FunctionLabel::TrapExit);
        return localOf(_lowering->_labels->trapExit);
    }

  private:
    FunctionLowering const* _lowering;
    TrapCode _code;
    std::array<MachineOperand, 1> _countdown;
    std::size_t _count;
};

/// What a switch's slots are (Pseudo::Switch's row, #541's L1): its operands (index, count, barrier, labels),
/// x16 and x17, the zero register, its barrier and the width of its count as facts, the instructions that
/// make its count (synthesizeConstant()) and its jump table's entry.
class FunctionLowering::SwitchTrait
{
  public:
    /// The trait of a switch of @p operands, its count synthesized of @p memory.
    SwitchTrait(std::span<MachineOperand const> operands, std::pmr::memory_resource& memory):
        _operands { operands },
        _count { synthesizeConstant(
            static_cast<uint64_t>(immediateOf(operands[1])), OperandWidth::W32, memory) }
    {
        ISOLINE_INVARIANT(!_count.empty() && _count.size() <= 2); // a 32-bit constant takes one or two
    }

    [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

    /// @return SwitchBarrier where its barrier is SpeculationBarrier::AfterClamp (operand 2), SwitchCountWide
    ///         where its count takes two instructions.
    [[nodiscard]] machine::ExpansionFacts facts() const noexcept
    {
        auto facts = machine::ExpansionFacts {};
        if (static_cast<SpeculationBarrier>(immediateOf(_operands[2])) == SpeculationBarrier::AfterClamp)
            facts = facts.with(machine::ExpansionFact::SwitchBarrier);
        if (_count.size() == 2)
            facts = facts.with(machine::ExpansionFact::SwitchCountWide);
        return facts;
    }

    /// @return The Mnemonic of @p form: a count's instruction its synthesized step's.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        if (!machine::isExpansionTableForm(form))
            return static_cast<Mnemonic>(form);
        return mnemonicOf(_count[stepOf(form)]);
    }

    /// @return x16 (Scratch 0) or x17 (Scratch 1).
    [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t index) const noexcept
    {
        ISOLINE_PRECONDITION(role == machine::ExpansionRole::Scratch && index < 2);
        return reg(index == 0 ? Scratch : SecondValue);
    }

    /// @return The zero register.
    [[nodiscard]] static MachineOperand zero() noexcept { return reg(GeneralRegister::Zero); }

    /// @return An operand of a count's instruction, or the jump table's entry of the clamped index.
    [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
    {
        switch (static_cast<SwitchOperand>(which))
        {
            case SwitchOperand::CountFirstValue: return synthesisOperands(_count[0], SecondValue)[1];
            case SwitchOperand::CountFirstShift: return synthesisOperands(_count[0], SecondValue)[2];
            case SwitchOperand::CountSecondValue: return synthesisOperands(_count[1], SecondValue)[1];
            case SwitchOperand::CountSecondShift: return synthesisOperands(_count[1], SecondValue)[2];
            case SwitchOperand::Entry:
                return MemoryOperand { .base = RegisterName::of(physical(SecondValue)),
                                       .index = RegisterName::of(physical(Scratch)),
                                       .scale = 4,
                                       .extension = machine::IndexExtension::ZeroExtend32 };
        }
        ISOLINE_INVARIANT(false); // uncovered(exhaustive-switch)
        return {};
    }

  private:
    /// @return Which synthesized step the count's table form @p form names.
    [[nodiscard]] static std::size_t stepOf(uint16_t form) noexcept
    {
        ISOLINE_PRECONDITION(form == expansionRows::table(SwitchForm::CountFirst)
                             || form == expansionRows::table(SwitchForm::CountSecond));
        return form == expansionRows::table(SwitchForm::CountFirst) ? 0 : 1;
    }

    std::span<MachineOperand const> _operands;
    std::pmr::vector<SynthesisStep> _count;
};

FunctionLowering::PollKeeping const& FunctionLowering::pollKeeping()
{
    if (_pollKeeping)
        return *_pollKeeping;
    auto const wide = _function->wideValues();
    auto keeping = PollKeeping { .generals = std::pmr::vector<SavedRegister> { _memory },
                                 .floats = std::pmr::vector<SavedRegister> { _memory },
                                 .bytes = pollPathBytes(wide),
                                 .wide = wide };
    // Each pair by its first register, its slot the pair's: the words of either file, which keptSlotsOf()
    // lays out adjacent; a function of vectors' Float registers each alone, a q slot each.
    auto const isSecondOf = [](SavedRegister const& first, SavedRegister const& second) {
        return second.reg.registerClass == first.reg.registerClass
               && second.reg.number == first.reg.number + 1 && second.offset == first.offset + WordBytes;
    };
    auto const saves = keptSlotsOf(pollKeptRegisters(*_memory, wide), 0, wide, *_memory).first;
    auto pending = std::optional<SavedRegister> {};
    for (auto const& save: saves)
    {
        auto& list = save.reg.registerClass == RegisterClass::General ? keeping.generals : keeping.floats;
        if (save.reg.registerClass == RegisterClass::Float && wide == machine::WideValues::Yes)
        {
            list.push_back(save);
            continue;
        }
        if (!pending)
        {
            pending = save;
            continue;
        }
        Require(isSecondOf(*pending, save)); // every word the slow path keeps is one of a pair
        list.push_back(*pending);
        pending.reset();
    }
    Require(!pending.has_value());
    _pollKeeping = std::move(keeping);
    return *_pollKeeping;
}

/// What a poll's slots are (Poll's, PollCountdown's and PollStored's rows, #541's L2): its operands
/// (countdown, flag, site, kept registers; the countdown and the flag only as far as it has them), whether
/// its site charges a step and its function holds vectors, the registers its slow path keeps around PollSlow
/// and their slots (pollKeeping(): the General ones in pairs, the Float ones in pairs of words or one q
/// each), the roles its rows name, the stub's call to the pending exit, and its slow path deferred with the
/// body's paths.
class FunctionLowering::PollTrait
{
  public:
    /// The trait of poll @p pseudo, instruction @p instruction of @p operands, lowered by @p lowering into
    /// @p assembler.
    PollTrait(FunctionLowering& lowering,
              IAssembler& assembler,
              uint32_t instruction,
              Pseudo pseudo,
              std::span<MachineOperand const> operands) noexcept:
        _lowering { &lowering },
        _assembler { &assembler },
        _instruction { instruction },
        _pseudo { pseudo },
        _operands { operands },
        _site { static_cast<runtime::PollSite>(immediateOf(operands[sitePositionOf(pseudo)])) }
    {
    }

    [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

    /// @return ChargesStep where its site charges a step, KeepsVectors where its function holds vectors.
    [[nodiscard]] machine::ExpansionFacts facts() const noexcept
    {
        auto facts = machine::ExpansionFacts {};
        if (runtime::PollSiteTable[static_cast<std::size_t>(_site)].charge != runtime::StepCharge::None)
            facts = facts.with(machine::ExpansionFact::ChargesStep);
        if (_lowering->_function->wideValues() == machine::WideValues::Yes)
            facts = facts.with(machine::ExpansionFact::KeepsVectors);
        return facts;
    }

    /// @return The Mnemonic of @p form: the rows name no table form.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        ISOLINE_PRECONDITION(!machine::isExpansionTableForm(form));
        return static_cast<Mnemonic>(form);
    }

    /// @return The register of @p role: the execution state's, sp, or x16 and x17 (Scratch 0 and 1).
    [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t index) const noexcept
    {
        switch (role)
        {
            case machine::ExpansionRole::ExecutionState: return reg(ExecutionStateRegister);
            case machine::ExpansionRole::StackPointer: return reg(GeneralRegister::StackPointer);
            default: break;
        }
        ISOLINE_PRECONDITION(role == machine::ExpansionRole::Scratch && index < 2);
        return reg(index == 0 ? Scratch : SecondValue);
    }

    /// @return The bytes its slow path keeps its registers in below the frame (pollPathBytes()).
    [[nodiscard]] int64_t frameValue(machine::FrameQuantity quantity) const
    {
        ISOLINE_PRECONDITION(quantity == machine::FrameQuantity::KeptBytes);
        auto const bytes = _lowering->pollKeeping().bytes;
        Require(bytes < 4096); // one sub immediate takes it, as allocateStack() did
        return static_cast<int64_t>(bytes);
    }

    /// @return How many pairs of General registers its slow path keeps, or how many runs of Float ones:
    /// pairs, or single q registers in a function of vectors.
    [[nodiscard]] std::size_t countOf(machine::ExpansionIteration iteration) const
    {
        return keptOf(iteration).size();
    }

    /// @return The register @p element names: a pair's first, or its second for part 1.
    [[nodiscard]] MachineOperand element(machine::ExpansionElement element) const
    {
        auto const& kept = keptOf(element.iteration);
        ISOLINE_PRECONDITION(element.index < kept.size() && element.part < 2);
        auto const first = kept[element.index].reg;
        return operandOf(PhysicalRegister { .registerClass = first.registerClass,
                                            .number = static_cast<uint8_t>(first.number + element.part) });
    }

    /// @return The slot of @p element, below the frame at sp.
    [[nodiscard]] MachineOperand elementAddress(machine::ExpansionElement element) const
    {
        auto const& kept = keptOf(element.iteration);
        ISOLINE_PRECONDITION(element.index < kept.size());
        return at(GeneralRegister::StackPointer, kept[element.index].offset);
    }

    /// @return Its site, PollSlow's word.
    [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept
    {
        ISOLINE_PRECONDITION(std::cmp_equal(which, std::to_underlying(PollImmediate::Site)));
        return std::to_underlying(_site);
    }

    /// @return The interrupt flag: at its flag operand's register (Poll), else at x16 (PollStored).
    [[nodiscard]] MachineOperand tableOperand(int32_t which) const
    {
        ISOLINE_PRECONDITION(std::cmp_equal(which, std::to_underlying(PollOperand::FlagAddress)));
        if (_pseudo == Pseudo::Poll)
            return at(physicalOf(_operands[1]));
        return at(Scratch);
    }

    /// Calls PollSlow of its site as callStubNow() does, a failed status to the body's pending exit.
    void stubCall(uint16_t stub, std::span<MachineOperand const> words) const
    {
        Require(words.size() == 1);
        callStubNow(*_assembler,
                    static_cast<RuntimeStub>(stub),
                    immediateOf(words[0]),
                    _lowering->pendingExit(*_assembler),
                    *_lowering->_memory);
    }

    /// Defers its slow path @p section, with the body's paths.
    void defer(machine::DeferredSection<LocalLabel> const& section) const
    {
        _lowering->_deferred.push_back(OutOfLinePath { .kind = OutOfLinePath::Kind::Section,
                                                       .section = section.entry,
                                                       .order = section.order,
                                                       .label = section.label,
                                                       .resume = section.resume.value_or(LocalLabel {}),
                                                       .instruction = _instruction });
    }

  private:
    /// Where @p pseudo's site immediate is: past its countdown and its flag, as far as it has them.
    [[nodiscard]] static constexpr std::size_t sitePositionOf(Pseudo pseudo) noexcept
    {
        switch (pseudo)
        {
            case Pseudo::Poll: return 2;
            case Pseudo::PollCountdown: return 1;
            default: return 0;
        }
    }

    [[nodiscard]] std::pmr::vector<SavedRegister> const& keptOf(machine::ExpansionIteration iteration) const
    {
        auto const& keeping = _lowering->pollKeeping();
        ISOLINE_PRECONDITION(iteration == machine::ExpansionIteration::KeptGeneralRegisters
                             || iteration == machine::ExpansionIteration::KeptFloatRegisters);
        return iteration == machine::ExpansionIteration::KeptGeneralRegisters ? keeping.generals
                                                                              : keeping.floats;
    }

    FunctionLowering* _lowering;
    IAssembler* _assembler;
    uint32_t _instruction;
    Pseudo _pseudo;
    std::span<MachineOperand const> _operands;
    runtime::PollSite _site;
};

void FunctionLowering::emitSection(IAssembler& assembler, OutOfLinePath const& path)
{
    auto const pseudo = pseudoOf(_function->instruction(path.instruction).opcode);
    Require(pseudo.has_value() && hasExpansionRow(*pseudo));
    auto const steps = expansionRowOf(*pseudo).used();
    auto const resume = machine::namesFunctionLabel(machine::deferredSectionOf(steps, path.section),
                                                    machine::FunctionLabel::Resume)
                            ? std::optional { path.resume }
                            : std::nullopt;
    auto const section = machine::DeferredSection<LocalLabel> {
        .order = path.order, .entry = path.section, .label = path.label, .resume = resume
    };
    // Every pseudo whose row defers a section has its trait here.
    auto const operands = _function->operands(path.instruction);
    switch (*pseudo)
    {
        case Pseudo::TrapIfSubject:
        case Pseudo::TrapIfZeroSubject:
            expandSection(assembler, steps, section, TrapSubjectTrait { *this, path.instruction, operands });
            return;
        case Pseudo::Poll:
        case Pseudo::PollCountdown:
        case Pseudo::PollStored:
            expandSection(assembler,
                          steps,
                          section,
                          PollTrait { *this, assembler, path.instruction, *pseudo, operands });
            return;
        default: break;
    }
    Require(false); // uncovered(pseudo-of-no-section)
}

void FunctionLowering::recordReturnAddress(IAssembler& assembler, uint32_t instruction) const
{
    // Only a function with safepoints keys stack maps by them (P5b Decision D16): every other one's code and
    // records stay P5's.
    if (recordsExits())
        assembler.recordReturnAddress(instruction);
}

namespace
{
    /// The load or store of @p type's stack slot, an 8-byte word, or a v128's 16 bytes.
    [[nodiscard]] Mnemonic slotFormOf(Type type, SaveTransfer transfer)
    {
        if (type == Type::V128)
            return transfer == SaveTransfer::Save ? Mnemonic::StrQ : Mnemonic::LdrQ;
        auto const& forms = saveFormsOf(machine::registerClassOf(type));
        return transfer == SaveTransfer::Save ? forms.store : forms.load;
    }

    /// A stub's entry in the table x16 holds the address of: [x16, #8 * stub].
    [[nodiscard]] MachineOperand stubEntryAt(int64_t stub) noexcept
    {
        return at(Scratch, stub * static_cast<int64_t>(sizeof(void const*)));
    }

    /// @return Whether the table operand @p which is a call's or a tail call's (CallOperand, TailOperand),
    /// past a frame's.
    [[nodiscard]] constexpr bool isPastFrameOperands(int32_t which) noexcept
    {
        return std::cmp_greater_equal(which, std::to_underlying(CallOperand::RowCode));
    }

    /// What a tail call's host path keeps the result area's pointer in, below the frame: a pair of words
    /// (#541's L5).
    constexpr auto KeptPointerBytes = int64_t { 16 };

    /// The operand @p which of a call's table, @p stub the stub it calls.
    [[nodiscard]] MachineOperand callOperandOf(int32_t which, int64_t stub) noexcept
    {
        auto const rowAt = [](FunctionDispatchField field) {
            return at(DispatchRowRegister, static_cast<int64_t>(layoutOf(field).offset));
        };
        switch (static_cast<CallOperand>(which))
        {
            case CallOperand::RowCode: return rowAt(FunctionDispatchField::Code);
            case CallOperand::RowContext: return rowAt(FunctionDispatchField::Context);
            case CallOperand::RowAddress: return rowAt(FunctionDispatchField::Address);
            case CallOperand::RowTailCode: return rowAt(FunctionDispatchField::TailCode);
            case CallOperand::PushPointer: return at(GeneralRegister::StackPointer, -KeptPointerBytes);
            case CallOperand::PoppedPointer: return at(GeneralRegister::StackPointer, KeptPointerBytes);
            case CallOperand::StubEntry: return stubEntryAt(stub);
            case CallOperand::ContextSlot:
                return at(GeneralRegister::FramePointer,
                          contextSlot(machine::Architecture::Arm64).frameOffset);
        }
        ISOLINE_INVARIANT(false); // uncovered(exhaustive-switch)
        return {};                // uncovered(exhaustive-switch)
    }

    /// The register of @p role a call's steps name: x28, x27, sp, x29, or x16 and x17 (Scratch 0 and 1).
    [[nodiscard]] MachineOperand callRoleOf(machine::ExpansionRole role, uint8_t index) noexcept
    {
        switch (role)
        {
            case machine::ExpansionRole::ExecutionState: return reg(ExecutionStateRegister);
            case machine::ExpansionRole::InstanceContext: return reg(InstanceContextRegister);
            case machine::ExpansionRole::StackPointer: return reg(GeneralRegister::StackPointer);
            case machine::ExpansionRole::FramePointer: return reg(GeneralRegister::FramePointer);
            default: break;
        }
        ISOLINE_PRECONDITION(role == machine::ExpansionRole::Scratch && index < 2);
        return reg(index == 0 ? Scratch : SecondValue);
    }
} // namespace

/// What a call's slots are (CallDirect's, CallDispatched's and CallStub's rows, #541's L4): its operands, the
/// bytes of the stack arguments its callee popped, its registers and table, and a dispatched one's host path,
/// deferred where the row branches to it.
class FunctionLowering::CallTrait
{
  public:
    /// The trait of call @p pseudo, instruction @p instruction of @p operands, lowered by @p lowering into @p
    /// assembler.
    CallTrait(FunctionLowering& lowering,
              IAssembler& assembler,
              uint32_t instruction,
              Pseudo pseudo,
              std::span<MachineOperand const> operands):
        _lowering { &lowering },
        _assembler { &assembler },
        _instruction { instruction },
        _operands { operands }
    {
        using machine::ExpansionFact;
        auto const add = [this](bool holds, ExpansionFact fact) {
            if (holds)
                _facts = _facts.with(fact);
        };
        add(lowering.recordsExits(), ExpansionFact::RecordsExits);
        if (pseudo == Pseudo::CallStub)
        {
            _stub = immediateOf(operands[0]);
            add(recordsExitFrame(static_cast<uint64_t>(_stub)), ExpansionFact::LeavesExitFrame);
            return;
        }
        if (pseudo == Pseudo::CallDirect)
        {
            auto const codeIndex = static_cast<std::size_t>(immediateOf(operands[0]));
            Require(codeIndex < lowering._labels->functions.size());
            // The bytes follow the layout's operands where it passed any.
            if (operands.size() > pseudoRows::DirectLayout.size())
                _popped = static_cast<uint64_t>(immediateOf(operands[pseudoRows::DirectLayout.size()]));
            auto const& onReturn = lowering._labels->contextOnReturn;
            add(lowering._frame->contextSlotBytes != 0
                    && (codeIndex >= onReturn.size()
                        || onReturn[codeIndex] != machine::ContextOnReturn::Kept),
                ExpansionFact::KeepsContext);
        }
        else
        {
            auto const signature =
                trailingSignatureOf(operands, pseudoRows::DispatchedLayout.size(), *lowering._memory);
            _popped = machine::assignCall(
                          pseudoRows::Internal, signature.parameters, signature.results, *lowering._memory)
                          .arguments.memoryBytes;
            add(rowContextEntryOf(lowering._function->speculationBarrier(),
                                  lowering._function->rowContextEntry())
                    == RowContextEntry::AlwaysLoaded,
                ExpansionFact::ContextAlwaysLoaded);
        }
        Require(_popped <= UINT32_MAX);
        add(_popped >= NumberParts::ImmediateReach, ExpansionFact::LargeCleanup);
        if (_popped < NumberParts::ImmediateReach)
            _parts = NumberParts::ofImmediates(_popped);
    }

    [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

    [[nodiscard]] machine::ExpansionFacts facts() const noexcept { return _facts; }

    /// @return The Mnemonic of @p form: the rows name no table form.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        ISOLINE_PRECONDITION(!machine::isExpansionTableForm(form));
        return static_cast<Mnemonic>(form);
    }

    [[nodiscard]] static MachineOperand role(machine::ExpansionRole role, uint8_t index) noexcept
    {
        return callRoleOf(role, index);
    }

    [[nodiscard]] static MachineOperand zero() noexcept { return reg(GeneralRegister::Zero); }

    [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
    {
        return callOperandOf(which, _stub);
    }

    /// @return A halfword of the bytes its callee popped.
    [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept
    {
        auto const isLow = static_cast<FrameImmediate>(which) == FrameImmediate::PoppedLow;
        ISOLINE_PRECONDITION(isLow || static_cast<FrameImmediate>(which) == FrameImmediate::PoppedHigh);
        return static_cast<int64_t>(isLow ? _popped & 0xFFFFU : _popped >> 16U);
    }

    /// @return How many immediates take back what its callee popped.
    [[nodiscard]] std::size_t countOf(machine::ExpansionIteration iteration) const noexcept
    {
        ISOLINE_PRECONDITION(iteration == machine::ExpansionIteration::PoppedParts);
        return _parts.size();
    }

    [[nodiscard]] MachineOperand element(machine::ExpansionElement element) const noexcept
    {
        return _parts.element(element);
    }

    [[nodiscard]] uint32_t instruction() const noexcept { return _instruction; }

    /// @return A direct call's callee; or, of a dispatched one, its host path, deferred here, the label its
    /// return
    ///         address is noted at for that path, and where the path goes back to.
    [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t index) const
    {
        auto& deferred = _lowering->_deferred;
        switch (label)
        {
            case machine::FunctionLabel::Callee:
                return localOf(
                    _lowering->_labels->functions[static_cast<std::size_t>(immediateOf(_operands[index]))]);
            case machine::FunctionLabel::HostPath:
                deferred.push_back(OutOfLinePath { .kind = OutOfLinePath::Kind::HostCall,
                                                   .label = _assembler->label(),
                                                   .resume = _assembler->label(),
                                                   .instruction = _instruction });
                return deferred.back().label;
            case machine::FunctionLabel::ReturnSite:
                // The compiled callee's return address is the safepoint's; the host path's inner CallHost has
                // none, and records this one as its exit instead (P5b Decision D15).
                deferred.back().site = _assembler->offset();
                return _assembler->label();
            default: break;
        }
        Require(label == machine::FunctionLabel::HostResume);
        return deferred.back().resume;
    }

  private:
    FunctionLowering* _lowering;
    IAssembler* _assembler;
    uint32_t _instruction;
    std::span<MachineOperand const> _operands;
    machine::ExpansionFacts _facts {};
    int64_t _stub = 0;     ///< The stub a CallStub calls.
    uint64_t _popped = 0;  ///< The bytes of the stack arguments its callee popped.
    NumberParts _parts {}; ///< Them, as the immediates that take them back.
};

/// What a dispatched call's host path's slots are (HostCallBody, #541's L4): its signature's parameters and
/// results as elements, each with its place under the internal convention and its cell; the exit it records,
/// the dispatched call's return address; and the typed leaf adapter of its signature, where one may be
/// called.
class FunctionLowering::HostCallTrait
{
  public:
    /// The trait of the host path @p path, lowered by @p lowering into @p assembler.
    /// @p lead is how many operands its instruction has before its signature's types.
    HostCallTrait(FunctionLowering& lowering,
                  IAssembler& assembler,
                  OutOfLinePath const& path,
                  std::size_t lead):
        _lowering { &lowering },
        _assembler { &assembler },
        _path { &path },
        _signature { trailingSignatureOf(
            lowering._function->operands(path.instruction), lead, *lowering._memory) },
        _assignment { machine::assignCall(
            pseudoRows::Internal, _signature.parameters, _signature.results, *lowering._memory) },
        _hidden { _assignment.arguments.locations.size() - _signature.parameters.size() }
    {
        using machine::ExpansionFact;
        if (lowering.recordsExits())
            _facts = _facts.with(ExpansionFact::RecordsExits);
        if (_signature.results.size() > 1)
            _facts = _facts.with(ExpansionFact::ResultsInCells);
        if (lowering._labels->hostAdapters != nullptr
            && typedLeafSignature(_signature.parameters, _signature.results))
            _facts = _facts.with(ExpansionFact::TypedLeaf);
    }

    [[nodiscard]] machine::ExpansionFacts facts() const noexcept { return _facts; }

    /// @return The Mnemonic of @p form; a table form's is its element's (elementForm()).
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        ISOLINE_PRECONDITION(!machine::isExpansionTableForm(form));
        return static_cast<Mnemonic>(form);
    }

    /// @return The form of @p form for @p element: its slot's or its cell's access by its type, or the first
    /// instruction
    ///         that makes the exit's distance.
    [[nodiscard]] uint16_t elementForm(uint16_t form, machine::ExpansionElement element) const
    {
        auto const mnemonic = [&] {
            switch (static_cast<CallForm>(form - machine::ExpansionTableFormBase))
            {
                case CallForm::LoadSlot: return slotFormOf(typeOf(element), SaveTransfer::Restore);
                case CallForm::StoreSlot: return slotFormOf(typeOf(element), SaveTransfer::Save);
                case CallForm::LoadCell: return valueFormOf(typeOf(element)).load;
                case CallForm::StoreCell: return valueFormOf(typeOf(element)).store;
                case CallForm::ExitFirst: break;
            }
            return _exitDistance.firstForm();
        }();
        return std::to_underlying(mnemonic);
    }

    [[nodiscard]] static MachineOperand role(machine::ExpansionRole role, uint8_t index) noexcept
    {
        return callRoleOf(role, index);
    }

    [[nodiscard]] static MachineOperand zero() noexcept { return reg(GeneralRegister::Zero); }

    /// @return The General register numbered @p number: x0 to x2, or x10 to x14, which the call clobbers.
    [[nodiscard]] static MachineOperand physical(int32_t number) noexcept
    {
        return reg(static_cast<GeneralRegister>(number));
    }

    [[nodiscard]] static MachineOperand tableOperand(int32_t which) noexcept
    {
        return callOperandOf(which, std::to_underlying(RuntimeStub::CallHost));
    }

    /// @return How many parameters or results it has, or the one exit, whose distance from here it takes now.
    [[nodiscard]] std::size_t countOf(machine::ExpansionIteration iteration) const
    {
        switch (iteration)
        {
            case machine::ExpansionIteration::Parameters: return _signature.parameters.size();
            case machine::ExpansionIteration::ResultCells: return _signature.results.size();
            default: break;
        }
        Require(iteration == machine::ExpansionIteration::ExitAddress);
        if (!_facts.contains(machine::ExpansionFact::RecordsExits))
            return 0;
        // The site lies behind: adr's 1 MiB, or, in a function past it, an adr of here less the distance.
        constexpr auto AdrReach = int64_t { 1 } << 20;
        _displacement = static_cast<int64_t>(*_path->site) - static_cast<int64_t>(_assembler->offset());
        _isFar = _displacement <= -AdrReach;
        if (_isFar)
        {
            _exitDistance = NumberParts::synthesized(
                static_cast<uint64_t>(-_displacement), OperandWidth::X64, *_lowering->_memory);
            Require(_exitDistance.size() <= MostExitParts);
        }
        return 1;
    }

    /// @return How the exit is reached (SlotPastReach, SwitchCountWide); or an element's type, place and
    /// cell.
    [[nodiscard]] machine::ExpansionFacts elementFacts(machine::ExpansionElement element) const
    {
        using machine::ExpansionFact;
        auto facts = machine::ExpansionFacts {};
        if (element.iteration == machine::ExpansionIteration::ExitAddress)
        {
            if (_isFar)
                facts = facts.with(ExpansionFact::SlotPastReach);
            if (_isFar && _exitDistance.size() == MostExitParts)
                facts = facts.with(ExpansionFact::SwitchCountWide);
            return facts;
        }
        facts = valueFacts(element);
        if (facts.contains(ExpansionFact::ElementInRegister))
            return facts;
        auto const type = typeOf(element);
        // An access scales its 12-bit offset by its slot's bytes, add's 12 bits are shifted by 12
        // (slotAddress()).
        auto const offset = offsetOf(element);
        auto const scale = uint64_t { type == Type::V128 ? 16U : 8U };
        auto const isScaled = offset % scale == 0;
        if (isScaled && offset <= 4095 * scale)
            return facts;
        return facts.with(isScaled && offset < NumberParts::ImmediateReach ? ExpansionFact::SlotPastReach
                                                                           : ExpansionFact::SlotAddressWhole);
    }

    /// @return Of a parameter or result, its type's facts, whether its cell needs the cells' base moved on,
    /// and whether it is in a register.
    [[nodiscard]] machine::ExpansionFacts valueFacts(machine::ExpansionElement element) const
    {
        using machine::ExpansionFact;
        auto facts = machine::ExpansionFacts {};
        auto const type = typeOf(element);
        if (type == Type::Ref)
            facts = facts.with(ExpansionFact::ElementReference);
        if (type == Type::V128)
            facts = facts.with(ExpansionFact::ElementVector);
        if (element.index != 0 && element.index % CellWindow == 0)
            facts = facts.with(ExpansionFact::ElementAdvances);
        if (std::holds_alternative<PhysicalRegister>(locationOf(element)))
            facts = facts.with(ExpansionFact::ElementInRegister);
        return facts;
    }

    [[nodiscard]] Type typeOf(machine::ExpansionElement element) const
    {
        return (isParameter(element) ? _signature.parameters : _signature.results)[element.index];
    }

    /// @return Where the convention puts @p element: a register, or an offset in its area.
    [[nodiscard]] machine::ValueLocation const& locationOf(machine::ExpansionElement element) const
    {
        return isParameter(element) ? _assignment.arguments.locations[_hidden + element.index]
                                    : _assignment.results.locations[element.index];
    }

    /// @return The part of @p element its step names (ExitPart, CallElement).
    [[nodiscard]] MachineOperand element(machine::ExpansionElement element) const
    {
        if (element.iteration == machine::ExpansionIteration::ExitAddress)
            return exitPartOf(static_cast<ExitPart>(element.part));
        auto const cell = static_cast<int64_t>(element.index % CellWindow) * CellBytes;
        switch (static_cast<CallElement>(element.part))
        {
            case CallElement::Value: return valueOf(element);
            case CallElement::Slot: return slotOf(element);
            case CallElement::SlotHigh:
                return immediate(
                    static_cast<int64_t>(offsetOf(element) >> (addressesWhole(element) ? 16U : 12U)));
            case CallElement::SlotLow: return immediate(static_cast<int64_t>(offsetOf(element) & 0xFFFFU));
            case CallElement::Cell: return at(HostCells, cell);
            case CallElement::CellHigh: return at(HostCells, cell + WordBytes);
        }
        Require(false); // uncovered(exhaustive-switch)
        return {};      // uncovered(exhaustive-switch)
    }

    /// @return The pending or unwound exit, or the module's adapter of its signature.
    [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t /*index*/) const
    {
        switch (label)
        {
            case machine::FunctionLabel::PendingExit: return _lowering->pendingExit(*_assembler);
            case machine::FunctionLabel::UnwoundExit: return _lowering->unwoundExit(*_assembler);
            default: break;
        }
        Require(label == machine::FunctionLabel::HostAdapter);
        return localOf(_lowering->_labels->hostAdapters->labelOf(_signature.parameters, _signature.results));
    }

  private:
    static constexpr auto HostCells = GeneralRegister::X11; ///< The host scratch's cells' base.

    [[nodiscard]] static bool isParameter(machine::ExpansionElement element) noexcept
    {
        return element.iteration == machine::ExpansionIteration::Parameters;
    }

    /// @return The offset from sp of @p element's slot: its argument's, or its result's in the area past
    /// them.
    [[nodiscard]] uint64_t offsetOf(machine::ExpansionElement element) const
    {
        auto const offset = uint64_t { std::get<machine::StackOffset>(locationOf(element)).bytes };
        return isParameter(element) ? offset : _assignment.arguments.memoryBytes + offset;
    }

    [[nodiscard]] bool addressesWhole(machine::ExpansionElement element) const
    {
        return elementFacts(element).contains(machine::ExpansionFact::SlotAddressWhole);
    }

    /// @return The register @p element is passed in; for one on the stack x12, or v16 for a float.
    [[nodiscard]] MachineOperand valueOf(machine::ExpansionElement element) const
    {
        if (auto const* passed = std::get_if<PhysicalRegister>(&locationOf(element)))
            return operandOf(*passed);
        auto const isFloat = machine::registerClassOf(typeOf(element)) == RegisterClass::Float;
        return operandOf(isFloat ? arm64::physical(FloatRegister::V16)
                                 : arm64::physical(GeneralRegister::X12));
    }

    [[nodiscard]] MachineOperand slotOf(machine::ExpansionElement element) const
    {
        auto const facts = elementFacts(element);
        if (facts.contains(machine::ExpansionFact::SlotAddressWhole))
            return at(Scratch);
        auto const offset = static_cast<int64_t>(offsetOf(element));
        return facts.contains(machine::ExpansionFact::SlotPastReach)
                   ? at(Scratch, offset & 0xFFF)
                   : at(GeneralRegister::StackPointer, offset);
    }

    [[nodiscard]] MachineOperand exitPartOf(ExitPart part) const
    {
        using machine::ExpansionElement;
        auto const second = [this](int32_t which) {
            return _exitDistance.element(ExpansionElement {
                .iteration = machine::ExpansionIteration::ExitAddress, .index = 0, .part = which });
        };
        switch (part)
        {
            case ExitPart::Displacement: return immediate(_isFar ? 0 : _displacement);
            case ExitPart::FirstValue: return _exitDistance.firstOperand(1);
            case ExitPart::FirstShift: return _exitDistance.firstOperand(2);
            case ExitPart::SecondValue: return second(0);
            case ExitPart::SecondShift: return second(1);
        }
        Require(false); // uncovered(exhaustive-switch)
        return {};      // uncovered(exhaustive-switch)
    }

    FunctionLowering* _lowering;
    IAssembler* _assembler;
    OutOfLinePath const* _path;
    TrailingSignature _signature;
    machine::CallAssignment _assignment;
    std::size_t
        _hidden; ///< The arguments' locations before the first parameter's: the result area's pointer's.
    machine::ExpansionFacts _facts {};
    // The exit, as the walk reaches the loop that names it (countOf()): its distance is from there.
    mutable int64_t _displacement = 0;    ///< Its distance from the adr.
    mutable bool _isFar = false;          ///< Whether that is past adr's reach.
    mutable NumberParts _exitDistance {}; ///< It negated, as the instructions that make it, where it is.
};

void FunctionLowering::emitHostCall(IAssembler& assembler, OutOfLinePath const& path)
{
    expandSection(assembler,
                  HostCallBody,
                  machine::DeferredSection<LocalLabel> { .order = machine::DeferredOrder::Body,
                                                         .entry = expansionRows::HostEntry,
                                                         .label = path.label,
                                                         .resume = path.resume },
                  HostCallTrait { *this, assembler, path, pseudoRows::DispatchedLayout.size() });
}

namespace
{
    /// A register made of another moved up by an offset (AddressPart, #541's L5), as offsetRegister() does
    /// it: by two adds' immediates, or past them by the offset whole in x17.
    class OffsetAddress
    {
      public:
        /// @p target made of @p base moved up by @p bytes (Require: a 32-bit offset, not 0).
        OffsetAddress(GeneralRegister target, GeneralRegister base, uint64_t bytes):
            _target { target }, _base { base }, _bytes { bytes }
        {
            Require(bytes != 0 && bytes <= UINT32_MAX);
        }

        /// @return SlotAddressWhole, or which of its two parts it has: SlotPastReach the high one,
        /// ElementLowPart the low.
        [[nodiscard]] machine::ExpansionFacts facts() const noexcept
        {
            using machine::ExpansionFact;
            if (_bytes >= NumberParts::ImmediateReach)
                return machine::ExpansionFacts { ExpansionFact::SlotAddressWhole };
            auto facts = machine::ExpansionFacts {};
            if (hasHigh())
                facts = facts.with(ExpansionFact::SlotPastReach);
            if ((_bytes & 0xFFFU) != 0)
                facts = facts.with(ExpansionFact::ElementLowPart);
            return facts;
        }

        /// @return The operand @p part names.
        [[nodiscard]] MachineOperand operandOf(AddressPart part) const noexcept
        {
            auto const number = [](uint64_t value) {
                return immediate(static_cast<int64_t>(value));
            };
            switch (part)
            {
                case AddressPart::Target: return reg(_target);
                case AddressPart::Base: return reg(_base);
                case AddressPart::High: return number(_bytes >> 12U);
                case AddressPart::LowBase: return reg(hasHigh() ? _target : _base);
                case AddressPart::Low: return number(_bytes & 0xFFFU);
                case AddressPart::LowHalf: return number(_bytes & 0xFFFFU);
                case AddressPart::HighHalf: return number(_bytes >> 16U);
            }
            ISOLINE_INVARIANT(false); // uncovered(exhaustive-switch)
            return {};                // uncovered(exhaustive-switch)
        }

      private:
        [[nodiscard]] bool hasHigh() const noexcept { return (_bytes >> 12U) != 0; }

        GeneralRegister _target;
        GeneralRegister _base;
        uint64_t _bytes;
    };
} // namespace

/// What a tail call's steps read (ExpansionRows.def's TailCallDirect and TailCallDispatched, UntailedRowBody;
/// #541's L5): the frame's saves from x29, the cost it hands on or gives back, and the addresses its
/// arguments and sp move by.
class FunctionLowering::TailCallTrait
{
  public:
    /// The trait of tail call @p pseudo, instruction @p instruction of @p operands, lowered by @p lowering
    /// into @p assembler.
    TailCallTrait(FunctionLowering& lowering,
                  IAssembler& assembler,
                  uint32_t instruction,
                  Pseudo pseudo,
                  std::span<MachineOperand const> operands):
        _lowering { &lowering },
        _assembler { &assembler },
        _frame { lowering, assembler },
        _instruction { instruction },
        _operands { operands },
        _facts { _frame.facts() }
    {
        using machine::ExpansionFact;
        auto const add = [this](bool holds, ExpansionFact fact) {
            if (holds)
                _facts = _facts.with(fact);
        };
        auto const isDispatched = pseudo == Pseudo::TailCallDispatched;
        if (isDispatched)
        {
            auto const signature =
                trailingSignatureOf(operands, pseudoRows::TailDispatchedLayout.size(), *lowering._memory);
            _outgoing = machine::assignCall(
                            pseudoRows::Internal, signature.parameters, signature.results, *lowering._memory)
                            .arguments.memoryBytes;
            add(rowContextEntryOf(lowering._function->speculationBarrier(),
                                  lowering._function->rowContextEntry())
                    == RowContextEntry::AlwaysLoaded,
                ExpansionFact::ContextAlwaysLoaded);
        }
        else if (operands.size() > pseudoRows::TailDirectLayout.size())
            _outgoing = static_cast<uint64_t>(immediateOf(operands[pseudoRows::TailDirectLayout.size()]));
        Require(_outgoing % 16 == 0);
        add(_outgoing != 0, ExpansionFact::MovesArguments);
        add(_outgoing > lowering._incomingStackBytes, ExpansionFact::CoversFrame);
        if (auto const release = immediateOf(operands[1]); release != NoPendingRelease)
            releaseOf(static_cast<uint64_t>(release),
                      isDispatched ? std::nullopt
                                   : std::optional { static_cast<uint64_t>(immediateOf(operands[2])) });
    }

    [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

    [[nodiscard]] machine::ExpansionFacts facts() const noexcept { return _facts; }

    /// @return The Mnemonic of @p form: for the one table form, the first instruction that makes the cost.
    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        return machine::isExpansionTableForm(form) ? _cost.firstForm() : static_cast<Mnemonic>(form);
    }

    [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t index) const noexcept
    {
        return _frame.role(role, index);
    }

    [[nodiscard]] static MachineOperand zero() noexcept { return reg(GeneralRegister::Zero); }

    /// @return The General register numbered @p number: x11 to x14, which nothing the call passes is in.
    [[nodiscard]] static MachineOperand physical(int32_t number) noexcept
    {
        return reg(static_cast<GeneralRegister>(number));
    }

    /// @return A TailOperand, a CallOperand of the dispatch row, or the frame record's pop.
    [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
    {
        constexpr auto Pair = int64_t { 16 };
        if (!isPastFrameOperands(which))
            return _frame.tableOperand(which);
        switch (static_cast<TailOperand>(which))
        {
            case TailOperand::CostRegister:
                return reg(_facts.contains(machine::ExpansionFact::LeavesRelease) ? EntryCountdown
                                                                                  : GeneralRegister::X14);
            case TailOperand::CostFirstValue: return _cost.firstOperand(1);
            case TailOperand::CostFirstShift: return _cost.firstOperand(2);
            case TailOperand::FrameRecord: return at(GeneralRegister::FramePointer);
            case TailOperand::MoveSource: return at(TailSource, -Pair);
            case TailOperand::MoveTarget: return at(TailDestination, -Pair);
        }
        return callOperandOf(which, 0);
    }

    /// @return How many saves, parts of the cost, pairs of stack arguments or addresses @p iteration has.
    [[nodiscard]] std::size_t countOf(machine::ExpansionIteration iteration) const noexcept
    {
        auto const isMoving = _outgoing != 0;
        switch (iteration)
        {
            case machine::ExpansionIteration::CostParts: return _cost.size();
            case machine::ExpansionIteration::TailWords: return _outgoing / 16;
            case machine::ExpansionIteration::TailMoveEnds: return isMoving ? 2 : 0;
            case machine::ExpansionIteration::EntryStack:
                return isMoving && _facts.contains(machine::ExpansionFact::ArmPac) ? 1 : 0;
            case machine::ExpansionIteration::CalleeStack: return calleeStackBytes() != 0 ? 1 : 0;
            default: return _frame.countOf(iteration);
        }
    }

    [[nodiscard]] machine::ExpansionFacts elementFacts(machine::ExpansionElement element) const
    {
        if (isAddress(element.iteration))
            return addressOf(element).facts();
        return element.iteration == machine::ExpansionIteration::RestoredRegisters
                   ? _frame.elementFacts(element)
                   : machine::ExpansionFacts {};
    }

    [[nodiscard]] MachineOperand element(machine::ExpansionElement element) const
    {
        if (isAddress(element.iteration))
            return addressOf(element).operandOf(static_cast<AddressPart>(element.part));
        return element.iteration == machine::ExpansionIteration::CostParts ? _cost.element(element)
                                                                           : _frame.element(element);
    }

    /// @return A run of saves' slot, from x29: sp is still at the frame's bottom.
    [[nodiscard]] MachineOperand elementAddress(machine::ExpansionElement element) const
    {
        element.part = 2; // its offset
        return at(GeneralRegister::FramePointer, immediateOf(_frame.element(element)));
    }

    /// @return A direct call's callee, its entry or its tail entry of the kind the costs say; or, of a
    /// dispatched one, its host path or its untailed one, deferred here, and where the latter goes back to.
    [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t index) const
    {
        auto& deferred = _lowering->_deferred;
        auto const isLeaving = _facts.contains(machine::ExpansionFact::LeavesRelease);
        auto const hostPath = [&] {
            deferred.push_back(OutOfLinePath { .kind = OutOfLinePath::Kind::HostTailCall,
                                               .label = _assembler->label(),
                                               .instruction = _instruction });
            return deferred.back().label;
        };
        switch (label)
        {
            case machine::FunctionLabel::HostPath: return hostPath();
            case machine::FunctionLabel::UntailedPath: {
                // The untailed path names the host path, for a host function's row: placed before it.
                auto const host = hostPath();
                deferred.push_back(OutOfLinePath { .kind = OutOfLinePath::Kind::UntailedRow,
                                                   .label = _assembler->label(),
                                                   .resume = _assembler->label(),
                                                   .host = host,
                                                   .instruction = _instruction });
                return deferred.back().label;
            }
            case machine::FunctionLabel::TargetKnown:
                return isLeaving ? deferred.back().resume : _assembler->label();
            default: break;
        }
        Require(label == machine::FunctionLabel::Callee);
        // The branch comes next, and is one instruction.
        _lowering->_directTailBranches.push_back(_assembler->offset());
        auto const& labels = *_lowering->_labels;
        auto const codeIndex = static_cast<std::size_t>(immediateOf(_operands[index]));
        Require(codeIndex < labels.functions.size());
        if (!isLeaving)
            return localOf(labels.functions[codeIndex]);
        auto const entry = (codeIndex * machine::TailEntryKinds) + std::to_underlying(_kind);
        Require(entry < labels.tailEntries.size());
        return localOf(labels.tailEntries[entry]);
    }

  private:
    /// Notes what becomes of the release of @p cost the function left to the call: handed to the callee's
    /// tail entry where the module has them, else given back here. The entry of a callee whose cost is @p
    /// callee takes the two costs' difference, never negative, by its kind (machine::TailEntryKind), none
    /// where they are equal; one entered through its row, this function's cost itself.
    void releaseOf(uint64_t cost, std::optional<uint64_t> callee)
    {
        using machine::ExpansionFact;
        auto const isLeaving = !_lowering->_labels->tailEntries.empty();
        _facts = _facts.with(isLeaving ? ExpansionFact::LeavesRelease : ExpansionFact::ReleasesFrame);
        if (isLeaving && callee)
        {
            if (cost == *callee)
            {
                _kind = machine::TailEntryKind::Equal;
                return;
            }
            _kind = cost > *callee ? machine::TailEntryKind::Releasing : machine::TailEntryKind::Charging;
            cost = cost > *callee ? cost - *callee : *callee - cost;
        }
        _facts = _facts.with(ExpansionFact::NamesFrameCost);
        _cost = NumberParts::synthesized(cost, OperandWidth::X64, *_lowering->_memory);
    }

    [[nodiscard]] static constexpr bool isAddress(machine::ExpansionIteration iteration) noexcept
    {
        using enum machine::ExpansionIteration;
        return iteration == TailMoveEnds || iteration == EntryStack || iteration == CalleeStack;
    }

    /// @return How far sp moves to the callee's entry: past the stack arguments that came in, from the
    /// entry's sp, or from the frame's bottom to below those that go out.
    [[nodiscard]] uint64_t calleeStackBytes() const noexcept
    {
        return _outgoing == 0 ? _lowering->_incomingStackBytes
                              : _lowering->_frame->totalBytes + _lowering->_incomingStackBytes - _outgoing;
    }

    [[nodiscard]] OffsetAddress addressOf(machine::ExpansionElement element) const
    {
        constexpr auto Stack = GeneralRegister::StackPointer;
        auto const frameBytes = _lowering->_frame->totalBytes;
        switch (element.iteration)
        {
            case machine::ExpansionIteration::EntryStack: return OffsetAddress { Scratch, Stack, frameBytes };
            case machine::ExpansionIteration::CalleeStack:
                return OffsetAddress { Stack, Stack, calleeStackBytes() };
            default: break;
        }
        // The outgoing area's end, then the incoming one's: the destination is never below the source.
        return element.index == 0
                   ? OffsetAddress { TailSource, Stack, _outgoing }
                   : OffsetAddress { TailDestination, Stack, frameBytes + _lowering->_incomingStackBytes };
    }

    FunctionLowering* _lowering;
    IAssembler* _assembler;
    FrameTrait _frame;
    uint32_t _instruction;
    std::span<MachineOperand const> _operands;
    machine::ExpansionFacts _facts;
    uint64_t _outgoing = 0; ///< The bytes of its stack arguments.
    NumberParts _cost {};   ///< The cost it hands on or gives back, where NamesFrameCost.
    machine::TailEntryKind _kind = machine::TailEntryKind::Releasing; ///< The entry a direct one takes.
};

/// What UntailedRowBody's steps read: the frame's cost, given back in x14, and the call's host path.
class FunctionLowering::UntailedRowTrait
{
  public:
    /// The trait of the untailed path @p path, lowered by @p lowering.
    UntailedRowTrait(FunctionLowering& lowering, OutOfLinePath const& path):
        _host { path.host },
        _cost { NumberParts::synthesized(
            static_cast<uint64_t>(immediateOf(lowering._function->operands(path.instruction)[1])),
            OperandWidth::X64,
            *lowering._memory) }
    {
    }

    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
    {
        return machine::isExpansionTableForm(form) ? _cost.firstForm() : static_cast<Mnemonic>(form);
    }

    [[nodiscard]] static MachineOperand role(machine::ExpansionRole role, uint8_t index) noexcept
    {
        return callRoleOf(role, index);
    }

    [[nodiscard]] static MachineOperand physical(int32_t number) noexcept
    {
        return reg(static_cast<GeneralRegister>(number));
    }

    [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
    {
        switch (static_cast<TailOperand>(which))
        {
            case TailOperand::CostRegister: return reg(GeneralRegister::X14);
            case TailOperand::CostFirstValue: return _cost.firstOperand(1);
            case TailOperand::CostFirstShift: return _cost.firstOperand(2);
            default: return callOperandOf(which, 0);
        }
    }

    [[nodiscard]] std::size_t countOf(machine::ExpansionIteration iteration) const noexcept
    {
        ISOLINE_PRECONDITION(iteration == machine::ExpansionIteration::CostParts);
        return _cost.size();
    }

    [[nodiscard]] MachineOperand element(machine::ExpansionElement element) const noexcept
    {
        return _cost.element(element);
    }

    [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t /*index*/) const
    {
        Require(label == machine::FunctionLabel::HostPath);
        return _host;
    }

  private:
    LocalLabel _host;
    NumberParts _cost;
};

/// What HostTailBody's steps read (#541's L5): the host call's lists (HostCallTrait), its results in memory
/// from the caller's area's pointer instead, and the frame it returns from (FrameTrait).
class FunctionLowering::HostTailTrait
{
  public:
    /// The trait of the tail call's host path @p path, lowered by @p lowering into @p assembler.
    HostTailTrait(FunctionLowering& lowering, IAssembler& assembler, OutOfLinePath const& path):
        _call { lowering, assembler, path, pseudoRows::TailDispatchedLayout.size() },
        _frame { lowering, assembler },
        _instruction { path.instruction }
    {
    }

    [[nodiscard]] machine::ExpansionFacts facts() const noexcept
    {
        return _frame.facts().unitedWith(_call.facts());
    }

    [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept { return _call.formOf(form); }

    [[nodiscard]] uint16_t elementForm(uint16_t form, machine::ExpansionElement element) const
    {
        return _call.elementForm(form, element);
    }

    [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t index) const noexcept
    {
        return _frame.role(role, index);
    }

    [[nodiscard]] static MachineOperand zero() noexcept { return reg(GeneralRegister::Zero); }

    /// @return The General register numbered @p number: x0 to x2, x8, or x10 to x14.
    [[nodiscard]] static MachineOperand physical(int32_t number) noexcept
    {
        return HostCallTrait::physical(number);
    }

    [[nodiscard]] MachineOperand tableOperand(int32_t which) const noexcept
    {
        return isPastFrameOperands(which) ? HostCallTrait::tableOperand(which) : _frame.tableOperand(which);
    }

    [[nodiscard]] int64_t tableImmediate(int32_t which) const noexcept
    {
        return _frame.tableImmediate(which);
    }

    [[nodiscard]] std::size_t countOf(machine::ExpansionIteration iteration) const
    {
        return isOfCall(iteration) ? _call.countOf(iteration) : _frame.countOf(iteration);
    }

    /// @return A parameter's facts; a result's, with those of its address in x14 where it is not stored from
    /// x8 itself; or a run of saves'.
    [[nodiscard]] machine::ExpansionFacts elementFacts(machine::ExpansionElement element) const
    {
        if (element.iteration == machine::ExpansionIteration::Parameters)
            return _call.elementFacts(element);
        if (element.iteration != machine::ExpansionIteration::ResultCells)
            return _frame.elementFacts(element);
        auto const facts = _call.valueFacts(element);
        auto const address = addressOf(element);
        return address ? facts.unitedWith(address->facts()) : facts;
    }

    [[nodiscard]] MachineOperand element(machine::ExpansionElement element) const
    {
        if (!isOfCall(element.iteration))
            return _frame.element(element);
        auto const isResult = element.iteration == machine::ExpansionIteration::ResultCells;
        if (isResult && std::cmp_greater_equal(element.part, std::to_underlying(AddressPart::Target)))
        {
            auto const address = addressOf(element);
            Require(address.has_value()); // its facts say which parts it has
            return address->operandOf(static_cast<AddressPart>(element.part));
        }
        if (isResult && static_cast<CallElement>(element.part) == CallElement::Slot)
            return addressOf(element) ? at(ResultAddress)
                                      : at(ResultPointer, static_cast<int64_t>(offsetOf(element)));
        return _call.element(element);
    }

    [[nodiscard]] MachineOperand elementAddress(machine::ExpansionElement element) const noexcept
    {
        return _frame.elementAddress(element);
    }

    [[nodiscard]] LocalLabel functionLabel(machine::FunctionLabel label, uint8_t index) const
    {
        return _call.functionLabel(label, index);
    }

    [[nodiscard]] uint32_t instruction() const noexcept { return _instruction; }

  private:
    static constexpr auto ResultPointer = GeneralRegister::X8; ///< The caller's result area's.
    static constexpr auto ResultAddress =
        GeneralRegister::X14; ///< A result's address past an access's reach.

    static_assert(*pseudoRows::Internal.resultAreaPointer == arm64::physical(ResultPointer));

    [[nodiscard]] static constexpr bool isOfCall(machine::ExpansionIteration iteration) noexcept
    {
        return iteration == machine::ExpansionIteration::Parameters
               || iteration == machine::ExpansionIteration::ResultCells;
    }

    [[nodiscard]] uint64_t offsetOf(machine::ExpansionElement element) const
    {
        return std::get<machine::StackOffset>(_call.locationOf(element)).bytes;
    }

    /// @return The address of the result @p element in memory: none where one access reaches it from x8, a
    /// word within its scaled offset, a v128 only at the area's start (str q scales its offset by 16, so one
    /// is made for any other).
    [[nodiscard]] std::optional<OffsetAddress> addressOf(machine::ExpansionElement element) const
    {
        if (std::holds_alternative<PhysicalRegister>(_call.locationOf(element)))
            return std::nullopt;
        auto const offset = offsetOf(element);
        if (offset <= ScaledWordReach && (_call.typeOf(element) != Type::V128 || offset == 0))
            return std::nullopt;
        return OffsetAddress { ResultAddress, ResultPointer, offset };
    }

    HostCallTrait _call;
    FrameTrait _frame;
    uint32_t _instruction;
};

void FunctionLowering::emitTailPath(IAssembler& assembler, OutOfLinePath const& path)
{
    auto const isHost = path.kind == OutOfLinePath::Kind::HostTailCall;
    auto const section = machine::DeferredSection<LocalLabel> {
        .order = machine::DeferredOrder::Body,
        .entry = expansionRows::HostEntry,
        .label = path.label,
        .resume = isHost ? std::nullopt : std::optional { path.resume },
    };
    if (isHost)
        expandSection(assembler, HostTailBody, section, HostTailTrait { *this, assembler, path });
    else
        expandSection(assembler, UntailedRowBody, section, UntailedRowTrait { *this, path });
}

bool FunctionLowering::typedLeafSignature(std::span<Type const> parameters, std::span<Type const> results)
{
    auto const typed = [](Type type) {
        return type != Type::Ref;
    };
    return std::ranges::all_of(parameters, typed) && std::ranges::all_of(results, typed);
}

namespace
{
    /// One argument of a host adapter's thunk: its parameter's type, and where the internal convention put
    /// it.
    struct ThunkWord
    {
        Type type;                     ///< Its parameter's type.
        machine::ValueLocation source; ///< Its parameter's place.
    };

    /// Moves a host adapter's arguments to where its thunk takes them under the host convention, after the
    /// callable and the frame: each number a 64-bit word, each V128 a native vector.
    /// @param assembler The adapter's assembler, sp lowered by the thunk's stack arguments.
    /// @param words The arguments, in order.
    /// @param host The thunk's call under the host convention: callable, frame, then the words.
    /// @param shift What sp was lowered by since the internal stack arguments' offsets held.
    void moveThunkArguments(IAssembler& assembler,
                            std::span<ThunkWord const> words,
                            machine::CallAssignment const& host,
                            int64_t shift)
    {
        constexpr auto VectorScratch = physical(FloatRegister::V16);
        auto const destinationOf = [&](std::size_t word) {
            return host.arguments.locations[word + 2];
        };
        // The stack word at @p offset from sp: within a word's scaled reach directly, past it through its
        // address in x17, which nothing else holds while the words move.
        auto const stackWord = [&](int64_t offset) {
            Require(offset >= 0);
            if (std::cmp_less_equal(offset, ScaledWordReach))
                return at(GeneralRegister::StackPointer, offset);
            offsetRegister(assembler,
                           SecondValue,
                           GeneralRegister::StackPointer,
                           static_cast<uint64_t>(offset),
                           StackDirection::Up);
            return at(SecondValue, 0);
        };
        // A V128 argument into vector register @p target from its source.
        auto const loadVector = [&](PhysicalRegister target, ThunkWord const& word) {
            if (auto const* const inRegister = std::get_if<PhysicalRegister>(&word.source))
            {
                if (*inRegister != target)
                    emit(assembler,
                         Mnemonic::OrrSixteenBytes,
                         { operandOf(target), operandOf(*inRegister), operandOf(*inRegister) });
                return;
            }
            auto const offset =
                shift + static_cast<int64_t>(std::get<machine::StackOffset>(word.source).bytes);
            offsetRegister(assembler,
                           SecondValue,
                           GeneralRegister::StackPointer,
                           static_cast<uint64_t>(offset),
                           StackDirection::Up);
            emit(assembler, Mnemonic::LdrQ, { operandOf(target), at(SecondValue, 0) });
        };
        // A word into general register @p target from its source.
        auto const load = [&](GeneralRegister target, ThunkWord const& word) {
            if (auto const* const inRegister = std::get_if<PhysicalRegister>(&word.source))
            {
                if (inRegister->registerClass == RegisterClass::General)
                    moveGeneral(assembler, target, generalOf(*inRegister));
                else if (word.type == Type::F32)
                    emit(assembler, Mnemonic::FmovWS, { reg(target), operandOf(*inRegister) });
                else
                    emit(assembler, Mnemonic::FmovXD, { reg(target), operandOf(*inRegister) });
                return;
            }
            auto const offset =
                shift + static_cast<int64_t>(std::get<machine::StackOffset>(word.source).bytes);
            emit(assembler, Mnemonic::LdrX, { reg(target), stackWord(offset) });
        };
        auto const isGeneral = [](machine::ValueLocation const& location) {
            auto const* const inRegister = std::get_if<PhysicalRegister>(&location);
            return inRegister != nullptr && inRegister->registerClass == RegisterClass::General;
        };
        // The words the thunk takes on the stack, every source still in place.
        for (auto const [index, word]: core::views::enumerate(words))
        {
            auto const destination = destinationOf(static_cast<std::size_t>(index));
            if (auto const* const slot = std::get_if<machine::StackOffset>(&destination))
            {
                if (word.type == Type::V128)
                {
                    loadVector(VectorScratch, word);
                    offsetRegister(assembler,
                                   SecondValue,
                                   GeneralRegister::StackPointer,
                                   slot->bytes,
                                   StackDirection::Up);
                    emit(assembler, Mnemonic::StrQ, { operandOf(VectorScratch), at(SecondValue, 0) });
                    continue;
                }
                load(Scratch, word);
                emit(assembler,
                     Mnemonic::StrX,
                     { reg(Scratch), stackWord(static_cast<int64_t>(slot->bytes)) });
            }
        }
        // General registers to general registers, the highest first: a word's register is past its
        // parameter's, which the two words in front (callable, frame) and every earlier word push up, so none
        // is overwritten before it is read.
        for (auto const index: std::views::iota(std::size_t { 0 }, words.size()) | std::views::reverse)
            if (isGeneral(words[index].source) && isGeneral(destinationOf(index)))
            {
                auto const target = generalOf(std::get<PhysicalRegister>(destinationOf(index)));
                Require(std::to_underlying(target)
                        > std::to_underlying(generalOf(std::get<PhysicalRegister>(words[index].source))));
                load(target, words[index]);
            }
        // Floats and stack arguments into the general registers left: their sources are no general register.
        for (auto const [index, word]: core::views::enumerate(words))
        {
            auto const destination = destinationOf(static_cast<std::size_t>(index));
            if (isGeneral(destination) && !isGeneral(word.source))
                load(generalOf(std::get<PhysicalRegister>(destination)), word);
        }
        // V128s into their vector registers, the lowest first: a V128's register is at or below its
        // parameter's, which every float before it pushes up in the internal convention and not in the
        // thunk's, so none is overwritten before it is read; the floats left for words above.
        for (auto const [index, word]: core::views::enumerate(words))
        {
            auto const destination = destinationOf(static_cast<std::size_t>(index));
            auto const* const target = std::get_if<PhysicalRegister>(&destination);
            if (word.type != Type::V128 || target == nullptr)
                continue;
            if (auto const* const source = std::get_if<PhysicalRegister>(&word.source))
                Require(target->number <= source->number);
            loadVector(*target, word);
        }
    }
} // namespace

void emitHostAdapter(IAssembler& assembler,
                     std::span<Type const> parameters,
                     std::span<Type const> results,
                     LocalLabel entry,
                     OsHardeningRow const& hardening,
                     std::pmr::memory_resource& memory)
{
    // Entered by bl from a host-call path, the row's record in x13, the arguments where the internal
    // convention put them; x16 and x17 its scratch. A frame of its own, a call target's: the frame record,
    // signed where the ABI signs, and, where the results take a result area, the result pointer (x8, a tail
    // call's area) beside it, so that one adapter serves tail calls too. It returns its status in x17.
    constexpr auto PointerAt = int64_t { 16 };
    constexpr auto KeptBytes = int64_t { 16 }; // the outcome around the HostReturn poll's slow path
    auto const assignment = machine::assignCall(pseudoRows::Internal, parameters, results, memory);
    auto const keepsPointer = assignment.resultPointer.has_value();
    auto const recordBytes = keepsPointer ? int64_t { 32 } : int64_t { 16 };
    auto const hidden = assignment.arguments.locations.size() - parameters.size();
    auto const resultPointer = *pseudoRows::Internal.resultAreaPointer;
    auto const generic = assembler.label();
    auto const pending = assembler.label();
    auto const slowReturn = assembler.label();
    auto const polled = assembler.label();
    auto const failed = assembler.label();
    auto const leave = [&](HostAdapterStatus status) {
        if (status == HostAdapterStatus::Done)
            moveGeneral(assembler, SecondValue, GeneralRegister::Zero);
        else
            expandConstant(assembler, SecondValue, std::to_underlying(status), OperandWidth::X64, memory);
        if (keepsPointer)
            emit(assembler,
                 Mnemonic::LdrX,
                 { operandOf(resultPointer), at(GeneralRegister::StackPointer, PointerAt) });
        emit(assembler,
             Mnemonic::LdpXPostIndex,
             { reg(GeneralRegister::FramePointer),
               reg(GeneralRegister::LinkRegister),
               at(GeneralRegister::StackPointer, recordBytes) });
        placeHardening(assembler, hardening, HardeningSite::BeforeReturn);
        emit(assembler, Mnemonic::Ret, {});
    };
    // The frame starts at the entry, before its signing.
    assembler.bind(entry);
    enterCallTarget(assembler, hardening);
    pushFrameRecord(assembler, static_cast<uint64_t>(recordBytes));
    if (keepsPointer)
        emit(assembler,
             Mnemonic::StrX,
             { operandOf(resultPointer), at(GeneralRegister::StackPointer, PointerAt) });
    // 1. Whether the call may be made here, changing nothing: else the generic path makes it, its
    // FunctionEntry poll and its charge in the reference's order. The host frame's stack values are only
    // checked: nothing can observe a leaf's charge, which runtime::callHostFunction() would release as soon
    // as it returned.
    auto const cost = uint64_t { parameters.size() + results.size() + 1 };
    emit(assembler, Mnemonic::LdrX, { reg(Scratch), stateAt(ExecutionStateField::StackValuesLeft) });
    if (cost < 4096)
        emit(assembler,
             Mnemonic::SubsImmediateX,
             { reg(GeneralRegister::Zero),
               reg(Scratch),
               immediate(static_cast<int64_t>(cost)),
               immediate(0) });
    else
    {
        expandConstant(assembler, SecondValue, cost, OperandWidth::X64, memory);
        emit(assembler, Mnemonic::SubsX, { reg(GeneralRegister::Zero), reg(Scratch), reg(SecondValue) });
    }
    branch(assembler, Mnemonic::BCond, { condition(ConditionCode::CarryClear), label() }, generic);
    // 2. The FunctionEntry poll's fast path: no interrupt, and two steps left, which it takes, the HostReturn
    // poll's too; with fewer, the generic path polls step by step. The HostReturn poll is then the flag's
    // alone, its slow path giving the step back before PollSlow takes it.
    emit(assembler, Mnemonic::LdrX, { reg(Scratch), stateAt(ExecutionStateField::InterruptFlag) });
    emit(assembler, Mnemonic::LdrB, { reg(Scratch), at(Scratch) });
    branch(assembler, Mnemonic::CbnzW, { reg(Scratch), label() }, generic);
    emit(assembler, Mnemonic::LdrX, { reg(SecondValue), stateAt(ExecutionStateField::StepsLeft) });
    emit(assembler,
         Mnemonic::SubsImmediateX,
         { reg(SecondValue), reg(SecondValue), immediate(2), immediate(0) });
    branch(assembler, Mnemonic::BCond, { condition(ConditionCode::CarryClear), label() }, generic);
    emit(assembler, Mnemonic::StrX, { reg(SecondValue), stateAt(ExecutionStateField::StepsLeft) });
    // 3. The thunk's arguments under the host convention: thunk(callable, frame, arguments...), each number a
    // 64-bit word, each V128 a native vector (runtime::typed::NativeVector), in the convention's vector
    // registers; a V128 result comes back in v0 (ISOLINE_TYPED_HOST_NATIVE_VECTORS).
    auto words = std::pmr::vector<ThunkWord> { &memory };
    auto thunkTypes = std::pmr::vector<Type>(2, Type::I64, &memory);
    for (auto const [index, type]: core::views::enumerate(parameters))
    {
        words.push_back(
            ThunkWord { .type = type,
                        .source = assignment.arguments.locations[hidden + static_cast<std::size_t>(index)] });
        thunkTypes.push_back(type == Type::V128 ? Type::V128 : Type::I64);
    }
    auto const vectorResult = results.size() == 1 && results[0] == Type::V128;
    auto const thunkResults = vectorResult ? std::pmr::vector<Type>({ Type::V128 }, &memory)
                                           : std::pmr::vector<Type>({ Type::I64, Type::I64 }, &memory);
    auto const host = machine::assignCall(pseudoRows::Host, thunkTypes, thunkResults, memory);
    auto const outgoing = static_cast<uint64_t>(host.arguments.memoryBytes);
    if (outgoing != 0)
        moveStackPointer(assembler, outgoing, StackDirection::Down);
    // The internal stack arguments, where they lie above what the adapter pushed.
    auto const shift = static_cast<int64_t>(outgoing) + recordBytes;
    moveThunkArguments(assembler, words, host, shift);
    offsetRegister(assembler,
                   GeneralRegister::X1,
                   ExecutionStateRegister,
                   layoutOf(ExecutionStateField::TypedHostFrame).offset,
                   StackDirection::Up);
    constexpr auto CallableAt = static_cast<int64_t>(offsetof(runtime::TypedHostRecord, callable));
    constexpr auto ThunkAt = static_cast<int64_t>(offsetof(runtime::TypedHostRecord, thunk));
    // A context callable's record is tagged (runtime::TypedHostContextTag): untagged, and its caller, this
    // instance's context, written where the executor's frame around its call reads it.
    auto const untagged = assembler.label();
    branch(assembler, Mnemonic::Tbz, { reg(HostAdapterRecord), immediate(0), label() }, untagged);
    emit(assembler,
         Mnemonic::SubImmediateX,
         { reg(HostAdapterRecord), reg(HostAdapterRecord), immediate(1), immediate(0) });
    // Its HostReturn poll is the executor's frame's, through the store: the step taken for it given back.
    emit(assembler, Mnemonic::LdrX, { reg(Scratch), stateAt(ExecutionStateField::StepsLeft) });
    emit(assembler, Mnemonic::AddImmediateX, { reg(Scratch), reg(Scratch), immediate(1), immediate(0) });
    emit(assembler, Mnemonic::StrX, { reg(Scratch), stateAt(ExecutionStateField::StepsLeft) });
    emit(assembler,
         Mnemonic::StrX,
         { reg(InstanceContextRegister),
           stateAt(ExecutionStateField::TypedHostFrame,
                   static_cast<int64_t>(offsetof(runtime::TypedHostFrame, caller))) });
    assembler.bind(untagged);
    emit(assembler, Mnemonic::LdrX, { reg(GeneralRegister::X0), at(HostAdapterRecord, CallableAt) });
    emit(assembler, Mnemonic::LdrX, { reg(Scratch), at(HostAdapterRecord, ThunkAt) });
    emit(assembler, Mnemonic::Blr, { reg(Scratch) });
    if (outgoing != 0)
        moveStackPointer(assembler, outgoing, StackDirection::Up);
    // 4. A leaf's HostReturn poll first, trap or not, as runtime::callHostFunction() polls: its own trap
    // replaces the host's. x0 (the status) and x1 (the value) wait across it. A context callable's call took
    // its polls in the executor's frame, and says how it ended.
    // A V128 result comes back whole in x0 and x1, its status apart in the frame (vectorStatus), read into
    // x2.
    auto const vector = results.size() == 1 && results[0] == Type::V128;
    auto const status = vector ? GeneralRegister::X2 : GeneralRegister::X0;
    auto const vectorStatus = stateAt(ExecutionStateField::TypedHostFrame,
                                      static_cast<int64_t>(offsetof(runtime::TypedHostFrame, vectorStatus)));
    auto const readStatus = [&] {
        if (vector)
            emit(assembler, Mnemonic::LdrX, { reg(status), vectorStatus });
    };
    auto const clearStatus = [&] {
        if (vector)
            emit(assembler, Mnemonic::StrX, { reg(GeneralRegister::Zero), vectorStatus });
    };
    auto const nonzero = assembler.label();
    auto const leafReturn = assembler.label();
    auto const deliver = assembler.label();
    auto const resumed = assembler.label();
    readStatus();
    branch(assembler, Mnemonic::CbnzX, { reg(status), label() }, nonzero);
    assembler.bind(leafReturn);
    emit(assembler, Mnemonic::LdrX, { reg(Scratch), stateAt(ExecutionStateField::InterruptFlag) });
    emit(assembler, Mnemonic::LdrB, { reg(Scratch), at(Scratch) });
    branch(assembler, Mnemonic::CbnzW, { reg(Scratch), label() }, slowReturn);
    assembler.bind(polled);
    readStatus();
    branch(assembler, Mnemonic::CbnzX, { reg(status), label() }, failed);
    assembler.bind(deliver);
    if (vector)
    {
        auto const target = std::get<PhysicalRegister>(assignment.results.locations[0]);
        auto const returned = std::get<PhysicalRegister>(host.results.locations[0]);
        if (target != returned)
        // uncovered-begin(vector-result-in-v0)
        {
            emit(assembler,
                 Mnemonic::OrrSixteenBytes,
                 { operandOf(target), operandOf(returned), operandOf(returned) });
        }
        // uncovered-end(vector-result-in-v0)
    }
    else if (results.size() == 1)
    {
        auto const target = std::get<PhysicalRegister>(assignment.results.locations[0]);
        if (target.registerClass == RegisterClass::General)
            moveGeneral(assembler, generalOf(target), GeneralRegister::X1);
        else
            emit(assembler,
                 results[0] == Type::F32 ? Mnemonic::FmovSW : Mnemonic::FmovDX,
                 { operandOf(target), reg(GeneralRegister::X1) });
    }
    leave(HostAdapterStatus::Done);
    // Any other status: a context callable's that returned, a leaf's abrupt end (its poll still to take), a
    // context callable's exception that a Wasm frame catches, or an end already pending.
    assembler.bind(nonzero);
    auto const statusIs = [&](uint64_t value, LocalLabel target) {
        emit(assembler,
             Mnemonic::SubsImmediateX,
             { reg(GeneralRegister::Zero),
               reg(status),
               immediate(static_cast<int64_t>(value)),
               immediate(0) });
        branch(assembler, Mnemonic::BCond, { condition(ConditionCode::Equal), label() }, target);
    };
    // A leaf's abrupt end keeps its status, read again once polled; every other is spent here.
    statusIs(runtime::TypedHostAbrupt, leafReturn);
    clearStatus();
    statusIs(runtime::TypedHostContextReturned, deliver);
    statusIs(runtime::TypedHostResumed, resumed);
    branch(assembler, Mnemonic::B, { label() }, pending);
    // The HostReturn poll's slow path: PollSlow, the outcome kept around it; nothing else lives here.
    assembler.bind(slowReturn);
    auto const pollFailed = assembler.label();
    // The step the entry took for this poll, given back: PollSlow takes it, as the generic path's poll would.
    emit(assembler, Mnemonic::LdrX, { reg(Scratch), stateAt(ExecutionStateField::StepsLeft) });
    emit(assembler, Mnemonic::AddImmediateX, { reg(Scratch), reg(Scratch), immediate(1), immediate(0) });
    emit(assembler, Mnemonic::StrX, { reg(Scratch), stateAt(ExecutionStateField::StepsLeft) });
    // A V128 result waits in v0, which PollSlow may clobber: kept below the pair.
    auto const keptBytes = vector ? 2 * KeptBytes : KeptBytes;
    emit(assembler,
         Mnemonic::StpXPreIndex,
         { reg(GeneralRegister::X0),
           reg(GeneralRegister::X1),
           at(GeneralRegister::StackPointer, -keptBytes) });
    if (vector)
        emit(assembler,
             Mnemonic::StrQ,
             { operandOf(physical(FloatRegister::V0)), at(GeneralRegister::StackPointer, KeptBytes) });
    callStubNow(assembler,
                RuntimeStub::PollSlow,
                static_cast<int64_t>(std::to_underlying(runtime::PollSite::HostReturn)),
                pollFailed,
                memory);
    if (vector)
        emit(assembler,
             Mnemonic::LdrQ,
             { operandOf(physical(FloatRegister::V0)), at(GeneralRegister::StackPointer, KeptBytes) });
    emit(
        assembler,
        Mnemonic::LdpXPostIndex,
        { reg(GeneralRegister::X0), reg(GeneralRegister::X1), at(GeneralRegister::StackPointer, keptBytes) });
    branch(assembler, Mnemonic::B, { label() }, polled);
    assembler.bind(pollFailed);
    moveStackPointer(assembler, static_cast<uint64_t>(keptBytes), StackDirection::Up);
    clearStatus();
    branch(assembler, Mnemonic::B, { label() }, pending);
    // The Abrupt the thunk left in the frame, pending: the stub never succeeds.
    assembler.bind(failed);
    clearStatus();
    callStubNow(assembler, RuntimeStub::TypedHostFailed, std::nullopt, pending, memory);
    assembler.bind(pending);
    leave(HostAdapterStatus::Pending);
    assembler.bind(resumed);
    leave(HostAdapterStatus::Resumed);
    assembler.bind(generic);
    leave(HostAdapterStatus::Generic);
}

void FunctionLowering::describeBuiltFrame(IAssembler& assembler)
{
    // The range is entered with the frame built.
    expandSteps(assembler, frameRows::BuiltFrameSteps, FrameTrait { *this, assembler });
}

void FunctionLowering::expand(IAssembler& assembler,
                              uint32_t instruction,
                              Pseudo pseudo,
                              std::span<MachineOperand const> operands)
{
    switch (pseudo)
    {
        // uncovered-begin(frame-free-pseudo)
        case Pseudo::MoveConstant:
        case Pseudo::AllocateStack:
        case Pseudo::ExclusiveReadModifyWrite:
        case Pseudo::ExclusiveCompareExchange:
            Require(false); // emitBody() expands the frame-free ones
            return;
            // uncovered-end(frame-free-pseudo)
        case Pseudo::Entry: return; // its row is empty: the prologue ran it before the frame
        case Pseudo::LoadIncomingGeneral:
        case Pseudo::LoadIncomingFloat:
        case Pseudo::LoadIncomingVector:
            expandSteps(assembler,
                        expansionRowOf(pseudo).used(),
                        IncomingTrait { _frame->totalBytes, pseudo, operands });
            return;
        case Pseudo::LoadVectorConstant:
            expandSteps(assembler, expansionRowOf(pseudo).used(), VectorConstantTrait { *this, operands });
            return;
        case Pseudo::Poll:
        case Pseudo::PollCountdown:
        case Pseudo::PollStored:
            expandSteps(assembler,
                        expansionRowOf(pseudo).used(),
                        PollTrait { *this, assembler, instruction, pseudo, operands });
            return;
        case Pseudo::Trap:
        case Pseudo::TrapIf:
        case Pseudo::TrapIfZero:
        case Pseudo::TrapIfPending:
            expandSteps(
                assembler, expansionRowOf(pseudo).used(), TrapTrait { *this, assembler, pseudo, operands });
            return;
        case Pseudo::TrapIfSubject:
        case Pseudo::TrapIfZeroSubject:
            expandSteps(
                assembler, expansionRowOf(pseudo).used(), TrapSubjectTrait { *this, instruction, operands });
            return;
        case Pseudo::Switch: {
            expandSteps(assembler, expansionRowOf(pseudo).used(), SwitchTrait { operands, *_memory });
            // The table, right after the br: count + 1 entries, the targets', then the fallback's (the
            // clamp's entry), each its block's offset from the table.
            auto const table = assembler.label();
            assembler.bind(table);
            auto const blockOf = [](MachineOperand const& target) {
                return std::get<machine::LabelOperand>(target).block;
            };
            auto const targets = operands.subspan(3);
            for (auto const& target: targets.subspan(1))
                assembler.tableEntryTo(blockOf(target), table);
            assembler.tableEntryTo(blockOf(targets[0]), table);
        }
            return;
        case Pseudo::Return: leaveFrame(assembler); return;
        case Pseudo::CallDirect:
        case Pseudo::CallDispatched:
        case Pseudo::CallStub:
            expandSteps(assembler,
                        expansionRowOf(pseudo).used(),
                        CallTrait { *this, assembler, instruction, pseudo, operands });
            return;
        case Pseudo::TailCallDirect:
        case Pseudo::TailCallDispatched:
            expandSteps(assembler,
                        expansionRowOf(pseudo).used(),
                        TailCallTrait { *this, assembler, instruction, pseudo, operands });
            // What follows is the function's again, entered with its frame built.
            describeBuiltFrame(assembler);
            return;
        case Pseudo::ThrowExit:
            // A throw's stub returns Resume or a pending Abrupt, never StubSucceeded.
            branch(assembler, Mnemonic::B, { label() }, unwoundExit(assembler));
            return;
        case Pseudo::RestoreInstanceContext:
            expandSteps(assembler, expansionRowOf(pseudo).used(), OperandTrait { operands });
            return;
    }
}

void FunctionLowering::finish(IAssembler& assembler)
{
    // Deferred paths may defer no further path, but may name a trap site or the pending exit: both after.
    for (auto const index: std::views::iota(std::size_t { 0 }, _deferred.size()))
    {
        auto const path = _deferred[index];
        switch (path.kind)
        {
            case OutOfLinePath::Kind::Section:
                if (path.order == machine::DeferredOrder::Body)
                    emitSection(assembler, path);
                break;
            case OutOfLinePath::Kind::FrameSection: break; // last, in a range of its own
            case OutOfLinePath::Kind::HostCall: emitHostCall(assembler, path); break;
            case OutOfLinePath::Kind::HostTailCall:
            case OutOfLinePath::Kind::UntailedRow: emitTailPath(assembler, path); break;
        }
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, _trapSites.size()))
    {
        auto const site = _trapSites[index];
        assembler.bind(site.label);
        expandSteps(assembler, TrapSiteBody, TrapSiteTrait { *this, site.code, site.countdown });
    }
    if (_unwoundExit)
        resumeSequence(assembler); // which names the pending exit, emitted after it
    if (std::ranges::contains(_deferred, OutOfLinePath::Kind::FrameSection, &OutOfLinePath::kind))
        std::ignore =
            pendingExit(assembler); // the entry poll's slow path leaves through it, emitted before it
    if (_pendingExit)
    {
        assembler.bind(*_pendingExit);
        branch(assembler, Mnemonic::B, { label() }, localOf(_labels->trapExit));
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, _deferred.size()))
        if (_deferred[index].kind == OutOfLinePath::Kind::Section
            && _deferred[index].order == machine::DeferredOrder::AfterExits)
            emitSection(assembler, _deferred[index]);
    for (auto const index: std::views::iota(std::size_t { 0 }, _deferred.size()))
    {
        auto const path = _deferred[index];
        if (path.order != machine::DeferredOrder::Last)
            continue;
        if (path.kind == OutOfLinePath::Kind::FrameSection)
            emitFrameSection(assembler, path);
        else if (path.kind == OutOfLinePath::Kind::Section)
            emitSection(assembler, path);
    }
    tailEntry(assembler);
}

void FunctionLowering::releaseCallersFrame(IAssembler& assembler, machine::TailEntryKind kind)
{
    // D7's leaveFrame of a tail caller whose release was left to this entry of @p kind: its cost back to the
    // stack values and one call back to the depth, by one ldp and one stp of FrameCountPair, in x12 and x13,
    // which nothing passes at an entry. The cost is this function's and x15's difference: their sum where the
    // caller's frame cost more (Releasing), x15 less where it cost less (Charging), this function's alone
    // where they cost the same (Equal), made in x14; at a Dispatched entry x15 is the caller's cost itself.
    // What a tail call gives back itself is steps (ReleasesFrame).
    constexpr auto Values = GeneralRegister::X12;
    constexpr auto Depth = GeneralRegister::X13;
    constexpr auto Cost = GeneralRegister::X14;
    auto const pair = stateAt(FrameCountPair[0]);
    auto const released = kind == machine::TailEntryKind::Dispatched ? EntryCountdown : Cost;
    if (released == Cost)
        expandConstant(assembler, Cost, _entry.cost, OperandWidth::X64, *_memory);
    if (kind != machine::TailEntryKind::Equal && kind != machine::TailEntryKind::Dispatched)
        emit(assembler,
             kind == machine::TailEntryKind::Releasing ? Mnemonic::AddX : Mnemonic::SubX,
             { reg(Cost), reg(Cost), reg(EntryCountdown) });
    emit(assembler, Mnemonic::LdpX, { reg(Values), reg(Depth), pair });
    emit(assembler, Mnemonic::AddX, { reg(Values), reg(Values), reg(released) });
    emit(assembler, Mnemonic::AddImmediateW, { reg(Depth), reg(Depth), immediate(1), immediate(0) });
    emit(assembler, Mnemonic::StpX, { reg(Values), reg(Depth), pair });
}

void FunctionLowering::tailEntry(IAssembler& assembler)
{
    // Where a direct return_call of the module enters this function (ModuleLabels::ownTailEntries), its
    // caller's frame still charged, x30 its caller's caller's, authenticated, x15 the difference of the two
    // frames' costs, never negative, and x14 the caller's live step countdown, which the execution state
    // holds too (TailCountdown): one entry per machine::TailEntryKind, which the caller chose by which frame
    // costs more, or that they cost the same (Equal: no x15, and a charged frame's counts neither loaded nor
    // stored, its release and charge cancelling). Each signs x30 again (paciasp against this same sp, after a
    // first word that is no landing pad) under a frame description of the entry's own. Then, where no poll
    // would stop and the frame fits, D7's release and this function's charge as one: the stack values given
    // the difference back (Releasing) or charged it (Charging, a borrow taking the slow path) or left be
    // (Equal), the depth as it is, stored once by one instruction on the counts' path; the countdown taken as
    // the poll takes it, from x14 rather than loaded back from the state the caller stored it to, into x15 as
    // the body expects, and stored; on to the native check. A frame only checked (a leaf) is given the
    // caller's whole cost back and the call back to the depth, and tests that its own fits. Every other case
    // (an interrupt pending, the countdown at 0, a borrow) and a function whose entry is not of that shape
    // first releases the caller's frame, then enters at the poll: D7's exact sequence, so that every trap and
    // every poll's slow path sees what the reference's tail call leaves.
    for (auto const [index, label]: core::views::enumerate(_labels->ownTailEntries))
        tailEntryOf(assembler, static_cast<machine::TailEntryKind>(index), label);
}

void FunctionLowering::tailEntryOf(IAssembler& assembler,
                                   machine::TailEntryKind kind,
                                   machine::CodeLabel entry)
{
    assembler.bind(localOf(entry));
    if (kind == machine::TailEntryKind::Dispatched)
    {
        // The br through a row's tailCode reaches it: a call target's landing pad first (paciasp signs
        // there), as at the function's entry.
        enterCallTarget(assembler, _hardening);
        emit(assembler, Mnemonic::LdrX, { reg(Scratch), stateAt(ExecutionStateField::InterruptFlag) });
    }
    else
    {
        // Its first word is a load, never a landing pad (bti c, nor paciasp, which BTI takes for one): only
        // the direct b of a tail call reaches it, and under BTI an indirect branch here faults rather than
        // entering with x15 not a caller's difference nor x14 its countdown. The return address is signed
        // right after it, against the same sp.
        assembler.recordFrame(_hardening.signing);
        emit(assembler, Mnemonic::LdrX, { reg(Scratch), stateAt(ExecutionStateField::InterruptFlag) });
        if (auto const sign = returnAddressSigningOf(_hardening))
        {
            emit(assembler, *sign, {});
            assembler.recordUnwind(UnwindOperation::SignReturnAddress, 0, 0);
        }
    }
    auto const slow = assembler.label();
    constexpr auto Countdown = GeneralRegister::X14;
    static_assert(physical(Countdown) == TailCountdown);
    auto const fused =
        _entry.polls && _entry.frame != EntryFrame::None && _entry.cost < (uint64_t { 1 } << 24);
    if (fused)
    {
        emit(assembler, Mnemonic::LdrB, { reg(Scratch), at(Scratch) });
        branch(assembler, Mnemonic::CbnzW, { reg(Scratch), label() }, slow);
        branch(assembler, Mnemonic::CbzX, { reg(Countdown), label() }, slow);
        // A charged frame entered from one of the same cost (Equal) leaves the counts as they are: the
        // release and the charge cancel, the depth's one call and the stack values alike, and cannot borrow.
        if (_entry.frame != EntryFrame::Charge || kind != machine::TailEntryKind::Equal)
            moveTailEnteredCounts(assembler, kind, slow);
        emit(assembler,
             Mnemonic::SubImmediateX,
             { reg(EntryCountdown), reg(Countdown), immediate(1), immediate(0) });
        emit(assembler, Mnemonic::StrX, { reg(EntryCountdown), stateAt(ExecutionStateField::StepsLeft) });
        branch(assembler, Mnemonic::B, { label() }, _entry.nativeCheck);
    }
    assembler.bind(slow);
    releaseCallersFrame(assembler, kind);
    branch(assembler, Mnemonic::B, { label() }, _entry.pastSigning);
}

void FunctionLowering::moveTailEnteredCounts(IAssembler& assembler,
                                             machine::TailEntryKind kind,
                                             LocalLabel slow) const
{
    // The fused tail entry's move of the frame counts (tailEntryOf()), by one ldp and one stp in x12 and x13:
    // D7's release of the caller's frame with this one's charge, x15 their difference (none where Equal).
    constexpr auto Values = GeneralRegister::X12;
    constexpr auto Depth = GeneralRegister::X13;
    auto const pair = stateAt(FrameCountPair[0]);
    emit(assembler, Mnemonic::LdpX, { reg(Values), reg(Depth), pair });
    auto const releasing = kind == machine::TailEntryKind::Releasing;
    auto const dispatched = kind == machine::TailEntryKind::Dispatched;
    // This frame's cost, by one or two subs immediates (a cost within 24 bits), each borrow to @p slow.
    auto const chargeOwnCost = [&](GeneralRegister counted) {
        for (auto const& [shift, part]:
             { std::pair { 1, _entry.cost >> 12 }, std::pair { 0, _entry.cost & 0xFFF } })
        {
            if (part == 0)
                continue;
            emit(assembler,
                 Mnemonic::SubsImmediateX,
                 { reg(counted), reg(counted), immediate(static_cast<int64_t>(part)), immediate(shift) });
            branch(assembler, Mnemonic::BCond, { condition(ConditionCode::CarryClear), label() }, slow);
        }
    };
    if (_entry.frame == EntryFrame::Charge && dispatched)
    {
        // The caller's cost (x15) given back, then this one's charged.
        emit(assembler, Mnemonic::AddX, { reg(Values), reg(Values), reg(EntryCountdown) });
        chargeOwnCost(Values);
    }
    else if (_entry.frame == EntryFrame::Charge)
    {
        // The difference alone moves the values: one add, or one subs whose borrow is the charge's.
        if (releasing)
            emit(assembler, Mnemonic::AddX, { reg(Values), reg(Values), reg(EntryCountdown) });
        else
        {
            emit(assembler, Mnemonic::SubsX, { reg(Values), reg(Values), reg(EntryCountdown) });
            branch(assembler, Mnemonic::BCond, { condition(ConditionCode::CarryClear), label() }, slow);
        }
    }
    else
    {
        // A checked frame: the caller's whole cost back (this one's and the difference, this one's less it,
        // this one's alone where they are equal, or x15 itself where dispatched), the call back to the depth,
        // and this one's cost tested against the result, as its entry's check does.
        if (kind != machine::TailEntryKind::Equal)
            emit(assembler,
                 releasing || dispatched ? Mnemonic::AddX : Mnemonic::SubX,
                 { reg(Values), reg(Values), reg(EntryCountdown) });
        for (auto const& [shift, part]:
             { std::pair { 1, _entry.cost >> 12 }, std::pair { 0, _entry.cost & 0xFFF } })
            if (part != 0 && !dispatched)
                emit(assembler,
                     Mnemonic::AddImmediateX,
                     { reg(Values), reg(Values), immediate(static_cast<int64_t>(part)), immediate(shift) });
        emit(assembler, Mnemonic::AddImmediateW, { reg(Depth), reg(Depth), immediate(1), immediate(0) });
        moveGeneral(assembler, Scratch, Values);
        chargeOwnCost(Scratch);
    }
    emit(assembler, Mnemonic::StpX, { reg(Values), reg(Depth), pair });
}

BodyExtent emitFunction(machine::MachineFunction const& function,
                        machine::BlockOrder const& order,
                        BranchLayout const& layout,
                        IAssembler& assembler,
                        std::pmr::memory_resource& memory,
                        FunctionLowering& lowering)
{
    return emitFunctionWith(
        function, order, layout.forms, layout.farForms, assembler, nullptr, memory, &lowering);
}

} // namespace isoline::compiler::arm64
