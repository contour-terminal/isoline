// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory_resource>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/EncodingSamples.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::compiler::arm64::encode;
using isoline::compiler::arm64::EncodeError;
using isoline::compiler::arm64::EncodeLabels;
using isoline::compiler::arm64::encodeSample;
using isoline::compiler::arm64::encodeSynthesis;
using isoline::compiler::arm64::EncodingSample;
using isoline::compiler::arm64::EncodingTable;
using isoline::compiler::arm64::Field;
using isoline::compiler::arm64::FieldBinding;
using isoline::compiler::arm64::fieldRow;
using isoline::compiler::arm64::FloatRegister;
using isoline::compiler::arm64::GeneralRegister;
using isoline::compiler::arm64::intendedText;
using isoline::compiler::arm64::isWellFormed;
using isoline::compiler::arm64::maskOf;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::OperandRole;
using isoline::compiler::arm64::OperandWidth;
using isoline::compiler::arm64::OracleSpelling;
using isoline::compiler::arm64::physical;
using isoline::compiler::arm64::sampleLine;
using isoline::compiler::arm64::samplesFor;
using isoline::compiler::arm64::synthesizeConstant;
using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::IndexExtension;
using isoline::compiler::machine::LabelOperand;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::MemoryOperand;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::compiler::machine::VirtualRegister;

