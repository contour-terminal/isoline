// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/PlatformCodeMemory.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/PageProtection.hpp>
#include <isoline/platform/ControlFlowGuard.hpp>
#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/InstructionCache.hpp>
#include <isoline/platform/JitMemory.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/PlatformTable.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/UnwindRegistration.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/ExecutableCode.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::execution::BranchTargetEnforcement;
using isoline::execution::BranchTargetState;
using isoline::execution::CodeMemoryError;
using isoline::execution::CodeMemoryServices;
using isoline::execution::ISealedCode;
using isoline::execution::isWellFormed;
using isoline::execution::makeSystemCodeMemory;
using isoline::execution::mappedBytesOf;
using isoline::execution::PlatformCodeMemory;
using isoline::execution::SealRequest;
using isoline::execution::SealStep;
using isoline::execution::SealStepRow;
using isoline::execution::sealStepRow;
using isoline::execution::withCallTargets;
using isoline::execution::testing::protectionOf;
using isoline::platform::BranchTargetProtectionKind;
using isoline::platform::CapabilityState;
using isoline::platform::CodeMemoryKind;
using isoline::platform::ControlFlowGuardEnforcement;
using isoline::platform::IndirectCallTargets;
using isoline::platform::JitAccess;
using isoline::platform::JitMapping;
using isoline::platform::PlatformRow;
using isoline::platform::Protection;
using isoline::platform::Region;
using isoline::platform::SystemVirtualMemory;
using isoline::platform::ThisPlatform;
using isoline::platform::VirtualMemoryError;
using isoline::platform::VirtualMemoryFailure;

namespace
{

/// Whether the region held the code when a step was recorded.
enum class CodePresence : uint8_t
{
    Unreadable, ///< The region could not be read then (inaccessible).
    Absent,     ///< It did not hold the code yet.
    Present,    ///< It held the code.
};

/// What one seal did, in order, across every fake seam.
class SealLog
{
  public:
    /// @param code The code being sealed, so that each step records whether the region holds it.
    explicit SealLog(std::span<std::byte const> code) noexcept: _code { code } {}

    /// Records @p step, and whether the region holds the code now.
    void record(SealStep step)
    {
        steps.push_back(step);
        if (!_region
            || isoline::platform::protectionRow(_protection).read == isoline::platform::PageAccess::Denied)
        {
            presence.push_back(CodePresence::Unreadable);
            return;
        }
        auto const bytes = std::span<std::byte const> { _region->base, _code.size() };
        presence.push_back(std::ranges::equal(bytes, _code) ? CodePresence::Present : CodePresence::Absent);
    }

    /// The region now mapped, and its protection.
    void track(Region region, Protection protection) noexcept
    {
        _region = region;
        _protection = protection;
    }

    /// The region's protection is now @p protection.
    void protect(Protection protection) noexcept { _protection = protection; }

    std::vector<SealStep> steps;        ///< Every step, in order.
    std::vector<CodePresence> presence; ///< Per step, whether the region held the code.
    std::vector<std::string> teardown;  ///< Releases and unwind deregistrations, in order.

  private:
    std::span<std::byte const> _code;
    std::optional<Region> _region;
    Protection _protection = Protection::None;
};

/// How the fake kernel takes PROT_BTI.
enum class BranchTargetKernel : uint8_t
{
    Accepts,          ///< It enforces it (sealed as ReadExecute underneath, on a host without BTI).
    RefusesAsUnknown, ///< It refuses an unknown flag: EINVAL, BranchTargetsUnsupported.
    RefusesOtherwise, ///< It refuses for another reason: EACCES, ProtectRefused.
};

/// The seal step a protect() of @p protection is.
[[nodiscard]] SealStep stepOf(Protection protection) noexcept
{
    if (protection == Protection::ReadWrite)
        return SealStep::MakeWritable;
    if (protection == Protection::CommitReadExecuteNoCallTargets)
        return SealStep::PrepareCallTargets;
    return SealStep::MakeExecutable;
}

/// Real pages, recorded: each call to the system's virtual memory logged as its seal step; one protection
/// refused on request; PROT_BTI and the Control Flow Guard flags taken as the fake kernel says.
class LoggingVirtualMemory final: public isoline::platform::IVirtualMemory
{
  public:
    explicit LoggingVirtualMemory(SealLog& log) noexcept: _log { log } {}

    [[nodiscard]] uint64_t pageSize() const noexcept override { return _inner.pageSize(); }
    [[nodiscard]] uint64_t allocationGranularity() const noexcept override
    {
        return _inner.allocationGranularity();
    }
    [[nodiscard]] uint64_t reservableBytes() const noexcept override { return _inner.reservableBytes(); }
    [[nodiscard]] isoline::platform::DecommitKind decommitKind() const noexcept override
    {
        return _inner.decommitKind();
    }

    [[nodiscard]] std::expected<Region, VirtualMemoryFailure> reserve(uint64_t bytes) noexcept override
    {
        if (refusesReserve)
            return std::unexpected { VirtualMemoryFailure { .error = VirtualMemoryError::ReserveRefused,
                                                            .systemCode = ENOMEM } };
        auto region = _inner.reserve(bytes);
        if (region)
        {
            ++live;
            _log.track(*region, Protection::None);
            _log.record(SealStep::Reserve);
        }
        return region;
    }

    [[nodiscard]] std::expected<void, VirtualMemoryFailure> protect(Region region,
                                                                    Protection protection) noexcept override
    {
        protections.push_back(protection);
        if (refusedProtection == protection)
            return std::unexpected { VirtualMemoryFailure { .error = VirtualMemoryError::ProtectRefused,
                                                            .systemCode = EACCES } };
        auto underneath = protection;
        if (protection == Protection::ReadExecuteBranchTargets)
        {
            if (branchTargets == BranchTargetKernel::RefusesAsUnknown)
                return std::unexpected { VirtualMemoryFailure {
                    .error = VirtualMemoryError::BranchTargetsUnsupported, .systemCode = EINVAL } };
            if (branchTargets == BranchTargetKernel::RefusesOtherwise)
                return std::unexpected { VirtualMemoryFailure { .error = VirtualMemoryError::ProtectRefused,
                                                                .systemCode = EACCES } };
            underneath = Protection::ReadExecute;
        }
        // The call-target flags are the fake enforcement's: a process that does not enforce Control Flow
        // Guard has no bitmap for them. Committing executable is committing (ReadWrite commits) and then
        // making executable, since ReadExecute alone changes only pages already committed (VirtualProtect).
        if (protection == Protection::ReadExecuteMarkedCallTargets)
            underneath = Protection::ReadExecute;
        auto result = std::expected<void, VirtualMemoryFailure> {};
        if (protection == Protection::CommitReadExecuteNoCallTargets)
        {
            result = _inner.protect(region, Protection::ReadWrite);
            underneath = Protection::ReadExecute;
        }
        if (result)
            result = _inner.protect(region, underneath);
        if (result)
        {
            _log.protect(protection);
            _log.record(stepOf(protection));
        }
        return result;
    }

