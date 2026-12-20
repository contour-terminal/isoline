// SPDX-License-Identifier: Apache-2.0
// Arm64Target: what it serves, its rows, its code limit, and that it compiles a module for every arm64 ABI on
// any host (P6 Task 9).

#include <core/Utils.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/EnvironmentNumber.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/Validator.hpp>

using isoline::compiler::CompileErrorCode;
using isoline::compiler::arm64::Arm64CodeLimit;
using isoline::compiler::arm64::Arm64Target;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::TargetDescription;

TEST_CASE("Arm64Target.refusesAnotherArchitecture")
{
    auto const x64 = Arm64Target::create(TargetDescription {
        .architecture = Architecture::X64, .abi = OperatingSystemAbi::SystemV, .features = {} });
    REQUIRE_FALSE(x64.has_value());
    CHECK(x64.error().code == CompileErrorCode::UnsupportedTarget);
    auto const foreignFeature =
        Arm64Target::create(TargetDescription { .architecture = Architecture::Arm64,
                                                .abi = OperatingSystemAbi::SystemV,
                                                .features = CpuFeatures {}.with(CpuFeature::Sse41) });
    REQUIRE_FALSE(foreignFeature.has_value());
    CHECK(foreignFeature.error().code == CompileErrorCode::UnsupportedTarget);
    // Every arm64 ABI has the one host row, Aapcs64; Cssc is arm64's own.
    for (auto const abi:
         { OperatingSystemAbi::SystemV, OperatingSystemAbi::Apple, OperatingSystemAbi::Windows })
    {
        auto const target =
            Arm64Target::create(TargetDescription { .architecture = Architecture::Arm64,
                                                    .abi = abi,
                                                    .features = CpuFeatures {}.with(CpuFeature::Cssc) });
        REQUIRE(target.has_value());
        CHECK(target->codeLimit() == Arm64CodeLimit);
        CHECK(target->frameRule() == isoline::compiler::arm64::FrameRuleRow);
        CHECK(&target->conventionRow(isoline::compiler::machine::hostConvention(target->description()))
              == &isoline::compiler::arm64::conventionRow(isoline::compiler::machine::Convention::Aapcs64));
    }
    CHECK(Arm64CodeLimit == uint64_t { 128 } * 1024 * 1024);
}

TEST_CASE("Arm64Target.refusesBeyondTheCodeLimit")
{
    // A function whose end would lie past 128 MiB from the module buffer's start is refused before a byte of
    // it is written: its b to the trap exit and its bl could not reach.
    using isoline::binary::testing::code;
    using isoline::binary::testing::localGet;
    auto const module = isoline::compiler::translation::testing::oneFunction(
        isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        {},
        code({ localGet(0) }));
    auto selected = isoline::compiler::arm64::testing::selectOf(
        module, { .frame = isoline::compiler::arm64::testing::FrameRewrite::None });
    auto& function = *selected->function;
    auto const target = isoline::compiler::arm64::testing::targetOf(
        isoline::compiler::arm64::testing::descriptionOf(CpuFeatures {}));
    auto const allocator =
        isoline::compiler::registerallocation::LinearScanAllocator { isoline::compiler::CompileLimits {} };
    auto allocationArena = isoline::compiler::testing::AllocationArena { selected->translated->memory };
    auto const frame = allocator.allocate(function,
                                          target,
                                          selected->translated->module->frameCost(0),
                                          isoline::compiler::arm64::testing::neverInterrupted,
                                          *allocationArena);
    REQUIRE(frame.has_value());
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto const labels = [&](isoline::compiler::machine::CodeBuffer& buffer) {
        return std::vector { buffer.createLabel(), buffer.createLabel() };
    };
    SECTION("within the limit it encodes")
    {
        auto buffer = isoline::compiler::machine::CodeBuffer { arena };
        auto const created = labels(buffer);
        auto const moduleLabels =
            isoline::compiler::machine::ModuleLabels { .functions = std::span { created }.first(1),
                                                       .trapExit = created[1] };
        REQUIRE(target
                    .encode(function,
                            *frame,
                            moduleLabels,
                            buffer,
                            isoline::compiler::arm64::testing::neverInterrupted)
                    .has_value());
        CHECK(buffer.offset() > 0);
        CHECK(buffer.offset() % 4 == 0);
    }
    SECTION("past it, nothing is written")
    {
        auto buffer = isoline::compiler::machine::CodeBuffer { arena };
        auto const created = labels(buffer);
        auto const moduleLabels =
            isoline::compiler::machine::ModuleLabels { .functions = std::span { created }.first(1),
                                                       .trapExit = created[1] };
        buffer.emit(std::vector<uint8_t>(Arm64CodeLimit - 16, 0));
        auto const before = buffer.offset();
        auto const encoded = target.encode(
            function, *frame, moduleLabels, buffer, isoline::compiler::arm64::testing::neverInterrupted);
        REQUIRE_FALSE(encoded.has_value());
        CHECK(encoded.error().code == CompileErrorCode::ArtifactTooLarge);
        CHECK(encoded.error().limit == Arm64CodeLimit);
        CHECK(encoded.error().requested > Arm64CodeLimit);
        CHECK(buffer.offset() == before);
    }
}

