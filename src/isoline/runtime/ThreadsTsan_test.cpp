// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <ranges>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/SharedBulk.hpp>

using isoline::binary::AtomicOperation;
using isoline::runtime::atomicReadModifyWrite;
using isoline::runtime::relaxedSharedCopy;
using isoline::runtime::sharedCopy;
using isoline::runtime::sharedFill;
using isoline::runtime::sharedPlainLoad;
using isoline::runtime::sharedPlainStore;
using isoline::runtime::sharedVectorLoad;
using isoline::runtime::sharedWrite;

TEST_CASE("ThreadsTsan.sharedCopyRacingStoresIsClean", "[threading][atomics]")
{
    // A guest race on shared bytes is never a data race in Isoline's own code (D5): one thread copies, fills
    // and writes a region in relaxed steps, while another stores into it, plainly and atomically, and reads
    // it, aligned and not. Under clang-tsan, a single report fails the run; elsewhere it shows the primitives
    // keep their bytes.
    static constexpr auto Rounds = 2'000;
    alignas(8) auto bytes = std::array<std::byte, 256> {};
    auto* const shared = bytes.data();
    auto const deadline = std::chrono::seconds { 60 };
    auto copier = std::async(std::launch::async, [shared] {
        auto const source = std::array<std::byte, 24> {};
        for (auto const round: std::views::iota(0, Rounds))
        {
            relaxedSharedCopy(shared + 128, shared, 64);
            relaxedSharedCopy(shared + 1, shared + 64, 61);
            sharedCopy(shared + 64, shared + 128, 64);
            sharedFill(shared + 3, static_cast<uint8_t>(round), 40);
            sharedWrite(shared + 200, source);
        }
    });
    auto storer = std::async(std::launch::async, [shared] {
        auto sum = uint64_t {};
        for (auto const round: std::views::iota(0, Rounds))
        {
            auto const offset = static_cast<std::size_t>(round % 24) * 8;
            sharedPlainStore<uint32_t>(shared + offset, static_cast<uint32_t>(round));
            sharedPlainStore<uint64_t>(shared + offset + 3, static_cast<uint64_t>(round));
            sum += atomicReadModifyWrite<AtomicOperation::Add, uint64_t>(shared + offset, uint64_t { 1 });
            sum += sharedPlainLoad<uint16_t>(shared + offset + 1);
            sum += sharedVectorLoad(shared + 96).lanes[0];
        }
        return sum;
    });
    REQUIRE(copier.wait_for(deadline) == std::future_status::ready);
    REQUIRE(storer.wait_for(deadline) == std::future_status::ready);
    copier.get();
    static_cast<void>(storer.get());
}