    [[nodiscard]] std::expected<void, VirtualMemoryFailure> release(Region region) noexcept override
    {
        --live;
        _log.teardown.emplace_back("release");
        return _inner.release(region);
    }

    /// Releases, outside any seal, what reserve() made for another seam (the fake JIT memory).
    [[nodiscard]] SystemVirtualMemory& system() noexcept { return _inner; }

    bool refusesReserve = false;                                    ///< Whether reserve() refuses.
    std::optional<Protection> refusedProtection {};                 ///< The protection protect() refuses.
    BranchTargetKernel branchTargets = BranchTargetKernel::Accepts; ///< How PROT_BTI is taken.
    std::vector<Protection> protections;                            ///< Every protect()'s protection.
    int live = 0;                                                   ///< Reservations not yet released.

  private:
    SystemVirtualMemory _inner {};
    SealLog& _log;
};

/// MAP_JIT memory on any host: read-write pages of the system's virtual memory (never executed), and a
/// recorded per-thread toggle.
class LoggingJitMemory final: public isoline::platform::IJitMemory
{
  public:
    LoggingJitMemory(SystemVirtualMemory& system, SealLog& log) noexcept: _system { system }, _log { log } {}

    [[nodiscard]] std::expected<Region, VirtualMemoryFailure> mapJit(uint64_t bytes,
                                                                     JitMapping mapping) noexcept override
    {
        if (refusesMapping)
            return std::unexpected { VirtualMemoryFailure { .error = VirtualMemoryError::ReserveRefused,
                                                            .systemCode = ENOMEM } };
        auto region = _system.reserve(bytes);
        REQUIRE(region.has_value());
        REQUIRE(_system.protect(*region, Protection::ReadWrite).has_value());
        ++live;
        _log.track(*region, Protection::ReadWrite);
        _log.record(mapping == JitMapping::ReadWrite ? SealStep::MapJitReadWrite
                                                     : SealStep::MapJitReadWriteExecute);
        return region;
    }

    void setThreadAccess(JitAccess access) noexcept override
    {
        accesses.push_back(access);
        _log.record(access == JitAccess::Write ? SealStep::OpenJitWrite : SealStep::CloseJitWrite);
    }

    [[nodiscard]] isoline::platform::CapabilityState threadWriteProtection() const noexcept override
    {
        return threadToggle;
    }

    [[nodiscard]] std::expected<void, VirtualMemoryFailure> release(Region region) noexcept override
    {
        --live;
        _log.teardown.emplace_back("release");
        return _system.release(region);
    }

    bool refusesMapping = false; ///< Whether mapJit() refuses.
    /// What threadWriteProtection() reports: the toggle works, unless a test says the system lacks it.
    isoline::platform::CapabilityState threadToggle = isoline::platform::CapabilityState::Supported;
    std::vector<JitAccess> accesses; ///< Every setThreadAccess(), in order.
    int live = 0;                    ///< Mappings not yet released.

  private:
    SystemVirtualMemory& _system;
    SealLog& _log;
};

/// An instruction cache that records, and refuses on request.
class LoggingInstructionCache final: public isoline::platform::IInstructionCache
{
  public:
    explicit LoggingInstructionCache(SealLog& log) noexcept: _log { log } {}

    [[nodiscard]] std::expected<void, isoline::platform::InstructionCacheFailure> synchronize(
        std::span<std::byte const> /*code*/) noexcept override
    {
        _log.record(SealStep::SynchronizeInstructionCache);
        if (refuses)
            return std::unexpected { isoline::platform::InstructionCacheFailure {
                .error = isoline::platform::InstructionCacheError::SynchronizationRefused,
                .systemCode = EPERM } };
        return {};
    }

    void synchronizeThisThread() noexcept override { ++threadSynchronizations; }

    bool refuses = false;           ///< Whether synchronize() refuses.
    int threadSynchronizations = 0; ///< synchronizeThisThread() calls.

  private:
    SealLog& _log;
};

/// The processor's BTI, as a test says.
class FakeHardware final: public isoline::platform::IHardwareCapabilities
{
  public:
    [[nodiscard]] CapabilityState branchTargetIdentification() const noexcept override { return bti; }

    CapabilityState bti = CapabilityState::Unsupported; ///< Its BTI.
};

/// A control-flow guard as a test says, recording its markings.
class FakeControlFlowGuard final: public isoline::platform::IControlFlowGuard
{
  public:
    explicit FakeControlFlowGuard(SealLog& log) noexcept: _log { log } {}

    [[nodiscard]] ControlFlowGuardEnforcement enforcement() const noexcept override { return enforced; }

    [[nodiscard]] std::expected<void, int> markCallTargets(
        Region /*code*/, std::span<uint32_t const> offsets) noexcept override
    {
        _log.record(SealStep::MarkCallTargets);
        marked.assign(offsets.begin(), offsets.end());
        if (refuses)
            return std::unexpected { 87 };
        return {};
    }

    ControlFlowGuardEnforcement enforced = ControlFlowGuardEnforcement::Off; ///< Its enforcement.
    bool refuses = false;                                                    ///< Whether marking refuses.
    std::vector<uint32_t> marked;                                            ///< The last marking's targets.

  private:
    SealLog& _log;
};

/// An unwind handle that records its deregistration.
class LoggingUnwindHandle final: public isoline::platform::IUnwindHandle
{
  public:
    explicit LoggingUnwindHandle(SealLog& log) noexcept: _log { log } {}
    LoggingUnwindHandle(LoggingUnwindHandle const&) = delete;
    LoggingUnwindHandle(LoggingUnwindHandle&&) = delete;
    LoggingUnwindHandle& operator=(LoggingUnwindHandle const&) = delete;
    LoggingUnwindHandle& operator=(LoggingUnwindHandle&&) = delete;
    ~LoggingUnwindHandle() override { _log.teardown.emplace_back("deregister"); }

  private:
    SealLog& _log;
};

/// An unwind registration that records, and refuses on request.
class FakeUnwindRegistration final: public isoline::platform::IUnwindRegistration
{
  public:
    explicit FakeUnwindRegistration(SealLog& log) noexcept: _log { log } {}

