// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>

#include <isoline/platform/InstructionCache.hpp>
#include <isoline/platform/JitMemory.hpp>
#include <isoline/platform/Membarrier.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/ExecutableCode.hpp>
#include <isoline/platform/testing/FaultingCode.hpp>

namespace isoline::platform::testing
{

/// This platform's FaultingCode rows (Load, Return, PinnedEntry, Landing), sealed through the platform's
/// code memory, and an inaccessible page to load from: what the real-fault tests run. Fails the test where
/// any step fails.
class SealedFaultingCode
{
  public:
    /// Where the Return row is in the code.
    static constexpr auto ReturnOffset = std::size_t { 64 };
    /// Where the PinnedEntry row is in the code.
    static constexpr auto PinnedEntryOffset = std::size_t { 128 };
    /// Where the Landing row is in the code.
    static constexpr auto LandingOffset = std::size_t { 192 };

    SealedFaultingCode():
        _load { faultingCodeOf(
            ThisPlatform.architecture, argumentConventionOf(ThisPlatform.system), FaultingCodeKind::Load) },
        _return { faultingCodeOf(
            ThisPlatform.architecture, argumentConventionOf(ThisPlatform.system), FaultingCodeKind::Return) },
        _pinnedEntry { faultingCodeOf(ThisPlatform.architecture,
                                      argumentConventionOf(ThisPlatform.system),
                                      FaultingCodeKind::PinnedEntry) },
        _landing { faultingCodeOf(ThisPlatform.architecture,
                                  argumentConventionOf(ThisPlatform.system),
                                  FaultingCodeKind::Landing) },
        _membarrier { makeSystemMembarrier() }
    {
        // An architecture without a backend has no faulting code to seal (FaultingCode.hpp's rows).
        if (!_load.has_value())
            SKIP("no faulting code for this architecture");
        REQUIRE(_load.has_value());
        REQUIRE(_return.has_value());
        REQUIRE(_pinnedEntry.has_value());
        REQUIRE(_landing.has_value());
        auto cache = makeSystemInstructionCache(*_membarrier);
        REQUIRE(cache.has_value());
        _cache = std::move(*cache);
        auto code = ExecutableCode::create(ThisPlatform.codeMemory,
                                           ExecutableCodeServices { .virtualMemory = _virtualMemory,
                                                                    .jitMemory = _jitMemory,
                                                                    .instructionCache = *_cache });
        REQUIRE(code.has_value());
        _code.emplace(std::move(*code));
        REQUIRE(_code->write(FirstFunctionOffset, _load->bytes).has_value());
        REQUIRE(_code->write(ReturnOffset, _return->bytes).has_value());
        REQUIRE(_code->write(PinnedEntryOffset, _pinnedEntry->bytes).has_value());
        REQUIRE(_code->write(LandingOffset, _landing->bytes).has_value());
        auto page = _virtualMemory.reserve(_virtualMemory.allocationGranularity());
        REQUIRE(page.has_value());
        _page = *page;
    }

    SealedFaultingCode(SealedFaultingCode const&) = delete;
    SealedFaultingCode(SealedFaultingCode&&) = delete;
    SealedFaultingCode& operator=(SealedFaultingCode const&) = delete;
    SealedFaultingCode& operator=(SealedFaultingCode&&) = delete;

    ~SealedFaultingCode() { std::ignore = _virtualMemory.release(_page); }

    /// Calls the Load row with @p address: it faults on the inaccessible page().
    int load(void const* address) const
    {
        return std::bit_cast<int (*)(void const*)>(base() + FirstFunctionOffset)(address);
    }

    /// Calls the PinnedEntry row: it pins @p executionState, @p instance and @p frame in this architecture's
    /// pinned registers (PinnedRegistersTable), then loads from @p address, faulting on the page().
    /// @return What it loaded; -1 where a fault was redirected to landingAddress().
    int pinnedEntry(void const* address, void* executionState, void* instance, void* frame) const
    {
        return std::bit_cast<int (*)(void const*, void*, void*, void*)>(base() + PinnedEntryOffset)(
            address, executionState, instance, frame);
    }

    /// The first byte of the code.
    [[nodiscard]] std::uintptr_t base() const noexcept
    {
        return std::bit_cast<std::uintptr_t>(_code->bytes().data());
    }

    /// The faulting instruction's address.
    [[nodiscard]] std::uintptr_t faultingInstruction() const noexcept
    {
        return base() + FirstFunctionOffset + _load->faultOffset;
    }

    /// PinnedEntry's faulting instruction, as an offset from base().
    [[nodiscard]] std::uintptr_t pinnedFaultOffset() const noexcept
    {
        return PinnedEntryOffset + _pinnedEntry->faultOffset;
    }

    /// The Landing row's address: where a fault of PinnedEntry is redirected to return -1.
    [[nodiscard]] std::uintptr_t landingAddress() const noexcept { return base() + LandingOffset; }

    /// One past the code's last byte.
    [[nodiscard]] std::uintptr_t end() const noexcept { return base() + _code->bytes().size(); }

    /// The Return row's address: where a fault is redirected to make the load return.
    [[nodiscard]] std::uintptr_t returnAddress() const noexcept { return base() + ReturnOffset; }

    /// The register the Load row takes its address in.
    [[nodiscard]] uint8_t addressRegister() const noexcept { return _load->addressRegister; }

    /// The inaccessible page.
    [[nodiscard]] std::byte* page() const noexcept { return _page.base; }

  private:
    std::optional<FaultingCodeRow> _load;
    std::optional<FaultingCodeRow> _return;
    std::optional<FaultingCodeRow> _pinnedEntry;
    std::optional<FaultingCodeRow> _landing;
    SystemVirtualMemory _virtualMemory {};
    SystemJitMemory _jitMemory {};
    std::unique_ptr<IMembarrier> _membarrier;
    std::unique_ptr<IInstructionCache> _cache {};
    std::optional<ExecutableCode> _code {};
    Region _page {};
};

} // namespace isoline::platform::testing
