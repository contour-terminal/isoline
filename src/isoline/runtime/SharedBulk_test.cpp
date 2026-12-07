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
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/SharedBulk.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::runtime::AtomicWidth;
using isoline::runtime::HasSharedCopyKernel;
using isoline::runtime::hostSharedCopyTier;
using isoline::runtime::relaxedSharedCopy;
using isoline::runtime::relaxedSharedCopyWith;
using isoline::runtime::relaxedSharedFillWith;
using isoline::runtime::RelaxedSharedSteps;
using isoline::runtime::relaxedSharedWriteWith;
using isoline::runtime::sharedCopy;
using isoline::runtime::sharedCopyKernel;
using isoline::runtime::SharedCopyTier;
using isoline::runtime::sharedFill;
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

TEST_CASE("SharedBulk.asmKernelMatchesRelaxedCopy", "[atomics]")
{
    // The per-target kernel (HasSharedCopyKernel; else sharedCopyKernel() is the relaxed copy itself, and
    // this holds trivially) against the relaxed C++ copy, at every tier the host runs: every length 0 to 299,
    // both overlap directions at several distances (below, at and above each vector width), aligned and not,
    // and apart; then lengths past the loops' and rep movsb's thresholds.
    INFO(std::format("this build has {}, host tier {}",
                     HasSharedCopyKernel ? "a kernel" : "no kernel",
                     std::to_underlying(hostSharedCopyTier())));
    auto const tiers =
        std::views::iota(uint8_t { 0 }, static_cast<uint8_t>(std::to_underlying(hostSharedCopyTier()) + 1))
        | std::views::transform([](uint8_t tier) { return static_cast<SharedCopyTier>(tier); });
    auto distances =
        std::vector { std::pair { 1, 0 },   std::pair { 0, 1 },   std::pair { 8, 0 },   std::pair { 0, 8 },
                      std::pair { 16, 3 },  std::pair { 3, 16 },  std::pair { 24, 8 },  std::pair { 2, 0 },
                      std::pair { 9, 0 },   std::pair { 17, 1 },  std::pair { 40, 3 },  std::pair { 65, 0 },
                      std::pair { 100, 4 }, std::pair { 300, 5 }, std::pair { 5, 300 }, std::pair { 0, 0 } };
    // Each width a kernel moves at once (a word, an xmm and a ymm register, the SSE2 and AVX2 steps), as the
    // distance of a forward and a backward overlap: one below it, at it and one above it, from an aligned
    // destination and an unaligned one.
    for (auto const width: { 8, 16, 32, 64, 128 })
        for (auto const distance: { width - 1, width, width + 1 })
            for (auto const start: { 0, 3 })
            {
                distances.emplace_back(start, start + distance);
                distances.emplace_back(start + distance, start);
            }
    for (auto const tier: tiers)
    {
        for (auto const& [destination, source]: distances)
            for (auto const bytes: std::views::iota(uint64_t { 0 }, uint64_t { 300 }))
            {
                auto kernel = Buffer {};
                sharedCopyKernel(
                    tier, kernel.bytes.data() + destination, kernel.bytes.data() + source, bytes);
                auto relaxed = Buffer {};
                relaxedSharedCopy(relaxed.bytes.data() + destination, relaxed.bytes.data() + source, bytes);
                if (kernel.bytes != relaxed.bytes)
                    FAIL(std::format("tier {}, destination {}, source {}, {} bytes",
                                     std::to_underlying(tier),
                                     destination,
                                     source,
                                     bytes));
            }
        for (auto const bytes:
             { uint64_t { 4096 }, uint64_t { 65535 }, uint64_t { 65536 }, uint64_t { 70001 } })
            for (auto const& [destination, source]: { std::pair { 1, 0 },
                                                      std::pair { 0, 1 },
                                                      std::pair { 129, 3 },
                                                      std::pair { 3, 129 },
                                                      std::pair { 70100, 0 } })
            {
                auto pattern = std::vector<std::byte>(140'200);
                for (auto const index: std::views::iota(std::size_t { 0 }, pattern.size()))
                    pattern[index] = static_cast<std::byte>(((index * 37U) + (index >> 8U) + 11U) & 0xFFU);
                auto kernel = pattern;
                sharedCopyKernel(tier, kernel.data() + destination, kernel.data() + source, bytes);
                std::memmove(pattern.data() + destination, pattern.data() + source, bytes);
                if (kernel != pattern)
                    FAIL(std::format("tier {}, destination {}, source {}, {} bytes",
                                     std::to_underlying(tier),
                                     destination,
                                     source,
                                     bytes));
            }
    }
    SUCCEED();
}