    [[nodiscard]] std::expected<std::unique_ptr<isoline::platform::IUnwindHandle>, int> registerTable(
        Region code, std::span<std::byte const> table) noexcept override
    {
        _log.record(SealStep::RegisterUnwindTable);
        tableOffset = static_cast<std::size_t>(table.data() - code.base);
        tableBytes = table.size();
        if (refuses)
            return std::unexpected { 87 };
        return std::make_unique<LoggingUnwindHandle>(_log);
    }

    bool refuses = false;        ///< Whether registering refuses.
    std::size_t tableOffset = 0; ///< Where the registered table lies in the code.
    std::size_t tableBytes = 0;  ///< Its size.

  private:
    SealLog& _log;
};

/// 64 bytes of code no zeroed page holds, its call targets at 16 and 32.
constexpr auto TestCode = [] {
    auto bytes = std::array<std::byte, 64> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
        bytes[index] = static_cast<std::byte>(index + 1);
    return bytes;
}();

/// The call targets of TestCode.
constexpr auto TestCallTargets = std::to_array<uint32_t>({ 16, 32 });

/// Every fake seam over one log, and a platform code memory of one row over them.
class Rig
{
  public:
    explicit Rig(CodeMemoryKind kind,
                 BranchTargetProtectionKind branchTargets = BranchTargetProtectionKind::None):
        _row { .codeMemory = kind, .branchTargets = branchTargets }
    {
    }

    /// A code memory of the row over the fakes, as they are configured now.
    [[nodiscard]] std::unique_ptr<PlatformCodeMemory> memory()
    {
        auto made =
            PlatformCodeMemory::create(_row,
                                       CodeMemoryServices { .virtualMemory = virtualMemory,
                                                            .jitMemory = jitMemory,
                                                            .instructionCache = instructionCache,
                                                            .hardware = hardware,
                                                            .controlFlowGuard = controlFlowGuard,
                                                            .unwindRegistration = unwindRegistration });
        REQUIRE(made.has_value());
        return std::move(*made);
    }

    /// Seals TestCode with its call targets, and @p request's table and landing pads.
    [[nodiscard]] std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> seal(SealRequest request = {})
    {
        request.code = TestCode;
        request.callTargets = TestCallTargets;
        return memory()->seal(request);
    }

    /// Mappings not yet released, by either seam.
    [[nodiscard]] int live() const noexcept { return virtualMemory.live + jitMemory.live; }

    SealLog log { TestCode };
    LoggingVirtualMemory virtualMemory { log };
    LoggingJitMemory jitMemory { virtualMemory.system(), log };
    LoggingInstructionCache instructionCache { log };
    FakeHardware hardware {};
    FakeControlFlowGuard controlFlowGuard { log };
    FakeUnwindRegistration unwindRegistration { log };

  private:
    PlatformRow _row;
};

/// Every kind that generates code.
constexpr auto CodeKinds = std::to_array<CodeMemoryKind>({ CodeMemoryKind::ReserveWriteThenExecute,
                                                           CodeMemoryKind::MapJitWithProtection,
                                                           CodeMemoryKind::MapJitWithThreadToggle });

} // namespace

TEST_CASE("PlatformCodeMemory.neverWritableAndExecutable")
{
    auto const kind = GENERATE(from_range(CodeKinds));
    INFO("kind " << std::to_underlying(kind));
    auto rig = Rig { kind };
    auto const sealed = rig.seal();
    REQUIRE(sealed.has_value());
    CHECK(std::ranges::equal((*sealed)->code(), TestCode));
    // No page is ever protected writable and executable at once.
    CHECK(std::ranges::none_of(rig.virtualMemory.protections, isoline::platform::isWritableAndExecutable));
    // The code is written exactly between the step that makes the region writable for this thread and the
    // one that makes it executable again: absent (or unreadable) up to the one, present from the other on.
    auto const& steps = rig.log.steps;
    auto const& presence = rig.log.presence;
    auto const firstPresent = std::ranges::find(presence, CodePresence::Present) - presence.begin();
    CHECK(std::ranges::all_of(presence | std::views::take(firstPresent),
                              [](CodePresence seen) { return seen != CodePresence::Present; }));
    CHECK(std::ranges::all_of(presence | std::views::drop(firstPresent),
                              [](CodePresence seen) { return seen == CodePresence::Present; }));
    REQUIRE(firstPresent > 0);
    auto const writable = steps[static_cast<std::size_t>(firstPresent) - 1];
    auto const executable = steps[static_cast<std::size_t>(firstPresent)];
    if (isoline::platform::togglesJitPerThread(kind))
    {
        CHECK(writable == SealStep::OpenJitWrite);
        CHECK(executable == SealStep::CloseJitWrite);
        CHECK(rig.jitMemory.accesses == std::vector { JitAccess::Write, JitAccess::Execute });
    }
    else
    {
        CHECK((writable == SealStep::MakeWritable || writable == SealStep::MapJitReadWrite));
        CHECK(executable == SealStep::SynchronizeInstructionCache);
        CHECK(rig.jitMemory.accesses.empty());
        CHECK(rig.virtualMemory.protections.back() == Protection::ReadExecute);
    }
}

TEST_CASE("PlatformCodeMemory.sealStepOrderPerKind")
{
    // The Decisions' "Code memory rows", spelled out rather than read from SealStepTable, so that a changed
    // table fails here: the instruction cache is synchronized before the code is made executable.
    using enum SealStep;
    SECTION("without enforcement or a table, the optional steps do nothing")
    {
        auto const expected = std::to_array<std::pair<CodeMemoryKind, std::vector<SealStep>>>({
            { CodeMemoryKind::ReserveWriteThenExecute,
              { Reserve, MakeWritable, SynchronizeInstructionCache, MakeExecutable } },
            { CodeMemoryKind::MapJitWithProtection,
              { MapJitReadWrite, SynchronizeInstructionCache, MakeExecutable } },
            { CodeMemoryKind::MapJitWithThreadToggle,
              { MapJitReadWriteExecute, OpenJitWrite, CloseJitWrite, SynchronizeInstructionCache } },
        });
        for (auto const& [kind, steps]: expected)
        {
            INFO("kind " << std::to_underlying(kind));
            auto rig = Rig { kind };
            REQUIRE(rig.seal().has_value());
            CHECK(rig.log.steps == steps);
        }
    }
    SECTION("under Control Flow Guard, with an unwind table: every step of the Windows row")
    {
        auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute };
        rig.controlFlowGuard.enforced = ControlFlowGuardEnforcement::On;
        auto const sealed = rig.seal(SealRequest { .unwindTable = std::span { TestCode }.subspan(48, 8) });
        REQUIRE(sealed.has_value());
        CHECK(rig.log.steps
              == std::vector { Reserve,
                               PrepareCallTargets,
                               MakeWritable,
                               SynchronizeInstructionCache,
                               MakeExecutable,
                               MarkCallTargets,
                               RegisterUnwindTable });
        // The table registered is the sealed copy's, at its offset in the code.
        CHECK(rig.unwindRegistration.tableOffset == 48);
        CHECK(rig.unwindRegistration.tableBytes == 8);
    }
    SECTION("a kind without code has no steps")
    {
        CHECK(sealStepRow(CodeMemoryKind::Unavailable).steps.empty());
    }
}

