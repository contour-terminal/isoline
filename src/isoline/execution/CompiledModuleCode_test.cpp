// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/FaultHandlerAccess.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::execution::CodeMemoryError;
using isoline::execution::CompiledModuleCode;
using isoline::execution::FaultHandler;
using isoline::execution::FaultHandlerConfig;
using isoline::execution::ICodeMemory;
using isoline::execution::ISealedCode;
using isoline::execution::testing::FaultHandlerAccess;

namespace
{

/// A layout every system's pages divide.
constexpr auto Layout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                         .guardBytes = uint64_t { 1 } << 16 };

/// A guard-page module with one access: one fault site.
constexpr auto OneAccess = R"((module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0)))))";

/// The fault handler installed on @p interception, with x86-64's pinned registers (a named function: GCC 14
/// cannot parse a Catch2 assertion in a lambda that initializes a member).
[[nodiscard]] std::shared_ptr<FaultHandler> installedOn(
    isoline::platform::testing::FakeFaultInterception& interception)
{
    auto const* const row =
        isoline::compiler::machine::targetRowOf(isoline::compiler::machine::Architecture::X64);
    REQUIRE(row != nullptr);
    auto installed = FaultHandler::install(
        FaultHandlerConfig { .maxCodeRegions = 1, .roles = row->registerRoles }, interception);
    REQUIRE(installed.has_value());
    return std::move(*installed);
}

/// A fault handler on a fake interception, with x86-64's pinned registers: registration without a signal.
struct FakeHandler
{
    isoline::platform::testing::FakeFaultInterception interception {};
    std::shared_ptr<FaultHandler> handler = installedOn(interception);
};

/// Sealed code that records, when it is unmapped, whether its code was still registered.
class RecordingSealedCode final: public ISealedCode
{
  public:
    RecordingSealedCode(std::unique_ptr<ISealedCode> inner,
                        std::shared_ptr<FaultHandler const> handler,
                        std::vector<std::string>& log):
        _inner { std::move(inner) }, _handler { std::move(handler) }, _log { &log }
    {
    }

    RecordingSealedCode(RecordingSealedCode const&) = delete;
    RecordingSealedCode(RecordingSealedCode&&) = delete;
    RecordingSealedCode& operator=(RecordingSealedCode const&) = delete;
    RecordingSealedCode& operator=(RecordingSealedCode&&) = delete;

    ~RecordingSealedCode() override
    {
        auto const begin = reinterpret_cast<std::uintptr_t>(_inner->code().data());
        _log->emplace_back(
            FaultHandlerAccess::regionAt(*_handler, begin).has_value() ? "unmap while registered" : "unmap");
    }

    [[nodiscard]] std::span<std::byte const> code() const noexcept override { return _inner->code(); }

    [[nodiscard]] isoline::execution::BranchTargetState branchTargets() const noexcept override
    {
        return _inner->branchTargets();
    }

    void synchronizeThisThread() const noexcept override { _inner->synchronizeThisThread(); }

  private:
    std::unique_ptr<ISealedCode> _inner;
    std::shared_ptr<FaultHandler const> _handler;
    std::vector<std::string>* _log;
};

/// The system's code memory, its sealed code recording its unmap.
class RecordingCodeMemory final: public ICodeMemory
{
  public:
    RecordingCodeMemory(std::shared_ptr<FaultHandler const> handler, std::vector<std::string>& log):
        _handler { std::move(handler) }, _log { &log }
    {
    }

    [[nodiscard]] std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> seal(
        isoline::execution::SealRequest const& request) override
    {
        return isoline::execution::testing::systemCodeMemory().seal(request).transform(
            [this](std::unique_ptr<ISealedCode> sealed) {
                return std::unique_ptr<ISealedCode> { std::make_unique<RecordingSealedCode>(
                    std::move(sealed), _handler, *_log) };
            });
    }

  private:
    std::shared_ptr<FaultHandler const> _handler;
    std::vector<std::string>* _log;
};

/// Guard-page code of OneAccess, compiled and sealed once, as a test seals it again.
[[nodiscard]] std::shared_ptr<isoline::compiler::CompiledCode const> guardCode(
    std::shared_ptr<FaultHandler> const& handler)
{
    auto const sealed = isoline::execution::testing::compileModule(
        *isoline::execution::testing::moduleOf(OneAccess),
        isoline::execution::testing::compileOnlyGuardConfig(isoline::runtime::ExecutionMode::Deterministic,
                                                            Layout),
        handler);
    REQUIRE(sealed.has_value());
    return std::make_shared<isoline::compiler::CompiledCode const>((*sealed)->compiled());
}

} // namespace

