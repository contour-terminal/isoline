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

/// This platform's Load and Return rows of FaultingCode, sealed through the platform's code memory, and an
/// inaccessible page to load from: what the real-fault tests run. Fails the test where any step fails.
class SealedFaultingCode
{
  public:
    /// Where the Return row is in the code.
    static constexpr auto ReturnOffset = std::size_t { 64 };

    SealedFaultingCode():
        _load { faultingCodeOf(
            ThisPlatform.architecture, argumentConventionOf(ThisPlatform.system), FaultingCodeKind::Load) },
        _return { faultingCodeOf(
            ThisPlatform.architecture, argumentConventionOf(ThisPlatform.system), FaultingCodeKind::Return) },
        _membarrier { makeSystemMembarrier() }
    {
        REQUIRE(_load.has_value());
        REQUIRE(_return.has_value());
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

    /// The Return row's address: where a fault is redirected to make the load return.
    [[nodiscard]] std::uintptr_t returnAddress() const noexcept { return base() + ReturnOffset; }

    /// The register the Load row takes its address in.
    [[nodiscard]] uint8_t addressRegister() const noexcept { return _load->addressRegister; }

    /// The inaccessible page.
    [[nodiscard]] std::byte* page() const noexcept { return _page.base; }

  private:
    std::optional<FaultingCodeRow> _load;
    std::optional<FaultingCodeRow> _return;
    SystemVirtualMemory _virtualMemory {};
    SystemJitMemory _jitMemory {};
    std::unique_ptr<IMembarrier> _membarrier;
    std::unique_ptr<IInstructionCache> _cache {};
    std::optional<ExecutableCode> _code {};
    Region _page {};
};

} // namespace isoline::platform::testing
