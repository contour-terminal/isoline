// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <ranges>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::interpreter::availableDispatches;
using isoline::interpreter::BodySet;
using isoline::interpreter::Dispatch;
using isoline::interpreter::headerWord;
using isoline::interpreter::LoweredBodies;
using isoline::interpreter::LoweredFunction;
using isoline::interpreter::LoweredModule;
using isoline::interpreter::LoweringStats;
using isoline::interpreter::MaxWordsPerBodyUnit;
using isoline::interpreter::OperationCount;
using isoline::interpreter::OperationForm;
using isoline::interpreter::OperationId;
using isoline::interpreter::operationOfHeader;
using isoline::interpreter::operationRow;
using isoline::interpreter::OperationTable;
using isoline::interpreter::operationWords;
using isoline::interpreter::Word;
using isoline::runtime::DebugCode;
using isoline::runtime::ExecutionEngine;
using isoline::runtime::ExecutionMode;

namespace
{

/// A function of @p resource whose code is @p words header words.
[[nodiscard]] LoweredFunction functionOf(std::pmr::memory_resource& resource,
                                         uint32_t codeIndex,
                                         std::size_t words)
{
    auto function = LoweredFunction(&resource);
    function.codeIndex = codeIndex;
    function.code.assign(words, Word { std::to_underlying(OperationId::Nop) });
    return function;
}

} // namespace

TEST_CASE("OperationTable.oneRowPerIdInOrder")
{
    // Mirrors the header's static_assert at run time, so its rows count as covered.
    for (auto const index: std::views::iota(std::size_t { 0 }, OperationTable.size()))
    {
        auto const& row = OperationTable[index];
        CHECK(std::to_underlying(row.id) == index);
        CHECK(&operationRow(row.id) == &row);
        CHECK_FALSE(row.name.empty());
        CHECK_FALSE(row.text.empty());
        CHECK(row.words == operationWords(row.slots, row.immediates));
        CHECK(row.words <= MaxWordsPerBodyUnit);
    }
    auto names = std::set<std::string_view> {};
    auto texts = std::set<std::string_view> {};
    for (auto const& row: OperationTable)
    {
        CHECK(names.insert(row.name).second);
        CHECK(texts.insert(row.text).second);
    }
    CHECK(OperationCount == OperationTable.size());

    // The operations the code model starts with, before lowering adds its own.
    auto const first = std::to_array<std::tuple<std::string_view, OperationForm, uint32_t>>({
        { "Unreachable", OperationForm::Nullary, 1 },
        { "Nop", OperationForm::Nullary, 1 },
        { "Move64", OperationForm::Move, 2 },
        { "Move128", OperationForm::Move, 2 },
        { "MoveRange", OperationForm::Move, 3 },
        { "Const64", OperationForm::Move, 3 },
        { "Const128", OperationForm::Move, 4 },
        { "Return", OperationForm::Special, 2 },
    });
    REQUIRE(OperationTable.size() >= first.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, first.size()))
    {
        auto const& [name, form, words] = first[index];
        CHECK(OperationTable[index].name == name);
        CHECK(OperationTable[index].form == form);
        CHECK(OperationTable[index].words == words);
    }
}

TEST_CASE("Code.debugStopHasAHeaderWordInDebugCodeOnly")
{
    // Only debug code holds the operation: asked for production code's, headerWord() ends the process
    // (Contract.Code.productionCodeHasNoDebugStop).
    for (auto const dispatch: availableDispatches())
        CHECK(operationOfHeader(headerWord(dispatch, OperationId::DebugStop, DebugCode::Emitted))
              == OperationId::DebugStop);
}

TEST_CASE("Code.everyDebugHeaderNamesItsOperation")
{
    for (auto const dispatch: availableDispatches())
        for (auto const debugCode: { DebugCode::Omitted, DebugCode::Emitted })
            for (auto const& row: OperationTable)
            {
                if (row.id == OperationId::DebugStop && debugCode == DebugCode::Omitted)
                    continue;
                INFO(row.name << " under dispatch " << std::to_underlying(dispatch));
                CHECK(operationOfHeader(headerWord(dispatch, row.id, debugCode)) == row.id);
            }
}

TEST_CASE("Code.loweredModuleKeepsItsArena")
{
    // The module holds the resource its containers allocate from, so the code outlives the caller's
    // handle on it.
    // The arena and the moved-from vector live in a scope that ends while the module, their last owner, is
    // alive: MSVC's debug containers keep a proxy allocated from their allocator, the moved-from one too,
    // which must go before the arena does.
    auto const* resource = static_cast<std::pmr::memory_resource const*>(nullptr);
    auto const module = [&resource] {
        auto arena = std::make_shared<std::pmr::monotonic_buffer_resource>();
        auto bodies = LoweredBodies(arena.get());
        bodies.functions.push_back(functionOf(*arena, 0, 3));
        bodies.functions.push_back(functionOf(*arena, 1, 5));
        isoline::interpreter::indexBodies(bodies);
        resource = arena.get();
        return LoweredModule { std::move(arena),
                               std::move(bodies),
                               Dispatch::Switch,
                               DebugCode::Omitted,
                               ExecutionMode::Deterministic,
                               1'234,
                               LoweringStats { .bodyUnits = 5, .work = 7 } };
    }();

    CHECK(module.engine() == ExecutionEngine::Interpreter);
    CHECK(module.dispatch() == Dispatch::Switch);
    CHECK(module.mode() == ExecutionMode::Deterministic);
    CHECK(module.loweredBytes() == 1'234);
    CHECK(module.stats() == LoweringStats { .bodyUnits = 5, .work = 7 });
    REQUIRE(module.functions().size() == 2);
    CHECK(module.functions()[1].codeIndex == 1);
    CHECK(module.functions()[1].code.size() == 5);
    CHECK(module.functions()[1].code[4] == Word { std::to_underlying(OperationId::Nop) });
    CHECK(module.functions()[1].code.get_allocator().resource() == resource);
    // Without observed bodies, both body sets are the functions' own bodies.
    for (auto const set: { BodySet::Production, BodySet::Observed })
    {
        REQUIRE(module.bodies(set).size() == 2);
        CHECK(module.bodies(set)[1] == &module.functions()[1]);
    }
}

// The contract tests below end the process at a failed Require, so they are hidden from the unit run:
// tests/CMakeLists.txt runs each in a process of its own and expects the Require's text
// (isoline::runtime::testing::endAtContractViolation()).

TEST_CASE("Contract.Code.everyContainerUsesTheArena", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto arena = std::make_shared<std::pmr::monotonic_buffer_resource>();
    auto other = std::pmr::monotonic_buffer_resource {};
    auto bodies = LoweredBodies(arena.get());
    bodies.functions.push_back(functionOf(*arena, 0, 1));
    bodies.functions.push_back(functionOf(*arena, 1, 1));
    isoline::interpreter::indexBodies(bodies);
    // One container of one function, the last the check reads, allocates from elsewhere.
    auto& catches = bodies.functions.back().catches;
    std::destroy_at(&catches);
    std::construct_at(&catches, &other);
    std::ignore = LoweredModule { std::move(arena),   std::move(bodies),         Dispatch::Switch,
                                  DebugCode::Omitted, ExecutionMode::Production, 0,
                                  LoweringStats {} };
    FAIL("SURVIVED: a function allocating from another resource outlives the arena check");
}

TEST_CASE("Contract.Code.productionCodeHasNoDebugStop", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = headerWord(Dispatch::Switch, OperationId::DebugStop, DebugCode::Omitted);
    FAIL("SURVIVED: production code was given a debug stop's header word");
}
