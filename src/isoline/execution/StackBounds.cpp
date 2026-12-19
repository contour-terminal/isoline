// SPDX-License-Identifier: Apache-2.0
// KnownStackBounds: the answers of an IStackBounds kept across outermost entries.

#include <isoline/execution/StackBounds.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>

namespace isoline::execution
{

std::expected<std::uintptr_t, StackBoundsError> KnownStackBounds::lowestUsableAddress(
    std::uintptr_t stackAddress, uint64_t grant) noexcept
{
    auto const grantEnd =
        stackAddress > grant ? stackAddress - static_cast<std::uintptr_t>(grant) : std::uintptr_t { 0 };
    auto const thread = _bounds->threadKey();
    auto const ofThisThread = _known && thread && _known->thread == *thread;
    auto const inRange = ofThisThread && stackAddress > _known->lowest && stackAddress <= _known->highest;
    if (inRange && _known->settled && grantEnd >= *_known->settled)
        return _known->lowest;
    // Settles the stack down to this entry's grant's end, keeping what it was settled for before.
    auto const settledFor = [&](std::optional<std::uintptr_t> before, std::uintptr_t lowest) {
        auto const now = _bounds->settle(grantEnd, lowest);
        return now && before ? std::min(now, before) : now.or_else([&] { return before; });
    };
    auto const key = _bounds->answerKey();
    auto const holds = ofThisThread && key && _known->key == *key;
    if (inRange && holds)
    {
        _known->settled = settledFor(_known->settled, _known->lowest);
        return _known->lowest;
    }
    auto const lowest = _bounds->lowestUsableAddress();
    if (!lowest || !thread || !key)
    {
        _known.reset();
        return lowest;
    }
    // The same answer under the same keys widens the range it holds for: a shallower frame of the same stack.
    auto const widens = holds && _known->lowest == *lowest;
    _known = Known { .thread = *thread,
                     .key = *key,
                     .lowest = *lowest,
                     .highest = widens ? std::max(_known->highest, stackAddress) : stackAddress,
                     .settled = settledFor(widens ? _known->settled : std::nullopt, *lowest) };
    return lowest;
}

std::optional<KnownStackBounds::SettledStack> KnownStackBounds::settledStack() const noexcept
{
    if (!_known || !_known->settled)
        return std::nullopt;
    return SettledStack { .thread = _known->thread,
                          .lowest = _known->lowest,
                          .highest = _known->highest,
                          .settled = *_known->settled };
}

} // namespace isoline::execution