namespace
{

/// @p count repetitions of @p piece.
[[nodiscard]] isoline::binary::testing::Bytes repeated(isoline::binary::testing::Bytes const& piece,
                                                       uint32_t count)
{
    auto bytes = isoline::binary::testing::Bytes {};
    bytes.reserve(piece.size() * count);
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        bytes.insert(bytes.end(), piece.begin(), piece.end());
    return bytes;
}

/// The most questions a sweep stops at before it gives up on a phase that never finishes.
constexpr auto MaximumQuestions = uint64_t { 64 };

/// Runs @p phase once per question it asks, answering the first run's first question Stop, the next run's
/// second, and so on until a run finishes (as P5's CompileCancellation sweeps do for x86-64).
/// @param phase One run, asking the interruption it is given.
/// @return How many runs ended Cancelled before one finished.
uint64_t sweep(std::function<std::expected<void, isoline::compiler::CompileError>(
                   isoline::compiler::intermediate::IInterruption const&)> const& phase)
{
    auto stopped = uint64_t { 0 };
    for (auto const continues: std::views::iota(uint64_t { 0 }, MaximumQuestions))
    {
        INFO("stopped at question " << continues + 1);
        auto const interruption =
            isoline::compiler::intermediate::testing::StoppingInterruption { continues };
        auto const ran = phase(interruption);
        if (ran.has_value())
        {
            CHECK(interruption.questions() <= continues);
            return stopped;
        }
        REQUIRE(ran.error().code == CompileErrorCode::Cancelled);
        ++stopped;
    }
    FAIL("the phase never finished");
    return stopped;
}

/// A module of one (i32) -> () function: 35'000 loops in a row, the walks a block or a loop member at a time
/// and past an interval of instructions and their operands.
[[nodiscard]] isoline::compiler::translation::testing::ModuleBuilder manyLoops()
{
    auto builder = isoline::compiler::translation::testing::ModuleBuilder {};
    builder.type(isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} });
    builder.function(0, {}, repeated({ 0x03, 0x40, 0x20, 0x00, 0x0D, 0x00, 0x0B }, 35'000));
    return builder;
}

} // namespace

TEST_CASE("Arm64Target.stopsSelectionAtEveryQuestion")
{
    // Every question selection asks, answered Stop in turn: it ends Cancelled in whichever of its phases (the
    // use count, the folding, the emission) the Stop lands, and finishes once no answer stops it.
    auto const translated = isoline::compiler::translation::testing::translateOf(manyLoops());
    REQUIRE(translated->function.has_value());
    auto const description = isoline::compiler::arm64::testing::descriptionOf(CpuFeatures {});
    auto const target = isoline::compiler::arm64::testing::targetOf(description);
    auto const config = isoline::compiler::CompileConfig { description,
                                                           isoline::runtime::ExecutionMode::Production,
                                                           isoline::compiler::SpectreGuard::Enabled };
    auto const stopped = sweep([&](isoline::compiler::intermediate::IInterruption const& interruption) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const context = isoline::compiler::machine::SelectionContext { .config = config,
                                                                            .module = *translated->module,
                                                                            .codeIndex = 0,
                                                                            .importedFunctions = 0,
                                                                            .interruption = interruption,
                                                                            .memory = memory };
        return target.select(*translated->function, context).transform([](auto const&) {});
    });
    CHECK(stopped >= 3);
}

