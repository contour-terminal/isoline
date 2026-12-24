// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/HitCondition.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <system_error>

namespace isoline::dap::detail
{

namespace
{
    /// An operator of a hit condition.
    struct OperatorRow
    {
        std::string_view text;                                 ///< What stands before the number.
        bool (*holds)(uint64_t hit, uint64_t number) noexcept; ///< Whether a hit is one to stop at.
    };

    constexpr bool isFrom(uint64_t hit, uint64_t number) noexcept
    {
        return hit >= number;
    }

    /// One that begins like another comes before it; the last is that of a number alone.
    constexpr auto Operators = std::to_array<OperatorRow>({
        { .text = ">=", .holds = &isFrom },
        { .text = "<=", .holds = [](uint64_t hit, uint64_t number) noexcept { return hit <= number; } },
        { .text = "==", .holds = [](uint64_t hit, uint64_t number) noexcept { return hit == number; } },
        { .text = ">", .holds = [](uint64_t hit, uint64_t number) noexcept { return hit > number; } },
        { .text = "<", .holds = [](uint64_t hit, uint64_t number) noexcept { return hit < number; } },
        { .text = "%",
          .holds = [](uint64_t hit, uint64_t number) noexcept { return number != 0 && hit % number == 0; } },
        { .text = "", .holds = &isFrom },
    });

    constexpr std::string_view withoutBlanks(std::string_view text) noexcept
    {
        constexpr auto Blanks = std::string_view { " \t" };
        text.remove_prefix(std::min(text.find_first_not_of(Blanks), text.size()));
        return text.substr(0, text.find_last_not_of(Blanks) + 1);
    }
} // namespace

std::optional<HitCondition> HitCondition::read(std::string_view text) noexcept
{
    auto const all = withoutBlanks(text);
    auto const row = std::ranges::find_if(
        Operators, [all](OperatorRow const& each) { return all.starts_with(each.text); });
    auto const digits = withoutBlanks(all.substr(row->text.size()));
    auto number = uint64_t { 0 };
    auto const* const end = std::to_address(digits.end());
    auto const read = std::from_chars(std::to_address(digits.begin()), end, number);
    if (read.ec != std::errc {} || read.ptr != end || (row->text == "%" && number == 0))
        return std::nullopt;
    return HitCondition { row->holds, number };
}

} // namespace isoline::dap::detail
