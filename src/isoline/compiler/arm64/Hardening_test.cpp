// SPDX-License-Identifier: Apache-2.0
// arm64's BTI landing pads and PAC return-address signing (P6 Task 12): the per-OS rows and what they place,
// the verifier every encode runs, the shapes read back from the code the Compiler emits for each ABI, and the
// code executed where it runs: under qemu -cpu max (PAC and BTI), -cpu cortex-a53 (neither: every hint a NOP)
// and natively on arm64 Linux.

#include <core/Environment.hpp>
#include <core/Utils.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/testing/CodeBytes.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/HardeningHelper.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::compiler::CompiledCode;
using isoline::compiler::ReturnAddressSigning;
using isoline::compiler::arm64::encodingRow;
using isoline::compiler::arm64::HardeningError;
using isoline::compiler::arm64::HardeningFailure;
using isoline::compiler::arm64::hardeningFor;
using isoline::compiler::arm64::HardeningSite;
using isoline::compiler::arm64::IndirectTarget;
using isoline::compiler::arm64::LandingPads;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::OsHardeningRow;
using isoline::compiler::arm64::OsHardeningTable;
using isoline::compiler::arm64::patternOf;
using isoline::compiler::arm64::placementOf;
using isoline::compiler::arm64::verifyLandingPads;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::testing::codeOf;
using isoline::compiler::machine::testing::putWord;
using isoline::execution::HardwareCapabilityWord;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::compileModule;
using isoline::execution::testing::configFor;
using isoline::execution::testing::HardeningHelperProgram;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::ProcessEnding;
using isoline::execution::testing::runHardeningHelper;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::I32;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

/// Every ABI, in OperatingSystemAbi's order.
constexpr auto Abis =
    std::to_array({ OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows, OperatingSystemAbi::Apple });

/// Every hardening instruction any row places.
constexpr auto HardeningForms =
    std::to_array({ Mnemonic::BtiC, Mnemonic::BtiJ, Mnemonic::Paciasp, Mnemonic::Autiasp });

/// hint #0.
constexpr auto NopWord = uint32_t { 0xD503'201F };

/// The fixed word of @p form.
[[nodiscard]] uint32_t wordOf(Mnemonic form) noexcept
{
    return patternOf(encodingRow(form)).value;
}

/// Whether @p word is one of @p form's.
[[nodiscard]] bool isForm(uint32_t word, Mnemonic form) noexcept
{
    auto const pattern = patternOf(encodingRow(form));
    return (word & pattern.mask) == pattern.value;
}

/// The words of @p bytes.
[[nodiscard]] std::vector<uint32_t> wordsOf(std::span<std::byte const> bytes)
{
    auto words = std::vector<uint32_t> {};
    for (auto const offset: std::views::iota(std::size_t { 0 }, bytes.size() / 4))
        words.push_back(isoline::compiler::arm64::codeWordAt(bytes, offset * 4));
    return words;
}

/// One stretch of a module's code that a blr enters: a function, the trampoline or an entry adapter.
struct CodeRange
{
    uint32_t begin = 0;                                  ///< Its first byte.
    uint32_t end = 0;                                    ///< Past its last byte.
    IndirectTarget kind = IndirectTarget::FunctionEntry; ///< What enters it.
};

/// Every function, the trampoline, every adapter and every typed entry of @p code, in address order, each up
/// to the next, or to the pad before a typed entry. A typed entry is entered as the trampoline is, by a call
/// of the host's.
[[nodiscard]] std::vector<CodeRange> rangesOf(CompiledCode const& code)
{
    auto ranges = std::vector<CodeRange> {};
    for (auto const offset: code.functionOffsets)
        ranges.push_back(CodeRange { .begin = offset, .kind = IndirectTarget::FunctionEntry });
    ranges.push_back(CodeRange { .begin = code.trampolineOffset, .kind = IndirectTarget::Trampoline });
    for (auto const offset: code.adapterOffsets)
        ranges.push_back(CodeRange { .begin = offset, .kind = IndirectTarget::EntryAdapter });
    auto const typedEntries = std::span { code.callTargets }.subspan(1);
    for (auto const offset: typedEntries)
        ranges.push_back(CodeRange { .begin = offset, .kind = IndirectTarget::Trampoline });
    // A typed leaf host adapter is entered by bl, but opens a call target's frame: a landing pad, then signs.
    for (auto const offset: code.hostAdapterOffsets)
        ranges.push_back(CodeRange { .begin = offset, .kind = IndirectTarget::FunctionEntry });
    std::ranges::sort(ranges, {}, &CodeRange::begin);
    for (auto const index: std::views::iota(std::size_t { 0 }, ranges.size()))
        ranges[index].end =
            index + 1 < ranges.size() ? ranges[index + 1].begin : static_cast<uint32_t>(code.code.size());
    for (auto& range: ranges)
        for (auto const& frame: code.frames)
            if (frame.functionOffset > range.begin && frame.functionOffset < range.end
                && isoline::execution::testing::isTypedEntryPad(code, frame))
                range.end = frame.functionOffset;
    return ranges;
}

/// The bytes of @p range of @p code.
[[nodiscard]] std::span<std::byte const> bytesOf(CompiledCode const& code, CodeRange const& range)
{
    return std::span { code.code }.subspan(range.begin, range.end - range.begin);
}

/// @p wat's module compiled for arm64 under @p abi's row.
[[nodiscard]] CompiledCode compiledFor(isoline::validate::ValidatedModule const& module,
                                       OperatingSystemAbi abi)
{
    auto config = configFor(Architecture::Arm64, isoline::runtime::ExecutionMode::Deterministic, {});
    config.target.abi = abi;
    auto const code = compileModule(module, config);
    if (!code)
        UNSCOPED_INFO("refused: " << describe(code.error()));
    REQUIRE(code.has_value());
    return (*code)->compiled();
}

/// A br_table over three targets and its fallback, each returning its own value: 10 + min(index, 3).
constexpr auto Switch = std::string_view { R"((module (func (param i32) (result i32)
  (block (block (block (block (br_table 0 1 2 3 (local.get 0))) (return (i32.const 10)))
    (return (i32.const 11))) (return (i32.const 12))) (i32.const 13)))
)" };

