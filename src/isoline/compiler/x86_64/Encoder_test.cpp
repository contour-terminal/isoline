// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/MachineVerifier.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/EncodingSamples.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>

using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::ConstantOperand;
using isoline::compiler::machine::IndexExtension;
using isoline::compiler::machine::LabelOperand;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::MemoryOperand;
using isoline::compiler::machine::RegisterClass;
using isoline::compiler::machine::RegisterKind;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::compiler::machine::VirtualRegister;
using isoline::compiler::x86_64::ConditionCode;
using isoline::compiler::x86_64::encode;
using isoline::compiler::x86_64::EncodeError;
using isoline::compiler::x86_64::EncodeLabels;
using isoline::compiler::x86_64::encodeSample;
using isoline::compiler::x86_64::EncodingSample;
using isoline::compiler::x86_64::EncodingTable;
using isoline::compiler::x86_64::explicitSlots;
using isoline::compiler::x86_64::Gpr;
using isoline::compiler::x86_64::hexOf;
using isoline::compiler::x86_64::intendedText;
using isoline::compiler::x86_64::isMemoryKind;
using isoline::compiler::x86_64::isRegisterKind;
using isoline::compiler::x86_64::MaximumSamplesPerRow;
using isoline::compiler::x86_64::Mnemonic;
using isoline::compiler::x86_64::MnemonicCount;
using isoline::compiler::x86_64::physical;
using isoline::compiler::x86_64::RegistersPerFile;
using isoline::compiler::x86_64::SampleBreadth;
using isoline::compiler::x86_64::sampleBreadthOf;
using isoline::compiler::x86_64::sampleLine;
using isoline::compiler::x86_64::samplesFor;
using isoline::compiler::x86_64::Xmm;

namespace
{

/// An operand naming @p reg.
MachineOperand operandOf(Gpr reg)
{
    return RegisterOperand { .name = RegisterName::of(physical(reg)) };
}

/// An operand naming @p reg.
MachineOperand operandOf(Xmm reg)
{
    return RegisterOperand { .name = RegisterName::of(physical(reg)) };
}

MachineOperand operandOf(MachineOperand operand)
{
    return operand;
}

/// An immediate operand.
MachineOperand operandOf(int64_t value)
{
    return isoline::compiler::machine::Immediate { .value = value };
}

/// An immediate operand holding @p code.
MachineOperand operandOf(ConditionCode code)
{
    return isoline::compiler::machine::Immediate { .value = static_cast<int64_t>(code) };
}

/// [@p base + @p displacement].
MachineOperand mem(Gpr base, int64_t displacement = 0)
{
    return MemoryOperand { .base = RegisterName::of(physical(base)), .displacement = displacement };
}

/// [@p base + @p scale × @p index + @p displacement].
MachineOperand mem(Gpr base, Gpr index, uint8_t scale, int64_t displacement = 0)
{
    return MemoryOperand { .base = RegisterName::of(physical(base)),
                           .index = RegisterName::of(physical(index)),
                           .scale = scale,
                           .displacement = displacement };
}

/// An operand naming the opmask register @p reg: an Immediate of its number.
MachineOperand operandOf(isoline::compiler::x86_64::Opmask reg)
{
    return isoline::compiler::machine::Immediate { .value = static_cast<int64_t>(reg) };
}

/// What encode() makes of @p operands: their bytes as hex, every label bound at the instruction's end.
template <typename... Operands>
std::expected<std::string, EncodeError> encoded(Mnemonic mnemonic, Operands... operands)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    auto const label = std::to_array({ buffer.createLabel() });
    auto const list = std::to_array<MachineOperand>({ operandOf(operands)... });
    auto const result = encode(mnemonic, list, EncodeLabels { .blocks = label, .constants = label }, buffer);
    if (!result)
        return std::unexpected { result.error() };
    buffer.bind(label[0]);
    REQUIRE(buffer.resolve().has_value());
    return hexOf(buffer.bytes());
}

/// What encode() makes of @p operands under @p options: their bytes as hex.
template <typename... Operands>
std::expected<std::string, EncodeError> encodedWith(isoline::compiler::x86_64::EvexOptions const& options,
                                                    Mnemonic mnemonic,
                                                    Operands... operands)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    auto const label = std::to_array({ buffer.createLabel() });
    auto const list = std::to_array<MachineOperand>({ operandOf(operands)... });
    auto const result =
        encode(mnemonic, list, options, EncodeLabels { .blocks = label, .constants = label }, buffer);
    if (!result)
        return std::unexpected { result.error() };
    buffer.bind(label[0]);
    REQUIRE(buffer.resolve().has_value());
    return hexOf(buffer.bytes());
}

/// The bytes encode() makes of @p operands, as hex.
template <typename... Operands>
std::string bytesOf(Mnemonic mnemonic, Operands... operands)
{
    auto const result = encoded(mnemonic, operands...);
    if (!result)
        UNSCOPED_INFO("refused: " << isoline::compiler::x86_64::describe(result.error()));
    REQUIRE(result.has_value());
    return *result;
}

/// Why encode() refuses @p operands.
template <typename... Operands>
EncodeError refusalOf(Mnemonic mnemonic, Operands... operands)
{
    auto const result = encoded(mnemonic, operands...);
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

/// A sample of @p mnemonic over @p operands, its label at @p distance.
template <typename... Operands>
EncodingSample sampleOf(Mnemonic mnemonic, uint32_t distance, Operands... operands)
{
    auto sample = EncodingSample { .mnemonic = mnemonic,
                                   .operandCount = sizeof...(Operands),
                                   .labelDistance = distance };
    auto const list = std::to_array<MachineOperand>({ operandOf(operands)... });
    for (auto const index: std::views::iota(std::size_t { 0 }, list.size()))
        sample.operands[index] = list[index];
    return sample;
}

/// The row named @p name; none where the table has no such row.
std::optional<Mnemonic> mnemonicNamed(std::string_view name)
{
    auto const found = std::ranges::find(EncodingTable, name, &isoline::compiler::x86_64::EncodingRow::name);
    if (found == EncodingTable.end())
        return std::nullopt;
    return found->mnemonic;
}

/// The XMM registers every vector role of a row is sampled with: both ends of each half of the file, so that
/// a dropped or uninverted REX.R, X or B, or VEX.R, X, B or vvvv bit, names another register (D24's 128-bit
/// half); and xmm10, which a swap of a field's low bits (ModRM's, vvvv's, /is4's) turns into another
/// register, as it turns none of the other four.
constexpr auto RoleRegisters = std::to_array<uint32_t>({ 0, 7, 8, 10, 15 });

/// Whether @p row has an XMM register among its explicit operands.
bool isVectorRow(isoline::compiler::x86_64::EncodingRow const& row)
{
    return std::ranges::any_of(explicitSlots(row), [](isoline::compiler::x86_64::OperandSlot const& slot) {
        return slot.kind == isoline::compiler::x86_64::OperandKind::Vector;
    });
}

/// Whether @p row is encoded with a VEX prefix.
bool isVexRow(isoline::compiler::x86_64::EncodingRow const& row)
{
    return isoline::compiler::x86_64::prefixRow(row.prefix).kind
           == isoline::compiler::x86_64::PrefixKind::Vex;
}

/// The lines of the cached agreement, tests/encoding/x86_64.golden, read once for every case that checks
/// against it.
std::vector<std::string> const& goldenLines()
{
    static auto const lines = [] {
        auto stream = std::ifstream { ISOLINE_SOURCE_DIR "/tests/encoding/x86_64.golden" };
        REQUIRE(stream.good());
        auto read = std::vector<std::string> {};
        auto line = std::string {};
        while (std::getline(stream, line))
            read.push_back(line);
        return read;
    }();
    return lines;
}

/// goldenLines() as a set, built once: what a case looks a sample's line up in.
std::set<std::string> const& goldenSet()
{
    static auto const lines = std::set<std::string> { goldenLines().begin(), goldenLines().end() };
    return lines;
}

/// The instruction @p intelTemplate names: its first word, without a predicate spelled in it (cmp{2}ps is
/// cmpps) and past llvm-mc's `{vex}` pseudo-prefix (`{vex} vpdpwssd` is vpdpwssd).
std::string instructionWordOf(std::string_view intelTemplate)
{
    if (intelTemplate.starts_with("{vex} "))
        intelTemplate.remove_prefix(std::string_view { "{vex} " }.size());
    auto word = std::string { intelTemplate.substr(0, intelTemplate.find(' ')) };
    if (auto const open = word.find('{'); open != std::string::npos)
        word.erase(open, word.find('}', open) - open + 1);
    return word;
}

/// Whether @p row's samples put each of RoleRegisters in each of its vector roles, and llvm-mc agreed with
/// every sample: its line is in @p golden, the cached agreement (scripts/check-encodings.py writes it only
/// then).
void checkSampledAndAgreed(isoline::compiler::x86_64::EncodingRow const& row,
                           std::set<std::string> const& golden)
{
    INFO(row.name);
    auto const slots = explicitSlots(row);
    auto const samples = samplesFor(row.mnemonic);
    REQUIRE_FALSE(samples.empty());
    for (auto const slot: std::views::iota(std::size_t { 0 }, slots.size()))
    {
        if (slots[slot].kind != isoline::compiler::x86_64::OperandKind::Vector)
            continue;
        INFO("slot " << slot);
        auto seen = std::set<uint32_t> {};
        for (auto const& sample: samples)
            seen.insert(std::get<RegisterOperand>(sample.operands[slot]).name.number);
        for (auto const reg: RoleRegisters)
            CHECK(seen.contains(reg));
    }
    for (auto const& sample: samples)
    {
        auto const line = sampleLine(sample);
        REQUIRE(line.has_value());
        if (!golden.contains(*line))
        {
            INFO(*line);
            CHECK(golden.contains(*line));
        }
    }
}

} // namespace

TEST_CASE("Encoder.tableIsComplete")
{
    // Row order is Mnemonic order (static_asserted too), names are unique, and every row has samples.
    REQUIRE(EncodingTable.size() == MnemonicCount);
    auto names = std::set<std::string_view> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, EncodingTable.size()))
    {
        auto const& row = EncodingTable[index];
        INFO(row.name);
        CHECK(static_cast<std::size_t>(row.mnemonic) == index);
        CHECK(names.insert(row.name).second);
        auto const samples = samplesFor(row.mnemonic);
        CHECK_FALSE(samples.empty());
        CHECK(samples.size() <= MaximumSamplesPerRow);
    }
}

