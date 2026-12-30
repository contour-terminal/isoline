// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/CacheKey.hpp>

#include <core/Sha256.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/api/EngineIdentity.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/IdentityEncoding.hpp>
#include <isoline/cache/KeyId.hpp>
#include <isoline/cache/detail/ContextSlotEncoding.hpp>
#include <isoline/cache/detail/Hex.hpp>

namespace isoline::cache
{

Digest hashModule(std::span<std::byte const> bytes) noexcept
{
    return core::Sha256::hash(bytes);
}

namespace
{

    /// The bytes of @p value, the least significant first.
    [[nodiscard]] constexpr std::array<std::byte, 4> littleEndian(uint32_t value) noexcept
    {
        return { std::byte { static_cast<uint8_t>(value) },
                 std::byte { static_cast<uint8_t>(value >> 8U) },
                 std::byte { static_cast<uint8_t>(value >> 16U) },
                 std::byte { static_cast<uint8_t>(value >> 24U) } };
    }

    /// Absorbs a core module's source: its hash, then how many context slot imports it has and each of them.
    void absorbSource(core::Sha256& hash, CoreModuleSource const& source) noexcept
    {
        hash.update(source.moduleHash);
        // Below 2^32, as the function indices ascend.
        hash.update(littleEndian(static_cast<uint32_t>(source.contextSlots.size())));
        for (auto const& import: source.contextSlots)
            hash.update(detail::encodeContextSlotImport(import));
    }

    /// Absorbs an embedded core module's source: its component's hash and its ordinal there.
    void absorbSource(core::Sha256& hash, EmbeddedCoreModuleSource const& source) noexcept
    {
        hash.update(source.componentHash);
        hash.update(littleEndian(source.ordinal));
    }

} // namespace

CacheKey deriveKey(KeyId keyId,
                   ModuleSource const& source,
                   BuildIdentity const& build,
                   api::EngineIdentity const& identity)
{
    auto hash = core::Sha256 {};
    hash.update(CacheKeyDomain);
    hash.update(keyId);
    // The alternative's index tells a core module from an embedded one of the same hash.
    hash.update(std::array { static_cast<std::byte>(source.index()) });
    std::visit([&hash](auto const& alternative) { absorbSource(hash, alternative); }, source);
    hash.update(build.value);
    hash.update(encodeIdentity(identity));
    return CacheKey { .value = hash.finish() };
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
