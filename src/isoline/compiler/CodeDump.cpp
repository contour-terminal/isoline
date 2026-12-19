// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/CodeDump.hpp>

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

#include <isoline/compiler/x86_64/Disassembler.hpp>

namespace isoline::compiler
{

namespace
{
    /// Every architecture's disassembler. Adding one is adding a row.
    constexpr auto DisassemblerRows = std::to_array<DisassemblerRow>({
        { .architecture = machine::Architecture::X64, .disassemble = &x86_64::disassembleAt },
    });

    /// How many bytes a jump table's entry takes: a .long of the assembly dump.
    constexpr auto DataEntryBytes = std::size_t { 4 };

    /// How wide the bytes column of the assembly dump is: an instruction of up to ten bytes fits it.
    constexpr auto AssemblyBytesColumn = std::size_t { 30 };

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

namespace
{
    /// The run of @p runs, in offset order and disjoint, holding @p offset: found by binary search (the
    /// last run starting at or before it), so that a dump's lookups stay logarithmic in the runs.
    template <typename Run>
    [[nodiscard]] Run const* runAt(std::span<Run const> runs, uint64_t offset) noexcept
    {
        auto const after = std::ranges::upper_bound(
            runs, offset, std::ranges::less {}, [](Run const& run) { return uint64_t { run.offset }; });
        if (after == runs.begin())
            return nullptr;
        auto const& run = *std::prev(after);
        return offset < uint64_t { run.offset } + run.size ? &run : nullptr;
    }

    /// One line of the assembly dump into @p line: the offset, @p bytes, and @p text.
    void formatLine(std::string& line,
                    uint64_t offset,
                    std::span<std::byte const> bytes,
                    std::string_view text)
    {
        auto hex = std::string {};
        for (auto const byte: bytes)
            std::format_to(std::back_inserter(hex), "{:02x} ", std::to_integer<unsigned>(byte));
        line.clear();
        std::format_to(
            std::back_inserter(line), "  {:08x}  {:<{}}{}\n", offset, hex, AssemblyBytesColumn, text);
    }

    /// The assembly lines of @p region, into @p sink.
    [[nodiscard]] std::expected<void, DumpError> writeRegionAssembly(DumpInput const& input,
                                                                     machine::Disassembler disassemble,
                                                                     CodeRegion const& region,
                                                                     IDumpSink& sink)
    {
        auto const code = std::span<std::byte const> { input.code.code };
        auto const dataRanges = std::span<CodeRange const> { input.code.dataRanges };
        auto line = std::string {};
        auto offset = uint64_t { region.offset };
        auto const end = uint64_t { region.offset } + region.size;
        while (offset < end)
        {
            auto length = uint64_t { 1 };
            if (auto const* const data = runAt(dataRanges, offset);
                data != nullptr
                && offset + DataEntryBytes <= std::min(end, uint64_t { data->offset } + data->size))
            {
                auto const entry = code.subspan(offset, DataEntryBytes);
                auto value = uint32_t { 0 };
                for (auto const index: std::views::iota(std::size_t { 0 }, DataEntryBytes))
                    value |= std::to_integer<uint32_t>(entry[index]) << (8U * index);
                formatLine(line, offset, entry, std::format(".long {}", static_cast<int32_t>(value)));
                length = DataEntryBytes;
            }
            else if (auto const instruction = contentOf(region.kind) == CodeRegionContent::Data
                                                  ? std::nullopt
                                                  : disassemble(code.first(end), offset))
            {
                auto text = instruction->text;
                if (instruction->target)
                {
                    if (auto const* const reached = runAt(input.map, *instruction->target))
                        text += std::format("  # {:08x} <{}+{:#x}>",
                                            *instruction->target,
                                            reached->name,
                                            *instruction->target - reached->offset);
                    else
                        text += std::format("  # {:08x}", *instruction->target);
                }
                formatLine(line, offset, code.subspan(offset, instruction->length), text);
                length = instruction->length;
            }
            else
                formatLine(line,
                           offset,
                           code.subspan(offset, 1),
                           std::format(".byte {:#04x}", std::to_integer<unsigned>(code[offset])));
            if (auto const written = sink.write(line); !written)
                return written;
            offset += length;
        }
        return {};
    }
} // namespace

std::expected<void, DumpError> assemblyText(DumpInput const& input, IDumpSink& sink)
{
    auto const disassemble = disassemblerFor(input.code.config.target.architecture);
    if (!disassemble)
        return std::unexpected { DumpError::NoDisassembler };
    for (auto const& region: input.selection)
    {
        if (auto const heading = writeHeading(sink, region); !heading)
            return heading;
        if (auto const written = writeRegionAssembly(input, *disassemble, region, sink); !written)
            return written;
    }
    return {};
}

std::optional<machine::Disassembler> disassemblerFor(machine::Architecture architecture) noexcept
{
    auto const found = std::ranges::find(DisassemblerRows, architecture, &DisassemblerRow::architecture);
    if (found == DisassemblerRows.end())
        return std::nullopt;
    return found->disassemble;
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