namespace
{

MachineOperand reg(GeneralRegister general)
{
    return RegisterOperand { .name = RegisterName::of(physical(general)) };
}

MachineOperand reg(FloatRegister floating)
{
    return RegisterOperand { .name = RegisterName::of(physical(floating)) };
}

MachineOperand immediate(int64_t value)
{
    return isoline::compiler::machine::Immediate { .value = value };
}

MachineOperand memory(GeneralRegister base, int64_t displacement)
{
    return MemoryOperand { .base = RegisterName::of(physical(base)), .displacement = displacement };
}

MachineOperand indexed(GeneralRegister base, GeneralRegister index, uint8_t scale, IndexExtension extension)
{
    return MemoryOperand { .base = RegisterName::of(physical(base)),
                           .index = RegisterName::of(physical(index)),
                           .scale = scale,
                           .extension = extension,
                           .displacement = 0 };
}

/// A General or Float register, an Immediate, or a ready operand: what bytesOf() and refusalOf() take.
MachineOperand operandOf(GeneralRegister general)
{
    return reg(general);
}

MachineOperand operandOf(MachineOperand operand)
{
    return operand;
}

template <std::integral Integer>
MachineOperand operandOf(Integer value)
{
    return immediate(static_cast<int64_t>(value));
}

/// What encode() makes of @p mnemonic with @p operands: its bytes as hex, or why it refused.
template <typename... Operands>
std::expected<std::string, EncodeError> encoded(Mnemonic mnemonic, Operands... operands)
{
    auto const list = std::array<MachineOperand, sizeof...(Operands)> { operandOf(operands)... };
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    auto const label = std::to_array({ buffer.createLabel() });
    auto const result = encode(mnemonic, list, EncodeLabels { .blocks = label }, buffer);
    if (!result)
    {
        CHECK(buffer.offset() == 0); // a refusal emits nothing
        return std::unexpected { result.error() };
    }
    buffer.bind(label[0]);
    REQUIRE(buffer.resolve().has_value());
    return isoline::compiler::arm64::hexOf(buffer.bytes());
}

template <typename... Operands>
std::string bytesOf(Mnemonic mnemonic, Operands... operands)
{
    auto const result = encoded(mnemonic, operands...);
    REQUIRE(result.has_value());
    return *result;
}

template <typename... Operands>
EncodeError refusalOf(Mnemonic mnemonic, Operands... operands)
{
    auto const result = encoded(mnemonic, operands...);
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

std::vector<std::string> goldenLines()
{
    auto stream = std::ifstream { ISOLINE_SOURCE_DIR "/tests/encoding/arm64.golden" };
    REQUIRE(stream.good());
    auto lines = std::vector<std::string> {};
    auto line = std::string {};
    while (std::getline(stream, line))
        lines.push_back(line);
    return lines;
}

/// Whether @p row names a vector register: as lanes, bare, or as one 128-bit scalar (a NEON row).
bool isVectorRow(isoline::compiler::arm64::EncodingRow const& row)
{
    using isoline::compiler::arm64::RegisterView;
    using isoline::compiler::arm64::ViewShape;
    return std::ranges::any_of(row.slots, [](isoline::compiler::arm64::OperandSlot const& slot) {
        auto const shape = isoline::compiler::arm64::viewRow(slot.view).shape;
        return shape == ViewShape::Arrangement || shape == ViewShape::Bare || slot.view == RegisterView::Quad;
    });
}

/// The constants the carried review item names: each needs a W-form first step in an X register, or an X
/// movk after one, so an encoder that took sf from the register would write the wrong upper word.
constexpr auto WidthSensitiveConstants =
    std::to_array<uint64_t>({ 0x0807'FFFF, 0x00FF'00FF, 0x1234'0000'FFF7'FFFF });

/// The words of @p value synthesized into x0 by encodeSynthesis(), little-endian.
std::vector<uint8_t> synthesizedWords(uint64_t value, std::pmr::memory_resource& memory)
{
    auto const steps = synthesizeConstant(value, OperandWidth::X64, memory);
    auto buffer = CodeBuffer { memory };
    auto const result = encodeSynthesis(steps, GeneralRegister::X0, buffer);
    REQUIRE(result.has_value());
    return { buffer.bytes().begin(), buffer.bytes().end() };
}

} // namespace

TEST_CASE("Arm64Encoder.tableIsComplete")
{
    // One row per Mnemonic in its order (the static_assert's claim, re-checked where a mutation shows), each
    // well-formed with fields that share no bit, and with at least one sample.
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const index: std::views::iota(std::size_t { 0 }, EncodingTable.size()))
    {
        auto const& row = EncodingTable[index];
        INFO(row.name);
        CHECK(std::to_underlying(row.mnemonic) == index);
        CHECK(isWellFormed(row));
        auto used = uint32_t { 0 };
        for (auto const& use: row.fields)
        {
            auto const mask = maskOf(fieldRow(use.field));
            CHECK((used & mask) == 0);
            CHECK((row.baseWord & mask) == 0);
            used |= mask;
        }
        CHECK_FALSE(samplesFor(row.mnemonic, memory).empty());
    }
}

TEST_CASE("Arm64Encoder.poolLoadIsNoGuestLoad")
{
    // A load of the constant pool by a label (ldr q of a page offset) reads no guest memory: it takes no
    // memory operand, so it is no load, where the ldr q of a memory operand is one.
    using isoline::compiler::arm64::isLoad;
    CHECK(isLoad(EncodingTable[std::to_underlying(Mnemonic::LdrQ)]));
    CHECK_FALSE(isLoad(EncodingTable[std::to_underlying(Mnemonic::LdrQPageOffset)]));
}

TEST_CASE("Arm64Encoder.knownWords")
{
    // Hand-checked against the ARM ARM (little-endian bytes).
    CHECK(bytesOf(Mnemonic::OrrX, GeneralRegister::X0, GeneralRegister::Zero, GeneralRegister::X1)
          == "e0 03 01 aa");
    CHECK(bytesOf(Mnemonic::Paciasp) == "3f 23 03 d5");
    CHECK(bytesOf(Mnemonic::Csdb) == "9f 22 03 d5");
    CHECK(bytesOf(Mnemonic::Ret) == "c0 03 5f d6");
    // add x16, sp, #8: the immediate form's Rn names sp.
    CHECK(bytesOf(Mnemonic::AddImmediateX, GeneralRegister::X16, GeneralRegister::StackPointer, 8, 0)
          == "f0 23 00 91");
    // stp x29, x30, [sp, #-16]!
    CHECK(bytesOf(Mnemonic::StpXPreIndex,
                  GeneralRegister::FramePointer,
                  GeneralRegister::LinkRegister,
                  memory(GeneralRegister::StackPointer, -16))
          == "fd 7b bf a9");
    // movz x0, #0x1234, lsl #16 (llvm-mc: mov x0, #305397760), lsr x0, x1, #4 (ubfm x0, x1, #4, #63), b.ne to
    // the next instruction (a Branch19 fixup), fadd d0, d1, d2.
    CHECK(bytesOf(Mnemonic::MovzX, GeneralRegister::X0, 0x1234, 1) == "80 46 a2 d2");
    CHECK(bytesOf(Mnemonic::UbfmX, GeneralRegister::X0, GeneralRegister::X1, 4, 63) == "20 fc 44 d3");
    CHECK(bytesOf(Mnemonic::BCond, 1, MachineOperand { LabelOperand {} }) == "21 00 00 54");
    CHECK(bytesOf(Mnemonic::FaddD, reg(FloatRegister::V0), reg(FloatRegister::V1), reg(FloatRegister::V2))
          == "20 28 62 1e");
    // ldr w0, [x1, w2, uxtw #2]
    CHECK(bytesOf(Mnemonic::LdrWRegister,
                  GeneralRegister::X0,
                  indexed(GeneralRegister::X1, GeneralRegister::X2, 4, IndexExtension::ZeroExtend32))
          == "20 58 62 b8");
}

TEST_CASE("Arm64Encoder.refusesStackPointerWhereZeroIsMeant")
{
    // P6 Review Focus 1: 31 is sp in one slot and xzr in another; the encoder refuses the one a slot cannot
    // name rather than encode the other.
    CHECK(refusalOf(Mnemonic::AddX, GeneralRegister::X16, GeneralRegister::StackPointer, GeneralRegister::X1)
          == EncodeError::RegisterNotEncodable);
    CHECK(refusalOf(Mnemonic::OrrX, GeneralRegister::StackPointer, GeneralRegister::Zero, GeneralRegister::X1)
          == EncodeError::RegisterNotEncodable);
    CHECK(refusalOf(Mnemonic::AddImmediateX, GeneralRegister::X16, GeneralRegister::Zero, 8, 0)
          == EncodeError::RegisterNotEncodable);
    CHECK(refusalOf(Mnemonic::SubsImmediateX, GeneralRegister::StackPointer, GeneralRegister::X0, 1, 0)
          == EncodeError::RegisterNotEncodable);
    CHECK(refusalOf(Mnemonic::LdrX, GeneralRegister::X0, memory(GeneralRegister::Zero, 0))
          == EncodeError::RegisterNotEncodable);
    CHECK(refusalOf(Mnemonic::LdrXRegister,
                    GeneralRegister::X0,
                    indexed(GeneralRegister::X1, GeneralRegister::StackPointer, 1, IndexExtension::None))
          == EncodeError::RegisterNotEncodable);
    CHECK(refusalOf(Mnemonic::StrX, GeneralRegister::StackPointer, memory(GeneralRegister::X1, 0))
          == EncodeError::RegisterNotEncodable);
    // Each where its slot names it.
    CHECK(bytesOf(Mnemonic::SubsImmediateX, GeneralRegister::Zero, GeneralRegister::StackPointer, 1, 0)
          == "ff 07 00 f1");
    CHECK(bytesOf(Mnemonic::StrX, GeneralRegister::Zero, memory(GeneralRegister::StackPointer, 8))
          == "ff 07 00 f9");
    // Neither a virtual register, nor one of the other file, nor a number past the file.
    CHECK(refusalOf(Mnemonic::AddX,
                    GeneralRegister::X0,
                    GeneralRegister::X1,
                    MachineOperand { RegisterOperand {
                        .name = RegisterName::of(VirtualRegister { 3 },
                                                 isoline::compiler::machine::RegisterClass::General) } })
          == EncodeError::RegisterNotEncodable);
    CHECK(refusalOf(Mnemonic::AddX, GeneralRegister::X0, GeneralRegister::X1, reg(FloatRegister::V2))
          == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::FaddD, reg(FloatRegister::V0), reg(FloatRegister::V1), GeneralRegister::X2)
          == EncodeError::OperandMismatch);
    auto const pastTheFile = MachineOperand { RegisterOperand {
        .name = RegisterName::of(isoline::compiler::machine::PhysicalRegister {
            .registerClass = isoline::compiler::machine::RegisterClass::General, .number = 33 }) } };
    CHECK(refusalOf(Mnemonic::AddX, GeneralRegister::X0, GeneralRegister::X1, pastTheFile)
          == EncodeError::RegisterNotEncodable);
}

TEST_CASE("Arm64Encoder.everyRegisterSlotRefusesTheOther31")
{
    // Review Focus 1, swept over the table: in every General slot of every row (a memory slot's base and
    // index among them), the register 31 the slot does not name is refused and the one it names is taken.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const stackPointer = RegisterName::of(physical(GeneralRegister::StackPointer));
    auto const zero = RegisterName::of(physical(GeneralRegister::Zero));
    auto slots = 0;
    for (auto const& row: EncodingTable)
    {
        auto const base = samplesFor(row.mnemonic, memory).front();
        for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
        {
            auto const role = row.slots[index].role;
            auto const tryWith = [&](auto const& change) {
                auto sample = base;
                change(sample.operands[index]);
                return encodeSample(sample);
            };
            INFO(row.name << " operand " << index);
            if (role == OperandRole::GeneralOrZero || role == OperandRole::GeneralOrStack)
            {
                auto const named = role == OperandRole::GeneralOrZero ? zero : stackPointer;
                auto const other = role == OperandRole::GeneralOrZero ? stackPointer : zero;
                auto const refused = tryWith(
                    [&](MachineOperand& operand) { std::get<RegisterOperand>(operand).name = other; });
                REQUIRE_FALSE(refused.has_value());
                CHECK(refused.error() == EncodeError::RegisterNotEncodable);
                CHECK(tryWith([&](MachineOperand& operand) {
                          std::get<RegisterOperand>(operand).name = named;
                      }).has_value());
                ++slots;
            }
            else if (role == OperandRole::Memory)
            {
                auto const refused =
                    tryWith([&](MachineOperand& operand) { std::get<MemoryOperand>(operand).base = zero; });
                REQUIRE_FALSE(refused.has_value());
                CHECK(refused.error() == EncodeError::RegisterNotEncodable);
                CHECK(tryWith([&](MachineOperand& operand) {
                          std::get<MemoryOperand>(operand).base = stackPointer;
                      }).has_value());
                if (std::get<MemoryOperand>(base.operands[index]).index.kind
                    != isoline::compiler::machine::RegisterKind::None)
                {
                    auto const index31 = tryWith([&](MachineOperand& operand) {
                        std::get<MemoryOperand>(operand).index = stackPointer;
                    });
                    REQUIRE_FALSE(index31.has_value());
                    CHECK(index31.error() == EncodeError::RegisterNotEncodable);
                }
                ++slots;
            }
        }
    }
    CHECK(slots == 559); // every General and memory slot of the 559 rows
}

TEST_CASE("Arm64Encoder.rowsDecodeUnambiguously")
{
    // Any two rows match disjoint words, or one strictly more specific ones (the static_assert's claim):
    // a disassembler derived from the table takes the most specific row. Exactly the unshifted register
    // forms lie within their shifted ones, and cmp sp, Xm (CmpStackX: Rd, Rn and the uxtx option fixed)
    // within the extended-register subs whose option is an operand.
    using isoline::compiler::arm64::RowPatterns;
    auto nested = std::set<std::pair<std::string_view, std::string_view>> {};
    for (auto const first: std::views::iota(std::size_t { 0 }, EncodingTable.size()))
        for (auto const second: std::views::iota(first + 1, EncodingTable.size()))
        {
            auto const a = RowPatterns[first];
            auto const b = RowPatterns[second];
            auto const common = a.mask & b.mask;
            if (((a.value ^ b.value) & common) != 0)
                continue;
            CHECK(isoline::compiler::arm64::isUnambiguous(a, b));
            nested.emplace(EncodingTable[first].name, EncodingTable[second].name);
        }
    // And the pool's load (P5b Decision D11), ldr q from x16 alone, within ldr q of any base.
    CHECK(nested.size() == 18);
    CHECK(nested.contains(std::pair<std::string_view, std::string_view> { "LdrQ", "LdrQPageOffset" }));
    CHECK(nested.erase({ "SubsExtendedX", "CmpStackX" }) == 1);
    // The static_assert's own check, at run time too; and a pattern twice, which it refuses.
    CHECK(isoline::compiler::arm64::areRowsUnambiguous(RowPatterns, 0, EncodingTable.size()));
    auto const twice = std::array { RowPatterns[0], RowPatterns[0] };
    CHECK_FALSE(isoline::compiler::arm64::areRowsUnambiguous(twice, 0, twice.size()));
    for (auto const& [narrow, wide]: nested)
    {
        if (wide == "LdrQPageOffset")
            continue;
        INFO(narrow << " within " << wide);
        auto const shifted = std::string { narrow }.insert(std::string { narrow }.size() - 1, "Shifted");
        CHECK(shifted == wide);
    }
}

TEST_CASE("Arm64Encoder.chunkedChecksHoldAtRunTime")
{
    // The table's static_asserts evaluate rowsAreWellFormed() and rowsDecodeUnambiguously() one chunk of
    // ChunkRows rows at a time (everyChunkHolds()); the same chunks at run time, which together are the
    // table.
    namespace arm64 = isoline::compiler::arm64;
    auto rows = std::size_t { 0 };
    for (auto const chunk: std::views::iota(std::size_t { 0 }, arm64::TableChunks))
    {
        auto const first = chunk * arm64::ChunkRows;
        auto const last = std::min(first + arm64::ChunkRows, arm64::MnemonicCount);
        INFO("rows " << first << " to " << last);
        CHECK(arm64::rowsAreWellFormed(first, last));
        CHECK(arm64::rowsDecodeUnambiguously(first, last));
        rows += last - first;
    }
    CHECK(rows == EncodingTable.size());
}

TEST_CASE("Arm64EncodingSamples.sampleTheFrameForms")
{
    // The prologue's and epilogue's pairs are sampled whatever the stride picks.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const texts = [&](Mnemonic mnemonic) {
        auto all = std::set<std::string> {};
        for (auto const& sample: samplesFor(mnemonic, memory))
            all.insert(intendedText(sample));
        return all;
    };
    CHECK(texts(Mnemonic::StpXPreIndex).contains("stp x29, x30, [sp, #-16]!"));
    CHECK(texts(Mnemonic::LdpXPostIndex).contains("ldp x29, x30, [sp], #16"));
    CHECK(texts(Mnemonic::LdpX).contains("ldp x19, x20, [sp, #16]"));
    CHECK(texts(Mnemonic::StpD).contains("stp d8, d9, [sp, #16]"));
    CHECK(texts(Mnemonic::LdpD).contains("ldp d8, d9, [sp, #16]"));
}

