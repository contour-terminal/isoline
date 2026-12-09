// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/AtomicSupport.hpp>
#include <isoline/runtime/SharedBulk.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::runtime::AtomicWidth;
using isoline::runtime::HasSharedCopyKernel;
using isoline::runtime::hostSharedBulkTier;
using isoline::runtime::relaxedSharedCopy;
using isoline::runtime::relaxedSharedCopyWith;
using isoline::runtime::relaxedSharedFill;
using isoline::runtime::relaxedSharedFillWith;
using isoline::runtime::RelaxedSharedSteps;
using isoline::runtime::relaxedSharedWriteWith;
using isoline::runtime::SharedBulkRegisters;
using isoline::runtime::SharedBulkTier;
using isoline::runtime::sharedBulkTierFor;
using isoline::runtime::SharedBulkTierRow;
using isoline::runtime::sharedBulkTiers;
using isoline::runtime::sharedCopy;
using isoline::runtime::sharedCopyKernel;
using isoline::runtime::sharedFill;
using isoline::runtime::sharedFillKernel;
using isoline::runtime::sharedPlainLoad;
using isoline::runtime::sharedPlainStore;
using isoline::runtime::sharedVectorLoad;
using isoline::runtime::sharedVectorLoadWith;
using isoline::runtime::sharedVectorStore;
using isoline::runtime::sharedVectorStoreWith;
using isoline::runtime::sharedWrite;
using isoline::runtime::V128;
using isoline::runtime::v128FromBytes;

namespace
{

/// How many steps of each width an operation took, loads and stores apart, by log2 of the width.
struct StepCounts
{
    std::array<std::size_t, 4> loads {};  ///< Loads of 1, 2, 4 and 8 bytes.
    std::array<std::size_t, 4> stores {}; ///< Stores of 1, 2, 4 and 8 bytes.

    bool operator==(StepCounts const&) const = default;
};

/// A test double of the relaxed steps: counts each, by width, and takes it through RelaxedSharedSteps.
class CountingSteps
{
  public:
    explicit CountingSteps(StepCounts& counts): _counts { &counts } {}

    template <AtomicWidth T>
    [[nodiscard]] T load(std::byte const* address) const noexcept
    {
        ++_counts->loads.at(std::countr_zero(sizeof(T)));
        return RelaxedSharedSteps {}.load<T>(address);
    }

    template <AtomicWidth T>
    void store(std::byte* address, std::type_identity_t<T> value) const noexcept
    {
        ++_counts->stores.at(std::countr_zero(sizeof(T)));
        RelaxedSharedSteps {}.store<T>(address, value);
    }

  private:
    StepCounts* _counts;
};

/// A buffer of shared bytes, 8-aligned at its start, filled with a pattern no copy can produce by accident.
struct Buffer
{
    alignas(8) std::array<std::byte, 640> bytes {};

    Buffer()
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
            bytes[index] = static_cast<std::byte>(((index * 37U) + 11U) & 0xFFU);
    }
};

/// The counts of @p count steps of @p bytes bytes each, loaded and stored.
StepCounts movedIn(std::size_t bytes, std::size_t count)
{
    auto counts = StepCounts {};
    counts.loads.at(std::countr_zero(bytes)) = count;
    counts.stores.at(std::countr_zero(bytes)) = count;
    return counts;
}

/// The counts of @p count stores of @p bytes bytes each.
StepCounts storedIn(std::size_t bytes, std::size_t count)
{
    auto counts = StepCounts {};
    counts.stores.at(std::countr_zero(bytes)) = count;
    return counts;
}

/// A test double of the relaxed steps of a host whose byte order is not this host's: an access of more than
/// one byte reads and writes its bytes in the other order, as such a host's aligned load and store see the
/// little-endian bytes of linear memory. With it, the primitives' path for the other byte order runs on every
/// host (big-endian on a little-endian one, and the converse on s390x).
struct OtherHostOrderSteps
{
    template <AtomicWidth T>
    [[nodiscard]] T load(std::byte const* address) const noexcept
    {
        return std::byteswap(RelaxedSharedSteps {}.load<T>(address));
    }

