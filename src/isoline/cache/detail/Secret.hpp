// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/ConstantTime.hpp>

#include <array>
#include <cstddef>
#include <span>
#include <utility>
#include <vector>

namespace isoline::cache::detail
{

/// @p Size bytes of a secret, wiped with core::secureZero whenever they are let go: on destruction,
/// and in the object moved from. So a coroutine frame that holds one and is destroyed early (a
/// cancelled task, an exception such as std::bad_alloc unwinding it) never frees the bytes unwiped.
/// Move-only: a copy would be one more place to wipe.
template <std::size_t Size>
class SecretBytes
{
  public:
    /// Zero bytes.
    SecretBytes() = default;

    SecretBytes(SecretBytes const&) = delete;
    SecretBytes& operator=(SecretBytes const&) = delete;

    /// Takes @p other's bytes and wipes @p other's.
    /// @param other The secret to move from.
    SecretBytes(SecretBytes&& other) noexcept: _bytes { other._bytes } { core::secureZero(other._bytes); }

    /// Takes @p other's bytes, over this one's, and wipes @p other's.
    /// @param other The secret to move from.
    /// @return This secret.
    SecretBytes& operator=(SecretBytes&& other) noexcept
    {
        if (this != &other)
        {
            _bytes = other._bytes;
            core::secureZero(other._bytes);
        }
        return *this;
    }

    /// Wipes the bytes.
    ~SecretBytes() { core::secureZero(_bytes); }

    /// @return The bytes, to fill.
    [[nodiscard]] std::span<std::byte, Size> bytes() noexcept { return _bytes; }

    /// @return The bytes, to read.
    [[nodiscard]] std::span<std::byte const, Size> bytes() const noexcept { return _bytes; }

  private:
    std::array<std::byte, Size> _bytes {}; ///< The secret.
};

/// A secret of a size known only when it arrives (what a read returns), wiped as SecretBytes is.
class SecretBuffer
{
  public:
    /// Takes @p bytes, which this buffer then wipes.
    /// @param bytes The secret.
    explicit SecretBuffer(std::vector<std::byte> bytes) noexcept: _bytes { std::move(bytes) } {}

    SecretBuffer(SecretBuffer const&) = delete;
    SecretBuffer& operator=(SecretBuffer const&) = delete;

    /// Takes @p other's buffer; @p other is left empty, with nothing to wipe.
    /// @param other The secret to move from.
    SecretBuffer(SecretBuffer&& other) noexcept: _bytes { std::exchange(other._bytes, {}) } {}

    /// Wipes this buffer, then takes @p other's.
    /// @param other The secret to move from.
    /// @return This buffer.
    SecretBuffer& operator=(SecretBuffer&& other) noexcept
    {
        if (this != &other)
        {
            core::secureZero(_bytes);
            _bytes = std::exchange(other._bytes, {});
        }
        return *this;
    }

    /// Wipes the bytes.
    ~SecretBuffer() { core::secureZero(_bytes); }

    /// @return The bytes.
    [[nodiscard]] std::span<std::byte const> bytes() const noexcept { return _bytes; }

  private:
    std::vector<std::byte> _bytes; ///< The secret.
};

} // namespace isoline::cache::detail