/// The jump-table targets of the one br_table of @p function (Require: one, over @p entries entries), as
/// offsets into it: the table follows its br x17, each entry a target's offset from the table.
[[nodiscard]] std::vector<uint32_t> jumpTargetsOf(std::span<std::byte const> function, std::size_t entries)
{
    auto const words = wordsOf(function);
    auto const br = std::ranges::find_if(words, [](uint32_t word) { return isForm(word, Mnemonic::Br); });
    REQUIRE(br != words.end());
    auto const table = static_cast<std::size_t>(std::ranges::distance(words.begin(), br)) + 1;
    REQUIRE(table + entries <= words.size());
    auto targets = std::vector<uint32_t> {};
    for (auto const entry: std::views::iota(table, table + entries))
        targets.push_back(
            static_cast<uint32_t>(static_cast<int64_t>(table * 4) + std::bit_cast<int32_t>(words[entry])));
    return targets;
}

/// The imm7 of a pre- or post-indexed ldp/stp, in bytes.
[[nodiscard]] int64_t pairOffsetOf(uint32_t word) noexcept
{
    return int64_t { static_cast<int32_t>(word << 10) >> 25 } * 8;
}

/// The module every executed case runs: a br_table, call_indirect through a table, a recursion that traps at
/// depth 40, and one that re-enters the instance through a host import at depth 40 to trap 40 deeper.
constexpr auto Executed = std::string_view { R"((module
  (import "host" "reenter" (func $reenter (param i32)))
  (type $unary (func (param i32) (result i32)))
  (table $t 3 funcref)
  (elem (table $t) (i32.const 0) func $double $square $switch)
  (func $double (type $unary) (i32.add (local.get 0) (local.get 0)))
  (func $square (type $unary) (i32.mul (local.get 0) (local.get 0)))
  (func $switch (type $unary)
    (block (block (block (block (br_table 0 1 2 3 (local.get 0))) (return (i32.const 10)))
      (return (i32.const 11))) (return (i32.const 12))) (i32.const 13))
  (func $dispatch (param i32 i32) (result i32) (call_indirect $t (type $unary) (local.get 1) (local.get 0)))
  (func $deep (param i32)
    (if (i32.eqz (local.get 0)) (then unreachable))
    (call $deep (i32.sub (local.get 0) (i32.const 1))))
  (func $outer (param i32)
    (if (i32.eqz (local.get 0)) (then (call $reenter (i32.const 40)) (return)))
    (call $outer (i32.sub (local.get 0) (i32.const 1)))))
)" };

/// Executed's code indices.
enum class ExecutedFunction : uint8_t
{
    Double,
    Square,
    Switch,
    Dispatch,
    Deep,
    Outer,
};

/// $deep's index in the store's function index space: after the import.
constexpr auto DeepFunctionIndex = uint32_t { 5 };

/// Executed's options: its host import invokes $deep with its argument, through the caller's instance.
[[nodiscard]] InstanceOptions executedOptions()
{
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} },
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& context,
                   std::span<Value const> arguments,
                   std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    auto const& caller = context.store().moduleInstance(*context.callerInstance());
                    auto const again = std::vector<Value> { arguments[0] };
                    return context.invoke(caller.functions[DeepFunctionIndex], again, {});
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    return options;
}

/// One call of an executed case and what it must end with.
struct ExecutedCall
{
    ExecutedFunction function;    ///< What it calls.
    std::vector<Value> arguments; ///< With what.
};

/// Every call the executed cases make, in order: each target of the br_table, each table element and one past
/// the table, the trap at depth 40, the trap 40 deeper behind a host re-entry at depth 40, and a call after
/// the traps.
[[nodiscard]] std::vector<ExecutedCall> executedCalls()
{
    auto calls = std::vector<ExecutedCall> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 5 }))
        calls.push_back({ ExecutedFunction::Switch, { I32 { index } } });
    for (auto const element: std::views::iota(uint32_t { 0 }, uint32_t { 4 }))
        calls.push_back({ ExecutedFunction::Dispatch, { I32 { element }, I32 { 7 } } });
    calls.push_back({ ExecutedFunction::Deep, { I32 { 40 } } });
    calls.push_back({ ExecutedFunction::Outer, { I32 { 40 } } });
    calls.push_back({ ExecutedFunction::Switch, { I32 { 1 } } });
    return calls;
}

/// Runs every executed call on @p instance, each against the reference's outcome.
/// @return How many trapped.
std::size_t runExecutedCalls(CompiledInstance& instance,
                             std::shared_ptr<isoline::validate::ValidatedModule const> const& module)
{
    auto traps = std::size_t { 0 };
    for (auto const& call: executedCalls())
    {
        auto const codeIndex = uint32_t { std::to_underlying(call.function) };
        INFO("function " << codeIndex);
        auto const called = instance.call(codeIndex, call.arguments);
        auto const expected = runReference(module, codeIndex, call.arguments, executedOptions()).outcome;
        CHECK(called == expected);
        if (!called && std::holds_alternative<Trap>(called.error()))
            ++traps;
    }
    return traps;
}

/// Executed compiled for this host's arm64 ABI, sealed by @p memory (the system's when null) and
/// instantiated. On a host that runs no arm64 code the module is still compiled, so that the x86-64 coverage
/// run lowers what only arm64 executes, and the case then skips.
[[nodiscard]] std::unique_ptr<CompiledInstance> executedInstance(
    std::shared_ptr<isoline::validate::ValidatedModule const> const& module,
    isoline::execution::ICodeMemory* memory = nullptr)
{
    auto const config = configFor(Architecture::Arm64, isoline::runtime::ExecutionMode::Deterministic, {});
    if (!hostRuns(Architecture::Arm64))
    {
        REQUIRE(compileModule(*module, config).has_value());
        SKIP("the code is arm64's");
    }
    auto options = executedOptions();
    options.codeMemory = memory;
    auto instance = CompiledInstance::create(module, config, std::move(options));
    if (!instance)
        UNSCOPED_INFO("refused: " << describe(instance.error()));
    REQUIRE(instance.has_value());
    return std::move(*instance);
}