TEST_CASE("CompiledModuleCode.teardownOrder")
{
    // Registered before it is handed out, at its sites and trap exit; on the way out unregistered before it
    // is unmapped, so that no fault ever classifies against code that is gone. (No unwind table is registered
    // on this chain's platforms yet: Task 4 adds its deletion between the two.)
    if (isoline::platform::ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be sealed on this platform");
    auto const fake = FakeHandler {};
    auto const code = guardCode(fake.handler);
    REQUIRE_FALSE(code->faultSites.empty());
    auto log = std::vector<std::string> {};
    auto memory = RecordingCodeMemory { fake.handler, log };
    {
        auto const module = CompiledModuleCode::create(code, memory, fake.handler, {});
        REQUIRE(module.has_value());
        auto const begin = reinterpret_cast<std::uintptr_t>((*module)->at(0));
        auto const region = FaultHandlerAccess::regionAt(*fake.handler, begin);
        REQUIRE(region.has_value());
        CHECK(region->begin == begin);
        CHECK(region->end == begin + code->code.size());
        CHECK(region->sites.data() == code->faultSites.data());
        CHECK(region->layout == Layout);
        CHECK(code->trapExitOffset > code->trampolineOffset);
        CHECK(log.empty());
    }
    CHECK(log == std::vector<std::string> { "unmap" });
}

TEST_CASE("CompiledModuleCode.fullRegistryRefusesTheCode")
{
    // A handler holding as much code as it may: the second module's code is refused with RegistryFull, and
    // unmapped again rather than handed out unregistered.
    if (isoline::platform::ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be sealed on this platform");
    auto const fake = FakeHandler {};
    auto const code = guardCode(fake.handler);
    auto log = std::vector<std::string> {};
    auto memory = RecordingCodeMemory { fake.handler, log };
    auto const first = CompiledModuleCode::create(code, memory, fake.handler, {});
    REQUIRE(first.has_value());
    auto const second = CompiledModuleCode::create(code, memory, fake.handler, {});
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error() == CodeMemoryError::RegistryFull);
    CHECK(log == std::vector<std::string> { "unmap" });
}

TEST_CASE("CompiledModuleCode.explicitCodeRegistersNothing")
{
    // Explicit code installs nothing and registers nothing, whatever handler is around.
    if (isoline::platform::ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be sealed on this platform");
    auto const fake = FakeHandler {};
    auto const sealed = isoline::execution::testing::compileModule(
        *isoline::execution::testing::moduleOf(OneAccess),
        isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Deterministic, {}),
        fake.handler);
    REQUIRE(sealed.has_value());
    CHECK((*sealed)->compiled().faultSites.empty());
    CHECK_FALSE(
        FaultHandlerAccess::regionAt(*fake.handler, reinterpret_cast<std::uintptr_t>((*sealed)->at(0)))
            .has_value());
}

TEST_CASE("CompiledModuleCode.guardCodeWithoutSitesTakesNoSlot")
{
    // Guard-page code that accesses no memory has no fault to turn into a trap: it takes no slot, so a full
    // registry still seals it, and a module with sites still registers after it.
    if (isoline::platform::ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be sealed on this platform");
    auto const fake = FakeHandler {};
    auto const config = isoline::execution::testing::compileOnlyGuardConfig(
        isoline::runtime::ExecutionMode::Deterministic, Layout);
    auto const noAccess = isoline::execution::testing::compileModule(
        *isoline::execution::testing::moduleOf("(module (memory 1) (func (result i32) (i32.const 7)))"),
        config,
        fake.handler);
    REQUIRE(noAccess.has_value());
    CHECK((*noAccess)->compiled().faultSites.empty());
    CHECK_FALSE(isoline::execution::needsRegistration((*noAccess)->compiled()));
    CHECK_FALSE(
        FaultHandlerAccess::regionAt(*fake.handler, reinterpret_cast<std::uintptr_t>((*noAccess)->at(0)))
            .has_value());
    auto const withSites = isoline::execution::testing::compileModule(
        *isoline::execution::testing::moduleOf(OneAccess), config, fake.handler);
    REQUIRE(withSites.has_value());
    CHECK(isoline::execution::needsRegistration((*withSites)->compiled()));
    CHECK(FaultHandlerAccess::regionAt(*fake.handler, reinterpret_cast<std::uintptr_t>((*withSites)->at(0)))
              .has_value());
}

TEST_CASE("CompiledModuleCode.sealsTheLandingPadsItCarries")
{
    // The pads the compiled code carries are what the seal is asked to enforce, and what the module reports
    // is the sealed code's state: a property of the sealing, which the platform decides.
    if (isoline::platform::ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be sealed on this platform");
    using isoline::execution::BranchTargetEnforcement;
    using isoline::execution::BranchTargetState;
    auto const config =
        isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Deterministic, {});
    auto const sealed = isoline::execution::testing::compileModule(
        *isoline::execution::testing::moduleOf(OneAccess), config, nullptr);
    REQUIRE(sealed.has_value());
    // The host target's pads (arm64 Linux's BTI, none elsewhere), as this system's code memory seals them.
    auto const target = isoline::compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    auto const pads = (*target)->branchTargets();
    CHECK((*sealed)->compiled().branchTargets == pads);
    CHECK((*sealed)->branchTargets() == isoline::execution::testing::systemBranchTargetStateOf(pads));
    for (auto const& [carried, reported]:
         { std::pair { BranchTargetEnforcement::None, BranchTargetState::NotRequested },
           std::pair { BranchTargetEnforcement::ArmBti, BranchTargetState::Enforced },
           std::pair { BranchTargetEnforcement::ArmBti, BranchTargetState::Unenforced } })
    {
        auto padded = (*sealed)->compiled();
        padded.branchTargets = carried;
        auto memory = isoline::execution::testing::BranchTargetReportingCodeMemory { reported };
        auto const module = CompiledModuleCode::create(
            std::make_shared<isoline::compiler::CompiledCode const>(std::move(padded)), memory, nullptr, {});
        REQUIRE(module.has_value());
        CHECK(memory.requested == std::optional { carried });
        CHECK((*module)->branchTargets() == reported);
    }
}

TEST_CASE("CompiledModuleCode.trampolineFollowsZeros")
{
    // UBSan's function check reads the 8 bytes before the trampoline as its signature (0xc105cafe, at -8) and
    // type hash: a guest constant ending the code before it would make a sanitized executor report a type
    // mismatch on its call (EntryPrefixBytes). The constants each target keeps out of its instructions: the
    // module's vector pool, and x86-64's scalar literals after a function.
    auto const module = GENERATE(as<std::string> {},
                                 "(module (func))",
                                 "(module (func (result v128) (v128.const i32x4 1 2 0xc105cafe 0x897b58be)))",
                                 "(module (func (result f64) (f64.const 0x1.12345c105cafep-3)))",
                                 "(module (func (result v128) (v128.const i32x4 0 0 0xc105cafe 0)) (func))");
    INFO(module);
    auto const code = isoline::execution::testing::compileModule(
        *isoline::execution::testing::moduleOf(module),
        isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(code.has_value());
    auto const& compiled = (*code)->compiled();
    auto const* const prefix = static_cast<std::byte const*>(
        (*code)->at(compiled.trampolineOffset - isoline::compiler::EntryPrefixBytes));
    auto const bytes = std::span { prefix, isoline::compiler::EntryPrefixBytes };
    // Formatted byte by byte: libstdc++ 14 has no formatter for a range (CI's Linux rows).
    auto prefixBytes = std::string {};
    for (auto const byte: bytes)
        prefixBytes += std::format(" {:02x}", std::to_integer<unsigned>(byte));
    INFO(std::format("trampoline at {:#x}, after{}", compiled.trampolineOffset, prefixBytes));
    CHECK(std::ranges::all_of(bytes, [](std::byte byte) { return byte == std::byte { 0 }; }));
}

TEST_CASE("Contract.CompiledModuleCode.guardCodeNeedsAHandler", "[.contract]")
{
    // Guard-page code sealed without the handler its faults go to: they would chain, never trap.
    auto const fake = FakeHandler {};
    auto const code = guardCode(fake.handler);
    isoline::runtime::testing::endAtContractViolation();
    std::ignore =
        CompiledModuleCode::create(code, isoline::execution::testing::systemCodeMemory(), nullptr, {});
    FAIL("SURVIVED");
}

TEST_CASE("Contract.CompiledModuleCode.registeredExactlyWhenItNeedsIt", "[.contract]")
{
    // Guard-page code with fault sites handed out unregistered: its first fault would chain.
    auto const fake = FakeHandler {};
    auto const code = guardCode(fake.handler);
    auto sealed = isoline::execution::testing::systemCodeMemory().seal(
        isoline::execution::SealRequest { .code = code->code });
    REQUIRE(sealed.has_value());
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = CompiledModuleCode { code, std::move(*sealed), {}, std::nullopt };
    FAIL("SURVIVED");
}

namespace
{

/// Explicit code of a small module, compiled for this host, to seal again altered.
[[nodiscard]] isoline::compiler::CompiledCode explicitCode()
{
    auto const sealed = isoline::execution::testing::compileModule(
        *isoline::execution::testing::moduleOf("(module (func (result i32) (i32.const 1)))"),
        isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(sealed.has_value());
    return (*sealed)->compiled();
}

} // namespace

TEST_CASE("Contract.CompiledModuleCode.callTargetsAreTheHostsEntries", "[.contract]")
{
    // Code whose call targets are not exactly its trampoline and its typed entries: under Control Flow Guard
    // a call C++ makes into it would fail, or another address would be callable.
    auto code = explicitCode();
    code.callTargets.push_back(code.functionOffsets.front());
    isoline::runtime::testing::endAtContractViolation();
    std::ignore =
        CompiledModuleCode::create(std::make_shared<isoline::compiler::CompiledCode const>(std::move(code)),
                                   isoline::execution::testing::systemCodeMemory(),
                                   nullptr,
                                   {});
    FAIL("SURVIVED");
}

TEST_CASE("Contract.CompiledModuleCode.trampolineFollowsZeros", "[.contract]")
{
    // Code with UBSan's function signature before its trampoline (EntryPrefixBytes): a sanitized executor's
    // call into it would report a type mismatch.
    auto code = explicitCode();
    auto const prefix = code.trampolineOffset - isoline::compiler::EntryPrefixBytes;
    code.code[prefix] = std::byte { 0xfe };
    isoline::runtime::testing::endAtContractViolation();
    std::ignore =
        CompiledModuleCode::create(std::make_shared<isoline::compiler::CompiledCode const>(std::move(code)),
                                   isoline::execution::testing::systemCodeMemory(),
                                   nullptr,
                                   {});
    FAIL("SURVIVED");
}

TEST_CASE("Contract.CompiledModuleCode.unwindTableLiesWithinTheCode", "[.contract]")
{
    // An unwind table past the code would be registered over bytes the code never held.
    auto code = explicitCode();
    code.unwindTableOffset = static_cast<uint32_t>(code.code.size());
    code.unwindTableBytes = 12;
    isoline::runtime::testing::endAtContractViolation();
    std::ignore =
        CompiledModuleCode::create(std::make_shared<isoline::compiler::CompiledCode const>(std::move(code)),
                                   isoline::execution::testing::systemCodeMemory(),
                                   nullptr,
                                   {});
    FAIL("SURVIVED");
}

TEST_CASE("CompiledModuleCode.registersOnlyTheHostArchitecturesUnwindTable")
{
    // An unwind table is in its architecture's layout and describes code only that architecture runs: sealed
    // on a host of another (x86-64 code a test compiles on Windows arm64), it is not registered.
    using isoline::compiler::machine::Architecture;
    auto config = isoline::execution::testing::configFor(
        Architecture::X64, isoline::runtime::ExecutionMode::Production, {});
    config.target.abi = isoline::compiler::machine::OperatingSystemAbi::Windows;
    auto const module = isoline::execution::testing::moduleOf("(module (func (result i32) (i32.const 7)))");
    if (isoline::platform::ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("no code can be sealed on this platform");
    auto const sealed = isoline::execution::testing::compileModule(*module, config);
    REQUIRE(sealed.has_value());
    auto const& code = (*sealed)->compiled();
    REQUIRE(code.unwindTableBytes != 0);
    auto const table = isoline::execution::registeredUnwindTableOf(code, code.code, Architecture::X64);
    CHECK(table.data() == code.code.data() + code.unwindTableOffset);
    CHECK(table.size() == code.unwindTableBytes);
    CHECK(isoline::execution::registeredUnwindTableOf(code, code.code, Architecture::Arm64).empty());
    CHECK(isoline::execution::registeredUnwindTableOf(code, code.code, std::nullopt).empty());
}
