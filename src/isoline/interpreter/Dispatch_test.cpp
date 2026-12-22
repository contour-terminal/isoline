// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/binary/testing/OpcodeRowModules.hpp>
#include <isoline/interpreter/AggregateTable.hpp>
#include <isoline/interpreter/Backends.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/DispatchAvailability.hpp>
#include <isoline/interpreter/Listing.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/interpreter/Threaded.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/interpreter/testing/Lowering.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>

using isoline::binary::ExternKind;
using isoline::binary::FuncType;
using isoline::binary::testing::code;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::localGet;
using isoline::binary::testing::ModuleBuilder;
using isoline::interpreter::availableDispatches;
using isoline::interpreter::bestDispatch;
using isoline::interpreter::describe;
using isoline::interpreter::Dispatch;
using isoline::interpreter::familyRow;
using isoline::interpreter::headerWord;
using isoline::interpreter::indexPairWord;
using isoline::interpreter::isAvailable;
using isoline::interpreter::LoweredModule;
using isoline::interpreter::LoweringConfig;
using isoline::interpreter::OperationCount;
using isoline::interpreter::OperationFamilyTable;
using isoline::interpreter::OperationId;
using isoline::interpreter::operationOfHeader;
using isoline::interpreter::OperationTable;
using isoline::interpreter::ProductionOperationCount;
using isoline::interpreter::ThreadedDebugHeaderBias;
using isoline::interpreter::ThreadedHeaderBias;
using isoline::interpreter::threadedPublishedBase;
using isoline::interpreter::Word;
using isoline::interpreter::testing::debugInterpreterUnder;
using isoline::interpreter::testing::functionOf;
using isoline::interpreter::testing::handWritten;
using isoline::interpreter::testing::Harness;
using isoline::interpreter::testing::interpreterUnder;
using isoline::interpreter::testing::lowered;
using isoline::interpreter::testing::op;
using isoline::interpreter::testing::validated;
using isoline::runtime::Abrupt;
using isoline::runtime::DebugCode;
using isoline::runtime::ExternValue;
using isoline::runtime::HostContext;
using isoline::runtime::I32;
using isoline::runtime::makeHostFunction;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;
using isoline::runtime::testing::runOnSmallStack;
using isoline::runtime::testing::SmallStackBytes;

namespace binary = isoline::binary;
namespace configured = isoline::interpreter::configured;

namespace
{

/// The compiler families a probe row is that of, as the generated header lists them.
[[nodiscard]] std::set<std::string_view> familiesOf(std::string_view families)
{
    auto split = std::set<std::string_view> {};
    for (auto const family: families | std::views::split(' '))
        split.emplace(family.begin(), family.end());
    return split;
}

} // namespace

TEST_CASE("Dispatch.bestIsAvailable")
{
    auto const available = availableDispatches();
    REQUIRE_FALSE(available.empty());
    CHECK(std::ranges::find(available, bestDispatch()) != available.end());
    CHECK(available.front() == Dispatch::Switch);
    // From the most portable to the fastest: Switch < Threaded < TailCall, each listed once.
    CHECK(std::ranges::is_sorted(
        available, std::ranges::less {}, [](Dispatch dispatch) { return std::to_underlying(dispatch); }));
    CHECK(std::ranges::adjacent_find(available) == available.end());
    // The fastest compiled: the first of TailCall, Threaded, available, or Switch.
    auto const fastestFirst = std::to_array({ Dispatch::TailCall, Dispatch::Threaded });
    auto const fastest =
        std::ranges::find_if(fastestFirst, [](Dispatch dispatch) { return isAvailable(dispatch); });
    auto const expectedBest = fastest == fastestFirst.end() ? Dispatch::Switch : *fastest;
    CHECK(bestDispatch() == expectedBest);
}

TEST_CASE("Dispatch.namesSpellEveryDispatch")
{
    // Every name spells its dispatch, compiled or not; no other name spells one.
    CHECK(isoline::interpreter::dispatchNamed("switch") == Dispatch::Switch);
    CHECK(isoline::interpreter::dispatchNamed("threaded") == Dispatch::Threaded);
    CHECK(isoline::interpreter::dispatchNamed("tailcall") == Dispatch::TailCall);
    CHECK_FALSE(isoline::interpreter::dispatchNamed("Switch").has_value());
    CHECK_FALSE(isoline::interpreter::dispatchNamed("").has_value());
    // One past the last Dispatch: no build compiles it.
    CHECK_FALSE(isAvailable(static_cast<Dispatch>(std::to_underlying(Dispatch::TailCall) + 1)));
    CHECK(isAvailable(Dispatch::Switch));
}