/// The trap @p called ended with; none for any other ending.
[[nodiscard]] std::optional<TrapCode> trapOf(std::expected<std::vector<Value>, Abrupt> const& called)
{
    if (called)
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&called.error());
    if (trap == nullptr)
        return std::nullopt;
    return trap->code;
}

/// Whether the running system reports bit @p bit of hardware-capability word @p word (no where it has no such
/// word).
[[nodiscard]] bool reportsHardwareCapability(isoline::execution::HardwareCapabilityWord word, uint32_t bit)
{
    auto const value = isoline::execution::readHardwareCapabilityWord(word);
    return value.has_value() && ((*value >> bit) & 1U) != 0;
}

/// HWCAP_PACA: bit 30 of AT_HWCAP, address authentication with key A.
constexpr auto HwcapPaca = uint32_t { 30 };

/// HWCAP2_BTI: bit 17 of AT_HWCAP2.
constexpr auto Hwcap2Bti = uint32_t { 17 };

/// How long the hardening helper may run: a module compiled and five calls, under qemu.
constexpr auto HelperDeadline = std::chrono::milliseconds { 60'000 };

/// Whether a lane promises a hardware capability.
enum class Promised : uint8_t
{
    Absent,  ///< The lane's CPU lacks it.
    Present, ///< The lane's CPU has it.
};

/// What one lane running the suite promises of the CPU: ISOLINE_EXPECT_ARM64_HARDENING, which
/// scripts/arm64-cross.sh exports per emulated CPU and the native CI row sets. A promise turns what a case
/// would only log into what it requires, so that a lane whose PAC or BTI silently went missing fails instead
/// of passing vacuously. Unset, nothing is promised (a native run, or a plain ctest), and every case adapts.
struct LanePromiseRow
{
    std::string_view spelling; ///< The variable's value.
    Promised pac;              ///< PAC with key A (HWCAP_PACA).
    Promised bti;              ///< BTI reported (HWCAP2_BTI) and enforced on PROT_BTI pages.
};

/// Every spelling a lane exports.
constexpr auto LanePromiseTable = std::to_array<LanePromiseRow>({
    // qemu -cpu max.
    { .spelling = "pac-bti", .pac = Promised::Present, .bti = Promised::Present },
    // GitHub's Cobalt 100 runners: the kernel reports paca, not bti (Neoverse N2 has BTI, the VM does not
    // expose it), so PAC alone is proven on silicon there.
    { .spelling = "pac", .pac = Promised::Present, .bti = Promised::Absent },
    // qemu -cpu cortex-a53: every hint a NOP.
    { .spelling = "none", .pac = Promised::Absent, .bti = Promised::Absent },
});

/// The row @p environment promises; none where it is unset (Require: a spelling of LanePromiseTable, where it
/// is set).
[[nodiscard]] std::optional<LanePromiseRow> lanePromiseOf(core::Environment const& environment)
{
    auto const value = environment.get("ISOLINE_EXPECT_ARM64_HARDENING");
    if (!value)
        return std::nullopt;
    auto const row =
        std::ranges::find(LanePromiseTable, std::string_view { *value }, &LanePromiseRow::spelling);
    INFO("ISOLINE_EXPECT_ARM64_HARDENING=" << *value);
    REQUIRE(row != LanePromiseTable.end());
    return *row;
}

/// Whether the running system authenticates pointers with key A (HWCAP_PACA).
[[nodiscard]] bool runsPac()
{
    return reportsHardwareCapability(HardwareCapabilityWord::Hwcap, HwcapPaca);
}

/// The processor's capabilities, probed once: what decides whether BTI is enforced and the helper's
/// requirements.
[[nodiscard]] isoline::platform::IHardwareCapabilities const& systemHardware()
{
    static auto const hardware = isoline::platform::makeSystemHardwareCapabilities();
    return *hardware;
}

/// Whether the processor (and the kernel) enforce BTI on pages that ask for it.
[[nodiscard]] bool enforcesBranchTargets()
{
    return systemHardware().branchTargetIdentification() == isoline::platform::CapabilityState::Supported;
}

/// Requires what the lane promises (lanePromiseOf() of the process's environment): each capability present
/// or absent as its row says, BTI's enforcement with its report; where nothing is promised, nothing.
void requireLanePromise()
{
    auto const promise = lanePromiseOf(core::LiveEnvironment {});
    auto const pac = runsPac();
    auto const bti = reportsHardwareCapability(HardwareCapabilityWord::Hwcap2, Hwcap2Bti);
    auto const enforced = enforcesBranchTargets();
    INFO("PAC " << pac << " BTI " << bti << " enforced " << enforced);
    if (!promise)
        return;
    INFO("promised " << promise->spelling);
    REQUIRE(pac == (promise->pac == Promised::Present));
    REQUIRE(bti == (promise->bti == Promised::Present));
    REQUIRE(enforced == (promise->bti == Promised::Present));
}

/// Whether this build has the hardening helper (arm64 Linux): ISOLINE_HARDENING_HELPER names it.
[[nodiscard]] bool hasHardeningHelper() noexcept
{
    return !std::string_view { ISOLINE_HARDENING_HELPER }.empty();
}

} // namespace

TEST_CASE("Arm64Hardening.padsLandTheirSitesBranches")
{
    // What each site's pad must accept, and which forms accept it: the rules the static check over the rows
    // applies, asked at run time too.
    using isoline::compiler::arm64::isPadFor;
    using isoline::compiler::arm64::PadAccepts;
    using isoline::compiler::arm64::padAcceptsAt;
    CHECK(padAcceptsAt(HardeningSite::CallTarget) == PadAccepts::Calls);
    CHECK(padAcceptsAt(HardeningSite::JumpTarget) == PadAccepts::Jumps);
    CHECK_FALSE(padAcceptsAt(HardeningSite::BeforeReturn).has_value());
    CHECK(isPadFor(Mnemonic::BtiC, PadAccepts::Calls));
    CHECK(isPadFor(Mnemonic::Paciasp, PadAccepts::Calls));
    CHECK(isPadFor(Mnemonic::BtiJ, PadAccepts::Jumps));
    CHECK_FALSE(isPadFor(Mnemonic::BtiC, PadAccepts::Jumps));
    CHECK_FALSE(isPadFor(Mnemonic::BtiJ, PadAccepts::Calls));
    CHECK_FALSE(isPadFor(Mnemonic::Autiasp, PadAccepts::Calls));
}

