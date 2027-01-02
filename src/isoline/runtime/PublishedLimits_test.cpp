// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <initializer_list>
#include <istream>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/arm64/BranchLayout.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/PlatformCodeMemory.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/platform/ChainAction.hpp>
#include <isoline/platform/FaultCodes.hpp>
#include <isoline/platform/PlatformTable.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

using isoline::runtime::LimitTable;
using isoline::runtime::PollSiteTable;
using isoline::runtime::StepChargeTable;
using isoline::runtime::StoreLimits;

namespace
{

/// The embedding guide, whose generated blocks the tables must match.
constexpr auto EmbeddingGuide = std::string_view { ISOLINE_SOURCE_DIR "/docs/embedding.md" };

/// The interpreter's guide, whose bounds block the interpreter's constants must match.
constexpr auto InterpreterGuide = std::string_view { ISOLINE_SOURCE_DIR "/docs/interpreter.md" };

/// The compiler's guide, whose generated block the compiler's published constants must match.
constexpr auto CompilerGuide = std::string_view { ISOLINE_SOURCE_DIR "/docs/compiler.md" };

/// The platform guide, whose generated blocks the platform, sealing, layout and fault tables must match.
constexpr auto PlatformGuide = std::string_view { ISOLINE_SOURCE_DIR "/docs/platform.md" };

/// The lines of @p stream, read line by line: slurped through an istreambuf_iterator instead, GCC 14's
/// release build reports a potential null dereference of the stream buffer.
/// @return Each line, without its line feed, or its carriage return where a checkout gave it one.
std::vector<std::string> linesOf(std::istream& stream)
{
    auto lines = std::vector<std::string> {};
    auto line = std::string {};
    while (std::getline(stream, line))
    {
        if (line.ends_with('\r'))
            line.pop_back();
        lines.push_back(line);
    }
    return lines;
}

/// The lines between `<!-- name:begin -->` and `<!-- name:end -->` of @p lines.
/// @return Them; nothing unless both markers stand on lines of their own, once each, in that order.
std::optional<std::vector<std::string>> blockOf(std::vector<std::string> const& lines, std::string_view name)
{
    auto const begin = std::format("<!-- {}:begin -->", name);
    auto const end = std::format("<!-- {}:end -->", name);
    auto const first = std::ranges::find(lines, begin);
    auto const last = std::ranges::find(lines, end);
    if (first == lines.end() || last == lines.end() || last < first || std::ranges::count(lines, begin) != 1
        || std::ranges::count(lines, end) != 1)
        return std::nullopt;
    return std::vector<std::string>(std::next(first), last);
}

/// A limit's default as the guide reads it: the number and unit, or "unlimited" for the 2^64 - 1
/// that means no limit (StoreLimits::maxSteps).
std::string defaultOf(uint64_t value, std::string_view unit)
{
    if (value == std::numeric_limits<uint64_t>::max())
        return "unlimited";
    return std::format("{} {}", value, unit);
}

/// The limits block: one line per LimitTable row, with its default from StoreLimits {}.
std::vector<std::string> limitLines()
{
    auto lines = std::vector<std::string> {};
    auto const defaults = StoreLimits {};
    for (auto const& row: LimitTable)
        lines.push_back(
            std::format("- `{}` ({}): {}", row.field, row.name, defaultOf(row.value(defaults), row.unit)));
    return lines;
}

/// The poll-sites block: one line per PollSiteTable row, with what a poll there charges.
std::vector<std::string> pollSiteLines()
{
    auto lines = std::vector<std::string> {};
    for (auto const& row: PollSiteTable)
        lines.push_back(std::format("- **{}** ({}): {}.",
                                    row.name,
                                    StepChargeTable[static_cast<std::size_t>(row.charge)].name,
                                    row.rule));
    return lines;
}

/// The compile-limits block: one line per api::CompileLimitTable row, with its unit.
std::vector<std::string> compileLimitLines()
{
    auto lines = std::vector<std::string> {};
    for (auto const& row: isoline::api::CompileLimitTable)
        lines.push_back(std::format("- **{}** ({}): {}.", row.name, row.unit, row.rule));
    return lines;
}

/// The native-stack block: the compiled engine's x86-64 frame rule, the published reserves, and the stack
/// requiredNativeStack() asks of the default limits.
std::vector<std::string> nativeStackLines()
{
    struct ArchitectureRule
    {
        std::string_view architecture;
        isoline::compiler::machine::FrameRule rule;
    };
    constexpr auto Rules = std::to_array<ArchitectureRule>({
        { .architecture = "x86-64", .rule = isoline::compiler::x86_64::X64FrameRule },
        { .architecture = "arm64", .rule = isoline::compiler::arm64::FrameRuleRow },
    });
    auto lines = std::vector<std::string> {};
    for (auto const& [architecture, rule]: Rules)
        lines.push_back(std::format("- `bytesPerStackValue` ({}): {} bytes per Wasm stack value",
                                    architecture,
                                    rule.bytesPerStackValue));
    for (auto const& [architecture, rule]: Rules)
        lines.push_back(std::format("- `bytesPerWideStackValue` ({}): {} bytes per Wasm stack value",
                                    architecture,
                                    rule.bytesPerWideStackValue));
    for (auto const& [architecture, rule]: Rules)
        lines.push_back(
            std::format("- `frameOverhead` ({}): {} bytes per call", architecture, rule.frameOverhead));
    lines.insert(lines.end(),
                 {
                     std::format("- `StubReserve`: {} bytes", isoline::execution::StubReserve),
                     std::format("- `NestedInvocationBytes`: {} bytes per nested invocation",
                                 isoline::execution::NestedInvocationBytes),
                     std::format("- `EntryOverheadBytes`: {} bytes", isoline::execution::EntryOverheadBytes),
                 });
    for (auto const& [architecture, rule]: Rules)
        lines.push_back(std::format("- `requiredNativeStack()` of the default limits ({}): {} bytes",
                                    architecture,
                                    isoline::execution::requiredNativeStack(
                                        rule, StoreLimits {}, isoline::compiler::machine::WideValues::No)));
    for (auto const& [architecture, rule]: Rules)
        lines.push_back(std::format("- `requiredNativeStack()` of the default limits, wide ({}): {} bytes",
                                    architecture,
                                    isoline::execution::requiredNativeStack(
                                        rule, StoreLimits {}, isoline::compiler::machine::WideValues::Yes)));
    return lines;
}

/// One published bound of the interpreter: its name, its value and its unit.
struct InterpreterBound
{
    std::string_view name; ///< The constant, as the code spells it.
    uint64_t value;        ///< Its value.
    std::string_view unit; ///< What it counts.
};

/// The interpreter's published bounds, in the order docs/interpreter.md lists them.
constexpr auto InterpreterBounds = std::to_array<InterpreterBound>({
    { "interpreter::MaxWordsPerBodyUnit",
      isoline::interpreter::MaxWordsPerBodyUnit,
      "code words per body unit" },
    { "interpreter::MaxWordsPerDebugBodyUnit",
      isoline::interpreter::MaxWordsPerDebugBodyUnit,
      "code words per body unit of debug code" },
    { "interpreter::FunctionOverheadWords",
      isoline::interpreter::FunctionOverheadWords,
      "code words per function" },
    { "interpreter::BranchTableEntryWords",
      isoline::interpreter::BranchTableEntryWords,
      "code words per br_table label" },
    { "interpreter::WorkPerBodyUnit",
      isoline::interpreter::WorkPerBodyUnit,
      "stack entries of work per body unit" },
    { "interpreter::WorkPerDebugBodyUnit",
      isoline::interpreter::WorkPerDebugBodyUnit,
      "stack entries of work per body unit of debug code" },
    { "interpreter::FirstChunkSlots", isoline::interpreter::FirstChunkSlots, "slots" },
    { "interpreter::MaximumGrownChunkSlots", isoline::interpreter::MaximumGrownChunkSlots, "slots" },
    { "interpreter::SlotBytesPerValue", isoline::interpreter::SlotBytesPerValue, "bytes per stack value" },
    { "interpreter::FrameBlockRecords", isoline::interpreter::FrameBlockRecords, "records" },
    { "interpreter::FrameRecordBytes", isoline::interpreter::FrameRecordBytes, "bytes per active frame" },
    { "api::LoadLimits::maxCompileBytes", isoline::api::LoadLimits {}.maxCompileBytes, "bytes by default" },
});

/// The interpreter's bounds block: one line per InterpreterBounds row.
std::vector<std::string> interpreterBoundLines()
{
    auto lines = std::vector<std::string> {};
    for (auto const& row: InterpreterBounds)
        lines.push_back(std::format("- `{}`: {} {}", row.name, row.value, row.unit));
    return lines;
}

/// One published constant of the compiler: its name, its value and its unit, and what it bounds.
struct CompilerConstant
{
    std::string name;
    uint64_t value;
    std::string_view unit;
    std::string rule;
};

/// The compiler-constants block: one line per published constant of the compiler, with its value.
std::vector<std::string> compilerConstantLines()
{
    auto const limits = isoline::compiler::CompileLimits {};
    auto constants = std::vector<CompilerConstant> {};
    for (auto const& row: isoline::compiler::CompileWeights)
        for (auto const [column, architecture]:
             core::views::enumerate(isoline::compiler::CompileArchitectureNames))
            constants.push_back(CompilerConstant {
                .name = std::format("CompileWeights {} ({})", row.name, architecture),
                .value = row.bytesPerUnit[static_cast<std::size_t>(column)],
                .unit = "bytes per unit",
                .rule = std::format("the compile memory a unit of the class reserves, measured on {}",
                                    row.measuredBy) });
    for (auto const& row: isoline::compiler::CompileWeightsWithFeature)
        constants.push_back(CompilerConstant {
            .name = std::format(
                "CompileWeightsWithFeature {} ({}, {})",
                isoline::compiler::CompileWeights[static_cast<std::size_t>(row.weightClass)].name,
                isoline::compiler::CompileArchitectureNames[static_cast<std::size_t>(row.architecture)],
                row.featuresName),
            .value = row.bytesPerUnit,
            .unit = "bytes per unit",
            .rule = std::format("the compile memory a unit of the class reserves on a target with the tier's "
                                "features, measured on {}",
                                row.measuredBy) });
    for (auto const [column, architecture]:
         core::views::enumerate(isoline::compiler::CompileArchitectureNames))
        constants.push_back(CompilerConstant {
            .name = std::format("CompileFunctionOverheadBytes ({})", architecture),
            .value = isoline::compiler::CompileFunctionOverheadBytes[static_cast<std::size_t>(column)],
            .unit = "bytes",
            .rule = "what every function reserves besides, however small its body" });
    constants.insert(
        constants.end(),
        {
            { .name = "CompileLiveInEntryBytes",
              .value = isoline::compiler::CompileLiveInEntryBytes,
              .unit = "bytes per live-in entry",
              .rule =
                  "what each value live into a block reserves past its function's bound, as liveness finds "
                  "it" },
            { .name = "artifactBytesFloor",
              .value = limits.artifactBytesFloor,
              .unit = "bytes",
              .rule = "the code cap of the smallest function, its entry adapter included" },
            { .name = "artifactBytesCeiling",
              .value = limits.artifactBytesCeiling,
              .unit = "bytes",
              .rule = "the hard ceiling on a function's code cap, whatever its shape derives" },
        });
    for (auto const& row: isoline::compiler::ArtifactExpansionTable)
        for (auto const& [term, value, unit]:
             { std::tuple { "bytesPerUnit", uint64_t { row.bytesPerUnit }, "bytes per body unit" },
               std::tuple { "bytesPerLocal",
                            uint64_t { row.bytesPerLocal },
                            "bytes per parameter, result or local" } })
            constants.push_back(
                CompilerConstant { .name = std::format("ArtifactExpansionTable {} {}", row.name, term),
                                   .value = value,
                                   .unit = unit,
                                   .rule = "a function's code cap past the floor, per its shape" });
    auto lines = std::vector<std::string> {};
    for (auto const& constant: constants)
        lines.push_back(
            std::format("- `{}`: {} {}, {}.", constant.name, constant.value, constant.unit, constant.rule));
    return lines;
}

/// One published cap of CompileLimits, or one of the artifact cap's per-record allowances: its name as the
/// code spells it, its default, its unit, and the refusal past it (P5b Decision D22 for the exception rows).
struct CompileCap
{
    std::string_view name;                                      ///< The member or constant.
    uint64_t (*value)(isoline::compiler::CompileLimits const&); ///< Its default.
    std::string_view unit;                                      ///< What it counts.
    std::string_view rule;                                      ///< What it bounds, and the refusal.
};

/// Every cap of CompileLimits {} and the artifact cap's per-record allowances, in the order the compiler's
/// guide lists them (its compiler-caps block): one row each, so that a new cap is a row here and a line
/// there.
constexpr auto CompileCaps = std::to_array<CompileCap>({
    { .name = "maxFunctionBodyUnits",
      .value = [](isoline::compiler::CompileLimits const& limits) { return limits.maxFunctionBodyUnits; },
      .unit = "body units per function",
      .rule = "refused FunctionTooLarge" },
    { .name = "maxFunctionInstructions",
      .value = [](isoline::compiler::CompileLimits const& limits) { return limits.maxFunctionInstructions; },
      .unit = "IR instructions per function",
      .rule = "refused TooManyInstructions" },
    { .name = "maxBlockParameters",
      .value =
          [](isoline::compiler::CompileLimits const& limits) {
              return uint64_t { limits.maxBlockParameters };
          },
      .unit = "parameters per block",
      .rule = "refused TooManyBlockParameters" },
    { .name = "maxTotalBlockParameters",
      .value = [](isoline::compiler::CompileLimits const& limits) { return limits.maxTotalBlockParameters; },
      .unit = "loop-header parameters per function",
      .rule = "refused TooManyBlockParameters" },
    { .name = "maxBranchArguments",
      .value = [](isoline::compiler::CompileLimits const& limits) { return limits.maxBranchArguments; },
      .unit = "branch arguments per function",
      .rule = "refused TooManyBranchArguments" },
    { .name = "maxPoolEntries",
      .value = [](isoline::compiler::CompileLimits const& limits) { return limits.maxPoolEntries; },
      .unit = "entries per pool",
      .rule = "refused PoolTooLarge" },
    { .name = "maxLiveInEntries",
      .value = [](isoline::compiler::CompileLimits const& limits) { return limits.maxLiveInEntries; },
      .unit = "live-in entries per function",
      .rule = "refused LiveSetTooLarge" },
    { .name = "artifactBytesPerMemoryAccess",
      .value =
          [](isoline::compiler::CompileLimits const& limits) {
              return uint64_t { limits.artifactBytesPerMemoryAccess };
          },
      .unit = "bytes per memory access",
      .rule = "what a function's code cap grows by per guest memory access, a fault site's record" },
    { .name = "maxExceptionEdges",
      .value = [](isoline::compiler::CompileLimits const& limits) { return limits.maxExceptionEdges; },
      .unit = "exception edges per function",
      .rule = "refused TooManyExceptionEdges" },
    { .name = "maxStackMapSlots",
      .value = [](isoline::compiler::CompileLimits const& limits) { return limits.maxStackMapSlots; },
      .unit = "stack-map slots per function",
      .rule = "refused TooManyStackMapSlots" },
    { .name = "maxRootCells",
      .value =
          [](isoline::compiler::CompileLimits const& limits) { return uint64_t { limits.maxRootCells }; },
      .unit = "root cells per function",
      .rule = "refused TooManyRootCells" },
    { .name = "StackMapEntryBytes",
      .value =
          [](isoline::compiler::CompileLimits const& /*limits*/) {
              return uint64_t { isoline::compiler::StackMapEntryBytes };
          },
      .unit = "bytes per stack-map entry",
      .rule = "what the artifact cap grows by per safepoint" },
    { .name = "StackMapSlotBytes",
      .value =
          [](isoline::compiler::CompileLimits const& /*limits*/) {
              return uint64_t { isoline::compiler::StackMapSlotBytes };
          },
      .unit = "bytes per stack-map slot",
      .rule = "what the artifact cap grows by per root a safepoint lists" },
});

/// The compiler-caps block: one line per CompileCaps row, with its default.
std::vector<std::string> compileCapLines()
{
    auto const limits = isoline::compiler::CompileLimits {};
    auto lines = std::vector<std::string> {};
    for (auto const& [name, value, unit, rule]: CompileCaps)
        lines.push_back(std::format("- `{}`: {} {}, {}.", name, value(limits), unit, rule));
    return lines;
}

namespace platform = isoline::platform;
namespace execution = isoline::execution;
namespace runtime = isoline::runtime;

/// The names the platform guide gives the enumerators of decltype(Last), 0 through @p Last, each at its
/// enumerator's index.
template <auto Last>
    requires std::is_enum_v<decltype(Last)>
struct EnumNames
{
    std::array<std::string_view, isoline::meta::EnumeratorCount<Last>> names; ///< One per enumerator.