TEST_CASE("Encoder.knownBytes")
{
    // Hand-checked anchors: REX.R for r9 in ModRM.reg; r12's SIB and r13's disp8 as bases; sil's own REX.
    CHECK(bytesOf(Mnemonic::Add64RR, Gpr::Rax, Gpr::R9) == "4c 01 c8");
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::R12)) == "49 8b 04 24");
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::R13)) == "49 8b 45 00");
    CHECK(bytesOf(Mnemonic::Movzx32R8, Gpr::Rax, Gpr::Rsi) == "40 0f b6 c6");
    // A byte register of the first four needs no REX; sil, dil and r9b do, in either field.
    CHECK(bytesOf(Mnemonic::Test8RR, Gpr::Rax, Gpr::Rcx) == "84 c8");
    CHECK(bytesOf(Mnemonic::Test8RR, Gpr::Rsi, Gpr::Rdi) == "40 84 fe");
    CHECK(bytesOf(Mnemonic::Test8RR, Gpr::R9, Gpr::Rax) == "41 84 c1");

    // And the special cases one at a time: rsp and rbp bases, a disp32, an index with REX.X, rip.
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::Rsp, 8)) == "48 8b 44 24 08");
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::Rbp)) == "48 8b 45 00");
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rcx, mem(Gpr::Rax, 128)) == "48 8b 88 80 00 00 00");
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::Rcx, Gpr::R10, 8, -8)) == "4a 8b 44 d1 f8");
    // A SIB base of 101 (rbp, r13) under mod 00 means no base: with an index of scale 1 and no displacement,
    // base and index trade places, the same address with no disp8 (#42); scaled, it takes a disp8 of 0.
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::R13, Gpr::Rcx, 1)) == "4a 8b 04 29");
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::R13, Gpr::R9, 1)) == "4b 8b 04 29");
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::R13, Gpr::Rbp, 1)) == "49 8b 44 2d 00");
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::Rbp, Gpr::Rax, 2)) == "48 8b 44 45 00");
    CHECK(bytesOf(Mnemonic::Lea64RM, Gpr::Rax, MachineOperand { ConstantOperand { .slot = 0 } })
          == "48 8d 05 00 00 00 00");
    // A rip-relative operand counts from the instruction's end, past its immediate.
    CHECK(bytesOf(Mnemonic::Mov64MI32, MachineOperand { ConstantOperand { .slot = 0 } }, int64_t { -1 })
          == "48 c7 05 00 00 00 00 ff ff ff ff");
    // The opcode's low bits, a condition code, an 8-byte immediate and a rel32.
    CHECK(bytesOf(Mnemonic::Push64R, Gpr::R13) == "41 55");
    CHECK(bytesOf(Mnemonic::Setcc8R, ConditionCode::Equal, Gpr::Rdi) == "40 0f 94 c7");
    CHECK(bytesOf(Mnemonic::Mov64RI, Gpr::R8, int64_t { -2 }) == "49 b8 fe ff ff ff ff ff ff ff");
    CHECK(bytesOf(Mnemonic::Mov64RI, Gpr::Rax, int64_t { 0x1234'5678'9abc'def0 })
          == "48 b8 f0 de bc 9a 78 56 34 12");
    CHECK(bytesOf(Mnemonic::Jcc, ConditionCode::Below, MachineOperand { LabelOperand {} })
          == "0f 82 00 00 00 00");
    // The mandatory prefix comes before REX.
    CHECK(bytesOf(Mnemonic::Lzcnt64RR, Gpr::R11, Gpr::Rax) == "f3 4c 0f bd d8");
    CHECK(bytesOf(Mnemonic::RoundsdRRI, Xmm::Xmm9, Xmm::Xmm1, int64_t { 9 }) == "66 44 0f 3a 0b c9 09");
}

TEST_CASE("EncodingSamples.intendedTextNamesEveryOperand")
{
    CHECK(intendedText(sampleOf(Mnemonic::Mov64RR, 0, Gpr::Rax, Gpr::R9)) == "mov rax, r9");
    CHECK(intendedText(sampleOf(Mnemonic::Mov64RM, 0, Gpr::Rax, mem(Gpr::R12, 8)))
          == "mov rax, qword ptr [r12 + 8]");
    CHECK(intendedText(sampleOf(Mnemonic::Mov32RM, 0, Gpr::R9, mem(Gpr::Rcx, Gpr::Rax, 4, -128)))
          == "mov r9d, dword ptr [rcx + 4*rax - 128]");
    CHECK(intendedText(sampleOf(Mnemonic::Movzx32R8, 0, Gpr::Rax, Gpr::Rsi)) == "movzx eax, sil");
    CHECK(intendedText(sampleOf(Mnemonic::Test8RR, 0, Gpr::Rsi, Gpr::Rdi)) == "test sil, dil");
    CHECK(intendedText(sampleOf(Mnemonic::Lea64RM, 8, Gpr::Rax, MachineOperand { ConstantOperand {} }))
          == "lea rax, [rip + 8]");
    CHECK(intendedText(sampleOf(Mnemonic::Add32RI, 0, Gpr::Rax, int64_t { -1 })) == "add eax, 4294967295");
    CHECK(intendedText(sampleOf(Mnemonic::Add64RI, 0, Gpr::Rax, int64_t { -1 })) == "add rax, -1");
    CHECK(intendedText(sampleOf(Mnemonic::Cmovcc64RR, 0, ConditionCode::AboveOrEqual, Gpr::Rax, Gpr::Rcx))
          == "cmovae rax, rcx");
    CHECK(
        intendedText(sampleOf(Mnemonic::Jcc, 128, ConditionCode::Greater, MachineOperand { LabelOperand {} }))
        == "jg 128");
    CHECK(intendedText(sampleOf(Mnemonic::Shl64RCl, 0, Gpr::R8)) == "shl r8, cl");

    // Every row's samples render distinct texts: a template that dropped an operand would render two samples
    // differing only in it alike.
    for (auto const& row: EncodingTable)
    {
        INFO(row.name);
        auto texts = std::set<std::string> {};
        auto const samples = samplesFor(row.mnemonic);
        for (auto const& sample: samples)
            texts.insert(intendedText(sample));
        CHECK(texts.size() == samples.size());
    }
}

TEST_CASE("EncodingSamples.coverEverySlotValue")
{
    // The XMM rows P5's generated code selects, sampled at full breadth, are legacy SSE rows, and they are
    // the only rows of the XMM file sampled so.
    for (auto const& row: EncodingTable)
    {
        auto const selected = row.mnemonic >= isoline::compiler::x86_64::SelectedVectorRowsFrom
                              && row.mnemonic <= isoline::compiler::x86_64::SelectedVectorRowsThrough;
        INFO(row.name);
        if (selected)
        {
            CHECK(isVectorRow(row));
            CHECK_FALSE(isVexRow(row));
        }
        CHECK((sampleBreadthOf(row.mnemonic) == SampleBreadth::Every) == (selected || !isVectorRow(row)));
    }
    // Each register in each register slot, and every base, index, scale and rip in each memory slot.
    for (auto const& row: EncodingTable)
    {
        INFO(row.name);
        auto const slots = explicitSlots(row);
        auto const samples = samplesFor(row.mnemonic);
        for (auto const slot: std::views::iota(std::size_t { 0 }, slots.size()))
        {
            auto const kind = slots[slot].kind;
            INFO("slot " << slot);
            if (isRegisterKind(kind))
            {
                // A narrowly sampled vector slot takes SampleVectorRegisters (vexRowsMatchLlvmMc and
                // everyVectorRowExercised check which), any other every register.
                auto seen = std::set<uint32_t> {};
                for (auto const& sample: samples)
                    seen.insert(std::get<RegisterOperand>(sample.operands[slot]).name.number);
                // A row with an EVEX form takes SampleEvexVectorRegisters there too (its EVEX samples).
                auto const vectorRegisters = isoline::compiler::x86_64::hasEvexForm(row)
                                                 ? isoline::compiler::x86_64::SampleEvexVectorRegisters.size()
                                                 : isoline::compiler::x86_64::SampleVectorRegisters.size();
                CHECK(seen.size()
                      == (kind == isoline::compiler::x86_64::OperandKind::Vector
                                  && sampleBreadthOf(row.mnemonic) == SampleBreadth::Vector
                              ? vectorRegisters
                              : RegistersPerFile));
            }
            // An EVEX row's memory slot takes evexAddresses() alone: its addressing is the VEX rows' (one
            // encodeAddress()), and evexRowsMatchLlvmMc checks its disp8·N edges and EVEX's X and B.
            if (isMemoryKind(kind)
                && isoline::compiler::x86_64::prefixRow(row.prefix).kind
                       != isoline::compiler::x86_64::PrefixKind::Evex)
            {
                auto bases = std::set<uint32_t> {};
                auto indexes = std::set<uint32_t> {};
                auto scales = std::set<uint32_t> {};
                auto rip = false;
                auto baseWithoutDisplacement = std::set<uint32_t> {};
                auto indexedBaseWithoutDisplacement = std::set<uint32_t> {};
                for (auto const& sample: samples)
                {
                    if (std::holds_alternative<ConstantOperand>(sample.operands[slot]))
                    {
                        rip = true;
                        continue;
                    }
                    auto const& address = std::get<MemoryOperand>(sample.operands[slot]);
                    bases.insert(address.base.number);
                    if (address.index.kind == RegisterKind::Physical)
                    {
                        indexes.insert(address.index.number);
                        scales.insert(address.scale);
                        if (address.displacement == 0)
                            indexedBaseWithoutDisplacement.insert(address.base.number);
                    }
                    else if (address.displacement == 0)
                        baseWithoutDisplacement.insert(address.base.number);
                }
                CHECK(bases.size() == RegistersPerFile);
                CHECK(indexes.size() == RegistersPerFile - 1); // every one but rsp
                CHECK(scales.size() == 4);
                CHECK(rip);
                CHECK(baseWithoutDisplacement.contains(static_cast<uint32_t>(Gpr::Rbp)));
                CHECK(baseWithoutDisplacement.contains(static_cast<uint32_t>(Gpr::R13)));
                CHECK(baseWithoutDisplacement.contains(static_cast<uint32_t>(Gpr::Rsp)));
                CHECK(baseWithoutDisplacement.contains(static_cast<uint32_t>(Gpr::R12)));
                // An rbp or r13 base with an index and no displacement: SIB's base 101 needs a disp8 then
                // too.
                CHECK(indexedBaseWithoutDisplacement.contains(static_cast<uint32_t>(Gpr::Rbp)));
                CHECK(indexedBaseWithoutDisplacement.contains(static_cast<uint32_t>(Gpr::R13)));
            }
        }
    }
}

TEST_CASE("Encoder.matchesTheCachedAgreement")
{
    // Every sample's hex, intended text and row equal tests/encoding/x86_64.golden, line by line: the cached
    // agreement of llvm-mc (scripts/check-encodings.py) with the intended text, which an offline run cannot
    // ask llvm-mc for.
    auto const& golden = goldenLines();
    auto rows = std::set<std::string> {};
    auto line = std::size_t { 0 };
    for (auto const& row: EncodingTable)
    {
        for (auto const& sample: samplesFor(row.mnemonic))
        {
            auto const text = sampleLine(sample);
            REQUIRE(text.has_value());
            REQUIRE(line < golden.size());
            if (*text != golden[line])
            {
                INFO("golden line " << line + 1);
                REQUIRE(*text == golden[line]);
            }
            ++line;
        }
        rows.insert(std::string { row.name });
    }
    CHECK(line == golden.size());
    // Every row appears in the golden, by its name in the last column.
    auto goldenRows = std::set<std::string> {};
    for (auto const& entry: golden)
        goldenRows.insert(entry.substr(entry.rfind('\t') + 1));
    CHECK(goldenRows == rows);
}

TEST_CASE("Encoder.refusesUnencodable")
{
    // A displacement past a signed 32 bits, either way.
    CHECK(refusalOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::Rcx, int64_t { 1 } << 31))
          == EncodeError::DisplacementOutOfRange);
    CHECK(refusalOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::Rcx, -(int64_t { 1 } << 31) - 1))
          == EncodeError::DisplacementOutOfRange);
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::Rcx, std::numeric_limits<int32_t>::min()))
          == "48 8b 81 00 00 00 80");

    // An index SIB cannot hold, a scale it cannot, an index extension, an absolute address.
    CHECK(refusalOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::Rcx, Gpr::Rsp, 1))
          == EncodeError::IndexIsStackPointer);
    CHECK(refusalOf(Mnemonic::Mov64RM, Gpr::Rax, mem(Gpr::Rcx, Gpr::Rdx, 3)) == EncodeError::InvalidScale);
    auto extended = std::get<MemoryOperand>(mem(Gpr::Rcx, Gpr::Rdx, 4));
    extended.extension = IndexExtension::ZeroExtend32;
    CHECK(refusalOf(Mnemonic::Mov64RM, Gpr::Rax, MachineOperand { extended })
          == EncodeError::IndexExtensionUnsupported);
    CHECK(refusalOf(Mnemonic::Mov64RM, Gpr::Rax, MachineOperand { MemoryOperand { .displacement = 8 } })
          == EncodeError::AbsoluteAddress);

    // Immediates past their field, and a rounding mode that defers to MXCSR.
    CHECK(refusalOf(Mnemonic::Add64RI8, Gpr::Rax, int64_t { 128 }) == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::Add64RI8, Gpr::Rax, int64_t { -129 }) == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::Shl64RI8, Gpr::Rax, int64_t { -1 }) == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::Add64RI, Gpr::Rax, int64_t { 1 } << 31) == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::Add32RI, Gpr::Rax, int64_t { 1 } << 32) == EncodeError::ImmediateOutOfRange);
    CHECK(bytesOf(Mnemonic::Add32RI, Gpr::Rax, (int64_t { 1 } << 32) - 1) == "81 c0 ff ff ff ff");
    CHECK(refusalOf(Mnemonic::RoundssRRI, Xmm::Xmm0, Xmm::Xmm1, int64_t { 4 })
          == EncodeError::RoundingUsesMxcsr);
    CHECK(refusalOf(Mnemonic::RoundssRRI, Xmm::Xmm0, Xmm::Xmm1, int64_t { 16 })
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::Jcc, int64_t { 16 }, MachineOperand { LabelOperand {} })
          == EncodeError::ImmediateOutOfRange);
    // A comparison predicate past cmpps's eight, or past vcmpps's 32; a blend's fourth register no XMM one.
    CHECK(refusalOf(Mnemonic::CmppsRRI, Xmm::Xmm0, Xmm::Xmm1, int64_t { 8 })
          == EncodeError::ImmediateOutOfRange);
    CHECK(bytesOf(Mnemonic::VcmppsRRRI, Xmm::Xmm0, Xmm::Xmm1, Xmm::Xmm2, int64_t { 31 }) == "c5 f0 c2 c2 1f");
    CHECK(refusalOf(Mnemonic::VcmppsRRRI, Xmm::Xmm0, Xmm::Xmm1, Xmm::Xmm2, int64_t { 32 })
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::VpblendvbRRRR, Xmm::Xmm0, Xmm::Xmm1, Xmm::Xmm2, Gpr::Rax)
          == EncodeError::OperandMismatch);

    // Operands of the wrong count, kind or class; a virtual register; a label no label stands for.
    CHECK(refusalOf(Mnemonic::Add64RR, Gpr::Rax) == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::Add64RR, Gpr::Rax, Xmm::Xmm1) == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::AddssRR, Xmm::Xmm0, Gpr::Rax) == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::Add64RR, Gpr::Rax, int64_t { 1 }) == EncodeError::OperandMismatch);
    // An opmask register's operand that is no immediate, or one past k7.
    CHECK(refusalOf(Mnemonic::KmovbKR, Gpr::Rax, Gpr::Rcx) == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::KmovbKR, int64_t { 8 }, Gpr::Rcx) == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::KmovbKR, int64_t { -1 }, Gpr::Rcx) == EncodeError::OperandMismatch);
    // A physical register past its file: a general one past r15, a vector one past xmm31.
    auto const pastFile = [](RegisterClass registerClass, uint32_t number) {
        return MachineOperand { RegisterOperand { .name = RegisterName { .kind = RegisterKind::Physical,
                                                                         .registerClass = registerClass,
                                                                         .number = number } } };
    };
    CHECK(refusalOf(Mnemonic::Add64RR, Gpr::Rax, pastFile(RegisterClass::General, RegistersPerFile))
          == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::VpadddRRR,
                    Xmm::Xmm1,
                    Xmm::Xmm2,
                    pastFile(RegisterClass::Float,
                             static_cast<uint32_t>(isoline::compiler::x86_64::EvexVectorRegisters)))
          == EncodeError::OperandMismatch);
    // A virtual register in a vector slot, which no EVEX choice looks past.
    CHECK(refusalOf(Mnemonic::VpadddRRR,
                    Xmm::Xmm1,
                    Xmm::Xmm2,
                    MachineOperand { RegisterOperand {
                        .name = RegisterName::of(VirtualRegister { 3 }, RegisterClass::Float) } })
          == EncodeError::UnallocatedRegister);
    CHECK(refusalOf(Mnemonic::Add64RM, Gpr::Rax, Gpr::Rcx) == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::Mov64RM, Gpr::Rax, Xmm::Xmm0) == EncodeError::OperandMismatch);
    auto const virtualRegister = MachineOperand { RegisterOperand {
        .name = RegisterName::of(VirtualRegister { 3 }, RegisterClass::General) } };
    CHECK(refusalOf(Mnemonic::Add64RR, Gpr::Rax, virtualRegister) == EncodeError::UnallocatedRegister);
    CHECK(refusalOf(Mnemonic::Mov64RM,
                    Gpr::Rax,
                    MachineOperand { MemoryOperand {
                        .base = RegisterName::of(VirtualRegister { 3 }, RegisterClass::General) } })
          == EncodeError::UnallocatedRegister);
    CHECK(refusalOf(Mnemonic::Mov64RM,
                    Gpr::Rax,
                    MachineOperand { MemoryOperand { .base = RegisterName::of(physical(Xmm::Xmm2)) } })
          == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::Jmp,
                    MachineOperand { LabelOperand { .block = isoline::compiler::machine::BlockId { 1 } } })
          == EncodeError::UnknownLabel);
    CHECK(refusalOf(Mnemonic::Lea64RM, Gpr::Rax, MachineOperand { ConstantOperand { .slot = 1 } })
          == EncodeError::UnknownLabel);

    // A refused instruction emits nothing.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    auto const operands = std::to_array<MachineOperand>({ operandOf(Gpr::Rax), mem(Gpr::Rcx, Gpr::Rsp, 1) });
    REQUIRE_FALSE(encode(Mnemonic::Mov64RM, operands, EncodeLabels {}, buffer).has_value());
    CHECK(buffer.offset() == 0);
}

