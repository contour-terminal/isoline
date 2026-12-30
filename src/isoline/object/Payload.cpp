// SPDX-License-Identifier: Apache-2.0
#include <isoline/object/Payload.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>

#include <isoline/binary/ByteReader.hpp>
#include <isoline/binary/ByteWriter.hpp>

namespace isoline::object
{

namespace
{
    /// Each section's bytes, by its row of PayloadSections; none where the payload has no such section.
    using SectionBytes = std::array<std::optional<std::span<std::byte const>>, PayloadSections.size()>;

    /// Reads the section table of @p payload: each section's bytes, by row, refusing unknown, repeated and
    /// out-of-order ids and bytes past the last section.
    [[nodiscard]] std::expected<SectionBytes, PayloadError> readSectionTable(
        std::span<std::byte const> payload)
    {
        auto reader = binary::ByteReader { payload };
        auto count = uint32_t { 0 };
        if (auto const read = detail::readField(reader, count); !read)
            return std::unexpected { read.error() };
        auto sections = SectionBytes {};
        auto previous = std::optional<std::size_t> {};
        // Every section takes at least its id and its length, so a lying count runs out of bytes, never
        // allocates.
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        {
            auto id = uint8_t { 0 };
            if (auto const read = detail::readField(reader, id); !read)
                return std::unexpected { read.error() };
            if (id == 0 || id > PayloadSections.size())
                return std::unexpected { PayloadError::UnknownSection };
            auto const row = std::size_t { id } - 1;
            if (previous.has_value() && row <= *previous)
                return std::unexpected { PayloadError::SectionOrder };
            auto length = uint32_t { 0 };
            if (auto const read = detail::readField(reader, length); !read)
                return std::unexpected { read.error() };
            auto const bytes = reader.readBytes(length);
            if (!bytes)
                return std::unexpected { detail::payloadErrorOf(bytes.error()) };
            sections[row] = *bytes;
            previous = row;
        }
        if (!reader.atEnd())
            return std::unexpected { PayloadError::TrailingBytes };
        if (std::ranges::any_of(sections, [](auto const& section) { return !section.has_value(); }))
            return std::unexpected { PayloadError::MissingSection };
        return sections;
    }
} // namespace

std::vector<std::byte> encodePayload(compiler::CompiledCode const& code, cache::Digest const& moduleHash)
{
    // D2: every member named, so that one added to CompiledCode fails to compile here until a section of
    // PayloadSections carries it. The configuration is skipped by name: the engine identity carries it.
    auto const& [config,
                 bytes,
                 codeBytes,
                 functionOffsets,
                 adapterOffsets,
                 trampolineOffset,
                 trapExitOffset,
                 frameCosts,
                 tailCodeOffsets,
                 typedEntryOffsets,
                 hostAdapterOffsets,
                 hostScratchValues,
                 adapterAreaBytes,
                 dataRanges,
                 constantPoolOffset,
                 constantPoolBytes,
                 faultSites,
                 frames,
                 unwindRecords,
                 callTargets,
                 unwindTableOffset,
                 unwindTableBytes,
                 branchTargets,
                 exceptionSites,
                 handlers,
                 catches,
                 landingPads,
                 stackMaps,
                 stackMapSlots,
                 wideValues,
                 contextReload,
                 contextSlots] = code;
    Require(bytes.size() == codeBytes);
    // No section carries the list yet (#576), and code decoded without it would pass for code that calls its
    // imports.
    Require(contextSlots.empty());

    auto payload = std::vector<std::byte> {};
    auto section = binary::Bytes {};
    binary::writeUnsigned(payload, PayloadSections.size());
    for (auto const& row: PayloadSections)
    {
        section.clear();
        row.encode(code, moduleHash, section);
        binary::writeByte(payload, std::to_underlying(row.id));
        binary::writeUnsigned(payload, section.size());
        binary::writeBytes(payload, section);
    }
    return payload;
}

std::expected<DecodedPayload, PayloadError> decodePayload(std::span<std::byte const> payload,
                                                          compiler::CompileConfig const& config,
                                                          PayloadLimits limits)
{
    if (payload.size() > limits.maxPayloadBytes)
        return std::unexpected { PayloadError::LimitExceeded };
    return readSectionTable(payload).and_then(
        [&](SectionBytes const& sections) -> std::expected<DecodedPayload, PayloadError> {
            // Every member but the configuration is a section's to fill.
            auto decoded = DecodedPayload { .code = compiler::CompiledCode { .config = config,
                                                                             .code = {},
                                                                             .codeBytes = 0,
                                                                             .functionOffsets = {},
                                                                             .adapterOffsets = {},
                                                                             .trampolineOffset = 0,
                                                                             .trapExitOffset = 0,
                                                                             .frameCosts = {},
                                                                             .tailCodeOffsets = {},
                                                                             .typedEntryOffsets = {},
                                                                             .hostAdapterOffsets = {},
                                                                             .hostScratchValues = {},
                                                                             .adapterAreaBytes = {},
                                                                             .dataRanges = {},
                                                                             .constantPoolOffset = 0,
                                                                             .constantPoolBytes = 0,
                                                                             .faultSites = {},
                                                                             .frames = {},
                                                                             .unwindRecords = {},
                                                                             .callTargets = {},
                                                                             .unwindTableOffset = 0,
                                                                             .unwindTableBytes = 0,
                                                                             .branchTargets = {},
                                                                             .exceptionSites = {},
                                                                             .handlers = {},
                                                                             .catches = {},
                                                                             .landingPads = {},
                                                                             .stackMaps = {},
                                                                             .stackMapSlots = {},
                                                                             .wideValues = {},
                                                                             .contextReload = {},
                                                                             .contextSlots = {} },
                                            .moduleHash = {} };
            for (auto const index: std::views::iota(std::size_t { 0 }, PayloadSections.size()))
            {
                auto reader = binary::ByteReader { *sections[index] };
                if (auto const read =
                        PayloadSections[index].decode(reader, limits, decoded.code, decoded.moduleHash);
                    !read)
                    return std::unexpected { read.error() };
                if (!reader.atEnd())
                    return std::unexpected { PayloadError::SectionLength };
            }
            return decoded;
        });
}

std::string_view toString(PayloadError error) noexcept
{
    return PayloadErrorTable[std::to_underlying(error)].name;
}

} // namespace isoline::object
