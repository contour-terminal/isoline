// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/Target.hpp>

#include <core/Assert.hpp>

#include <memory_resource>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/CancellationPoll.hpp>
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
        auto targets = std::pmr::vector<std::pair<uint64_t, IndirectTarget>> { &memory };
        targets.emplace_back(start, IndirectTarget::FunctionEntry);
        for (auto const block: jumpTableTargetsOf(function, memory))
        {
            auto const offset = buffer.labelOffset(blockLabels[std::to_underlying(block)]);
            Require(offset.has_value());
            targets.emplace_back(*offset, IndirectTarget::JumpTableTarget);
        }
        if (auto const verified = verifyEmittedHardening(buffer, start, targets, bound, row, memory);
            !verified)
            return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                    .pass = "landing-pads",
                                                    .codeOffset = verified.error().offset } };
        return {};
    }
} // namespace

std::expected<void, CompileError> Arm64Target::encode(machine::MachineFunction const& function,
                                                      machine::FrameLayout const& frame,
                                                      machine::ModuleLabels const& labels,
                                                      machine::CodeBuffer& buffer,
                                                      intermediate::IInterruption const& interruption) const
{
    auto poll = CancellationPoll { interruption };
    auto const cancelled = std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
    auto memory = std::pmr::unsynchronized_pool_resource { &function.memory() };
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
    // Each of the passes below walks every instruction: counted as such between them.
    auto const work = uint64_t { function.instructionCount() };
    auto const& hardening = hardeningFor(_description.abi);
    auto bodyLowering = FunctionLowering { function, frame, labels, hardening, memory };
    auto const layout = layoutBranches(function, *order, memory, &bodyLowering);
    if (!layout)
        return std::unexpected { layout.error() }; // uncovered(layout-refuses-the-selection)
    if (auto polled = poll.step(work); !polled)
        return polled;
    // The whole function sized before a byte is written: past the code limit from the buffer's start, a b or
    // bl of it could not reach the trampoline or another function.
    auto sizing = SizingAssembler {};
    std::ignore = emitFunction(function, frame, labels, hardening, *order, *layout, sizing, memory);
    auto const end = buffer.offset() + sizing.offset();
    if (end > codeLimit())
        return std::unexpected { CompileError {
            .code = CompileErrorCode::ArtifactTooLarge, .requested = end, .limit = codeLimit() } };
    if (auto polled = poll.step(work); !polled)
        return polled;
    auto blockLabels = std::pmr::vector<machine::CodeLabel> { &memory };
    blockLabels.reserve(function.blockCount());
    for ([[maybe_unused]] auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        blockLabels.push_back(buffer.createLabel());
    auto assembler = BufferAssembler { buffer, blockLabels, memory };
    auto const start = buffer.offset();
    auto const body = emitFunction(function, frame, labels, hardening, *order, *layout, assembler, memory);
    // The layout sized the function by the encoder's own expansion: the bytes must agree.
    Require(body.bytes == layout->codeBytes && buffer.offset() - start == sizing.offset());
    return verifyFunctionHardening(
        function, blockLabels, assembler.boundOffsets(), start, buffer, _hardening, memory);
}

} // namespace isoline::compiler::arm64