    /// Whether every enumerator has a name: an initializer list one short leaves the last one empty.
    [[nodiscard]] consteval bool isComplete() const noexcept
    {
        return std::ranges::none_of(names, &std::string_view::empty);
    }

    /// The name of @p value.
    [[nodiscard]] constexpr std::string_view operator[](decltype(Last) value) const
    {
        return names.at(std::to_underlying(value));
    }
};

constexpr auto OperatingSystemNames =
    EnumNames<platform::LastOperatingSystem> { { "Linux", "macOS", "FreeBSD", "Windows" } };
constexpr auto ArchitectureNames = EnumNames<platform::LastArchitecture> { { "x86-64", "arm64", "other" } };
constexpr auto CodeMemoryNames = EnumNames<platform::LastCodeMemoryKind> {
    { "ReserveWriteThenExecute", "MapJitWithProtection", "MapJitWithThreadToggle", "Unavailable" }
};
constexpr auto FaultMechanismNames =
    EnumNames<platform::LastFaultMechanism> { { "PosixSignals", "VectoredExceptions" } };
constexpr auto InstructionCacheNames = EnumNames<platform::LastInstructionCacheKind> {
    { "Coherent", "LinuxArm64", "FreeBSDArm64", "MacOSArm64", "WindowsArm64" }
};
constexpr auto ControlFlowGuardNames =
    EnumNames<platform::LastControlFlowGuardKind> { { "None", "Windows" } };
constexpr auto UnwindRegistrationNames = EnumNames<platform::LastUnwindRegistrationKind> {
    { "None", "WindowsFunctionTableX64", "WindowsFunctionTableArm64" }
};
constexpr auto BranchTargetProtectionNames =
    EnumNames<platform::LastBranchTargetProtectionKind> { { "None", "LinuxProtBti" } };
constexpr auto DecommitNames = EnumNames<platform::LastDecommitKind> {
    { "MadviseDontNeed", "MapFixedAnonymous", "VirtualFreeDecommit" }
};
constexpr auto CapabilityNames =
    EnumNames<platform::CapabilityState::Supported> { { "Unsupported", "Supported" } };
constexpr auto ProtectionNames = EnumNames<platform::LastProtection> { { "None",
                                                                         "Read",
                                                                         "ReadWrite",
                                                                         "ReadExecute",
                                                                         "ReadExecuteBranchTargets",
                                                                         "ReadExecuteMarkedCallTargets",
                                                                         "CommitReadExecuteNoCallTargets" } };
constexpr auto SealStepNames = EnumNames<execution::LastSealStep> { { "Reserve",
                                                                      "MapJitReadWrite",
                                                                      "MapJitReadWriteExecute",
                                                                      "PrepareCallTargets",
                                                                      "MakeWritable",
                                                                      "OpenJitWrite",
                                                                      "Copy",
                                                                      "CloseJitWrite",
                                                                      "SynchronizeInstructionCache",
                                                                      "MakeExecutable",
                                                                      "MarkCallTargets",
                                                                      "RegisterUnwindTable" } };
constexpr auto BranchTargetEnforcementNames =
    EnumNames<isoline::compiler::LastBranchTargetEnforcement> { { "None", "ArmBti" } };
constexpr auto BranchTargetStateNames =
    EnumNames<execution::LastBranchTargetState> { { "NotRequested", "Enforced", "Unenforced" } };
constexpr auto BranchTargetFallbackNames =
    EnumNames<execution::LastBranchTargetFallback> { { "None", "RetryReadExecute" } };
constexpr auto StrategyRuleNames = EnumNames<runtime::LastStrategyRule> { { "ExplicitMode",
                                                                            "Memory64",
                                                                            "CustomPageSize",
                                                                            "BeyondTheGuard",
                                                                            "ContainedTearingStore",
                                                                            "TearingStore",
                                                                            "WholeIndexRange",
                                                                            "FoldedOffset" } };
constexpr auto BoundsStrategyNames =
    EnumNames<runtime::LastBoundsStrategy> { { "Explicit", "IndexOnly", "Elided", "Contained" } };
constexpr auto MemoryRelianceNames =
    EnumNames<runtime::LastMemoryReliance> { { "nothing", "the guard", "the guard and the reach" } };
constexpr auto FaultKindNames =
    EnumNames<platform::FaultKind::BusError> { { "Other", "AccessViolation", "BusError" } };
constexpr auto ResetHandReadbackNames =
    EnumNames<platform::ResetHandReadback::Reported> { { "Hidden", "Reported" } };
constexpr auto PreviousDispositionNames =
    EnumNames<platform::LastPreviousDisposition> { { "SIG_DFL", "SIG_IGN", "sa_handler", "sa_sigaction" } };
constexpr auto FaultOriginNames = EnumNames<platform::FaultOrigin::Sent> { { "the kernel", "sent" } };
constexpr auto ChainActionNames = EnumNames<platform::ChainAction::ReturnIgnored> {
    { "CallSigInfoHandler", "CallPlainHandler", "RestoreDefaultAndReraise", "ReturnIgnored" }
};

static_assert(OperatingSystemNames.isComplete() && ArchitectureNames.isComplete()
                  && CodeMemoryNames.isComplete() && FaultMechanismNames.isComplete()
                  && InstructionCacheNames.isComplete() && ControlFlowGuardNames.isComplete()
                  && UnwindRegistrationNames.isComplete() && BranchTargetProtectionNames.isComplete()
                  && DecommitNames.isComplete() && CapabilityNames.isComplete()
                  && ProtectionNames.isComplete() && SealStepNames.isComplete()
                  && BranchTargetEnforcementNames.isComplete() && BranchTargetStateNames.isComplete()
                  && BranchTargetFallbackNames.isComplete() && StrategyRuleNames.isComplete()
                  && BoundsStrategyNames.isComplete() && MemoryRelianceNames.isComplete()
                  && FaultKindNames.isComplete() && ResetHandReadbackNames.isComplete()
                  && PreviousDispositionNames.isComplete() && FaultOriginNames.isComplete()
                  && ChainActionNames.isComplete(),
              "every enumerator the platform guide names has a name");

/// @p bytes as the guide reads a size: in the largest binary unit that divides it, else in bytes.
std::string sizeOf(uint64_t bytes)
{
    struct Unit
    {
        unsigned shift;
        std::string_view name;
    };
    for (auto const& [shift, name]: { Unit { 30, "GiB" }, Unit { 20, "MiB" }, Unit { 10, "KiB" } })
        if (bytes != 0 && bytes % (uint64_t { 1 } << shift) == 0)
            return std::format("{} {}", bytes >> shift, name);
    return std::format("{} bytes", bytes);
}

/// The platform-table block: one Markdown row per PlatformTable row, below its header.
std::vector<std::string> platformTableLines()
{
    auto lines = std::vector<std::string> {
        "| System | Architecture | Code memory | Faults | Instruction cache | CFG | Unwind registration | "
        "Branch targets | Decommit | Alternate-stack guard |",
        "|---|---|---|---|---|---|---|---|---|---|",
    };
    for (auto const& row: platform::PlatformTable)
        lines.push_back(std::format("| {} | {} | `{}` | `{}` | `{}` | `{}` | `{}` | `{}` | `{}` | {} |",
                                    OperatingSystemNames[row.system],
                                    ArchitectureNames[row.architecture],
                                    CodeMemoryNames[row.codeMemory],
                                    FaultMechanismNames[row.faults],
                                    InstructionCacheNames[row.instructionCache],
                                    ControlFlowGuardNames[row.controlFlowGuard],
                                    UnwindRegistrationNames[row.unwind],
                                    BranchTargetProtectionNames[row.branchTargets],
                                    DecommitNames[row.decommit],
                                    row.alternateStackGuardBytes == 0
                                        ? std::string { "none" }
                                        : sizeOf(row.alternateStackGuardBytes)));
    return lines;
}

/// The seal-steps block: one row per SealStepTable row, its steps in order.
std::vector<std::string> sealStepLines()
{
    auto lines = std::vector<std::string> {
        "| Code memory | Steps, in order | Without the per-thread toggle |",
        "|---|---|---|",
    };
    for (auto const& row: execution::SealStepTable)
    {
        auto steps = std::string {};
        for (auto const step: row.steps)
            steps += std::format("{}`{}`", steps.empty() ? "" : ", ", SealStepNames[step]);
        lines.push_back(std::format("| `{}` | {} | `{}` |",
                                    CodeMemoryNames[row.kind],
                                    steps.empty() ? std::string { "none" } : steps,
                                    CodeMemoryNames[row.withoutThreadToggle]));
    }
    return lines;
}

/// The final-protection block: one row per FinalProtectionTable row.
std::vector<std::string> finalProtectionLines()
{
    auto lines = std::vector<std::string> {
        "| Branch targets | Landing pads | BTI | Sealed as | Reports | When refused |",
        "|---|---|---|---|---|---|",
    };
    for (auto const& row: execution::FinalProtectionTable)
        lines.push_back(std::format("| `{}` | `{}` | {} | `{}` | `{}` | `{}` |",
                                    BranchTargetProtectionNames[row.kind],
                                    BranchTargetEnforcementNames[row.request],
                                    CapabilityNames[row.capability],
                                    ProtectionNames[row.protection],
                                    BranchTargetStateNames[row.state],
                                    BranchTargetFallbackNames[row.fallback]));
    return lines;
}

/// The bounds-strategies block: the strategy decision in rule order, what each strategy relies on, and the
/// largest guard.
std::vector<std::string> boundsStrategyLines()
{
    auto lines = std::vector<std::string> {
        "| Rule, first that holds | Strategy | Relies on the memory for |",
        "|---|---|---|",
    };
    for (auto const& row: runtime::StrategyTable)
        lines.push_back(std::format(
            "| `{}` | `{}` | {} |",
            StrategyRuleNames[row.rule],
            BoundsStrategyNames[row.strategy],
            MemoryRelianceNames[runtime::BoundsStrategyTable[std::to_underlying(row.strategy)].reliance]));
    lines.emplace_back();
    lines.push_back(std::format("`MaximumGuardBytes`: {} ({} bytes).",
                                sizeOf(runtime::MaximumGuardBytes),
                                runtime::MaximumGuardBytes));
    return lines;
}

/// The memory-layouts block: one row per MemoryLayoutTable row.
std::vector<std::string> memoryLayoutLines()
{
    auto lines = std::vector<std::string> {
        "| Layout | Reservation | Guard |",
        "|---|---|---|",
    };
    for (auto const& row: runtime::MemoryLayoutTable)
        lines.push_back(std::format("| `{}` | {} | {} |",
                                    row.name,
                                    row.reservation == runtime::ReservationSize::Fixed
                                        ? sizeOf(row.reservationBytes)
                                        : std::string { "the memory cap, in whole pages" },
                                    sizeOf(row.guardBytes)));
    return lines;
}

/// The fault-signals block: one row per FaultSignalTable row.
std::vector<std::string> faultSignalLines()
{
    auto lines = std::vector<std::string> {
        "| System | Signals | sigaction flags | SA_RESETHAND read back |",
        "|---|---|---|---|",
    };
    for (auto const& row: platform::FaultSignalTable)
    {
        auto signals = std::string {};
        for (auto const signal: row.intercepted())
            signals += std::format("{}{}", signals.empty() ? "" : ", ", signal);
        lines.push_back(
            std::format("| {} | {} | {} | {} |",
                        OperatingSystemNames[row.system],
                        signals.empty() ? std::string { "none (vectored exceptions)" } : signals,
                        row.signalCount == 0 ? std::string { "none" } : std::format("{:#x}", row.actionFlags),
                        row.signalCount == 0 ? std::string_view { "none" }
                                             : ResetHandReadbackNames[row.resetHandReadback]));
    }
    return lines;
}

/// The fault-codes block: one row per FaultCodeTable row.
std::vector<std::string> faultCodeLines()
{
    auto lines = std::vector<std::string> {
        "| System | Signal or exception | Code | Kind |",
        "|---|---|---|---|",
    };
    for (auto const& row: platform::FaultCodeTable)
        lines.push_back(std::format("| {} | {} | {} | `{}` |",
                                    OperatingSystemNames[row.system],
                                    row.signal < 0 ? std::format("{:#x}", static_cast<uint32_t>(row.signal))
                                                   : std::format("{}", row.signal),
                                    row.code,
                                    FaultKindNames[row.kind]));
    return lines;
}

/// The chain-actions block: one row per ChainActionTable row.
std::vector<std::string> chainActionLines()
{
    auto lines = std::vector<std::string> {
        "| Previous disposition | Raised by | Chaining |",
        "|---|---|---|",
    };
    for (auto const& row: platform::ChainActionTable)
        lines.push_back(std::format("| {} | {} | `{}` |",
                                    PreviousDispositionNames[row.previous],
                                    FaultOriginNames[row.origin],
                                    ChainActionNames[row.action]));
    return lines;
}

/// The lines as one text, for a failure's message: what to paste into the guide.
std::string joined(std::vector<std::string> const& lines)
{
    auto text = std::string {};
    for (auto const& line: lines)
        text += line + '\n';
    return text;
}

namespace arm64 = isoline::compiler::arm64;

/// What generated arm64 code uses a General register of each role for, as the compiler guide words it.
constexpr auto RegisterRoleNames = EnumNames<arm64::RegisterRole::StackPointer> { {
    "allocatable",
    "scratch (IP0, IP1): branch relaxation, stub calls, the bounds check's end value, far frame offsets and "
    "the "
    "stack probe; never allocated",
    "reserved, the platform register: never read or written",
    "the `ExecutionState*`, pinned",
    "the `InstanceContext*`, pinned",
    "the frame pointer, always a valid frame record",
    "the link register",
    "the stack pointer, 16-byte aligned",
} };

static_assert(RegisterRoleNames.isComplete());

/// The runs of consecutive rows of @p rows that @p keep holds of, by name: `x0–x15` for three or more,
/// each name for fewer.
template <typename Row, std::size_t Count, typename Predicate>
std::string registerRunsOf(std::array<Row, Count> const& rows, Predicate keep)
{
    auto runs = std::vector<std::string> {};
    auto first = std::size_t { 0 };
    while (first < rows.size())
    {
        if (!keep(rows[first]))
        {
            ++first;
            continue;
        }
        auto last = first;
        while (last + 1 < rows.size() && keep(rows[last + 1]))
            ++last;
        if (last - first >= 2)
            runs.push_back(std::format("{}–{}", rows[first].name, rows[last].name));
        else
            for (auto const index: std::views::iota(first, last + 1))
                runs.emplace_back(rows[index].name);
        first = last + 1;
    }
    auto text = std::string {};
    for (auto const& run: runs)
        text += (text.empty() ? "" : ", ") + run;
    return text;
}

/// The arm64-registers block: the General registers of each role, the ones AAPCS64 preserves, and the
/// Float file.
std::vector<std::string> arm64RegisterLines()
{
    auto lines = std::vector<std::string> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, RegisterRoleNames.names.size()))
    {
        auto const role = static_cast<arm64::RegisterRole>(index);
        lines.push_back(std::format(
            "- {}: {}.",
            registerRunsOf(arm64::GeneralRegisterTable, [role](auto const& row) { return row.role == role; }),
            RegisterRoleNames[role]));
    }
    auto const preserved = [](auto const& row) {
        return row.calleeSaved == arm64::CalleeSaved::Yes;
    };
    lines.push_back(std::format("- {}: allocatable as scalars.",
                                registerRunsOf(arm64::FloatRegisterTable, [](auto const&) { return true; })));
    lines.push_back(std::format("- AAPCS64 preserves {}, and the low 64 bits of {}.",
                                registerRunsOf(arm64::GeneralRegisterTable, preserved),
                                registerRunsOf(arm64::FloatRegisterTable, preserved)));
    return lines;
}