TEST_CASE("PlatformCodeMemory.jitToggleRestoredOnFailure")
{
    SECTION("a refusing instruction cache: the thread is back to Execute, the mapping released")
    {
        auto rig = Rig { CodeMemoryKind::MapJitWithThreadToggle };
        rig.instructionCache.refuses = true;
        auto const sealed = rig.seal();
        REQUIRE_FALSE(sealed.has_value());
        CHECK(sealed.error() == CodeMemoryError::InstructionCacheSyncRefused);
        CHECK(rig.jitMemory.accesses == std::vector { JitAccess::Write, JitAccess::Execute });
        CHECK(rig.live() == 0);
    }
    SECTION("a refused mapping: never toggled")
    {
        auto rig = Rig { CodeMemoryKind::MapJitWithThreadToggle };
        rig.jitMemory.refusesMapping = true;
        auto const sealed = rig.seal();
        REQUIRE_FALSE(sealed.has_value());
        CHECK(sealed.error() == CodeMemoryError::MapRefused);
        CHECK(rig.jitMemory.accesses.empty());
    }
    SECTION("scopes cannot nest: a row that opens a second one is not well formed")
    {
        // seal() opens the one write scope its row lists (SealStepTable's static_assert holds every row to
        // this), so no second scope can be opened while it is live.
        using enum SealStep;
        constexpr auto Nested = std::to_array<SealStep>(
            { MapJitReadWriteExecute, OpenJitWrite, OpenJitWrite, Copy, CloseJitWrite, CloseJitWrite });
        constexpr auto Unclosed = std::to_array<SealStep>({ MapJitReadWriteExecute, OpenJitWrite, Copy });
        constexpr auto Untoggled = std::to_array<SealStep>({ MapJitReadWriteExecute, Copy });
        STATIC_CHECK_FALSE(
            isWellFormed(SealStepRow { .kind = CodeMemoryKind::MapJitWithThreadToggle, .steps = Nested }));
        STATIC_CHECK_FALSE(
            isWellFormed(SealStepRow { .kind = CodeMemoryKind::MapJitWithThreadToggle, .steps = Unclosed }));
        STATIC_CHECK_FALSE(
            isWellFormed(SealStepRow { .kind = CodeMemoryKind::MapJitWithThreadToggle, .steps = Untoggled }));
        STATIC_CHECK(isWellFormed(sealStepRow(CodeMemoryKind::MapJitWithThreadToggle)));
        // Only reserved pages are committed executable for their call targets: MAP_JIT maps them itself.
        constexpr auto PreparedJit = std::to_array<SealStep>(
            { MapJitReadWrite, PrepareCallTargets, Copy, SynchronizeInstructionCache, MakeExecutable });
        // At run time, so that coverage sees the rule's failing side.
        CHECK_FALSE(
            isWellFormed(SealStepRow { .kind = CodeMemoryKind::MapJitWithProtection, .steps = PreparedJit }));
    }
}

TEST_CASE("PlatformCodeMemory.refusalReleasesTheMapping")
{
    auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute };
    rig.controlFlowGuard.enforced = ControlFlowGuardEnforcement::On;
    auto expected = CodeMemoryError::MapRefused;
    SECTION("the reservation")
    {
        rig.virtualMemory.refusesReserve = true;
        expected = CodeMemoryError::MapRefused;
    }
    SECTION("committing it executable for its call targets")
    {
        rig.virtualMemory.refusedProtection = Protection::CommitReadExecuteNoCallTargets;
        expected = CodeMemoryError::ProtectRefused;
    }
    SECTION("making it writable")
    {
        rig.virtualMemory.refusedProtection = Protection::ReadWrite;
        expected = CodeMemoryError::ProtectRefused;
    }
    SECTION("the final protection")
    {
        rig.virtualMemory.refusedProtection = Protection::ReadExecuteMarkedCallTargets;
        expected = CodeMemoryError::ProtectRefused;
    }
    SECTION("marking the call targets")
    {
        rig.controlFlowGuard.refuses = true;
        expected = CodeMemoryError::ControlFlowGuardRefused;
    }
    SECTION("registering the unwind table")
    {
        rig.unwindRegistration.refuses = true;
        expected = CodeMemoryError::UnwindRegistrationRefused;
    }
    auto const sealed = rig.seal(SealRequest { .unwindTable = std::span { TestCode }.subspan(48, 8) });
    REQUIRE_FALSE(sealed.has_value());
    CHECK(sealed.error() == expected);
    CHECK(rig.live() == 0);
}

TEST_CASE("PlatformCodeMemory.unwindRegistrationEndsBeforeTheUnmap")
{
    auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute };
    auto sealed = rig.seal(SealRequest { .unwindTable = std::span { TestCode }.subspan(48, 8) });
    REQUIRE(sealed.has_value());
    CHECK(rig.log.teardown.empty());
    sealed->reset();
    CHECK(rig.log.teardown == std::vector<std::string> { "deregister", "release" });
    CHECK(rig.live() == 0);
}

