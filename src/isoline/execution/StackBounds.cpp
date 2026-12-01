// SPDX-License-Identifier: Apache-2.0
// KnownStackBounds: the answers of an IStackBounds kept across outermost entries.

#include <isoline/execution/StackBounds.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>

namespace isoline::execution
{

std::expected<std::uintptr_t, StackBoundsError> KnownStackBounds::lowestUsableAddress(
    std::uintptr_t stackAddress) noexcept
{
    auto const key = _bounds->answerKey();
    auto const holds = [&](Known const& known) {
        return key && known.key == *key;
    };
    if (_known && holds(*_known) && stackAddress > _known->lowest && stackAddress <= _known->highest)
        return _known->lowest;
    auto const lowest = _bounds->lowestUsableAddress();
    if (!lowest || !key)
    {
        _known.reset();
        return lowest;
    }
    // The same answer under the same key widens the range it holds for: a shallower frame of the same stack.
    auto const highest = _known && holds(*_known) && _known->lowest == *lowest
                             ? std::max(_known->highest, stackAddress)
                             : stackAddress;
    _known = Known { .key = *key, .lowest = *lowest, .highest = highest };
    return lowest;
}

} // namespace isoline::execution