/// What each rule of constant synthesis emits, as the compiler guide words it.
constexpr auto SynthesisRuleNames = EnumNames<arm64::SynthesisRule::LogicalThenMovk> { {
    "one `movz`: at most one halfword is not zero",
    "one `movn`: at most one halfword is not 0xFFFF",
    "one `orr` from the zero register with a logical immediate",
    "`movz`, then a `movk` per further halfword that is not zero",
    "`movn`, then a `movk` per further halfword it did not write",
    "`orr` of the nearest logical immediate, then a `movk` per halfword it gets wrong",
} };

static_assert(SynthesisRuleNames.isComplete());

/// The arm64-immediates block: the generated logical-immediate table, the arithmetic forms in the order
/// they are tried, and the rules of constant synthesis in theirs.
std::vector<std::string> arm64ImmediateLines()
{
    auto lines = std::vector<std::string> {
        std::format(
            "- Logical immediates (`and`, `orr`, `eor`, `ands`): {} values of a 64-bit operand and {} of a "
            "32-bit one, each at its canonical encoding in the generated `LogicalImmediates.def`.",
            arm64::LogicalImmediateCount64,
            arm64::LogicalImmediateCount32),
        std::format(
            "- Vector modified immediates (`movi`, `mvni`, `fmov`): {} values of each 64-bit half, each at "
            "its first form in the generated `VectorModifiedImmediates.def`.",
            arm64::VectorModifiedImmediateCount),
    };
    for (auto const& row: arm64::ArithmeticImmediateTable)
        lines.push_back(std::format(
            "- Arithmetic immediate (`add`, `sub`, `cmp`): 12 bits{}, {}.",
            row.shiftBits != 0 ? std::format(", `lsl #{}`", row.shiftBits) : "",
            row.sign == arm64::ImmediateSign::Negated ? "negated by the opposite operation" : "as is"));
    for (auto const& row: arm64::ConstantSynthesisTable)
        lines.push_back(std::format("- Constant: {}.", SynthesisRuleNames[row.rule]));
    return lines;
}