TEST_CASE("Arm64Hardening.tableCoversEveryAbi")
{
    // One row per ABI: SystemV pads and signs; Windows and Apple do neither, and place nothing anywhere.
    REQUIRE(OsHardeningTable.size() == Abis.size());
    for (auto const abi: Abis)
        CHECK(hardeningFor(abi).abi == abi);
    auto const& systemV = hardeningFor(OperatingSystemAbi::SystemV);
    CHECK(systemV.pads == LandingPads::Bti);
    CHECK(systemV.signing == ReturnAddressSigning::KeyASpModifier);
    // Signing's paciasp lands a call in bti c's place; bti j lands every jump-table target.
    CHECK(placementOf(systemV, HardeningSite::CallTarget) == Mnemonic::Paciasp);
    CHECK(placementOf(systemV, HardeningSite::JumpTarget) == Mnemonic::BtiJ);
    CHECK(placementOf(systemV, HardeningSite::BeforeReturn) == Mnemonic::Autiasp);
    for (auto const abi: { OperatingSystemAbi::Windows, OperatingSystemAbi::Apple })
    {
        auto const& row = hardeningFor(abi);
        CHECK(row.pads == LandingPads::None);
        CHECK(row.signing == ReturnAddressSigning::None);
        for (auto const site:
             { HardeningSite::CallTarget, HardeningSite::JumpTarget, HardeningSite::BeforeReturn })
            CHECK_FALSE(placementOf(row, site).has_value());
    }
    // Pads without signing: bti c at a call target, nothing before a return.
    auto const padsOnly = OsHardeningRow { .abi = OperatingSystemAbi::SystemV, .pads = LandingPads::Bti };
    CHECK(placementOf(padsOnly, HardeningSite::CallTarget) == Mnemonic::BtiC);
    CHECK(placementOf(padsOnly, HardeningSite::JumpTarget) == Mnemonic::BtiJ);
    CHECK_FALSE(placementOf(padsOnly, HardeningSite::BeforeReturn).has_value());
    // Signing without pads: paciasp and autiasp, no bti j.
    auto const signOnly = OsHardeningRow { .abi = OperatingSystemAbi::SystemV,
                                           .pads = LandingPads::None,
                                           .signing = ReturnAddressSigning::KeyASpModifier };
    CHECK(placementOf(signOnly, HardeningSite::CallTarget) == Mnemonic::Paciasp);
    CHECK_FALSE(placementOf(signOnly, HardeningSite::JumpTarget).has_value());
}

TEST_CASE("Arm64Hardening.verifierChecksEveryTarget")
{
    // Under a Bti row each target's first word must be a pad accepting its branch: bti c and paciasp a call,
    // bti j a jump-table br. Under a signing row a call target must be paciasp and every ret follow autiasp.
    // Under None nothing is read. Every failure names its word.
    auto const words = std::to_array<uint32_t>({ wordOf(Mnemonic::BtiC),
                                                 wordOf(Mnemonic::BtiJ),
                                                 wordOf(Mnemonic::Paciasp),
                                                 wordOf(Mnemonic::Csdb) });
    auto const code = codeOf(words);
    auto const bti = OsHardeningRow { .abi = OperatingSystemAbi::SystemV, .pads = LandingPads::Bti };
    auto const none = hardeningFor(OperatingSystemAbi::Apple);
    using Targets = std::vector<std::pair<uint32_t, IndirectTarget>>;
    using Labels = std::vector<uint32_t>;
    auto const verify = [&](std::span<std::byte const> bytes,
                            Targets const& targets,
                            OsHardeningRow const& row,
                            Labels const& labels = {}) {
        return verifyLandingPads(bytes, targets, labels, row);
    };
    auto const failure = [](HardeningError error, uint32_t offset) {
        return std::expected<void, HardeningFailure> { std::unexpected {
            HardeningFailure { .error = error, .offset = offset } } };
    };
    CHECK(verify(code,
                 Targets { { 0, IndirectTarget::FunctionEntry },
                           { 4, IndirectTarget::JumpTableTarget },
                           { 8, IndirectTarget::Trampoline },
                           { 0, IndirectTarget::EntryAdapter } },
                 bti)
              .has_value());
    CHECK(verify(code, Targets { { 12, IndirectTarget::FunctionEntry } }, bti)
          == failure(HardeningError::MissingLandingPad, 12));
    CHECK(verify(code, Targets { { 4, IndirectTarget::FunctionEntry } }, bti)
          == failure(HardeningError::WrongLandingPadKind, 4));
    CHECK(verify(code, Targets { { 0, IndirectTarget::JumpTableTarget } }, bti)
          == failure(HardeningError::WrongLandingPadKind, 0));
    CHECK(verify(code, Targets { { 8, IndirectTarget::JumpTableTarget } }, bti)
          == failure(HardeningError::WrongLandingPadKind, 8));
    CHECK(verify(code, Targets { { 12, IndirectTarget::FunctionEntry } }, none).has_value());
    // Signing: bti c lands the call but signs nothing.
    auto const& systemV = hardeningFor(OperatingSystemAbi::SystemV);
    CHECK(verify(code,
                 Targets { { 8, IndirectTarget::Trampoline }, { 4, IndirectTarget::JumpTableTarget } },
                 systemV)
              .has_value());
    CHECK(verify(code, Targets { { 0, IndirectTarget::FunctionEntry } }, systemV)
          == failure(HardeningError::UnsignedReturn, 0));
    // A ret must follow autiasp directly: one that follows anything else, or starts the code, fails.
    auto const returns = std::to_array<uint32_t>({ wordOf(Mnemonic::Ret),
                                                   wordOf(Mnemonic::Paciasp),
                                                   wordOf(Mnemonic::Autiasp),
                                                   wordOf(Mnemonic::Ret),
                                                   wordOf(Mnemonic::Csdb),
                                                   wordOf(Mnemonic::Ret) });
    auto const returning = codeOf(returns);
    CHECK(verify(returning, Targets {}, systemV) == failure(HardeningError::UnsignedReturn, 0));
    CHECK(verify(std::span { returning }.subspan(4), Targets {}, systemV)
          == failure(HardeningError::UnsignedReturn, 16));
    CHECK(verify(std::span { returning }.subspan(4, 12), Targets {}, systemV).has_value());
    CHECK(verify(returning, Targets {}, bti).has_value());
    // A label at a ret lets a branch return without authenticating: under a signing row it fails, naming
    // the ret. A label at the autiasp before it, or at the code's end, binds no ret; without signing a ret
    // asks nothing.
    auto const authenticated = std::span { returning }.subspan(4, 12);
    CHECK(verify(authenticated, Targets {}, systemV, Labels { 0, 8 })
          == failure(HardeningError::UnsignedReturn, 8));
    CHECK(verify(authenticated, Targets {}, systemV, Labels { 0, 4, 12 }).has_value());
    CHECK(verify(authenticated, Targets {}, bti, Labels { 8 }).has_value());
}