TEST_CASE("EncodingSamples.everySampleEncodes")
{
    // The samples are encodable by construction; a refusal would hide a row from the oracle.
    for (auto const& row: EncodingTable)
        for (auto const& sample: samplesFor(row.mnemonic))
        {
            auto const bytes = encodeSample(sample);
            if (!bytes)
            {
                INFO(row.name << ": " << intendedText(sample));
                CHECK(bytes.has_value());
            }
        }
}

TEST_CASE("Encoder.wellFormedRefusesBrokenRows")
{
    // The table's static_assert, run on the rows at run time and on rows broken one column at a time.
    for (auto const& row: EncodingTable)
    {
        INFO(row.name);
        CHECK(isoline::compiler::x86_64::isWellFormed(row));
    }
    using isoline::compiler::x86_64::encodingRow;
    using isoline::compiler::x86_64::Immediate;
    using isoline::compiler::x86_64::isWellFormed;
    using isoline::compiler::x86_64::ModRm;
    auto const& add = encodingRow(Mnemonic::Add64RR);
    auto broken = add;
    broken.modRm = ModRm::Digit0; // ModRM.reg holds an operand
    CHECK_FALSE(isWellFormed(broken));
    broken = add;
    broken.immediate = Immediate::Bits8; // no immediate slot
    CHECK_FALSE(isWellFormed(broken));
    broken = add;
    broken.intelTemplate = "add {0}"; // an operand unnamed
    CHECK_FALSE(isWellFormed(broken));
    broken.intelTemplate = "add {0}, {0}"; // one named twice
    CHECK_FALSE(isWellFormed(broken));
    broken.intelTemplate = "add {0}, {2}"; // a third operand the form lacks
    CHECK_FALSE(isWellFormed(broken));
    broken.intelTemplate = "add {0}, {1"; // an open placeholder
    CHECK_FALSE(isWellFormed(broken));
    broken = add;
    broken.opcode.count = 0;
    CHECK_FALSE(isWellFormed(broken));
    broken = add;
    broken.slots = add.slots.first(1); // fewer slots than the form's operands
    CHECK_FALSE(isWellFormed(broken));
    // An immediate slot in ModRM.rm, and an explicit operand where an implicit one belongs.
    auto const& addImmediate = encodingRow(Mnemonic::Add64RI);
    broken = add;
    broken.slots = addImmediate.slots;
    CHECK_FALSE(isWellFormed(broken));
    auto const& divide = encodingRow(Mnemonic::Div64R);
    auto const wrongImplicit = std::to_array({ divide.slots[0], divide.slots[0] });
    broken = divide;
    broken.slots = wrongImplicit;
    CHECK_FALSE(isWellFormed(broken));
    // A form without ModRM that names one, and a ModRM-only form without a digit.
    broken = encodingRow(Mnemonic::Ret);
    broken.modRm = ModRm::Register;
    CHECK_FALSE(isWellFormed(broken));
    broken = encodingRow(Mnemonic::Neg64R);
    broken.modRm = ModRm::Register;
    CHECK_FALSE(isWellFormed(broken));
    // A VEX.vvvv operand under a prefix that is no VEX, and one that is no register.
    auto const& andn = encodingRow(Mnemonic::Andn64RRR);
    broken = andn;
    broken.prefix = isoline::compiler::x86_64::Prefix::None;
    CHECK_FALSE(isWellFormed(broken));
    auto memoryVex = std::to_array({ andn.slots[0], andn.slots[1], andn.slots[2] });
    memoryVex[1].kind = isoline::compiler::x86_64::OperandKind::Memory32;
    broken = andn;
    broken.slots = memoryVex;
    CHECK_FALSE(isWellFormed(broken));
    // A register in the immediate under a prefix that is no VEX, and one that is no XMM register; an implicit
    // xmm0 whose kind is a general register's.
    auto const& blend = encodingRow(Mnemonic::VpblendvbRRRR);
    broken = blend;
    broken.prefix = isoline::compiler::x86_64::Prefix::Hex66;
    CHECK_FALSE(isWellFormed(broken));
    auto generalIs4 = std::to_array({ blend.slots[0], blend.slots[1], blend.slots[2], blend.slots[3] });
    generalIs4[3].kind = isoline::compiler::x86_64::OperandKind::General64;
    broken = blend;
    broken.slots = generalIs4;
    CHECK_FALSE(isWellFormed(broken));
    auto const& legacyBlend = encodingRow(Mnemonic::PblendvbRR);
    auto generalXmm0 = std::to_array({ legacyBlend.slots[0], legacyBlend.slots[1], legacyBlend.slots[2] });
    generalXmm0[2].kind = isoline::compiler::x86_64::OperandKind::General64;
    broken = legacyBlend;
    broken.slots = generalXmm0;
    CHECK_FALSE(isWellFormed(broken));
}

