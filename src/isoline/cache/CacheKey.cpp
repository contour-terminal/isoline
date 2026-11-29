// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/CacheKey.hpp>

#include <core/Sha256.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <isoline/cache/detail/Hex.hpp>

namespace isoline::cache
{

Digest hashModule(std::span<std::byte const> bytes) noexcept
{
    return core::Sha256::hash(bytes);
}

std::string toHex(CacheKey const& key)
{
    auto hex = std::string {};
    hex.reserve(CacheKeyHexDigits);
    detail::appendLowerHex(hex, key.value);
    return hex;
}

std::optional<CacheKey> parseCacheKey(std::string_view hex) noexcept
{
    auto key = CacheKey {};
    if (!detail::readLowerHex(hex, key.value))
        return std::nullopt;
    return key;
}

} // namespace isoline::cache