TEST_CASE("Arm64Hardening.verifierRejectsAMissingPad")
{
    // The br_table function compiled under SystemV's row passes; with one target's bti j stripped (a nop in
    // its place) it fails naming that target's offset, and with bti c in its place it names the wrong kind.
    auto const code = compiledFor(*moduleOf(Switch), OperatingSystemAbi::SystemV);
    auto const ranges = rangesOf(code);
    auto const function = std::ranges::find(ranges, IndirectTarget::FunctionEntry, &CodeRange::kind);
    REQUIRE(function != ranges.end());
    auto bytes = std::vector<std::byte>(bytesOf(code, *function).begin(), bytesOf(code, *function).end());
    // br_table 0 1 2 3: three targets and the fallback.
    auto const jumpTargets = jumpTargetsOf(bytes, 4);
    auto targets = std::vector<std::pair<uint32_t, IndirectTarget>> { { 0, IndirectTarget::FunctionEntry } };
    for (auto const target: jumpTargets)
        targets.emplace_back(target, IndirectTarget::JumpTableTarget);
    auto const& row = hardeningFor(OperatingSystemAbi::SystemV);
    REQUIRE(verifyLandingPads(bytes, targets, {}, row).has_value());
    for (auto const target: jumpTargets)
    {
        INFO("target " << target);
        CHECK(isoline::compiler::arm64::codeWordAt(bytes, target) == wordOf(Mnemonic::BtiJ));
        auto stripped = bytes;
        putWord(stripped, target, NopWord);
        auto const missing = verifyLandingPads(stripped, targets, {}, row);
        REQUIRE_FALSE(missing.has_value());
        CHECK(missing.error()
              == HardeningFailure { .error = HardeningError::MissingLandingPad, .offset = target });
        auto const callPad = wordOf(Mnemonic::BtiC);
        putWord(stripped, target, callPad);
        auto const wrong = verifyLandingPads(stripped, targets, {}, row);
        REQUIRE_FALSE(wrong.has_value());
        CHECK(wrong.error()
              == HardeningFailure { .error = HardeningError::WrongLandingPadKind, .offset = target });
    }
}

TEST_CASE("Arm64Hardening.everyIndirectTargetHasALandingPad")
{
    // The committed spec binaries of control flow and calls, compiled under every ABI's row: every function,
    // adapter and the trampoline passes the verifier (encode() verified every jump table's targets besides);
    // SystemV's code starts each with paciasp and holds bti j; Windows' and Apple's hold no hardening
    // instruction at all.
    auto const corpus = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "spec" / "wasm3" / "core";
    auto binaries = std::vector<std::filesystem::path> {};
    for (auto const directory: { "br_table", "call_indirect", "call", "return", "fac", "switch", "traps" })
        for (auto const& entry: std::filesystem::directory_iterator { corpus / directory })
            if (entry.is_regular_file() && entry.path().extension() == ".wasm")
                binaries.push_back(entry.path());
    std::ranges::sort(binaries);
    for (auto const abi: Abis)
    {
        auto const& row = hardeningFor(abi);
        auto compiled = std::size_t { 0 };
        auto jumpPads = std::size_t { 0 };
        for (auto const& path: binaries)
        {
            auto const bytes = core::platform::NativeFileSystem::instance().readFile(path);
            REQUIRE(bytes.has_value());
            auto const loaded = isoline::validate::ValidatedModule::load(std::as_bytes(std::span { *bytes }),
                                                                         isoline::FeatureSet::all(),
                                                                         isoline::binary::DecodeLimits {});
            if (!loaded)
                continue;
            auto config = configFor(Architecture::Arm64, isoline::runtime::ExecutionMode::Deterministic, {});
            config.target.abi = abi;
            auto const code = compileModule(**loaded, config);
            if (!code)
                continue;
            INFO(path.string() << " abi " << static_cast<int>(abi));
            ++compiled;
            auto const& compiledCode = (*code)->compiled();
            for (auto const& range: rangesOf(compiledCode))
            {
                INFO("range " << range.begin << ".." << range.end);
                auto const target = std::to_array({ std::pair { uint32_t { 0 }, range.kind } });
                auto const verified = verifyLandingPads(bytesOf(compiledCode, range), target, {}, row);
                if (!verified)
                    UNSCOPED_INFO("failure " << static_cast<int>(verified.error().error) << " at "
                                             << verified.error().offset);
                CHECK(verified.has_value());
                auto const words = wordsOf(bytesOf(compiledCode, range));
                REQUIRE_FALSE(words.empty());
                if (abi == OperatingSystemAbi::SystemV)
                {
                    CHECK(words.front() == wordOf(Mnemonic::Paciasp));
                    jumpPads += static_cast<std::size_t>(std::ranges::count(words, wordOf(Mnemonic::BtiJ)));
                    continue;
                }
                for (auto const form: HardeningForms)
                    CHECK(std::ranges::count(words, wordOf(form)) == 0);
            }
        }
        CHECK(compiled > 0);
        CHECK((jumpPads > 0) == (abi == OperatingSystemAbi::SystemV));
    }
}

