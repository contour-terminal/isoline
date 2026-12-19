// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/MacKey.hpp>

#include <core/ConstantTime.hpp>
#include <core/Sha256.hpp>

#include <algorithm>
#include <array>
#include <span>
#include <string_view>

#include <isoline/cache/detail/Secret.hpp>

namespace isoline::cache
{

namespace
{
    /// What the MAC subkey is derived with (D5).
    constexpr std::string_view MacKeyLabel = "isoline-object-mac-v1";
    /// What the key id is derived with (D5).
    constexpr std::string_view KeyIdLabel = "isoline-key-id-v1";

    [[nodiscard]] Digest derive(std::span<std::byte const> secret, std::string_view label) noexcept
    {
        return core::hmacSha256(secret, std::as_bytes(std::span { label.data(), label.size() }));
    }

    [[nodiscard]] KeyId keyIdOf(std::span<std::byte const> secret) noexcept
    {
        auto digest = derive(secret, KeyIdLabel);
        auto id = KeyId {};
        std::ranges::copy(std::span { digest }.first(id.size()), id.begin());
        core::secureZero(digest);
        return id;
    }
} // namespace

MacKey::MacKey(std::span<std::byte const, Bytes> secret) noexcept:
    _macKey { derive(secret, MacKeyLabel) }, _id { keyIdOf(secret) }
{
}

std::expected<MacKey, KeyError> MacKey::fromBytes(std::span<std::byte const> bytes)
{
    if (bytes.size() != Bytes)
        return std::unexpected { KeyError::WrongSize };
    return MacKey { bytes.first<Bytes>() };
}

MacKey MacKey::generate(core::IRandom& random)
{
    // Wiped however this ends, a fill that throws included.
    auto secret = detail::SecretBytes<Bytes> {};
    random.fill(secret.bytes());
    return MacKey { std::span<std::byte const, Bytes> { secret.bytes() } };
}

MacKey::MacKey(MacKey&& other) noexcept: _macKey { other._macKey }, _id { other._id }
{
    other.wipe();
}

MacKey& MacKey::operator=(MacKey&& other) noexcept
{
    if (this != &other)
    {
        _macKey = other._macKey;
        _id = other._id;
        other.wipe();
    }
    return *this;
}

MacKey::~MacKey()
{
    wipe();
}

void MacKey::wipe() noexcept
{
    core::secureZero(_macKey);
    core::secureZero(_id);
}

KeyId MacKey::id() const noexcept
{
    return _id;
}

Digest MacKey::authenticate(std::span<std::byte const> message) const noexcept
{
    return core::hmacSha256(_macKey, message);
}

} // namespace isoline::cache