TEST_CASE("Encoder.evexColumnAgreesRefusesBrokenColumns")
{
    // The table's static_assert, chunk by chunk, at run time; then evexColumnAgrees() of rows whose EVEX
    // column is broken one way at a time.
    using isoline::compiler::x86_64::encodingRow;
    using isoline::compiler::x86_64::EvexBroadcast;
    using isoline::compiler::x86_64::evexColumnAgrees;
    using isoline::compiler::x86_64::EvexForm;
    using isoline::compiler::x86_64::EvexTuple;
    using isoline::compiler::x86_64::RexW;
    CHECK(isoline::compiler::x86_64::rowsAreWellFormed(0, MnemonicCount));
    // An opmask register in a row of no VEX or EVEX prefix.
    auto broken = encodingRow(Mnemonic::KmovbKR);
    broken.prefix = encodingRow(Mnemonic::Add64RR).prefix;
    CHECK_FALSE(evexColumnAgrees(broken));
    // An EVEX row whose column's W is not its own.
    auto const evexRow = std::ranges::find_if(EncodingTable, [](auto const& row) {
        return isoline::compiler::x86_64::prefixRow(row.prefix).kind
               == isoline::compiler::x86_64::PrefixKind::Evex;
    });
    REQUIRE(evexRow != EncodingTable.end());
    REQUIRE(evexColumnAgrees(*evexRow));
    broken = *evexRow;
    broken.evex.w = broken.evex.w == RexW::W0 ? RexW::W1 : RexW::W0;
    CHECK_FALSE(evexColumnAgrees(broken));
    // A legacy row that states an EVEX form.
    broken = encodingRow(Mnemonic::Add64RR);
    broken.evex.form = EvexForm::Available;
    CHECK_FALSE(evexColumnAgrees(broken));
    // A tuple of a form without a memory operand.
    broken = encodingRow(Mnemonic::VpadddRRR);
    REQUIRE(evexColumnAgrees(broken));
    broken.evex.tuple = EvexTuple::Full;
    CHECK_FALSE(evexColumnAgrees(broken));
    // A broadcast of an element the tuple takes none of (Half broadcasts a 32-bit one alone), and a
    // broadcast element as wide as the operand it stands for.
    broken = encodingRow(Mnemonic::VpadddRRM);
    REQUIRE(evexColumnAgrees(broken));
    broken.evex.tuple = EvexTuple::Half;
    broken.evex.broadcast = EvexBroadcast::Bits64;
    CHECK_FALSE(evexColumnAgrees(broken));
    // What a memory operand of no memory kind accesses: nothing.
    CHECK(isoline::compiler::x86_64::memoryBytesOf(isoline::compiler::x86_64::OperandKind::Vector) == 0);
    CHECK(isoline::compiler::x86_64::memoryBytesOf(isoline::compiler::x86_64::OperandKind::Address) == 0);
}

TEST_CASE("Encoder.evexColumnSpellsItsColumn")
{
    // Encodings.def's EVEX column, which the table evaluates at compile time, at run time: NoEvex states
    // none, a column is itself, Evex(...) an available form of its W, tuple, broadcast and masking.
    namespace spelling = isoline::compiler::x86_64::evexSpelling;
    using isoline::compiler::x86_64::EvexColumn;
    CHECK(spelling::evexColumnOf() == EvexColumn {});
    auto const column = EvexColumn { .form = isoline::compiler::x86_64::EvexForm::None };
    CHECK(spelling::evexColumnOf(column) == column);
    auto const form = spelling::Evex { .w = isoline::compiler::x86_64::RexW::W1,
                                       .tuple = isoline::compiler::x86_64::EvexTuple::Full,
                                       .broadcast = isoline::compiler::x86_64::EvexBroadcast::Bits64,
                                       .masking = isoline::compiler::x86_64::EvexMasking::MergeOrZero };
    CHECK(spelling::evexColumnOf(form)
          == EvexColumn { .form = isoline::compiler::x86_64::EvexForm::Available,
                          .w = form.w,
                          .tuple = form.tuple,
                          .broadcast = form.broadcast,
                          .masking = form.masking });
}

TEST_CASE("Encoder.rolesSpellTheirSlots")
{
    // The Roles column's spelling, which the table evaluates at compile time, at run time.
    namespace roles = isoline::compiler::x86_64::roles;
    using isoline::compiler::machine::OperandRole;
    using isoline::compiler::x86_64::OperandKind;
    using isoline::compiler::x86_64::Placement;
    CHECK(roles::use(roles::G64).role == OperandRole::Use);
    CHECK(roles::def(roles::X).kind == OperandKind::Vector);
    CHECK(roles::useDef(roles::M32).role == OperandRole::UseDef);
    // Each call inside its CHECK: a constant array of them would be folded at compile time, and run nothing.
    CHECK(roles::implicitUse(Gpr::Rcx).placement == Placement::Implicit);
    CHECK(roles::implicitUse(Gpr::Rcx).role == OperandRole::Use);
    CHECK(roles::implicitDef(Gpr::Rdx).placement == Placement::Implicit);
    CHECK(roles::implicitDef(Gpr::Rdx).fixed == physical(Gpr::Rdx));
    CHECK(roles::implicitUseDef(Gpr::Rax).placement == Placement::Implicit);
    CHECK(roles::implicitUseDef(Gpr::Rax).role == OperandRole::UseDef);
    CHECK(roles::implicitUse(Xmm::Xmm0).fixed == physical(Xmm::Xmm0));
    CHECK(roles::implicitUse(Xmm::Xmm0).kind == OperandKind::Vector);
    CHECK(roles::slots(roles::use(roles::G8), roles::use(roles::S8)).size() == 2);
    CHECK(isoline::compiler::x86_64::opcodeBytes(0x0f, 0x3a, 0x0a).count == 3);
    CHECK(isoline::compiler::x86_64::formRow(isoline::compiler::x86_64::Form::ConditionModRm).count == 2);
}

TEST_CASE("Encoder.describesEveryError")
{
    auto names = std::set<std::string_view> {};
    for (auto const error: { EncodeError::OperandMismatch,
                             EncodeError::UnallocatedRegister,
                             EncodeError::DisplacementOutOfRange,
                             EncodeError::ImmediateOutOfRange,
                             EncodeError::InvalidScale,
                             EncodeError::IndexIsStackPointer,
                             EncodeError::AbsoluteAddress,
                             EncodeError::IndexExtensionUnsupported,
                             EncodeError::RoundingUsesMxcsr,
                             EncodeError::UnknownLabel })
        names.insert(isoline::compiler::x86_64::describe(error));
    CHECK(names.size() == 10);
    CHECK_FALSE(names.contains("unknown encode error"));
}

