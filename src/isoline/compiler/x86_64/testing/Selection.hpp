// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the x86-64 selection, lowering and target suites share: a module's function translated and selected
// for a target description, verified by the machine verifier, and the names of what it selected. Test
// support, linked into no shipped binary.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/MachineVerifier.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/VectorConstantPool.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/Target.hpp>

namespace isoline::compiler::x86_64::testing
{

/// A compile never cancelled: what the shape tests encode under.
inline CompileCancellation const neverCancelled {};
/// neverCancelled, as selection, allocation and encoding ask it.
inline CancellationInterruption const neverInterrupted { neverCancelled };

/// Every CPU feature a selection row requires.
inline constexpr auto AllFeatures = machine::CpuFeatures {}
                                        .with(machine::CpuFeature::Sse41)
                                        .with(machine::CpuFeature::Popcnt)
                                        .with(machine::CpuFeature::Lzcnt)
                                        .with(machine::CpuFeature::Bmi1)
                                        .with(machine::CpuFeature::Bmi2);

/// Whether a test optimizes a function before selecting it.
enum class Optimization : uint8_t
{
    None,   ///< Its translation as it is.
    Passes, ///< PassTable's passes first, verified after each: what produces guardAddress and
            ///< inBoundsAddress.
};

/// Whether a test removes instructions before selecting, so that selection sees Removed ones.
enum class Removal : uint8_t
{
    None,       ///< Nothing removed.
    UnusedPure, ///< Every Pure instruction whose results are all unused, left in place as Removed.
};

/// Whether selection is told the memories' declared minimums, as a compile tells it.
enum class MemoryMinimums : uint8_t
{
    Declared, ///< Each memory's declared minimum (optimization::memoryMinimumBytesOf()).
    Unknown,  ///< None: a selection context that leaves them out.
};

/// How a test selects.
struct SelectionOptions
{
    Removal removal = Removal::None;                ///< Whether unused instructions are removed first.
    Optimization optimization = Optimization::None; ///< Whether the passes run first.
    machine::CpuFeatures features {};               ///< The target's features.
    std::span<SelectionRow const> table =
        SelectionTable;                           ///< The rows selected by: SelectionTable, or a test's.
    SpectreGuard spectre = SpectreGuard::Enabled; ///< The guard.
    MemoryMinimums minimums = MemoryMinimums::Declared; ///< Whether selection is told the minimums.
    machine::OperatingSystemAbi abi = machine::OperatingSystemAbi::SystemV; ///< The host ABI.
    translation::testing::Options translation {};                           ///< How the function translates.
    /// Applied to the translated function before selection: what builds IR no translation emits.
    std::function<void(intermediate::Function&)> rewrite {};
    /// The features selection lowers (machine::SelectionContext::lowered); none for x86-64's own,
    /// moduleFeatures() of it. A SIMD test names simdLowered() (SimdLowering.hpp's simdSelection()).
    std::optional<FeatureSet> lowered {};
};

/// The features whose opcode samples (translation::testing::everyCompiledOpcode()) every x86-64 test selects:
/// moduleFeatures() of x86-64, SIMD and relaxed SIMD included since x86-64 lowers every operation of theirs
/// (P5b Task 23).
[[nodiscard]] constexpr FeatureSet sampledFeatures() noexcept
{
    return moduleFeatures(machine::Architecture::X64);
}

/// The x86-64 description of @p options.
[[nodiscard]] inline machine::TargetDescription descriptionOf(SelectionOptions const& options) noexcept
{
    return machine::TargetDescription { .architecture = machine::Architecture::X64,
                                        .abi = options.abi,
                                        .features = options.features };
}

/// How many functions @p module imports.
[[nodiscard]] inline uint32_t importedFunctionsOf(binary::Module const& module) noexcept
{
    return static_cast<uint32_t>(std::ranges::count_if(
        module.imports, [](binary::Import const& entry) { return entry.kind == binary::ExternKind::Func; }));
}

/// A function translated and selected, with the arena and module it lives on.
struct Selected
{
    std::unique_ptr<translation::testing::Translated> translated; ///< The module and its IR function.
    std::optional<X64Target> target {};                           ///< The target it was selected for.
    std::optional<machine::MachineFunction> function {};          ///< The machine function.
    SelectionStatistics statistics {};                            ///< The rows it selected.
    uint32_t codeIndex = 0;                                       ///< The function's code index.
};

/// Selects function @p options.translation.codeIndex of the module @p bytes encode for @p options; the
/// function must translate, and what selection makes of it pass the machine verifier.
/// @return The selected function; or the error selection refused it with.
inline std::expected<std::unique_ptr<Selected>, CompileError> trySelectOf(
    std::vector<std::byte> const& bytes, SelectionOptions const& options = {})
{
    auto selected = std::make_unique<Selected>();
    selected->translated = translation::testing::translateOf(bytes, options.translation);
    REQUIRE(selected->translated->function.has_value());
    auto target = X64Target::create(descriptionOf(options));
    REQUIRE(target.has_value());
    selected->target.emplace(std::move(*target));
    auto const config =
        CompileConfig { descriptionOf(options),
                        options.translation.mode,
                        options.spectre,
                        {},
                        options.translation.guardLayout ? BoundsMode::GuardPages : BoundsMode::Explicit,
                        options.translation.guardLayout.value_or(runtime::MemoryLayout {}) };
    auto const cancellation = CompileCancellation {};
    auto const interruption = CancellationInterruption { cancellation };
    auto const& module = *selected->translated->module;
    auto const minimums = optimization::memoryMinimumBytesOf(module, selected->translated->memory);
    auto const context =
        machine::SelectionContext { .config = config,
                                    .module = module,
                                    .codeIndex = options.translation.codeIndex,
                                    .importedFunctions = importedFunctionsOf(module.module()),
                                    .interruption = interruption,
                                    .memory = selected->translated->memory,
                                    .memoryMinimumBytes = options.minimums == MemoryMinimums::Declared
                                                              ? std::span<uint64_t const> { minimums }
                                                              : std::span<uint64_t const> {},
                                    .lowered = options.lowered };
    if (options.optimization == Optimization::Passes)
    {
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
        auto const optimized =
            optimization::runPasses(*selected->translated->function, passContext, optimization::PassTable);
        REQUIRE(optimized.has_value());
    }
    if (options.rewrite)
        options.rewrite(*selected->translated->function);
    if (options.removal == Removal::UnusedPure)
    {
        auto& function = *selected->translated->function;
        auto uses = std::vector<uint32_t>(function.valueCount(), 0);
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            for (auto const value: function.operands(function.instruction(index).operands))
                ++uses[std::to_underlying(value)];
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            auto const& instruction = function.instruction(index);
            auto const results = function.operands(instruction.results);
            if (intermediate::effectOf(instruction.operation) == intermediate::Effect::Pure
                && !results.empty() && std::ranges::all_of(results, [&](auto value) {
                       return uses[std::to_underlying(value)] == 0;
                   }))
                function.remove(index);
        }
    }
    auto selector = Selector { options.features, selected->target->conventions(), options.table };
    auto function = selector.select(*selected->translated->function, context);
    if (!function)
        return std::unexpected { function.error() };
    auto const verified = machine::verifyMachineFunction(*function, *selected->target);
    INFO(selected->translated->text());
    REQUIRE(verified.has_value());
    selected->statistics = selector.statistics();
    selected->function.emplace(std::move(*function));
    selected->codeIndex = options.translation.codeIndex;
    return selected;
}