TEST_CASE("Arm64Target.stopsEncodingAtEveryQuestion")
{
    // Every question encode() asks its cancellation, answered Stop in turn: it ends Cancelled at whichever
    // the Stop lands on, through the dominator tree, the loop nesting, the block order or between its passes,
    // and finishes once no answer stops it.
    auto selected = isoline::compiler::arm64::testing::selectOf(
        manyLoops(), { .frame = isoline::compiler::arm64::testing::FrameRewrite::None });
    auto& function = *selected->function;
    auto& memory = selected->translated->memory;
    auto const target = isoline::compiler::arm64::testing::targetOf(
        isoline::compiler::arm64::testing::descriptionOf(CpuFeatures {}));
    auto allocationArena = isoline::compiler::testing::AllocationArena { selected->translated->memory };
    auto const frame =
        isoline::compiler::registerallocation::LinearScanAllocator {
            isoline::compiler::CompileLimits {}
        }.allocate(function,
                   target,
                   selected->translated->module->frameCost(0),
                   isoline::compiler::arm64::testing::neverInterrupted,
                   *allocationArena);
    REQUIRE(frame.has_value());
    auto const stopped = sweep([&](isoline::compiler::intermediate::IInterruption const& interruption) {
        auto buffer = isoline::compiler::machine::CodeBuffer { memory };
        auto const functions = std::vector { buffer.createLabel(), buffer.createLabel() };
        auto const labels =
            isoline::compiler::machine::ModuleLabels { .functions = std::span { functions }.first(1),
                                                       .trapExit = functions[1] };
        return target.encode(function, *frame, labels, buffer, interruption);
    });
    CHECK(stopped > 0);
}

TEST_CASE("Arm64Target.refusesCodeWithoutTheLandingPadsItsRowAsks")
{
    // Code emitted under Apple's row, which places nothing, checked against SystemV's, which asks for pads
    // and signing: encode() verifies every function entry and refuses the code, whose first instruction is no
    // pad.
    using isoline::binary::testing::code;
    using isoline::binary::testing::localGet;
    auto const module = isoline::compiler::translation::testing::oneFunction(
        isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        {},
        code({ localGet(0) }));
    auto selected = isoline::compiler::arm64::testing::selectOf(
        module, { .frame = isoline::compiler::arm64::testing::FrameRewrite::None });
    auto& function = *selected->function;
    auto description = isoline::compiler::arm64::testing::descriptionOf(CpuFeatures {});
    description.abi = OperatingSystemAbi::Apple;
    auto const target =
        Arm64Target::create(description, isoline::compiler::arm64::hardeningFor(OperatingSystemAbi::SystemV));
    REQUIRE(target.has_value());
    auto allocationArena = isoline::compiler::testing::AllocationArena { selected->translated->memory };
    auto const frame =
        isoline::compiler::registerallocation::LinearScanAllocator {
            isoline::compiler::CompileLimits {}
        }.allocate(function,
                   *target,
                   selected->translated->module->frameCost(0),
                   isoline::compiler::arm64::testing::neverInterrupted,
                   *allocationArena);
    REQUIRE(frame.has_value());
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto const functions = std::vector { buffer.createLabel(), buffer.createLabel() };
    auto const labels =
        isoline::compiler::machine::ModuleLabels { .functions = std::span { functions }.first(1),
                                                   .trapExit = functions[1] };
    auto const encoded =
        target->encode(function, *frame, labels, buffer, isoline::compiler::arm64::testing::neverInterrupted);
    REQUIRE_FALSE(encoded.has_value());
    CHECK(encoded.error().code == CompileErrorCode::InternalVerificationFailed);
    CHECK(encoded.error().pass == "landing-pads");
    // The diagnostic names the word: the entry's, the function's first.
    CHECK(encoded.error().codeOffset == uint64_t { 0 });
}

