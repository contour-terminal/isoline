// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/WindowsUnwind.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/UnwindRegistration.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::compiler::encodeWindowsUnwindInfo;
using isoline::compiler::FrameDescription;
using isoline::compiler::ReturnAddressSigning;
using isoline::compiler::UnwindOperation;
using isoline::compiler::UnwindOperationTable;
using isoline::compiler::UnwindRecord;
using isoline::platform::Architecture;

namespace
{

/// Bytes from their values.
[[nodiscard]] std::vector<std::byte> bytesOf(std::initializer_list<uint8_t> values)
{
    auto bytes = std::vector<std::byte> {};
    for (auto const value: values)
        bytes.push_back(std::byte { value });
    return bytes;
}

/// The 32-bit word at @p offset of @p bytes, little-endian.
[[nodiscard]] uint32_t wordAt(std::span<std::byte const> bytes, std::size_t offset)
{
    auto word = uint32_t { 0 };
    for (auto const index: { 0U, 1U, 2U, 3U })
        word |= std::to_integer<uint32_t>(bytes[offset + index]) << (8 * index);
    return word;
}

/// One frame of @p records at offset 0x40, 0x80 bytes long, its prologue ending at the last record.
[[nodiscard]] std::vector<std::byte> tableOf(std::span<UnwindRecord const> records,
                                             uint32_t tableOffset = 0x100)
{
    auto const frame =
        FrameDescription { .functionOffset = 0x40,
                           .functionBytes = 0x80,
                           .prologueBytes = records.empty() ? 0U : records.back().prologueOffset,
                           .firstRecord = 0,
                           .recordCount = static_cast<uint32_t>(records.size()),
                           .signing = ReturnAddressSigning::None };
    return encodeWindowsUnwindInfo(Architecture::X64, std::span { &frame, 1 }, records, tableOffset);
}

/// The unwind blob of a one-frame table: what follows its one RUNTIME_FUNCTION.
[[nodiscard]] std::vector<std::byte> blobOf(std::span<std::byte const> table)
{
    return { table.begin() + isoline::compiler::RuntimeFunctionBytes, table.end() };
}

constexpr auto Rbp = uint8_t { 5 };
constexpr auto Rbx = uint8_t { 3 };

} // namespace

TEST_CASE("WindowsUnwind.operationTableIsComplete")
{
    // One row per operation at its index (static_assert); here: every x86-64 operation has an x64 code, no
    // arm64 one has (their column is P7 Task 5's), the names are unique, and every form is well formed: a
    // known UWOP opcode, 1 to 3 slots, an operand only where there are slots for it, and a wide form only
    // past a 16-bit operand.
    auto names = std::set<std::string_view> {};
    constexpr auto Opcodes = std::to_array<uint8_t>({ 0, 1, 2, 3, 8, 9 });
    for (auto const& row: UnwindOperationTable)
    {
        CAPTURE(row.name);
        CHECK(names.insert(row.name).second);
        CHECK(row.windowsX64.has_value() == (row.architecture == Architecture::X64));
        CHECK_FALSE(row.windowsArm64.has_value());
        if (!row.windowsX64)
            continue;
        auto const& code = *row.windowsX64;
        for (auto const& form: { std::optional { code.narrow }, code.wide })
        {
            if (!form)
                continue;
            CHECK(std::ranges::contains(Opcodes, form->opcode));
            CHECK((form->slots >= 1 && form->slots <= 3));
            CHECK(form->scale >= 1);
        }
        CHECK((!code.wide || (code.narrow.slots == 2 && code.wide->slots == 3)));
    }
}

TEST_CASE("WindowsUnwind.tableFormatPerAbiAndArchitecture")
{
    // Spelled out rather than read from UnwindTableFormatTable, so that a changed row fails here: only
    // Windows carries a table, x64's written here, arm64's refused until P7 Task 5 writes it.
    using isoline::compiler::UnwindTableFormat;
    using isoline::compiler::machine::Architecture;
    using isoline::compiler::machine::OperatingSystemAbi;
    using isoline::compiler::machine::TargetDescription;
    struct Expected
    {
        OperatingSystemAbi abi;
        Architecture architecture;
        UnwindTableFormat format;
    };
    constexpr auto Rows = std::to_array<Expected>({
        { OperatingSystemAbi::SystemV, Architecture::X64, UnwindTableFormat::None },
        { OperatingSystemAbi::SystemV, Architecture::Arm64, UnwindTableFormat::None },
        { OperatingSystemAbi::Windows, Architecture::X64, UnwindTableFormat::Windows },
        { OperatingSystemAbi::Windows, Architecture::Arm64, UnwindTableFormat::Unsupported },
        { OperatingSystemAbi::Apple, Architecture::X64, UnwindTableFormat::None },
        { OperatingSystemAbi::Apple, Architecture::Arm64, UnwindTableFormat::None },
    });
    STATIC_CHECK(Rows.size() == isoline::compiler::UnwindTableFormatTable.size());
    for (auto const& row: Rows)
    {
        CAPTURE(std::to_underlying(row.abi), std::to_underlying(row.architecture));
        CHECK(isoline::compiler::unwindTableFormatOf(
                  TargetDescription { .architecture = row.architecture, .abi = row.abi })
              == row.format);
    }
}