TEST_CASE("Encoder.encodesEveryAddressShape")
{
    // An index without a base: SIB's base 101 under mod 00, always a disp32.
    auto const indexOnly = MachineOperand { MemoryOperand {
        .index = RegisterName::of(physical(Gpr::Rcx)), .scale = 4, .displacement = 8 } };
    CHECK(bytesOf(Mnemonic::Mov64RM, Gpr::Rax, indexOnly) == "48 8b 04 8d 08 00 00 00");
    CHECK(intendedText(sampleOf(Mnemonic::Mov64RM, 0, Gpr::Rax, indexOnly))
          == "mov rax, qword ptr [4*rcx + 8]");
    // The text of an absolute address, which the encoder refuses (no code is position-dependent).
    auto const absolute = MachineOperand { MemoryOperand { .displacement = 8 } };
    CHECK(intendedText(sampleOf(Mnemonic::Mov64RM, 0, Gpr::Rax, absolute)) == "mov rax, qword ptr [8]");
    auto const refused = sampleOf(Mnemonic::Mov64RM, 0, Gpr::Rax, absolute);
    auto const bytes = encodeSample(refused);
    REQUIRE_FALSE(bytes.has_value());
    CHECK(bytes.error() == EncodeError::AbsoluteAddress);
    auto const line = sampleLine(refused);
    REQUIRE_FALSE(line.has_value());
    CHECK(line.error() == EncodeError::AbsoluteAddress);
}

TEST_CASE("Encoder.refusesOperandsOfAnotherKind")
{
    auto const virtualIndex = MachineOperand { MemoryOperand {
        .base = RegisterName::of(physical(Gpr::Rcx)),
        .index = RegisterName::of(VirtualRegister { 2 }, RegisterClass::General),
        .scale = 2 } };
    CHECK(refusalOf(Mnemonic::Mov64RM, Gpr::Rax, virtualIndex) == EncodeError::UnallocatedRegister);
    CHECK(refusalOf(Mnemonic::Add64RI, Gpr::Rax, Gpr::Rcx) == EncodeError::OperandMismatch); // an immediate
    CHECK(refusalOf(Mnemonic::Push64R, Xmm::Xmm1) == EncodeError::OperandMismatch); // the opcode's register
    CHECK(refusalOf(Mnemonic::Andn64RRR, Gpr::Rax, Xmm::Xmm1, Gpr::Rcx)
          == EncodeError::OperandMismatch);                                         // VEX.vvvv's register
    CHECK(refusalOf(Mnemonic::Jmp, int64_t { 4 }) == EncodeError::OperandMismatch); // a label
    CHECK(refusalOf(Mnemonic::Setcc8R, Gpr::Rax, Gpr::Rax) == EncodeError::OperandMismatch); // a condition
    CHECK(isoline::compiler::x86_64::immediateWidthOf(isoline::compiler::x86_64::OperandKind::General64)
          == isoline::compiler::x86_64::Immediate::None);
}

TEST_CASE("X86_64Encoder.vexRowsMatchLlvmMc")
{
    // Hand-checked anchors (llvm-mc 22.1.8 --show-encoding): xmm8 and above in ModRM.reg (VEX.R, inverted),
    // in vvvv (inverted) and in ModRM.rm (VEX.B); the two-byte C5 form wherever map 0F, W0 and no X or B
    // allow it, the three-byte C4 form otherwise; W1; an index and a base above r7 (VEX.X, VEX.B); and the
    // fourth register of a blend in the immediate's high nibble.
    auto const anchored = [](std::string_view name, auto... operands) {
        auto const mnemonic = mnemonicNamed(name);
        INFO(name);
        REQUIRE(mnemonic.has_value());
        return bytesOf(*mnemonic, operands...);
    };
    CHECK(anchored("VaddpsRRR", Xmm::Xmm9, Xmm::Xmm2, Xmm::Xmm3) == "c5 68 58 cb");
    CHECK(anchored("VaddpsRRR", Xmm::Xmm1, Xmm::Xmm10, Xmm::Xmm3) == "c5 a8 58 cb");
    CHECK(anchored("VaddpsRRR", Xmm::Xmm1, Xmm::Xmm2, Xmm::Xmm11) == "c4 c1 68 58 cb");
    CHECK(anchored("VaddpsRRR", Xmm::Xmm15, Xmm::Xmm15, Xmm::Xmm15) == "c4 41 00 58 ff");
    CHECK(anchored("VpadddRRM", Xmm::Xmm1, Xmm::Xmm2, mem(Gpr::R9, Gpr::R10, 8, 8))
          == "c4 81 69 fe 4c d1 08");
    CHECK(anchored("VpinsrqRRRI", Xmm::Xmm1, Xmm::Xmm2, Gpr::Rax, int64_t { 1 }) == "c4 e3 e9 22 c8 01");
    CHECK(anchored("VpblendvbRRRR", Xmm::Xmm1, Xmm::Xmm2, Xmm::Xmm3, Xmm::Xmm12) == "c4 e3 69 4c cb c0");
    CHECK(anchored("Vfmadd231pdRRR", Xmm::Xmm8, Xmm::Xmm15, Xmm::Xmm7) == "c4 62 81 b8 c7");
    CHECK(anchored("VpsrldRRI", Xmm::Xmm15, Xmm::Xmm8, int64_t { 7 }) == "c4 c1 01 72 d0 07");
    CHECK(anchored("VmovdXR", Xmm::Xmm8, Gpr::R9) == "c4 41 79 6e c1");

    // Every VEX row of the XMM file: xmm0, 7, 8, 10 and 15 in every vector role, and llvm-mc's agreement
    // with every sample. The agreement is the cached one here; `ctest -L oracle` (encoding-oracle.x86_64)
    // asks llvm-mc itself, under the -mattr set Task 0a pinned. everyVectorRowExercised checks the legacy
    // rows.
    auto vexRows = std::size_t { 0 };
    for (auto const& row: EncodingTable)
        if (isVexRow(row) && isVectorRow(row))
        {
            ++vexRows;
            checkSampledAndAgreed(row, goldenSet());
        }
    CHECK(vexRows > 0);
}

TEST_CASE("X86_64Encoder.everyVectorRowExercised")
{
    // Every legacy SSE row of the XMM file is exercised by the oracle: sampled with xmm0, 7, 8, 10 and 15 in
    // each vector role, every sample in llvm-mc's agreement (vexRowsMatchLlvmMc checks the VEX rows).
    using isoline::compiler::x86_64::OperandKind;
    // ModRM.rm's kind, a 16-byte memory operand's whatever its alignment: a legacy row's VEX form takes the
    // same operand, at any address but for the aligned moves (alignedMemoryIsTheSdmsRule).
    auto const rmKindOf = [](isoline::compiler::x86_64::EncodingRow const& row) {
        auto const& form = isoline::compiler::x86_64::formRow(row.form);
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { form.count }))
            if (form.fields[index] == isoline::compiler::x86_64::Field::ModRmRm)
                return std::optional { row.slots[index].kind == OperandKind::Memory128Aligned
                                           ? OperandKind::Memory128
                                           : row.slots[index].kind };
        return std::optional<OperandKind> {};
    };
    auto legacyRows = std::size_t { 0 };
    for (auto const& row: EncodingTable)
    {
        if (!isVectorRow(row) || isVexRow(row)
            || isoline::compiler::x86_64::prefixRow(row.prefix).kind
                   == isoline::compiler::x86_64::PrefixKind::Evex)
            continue;
        ++legacyRows;
        checkSampledAndAgreed(row, goldenSet());
        // D10: under AVX every XMM row selects its VEX form, so every legacy row has one: the same
        // instruction with a `v` before its mnemonic, taking ModRM.rm of the same kind.
        auto const word = "v" + instructionWordOf(row.intelTemplate);
        auto const twin =
            std::ranges::find_if(EncodingTable, [&](isoline::compiler::x86_64::EncodingRow const& vex) {
                return isVexRow(vex) && instructionWordOf(vex.intelTemplate) == word
                       && rmKindOf(vex) == rmKindOf(row);
            });
        INFO(row.name << " has no VEX form " << word);
        CHECK(twin != EncodingTable.end());
    }
    CHECK(legacyRows > 0);
}

TEST_CASE("X86_64Encoder.alignedMemoryIsTheSdmsRule")
{
    // Intel SDM vol. 1, 14.9: a legacy SSE instruction's 16-byte memory operand must be 16-byte aligned, or
    // the instruction raises #GP, but for the instructions that take any address; a VEX one's may lie
    // anywhere, but for the explicitly aligned moves. Each such row's operand is M128A where it must be
    // aligned and M128 where it need not be, which the machine verifier reads. The SDM's two lists are
    // spelled here, by instruction, rather than read from the table, so that a row of the wrong kind fails.
    using isoline::compiler::x86_64::OperandKind;
    constexpr auto UnalignedLegacy = std::to_array<std::string_view>(
        { "movups", "movupd", "movdqu", "lddqu", "pcmpestri", "pcmpestrm", "pcmpistri", "pcmpistrm" });
    constexpr auto AlignedVex = std::to_array<std::string_view>(
        { "vmovaps", "vmovapd", "vmovdqa", "vmovdqa64", "vmovntps", "vmovntpd", "vmovntdq", "vmovntdqa" });
    auto aligned = std::size_t { 0 };
    auto unalignedLegacy = std::size_t { 0 };
    for (auto const& row: EncodingTable)
    {
        auto const wide = std::ranges::find_if(explicitSlots(row), [](auto const& slot) {
            return slot.kind == OperandKind::Memory128 || slot.kind == OperandKind::Memory128Aligned;
        });
        if (wide == explicitSlots(row).end())
            continue;
        auto const word = instructionWordOf(row.intelTemplate);
        // An EVEX row's memory operand is a VEX one's: any address, but for the aligned moves.
        auto const vex = isVexRow(row)
                         || isoline::compiler::x86_64::prefixRow(row.prefix).kind
                                == isoline::compiler::x86_64::PrefixKind::Evex;
        auto const mustAlign =
            vex ? std::ranges::contains(AlignedVex, word) : !std::ranges::contains(UnalignedLegacy, word);
        INFO(row.name);
        CHECK((wide->kind == OperandKind::Memory128Aligned) == mustAlign);
        aligned += mustAlign ? 1 : 0;
        unalignedLegacy += !vex && !mustAlign ? 1 : 0;
    }
    // movaps, movdqa and the packed rows, legacy and VEX's aligned moves (EVEX's vmovdqa64 among them);
    // movups and movdqu, both ways.
    CHECK(aligned == 124);
    CHECK(unalignedLegacy == 4);
}