TEST_CASE("Arm64Target.refusesAnExclusivePairItsLoopDidNotEmit")
{
    // A stray ldaxr in a function, never closed by its stlxr: encode() verifies every function's exclusive
    // pairs (verifyExclusivePairs()) and refuses the code, naming the first word inside the open pair.
    using isoline::binary::testing::code;
    using isoline::binary::testing::localGet;
    using isoline::compiler::arm64::GeneralRegister;
    using isoline::compiler::machine::MachineOperand;
    using isoline::compiler::machine::RegisterName;
    using isoline::compiler::machine::RegisterOperand;
    auto const module = isoline::compiler::translation::testing::oneFunction(
        isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        {},
        code({ localGet(0) }));
    auto selected = isoline::compiler::arm64::testing::selectOf(module, {});
    auto& function = *selected->function;
    auto const physical = [](GeneralRegister reg, isoline::compiler::machine::OperandRole role) {
        return MachineOperand { RegisterOperand {
            .name = RegisterName::of(isoline::compiler::arm64::physical(reg)), .role = role } };
    };
    auto const stray = std::array {
        physical(GeneralRegister::X16, isoline::compiler::machine::OperandRole::Def),
        MachineOperand { isoline::compiler::machine::MemoryOperand {
            .base = RegisterName::of(isoline::compiler::arm64::physical(GeneralRegister::X17)) } },
    };
    std::ignore = function.append(isoline::compiler::machine::BlockId { 0 },
                                  std::to_underlying(isoline::compiler::arm64::Mnemonic::LdaxrX),
                                  stray);
    auto const target = isoline::compiler::arm64::testing::targetOf(
        isoline::compiler::arm64::testing::descriptionOf(CpuFeatures {}));
    auto allocationArena = isoline::compiler::testing::AllocationArena { selected->translated->memory };
    auto const frame =
        isoline::compiler::registerallocation::LinearScanAllocator {
            isoline::compiler::CompileLimits {}
        }.allocate(function,
                   target,
                   selected->translated->module->frameCost(0),
                   isoline::compiler::arm64::testing::neverInterrupted,
                   *allocationArena);
    REQUIRE(frame.has_value());
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto const functions = std::vector { buffer.createLabel(), buffer.createLabel() };
    auto const labels =
        isoline::compiler::machine::ModuleLabels { .functions = std::span { functions }.first(1),
                                                   .trapExit = functions[1] };
    auto const encoded =
        target.encode(function, *frame, labels, buffer, isoline::compiler::arm64::testing::neverInterrupted);
    REQUIRE_FALSE(encoded.has_value());
    CHECK(encoded.error().code == CompileErrorCode::InternalVerificationFailed);
    CHECK(encoded.error().pass == "exclusive-pairs");
    // The diagnostic names the first word the open pair cannot hold: the one after the stray ldaxr (the
    // function's only code, from offset 0).
    auto const offset = encoded.error().codeOffset;
    REQUIRE(offset.has_value());
    REQUIRE(*offset >= 4);
    REQUIRE(*offset + 4 <= buffer.bytes().size());
    CHECK(isoline::compiler::arm64::mnemonicOfWord(isoline::compiler::arm64::codeWordAt(
              std::as_bytes(buffer.bytes()), static_cast<std::size_t>(*offset - 4)))
          == isoline::compiler::arm64::Mnemonic::LdaxrX);
}

TEST_CASE("Arm64Target.branchTargetsAreTheEmittedRows")
{
    // What a seal enforces is what the code carries: the ABI's own row, the one encode() emits with, whatever
    // row the code is verified against. Apple's code checked against SystemV's row has no pads to enforce.
    auto description = isoline::compiler::arm64::testing::descriptionOf(CpuFeatures {});
    for (auto const& [abi, verifiedAgainst]:
         { std::pair { OperatingSystemAbi::Apple, OperatingSystemAbi::SystemV },
           std::pair { OperatingSystemAbi::SystemV, OperatingSystemAbi::Apple } })
    {
        CAPTURE(abi, verifiedAgainst);
        description.abi = abi;
        auto const target =
            Arm64Target::create(description, isoline::compiler::arm64::hardeningFor(verifiedAgainst));
        REQUIRE(target.has_value());
        CHECK(target->branchTargets()
              == isoline::compiler::arm64::branchTargetsOf(isoline::compiler::arm64::hardeningFor(abi).pads));
        CHECK(target->branchTargets()
              != isoline::compiler::arm64::branchTargetsOf(
                  isoline::compiler::arm64::hardeningFor(verifiedAgainst).pads));
    }
}

