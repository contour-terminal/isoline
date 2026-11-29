// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the arm64 selection suites share: a module's function translated and selected for arm64, verified by
// the machine verifier against arm64's operand constraints (constraintsOf(), Instructions.hpp), and the names
// of what it selected. Test support, linked into no shipped binary.
//
// A translated function polls, charges its frame and returns; withoutFrame() takes those out for the suites
// that pin what an operation's own rows emit: the poll and the charges Removed, every return a jump to a
// block that jumps to itself.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/MachineVerifier.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>

namespace isoline::compiler::arm64::testing
{

/// A compile never cancelled: what the tests allocate and encode under.
inline CompileCancellation const neverCancelled {};
/// neverCancelled, as selection, allocation and encoding ask it.
inline CancellationInterruption const neverInterrupted { neverCancelled };

/// Every CPU feature an arm64 selection row requires.
inline constexpr auto AllFeatures = machine::CpuFeatures {}.with(machine::CpuFeature::Cssc);

/// The arm64 target of @p description, for the verifier and the register allocator (Require: it serves it).
[[nodiscard]] inline Arm64Target targetOf(machine::TargetDescription description)
{
    auto target = Arm64Target::create(description);
    REQUIRE(target.has_value());
    return *target;
}

/// What a test applies to a translated function before selection.
enum class FrameRewrite : uint8_t
{
    WithoutFrame, ///< withoutFrame(): the operations alone.
    None,         ///< The translation as it is: its frame, polls and returns included.
};

/// How a test selects.
struct SelectionOptions
{
    machine::CpuFeatures features {};                ///< The target's features.
    FrameRewrite frame = FrameRewrite::WithoutFrame; ///< Whether the frame's operations go first.
    translation::testing::Options translation {};    ///< How the function translates.
    /// Whether selection's compile is cancelled before it starts.
    translation::testing::Cancellation cancellation = translation::testing::Cancellation::Running;
    std::function<void(intermediate::Function&)> rewrite {}; ///< Applied last: IR no translation emits.
    /// The rows selected by: SelectionTable, or one of its shape the test owns (and keeps alive).
    std::span<SelectionRow const> table = SelectionTable;
};

/// @p function without its frame's operations: its FunctionEntry poll, its step countdown's load and store
/// and its frame charges Removed, and every return a jump to a new block that jumps to itself.
inline void withoutFrame(intermediate::Function& function)
{
    auto builder = intermediate::Builder { function };
    auto const sink = builder.createBlock();
    builder.switchTo(sink);
    builder.jump(sink, {});
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
    {
        auto& instruction = function.instruction(index);
        switch (instruction.operation)
        {
            case intermediate::Operation::PollStored:
            case intermediate::Operation::LoadContext:
            case intermediate::Operation::StoreContext:
            case intermediate::Operation::EnterFrame:
            case intermediate::Operation::LeaveFrame: function.remove(index); break;
            case intermediate::Operation::Return:
                instruction.operation = intermediate::Operation::Jump;
                builder.replaceOperands(index, {});
                builder.replaceImmediates(
                    index, std::array { uint64_t { std::to_underlying(sink) }, uint64_t { 0 } });
                break;
            default: break;
        }
    }
}

/// A function translated and selected, with the arena and module it lives on.
struct Selected
{
    std::unique_ptr<translation::testing::Translated> translated; ///< The module and its IR function.
    std::optional<machine::MachineFunction> function {};          ///< The machine function.
    SelectionStatistics statistics {};                            ///< The rows it selected.
};

/// The arm64 description of @p features: Linux's ABI.
[[nodiscard]] inline machine::TargetDescription descriptionOf(machine::CpuFeatures features) noexcept
{
    return machine::TargetDescription { .architecture = machine::Architecture::Arm64,
                                        .abi = machine::OperatingSystemAbi::SystemV,
                                        .features = features };
}

/// Function @p options.translation.codeIndex of @p builder's module selected for @p options.
/// @return The machine function, which passed the machine verifier; or why selection refused.
inline std::expected<std::unique_ptr<Selected>, CompileError> trySelect(
    translation::testing::ModuleBuilder const& builder, SelectionOptions const& options = {})
{
    auto selected = std::make_unique<Selected>();
    selected->translated = translation::testing::translateOf(builder, options.translation);
    REQUIRE(selected->translated->function.has_value());
    auto& function = *selected->translated->function;
    if (options.frame == FrameRewrite::WithoutFrame)
        withoutFrame(function);
    if (options.rewrite)
        options.rewrite(function);
    auto const description = descriptionOf(options.features);
    auto const config = CompileConfig { description, options.translation.mode, SpectreGuard::Enabled };
    auto cancellation = CompileCancellation {};
    if (options.cancellation == translation::testing::Cancellation::Cancelled)
        cancellation.cancel();
    auto const interruption = CancellationInterruption { cancellation };
    auto const& module = *selected->translated->module;
    auto const context = machine::SelectionContext { .config = config,
                                                     .module = module,
                                                     .codeIndex = options.translation.codeIndex,
                                                     .importedFunctions = 0,
                                                     .interruption = interruption,
                                                     .memory = selected->translated->memory };
    auto selector =
        Selector { options.features, arm64::conventionRow(machine::Convention::WasmInternal), options.table };
    auto machineFunction = selector.select(function, context);
    if (!machineFunction)
        return std::unexpected { machineFunction.error() };
    auto const target = targetOf(description);
    auto const verified = machine::verifyMachineFunction(*machineFunction, target);
    INFO(selected->translated->text());
    REQUIRE(verified.has_value());
    selected->statistics = selector.statistics();
    selected->function.emplace(std::move(*machineFunction));
    return selected;
}

/// Function @p options.translation.codeIndex of @p builder's module selected for @p options; it must
/// translate, select and pass the machine verifier.
inline std::unique_ptr<Selected> selectOf(translation::testing::ModuleBuilder const& builder,
                                          SelectionOptions const& options = {})
{
    auto selected = trySelect(builder, options);
    if (!selected)
        UNSCOPED_INFO("refused: " << describe(selected.error()));
    REQUIRE(selected.has_value());
    return std::move(*selected);
}

/// One selected instruction: its opcode's name and its operands.
struct SelectedInstruction
{
    std::string_view name;                             ///< Its opcode's name (opcodeName()).
    std::span<machine::MachineOperand const> operands; ///< Its operands.
};

/// Every instruction of @p function, block by block in block order.
[[nodiscard]] inline std::vector<SelectedInstruction> instructionsOf(machine::MachineFunction const& function)
{
    auto instructions = std::vector<SelectedInstruction> {};
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.instructions(machine::BlockId { block }))
            instructions.push_back(
                SelectedInstruction { .name = opcodeName(function.instruction(index).opcode),
                                      .operands = function.operands(index) });
    return instructions;
}

/// The names of every instruction of @p function, block by block in block order.
[[nodiscard]] inline std::vector<std::string_view> namesOf(machine::MachineFunction const& function)
{
    auto names = std::vector<std::string_view> {};
    for (auto const& instruction: instructionsOf(function))
        names.push_back(instruction.name);
    return names;
}

} // namespace isoline::compiler::arm64::testing