/// Selects function @p options.translation.codeIndex of the module @p bytes encode for @p options; the
/// function must translate, select and pass the machine verifier.
inline std::unique_ptr<Selected> selectOf(std::vector<std::byte> const& bytes,
                                          SelectionOptions const& options = {})
{
    auto selected = trySelectOf(bytes, options);
    if (!selected)
        UNSCOPED_INFO("refused: " << describe(selected.error()));
    REQUIRE(selected.has_value());
    return std::move(*selected);
}

/// Selects function @p options.translation.codeIndex of @p builder's module for @p options, as selectOf() of
/// its bytes.
inline std::unique_ptr<Selected> selectOf(translation::testing::ModuleBuilder const& builder,
                                          SelectionOptions const& options = {})
{
    return selectOf(builder.build(), options);
}

/// What encodingOf() encoded: the rows in order, each with its offset, the fault sites recorded, the bytes,
/// the frame descriptions with their records (the last range still open: its functionBytes 0), and the
/// frame the allocator laid out, which they describe.
struct Encoding
{
    std::pmr::vector<TraceEntry> trace;
    std::vector<FaultSite> faultSites;
    std::vector<uint8_t> bytes;
    std::vector<FrameDescription> frames;
    std::vector<UnwindRecord> unwindRecords;
    machine::FrameLayout frame;
    std::vector<machine::ReturnAddress> returnAddresses; ///< The safepoints' calls' (P5b Decision D16).
};

