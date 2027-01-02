// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <string_view>

#include <isoline/runtime/Limits.hpp>

using isoline::runtime::describe;
using isoline::runtime::GrowthRecord;
using isoline::runtime::Limit;
using isoline::runtime::LimitExceeded;
using isoline::runtime::LimitTable;
using isoline::runtime::limitValue;
using isoline::runtime::MaximumClamp;
using isoline::runtime::MaximumClampTable;
using isoline::runtime::Refusal;
using isoline::runtime::RefusalTable;
using isoline::runtime::StoreLimits;

TEST_CASE("Limits.tablesAreComplete")
{
    // The tables' static_asserts hold every row at its enumerator's index; each Limit has a name and a
    // unit, each Refusal a text.
    for (auto const& row: LimitTable)
    {
        CHECK_FALSE(row.name.empty());
        CHECK_FALSE(row.unit.empty());
    }
    for (auto const& row: RefusalTable)
        CHECK_FALSE(row.text.empty());
    CHECK(describe(LimitExceeded { Limit::MemoryBytes }) == "memory bytes limit exceeded");
    CHECK(describe(LimitExceeded { Limit::Types }) == "types limit exceeded");
    CHECK(describe(LimitExceeded { Limit::Steps }) == "steps limit exceeded");
    CHECK(describe(Refusal::Limit) == "above the store's limit");
    CHECK(describe(Refusal::Embedder) == "refused by the embedder");
}

TEST_CASE("Limits.everyRowNamed")
{
    // Every row is named by its own name, unit and field, so that no two limits read alike in a message,
    // in docs/embedding.md or in a StoreLimits initializer; the GC rows included.
    auto names = std::map<std::string_view, Limit> {};
    auto fields = std::map<std::string_view, Limit> {};
    for (auto const& row: LimitTable)
    {
        INFO(row.name);
        CHECK(names.emplace(row.name, row.limit).second);
        CHECK(fields.emplace(row.field, row.limit).second);
        CHECK(row.field.starts_with("max"));
    }
    CHECK(describe(LimitExceeded { Limit::GcHeapBytes }) == "GC heap bytes limit exceeded");
    CHECK(describe(LimitExceeded { Limit::HostRoots }) == "host roots limit exceeded");
    CHECK(describe(LimitExceeded { Limit::InstanceBytes }) == "instance bytes limit exceeded");
}

TEST_CASE("Limits.limitValueReadsEveryField")
{
    // Distinct values in every field, so that a row reading another row's field shows.
    auto const limits = StoreLimits { .maxCallDepth = 1,
                                      .maxStackValues = 2,
                                      .maxNestedInvocations = 3,
                                      .maxMemoryBytes = 4,
                                      .maxTableElements = 5,
                                      .maxMemories = 6,
                                      .maxTables = 7,
                                      .maxInstances = 8,
                                      .maxExceptions = 9,
                                      .maxExceptionValues = 10,
                                      .maxTypes = 11,
                                      .maxTags = 12,
                                      .maxSteps = 13,
                                      .maxFunctionInstances = 14,
                                      .maxGcHeapBytes = 15,
                                      .maxHostRoots = 16,
                                      .maxInstanceBytes = 17 };
    for (auto const& row: LimitTable)
        CHECK(limitValue(limits, row.limit) == static_cast<uint64_t>(row.limit) + 1);
}

