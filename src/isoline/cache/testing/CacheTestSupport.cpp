// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/testing/CacheTestSupport.hpp>

#include <span>

namespace isoline::cache::testing
{

void CountingRandom::fill(std::span<std::byte> out)
{
    ++_fills;
    _bytes += out.size();
    for (auto& byte: out)
        byte = static_cast<std::byte>(_next++);
}

} // namespace isoline::cache::testing
