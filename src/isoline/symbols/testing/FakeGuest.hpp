// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/symbols/Target.hpp>

namespace isoline::symbols::testing
{

/// A paused guest made of numbers, which counts what is read of it.
class FakeGuest final: public IGuest
{
  public:
    /// A memory of @p size bytes of 0.
    explicit FakeGuest(std::size_t size = 0x1'0000): memory(size) {}

    /// Writes a number of @p size bytes into the memory.
    void put(uint64_t address, uint64_t value, std::size_t size)
    {
        for (auto& byte: std::span { memory }.subspan(static_cast<std::size_t>(address), size))
        {
            byte = static_cast<std::byte>(value);
            value >>= 8U;
        }
    }

    /// The number of @p size bytes in the memory.
    [[nodiscard]] uint64_t get(uint64_t address, std::size_t size) const
    {
        auto value = uint64_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, size))
            value |=
                std::to_integer<uint64_t>(memory[static_cast<std::size_t>(address) + index]) << (8 * index);
        return value;
    }

    /// Sets a local.
    void setLocal(uint32_t index, uint64_t value, uint8_t size)
    {
        auto bits = WasmBits { .size = size };
        for (auto const byte: std::views::iota(0U, 8U))
            bits.bytes[byte] = static_cast<std::byte>(value >> (8 * byte));
        wasm[{ WasmSpace::Local, index }] = bits;
    }

    /// The low 64 bits of a local.
    [[nodiscard]] uint64_t local(uint32_t index) const
    {
        auto value = uint64_t { 0 };
        for (auto const byte: std::views::iota(0U, 8U))
            value |=
                std::to_integer<uint64_t>(wasm.at({ WasmSpace::Local, index }).bytes[byte]) << (8 * byte);
        return value;
    }

    [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t address,
                                                            std::span<std::byte> into) override
    {
        if (beforeRead)
            beforeRead();
        bytesRead += into.size();
        if (memory.empty())
            return std::unexpected { ReadError::NoMemory };
        if (address > memory.size() || into.size() > memory.size() - address)
            return std::unexpected { ReadError::OutsideMemory };
        std::ranges::copy(std::span { memory }.subspan(static_cast<std::size_t>(address), into.size()),
                          into.begin());
        return {};
    }

    [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace space, uint32_t index) override
    {
        auto const found = wasm.find({ space, index });
        return found != wasm.end() ? std::optional { found->second } : std::nullopt;
    }

    [[nodiscard]] std::expected<void, WriteError> writeMemory(uint64_t address,
                                                              std::span<std::byte const> from) override
    {
        if (address > memory.size() || from.size() > memory.size() - address)
            return std::unexpected { WriteError::OutsideMemory };
        std::ranges::copy(from, memory.begin() + static_cast<std::ptrdiff_t>(address));
        return {};
    }

    [[nodiscard]] std::expected<void, WriteError> writeWasm(WasmSpace space,
                                                            uint32_t index,
                                                            WasmBits const& value) override
    {
        auto const found = wasm.find({ space, index });
        if (found == wasm.end())
            return std::unexpected { WriteError::NoSuchValue };
        if (space != WasmSpace::Local)
            return std::unexpected { WriteError::NotWritable };
        if (found->second.size != value.size)
            return std::unexpected { WriteError::WrongSize };
        found->second = value;
        return {};
    }

    [[nodiscard]] std::optional<uint64_t> functionAt(uint64_t tableIndex) override
    {
        auto const found = functions.find(tableIndex);
        return found != functions.end() ? std::optional { found->second } : std::nullopt;
    }

    std::vector<std::byte> memory;                           ///< From address 0 on.
    std::map<std::pair<WasmSpace, uint32_t>, WasmBits> wasm; ///< Only locals can be written.
    std::map<uint64_t, uint64_t> functions;                  ///< The addresses of the functions in the table.
    std::function<void()> beforeRead;                        ///< What another thread does before each read.
    uint64_t bytesRead = 0;                                  ///< How many bytes of the memory were asked for.
};

} // namespace isoline::symbols::testing