TEST_CASE("Arm64Target.jumpTableTargetsAreEverySwitchSuccessor")
{
    // What the lowering pads and encode() verifies as jump-table targets is every block a br_table reaches:
    // its three targets and its fallback, each a successor of the Switch's block, and nothing else.
    constexpr auto Wat = std::string_view { R"((module (func (param i32) (result i32)
  (block (block (block (block (br_table 0 1 2 3 (local.get 0))) (return (i32.const 10)))
    (return (i32.const 11))) (return (i32.const 12))) (i32.const 13)))
)" };
    using isoline::compiler::machine::BlockId;
    auto const selected =
        isoline::compiler::arm64::testing::selectOf(isoline::compiler::arm64::testing::bytesOf(Wat), {});
    auto const& function = *selected->function;
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto targets = isoline::compiler::arm64::jumpTableTargetsOf(function, memory);
    std::ranges::sort(targets);
    auto successors = std::vector<BlockId> {};
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.instructions(BlockId { block }))
            if (function.instruction(index).opcode
                == isoline::compiler::arm64::opcodeOf(isoline::compiler::arm64::Pseudo::Switch))
                for (auto const& edge: function.edges(BlockId { block }))
                    successors.push_back(edge.target);
    std::ranges::sort(successors);
    CHECK(successors.size() == 4);
    CHECK(std::ranges::equal(targets, successors));
}

TEST_CASE("Arm64Target.compilesForEveryAbi")
{
    // Windows' and Apple's instructions are the same: they differ in no row the backend reads, and Windows'
    // code alone is followed by its unwind table (UnwindTableFormat::Windows). SystemV's differs by its
    // hardening row alone (Arm64Hardening.*), which pads and signs.
    constexpr auto Wat = std::string_view { R"((module
  (func $f (param i32 i64) (result i64) (i64.add (i64.extend_i32_u (local.get 0)) (local.get 1)))
  (func (param i32) (result i64) (call $f (local.get 0) (i64.const 7))))
)" };
    auto const module = isoline::execution::testing::moduleOf(Wat);
    auto codes = std::vector<std::vector<std::byte>> {};
    auto unwindTableOffsets = std::vector<uint32_t> {};
    for (auto const abi:
         { OperatingSystemAbi::SystemV, OperatingSystemAbi::Apple, OperatingSystemAbi::Windows })
    {
        auto config = isoline::execution::testing::configFor(
            Architecture::Arm64, isoline::runtime::ExecutionMode::Deterministic, {});
        config.target.abi = abi;
        auto const compiled = isoline::execution::testing::compileModule(*module, config);
        REQUIRE(compiled.has_value());
        codes.push_back((*compiled)->compiled().code);
        unwindTableOffsets.push_back((*compiled)->compiled().unwindTableOffset);
    }
    CHECK(unwindTableOffsets[1] == 0);
    REQUIRE(unwindTableOffsets[2] >= codes[1].size());
    REQUIRE(unwindTableOffsets[2] < codes[2].size());
    // The DWORD padding before Windows' table aside.
    CHECK(std::ranges::equal(codes[1], std::span { codes[2] }.first(codes[1].size())));
    CHECK(codes[0] != codes[1]);
    CHECK(codes[0].size() > codes[1].size());
}

