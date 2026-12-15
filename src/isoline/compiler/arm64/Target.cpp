// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/Target.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/arm64/BranchLayout.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/machine/Linearize.hpp>

namespace isoline::compiler::arm64
{

std::expected<Arm64Target, CompileError> Arm64Target::create(machine::TargetDescription description)
{
    return create(description, hardeningFor(description.abi));
}

std::expected<Arm64Target, CompileError> Arm64Target::create(machine::TargetDescription description,
                                                             OsHardeningRow const& hardening)
{
    if (description.architecture != machine::Architecture::Arm64 || !machine::hasHostConvention(description)
        || !machine::extendsOnly(description.features, machine::Architecture::Arm64))
        return std::unexpected { CompileError { .code = CompileErrorCode::UnsupportedTarget } };
    return Arm64Target { description, hardening };
}

machine::FrameRule Arm64Target::frameRule() const noexcept
{
    return FrameRuleRow;
}

machine::StackRule Arm64Target::stackRule() const noexcept
{
    return StackRuleRow;
}

uint64_t Arm64Target::codeLimit() const noexcept
{
    return Arm64CodeLimit;
}

BranchTargetEnforcement Arm64Target::branchTargets() const noexcept
{
    // The row the code is emitted with (encode()), not the one it is verified against: the pads are the
    // code's.
    return branchTargetsOf(hardeningFor(_description.abi).pads);
}

FeatureSet Arm64Target::loweredFeatures() const noexcept
{
    return moduleFeatures(machine::Architecture::Arm64);
}

machine::ConventionRow const& Arm64Target::internalConventionRow(machine::ContextReload reload) const noexcept
{
    return arm64::internalConventionRow(reload);
}

machine::ConventionRow const& Arm64Target::conventionRow(machine::Convention convention) const
{
    return arm64::conventionRow(convention);
}

std::span<machine::PhysicalRegister const> Arm64Target::allocatable(
    machine::RegisterClass registerClass) const noexcept
{
    if (registerClass == machine::RegisterClass::Float)
        return AllocatableFloat;
    return AllocatableGeneral;
}

machine::RegisterSet Arm64Target::discardedRegisters() const noexcept
{
    return machine::RegisterSet::of({ physical(GeneralRegister::Zero) });
}

machine::RegisterSet Arm64Target::unallocatedClobbers() const noexcept
{
    return UnallocatedCallerSaved;
}

namespace
{
    /// The register copies the selector emits: their result is their source's value, so the allocator prefers
    /// one register for both. fmov s is one though it clears the upper bits, as x86-64's Mov32RR is. A
    /// General copy is orr from the zero register, whose second operand is not its source, so it is none.
    constexpr auto RegisterCopies = std::to_array<Mnemonic>({ Mnemonic::FmovD, Mnemonic::FmovS });
} // namespace

bool Arm64Target::copiesRegister(uint16_t machineOpcode) const noexcept
{
    auto const mnemonic = mnemonicOf(machineOpcode);
    return mnemonic && std::ranges::contains(RegisterCopies, *mnemonic);
}

std::span<machine::OperandConstraint const> Arm64Target::constraints(uint16_t machineOpcode) const
{
    Require(machineOpcode < MachineOpcodeCount);
    return constraintsOf(machineOpcode);
}

std::expected<machine::MachineFunction, CompileError> Arm64Target::select(
    intermediate::Function const& function, machine::SelectionContext const& context) const
{
    Require(context.config.target == _description);
    auto selector = Selector { _description.features, pseudoRows::Internal, SelectionTable };
    return selector.select(function, context);
}

namespace
{
    /// The hardening of the function just encoded from @p start to the buffer's end against @p row: its entry
    /// (a call target), every jump table's targets, each a block whose label @p blockLabels bound, its
    /// returns and every label @p bound names.
    [[nodiscard]] std::expected<void, CompileError> verifyFunctionHardening(
        machine::MachineFunction const& function,
        std::span<machine::CodeLabel const> blockLabels,
        std::span<uint64_t const> bound,
        uint64_t start,
        machine::CodeBuffer const& buffer,
        OsHardeningRow const& row,
        std::pmr::memory_resource& memory)
    {
        auto const tableTargets = jumpTableTargetsOf(function, memory);
        auto targets = std::pmr::vector<std::pair<uint64_t, IndirectTarget>> { &memory };
        targets.reserve(tableTargets.size() + 1);
        targets.emplace_back(start, IndirectTarget::FunctionEntry);
        for (auto const block: tableTargets)
        {
            auto const offset = buffer.labelOffset(blockLabels[std::to_underlying(block)]);
            Require(offset.has_value());
            targets.emplace_back(*offset, IndirectTarget::JumpTableTarget);
        }
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const& edge: function.edges(machine::BlockId { block }))
                if (edge.kind == machine::EdgeKind::Exceptional)
                {
                    auto const offset = buffer.labelOffset(blockLabels[std::to_underlying(edge.target)]);
                    Require(offset.has_value());
                    targets.emplace_back(*offset, IndirectTarget::LandingPad);
                }
        if (auto const verified = verifyEmittedHardening(buffer, start, targets, bound, row, memory);
            !verified)
            return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                    .pass = "landing-pads",
                                                    .codeOffset = verified.error().offset } };
        return {};
    }
} // namespace