TEST_CASE("Arm64EncodingSamples.everySlotValueAppears")
{
    // Every value of every operand slot appears in at least one sample of its row: the stride and the
    // perturbation of unpredictable forms leave no register, offset or label unchecked (ldp x29, x30 and
    // ldp d8, d9 among them).
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const& row: EncodingTable)
    {
        auto const samples = samplesFor(row.mnemonic, memory);
        for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
            for (auto const& value: isoline::compiler::arm64::slotSamplesOf(row.mnemonic, index, memory))
            {
                auto const appears = std::ranges::any_of(samples, [&](EncodingSample const& sample) {
                    return sample.operands[index] == value.operand
                           && (!std::holds_alternative<LabelOperand>(value.operand)
                               || sample.labelDistance == value.labelDistance);
                });
                INFO(row.name << " operand " << index);
                CHECK(appears);
            }
    }
}

TEST_CASE("Arm64Encoder.refusesUnencodableImmediates")
{
    // imm12: 4096 needs the shift; 4095 and 1 << 12 do not.
    CHECK(refusalOf(Mnemonic::AddImmediateX, GeneralRegister::X0, GeneralRegister::X1, 4096, 0)
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::AddImmediateX, GeneralRegister::X0, GeneralRegister::X1, -1, 0)
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::AddImmediateX, GeneralRegister::X0, GeneralRegister::X1, 1, 2)
          == EncodeError::ImmediateOutOfRange);
    CHECK(bytesOf(Mnemonic::AddImmediateX, GeneralRegister::X0, GeneralRegister::X1, 1, 1) == "20 04 40 91");
    // Unscaled offsets: −256 … 255.
    CHECK(refusalOf(Mnemonic::LdurX, GeneralRegister::X0, memory(GeneralRegister::X1, 257))
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::LdurX, GeneralRegister::X0, memory(GeneralRegister::X1, 256))
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::LdurX, GeneralRegister::X0, memory(GeneralRegister::X1, -257))
          == EncodeError::ImmediateOutOfRange);
    CHECK(bytesOf(Mnemonic::LdurX, GeneralRegister::X0, memory(GeneralRegister::X1, -256)) == "20 00 50 f8");
    // Scaled offsets: a multiple of the access size, up to 4095 of them, never negative.
    CHECK(refusalOf(Mnemonic::LdrX, GeneralRegister::X0, memory(GeneralRegister::X1, 4))
          == EncodeError::MisalignedOffset);
    CHECK(refusalOf(Mnemonic::LdrX, GeneralRegister::X0, memory(GeneralRegister::X1, int64_t { 8 } * 4096))
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::LdrX, GeneralRegister::X0, memory(GeneralRegister::X1, -8))
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::LdrH, GeneralRegister::X0, memory(GeneralRegister::X1, 3))
          == EncodeError::MisalignedOffset);
    CHECK(bytesOf(Mnemonic::LdrX, GeneralRegister::X0, memory(GeneralRegister::X1, int64_t { 8 } * 4095))
          == "20 fc 7f f9");
    // A pair's offset: a multiple of 8 in −512 … 504.
    CHECK(refusalOf(Mnemonic::StpX, GeneralRegister::X0, GeneralRegister::X1, memory(GeneralRegister::X2, 4))
          == EncodeError::MisalignedOffset);
    CHECK(
        refusalOf(Mnemonic::StpX, GeneralRegister::X0, GeneralRegister::X1, memory(GeneralRegister::X2, 512))
        == EncodeError::ImmediateOutOfRange);
    // A register offset: scaled by 1 or the access size, no displacement; an offset address no index.
    CHECK(refusalOf(Mnemonic::LdrXRegister,
                    GeneralRegister::X0,
                    indexed(GeneralRegister::X1, GeneralRegister::X2, 4, IndexExtension::None))
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::LdrX,
                    GeneralRegister::X0,
                    indexed(GeneralRegister::X1, GeneralRegister::X2, 1, IndexExtension::None))
          == EncodeError::OperandMismatch);
    // Operand-width fields: a shift past a W register's 31, a W register's halfwords 0 and 1 only.
    CHECK(
        refusalOf(Mnemonic::AddShiftedW, GeneralRegister::X0, GeneralRegister::X1, GeneralRegister::X2, 0, 32)
        == EncodeError::ImmediateOutOfRange);
    CHECK(
        refusalOf(Mnemonic::AddShiftedX, GeneralRegister::X0, GeneralRegister::X1, GeneralRegister::X2, 3, 1)
        == EncodeError::ImmediateOutOfRange); // ror is reserved for add
    CHECK(refusalOf(Mnemonic::MovzW, GeneralRegister::X0, 1, 2) == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::UbfmW, GeneralRegister::X0, GeneralRegister::X1, 32, 0)
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::AddExtendedX, GeneralRegister::X0, GeneralRegister::X1, GeneralRegister::X2, 3)
          == EncodeError::ImmediateOutOfRange); // uxtx takes an X register
    // Logical immediates: none for 0, all ones, or a value past the operand width.
    CHECK(refusalOf(Mnemonic::OrrImmediateX, GeneralRegister::X0, GeneralRegister::Zero, 0)
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::OrrImmediateX, GeneralRegister::X0, GeneralRegister::Zero, -1)
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::OrrImmediateW, GeneralRegister::X0, GeneralRegister::Zero, 0x1'0000'00FF)
          == EncodeError::ImmediateOutOfRange);
    CHECK(bytesOf(Mnemonic::OrrImmediateW, GeneralRegister::X0, GeneralRegister::Zero, 0xFF)
          == "e0 1f 00 32");
    // Conditions, adr's reach, a label of no block.
    CHECK(refusalOf(Mnemonic::CselX, GeneralRegister::X0, GeneralRegister::X1, GeneralRegister::X2, 16)
          == EncodeError::UnknownCondition);
    CHECK(refusalOf(Mnemonic::BCond, -1, MachineOperand { LabelOperand {} })
          == EncodeError::UnknownCondition);
    CHECK(refusalOf(Mnemonic::Adr, GeneralRegister::X0, 1 << 20) == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::B,
                    MachineOperand { LabelOperand { .block = isoline::compiler::machine::BlockId { 1 } } })
          == EncodeError::UnknownLabel);
    // NEON: a right shift of 1 … the lane's bits, a left one below them; a lane, a byte of ext within the
    // register; a vector constant only of a value some movi, mvni or fmov writes; [base] alone, no offset or
    // index.
    using V = FloatRegister;
    CHECK(refusalOf(Mnemonic::SshrSixteenBytes, reg(V::V0), reg(V::V1), 0)
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::UshrTwoDoublewords, reg(V::V0), reg(V::V1), 65)
          == EncodeError::ImmediateOutOfRange);
    CHECK(bytesOf(Mnemonic::UshrSixteenBytes, reg(V::V0), reg(V::V1), 8) == "20 04 08 6f");
    CHECK(refusalOf(Mnemonic::ShlFourWords, reg(V::V0), reg(V::V1), 32) == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::UmovWord, GeneralRegister::X0, reg(V::V1), 4)
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::ExtSixteenBytes, reg(V::V0), reg(V::V1), reg(V::V2), 16)
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::VectorModifiedImmediate, reg(V::V0), 0x0102'0304'0506'0708)
          == EncodeError::ImmediateOutOfRange);
    CHECK(refusalOf(Mnemonic::Ld1rFourWords, reg(V::V0), memory(GeneralRegister::X1, 4))
          == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::Ld1rFourWords,
                    reg(V::V0),
                    indexed(GeneralRegister::X1, GeneralRegister::X2, 1, IndexExtension::None))
          == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::LdrQ, reg(V::V0), memory(GeneralRegister::X1, 8))
          == EncodeError::MisalignedOffset);
    // The operand count and kinds are the row's.
    CHECK(refusalOf(Mnemonic::AddX, GeneralRegister::X0, GeneralRegister::X1)
          == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::AddImmediateX, GeneralRegister::X0, GeneralRegister::X1, GeneralRegister::X2, 0)
          == EncodeError::OperandMismatch);
}

