// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/testing/FixedKey.hpp>

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <ranges>
#include <utility>

namespace isoline::cache::testing
{

MacKey fixedSealingKey()
{
    auto bytes = std::array<std::byte, MacKey::Bytes> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
        bytes[index] = static_cast<std::byte>(0xA0 + index);
    auto key = MacKey::fromBytes(bytes);
    Require(key.has_value());
    return std::move(*key);
}

} // namespace isoline::cache::testing