/// @p selected's function allocated, encoded and resolved, two functions and the trap exit bound as labels,
/// its vector constants' pool after it.
/// @return The rows it encoded to, in order, and its fault sites.
[[nodiscard]] inline Encoding encodingOf(Selected& selected)
{
    auto& memory = selected.translated->memory;
    auto& function = *selected.function;
    auto const allocator = registerallocation::LinearScanAllocator { CompileLimits {} };
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    auto const frame = allocator.allocate(function,
                                          *selected.target,
                                          selected.translated->module->frameCost(selected.codeIndex),
                                          neverInterrupted,
                                          *allocationArena);
    REQUIRE(frame.has_value());
    auto buffer = machine::CodeBuffer { memory };
    auto const functions = std::vector<machine::CodeLabel> { buffer.createLabel(), buffer.createLabel() };
    // The module's vector constants (P5b Decision D11), emitted after the function as the Compiler does.
    auto constants = machine::VectorConstantPool { buffer, memory };
    auto const labels = machine::ModuleLabels { .functions = functions,
                                                .trapExit = buffer.createLabel(),
                                                .vectorConstants = &constants };
    auto trace = std::pmr::vector<TraceEntry> { &memory };
    auto const encoded = encodeFunction(function,
                                        *frame,
                                        selected.target->conventions(),
                                        vectorEncodingFor(selected.target->description().features),
                                        labels,
                                        buffer,
                                        neverInterrupted,
                                        &trace,
                                        memory);
    REQUIRE(encoded.has_value());
    constants.emit();
    for (auto const label: functions)
        buffer.bind(label);
    buffer.bind(labels.trapExit);
    REQUIRE(buffer.resolve().has_value());
    return Encoding { .trace = std::move(trace),
                      .faultSites =
                          std::vector<FaultSite>(buffer.faultSites().begin(), buffer.faultSites().end()),
                      .bytes = std::vector<uint8_t>(buffer.bytes().begin(), buffer.bytes().end()),
                      .frames = std::vector<FrameDescription>(buffer.frames().begin(), buffer.frames().end()),
                      .unwindRecords = std::vector<UnwindRecord>(buffer.unwindRecords().begin(),
                                                                 buffer.unwindRecords().end()),
                      .frame = *frame,
                      .returnAddresses = std::vector<machine::ReturnAddress>(
                          buffer.returnAddresses().begin(), buffer.returnAddresses().end()) };
}

/// @p selected's function allocated, encoded and resolved (encodingOf()).
/// @return The rows it encoded to, in order.
[[nodiscard]] inline std::pmr::vector<TraceEntry> encodedOf(Selected& selected)
{
    return encodingOf(selected).trace;
}

/// The name of machine opcode @p opcode: its encoding row's, or its pseudo-instruction's.
[[nodiscard]] inline std::string_view opcodeName(uint16_t opcode) noexcept
{
    if (auto const mnemonic = mnemonicOf(opcode))
        return encodingRow(*mnemonic).name;
    return nameOf(*pseudoOf(opcode));
}

/// The names of @p block's instructions, in order; every block's, in block order, without @p block.
[[nodiscard]] inline std::vector<std::string_view> namesOf(
    machine::MachineFunction const& function, std::optional<machine::BlockId> block = std::nullopt)
{
    auto names = std::vector<std::string_view> {};
    auto const visit = [&](machine::BlockId visited) {
        for (auto const index: function.instructions(visited))
            names.push_back(opcodeName(function.instruction(index).opcode));
    };
    if (block)
        visit(*block);
    else
        for (auto const index: std::views::iota(uint32_t { 0 }, function.blockCount()))
            visit(machine::BlockId { index });
    return names;
}