namespace
{

using isoline::compiler::x86_64::EmbeddedBroadcast;
using isoline::compiler::x86_64::EvexForm;
using isoline::compiler::x86_64::EvexMasking;
using isoline::compiler::x86_64::EvexOptions;
using isoline::compiler::x86_64::Opmask;
using isoline::compiler::x86_64::PrefixKind;
using isoline::compiler::x86_64::Zeroing;

/// Whether @p row is encoded with an EVEX prefix, having no VEX form.
bool isEvexRow(isoline::compiler::x86_64::EncodingRow const& row)
{
    return isoline::compiler::x86_64::prefixRow(row.prefix).kind == PrefixKind::Evex;
}

/// The EVEX samples of @p row: those encoded with an EVEX prefix (62).
std::vector<EncodingSample> evexSamplesOf(isoline::compiler::x86_64::EncodingRow const& row)
{
    auto samples = std::vector<EncodingSample> {};
    for (auto const& sample: samplesFor(row.mnemonic))
    {
        auto const bytes = encodeSample(sample);
        REQUIRE(bytes.has_value());
        if (bytes->front() == isoline::compiler::x86_64::EvexEscape)
            samples.push_back(sample);
    }
    return samples;
}

/// The XMM registers D24 names for every vector role of an EVEX row: both ends of each half of both halves
/// of the file, and xmm10 and xmm26, whose low three bits a swapped field would change.
constexpr auto EvexRoleRegisters = std::to_array<uint32_t>({ 0, 7, 8, 10, 15, 16, 23, 24, 26, 31 });

} // namespace

TEST_CASE("X86_64Encoder.evexRowsMatchLlvmMc")
{
    // Hand-checked anchors (llvm-mc 22.1.8 --show-encoding, D24's -mattr): xmm16 and above in ModRM.reg
    // (EVEX.R', inverted), in vvvv (V', inverted) and in ModRM.rm (EVEX.X); k1 to k7 in aaa and {z}; a
    // broadcast and the disp8·N it scales by; an opmask register as an operand; and the VEX opmask rows.
    auto const anchored = [](EvexOptions const& options, std::string_view name, auto... operands) {
        auto const mnemonic = mnemonicNamed(name);
        INFO(name);
        REQUIRE(mnemonic.has_value());
        auto const result = encodedWith(options, *mnemonic, operands...);
        if (!result)
            UNSCOPED_INFO("refused: " << isoline::compiler::x86_64::describe(result.error()));
        REQUIRE(result.has_value());
        return *result;
    };
    auto const none = EvexOptions {};
    CHECK(anchored(EvexOptions { .mask = Opmask::K1, .zeroing = Zeroing::Zero },
                   "VpadddRRR",
                   Xmm::Xmm16,
                   Xmm::Xmm1,
                   Xmm::Xmm31)
          == "62 81 75 89 fe c7");
    CHECK(anchored(none, "VpadddRRR", Xmm::Xmm1, Xmm::Xmm24, Xmm::Xmm10) == "62 d1 3d 00 fe ca");
    CHECK(anchored(none, "VpadddRRR", Xmm::Xmm10, Xmm::Xmm26, Xmm::Xmm23) == "62 31 2d 00 fe d7");
    CHECK(anchored(EvexOptions { .broadcast = EmbeddedBroadcast::Element },
                   "VpadddRRM",
                   Xmm::Xmm0,
                   Xmm::Xmm1,
                   mem(Gpr::Rax, 64))
          == "62 f1 75 18 fe 40 10");
    CHECK(anchored(EvexOptions { .mask = Opmask::K7, .broadcast = EmbeddedBroadcast::Element },
                   "VpaddqRRM",
                   Xmm::Xmm0,
                   Xmm::Xmm17,
                   mem(Gpr::Rax, 1016))
          == "62 f1 f5 17 d4 40 7f");
    // disp8·N at Full's N = 16: 127·N and −128·N are disp8s, 128·N and N + 1 disp32s.
    CHECK(anchored(none, "VaddpsRRM", Xmm::Xmm16, Xmm::Xmm1, mem(Gpr::Rax, 2032)) == "62 e1 74 08 58 40 7f");
    CHECK(anchored(none, "VaddpsRRM", Xmm::Xmm16, Xmm::Xmm1, mem(Gpr::Rax, -2048)) == "62 e1 74 08 58 40 80");
    CHECK(anchored(none, "VaddpsRRM", Xmm::Xmm16, Xmm::Xmm1, mem(Gpr::Rax, 2048))
          == "62 e1 74 08 58 80 00 08 00 00");
    CHECK(anchored(none, "VaddpsRRM", Xmm::Xmm16, Xmm::Xmm1, mem(Gpr::Rax, 17))
          == "62 e1 74 08 58 80 11 00 00 00");
    // Tuple1Scalar's N is the operand's size: 4 for vaddss, 1 for vpinsrb.
    CHECK(anchored(none, "VaddssRRM", Xmm::Xmm16, Xmm::Xmm1, mem(Gpr::Rax, 508)) == "62 e1 76 08 58 40 7f");
    CHECK(anchored(none, "VpinsrbRRMI", Xmm::Xmm16, Xmm::Xmm1, mem(Gpr::Rax, 127), int64_t { 1 })
          == "62 e3 75 08 20 40 7f 01");
    CHECK(anchored(EvexOptions { .mask = Opmask::K7 }, "Vmovdqu64MR", mem(Gpr::R12, Gpr::R10, 8), Xmm::Xmm26)
          == "62 01 fe 0f 7f 14 d4");
    CHECK(anchored(none, "Vpmovw2mKR", Opmask::K1, Xmm::Xmm17) == "62 b2 fe 08 29 c9");
    CHECK(anchored(EvexOptions { .mask = Opmask::K2 }, "VptestnmbKRR", Opmask::K1, Xmm::Xmm3, Xmm::Xmm20)
          == "62 b2 66 0a 26 cc");
    CHECK(anchored(none, "VpternlogqRRRI", Xmm::Xmm1, Xmm::Xmm2, Xmm::Xmm3, int64_t { 0xca })
          == "62 f3 ed 08 25 cb ca");
    CHECK(anchored(none, "VpbroadcastbXR", Xmm::Xmm17, Gpr::Rax) == "62 e2 7d 08 7a c8");
    CHECK(anchored(none, "VpsraqRRI", Xmm::Xmm17, Xmm::Xmm2, int64_t { 5 }) == "62 f1 f5 00 72 e2 05");
    CHECK(anchored(none, "VpsraqRRM", Xmm::Xmm1, Xmm::Xmm2, mem(Gpr::Rax, 16)) == "62 f1 ed 08 e2 48 01");
    CHECK(anchored(none, "VpmovzxbwRM", Xmm::Xmm17, mem(Gpr::Rax, 8)) == "62 e2 7d 08 30 48 01");
    CHECK(anchored(none, "KmovwKR", Opmask::K1, Gpr::Rax) == "c5 f8 92 c8");
    CHECK(anchored(none, "KortestwKK", Opmask::K1, Opmask::K7) == "c5 f8 98 cf");

    // Every row with an EVEX form: D24's registers in every vector role, k1 and k7 where it masks, {z} where
    // it zeroes, a broadcast where it takes one, and the disp8·N edges of its tuple, each sample in llvm-mc's
    // agreement (the cached one here; `ctest -L oracle` asks llvm-mc itself, under D24's -mattr).
    auto rows = std::size_t { 0 };
    for (auto const& row: EncodingTable)
    {
        if (!isoline::compiler::x86_64::hasEvexForm(row))
            continue;
        ++rows;
        INFO(row.name);
        auto const samples = evexSamplesOf(row);
        REQUIRE_FALSE(samples.empty());
        auto const slots = explicitSlots(row);
        for (auto const slot: std::views::iota(std::size_t { 0 }, slots.size()))
        {
            if (slots[slot].kind != isoline::compiler::x86_64::OperandKind::Vector)
                continue;
            INFO("slot " << slot);
            auto seen = std::set<uint32_t> {};
            for (auto const& sample: samples)
                seen.insert(std::get<RegisterOperand>(sample.operands[slot]).name.number);
            for (auto const reg: EvexRoleRegisters)
                if (reg >= RegistersPerFile || isEvexRow(row))
                    CHECK(seen.contains(reg));
        }
        auto const masks = std::ranges::count_if(
            samples, [](EncodingSample const& sample) { return sample.evex.mask == Opmask::K7; });
        auto const zeroed = std::ranges::count_if(
            samples, [](EncodingSample const& sample) { return sample.evex.zeroing == Zeroing::Zero; });
        auto const broadcast = std::ranges::count_if(samples, [](EncodingSample const& sample) {
            return sample.evex.broadcast == EmbeddedBroadcast::Element;
        });
        CHECK((masks > 0) == (row.evex.masking != EvexMasking::None));
        CHECK((zeroed > 0) == (row.evex.masking == EvexMasking::MergeOrZero));
        CHECK((broadcast > 0) == (row.evex.broadcast != isoline::compiler::x86_64::EvexBroadcast::None));
        for (auto const via: { EmbeddedBroadcast::None, EmbeddedBroadcast::Element })
        {
            if (!isoline::compiler::x86_64::memoryKindOf(row)
                || (via == EmbeddedBroadcast::Element && broadcast == 0))
                continue;
            auto const n = int64_t { isoline::compiler::x86_64::evexDisplacementScale(row, via) };
            auto displacements = std::set<int64_t> {};
            for (auto const& sample: samples)
                if (sample.evex.broadcast == via)
                    for (auto const& operand: sample.explicitOperands())
                        if (auto const* address = std::get_if<MemoryOperand>(&operand))
                            displacements.insert(address->displacement);
            for (auto const edge: { 127 * n, 128 * n, -128 * n, n + 1 })
                CHECK(displacements.contains(edge));
        }
        for (auto const& sample: samples)
        {
            auto const line = sampleLine(sample);
            REQUIRE(line.has_value());
            if (!goldenSet().contains(*line))
            {
                INFO(*line);
                CHECK(goldenSet().contains(*line));
            }
        }
    }
    CHECK(rows > 0);
}

