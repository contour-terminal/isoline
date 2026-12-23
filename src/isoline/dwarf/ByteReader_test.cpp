// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <limits>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>

using namespace isoline::dwarf;
using isoline::dwarf::testing::Bytes;

namespace
{

/// A failure in .debug_info.
[[nodiscard]] std::unexpected<Error> failed(ErrorCode code, uint64_t offset)
{
    return std::unexpected { Error { .code = code, .section = SectionId::Info, .offset = offset } };
}

/// What @p read gives for @p bytes behind one byte that is not read.
template <typename Read>
[[nodiscard]] auto readOnce(Bytes const& bytes, Read read)
{
    auto const all = Bytes {}.u8(0xaa).append(bytes);
    auto counters = ReadCounters {};
    auto reader = ByteReader { all.view(), SectionId::Info, counters, 1 };
    auto const result = read(reader);
    // A failure consumes nothing; what is consumed is counted.
    if (result.has_value())
        CHECK(reader.offset() == 1 + counters[SectionId::Info]);
    else
        CHECK(reader.offset() == 1);
    return result;
}

[[nodiscard]] Expected<uint64_t> ulebOf(std::initializer_list<uint8_t> bytes)
{
    return readOnce(Bytes {}.raw(bytes), [](ByteReader& reader) { return reader.readUleb(); });
}

[[nodiscard]] Expected<int64_t> slebOf(std::initializer_list<uint8_t> bytes)
{
    return readOnce(Bytes {}.raw(bytes), [](ByteReader& reader) { return reader.readSleb(); });
}

} // namespace

