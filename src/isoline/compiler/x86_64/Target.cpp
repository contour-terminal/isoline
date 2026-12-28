// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/Target.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SlotCopies.hpp>

namespace isoline::compiler::x86_64
{

namespace
{
    /// One pseudo-instruction's name.
    struct PseudoName
    {
        Pseudo pseudo;         ///< The pseudo-instruction; equal to the row's index.
        std::string_view name; ///< Its name.
    };

    constexpr auto PseudoNameTable = std::to_array<PseudoName>({
        { Pseudo::Branch, "branch" },
        { Pseudo::CompareBranch, "compare-branch" },
        { Pseudo::FloatCompareBranch, "float-compare-branch" },
        { Pseudo::Switch, "switch" },
        { Pseudo::Return, "return" },
        { Pseudo::Trap, "trap" },
        { Pseudo::TrapIf, "trap-if" },
        { Pseudo::TrapIfSubject, "trap-if-subject" },
        { Pseudo::TrapIfPending, "trap-if-pending" },
        { Pseudo::LoadIncomingGeneral, "load-incoming-general" },
        { Pseudo::LoadIncomingFloat, "load-incoming-float" },
        { Pseudo::LoadIncomingVector, "load-incoming-vector" },
        { Pseudo::Poll, "poll" },
        { Pseudo::PollCountdown, "poll-countdown" },
        { Pseudo::PollStored, "poll-stored" },
        { Pseudo::CallDirect, "call-direct" },
        { Pseudo::CallDispatched, "call-dispatched" },
        { Pseudo::CallStub, "call-stub" },
        { Pseudo::RestoreInstanceContext, "restore-instance-context" },
        { Pseudo::CopyMemory, "copy-memory" },
        { Pseudo::SharedCopyMemory, "shared-copy-memory" },
        { Pseudo::FillMemory, "fill-memory" },
        { Pseudo::SharedFillMemory, "shared-fill-memory" },
        { Pseudo::AtomicLoop, "atomic-loop" },
        { Pseudo::TailCallDirect, "tail-call-direct" },
        { Pseudo::TailCallDispatched, "tail-call-dispatched" },
        { Pseudo::Entry, "entry" },
        { Pseudo::ThrowExit, "throw-exit" },
        { Pseudo::LoadVectorConstant, "load-vector-constant" },
    });

    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& row: PseudoNameTable)
                if (static_cast<std::size_t>(row.pseudo) != index++)
                    return false;
            return index == PseudoCount;
        }(),
        "PseudoNameTable must hold one row per Pseudo, at the index of its enumerator");

    /// The pseudo-instructions' rows under @p host.
    [[nodiscard]] std::span<std::span<machine::OperandConstraint const> const> pseudoRowsOf(
        machine::Convention host) noexcept
    {
        if (host == machine::Convention::Windows64)
            return PseudoConstraints<Windows64Convention>::Table;
        return PseudoConstraints<SystemVConvention>::Table;
    }

    /// Every encoding row's constraints in code of VectorEncoding::Evex (P5b D26): an Assembler of it emits a
    /// legacy form as its VEX form of the same operands (D10), so that form's EVEX column, not the legacy
    /// row's, decides whether an XMM operand may be one of xmm16 to xmm31 (movaps's may, as vmovaps has an
    /// EVEX form; addsd's, two-address, may not).
    constexpr auto EvexMnemonicConstraintTable = [] {
        auto table = MnemonicConstraintTable;
        for (auto const& row: VexFormTable)
            if (auto const vex = sameShapeVexFormOf(row.legacy))
                table[static_cast<std::size_t>(row.legacy)] =
                    constraintsOf(encodingRow(row.legacy), encodingRow(*vex));
        return table;
    }();

    /// The encoding rows' constraints in code of each VectorEncoding, in enumerator order. Legacy and Vex
    /// code names no register past xmm15 (the Float file is AllocatableFloat below UpperVectorFeatures), so a
    /// row's own constraints serve it.
    constexpr auto MnemonicConstraintTables =
        std::to_array<std::array<MnemonicConstraints, MnemonicCount> const*>({
            &MnemonicConstraintTable,
            &MnemonicConstraintTable,
            &EvexMnemonicConstraintTable,
        });

    static_assert(MnemonicConstraintTables.size() == static_cast<std::size_t>(LastVectorEncoding) + 1,
                  "MnemonicConstraintTables must hold one table per VectorEncoding");

    // xmm16 to xmm31 are allocated only where an Assembler emits EVEX (D26).
    static_assert(UpperVectorFeatures.containsAll(
                      VectorEncodingTable[static_cast<std::size_t>(VectorEncoding::Evex)].requirement),
                  "UpperVectorFeatures must imply the Evex encoding's features");
} // namespace