    template <AtomicWidth T>
    void store(std::byte* address, std::type_identity_t<T> value) const noexcept
    {
        RelaxedSharedSteps {}.store<T>(address, std::byteswap(value));
    }
};

/// The other byte order than this host's.
constexpr auto OtherHostOrder =
    std::endian::native == std::endian::little ? std::endian::big : std::endian::little;

/// The little-endian value of the @p T at @p address, composed byte by byte.
template <AtomicWidth T>
T littleEndianAt(std::byte const* address) noexcept
{
    auto value = T {};
    for (auto const index: std::views::iota(std::size_t { 0 }, sizeof(T)))
        value |= static_cast<T>(T { std::to_integer<uint8_t>(address[index]) } << (8U * index));
    return value;
}

} // namespace

TEST_CASE("SharedBulk.copyOverlapsBothDirections", "[atomics]")
{
    // An overlapping copy reads every byte before it overwrites it, whichever way the destination lies, as
    // memmove does: word-wise (both 8-aligned) and byte-wise, in relaxed steps and through the kernel.
    for (auto const& [destination, source]: { std::pair { 8, 0 },
                                              std::pair { 0, 8 },
                                              std::pair { 3, 0 },
                                              std::pair { 0, 3 },
                                              std::pair { 64, 1 },
                                              std::pair { 1, 64 } })
        for (auto const bytes: { 0, 1, 7, 8, 9, 63, 100 })
        {
            INFO(std::format("destination {}, source {}, {} bytes", destination, source, bytes));
            auto expected = Buffer {};
            std::memmove(expected.bytes.data() + destination, expected.bytes.data() + source, bytes);
            auto relaxed = Buffer {};
            relaxedSharedCopy(relaxed.bytes.data() + destination, relaxed.bytes.data() + source, bytes);
            CHECK(relaxed.bytes == expected.bytes);
            auto copied = Buffer {};
            sharedCopy(copied.bytes.data() + destination, copied.bytes.data() + source, bytes);
            CHECK(copied.bytes == expected.bytes);
        }
}

TEST_CASE("SharedBulk.copyIsByteWiseUnlessBothAligned", "[atomics]")
{
    // Word steps only where the destination and the source are both 8-aligned; any other of the four
    // combinations copies byte by byte, never realigning one side against the other. Both directions alike.
    constexpr auto Bytes = std::size_t { 35 };
    for (auto const& [destinationOffset, sourceOffset, words]: { std::tuple { 256, 0, true },
                                                                 std::tuple { 257, 0, false },
                                                                 std::tuple { 256, 1, false },
                                                                 std::tuple { 257, 1, false },
                                                                 std::tuple { 0, 256, true },
                                                                 std::tuple { 1, 257, false } })
    {
        INFO(std::format("destination {}, source {}", destinationOffset, sourceOffset));
        auto buffer = Buffer {};
        auto counts = StepCounts {};
        relaxedSharedCopyWith(CountingSteps { counts },
                              buffer.bytes.data() + destinationOffset,
                              buffer.bytes.data() + sourceOffset,
                              Bytes);
        auto expected = words ? movedIn(8, Bytes / 8) : movedIn(1, Bytes);
        if (words)
        {
            expected.loads[0] = Bytes % 8;
            expected.stores[0] = Bytes % 8;
        }
        CHECK(counts == expected);
    }
}