TEST_CASE("Arm64Encoder.wellFormedRefusesBrokenRows")
{
    // The table's static_asserts, run at run time on rows broken one column at a time, and the helpers they
    // are written in.
    namespace arm64 = isoline::compiler::arm64;
    namespace roles = arm64::roles;
    namespace fields = arm64::fields;
    using arm64::encodingRow;
    auto const& add = encodingRow(Mnemonic::AddX);
    CHECK(isWellFormed(add));
    auto broken = add;
    broken.slots = add.slots.first(2); // an operand field without a slot
    CHECK_FALSE(isWellFormed(broken));
    auto const immediateFirst = std::to_array({ roles::Immediate, roles::ZeroX, roles::ZeroX });
    broken = add;
    broken.slots = immediateFirst; // an immediate in a register field
    CHECK_FALSE(isWellFormed(broken));
    broken = encodingRow(Mnemonic::AddW);
    broken.slots = add.slots; // a W32 row naming X registers
    CHECK_FALSE(isWellFormed(broken));
    broken = encodingRow(Mnemonic::AddW);
    broken.width = arm64::RowWidth::X64; // sf clear in an X64 row
    CHECK_FALSE(isWellFormed(broken));
    broken = add;
    broken.baseWord |= 1; // a base word bit under Rd
    CHECK_FALSE(isWellFormed(broken));
    broken = encodingRow(Mnemonic::CbzW);
    REQUIRE(isWellFormed(broken));
    broken.destination = arm64::DestinationUse::Kept; // a kept destination of a row without one
    CHECK_FALSE(isWellFormed(broken));
    auto const wideHint = std::to_array({ fields::fixed(fields::HintNumber, 200) });
    broken = encodingRow(Mnemonic::Paciasp);
    broken.fields = wideHint; // a fixed value past its field's 7 bits
    CHECK_FALSE(isWellFormed(broken));
    for (auto const text: { "add {0}, {1}, {2", "add {0}, {1}, {3}", "add {0}, {0}, {2}", "add {0}, {1}" })
    {
        INFO(text);
        broken = add;
        broken.llvmTemplate = text;
        CHECK_FALSE(isWellFormed(broken));
    }
    broken = encodingRow(Mnemonic::Isb);
    broken.llvmTemplate = "";
    CHECK_FALSE(isWellFormed(broken));
    // A literal brace is doubled; a lone closing one, or an operand in single braces left open, is broken.
    auto const& listed = encodingRow(Mnemonic::Ld1rFourWords);
    CHECK(isWellFormed(listed));
    for (auto const text:
         { "ld1r { {0} }}, {1}", "ld1r {{ {0} }, {1}", "ld1r {{ {0} }}, {1}}", "ld1r {0}, {1}" })
    {
        INFO(text);
        broken = listed;
        broken.llvmTemplate = text;
        CHECK((std::string_view { text } == "ld1r {0}, {1}") == isWellFormed(broken));
    }
    // A row naming lanes fixes Q, to 1 exactly when they are all a whole register's.
    auto const& lanes = encodingRow(Mnemonic::AddFourWords);
    REQUIRE(isWellFormed(lanes));
    auto const withoutQ = std::to_array({ fields::Destination, fields::FirstSource, fields::SecondSource });
    broken = lanes;
    broken.fields = withoutQ; // Q left to the base word
    CHECK_FALSE(isWellFormed(broken));
    auto const lowHalfQ = std::to_array({ fields::Destination,
                                          fields::FirstSource,
                                          fields::SecondSource,
                                          fields::fixed(fields::Quadword, 0) });
    broken = lanes;
    broken.fields = lowHalfQ; // 4s lanes in the low half
    CHECK_FALSE(isWellFormed(broken));
    broken = encodingRow(Mnemonic::XtnEightBytes);
    REQUIRE(isWellFormed(broken));
    broken.slots = lanes.slots.first(2); // xtn's 8b destination made a whole register's 4s, Q still 0
    CHECK_FALSE(isWellFormed(broken));
    // A load keeps its transfer register's other lanes; a store has no destination to keep.
    CHECK(isWellFormed(encodingRow(Mnemonic::Ld1LaneByte)));
    broken = encodingRow(Mnemonic::St1LaneByte);
    REQUIRE(isWellFormed(broken));
    broken.destination = arm64::DestinationUse::Kept;
    CHECK_FALSE(isWellFormed(broken));
    // A fused multiply-add (fmla, fmls, fmadd, …) rounds once where Wasm rounds twice: a row spelled as one
    // must be RelaxedOnly (Fusion), and only such a row may.
    for (auto const text: { "fmla {0}, {1}, {2}", "fmls {0}, {1}, {2}" })
    {
        INFO(text);
        broken = lanes;
        broken.llvmTemplate = text;
        CHECK_FALSE(isWellFormed(broken));
        broken.fusion = arm64::Fusion::RelaxedOnly;
        CHECK(isWellFormed(broken));
    }
    broken = lanes;
    broken.fusion = arm64::Fusion::RelaxedOnly; // add, marked as fusing
    CHECK_FALSE(isWellFormed(broken));
    // The column helpers, at run time.
    CHECK(fields::uses(fields::Destination).size() == 1);
    CHECK(roles::slots(roles::ZeroX, roles::StackX).size() == 2);
    CHECK(roles::zero(arm64::RegisterView::Word).role == OperandRole::GeneralOrZero);
    CHECK(roles::stack(arm64::RegisterView::Word).role == OperandRole::GeneralOrStack);
    CHECK(roles::floating(arm64::RegisterView::Single).role == OperandRole::Float);
    CHECK(roles::memory(4, arm64::AddressForm::PreIndex).accessBytes == 4);
    CHECK(arm64::contiguousField(Field::Destination, 0, 5, arm64::FieldRange::Register).partCount == 1);
    CHECK(arm64::operandField(add, 7) == Field::Destination); // past its operands: no field of its
    CHECK_FALSE(arm64::labelFieldRow(Field::Destination).has_value());
    CHECK_FALSE(arm64::offsetFieldRow(Field::Destination).has_value());
    CHECK(arm64::labelFieldRow(Field::Immediate14)->kind == isoline::compiler::machine::FixupKind::Branch14);
    // Patterns at run time: each row's is RowPatterns', and two rows of other opcodes are disjoint.
    for (auto const& row: EncodingTable)
    {
        auto const pattern = arm64::patternOf(row);
        CHECK(pattern.mask == arm64::RowPatterns[std::to_underlying(row.mnemonic)].mask);
        CHECK(pattern.value == arm64::RowPatterns[std::to_underlying(row.mnemonic)].value);
    }
    CHECK(arm64::isUnambiguous(arm64::patternOf(add), arm64::patternOf(encodingRow(Mnemonic::SubX))));
    CHECK_FALSE(arm64::isUnambiguous(arm64::patternOf(add), arm64::patternOf(add)));
    // Nested either way round is unambiguous; overlapping without either fixing the other's bits is not.
    constexpr auto Wide = arm64::RowPattern { .mask = 0xF0, .value = 0x10 };
    constexpr auto Narrow = arm64::RowPattern { .mask = 0xFF, .value = 0x12 };
    constexpr auto Beside = arm64::RowPattern { .mask = 0x0F, .value = 0x02 };
    CHECK(arm64::isUnambiguous(Narrow, Wide));
    CHECK(arm64::isUnambiguous(Wide, Narrow));
    CHECK_FALSE(arm64::isUnambiguous(Wide, Beside));
    CHECK_FALSE(arm64::isUnambiguous(Beside, Wide));
}