std::string_view nameOf(Pseudo pseudo) noexcept
{
    return PseudoNameTable[static_cast<std::size_t>(pseudo)].name;
}

std::expected<X64Target, CompileError> X64Target::create(machine::TargetDescription description)
{
    if (description.architecture != machine::Architecture::X64 || !machine::hasHostConvention(description)
        || !machine::extendsOnly(description.features, machine::Architecture::X64))
        return std::unexpected { CompileError { .code = CompileErrorCode::UnsupportedTarget } };
    return X64Target { description, machine::hostConvention(description) };
}

machine::FrameRule X64Target::frameRule() const noexcept
{
    return X64FrameRule;
}

machine::StackRule X64Target::stackRule() const noexcept
{
    return X64StackRule;
}

uint64_t X64Target::codeLimit() const noexcept
{
    return X64CodeLimit;
}

BranchTargetEnforcement X64Target::branchTargets() const noexcept
{
    return BranchTargetEnforcement::None;
}

FeatureSet X64Target::loweredFeatures() const noexcept
{
    return moduleFeatures(machine::Architecture::X64);
}

machine::ConventionRow const& X64Target::internalConventionRow(machine::ContextReload reload) const noexcept
{
    return x86_64::internalConventionRow(reload);
}

machine::ConventionRow const& X64Target::conventionRow(machine::Convention convention) const
{
    Require(convention == machine::Convention::WasmInternal || convention == machine::Convention::Safepoint
            || convention == _host);
    return x86_64::conventionRow(convention);
}

std::span<machine::PhysicalRegister const> X64Target::allocatable(
    machine::RegisterClass registerClass) const noexcept
{
    if (registerClass == machine::RegisterClass::General)
        return AllocatableGeneral;
    return _floats;
}

namespace
{
    /// The register copies: their result is their source's value, so the allocator prefers one register for
    /// both. Mov32RR is one, though it is no whole-register copy: it clears the upper half.
    constexpr auto RegisterCopies =
        std::to_array<Mnemonic>({ Mnemonic::Mov64RR, Mnemonic::MovapsRR, Mnemonic::Mov32RR });

    /// The copies of a whole register: one whose source is its destination changes nothing, so it is not
    /// encoded. Mov32RR is not one: it clears the upper half, which a 32-bit value may rely on.
    constexpr auto WholeRegisterCopies = std::to_array<Mnemonic>({ Mnemonic::Mov64RR, Mnemonic::MovapsRR });
} // namespace
machine::RegisterSet X64Target::discardedRegisters() const noexcept
{
    return {};
}

machine::RegisterSet X64Target::unallocatedClobbers() const noexcept
{
    return {};
}

std::span<machine::OperandConstraint const> X64Target::constraints(uint16_t machineOpcode) const
{
    if (auto const mnemonic = mnemonicOf(machineOpcode))
    {
        auto const& table = *MnemonicConstraintTables[static_cast<std::size_t>(_encoding)];
        auto const& rows = table[static_cast<std::size_t>(*mnemonic)];
        return std::span { rows.rows }.first(rows.count);
    }
    auto const pseudo = pseudoOf(machineOpcode);
    Require(pseudo.has_value());
    return pseudoRowsOf(_host)[static_cast<std::size_t>(*pseudo)];
}

bool X64Target::copiesRegister(uint16_t machineOpcode) const noexcept
{
    auto const mnemonic = mnemonicOf(machineOpcode);
    return mnemonic && std::ranges::contains(RegisterCopies, *mnemonic);
}