TEST_CASE("Dispatch.probeRowsAreExercised")
{
    // Every compiler family that has a guaranteed tail call has a row, and every row names its families.
    REQUIRE(configured::TailCallProbeRows.size() == configured::TailCallProbeFamilies.size());
    auto covered = std::set<std::string_view> {};
    for (auto const families: configured::TailCallProbeFamilies)
        covered.merge(familiesOf(families));
    for (auto const family: { "Clang", "AppleClang", "GNU" })
        CHECK(covered.contains(family));

    // The row that passed is one of the rows, of this compiler, and is what compiled TailCall; none passed
    // where it is not compiled.
    auto const passed = configured::PassedProbeRow;
    CHECK(passed.empty() == !isAvailable(Dispatch::TailCall));
    if (!passed.empty())
    {
        auto const row = std::ranges::find(configured::TailCallProbeRows, passed);
        REQUIRE(row != configured::TailCallProbeRows.end());
        auto const families = configured::TailCallProbeFamilies[static_cast<std::size_t>(
            std::distance(configured::TailCallProbeRows.begin(), row))];
        CHECK(familiesOf(families).contains(configured::CompilerFamily));
    }

    // Clang has had its row's spelling since Clang 13: a probe that fails there has broken, not found the
    // compiler wanting, and would leave the build on Switch alone without a word.
    if (configured::TailCallSetting == "AUTO"
        && familiesOf("Clang AppleClang").contains(configured::CompilerFamily))
        CHECK(passed == "clang::musttail");
    // GCC has had its row's spelling since GCC 15; only a sanitizer keeps the handler's locals addressable
    // across the tail call, which GCC refuses.
    auto const major = configured::CompilerVersion.substr(0, configured::CompilerVersion.find('.'));
    auto const gccWithTailCalls = configured::CompilerFamily == "GNU" && major.size() >= 2 && major >= "15";
    if (configured::TailCallSetting == "AUTO" && gccWithTailCalls && configured::Sanitizers.empty())
        CHECK(passed == "gnu::musttail");
    // A compiler no row names, MSVC's, is not probed at all.
    if (!std::ranges::any_of(configured::TailCallProbeFamilies, [](std::string_view families) {
            return familiesOf(families).contains(configured::CompilerFamily);
        }))
        CHECK(passed.empty());
    if (configured::TailCallSetting == "OFF")
        CHECK(passed.empty());
}

TEST_CASE("Dispatch.threadedProbeIsExercised")
{
    // Every front end with labels as values, the GNU-compatible compilers', gets the threaded dispatch: GCC
    // and Clang have had them for decades, so a probe that fails there has broken, not found the compiler
    // wanting. A front end no row names, MSVC's and clang-cl's, is not probed, and gets none.
    auto const probed = std::ranges::find(configured::ThreadedProbeFrontends, configured::CompilerFrontend)
                        != configured::ThreadedProbeFrontends.end();
    CHECK(std::ranges::find(configured::ThreadedProbeFrontends, std::string_view { "GNU" })
          != configured::ThreadedProbeFrontends.end());
    CHECK(isAvailable(Dispatch::Threaded) == (probed && configured::ThreadedSetting == "AUTO"));
    if (configured::CompilerFrontend == "MSVC")
        CHECK_FALSE(isAvailable(Dispatch::Threaded));
}

TEST_CASE("Dispatch.threadedHeaderWordsAreOffsets")
{
    // Threaded code names an operation by its label's offset from the dispatch's base label, biased, never by
    // an address: every offset lies within the one function's code (here, far less than 64 MiB from its base
    // label), so the words are alike in every process wherever the library is loaded.
    if (!isAvailable(Dispatch::Threaded))
        SKIP("Threaded is not compiled");
    // Debug code's are those of the debug function's labels, under a bias of their own.
    constexpr auto Reach = Word { 64 } << 20;
    for (auto const& row: OperationTable)
    {
        INFO(row.name);
        auto const debugOffset =
            headerWord(Dispatch::Threaded, row.id, DebugCode::Emitted) - ThreadedDebugHeaderBias;
        CHECK((debugOffset < Reach || debugOffset > ~Reach));
        if (row.id == OperationId::DebugStop)
            continue;
        auto const offset = headerWord(Dispatch::Threaded, row.id, DebugCode::Omitted) - ThreadedHeaderBias;
        CHECK((offset < Reach || offset > ~Reach));
    }
}

