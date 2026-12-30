// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/detail/ContextSlotEncoding.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/cache/ObjectError.hpp>
#include <isoline/runtime/ContextSlot.hpp>

namespace isoline::cache::detail
{

namespace
{

    /// The import @p bytes encode; none for bytes that encode none.
    [[nodiscard]] std::optional<runtime::ContextSlotImport> decodeImport(
        std::span<std::byte const, ContextSlotImportBytes> bytes) noexcept
    {
        auto const at = [bytes](std::size_t index) {
            return std::to_integer<uint8_t>(bytes[index]);
        };
        auto const direction = at(4);
        auto const width = at(5);
        auto const slot = at(6);
        if (direction > std::to_underlying(runtime::LastContextSlotDirection)
            || width > std::to_underlying(runtime::LastContextSlotWidth) || slot >= runtime::ContextSlotCount
            || at(7) != 0)
            return std::nullopt;
        return runtime::ContextSlotImport {
            .function = uint32_t { at(0) } | (uint32_t { at(1) } << 8U) | (uint32_t { at(2) } << 16U)
                        | (uint32_t { at(3) } << 24U),
            .access = { .direction = static_cast<runtime::ContextSlotDirection>(direction),
                        .width = static_cast<runtime::ContextSlotWidth>(width),
                        .slot = slot },
        };
    }

} // namespace

std::array<std::byte, ContextSlotImportBytes> encodeContextSlotImport(
    runtime::ContextSlotImport import) noexcept
{
    return { std::byte { static_cast<uint8_t>(import.function) },
             std::byte { static_cast<uint8_t>(import.function >> 8U) },
             std::byte { static_cast<uint8_t>(import.function >> 16U) },
             std::byte { static_cast<uint8_t>(import.function >> 24U) },
             std::byte { std::to_underlying(import.access.direction) },
             std::byte { std::to_underlying(import.access.width) },
             std::byte { import.access.slot },
             std::byte { 0 } };
}

std::vector<std::byte> encodeContextSlotImports(std::span<runtime::ContextSlotImport const> imports)
{
    auto bytes = std::vector<std::byte> {};
    bytes.reserve(imports.size() * ContextSlotImportBytes);
    for (auto const& import: imports)
    {
        auto const encoded = encodeContextSlotImport(import);
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
    }
    return bytes;
}

std::expected<std::vector<runtime::ContextSlotImport>, ObjectError> decodeContextSlotImports(
    std::span<std::byte const> bytes)
{
    if (bytes.size() % ContextSlotImportBytes != 0)
        return std::unexpected { ObjectError::LengthMismatch };
    auto imports = std::vector<runtime::ContextSlotImport> {};
    imports.reserve(bytes.size() / ContextSlotImportBytes);
    for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size() / ContextSlotImportBytes))
    {
        auto const import =
            decodeImport(bytes.subspan(index * ContextSlotImportBytes).first<ContextSlotImportBytes>());
        if (!import || (!imports.empty() && import->function <= imports.back().function))
            return std::unexpected { ObjectError::BadSource };
        imports.push_back(*import);
    }
    return imports;
}

} // namespace isoline::cache::detail
