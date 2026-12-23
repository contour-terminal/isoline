// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string>

#include "OutcomeLog.hpp"
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::runtime::I32;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Value;
using isoline::spectest::Agents;
using isoline::spectest::OutcomeLog;

namespace
{

/// A run of one call that returned @p result after @p steps, and left @p byte in a memory of its own.
void logCall(OutcomeLog& log, Value const& result, std::byte byte, uint32_t steps = 0)
{
    auto allocator = isoline::runtime::HeapMemoryAllocator {};
    auto store = isoline::runtime::Store { isoline::runtime::StoreLimits {},
                                           isoline::runtime::StoreServices { .allocator = allocator } };
    auto const memory = store.addMemory(isoline::binary::MemoryType { .limits = { .min = 1, .max = {} } });
    REQUIRE(memory.has_value());
    store.memory(*memory).bytes()[7] = byte;
    for ([[maybe_unused]] auto const step: std::views::iota(0U, steps))
        REQUIRE(store.poll(isoline::runtime::PollSite::LoopBackEdge).has_value());
    log.acted(std::nullopt, store, std::span { &result, 1 });
    log.agentFinished(std::nullopt, store);
}

/// How two such runs of a script of @p agents differ.
[[nodiscard]] std::optional<std::string> differenceOf(Agents agents,
                                                      Value const& result,
                                                      std::byte byte,
                                                      uint32_t steps = 0)
{
    auto left = OutcomeLog { agents };
    logCall(left, I32 { 5 }, std::byte { 1 });
    CHECK(left.size() == 2);
    auto right = OutcomeLog { agents };
    logCall(right, result, byte, steps);
    return left.firstDifference(right);
}

} // namespace

TEST_CASE("OutcomeLog.tellsRunsApart")
{
    CHECK(differenceOf(Agents::One, I32 { 5 }, std::byte { 1 }) == std::nullopt);
    auto const result = differenceOf(Agents::One, I32 { 6 }, std::byte { 1 });
    REQUIRE(result.has_value());
    CHECK(result->starts_with("the script, line 0: 'i32:5 after 0 steps', and 'i32:6"));
    auto const memory = differenceOf(Agents::One, I32 { 5 }, std::byte { 2 });
    REQUIRE(memory.has_value());
    CHECK(memory->starts_with("the script, line 1: 'memory 0: 65536 bytes"));
    CHECK(differenceOf(Agents::One, I32 { 5 }, std::byte { 1 }, 3).has_value());
}

TEST_CASE("OutcomeLog.leavesWhatThreadsRaceForToTheAssertions")
{
    // A result may be another each time, and so may the steps of a loop that waits for another thread; but
    // not whether there is a result, nor a memory no other agent has.
    CHECK(differenceOf(Agents::Several, I32 { 5 }, std::byte { 1 }, 3) == std::nullopt);
    CHECK(differenceOf(Agents::Several, I32 { 6 }, std::byte { 1 }) == std::nullopt);
    CHECK(differenceOf(Agents::Several, I32 { 5 }, std::byte { 2 }).has_value());
}

TEST_CASE("OutcomeLog.namesNoPlaceOfAnObject")
{
    auto const object = [](uint32_t place) {
        return Value { Ref { .kind = RefKind::Struct,
                             .heap = { .kind = isoline::binary::AbstractHeapType::Any },
                             .address = place } };
    };
    auto left = OutcomeLog { Agents::One };
    logCall(left, object(8), std::byte { 1 });
    auto right = OutcomeLog { Agents::One };
    logCall(right, object(16), std::byte { 1 });
    CHECK(left.firstDifference(right) == std::nullopt);
}