TEST_CASE("Dispatch.threadedRunsCheckThePublishedBase")
{
    // The threaded dispatch publishes the base label its header words are offsets from, and every run checks
    // its own against it (Backends.hpp): a run of Threaded code is a run of the copy that published them.
    if (!isAvailable(Dispatch::Threaded))
    {
        CHECK(threadedPublishedBase() == nullptr);
        SKIP("Threaded is not compiled");
    }
    REQUIRE(threadedPublishedBase() != nullptr);
    CHECK(threadedPublishedBase() == threadedPublishedBase());
}

TEST_CASE("Dispatch.everyOperationHasOneHeaderWord")
{
    // Switch code names an operation by its OperationId, Threaded code by its label's biased offset, TailCall
    // code by its handler's address: one label or handler per operation, distinct, and none an OperationId,
    // so a header names its operation under every dispatch. Production code has none for a debug stop.
    auto const dispatch = GENERATE(from_range(availableDispatches()));
    for (auto const debugCode: { DebugCode::Omitted, DebugCode::Emitted })
    {
        auto words = std::set<Word> {};
        for (auto const& row: OperationTable)
        {
            if (row.id == OperationId::DebugStop && debugCode == DebugCode::Omitted)
                continue;
            INFO(row.name);
            auto const word = headerWord(dispatch, row.id, debugCode);
            CHECK(operationOfHeader(word) == row.id);
            if (dispatch == Dispatch::Switch)
                CHECK(word == std::to_underlying(row.id));
            else
                CHECK(word >= OperationCount);
            words.insert(word);
        }
        CHECK(words.size() == (debugCode == DebugCode::Emitted ? OperationCount : ProductionOperationCount));
    }
}

TEST_CASE("Dispatch.everyFamilyHasARow")
{
    // Every operation's family is a row of the table, which names it once.
    auto names = std::set<std::string_view> {};
    for (auto const& row: OperationFamilyTable)
    {
        CHECK(familyRow(row.family).name == row.name);
        names.insert(row.name);
    }
    CHECK(names.size() == OperationFamilyTable.size());
    for (auto const& row: OperationTable)
        CHECK(familyRow(row.family).family == row.family);
}

TEST_CASE("Dispatch.threadedCodeListsAlike")
{
    // The same module lowered for every dispatch lists alike; only the header words of Threaded and
    // TailCall code differ.
    auto const dispatch = GENERATE(from_range(availableDispatches()));
    auto const module = validated(functionOf({ binary::I32 },
                                             { binary::I32 },
                                             {},
                                             code({ { 0x02, 0x40 },
                                                    localGet(0),
                                                    i32Const(3),
                                                    op(0x48),
                                                    op(0x0D, 0),
                                                    localGet(0),
                                                    { 0x0E, 0x01, 0x00, 0x00 },
                                                    { 0x0B },
                                                    localGet(0) })));
    auto const switchCode = lowered(module, LoweringConfig { .dispatch = Dispatch::Switch });
    auto const threaded = lowered(module, LoweringConfig { .dispatch = dispatch });
    auto const& switchFunction = switchCode->functions().front();
    auto const& threadedFunction = threaded->functions().front();
    CHECK(describe(threadedFunction) == describe(switchFunction));
    CHECK(threaded->dispatch() == dispatch);
    REQUIRE(threadedFunction.code.size() == switchFunction.code.size());
    CHECK((threadedFunction.code == switchFunction.code) == (dispatch == Dispatch::Switch));
}

TEST_CASE("Dispatch.debugLoopsRunHandAssembledCode")
{
    // Debug code runs through dispatch code of its own, which alone holds the debug stop.
    auto const dispatch = GENERATE(from_range(availableDispatches()));
    auto const byHand = [dispatch](LoweredModule const& lowered) {
        REQUIRE(lowered.functions().front().frameSlots >= 1);
        auto const header = [dispatch](OperationId operation) {
            return headerWord(dispatch, operation, DebugCode::Emitted);
        };
        return handWritten(lowered,
                           { header(OperationId::DebugStop),
                             indexPairWord(0, 0),
                             header(OperationId::Const64),
                             0,
                             42,
                             header(OperationId::DebugStop),
                             indexPairWord(1, 1),
                             header(OperationId::Return),
                             0 });
    };
    // The module's own code returns 7, so that 42 is the hand-assembled code's.
    auto harness =
        Harness { functionOf({}, { binary::I32 }, {}, i32Const(7)), debugInterpreterUnder(dispatch), byHand };
    CHECK(harness.result(0, {}) == Value { I32 { 42 } });
    CHECK(describe(harness.code()->functions().front())
          == "debug.stop #0, #0\nconst64 s0, #42\ndebug.stop #1, #1\nreturn s0\n");
}