TEST_CASE("PlatformCodeMemory.branchTargetRows")
{
    auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute, BranchTargetProtectionKind::LinuxProtBti };
    auto const sealWith = [&](BranchTargetEnforcement request) {
        return rig.seal(SealRequest { .branchTargets = request });
    };
    SECTION("pads, PROT_BTI and BTI: enforced")
    {
        rig.hardware.bti = CapabilityState::Supported;
        auto const sealed = sealWith(BranchTargetEnforcement::ArmBti);
        REQUIRE(sealed.has_value());
        CHECK((*sealed)->branchTargets() == BranchTargetState::Enforced);
        CHECK(rig.virtualMemory.protections
              == std::vector { Protection::ReadWrite, Protection::ReadExecuteBranchTargets });
    }
    SECTION("no BTI in the processor: plain ReadExecute, unenforced")
    {
        rig.hardware.bti = CapabilityState::Unsupported;
        auto const sealed = sealWith(BranchTargetEnforcement::ArmBti);
        REQUIRE(sealed.has_value());
        CHECK((*sealed)->branchTargets() == BranchTargetState::Unenforced);
        CHECK(rig.virtualMemory.protections
              == std::vector { Protection::ReadWrite, Protection::ReadExecute });
    }
    SECTION("a kernel that refuses PROT_BTI as unknown: one ReadExecute retry, unenforced")
    {
        rig.hardware.bti = CapabilityState::Supported;
        rig.virtualMemory.branchTargets = BranchTargetKernel::RefusesAsUnknown;
        auto const sealed = sealWith(BranchTargetEnforcement::ArmBti);
        REQUIRE(sealed.has_value());
        CHECK((*sealed)->branchTargets() == BranchTargetState::Unenforced);
        CHECK(rig.virtualMemory.protections
              == std::vector {
                  Protection::ReadWrite, Protection::ReadExecuteBranchTargets, Protection::ReadExecute });
    }
    SECTION("a kernel that refuses PROT_BTI and then ReadExecute: refused, released")
    {
        rig.hardware.bti = CapabilityState::Supported;
        rig.virtualMemory.branchTargets = BranchTargetKernel::RefusesAsUnknown;
        rig.virtualMemory.refusedProtection = Protection::ReadExecute;
        auto const sealed = sealWith(BranchTargetEnforcement::ArmBti);
        REQUIRE_FALSE(sealed.has_value());
        CHECK(sealed.error() == CodeMemoryError::ProtectRefused);
        CHECK(rig.virtualMemory.protections
              == std::vector {
                  Protection::ReadWrite, Protection::ReadExecuteBranchTargets, Protection::ReadExecute });
        CHECK(rig.live() == 0);
    }
    SECTION("any other refusal of PROT_BTI: refused, released")
    {
        rig.hardware.bti = CapabilityState::Supported;
        rig.virtualMemory.branchTargets = BranchTargetKernel::RefusesOtherwise;
        auto const sealed = sealWith(BranchTargetEnforcement::ArmBti);
        REQUIRE_FALSE(sealed.has_value());
        CHECK(sealed.error() == CodeMemoryError::ProtectRefused);
        CHECK(rig.virtualMemory.protections
              == std::vector { Protection::ReadWrite, Protection::ReadExecuteBranchTargets });
        CHECK(rig.live() == 0);
    }
    SECTION("code without pads: never PROT_BTI")
    {
        rig.hardware.bti = CapabilityState::Supported;
        auto const sealed = sealWith(BranchTargetEnforcement::None);
        REQUIRE(sealed.has_value());
        CHECK((*sealed)->branchTargets() == BranchTargetState::NotRequested);
        CHECK(rig.virtualMemory.protections
              == std::vector { Protection::ReadWrite, Protection::ReadExecute });
    }
    SECTION("a platform without PROT_BTI: pads unenforced, on every kind")
    {
        auto const kind = GENERATE(from_range(CodeKinds));
        auto other = Rig { kind, BranchTargetProtectionKind::None };
        other.hardware.bti = CapabilityState::Supported;
        auto const sealed = other.seal(SealRequest { .branchTargets = BranchTargetEnforcement::ArmBti });
        REQUIRE(sealed.has_value());
        CHECK((*sealed)->branchTargets() == BranchTargetState::Unenforced);
        CHECK(std::ranges::find(other.virtualMemory.protections, Protection::ReadExecuteBranchTargets)
              == other.virtualMemory.protections.end());
    }
}

TEST_CASE("PlatformCodeMemory.callTargetsMustBeAligned")
{
    // Sealing requires it (Contract.PlatformCodeMemory.callTargetsMustBeAligned); the Compiler pads before
    // the trampoline, whatever the functions before it take.
    auto const module = GENERATE(as<std::string> {},
                                 "(module (func))",
                                 "(module (func (result i32) i32.const 1))",
                                 "(module (func (param i32) (result i32) local.get 0 i32.const 7 i32.add))",
                                 "(module (func) (func (result i64) i64.const 3) (func (param f64)))");
    INFO(module);
    auto const code = isoline::execution::testing::compileModule(
        *isoline::execution::testing::moduleOf(module),
        isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(code.has_value());
    auto const& compiled = (*code)->compiled();
    CHECK(compiled.trampolineOffset % isoline::execution::CallTargetAlignment == 0);
    CHECK(compiled.trampolineOffset >= isoline::compiler::LeadingPadBytes);
}

TEST_CASE("PlatformCodeMemory.targetsNoUpdateOnlyUnderEnforcement")
{
    auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute };
    SECTION("Off: plain ReadExecute, nothing marked")
    {
        rig.controlFlowGuard.enforced = ControlFlowGuardEnforcement::Off;
        REQUIRE(rig.seal().has_value());
        CHECK(rig.virtualMemory.protections
              == std::vector { Protection::ReadWrite, Protection::ReadExecute });
        CHECK(std::ranges::find(rig.log.steps, SealStep::PrepareCallTargets) == rig.log.steps.end());
        CHECK(std::ranges::find(rig.log.steps, SealStep::MarkCallTargets) == rig.log.steps.end());
    }
    SECTION("On: committed executable with no valid call target first, then marked after the seal")
    {
        // SetProcessValidCallTargets marks only pages allocated executable: the pages are committed so (with
        // PAGE_TARGETS_INVALID) before they are made writable, and the later changes keep the bitmap.
        rig.controlFlowGuard.enforced = ControlFlowGuardEnforcement::On;
        REQUIRE(rig.seal().has_value());
        CHECK(rig.virtualMemory.protections
              == std::vector { Protection::CommitReadExecuteNoCallTargets,
                               Protection::ReadWrite,
                               Protection::ReadExecuteMarkedCallTargets });
        CHECK(rig.controlFlowGuard.marked
              == std::vector<uint32_t>(TestCallTargets.begin(), TestCallTargets.end()));
        auto const prepared = std::ranges::find(rig.log.steps, SealStep::PrepareCallTargets);
        REQUIRE(prepared != rig.log.steps.end());
        CHECK(prepared == std::ranges::find(rig.log.steps, SealStep::Reserve) + 1);
    }

    SECTION("the variant of each executable protection")
    {
        CHECK(withCallTargets(Protection::ReadExecute, IndirectCallTargets::MarkedOnly)
              == Protection::ReadExecuteMarkedCallTargets);
        CHECK(withCallTargets(Protection::ReadExecute, IndirectCallTargets::Every)
              == Protection::ReadExecute);
        CHECK(withCallTargets(Protection::ReadExecuteMarkedCallTargets, IndirectCallTargets::Every)
              == Protection::ReadExecute);
        CHECK(withCallTargets(Protection::ReadExecuteBranchTargets, IndirectCallTargets::Every)
              == Protection::ReadExecuteBranchTargets);
    }
}

