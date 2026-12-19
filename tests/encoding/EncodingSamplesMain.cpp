// SPDX-License-Identifier: Apache-2.0
//
// isoline_encoding_samples: prints every sample of every row of an encoding table, in table order, as
// `hex<TAB>text<TAB>row` lines (compiler/x86_64/EncodingSamples.hpp, compiler/arm64/EncodingSamples.hpp),
// for scripts/check-encodings.py. `--target x86_64` (the default) or `--target arm64` names the table;
// `--target arm64-vector-immediates` prints arm64's VectorModifiedImmediate row once per row of
// VectorModifiedImmediates.def, so that llvm-mc reads every value of that table as the instruction writing
// it. The text is the sample's intended one; with --decoded (x86-64 only), it is what the disassembler
// (compiler/x86_64/Disassembler.hpp) reads in the encoder's bytes, and the row the one it decoded them as, so
// that the same oracle holds the disassembler to llvm-mc's reading. Exits 1 if the encoder refuses a sample,
// or the disassembler cannot decode one, naming it on stderr; 2 for an unknown argument.

#include <array>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <format>
#include <memory_resource>
#include <print>
#include <span>
#include <string>
#include <string_view>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/EncodingSamples.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/EncodingSamples.hpp>

namespace
{

/// Which text a line carries.
enum class Text : uint8_t
{
    Intended, ///< The sample's intended text.
    Decoded,  ///< The disassembler's text of its bytes.
};

/// Prints the line of x86-64's @p sample.
/// @return Nothing; or why it has none, for stderr.
[[nodiscard]] std::expected<void, std::string> printX64Line(
    isoline::compiler::x86_64::EncodingSample const& sample, Text text)
{
    using namespace isoline::compiler::x86_64;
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

/// Prints every sample of x86-64's table; 1 if the encoder refuses one or the disassembler cannot decode one.
int printX64(Text text)
{
    using namespace isoline::compiler::x86_64;
    auto status = 0;
    for (auto const& row: EncodingTable)
        for (auto const& sample: samplesFor(row.mnemonic))
            if (auto const printed = printX64Line(sample, text); !printed)
            {
                std::println(stderr, "{}", printed.error());
                status = 1;
            }
    return status;
}

/// Prints every sample of arm64's table; 1 if the encoder refuses one, 2 for --decoded (no arm64
/// disassembler).
int printArm64(Text text)
{
    using namespace isoline::compiler::arm64;
    if (text == Text::Decoded)
    {
        std::println(stderr, "isoline_encoding_samples: --decoded has no arm64 disassembler to read with");
        return 2;
    }
    auto status = 0;
    for (auto const& row: EncodingTable)
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        for (auto const& sample: samplesFor(row.mnemonic, memory))
        {
            auto const line = sampleLine(sample);
            if (!line)
            {
                std::println(
                    stderr, "{}: {} refused: {}", row.name, intendedText(sample), describe(line.error()));
                status = 1;
                continue;
            }
            std::println("{}", *line);
        }
    }
    return status;
}

/// Prints arm64's VectorModifiedImmediate row writing every value of VectorModifiedImmediates.def, into
/// v0 … v31 in turn; 1 if the encoder refuses one, 2 for --decoded (no arm64 disassembler).
int printArm64VectorImmediates(Text text)
{
    using namespace isoline::compiler::arm64;
    if (text == Text::Decoded)
    {
        std::println(stderr, "isoline_encoding_samples: --decoded has no arm64 disassembler to read with");
        return 2;
    }
    auto status = 0;
    auto destination = uint8_t { 0 };
    for (auto const& row: vectorModifiedImmediates())
    {
        auto sample = EncodingSample { .mnemonic = Mnemonic::VectorModifiedImmediate, .operandCount = 2 };
        sample.operands[0] = isoline::compiler::machine::RegisterOperand {
            .name =
                isoline::compiler::machine::RegisterName::of(isoline::compiler::machine::PhysicalRegister {
                    .registerClass = isoline::compiler::machine::RegisterClass::Float,
                    .number = destination })
        };
        sample.operands[1] =
            isoline::compiler::machine::Immediate { .value = static_cast<int64_t>(row.value) };
        destination = static_cast<uint8_t>((destination + 1) % RegistersPerFile);
        auto const line = sampleLine(sample);
        if (!line)
        {
            std::println(
                stderr, "VectorModifiedImmediate: {:#x} refused: {}", row.value, describe(line.error()));
            status = 1;
            continue;
        }
        std::println("{}", *line);
    }
    return status;
}

/// One table the program prints: its --target name and its printer.
struct TargetRow
{
    std::string_view name;
    int (*print)(Text);
};

constexpr auto TargetTable = std::to_array<TargetRow>({
    { .name = "x86_64", .print = printX64 },
    { .name = "arm64", .print = printArm64 },
    { .name = "arm64-vector-immediates", .print = printArm64VectorImmediates },
});

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) }.subspan(1);
    auto target = std::string_view { TargetTable[0].name };
    auto text = Text::Intended;
    auto rest = arguments;
    while (!rest.empty())
    {
        auto const argument = std::string_view { rest.front() };
        rest = rest.subspan(1);
        if (argument == "--decoded")
            text = Text::Decoded;
        else if (argument == "--target" && !rest.empty())
        {
            target = rest.front();
            rest = rest.subspan(1);
        }
        else
        {
            std::println(stderr,
                         "usage: isoline_encoding_samples [--target x86_64|arm64|arm64-vector-immediates] "
                         "[--decoded]");
            return 2;
        }
    }
    for (auto const& row: TargetTable)
        if (row.name == target)
            return row.print(text);
    std::println(stderr,
                 "isoline_encoding_samples: unknown target {} (x86_64, arm64, arm64-vector-immediates)",
                 target);
    return 2;
}
