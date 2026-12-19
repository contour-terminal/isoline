// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>

#include <isoline/platform/AlternateStack.hpp>

namespace isoline::platform::testing
{

/// An alternate signal stack of no thread: it records what is installed and disabled, reports what a test
/// sets, and refuses as configured.
class FakeAlternateStack final: public IAlternateStack
{
  public:
    AlternateStackState state = AlternateStackState::None; ///< What query() reports.
    AlternateStackSetting setting {};                      ///< What current() reports.
    std::optional<int> refusal {};                         ///< What install() refuses with, if anything.
    std::optional<int> disableRefusal {};                  ///< What disable() refuses with, if anything.
    uint64_t minimum = 2'048;                              ///< What minimumBytes() reports.
    std::uintptr_t thread = 1;                             ///< What currentThread() reports.
    std::size_t installs = 0;                              ///< How many times install() was called.
    std::size_t disables = 0;                              ///< How many times disable() was called.
    AlternateStackSetting installed {};                    ///< The last setting install() was given.
    /// Runs at every current(), before it reports: what another thread does meanwhile.
    std::function<void()> onCurrent {};

    [[nodiscard]] AlternateStackState query() const noexcept override { return state; }

    [[nodiscard]] std::expected<void, int> install(AlternateStackSetting stack) noexcept override
    {
        ++installs;
        installed = stack;
        if (refusal)
            return std::unexpected { *refusal };
        state = AlternateStackState::Installed;
        setting = stack;
        return {};
    }

    [[nodiscard]] AlternateStackSetting current() const noexcept override
    {
        if (onCurrent)
            onCurrent();
        return setting;
    }

    [[nodiscard]] std::expected<void, int> disable() noexcept override
    {
        ++disables;
        if (disableRefusal)
            return std::unexpected { *disableRefusal };
        state = AlternateStackState::None;
        setting = {};
        return {};
    }

    [[nodiscard]] uint64_t minimumBytes() const noexcept override { return minimum; }

    [[nodiscard]] std::uintptr_t currentThread() const noexcept override { return thread; }
};

} // namespace isoline::platform::testing
