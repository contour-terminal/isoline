// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/PlatformCodeMemory.hpp>
#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/VirtualMemory.hpp>

namespace isoline::execution::testing
{

/// This system's code memory (makeSystemCodeMemory()), built once for the process: what the test harnesses
/// seal compiled code through where a test names none. On a host whose row maps no code (an architecture
/// without a backend, such as s390x), which compiles for another architecture and never runs the code, it
/// seals through plain pages written, then made executable (CodeMemoryKind::ReserveWriteThenExecute). Test
/// support, linked into no shipped binary.
/// @return It, shared, for a configuration that holds it (api::EngineConfig::codeMemory).
[[nodiscard]] inline std::shared_ptr<ICodeMemory> const& sharedSystemCodeMemory()
{
    static auto const memory = [] {
        auto row = platform::ThisPlatform;
        if (row.codeMemory == platform::CodeMemoryKind::Unavailable)
            row.codeMemory = platform::CodeMemoryKind::ReserveWriteThenExecute;
        auto made = makeSystemCodeMemoryOf(row, std::make_shared<platform::SystemVirtualMemory>());
        Require(made.has_value());
        return std::move(*made);
    }();
    return memory;
}

/// sharedSystemCodeMemory(), for a test that seals through it.
/// @return It.
[[nodiscard]] inline ICodeMemory& systemCodeMemory()
{
    return *sharedSystemCodeMemory();
}

/// What the system's code memory reports of code that carries @p pads: FinalProtectionTable's state for
/// this platform's branch-target protection, @p pads and the processor's BTI (probed once).
/// @param pads The landing pads the code carries.
/// @return The state its sealed code reports.
[[nodiscard]] inline BranchTargetState systemBranchTargetStateOf(BranchTargetEnforcement pads)
{
    static auto const hardware = platform::makeSystemHardwareCapabilities();
    return finalProtectionRow(
               platform::ThisPlatform.branchTargets, pads, hardware->branchTargetIdentification())
        .state;
}

/// The system's code memory, as a platform reports landing pads it may or may not enforce: each seal records
/// which pads it was asked to enforce, and the code it seals reports the state this memory was made with.
class BranchTargetReportingCodeMemory final: public ICodeMemory
{
  public:
    /// @param reported What the code it seals reports (ISealedCode::branchTargets()).
    explicit BranchTargetReportingCodeMemory(BranchTargetState reported) noexcept: _reported { reported } {}

    [[nodiscard]] std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> seal(
        SealRequest const& request) override
    {
        requested = request.branchTargets;
        return systemCodeMemory().seal(request).transform([this](std::unique_ptr<ISealedCode> sealed) {
            return std::unique_ptr<ISealedCode> { std::make_unique<Reported>(std::move(sealed), _reported) };
        });
    }

    /// The pads the last seal was asked to enforce; none before the first.
    std::optional<BranchTargetEnforcement> requested;

  private:
    /// Sealed code reporting a given state.
    class Reported final: public ISealedCode
    {
      public:
        Reported(std::unique_ptr<ISealedCode> inner, BranchTargetState state) noexcept:
            _inner { std::move(inner) }, _state { state }
        {
        }

        [[nodiscard]] std::span<std::byte const> code() const noexcept override { return _inner->code(); }

        [[nodiscard]] BranchTargetState branchTargets() const noexcept override { return _state; }

        void synchronizeThisThread() const noexcept override { _inner->synchronizeThisThread(); }

      private:
        std::unique_ptr<ISealedCode> _inner; ///< The system's sealed code.
        BranchTargetState _state;            ///< What it reports.
    };

    BranchTargetState _reported; ///< What the code it seals reports.
};

} // namespace isoline::execution::testing