std::pmr::vector<uint32_t> directTailBranchesOf(machine::CodeBuffer const& buffer,
                                                uint64_t start,
                                                machine::ModuleLabels const& labels,
                                                std::span<uint32_t const> named,
                                                std::pmr::memory_resource& memory)
{
    // A b whose fixup names a function's entry or tail entry bound by now (this function's own, an earlier
    // one's) is a tail call whether or not the lowering named it. Tested by the fixup's label: gathering and
    // sorting the offsets of every entry of the module for each function made a module's compile quadratic
    // in its functions.
    auto branches = std::pmr::vector<uint32_t> { named.begin(), named.end(), &memory };
    auto const code = std::as_bytes(buffer.bytes()).subspan(start);
    auto const branchPattern = patternOf(encodingRow(Mnemonic::B));
    for (auto const word: std::views::iota(std::size_t { 0 }, code.size() / 4))
    {
        auto const site = static_cast<uint32_t>(word * 4);
        if ((codeWordAt(code, site) & branchPattern.mask) != branchPattern.value)
            continue;
        if (auto const label = buffer.fixupLabel(start + site); label && buffer.labelOffset(*label)
                                                                && machine::isEntryLabel(labels, *label)
                                                                && !std::ranges::contains(named, site))
            branches.push_back(site);
    }
    return branches;
}