TEST_CASE("X86_64Encoder.vexChosenWhenEverythingIsLow")
{
    // D24's prefix is chosen per instance: a row with both forms takes VEX (one byte shorter) where its
    // registers are below xmm16 and it asks no mask, {z} or broadcast, and EVEX otherwise.
    CHECK(bytesOf(Mnemonic::VpadddRRR, Xmm::Xmm1, Xmm::Xmm2, Xmm::Xmm3) == "c5 e9 fe cb");
    CHECK(bytesOf(Mnemonic::VpadddRRR, Xmm::Xmm15, Xmm::Xmm8, Xmm::Xmm9) == "c4 41 39 fe f9");
    CHECK(bytesOf(Mnemonic::VpadddRRR, Xmm::Xmm16, Xmm::Xmm2, Xmm::Xmm3).starts_with("62 "));
    CHECK(
        encodedWith(EvexOptions { .mask = Opmask::K1 }, Mnemonic::VpadddRRR, Xmm::Xmm1, Xmm::Xmm2, Xmm::Xmm3)
            ->starts_with("62 "));
    // Every VEX sample of every row with both forms is VEX: the oracle's VEX samples stay VEX bytes.
    for (auto const& row: EncodingTable)
    {
        if (!isVexRow(row) || !isoline::compiler::x86_64::hasEvexForm(row))
            continue;
        INFO(row.name);
        for (auto const& sample: samplesFor(row.mnemonic))
        {
            if (sample.evex != EvexOptions {})
                continue;
            auto const low =
                std::ranges::none_of(sample.explicitOperands(), [](MachineOperand const& operand) {
                    auto const* reg = std::get_if<RegisterOperand>(&operand);
                    return reg != nullptr && reg->name.registerClass == RegisterClass::Float
                           && reg->name.number >= RegistersPerFile;
                });
            auto const bytes = encodeSample(sample);
            REQUIRE(bytes.has_value());
            CHECK((bytes->front() != isoline::compiler::x86_64::EvexEscape) == low);
        }
    }
}

TEST_CASE("X86_64Encoder.evexOnlyRowsRefuseVex")
{
    // An EVEX row is EVEX whatever its operands: xmm0 to xmm15 and no option still take a 62 prefix.
    CHECK(
        bytesOf(Mnemonic::VpternlogdRRRI, Xmm::Xmm1, Xmm::Xmm2, Xmm::Xmm3, int64_t { 0 }).starts_with("62 "));
    for (auto const& row: EncodingTable)
        if (isEvexRow(row))
            for (auto const& sample: samplesFor(row.mnemonic))
            {
                INFO(row.name);
                auto const bytes = encodeSample(sample);
                REQUIRE(bytes.has_value());
                CHECK(bytes->front() == isoline::compiler::x86_64::EvexEscape);
            }
    // A row without an EVEX form refuses what only EVEX encodes: xmm16 to xmm31, a mask, {z}, a broadcast.
    CHECK(refusalOf(Mnemonic::VpblendvbRRRR, Xmm::Xmm16, Xmm::Xmm1, Xmm::Xmm2, Xmm::Xmm3)
          == EncodeError::NoEvexForm);
    CHECK(refusalOf(Mnemonic::PadddRR, Xmm::Xmm1, Xmm::Xmm17) == EncodeError::NoEvexForm);
    CHECK(encodedWith(EvexOptions { .mask = Opmask::K1 }, Mnemonic::VpandRRR, Xmm::Xmm1, Xmm::Xmm2, Xmm::Xmm3)
          == std::unexpected { EncodeError::NoEvexForm });
    // An option the row does not take: a mask of an unmasked row, {z} without a mask or of a store, a
    // broadcast of a register or of a row without a broadcast element.
    CHECK(encodedWith(EvexOptions { .mask = Opmask::K1 }, Mnemonic::VmovdXR, Xmm::Xmm16, Gpr::Rax)
          == std::unexpected { EncodeError::EvexOptionRefused });
    CHECK(encodedWith(
              EvexOptions { .zeroing = Zeroing::Zero }, Mnemonic::VpadddRRR, Xmm::Xmm16, Xmm::Xmm1, Xmm::Xmm2)
          == std::unexpected { EncodeError::EvexOptionRefused });
    CHECK(encodedWith(EvexOptions { .mask = Opmask::K1, .zeroing = Zeroing::Zero },
                      Mnemonic::VmovupsMR,
                      mem(Gpr::Rax),
                      Xmm::Xmm16)
          == std::unexpected { EncodeError::EvexOptionRefused });
    CHECK(encodedWith(EvexOptions { .broadcast = EmbeddedBroadcast::Element },
                      Mnemonic::VpadddRRR,
                      Xmm::Xmm16,
                      Xmm::Xmm1,
                      Xmm::Xmm2)
          == std::unexpected { EncodeError::EvexOptionRefused });
    CHECK(encodedWith(EvexOptions { .broadcast = EmbeddedBroadcast::Element },
                      Mnemonic::VpaddbRRM,
                      Xmm::Xmm16,
                      Xmm::Xmm1,
                      mem(Gpr::Rax))
          == std::unexpected { EncodeError::EvexOptionRefused });
}

TEST_CASE("X86_64MachineVerifier.vexOnlyRowRefusesHighRegister")
{
    // D24, D26: a row without an EVEX form names xmm0 to xmm15 alone, so its XMM operands are Low16: the
    // verifier refuses xmm16 to xmm31 there, before the encoder could. A row with an EVEX form takes them, on
    // a target that allocates them: one of UpperVectorFeatures (D26 as amended by Task 23d), the AVX-512
    // tier's. On any other the verifier refuses them in every row: its code names none (D27).
    using isoline::compiler::machine::OperandRole;
    using isoline::compiler::machine::RegisterSubset;
    auto const targetOf = [](isoline::compiler::machine::CpuFeatures features) {
        auto created =
            isoline::compiler::x86_64::X64Target::create(isoline::compiler::x86_64::testing::descriptionOf(
                isoline::compiler::x86_64::testing::SelectionOptions { .features = features }));
        REQUIRE(created.has_value());
        return *created;
    };
    auto const avx512 = std::ranges::find(isoline::compiler::x86_64::SimdTierTable,
                                          std::string_view { "AVX-512" },
                                          &isoline::compiler::x86_64::SimdTierRow::name);
    REQUIRE(avx512 != isoline::compiler::x86_64::SimdTierTable.end());
    REQUIRE(avx512->features.containsAll(isoline::compiler::x86_64::UpperVectorFeatures));
    auto const wide = targetOf(avx512->features);
    auto const narrow = targetOf(isoline::compiler::x86_64::testing::AllFeatures);
    auto const* target = &wide;
    auto const verifies = [&](Mnemonic mnemonic, uint8_t first) {
        auto arena = std::pmr::monotonic_buffer_resource {};
        auto function = isoline::compiler::machine::MachineFunction { arena };
        auto const entry = function.createBlock(isoline::compiler::machine::Hotness::Normal);
        auto operands = std::vector<MachineOperand> {};
        auto number = first;
        for (auto const& constraint: isoline::compiler::x86_64::constraintsOf(mnemonic))
            operands.emplace_back(
                RegisterOperand { .name = RegisterName::of(isoline::compiler::machine::PhysicalRegister {
                                      .registerClass = constraint.registerClass, .number = number++ }),
                                  .role = constraint.role });
        std::ignore = function.append(entry, isoline::compiler::x86_64::opcodeOf(mnemonic), operands);
        return isoline::compiler::machine::verifyAllocatedMachineFunction(function, *target).has_value();
    };
    CHECK(verifies(Mnemonic::VpblendvbRRRR, 1));
    CHECK_FALSE(verifies(Mnemonic::VpblendvbRRRR, 16));
    CHECK_FALSE(verifies(Mnemonic::VpandRRR, 20));
    CHECK_FALSE(verifies(Mnemonic::PadddRR, 16));
    CHECK(verifies(Mnemonic::VpadddRRR, 16));
    CHECK(verifies(Mnemonic::VpmullqRRR, 16));
    // Without UpperVectorFeatures, xmm16 to xmm31 lie outside the target's Float file: refused in any row.
    target = &narrow;
    CHECK(verifies(Mnemonic::VpadddRRR, 1));
    CHECK_FALSE(verifies(Mnemonic::VpadddRRR, 16));
    CHECK_FALSE(verifies(Mnemonic::VpmullqRRR, 16));
    // The constraint follows from the EVEX column, row by row: data, not a list (D26).
    for (auto const& row: EncodingTable)
        for (auto const& constraint: isoline::compiler::x86_64::constraintsOf(row.mnemonic))
            if (constraint.registerClass == RegisterClass::Float && constraint.role != OperandRole::Clobber
                && !constraint.fixed)
            {
                INFO(row.name);
                CHECK((constraint.subset == RegisterSubset::Low16)
                      == !isoline::compiler::x86_64::hasEvexForm(row));
            }
}