TEST_CASE("Arm64Target.compilesEveryGuestUnderEveryAbiAndMode")
{
    // The benchmark guests are real programs the spec suite's modules are not: each compiles for arm64 under
    // every ABI row and mode, on every host, or is refused for a feature compiledFeatures() leaves out (none
    // since P20b compiles GC). Under a sanitizer each of the three JavaScript engines' 1 MiB guests takes
    // minutes a compile, so the compiles (guest by guest, ABI by ABI, mode by mode) are dealt round-robin
    // into ISOLINE_TEST_PARTS parts and this run compiles part ISOLINE_TEST_PART, every compile when they are
    // unset: CMake runs the parts as the entries
    // isoline_test.Arm64Target.compilesEveryGuestUnderEveryAbiAndMode.<part> side by side
    // (isolineTestAreaCases), the large guests' compiles spread over all of them.
    auto const parts = isoline::execution::testing::numberFromEnvironment("ISOLINE_TEST_PARTS", 1);
    auto const part = isoline::execution::testing::numberFromEnvironment("ISOLINE_TEST_PART", 0);
    REQUIRE(part < parts);
    auto const directory = std::filesystem::path { ISOLINE_SOURCE_DIR } / "benchmarks" / "guests";
    auto guests = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::directory_iterator { directory })
        if (entry.path().extension() == ".wasm")
            guests.push_back(entry.path());
    std::ranges::sort(guests);
    REQUIRE(guests.size() > 20);
    constexpr auto Abis = std::to_array({ OperatingSystemAbi::SystemV, OperatingSystemAbi::Apple });
    constexpr auto Modes = std::to_array(
        { isoline::runtime::ExecutionMode::Production, isoline::runtime::ExecutionMode::Deterministic });
    constexpr auto CompilesPerGuest = uint64_t { Abis.size() * Modes.size() };
    auto compiled = uint64_t { 0 };
    for (auto const [guestIndex, guest]: core::views::enumerate(guests))
    {
        auto const first = static_cast<uint64_t>(guestIndex) * CompilesPerGuest;
        auto const isOurs = [&](uint64_t compile) {
            return (first + compile) % parts == part;
        };
        if (std::ranges::none_of(std::views::iota(uint64_t { 0 }, CompilesPerGuest), isOurs))
            continue;
        INFO(guest.filename().string());
        auto const text = core::platform::NativeFileSystem::instance().readFile(guest);
        REQUIRE(text.has_value());
        // Loaded with no proposal unrunnable, so that a guest of one validate::UnrunnableProposals lists (a
        // GC guest) reaches the compiler, which compiles it since P20b.
        auto const module =
            isoline::validate::ValidatedModule::load(std::as_bytes(std::span { *text }),
                                                     isoline::FeatureSet::all(),
                                                     isoline::binary::DecodeLimits {},
                                                     isoline::validate::BodyOrder::InSectionOrder,
                                                     isoline::FeatureSet::none());
        REQUIRE(module.has_value());
        for (auto const [abiIndex, abi]: core::views::enumerate(Abis))
            for (auto const [modeIndex, mode]: core::views::enumerate(Modes))
            {
                if (!isOurs((static_cast<uint64_t>(abiIndex) * Modes.size())
                            + static_cast<uint64_t>(modeIndex)))
                    continue;
                INFO(std::format("abi {}, mode {}", std::to_underlying(abi), std::to_underlying(mode)));
                auto config = isoline::execution::testing::configFor(Architecture::Arm64, mode, {});
                config.target.abi = abi;
                auto const code = isoline::execution::testing::compileModule(**module, config);
                ++compiled;
                if (!code)
                {
                    INFO(describe(code.error()));
                    CHECK(code.error().code == CompileErrorCode::UnsupportedFeature);
                    // Refused for a feature CompilerFeatureTable defers, not for one it claims to compile.
                    REQUIRE(code.error().feature.has_value());
                    CHECK_FALSE(isoline::compiler::compiledFeatures().has(*code.error().feature));
                }
            }
    }
    // Each part compiles its share: every compile is some part's.
    CHECK(compiled == ((guests.size() * CompilesPerGuest) + parts - 1 - part) / parts);
}