/// The name of a traced row: its form's, and for a jcc, cmovcc or setcc the condition after a dot ("Jcc.ne").
[[nodiscard]] inline std::string_view traceName(TraceEntry const& entry) noexcept
{
    static constexpr auto Jcc = std::to_array<std::string_view>({ "Jcc.o",
                                                                  "Jcc.no",
                                                                  "Jcc.b",
                                                                  "Jcc.ae",
                                                                  "Jcc.e",
                                                                  "Jcc.ne",
                                                                  "Jcc.be",
                                                                  "Jcc.a",
                                                                  "Jcc.s",
                                                                  "Jcc.ns",
                                                                  "Jcc.p",
                                                                  "Jcc.np",
                                                                  "Jcc.l",
                                                                  "Jcc.ge",
                                                                  "Jcc.le",
                                                                  "Jcc.g" });
    static constexpr auto Cmov64 = std::to_array<std::string_view>({ "Cmovcc64RR.o",
                                                                     "Cmovcc64RR.no",
                                                                     "Cmovcc64RR.b",
                                                                     "Cmovcc64RR.ae",
                                                                     "Cmovcc64RR.e",
                                                                     "Cmovcc64RR.ne",
                                                                     "Cmovcc64RR.be",
                                                                     "Cmovcc64RR.a",
                                                                     "Cmovcc64RR.s",
                                                                     "Cmovcc64RR.ns",
                                                                     "Cmovcc64RR.p",
                                                                     "Cmovcc64RR.np",
                                                                     "Cmovcc64RR.l",
                                                                     "Cmovcc64RR.ge",
                                                                     "Cmovcc64RR.le",
                                                                     "Cmovcc64RR.g" });
    static constexpr auto Cmov64M = std::to_array<std::string_view>({ "Cmovcc64RM.o",
                                                                      "Cmovcc64RM.no",
                                                                      "Cmovcc64RM.b",
                                                                      "Cmovcc64RM.ae",
                                                                      "Cmovcc64RM.e",
                                                                      "Cmovcc64RM.ne",
                                                                      "Cmovcc64RM.be",
                                                                      "Cmovcc64RM.a",
                                                                      "Cmovcc64RM.s",
                                                                      "Cmovcc64RM.ns",
                                                                      "Cmovcc64RM.p",
                                                                      "Cmovcc64RM.np",
                                                                      "Cmovcc64RM.l",
                                                                      "Cmovcc64RM.ge",
                                                                      "Cmovcc64RM.le",
                                                                      "Cmovcc64RM.g" });
    static constexpr auto Cmov32 = std::to_array<std::string_view>({ "Cmovcc32RR.o",
                                                                     "Cmovcc32RR.no",
                                                                     "Cmovcc32RR.b",
                                                                     "Cmovcc32RR.ae",
                                                                     "Cmovcc32RR.e",
                                                                     "Cmovcc32RR.ne",
                                                                     "Cmovcc32RR.be",
                                                                     "Cmovcc32RR.a",
                                                                     "Cmovcc32RR.s",
                                                                     "Cmovcc32RR.ns",
                                                                     "Cmovcc32RR.p",
                                                                     "Cmovcc32RR.np",
                                                                     "Cmovcc32RR.l",
                                                                     "Cmovcc32RR.ge",
                                                                     "Cmovcc32RR.le",
                                                                     "Cmovcc32RR.g" });
    static constexpr auto Setcc = std::to_array<std::string_view>({ "Setcc8R.o",
                                                                    "Setcc8R.no",
                                                                    "Setcc8R.b",
                                                                    "Setcc8R.ae",
                                                                    "Setcc8R.e",
                                                                    "Setcc8R.ne",
                                                                    "Setcc8R.be",
                                                                    "Setcc8R.a",
                                                                    "Setcc8R.s",
                                                                    "Setcc8R.ns",
                                                                    "Setcc8R.p",
                                                                    "Setcc8R.np",
                                                                    "Setcc8R.l",
                                                                    "Setcc8R.ge",
                                                                    "Setcc8R.le",
                                                                    "Setcc8R.g" });
    if (!entry.condition)
        return encodingRow(entry.mnemonic).name;
    auto const index = static_cast<std::size_t>(*entry.condition);
    switch (entry.mnemonic)
    {
        case Mnemonic::Jcc: return Jcc[index];
        case Mnemonic::Cmovcc64RR: return Cmov64[index];
        case Mnemonic::Cmovcc64RM: return Cmov64M[index];
        case Mnemonic::Cmovcc32RR: return Cmov32[index];
        default: return Setcc[index];
    }
}

/// The names of the rows of @p trace, in order.
[[nodiscard]] inline std::vector<std::string_view> namesOf(std::span<TraceEntry const> trace)
{
    auto names = std::vector<std::string_view> {};
    for (auto const& entry: trace)
        names.push_back(traceName(entry));
    return names;
}

/// Where @p needle occurs in @p names as a contiguous run; none when it does not.
[[nodiscard]] inline std::optional<std::size_t> findRun(std::span<std::string_view const> names,
                                                        std::span<std::string_view const> needle)
{
    auto const found = std::ranges::search(names, needle);
    if (found.empty())
        return std::nullopt;
    return static_cast<std::size_t>(found.begin() - names.begin());
}

/// @p names joined by spaces, for a failure's message.
[[nodiscard]] inline std::string joined(std::span<std::string_view const> names)
{
    auto text = std::string {};
    for (auto const name: names)
    {
        if (!text.empty())
            text += ' ';
        text += name;
    }
    return text;
}

} // namespace isoline::compiler::x86_64::testing
