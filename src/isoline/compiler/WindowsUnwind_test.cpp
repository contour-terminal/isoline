// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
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

using isoline::compiler::arm64UnwindCodeOf;
using isoline::compiler::Arm64UnwindForm;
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
    return { table.begin() + isoline::platform::X64FunctionEntry.bytes, table.end() };
}

constexpr auto Rbp = uint8_t { 5 };
constexpr auto Rbx = uint8_t { 3 };

} // namespace

TEST_CASE("WindowsUnwind.operationTableIsComplete")
{
    // One row per operation at its index (static_assert); here: every operation has a code in at least one
    // column (SetFramePointer in both), the names are unique, and every form is well formed. x64: a known
    // UWOP opcode, 1 to 3 slots, an operand only where there are slots for it, and a wide form only past a
    // 16-bit operand. arm64: 1 to 4 bytes, its fields inside them and clear of its pattern.
    auto names = std::set<std::string_view> {};
    constexpr auto Opcodes = std::to_array<uint8_t>({ 0, 1, 2, 3, 8, 9 });
    for (auto const& row: UnwindOperationTable)
    {
        CAPTURE(row.name);
        CHECK(names.insert(row.name).second);
        CHECK((row.windowsX64.has_value() || row.windowsArm64.has_value()));
        if (row.windowsArm64)
        {
            CHECK((row.windowsArm64->formCount >= 1 && row.windowsArm64->formCount <= 3));
            for (auto const& form: std::span { row.windowsArm64->forms }.first(row.windowsArm64->formCount))
            {
                CHECK((form.bytes >= 1 && form.bytes <= 4));
                auto const width = 8U * form.bytes;
                auto const fields = (((uint64_t { 1 } << form.sizeBits) - 1) << form.sizeShift)
                                    | (((uint64_t { 1 } << form.registerBits) - 1) << form.registerShift);
                CHECK(fields < (uint64_t { 1 } << width));
                CHECK((fields & form.pattern) == 0);
                CHECK(form.pattern < (uint64_t { 1 } << width));
                CHECK(form.scale >= 1);
            }
        }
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
    // Windows carries a table, on both architectures.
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
        { OperatingSystemAbi::Windows, Architecture::Arm64, UnwindTableFormat::Windows },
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
    CHECK(isoline::platform::functionTableEntryCount(region, registered, isoline::platform::X64FunctionEntry)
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
        return isoline::platform::functionTableEntryCount(region, table, isoline::platform::X64FunctionEntry);
    };
    put(0x18, 0x10 + 24);
    CHECK(count() == 2U);
    put(0x18, 0x10 + 20); // not on an entry boundary
    CHECK_FALSE(count().has_value());
    put(0x18, 0x10 + 4); // inside the first entry
    CHECK_FALSE(count().has_value());
    put(0x18, 0x10 + 0x30); // past the table
    CHECK_FALSE(count().has_value());
    put(0x18,
        0); // 16 before the table: its bytes less the table's wrap to 2^64 − 16, a whole number of entries
    CHECK_FALSE(count().has_value());
    CHECK_FALSE(isoline::platform::functionTableEntryCount(
                    region, table.first(8), isoline::platform::X64FunctionEntry)
                    .has_value());
    // A table that begins before the code's base has no offset from it.
    auto const later = isoline::platform::Region { .base = code.data() + 0x20, .bytes = 0x20 };
    CHECK_FALSE(isoline::platform::functionTableEntryCount(later, table, isoline::platform::X64FunctionEntry)
                    .has_value());
}

namespace
{

/// One arm64 frame of @p records at offset 0x40, @p functionBytes long, its prologue ending at the last
/// record, signed as @p signing says.
[[nodiscard]] std::vector<std::byte> arm64TableOf(std::span<UnwindRecord const> records,
                                                  uint32_t functionBytes = 0x110,
                                                  ReturnAddressSigning signing = ReturnAddressSigning::None)
{
    auto const frame =
        FrameDescription { .functionOffset = 0x40,
                           .functionBytes = functionBytes,
                           .prologueBytes = records.empty() ? 0U : records.back().prologueOffset,
                           .firstRecord = 0,
                           .recordCount = static_cast<uint32_t>(records.size()),
                           .signing = signing };
    return encodeWindowsUnwindInfo(Architecture::Arm64, std::span { &frame, 1 }, records, 0x200);
}

/// The .xdata record of a one-frame arm64 table: what follows its one 8-byte entry.
[[nodiscard]] std::vector<std::byte> xdataOf(std::span<std::byte const> table)
{
    return { table.begin() + isoline::platform::Arm64FunctionEntry.bytes, table.end() };
}

/// The unwind codes of a one-frame arm64 table's .xdata record, without its header.
[[nodiscard]] std::vector<std::byte> arm64CodesOf(std::span<std::byte const> table)
{
    auto const xdata = xdataOf(table);
    return { xdata.begin() + 4, xdata.end() };
}

/// An arm64 record of @p operation at @p prologueOffset.
[[nodiscard]] UnwindRecord arm64Record(uint8_t prologueOffset,
                                       UnwindOperation operation,
                                       uint8_t registerNumber,
                                       uint32_t size)
{
    return UnwindRecord { .function = 0,
                          .prologueOffset = prologueOffset,
                          .operation = operation,
                          .registerNumber = registerNumber,
                          .size = size };
}

constexpr auto X19 = uint8_t { 19 };
constexpr auto X29 = uint8_t { 29 };
constexpr auto D8 = uint8_t { 8 };

/// "ARM64 exception handling", "Unwinding partial prologs and epilogs":
///   0000 stp x29,lr,[sp,#-256]!   save_fplr_x 256
///   0004 stp d8,d9,[sp,#224]      save_fregp 0, 224
///   0008 stp x19,x20,[sp,#240]    save_regp 0, 240
///   000c mov x29,sp               set_fp
[[nodiscard]] std::vector<UnwindRecord> documentedPrologue()
{
    return { arm64Record(4, UnwindOperation::SaveFramePointerPair, X29, 256),
             arm64Record(8, UnwindOperation::SaveFloatPair, D8, 224),
             arm64Record(12, UnwindOperation::SaveRegisterPair, X19, 240),
             arm64Record(16, UnwindOperation::SetFramePointer, X29, 0) };
}

} // namespace

TEST_CASE("WindowsUnwind.arm64KnownBytes")
{
    // The document's own example: its codes, in reverse prologue order, are set_fp, save_regp 0,240,
    // save_fregp 0,224, save_fplr_x 256, end:
    //   set_fp       11100001                          e1
    //   save_regp    110010 0000 011110 (Z = 240 / 8)  c8 1e
    //   save_fregp   1101100 000 011100 (Z = 224 / 8)  d8 1c
    //   save_fplr_x  10 011111 (Z = 256 / 8 − 1)       9f
    //   end          11100100                          e4
    // padded with a nop to two code words. Header: Function Length 0x110 / 4 = 0x44, Vers 0, X 0, E 0,
    // Epilog Count 0, Code Words 2.
    auto const table = arm64TableOf(documentedPrologue());
    // The 8-byte .pdata entry: BeginAddress, then the .xdata RVA (Flag 0), right after the entry.
    CHECK(wordAt(table, 0) == 0x40);
    CHECK(wordAt(table, 4) == 0x200 + 8);
    CHECK(xdataOf(table)
          == bytesOf({ 0x44, 0x00, 0x00, 0x10, 0xe1, 0xc8, 0x1e, 0xd8, 0x1c, 0x9f, 0xe4, 0xe3 }));
    CHECK(wordAt(xdataOf(table), 0) == (0x44U | (2U << 27)));
    // The document's Example 2 (`stp x19,x20,[sp,#-0x10]!` aside, which a record cannot name): save_fplr_x
    // 0x90 is 0x91, after its set_fp e1.
    auto const example2 = std::vector { arm64Record(4, UnwindOperation::SaveFramePointerPair, X29, 0x90),
                                        arm64Record(8, UnwindOperation::SetFramePointer, X29, 0) };
    CHECK(arm64CodesOf(arm64TableOf(example2)) == bytesOf({ 0xe1, 0x91, 0xe4, 0xe3 }));
    // The registration's count reads it back from the 8-byte layout: the first .xdata follows the entry.
    auto code = std::vector<std::byte>(0x200);
    code.insert(code.end(), table.begin(), table.end());
    auto const region = isoline::platform::Region { .base = code.data(), .bytes = code.size() };
    CHECK(isoline::platform::functionTableEntryCount(region,
                                                     std::span<std::byte const> { code }.subspan(0x200),
                                                     isoline::platform::Arm64FunctionEntry)
          == 1U);
}

TEST_CASE("WindowsUnwind.arm64SignedFrameEmitsPacSignLr")
{
    // paciasp is the prologue's first instruction, so its pac_sign_lr is the last code before end: the codes
    // run in reverse prologue order, and an unwinder from the body strips the return address last, after
    // reloading it.
    auto records = std::vector { arm64Record(4, UnwindOperation::SignReturnAddress, 0, 0) };
    for (auto const& record: documentedPrologue())
        records.push_back(arm64Record(static_cast<uint8_t>(record.prologueOffset + 4),
                                      record.operation,
                                      record.registerNumber,
                                      record.size));
    // Either key: the unwinder strips the reloaded lr with xpaclri, which removes a code of either, so the
    // table does not name the key (Windows signs with key B, pacibsp).
    auto const signing = GENERATE(ReturnAddressSigning::KeyASpModifier, ReturnAddressSigning::KeyBSpModifier);
    CAPTURE(isoline::compiler::returnAddressSigningRow(signing).name);
    auto const codes = arm64CodesOf(arm64TableOf(records, 0x110, signing));
    CHECK(codes == bytesOf({ 0xe1, 0xc8, 0x1e, 0xd8, 0x1c, 0x9f, 0xfc, 0xe4 }));
}

TEST_CASE("WindowsUnwind.arm64OversizedFrameSplitsIntoFragments")
{
    // An .xdata header's Function Length holds 2^18 − 1 instructions: a longer frame takes one entry per
    // fragment ("Function fragments"). The first holds the prologue's codes; each later one, entered with the
    // frame built, end_c and the same codes as a phantom prologue (no nops: they describe nothing).
    constexpr auto MaximumFragmentBytes = ((uint32_t { 1 } << 18) - 1) * 4;
    auto records = std::vector { arm64Record(4, UnwindOperation::SignReturnAddress, 0, 0) };
    records.push_back(arm64Record(8, UnwindOperation::SaveFramePointerPair, X29, 32));
    records.push_back(arm64Record(16, UnwindOperation::SetFramePointer, X29, 0)); // a nop at 12
    auto const functionBytes = (2 * MaximumFragmentBytes) + 0x20;
    auto const table = arm64TableOf(records, functionBytes, ReturnAddressSigning::KeyBSpModifier);
    // Three 8-byte entries, then three .xdata records of a header and two code words each.
    REQUIRE(table.size() == (3 * 8) + (3 * 12));
    auto const xdataAt = [&](std::size_t index) {
        auto const at = table.begin() + 24 + static_cast<std::ptrdiff_t>(12 * index);
        return std::vector<std::byte>(at, at + 12);
    };
    auto const lengths = std::array { MaximumFragmentBytes, MaximumFragmentBytes, uint32_t { 0x20 } };
    for (auto const index: { std::size_t { 0 }, std::size_t { 1 }, std::size_t { 2 } })
    {
        CAPTURE(index);
        CHECK(wordAt(table, 8 * index) == 0x40 + (index * MaximumFragmentBytes));
        CHECK(wordAt(table, (8 * index) + 4) == 0x200 + 24 + (12 * index));
        CHECK(wordAt(xdataAt(index), 0) == ((lengths.at(index) / 4) | (2U << 27)));
    }
    // set_fp e1, the nop at 12 e3, save_fplr_x 32 (Z = 3) 83, pac_sign_lr fc, end e4.
    auto const codesAt = [&](std::size_t index) {
        auto const xdata = xdataAt(index);
        return std::vector<std::byte>(xdata.begin() + 4, xdata.end());
    };
    CHECK(codesAt(0) == bytesOf({ 0xe1, 0xe3, 0x83, 0xfc, 0xe4, 0xe3, 0xe3, 0xe3 }));
    CHECK(codesAt(1) == bytesOf({ 0xe5, 0xe1, 0x83, 0xfc, 0xe4, 0xe3, 0xe3, 0xe3 }));
    CHECK(codesAt(2) == codesAt(1));
}

TEST_CASE("WindowsUnwind.arm64LargeFrameForms")
{
    // alloc_s holds up to 31 × 16 = 496 bytes (000xxxxx), alloc_m up to 2047 × 16 = 32752 (11000xxx'x·8),
    // alloc_l up to 2^24 × 16 − 16 (11100000'x·24); each size the narrowest form holds.
    struct Row
    {
        uint32_t size;
        std::vector<std::byte> code;
    };
    auto const rows = std::vector<Row> {
        { 16, bytesOf({ 0x01 }) },
        { 496, bytesOf({ 0x1f }) },
        { 512, bytesOf({ 0xc0, 0x20 }) },
        { 32752, bytesOf({ 0xc7, 0xff }) },
        { 32768, bytesOf({ 0xe0, 0x00, 0x08, 0x00 }) },
        { 0x10000, bytesOf({ 0xe0, 0x00, 0x10, 0x00 }) },
        { (uint32_t { 1 } << 28) - 16, bytesOf({ 0xe0, 0xff, 0xff, 0xff }) },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.size);
        auto const records = std::vector { arm64Record(4, UnwindOperation::AllocateStack, 31, row.size) };
        auto expected = row.code;
        expected.push_back(std::byte { 0xe4 });
        while (expected.size() % 4 != 0)
            expected.push_back(std::byte { 0xe3 });
        CHECK(arm64CodesOf(arm64TableOf(records)) == expected);
    }
    // add_fp: a frame pointer above the stack pointer, x29 = sp + 8·x.
    CHECK(arm64CodesOf(
              arm64TableOf(std::vector { arm64Record(4, UnwindOperation::SetFramePointer, X29, 0x40) }))
          == bytesOf({ 0xe2, 0x08, 0xe4, 0xe3 }));
}

