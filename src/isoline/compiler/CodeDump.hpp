// SPDX-License-Identifier: Apache-2.0
#pragma once

// Text dumps of a module's compiled code, for a person to read (docs/inspecting-generated-code.md): its map,
// its bytes in hex, its instructions. Each format is a row of DumpFormats, which names it as the command line
// spells it and renders it, so that a new format is a row. A dump goes to an injected IDumpSink line by line,
// never into one growing string, and takes time linear in the code it shows: a module of many functions is
// no more than its size to dump, and a sink that collects the text caps it (StringDumpSink, DumpLimits).

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/compiler/CodeMap.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/machine/Disassembly.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler
{

/// A text dump of compiled code.
enum class DumpFormat : uint8_t
{
    Map,      ///< One line per region: offset, size, kind, function index and name.
    Hex,      ///< Each region's bytes, sixteen to a line, with their offsets.
    Assembly, ///< Each region's instructions, disassembled, with their offsets and bytes.
};

/// The last DumpFormat enumerator.
inline constexpr auto LastDumpFormat = DumpFormat::Assembly;

/// The disassembler of one architecture.
struct DisassemblerRow
{
    machine::Architecture architecture; ///< The architecture.
    machine::Disassembler disassemble;  ///< Its disassembler, decoding from its encoding table.
};

/// The disassembler of @p architecture: its DisassemblerRows row's (CodeDump.cpp; P6 appends arm64's).
/// @return It; none for an architecture without a row.
[[nodiscard]] std::optional<machine::Disassembler> disassemblerFor(
    machine::Architecture architecture) noexcept;

/// Why a dump could not be made.
enum class DumpError : uint8_t
{
    NoDisassembler, ///< The code's architecture has no disassembler (an instruction dump of it).
    TooLarge,       ///< The text would exceed the sink's cap (DumpLimits::maxBytes).
    SinkRefused,    ///< The sink could not take a line (its file or stream refused the write).
};

/// The last DumpError enumerator.
inline constexpr auto LastDumpError = DumpError::SinkRefused;

/// One row of DumpErrors: an error and what a diagnostic says of it.
struct DumpErrorRow
{
    DumpError error;       ///< The error; equal to the row's index.
    std::string_view text; ///< What describe() says of it.
};

/// Every DumpError, in enumerator order.
inline constexpr auto DumpErrors = std::to_array<DumpErrorRow>({
    { .error = DumpError::NoDisassembler, .text = "the code's architecture has no disassembler" },
    { .error = DumpError::TooLarge, .text = "the dump exceeds its cap" },
    { .error = DumpError::SinkRefused, .text = "the dump's output refused a line" },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: DumpErrors)
            if (static_cast<std::size_t>(row.error) != index++)
                return false;
        return index == static_cast<std::size_t>(LastDumpError) + 1;
    }(),
    "DumpErrors must hold one row per DumpError, at the index of its enumerator");

/// What a diagnostic says of @p error (DumpErrors).
[[nodiscard]] constexpr std::string_view describe(DumpError error) noexcept
{
    return DumpErrors[static_cast<std::size_t>(error)].text;
}

/// Where a dump's text goes, one line at a time.
class IDumpSink
{
  public:
    virtual ~IDumpSink() = default;

    /// Takes the next line of the dump.
    /// @param line The line, its newline included.
    /// @return Nothing; or why the dump stops here (TooLarge, SinkRefused).
    [[nodiscard]] virtual std::expected<void, DumpError> write(std::string_view line) = 0;

  protected:
    IDumpSink() = default;
    IDumpSink(IDumpSink const&) = default;
    IDumpSink(IDumpSink&&) = default;
    IDumpSink& operator=(IDumpSink const&) = default;
    IDumpSink& operator=(IDumpSink&&) = default;
};

/// The caps on a dump collected in memory.
struct DumpLimits
{
    /// The most bytes of text a StringDumpSink collects, refused TooLarge: a module's dump takes a few
    /// times its code's bytes (a hex dump about four, an instruction dump about ten), so the default
    /// holds the dump of any module the default compile budget makes.
    uint64_t maxBytes = uint64_t { 1 } << 30;
};

/// A sink that collects the dump's text in memory, up to DumpLimits::maxBytes.
class StringDumpSink final: public IDumpSink
{
  public:
    /// A sink that refuses past @p limits.
    explicit StringDumpSink(DumpLimits limits) noexcept: _limits { limits } {}

    /// Appends @p line; TooLarge, appending nothing, once the text would exceed the cap.
    [[nodiscard]] std::expected<void, DumpError> write(std::string_view line) override;

    /// The text collected so far.
    [[nodiscard]] std::string const& text() const noexcept { return _text; }