TEST_CASE("Arm64Hardening.signedFramesAuthenticate")
{
    // Under SystemV's row (KeyASpModifier) every function, adapter and the trampoline signs first: paciasp is
    // its first word, before sp moves. Every ret follows autiasp directly, and autiasp follows the ldp x29,
    // x30 that pops exactly what the range's first stp x29, x30 pushed, so that sp is the one paciasp signed
    // against. The trampoline's trap exit returns through the same autiasp (the one ret it has).
    CHECK(hardeningFor(OperatingSystemAbi::SystemV).signing == ReturnAddressSigning::KeyASpModifier);
    auto const code = compiledFor(*moduleOf(Executed), OperatingSystemAbi::SystemV);
    auto const ranges = rangesOf(code);
    for (auto const& range: ranges)
    {
        INFO("range " << range.begin << ".." << range.end << " kind " << static_cast<int>(range.kind));
        auto const words = wordsOf(bytesOf(code, range));
        REQUIRE(words.size() > 2);
        CHECK(words[0] == wordOf(Mnemonic::Paciasp));
        auto const push =
            std::ranges::find_if(words, [](uint32_t word) { return isForm(word, Mnemonic::StpXPreIndex); });
        REQUIRE(push != words.end());
        CHECK((*push & 0x1F) == 29); // stp x29, x30, [sp, #-N]!
        CHECK(((*push >> 10) & 0x1F) == 30);
        CHECK(((*push >> 5) & 0x1F) == 31);
        auto returns = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, words.size()))
        {
            if (words[index] == wordOf(Mnemonic::Autiasp))
            {
                REQUIRE(index + 1 < words.size());
                CHECK(words[index + 1] == wordOf(Mnemonic::Ret));
                REQUIRE(index > 0);
                auto const pop = words[index - 1];
                CHECK(isForm(pop, Mnemonic::LdpXPostIndex));
                CHECK((pop & 0x1F) == 29);
                CHECK(((pop >> 10) & 0x1F) == 30);
                CHECK(pairOffsetOf(pop) == -pairOffsetOf(*push));
            }
            if (words[index] != wordOf(Mnemonic::Ret))
                continue;
            ++returns;
            REQUIRE(index > 0);
            CHECK(words[index - 1] == wordOf(Mnemonic::Autiasp));
        }
        CHECK(returns >= 1);
        if (range.kind == IndirectTarget::Trampoline)
            CHECK(returns == 1);
    }
}

TEST_CASE("Arm64Hardening.trapFromDepthAuthenticates")
{
    // Executed: a trap at call depth 40 returns through the trampoline's trap exit, whose autiasp
    // authenticates because sp is reset to entryStackPointer, the sp the trampoline signed against; so does a
    // trap 40 frames deeper behind a host re-entry at depth 40, through both trampolines. Every frame between
    // signed its return address and is dropped unauthenticated. Under PAC (qemu -cpu max, Cobalt 100) a wrong
    // sp would fail the authentication and fault: here the trap ends as a Trap, and the instance runs again.
    // Where the lane promises PAC (qemu -cpu max) it is required, so that this case cannot pass for want of
    // it; misSignedFramesDieWherePacRuns proves the authentication would fault.
    auto const module = moduleOf(Executed);
    auto instance = executedInstance(module);
    requireLanePromise();
    CHECK(
        trapOf(instance->call(std::to_underlying(ExecutedFunction::Deep), std::vector<Value> { I32 { 40 } }))
        == TrapCode::Unreachable);
    CHECK(
        trapOf(instance->call(std::to_underlying(ExecutedFunction::Outer), std::vector<Value> { I32 { 40 } }))
        == TrapCode::Unreachable);
    CHECK(instance->call(std::to_underlying(ExecutedFunction::Switch), std::vector<Value> { I32 { 2 } })
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 12 } } });
}

TEST_CASE("Arm64Hardening.landingPadsHoldUnderPlatformSealing")
{
    // Where the system enforces BTI (HWCAP2_BTI: qemu -cpu max, native arm64 Linux), the system's code memory
    // seals the code, which asks for its pads (CompiledCode::branchTargets), with PROT_BTI, and it runs every
    // executed call, each as the reference ends it; and the hardening helper runs its br_table program
    // padded, then dies by a signal (not a Require's abort) once its bti j pads are stripped: the enforcement
    // bites, and so the pads are what keeps the code running. Which signal is not asserted (BTI and a core's
    // other faults differ). Where the lane promises BTI (qemu -cpu max) it is required: the case cannot skip
    // there. The system code memory is P7's PlatformCodeMemory, sealing with ArmBti; a kernel that refuses
    // PROT_BTI as unknown (EINVAL) leaving the seal unenforced, not failed, is that memory's own row, with a
    // fake kernel (PlatformCodeMemory.branchTargetRows).
    auto const module = moduleOf(Executed);
    requireLanePromise();
    // Every Linux row's code asks for its pads, enforced or not.
    CHECK(compiledFor(*module, OperatingSystemAbi::SystemV).branchTargets
          == isoline::compiler::BranchTargetEnforcement::ArmBti);
    if (!enforcesBranchTargets())
    {
        // Nothing is enforced here, and no helper runs.
        CHECK_FALSE(
            runHardeningHelper(
                ISOLINE_HARDENING_HELPER, HardeningHelperProgram::Padded, HelperDeadline, systemHardware())
                .has_value());
        SKIP("BTI is not enforced here");
    }
    auto instance = executedInstance(module, &isoline::execution::testing::systemCodeMemory());
    CHECK(instance->code().branchTargets() == isoline::execution::BranchTargetState::Enforced);
    CHECK(runExecutedCalls(*instance, module) == 3);
    auto const padded = runHardeningHelper(
        ISOLINE_HARDENING_HELPER, HardeningHelperProgram::Padded, HelperDeadline, systemHardware());
    REQUIRE(padded.has_value());
    CHECK(padded->ending == ProcessEnding::Exited);
    CHECK(padded->code == 0);
    auto const padless = runHardeningHelper(
        ISOLINE_HARDENING_HELPER, HardeningHelperProgram::Padless, HelperDeadline, systemHardware());
    REQUIRE(padless.has_value());
    INFO("ending " << static_cast<int>(padless->ending) << " code " << padless->code);
    CHECK(padless->ending == ProcessEnding::Signaled);
    CHECK(padless->code != SIGABRT);
}