TEST_CASE("X86_64Encoder.everyEvexRowExercised")
{
    // Every VEX row of the XMM file states its EVEX column (a VEX row added later fills it in the same
    // change), and every row with an EVEX form has EVEX samples in llvm-mc's agreement. The rows without one
    // are D26's list: the blends by a register and by an immediate, vptest, the movemasks, the compares into
    // an XMM register, the rounds, and the bitwise and aligned-move rows whose EVEX forms have mnemonics of
    // their own; and AVX-VNNI's `{vex}` rows, whose EVEX forms are AVX-512 VNNI's rows, of another feature.
    constexpr auto WithoutEvex = std::to_array<std::string_view>(
        { "vpblendvb", "vblendvps", "vblendvpd", "vpblendd", "vpblendw", "vblendps", "vblendpd", "vptest",
          "vpmovmskb", "vmovmskps", "vmovmskpd", "vcmpps",   "vcmppd",   "vpcmpeqb", "vpcmpeqw", "vpcmpeqd",
          "vpcmpeqq",  "vpcmpgtb",  "vpcmpgtw",  "vpcmpgtd", "vpcmpgtq", "vroundss", "vroundsd", "vroundps",
          "vroundpd",  "vpand",     "vpandn",    "vpor",     "vpxor",    "vmovdqa",  "vmovdqu" });
    auto evexRows = std::size_t { 0 };
    for (auto const& row: EncodingTable)
    {
        INFO(row.name);
        if (isVexRow(row) && isVectorRow(row))
        {
            CHECK(row.evex.form != EvexForm::Unstated);
            CHECK((row.evex.form == EvexForm::None)
                  == (row.intelTemplate.starts_with("{vex} ")
                      || std::ranges::contains(WithoutEvex, instructionWordOf(row.intelTemplate))));
        }
        if (!isoline::compiler::x86_64::hasEvexForm(row))
            continue;
        ++evexRows;
        CHECK_FALSE(evexSamplesOf(row).empty());
    }
    // The ISA rows D23 names, each an EVEX row.
    for (auto const name:
         { "VpternlogdRRRI",  "VpternlogqRRMI", "VpbroadcastbXR", "VpbroadcastqXR", "Vpmovw2mKR",
           "VptestnmbKRR",    "VptestnmqKRM",   "Vpermi2bRRR",    "VpopcntbRR",     "VrangepsRRRI",
           "VfixupimmpdRRMI", "Vcvtudq2psRR",   "Vcvtudq2pdRM",   "Vcvttps2udqRR",  "Vcvttpd2udqRM",
           "VpmullqRRR",      "VpabsqRR",       "VpsraqRRI",      "VpsraqRRM",      "VproldRRI",
           "VprolqRRI",       "VpdpbusdRRR",    "VpdpwssdRRM" })
    {
        INFO(name);
        auto const mnemonic = mnemonicNamed(name);
        REQUIRE(mnemonic.has_value());
        CHECK(isEvexRow(isoline::compiler::x86_64::encodingRow(*mnemonic)));
    }
    CHECK(evexRows > 300);
}

TEST_CASE("X86_64Encoder.evexIsAlways128Bit")
{
    // D23: no EVEX instruction is wider than 128 bits. No row has an L'L to set (PrefixTable's EVEX rows
    // carry none), and no sample's P2 sets it: every EVEX byte sequence the encoder makes has L'L = 00.
    for (auto const& prefix: isoline::compiler::x86_64::PrefixTable)
        if (prefix.kind == PrefixKind::Evex)
            CHECK(prefix.vexLength == 0);
    auto evexSamples = std::size_t { 0 };
    for (auto const& row: EncodingTable)
        for (auto const& sample: samplesFor(row.mnemonic))
        {
            auto const bytes = encodeSample(sample);
            REQUIRE(bytes.has_value());
            if (bytes->front() != isoline::compiler::x86_64::EvexEscape)
                continue;
            ++evexSamples;
            INFO(row.name << " " << hexOf(*bytes));
            REQUIRE(bytes->size() > 4);
            CHECK(((*bytes)[3] & 0x60U) == 0);
        }
    CHECK(evexSamples > 1000);
}

TEST_CASE("Encoder.memoryFormsAreTheNextRow")
{
    using isoline::compiler::x86_64::memoryFormOf;
    // A register form's memory form is Encodings.def's next row, its ModRM.rm register 16 bytes in memory.
    auto const formOf = [](Mnemonic mnemonic) {
        return memoryFormOf(mnemonic).value().form;
    };
    auto const positionOf = [](Mnemonic mnemonic) {
        return memoryFormOf(mnemonic).value().position;
    };
    CHECK(formOf(Mnemonic::PandRR) == Mnemonic::PandRM);
    CHECK(positionOf(Mnemonic::PandRR) == 1);
    CHECK(formOf(Mnemonic::MovapsRR) == Mnemonic::MovapsRM);
    CHECK(formOf(Mnemonic::VpandRRR) == Mnemonic::VpandRRM);
    CHECK(positionOf(Mnemonic::VpandRRR) == 2);
    CHECK(formOf(Mnemonic::VpaddusbRRR) == Mnemonic::VpaddusbRRM);
    // None for a General register's memory form (8 bytes), nor for a memory form itself.
    CHECK_FALSE(memoryFormOf(Mnemonic::Mov64RR).has_value());
    CHECK_FALSE(memoryFormOf(Mnemonic::PandRM).has_value());
    for (auto const& row: EncodingTable)
        if (auto const memory = memoryFormOf(row.mnemonic))
        {
            INFO(row.name);
            auto const& memoryRow = isoline::compiler::x86_64::encodingRow(memory->form);
            REQUIRE(memory->position < explicitSlots(memoryRow).size());
            CHECK(row.slots[memory->position].kind == isoline::compiler::x86_64::OperandKind::Vector);
            CHECK(isoline::compiler::x86_64::memoryBytesOf(memoryRow.slots[memory->position].kind) == 16);
        }
}

TEST_CASE("Encoder.memoryOperandBetweenRefusesEveryOtherDifference")
{
    // vpand's register and memory forms differ in their last explicit operand alone. A copy of them that
    // differs in anything else besides, a column of the row or another of its operands, is no memory form.
    using isoline::compiler::x86_64::EncodingRow;
    using isoline::compiler::x86_64::EvexForm;
    using isoline::compiler::x86_64::EvexMasking;
    using isoline::compiler::x86_64::Immediate;
    using isoline::compiler::x86_64::memoryOperandBetween;
    using isoline::compiler::x86_64::ModRm;
    using isoline::compiler::x86_64::OperandKind;
    using isoline::compiler::x86_64::OperandSlot;
    using isoline::compiler::x86_64::Placement;
    using isoline::compiler::x86_64::RexW;
    auto const& reg = isoline::compiler::x86_64::encodingRow(Mnemonic::VpandRRR);
    auto const& memory = isoline::compiler::x86_64::encodingRow(Mnemonic::VpandRRM);
    REQUIRE(memoryOperandBetween(reg, memory) == std::optional<std::size_t> { 2 });
    using RowChange = void (*)(EncodingRow&);
    for (auto const& [what, change]: std::to_array<std::pair<std::string_view, RowChange>>({
             { "REX.W", [](EncodingRow& row) { row.rexW = row.rexW == RexW::W0 ? RexW::W1 : RexW::W0; } },
             { "opcode length", [](EncodingRow& row) { ++row.opcode.count; } },
             { "opcode byte", [](EncodingRow& row) { row.opcode.bytes[0] ^= 1; } },
             { "ModRM.reg",
               [](EncodingRow& row) {
                   row.modRm = row.modRm == ModRm::Digit1 ? ModRm::Digit0 : ModRm::Digit1;
               } },
             { "immediate",
               [](EncodingRow& row) {
                   row.immediate = row.immediate == Immediate::Bits8 ? Immediate::None : Immediate::Bits8;
               } },
             { "operand count", [](EncodingRow& row) { row.slots = row.slots.first(row.slots.size() - 1); } },
             { "EVEX form",
               [](EncodingRow& row) {
                   row.evex.form =
                       row.evex.form == EvexForm::Available ? EvexForm::None : EvexForm::Available;
               } },
             { "EVEX.W",
               [](EncodingRow& row) { row.evex.w = row.evex.w == RexW::W0 ? RexW::W1 : RexW::W0; } },
             { "EVEX masking",
               [](EncodingRow& row) {
                   row.evex.masking =
                       row.evex.masking == EvexMasking::None ? EvexMasking::Merge : EvexMasking::None;
               } },
         }))
    {
        INFO(what);
        auto changed = memory;
        change(changed);
        CHECK_FALSE(memoryOperandBetween(reg, changed).has_value());
    }
    using SlotChange = void (*)(std::vector<OperandSlot>& own, std::vector<OperandSlot>& other);
    for (auto const& [what, change]: std::to_array<std::pair<std::string_view, SlotChange>>({
             { "a second operand in memory",
               [](std::vector<OperandSlot>&, std::vector<OperandSlot>& other) {
                   other[1].kind = OperandKind::Memory128;
               } },
             { "the memory operand's role",
               [](std::vector<OperandSlot>&, std::vector<OperandSlot>& other) {
                   other[2].role = isoline::compiler::machine::OperandRole::Def;
               } },
             { "an implicit register operand",
               [](std::vector<OperandSlot>& own, std::vector<OperandSlot>&) {
                   own[2].placement = Placement::Implicit;
               } },
             { "an implicit memory operand",
               [](std::vector<OperandSlot>&, std::vector<OperandSlot>& other) {
                   other[2].placement = Placement::Implicit;
               } },
             { "another operand's placement",
               [](std::vector<OperandSlot>&, std::vector<OperandSlot>& other) {
                   other[0].placement = Placement::Implicit;
               } },
             { "another operand's fixed register",
               [](std::vector<OperandSlot>&, std::vector<OperandSlot>& other) {
                   other[0].fixed =
                       isoline::compiler::machine::PhysicalRegister { .registerClass = RegisterClass::Float,
                                                                      .number = 0 };
               } },
         }))
    {
        INFO(what);
        auto ownSlots = std::vector<OperandSlot>(reg.slots.begin(), reg.slots.end());
        auto otherSlots = std::vector<OperandSlot>(memory.slots.begin(), memory.slots.end());
        change(ownSlots, otherSlots);
        auto own = reg;
        own.slots = ownSlots;
        auto other = memory;
        other.slots = otherSlots;
        CHECK_FALSE(memoryOperandBetween(own, other).has_value());
    }
}

TEST_CASE("Encoder.aVectorConstantReachesItsModulePoolLabel")
{
    // A ConstantOperand of ConstantPool::Module names its slot of EncodeLabels::vectorConstants, not of the
    // function's scalar constants.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    auto const label = std::to_array({ buffer.createLabel() });
    auto const operands = std::to_array<MachineOperand>(
        { operandOf(Xmm::Xmm1),
          operandOf(Xmm::Xmm2),
          ConstantOperand { .slot = 0, .pool = isoline::compiler::machine::ConstantPool::Module } });
    CHECK(encode(Mnemonic::VpandRRM, operands, EncodeLabels { .constants = label }, buffer).error()
          == EncodeError::UnknownLabel);
    REQUIRE(
        encode(Mnemonic::VpandRRM, operands, EncodeLabels { .vectorConstants = label }, buffer).has_value());
    buffer.bind(label[0]);
    REQUIRE(buffer.resolve().has_value());
    // vpand xmm1, xmm2, [rip + 0]: the label right after the instruction.
    CHECK(hexOf(buffer.bytes()) == "c5 e9 db 0d 00 00 00 00");
}