TEST_CASE("Arm64Target.relaxesBranchesPastTheShortReach")
{
    // A b.cond or cbz reaches ±1 MiB: a function whose branches to its out-of-line paths span more compiles,
    // on every host, where a short branch would be refused BranchOutOfRange. The function's first i32.div_s
    // branches to its trap sites past the function's last instruction, over a body of xors with 64-bit
    // constants that each differ (no two fold into one), five instructions apiece: within the reach (1'000
    // xors) and past it (70'000, more than 1 MiB of code) both compile. Which branches relax, and that the
    // relaxed form branches where the short one would, BranchLayout's cases check;
    // Arm64Hostile.threeMebibyteFunctionRuns executes such a function.
    auto const body = [](uint32_t count) {
        auto wat = std::string { "(module (func (param i32 i64) (result i64)"
                                 " (drop (i32.div_s (local.get 0) (local.get 0)))" };
        for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { count }))
            wat += std::format(
                " (local.set 1 (i64.xor (local.get 1) (i64.const {})))",
                static_cast<int64_t>(0x0123'4567'89AB'CDEFULL ^ (index * 0x9E37'79B9'7F4A'7C15ULL)));
        return wat + " (local.get 1)))";
    };
    auto const config = isoline::execution::testing::configFor(
        Architecture::Arm64, isoline::runtime::ExecutionMode::Deterministic, {});
    auto const within = isoline::execution::testing::compileModule(
        *isoline::execution::testing::moduleOf(body(1'000)), config);
    if (!within)
        FAIL(isoline::compiler::describe(within.error()));
    // 70,000 xors of about 20 bytes each span some 1.3 MiB, past the reach and within the artifact cap.
    auto const beyond = isoline::execution::testing::compileModule(
        *isoline::execution::testing::moduleOf(body(70'000)), config);
    if (!beyond)
        FAIL(isoline::compiler::describe(beyond.error()));
    CHECK((*beyond)->compiled().code.size() > (uint64_t { 1 } << 20));
}

TEST_CASE("Arm64Target.refusesAnEntryAdapterPastTheLargestFrame")
{
    // An adapter's frame follows its signature, past the frame rule's per-value charge: its record, the stack
    // arguments, the result area and its two slots. A signature wide enough under raised DecodeLimits passes
    // the largest frame (Windows' alloc_l), which emitEntryAdapter() refuses FrameTooLarge before it emits.
    auto type = isoline::binary::FuncType {};
    type.params.assign(600, isoline::binary::I64);
    auto description = isoline::compiler::arm64::testing::descriptionOf(CpuFeatures {});
    auto const target =
        Arm64Target::create(description, isoline::compiler::arm64::hardeningFor(description.abi));
    REQUIRE(target.has_value());
    auto const frame = Arm64Target::entryAdapterFrameBytes(type);
    CHECK(frame == target->entryAdapterAreaBytes(type) + 32);
    CHECK(frame >= uint64_t { 4'700 });
    auto rule = target->frameRule();
    CHECK(isoline::compiler::machine::checkLargestFrame(rule, frame).has_value());
    rule.largestFrameBytes = frame;
    CHECK(isoline::compiler::machine::checkLargestFrame(rule, frame).has_value());
    rule.largestFrameBytes = frame - 16;
    auto const refused = isoline::compiler::machine::checkLargestFrame(rule, frame);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::FrameTooLarge);
    CHECK(refused.error().requested == frame);
    CHECK(refused.error().limit == frame - 16);
    // Within the real rule the adapter is emitted.
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    CHECK(target->emitEntryAdapter(type, buffer).has_value());
    CHECK(buffer.offset() > 0);

    // Past the real rule's largest frame, emitEntryAdapter() refuses before it emits a byte: the frame is
    // reckoned from the signature alone, so even 34'000'000 parameters (an 8-byte stack slot each, past
    // 0xFF'FFFF * 16 in all) cost no code.
    auto wide = isoline::binary::FuncType {};
    wide.params.assign(34'000'000, isoline::binary::I64);
    auto const wideFrame = Arm64Target::entryAdapterFrameBytes(wide);
    REQUIRE(wideFrame > target->frameRule().largestFrameBytes);
    auto wideBuffer = isoline::compiler::machine::CodeBuffer { arena };
    auto const wideRefused = target->emitEntryAdapter(wide, wideBuffer);
    REQUIRE_FALSE(wideRefused.has_value());
    CHECK(wideRefused.error().code == CompileErrorCode::FrameTooLarge);
    CHECK(wideRefused.error().requested == wideFrame);
    CHECK(wideRefused.error().limit == target->frameRule().largestFrameBytes);
    CHECK(wideBuffer.offset() == 0);
}

TEST_CASE("Arm64Target.adapterReachesAResultAreaPast16MiB")
{
    // 2'100'000 i64 parameters put the result area past 16 MiB above sp, beyond `add x8, sp, #high, lsl #12`:
    // its address comes from w8's halfwords (movz, movk) added to sp zero-extended, the frame still within
    // the largest frame.
    constexpr auto Count = std::size_t { 2'100'000 };
    auto type = isoline::binary::FuncType {};
    type.params.assign(Count, isoline::binary::I64);
    type.results.assign(40, isoline::binary::I64);
    auto description = isoline::compiler::arm64::testing::descriptionOf(CpuFeatures {});
    auto const target =
        Arm64Target::create(description, isoline::compiler::arm64::hardeningFor(description.abi));
    REQUIRE(target.has_value());
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    REQUIRE(target->emitEntryAdapter(type, buffer).has_value());
    auto const bytes = buffer.bytes();
    auto const wordAt = [&](std::size_t index) {
        auto word = uint32_t { 0 };
        for (auto const byte: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
            word |= uint32_t { bytes[(index * 4) + byte] } << (8 * byte);
        return word;
    };
    // movz w8, #low; movk w8, #high, lsl #16; add x8, sp, w8, uxtw.
    constexpr auto MovzW8 = uint32_t { 0x5280'0008 };
    constexpr auto MovkW8High = uint32_t { 0x72A0'0008 };
    constexpr auto ImmediateMask = uint32_t { 0xFFE0'001F };
    constexpr auto AddX8SpW8Uxtw = uint32_t { 0x8B28'43E8 };
    auto area = std::optional<uint64_t> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, (bytes.size() / 4) - 2))
        if ((wordAt(index) & ImmediateMask) == MovzW8 && (wordAt(index + 1) & ImmediateMask) == MovkW8High
            && wordAt(index + 2) == AddX8SpW8Uxtw)
            area = uint64_t { (wordAt(index) >> 5) & 0xFFFF }
                   | (uint64_t { (wordAt(index + 1) >> 5) & 0xFFFF } << 16);
    REQUIRE(area.has_value());
    // The area begins past the stack arguments: every parameter but the few in registers.
    CHECK(*area >= (Count - 32) * 8);
    CHECK(*area > 0xFF'FFFF);
    CHECK(*area < target->entryAdapterAreaBytes(type));
}

TEST_CASE("Arm64Target.tailBranchesCrossCheckFindsAnUnnamedOne")
{
    // encode()'s cross-check of the lowering's tail branches: a b whose fixup names a function's entry or
    // tail entry, bound by then, is a tail call though the lowering did not name it, and verifyTailBranches()
    // then refuses it under a signing row, as it has no authentication before it. A b to a block label bound
    // at an entry's offset, or to an entry not bound yet, is none; the lowering's own are kept first.
    using isoline::compiler::arm64::Mnemonic;
    using isoline::compiler::machine::BlockId;
    using isoline::compiler::machine::LabelOperand;
    using isoline::compiler::machine::MachineOperand;
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto const functions = std::array { buffer.createLabel(), buffer.createLabel() };
    auto const tailEntries = std::array { buffer.createLabel() };
    auto const block = buffer.createLabel();
    auto const labels =
        isoline::compiler::machine::ModuleLabels { .functions = functions, .tailEntries = tailEntries };
    // An earlier function: its entry and the block label at 0, its tail entry at 4.
    auto const targets = std::array { functions[0], tailEntries[0], block, functions[1] };
    auto const emit = [&](Mnemonic mnemonic, std::span<MachineOperand const> operands) {
        REQUIRE(isoline::compiler::arm64::encode(
                    mnemonic, operands, isoline::compiler::arm64::EncodeLabels { .blocks = targets }, buffer)
                    .has_value());
    };
    constexpr auto NopWord = uint64_t { 0xD503'201F };
    buffer.bind(functions[0]);
    buffer.bind(block);
    buffer.emitLittleEndian(NopWord, 4);
    buffer.bind(tailEntries[0]);
    buffer.emitLittleEndian(NopWord, 4);
    // The function under check, from 8: a b to each target (functions[1] is not bound), then the lowering's.
    constexpr auto Start = uint64_t { 8 };
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { targets.size() }))
    {
        auto const operand = std::array { MachineOperand { LabelOperand { .block = BlockId { index } } } };
        emit(Mnemonic::B, operand);
    }
    auto const named = std::array { uint32_t { 8 } }; // the b to the block label, named by the lowering
    auto const branches = isoline::compiler::arm64::directTailBranchesOf(buffer, Start, labels, named, arena);
    CHECK(std::ranges::equal(branches, std::array { uint32_t { 8 }, uint32_t { 0 }, uint32_t { 4 } }));
    auto const code = std::as_bytes(buffer.bytes()).subspan(Start);
    auto const verified = isoline::compiler::arm64::verifyTailBranches(
        code, branches, {}, isoline::compiler::arm64::hardeningFor(OperatingSystemAbi::SystemV));
    REQUIRE_FALSE(verified.has_value());
    CHECK(verified.error().error == isoline::compiler::arm64::HardeningError::UnauthenticatedTailBranch);
}