TEST_CASE("Arm64Hardening.hintsRunOnBaselineCores")
{
    // The hardened code runs where the CPU has neither PAC nor BTI (qemu -cpu cortex-a53, ARMv8.0): every
    // hint is a NOP there, so the same calls end as the reference ends them, traps included.
    auto const module = moduleOf(Executed);
    auto instance = executedInstance(module);
    requireLanePromise();
    // The code holds what the host's row places: SystemV's paciasp on Linux.
    auto const& code = instance->code().compiled();
    if (auto const sign = placementOf(hardeningFor(code.config.target.abi), HardeningSite::CallTarget))
        CHECK(std::ranges::count(wordsOf(code.code), wordOf(*sign)) > 0);
    CHECK(runExecutedCalls(*instance, module) == 3);
}

TEST_CASE("Arm64Hardening.misSignedFramesDieWherePacRuns")
{
    // The control that PAC authentication executes at all: the hardening helper's mis-signed program, whose
    // every paciasp is replaced by paciaz (key A against 0, not sp), dies where PAC runs (HWCAP_PACA: qemu
    // -cpu max), by SIGILL where FEAT_FPAC faults autiasp itself or by SIGSEGV where autiasp poisons x30 and
    // the ret faults; where every hint is a NOP (qemu -cpu cortex-a53) the same program runs and exits 0.
    // Without it trapFromDepthAuthenticates would pass as well on a core that authenticates nothing.
    if (!hasHardeningHelper())
        SKIP("no hardening helper here: it runs on arm64 Linux");
    requireLanePromise();
    auto const ended = runHardeningHelper(
        ISOLINE_HARDENING_HELPER, HardeningHelperProgram::MisSigned, HelperDeadline, systemHardware());
    REQUIRE(ended.has_value());
    INFO("PAC " << runsPac() << " ending " << static_cast<int>(ended->ending) << " code " << ended->code);
    if (runsPac())
    {
        CHECK(ended->ending == ProcessEnding::Signaled);
        CHECK((ended->code == SIGILL || ended->code == SIGSEGV));
        return;
    }
    CHECK(ended->ending == ProcessEnding::Exited);
    CHECK(ended->code == 0);
}

TEST_CASE("Arm64Hardening.helperPastItsDeadlineIsKilled")
{
    // A helper that never ends (a wild branch into a loop) fails its case instead of hanging the suite: the
    // stalled program outlives a short deadline and is killed.
    if (!hasHardeningHelper())
        SKIP("no hardening helper here: it runs on arm64 Linux");
    auto const ended = runHardeningHelper(ISOLINE_HARDENING_HELPER,
                                          HardeningHelperProgram::Stalled,
                                          std::chrono::milliseconds { 500 },
                                          systemHardware());
    REQUIRE(ended.has_value());
    CHECK(ended->ending == ProcessEnding::TimedOut);
}

namespace
{

/// Tail calls of every form under the host's row: chains through a table, a reference and the function
/// itself, and a chain of signed frames 40 deep below them whose last one traps (P5b Decision D7).
constexpr auto TailCalls = std::string_view { R"((module
  (type $step (func (param i32) (result i32)))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $indirect)
  (elem declare func $reference)
  (func $indirect (type $step)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 1))
      (else (return_call_indirect $t (type $step) (i32.sub (local.get 0) (i32.const 1)) (i32.const 0)))))
  (func $reference (type $step)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 2))
      (else (return_call_ref $step (i32.sub (local.get 0) (i32.const 1)) (ref.func $reference)))))
  (func $direct (type $step)
    (if (result i32) (i32.eqz (local.get 0)) (then (unreachable))
      (else (return_call $direct (i32.sub (local.get 0) (i32.const 1))))))
  (func $deep (param $depth i32) (param $tail i32) (result i32)
    (if (result i32) (i32.eqz (local.get $depth))
      (then (return_call_indirect $t (type $step) (local.get $tail) (i32.const 0)))
      (else (i32.add (call $deep (i32.sub (local.get $depth) (i32.const 1)) (local.get $tail)) (i32.const 1)))))
  (func $deepTrap (param $depth i32) (result i32)
    (if (result i32) (i32.eqz (local.get $depth)) (then (return_call $direct (i32.const 40)))
      (else (i32.add (call $deepTrap (i32.sub (local.get $depth) (i32.const 1))) (i32.const 1)))))
  ;; Tail calls that pass more stack arguments than came in ($grow: none in, four words out) and fewer
  ;; ($wide: four words in, none out), directly and through a table: x30 is authenticated away from the
  ;; entry's sp there (autia1716 against sp + totalBytes in x16), which register-only tail calls never reach.
  (type $wide (func (param i32 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i32)))
  (table $w 2 funcref)
  (elem (table $w) (i32.const 0) func $growThroughTable $wideThroughTable)
  (func $grow (type $step)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 7))
      (else (return_call $wide (i32.sub (local.get 0) (i32.const 1)) (i64.const 1) (i64.const 2) (i64.const 3)
              (i64.const 4) (i64.const 5) (i64.const 6) (i64.const 7) (i64.const 8) (i64.const 9) (i64.const 10)
              (i64.const 11)))))
  (func $wide (type $wide)
    (if (i64.ne (i64.add (local.get 8) (local.get 11)) (i64.const 19)) (then (unreachable)))
    (return_call $grow (local.get 0)))
  (func $growThroughTable (type $step)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 8))
      (else (return_call_indirect $w (type $wide) (i32.sub (local.get 0) (i32.const 1)) (i64.const 1)
              (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5) (i64.const 6) (i64.const 7) (i64.const 8)
              (i64.const 9) (i64.const 10) (i64.const 11) (i32.const 1)))))
  (func $wideThroughTable (type $wide)
    (if (i64.ne (i64.add (local.get 8) (local.get 11)) (i64.const 19)) (then (unreachable)))
    (return_call_indirect $w (type $step) (local.get 0) (i32.const 0)))
  (func $deepWide (param $depth i32) (param $n i32) (result i32)
    (if (result i32) (i32.eqz (local.get $depth))
      (then (i32.add (call $grow (local.get $n)) (call $growThroughTable (local.get $n))))
      (else (i32.add (call $deepWide (i32.sub (local.get $depth) (i32.const 1)) (local.get $n)) (i32.const 1)))))
))" };