TEST_CASE("WindowsUnwind.arm64FormFitsOnlyItsFields")
{
    // A record fits a form only where its size is a whole number of the form's scale, at least its bias and
    // within its field, and its register lies in the form's field; encoding falls through to the next form
    // (or refuses the record) on none.
    auto const formOf = [](UnwindOperation operation, std::size_t index) -> Arm64UnwindForm const& {
        return unwindOperationRow(operation).windowsArm64->forms.at(index);
    };
    struct Row
    {
        std::string_view what;
        UnwindOperation operation;
        std::size_t form;
        uint8_t registerNumber;
        uint32_t size;
        std::optional<uint32_t> code;
    };
    auto const rows = std::to_array<Row>({
        { "save_regp x21, 16", UnwindOperation::SaveRegisterPair, 0, 21, 16, 0xc882 },
        { "alloc_s 496", UnwindOperation::AllocateStack, 0, 31, 496, 0x1f },
        { "alloc_s: not a whole number of slots", UnwindOperation::AllocateStack, 0, 31, 24, std::nullopt },
        { "alloc_s: past its five bits", UnwindOperation::AllocateStack, 0, 31, 512, std::nullopt },
        { "save_fplr_x: below its bias", UnwindOperation::SaveFramePointerPair, 0, X29, 0, std::nullopt },
        { "save_regp: a register below x19", UnwindOperation::SaveRegisterPair, 0, 18, 16, std::nullopt },
        { "save_regp: a register past its four bits",
          UnwindOperation::SaveRegisterPair,
          0,
          35,
          16,
          std::nullopt },
        { "set_fp: only x29", UnwindOperation::SetFramePointer, 0, 30, 0, std::nullopt },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        CHECK(arm64UnwindCodeOf(formOf(row.operation, row.form),
                                arm64Record(4, row.operation, row.registerNumber, row.size))
              == row.code);
    }
}

TEST_CASE("WindowsUnwind.arm64PrologueShapes")
{
    // An instruction no record names is a nop, so that each code still maps one instruction: a register
    // move between the frame record and the saves.
    auto const gap = std::vector { arm64Record(4, UnwindOperation::SaveFramePointerPair, X29, 32),
                                   arm64Record(12, UnwindOperation::SaveRegisterPair, X19, 16) };
    CHECK(arm64CodesOf(arm64TableOf(gap)) == bytesOf({ 0xc8, 0x02, 0xe3, 0x83, 0xe4, 0xe3, 0xe3, 0xe3 }));
    // A range entered with its frame already built: a phantom prologue after end_c, so that its first
    // instruction unwinds the whole frame.
    auto const built = std::vector { arm64Record(0, UnwindOperation::SaveFramePointerPair, X29, 16),
                                     arm64Record(0, UnwindOperation::SetFramePointer, X29, 0) };
    CHECK(arm64CodesOf(arm64TableOf(built)) == bytesOf({ 0xe5, 0xe1, 0x81, 0xe4 }));
    // More than 31 code words: the header's field is 0, and the extension word counts them.
    auto many = std::vector<UnwindRecord> {};
    for (auto const index: std::views::iota(1, 41))
        many.push_back(
            arm64Record(static_cast<uint8_t>(4 * index), UnwindOperation::SaveRegisterPair, X19, 16));
    auto const xdata = xdataOf(arm64TableOf(many));
    // 40 two-byte codes and end: 81 bytes, 21 words.
    CHECK(wordAt(xdata, 0) == ((0x110U / 4) | (21U << 27)));
    auto longFunction = std::vector<UnwindRecord> {};
    for (auto const index: std::views::iota(1, 64))
        longFunction.push_back(
            arm64Record(static_cast<uint8_t>(4 * index), UnwindOperation::SaveRegisterPair, X19, 16));
    auto const extended = xdataOf(arm64TableOf(longFunction, 0x200));
    // 63 two-byte codes and end: 127 bytes, 32 words.
    CHECK(wordAt(extended, 0) == 0x200U / 4);
    CHECK(wordAt(extended, 4) == (32U << 16));
    CHECK(extended.size() == 8 + (32 * 4));
}

TEST_CASE("Contract.WindowsUnwind.arm64PairOffsetPastItsForm", "[.contract]")
{
    // Refused: a pair offset past save_regp's 504.
    auto const records =
        std::vector<UnwindRecord> { arm64Record(4, UnwindOperation::SaveRegisterPair, X19, 512) };
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = arm64TableOf(records, 0x110);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.WindowsUnwind.arm64RegisterBelowItsBase", "[.contract]")
{
    // Refused: a pair below x19, which save_regp cannot name.
    auto const records =
        std::vector<UnwindRecord> { arm64Record(4, UnwindOperation::SaveRegisterPair, 18, 16) };
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = arm64TableOf(records, 0x110);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.WindowsUnwind.arm64AllocationInWholeSlots", "[.contract]")
{
    // Refused: an allocation not a multiple of 16.
    auto const records = std::vector<UnwindRecord> { arm64Record(4, UnwindOperation::AllocateStack, 31, 24) };
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = arm64TableOf(records, 0x110);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.WindowsUnwind.arm64LengthInWholeInstructions", "[.contract]")
{
    // Refused: a frame whose length is not whole instructions.
    auto const records = std::vector<UnwindRecord> { arm64Record(4, UnwindOperation::AllocateStack, 31, 16) };
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = arm64TableOf(records, 0x112);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.WindowsUnwind.arm64OperationHasItsCode", "[.contract]")
{
    // Refused: an x86-64 operation, which has no arm64 code.
    auto const records = std::vector<UnwindRecord> { arm64Record(4, UnwindOperation::PushNonvolatile, 3, 0) };
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = arm64TableOf(records, 0x110);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.WindowsUnwind.signedFrameWithoutItsSigningRecord", "[.contract]")
{
    // Refused: a frame that says it signs, but whose records never name the signing instruction.
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = arm64TableOf(documentedPrologue(), 0x110, ReturnAddressSigning::KeyBSpModifier);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.WindowsUnwind.signingRecordInAnUnsignedFrame", "[.contract]")
{
    // Refused: a signing instruction in a frame that says it does not sign, and so names no key.
    auto const records = std::vector { arm64Record(4, UnwindOperation::SignReturnAddress, 0, 0),
                                       arm64Record(8, UnwindOperation::SaveFramePointerPair, X29, 32) };
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = arm64TableOf(records, 0x110, ReturnAddressSigning::None);
    FAIL("SURVIVED");
}