CallConventions X64Target::conventions() const noexcept
{
    return CallConventions { .internal = WasmInternalConvention,
                             .host = x86_64::conventionRow(_host),
                             .floats = _floats };
}

std::expected<machine::MachineFunction, CompileError> X64Target::select(
    intermediate::Function const& function, machine::SelectionContext const& context) const
{
    Require(context.config.target == _description);
    auto selector = Selector { _description.features, conventions(), SelectionTable };
    return selector.select(function, context);
}

std::expected<void, CompileError> X64Target::encode(machine::MachineFunction const& function,
                                                    machine::FrameLayout const& frame,
                                                    machine::ModuleLabels const& labels,
                                                    machine::CodeBuffer& buffer,
                                                    intermediate::IInterruption const& interruption) const
{
    // The function's own arena, as selection and register allocation use it and as arm64's encode does: it
    // sizes its chunks and blocks the same with every standard library (FunctionArenaSizes), which its
    // compile weights are measured against. A std::pmr pool over it would not: libc++'s takes at least 16
    // blocks a chunk, 1 MiB for the 64 KiB list of paths a run of bulk memory operations defers.
    auto& memory = function.memory();
    return encodeFunction(function,
                          frame,
                          conventions(),
                          vectorEncodingFor(_description.features),
                          labels,
                          buffer,
                          interruption,
                          nullptr,
                          memory);
}

namespace
{
    /// Emits the move of the integer constant @p bits into @p to, a General register or a slot, as
    /// materializeInteger() does: mov, never xor, as a gap move must keep the flags. Into a slot, a 64-bit
    /// store of a sign-extended 32-bit immediate where one reaches it, else its two halves'.
    void emitConstantMove(Assembler& assembler, uint64_t bits, machine::Location const& to)
    {
        auto const signedBits = static_cast<int64_t>(bits);
        auto const fitsSigned32 = signedBits >= std::numeric_limits<int32_t>::min()
                                  && signedBits <= std::numeric_limits<int32_t>::max();
        if (to.kind == machine::LocationKind::Slot)
        {
            auto const slot = static_cast<int64_t>(to.index);
            if (fitsSigned32)
            {
                assembler.emit(Mnemonic::Mov64MI32, { at(Gpr::Rsp, slot), immediate(signedBits) });
                return;
            }
            constexpr auto Low = uint64_t { std::numeric_limits<uint32_t>::max() };
            assembler.emit(Mnemonic::Mov32MI,
                           { at(Gpr::Rsp, slot), immediate(static_cast<int64_t>(bits & Low)) });
            assembler.emit(Mnemonic::Mov32MI,
                           { at(Gpr::Rsp, slot + 4), immediate(static_cast<int64_t>(bits >> 32U)) });
            return;
        }
        Require(to.kind == machine::LocationKind::Register
                && to.registerClass == machine::RegisterClass::General);
        auto const destination = machine::MachineOperand { machine::RegisterOperand {
            .name = machine::RegisterName::of(to.physicalRegister()), .role = machine::OperandRole::Def } };
        if (bits <= std::numeric_limits<uint32_t>::max())
            assembler.emit(Mnemonic::Mov32RI, { destination, immediate(signedBits) });
        else if (fitsSigned32)
            assembler.emit(Mnemonic::Mov64RI32, { destination, immediate(signedBits) });
        else
            assembler.emit(Mnemonic::Mov64RI, { destination, immediate(signedBits) });
    }