TEST_CASE("DwarfByteReader.words", "[dwarf]")
{
    auto const bytes =
        Bytes {}.u8(0xfe).u16(0xfedc).u32(0xfedc'ba98).u64(0xfedc'ba98'7654'3210).word(0x123456, 3);
    auto counters = ReadCounters {};
    auto reader = ByteReader { bytes.view(), SectionId::Info, counters };
    CHECK(reader.section() == SectionId::Info);
    CHECK(reader.readU8() == 0xfe);
    CHECK(reader.readU16() == 0xfedc);
    CHECK(reader.readU32() == 0xfedc'ba98);
    CHECK(reader.readU64() == 0xfedc'ba98'7654'3210);
    CHECK(reader.readWord(3) == 0x123456);
    CHECK(reader.atEnd());
    CHECK(reader.readU8() == failed(ErrorCode::Truncated, 18));
    CHECK(counters[SectionId::Info] == 18);
    CHECK(counters[SectionId::Line] == 0);
}

TEST_CASE("DwarfByteReader.wordsThatEndTooEarly", "[dwarf]")
{
    auto const seven = Bytes {}.word(0, 7);
    CHECK(readOnce(seven, [](ByteReader& reader) { return reader.readU64(); })
          == failed(ErrorCode::Truncated, 1));
    CHECK(readOnce(seven, [](ByteReader& reader) { return reader.readWord(8); })
          == failed(ErrorCode::Truncated, 1));
    CHECK(readOnce(Bytes {}.u8(0), [](ByteReader& reader) { return reader.readU16(); })
          == failed(ErrorCode::Truncated, 1));
    CHECK(readOnce(Bytes {}.u16(0), [](ByteReader& reader) { return reader.readU32(); })
          == failed(ErrorCode::Truncated, 1));
}

TEST_CASE("DwarfByteReader.wordsOfNoSize", "[dwarf]")
{
    auto const bytes = Bytes {}.u64(0).u64(0);
    CHECK(readOnce(bytes, [](ByteReader& reader) { return reader.readWord(0); })
          == failed(ErrorCode::BadForm, 1));
    CHECK(readOnce(bytes, [](ByteReader& reader) { return reader.readWord(9); })
          == failed(ErrorCode::BadForm, 1));
}

TEST_CASE("DwarfByteReader.unsignedLeb128", "[dwarf]")
{
    CHECK(ulebOf({ 0x00 }) == 0U);
    CHECK(ulebOf({ 0x7f }) == 127U);
    CHECK(ulebOf({ 0x80, 0x01 }) == 128U);
    CHECK(ulebOf({ 0xe5, 0x8e, 0x26 }) == 624'485U);
    // Every length: the highest bit that each allows.
    for (auto const length: std::views::iota(1U, 10U))
    {
        auto const value = uint64_t { 1 } << ((7U * length) - 1);
        CAPTURE(length);
        auto const bytes = Bytes {}.uleb(value);
        REQUIRE(bytes.size() == length);
        CHECK(readOnce(bytes, [](ByteReader& reader) { return reader.readUleb(); }) == value);
    }
    CHECK(ulebOf({ 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01 })
          == std::numeric_limits<uint64_t>::max());
    // Linkers pad numbers they fill in later.
    CHECK(ulebOf({ 0x85, 0x80, 0x80, 0x80, 0x00 }) == 5U);
    CHECK(ulebOf({ 0x85, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00 }) == 5U);
}

TEST_CASE("DwarfByteReader.unsignedLeb128Refused", "[dwarf]")
{
    CHECK(ulebOf({}) == failed(ErrorCode::Truncated, 1));
    CHECK(ulebOf({ 0x80 }) == failed(ErrorCode::Truncated, 1));
    CHECK(ulebOf({ 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff })
          == failed(ErrorCode::Truncated, 1));
    // Bit 64, and an eleventh byte.
    CHECK(ulebOf({ 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02 })
          == failed(ErrorCode::BadForm, 1));
    CHECK(ulebOf({ 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00 })
          == failed(ErrorCode::BadForm, 1));
}

TEST_CASE("DwarfByteReader.signedLeb128", "[dwarf]")
{
    CHECK(slebOf({ 0x00 }) == 0);
    CHECK(slebOf({ 0x3f }) == 63);
    CHECK(slebOf({ 0x40 }) == -64);
    CHECK(slebOf({ 0x7f }) == -1);
    CHECK(slebOf({ 0xc0, 0x00 }) == 64);
    CHECK(slebOf({ 0xc0, 0xbb, 0x78 }) == -123'456);
    // Every length: the least number that each allows, and the one below the greatest power of two.
    for (auto const length: std::views::iota(1U, 10U))
    {
        auto const least = -(int64_t { 1 } << ((7U * length) - 1));
        for (auto const value: { least, -(least + 1) })
        {
            CAPTURE(length, value);
            auto const bytes = Bytes {}.sleb(value);
            REQUIRE(bytes.size() == length);
            CHECK(readOnce(bytes, [](ByteReader& reader) { return reader.readSleb(); }) == value);
        }
    }
    CHECK(slebOf({ 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x7f })
          == std::numeric_limits<int64_t>::min());
    CHECK(slebOf({ 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 })
          == std::numeric_limits<int64_t>::max());
}

TEST_CASE("DwarfByteReader.signedLeb128Refused", "[dwarf]")
{
    CHECK(slebOf({}) == failed(ErrorCode::Truncated, 1));
    CHECK(slebOf({ 0xff, 0xff }) == failed(ErrorCode::Truncated, 1));
    CHECK(slebOf({ 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01 })
          == failed(ErrorCode::BadForm, 1));
    CHECK(slebOf({ 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f })
          == failed(ErrorCode::BadForm, 1));
}

TEST_CASE("DwarfByteReader.blocks", "[dwarf]")
{
    auto const bytes = Bytes {}.raw({ 1, 2, 3, 4, 5 });
    auto counters = ReadCounters {};
    auto reader = ByteReader { bytes.view(), SectionId::Info, counters };
    auto const block = reader.readBytes(2);
    REQUIRE(block.has_value());
    CHECK(block->data() == bytes.view().data());
    CHECK(block->size() == 2);
    CHECK(reader.skip(1).has_value());
    CHECK(reader.readBytes(0).has_value());
    CHECK(reader.remaining() == 2);
    // The offset and the count together pass 2^64.
    CHECK_FALSE(reader.readBytes(std::numeric_limits<uint64_t>::max()).has_value());
    CHECK(reader.skip(std::numeric_limits<uint64_t>::max() - 1) == failed(ErrorCode::Truncated, 3));
    CHECK(reader.skip(3) == failed(ErrorCode::Truncated, 3));
    CHECK(reader.offset() == 3);
}

TEST_CASE("DwarfByteReader.strings", "[dwarf]")
{
    auto const bytes = Bytes {}.string("main").string("").raw({ 'x', 'y' });
    auto counters = ReadCounters {};
    auto reader = ByteReader { bytes.view(), SectionId::Info, counters };
    CHECK(reader.readString() == "main");
    CHECK(reader.readString() == "");
    CHECK(reader.offset() == 6);
    CHECK(reader.readString() == failed(ErrorCode::Truncated, 6));
    CHECK(reader.skip(2).has_value());
    CHECK(reader.readString() == failed(ErrorCode::Truncated, 8));
}

TEST_CASE("DwarfByteReader.stringsUpToALength", "[dwarf]")
{
    auto const read = [](std::string_view text, uint64_t longest) {
        return readOnce(Bytes {}.string(text).u8(1), [longest](ByteReader& reader) {
            return reader.readString(longest).transform([](auto view) { return std::string { view }; });
        });
    };
    CHECK(read("four", 4) == "four");
    CHECK(read("fives", 4) == failed(ErrorCode::LimitReached, 1));
    CHECK(read("", 0) == "");
    // Only as many bytes as the limit allows are looked at, though the string has no end at all.
    auto const endless = Bytes {}.raw({ 'a', 'b', 'c' });
    CHECK(readOnce(endless, [](ByteReader& reader) { return reader.readString(1); })
          == failed(ErrorCode::LimitReached, 1));
    CHECK(readOnce(endless, [](ByteReader& reader) { return reader.readString(3); })
          == failed(ErrorCode::Truncated, 1));
}

TEST_CASE("DwarfByteReader.initialLengths", "[dwarf]")
{
    auto const read = [](Bytes const& bytes) {
        return readOnce(bytes, [](ByteReader& reader) { return reader.readInitialLength(); });
    };
    CHECK(read(Bytes {}.u32(0)) == InitialLength { .bytes = 0, .format = OffsetFormat::Bits32 });
    CHECK(read(Bytes {}.u32(0xffff'ffef))
          == InitialLength { .bytes = 0xffff'ffef, .format = OffsetFormat::Bits32 });
    CHECK(read(Bytes {}.u32(0xffff'ffff).u64(0x1'0000'0002))
          == InitialLength { .bytes = 0x1'0000'0002, .format = OffsetFormat::Bits64 });
    CHECK(read(Bytes {}.u32(0xffff'fff0)) == failed(ErrorCode::BadForm, 1));
    CHECK(read(Bytes {}.u32(0xffff'fffe)) == failed(ErrorCode::BadForm, 1));
    CHECK(read(Bytes {}.u16(0)) == failed(ErrorCode::Truncated, 1));
    CHECK(read(Bytes {}.u32(0xffff'ffff).u32(0)) == failed(ErrorCode::Truncated, 1));
}

TEST_CASE("DwarfByteReader.aPartHasItsOwnEnd", "[dwarf]")
{
    auto const bytes = Bytes {}.raw({ 1, 2, 3, 4 });
    auto counters = ReadCounters {};
    auto reader = ByteReader { bytes.view(), SectionId::Info, counters, 1 };
    auto part = reader.take(2);
    REQUIRE(part.has_value());
    CHECK(reader.offset() == 3);
    // Stepping over the part reads nothing.
    CHECK(counters[SectionId::Info] == 0);
    CHECK(part->readU16() == 0x0302);
    CHECK(part->readU8() == failed(ErrorCode::Truncated, 3));
    CHECK(counters[SectionId::Info] == 2);
    CHECK_FALSE(reader.take(2).has_value());
    CHECK_FALSE(reader.take(std::numeric_limits<uint64_t>::max()).has_value());
    CHECK(reader.readU8() == 4);
}

TEST_CASE("DwarfByteReader.boundsOutsideTheSection", "[dwarf]")
{
    constexpr auto Far = std::numeric_limits<uint64_t>::max();
    auto const bytes = Bytes {}.raw({ 1, 2, 3 });
    auto counters = ReadCounters {};
    CHECK(ByteReader { bytes.view(), SectionId::Info, counters, Far }.atEnd());
    CHECK(ByteReader { bytes.view(), SectionId::Info, counters, Far }.offset() == 3);
    CHECK(ByteReader { bytes.view(), SectionId::Info, counters, 2, 1 }.atEnd());
    CHECK(ByteReader { bytes.view(), SectionId::Info, counters, 1, Far }.remaining() == 2);
    CHECK(ByteReader { {}, SectionId::Info, counters }.readString() == failed(ErrorCode::Truncated, 0));
}

TEST_CASE("DwarfByteReader.deadAddresses", "[dwarf]")
{
    CHECK(isDeadAddress(0xffff'ffff, 4));
    CHECK(isDeadAddress(0xffff'fffe, 4));
    CHECK_FALSE(isDeadAddress(0xffff'fffd, 4));
    CHECK_FALSE(isDeadAddress(0, 4));
    CHECK_FALSE(isDeadAddress(0xffff'ffff, 8));
    CHECK(isDeadAddress(0xffff'ffff'ffff'ffff, 8));
    CHECK(isDeadAddress(0xffff'ffff'ffff'fffe, 8));
    CHECK_FALSE(isDeadAddress(0xffff'ffff'ffff'fffd, 8));
}