TEST_CASE("SharedBulk.fillAndWriteSplitByTheDestination", "[atomics]")
{
    // memory.fill and a write of private bytes (a data segment, a host's buffer) step word-wise where the
    // destination is 8-aligned, whatever the source's alignment, and byte-wise otherwise; the bytes are
    // exact.
    auto const source = std::to_array<std::byte>({ std::byte { 1 },
                                                   std::byte { 2 },
                                                   std::byte { 3 },
                                                   std::byte { 4 },
                                                   std::byte { 5 },
                                                   std::byte { 6 },
                                                   std::byte { 7 },
                                                   std::byte { 8 },
                                                   std::byte { 9 },
                                                   std::byte { 10 } });
    for (auto const& [offset, aligned]:
         { std::pair { 16, true }, std::pair { 17, false }, std::pair { 20, false } })
    {
        INFO(std::format("destination {}", offset));
        auto filled = Buffer {};
        auto counts = StepCounts {};
        relaxedSharedFillWith(CountingSteps { counts }, filled.bytes.data() + offset, 0xAB, 19);
        auto expected = aligned ? storedIn(8, 2) : storedIn(1, 19);
        if (aligned)
            expected.stores[0] = 3;
        CHECK(counts == expected);
        CHECK(std::ranges::all_of(std::span { filled.bytes }.subspan(offset, 19),
                                  [](std::byte value) { return value == std::byte { 0xAB }; }));
        CHECK(filled.bytes[offset + 19] == Buffer {}.bytes[offset + 19]);

        auto written = Buffer {};
        counts = StepCounts {};
        relaxedSharedWriteWith(
            CountingSteps { counts }, written.bytes.data() + offset, std::span { source }.subspan(1));
        expected = aligned ? storedIn(8, 1) : storedIn(1, 9);
        if (aligned)
            expected.stores[0] = 1;
        CHECK(counts == expected);
        CHECK(std::ranges::equal(std::span { written.bytes }.subspan(offset, 9),
                                 std::span { source }.subspan(1)));
    }
    auto filled = Buffer {};
    sharedFill(filled.bytes.data() + 3, 0x5C, 30);
    CHECK(std::ranges::all_of(std::span { filled.bytes }.subspan(3, 30),
                              [](std::byte value) { return value == std::byte { 0x5C }; }));
    auto written = Buffer {};
    sharedWrite(written.bytes.data() + 8, source);
    CHECK(std::ranges::equal(std::span { written.bytes }.subspan(8, source.size()), source));
}