    /// Emits @p move: between registers, between a register and a slot, or between slots by push and pop;
    /// from a constant, which names one of @p constants (MachineFunction::registerConstants()), by
    /// emitConstantMove().
    void emitMove(Assembler& assembler, machine::Move const& move, std::span<uint64_t const> constants)
    {
        if (move.from.kind == machine::LocationKind::Constant)
        {
            Require(move.from.index < constants.size());
            emitConstantMove(assembler, constants[move.from.index], move.to);
            return;
        }
        // A V128 moves its 16 bytes (P5b D4): movaps between registers, movups to and from its slot, and two
        // words' push and pop between slots. One of xmm16 to xmm31 takes the slot forms with an EVEX one
        // (D26); movaps between registers is vmovaps, which has one, in the only code that allocates them.
        Require(move.from.width == move.to.width);
        auto const slotClass = slotClassOf(move.from.width, move.from.registerClass);
        auto const isFloat = move.from.registerClass == machine::RegisterClass::Float;
        auto const registerOperand = [](machine::Location const& location) {
            return machine::MachineOperand { machine::RegisterOperand {
                .name = machine::RegisterName::of(location.physicalRegister()),
                .role = machine::OperandRole::Use } };
        };
        auto const slotOperand = [](machine::Location const& location) {
            return at(Gpr::Rsp, static_cast<int64_t>(location.index));
        };
        auto const fromRegister = move.from.kind == machine::LocationKind::Register;
        auto const toRegister = move.to.kind == machine::LocationKind::Register;
        if (fromRegister && toRegister)
        {
            Require(move.from.registerClass == move.to.registerClass);
            assembler.emit(isFloat ? Mnemonic::MovapsRR : Mnemonic::Mov64RR,
                           { registerOperand(move.to), registerOperand(move.from) });
        }
        else if (toRegister)
            assembler.emit(slotLoadOf(slotClass, move.to.physicalRegister()),
                           { registerOperand(move.to), slotOperand(move.from) });
        else if (fromRegister)
            assembler.emit(slotStoreOf(slotClass, move.from.physicalRegister()),
                           { slotOperand(move.to), registerOperand(move.from) });
        else
        {
            // Without a register of the function's: push reads its operand before rsp moves, pop writes its
            // operand after rsp moved back, so both name their slots as they are; a word at a time.
            for (auto const word: std::views::iota(uint32_t { 0 }, machine::bytesOf(move.from.width) / 8))
            {
                auto const offset = static_cast<int64_t>(word) * 8;
                assembler.emit(Mnemonic::Push64M,
                               { at(Gpr::Rsp, static_cast<int64_t>(move.from.index) + offset) });
                assembler.emit(Mnemonic::Pop64M,
                               { at(Gpr::Rsp, static_cast<int64_t>(move.to.index) + offset) });
            }
        }
    }

    /// Whether @p mnemonic with @p operands copies a whole register onto itself.
    [[nodiscard]] bool isSelfCopy(Mnemonic mnemonic,
                                  std::span<machine::MachineOperand const> operands) noexcept
    {
        // holds_alternative and get, not get_if: GCC 14 at -O2 reads get_if of a span's element as a possible
        // null dereference (-Wnull-dereference).
        if (!std::ranges::contains(WholeRegisterCopies, mnemonic) || operands.size() < 2
            || !std::holds_alternative<machine::RegisterOperand>(operands[0])
            || !std::holds_alternative<machine::RegisterOperand>(operands[1]))
            return false;
        return std::get<machine::RegisterOperand>(operands[0]).name
               == std::get<machine::RegisterOperand>(operands[1]).name;
    }

    /// Emits @p constants as data, 8 bytes each, at an 8-byte boundary, binding each to its label of @p
    /// labels. The padding before them is ret instructions, which no path reaches (the function's code ends
    /// in a jump or a return) and the disassembler reads, so a dump shows no stray bytes.
    void emitConstants(machine::CodeBuffer& buffer,
                       std::span<uint64_t const> constants,
                       std::span<machine::CodeLabel const> labels)
    {
        constexpr auto ConstantBytes = machine::ConstantSlotBytes;
        if (constants.empty())
            return;
        constexpr auto Ret = uint64_t { 0xC3 };
        while (buffer.offset() % ConstantBytes != 0)
            buffer.emitLittleEndian(Ret, 1);
        for (auto const [index, constant]: core::views::enumerate(constants))
        {
            buffer.bind(labels[static_cast<std::size_t>(index)]);
            buffer.emitData(constant, ConstantBytes);
        }
    }

    /// The block a Jmp of @p operands jumps to.
    [[nodiscard]] machine::BlockId jumpTargetOf(std::span<machine::MachineOperand const> operands) noexcept
    {
        return std::get<machine::LabelOperand>(operands[0]).block;
    }

    /// The register @p operand names.
    [[nodiscard]] machine::RegisterName registerNameOf(machine::MachineOperand const& operand) noexcept
    {
        return std::get<machine::RegisterOperand>(operand).name;
    }

