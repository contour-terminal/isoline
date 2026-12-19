// SPDX-License-Identifier: Apache-2.0
//
// That the key is wiped however a load ends: completed, its task destroyed while it is suspended (a
// cancellation), or unwound by std::bad_alloc. The secret lives in a coroutine frame, which is freed with
// the task; this binary replaces the global allocation functions, so it sees the frame's bytes as they are
// freed, and checks that the secret's were zero by then. A binary of its own, because the replacement is
// global.
#include <core/Random.hpp>
#include <core/testing/ReplacedGlobalAllocation.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <ranges>
#include <span>
#include <string>
#include <utility>

#include <isoline/cache/KeyCustody.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/testing/FailingDescriptor.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

using isoline::cache::KeyCustodyConfig;
using isoline::cache::loadOrCreateKey;
using isoline::cache::MacKey;
using isoline::testing::DescriptorFaults;
using isoline::testing::FailingDescriptor;
using isoline::testing::MemoryFileSystemFixture;

namespace
{

/// What the replaced allocation functions watch: the secret's bytes, and what they held when the block
/// holding them was freed.
struct SecretWatch
{
    std::byte const* secret = nullptr;   ///< Where the secret was drawn into; null before it is.
    bool released = false;               ///< Whether the block holding it was freed.
    bool wipedWhenReleased = false;      ///< Whether its bytes were all zero then.
    bool failNextAllocation = false;     ///< Whether the next allocation throws std::bad_alloc.
    bool failAfterTheSecret = false;     ///< Whether drawing the secret sets failNextAllocation.
    std::byte const* chunk = nullptr;    ///< Where a read put the key file's bytes; null before one does.
    bool chunkReleased = false;          ///< Whether the block holding them was freed.
    bool chunkWipedWhenReleased = false; ///< Whether they were all zero then.
    std::span<std::byte const> pattern;  ///< A key's bytes to look for in every block freed while scanning.
    bool scanning = false;               ///< Whether freed blocks are looked through for the pattern.
    std::size_t unwipedReleases = 0;     ///< How many blocks freed while scanning held the pattern.
};

/// The one watch: the allocation functions are global, so what they consult is too.
SecretWatch watch;

/// How much room each block keeps in front of what it hands out, for its size; aligned as new must be.
constexpr auto HeaderBytes = alignof(std::max_align_t);

/// An IRandom that records where the key's secret (its one fill of MacKey::Bytes) is drawn into.
class RecordingRandom final: public core::IRandom
{
  public:
    void fill(std::span<std::byte> out) override
    {
        for (auto& byte: out)
            byte = static_cast<std::byte>(_next++ | 0x80U);
        if (out.size() != MacKey::Bytes)
            return;
        watch.secret = out.data();
        watch.failNextAllocation = watch.failAfterTheSecret;
    }

  private:
    std::uint8_t _next = 1; ///< The next byte, before its high bit is set (so that no byte is zero).
};

} // namespace

void* core::testing::replacedAllocate(std::size_t size)
{
    if (std::exchange(watch.failNextAllocation, false))
        throw std::bad_alloc {};
    auto* const block = static_cast<std::byte*>(std::malloc(HeaderBytes + size));
    if (block == nullptr)
        throw std::bad_alloc {};
    std::memcpy(block, &size, sizeof(size));
    return block + HeaderBytes;
}

void core::testing::replacedRelease(void* storage) noexcept
{
    if (storage == nullptr)
        return;
    auto* const data = static_cast<std::byte*>(storage);
    auto* const block = data - HeaderBytes;
    auto size = std::size_t {};
    std::memcpy(&size, block, sizeof(size));
    if (watch.secret != nullptr && !watch.released && watch.secret >= data
        && watch.secret + MacKey::Bytes <= data + size)
    {
        watch.released = true;
        watch.wipedWhenReleased = std::all_of(watch.secret, watch.secret + MacKey::Bytes, [](std::byte byte) {
            return byte == std::byte { 0 };
        });
    }
    if (watch.chunk != nullptr && !watch.chunkReleased && watch.chunk == data)
    {
        watch.chunkReleased = true;
        watch.chunkWipedWhenReleased = std::all_of(
            watch.chunk, watch.chunk + MacKey::Bytes, [](std::byte byte) { return byte == std::byte { 0 }; });
    }
    if (watch.scanning && !watch.pattern.empty()
        && !std::ranges::search(std::span<std::byte const> { data, size }, watch.pattern).empty())
        ++watch.unwipedReleases;
    std::free(block);
}