/// The arm64-relaxation block: each relaxable branch and its inverse, the passes before every one is
/// relaxed, and the code a module may span.
std::vector<std::string> arm64RelaxationLines()
{
    auto lines = std::vector<std::string> {};
    for (auto const& row: arm64::RelaxationTable)
        lines.push_back(std::format(
            "- `{}`: relaxed to {} over a `b`.",
            arm64::EncodingTable[std::to_underlying(row.branch)].name,
            row.inversion == arm64::Inversion::Condition
                ? std::string { "its inverted condition" }
                : std::format("`{}`", arm64::EncodingTable[std::to_underlying(row.inverse)].name)));
    lines.push_back(
        std::format("- `MaximumRelaxationPasses`: {} passes, then every relaxable branch is relaxed.",
                    arm64::MaximumRelaxationPasses));
    lines.push_back(std::format("- `Arm64CodeLimit` (`codeLimit()`): {} bytes, what `b` and `bl` reach.",
                                arm64::Arm64CodeLimit));
    return lines;
}

} // namespace

TEST_CASE("PublishedLimits.docsMatchTables")
{
    auto file = std::ifstream { std::string { EmbeddingGuide } };
    REQUIRE(file.is_open());
    auto const lines = linesOf(file);
    struct Block
    {
        std::string_view name;
        std::vector<std::string> expected;
    };
    for (auto const& [name, expected]: { Block { "limits", limitLines() },
                                         Block { "poll-sites", pollSiteLines() },
                                         Block { "compile-limits", compileLimitLines() },
                                         Block { "native-stack", nativeStackLines() } })
    {
        INFO("block " << name << " of " << EmbeddingGuide << " should read:\n" << joined(expected));
        auto const block = blockOf(lines, name);
        REQUIRE(block.has_value());
        CHECK(*block == expected);
    }
}

