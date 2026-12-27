// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace isoline::dap::detail
{

/// At which of its hits a breakpoint stops: a client's `hitCondition`, such as `5` or `% 10`.
class HitCondition
{
  public:
    /// Reads one: a number from 0, behind one of the operators of the table in HitCondition.cpp or none, with
    /// blanks around either.
    /// @param text It.
    /// @return It; nothing for any other text, and for `% 0`.
    [[nodiscard]] static std::optional<HitCondition> read(std::string_view text) noexcept;

    /// Whether the breakpoint stops.
    /// @param hit Which hit it is, from 1.
    [[nodiscard]] bool holds(uint64_t hit) const noexcept { return _holds(hit, _number); }

  private:
    using Holds = bool (*)(uint64_t hit, uint64_t number) noexcept;

    HitCondition(Holds holds, uint64_t number) noexcept: _holds { holds }, _number { number } {}

    Holds _holds;     ///< The operator.
    uint64_t _number; ///< What it compares with.
};

/// The operators, for a person whose text was none.
inline constexpr auto HitConditionForms = std::string_view { "N, >= N, > N, == N, < N, <= N or % N" };

} // namespace isoline::dap::detail
