// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/Unwinding.hpp>

#include <cstdint>
#include <expected>
#include <ranges>

#include <isoline/runtime/Interrupt.hpp>

namespace isoline::runtime
{

std::expected<void, Trap> UnwindItems::pass(uint64_t items, uint64_t& stepsLeft) noexcept
{
    auto const polls = ((_passed + items) / UnwindPollItems) - (_passed / UnwindPollItems);
    _passed += items;
    for ([[maybe_unused]] auto const poll: std::views::iota(uint64_t { 0 }, polls))
    {
        if (auto const polled = _gate->poll(PollSite::Unwind, stepsLeft); !polled)
            return std::unexpected { polled.error() };
    }
    return {};
}

} // namespace isoline::runtime