TEST_CASE("WindowsUnwind.knownBytes")
{
    // push rbp; mov rbp, rsp; push rbx; sub rsp, 0x28: by the x64 ABI document's UNWIND_INFO, version 1, no
    // flags; SizeOfProlog 9; 4 codes; FrameRegister rbp (5), FrameOffset 0; the codes in reverse order:
    // {9, UWOP_ALLOC_SMALL (2), OpInfo 0x28/8 − 1 = 4}, {5, UWOP_PUSH_NONVOL (0), rbx 3},
    // {4, UWOP_SET_FPREG (3), 0}, {1, UWOP_PUSH_NONVOL, rbp 5}.
    auto const records = std::to_array<UnwindRecord>({
        { .prologueOffset = 1, .operation = UnwindOperation::PushNonvolatile, .registerNumber = Rbp },
        { .prologueOffset = 4, .operation = UnwindOperation::SetFramePointer, .registerNumber = Rbp },
        { .prologueOffset = 5, .operation = UnwindOperation::PushNonvolatile, .registerNumber = Rbx },
        { .prologueOffset = 9, .operation = UnwindOperation::AllocateSmall, .size = 0x28 },
    });
    auto const table = tableOf(records);
    REQUIRE(table.size() == 12 + 12);
    // The RUNTIME_FUNCTION: BeginAddress, EndAddress, then the blob's RVA, right after the entry.
    CHECK(wordAt(table, 0) == 0x40);
    CHECK(wordAt(table, 4) == 0xc0);
    CHECK(wordAt(table, 8) == 0x100 + 12);
    CHECK(blobOf(table)
          == bytesOf({ 0x01, 0x09, 0x04, 0x05, 0x09, 0x42, 0x05, 0x30, 0x04, 0x03, 0x01, 0x50 }));
    // The registration's count reads it back: the first blob follows the last entry.
    auto code = std::vector<std::byte>(0x100);
    code.insert(code.end(), table.begin(), table.end());
    auto const region = isoline::platform::Region { .base = code.data(), .bytes = code.size() };
    auto const registered = std::span<std::byte const> { code }.subspan(0x100);
    CHECK(isoline::platform::functionTableEntryCount(
              region, registered, isoline::platform::X64FunctionEntryBytes)
          == 1U);
}