TEST_CASE("PublishedLimits.interpreterBoundsMatchDocs")
{
    auto file = std::ifstream { std::string { InterpreterGuide } };
    REQUIRE(file.is_open());
    auto const expected = interpreterBoundLines();
    INFO("block interpreter-bounds of " << InterpreterGuide << " should read:\n" << joined(expected));
    auto const block = blockOf(linesOf(file), "interpreter-bounds");
    REQUIRE(block.has_value());
    CHECK(*block == expected);
}

TEST_CASE("PublishedLimits.compilerConstantsMatchDocs")
{
    auto file = std::ifstream { std::string { CompilerGuide } };
    REQUIRE(file.is_open());
    auto const lines = linesOf(file);
    struct Block
    {
        std::string_view name;
        std::vector<std::string> expected;
    };
    for (auto const& [name, expected]: { Block { "compiler-constants", compilerConstantLines() },
                                         Block { "compiler-caps", compileCapLines() },
                                         Block { "arm64-registers", arm64RegisterLines() },
                                         Block { "arm64-immediates", arm64ImmediateLines() },
                                         Block { "arm64-relaxation", arm64RelaxationLines() } })
    {
        INFO("block " << name << " of " << CompilerGuide << " should read:\n" << joined(expected));
        auto const block = blockOf(lines, name);
        REQUIRE(block.has_value());
        CHECK(*block == expected);
    }
}

TEST_CASE("PublishedLimits.platformTablesMatchDocs")
{
    auto file = std::ifstream { std::string { PlatformGuide } };
    REQUIRE(file.is_open());
    auto const lines = linesOf(file);
    struct Block
    {
        std::string_view name;
        std::vector<std::string> expected;
    };
    for (auto const& [name, expected]: { Block { "platform-table", platformTableLines() },
                                         Block { "seal-steps", sealStepLines() },
                                         Block { "final-protection", finalProtectionLines() },
                                         Block { "bounds-strategies", boundsStrategyLines() },
                                         Block { "memory-layouts", memoryLayoutLines() },
                                         Block { "fault-signals", faultSignalLines() },
                                         Block { "fault-codes", faultCodeLines() },
                                         Block { "chain-actions", chainActionLines() } })
    {
        INFO("block " << name << " of " << PlatformGuide << " should read:\n" << joined(expected));
        auto const block = blockOf(lines, name);
        REQUIRE(block.has_value());
        CHECK(*block == expected);
    }
}