TEST_CASE("PlatformCodeMemory.sealedCodeRunsAndIsNotWritable")
{
    if (ThisPlatform.codeMemory == CodeMemoryKind::Unavailable)
        SKIP("this platform generates no code");
    auto const memory = makeSystemCodeMemory(std::make_shared<SystemVirtualMemory>());
    REQUIRE(memory.has_value());
    // The entry past the first 16 bytes, as every entry of compiled code is: a caller instrumented by UBSan's
    // function check reads the bytes before an indirect call's target.
    auto code = std::vector<std::byte>(isoline::platform::testing::FirstFunctionOffset, std::byte { 0 });
    auto const body = isoline::platform::testing::returnConstantCode(ThisPlatform.architecture, 42);
    code.insert(code.end(), body.begin(), body.end());
    constexpr auto Entry = std::to_array<uint32_t>({ isoline::platform::testing::FirstFunctionOffset });
    // The region's current protection, as the kernel records it (/proc/self/maps; mach_vm_region's
    // `protection`, not its `max_protection`), by the row sealing actually runs. Every row seals to r-x, but
    // behind the toggle (macOS arm64 where the system has it): there the region is mapped MAP_JIT
    // read-write-execute and stays so, since the per-thread toggle (pthread_jit_write_protect_np) switches
    // each thread's view between writable and executable without changing the region's protection. Without
    // the toggle (a macOS virtual machine) page protection seals it r-x. That the sealing thread's view is
    // executable, never writable, is what fault.writeToSealedCodeFaults proves on every row, by a write that
    // must fault.
    auto const sealedAs = isoline::execution::sealingKind(
        ThisPlatform.codeMemory, isoline::platform::SystemJitMemory {}.threadWriteProtection());
    auto const expectedProtection =
        isoline::platform::togglesJitPerThread(sealedAs) ? std::string { "rwx" } : "r-x";
    SECTION("it runs, readable and executable")
    {
        auto const sealed = (*memory)->seal(SealRequest { .code = code, .callTargets = Entry });
        REQUIRE(sealed.has_value());
        CHECK(std::ranges::equal((*sealed)->code(), code));
        CHECK((*sealed)->branchTargets() == BranchTargetState::NotRequested);
        CHECK(protectionOf((*sealed)->code().data()).value_or("unmapped") == expectedProtection);
        (*sealed)->synchronizeThisThread();
        auto const function = reinterpret_cast<isoline::platform::testing::ConstantFunction>(
            reinterpret_cast<std::uintptr_t>((*sealed)->code().subspan(Entry.front()).data()));
        CHECK(function() == 42);
    }
    SECTION("no code: one granule, sealed alike")
    {
        auto const sealed = (*memory)->seal(SealRequest {});
        REQUIRE(sealed.has_value());
        CHECK((*sealed)->code().empty());
        CHECK(protectionOf((*sealed)->code().data()).value_or("unmapped") == expectedProtection);
    }
    SECTION("unmapped once destroyed")
    {
        auto sealed = (*memory)->seal(SealRequest { .code = code, .callTargets = Entry });
        REQUIRE(sealed.has_value());
        auto const* const address = (*sealed)->code().data();
        sealed->reset();
        CHECK(protectionOf(address).value_or("unmapped") != expectedProtection);
    }
    SECTION("the code outlives the code memory, which it keeps")
    {
        auto keptMemory = makeSystemCodeMemory(std::make_shared<SystemVirtualMemory>());
        REQUIRE(keptMemory.has_value());
        auto sealed = (*keptMemory)->seal(SealRequest { .code = code, .callTargets = Entry });
        REQUIRE(sealed.has_value());
        keptMemory->reset();
        CHECK(std::ranges::equal((*sealed)->code(), code));
    }
}

TEST_CASE("PlatformCodeMemory.unavailableKindRefuses")
{
    auto log = SealLog { TestCode };
    auto virtualMemory = LoggingVirtualMemory { log };
    auto jitMemory = LoggingJitMemory { virtualMemory.system(), log };
    auto instructionCache = LoggingInstructionCache { log };
    auto const hardware = FakeHardware {};
    auto controlFlowGuard = FakeControlFlowGuard { log };
    auto unwindRegistration = FakeUnwindRegistration { log };
    auto const made =
        PlatformCodeMemory::create(PlatformRow { .codeMemory = CodeMemoryKind::Unavailable },
                                   CodeMemoryServices { .virtualMemory = virtualMemory,
                                                        .jitMemory = jitMemory,
                                                        .instructionCache = instructionCache,
                                                        .hardware = hardware,
                                                        .controlFlowGuard = controlFlowGuard,
                                                        .unwindRegistration = unwindRegistration });
    REQUIRE_FALSE(made.has_value());
    CHECK(made.error() == CodeMemoryError::Unavailable);
    // Every row of an architecture without a backend is such a kind, and so is the system's there.
    for (auto const& row: isoline::platform::PlatformTable)
        if (row.architecture == isoline::platform::Architecture::Other)
            CHECK(row.codeMemory == CodeMemoryKind::Unavailable);
    auto const system = makeSystemCodeMemory(std::make_shared<SystemVirtualMemory>());
    CHECK(system.has_value() == (ThisPlatform.codeMemory != CodeMemoryKind::Unavailable));
}

TEST_CASE("PlatformCodeMemory.everyRowIsWellFormed")
{
    // SealStepTable's static_assert, at run time too: the rows seal() interprets.
    for (auto const& row: isoline::execution::SealStepTable)
    {
        INFO("kind " << std::to_underlying(row.kind));
        CHECK(isWellFormed(row));
    }
    auto const steps = std::vector<SealStep> { SealStep::Reserve, SealStep::Copy };
    CHECK_FALSE(isWellFormed(SealStepRow { .kind = CodeMemoryKind::Unavailable, .steps = steps }));
    CHECK_FALSE(isWellFormed(SealStepRow { .kind = CodeMemoryKind::ReserveWriteThenExecute, .steps = {} }));
    auto const remapped = std::vector<SealStep> { SealStep::Reserve, SealStep::Reserve, SealStep::Copy };
    CHECK_FALSE(
        isWellFormed(SealStepRow { .kind = CodeMemoryKind::ReserveWriteThenExecute, .steps = remapped }));
    auto const jitFirst = std::vector<SealStep> { SealStep::MapJitReadWrite, SealStep::Copy };
    CHECK_FALSE(
        isWellFormed(SealStepRow { .kind = CodeMemoryKind::ReserveWriteThenExecute, .steps = jitFirst }));
    auto const openedAfterTheCopy = std::vector<SealStep> {
        SealStep::MapJitReadWriteExecute, SealStep::Copy, SealStep::OpenJitWrite, SealStep::CloseJitWrite
    };
    CHECK_FALSE(isWellFormed(
        SealStepRow { .kind = CodeMemoryKind::MapJitWithThreadToggle, .steps = openedAfterTheCopy }));
    auto const closedFirst =
        std::vector<SealStep> { SealStep::MapJitReadWriteExecute, SealStep::CloseJitWrite };
    CHECK_FALSE(
        isWellFormed(SealStepRow { .kind = CodeMemoryKind::MapJitWithThreadToggle, .steps = closedFirst }));
}