TEST_CASE("Limits.defaults")
{
    auto const limits = StoreLimits {};
    CHECK(limits.maxCallDepth == 10'000);
    CHECK(limits.maxStackValues == uint64_t { 1 } << 22);
    CHECK(limits.maxNestedInvocations == 100);
    CHECK(limits.maxMemoryBytes == uint64_t { 1 } << 32);
    CHECK(limits.maxTableElements == 10'000'000);
    CHECK(limits.maxMemories == 10'000);
    CHECK(limits.maxTables == 100'000);
    CHECK(limits.maxInstances == 10'000);
    CHECK(limits.maxExceptions == 65'536);
    CHECK(limits.maxExceptionValues == uint64_t { 1 } << 20);
    CHECK(limits.maxTypes == 1'000'000);
    CHECK(limits.maxTags == 1'000'000);
    // No step limit: the budget is the whole range, and the docs say "unlimited".
    CHECK(limits.maxSteps == std::numeric_limits<uint64_t>::max());
    // 96 MiB of rows reserved per compiled store (runtime::DispatchRowTable), committed as functions come.
    CHECK(limits.maxFunctionInstances == 4'194'304);
    CHECK(limits.maxGcHeapBytes == uint64_t { 1 } << 30);
    CHECK(limits.maxHostRoots == 65'536);
    CHECK(limits.maxInstanceBytes == uint64_t { 1 } << 30);
}

TEST_CASE("Limits.eachRowNamesTheFieldItReads")
{
    // A store of a different value per field: each row's value() must read the field its field names.
    auto const distinct = StoreLimits { .maxCallDepth = 1,
                                        .maxStackValues = 2,
                                        .maxNestedInvocations = 3,
                                        .maxMemoryBytes = 4,
                                        .maxTableElements = 5,
                                        .maxMemories = 6,
                                        .maxTables = 7,
                                        .maxInstances = 8,
                                        .maxExceptions = 9,
                                        .maxExceptionValues = 10,
                                        .maxTypes = 11,
                                        .maxTags = 12,
                                        .maxSteps = 13,
                                        .maxFunctionInstances = 14,
                                        .maxGcHeapBytes = 15,
                                        .maxHostRoots = 16,
                                        .maxInstanceBytes = 17 };
    auto const fields = std::map<std::string_view, uint64_t> {
        { "maxCallDepth", 1 },
        { "maxStackValues", 2 },
        { "maxNestedInvocations", 3 },
        { "maxMemoryBytes", 4 },
        { "maxTableElements", 5 },
        { "maxMemories", 6 },
        { "maxTables", 7 },
        { "maxInstances", 8 },
        { "maxExceptions", 9 },
        { "maxExceptionValues", 10 },
        { "maxTypes", 11 },
        { "maxTags", 12 },
        { "maxSteps", 13 },
        { "maxFunctionInstances", 14 },
        { "maxGcHeapBytes", 15 },
        { "maxHostRoots", 16 },
        { "maxInstanceBytes", 17 },
    };
    CHECK(fields.size() == LimitTable.size());
    for (auto const& row: LimitTable)
    {
        INFO(row.field);
        REQUIRE(fields.contains(row.field));
        CHECK(row.value(distinct) == fields.at(row.field));
    }
}

TEST_CASE("Limits.growthRecordKeepsEachKindsFirst")
{
    // One word, a byte per field: every refusal and clamp reads back as written, the first of each kind
    // stands, and the kinds never mask each other.
    STATIC_CHECK(GrowthRecord {} == GrowthRecord { { .memory = {}, .table = {}, .sharedMaximum = {} } });
    STATIC_CHECK(GrowthRecord { { .memory = {}, .table = {}, .sharedMaximum = MaximumClamp::None } }
                 == GrowthRecord {});
    auto const empty = GrowthRecord {};
    CHECK_FALSE(empty.memory().has_value());
    CHECK_FALSE(empty.table().has_value());
    CHECK_FALSE(empty.sharedMaximum().has_value());
    for (auto const& row: RefusalTable)
    {
        auto record = GrowthRecord {};
        record.recordMemory(row.refusal);
        CHECK(record.memory() == row.refusal);
        CHECK_FALSE(record.table().has_value());
        record.recordTable(row.refusal);
        CHECK(record.table() == row.refusal);
        CHECK(record
              == GrowthRecord { { .memory = row.refusal, .table = row.refusal, .sharedMaximum = {} } });
        for (auto const& later: RefusalTable)
        {
            auto again = record;
            again.recordMemory(later.refusal);
            again.recordTable(later.refusal);
            CHECK(again == record);
        }
    }
    for (auto const& row: MaximumClampTable)
    {
        auto record = GrowthRecord {};
        record.recordSharedMaximum(row.clamp);
        CHECK(record.sharedMaximum()
              == (row.clamp == MaximumClamp::None ? std::nullopt : std::optional { row.clamp }));
        record.recordSharedMaximum(MaximumClamp::Reservable);
        CHECK(record.sharedMaximum()
              == (row.clamp == MaximumClamp::None ? MaximumClamp::Reservable : row.clamp));
        CHECK_FALSE(record.memory().has_value());
    }
}