TEST_CASE("Dispatch.nestedInvocationsFitASmallThread")
{
    // f(n) = n == 0 ? 0 : reenter(n - 1) + 1, the host invoking f again: every level nests an invocation on
    // the host stack, StoreLimits::maxNestedInvocations of them at the most, and they fit a small thread
    // (SmallStackBytes) on every dispatch. One level more traps, on the same thread.
    auto const dispatch = GENERATE(from_range(availableDispatches()));
    auto module = ModuleBuilder {};
    module.type(FuncType { .params = { binary::I32 }, .results = { binary::I32 } });
    module.importFunction("env", "reenter", 0);
    module.function(0,
                    {},
                    code({ localGet(0),
                           { 0x45, 0x04, 0x7F },
                           i32Const(0),
                           { 0x05 },
                           localGet(0),
                           i32Const(1),
                           op(0x6B),
                           op(0x10, 0),
                           i32Const(1),
                           op(0x6A),
                           { 0x0B } }));
    Harness* self = nullptr;
    auto harness =
        Harness { module, interpreterUnder(dispatch), [&self](Store& store) {
                     auto const host = store.addHostFunction(
                         FuncType { .params = { binary::I32 }, .results = { binary::I32 } },
                         makeHostFunction(
                             [&self](HostContext& context,
                                     std::span<Value const> args,
                                     std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                                 return context.invoke(self->function(1), args, results);
                             }));
                     REQUIRE(host.has_value());
                     return std::vector { ExternValue { .kind = ExternKind::Func, .address = *host } };
                 } };
    self = &harness;
    auto const levels = static_cast<int32_t>(StoreLimits {}.maxNestedInvocations) - 1;
    auto deepest = std::expected<std::vector<Value>, Abrupt> {};
    auto beyond = std::expected<std::vector<Value>, Abrupt> {};
    auto const ran = runOnSmallStack(SmallStackBytes, [&] {
        deepest = harness.outcome(1, { I32 { static_cast<uint32_t>(levels) } });
        beyond = harness.outcome(1, { I32 { static_cast<uint32_t>(levels + 1) } });
    });
    REQUIRE(ran.has_value());
    CHECK(deepest == std::vector<Value> { I32 { static_cast<uint32_t>(levels) } });
    CHECK(beyond
          == std::expected<std::vector<Value>, Abrupt> {
              std::unexpected { Abrupt { Trap { TrapCode::CallStackExhausted } } } });
    CHECK(harness.store().chargedStackValues() == 0);
}

TEST_CASE("Dispatch.gcRowsOnEveryDispatch")
{
    // P20 Task 15: every row of AggregateOperationTable runs its instruction's fixture
    // (binary::testing::fixtureOf()) on the interpreter under every dispatch, its arguments its params'
    // defaults, and ends as the reference interpreter does: the same results (a reference by its kind), or
    // the same trap (a null reference's, mostly).
    for (auto const& row: isoline::interpreter::AggregateOperationTable)
    {
        auto const& info = isoline::binary::opcodeInfo(row.opcode);
        INFO(info.text);
        auto const fixture = isoline::binary::testing::fixtureOf(info);
        auto const module = isoline::binary::testing::recursiveModuleOf(fixture);
        auto const outcomeOn = [&](isoline::interpreter::testing::EngineUnderTest engine) {
            auto harness = isoline::interpreter::testing::Harness { module, engine };
            auto const kinds = isoline::runtime::SectionKinds { harness.instance().module->types };
            auto args = std::vector<isoline::runtime::Value> {};
            for (auto const& type: fixture.params)
                args.push_back(isoline::runtime::defaultValue(type, kinds));
            return harness.outcome(1, args).transform(
                [](std::vector<isoline::runtime::Value> const& results) {
                    auto shapes = std::vector<isoline::runtime::Value> {};
                    for (auto const& result: results)
                    {
                        // An object's address is the store's; its kind is what every engine agrees on.
                        if (auto const* reference = std::get_if<isoline::runtime::Ref>(&result))
                            shapes.emplace_back(
                                isoline::runtime::I32 { static_cast<uint32_t>(reference->kind) });
                        else
                            shapes.push_back(result);
                    }
                    return shapes;
                });
        };
        auto const expected = outcomeOn(isoline::interpreter::testing::Reference);
        for (auto const& engine: isoline::interpreter::testing::interpretersOfEachDispatch())
        {
            INFO("dispatch " << std::to_underlying(*engine.dispatch) << ", debug code "
                             << std::to_underlying(engine.debugCode));
            CHECK(outcomeOn(engine) == expected);
        }
    }
}