TEST_CASE("PlatformCodeMemory.wellFormedRowsGoWritableCopySynchronizeExecutable")
{
    // Writable, copy, synchronize, executable: a row that leaves one out or lists one out of order is
    // refused, whichever kind it is for.
    using enum SealStep;
    struct Case
    {
        char const* name;
        CodeMemoryKind kind;
        std::vector<SealStep> steps;
    };
    auto const cases = std::vector<Case> {
        { "the copy before the pages are writable",
          CodeMemoryKind::ReserveWriteThenExecute,
          { Reserve, Copy, MakeWritable, SynchronizeInstructionCache, MakeExecutable } },
        { "executable before synchronized",
          CodeMemoryKind::ReserveWriteThenExecute,
          { Reserve, MakeWritable, Copy, MakeExecutable, SynchronizeInstructionCache } },
        { "synchronized before the copy",
          CodeMemoryKind::ReserveWriteThenExecute,
          { Reserve, MakeWritable, SynchronizeInstructionCache, Copy, MakeExecutable } },
        { "never synchronized",
          CodeMemoryKind::ReserveWriteThenExecute,
          { Reserve, MakeWritable, Copy, MakeExecutable } },
        { "reserved pages never made writable",
          CodeMemoryKind::ReserveWriteThenExecute,
          { Reserve, Copy, SynchronizeInstructionCache, MakeExecutable } },
        { "reserved pages never made executable",
          CodeMemoryKind::ReserveWriteThenExecute,
          { Reserve, MakeWritable, Copy, SynchronizeInstructionCache } },
        { "a second mapping after the first",
          CodeMemoryKind::ReserveWriteThenExecute,
          { Reserve, MapJitReadWrite, MakeWritable, Copy, SynchronizeInstructionCache, MakeExecutable } },
        { "MAP_JIT pages never made executable",
          CodeMemoryKind::MapJitWithProtection,
          { MapJitReadWrite, Copy, SynchronizeInstructionCache } },
        { "the toggle closed after the synchronization",
          CodeMemoryKind::MapJitWithThreadToggle,
          { MapJitReadWriteExecute, OpenJitWrite, Copy, SynchronizeInstructionCache, CloseJitWrite } },
        { "the toggled region protected executable",
          CodeMemoryKind::MapJitWithThreadToggle,
          { MapJitReadWriteExecute,
            OpenJitWrite,
            Copy,
            CloseJitWrite,
            SynchronizeInstructionCache,
            MakeExecutable } },
    };
    for (auto const& badRow: cases)
    {
        INFO(badRow.name);
        CHECK_FALSE(isWellFormed(SealStepRow { .kind = badRow.kind, .steps = badRow.steps }));
    }
}

TEST_CASE("PlatformCodeMemory.noneRowsDoNothing")
{
    // The rows of a platform without a control-flow guard or unwind registration: nothing enforced, marking
    // and registering succeed without effect. The system's are these where its platform row says None;
    // Windows x64's registration refuses a table that is not one (functionTableEntryCount()).
    auto const guard = isoline::platform::NoControlFlowGuard {};
    CHECK(guard.enforcement() == ControlFlowGuardEnforcement::Off);
    auto noGuard = isoline::platform::NoControlFlowGuard {};
    CHECK(noGuard.markCallTargets(Region {}, TestCallTargets).has_value());
    auto registration = isoline::platform::NoUnwindRegistration {};
    auto const registered = registration.registerTable(Region {}, TestCode);
    REQUIRE(registered.has_value());
    CHECK(*registered == nullptr);
    if (ThisPlatform.controlFlowGuard == isoline::platform::ControlFlowGuardKind::None)
        CHECK(isoline::platform::makeSystemControlFlowGuard()->enforcement()
              == ControlFlowGuardEnforcement::Off);
    auto const system = isoline::platform::makeSystemUnwindRegistration();
    auto const systemRegistered = system->registerTable(Region {}, TestCode);
    if (ThisPlatform.unwind == isoline::platform::UnwindRegistrationKind::None)
    {
        REQUIRE(systemRegistered.has_value());
        CHECK(*systemRegistered == nullptr);
    }
    else
        CHECK_FALSE(systemRegistered.has_value());
}

TEST_CASE("PlatformCodeMemory.mapsWholeGranules")
{
    constexpr auto Granule = uint64_t { 4096 };
    STATIC_CHECK(mappedBytesOf(0, Granule) == Granule);
    STATIC_CHECK(mappedBytesOf(1, Granule) == Granule);
    STATIC_CHECK(mappedBytesOf(Granule, Granule) == Granule);
    STATIC_CHECK(mappedBytesOf(Granule + 1, Granule) == 2 * Granule);
}

TEST_CASE("PlatformCodeMemory.threadSynchronizesThroughItsCache")
{
    auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute };
    auto const sealed = rig.seal();
    REQUIRE(sealed.has_value());
    (*sealed)->synchronizeThisThread();
    CHECK(rig.instructionCache.threadSynchronizations == 1);
}

TEST_CASE("Contract.PlatformCodeMemory.callTargetsMustBeAligned", "[.contract]")
{
    // A call target CFG cannot mark: it would stay invalid, or validate the aligned address before it.
    auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute };
    constexpr auto Misaligned = std::to_array<uint32_t>({ 8 });
    auto memory = rig.memory();
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = memory->seal(SealRequest { .code = TestCode, .callTargets = Misaligned });
    FAIL("SURVIVED");
}

TEST_CASE("Contract.PlatformCodeMemory.callTargetsLieWithinTheCode", "[.contract]")
{
    // A call target past the code would mark, or be called at, an address it never generated.
    auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute };
    constexpr auto Past = std::to_array<uint32_t>({ 64 });
    auto memory = rig.memory();
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = memory->seal(SealRequest { .code = TestCode, .callTargets = Past });
    FAIL("SURVIVED");
}

