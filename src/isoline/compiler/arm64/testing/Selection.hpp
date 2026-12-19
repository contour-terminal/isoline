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

#include <algorithm>
#include <cstddef>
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

#include <isoline/Features.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/BoundsMode.hpp>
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
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::compiler::arm64::testing
{

/// A compile never cancelled: what the tests allocate and encode under.
inline CompileCancellation const neverCancelled {};
/// neverCancelled, as selection, allocation and encoding ask it.
inline CancellationInterruption const neverInterrupted { neverCancelled };

/// Every CPU feature an arm64 selection row requires.
inline constexpr auto AllFeatures =
    machine::CpuFeatures {}.with(machine::CpuFeature::Cssc).with(machine::CpuFeature::Lse);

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

/// Whether a test optimizes the translated function before selection.
enum class Optimization : uint8_t
{
    None,   ///< Its translation as it is.
    Passes, ///< PassTable's passes first, verified after each: what produces guardAddress and
            ///< inBoundsAddress.
};

/// How a test selects.
/// Whether selection is told the memories' declared minimums, as a compile tells it.
enum class MemoryMinimums : uint8_t
{
    Unknown,  ///< None: a selection context that leaves them out, every check clamping its pointer.
    Declared, ///< Each memory's declared minimum (optimization::memoryMinimumBytesOf()), as a compile has.
};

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
    SpectreGuard spectre = SpectreGuard::Enabled; ///< Whether checked addresses are clamped.
    /// Whether each clamp is followed by csdb.
    SpeculationBarrier speculationBarrier = SpeculationBarrier::None;
    Optimization optimization = Optimization::None;    ///< Whether the passes run first.
    MemoryMinimums minimums = MemoryMinimums::Unknown; ///< Whether selection knows the memories' minimums.
    /// The features selection lowers (machine::SelectionContext::lowered); none for arm64's own,
    /// moduleFeatures() of it.
    std::optional<FeatureSet> lowered {};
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

/// How many functions @p module imports.
[[nodiscard]] inline uint32_t importedFunctionsOf(binary::Module const& module) noexcept
{
    return static_cast<uint32_t>(std::ranges::count_if(
        module.imports, [](binary::Import const& entry) { return entry.kind == binary::ExternKind::Func; }));
}

/// Function @p options.translation.codeIndex of the module @p bytes encode, selected for @p options.
/// @return The machine function, which passed the machine verifier; or why selection refused.
inline std::expected<std::unique_ptr<Selected>, CompileError> trySelect(std::vector<std::byte> const& bytes,
                                                                        SelectionOptions const& options = {})
{
    auto selected = std::make_unique<Selected>();
    selected->translated = translation::testing::translateOf(bytes, options.translation);
    REQUIRE(selected->translated->function.has_value());
    auto& function = *selected->translated->function;
    auto const description = descriptionOf(options.features);
    // Guard-page code where the translation relies on a layout: the passes' verifier holds the guards to it.
    auto const config =
        CompileConfig { description,
                        options.translation.mode,
                        options.spectre,
                        {},
                        options.translation.guardLayout ? BoundsMode::GuardPages : BoundsMode::Explicit,
                        options.translation.guardLayout.value_or(runtime::MemoryLayout {}),
                        ObserverPolls::Omitted,
                        compiledFeatures(),
                        options.speculationBarrier };
    auto cancellation = CompileCancellation {};
    auto const interruption = CancellationInterruption { cancellation };
    auto const& module = *selected->translated->module;
    if (options.optimization == Optimization::Passes)
    {
        auto const minimums = optimization::memoryMinimumBytesOf(module, selected->translated->memory);
        auto const pageSizes = optimization::memoryPageSizeLog2sOf(module, selected->translated->memory);
        auto passContext =
            optimization::PassContext { .module = module,
                                        .config = config,
                                        .interruption = interruption,
                                        .memory = selected->translated->memory,
                                        .verification = optimization::Verification::AfterEachPass,
                                        .codeIndex = options.translation.codeIndex,
                                        .memoryMinimumBytes = minimums,
                                        .memoryPageSizeLog2s = pageSizes };
        auto const optimized = optimization::runPasses(function, passContext, optimization::PassTable);
        REQUIRE(optimized.has_value());
    }
    if (options.frame == FrameRewrite::WithoutFrame)
        withoutFrame(function);
    if (options.rewrite)
        options.rewrite(function);
    if (options.cancellation == translation::testing::Cancellation::Cancelled)
        cancellation.cancel();
    auto const declared = optimization::memoryMinimumBytesOf(module, selected->translated->memory);
    auto const context =
        machine::SelectionContext { .config = config,
                                    .module = module,
                                    .codeIndex = options.translation.codeIndex,
                                    .importedFunctions = importedFunctionsOf(module.module()),
                                    .interruption = interruption,
                                    .memory = selected->translated->memory,
                                    .memoryMinimumBytes = options.minimums == MemoryMinimums::Declared
                                                              ? std::span<uint64_t const> { declared }
                                                              : std::span<uint64_t const> {},
                                    .lowered = options.lowered };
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

/// Function @p options.translation.codeIndex of @p builder's module selected for @p options.
/// @return The machine function, which passed the machine verifier; or why selection refused.
inline std::expected<std::unique_ptr<Selected>, CompileError> trySelect(
    translation::testing::ModuleBuilder const& builder, SelectionOptions const& options = {})
{
    return trySelect(builder.build(), options);
}

/// The module of WebAssembly text @p wat, encoded (it must compile).
[[nodiscard]] inline std::vector<std::byte> bytesOf(std::string_view wat)
{
    auto bytes = text::compileText(wat, text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// Function @p options.translation.codeIndex of the module @p bytes encode selected for @p options; it must
/// translate, select and pass the machine verifier.
inline std::unique_ptr<Selected> selectOf(std::vector<std::byte> const& bytes,
                                          SelectionOptions const& options = {})
{
    auto selected = trySelect(bytes, options);
    if (!selected)
        UNSCOPED_INFO("refused: " << describe(selected.error()));
    REQUIRE(selected.has_value());
    return std::move(*selected);
}

/// Function @p options.translation.codeIndex of @p builder's module selected for @p options, as selectOf() of
/// its bytes.
inline std::unique_ptr<Selected> selectOf(translation::testing::ModuleBuilder const& builder,
                                          SelectionOptions const& options = {})
{
    return selectOf(builder.build(), options);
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