    /// Per block, where its code starts in @p layout: at the block itself, or, for one that emits nothing
    /// (a jump to the block after it in the layout, no move before it), where that block's does. A jump to a
    /// block that starts where the next block's code starts falls through, however many such blocks lie
    /// between: a block that only passes an edge on, its moves resolved to none.
    /// A landing pad always emits its entry (FunctionEmitter::enterBlock()).
    /// @param function The machine function, allocated.
    /// @param layout Its blocks in their order.
    /// @param emitter Its emitter, which knows its landing pads.
    /// @param memory What the result allocates from.
    /// @return Per block, the layout position its code starts at; layout.size() past its end.
    [[nodiscard]] std::pmr::vector<std::size_t> codeStartsOf(machine::MachineFunction const& function,
                                                             std::span<machine::BlockId const> layout,
                                                             FunctionEmitter const& emitter,
                                                             std::pmr::memory_resource& memory)
    {
        auto const emitsNothing = [&](std::size_t position) {
            auto const instructions = function.instructions(layout[position]);
            if (instructions.size() != 1 || position + 1 >= layout.size()
                || emitter.isLandingPad(layout[position])
                || !function.movesBefore(instructions.front()).empty()
                || mnemonicOf(function.instruction(instructions.front()).opcode) != Mnemonic::Jmp)
                return false;
            return jumpTargetOf(function.operands(instructions.front())) == layout[position + 1];
        };
        auto starts = std::pmr::vector<std::size_t>(function.blockCount(), layout.size(), &memory);
        auto start = layout.size();
        for (auto const position: std::views::iota(std::size_t { 0 }, layout.size()) | std::views::reverse)
        {
            if (!emitsNothing(position))
                start = position;
            starts[std::to_underlying(layout[position])] = start;
        }
        return starts;
    }
} // namespace

namespace
{
    /// Records each safepoint's landing pads of @p function, encoded into @p buffer with @p blockLabels, in
    /// its exception edges' order (P5b Decision D15): the safepoint is its block's call or throw's stub call
    /// (machine::exceptionSourceOf()).
    void recordLandingPads(machine::MachineFunction const& function,
                           std::span<machine::CodeLabel const> blockLabels,
                           machine::CodeBuffer& buffer)
    {
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const& edge: function.edges(machine::BlockId { block }))
                if (edge.kind == machine::EdgeKind::Exceptional)
                {
                    auto const source = machine::exceptionSourceOf(function, machine::BlockId { block });
                    Require(source.has_value());
                    auto const offset = buffer.labelOffset(blockLabels[std::to_underlying(edge.target)]);
                    Require(offset.has_value());
                    buffer.recordLandingPad(function.instructions(machine::BlockId { block })[*source],
                                            *offset);
                }
    }
} // namespace

