// SPDX-License-Identifier: Apache-2.0
//
// isoline_encoding_samples: prints every sample of every row of the x86-64 encoding table, in table order,
// as `hex<TAB>text<TAB>row` lines (compiler/x86_64/EncodingSamples.hpp), for scripts/check-encodings.py. The
// text is the sample's intended one; with --decoded, it is what the disassembler (compiler/x86_64/
// Disassembler.hpp) reads in the encoder's bytes, and the row the one it decoded them as, so that the same
// oracle holds the disassembler to llvm-mc's reading. Exits 1 if the encoder refuses a sample, or the
// disassembler cannot decode one, naming it on stderr.

#include <cstdio>
#include <expected>
#include <format>
#include <print>
#include <span>
#include <string>
#include <string_view>

#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/EncodingSamples.hpp>

namespace
{

using namespace isoline::compiler::x86_64;

/// Which text a line carries.
enum class Text : uint8_t
{
    Intended, ///< The sample's intended text.
    Decoded,  ///< The disassembler's text of its bytes.
};

/// Prints the line of @p sample.
/// @return Nothing; or why it has none, for stderr.
[[nodiscard]] std::expected<void, std::string> printLine(EncodingSample const& sample, Text text)
{
    auto const name = encodingRow(sample.mnemonic).name;
    if (text == Text::Intended)
    {
        auto const line = sampleLine(sample);
        if (!line)
            return std::unexpected { std::format(
                "{}: {} refused: {}", name, intendedText(sample), describe(line.error())) };
        std::println("{}", *line);
        return {};
    }
    auto const bytes = encodeSample(sample);
    if (!bytes)
        return std::unexpected { std::format(
            "{}: {} refused: {}", name, intendedText(sample), describe(bytes.error())) };
    auto const decoded = decodeInstruction(*bytes);
    if (!decoded)
        return std::unexpected { std::format(
            "{}: {} does not decode: {}", name, hexOf(*bytes), describe(decoded.error())) };
    std::println("{}\t{}\t{}", hexOf(*bytes), textOf(*decoded), encodingRow(decoded->mnemonic).name);
    return {};
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) }.subspan(1);
    auto const text = !arguments.empty() && std::string_view { arguments[0] } == "--decoded" ? Text::Decoded
                                                                                             : Text::Intended;
    auto status = 0;
    for (auto const& row: EncodingTable)
        for (auto const& sample: samplesFor(row.mnemonic))
            if (auto const printed = printLine(sample, text); !printed)
            {
                std::println(stderr, "{}", printed.error());
                status = 1;
            }
    return status;
}