    /// The text collected, moved out: the sink is empty afterwards.
    [[nodiscard]] std::string release() noexcept { return std::exchange(_text, {}); }

  private:
    DumpLimits _limits;
    std::string _text;
};

/// What a dump renders: the code, its whole map, and the regions it shows.
struct DumpInput
{
    CompiledCode const& code;              ///< The code.
    std::span<CodeRegion const> map;       ///< Its whole map (codeMapOf(): in code order), which names branch
                                           ///< targets.
    std::span<CodeRegion const> selection; ///< The regions to show: the map, or a part of it.
};

/// One row of DumpFormats: a format, its spelling and its renderer.
struct DumpFormatRow
{
    DumpFormat format;     ///< The format; equal to the row's index.
    std::string_view name; ///< How a command line names it (`--dump=<name>`).
    std::string_view help; ///< What it shows, for a usage text.
    /// Renders @p input in the format, line by line into @p sink.
    std::expected<void, DumpError> (*render)(DumpInput const& input, IDumpSink& sink);
};

/// The map text of @p input's selection: a heading, then `offset size kind index name` per region, the
/// offset in hex, the size in decimal, and the function index (`--function=<index>` selects by it) of a
/// function or an entry adapter, `-` for the others.
/// @param input What to render.
/// @param sink Where its lines go.
/// @return Nothing; or the sink's refusal.
[[nodiscard]] std::expected<void, DumpError> mapText(DumpInput const& input, IDumpSink& sink);

/// The hex text of @p input's selection: per region a heading `name (kind, offset, size bytes):`, then its
/// bytes, sixteen to a line, each line led by its offset.
/// @param input What to render.
/// @param sink Where its lines go.
/// @return Nothing; or the sink's refusal.
[[nodiscard]] std::expected<void, DumpError> hexText(DumpInput const& input, IDumpSink& sink);

/// The assembly text of @p input's selection: per region its heading, then one line per instruction (its
/// offset, its bytes, its text as the target's reference assembler spells it, and the region and offset a
/// branch or a pc-relative operand reaches), the data in the code (CompiledCode::dataRanges) as `.long`s and
/// bytes that are no instruction, the pad's among them, as `.byte`s.
/// Each instruction's region and data run are found by binary search in the map and in dataRanges, both in
/// code order, so that the dump takes time linear in the code, however many functions it has.
/// @param input What to render.
/// @param sink Where its lines go.
/// @return Nothing; NoDisassembler when the code's architecture has none (DisassemblerRows), before any line;
/// or the sink's refusal.
[[nodiscard]] std::expected<void, DumpError> assemblyText(DumpInput const& input, IDumpSink& sink);

/// Every DumpFormat, in enumerator order.
inline constexpr auto DumpFormats = std::to_array<DumpFormatRow>({
    { .format = DumpFormat::Map,
      .name = "map",
      .help = "each function, the trampoline, the trap exit, each entry adapter and each typed entry: "
              "offset, size, kind and name",
      .render = &mapText },
    { .format = DumpFormat::Hex,
      .name = "hex",
      .help = "each region's bytes in hex, sixteen to a line",
      .render = &hexText },
    { .format = DumpFormat::Assembly,
      .name = "asm",
      .help = "each region's instructions in Intel syntax, with their offsets, bytes and branch targets",
      .render = &assemblyText },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: DumpFormats)
            if (static_cast<std::size_t>(row.format) != index++ || row.render == nullptr)
                return false;
        return index == static_cast<std::size_t>(LastDumpFormat) + 1;
    }(),
    "DumpFormats must hold one row per DumpFormat, at the index of its enumerator");

/// The format a command line names @p name.
/// @param name A DumpFormats row's name.
/// @return Its format; none for a name no row has.
[[nodiscard]] std::optional<DumpFormat> dumpFormatNamed(std::string_view name) noexcept;

/// Renders @p input as @p format (DumpFormats) into @p sink.
/// @param format The format.
/// @param input What to render.
/// @param sink Where its lines go.
/// @return Nothing; or why the format cannot render it, or the sink's refusal.
[[nodiscard]] std::expected<void, DumpError> dump(DumpFormat format, DumpInput const& input, IDumpSink& sink);

/// Renders @p input as @p format into memory, within @p limits (StringDumpSink).
/// @param format The format.
/// @param input What to render.
/// @param limits The cap on the text.
/// @return The text; or why the format cannot render it, or TooLarge.
[[nodiscard]] std::expected<std::string, DumpError> dumpText(DumpFormat format,
                                                             DumpInput const& input,
                                                             DumpLimits limits = {});

} // namespace isoline::compiler