std::expected<void, CompileError> encodeFunction(machine::MachineFunction const& function,
                                                 machine::FrameLayout const& frame,
                                                 CallConventions const& conventions,
                                                 VectorEncoding encoding,
                                                 machine::ModuleLabels const& labels,
                                                 machine::CodeBuffer& buffer,
                                                 intermediate::IInterruption const& interruption,
                                                 std::pmr::vector<TraceEntry>* trace,
                                                 std::pmr::memory_resource& memory)
{
    auto poll = CancellationPoll { interruption };
    auto const cancelled = std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
    auto const graph = machine::controlFlowGraphOf(function, memory);
    auto const dominators = intermediate::DominatorTree::of(graph, memory, poll.interruption());
    if (!dominators)
        return cancelled;
    auto const loops = intermediate::LoopNesting::of(graph, *dominators, memory, poll.interruption());
    if (!loops)
        return cancelled;
    auto order = machine::linearize(function, *loops, memory, poll.interruption());
    if (!order)
        return std::unexpected { order.error() };
    auto blockLabels = std::pmr::vector<machine::CodeLabel> { &memory };
    blockLabels.reserve(function.blockCount());
    for ([[maybe_unused]] auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        blockLabels.push_back(buffer.createLabel());
    // The function's constants (MachineFunction::addConstant()), each a label its rip-relative operands
    // reach, emitted as data after the function's out-of-line paths.
    auto constantLabels = std::pmr::vector<machine::CodeLabel> { &memory };
    constantLabels.reserve(function.constants().size());
    for ([[maybe_unused]] auto const constant: function.constants())
        constantLabels.push_back(buffer.createLabel());
    // The function's V128 constants (MachineFunction::addVectorConstant()), each its entry's label in the
    // module's pool (P5b D11), which emits them once per module.
    auto vectorConstantLabels = std::pmr::vector<machine::CodeLabel> { &memory };
    vectorConstantLabels.reserve(function.vectorConstants().size());
    for (auto const& constant: function.vectorConstants())
    {
        Require(labels.vectorConstants != nullptr);
        vectorConstantLabels.push_back(labels.vectorConstants->labelOf(constant.low, constant.high));
    }
    auto assembler = Assembler { buffer, blockLabels, trace, constantLabels, encoding, vectorConstantLabels };
    auto emitter = FunctionEmitter { assembler, function, frame, conventions, labels, memory };
    emitter.prologue();
    auto const rotated = machine::latchesBeforeHeaders(function, graph, *order, opcodeOf(Mnemonic::Jmp));
    auto const blocks = rotated.blocks();
    auto const codeStarts = codeStartsOf(function, blocks, emitter, memory);
    auto copies = SlotCopies {};
    for (auto const [position, block]: core::views::enumerate(blocks))
    {
        auto const next = static_cast<std::size_t>(position) + 1 < blocks.size()
                              ? std::optional { blocks[static_cast<std::size_t>(position) + 1] }
                              : std::nullopt;
        assembler.bind(blockLabels[std::to_underlying(block)]);
        emitter.enterBlock(block);
        copies.forget();
        // The register whose 32-bit zero ZF holds, set by the instruction just emitted (ZeroFlagWriters).
        auto zeroFlagOf = std::optional<machine::RegisterName> {};
        for (auto const index: function.instructions(block))
        {
            if (auto polled =
                    poll.step(1 + function.movesBefore(index).size() + function.operands(index).size());
                !polled)
                return polled;
            if (!function.movesBefore(index).empty())
                zeroFlagOf.reset();
            for (auto const& move: function.movesBefore(index))
            {
                if (copies.isRedundant(move))
                    continue;
                emitMove(assembler, move, function.registerConstants());
                copies.observe(move);
            }
            auto const opcode = function.instruction(index).opcode;
            auto const mnemonic = mnemonicOf(opcode);
            if (!mnemonic)
            {
                auto const operands = function.operands(index);
                auto const flags = pseudoOf(opcode) == Pseudo::Branch && zeroFlagOf
                                           && registerNameOf(operands[0]) == *zeroFlagOf
                                       ? ConditionFlags::ZeroOfCondition
                                       : ConditionFlags::Unknown;
                emitter.expand(index, next, flags);
                zeroFlagOf.reset();
                if (!std::ranges::contains(BranchOnlyPseudos, pseudoOf(function.instruction(index).opcode)))
                    copies.forget();
                continue;
            }
            auto const operands = function.operands(index);
            // A jump to a block whose code starts where the next block's does falls through.
            if (*mnemonic == Mnemonic::Jmp && next
                && codeStarts[std::to_underlying(jumpTargetOf(operands))]
                       == codeStarts[std::to_underlying(*next)])
                continue;
            if (isSelfCopy(*mnemonic, operands))
                continue;
            copies.observe(*mnemonic, operands);
            assembler.emit(*mnemonic,
                           operands.first(formRow(encodingRow(*mnemonic).form).count),
                           evexOptionsOf(function.instruction(index).options));
            zeroFlagOf = std::ranges::contains(ZeroFlagWriters, *mnemonic)
                             ? std::optional { registerNameOf(operands[0]) }
                             : std::nullopt;
        }
    }
    if (auto finished = emitter.finish(poll); !finished)
        return finished;
    recordLandingPads(function, blockLabels, buffer);
    emitConstants(buffer, function.constants(), constantLabels);
    if (assembler.failure())
        return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                .pass = "encoder" } };
    return {};
}

} // namespace isoline::compiler::x86_64