std::expected<void, CompileError> Arm64Target::encode(machine::MachineFunction const& function,
                                                      machine::FrameLayout const& frame,
                                                      machine::ModuleLabels const& labels,
                                                      machine::CodeBuffer& buffer,
                                                      intermediate::IInterruption const& interruption) const
{
    auto poll = CancellationPoll { interruption };
    auto const cancelled = std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
    // The function's own arena, as selection and register allocation use it: it sizes its chunks and blocks
    // the same with every standard library (FunctionArenaSizes), which its compile weights are measured
    // against. A std::pmr pool over it would not: libc++'s takes at least 16 blocks a chunk, 8 MiB for one
    // 512 KiB vector.
    auto& memory = function.memory();
    auto const graph = machine::controlFlowGraphOf(function, memory);
    auto const dominators = intermediate::DominatorTree::of(graph, memory, poll.interruption());
    if (!dominators)
        return cancelled;
    auto const loops = intermediate::LoopNesting::of(graph, *dominators, memory, poll.interruption());
    if (!loops)
        return cancelled;
    auto const linearized = machine::linearize(function, *loops, memory, poll.interruption());
    if (!linearized)
        return std::unexpected { linearized.error() };
    // Allocation is done: each latch moves before its header, the exit test to the loop's bottom.
    auto const order = machine::latchesBeforeHeaders(function, graph, *linearized, opcodeOf(Mnemonic::B));
    auto const& hardening = hardeningFor(_description.abi);
    auto bodyLowering = FunctionLowering { function, frame, labels, hardening, memory };
    // Each layout pass walks every instruction and polls as it ends, as the sizing below does.
    auto const layout = layoutBranches(function, order, memory, poll, &bodyLowering);
    if (!layout)
        return std::unexpected { layout.error() };
    // The whole function sized before a byte is written: past the code limit from the buffer's start, a b or
    // bl of it could not reach the trampoline or another function.
    auto sizing = SizingAssembler {};
    std::ignore = emitFunction(function, order, *layout, sizing, memory, bodyLowering);
    auto const end = buffer.offset() + sizing.offset();
    if (end > codeLimit())
        return std::unexpected { CompileError {
            .code = CompileErrorCode::ArtifactTooLarge, .requested = end, .limit = codeLimit() } };
    if (auto polled = poll.step(function.instructionCount()); !polled)
        return polled;
    auto blockLabels = std::pmr::vector<machine::CodeLabel> { &memory };
    blockLabels.reserve(function.blockCount());
    for ([[maybe_unused]] auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        blockLabels.push_back(buffer.createLabel());
    auto assembler = BufferAssembler { buffer, blockLabels, layout->blockOffsets, memory };
    auto const start = buffer.offset();
    auto const body = emitFunction(function, order, *layout, assembler, memory, bodyLowering);
    // The layout sized the function by the encoder's own expansion: the bytes must agree.
    Require(body.bytes == layout->codeBytes && buffer.offset() - start == sizing.offset());
    if (auto hardened = verifyFunctionHardening(
            function, blockLabels, assembler.boundOffsets(), start, buffer, _hardening, memory);
        !hardened)
        return hardened;
    // Each safepoint's landing pads, in its exception edges' order (P5b Decision D15): the safepoint is its
    // block's call or throw's stub call (machine::exceptionSourceOf()).
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const& edge: function.edges(machine::BlockId { block }))
            if (edge.kind == machine::EdgeKind::Exceptional)
            {
                auto const source = machine::exceptionSourceOf(function, machine::BlockId { block });
                Require(source.has_value());
                auto const offset = buffer.labelOffset(blockLabels[std::to_underlying(edge.target)]);
                Require(offset.has_value());
                buffer.recordLandingPad(function.instructions(machine::BlockId { block })[*source], *offset);
            }
    // Every direct tail call's b authenticates first too, which no word of the code tells from a b within it
    // (its target is a fixup still): the lowering names them.
    auto const relative = [start](uint64_t offset) {
        return static_cast<uint32_t>(offset - start);
    };
    auto named = std::pmr::vector<uint32_t> { &memory };
    for (auto const offset: bodyLowering.directTailBranches())
        named.push_back(relative(offset));
    // Cross-checked against the code (directTailBranchesOf()).
    auto const directBranches = directTailBranchesOf(buffer, start, labels, named, memory);
    auto const functionCode = std::as_bytes(buffer.bytes()).subspan(start);
    auto boundLabels = std::pmr::vector<uint32_t> { &memory };
    for (auto const offset: assembler.boundOffsets())
        boundLabels.push_back(relative(offset));
    if (auto const verified = verifyTailBranches(functionCode, directBranches, boundLabels, _hardening);
        !verified)
        return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                .pass = "tail-branches",
                                                .codeOffset = verified.error().offset } };
    // Every LL/SC loop's exclusive pair holds its own instructions alone (Lowering.hpp's atomics section).
    // Its branches are not resolved yet: a b's target is its fixup's label.
    auto const targetOf = [&buffer, start](std::size_t at) {
        return buffer.fixupTarget(start + at).transform([start](uint64_t target) {
            return static_cast<int64_t>(target) - static_cast<int64_t>(start);
        });
    };
    if (auto const paired = verifyExclusivePairs(buffer.bytes().subspan(start), targetOf); !paired)
        return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                .pass = "exclusive-pairs",
                                                .codeOffset = paired.error().offset } };
    return {};
}

} // namespace isoline::compiler::arm64