TEST_CASE("KeyWipe.theSecretIsWipedHoweverTheLoadEnds")
{
    watch = SecretWatch {};
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = RecordingRandom {};
    auto const startLoad = [&] {
        return loadOrCreateKey(*root, { "isoline" }, random, fixture.clock(), KeyCustodyConfig {});
    };

    SECTION("completed")
    {
        auto const key = fixture.run(startLoad());
        CHECK(key.has_value());
    }
    SECTION("destroyed while suspended, after the secret was drawn")
    {
        auto task = startLoad();
        task.handle().resume();
        while (watch.secret == nullptr && fixture.step())
        {
        }
        REQUIRE(watch.secret != nullptr);
        REQUIRE_FALSE(task.done());
        // The frame's secret holds the key now; dropping the task frees the frame mid-operation.
        REQUIRE(std::any_of(watch.secret, watch.secret + MacKey::Bytes, [](std::byte byte) {
            return byte != std::byte { 0 };
        }));
        task = {};
    }
    SECTION("unwound by std::bad_alloc, right after the secret was drawn")
    {
        // The allocation right after the draw fails: the frame holding the secret unwinds from there.
        watch.failAfterTheSecret = true;
        auto const loaded = [&] {
            return fixture.run(startLoad()).has_value();
        };
        CHECK_THROWS_AS(loaded(), std::bad_alloc);
        REQUIRE(watch.secret != nullptr);
    }
    CHECK(watch.released);
    CHECK(watch.wipedWhenReleased);
}

TEST_CASE("KeyWipe.anExistingKeyIsWipedOnceRead")
{
    // The key file's bytes reach this process twice: in the block a read returns (a SecretBuffer's), and
    // copied into the reading frame's SecretBytes. Neither is freed unwiped. The file system's own copies
    // (the model's node, the core-cpp layers) are outside what is scanned: only blocks freed while the
    // load runs, which none of those are, are looked through.
    watch = SecretWatch {};
    auto fixture = MemoryFileSystemFixture {};
    auto content = std::string {};
    for (auto const index: std::views::iota(0U, static_cast<unsigned>(MacKey::Bytes)))
        content.push_back(static_cast<char>(0xc1U + index));
    fixture.model().addDirectory("isoline");
    fixture.makeOwnerOnly("isoline", 0700);
    fixture.model().addFile("isoline/cache.key", content);
    fixture.makeOwnerOnly("isoline/cache.key", 0600);
    auto const pattern = std::as_bytes(std::span { content.data(), content.size() });
    auto faults = std::make_shared<DescriptorFaults>();
    faults->readObserver = [](std::string const& path, std::span<std::byte const> bytes) {
        if (path == "isoline/cache.key" && bytes.size() == MacKey::Bytes)
            watch.chunk = bytes.data();
    };
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = isoline::cache::testing::CountingRandom { 1 };

    watch.pattern = pattern;
    watch.scanning = true;
    {
        auto const key =
            fixture.run(loadOrCreateKey(root, { "isoline" }, random, fixture.clock(), KeyCustodyConfig {}));
        CHECK(key.has_value());
    }
    watch.scanning = false;
    CHECK(random.fills() == 0);
    REQUIRE(watch.chunk != nullptr);
    CHECK(watch.chunkReleased);
    CHECK(watch.chunkWipedWhenReleased);
    CHECK(watch.unwipedReleases == 0);
}
