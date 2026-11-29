// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <optional>

#include <isoline/platform/FaultContext.hpp>
#include <isoline/platform/FaultInterception.hpp>

namespace isoline::platform::testing
{

/// A fault interception that intercepts nothing: it records what the fault handler installs, refuses as a
/// test configures it, and delivers a fault a test describes to the entry, without a signal.
class FakeFaultInterception final: public IFaultInterception
{
  public:
    /// @param refusal What install() refuses with, if anything.
    /// @param uninstalled What uninstall() reports.
    explicit FakeFaultInterception(std::optional<InterceptionError> refusal = std::nullopt,
                                   InterceptionState uninstalled = InterceptionState::Removed) noexcept:
        _refusal { refusal }, _uninstalled { uninstalled }
    {
    }

    [[nodiscard]] std::expected<void, InterceptionError> install(FaultEntry entry) noexcept override
    {
        ++_installs;
        if (_refusal)
            return std::unexpected { *_refusal };
        if (_entry != nullptr)
            return std::unexpected { InterceptionError::AlreadyIntercepting };
        _entry = entry;
        return {};
    }

    [[nodiscard]] InterceptionState uninstall() noexcept override
    {
        ++_uninstalls;
        _entry = nullptr;
        return _uninstalled;
    }

    /// Delivers @p context to the installed entry, as the system's interception would.
    /// @return Its verdict; Chain without an entry.
    [[nodiscard]] FaultVerdict fault(IFaultContext& context) const noexcept
    {
        return _entry != nullptr ? _entry(context) : FaultVerdict::Chain;
    }

    /// The entry installed, or null.
    [[nodiscard]] FaultEntry entry() const noexcept { return _entry; }

    /// How many times install() was called.
    [[nodiscard]] std::size_t installs() const noexcept { return _installs; }

    /// How many times uninstall() was called.
    [[nodiscard]] std::size_t uninstalls() const noexcept { return _uninstalls; }

  private:
    std::optional<InterceptionError> _refusal;
    InterceptionState _uninstalled;
    FaultEntry _entry = nullptr;
    std::size_t _installs = 0;
    std::size_t _uninstalls = 0;
};

} // namespace isoline::platform::testing
