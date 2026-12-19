// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Random.hpp>

#include <cstddef>
#include <expected>
#include <span>

#include <isoline/cache/Digest.hpp>
#include <isoline/cache/KeyError.hpp>
#include <isoline/cache/KeyId.hpp>

namespace isoline::cache
{

/// The per-user key objects are authenticated with (D5): HMAC-SHA256 under a 32-byte secret.
///
/// It holds two subkeys derived from the secret, never the secret itself: the MAC key,
/// `HMAC(key, "isoline-object-mac-v1")`, and the key id, the first 8 bytes of
/// `HMAC(key, "isoline-key-id-v1")`. Move-only; its destructor and a moved-from key wipe their bytes
/// with core::secureZero. It is never formatted or logged.
class MacKey
{
  public:
    /// The size of the secret a key is made from.
    static constexpr std::size_t Bytes = 32;

    /// Makes a key from a secret held elsewhere (the key file, an embedder's own custody). The caller
    /// wipes its copy of @p bytes.
    /// @param bytes The secret.
    /// @return The key, or KeyError::WrongSize unless @p bytes holds exactly Bytes bytes.
    [[nodiscard]] static std::expected<MacKey, KeyError> fromBytes(std::span<std::byte const> bytes);

    /// Makes a new key from one draw of Bytes bytes of @p random.
    /// @param random Where the secret comes from.
    /// @return The key.
    [[nodiscard]] static MacKey generate(core::IRandom& random);

    MacKey(MacKey const&) = delete;
    MacKey& operator=(MacKey const&) = delete;

    /// Takes @p other's subkeys and wipes @p other's.
    /// @param other The key to move from.
    MacKey(MacKey&& other) noexcept;

    /// Wipes this key's subkeys, takes @p other's and wipes @p other's.
    /// @param other The key to move from.
    /// @return This key.
    MacKey& operator=(MacKey&& other) noexcept;

    /// Wipes the subkeys.
    ~MacKey();

    /// @return The key id: what an object names its key by.
    [[nodiscard]] KeyId id() const noexcept;

    /// @param message The bytes to authenticate.
    /// @return HMAC-SHA256 of @p message under the MAC subkey.
    [[nodiscard]] Digest authenticate(std::span<std::byte const> message) const noexcept;

  private:
    /// Derives both subkeys from @p secret.
    /// @param secret The secret, exactly Bytes long.
    explicit MacKey(std::span<std::byte const, Bytes> secret) noexcept;

    /// Wipes both subkeys.
    void wipe() noexcept;

    Digest _macKey; ///< `HMAC(secret, "isoline-object-mac-v1")`.
    KeyId _id;      ///< The first 8 bytes of `HMAC(secret, "isoline-key-id-v1")`.
};

} // namespace isoline::cache