TEST_CASE("Arm64Encoder.fieldsAdmitTheirRolesAlone")
{
    // fits(), which the table's static_asserts run on the rows as they are, at run time on a field and a slot
    // of each role: a register field takes a general view for a general role and a float view for a float
    // one; an immediate any field but a register, a displacement or a condition; a condition the condition
    // field; a label the three branch displacements; memory an offset field of its address form.
    namespace arm64 = isoline::compiler::arm64;
    namespace roles = arm64::roles;
    using arm64::RegisterView;
    struct Case
    {
        Field field;
        arm64::OperandSlot slot;
        bool fits;
    };
    auto const cases = std::to_array<Case>({
        { .field = Field::Destination, .slot = roles::ZeroX, .fits = true },
        { .field = Field::FirstSource, .slot = roles::StackW, .fits = true },
        { .field = Field::Destination, .slot = roles::zero(RegisterView::None), .fits = false },
        { .field = Field::Destination, .slot = roles::zero(RegisterView::Byte), .fits = false },
        { .field = Field::Destination, .slot = roles::zero(RegisterView::Single), .fits = false },
        { .field = Field::Destination, .slot = roles::zero(RegisterView::Double), .fits = false },
        { .field = Field::Destination, .slot = roles::zero(RegisterView::EightBytes), .fits = false },
        { .field = Field::Immediate12, .slot = roles::ZeroX, .fits = false },
        { .field = Field::Destination, .slot = roles::FloatB, .fits = true },
        { .field = Field::Destination, .slot = roles::FloatS, .fits = true },
        { .field = Field::Destination, .slot = roles::FloatD, .fits = true },
        { .field = Field::Destination, .slot = roles::Vector8B, .fits = true },
        { .field = Field::Destination, .slot = roles::floating(RegisterView::Doubleword), .fits = false },
        { .field = Field::Immediate16, .slot = roles::FloatD, .fits = false },
        { .field = Field::Immediate12, .slot = roles::Immediate, .fits = true },
        { .field = Field::Destination, .slot = roles::Immediate, .fits = false },
        { .field = Field::Immediate19, .slot = roles::Immediate, .fits = false },
        { .field = Field::Condition, .slot = roles::Immediate, .fits = false },
        { .field = Field::Condition, .slot = roles::Condition, .fits = true },
        { .field = Field::Immediate12, .slot = roles::Condition, .fits = false },
        { .field = Field::Immediate26, .slot = roles::Label, .fits = true },
        { .field = Field::Immediate19, .slot = roles::Label, .fits = true },
        { .field = Field::Immediate14, .slot = roles::Label, .fits = true },
        { .field = Field::Immediate12, .slot = roles::Label, .fits = true }, // ldr q of a pool page offset
        { .field = Field::Immediate12, .slot = roles::Offset8, .fits = true },
        { .field = Field::Immediate12, .slot = roles::PreIndex8, .fits = false },
        { .field = Field::Immediate9, .slot = roles::PreIndex8, .fits = true },
        { .field = Field::Immediate7, .slot = roles::PreIndex8, .fits = true },
        { .field = Field::SecondSource, .slot = roles::Offset8, .fits = true },
        { .field = Field::SecondSource, .slot = roles::PreIndex8, .fits = false },
        { .field = Field::Destination, .slot = roles::Offset8, .fits = false },
        // NEON: every Float view in a register field, none for a General role; [base] alone in FirstSource
        // only.
        { .field = Field::Destination, .slot = roles::FloatH, .fits = true },
        { .field = Field::Transfer, .slot = roles::FloatQ, .fits = true },
        { .field = Field::Destination, .slot = roles::Vector4S, .fits = true },
        { .field = Field::FirstSource, .slot = roles::Vector, .fits = true },
        { .field = Field::FirstSource, .slot = roles::TableOf2, .fits = true },
        { .field = Field::Destination, .slot = roles::zero(RegisterView::FourWords), .fits = false },
        { .field = Field::Destination, .slot = roles::floating(RegisterView::Word), .fits = false },
        { .field = Field::LaneWord, .slot = roles::Immediate, .fits = true },
        { .field = Field::RightShiftByte, .slot = roles::Immediate, .fits = true },
        { .field = Field::VectorImmediate, .slot = roles::Immediate, .fits = true },
        { .field = Field::FirstSource, .slot = roles::Base4, .fits = true },
        { .field = Field::Immediate9, .slot = roles::Base4, .fits = false },
        { .field = Field::SecondSource, .slot = roles::Base4, .fits = false },
        { .field = Field::FirstSource, .slot = roles::Offset8, .fits = false },
        { .field = Field::Immediate12, .slot = roles::Offset16, .fits = true },
    });
    for (auto const& [index, entry]: core::views::enumerate(cases))
    {
        INFO(std::format("case {}", index));
        CHECK(arm64::fits(entry.field, entry.slot) == entry.fits);
    }
    // The operand width of a row with an sf bit, and of one without.
    CHECK(arm64::operandWidthOf(arm64::encodingRow(Mnemonic::AddW)) == OperandWidth::W32);
    CHECK(arm64::operandWidthOf(arm64::encodingRow(Mnemonic::AddX)) == OperandWidth::X64);
    CHECK_FALSE(arm64::operandWidthOf(arm64::encodingRow(Mnemonic::Isb)).has_value());
}

TEST_CASE("Arm64Encoder.refusesOperandsOfAnotherKind")
{
    using isoline::compiler::machine::RegisterClass;
    auto const virtualFloat = MachineOperand { RegisterOperand {
        .name = RegisterName::of(VirtualRegister { 1 }, RegisterClass::Float) } };
    auto const pastTheFloats = MachineOperand { RegisterOperand {
        .name = RegisterName::of(isoline::compiler::machine::PhysicalRegister {
            .registerClass = RegisterClass::Float, .number = 32 }) } };
    // An immediate in a register slot, a register in a memory or label slot.
    CHECK(refusalOf(Mnemonic::AddX, GeneralRegister::X0, GeneralRegister::X1, 3)
          == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::LdrX, GeneralRegister::X0, GeneralRegister::X1)
          == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::CbzX, GeneralRegister::X0, GeneralRegister::X1)
          == EncodeError::OperandMismatch);
    // A Float slot: a virtual register, one past the file.
    CHECK(refusalOf(Mnemonic::FaddD, virtualFloat, reg(FloatRegister::V1), reg(FloatRegister::V2))
          == EncodeError::RegisterNotEncodable);
    CHECK(refusalOf(Mnemonic::FaddD, pastTheFloats, reg(FloatRegister::V1), reg(FloatRegister::V2))
          == EncodeError::RegisterNotEncodable);
    // A register offset without an index, or with a displacement.
    CHECK(refusalOf(Mnemonic::LdrXRegister, GeneralRegister::X0, memory(GeneralRegister::X1, 0))
          == EncodeError::OperandMismatch);
    auto displaced =
        std::get<MemoryOperand>(indexed(GeneralRegister::X1, GeneralRegister::X2, 1, IndexExtension::None));
    displaced.displacement = 8;
    CHECK(refusalOf(Mnemonic::LdrXRegister, GeneralRegister::X0, MachineOperand { displaced })
          == EncodeError::OperandMismatch);
    // A base-only address ([Xn], the exclusive and acquire-release forms) with a displacement, or an index.
    CHECK(refusalOf(Mnemonic::LdaxrX, GeneralRegister::X0, memory(GeneralRegister::X1, 8))
          == EncodeError::OperandMismatch);
    CHECK(refusalOf(Mnemonic::LdarW,
                    GeneralRegister::X0,
                    indexed(GeneralRegister::X1, GeneralRegister::X2, 0, IndexExtension::None))
          == EncodeError::OperandMismatch);
    auto extended = std::get<MemoryOperand>(memory(GeneralRegister::X1, 0));
    extended.extension = IndexExtension::SignExtend32;
    CHECK(refusalOf(Mnemonic::LdaxrX, GeneralRegister::X0, MachineOperand { extended })
          == EncodeError::OperandMismatch);
    CHECK(encoded(Mnemonic::LdaxrX, GeneralRegister::X0, memory(GeneralRegister::X1, 0)).has_value());
    // immediateFieldValue() of a field no immediate goes into.
    auto const& add = isoline::compiler::arm64::encodingRow(Mnemonic::AddImmediateX);
    for (auto const field: { Field::Destination, Field::Immediate19 })
    {
        auto const value = isoline::compiler::arm64::immediateFieldValue(add, field, 0);
        REQUIRE_FALSE(value.has_value());
        CHECK(value.error() == EncodeError::OperandMismatch);
    }
    // encodeSynthesis() of a step its row refuses: a W register's third halfword.
    auto memoryResource = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memoryResource };
    auto const step = std::to_array({ isoline::compiler::arm64::SynthesisStep {
        .operation = isoline::compiler::arm64::SynthesisOperation::Movz,
        .width = OperandWidth::W32,
        .halfword = 1,
        .shift = 32,
        .logical = std::nullopt } });
    auto const synthesized = encodeSynthesis(step, GeneralRegister::X0, buffer);
    REQUIRE_FALSE(synthesized.has_value());
    CHECK(synthesized.error() == EncodeError::ImmediateOutOfRange);
}