/// TailCalls compiled under the host's row, sealed by @p memory (the system's for BTI enforcement).
[[nodiscard]] std::unique_ptr<CompiledInstance> tailCallInstance(
    isoline::execution::ICodeMemory* memory = nullptr)
{
    auto const module = moduleOf(TailCalls);
    auto const config = configFor(Architecture::Arm64, isoline::runtime::ExecutionMode::Deterministic, {});
    if (!hostRuns(Architecture::Arm64))
    {
        REQUIRE(compileModule(*module, config).has_value());
        SKIP("the code is arm64's");
    }
    auto options = isoline::execution::testing::InstanceOptions {};
    options.codeMemory = memory;
    auto instance = CompiledInstance::create(module, config, std::move(options));
    if (!instance)
        UNSCOPED_INFO("refused: " << describe(instance.error()));
    REQUIRE(instance.has_value());
    return std::move(*instance);
}

} // namespace

TEST_CASE("Arm64TailCall.indirectTargetAcceptsTheLandingPad")
{
    // Where BTI is enforced (qemu -cpu max, arm64 Linux with BTI), a tail call through a row or a reference
    // lands on the callee's entry by br x16, BTYPE 01, which its paciasp (an implicit bti c) accepts: the
    // chains run, sealed PROT_BTI, without SIGILL. A br through any other register (x9: BTYPE 11) would die
    // here. Where nothing is enforced (macOS, Windows, qemu -cpu cortex-a53) it skips: the code's shape is
    // Arm64TailCall.branchesThroughX16's, read on every host.
    requireLanePromise();
    if (!enforcesBranchTargets())
    {
        std::ignore = tailCallInstance();
        SKIP("BTI is not enforced here: run under scripts/arm64-cross.sh --cpu max");
    }
    auto instance = tailCallInstance(&isoline::execution::testing::systemCodeMemory());
    CHECK(instance->code().branchTargets() == isoline::execution::BranchTargetState::Enforced);
    CHECK(instance->call(0, std::vector<Value> { I32 { 1'000 } })
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 1 } } });
    CHECK(instance->call(1, std::vector<Value> { I32 { 1'000 } })
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 2 } } });
    CHECK(instance->call(3, std::vector<Value> { I32 { 40 }, I32 { 1'000 } })
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 41 } } });
    // With stack arguments: br x16 through the table there too.
    CHECK(instance->call(9, std::vector<Value> { I32 { 40 }, I32 { 1'000 } })
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 40 + 7 + 8 } } });
}

TEST_CASE("Arm64TailCall.authenticatesBeforeBranching")
{
    // Each tail call authenticates x30 by autiasp at the sp its entry signed against, before sp moves to the
    // callee's entry, whose paciasp signs it again: a chain of signed frames 40 deep whose last one
    // tail-calls 40 times and returns unwinds through every ret, and one whose chain traps at its end leaves
    // through the trap exit; the instance runs on. Under PAC (qemu -cpu max, required where the lane promises
    // it) a wrong sp would poison x30 and fault (FPAC at the autiasp, else at a ret); where every hint is a
    // NOP the same calls run, and Arm64TailCall.branchesThroughX16 reads the order on every host. The
    // stack-argument chains ($deepWide) authenticate by autia1716 against sp + totalBytes in x16 instead
    // (#79's review): only a PAC lane (Linux under qemu -cpu max) executes that check, as Apple's row signs
    // nothing; Arm64TailCall.authenticatesAwayFromTheEntry reads its modifier on every host.
    auto instance = tailCallInstance();
    requireLanePromise();
    INFO("PAC " << runsPac());
    for ([[maybe_unused]] auto const round: { 0, 1 })
    {
        CHECK(instance->call(3, std::vector<Value> { I32 { 40 }, I32 { 40 } })
              == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 41 } } });
        CHECK(trapOf(instance->call(4, std::vector<Value> { I32 { 40 } })) == TrapCode::Unreachable);
        // Under 40 signed frames, chains that grow and shrink the stack-argument area (autia1716 against
        // the entry's sp in x16, then sp straight to the callee's entry), directly and through a table.
        CHECK(instance->call(9, std::vector<Value> { I32 { 40 }, I32 { 41 } })
              == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 40 + 7 + 8 } } });
    }
}

TEST_CASE("Arm64Exceptions.walkerStripsSignedReturnAddresses")
{
    // P5b Decision D18: under PAC (the SystemV row signs every frame's return address with paciasp; qemu
    // -cpu max, Cobalt 100) each frame record the unwinder walks holds a signed return address, which it
    // strips (xpaclri) before it looks it up in the code index: a throw from three frames down, caught at the
    // top, then rethrown from there and caught again. Unstripped, the lookup finds no code and the walk's
    // invariant ends the process. Where the lane promises PAC it is required; elsewhere (Apple's row signs
    // nothing) the case runs unsigned, and FrameWalker.stripsAForgedSignedReturnAddress strips a forged code.
    constexpr auto Wat = std::string_view { R"((module
  (tag $e (param i32))
  (func $bottom (param i32) (throw $e (local.get 0)))
  (func $middle (param i32) (call $bottom (i32.add (local.get 0) (i32.const 1))))
  (func $top (param i32) (call $middle (i32.add (local.get 0) (i32.const 1))))
  (func (param i32) (result i32) (local $caught exnref)
    (block $outer (result i32)
      (try_table (catch $e $outer)
        (block $h (result i32 exnref)
          (try_table (catch_ref $e $h) (call $top (local.get 0)))
          (unreachable))
        (local.set $caught)
        (drop)
        (throw_ref (local.get $caught)))
      (unreachable)))
))" };
    auto const module = moduleOf(Wat);
    auto const config = configFor(Architecture::Arm64, isoline::runtime::ExecutionMode::Deterministic, {});
    if (!hostRuns(Architecture::Arm64))
    {
        REQUIRE(compileModule(*module, config).has_value());
        SKIP("the code is arm64's");
    }
    auto instance = CompiledInstance::create(module, config);
    REQUIRE(instance.has_value());
    requireLanePromise();
    if (!runsPac())
        SKIP("no frame signs its return address here: FrameWalker.stripsAForgedSignedReturnAddress strips "
             "one");
    CHECK((*instance)->call(3, std::vector<Value> { I32 { 40 } })
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 42 } } });
}