TEST_CASE("WindowsUnwind.largeFrameUsesAllocateLarge")
{
    // 0x10'0000 bytes do not fit the 16-bit form (at most 0xffff × 8): UWOP_ALLOC_LARGE with OpInfo 1 and the
    // size in two slots, low half first. 0x1000 does: OpInfo 0 and size / 8 in one slot.
    auto const record = [](uint32_t size) {
        return std::to_array<UnwindRecord>({
            { .prologueOffset = 1, .operation = UnwindOperation::PushNonvolatile, .registerNumber = Rbp },
            { .prologueOffset = 8, .operation = UnwindOperation::AllocateLarge, .size = size },
        });
    };
    CHECK(blobOf(tableOf(record(0x10'0000)))
          == bytesOf({ 0x01, 0x08, 0x04, 0x00, 0x08, 0x11, 0x00, 0x00, 0x10, 0x00, 0x01, 0x50 }));
    CHECK(blobOf(tableOf(record(0x1000)))
          == bytesOf({ 0x01, 0x08, 0x03, 0x00, 0x08, 0x01, 0x00, 0x02, 0x01, 0x50, 0x00, 0x00 }));
    // An XMM save is the same: scaled by 16 in one slot, or UWOP_SAVE_XMM128_FAR (9) with the offset whole.
    auto const save = [](uint32_t offset) {
        return std::to_array<UnwindRecord>({ { .prologueOffset = 4,
                                               .operation = UnwindOperation::SaveXmm128,
                                               .registerNumber = 6,
                                               .size = offset } });
    };
    CHECK(blobOf(tableOf(save(0x20))) == bytesOf({ 0x01, 0x04, 0x02, 0x00, 0x04, 0x68, 0x02, 0x00 }));
    CHECK(blobOf(tableOf(save(0x10'0000)))
          == bytesOf({ 0x01, 0x04, 0x03, 0x00, 0x04, 0x69, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00 }));
}

TEST_CASE("WindowsUnwind.framePointerOffsetRule")
{
    // At most 240 and a multiple of 16 (the Contract cases below): 240 is FrameOffset 15, the high nibble.
    auto const records = std::to_array<UnwindRecord>({
        { .prologueOffset = 1, .operation = UnwindOperation::PushNonvolatile, .registerNumber = Rbp },
        { .prologueOffset = 5,
          .operation = UnwindOperation::SetFramePointer,
          .registerNumber = Rbp,
          .size = 240 },
    });
    auto const blob = blobOf(tableOf(records));
    CHECK(blob[3] == std::byte { 0xf5 });
}

TEST_CASE("Contract.WindowsUnwind.framePointerOffsetAtMost240", "[.contract]")
{
    auto const records = std::to_array<UnwindRecord>({ { .prologueOffset = 5,
                                                         .operation = UnwindOperation::SetFramePointer,
                                                         .registerNumber = Rbp,
                                                         .size = 256 } });
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = tableOf(records);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.WindowsUnwind.framePointerOffsetIsAMultipleOf16", "[.contract]")
{
    auto const records = std::to_array<UnwindRecord>({ { .prologueOffset = 5,
                                                         .operation = UnwindOperation::SetFramePointer,
                                                         .registerNumber = Rbp,
                                                         .size = 24 } });
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = tableOf(records);
    FAIL("SURVIVED");
}

TEST_CASE("WindowsUnwind.isDeterministic")
{
    // The same frames give the same bytes; the table's offset moves only its RVAs; frames come in their
    // order, each blob DWORD-aligned after the entries.
    auto const records = std::to_array<UnwindRecord>({
        { .function = 0,
          .prologueOffset = 1,
          .operation = UnwindOperation::PushNonvolatile,
          .registerNumber = Rbp },
        { .function = 0,
          .prologueOffset = 4,
          .operation = UnwindOperation::SetFramePointer,
          .registerNumber = Rbp },
        { .function = 1,
          .prologueOffset = 0,
          .operation = UnwindOperation::PushNonvolatile,
          .registerNumber = Rbp },
    });
    auto const frames = std::to_array<FrameDescription>({
        { .functionOffset = 0x10,
          .functionBytes = 0x20,
          .prologueBytes = 4,
          .firstRecord = 0,
          .recordCount = 2 },
        { .functionOffset = 0x30,
          .functionBytes = 0x08,
          .prologueBytes = 0,
          .firstRecord = 2,
          .recordCount = 1 },
    });
    auto const first = encodeWindowsUnwindInfo(Architecture::X64, frames, records, 0x40);
    CHECK(first == encodeWindowsUnwindInfo(Architecture::X64, frames, records, 0x40));
    auto const moved = encodeWindowsUnwindInfo(Architecture::X64, frames, records, 0x80);
    REQUIRE(moved.size() == first.size());
    CHECK(wordAt(first, 8) == 0x40 + 24);
    CHECK(wordAt(moved, 8) == 0x80 + 24);
    CHECK(wordAt(first, 20) == 0x40 + 24 + 8); // the first blob: 4 bytes of header, two codes
    CHECK(std::ranges::equal(std::span { first }.subspan(24), std::span { moved }.subspan(24)));
}

TEST_CASE("UnwindRegistration.entryCountFromTheTable")
{
    // The registration counts the entries from the first blob's RVA; a table that is not one is refused.
    auto code = std::vector<std::byte>(0x40);
    auto const region = isoline::platform::Region { .base = code.data(), .bytes = code.size() };
    auto const put = [&](std::size_t offset, uint32_t value) {
        for (auto const index: { 0U, 1U, 2U, 3U })
            code[offset + index] = static_cast<std::byte>((value >> (8 * index)) & 0xffU);
    };
    auto const table = std::span<std::byte const> { code }.subspan(0x10, 0x30);
    auto const count = [&] {
        return isoline::platform::functionTableEntryCount(
            region, table, isoline::platform::X64FunctionEntryBytes);
    };
    put(0x18, 0x10 + 24);
    CHECK(count() == 2U);
    put(0x18, 0x10 + 20); // not on an entry boundary
    CHECK_FALSE(count().has_value());
    put(0x18, 0x10 + 4); // inside the first entry
    CHECK_FALSE(count().has_value());
    put(0x18, 0x10 + 0x30); // past the table
    CHECK_FALSE(count().has_value());
    CHECK_FALSE(isoline::platform::functionTableEntryCount(region, table.first(8), 12).has_value());
}