TEST_CASE("Contract.PlatformCodeMemory.unwindTableLiesWithinTheCode", "[.contract]")
{
    // A table outside the code would be registered at an offset of the sealed copy it never was at.
    auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute };
    constexpr auto Elsewhere = std::to_array<std::byte>({ std::byte { 1 }, std::byte { 2 } });
    auto memory = rig.memory();
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = memory->seal(SealRequest { .code = TestCode, .unwindTable = Elsewhere });
    FAIL("SURVIVED");
}

TEST_CASE("ControlFlowGuard.onlyEntriesAreCallTargets")
{
    // Compiled code marks exactly one call target, its trampoline (CompiledCode::callTargets): the one
    // address C++ calls indirectly; no function, adapter or mid-function address. Under enforcement Off
    // nothing is marked at all. A Windows target's unwind table is registered where the Compiler put it.
    // Each architecture's code on any host, sealed and never run.
    auto const module = isoline::execution::testing::moduleOf(
        "(module (func $f (result i32) (i32.const 7)) (func (export \"g\") (result i32) (call $f)))");
    auto const architecture = GENERATE(isoline::compiler::machine::Architecture::X64,
                                       isoline::compiler::machine::Architecture::Arm64);
    auto const abi = GENERATE(isoline::compiler::machine::OperatingSystemAbi::SystemV,
                              isoline::compiler::machine::OperatingSystemAbi::Windows);
    {
        CAPTURE(std::to_underlying(architecture), std::to_underlying(abi));
        auto config = isoline::execution::testing::configFor(
            architecture, isoline::runtime::ExecutionMode::Production, {});
        config.target.abi = abi;
        SECTION("enforced: the trampoline and the typed entries alone, once")
        {
            auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute };
            rig.controlFlowGuard.enforced = ControlFlowGuardEnforcement::On;
            auto memory = rig.memory();
            auto const code =
                isoline::execution::testing::compileModule(*module, config, nullptr, memory.get());
            REQUIRE(code.has_value());
            auto const& compiled = (*code)->compiled();
            CHECK(std::ranges::count(rig.log.steps, SealStep::MarkCallTargets) == 1);
            REQUIRE(std::ranges::count(compiled.typedEntryOffsets, 0U) == 0);
            CHECK(rig.controlFlowGuard.marked
                  == isoline::compiler::hostCallTargetsOf(compiled.trampolineOffset,
                                                          compiled.typedEntryOffsets));
            CHECK(rig.controlFlowGuard.marked.size() > 1);
            CHECK(compiled.callTargets == rig.controlFlowGuard.marked);
            CHECK(rig.virtualMemory.protections.back() == Protection::ReadExecuteMarkedCallTargets);
            // Registered only on a host that runs the code's architecture (registeredUnwindTableOf()).
            auto const registered = isoline::execution::registeredUnwindTableOf(
                compiled, compiled.code, isoline::HostArchitecture);
            CHECK(rig.unwindRegistration.tableBytes == registered.size());
            if (!registered.empty())
                CHECK(rig.unwindRegistration.tableOffset == compiled.unwindTableOffset);
            CHECK((compiled.unwindTableBytes != 0)
                  == (abi == isoline::compiler::machine::OperatingSystemAbi::Windows));
        }
        SECTION("not enforced: nothing marked")
        {
            auto rig = Rig { CodeMemoryKind::ReserveWriteThenExecute };
            rig.controlFlowGuard.enforced = ControlFlowGuardEnforcement::Off;
            auto memory = rig.memory();
            auto const code =
                isoline::execution::testing::compileModule(*module, config, nullptr, memory.get());
            REQUIRE(code.has_value());
            CHECK(std::ranges::find(rig.log.steps, SealStep::MarkCallTargets) == rig.log.steps.end());
            CHECK(rig.controlFlowGuard.marked.empty());
            CHECK(rig.virtualMemory.protections.back() == Protection::ReadExecute);
        }
    }
}

TEST_CASE("PlatformCodeMemory.withoutTheThreadToggleSealsByPageProtection")
{
    // A macOS virtual machine lacks the per-thread MAP_JIT toggle: a region mapped executable would be
    // writable and executable to every thread, and toggling does nothing. The toggling row seals as the
    // page-protected one then: mapped read-write, made read-execute for every thread, no toggle touched.
    using enum SealStep;
    auto rig = Rig { CodeMemoryKind::MapJitWithThreadToggle };
    SECTION("the toggle present: the toggling row's steps")
    {
        REQUIRE(rig.seal().has_value());
        CHECK(rig.log.steps
              == std::vector {
                  MapJitReadWriteExecute, OpenJitWrite, CloseJitWrite, SynchronizeInstructionCache });
    }
    SECTION("the toggle absent: page protection")
    {
        rig.jitMemory.threadToggle = isoline::platform::CapabilityState::Unsupported;
        REQUIRE(rig.seal().has_value());
        CHECK(rig.log.steps == std::vector { MapJitReadWrite, SynchronizeInstructionCache, MakeExecutable });
        CHECK(rig.jitMemory.accesses.empty());
        CHECK(rig.virtualMemory.protections == std::vector { Protection::ReadExecute });
    }
    SECTION("every other row keeps its own steps")
    {
        STATIC_CHECK(sealStepRow(CodeMemoryKind::ReserveWriteThenExecute).withoutThreadToggle
                     == CodeMemoryKind::ReserveWriteThenExecute);
        STATIC_CHECK(sealStepRow(CodeMemoryKind::MapJitWithProtection).withoutThreadToggle
                     == CodeMemoryKind::MapJitWithProtection);
        STATIC_CHECK(sealStepRow(CodeMemoryKind::MapJitWithThreadToggle).withoutThreadToggle
                     == CodeMemoryKind::MapJitWithProtection);
    }
    SECTION("the kind sealing runs: the toggling kind falls back only without its toggle")
    {
        using isoline::execution::sealingKind;
        using isoline::platform::CapabilityState;
        CHECK(sealingKind(CodeMemoryKind::MapJitWithThreadToggle, CapabilityState::Unsupported)
              == CodeMemoryKind::MapJitWithProtection);
        CHECK(sealingKind(CodeMemoryKind::MapJitWithThreadToggle, CapabilityState::Supported)
              == CodeMemoryKind::MapJitWithThreadToggle);
        CHECK(sealingKind(CodeMemoryKind::ReserveWriteThenExecute, CapabilityState::Unsupported)
              == CodeMemoryKind::ReserveWriteThenExecute);
    }
}