TEST_CASE("SharedBulk.unalignedPlainLoadIsByteWise", "[atomics]")
{
    // A plain access to shared bytes is one relaxed access where it is aligned to its width, and one per byte
    // otherwise, composed little-endian; a store likewise.
    auto const check = [&]<AtomicWidth T>(std::type_identity<T>) {
        for (auto const offset: { std::size_t { 0 }, std::size_t { 1 }, sizeof(T) / 2, sizeof(T) + 1 })
        {
            if (offset % sizeof(T) == 0 && offset != 0)
                continue;
            INFO(std::format("{} bytes at offset {}", sizeof(T), offset));
            auto buffer = Buffer {};
            auto expected = T {};
            for (auto const index: std::views::iota(std::size_t { 0 }, sizeof(T)))
                expected |= static_cast<T>(T { std::to_integer<uint8_t>(buffer.bytes[offset + index]) }
                                           << (8U * index));
            auto counts = StepCounts {};
            auto const aligned = offset % sizeof(T) == 0;
            CHECK(sharedPlainLoad<T>(buffer.bytes.data() + offset, CountingSteps { counts }) == expected);
            auto expectedCounts = StepCounts {};
            expectedCounts.loads.at(aligned ? std::countr_zero(sizeof(T)) : 0) = aligned ? 1 : sizeof(T);
            CHECK(counts == expectedCounts);

            counts = StepCounts {};
            auto const value = static_cast<T>(0x8877'6655'4433'2211);
            sharedPlainStore<T>(buffer.bytes.data() + offset, value, CountingSteps { counts });
            CHECK(counts == (aligned ? storedIn(sizeof(T), 1) : storedIn(1, sizeof(T))));
            for (auto const index: std::views::iota(std::size_t { 0 }, sizeof(T)))
                CHECK(buffer.bytes[offset + index] == static_cast<std::byte>(value >> (8U * index)));
            CHECK(sharedPlainLoad<T>(buffer.bytes.data() + offset) == value);
        }
    };
    check(std::type_identity<uint8_t> {});
    check(std::type_identity<uint16_t> {});
    check(std::type_identity<uint32_t> {});
    check(std::type_identity<uint64_t> {});
}

TEST_CASE("SharedBulk.vectorAccessSplitsByAlignment", "[atomics]")
{
    // A v128 is two relaxed 8-byte accesses where it is 8-aligned, and sixteen byte accesses otherwise (a
    // 4-aligned one too: no 16-byte atomic exists, and 8-byte halves need 8-alignment). A lane access
    // (load_lane, store_lane, load_splat, the extending loads) takes its lane width's rule.
    for (auto const& [offset, halves]: { std::pair { 0, true },
                                         std::pair { 8, true },
                                         std::pair { 1, false },
                                         std::pair { 4, false },
                                         std::pair { 13, false } })
    {
        INFO(std::format("v128 at offset {}", offset));
        auto buffer = Buffer {};
        auto const bytes = std::span<std::byte const, 16> { buffer.bytes.data() + offset, 16 };
        auto counts = StepCounts {};
        CHECK(sharedVectorLoadWith(buffer.bytes.data() + offset, CountingSteps { counts })
              == v128FromBytes(bytes));
        CHECK(counts
              == (halves ? StepCounts { .loads = { 0, 0, 0, 2 }, .stores = {} }
                         : StepCounts { .loads = { 16, 0, 0, 0 }, .stores = {} }));
        CHECK(sharedVectorLoad(buffer.bytes.data() + offset) == v128FromBytes(bytes));

        auto const vector = V128 { .lanes = { 0x0706'0504'0302'0100, 0x0F0E'0D0C'0B0A'0908 } };
        counts = StepCounts {};
        sharedVectorStoreWith(buffer.bytes.data() + offset, vector, CountingSteps { counts });
        CHECK(counts == (halves ? storedIn(8, 2) : storedIn(1, 16)));
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
            CHECK(buffer.bytes[offset + index] == static_cast<std::byte>(index));
        auto other = Buffer {};
        sharedVectorStore(other.bytes.data() + offset, vector);
        CHECK(sharedVectorLoad(other.bytes.data() + offset) == vector);
    }
    // Each lane width at an address aligned to it, and at one that is not.
    auto const lane = [&]<AtomicWidth T>(std::type_identity<T>) {
        // A byte is aligned at every address, so its lane takes the aligned offset only.
        auto const offsetCount = std::min(sizeof(T), std::size_t { 2 });
        for (auto const offset: std::views::iota(sizeof(T), sizeof(T) + offsetCount))
        {
            INFO(std::format("lane of {} bytes at offset {}", sizeof(T), offset));
            auto buffer = Buffer {};
            auto counts = StepCounts {};
            static_cast<void>(sharedPlainLoad<T>(buffer.bytes.data() + offset, CountingSteps { counts }));
            auto expected = StepCounts {};
            if (offset % sizeof(T) == 0)
                expected.loads.at(std::countr_zero(sizeof(T))) = 1;
            else
                expected.loads[0] = sizeof(T);
            CHECK(counts == expected);
        }
    };
    lane(std::type_identity<uint8_t> {});
    lane(std::type_identity<uint16_t> {});
    lane(std::type_identity<uint32_t> {});
    lane(std::type_identity<uint64_t> {});
}

TEST_CASE("SharedBulk.plainAndVectorAccessAreLittleEndianOnEveryHost", "[atomics]")
{
    // A plain access and a v128 read and write linear memory's little-endian bytes on a host of either byte
    // order: the host's own through RelaxedSharedSteps, the other simulated through OtherHostOrderSteps, at
    // aligned addresses (one access, swapped by the primitive) and unaligned ones (composed byte by byte).
    auto const plain = [&]<AtomicWidth T>(std::type_identity<T>) {
        for (auto const offset: { std::size_t { 0 }, sizeof(T), std::size_t { 1 }, sizeof(T) + 1 })
        {
            INFO(std::format("{} bytes at offset {}", sizeof(T), offset));
            auto buffer = Buffer {};
            auto* const address = buffer.bytes.data() + offset;
            auto const expected = littleEndianAt<T>(address);
            CHECK(sharedPlainLoad<T, OtherHostOrder>(address, OtherHostOrderSteps {}) == expected);
            CHECK(sharedPlainLoad<T, std::endian::native>(address, RelaxedSharedSteps {}) == expected);

            auto const value = static_cast<T>(0x8877'6655'4433'2211);
            sharedPlainStore<T, OtherHostOrder>(address, value, OtherHostOrderSteps {});
            CHECK(littleEndianAt<T>(address) == value);
            sharedPlainStore<T, std::endian::native>(address, static_cast<T>(~value), RelaxedSharedSteps {});
            CHECK(littleEndianAt<T>(address) == static_cast<T>(~value));
        }
    };
    plain(std::type_identity<uint8_t> {});
    plain(std::type_identity<uint16_t> {});
    plain(std::type_identity<uint32_t> {});
    plain(std::type_identity<uint64_t> {});

    for (auto const offset: { 0, 8, 1, 13 })
    {
        INFO(std::format("v128 at offset {}", offset));
        auto buffer = Buffer {};
        auto* const address = buffer.bytes.data() + offset;
        auto const bytes = std::span<std::byte const, 16> { address, 16 };
        CHECK(sharedVectorLoadWith<OtherHostOrder>(address, OtherHostOrderSteps {}) == v128FromBytes(bytes));

        auto const vector = V128 { .lanes = { 0x0706'0504'0302'0100, 0x0F0E'0D0C'0B0A'0908 } };
        sharedVectorStoreWith<OtherHostOrder>(address, vector, OtherHostOrderSteps {});
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
            CHECK(address[index] == static_cast<std::byte>(index));
    }
}

namespace
{

/// A tier's name, as a skip and a failure name it.
[[nodiscard]] std::string_view nameOf(SharedBulkTier tier) noexcept
{
    switch (tier)
    {
        case SharedBulkTier::Baseline: return "Baseline";
        case SharedBulkTier::Wide: return "Wide";
        case SharedBulkTier::Evex256: return "Evex256";
        case SharedBulkTier::Evex512: return "Evex512";
    }
    return "?";
}

/// The names of @p features, comma separated.
[[nodiscard]] std::string namesOf(CpuFeatures features)
{
    auto names = std::string {};
    for (auto const& row: isoline::compiler::machine::CpuFeatureTable)
        if (features.contains(row.feature))
            names += std::format("{}{}", names.empty() ? "" : ", ", row.name);
    return names;
}

/// Bytes no copy can produce by accident: each a function of its index.
[[nodiscard]] std::vector<std::byte> patterned(std::size_t size)
{
    auto bytes = std::vector<std::byte>(size);
    for (auto const index: std::views::iota(std::size_t { 0 }, size))
        bytes[index] = static_cast<std::byte>(((index * 37U) + (index >> 8U) + 11U) & 0xFFU);
    return bytes;
}

/// Skips the running case, saying why, unless this build's kernels have a row of @p tier and the host has
/// every feature it needs.
void skipUnlessHostRuns(SharedBulkTier tier)
{
    auto const tiers = sharedBulkTiers();
    auto const row = std::ranges::find(tiers, tier, &SharedBulkTierRow::tier);
    if (row == tiers.end())
        SKIP(std::format("this build's kernel has no {} tier ({})",
                         nameOf(tier),
                         HasSharedCopyKernel ? "another architecture's rows" : "relaxed C++ steps only"));
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    if (!host.containsAll(row->needs))
        SKIP(std::format(
            "this host lacks {} for the {} tier", namesOf(row->needs.without(host)), nameOf(tier)));
}

/// Runs @p tier's fill over the memset-equivalence table, or skips (skipUnlessHostRuns()). Each fill runs on
/// a patterned buffer and is checked, whole, against memset on another: every byte inside the range, and none
/// outside it, the value changing with each case.
/// - every length 0 to 600 at every destination alignment mod 64, the value running through every byte;
/// - page-sized lengths, the benchmark's 48 KiB and lengths of 64 KiB and more, at alignments 0 to 63 in
///   steps of 7, each with 0x00, 0xFF and a value of its own.
void checkTierMatchesMemset(SharedBulkTier tier)
{
    skipUnlessHostRuns(tier);
    auto cases = std::size_t { 0 };
    auto const small = patterned(1024);
    auto const large = patterned(140'000);
    auto const check = [&](std::vector<std::byte> const& original,
                           std::size_t destination,
                           uint8_t value,
                           std::size_t bytes) {
        auto kernel = original;
        sharedFillKernel(tier, kernel.data() + destination, value, bytes);
        auto expected = original;
        std::memset(expected.data() + destination, value, bytes);
        ++cases;
        if (kernel != expected)
            FAIL(std::format(
                "tier {}, destination {}, value {}, {} bytes", nameOf(tier), destination, value, bytes));
    };
    for (auto const bytes: std::views::iota(std::size_t { 0 }, std::size_t { 601 }))
        for (auto const alignment: std::views::iota(std::size_t { 0 }, std::size_t { 64 }))
            check(small, 64 + alignment, static_cast<uint8_t>((bytes * 7U) + alignment + 1U), bytes);
    for (auto const bytes: { 4095U, 4096U, 4097U, 49152U, 65535U, 65536U, 65537U, 131073U })
        for (auto const alignment: { 0U, 7U, 14U, 21U, 28U, 35U, 42U, 49U, 56U, 63U })
            for (auto const value: { 0x00U, 0xFFU, bytes + alignment })
                check(large, alignment, static_cast<uint8_t>(value), bytes);
    INFO(cases << " fills");
    SUCCEED();
}

/// Runs @p tier's kernel over the memmove-equivalence table, or skips, saying why, where this build's kernel
/// has no row of it or the host lacks a feature it needs. Each copy runs on a patterned buffer and is
/// checked, whole, against memmove on another: every byte inside the range, and none outside it.
/// - every length 0 to 300, at distances below, at and above each width a kernel moves at once (a word, xmm,
///   ymm, zmm, and the 128- and 256-byte steps), both directions, from an aligned start and an unaligned one;
/// - every destination alignment mod 64, at distances 1, 63, 64 and 65 both ways and apart, over the lengths
///   around each width;
/// - page-sized lengths and lengths of 64 KiB and more, around rep movsb's thresholds, both ways and apart.
void checkTierMatchesMemmove(SharedBulkTier tier)
{
    skipUnlessHostRuns(tier);
    auto cases = std::size_t { 0 };
    auto const small = patterned(1024);
    auto const page = patterned(4096);
    auto const large = patterned(280'000);
    auto const check = [&](std::vector<std::byte> const& original,
                           std::size_t destination,
                           std::size_t source,
                           std::size_t bytes) {
        auto kernel = original;
        sharedCopyKernel(tier, kernel.data() + destination, kernel.data() + source, bytes);
        auto expected = original;
        std::memmove(expected.data() + destination, expected.data() + source, bytes);
        ++cases;
        if (kernel != expected)
            FAIL(std::format(
                "tier {}, destination {}, source {}, {} bytes", nameOf(tier), destination, source, bytes));
    };

    auto distances = std::vector<std::pair<std::size_t, std::size_t>> {
        { 1, 0 },   { 0, 1 },   { 8, 0 },   { 0, 8 },  { 16, 3 },  { 3, 16 },
        { 24, 8 },  { 2, 0 },   { 9, 0 },   { 17, 1 }, { 40, 3 },  { 65, 0 },
        { 100, 4 }, { 300, 5 }, { 5, 300 }, { 0, 0 },  { 400, 0 }, { 0, 400 },
    };
    for (auto const width: { 8U, 16U, 32U, 64U, 128U, 256U })
        for (auto const distance: { width - 1, width, width + 1 })
            for (auto const start: { 0U, 3U })
            {
                distances.emplace_back(start, start + distance);
                distances.emplace_back(start + distance, start);
            }
    for (auto const& [destination, source]: distances)
        for (auto const bytes: std::views::iota(std::size_t { 0 }, std::size_t { 301 }))
            check(small, destination, source, bytes);

    constexpr auto Base = std::size_t { 1024 };
    for (auto const alignment: std::views::iota(std::size_t { 0 }, std::size_t { 64 }))
        for (auto const distance: { 1U, 63U, 64U, 65U, 700U })
            for (auto const bytes: { 0U,
                                     1U,
                                     31U,
                                     32U,
                                     33U,
                                     63U,
                                     64U,
                                     65U,
                                     127U,
                                     128U,
                                     129U,
                                     255U,
                                     256U,
                                     257U,
                                     320U,
                                     511U,
                                     512U,
                                     513U,
                                     1000U })
            {
                check(page, Base + alignment + distance, Base + alignment, bytes);
                check(page, Base + alignment, Base + alignment + distance, bytes);
            }

    for (auto const bytes: { 4095U, 4096U, 4097U, 65535U, 65536U, 65537U, 70001U, 131073U })
        for (auto const& [destination, source]: { std::pair { 1U, 0U },
                                                  std::pair { 0U, 1U },
                                                  std::pair { 63U, 0U },
                                                  std::pair { 0U, 63U },
                                                  std::pair { 64U, 0U },
                                                  std::pair { 0U, 64U },
                                                  std::pair { 65U, 0U },
                                                  std::pair { 0U, 65U },
                                                  std::pair { 129U, 3U },
                                                  std::pair { 3U, 129U },
                                                  std::pair { 140'000U, 0U },
                                                  std::pair { 0U, 140'000U } })
            check(large, destination, source, bytes);

    // Past the AVX-512 tiers' hand-over to rep movsb (64 MiB), forward: overlapping and apart.
    constexpr auto Huge = std::size_t { 64 } << 20U;
    auto const huge = patterned(Huge + 8192);
    for (auto const& [destination, source]: { std::pair { 0U, 1U }, std::pair { 0U, 4096U } })
        check(huge, destination, source, Huge + 65);
    INFO(cases << " copies");
    SUCCEED();
}

/// A tier row of a test's own table: entries that are never called.
[[nodiscard]] SharedBulkTierRow rowOf(SharedBulkTier tier, CpuFeatures needs, SharedBulkRegisters registers)
{
    return { .tier = tier,
             .needs = needs,
             .registers = registers,
             .copy = &relaxedSharedCopy,
             .fill = &relaxedSharedFill,
             .unsharedFill = &relaxedSharedFill };
}

} // namespace

TEST_CASE("SharedBulk.kernelMatchesMemmove.Baseline", "[atomics]")
{
    checkTierMatchesMemmove(SharedBulkTier::Baseline);
}

TEST_CASE("SharedBulk.kernelMatchesMemmove.Wide", "[atomics]")
{
    checkTierMatchesMemmove(SharedBulkTier::Wide);
}

TEST_CASE("SharedBulk.kernelMatchesMemmove.Evex256", "[atomics]")
{
    checkTierMatchesMemmove(SharedBulkTier::Evex256);
}

TEST_CASE("SharedBulk.kernelMatchesMemmove.Evex512", "[atomics]")
{
    checkTierMatchesMemmove(SharedBulkTier::Evex512);
}

TEST_CASE("SharedBulk.fillMatchesMemset.Baseline", "[atomics]")
{
    checkTierMatchesMemset(SharedBulkTier::Baseline);
}

TEST_CASE("SharedBulk.fillMatchesMemset.Wide", "[atomics]")
{
    checkTierMatchesMemset(SharedBulkTier::Wide);
}

TEST_CASE("SharedBulk.fillMatchesMemset.Evex256", "[atomics]")
{
    checkTierMatchesMemset(SharedBulkTier::Evex256);
}

TEST_CASE("SharedBulk.fillMatchesMemset.Evex512", "[atomics]")
{
    checkTierMatchesMemset(SharedBulkTier::Evex512);
}

TEST_CASE("SharedBulk.unsharedFillMatchesMemset", "[atomics]")
{
    // The host's unshared fill (the kernel at its tier, or std::memset), and the shared one, as memory.fill's
    // engines reach them.
    for (auto const bytes: { 0U, 1U, 63U, 64U, 65U, 257U, 4097U, 65536U })
    {
        auto unshared = std::vector<std::byte>(70'000, std::byte { 0x11 });
        auto shared = unshared;
        auto expected = unshared;
        isoline::runtime::unsharedFill(unshared.data() + 3, 0xC3, bytes);
        sharedFill(shared.data() + 3, 0xC3, bytes);
        std::memset(expected.data() + 3, 0xC3, bytes);
        CAPTURE(bytes);
        CHECK(unshared == expected);
        CHECK(shared == expected);
        // The two stand-ins of a build without a fill kernel (the portable build), which a host with one
        // never reaches through its tier rows.
        auto relaxed = std::vector<std::byte>(70'000, std::byte { 0x11 });
        auto plain = relaxed;
        isoline::runtime::relaxedSharedFill(relaxed.data() + 3, 0xC3, bytes);
        isoline::runtime::memsetFill(plain.data() + 3, 0xC3, bytes);
        CHECK(relaxed == expected);
        CHECK(plain == expected);
    }
}

TEST_CASE("SharedBulk.tierSelection", "[atomics]")
{
    using isoline::execution::ZmmFrequency;
    auto const avx2 = CpuFeatures {}.with(CpuFeature::Avx).with(CpuFeature::Avx2);
    auto const avx512 = avx2.with(CpuFeature::Avx512F).with(CpuFeature::Avx512Bw).with(CpuFeature::Bmi2);
    auto const avx512Vl = avx512.with(CpuFeature::Avx512Vl);
    struct Row
    {
        std::string_view name;
        CpuFeatures features;
        ZmmFrequency zmm;
        SharedBulkTier expected;
    };
    auto const rows = std::to_array<Row>({
        { "nothing: SSE2", CpuFeatures {}, ZmmFrequency::Kept, SharedBulkTier::Baseline },
        { "AVX2 without AVX",
          CpuFeatures {}.with(CpuFeature::Avx2),
          ZmmFrequency::Kept,
          SharedBulkTier::Baseline },
        { "AVX2", avx2, ZmmFrequency::Kept, SharedBulkTier::Wide },
        { "AVX-512 F, BW, VL; zmm keeps the clock", avx512Vl, ZmmFrequency::Kept, SharedBulkTier::Evex512 },
        { "AVX-512 F, BW, VL; zmm lowers the clock",
          avx512Vl,
          ZmmFrequency::Lowered,
          SharedBulkTier::Evex256 },
        { "AVX-512 F, BW without VL", avx512, ZmmFrequency::Kept, SharedBulkTier::Evex512 },
        { "AVX-512 F, BW without VL; zmm lowers the clock",
          avx512,
          ZmmFrequency::Lowered,
          SharedBulkTier::Wide },
        { "AVX-512 without BMI2",
          avx512Vl.without(CpuFeatures {}.with(CpuFeature::Bmi2)),
          ZmmFrequency::Kept,
          SharedBulkTier::Wide },
        { "AVX-512 without BW",
          avx512Vl.without(CpuFeatures {}.with(CpuFeature::Avx512Bw)),
          ZmmFrequency::Kept,
          SharedBulkTier::Wide },
    });
    SECTION("a test's table of the x86-64 rows' shape")
    {
        auto const evex = avx512;
        auto const tiers = std::to_array<SharedBulkTierRow>({
            rowOf(SharedBulkTier::Evex512, evex, SharedBulkRegisters::Zmm),
            rowOf(SharedBulkTier::Evex256, evex.with(CpuFeature::Avx512Vl), SharedBulkRegisters::UpTo256),
            rowOf(SharedBulkTier::Wide, avx2, SharedBulkRegisters::UpTo256),
            rowOf(SharedBulkTier::Baseline, CpuFeatures {}, SharedBulkRegisters::UpTo256),
        });
        for (auto const& row: rows)
        {
            CAPTURE(row.name);
            CHECK(sharedBulkTierFor(tiers, row.features, row.zmm).tier == row.expected);
        }
    }
    SECTION("this build's table")
    {
        auto const tiers = sharedBulkTiers();
        REQUIRE_FALSE(tiers.empty());
        CHECK(tiers.back().needs == CpuFeatures {});
        CHECK(tiers.back().registers == SharedBulkRegisters::UpTo256);
        if (tiers.size() == 1)
        {
            // arm64's kernel and the C++ steps: one tier for every CPU.
            for (auto const& row: rows)
                CHECK(sharedBulkTierFor(tiers, row.features, row.zmm).tier == SharedBulkTier::Baseline);
            return;
        }
        REQUIRE(tiers.size() == 4);
        for (auto const& row: rows)
        {
            CAPTURE(row.name);
            CHECK(sharedBulkTierFor(tiers, row.features, row.zmm).tier == row.expected);
        }
    }
    SECTION("the host's tier is the best it runs")
    {
        auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
        auto const zmm = isoline::execution::zmmFrequencyOf(isoline::execution::hostCpuVendor(), host);
        CHECK(hostSharedBulkTier() == sharedBulkTierFor(sharedBulkTiers(), host, zmm).tier);
    }
}
