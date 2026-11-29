// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the arm64 selection suites share: a module's function translated and selected for arm64, verified by
// the machine verifier against arm64's operand constraints (constraintsOf(), Instructions.hpp), and the names
// of what it selected. Test support, linked into no shipped binary.
//
// Until Task 9 brings Arm64Target, SelectionTarget stands in for it where the machine layer asks: the
// register files, the conventions, the frame rule and the constraints are arm64's rows; it encodes nothing.
// And since a translated function polls, charges its frame and returns, which are Task 9's rows
// (PendingSelection.def), withoutFrame() turns those into what Task 8 selects: the poll and the charges
// Removed, every return a jump to a block that jumps to itself.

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

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/MachineVerifier.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>

namespace isoline::compiler::arm64::testing
{

/// Every CPU feature an arm64 selection row requires.
inline constexpr auto AllFeatures = machine::CpuFeatures {}.with(machine::CpuFeature::Cssc);

/// arm64's rows behind the machine layer's target seam, for the verifier and the register allocator: what
/// Arm64Target (Task 9) will answer, without its encoder, trampoline or adapters.
class SelectionTarget final: public machine::ITarget
{
  public:
    /// A target for @p description (Linux arm64 by default).
    explicit SelectionTarget(machine::TargetDescription description) noexcept: _description { description } {}

    [[nodiscard]] machine::TargetDescription const& description() const noexcept override
    {
        return _description;
    }

    [[nodiscard]] machine::FrameRule frameRule() const noexcept override { return FrameRuleRow; }

    [[nodiscard]] machine::StackRule stackRule() const noexcept override { return StackRuleRow; }

    [[nodiscard]] uint64_t codeLimit() const noexcept override { return uint64_t { 128 } << 20; }

    [[nodiscard]] machine::ConventionRow const& conventionRow(machine::Convention convention) const override
    {
        return arm64::conventionRow(convention);
    }

    [[nodiscard]] std::span<machine::PhysicalRegister const> allocatable(
        machine::RegisterClass registerClass) const noexcept override
    {
        if (registerClass == machine::RegisterClass::Float)
            return AllocatableFloat;
        return AllocatableGeneral;
    }

    [[nodiscard]] std::span<machine::OperandConstraint const> constraints(
        uint16_t machineOpcode) const override
    {
        return constraintsOf(machineOpcode);
    }

    [[nodiscard]] std::expected<machine::MachineFunction, CompileError> select(
        intermediate::Function const& function, machine::SelectionContext const& context) const override
    {
        auto selector = Selector { _description.features,
                                   arm64::conventionRow(machine::Convention::WasmInternal),
                                   SelectionTable };
        return selector.select(function, context);
    }

    [[nodiscard]] std::expected<void, CompileError> encode(machine::MachineFunction const& /*function*/,
                                                           machine::FrameLayout const& /*frame*/,
                                                           machine::ModuleLabels const& /*labels*/,
                                                           machine::CodeBuffer& /*buffer*/) const override
    {
        return std::unexpected { CompileError { .code = CompileErrorCode::UnsupportedTarget } };
    }

    void emitEntryAdapter(binary::FuncType const& /*type*/, machine::CodeBuffer& /*buffer*/) const override {}

    [[nodiscard]] uint64_t entryAdapterAreaBytes(binary::FuncType const& /*type*/) const override
    {
        return 0;
    }

    void emitEntryTrampoline(machine::CodeBuffer& /*buffer*/, machine::CodeLabel /*trapExit*/) const override
    {
    }

  private:
    machine::TargetDescription _description;
};

/// What a test applies to a translated function before selection.
enum class FrameRewrite : uint8_t
{
    WithoutFrame, ///< withoutFrame(): what Task 8 selects.
    None,         ///< The translation as it is: Task 9's operations included.
};

/// How a test selects.
struct SelectionOptions
{
    machine::CpuFeatures features {};                ///< The target's features.
    FrameRewrite frame = FrameRewrite::WithoutFrame; ///< Whether Task 9's operations go first.
    translation::testing::Options translation {};    ///< How the function translates.
    /// Whether selection's compile is cancelled before it starts.
    translation::testing::Cancellation cancellation = translation::testing::Cancellation::Running;
    std::function<void(intermediate::Function&)> rewrite {}; ///< Applied last: IR no translation emits.
    /// The rows selected by: SelectionTable, or one of its shape the test owns (and keeps alive).
    std::span<SelectionRow const> table = SelectionTable;
};

/// @p function without the operations Task 9 selects: its FunctionEntry poll, its step countdown's load and
/// store and its frame charges Removed, and every return a jump to a new block that jumps to itself.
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
    auto const& module = *selected->translated->module;
    auto const context = machine::SelectionContext { .config = config,
                                                     .module = module,
                                                     .codeIndex = options.translation.codeIndex,
                                                     .importedFunctions = 0,
                                                     .cancellation = cancellation,
                                                     .memory = selected->translated->memory };
    auto selector =
        Selector { options.features, arm64::conventionRow(machine::Convention::WasmInternal), options.table };
    auto machineFunction = selector.select(function, context);
    if (!machineFunction)
        return std::unexpected { machineFunction.error() };
    auto const target = SelectionTarget { description };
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
