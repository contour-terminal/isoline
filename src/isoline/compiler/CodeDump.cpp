// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>

#include <isoline/compiler/CodeDump.hpp>

namespace isoline::compiler
{

namespace
{
    /// How many bytes a line of the hex dump shows.
    constexpr auto HexBytesPerLine = std::size_t { 16 };

    /// The heading a region's dump starts with.
    [[nodiscard]] std::expected<void, DumpError> writeHeading(IDumpSink& sink, CodeRegion const& region)
    {
        return sink.write(std::format(
            "{} ({}, {:#x}, {} bytes):\n", region.name, nameOf(region.kind), region.offset, region.size));
    }

    /// The bytes of @p region in @p code (Require: within it).
    [[nodiscard]] std::span<std::byte const> bytesOf(CompiledCode const& code, CodeRegion const& region)
    {
        Require(uint64_t { region.offset } + region.size <= code.code.size());
        return std::span { code.code }.subspan(region.offset, region.size);
    }

    /// How a map line shows a region's function index: the index, `-` for a region of no function.
    [[nodiscard]] std::string indexText(CodeRegion const& region)
    {
        return region.functionIndex ? std::to_string(*region.functionIndex) : std::string { "-" };
    }
} // namespace

std::expected<void, DumpError> StringDumpSink::write(std::string_view line)
{
    if (uint64_t { _text.size() } + line.size() > _limits.maxBytes)
        return std::unexpected { DumpError::TooLarge };
    _text += line;
    return {};
}

std::expected<void, DumpError> mapText(DumpInput const& input, IDumpSink& sink)
{
    if (auto const heading = sink.write("offset    size      kind           index  name\n"); !heading)
        return heading;
    for (auto const& region: input.selection)
        if (auto const written = sink.write(std::format("{:08x}  {:<8}  {:<13}  {:<5}  {}\n",
                                                        region.offset,
                                                        region.size,
                                                        nameOf(region.kind),
                                                        indexText(region),
                                                        region.name));
            !written)
            return written;
    return {};
}

std::expected<void, DumpError> hexText(DumpInput const& input, IDumpSink& sink)
{
    auto line = std::string {};
    for (auto const& region: input.selection)
    {
        if (auto const heading = writeHeading(sink, region); !heading)
            return heading;
        auto const bytes = bytesOf(input.code, region);
        for (auto const index:
             std::views::iota(std::size_t { 0 }, (bytes.size() + HexBytesPerLine - 1) / HexBytesPerLine))
        {
            auto const start = index * HexBytesPerLine;
            line.clear();
            std::format_to(std::back_inserter(line), "  {:08x} ", region.offset + start);
            for (auto const byte: bytes.subspan(start, std::min(HexBytesPerLine, bytes.size() - start)))
                std::format_to(std::back_inserter(line), " {:02x}", std::to_integer<unsigned>(byte));
            line += '\n';
            if (auto const written = sink.write(line); !written)
                return written;
        }
    }
    return {};
}

std::optional<DumpFormat> dumpFormatNamed(std::string_view name) noexcept
{
    auto const found = std::ranges::find(DumpFormats, name, &DumpFormatRow::name);
    if (found == DumpFormats.end())
        return std::nullopt;
    return found->format;
}

std::expected<void, DumpError> dump(DumpFormat format, DumpInput const& input, IDumpSink& sink)
{
    return DumpFormats[static_cast<std::size_t>(format)].render(input, sink);
}

std::expected<std::string, DumpError> dumpText(DumpFormat format, DumpInput const& input, DumpLimits limits)
{
    auto sink = StringDumpSink { limits };
    return dump(format, input, sink).transform([&sink] { return sink.release(); });
}

} // namespace isoline::compiler
