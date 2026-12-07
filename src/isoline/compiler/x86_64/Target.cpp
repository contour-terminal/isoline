// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/Target.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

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
        { Pseudo::Poll, "poll" },
        { Pseudo::PollStored, "poll-stored" },
        { Pseudo::CallDirect, "call-direct" },
        { Pseudo::CallDispatched, "call-dispatched" },
        { Pseudo::CallStub, "call-stub" },
        { Pseudo::RestoreInstanceContext, "restore-instance-context" },
        { Pseudo::CopyMemory, "copy-memory" },
        { Pseudo::SharedCopyMemory, "shared-copy-memory" },
        { Pseudo::AtomicLoop, "atomic-loop" },
        { Pseudo::Entry, "entry" },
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
    return AllocatableFloat;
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
        return constraintsOf(*mnemonic);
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
    return CallConventions { .internal = WasmInternalConvention, .host = x86_64::conventionRow(_host) };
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
    auto memory = std::pmr::unsynchronized_pool_resource { &function.memory() };
    return encodeFunction(function, frame, conventions(), labels, buffer, interruption, nullptr, memory);
}

namespace
{
    /// Emits @p move: between registers, between a register and a slot, or between slots by push and pop.
    void emitMove(Assembler& assembler, machine::Move const& move)
    {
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
            assembler.emit(isFloat ? Mnemonic::MovsdRM : Mnemonic::Mov64RM,
                           { registerOperand(move.to), slotOperand(move.from) });
        else if (fromRegister)
            assembler.emit(isFloat ? Mnemonic::MovsdMR : Mnemonic::Mov64MR,
                           { slotOperand(move.to), registerOperand(move.from) });
        else
        {
            // Without a register of the function's: push reads its operand before rsp moves, pop writes its
            // operand after rsp moved back, so both name their slots as they are.
            assembler.emit(Mnemonic::Push64M, { slotOperand(move.from) });
            assembler.emit(Mnemonic::Pop64M, { slotOperand(move.to) });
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
        constexpr auto ConstantBytes = uint32_t { 8 };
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

    /// What a latch rotation (latchesBeforeHeaders()) does with a block.
    enum class Rotation : uint8_t
    {
        None,     ///< It keeps its place, and takes part in no rotation.
        Involved, ///< It keeps its place, as the header, or the block before or after the latch of one.
        Moved,    ///< It is a latch, moved to just before its header.
    };

    /// @p layout with loop latches rotated: a latch (a block that ends in a jump back to an earlier block,
    /// its header) whose layout predecessor ends in a two-way branch to it and to the block after it moves to
    /// just before its header. It then falls through into the header, and its predecessor branches back to it
    /// and falls through to the block after it: a loop pays one jump per entry instead of one per iteration.
    /// The allocation is done and every move is an instruction's, so the encoder may order blocks as it
    /// likes; the entry stays first. A block takes part in one rotation at most.
    /// @param function The machine function, allocated.
    /// @param graph Its control-flow graph.
    /// @param layout Its blocks in their linearized order.
    /// @param memory What the result allocates from.
    /// @return The blocks in the order the encoder emits them.
    [[nodiscard]] std::pmr::vector<machine::BlockId> latchesBeforeHeaders(
        machine::MachineFunction const& function,
        intermediate::ControlFlowGraph const& graph,
        std::span<machine::BlockId const> layout,
        std::pmr::memory_resource& memory)
    {
        auto const blockCount = function.blockCount();
        auto positions = std::pmr::vector<std::size_t>(blockCount, layout.size(), &memory);
        for (auto const [position, block]: core::views::enumerate(layout))
            positions[std::to_underlying(block)] = static_cast<std::size_t>(position);
        auto rotations = std::pmr::vector<Rotation>(blockCount, Rotation::None, &memory);
        auto latchOf = std::pmr::vector<std::optional<machine::BlockId>>(blockCount, std::nullopt, &memory);
        auto const isFree = [&](machine::BlockId block) {
            return rotations[std::to_underlying(block)] == Rotation::None;
        };
        for (auto const position: std::views::iota(std::size_t { 1 }, layout.size()))
        {
            auto const latch = layout[position];
            auto const instructions = function.instructions(latch);
            if (instructions.empty() || position + 1 >= layout.size()
                || mnemonicOf(function.instruction(instructions.back()).opcode) != Mnemonic::Jmp)
                continue;
            auto const header = jumpTargetOf(function.operands(instructions.back()));
            auto const headerPosition = positions[std::to_underlying(header)];
            auto const before = layout[position - 1];
            auto const after = layout[position + 1];
            auto const branches = graph.successors(before);
            if (headerPosition == 0 || headerPosition >= position || branches.size() != 2
                || !std::ranges::contains(branches, latch) || !std::ranges::contains(branches, after)
                || !std::ranges::all_of(std::array { latch, header, before, after }, isFree))
                continue;
            latchOf[std::to_underlying(header)] = latch;
            for (auto const block: { header, before, after })
                rotations[std::to_underlying(block)] = Rotation::Involved;
            rotations[std::to_underlying(latch)] = Rotation::Moved;
        }
        auto order = std::pmr::vector<machine::BlockId> { &memory };
        order.reserve(layout.size());
        for (auto const block: layout)
        {
            if (rotations[std::to_underlying(block)] == Rotation::Moved)
                continue;
            if (auto const latch = latchOf[std::to_underlying(block)])
                order.push_back(*latch);
            order.push_back(block);
        }
        return order;
    }

    /// Per block, where its code starts in @p layout: at the block itself, or, for one that emits nothing
    /// (a jump to the block after it in the layout, no move before it), where that block's does. A jump to a
    /// block that starts where the next block's code starts falls through, however many such blocks lie
    /// between: a block that only passes an edge on, its moves resolved to none.
    /// @param function The machine function, allocated.
    /// @param layout Its blocks in their order.
    /// @param memory What the result allocates from.
    /// @return Per block, the layout position its code starts at; layout.size() past its end.
    [[nodiscard]] std::pmr::vector<std::size_t> codeStartsOf(machine::MachineFunction const& function,
                                                             std::span<machine::BlockId const> layout,
                                                             std::pmr::memory_resource& memory)
    {
        auto const emitsNothing = [&](std::size_t position) {
            auto const instructions = function.instructions(layout[position]);
            if (instructions.size() != 1 || position + 1 >= layout.size()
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

std::expected<void, CompileError> encodeFunction(machine::MachineFunction const& function,
                                                 machine::FrameLayout const& frame,
                                                 CallConventions const& conventions,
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
    auto assembler = Assembler { buffer, blockLabels, trace, constantLabels };
    auto emitter = FunctionEmitter { assembler, function, frame, conventions, labels, memory };
    emitter.prologue();
    auto const blocks = latchesBeforeHeaders(function, graph, order->blocks(), memory);
    auto const codeStarts = codeStartsOf(function, blocks, memory);
    auto copies = SlotCopies {};
    for (auto const [position, block]: core::views::enumerate(blocks))
    {
        auto const next = static_cast<std::size_t>(position) + 1 < blocks.size()
                              ? std::optional { blocks[static_cast<std::size_t>(position) + 1] }
                              : std::nullopt;
        assembler.bind(blockLabels[std::to_underlying(block)]);
        copies.forget();
        for (auto const index: function.instructions(block))
        {
            if (auto polled =
                    poll.step(1 + function.movesBefore(index).size() + function.operands(index).size());
                !polled)
                return polled;
            for (auto const& move: function.movesBefore(index))
            {
                if (copies.isRedundant(move))
                    continue;
                emitMove(assembler, move);
                copies.observe(move);
            }
            auto const opcode = function.instruction(index).opcode;
            auto const mnemonic = mnemonicOf(opcode);
            if (!mnemonic)
            {
                emitter.expand(index, next);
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
            assembler.emit(*mnemonic, operands.first(formRow(encodingRow(*mnemonic).form).count));
        }
    }
    if (auto finished = emitter.finish(poll); !finished)
        return finished;
    emitConstants(buffer, function.constants(), constantLabels);
    if (assembler.failure())
        return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                .pass = "encoder" } };
    return {};
}

} // namespace isoline::compiler::x86_64