TEST_CASE("Arm64EncodingSamples.refusalAndStride")
{
    // sampleLine() of a sample the encoder refuses names the refusal; the sampling stride is coprime with
    // its total.
    auto sample = EncodingSample { .mnemonic = Mnemonic::AddX, .operandCount = 3 };
    sample.operands[0] = reg(GeneralRegister::StackPointer);
    sample.operands[1] = reg(GeneralRegister::X1);
    sample.operands[2] = reg(GeneralRegister::X2);
    auto const line = sampleLine(sample);
    REQUIRE_FALSE(line.has_value());
    CHECK(line.error() == EncodeError::RegisterNotEncodable);
    for (auto const total:
         { std::size_t { 4'608 }, std::size_t { 32'768 }, std::size_t { 196'608 }, std::size_t { 3'675 } })
    {
        auto const stride =
            isoline::compiler::arm64::samplingStride(total, isoline::compiler::arm64::MaximumSamplesPerRow);
        INFO(total << " " << stride);
        CHECK(std::gcd(stride, total) == 1);
    }
    // 9 shares a factor of 3 with 4'608; for 128 samples, 4'608 / 128 = 36, made odd, is coprime with it.
    CHECK(isoline::compiler::arm64::samplingStride(4'608, isoline::compiler::arm64::MaximumSamplesPerRow)
          == 11);
    CHECK(isoline::compiler::arm64::samplingStride(4'608, 128) == 37);
}

TEST_CASE("Arm64Encoder.describesEveryError")
{
    auto names = std::set<std::string_view> {};
    for (auto const error: { EncodeError::RegisterNotEncodable,
                             EncodeError::ImmediateOutOfRange,
                             EncodeError::MisalignedOffset,
                             EncodeError::UnknownCondition,
                             EncodeError::OperandMismatch,
                             EncodeError::UnknownLabel })
        names.insert(describe(error));
    CHECK(names.size() == 6);
    CHECK_FALSE(names.contains(""));
}

TEST_CASE("Arm64Encoder.hasNoFusedMultiplyAdd")
{
    // Wasm rounds a float multiply and an add separately: no row fuses them (P6 Global Constraints) but one
    // whose Fusion is RelaxedOnly, which relaxed SIMD's production rows alone select (D14): the vector fmla
    // and fmls (P5b Task 26). A row spelled fmadd, fmsub, fnmadd, fnmsub, fmla or fmls is one
    // (isWellFormed()).
    auto fused = 0;
    for (auto const& row: EncodingTable)
    {
        INFO(row.name);
        CHECK((row.fusion == isoline::compiler::arm64::Fusion::RelaxedOnly)
              == isoline::compiler::arm64::spellsFusedMultiplyAdd(row));
        fused += row.fusion == isoline::compiler::arm64::Fusion::RelaxedOnly ? 1 : 0;
    }
    CHECK(fused == 4);
    for (auto const mnemonic: { "fmadd", "fmsub", "fnmadd", "fnmsub", "fmla", "fmls" })
        CHECK(std::ranges::contains(isoline::compiler::arm64::FusedMultiplyAddMnemonics,
                                    std::string_view { mnemonic }));
}

TEST_CASE("Arm64Encoder.hintRowsAreAliased")
{
    // llvm-mc spells a HINT-space row `hint #n` under -M no-aliases, which only echoes the number the encoder
    // wrote: every such row is disassembled with its aliases. So is a register offset, whose S bit only the
    // alias shows, and clrex, whose CRm it would echo; no other row is (an atomic's second source is a value,
    // its address the base alone).
    auto hints = 0;
    auto registerOffsets = 0;
    for (auto const& row: EncodingTable)
    {
        INFO(row.name);
        auto const uses = [&](Field field, FieldBinding binding) {
            return std::ranges::any_of(
                row.fields, [&](auto const& use) { return use.field == field && use.binding == binding; });
        };
        auto const isHint = uses(Field::HintNumber, FieldBinding::Fixed);
        auto const isRegisterOffset =
            std::ranges::any_of(row.slots,
                                [](auto const& slot) {
                                    return slot.role == isoline::compiler::arm64::OperandRole::Memory
                                           && slot.addressForm != isoline::compiler::arm64::AddressForm::Base;
                                })
            && uses(Field::SecondSource, FieldBinding::Operand);
        if (isHint)
            CHECK(row.spelling == OracleSpelling::Aliased);
        CHECK((row.spelling == OracleSpelling::Aliased)
              == (isHint || isRegisterOffset || row.name == "Clrex"));
        hints += isHint ? 1 : 0;
        registerOffsets += isRegisterOffset ? 1 : 0;
    }
    CHECK(hints == 6); // bti c, bti j, paciasp, autiasp, autia1716, csdb
    CHECK(registerOffsets == 19);
}

TEST_CASE("Arm64Encoder.matchesTheCachedAgreement")
{
    // Every sample's word, intended text and row equal tests/encoding/arm64.golden, line by line: the cached
    // agreement of llvm-mc (scripts/check-encodings.py --triple aarch64) with the intended text.
    auto const golden = goldenLines();
    auto rows = std::set<std::string> {};
    auto line = std::size_t { 0 };
    for (auto const& row: EncodingTable)
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        for (auto const& sample: samplesFor(row.mnemonic, memory))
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
    auto goldenRows = std::set<std::string> {};
    for (auto const& entry: golden)
    {
        auto const end = entry.find('\t', entry.find('\t', entry.find('\t') + 1) + 1);
        auto const start = entry.find('\t', entry.find('\t') + 1) + 1;
        goldenRows.insert(entry.substr(start, end == std::string::npos ? std::string::npos : end - start));
    }
    CHECK(goldenRows == rows);
}

TEST_CASE("Arm64Encoder.neonRowsMatchLlvmMc")
{
    // Words llvm-mc 22.1.8 assembles (`--show-encoding -mattr=+v8.5a,…,+neon`), one per kind of NEON field: Q
    // of a whole register and of its low half, the element size, a lane index of each place, a shift each
    // way, a register list, [base] alone, and a modified immediate of each kind.
    using V = FloatRegister;
    using G = GeneralRegister;
    auto const base = [](G general) {
        return MachineOperand { MemoryOperand { .base = RegisterName::of(physical(general)),
                                                .displacement = 0 } };
    };
    CHECK(bytesOf(Mnemonic::AddFourWords, reg(V::V0), reg(V::V1), reg(V::V2)) == "20 84 a2 4e");
    CHECK(bytesOf(Mnemonic::OrrSixteenBytes, reg(V::V0), reg(V::V1), reg(V::V1)) == "20 1c a1 4e"); // mov
    CHECK(bytesOf(Mnemonic::NotSixteenBytes, reg(V::V0), reg(V::V1)) == "20 58 20 6e");
    CHECK(bytesOf(Mnemonic::SshllEightHalfwords, reg(V::V0), reg(V::V1)) == "20 a4 08 0f"); // sxtl
    CHECK(bytesOf(Mnemonic::Ushll2FourWords, reg(V::V0), reg(V::V1)) == "20 a4 10 6f");     // uxtl2
    CHECK(bytesOf(Mnemonic::SqxtunEightBytes, reg(V::V0), reg(V::V1)) == "20 28 21 2e");
    CHECK(bytesOf(Mnemonic::Smull2TwoDoublewords, reg(V::V0), reg(V::V1), reg(V::V2)) == "20 c0 a2 4e");
    CHECK(bytesOf(Mnemonic::FcvtlTwoDoubles, reg(V::V0), reg(V::V1)) == "20 78 61 0e");
    CHECK(bytesOf(Mnemonic::FcvtnTwoSingles, reg(V::V0), reg(V::V1)) == "20 68 61 0e");
    CHECK(bytesOf(Mnemonic::FrintnFourSingles, reg(V::V0), reg(V::V1)) == "20 88 21 4e");
    CHECK(bytesOf(Mnemonic::SdotFourWords, reg(V::V0), reg(V::V1), reg(V::V2)) == "20 94 82 4e");
    CHECK(bytesOf(Mnemonic::UmaxvFourWords, reg(V::V0), reg(V::V1)) == "20 a8 b0 6e");
    CHECK(bytesOf(Mnemonic::UminvSixteenBytes, reg(V::V0), reg(V::V1)) == "20 a8 31 6e");
    CHECK(bytesOf(Mnemonic::CmeqZeroFourWords, reg(V::V0), reg(V::V1)) == "20 98 a0 4e");
    CHECK(bytesOf(Mnemonic::ShlSixteenBytes, reg(V::V0), reg(V::V1), 7) == "20 54 0f 4f");
    CHECK(bytesOf(Mnemonic::SshrTwoDoublewords, reg(V::V0), reg(V::V1), 64) == "20 04 40 4f");
    CHECK(bytesOf(Mnemonic::UmovByte, G::X0, reg(V::V1), 3) == "20 3c 07 0e");
    CHECK(bytesOf(Mnemonic::UmovDoubleword, G::X0, reg(V::V1), 1) == "20 3c 18 4e");
    CHECK(bytesOf(Mnemonic::InsGeneralWord, reg(V::V0), 1, G::X1) == "20 1c 0c 4e");
    CHECK(bytesOf(Mnemonic::InsElementWord, reg(V::V0), 1, reg(V::V2), 3) == "40 64 0c 6e");
    CHECK(bytesOf(Mnemonic::DupGeneralFourWords, reg(V::V0), G::X1) == "20 0c 04 4e");
    CHECK(bytesOf(Mnemonic::DupElementFourWords, reg(V::V0), reg(V::V1), 2) == "20 04 14 4e");
    CHECK(bytesOf(Mnemonic::ExtSixteenBytes, reg(V::V0), reg(V::V1), reg(V::V2), 15) == "20 78 02 6e");
    CHECK(bytesOf(Mnemonic::TblTwoRegisters, reg(V::V0), reg(V::V30), reg(V::V2)) == "c0 23 02 4e");
    CHECK(bytesOf(Mnemonic::Ld1rSixteenBytes, reg(V::V0), base(G::X1)) == "20 c0 40 4d");
    CHECK(bytesOf(Mnemonic::Ld1LaneWord, reg(V::V0), 3, base(G::X1)) == "20 90 40 4d");
    CHECK(bytesOf(Mnemonic::St1LaneDoubleword, reg(V::V0), 1, base(G::StackPointer)) == "e0 87 00 4d");
    CHECK(bytesOf(Mnemonic::LdrQ, reg(V::V0), memory(G::X1, 16)) == "20 04 c0 3d");
    CHECK(bytesOf(Mnemonic::LdurQ, reg(V::V0), memory(G::X1, -1)) == "20 f0 df 3c");
    CHECK(bytesOf(Mnemonic::StrQ, reg(V::V31), memory(G::StackPointer, 65'520)) == "ff ff bf 3d");
    CHECK(bytesOf(Mnemonic::LdrQRegister, reg(V::V0), indexed(G::X1, G::X2, 16, IndexExtension::None))
          == "20 78 e2 3c");
    // movi .4s, #18, lsl #8; mvni .4s, #0 (all ones, D11); movi .2d, #0xff000000000000ff; fmov .4s, #1.0.
    CHECK(bytesOf(Mnemonic::VectorModifiedImmediate, reg(V::V0), 0x0000'1200'0000'1200) == "40 26 00 4f");
    CHECK(bytesOf(Mnemonic::VectorModifiedImmediate, reg(V::V0), -1) == "00 04 00 6f");
    CHECK(bytesOf(Mnemonic::VectorModifiedImmediate, reg(V::V0), 0xFF00'0000'0000'00FF) == "20 e4 04 6f");
    CHECK(bytesOf(Mnemonic::VectorModifiedImmediate, reg(V::V0), 0x3F80'0000'3F80'0000) == "00 f6 03 4f");
    // Every NEON row's samples are in the cached agreement: Arm64Encoder.matchesTheCachedAgreement.
}

TEST_CASE("Arm64Encoder.everyVectorRowExercised")
{
    // Every NEON row is sampled with every vector register in every vector slot (v0, v7, v8, v15, v16 and v31
    // among them, and v31's table wrapping to v0), and with every value of every other slot; each sample
    // encodes (the cached agreement holds its text). A row's Q is fixed and agrees with its arrangements
    // (isWellFormed()), so the samples read both halves: the low one (8b, 4h, 2s) and the whole register.
    // P5b's rows sample at most 128 combinations (maximumSamplesOf()), or each value of their widest slot
    // once where it has more; P5's keep MaximumSamplesPerRow.
    namespace arm64 = isoline::compiler::arm64;
    auto rows = 0;
    auto lowHalves = 0;
    for (auto const& row: EncodingTable)
    {
        if (!isVectorRow(row))
            continue;
        INFO(row.name);
        ++rows;
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const samples = samplesFor(row.mnemonic, memory);
        REQUIRE_FALSE(samples.empty());
        for (auto const& sample: samples)
            CHECK(encodeSample(sample).has_value());
        auto widest = std::size_t { 1 };
        for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
        {
            INFO("operand " << index);
            if (row.slots[index].role == OperandRole::Float)
            {
                auto registers = std::set<uint32_t> {};
                for (auto const& sample: samples)
                    registers.insert(std::get<RegisterOperand>(sample.operands[index]).name.number);
                CHECK(registers.size() == isoline::compiler::arm64::RegistersPerFile);
            }
            auto const values = arm64::slotSamplesOf(row.mnemonic, index, memory);
            widest = std::max(widest, values.size());
            for (auto const& value: values)
                CHECK(std::ranges::any_of(samples, [&](EncodingSample const& sample) {
                    return sample.operands[index] == value.operand;
                }));
        }
        CHECK(arm64::maximumSamplesOf(row.mnemonic)
              == (row.mnemonic >= Mnemonic::AddSixteenBytes ? std::size_t { 128 }
                                                            : arm64::MaximumSamplesPerRow));
        CHECK(samples.size() <= std::max(arm64::maximumSamplesOf(row.mnemonic), widest));
        auto const quadword = std::ranges::find(row.fields, Field::Quadword, &arm64::FieldUse::field);
        if (quadword != row.fields.end() && quadword->value == 0)
            ++lowHalves;
    }
    CHECK(rows == 276); // with fmla, fmls and the pool's ldr q (P5b Task 26), fmul by lane 0, bit and bif
    CHECK(lowHalves == 27);
}

TEST_CASE("Arm64Encoder.synthesisTakesEachStepsWidth")
{
    // P6 Task 4 review: sf comes from each SynthesisStep's width, never from the destination register. A W
    // step in an X register is the zero-extension the synthesis relies on.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto widths = std::set<OperandWidth> {};
    for (auto const value: WidthSensitiveConstants)
    {
        INFO(std::format("{:#x}", value));
        auto const steps = synthesizeConstant(value, OperandWidth::X64, memory);
        auto const words = synthesizedWords(value, memory);
        REQUIRE(words.size() == 4 * steps.size());
        for (auto const index: std::views::iota(std::size_t { 0 }, steps.size()))
        {
            auto const sixtyFourBit = (words[(4 * index) + 3] & 0x80) != 0;
            CHECK(sixtyFourBit == (steps[index].width == OperandWidth::X64));
            widths.insert(steps[index].width);
        }
    }
    CHECK(widths.size() == 2); // the constants take both forms
}

TEST_CASE("Arm64Encoder.synthesizedConstantsRun")
{
    // The same constants executed: x0 starts all ones, and the synthesis must leave exactly the constant in
    // all 64 bits.
    if (isoline::HostArchitecture != isoline::compiler::machine::Architecture::Arm64)
        SKIP("the code is arm64's");
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const value: WidthSensitiveConstants)
    {
        INFO(std::format("{:#x}", value));
        // The entry lies 16 bytes into the mapping (UBSan's function check reads the bytes before it).
        auto code = std::vector<std::byte>(16, std::byte { 0 });
        auto buffer = CodeBuffer { memory };
        REQUIRE(
            encodeSynthesis(synthesizeConstant(value, OperandWidth::X64, memory), GeneralRegister::X0, buffer)
                .has_value());
        REQUIRE(encode(Mnemonic::Ret, {}, EncodeLabels {}, buffer).has_value());
        std::ranges::transform(
            buffer.bytes(), std::back_inserter(code), [](uint8_t byte) { return std::byte { byte }; });
        auto const sealed = isoline::execution::testing::systemCodeMemory().seal({ .code = code });
        REQUIRE(sealed.has_value());
        (*sealed)->synchronizeThisThread();
        using Function = uint64_t (*)(uint64_t) noexcept;
        auto const function = reinterpret_cast<Function>(
            reinterpret_cast<std::uintptr_t>((*sealed)->code().subspan(16).data()));
        CHECK(function(~uint64_t { 0 }) == value);
    }
}

TEST_CASE("Arm64EncodingSamples.everySampleEncodes")
{
    // The encoder takes every sample, and every sample's text is the one its row means.
    auto total = std::size_t { 0 };
    for (auto const& row: EncodingTable)
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const samples = samplesFor(row.mnemonic, memory);
        CHECK(samples.size() <= isoline::compiler::arm64::MaximumSamplesPerRow);
        for (auto const& sample: samples)
        {
            auto const bytes = encodeSample(sample);
            INFO(row.name << ": " << intendedText(sample));
            REQUIRE(bytes.has_value());
            CHECK(bytes->size() == 4);
        }
        total += samples.size();
    }
    CHECK(total > 10'000);
}

TEST_CASE("Arm64EncodingSamples.byteShiftsBetweenTheirEnds")
{
    // shl of byte lanes shifts by 0 … 7: both ends, and 2 and 4 between them.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto shifts = std::vector<int64_t> {};
    for (auto const& value: isoline::compiler::arm64::slotSamplesOf(Mnemonic::ShlSixteenBytes, 2, memory))
        shifts.push_back(std::get<isoline::compiler::machine::Immediate>(value.operand).value);
    CHECK(shifts == std::vector<int64_t> { 0, 1, 2, 4, 7 });
}

TEST_CASE("Arm64EncodingSamples.intendedTextIsTheMeaning")
{
    // Where llvm-mc prints a mov alias under -M no-aliases, the intent renders the value the row means.
    auto const textOf = [](Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
        auto sample =
            EncodingSample { .mnemonic = mnemonic, .operandCount = static_cast<uint8_t>(operands.size()) };
        std::ranges::copy(operands, sample.operands.begin());
        return intendedText(sample);
    };
    CHECK(textOf(Mnemonic::MovnX, { reg(GeneralRegister::X0), immediate(1), immediate(0) }) == "mov x0, #-2");
    CHECK(textOf(Mnemonic::MovzX, { reg(GeneralRegister::X0), immediate(0x1234), immediate(1) })
          == "mov x0, #305397760");
    CHECK(textOf(Mnemonic::MovzX, { reg(GeneralRegister::X0), immediate(0), immediate(1) })
          == "movz x0, #0, lsl #16");
    CHECK(textOf(Mnemonic::MovnW, { reg(GeneralRegister::X0), immediate(0xFFFF), immediate(0) })
          == "movn w0, #65535, lsl #0");
    CHECK(textOf(Mnemonic::OrrImmediateX,
                 { reg(GeneralRegister::StackPointer), reg(GeneralRegister::Zero), immediate(0xFF) })
          == "orr sp, xzr, #0xff");
    CHECK(textOf(Mnemonic::OrrImmediateX,
                 { reg(GeneralRegister::X1), reg(GeneralRegister::Zero), immediate(0x5555'5555'5555'5555) })
          == "mov x1, #6148914691236517205");
    CHECK(textOf(Mnemonic::OrrImmediateX,
                 { reg(GeneralRegister::X1), reg(GeneralRegister::X2), immediate(0x5555'5555'5555'5555) })
          == "orr x1, x2, #0x5555555555555555");
    CHECK(
        textOf(Mnemonic::Tbz, { reg(GeneralRegister::X3), immediate(5), MachineOperand { LabelOperand {} } })
        == "tbz w3, #5, #0");
    CHECK(
        textOf(Mnemonic::Tbz, { reg(GeneralRegister::X3), immediate(40), MachineOperand { LabelOperand {} } })
        == "tbz x3, #40, #0");
    CHECK(
        textOf(Mnemonic::LdrWRegister,
               { reg(GeneralRegister::X0),
                 indexed(
                     GeneralRegister::StackPointer, GeneralRegister::Zero, 4, IndexExtension::ZeroExtend32) })
        == "ldr w0, [sp, wzr, uxtw #2]");
    CHECK(textOf(Mnemonic::UbfmX,
                 { reg(GeneralRegister::X0), reg(GeneralRegister::X1), immediate(4), immediate(63) })
          == "lsr x0, x1, #4");
    CHECK(textOf(Mnemonic::SbfmX,
                 { reg(GeneralRegister::X0), reg(GeneralRegister::X1), immediate(0), immediate(31) })
          == "sxtw x0, w1");
    CHECK(textOf(Mnemonic::FmovDImmediate, { reg(FloatRegister::V7), immediate(0x70) })
          == "fmov d7, #1.00000000");
}

TEST_CASE("Arm64EncodingSamples.skipUnpredictableForms")
{
    // ldp of one register twice, and write-back into a transfer register, are constrained unpredictable,
    // which llvm-mc warns of: no sample is one.
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const mnemonic:
         { Mnemonic::LdpX, Mnemonic::LdpXPreIndex, Mnemonic::StpXPostIndex, Mnemonic::LdpD })
        for (auto const& sample: samplesFor(mnemonic, memory))
        {
            auto const& first = std::get<RegisterOperand>(sample.operands[0]).name;
            auto const& second = std::get<RegisterOperand>(sample.operands[1]).name;
            auto const& base = std::get<MemoryOperand>(sample.operands[2]).base;
            INFO(intendedText(sample));
            if (mnemonic != Mnemonic::StpXPostIndex)
                CHECK(first != second);
            if (mnemonic == Mnemonic::LdpXPreIndex || mnemonic == Mnemonic::StpXPostIndex)
            {
                CHECK((base.number == 31 || base != first));
                CHECK((base.number == 31 || base != second));
            }
        }
    // A Float pair's registers are never its General base: d3 with base x3 is sampled.
    auto const floatMeetsBase =
        std::ranges::any_of(samplesFor(Mnemonic::StpDPreIndex, memory), [](auto const& sample) {
            return std::get<RegisterOperand>(sample.operands[0]).name.number
                   == std::get<MemoryOperand>(sample.operands[2]).base.number;
        });
    CHECK(floatMeetsBase);
}

TEST_CASE("Contract.Arm64Encoder.faultingAccessWithAVirtualCountdown", "[.contract]")
{
    // A guard-page access records its fault site with the countdown's location; an allocated function names
    // physical registers only, so a virtual countdown there is the register allocator's bug.
    isoline::runtime::testing::endAtContractViolation();
    auto address =
        MemoryOperand { .base = RegisterName::of(physical(GeneralRegister::X1)), .displacement = 0 };
    address.faultMode = isoline::compiler::FaultMode::MayFault;
    address.countdown =
        RegisterName::of(VirtualRegister { 3 }, isoline::compiler::machine::RegisterClass::General);
    std::ignore = encoded(Mnemonic::LdurX, GeneralRegister::X0, MachineOperand { address });
    FAIL("SURVIVED: a fault site with a virtual countdown");
}
